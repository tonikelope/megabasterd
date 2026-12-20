#include <QDir>
#include <QElapsedTimer>
#include "mega/public_link.hpp"
#include "streaming.hpp"
#include "account_controller.hpp"
#include "desktop_preferences.hpp"
#include "core/network_audit.hpp"
#include "mega/megacrypter.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "link_clipboard.hpp"
#include <QGuiApplication>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QUuid>
#include <QMimeDatabase>
#include <algorithm>
#include <thread>

namespace mb2::desktop {
namespace {
QString settingsFile() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/network.ini";
}
QString token() { return QUuid::createUuid().toString(QUuid::Id128); }
using namespace platform;
QString scheme(const QVariantMap& profile) {
    // Older network.ini files stored only a SOCKS5 flag.
    return profile.value("protocol", profile.value("socks").toBool() ? "socks5h" : "http").toString();
}
mega_service::AccountRoute makeRoute(const QVariantMap& m, const QByteArray& pass) {
    const auto protocol = scheme(m);
    if (protocol != "http" && protocol != "socks5h" && protocol != "https" && protocol != "socks4a") return {};
    auto host = m.value("host").toString().trimmed();
    if (host.contains(':') && !host.startsWith('[')) host = "[" + host + "]";
    auto ep = smartproxy::ProxyEndpoint::parse(
        (protocol + "://" + host + ":" + m.value("port").toString()).toStdString());
    if (!ep) return {};
    auto route = std::make_shared<mega_service::AccountProxy>(mega_service::AccountProxy{
        *ep, m.value("user").toString().toStdString(),
        Secret(std::as_bytes(std::span(pass.constData(), static_cast<size_t>(pass.size()))))});
    return route->valid() ? route : nullptr;
}
}

bool Streaming::configure() {
    QSettings config(settingsFile(), QSettings::IniFormat);
    return configure(config);
}

bool Streaming::configure(QSettings& config) {
    auto id = config.value("selected").toString();
    if (config.status() != QSettings::NoError) return false;
    const int mask = id.isEmpty() ? 0 : config.value("all").toBool() ? 31 :
        config.value("mask",15).toInt();
    if (mask < 0 || mask > 31) return false;
    mega_service::AccountRoute selected;
    if (!id.isEmpty() && mask) {
        auto m = config.value(id).toMap();
        QByteArray password;
        if (m.value("auth").toBool()) {
            auto result = platform::readCredential({platform::CredentialKind::serviceProxy, id.toStdString()});
            if (result.status != platform::CredentialStatus::success) return false;
            const auto bytes = result.secret.bytes();
            password = QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
        }
        auto route = makeRoute(m, password);
        password.fill(0);
        if (!route) return false;
        selected = route;
    }
    mega_service::detail::publishProxy(std::move(selected),static_cast<unsigned>(mask));
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    return true;
}

int Streaming::effectiveMask() const {
    const auto current = mega_service::detail::activeProxy.load();
    return current && current->route ? static_cast<int>(current->mask) : 0;
}

