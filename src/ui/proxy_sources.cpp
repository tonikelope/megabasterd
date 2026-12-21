#include "http_audit.hpp"
#include "proxy_sources.hpp"

#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "misc_network.hpp"
#include <QNetworkReply>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>
#include <unordered_set>

namespace mb2::desktop {
namespace {
constexpr auto limit = static_cast<qsizetype>(smartproxy::maxProxyImportBytes);
constexpr auto countLimit = static_cast<qsizetype>(smartproxy::maxProxyImportRecords);

// Cached feed entries and exclusions predate SOCKS5 alias normalization.
QString cachedAddress(QString address)
{
    if (address.startsWith("socks5://", Qt::CaseInsensitive)) address.insert(6, u'h');
    return address;
}

bool validUrl(const QUrl& url)
{
    // A commented-out legacy proxy must never become a list request or
    // contribute a Base64 credential to the source cache or settings export.
    const auto path = url.path(QUrl::FullyDecoded);
    const auto marker = path.indexOf(u'@');
    if (marker >= 0 && path.indexOf(u':', marker + 1) >= 0) return false;
    return url.isValid() && (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http")) && !url.host().isEmpty()
        && url.userInfo().isEmpty() && !url.hasFragment() && !url.hasQuery()
        && url.toEncoded().size() <= 2048;
}

QStringList parseFeed(const QByteArray& response)
{
    auto parsed = smartproxy::parseAuthorizedProxyList(
        {response.constData(), static_cast<std::size_t>(response.size())});
    QStringList endpoints;
    if (parsed.status != smartproxy::ProxyListStatus::parsed) return endpoints;
    endpoints.reserve(static_cast<qsizetype>(parsed.records.size()));
    for (auto& item : parsed.records) {
        if (auto endpoint = std::move(item).takeUnauthenticatedEndpoint()) {
            endpoints.push_back(QString::fromStdString(endpoint->uri()));
        }
    }
    return endpoints;
}
} // namespace

QStringList ProxySources::urls(std::string_view text)
{
    QStringList found;
    QSet<QString> seen;
    if (text.size() > smartproxy::maxProxyImportBytes) return found;
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    while (!text.empty()) {
        const auto n = text.find('\n');
        const auto line = text.substr(0, n);
        text.remove_prefix(n == std::string_view::npos ? text.size() : n + 1);
        if (line.size() > smartproxy::maxProxyImportLineBytes) continue;
        auto raw = QByteArrayView(line.data(), static_cast<qsizetype>(line.size())).trimmed();
        const bool explicitSource = raw.startsWith('#');
        if (explicitSource) raw = raw.sliced(1).trimmed();
        const auto url = QUrl::fromEncoded(raw.toByteArray(), QUrl::StrictMode);
        if (!explicitSource && (url.path().size() < 2 || url.port() != -1)) continue;
        if (!validUrl(url)) continue;
        const auto key = url.toString(QUrl::FullyEncoded);
        if (!seen.contains(key)) {
            seen.insert(key);
            found.push_back(key);
        }
    }
    return found;
}

ProxySources ProxySources::load(const QString& path)
{
    ProxySources settings;
    QFile file(path);
    if (!file.exists()) return settings;
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit * 2) throw std::runtime_error("Proxy settings read");
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) throw std::runtime_error("Invalid proxy settings");
    const auto json = doc.object();
    const auto sources = json.value("sources").toObject();
    for (auto it = sources.begin(); it != sources.end(); ++it) {
        if (!validUrl(QUrl(it.key(), QUrl::StrictMode))) continue;
        auto& urls = settings.feeds[it.key()];
        for (const auto& address : it.value().toArray()) {
            if (urls.size() == countLimit) break;
            urls.push_back(cachedAddress(address.toString()));
        }
    }
    for (const auto& address : json.value("excluded").toArray()) settings.excluded.insert(cachedAddress(address.toString()));
    settings.refreshMinutes = std::clamp(json.value("interval").toInt(60), 0, 1440);
    settings.refreshOnStartup = json.value("refreshOnStartup").toBool(true);
    settings.blockFailedTests = json.value("blockFailedTests").toBool(true);
    settings.testBlocked = json.value("testBlocked").toBool(false);
    settings.testConcurrency = std::clamp(json.value("testConcurrency").toInt(20), 1, 100);
    settings.connectSeconds = std::clamp(json.value("timeout").toInt(settings.connectSeconds), minTimeout, maxTimeout);
    settings.cooldownSeconds = std::clamp(json.value("cooldown").toInt(300), 1, 3600);
    settings.random = json.value("random").toBool(true);
    settings.rotateAfterSuccess = json.value("rotateAfterSuccess").toBool(false);
    settings.required = json.value("required").toBool(false);
    settings.directFirst = json.value("directFirst").toBool(true);
    return settings;
}

