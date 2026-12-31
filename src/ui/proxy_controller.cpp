#include "proxy_controller.hpp"
#include "link_clipboard.hpp"
#include "account_controller.hpp"
#include "account_book.hpp"
#include <QElapsedTimer>
#include <QRandomGenerator>
#include "smartproxy/proxy_credentials.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <curl/curl.h>
#include "mega/mega_service.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDateTime>
#include <QSaveFile>
#include <unordered_map>
#include <QFileInfo>
#include <QDir>
#include <QMetaObject>
#include <QRunnable>
#include <QStandardPaths>
#include <QVariant>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace mb2::desktop {
namespace {

enum Role { Address = Qt::UserRole + 1, CredentialState, Health, Verified, Rank, BlockedUntil, Score, Priority, QuotaBlocked, PermanentBlock, TestResult, TestNumber, LastChecked };

QString resultFile(const std::filesystem::path& path)
{
    return QString::fromStdU16String(path.u16string()) + ".results.json";
}

bool writeResults(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QString resultKey(const smartproxy::CatalogEntry& entry)
{
    return QString::fromLatin1(QCryptographicHash::hash(QByteArray::fromStdString(entry.vaultId + "|" + entry.endpoint.uri()),
                                                       QCryptographicHash::Sha256).toHex());
}

QString sourceFile(const std::filesystem::path& path)
{
    return QString::fromStdU16String(path.u16string()) + QStringLiteral(".sources.json");
}

// Retain suspended proxies while their source remains subscribed. A feed
// that rotates its contents must not silently clear a permanent block.
int refreshFeeds(ProxySources& settings, smartproxy::ProxyCatalog& catalog, core::StopToken stop)
{
    std::vector<smartproxy::CatalogEntry> cached;
    settings.appendTo(cached);
    catalog.restoreRanking(cached);
    QSet<QString> suspended;
    for (const auto& entry : cached)
        if (entry.statistics && entry.statistics->sample().suspended())
            suspended.insert(QString::fromStdString(entry.endpoint.uri()));
    if (suspended.isEmpty()) return settings.refresh(stop);
    const auto previous = settings.feeds;
    const auto previousAuth = settings.auth;
    const int stale = settings.refresh(stop);
    for (const auto& list : std::as_const(settings.feeds))
        for (const auto& address : list) suspended.remove(address);
    for (auto it = previous.cbegin(); it != previous.cend() && !suspended.isEmpty(); ++it)
        for (const auto& address : it.value())
            if (suspended.remove(address)) {
                settings.feeds[it.key()].append(address);
                if (auto secret = previousAuth.value(it.key()).value(address))
                    settings.auth[it.key()].insert(address, std::move(secret));
            }
    return stale;
}

class LocalProxyList {
public:
    explicit LocalProxyList(const QString& path)
    {
        QFile source(path);
        if (!QFileInfo(path).isFile() || !source.open(QIODevice::ReadOnly) || source.isSequential()) {
            throw std::runtime_error("Unable to open the selected local proxy list");
        }
        content_ = source.read(static_cast<qint64>(smartproxy::maxProxyImportBytes) + 1);
        if (source.error() != QFileDevice::NoError) {
            content_.fill('\0');
            throw std::runtime_error("Unable to read the selected local proxy list");
        }
    }

    ~LocalProxyList() { content_.fill('\0'); }
    LocalProxyList(const LocalProxyList&) = delete;
    LocalProxyList& operator=(const LocalProxyList&) = delete;

    [[nodiscard]] std::string_view text() const noexcept
    {
        return {content_.constData(), static_cast<std::size_t>(content_.size())};
    }

private:
    QByteArray content_;
};

} // namespace

ProxyController::ProxyController(QObject* parent)
    : ProxyController(std::filesystem::path{QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                                               .toStdU16String()} / "smartproxy.sqlite3", parent)
{
}

ProxyController::ProxyController(std::filesystem::path catalogPath, QObject* parent)
    : QAbstractListModel(parent), path_(std::move(catalogPath))
{
    // Keep the immutable routing snapshot in its original order.
    display_.setSourceModel(this);
    display_.setSortRole(Priority);
    display_.sort(0);
    rankingTimer_.setSingleShot(true);
    rankingTimer_.setInterval(30000);
    connect(&rankingTimer_, &QTimer::timeout, this, &ProxyController::saveRanking);
    metricsTimer_.setInterval(750);
    testRefresh_.setSingleShot(true);
    testRefresh_.setInterval(75);
    connect(&testRefresh_, &QTimer::timeout, this, [this] { refreshStatistics(); });
    wakeMetrics_.setSingleShot(true);
    wakeMetrics_.setTimerType(Qt::PreciseTimer);
    connect(&wakeMetrics_, &QTimer::timeout, this, [this] { refreshStatistics(); });
    connect(&metricsTimer_, &QTimer::timeout, this, [this] { refreshStatistics(); });
    storage_.setMaxThreadCount(1);
    storage_.setExpiryTimeout(2000);
    connect(&autoRefresh_, &QTimer::timeout, this, [this] {
        if (canEdit() && !options_.feeds.isEmpty()) refresh();
    });
    reload();
}

ProxyController::~ProxyController()
{
    stop_.request_stop();
    testStop_.request_stop();
    if (rankingTimer_.isActive() || routesInUse_ || (lock_ && entries_ && !entries_->empty())) saveRanking();
    probes_.waitForDone();
    storage_.waitForDone();
    // The normal close path drains probes and file cleanup before destruction.
    // Save only completed results, never a pending worker or a public URL.
    if (lock_ && entries_ && !writeResults(resultFile(path_), testSnapshot()))
        qWarning("Could not save SmartProxy test results");
}

int ProxyController::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() || !entries_ ? 0 : static_cast<int>(entries_->size());
}

