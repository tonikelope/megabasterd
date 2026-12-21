#include "http_audit.hpp"
#include "proxy_sources.hpp"

#include "sealed_file.hpp"
#include "smartproxy/proxy_credentials.hpp"
#include <QUuid>
#include <sodium.h>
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
    // Do not mistake a pasted credential suffix following a root slash for a list URL.
    if (url.port() != -1 && path.startsWith("/:") && path.indexOf(':', 2) >= 0) return false;
    const auto marker = path.indexOf(u'@');
    if (marker >= 0 && path.indexOf(u':', marker + 1) >= 0) return false;
    return url.isValid() && (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http")) && !url.host().isEmpty()
        && url.userInfo().isEmpty() && !url.hasFragment() && !url.hasQuery()
        && url.toEncoded().size() <= 2048;
}

platform::Secret cacheKey(QByteArray& id)
{
    using namespace platform;
    if (sodium_init() < 0) return {};
    if (!id.isEmpty()) {
        auto existing = readCredential({CredentialKind::proxyCredential, id.toStdString()});
        if (existing.status == CredentialStatus::success) return std::move(existing.secret);
        if (existing.status != CredentialStatus::notFound) return {};
    }
    const auto fresh = QUuid::createUuid().toRfc4122().toHex().toStdString();
    sealed::Buffer key;
    key.data.resize(crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
    crypto_aead_xchacha20poly1305_ietf_keygen(key.raw());
    const auto bytes = std::as_bytes(std::span(key.data.constData(), static_cast<size_t>(key.data.size())));
    const CredentialId target{CredentialKind::proxyCredential, fresh};
    if (readCredential(target).status != CredentialStatus::notFound ||
        writeCredential(target, bytes) != CredentialStatus::success) return {};
    id = QByteArray::fromStdString(fresh);
    return Secret(bytes);
}

bool parseFeed(ProxySources& settings, const QString& source, const QByteArray& response,
               platform::Secret& key)
{
    const auto fallback = settings.schemes.value(source).toStdString();
    auto parsed = smartproxy::parseAuthorizedProxyList(
        {response.constData(), static_cast<std::size_t>(response.size())}, smartproxy::maxProxyImportRecords,
        {.defaultScheme = fallback, .inlineCredentials = true});
    if (parsed.status != smartproxy::ProxyListStatus::parsed || parsed.records.empty()) return false;
    QStringList endpoints;
    ProxySources::Auth next;
    const auto previous = settings.auth.value(source);
    const auto origin = source.toStdString();
    for (auto& item : parsed.records) {
        const auto uri = item.uri();
        const auto address = QString::fromStdString(uri);
        if (settings.excluded.contains(address)) continue;
        endpoints.append(address);
        if (!item.preview().needsCredentialVault) continue;
        if (key.bytes().empty()) key = cacheKey(settings.keyId);
        if (key.bytes().empty()) return false;
        const auto secret = std::move(item).takeCredential();
        const auto old = previous.value(address);
        if (old && old->keyId == settings.keyId.toStdString()) {
            const auto prior = smartproxy::openFeedCredential(*old, key, uri);
            if (prior.bytes().size() == secret.bytes().size() &&
                sodium_memcmp(prior.bytes().data(), secret.bytes().data(), secret.bytes().size()) == 0) {
                next.insert(address, old);
                continue;
            }
        }
        auto box = smartproxy::sealFeedCredential(secret, key, origin, uri);
        if (box.empty()) return false;
        next.insert(address, std::make_shared<smartproxy::FeedCredential>(
            smartproxy::FeedCredential{settings.keyId.toStdString(), origin, std::move(box)}));
    }
    settings.auth.insert(source, std::move(next));
    settings.feeds[source] = std::move(endpoints);
    return true;
}
} // namespace

bool ProxySources::validScheme(const QString& scheme)
{
    return scheme == "http" || scheme == "https" || scheme == "socks5h" || scheme == "socks4a";
}

QString ProxySources::directive(const QString& url) const
{
    const auto scheme = schemes.value(url);
    return "#" + (scheme.isEmpty() ? QString{} : scheme + " ") + url;
}