void ProxySources::save(const QString& path) const
{
    QJsonObject sources;
    qsizetype sourceBytes = 0;
    for (auto it = feeds.begin(); it != feeds.end(); ++it) {
        sourceBytes += it.key().toUtf8().size() + 2;
        if (sourceBytes > limit || sources.size() >= countLimit) throw std::runtime_error("Proxy source list size");
        sources.insert(it.key(), QJsonArray::fromStringList(it.value()));
    }
    const auto bytes = QJsonDocument(QJsonObject{
        {"sources", sources}, {"excluded", QJsonArray::fromStringList(excluded.values())},
        {"refreshOnStartup", refreshOnStartup},
        {"blockFailedTests", blockFailedTests},
        {"testBlocked", testBlocked}, {"testConcurrency", testConcurrency}, {"interval", refreshMinutes}, {"timeout", connectSeconds}, {"cooldown", cooldownSeconds},
        {"random", random}, {"rotateAfterSuccess", rotateAfterSuccess}, {"required", required}, {"directFirst", directFirst}}).toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    if (bytes.size() > limit * 2 || !file.open(QIODevice::WriteOnly)
        || file.write(bytes) != bytes.size() || !file.commit()) throw std::runtime_error("Proxy settings write");
}

int ProxySources::refresh(core::StopToken stop)
{
    if (feeds.isEmpty()) return 0;
    MiscNetwork network;
    return refresh(stop, network);
}

int ProxySources::refresh(core::StopToken stop, MiscNetwork& network)
{
    if (feeds.isEmpty() || stop.stop_requested()) return static_cast<int>(feeds.size());
    QEventLoop loop;
    struct Pending {
        QNetworkReply* reply;
        QByteArray bytes;
        QString source;
        bool oversized = false;
    };
    qsizetype total = 0;
    int stale = static_cast<int>(feeds.size());
    QSet<QNetworkReply*> active;
    const auto sources = feeds.keys();
    auto next = sources.cbegin();
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(60000);
    core::StopCallback interrupt(stop, [&loop] {
        QMetaObject::invokeMethod(&loop, "quit", Qt::QueuedConnection);
    });
    auto drain = [&total](Pending& job) {
        if (job.oversized || !job.reply->isOpen()) return;
        auto chunk = job.reply->read(std::max<qsizetype>(1, limit - total + 1));
        total += chunk.size();
        if (total > limit) {
            job.oversized = true;
            if (!job.reply->isFinished()) job.reply->abort();
        } else {
            job.bytes.append(chunk);
        }
    };
    // Bound live replies independently of the size of the saved source list.
    // Refill each slot as soon as it finishes, even when another source stalls.
    auto refill = [&] {
        while (active.size() < maxActiveRequests && next != sources.cend() &&
               total < limit && !stop.stop_requested() && timeout.isActive()) {
            const auto source = *next++;
            QNetworkRequest request{QUrl(source)};
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
            request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
            request.setRawHeader("Accept", "text/plain");
            auto* reply = network.get(request);
            mb2::audit::monitor(reply, mb2::audit::Service::feeds);
            active.insert(reply);
            auto job = std::make_shared<Pending>(Pending{reply, {}, source});
            reply->setReadBufferSize(65536);
            QTimer::singleShot(15000, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
            QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&, job] { drain(*job); });
            QObject::connect(reply, &QNetworkReply::finished, &loop, [&, job, reply] {
                active.remove(reply);
                if (!stop.stop_requested() && reply->error() == QNetworkReply::NoError &&
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                    drain(*job);
                    if (!job->oversized) {
                        auto list = parseFeed(job->bytes);
                        if (!list.isEmpty()) {
                            feeds[job->source] = std::move(list);
                            --stale;
                        }
                    }
                }
                reply->deleteLater();
                loop.quit();
            });
        }
    };
    while (!stop.stop_requested() && timeout.isActive()) {
        refill();
        if (active.isEmpty()) break;
        loop.exec();
    }
    for (auto* reply : std::as_const(active)) {
        QObject::disconnect(reply, nullptr, &loop, nullptr);
        reply->abort();
        reply->deleteLater();
    }
    return stale;
}

void ProxySources::appendTo(std::vector<smartproxy::CatalogEntry>& entries) const
{
    if (feeds.isEmpty()) return;
    std::unordered_set<std::string> seen;
    for (const auto& item : entries) seen.insert(item.endpoint.uri());
    for (const auto& addresses : feeds) {
        for (const auto& address : addresses) {
            if (entries.size() >= smartproxy::maxProxyImportRecords) return;
            if (excluded.contains(address)) continue;
            const auto uri = address.toStdString();
            if (!seen.insert(uri).second) continue;
            if (auto endpoint = smartproxy::ProxyEndpoint::parse(uri)) {
                entries.push_back({firstRemote + static_cast<std::int64_t>(entries.size()), std::move(*endpoint), {}, true});
            }
        }
    }
}
} // namespace mb2::desktop