QVariant ProxyController::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    const auto& entry = (*entries_)[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case Address:
        return QString::fromStdString(entry.endpoint.uri());
    case TestNumber: return index.row() + 1;
    case LastChecked: return results_.empty() ? qint64{0} : results_[index.row()].checkedAt;
    case TestResult: {
        const auto& sample = samples_[index.row()];
        if (sample.testFailed) {
            auto detail = !results_.empty() && results_[index.row()].state == ProbeState::failed
                ? results_[index.row()].label.mid(1) : QString{};
            detail.replace(QStringLiteral("Connection timeout"), QCoreApplication::translate("ProxyPage", "Connection timeout"));
            detail.replace(QStringLiteral(" / size"), QStringLiteral(" / B"));
            return QStringLiteral("✗ ") + tr("Test failed") + detail;
        }
        if (results_.empty() || results_[index.row()].state == ProbeState::failed ||
            (results_[index.row()].state == ProbeState::passed && !sample.verified)) return QString{};
        return results_[index.row()].label;
    }
    case Score: return scores_[index.row()];
    case Priority: return data(index, Rank).toInt() * 101 - scores_[index.row()];
    case Rank: {
        const auto& sample = samples_[index.row()];
        if (!entry.supportsRouting() || sample.blockedUntil != smartproxy::RoutePolicy::TimePoint::min()) return 2;
        if (sample.verified) return 0;
        return sample.testFailed || sample.proxyErrors ? 2 : 1;
    }
    case PermanentBlock: return samples_[index.row()].suspended();
    case QuotaBlocked: return samples_[index.row()].quotaBlocked &&
                              samples_[index.row()].blockedUntil > smartproxy::RoutePolicy::Clock::now();
    case BlockedUntil: {
        if (samples_[index.row()].suspended()) return qint64{0};
        const auto until = samples_[index.row()].blockedUntil;
        const auto now = smartproxy::RoutePolicy::Clock::now();
        return until > now ? QDateTime::currentMSecsSinceEpoch() +
            std::chrono::ceil<std::chrono::milliseconds>(until - now).count() : qint64{0};
    }
    case Verified: return samples_[index.row()].verified &&
                          samples_[index.row()].blockedUntil <= smartproxy::RoutePolicy::Clock::now();
    case Health: {
        const auto& sample = samples_.at(static_cast<std::size_t>(index.row()));
        if (!sample.active && !sample.success && !sample.proxyErrors && !sample.serviceErrors &&
            sample.blockedUntil <= smartproxy::RoutePolicy::Clock::now())
            return tr("Unverified");
        QStringList parts;
        const auto append = [&](const QString& name, std::uint64_t count) {
            if (count) parts.append(name + " " + QString::number(static_cast<qulonglong>(count)));
        };
        const auto now = smartproxy::RoutePolicy::Clock::now();
        if (!sample.testBlocked && sample.suspended()) parts.append(QStringLiteral("HTTP 407 / ∞"));
        else if (!sample.testBlocked && sample.blockedUntil > now) {
            const auto ms = std::chrono::ceil<std::chrono::milliseconds>(sample.blockedUntil - now).count();
            parts.append(QCoreApplication::translate("mb2::desktop::TransferController", "Waiting for retry") +
                         " " + QDateTime::currentDateTime().addMSecs(ms).toString(QStringLiteral("HH:mm:ss")));
        }
        append(tr("Active requests"), sample.active);
        append(tr("Successful requests"), sample.success);
        append(tr("Proxy errors"), sample.proxyErrors - sample.authenticationErrors);
        append(QStringLiteral("HTTP 407 ×"), sample.authenticationErrors);
        append(QStringLiteral("HTTP 429 ×"), sample.rateLimits);
        append(QStringLiteral("HTTP 509 ×"), sample.quotaLimits);
        append(tr("Service errors"), sample.serviceErrors - sample.rateLimits - sample.quotaLimits);
        if (sample.success) parts.append(tr("Average duration") + " " +
            QString::number(static_cast<qulonglong>(sample.elapsedMs / sample.success)) + " ms");
        return parts.join(QStringLiteral("  /  "));
    }
    case CredentialState:
        if (!entry.ready) {
            return tr("Awaiting vault recovery");
        }
        if (entry.id >= ProxySources::firstRemote) return tr("Remote list");
        return entry.vaultId.empty() ? tr("No authentication") : tr("Credential saved");
    default:
        return {};
    }
}

QHash<int, QByteArray> ProxyController::roleNames() const
{
    return {{TestNumber, "testNumber"}, {LastChecked, "lastCheckedMs"}, {TestResult, "testResult"}, {Address, "proxyAddress"}, {CredentialState, "credentialState"},
            {Health, "routeHealth"}, {Verified, "verifiedRoute"}, {Rank, "routeRank"}, {BlockedUntil, "blockedUntil"}, {QuotaBlocked, "quotaBlocked"}, {PermanentBlock, "permanentBlock"},
            {Score, "routeScore"}, {Priority, "routePriority"}};
}

bool ProxyController::routingSupported() const noexcept
{
    return mega_service::supportsSmartProxyDownloads();
}

bool ProxyController::routingAvailable() const
{
    return routingSupported() && lock_ && entries_ && !busy_ && !closing_ &&
           std::ranges::any_of(*entries_, &smartproxy::CatalogEntry::supportsRouting);
}

ProxyController::CatalogSnapshot ProxyController::beginRoutedDownload()
{
    if (!routingAvailable()) {
        return {};
    }
    if (++routesInUse_ == 1) {
        wakeMetrics_.stop();
        metricsTimer_.start();
    }
    emit busyChanged();
    return entries_;
}

void ProxyController::endRoutedDownload()
{
    if (routesInUse_) {
        if (--routesInUse_ == 0) metricsTimer_.stop();
        refreshStatistics();
        emit busyChanged();
    }
}

void ProxyController::refreshStatistics(bool resetting)
{
    int verified = 0, blocked = 0, total = 0;
    bool selectable = false;
    using Policy = smartproxy::RoutePolicy;
    const auto now = Policy::Clock::now();
    auto wake = Policy::TimePoint::max();
    auto earliest = Policy::TimePoint::max();
    if (entries_) {
        for (std::size_t i = 0; i < entries_->size(); ++i) {
            auto next = entries_->at(i).statistics->sample();
            if (next.blockedUntil > now) wake = std::min(wake, next.blockedUntil);
            else { next.blockedUntil = Policy::TimePoint::min(); next.quotaBlocked = false; }
            if (entries_->at(i).supportsRouting()) {
                selectable = true;
                earliest = std::min(earliest, next.blockedUntil);
                if (next.blockedUntil > now) {
                    ++total;
                    if (!next.quotaBlocked) ++blocked;
                }
            }
            if (next.verified && next.blockedUntil <= now) ++verified;
            const auto score = next.score(now);
            if (next.verified && next.bytesPerSecond && now - next.measuredAt < smartproxy::RouteStatistics::speedLifetime)
                wake = std::min(wake, next.measuredAt + smartproxy::RouteStatistics::speedLifetime);
            if (samples_[i] == next && scores_[i] == score) continue;
            if (!resetting && !rankingTimer_.isActive() && (next.success != samples_[i].success ||
                next.proxyErrors != samples_[i].proxyErrors || next.serviceErrors != samples_[i].serviceErrors ||
                next.blockedUntil != samples_[i].blockedUntil)) rankingTimer_.start();
            const bool reorder = samples_[i].quotaBlocked != next.quotaBlocked || scores_[i] != score || samples_[i].verified != next.verified ||
                samples_[i].testFailed != next.testFailed || bool(samples_[i].proxyErrors) != bool(next.proxyErrors) || samples_[i].blockedUntil != next.blockedUntil;
            samples_[i] = next;
            scores_[i] = score;
            if (resetting) continue;
            const auto item = index(static_cast<int>(i));
            if (reorder) emit dataChanged(item, item, {Health, Verified, Rank, BlockedUntil, Score, Priority, QuotaBlocked, PermanentBlock, TestResult});
            else emit dataChanged(item, item, {Health});
        }
    }
    if (resetting) endResetModel();
    if (!routesInUse_ && wake != Policy::TimePoint::max())
        wakeMetrics_.start(std::chrono::ceil<std::chrono::milliseconds>(wake - now));
    else wakeMetrics_.stop();
    // A missing catalog is a configuration problem. Only a temporary
    // outage of every selectable endpoint can resolve itself on a timer.
    if (!selectable) earliest = Policy::TimePoint::min();
    if (earliest != coolingUntil_) {
        coolingUntil_ = earliest;
        emit cooldownChanged();
    }
    if (verifiedCount_ == verified && blockedCount_ == blocked && totalBlocked_ == total) return;
    totalBlocked_ = total;
    blockedCount_ = blocked;
    verifiedCount_ = verified;
    emit statisticsChanged();
}

void ProxyController::exportAll(const QUrl& file)
{
    exportList(file, ExportScope::all);
}

void ProxyController::exportWorking(const QUrl& file)
{
    exportList(file, ExportScope::working);
}