QStringList ProxySources::urls(std::string_view text, QMap<QString, QString>* schemes)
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
        QString scheme;
        const auto space = raw.indexOf(' ');
        if (explicitSource && space > 0) {
            scheme = QString::fromLatin1(raw.first(space)).toLower();
            if (!validScheme(scheme)) continue;
            raw = raw.sliced(space + 1).trimmed();
        }
        const auto url = QUrl::fromEncoded(raw.toByteArray(), QUrl::StrictMode);
        if (!explicitSource && (url.path().size() < 2 || url.port() != -1)) continue;
        if (!validUrl(url)) continue;
        const auto key = url.toString(QUrl::FullyEncoded);
        if (!seen.contains(key)) {
            seen.insert(key);
            found.push_back(key);
            if (schemes && !scheme.isEmpty()) schemes->insert(key, scheme);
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
    settings.keyId = json.value("feedKey").toString().toLatin1();
    if (!sealed::valid(settings.keyId)) settings.keyId.clear();
    const auto sources = json.value("sources").toObject();
    const auto types = json.value("schemes").toObject();
    for (auto it = sources.begin(); it != sources.end(); ++it) {
        if (!validUrl(QUrl(it.key(), QUrl::StrictMode))) continue;
        const auto scheme = types.value(it.key()).toString();
        if (validScheme(scheme)) settings.schemes.insert(it.key(), scheme);
        auto& urls = settings.feeds[it.key()];
        for (const auto& address : it.value().toArray()) {
            if (urls.size() == countLimit) break;
            if (address.isString()) {
                const auto uri = cachedAddress(address.toString());
                if (smartproxy::ProxyEndpoint::parse(uri.toStdString())) urls.push_back(uri);
                continue;
            }
            const auto row = address.toObject();
            const auto uri = row.value("uri").toString();
            const auto id = row.value("key").toString().toLatin1();
            const auto box = QByteArray::fromBase64(row.value("sealed").toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            if (!sealed::valid(id) || box.isEmpty() || !smartproxy::ProxyEndpoint::parse(uri.toStdString())) continue;
            settings.auth[it.key()].insert(uri, std::make_shared<smartproxy::FeedCredential>(
                smartproxy::FeedCredential{id.toStdString(), it.key().toStdString(), box.toStdString()}));
            urls.push_back(uri);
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
    QJsonObject sources, types;
    qsizetype sourceBytes = 0;
    for (auto it = feeds.begin(); it != feeds.end(); ++it) {
        if (schemes.contains(it.key())) types.insert(it.key(), schemes.value(it.key()));
        sourceBytes += directive(it.key()).toUtf8().size() + 1;
        if (sourceBytes > limit || sources.size() >= countLimit) throw std::runtime_error("Proxy source list size");
        QJsonArray rows;
        const auto credentials = auth.value(it.key());
        for (const auto& address : it.value()) {
            if (excluded.contains(address)) continue;
            const auto entry = credentials.value(address);
            if (!entry) rows.append(address);
            else rows.append(QJsonObject{{"uri", address}, {"key", QString::fromStdString(entry->keyId)},
                {"sealed", QString::fromLatin1(QByteArray::fromStdString(entry->ciphertext).toBase64())}});
        }
        sources.insert(it.key(), rows);
    }
    const auto bytes = QJsonDocument(QJsonObject{
        {"feedKey", QString::fromLatin1(keyId)}, {"sources", sources}, {"schemes", types}, {"excluded", QJsonArray::fromStringList(excluded.values())},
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
    platform::Secret key;
    QEventLoop loop;
    struct Pending {
        QNetworkReply* reply;
        QByteArray bytes;
        QString source;
        bool oversized = false;
        ~Pending() { bytes.fill(0); }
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
        chunk.fill(0);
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
                        if (parseFeed(*this, job->source, job->bytes, key)) --stale;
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

void ProxySources::retainLocalFeeds(const ProxySources& previous)
{
    if (!previous.keyId.isEmpty()) keyId = previous.keyId;
    for (auto it = previous.feeds.cbegin(); it != previous.feeds.cend(); ++it) {
        feeds.insert(it.key(), it.value());
        auth.insert(it.key(), previous.auth.value(it.key()));
        if (previous.schemes.contains(it.key())) schemes.insert(it.key(), previous.schemes.value(it.key()));
        else schemes.remove(it.key());
    }
    excluded.unite(previous.excluded);
}

void ProxySources::appendTo(std::vector<smartproxy::CatalogEntry>& entries) const
{
    if (feeds.isEmpty()) return;
    std::unordered_set<std::string> seen;
    for (const auto& item : entries) seen.insert(item.endpoint.uri());
    for (auto it = feeds.cbegin(); it != feeds.cend(); ++it) {
        const auto credentials = auth.value(it.key());
        for (const auto& address : it.value()) {
            if (entries.size() >= smartproxy::maxProxyImportRecords) return;
            if (excluded.contains(address)) continue;
            const auto uri = address.toStdString();
            if (!seen.insert(uri).second) continue;
            const auto id = firstRemote + static_cast<std::int64_t>(entries.size());
            const auto secret = credentials.value(address);
            const auto route = secret ? std::optional(static_cast<smartproxy::CredentialId>(id)) : std::nullopt;
            if (auto endpoint = smartproxy::ProxyEndpoint::parse(uri, route)) {
                const auto identity = secret ? "feed:" + QByteArray::fromStdString(secret->ciphertext).left(24).toHex().toStdString()
                                             : std::string{};
                entries.push_back({id, std::move(*endpoint), identity, true, {}, secret});
            }
        }
    }
}
} // namespace mb2::desktop
