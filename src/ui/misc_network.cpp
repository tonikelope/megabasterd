#include "misc_network.hpp"
#include "mega/sdk_account_proxy.hpp"
#include <QNetworkReply>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <curl/curl.h>

namespace mb2::desktop {
namespace {
// Keep Qt's reply signals for the UI. Only libcurl opens connections.
// Each request pins its route, including across approved asset redirects.
class Reply final : public QNetworkReply {
    using Manager = QNetworkAccessManager;
    const mega_service::AccountRoute route_;
    QTimer poll_;
    CURLM* multi_ = nullptr;
    CURL* easy_ = nullptr;
    curl_slist* headers_ = nullptr;
    QByteArray upload_, pending_;
    bool running_ = false, cancelled_ = false, approved_ = false;
    int redirects_ = 0;
    int status_ = 0;

    static size_t receive(char* data, size_t size, size_t count, void* context) {
        auto& self = *static_cast<Reply*>(context);
        const auto length = size * count;
        if (self.cancelled_) return 0;
        if (self.status_ >= 300 && self.status_ < 400) return length;
        if (self.bytesAvailable() + static_cast<qint64>(length) > 5 * 1024 * 1024) return 0;
        self.pending_.append(data, static_cast<qsizetype>(length));
        emit self.readyRead();
        return self.cancelled_ ? 0 : length;
    }
    static size_t headerLine(char* data, size_t size, size_t count, void* context) {
        auto& self = *static_cast<Reply*>(context);
        const auto length = size * count;
        const auto line = QByteArray::fromRawData(data, static_cast<qsizetype>(length));
        if (line.startsWith("HTTP/")) {
            self.status_ = line.mid(line.indexOf(' ') + 1, 3).toInt();
            self.setAttribute(QNetworkRequest::HttpStatusCodeAttribute, self.status_);
            self.setAttribute(QNetworkRequest::RedirectionTargetAttribute, {});
            for (const auto& key : self.rawHeaderList()) self.setRawHeader(key, {});
        } else if (const auto colon = line.indexOf(':'); colon > 0) {
            const auto key = line.left(colon);
            const auto value = line.mid(colon + 1).trimmed();
            self.setRawHeader(key, value);
            if (key.compare("Location", Qt::CaseInsensitive) == 0)
                self.setAttribute(QNetworkRequest::RedirectionTargetAttribute, QUrl::fromEncoded(value, QUrl::StrictMode));
        }
        return length;
    }
    void release() {
        poll_.stop();
        if (easy_) {
            if (multi_) curl_multi_remove_handle(multi_, easy_);
            curl_easy_cleanup(easy_);
            easy_ = nullptr;
        }
        if (multi_) { curl_multi_cleanup(multi_); multi_ = nullptr; }
        curl_slist_free_all(headers_);
        headers_ = nullptr;
    }
    bool start() {
        static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (initialized != CURLE_OK || !url().isValid() || url().host().isEmpty() || !url().userInfo().isEmpty() ||
            (url().scheme() != "https" && url().scheme() != "http")) return false;
        multi_ = curl_multi_init();
        easy_ = curl_easy_init();
        if (!easy_ || !multi_) return false;
        const auto set = [this](CURLoption option, auto value) {
            return curl_easy_setopt(easy_, option, value) == CURLE_OK;
        };
        const auto timeoutSeconds = request().transferTimeout() > 0 ? std::clamp(request().transferTimeout() / 1000, 1, 120) : 15;
        if (!set(CURLOPT_URL, url().toEncoded().constData()) || !set(CURLOPT_NOSIGNAL, 1L) ||
            !set(CURLOPT_FOLLOWLOCATION, 0L) || !set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) ||
            !set(CURLOPT_CONNECTTIMEOUT, static_cast<long>(timeoutSeconds)) ||
            !set(CURLOPT_LOW_SPEED_LIMIT, 1L) || !set(CURLOPT_LOW_SPEED_TIME, static_cast<long>(timeoutSeconds)) ||
            !set(CURLOPT_WRITEFUNCTION, &receive) || !set(CURLOPT_WRITEDATA, this) ||
            !set(CURLOPT_HEADERFUNCTION, &headerLine) || !set(CURLOPT_HEADERDATA, this) ||
            !set(CURLOPT_PROXY, route_ ? route_->endpoint.uri().c_str() : "") || !set(CURLOPT_NOPROXY, "")) return false;
        if (route_ && !route_->username.empty()) {
            const auto bytes = route_->password.bytes();
            QByteArray secret(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
            const bool ok = set(CURLOPT_PROXYUSERNAME, route_->username.c_str()) &&
                set(CURLOPT_PROXYPASSWORD, secret.constData());
            secret.fill(0);
            if (!ok) return false;
        }
#ifdef MB2_DESKTOP_TEST
        const auto ca = qgetenv("MB2_TEST_PROXY_CA");
        if (!ca.isEmpty() && (!set(CURLOPT_CAINFO, ca.constData()) || !set(CURLOPT_PROXY_CAINFO, ca.constData()))) return false;
#endif
        for (const auto& key : request().rawHeaderList()) {
            if (redirects_ && key.compare("User-Agent", Qt::CaseInsensitive) != 0) continue;
            const auto line = key + ": " + request().rawHeader(key);
            auto* next = curl_slist_append(headers_, line.constData());
            if (!next) return false;
            headers_ = next;
        }
        if (!set(CURLOPT_HTTPHEADER, headers_)) return false;
        if (operation() == Manager::HeadOperation && !set(CURLOPT_NOBODY, 1L)) return false;
        if (operation() == Manager::PostOperation && (!set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(upload_.size())) ||
            !set(CURLOPT_POSTFIELDS, upload_.constData()))) return false;
        if (curl_multi_add_handle(multi_, easy_) != CURLM_OK) return false;
        poll_.start(8);
        return true;
    }
    void finish(NetworkError code) {
        if (isFinished()) return;
        release();
        upload_.fill(0);
        setFinished(true);
        if (code != NoError) {
            setError(code, QStringLiteral("HTTP transport error"));
            emit errorOccurred(code);
        }
        emit finished();
    }
    void poll() {
        if (running_ || isFinished()) return;
        int active = 0;
        running_ = true;
        const auto result = curl_multi_perform(multi_, &active);
        running_ = false;
        if (cancelled_) return finish(OperationCanceledError);
        if (result != CURLM_OK) return finish(UnknownNetworkError);
        if (active) return;
        int remaining = 0;
        auto* message = curl_multi_info_read(multi_, &remaining);
        if (!message || message->msg != CURLMSG_DONE || message->data.result != CURLE_OK)
            return finish(UnknownNetworkError);
        if (status_ >= 300 && status_ < 400 &&
            request().attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() == QNetworkRequest::UserVerifiedRedirectPolicy) {
            const auto target = attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            if (!target.isValid() || target.isEmpty() || ++redirects_ > request().maximumRedirectsAllowed() ||
                operation() == Manager::PostOperation) return finish(ProtocolFailure);
            release();
            approved_ = false;
            const auto next = url().resolved(target);
            emit redirected(next);
            if (isFinished()) return;
            if (!approved_) return finish(ProtocolFailure);
            setUrl(next);
            if (!start()) finish(UnknownNetworkError);
            return;
        }
        finish(status_ >= 400 ? ContentAccessDenied : NoError);
    }
    qint64 readData(char* data, qint64 maximum) override {
        const auto length = std::min<qint64>(maximum, pending_.size());
        if (!length) return isFinished() ? -1 : 0;
        std::memcpy(data, pending_.constData(), static_cast<size_t>(length));
        pending_.remove(0, length);
        return length;
    }
public:
    Reply(QObject* owner, const QNetworkRequest& req, Manager::Operation method, QByteArray body,
          mega_service::detail::Traffic traffic = mega_service::detail::Traffic::misc)
        : QNetworkReply(owner), route_(mega_service::detail::proxyFor(traffic)), upload_(std::move(body)) {
        setRequest(req);
        setUrl(req.url());
        setOperation(method);
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        connect(&poll_, &QTimer::timeout, this, &Reply::poll);
        connect(this, &QNetworkReply::redirectAllowed, this, [this] { approved_ = true; });
        QTimer::singleShot(0, this, [this] { if (!isFinished() && !start()) finish(UnknownNetworkError); });
    }
    ~Reply() override { release(); upload_.fill(0); }
    qint64 bytesAvailable() const override { return pending_.size() + QNetworkReply::bytesAvailable(); }
    void abort() override {
        cancelled_ = true;
        if (!running_) finish(OperationCanceledError);
    }
};
}
QNetworkReply* MiscNetwork::get(const QNetworkRequest& req) {
    return new Reply(this, req, QNetworkAccessManager::GetOperation, {});
}
QNetworkReply* MiscNetwork::downloadHead(const QNetworkRequest& req) {
    return new Reply(this, req, QNetworkAccessManager::HeadOperation, {}, mega_service::detail::Traffic::download);
}
QNetworkReply* MiscNetwork::head(const QNetworkRequest& req) {
    return new Reply(this, req, QNetworkAccessManager::HeadOperation, {});
}
QNetworkReply* MiscNetwork::post(const QNetworkRequest& req, const QByteArray& data) {
    return new Reply(this, req, QNetworkAccessManager::PostOperation, data);
}
bool MiscNetwork::proxied() const {
    return bool(mega_service::detail::proxyFor(mega_service::detail::Traffic::misc));
}
}