void ProxyController::exportList(const QUrl& file, ExportScope scope)
{
    if (!entries_ || !canExport() || !file.isLocalFile()) return;
    // Snapshot the selection on the UI thread, even while probes are running.
    const bool all = scope == ExportScope::all;
    if (!all) refreshStatistics();
    std::vector<bool> selected(entries_->size(), all);
    for (std::size_t i = 0; !all && i < selected.size(); ++i) {
        const auto& sample = samples_[i];
        selected[i] = sample.verified && sample.blockedUntil == smartproxy::RoutePolicy::TimePoint::min();
    }
    if (std::none_of(selected.begin(), selected.end(), [](bool value) { return value; })) {
        setMessage(tr("No working proxies to export."));
        return;
    }
    const auto path = file.toLocalFile();
    if (QFileInfo(path).suffix().compare(QStringLiteral("txt"), Qt::CaseInsensitive) != 0) {
        setMessage(tr("Could not save the proxy list."));
        return;
    }
    const auto entries = entries_;
    busy_ = true;
    emit busyChanged();
    storage_.start([this, entries, selected = std::move(selected), path] {
        QSaveFile out(path);
        bool ok = out.open(QIODevice::WriteOnly);
        for (std::size_t i = 0; ok && i < selected.size(); ++i) {
            if (!selected[i]) continue;
            // URI contains only the scheme, host and port. Never read the vault for exports.
            const auto uri = entries->at(i).endpoint.uri() + "\n";
            const auto length = static_cast<qint64>(uri.size());
            ok = out.write(uri.data(), length) == length;
        }
        ok = ok && out.commit();
        QMetaObject::invokeMethod(this, [this, ok] {
            busy_ = false;
            setMessage(ok ? tr("Proxy list exported.") : tr("Could not save the proxy list."));
            emit busyChanged();
        }, Qt::QueuedConnection);
    });
}

void ProxyController::reload()
{
    if (!canReload()) {
        return;
    }
    schedule([path = path_, lock = lock_](core::StopToken stop) mutable {
        if (!lock) {
            std::filesystem::create_directories(path.parent_path());
            lock = std::make_shared<QLockFile>(QString::fromStdU16String(path.u16string()) + QStringLiteral(".lock"));
            lock->setStaleLockTime(0);
            if (!lock->tryLock()) {
                return Snapshot{{}, {}, lock->error() == QLockFile::LockFailedError ?
                                           tr("Another MegaBasterd2 window has this proxy catalog open.") :
                                           tr("The proxy catalog could not be locked.")};
            }
        }
        smartproxy::ProxyCatalog catalog(path);
        catalog.recover(stop);
        return Snapshot{std::move(lock), catalog.entries(), {}};
    }, tr("The proxy catalog could not be opened."));
}

QString ProxyController::sources() const
{
    QStringList rows;
    for (auto it = options_.feeds.begin(); it != options_.feeds.end(); ++it) {
        rows.append(options_.directive(it.key()));
    }
    return rows.join(QLatin1Char('\n'));
}

bool ProxyController::setRequiredByDefault(bool enabled)
{
    return saveSwitch(&ProxySources::required, enabled);
}

bool ProxyController::setDirectFirst(bool enabled)
{
    return saveSwitch(&ProxySources::directFirst, enabled);
}

bool ProxyController::saveSwitch(bool ProxySources::*field, bool enabled)
{
    if (!canEdit() || (field != &ProxySources::testBlocked && field != &ProxySources::blockFailedTests && !routingSupported())) return false;
    if (enabled == options_.*field) return true;
    auto settings = options_;
    settings.*field = enabled;
    try {
        settings.save(sourceFile(path_));
    } catch (const std::exception&) {
        setMessage(tr("Could not save the proxy list."));
        return false;
    }
    options_.*field = enabled;
    emit busyChanged();
    return true;
}

bool ProxyController::restoreDefaults()
{
    ProxySources defaults;
    defaults.feeds = options_.feeds;
    if (restoreSettings(std::move(defaults))) return true;
    setMessage(tr("Could not save the proxy list."));
    return false;
}

bool ProxyController::restoreSettings(ProxySources options)
{
    if (!canEdit()) return false;
    // Do not fetch a newly imported feed automatically during the import.
    // Importing older settings must preserve local subscriptions and their cache.
    options.retainLocalFeeds(options_);
    if (options.feeds.size() > static_cast<qsizetype>(smartproxy::maxProxyImportRecords)) return false;
    try {
        options.save(sourceFile(path_));
    } catch (const std::exception&) {
        return false;
    }
    options_ = std::move(options);
    reload();
    return true;
}

void ProxyController::refresh(bool foreground)
{
    if (!canEdit() || options_.feeds.isEmpty()) {
        reload();
        return;
    }
    schedule([path = path_, lock = lock_](core::StopToken stop) {
        auto settings = ProxySources::load(sourceFile(path));
        smartproxy::ProxyCatalog catalog(path);
        const auto stale = refreshFeeds(settings, catalog, stop);
        if (!stop.stop_requested()) settings.save(sourceFile(path));
        return Snapshot{lock, catalog.entries(), stale ? tr("Unavailable lists: %1. The last valid entries were kept.").arg(stale)
                                                        : tr("Proxy lists updated.")};
    }, tr("Could not update the proxy lists."), foreground);
}

bool ProxyController::saveAdvanced(int minutes, int seconds, int blockSeconds, bool randomize, bool rotate)
{
    if (!canEdit()) return false;
    auto settings = options_;
    settings.refreshMinutes = std::clamp(minutes, 0, 1440);
    settings.connectSeconds = std::clamp(seconds, ProxySources::minTimeout, ProxySources::maxTimeout);
    settings.cooldownSeconds = std::clamp(blockSeconds, 1, 3600);
    settings.random = randomize;
    settings.rotateAfterSuccess = rotate;
    if (restoreSettings(std::move(settings))) return true;
    setMessage(tr("Could not save the proxy list."));
    return false;
}

bool ProxyController::saveSources(const QString& text, bool replace, bool startup, const QString& scheme)
{
    if (scheme != "auto" && !ProxySources::validScheme(scheme)) return false;
    if (!canEdit() || (!replace && text.trimmed().isEmpty()) ||
        text.size() > static_cast<qsizetype>(smartproxy::maxProxyImportBytes)) return false;
    QString input;
    QSet<QString> seen;
    // Validate the entire edit before replacing any existing feeds.
    for (const auto& raw : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        auto line = raw.trimmed();
        if (line.isEmpty()) continue;
        if (!line.startsWith(QLatin1Char('#'))) line.prepend(QLatin1Char('#'));
        if (scheme != "auto") {
            const auto space = line.indexOf(' ');
            if (space > 1 && ProxySources::validScheme(line.mid(1, space - 1).toLower()))
                line.remove(1, space);
            line.insert(1, scheme + " ");
        }
        const auto urls = ProxySources::urls(line.toStdString());
        if (urls.size() != 1 || seen.contains(urls.front())) return false;
        seen.insert(urls.front());
        input += line + QLatin1Char('\n');
    }
    if (input.toUtf8().size() > static_cast<qsizetype>(smartproxy::maxProxyImportBytes)) return false;
    configure(input, interval(), timeout(), cooldown(), randomOrder(), requiredByDefault(), rotateAfterSuccess(), !replace, startup);
    return true;
}