QStringList Streaming::profiles() const {
    QStringList names;
    for (const auto& id : ids()) names << config_.value(id).toMap().value("name").toString();
    return names;
}
QVariantMap Streaming::profile(int index) const {
    if (index < 0 || index >= ids().size()) return {};
    auto result = config_.value(ids().at(index)).toMap();
    result.insert("protocol", scheme(result));
    return result;
}
bool Streaming::save(int index, QString name, QString host, int portNumber, QString protocol, QString user, QString password) {
    auto keys = ids();
    name = name.trimmed();
    if (name.isEmpty() || index >= keys.size() || index < -1) return false;
    const auto duplicate = profiles().indexOf(name);
    if (duplicate >= 0 && duplicate != index) return false;
    auto id = index < 0 ? token() : keys.at(index);
    QVariantMap m{{"name",name},{"host",host.trimmed()},{"port",portNumber},{"protocol",protocol},{"user",user},{"auth",!password.isEmpty()}};
    // Never silently erase a saved password or send it to an edited endpoint.
    if (password.isEmpty() && !user.isEmpty() && profile(index).value("auth").toBool()) return false;
    auto pass = password.toUtf8();
    if (!makeRoute(m, pass)) { pass.fill(0); return false; }
    if (!pass.isEmpty()) {
        auto status = platform::writeCredential({platform::CredentialKind::serviceProxy,id.toStdString()},
            std::as_bytes(std::span(pass.constData(),static_cast<size_t>(pass.size()))));
        pass.fill(0);
        if (status != platform::CredentialStatus::success) return false;
    } else if (profile(index).value("auth").toBool()) {
        (void)platform::eraseCredential({platform::CredentialKind::serviceProxy,id.toStdString()});
    }
    if (index < 0) keys << id;
    config_.setValue(id,m);
    config_.setValue("ids",keys);
    config_.sync();
    const bool ok = config_.status() == QSettings::NoError && (test_ || configure());
    emit profilesChanged();
    return ok;
}
bool Streaming::testProxy(int index, QString host, int portNumber, QString protocol, QString user, QString password) {
    if (probing_ || index < -1 || index >= ids().size()) return false;
    const auto previous = profile(index);
    const QVariantMap fields{{"host", host.trimmed()}, {"port", portNumber}, {"protocol", protocol}, {"user", user}};
    QString credential;
    if (password.isEmpty() && !user.isEmpty() && previous.value("auth").toBool()) {
        // Never forward a stored secret to an edited host, user, port or transport.
        for (auto it = fields.cbegin(); it != fields.cend(); ++it)
            if (previous.value(it.key()) != it.value()) return false;
        credential = ids().at(index);
    }
    probing_ = true;
    probeStop_ = {};
    probePool_.start([this, fields, credential, pass = password.toUtf8(), seconds = proxies_.timeout(),
                      stopToken = probeStop_.get_token()]() mutable {
        QElapsedTimer elapsed;
        elapsed.start();
        QString reason;
        auto outcome = smartproxy::RouteOutcome::cancelled;
        try {
            if (!credential.isEmpty()) {
                auto stored = platform::readCredential({platform::CredentialKind::serviceProxy, credential.toStdString()});
                if (stored.status == platform::CredentialStatus::success) {
                    const auto bytes = stored.secret.bytes();
                    pass = QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
                }
            }
            if (!stopToken.stop_requested() && (credential.isEmpty() || !pass.isEmpty())) {
                if (const auto route = makeRoute(fields, pass))
                    outcome = probeMega(route->endpoint, route->username,
                        std::string_view(pass.constData(), static_cast<size_t>(pass.size())), seconds, stopToken, reason);
            }
        } catch (const std::exception&) {
            // Never report secrets or arbitrary exception text in the UI.
        }
        pass.fill(0);
        const auto result = outcome == smartproxy::RouteOutcome::completed ?
            QStringLiteral("✓ mega.nz  %1 ms").arg(elapsed.elapsed()) :
            reason.isEmpty() ? QString{} : QStringLiteral("✗ %1  %2 ms").arg(reason).arg(elapsed.elapsed());
        QMetaObject::invokeMethod(this, [this, result] {
            probing_ = false;
            emit proxyTestFinished(result);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool Streaming::choose(int index, bool everything, int mask) {
    if (index < -1 || index >= ids().size() || mask < 0 || mask > 31) return false;
    const auto previousMask = config_.value("mask", 15);
    const auto previousId = config_.value("selected").toString();
    const auto previousAll = all();
    config_.setValue("mask", index < 0 ? 0 : mask);
    config_.setValue("selected",ids().value(index));
    config_.setValue("all",index >= 0 && everything);
    config_.sync();
    const bool ok = config_.status() == QSettings::NoError && configure(config_);
    if (!ok) {
        config_.setValue("mask", previousMask);
        config_.setValue("selected", previousId);
        config_.setValue("all", previousAll);
        config_.sync();
    }
    emit profilesChanged();
    return ok;
}
void Streaming::remove(int index) {
    auto keys = ids();
    if (index < 0 || index >= keys.size()) return;
    if (selected() == index) { config_.remove("selected"); config_.remove("mask"); config_.remove("all"); }
    const auto id = keys.takeAt(index);
    (void)platform::eraseCredential({platform::CredentialKind::serviceProxy,id.toStdString()});
    config_.remove(id);
    config_.setValue("ids",keys);
    config_.sync();
    if (!test_) configure();
    emit profilesChanged();
}

struct Streaming::Client {
    QTcpSocket* socket;
    const Video* video = nullptr; // owned by the immutable session held below
    core::StopSource cancel;
    QQueue<QByteArray> queue;
    qint64 queued = 0;
    std::atomic<qint64> ahead{0};
    std::shared_ptr<Session> session;
    ~Client() { if (session) session->used -= ahead.load(); }
    qint64 first = 0, last = 0, sent = 0, header = 0;
    int method = 0, status = 0;
    bool done = false, started = false;
};

Streaming::Streaming(ProxyController& proxies, DiagnosticLog& journal, bool test)
    : config_(test ? QDir::tempPath() + "/" + token() + ".ini" : settingsFile(), QSettings::IniFormat), proxies_(proxies), log_(journal), test_(test) {
    if (!test_) {
        QSettings permissions(config_.fileName() + ".permissions", QSettings::IniFormat);
        domains_ = permissions.value("sidDomains").toStringList();
    }
    updatePermissions();
    // QThreadPool creates workers on demand. Leave socket parsing and HEAD on Qt's event loop.
    pool_.setMaxThreadCount(32);
    pool_.setExpiryTimeout(15000);
    server_.setMaxPendingConnections(64);
    server_.setProxy(QNetworkProxy::NoProxy);
    connect(&server_, &QTcpServer::newConnection, this, &Streaming::accept);
    std::lock_guard lock(audit::guard);
    audit::sink = [this](audit::Service service, int op, int status, bool finished) {
        QMetaObject::invokeMethod(this,[this, service, op, status, finished] {
            log_.service(static_cast<int>(service), op, status, finished);
        }, Qt::QueuedConnection);
    };
}
Streaming::~Streaming() {
    cancelProxyTest();
    probePool_.waitForDone();
    { std::lock_guard lock(audit::guard); audit::sink = {}; }
    stop();
    pool_.waitForDone();
}
QString Streaming::url() const {
    return videos_.value(0).toMap().value("url").toString();
}
void Streaming::copy(int index) {
    if (index >= 0 && index < videos_.size())
        AppClipboard::copy(videos_.at(index).toMap().value("url").toString());
}
void Streaming::stop() {
    server_.close();
    if (session_) {
        session_->cancel.request_stop();
        if (session_->routes) proxies_.endRoutedDownload();
        session_.reset();
    }
    const auto clients = clients_;
    for (auto& c : clients) {
        c->cancel.request_stop();
        c->socket->abort();
    }
    pool_.clear();
    videos_.clear();
    emit videosChanged();
    current_.reset();
    buffered_ = 0;
    error_.clear();
    emit changed();
}
bool Streaming::validDomain(QString domain) const {
    return megacrypter::validSidDomain(domain.toStdString());
}

void Streaming::updatePermissions() {
    std::vector<std::string> hosts;
    for (const auto& name : domains_) hosts.push_back(name.toStdString());
    megacrypter::setSidDomains(std::move(hosts));
    emit permissionsChanged();
}

bool Streaming::permit(QString domain, bool allow) {
    if (allow && !validDomain(domain)) return false;
    auto next = domains_;
    next.removeAll(domain);
    if (allow) next.append(domain);
    bool saved = true;
    if (!test_) {
        QSettings permissions(config_.fileName() + ".permissions", QSettings::IniFormat);
        permissions.setValue("sidDomains", next);
        permissions.sync();
        saved = permissions.status() == QSettings::NoError;
    }
    if (saved || !allow) {
        domains_ = std::move(next);
        updatePermissions();
    }
    return saved;
}

void Streaming::start(QString links, int number, bool smart, int mib, QString key, QObject* selected) {
    stop();
    auto list = DesktopPreferences::extractLinks(links);
    list.removeIf([](const QString& value) {
        const auto link = value.toStdString();
        return !megacrypter::accepts(link) && !mega_service::isDownloadFileLink(link);
    });
    if (list.isEmpty()) {
        error_ = tr("No MEGA or MegaCrypter file links found.");
        emit changed();
        return;
    }
    if (mib < 16 || mib > 512 || (mib & (mib - 1)) || list.size() > 512 || number < 1 || number > 65535) {
        error_ = tr("Check the links and port.");
        emit changed();
        return;
    }
    auto session = std::make_shared<Session>();
    bool anonymous = false;
    if (!key.isEmpty()) {
        for (const auto& value : list) {
            const auto link = value.toStdString();
            if (megacrypter::accepts(link) && !megacrypter::sidAllowed(link)) {
                anonymous = true;
                continue;
            }
            auto* account = qobject_cast<AccountController*>(selected);
            if (!registry_ || !account || account->downloadKey() != key) {
                error_ = tr("Refresh the download account in MegaDoctor.");
                emit changed();
                return;
            }
            session->identity = account->downloadAccount().identity;
        }
    }
    if (smart && (!session->identity || anonymous)) {
        session->routes = proxies_.beginRoutedDownload();
        if (!session->routes || session->routes->empty()) {
            if (session->routes) proxies_.endRoutedDownload();
            error_ = tr("SmartProxy is unavailable.");
            emit changed();
            return;
        }
        session->options = proxies_.routeOptions();
        session->options.trace.sink = [this](mega_service::DownloadEvent event) {
            QMetaObject::invokeMethod(this, [this,event] { log_.network(0,event); }, Qt::QueuedConnection);
        };
    }
    session->capacity = mib * 1024LL * 1024;
    if (!test_) config_.setValue("capacity",mib);
    session_ = session;
    if (!test_) config_.setValue("port",number);
    emit changed();
    (void)pool_.start([this, session, list, number] {
        mega_service::detail::TrafficScope streaming(mega_service::detail::Traffic::streaming);
        auto stopToken = session->cancel.get_token();
        bool ok = true;
        int failed = 0;
        try {
            // Match raw splits such as film.mkv.part1-3 and film.part01.mkv.
            const QRegularExpression suffix(R"(^(.+)\.part[._-]?(\d{1,6})(?:-(\d{1,6}))?(\.[^/\\]+)?$)",
                                            QRegularExpression::CaseInsensitiveOption);
            QHash<QString,size_t> groups;
            int position = 0;
            for (const auto& value : list) {
                ++position;
                if (stopToken.stop_requested()) return;
                auto link = value.toStdString();
                const bool mc = megacrypter::accepts(link);
                const bool authenticated = session->identity && (!mc || megacrypter::sidAllowed(link));
                const auto grant = authenticated && !mc ? registry_->publicLink(session->identity, false)
                                                        : mega_service::PublicLinkGrant{};
                auto info = mc ? megacrypter::inspect(link, stopToken).file :
                    mega_service::inspectPublicFile({}, link, stopToken, std::chrono::seconds{30}, authenticated ? &grant : nullptr);
                if (info.status != mega_service::Status::success || info.bytes <= 0) {
                    failed = position;
                    ok = false;
                    break;
                }
                const auto name = QString::fromStdString(info.displayName);
                const auto match = suffix.match(name);
                const bool split = match.hasMatch();
                const QString title = split ? match.captured(1) + match.captured(4) : name;
                const int count = split ? match.captured(3).toInt() : 0;
                const auto group = split ? groups.value(title,session->videos.size()) : session->videos.size();
                if (group == session->videos.size()) {
                    if (split) groups.insert(title,group);
                    auto& created = session->videos.emplace_back();
                    created.name = title;
                    created.count = count;
                    created.path = "/megabasterd2/streaming/" + token().toLatin1();
                }
                auto& video = session->videos.at(group);
                if (count != video.count || info.bytes > INT64_MAX - video.size ||
                    (split && !match.captured(3).isEmpty() && count == 0)) { ok = false; break; }
                video.parts.push_back({std::move(link),info.bytes,split ? match.captured(2).toInt() : 1,authenticated});
                video.size += info.bytes;
            }
            for (auto& video : session->videos) {
                auto& parts = video.parts;
                if (parts.empty() || (video.count && video.count != static_cast<int>(parts.size()))) {
                    ok = false;
                    break;
                }
                std::sort(parts.begin(),parts.end(),[](const auto& a,const auto& b){ return a.number < b.number; });
                int expected = parts.front().number;
                if (expected > 1 || (video.count && expected != 1)) ok = false;
                for (const auto& part : parts) if (part.number != expected++) ok = false;
            }
        } catch (...) { ok = false; }
        QMetaObject::invokeMethod(this,[this,session,ok,number,failed] {
            if (session != session_) return;
            if (!ok || !server_.listen(QHostAddress::LocalHost,static_cast<quint16>(number))) {
                stop();
                error_ = ok ? tr("Port unavailable.") : failed ? tr("Cannot open file link %1.").arg(failed)
                                                           : tr("Check the names and numbering of the parts.");
            } else {
                const auto prefix = QStringLiteral("http://localhost:%1").arg(server_.serverPort());
                for (const auto& video : session->videos) {
                    videos_.append(QVariantMap{{"name",video.name},{"url",prefix + QString::fromLatin1(video.path)}});
                }
                emit videosChanged();
            }
            emit changed();
        });
    });
}

int Streaming::readers() const {
    return static_cast<int>(std::count_if(clients_.begin(),clients_.end(),[](const auto& c) {
        return c->method == 1 && (c->status == 200 || c->status == 206);
    }));
}

void Streaming::accept() {
    while (auto* socket = server_.nextPendingConnection()) {
        if (clients_.size() >= 64 || !session_) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        auto c = std::make_shared<Client>();
        clients_.append(c);
        c->socket = socket;
        c->session = session_;
        socket->setReadBufferSize(16384);
        connect(socket,&QTcpSocket::disconnected,this,[this,c] {
            c->cancel.request_stop();
            clients_.removeAll(c);
            if (current_.lock() == c) {
                current_.reset();
            }
            buffered_ = 0;
            for (const auto& client : clients_) buffered_ += static_cast<int>(client->queued);
            if (session_) buffered_ = std::min(buffered_,static_cast<int>(session_->capacity));
            emit changed();
            if (c->status) log_.streaming(c->method,c->status,c->first,c->last,c->sent);
            c->socket->deleteLater();
        });
        connect(socket,&QTcpSocket::readyRead,this,[this,c] { request(c); });
        connect(socket,&QTcpSocket::bytesWritten,this,[this,c](qint64 count) {
            const auto header = std::min(count,c->header);
            c->header -= header;
            c->sent += count - header;
            pump(c);
        });
        QTimer::singleShot(8000,socket,[c] { if (!c->status) c->socket->abort(); });
        if (socket->bytesAvailable()) request(c);
    }
}
void Streaming::request(const std::shared_ptr<Client>& c) {
    auto* socket = c->socket;
    if (c->status || !session_) return;
    auto header = socket->peek(16384);
    auto end = header.indexOf("\r\n\r\n");
    if (end < 0) {
        if (header.size() >= 16384) socket->abort();
        return;
    }
    auto lines = socket->read(end+4).split('\n');
    auto line = lines.takeFirst().trimmed().split(' ');
    c->method = line.value(0) == "GET" ? 1 : line.value(0) == "HEAD" ? 2 : 0;
    if (line.size() == 3) {
        for (const auto& video : c->session->videos)
            if (video.path == line.at(1)) { c->video = &video; break; }
    }
    const auto size = c->video ? c->video->size : 0;
    c->last = size - 1;
    QByteArray range;
    bool specified = false;
    bool valid = true;
    for (auto field : lines) {
        if (!field.toLower().startsWith("range:")) continue;
        if (specified) valid = false;
        specified = true;
        range = field.mid(6).trimmed().toLower();
    }
    if (specified) {
        static const QRegularExpression bytes(R"(^bytes=(\d*)-(\d*)$)");
        auto m = bytes.match(QString::fromLatin1(range));
        bool parsed = false;
        if (m.captured(1).isEmpty()) {
            auto suffix = m.captured(2).toLongLong(&parsed);
            if (!parsed || suffix <= 0) valid = false;
            c->first = size - std::min(size,suffix);
        } else {
            c->first = m.captured(1).toLongLong(&parsed);
            if (!parsed) valid = false;
            if (!m.captured(2).isEmpty()) {
                c->last = std::min(c->last,m.captured(2).toLongLong(&parsed));
                if (!parsed) valid = false;
            }
        }
        if (!m.hasMatch() || c->first > c->last) valid = false;
    }
    log_.streaming(c->method,0,c->first,c->last,0);
    QByteArray response;
    const auto total = QByteArray::number(size);
    const bool found = c->video != nullptr;
    if (!found || !c->method || !valid) {
        c->status = !found ? 404 : !c->method ? 405 : 416;
        response = !found ? QByteArray("404 Not Found") : !c->method ? QByteArray("405 Method Not Allowed\r\nAllow: GET, HEAD") :
            "416 Range Not Satisfiable\r\nContent-Range: bytes */"+total;
        response += "\r\nContent-Length: 0";
    } else {
        c->status = specified ? 206 : 200;
        response = specified ? "206 Partial Content" : "200 OK";
        if (specified) response += "\r\nContent-Range: bytes "+QByteArray::number(c->first)+"-"+QByteArray::number(c->last)+"/"+total;
        const auto& name = c->video->name;
        auto mime = QMimeDatabase().mimeTypeForFile(name,QMimeDatabase::MatchExtension).name().toLatin1();
        if (!mime.startsWith("video/") && !mime.startsWith("audio/")) mime = "application/octet-stream";
        response += "\r\nContent-Type: "+mime+"\r\nContent-Length: "+QByteArray::number(c->last-c->first+1);
    }
    c->header = socket->write("HTTP/1.1 "+response+"\r\nConnection: close\r\nAccept-Ranges: bytes\r\nCache-Control: no-store\r\n\r\n");
    if (c->method != 1 || c->status >= 400) {
        socket->disconnectFromHost();
        return;
    }
    current_ = c;
    const auto pending = clients_;
    for (const auto& peer : pending)
        if (peer != c && !peer->started && !peer->queue.isEmpty()) pump(peer);
    emit changed();
    (void)pool_.start([this,c,session=session_] { produce(c,session); });
}

void Streaming::produce(const std::shared_ptr<Client>& c, const std::shared_ptr<Session>& session) {
    mega_service::detail::TrafficScope streaming(mega_service::detail::Traffic::streaming);
    auto stopToken = c->cancel.get_token();
    qint64 base = 0;
    qint64 pos = c->first;
    try {
        std::span<const smartproxy::CatalogEntry> routes;
        if (session->routes) routes = *session->routes;
        for (const auto& part : c->video->parts) {
            if (pos > c->last || stopToken.stop_requested()) break;
            const auto limit = std::min(c->last+1,base+part.size);
            if (pos < limit) {
                auto play = [&](const mega_service::FileResult& file, const mega_service::PlaybackRead& read) {
                    if (file.bytes != part.size) return false;
                    while (pos < limit) {
                        auto length = std::min<qint64>(mega_service::playbackWindow,limit-pos);
                        // One shared read-ahead budget. If a slow player fills it, a fresh
                        // seek can still deliver a single small transport block immediately.
                        for (;;) {
                            if (stopToken.stop_requested()) return false;
                            auto used = session->used.load();
                            if (used + length > session->capacity) {
                                if (c->ahead.load() != 0) {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                                    continue;
                                }
                                length = std::min<qint64>(length, 65536);
                            }
                            if (session->used.compare_exchange_weak(used,used+length)) break;
                        }
                        c->ahead += length;
                        QByteArray data(length,Qt::Uninitialized);
                        if (!read(pos-base,std::as_writable_bytes(std::span(data.data(),static_cast<size_t>(length))))) {
                            c->ahead -= length;
                            session->used -= length;
                            return false;
                        }
                        pos += length;
                        QMetaObject::invokeMethod(this,[this,c,data=std::move(data)] {
                            if (c->cancel.stop_requested()) return;
                            c->queued += data.size();
                            c->queue.enqueue(data);
                            pump(c);
                        });
                    }
                    return true;
                };
                const bool mc = megacrypter::accepts(part.link);
                const auto grant = part.authenticated ? registry_->publicLink(session->identity, mc)
                                                      : mega_service::PublicLinkGrant{};
                const auto* account = part.authenticated ? &grant : nullptr;
                const auto dataRoutes = account ? routes.first(0) : routes;
                if (mc) {
                    const auto result = megacrypter::play(part.link,{},stopToken,play,{},dataRoutes,session->options,account);
                    if (result.file.status != mega_service::Status::success) break;
                } else if (dataRoutes.empty()) {
                    if (mega_service::playPublicFile({},part.link,stopToken,play,account).status != mega_service::Status::success) break;
                } else {
                    // SDK DirectRead can park its entire API instance on a single
                    // exit's 509. Restart just this read at the first unqueued byte.
                    for (size_t attempt = 0; attempt < dataRoutes.size() && !stopToken.stop_requested(); ++attempt) {
                        auto options = session->options;
                        auto local = std::make_shared<core::StopSource>();
                        core::StopCallback cancel(stopToken, [local] { local->request_stop(); });
                        auto quota = options.trace.routeQuota = std::make_shared<std::atomic_bool>(false);
                        options.trace.sink = [send = options.trace.sink, local, quota](mega_service::DownloadEvent event) {
                            if (quota->load()) local->request_stop();
                            if (send) send(event);
                        };
                        const auto result = mega_service::playPublicFile({},part.link,local->get_token(),play,
                                                                         nullptr,{},dataRoutes,options);
                        if (result.status == mega_service::Status::success || !quota->load() || pos >= limit) break;
                    }
                    if (pos < limit) break;
                }
            }
            base += part.size;
        }
    } catch (...) {}
    QMetaObject::invokeMethod(this,[this,c,ok=pos>c->last] {
        if (c->cancel.stop_requested()) return;
        c->done = true;
        if (!ok && current_.lock()==c) {
            error_ = tr("Streaming read failed. Reopen the link to retry.");
            emit changed();
        }
        pump(c);
    });
}

void Streaming::pump(const std::shared_ptr<Client>& c) {
    if (c->cancel.stop_requested() || c->status >= 400 || c->method != 1) return;
    auto* socket = c->socket;
    // A single player can prebuffer. Parallel probes must make progress even
    // when other connections already occupy the read-ahead budget.
    if (!c->started && (c->done || readers() > 1 || c->session->used >= c->session->capacity || c->queued >= std::min<qint64>(2*1024*1024,c->last-c->first+1)))
        c->started = true;
    if (c->started && socket->bytesToWrite() < 256*1024 && !c->queue.isEmpty()) {
        auto data = c->queue.dequeue();
        c->queued -= data.size();
        c->ahead -= data.size();
        c->session->used -= data.size();
        if (socket->write(data) != data.size()) { socket->abort(); return; }
    }
    if (session_ == c->session) {
        qint64 queued = 0;
        for (const auto& client : clients_) queued += client->queued;
        const auto level = static_cast<int>(std::min(session_->capacity,queued));
        if (buffered_ != level) { buffered_=level; emit changed(); }
    }
    if (c->done && c->queue.isEmpty() && !socket->bytesToWrite()) socket->disconnectFromHost();
}
} // namespace mb2::desktop