bool ProxyController::addAddresses(const QString& text, const QString& scheme, const QString& user,
                                   const QString& password, int port)
{
    if (!canEdit() || (!(port == 0 && scheme == "auto") && scheme != "http" && scheme != "https" && scheme != "socks5h" && scheme != "socks4a") ||
        (user.isEmpty() && !password.isEmpty()) || (scheme == "socks4a" && !password.isEmpty()) ||
        port < 0 || port > 65535 || text.size() > static_cast<qsizetype>(smartproxy::maxProxyImportBytes)) return false;
    QString input;
    if (port) {
        auto host = text.trimmed();
        if (host.contains(':') && !host.startsWith('[')) host = "[" + host + "]";
        input = scheme + "://" + host + ":" + QString::number(port);
        if (!smartproxy::ProxyEndpoint::parse(input.toStdString())) return false;
        if (!user.isEmpty()) {
            input += "@" + QString::fromLatin1(user.toUtf8().toBase64()) + ":" +
                     QString::fromLatin1(password.toUtf8().toBase64());
        }
        auto encoded = input.toUtf8();
        const auto parsed = smartproxy::parseAuthorizedProxyList(
            {encoded.constData(), static_cast<std::size_t>(encoded.size())});
        encoded.fill(0);
        if (parsed.records.size() != 1) { input.fill(QChar{}); return false; }
    } else {
        if (text.trimmed().isEmpty()) return false;
        input = text;
    }
    if (input.isEmpty() || input.toUtf8().size() > static_cast<qsizetype>(smartproxy::maxProxyImportBytes)) return false;
    configure(input, interval(), timeout(), cooldown(), randomOrder(), requiredByDefault(), rotateAfterSuccess(), true, {}, port ? QString{} : scheme);
    input.fill(QChar{});
    return true;
}

void ProxyController::configure(const QString& text, int minutes, int seconds, int blockSeconds,
                                bool randomize, bool required, bool rotate, bool append, std::optional<bool> startup, QString pasteScheme)
{
    if (!canEdit() || text.size() > static_cast<qsizetype>(smartproxy::maxProxyImportBytes)) return;
    schedule([path = path_, lock = lock_, input = text.toUtf8(), minutes, seconds, blockSeconds,
              randomize, required, rotate, append, startup, pasteScheme](core::StopToken stop) mutable {
        struct Wipe { QByteArray& buffer; ~Wipe() { buffer.fill('\0'); } } clear{input};
        auto settings = ProxySources::load(sourceFile(path));
        if (startup) settings.refreshOnStartup = *startup;
        settings.refreshMinutes = std::clamp(minutes, 0, 1440);
        settings.connectSeconds = std::clamp(seconds, ProxySources::minTimeout, ProxySources::maxTimeout);
        settings.cooldownSeconds = std::clamp(blockSeconds, 1, 3600);
        settings.random = randomize;
        settings.rotateAfterSuccess = rotate;
        settings.required = required;
        const std::string_view contents{input.constData(), static_cast<std::size_t>(input.size())};
        QMap<QString, QString> types;
        const auto urls = ProxySources::urls(contents, &types);
        if (urls.size() > static_cast<qsizetype>(smartproxy::maxProxyImportRecords))
            return Snapshot{lock, smartproxy::ProxyCatalog(path).entries(), tr("The selected list exceeds the import limits.")};
        // Keep a malformed feed edit from silently dropping a working catalog.
        if (urls.isEmpty() && (input.contains("#https://") || input.contains("#http://"))) {
            throw std::invalid_argument("Invalid list source");
        }
        QMap<QString, QStringList> active;
        if (append) active = settings.feeds;
        auto selected = append ? settings.schemes : QMap<QString, QString>{};
        for (const auto& url : urls) {
            const bool changed = settings.schemes.value(url) != types.value(url);
            if (changed) settings.auth.remove(url);
            active.insert(url, changed ? QStringList{} : settings.feeds.value(url));
            if (types.contains(url)) selected.insert(url, types.value(url));
            else selected.remove(url);
        }
        settings.schemes = std::move(selected);
        if (active.size() > static_cast<qsizetype>(smartproxy::maxProxyImportRecords))
            return Snapshot{lock, smartproxy::ProxyCatalog(path).entries(), tr("The selected list exceeds the import limits.")};
        settings.feeds = std::move(active);
        smartproxy::ProxyCatalog catalog(path);
        const auto fallback = pasteScheme == "auto" ? std::string{} : pasteScheme.toStdString();
        const auto report = catalog.importAuthorizedList(contents, stop,
            {.defaultScheme = fallback, .inlineCredentials = !pasteScheme.isEmpty()});
        if (report.status != smartproxy::ProxyListStatus::parsed) {
            return Snapshot{lock, catalog.entries(), tr("The selected list exceeds the import limits.")};
        }
        const auto stale = append && urls.isEmpty() ? 0 : refreshFeeds(settings, catalog, stop);
        if (!stop.stop_requested()) settings.save(sourceFile(path));
        return Snapshot{lock, catalog.entries(), stale ? tr("Unavailable lists: %1. The last valid entries were kept.").arg(stale)
            : tr("Sources: %1 / Added: %2 / Skipped: %3").arg(urls.size()).arg(report.saved)
                .arg(report.skipped + report.credentialsUnavailable)};
    }, tr("Could not update the proxy lists."));
}

void ProxyController::importFile(const QUrl& localFile)
{
    if (!canEdit() || !localFile.isLocalFile()) {
        return;
    }
    schedule([path = path_, lock = lock_, source = localFile.toLocalFile()](core::StopToken stop) {
        const LocalProxyList list(source);
        smartproxy::ProxyCatalog catalog(path);
        auto settings = ProxySources::load(sourceFile(path));
        QMap<QString, QString> types;
        const auto feeds = ProxySources::urls(list.text(), &types);
        if (!feeds.isEmpty()) {
            for (const auto& url : feeds) {
                if (!settings.feeds.contains(url)) {
                    settings.feeds.insert(url, {});
                    if (types.contains(url)) settings.schemes.insert(url, types.value(url));
                }
            }
            if (settings.feeds.size() > static_cast<qsizetype>(smartproxy::maxProxyImportRecords))
                return Snapshot{lock, catalog.entries(), tr("The selected list exceeds the import limits.")};
            settings.save(sourceFile(path));
        }
        const auto report = catalog.importAuthorizedList(list.text(), stop);
        auto message = report.status == smartproxy::ProxyListStatus::parsed ?
                           tr("Saved: %1 / Skipped: %2 / Credentials unavailable: %3")
                               .arg(report.saved).arg(report.skipped).arg(report.credentialsUnavailable) :
                           tr("The selected list exceeds the import limits.");
        if (!feeds.isEmpty()) message += tr(" / Refresh to load remote lists");
        return Snapshot{lock, catalog.entries(), std::move(message)};
    }, tr("The selected proxy list could not be imported."));
}

void ProxyController::removeDisplayed(int row)
{
    remove(display_.mapToSource(display_.index(row, 0)).row());
}

void ProxyController::saveRanking()
{
    rankingTimer_.stop();
    if (!lock_ || !entries_) return;
    // Serialized with catalog operations. The snapshot owns its endpoints,
    // and each counter is sampled under its own short-lived lock.
    storage_.start([this, entries = entries_, path = path_] {
        try {
            smartproxy::ProxyCatalog(path).saveRanking(*entries);
        } catch (const std::exception&) {
            QMetaObject::invokeMethod(this, [this] {
                setMessage(tr("Could not save the proxy list."));
                if (!closing_ && !rankingTimer_.isActive()) rankingTimer_.start();
            }, Qt::QueuedConnection);
        }
    });
}

void ProxyController::unblockDisplayed(int row, const QString& address)
{
    if (!canEdit() || !entries_) return;
    const auto source = display_.mapToSource(display_.index(row, 0));
    // The ranking may have changed between pressing and releasing the button.
    if (!source.isValid() || source.data(Address).toString() != address) return;
    const auto& entry = entries_->at(source.row());
    const bool changed = entry.statistics->unblock(smartproxy::RoutePolicy::Clock::now());
    refreshStatistics();
    if (changed) saveRanking();
}

void ProxyController::unblockAll()
{
    if (!canEdit() || !entries_) return;
    const auto now = smartproxy::RoutePolicy::Clock::now();
    bool changed = false;
    for (const auto& entry : *entries_) changed |= entry.statistics->unblock(now);
    refreshStatistics();
    if (changed) saveRanking();
}

void ProxyController::resetRanking()
{
    if (!canEdit() || !entries_ || entries_->empty()) return;
    // One model reset instead of thousands of incremental proxy-sort changes.
    beginResetModel();
    for (const auto& entry : *entries_) entry.statistics->resetRanking();
    results_.clear();
    passed_ = failed_ = skipped_ = 0;
    emit testProgress();
    samples_.assign(entries_->size(), {});
    scores_.assign(entries_->size(), 0);
    refreshStatistics(true);
    saveRanking();
    saveTestResults();
}

void ProxyController::removeAll()
{
    if (!canEdit() || !rowCount()) return;
    schedule([path = path_, lock = lock_](core::StopToken stop) {
        auto settings = ProxySources::load(sourceFile(path));
        for (auto& cached : settings.feeds) cached.clear();
        settings.save(sourceFile(path));
        smartproxy::ProxyCatalog catalog(path);
        const auto removed = catalog.removeAll(stop);
        return Snapshot{lock, catalog.entries(), removed == smartproxy::CatalogRemoval::cleanupPending ?
            tr("Proxy removed. Its credential will be removed when the vault is available.") : QString{}};
    }, tr("The proxy could not be removed."));
}

void ProxyController::remove(int row)
{
    if (!canEdit() || row < 0 || row >= rowCount()) {
        return;
    }
    const auto id = (*entries_)[static_cast<std::size_t>(row)].id;
    const auto address = QString::fromStdString((*entries_)[static_cast<std::size_t>(row)].endpoint.uri());
    schedule([path = path_, lock = lock_, id, address](core::StopToken) {
        smartproxy::ProxyCatalog catalog(path);
        // A manual entry may mask the same endpoint in one or more feeds.
        auto settings = ProxySources::load(sourceFile(path));
        if (id >= ProxySources::firstRemote ||
            std::any_of(settings.feeds.cbegin(), settings.feeds.cend(),
                        [&](const QStringList& list) { return list.contains(address); })) {
            settings.excluded.insert(address);
            settings.save(sourceFile(path));
            if (id >= ProxySources::firstRemote) return Snapshot{lock, catalog.entries(), {}};
        }
        const auto result = catalog.remove(id);
        auto message = result == smartproxy::CatalogRemoval::cleanupPending ?
                           tr("Proxy removed. Its credential will be removed when the vault is available.") : QString{};
        return Snapshot{lock, catalog.entries(), std::move(message)};
    }, tr("The proxy could not be removed."));
}

namespace {
using Probe = smartproxy::RouteOutcome;

int stopProbe(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<const core::StopToken*>(context)->stop_requested() ? 1 : 0;
}

struct ProbeBuffer {
    QByteArray bytes;
    int limit;
};

std::size_t collectProbe(char* data, std::size_t size, std::size_t count, void* context)
{
    auto& buffer = *static_cast<ProbeBuffer*>(context);
    if (size != 1 || count > static_cast<std::size_t>(buffer.limit - buffer.bytes.size())) return 0;
    buffer.bytes.append(data, static_cast<qsizetype>(count));
    return count;
}

Probe checkMega(const smartproxy::CatalogEntry& entry, int seconds, core::StopToken stop, QString& reason,
                const ProxyTestFile* file, ProxyTestTrace* trace)
{
    if (!entry.supportsRouting() || stop.stop_requested()) return Probe::cancelled;
    const auto auth = smartproxy::loadProxyCredentials(entry);
    if (!auth.credentials && auth.status != smartproxy::ProxyCredentialStatus::notRequired)
        return Probe::cancelled;
    return probeMega(entry.endpoint, auth.credentials ? auth.credentials->username() : std::string_view{},
        auth.credentials ? auth.credentials->password() : std::string_view{}, seconds, stop, reason, file, trace);
}
} // namespace

Probe probeMega(const smartproxy::ProxyEndpoint& endpoint, std::string_view username,
                std::string_view password, int seconds, core::StopToken stop, QString& reason, const ProxyTestFile* file, ProxyTestTrace* trace)
{
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) return Probe::cancelled;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle) return Probe::cancelled;
    const auto set = [&](CURLoption option, auto value) {
        return curl_easy_setopt(handle.get(), option, value) == CURLE_OK;
    };
    // Never inherit a NO_PROXY exception or send MEGA session data to a test route.
    const auto uri = endpoint.uri();
    if (uri.empty() || !set(CURLOPT_PROXY, uri.c_str()) || !set(CURLOPT_NOPROXY, "") ||
        !set(CURLOPT_NOBODY, file ? 0L : 1L) ||
        !set(CURLOPT_NOSIGNAL, 1L) || !set(CURLOPT_TIMEOUT, static_cast<long>(seconds)) ||
        !set(CURLOPT_XFERINFOFUNCTION, &stopProbe) || !set(CURLOPT_XFERINFODATA, &stop) ||
        !set(CURLOPT_NOPROGRESS, 0L)) return Probe::cancelled;
#ifdef MB2_DESKTOP_TEST
    // Trust the temporary fixture certificate only in the isolated test executable.
    const auto testCA = qgetenv("MB2_TEST_PROXY_CA");
    if (!testCA.isEmpty() && (!set(CURLOPT_CAINFO, testCA.constData()) || !set(CURLOPT_PROXY_CAINFO, testCA.constData()))) return Probe::cancelled;
#endif
    if (!username.empty()) {
        QByteArray user(username.data(), static_cast<qsizetype>(username.size()));
        QByteArray secret(password.data(), static_cast<qsizetype>(password.size()));
        const bool ok = set(CURLOPT_PROXYUSERNAME, user.constData()) &&
                        set(CURLOPT_PROXYPASSWORD, secret.constData());
        secret.fill(0);
        user.fill(0);
        if (!ok) return Probe::cancelled;
    }
    ProbeBuffer body;
    QElapsedTimer timer;
    timer.start();
    const auto request = [&](const QByteArray& url, int limit, bool storage = false) -> Probe {
        body = {{}, limit};
        const auto remaining = static_cast<qint64>(seconds) * 1000 - timer.elapsed();
        if (remaining <= 0) {
            reason = trace ? QStringLiteral("Connection timeout") : QCoreApplication::translate("ProxyPage", "Connection timeout");
            return Probe::proxyConnectionFailed;
        }
        if (!set(CURLOPT_URL, url.constData()) || !set(CURLOPT_TIMEOUT_MS, static_cast<long>(remaining)) ||
            !set(CURLOPT_WRITEFUNCTION, &collectProbe) || !set(CURLOPT_WRITEDATA, &body) ||
            !set(CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(limit))) return Probe::cancelled;
        long status = 0;
        if (stop.stop_requested()) return Probe::cancelled;
        const auto start = timer.elapsed();
        const auto result = curl_easy_perform(handle.get());
        curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
        long tunnel = 0;
        curl_easy_getinfo(handle.get(), CURLINFO_HTTP_CONNECTCODE, &tunnel);
        if (trace) {
            auto& stage = storage ? trace->storage : trace->first;
            stage = {true, tunnel, status, static_cast<int>(result), timer.elapsed() - start, body.bytes.size()};
            curl_easy_getinfo(handle.get(), CURLINFO_PROXY_ERROR, &stage.proxyError);
        }
        if (stop.stop_requested() || result == CURLE_ABORTED_BY_CALLBACK) return Probe::cancelled;
        if (tunnel && tunnel != 200) {
            reason = QStringLiteral("CONNECT %1").arg(tunnel);
            return smartproxy::proxyFailure(tunnel, result);
        }
        if (status >= 400) {
            reason = QStringLiteral("HTTP %1").arg(status);
            if (status == 509) return Probe::originQuotaExceeded;
            if (status == 429) return Probe::originRateLimited;
            return Probe::originRequestFailed;
        }
        if (result == CURLE_OK && status >= 200 && status < (file ? 300 : 400)) return Probe::completed;
        if (result == CURLE_OK || result == CURLE_WRITE_ERROR || result == CURLE_FILESIZE_EXCEEDED) {
            reason = QStringLiteral("HTTP %1 / >%2 B").arg(status).arg(limit);
            return Probe::originRequestFailed;
        }
        reason = QStringLiteral("cURL %1").arg(static_cast<int>(result));
        switch (result) {
        case CURLE_OPERATION_TIMEDOUT:
            reason = trace ? QStringLiteral("Connection timeout") : QCoreApplication::translate("ProxyPage", "Connection timeout");
            break;
        case CURLE_COULDNT_RESOLVE_PROXY: reason.prepend(QStringLiteral("DNS / ")); break;
        case CURLE_COULDNT_CONNECT: reason.prepend(QStringLiteral("TCP / ")); break;
        case CURLE_PROXY: reason.prepend(QStringLiteral("SOCKS / ")); break;
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_PEER_FAILED_VERIFICATION:
            reason.prepend(QStringLiteral("TLS / "));
            return Probe::originTlsRejected;
        case CURLE_RECV_ERROR:
        case CURLE_SEND_ERROR:
        case CURLE_GOT_NOTHING:
        case CURLE_PARTIAL_FILE:
        case CURLE_HTTP2_STREAM:
            break;
        default: return Probe::originRequestFailed;
        }
        return smartproxy::proxyFailure(tunnel, result);
    };
    if (!file) return request("https://mega.nz/", 0);

    const auto query = QByteArrayLiteral(R"([{"a":"g","g":1,"ssl":2,"p":")") + file->handle + R"("}])";
    if (!set(CURLOPT_POSTFIELDS, query.constData())) return Probe::cancelled;
    const auto api = request("https://g.api.mega.co.nz/cs?id=" +
        QByteArray::number(QRandomGenerator::global()->generate()), 16384);
    if (api != Probe::completed) {
        reason.prepend(QStringLiteral("API / "));
        return api;
    }
    const auto doc = QJsonDocument::fromJson(body.bytes);
    const auto reply = doc.array().size() == 1 ? doc.array().first() : QJsonValue{};
    const auto object = reply.toObject();
    const auto url = QUrl::fromEncoded(object.value("g").toString().toUtf8(), QUrl::StrictMode);
    const auto host = url.host();
    if (object.value("s").toInteger(-1) != ProxyTestFile::size || !url.isValid() ||
        url.scheme() != "https" || url.port(443) != 443 || !url.userInfo().isEmpty() ||
        url.hasQuery() || url.hasFragment() || url.path().size() < 2 ||
        (!host.endsWith(".userstorage.mega.co.nz") && !host.endsWith(".userstorage.mega.nz") &&
         !host.endsWith(".userstorage.mega.io"))) {
        const int code = reply.toInt(object.value("e").toInt());
        if (trace) trace->apiError = code;
        reason = QStringLiteral("MEGA API %1").arg(code);
        if (code == -17) return Probe::originQuotaExceeded;
        if (code == -4) return Probe::originRateLimited;
        return Probe::originRequestFailed;
    }
    if (!set(CURLOPT_HTTPGET, 1L)) return Probe::cancelled;
    const auto transfer = request(url.adjusted(QUrl::StripTrailingSlash).toEncoded() + "/0-" +
                                  QByteArray::number(ProxyTestFile::size - 1), ProxyTestFile::size, true);
    if (transfer != Probe::completed) {
        reason.prepend(QStringLiteral("GET / "));
        return transfer;
    }
    if (body.bytes.size() != ProxyTestFile::size ||
        QCryptographicHash::hash(body.bytes, QCryptographicHash::Sha256) != file->digest) {
        reason = QStringLiteral("GET / SHA-256");
        return Probe::originIntegrityFailed;
    }
    return Probe::completed;
}

QByteArray ProxyController::testSnapshot() const
{
    QJsonObject data;
    if (entries_ && entries_->size() == results_.size()) {
        for (std::size_t i = 0; i < results_.size(); ++i) {
            const auto& item = results_[i];
            if (item.state != ProbeState::untested || item.checkedAt)
                data.insert(resultKey(entries_->at(i)), QJsonArray{static_cast<int>(item.state), item.label, item.checkedAt});
        }
    }
    return QJsonDocument(data).toJson(QJsonDocument::Compact);
}

void ProxyController::saveTestResults()
{
    if (!lock_ || !entries_) return;
    // Serialize writes with catalog changes. An interrupted replacement leaves
    // the previous complete snapshot available to the next launch.
    storage_.start([this, path = resultFile(path_), data = testSnapshot()] {
        if (!writeResults(path, data)) {
            QMetaObject::invokeMethod(this, [this] {
                setMessage(tr("Could not save the proxy list."));
            }, Qt::QueuedConnection);
        }
    });
}

void ProxyController::retranslate()
{
    setMessage({});
    if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1), {TestResult, Health, CredentialState});
    emit testProgress();
}

QString ProxyController::testSummary() const
{
    if (preparingTest_) return AccountController::tr("Preparing files…") + QStringLiteral("  smart_proxy_test_do_not_remove");
    if (results_.empty()) return {};
    QString notice;
    if (probeNotice_ == Notice::verifiedFile) notice = QStringLiteral("↓ 256 B / SHA-256  ");
    else if (probeNotice_ != Notice::none)
        notice = QStringLiteral("⚠ MegaDoctor / ") +
            (probeNotice_ == Notice::noAccount ? AccountController::tr("No eligible accounts") + QStringLiteral(". ")
                                               : AccountController::tr("No active public links.") + QStringLiteral(" ")) +
            tr("HTTPS only. File download was not tested.") + QStringLiteral("  ");
    return notice + QStringLiteral("MEGA  %1/%2   ✓ %3   ✗ %4   — %5")
        .arg(passed_ + failed_ + skipped_).arg(rowCount()).arg(passed_).arg(failed_).arg(skipped_);
}

void ProxyController::testList(int concurrency, QObject* book, const QVariantList& sessions)
{
    if (!canEdit() || !rowCount()) return;
    concurrency = std::clamp(concurrency, 1, 100);
    if (concurrency != options_.testConcurrency) {
        auto updated = options_;
        updated.testConcurrency = concurrency;
        try {
            updated.save(sourceFile(path_));
            options_ = std::move(updated);
        } catch (const std::exception&) {
            setMessage(tr("Could not save the proxy list."));
            return;
        }
    }
    probes_.setMaxThreadCount(concurrency);
    prepareTestFile(book, sessions);
}

void ProxyController::testProxy(const QString& address, QObject* book, const QVariantList& sessions)
{
    if (!canEdit() || !entries_ || address.isEmpty()) return;
    // The rank can change during a click or while the HTTPS-only prompt is open.
    const auto uri = address.toStdString();
    const auto it = std::ranges::find_if(*entries_, [&](const auto& entry) { return entry.endpoint.uri() == uri; });
    if (it == entries_->end() || !it->supportsRouting()) return;
    probes_.setMaxThreadCount(1);
    prepareTestFile(book, sessions, static_cast<int>(it - entries_->begin()));
}

void ProxyController::prepareTestFile(QObject* book, const QVariantList& sessions, int target)
{
    const auto now = smartproxy::RoutePolicy::Clock::now();
    const bool eligible = target >= 0 || std::any_of(entries_->begin(), entries_->end(), [&](const auto& entry) {
        const auto sample = entry.statistics->sample();
        return entry.supportsRouting() && (sample.blockedUntil <= now || (testBlocked() && !sample.quotaBlocked));
    });
    auto* accounts = qobject_cast<AccountBook*>(book);
    AccountController* chosen = nullptr;
    for (const auto& value : sessions) {
        auto* account = qobject_cast<AccountController*>(value.value<QObject*>());
        if (!account || account->busy()) continue;
        if (account->canUpload()) { chosen = account; break; }
        if (!chosen && accounts && account->imported() && !account->signedIn() && !account->mfaRequired())
            chosen = account;
    }
    if (eligible && !chosen && accounts) {
        emit testAccountRequired(probes_.maxThreadCount(), target < 0 ? QString{} : index(target).data(Address).toString());
        return;
    }
    testStop_ = {};
    probeNotice_ = Notice::none;
    targetRow_ = target;
    testEnd_ = target < 0 ? rowCount() : target + 1;
    emit testStarted(target < 0 ? rowCount() : 1, probes_.maxThreadCount(), timeout());
    if (!eligible) {
        beginProbes();
        return;
    }
    if (!chosen) {
        probeNotice_ = Notice::noAccount;
        beginProbes();
        return;
    }
    preparingTest_ = true;
    emit busyChanged();
    emit testProgress();
    auto* guard = new QObject(this);
    auto completed = std::make_shared<bool>(false);
    const auto finish = [this, guard, completed](bool clean) {
        if (std::exchange(*completed, true)) return;
        guard->deleteLater();
        const bool prepared = testFile_.has_value();
        testFile_.reset();
        preparingTest_ = cleaningTest_ = false;
        if (!clean) setMessage(AccountController::tr("Could not delete all items.") +
                               QStringLiteral("  smart_proxy_test_do_not_remove_*"));
        if (!prepared && !testStop_.stop_requested() && !closing_) {
            probeNotice_ = Notice::noFile;
            beginProbes();
            return;
        }
        emit busyChanged();
        emit testProgress();
    };
    connect(chosen, &QObject::destroyed, guard, [finish] { finish(false); });
    const auto upload = [this, guard, chosen, finish] {
        if (!chosen->canUpload() || testStop_.stop_requested()) { finish(true); return; }
        const QPointer<QObject> weak(guard);
        releaseFile_ = {};
        chosen->createProxyTestFile(testStop_, releaseFile_, [this, weak](ProxyTestFile file) {
            if (!weak || closing_ || testStop_.stop_requested()) return;
            testFile_ = std::move(file);
            preparingTest_ = false;
            cleaningTest_ = true;
            beginProbes();
        }, [weak, finish](bool clean) {
            if (weak) finish(clean);
        });
    };
    if (chosen->canUpload()) { upload(); return; }
    auto login = std::make_shared<QMetaObject::Connection>();
    *login = connect(chosen, &AccountController::stateChanged, guard, [chosen, login, upload] {
        if (chosen->busy()) return;
        QObject::disconnect(*login);
        upload();
    });
    if (!accounts->connectOnDemand(chosen)) { disconnect(*login); finish(true); }
}

void ProxyController::beginProbes()
{
    results_.resize(entries_->size());
    if (targetRow_ < 0) {
        for (auto& item : results_) item = {ProbeState::untested, {}, item.checkedAt};
        nextTest_ = passed_ = failed_ = skipped_ = 0;
    } else {
        nextTest_ = targetRow_;
    }
    if (testFile_ && targetRow_ < 0) probeNotice_ = Notice::verifiedFile;
    for (int i = 0; i < probes_.maxThreadCount(); ++i) startNextTest();
    if (!pendingTests_) {
        if (cleaningTest_) releaseFile_.request_stop();
        saveTestResults();
    }
    if (targetRow_ < 0) emit dataChanged(index(0), index(rowCount() - 1), {TestResult});
    emit busyChanged();
    emit testProgress();
}

void ProxyController::startNextTest()
{
    if (testStop_.stop_requested()) return;
    // Filter on the GUI thread before allocating workers or opening the vault.
    // Recheck each deadline at dispatch because transfers can block more routes.
    using Policy = smartproxy::RoutePolicy;
    auto expected = Policy::TimePoint::min();
    ProxyTestTrace trace;
    trace.timeout = timeout();
    trace.download = testFile_.has_value();
    while (nextTest_ < testEnd_) {
        const auto& entry = entries_->at(nextTest_);
        trace.ordinal = nextTest_ + 1;
        trace.protocol = entry.endpoint.protocol();
        const auto state = entry.statistics->sample();
        const bool blocked = state.blockedUntil > Policy::Clock::now();
        if (entry.supportsRouting() && (targetRow_ >= 0 || !blocked || (testBlocked() && !state.quotaBlocked))) {
            expected = state.blockedUntil;
            break;
        }
        trace.state = !entry.supportsRouting() ? ProxyTestTrace::State::unsupported :
            state.quotaBlocked ? ProxyTestTrace::State::quota : ProxyTestTrace::State::blocked;
        emit testEvent(trace);
        results_[nextTest_++].skip();
        ++skipped_;
    }
    if (nextTest_ >= testEnd_) return;
    ++pendingTests_;
    trace.state = ProxyTestTrace::State::started;
    emit testEvent(trace);
    probes_.start([this, entries = entries_, row = nextTest_++, expected, file = testFile_, trace,
                   token = testStop_.get_token()]() mutable {
        const auto started = std::chrono::steady_clock::now();
        QString reason;
        auto result = Probe::cancelled;
        try {
            result = checkMega(entries->at(row), trace.timeout, token, reason, file ? &*file : nullptr, &trace);
        } catch (const std::exception&) {
            // Keep individual route failures isolated and never log credentials.
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        trace.outcome = result;
        trace.elapsedMs = elapsed;
        const auto checkedAt = QDateTime::currentMSecsSinceEpoch();
        QMetaObject::invokeMethod(this, [this, row, result, reason, elapsed, expected, trace, checkedAt]() mutable {
            --pendingTests_;
            trace.state = ProxyTestTrace::State::cancelled;
            // Completed probes may already be queued when the user cancels.
            if (result != Probe::cancelled || !testStop_.stop_requested()) {
                const bool recorded = entries_->at(row).statistics->probe(result, std::chrono::milliseconds{elapsed},
                    Policy::Clock::now(), std::chrono::seconds{cooldown()}, expected, blockFailedTests(), targetRow_ >= 0);
                trace.state = recorded ? ProxyTestTrace::State::finished :
                    result == Probe::cancelled ? ProxyTestTrace::State::unavailable : ProxyTestTrace::State::stale;
                emit testEvent(trace);
                // Only replace an individual result once a valid reply arrives.
                if (recorded && targetRow_ >= 0) {
                    switch (results_[row].state) {
                    case ProbeState::passed: --passed_; break;
                    case ProbeState::failed: --failed_; break;
                    case ProbeState::skipped: --skipped_; break;
                    case ProbeState::untested: break;
                    }
                }
                if (!recorded) {
                    if (targetRow_ < 0) {
                        results_[row].skip();
                        ++skipped_;
                    }
                } else if (result == Probe::completed) {
                    results_[row] = {ProbeState::passed, (testFile_ ? QStringLiteral("✓ 256 B  %1 ms") : QStringLiteral("✓ HTTPS  %1 ms")).arg(elapsed)};
                    ++passed_;
                } else {
                    results_[row] = {ProbeState::failed, QStringLiteral("✗ %1 %2 ms").arg(reason).arg(elapsed)};
                    ++failed_;
                }
                if (recorded) {
                    results_[row].checkedAt = checkedAt;
                    if (!testRefresh_.isActive()) testRefresh_.start();
                }
                const int before = nextTest_;
                startNextTest();
                if (before < nextTest_ && before < rowCount())
                    emit dataChanged(index(before), index(nextTest_ - 1), {TestResult});
                emit dataChanged(index(row), index(row), {TestResult, LastChecked});
            } else emit testEvent(trace);
            emit testProgress();
            if (!pendingTests_) {
                if (cleaningTest_) releaseFile_.request_stop();
                testRefresh_.stop();
                refreshStatistics();
                saveRanking();
                saveTestResults();
                emit busyChanged();
            }
        }, Qt::QueuedConnection);
    });
}

void ProxyController::requestShutdown()
{
    autoRefresh_.stop();
    closing_ = true;
    stop_.request_stop();
    cancelTest();
}

void ProxyController::schedule(std::function<Snapshot(core::StopToken)> task, QString errorMessage, bool foreground)
{
    if (!canReload()) {
        return;
    }
    busy_ = true;
    stop_ = core::StopSource{};
    AppClipboard::Request work;
    if (foreground) {
        work = AppClipboard::beginWork(QCoreApplication::translate("Main", "Reading…"));
        work->ownedJob = stop_;
    }
    emit busyChanged();
    storage_.start(QRunnable::create([this, work, initial = !entries_, task = std::move(task), token = stop_.get_token(),
                                      errorMessage = std::move(errorMessage)]() mutable {
        std::optional<Snapshot> result;
        try {
            result = task(token);
            if (result->lock) {
                result->options = ProxySources::load(sourceFile(path_));
                if (initial && result->options.refreshOnStartup && !result->options.feeds.isEmpty()) {
                    try {
                        auto updated = result->options;
                        smartproxy::ProxyCatalog catalog(path_);
                        const int stale = refreshFeeds(updated, catalog, token);
                        if (!token.stop_requested()) {
                            updated.save(sourceFile(path_));
                            result->options = std::move(updated);
                            if (stale) result->message = tr("Unavailable lists: %1. The last valid entries were kept.").arg(stale);
                        }
                    } catch (const std::exception&) {
                        result->message = tr("Could not update the proxy lists.");
                    }
                }
                result->options.appendTo(result->entries);
                if (initial) smartproxy::ProxyCatalog(path_).restoreRanking(result->entries);
            }
        } catch (const std::exception&) {
            result.reset();
            // Report the requested operation rather than any provider or filesystem input.
        }
        QMetaObject::invokeMethod(this, [this, work, result = std::move(result), errorMessage = std::move(errorMessage)]() mutable {
            if (work && work->stop.stop_requested()) {
                busy_ = false;
                emit busyChanged();
                return;
            }
            if (result) {
                lock_ = std::move(result->lock);
                options_ = std::move(result->options);
                autoRefresh_.stop();
                if (lock_ && !closing_ && interval() && !options_.feeds.isEmpty())
                    autoRefresh_.start(interval() * 60000);
                std::unordered_map<std::string, std::size_t> previous;
                if (entries_) {
                    for (std::size_t i = 0; i < entries_->size(); ++i)
                        previous.emplace(entries_->at(i).endpoint.uri(), i);
                }
                const auto oldCount = previous.size();
                std::size_t retained = 0;
                std::vector<ProbeResult> restored;
                QJsonObject imported;
                if (!entries_ && lock_) {
                    QFile pending(resultFile(path_));
                    if (pending.open(QIODevice::ReadOnly) && pending.size() <= 16 * 1024 * 1024) {
                        imported = QJsonDocument::fromJson(pending.readAll()).object();
                    }
                }
                if (!results_.empty() || !imported.isEmpty()) restored.resize(result->entries.size());
                for (std::size_t i = 0; i < result->entries.size(); ++i) {
                    auto& entry = result->entries[i];
                    if (!imported.isEmpty()) {
                        const auto pair = imported.value(resultKey(entry)).toArray();
                        // Older result snapshots contain just the state and label.
                        if ((pair.size() == 2 || pair.size() == 3) && pair.at(0).toInt(-1) >= 0 &&
                            pair.at(0).toInt() <= 3 && pair.at(1).isString() && pair.at(1).toString().size() <= 256) {
                            const auto stamp = pair.size() == 3 ? pair.at(2).toInteger() : 0;
                            const auto state = static_cast<ProbeState>(pair.at(0).toInt());
                            restored[i] = {state, state == ProbeState::untested ? QString{} : pair.at(1).toString(),
                                           stamp > 0 && stamp < 253402300800000LL ? stamp : 0};
                        }
                    }
                    const auto old = previous.find(entry.endpoint.uri());
                    if (old != previous.end() && entries_->at(old->second).vaultId == entry.vaultId && entry.ready) {
                        entry.statistics = entries_->at(old->second).statistics;
                        if (!restored.empty()) restored[i] = results_.at(old->second);
                        ++retained;
                    } else if (!entry.statistics) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
                }
                beginResetModel();
                results_ = std::move(restored);
                passed_ = failed_ = skipped_ = 0;
                for (const auto& probe : results_) {
                    switch (probe.state) {
                    case ProbeState::passed: ++passed_; break;
                    case ProbeState::failed: ++failed_; break;
                    case ProbeState::skipped: ++skipped_; break;
                    case ProbeState::untested: break;
                    }
                }
                if (!passed_ && !failed_ && !skipped_ &&
                    std::ranges::none_of(results_, [](const auto& item) { return item.checkedAt > 0; })) results_.clear();
                entries_ = std::make_shared<const std::vector<smartproxy::CatalogEntry>>(std::move(result->entries));
                samples_.assign(entries_->size(), {});
                scores_.assign(entries_->size(), 0);
                emit testProgress();
                refreshStatistics(true);
                if (retained < oldCount) {
                    saveRanking();
                    saveTestResults();
                }
                setMessage(std::move(result->message));
            } else {
                setMessage(std::move(errorMessage));
            }
            busy_ = false;
            emit busyChanged();
        }, Qt::QueuedConnection);
    }));
}

void ProxyController::setMessage(QString message)
{
    if (message_ != message) {
        message_ = std::move(message);
        emit messageChanged();
    }
}

} // namespace mb2::desktop
