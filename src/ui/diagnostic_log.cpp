#include "diagnostic_log.hpp"
#include "proxy_controller.hpp"
#include <curl/curl.h>
#include "link_clipboard.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QMetaEnum>
#include <QSaveFile>

namespace mb2::desktop {

DiagnosticLog::DiagnosticLog() {
    setSourceModel(&current_);
    setFilterCaseSensitivity(Qt::CaseInsensitive);
    batch_.setSingleShot(true);
    batch_.setInterval(160);
    connect(&batch_, &QTimer::timeout, this, &DiagnosticLog::flush);
}

DiagnosticLog::~DiagnosticLog() {
    io_.waitForDone();
    setSourceModel(nullptr);
}

void DiagnosticLog::setRecording(bool enabled) {
    if (enabled == recording_) return;
    if (!enabled) append(QStringLiteral("log stop"));
    recording_ = enabled;
    if (enabled) append(QStringLiteral("log start / MegaBasterd2 / ") + QCoreApplication::applicationVersion());
    flush();
    emit recordingChanged();
}

void DiagnosticLog::append(const QString& line) {
    const auto now = QDateTime::currentDateTime();
    pending_.append(now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODateWithMs) + u' ' + line);
    if (pending_.size() == limit) flush();
    else if (!batch_.isActive()) batch_.start();
}

void DiagnosticLog::flush() {
    batch_.stop();
    if (pending_.empty()) return;
    const auto count = static_cast<int>(pending_.size());
    const auto excess = current_.rowCount() + count - limit;
    if (excess > 0) current_.removeRows(0, excess);
    const auto first = current_.rowCount();
    current_.insertRows(first, count);
    for (int i = 0; i < count; ++i) current_.setData(current_.index(first + i), pending_.at(i));
    pending_.clear();
}

void DiagnosticLog::download(int origin, int state, int slotsCount, bool proxy) {
    if (!recording_) return;
    constexpr const char* names[]{"unknown", "MEGA", "MegaCrypter", "folder", "selection"};
    constexpr const char* states[]{"queued", "locked", "running", "cancelling", "complete", "cancelled", "failed"};
    if (origin < 0 || origin >= 5 || state < 0 || state >= 7) return;
    append(QStringLiteral("download %1 %2 slots=%3 SmartProxy=%4")
               .arg(names[origin], states[state]).arg(slotsCount).arg(proxy ? "on" : "off"));
}

void DiagnosticLog::observeProxyTests(ProxyController& proxies)
{
    connect(&proxies, &ProxyController::testStarted, this, [this](int count, int concurrency, int seconds) {
        setRecording(true);
        append(QStringLiteral("SmartProxy test started proxies=%1 parallel=%2 timeout=%3s")
               .arg(count).arg(concurrency).arg(seconds));
    });
    connect(&proxies, &ProxyController::testEvent, this, &DiagnosticLog::proxyTest);
}

void DiagnosticLog::proxyTest(const ProxyTestTrace& t)
{
    if (!recording_) return;
    using Protocol = smartproxy::ProxyProtocol;
    using State = ProxyTestTrace::State;
    using Result = smartproxy::RouteOutcome;
    const auto protocol = [&] {
        switch (t.protocol) {
        case Protocol::httpConnect: return "HTTP";
        case Protocol::httpsConnect: return "HTTPS";
        case Protocol::socks5: return "SOCKS5";
        case Protocol::socks5RemoteDns: return "SOCKS5h";
        case Protocol::socks4RemoteDns: return "SOCKS4a";
        }
        return "unknown";
    };
    const auto status = [&] {
        switch (t.state) {
        case State::started: return "started";
        case State::unsupported: return "skipped: unsupported route";
        case State::blocked: return "skipped: blocked";
        case State::quota: return "skipped: quota wait";
        case State::cancelled: return "cancelled";
        case State::unavailable: return "skipped: credentials or setup unavailable";
        case State::stale: return "ignored: route changed";
        case State::finished: break;
        }
        if (t.first.curl == 28 || t.storage.curl == 28) return "timeout";
        switch (t.outcome) {
        case Result::completed: return t.download ? "passed SHA-256 OK" : "passed HTTPS only";
        case Result::proxyConnectionFailed: return "connection failed";
        case Result::proxyUnavailable: return "proxy unavailable";
        case Result::proxyAuthenticationRejected: return "proxy authentication rejected";
        case Result::originRateLimited: return "rate limited";
        case Result::originQuotaExceeded: return "quota exceeded";
        case Result::originTlsRejected: return "TLS rejected";
        case Result::originIntegrityFailed: return "size or SHA-256 mismatch";
        case Result::originRequestFailed: return "invalid service response";
        case Result::cancelled: return "cancelled";
        }
        return "unknown";
    };
    auto line = QStringLiteral("SmartProxy test #%1 %2 %3 timeout=%4s %5")
        .arg(t.ordinal).arg(protocol(), t.download ? "download" : "HEAD").arg(t.timeout).arg(status());
    const auto describe = [&](const char* stage, const ProxyTestTrace::Request& r) {
        if (!r.performed) return;
        line += QStringLiteral(" / %1 CONNECT=%2 HTTP=%3 curl=%4 bytes=%5 ms=%6")
            .arg(stage).arg(r.tunnel).arg(r.http).arg(r.curl).arg(r.bytes).arg(r.elapsedMs);
        if (r.proxyError) line += QStringLiteral(" proxyError=%1").arg(r.proxyError);
        // Static libcurl descriptions never include the server's reply or endpoint.
        if (r.curl) line += QStringLiteral(" (%1)").arg(curl_easy_strerror(static_cast<CURLcode>(r.curl)));
    };
    describe(t.download ? "API" : "HEAD", t.first);
    if (t.apiError) line += QStringLiteral(" MEGA=%1").arg(t.apiError);
    describe("GET", t.storage);
    if (t.first.performed || t.elapsedMs) line += QStringLiteral(" / total=%1ms").arg(t.elapsedMs);
    append(line);
}

void DiagnosticLog::network(unsigned task, mega_service::DownloadEvent e) {
    if (!recording_) return;
    using Phase = mega_service::DownloadEvent::Phase;
    const auto tag = task ? QStringLiteral("#%1 ").arg(task) : QStringLiteral("streaming ");
    switch (e.phase) {
    case Phase::catalog:
        append(tag + QStringLiteral("SmartProxy eligible=%1/%2 cooling=%3").arg(e.eligible).arg(e.count).arg(e.cooling));
        return;
    case Phase::concurrency:
        append(tag + QStringLiteral("slots=%1").arg(e.count));
        return;
    case Phase::unavailable:
        append(tag + QStringLiteral("slot=%1 no available proxy").arg(e.worker));
        return;
    case Phase::reassign:
        append(tag + QStringLiteral("slot=%1 released / remaining slots=%2").arg(e.worker).arg(e.count));
        return;
    default: break;
    }
    const auto stage = e.phase == Phase::info ? QStringLiteral("MegaCrypter info") :
        e.phase == Phase::resolve ? QStringLiteral("MegaCrypter dl") :
        e.phase == Phase::route ? QStringLiteral("slot=%1 proxy=%2 CONNECT=%3").arg(e.worker).arg(e.ordinal).arg(e.tunnel) :
        QStringLiteral("data slot=%1").arg(e.worker);
    const auto cause = e.tunnel == 407 ? "proxy authentication" :
        e.tunnel && e.tunnel != 200 ? "tunnel rejected" :
        e.http == 509 && e.phase == Phase::route && e.blockedMs > 0 ? "SmartProxy exit quota, select another eligible route" :
        e.http == 429 || e.http == 509 ? "service wait" :
        e.slow ? "slow range" : e.curl == 28 ? "timeout" : e.curl == 5 ? "proxy DNS" : e.curl == 6 ? "DNS" :
        e.curl == 7 ? "connection failed" : e.curl == 60 || e.curl == 35 ? "TLS" :
        e.curl == 18 ? "incomplete" : e.curl == 56 ? "receive failed" :
        e.curl == 52 ? "empty response" : e.curl == 55 ? "send failed" :
        e.curl == 92 ? "HTTP/2 stream failed" : e.curl == 42 ? "interrupted" : "";
    auto line = tag + stage + QStringLiteral(" HTTP=%1 curl=%2 %3ms").arg(e.http).arg(e.curl).arg(e.elapsedMs);
    if (*cause) line += QStringLiteral(" ") + QString::fromLatin1(cause);
    if (e.request) line += QStringLiteral(" request=%1").arg(e.request);
    if (e.start >= 0 && e.size)
        line += QStringLiteral(" offset=%1 bytes=%2").arg(e.start).arg(e.size);
    if (e.blockedMs == -1) line += QStringLiteral(" proxy suspended (HTTP 407)");
    else if (e.blockedMs > 0) line += QStringLiteral(" proxy blocked=%1ms").arg(e.blockedMs);
    append(line);
}

void DiagnosticLog::result(int status, int error, int service) {
    if (recording_) append(QStringLiteral("download status=%1 sdk=%2 service=%3").arg(status).arg(error).arg(service));
}

void DiagnosticLog::reconnect(unsigned task, int idleMinutes) {
    if (recording_) append(QStringLiteral("#%1 reconnect idleMinutes=%2").arg(task).arg(idleMinutes));
}

void DiagnosticLog::quotaSwitch(unsigned task, bool direct) {
    if (recording_) append(QStringLiteral("#%1 SmartProxy HTTP=509 ").arg(task) +
        (direct ? QStringLiteral("direct quota exhausted, switching to proxy catalog")
                : QStringLiteral("exit quota exhausted, retrying via proxy catalog")));
}

void DiagnosticLog::automation(Automation::Event event, Automation::Activity state) {
    if (!recording_) return;
    const auto name = QMetaEnum::fromType<Automation::Event>().valueToKey(static_cast<int>(event));
    const auto phase = QMetaEnum::fromType<Automation::Activity>().valueToKey(static_cast<int>(state));
    append(QStringLiteral("automation %1 %2").arg(QString::fromLatin1(name), QString::fromLatin1(phase)));
}

void DiagnosticLog::recovery(Automation::Recovery event, quint64 incident, int detail) {
    if (!recording_) return;
    using R = Automation::Recovery;
    const auto name = QMetaEnum::fromType<R>().valueToKey(static_cast<int>(event));
    auto line = QStringLiteral("direct quota incident=%1 %2").arg(incident).arg(QString::fromLatin1(name));
    if (event == R::Started) line += QStringLiteral(" timeoutMs=%1").arg(detail);
    if (event == R::Cooldown) line += QStringLiteral(" remainingMs=%1").arg(detail);
    if (event == R::Failed || event == R::Succeeded) line += QStringLiteral(" exit=%1").arg(detail);
    if (event == R::Checking) line += QStringLiteral(" attempt=%1").arg(detail);
    if (event == R::Offline || event == R::Reachable) line += QStringLiteral(" HTTP=%1").arg(detail);
    append(line);
}

void DiagnosticLog::limits(int status, int seconds, bool providerApi) {
    if (recording_) append(QStringLiteral("wait HTTP=%1 seconds=%2").arg(status).arg(seconds) +
                           (providerApi ? QStringLiteral(" MegaCrypter API") : QString{}));
}

void DiagnosticLog::uploadActivity(mega_service::UploadEvent event) {
    if (!recording_) return;
    using Phase = mega_service::UploadEvent::Phase;
    const auto phase = event.phase == Phase::temporaryError ? "temporaryError" :
        event.phase == Phase::stalled ? "stalled" : event.phase == Phase::resumed ? "resumed" : "firstProgress";
    append(QStringLiteral("upload %1 sdk=%2 elapsedMs=%3").arg(QString::fromLatin1(phase)).arg(event.error).arg(event.elapsedMs));
}

void DiagnosticLog::upload(bool complete, bool cancelled, int connections, bool linked) {
    if (recording_) append(QStringLiteral("upload %1 slots=%2 publicLink=%3")
        .arg(complete ? "complete" : cancelled ? "cancelled" : "failed").arg(connections).arg(linked ? "yes" : "no"));
}

void DiagnosticLog::account(int action, int status, int error) {
    if (!recording_) return;
    constexpr const char* names[]{"signIn", "restore", "save", "refresh", "loadMore", "browse", "storage",
                                  "editNode", "links", "upload", "signOut"};
    if (action < 0 || action >= 11) return;
    append(QStringLiteral("account %1 status=%2 sdk=%3").arg(names[action]).arg(status).arg(error));
}

void DiagnosticLog::uploadRecoveryFailure(bool plan)
{
    if (recording_) append(plan ? QStringLiteral("upload preparation recovery failed reason=missing_changed_or_unreadable")
                                : QStringLiteral("upload recovery failed reason=source_changed"));
}

void DiagnosticLog::fileFailure(persistence::FileAction action, persistence::FileStatus status, int count)
{
    using namespace persistence;
    if (!recording_ || action == FileAction::none) return;
    QString reason;
    switch (status) {
    case FileStatus::mismatch: reason = "sha1_failed_all_kept"; break;
    case FileStatus::missing: reason = "missing_or_changed_parts"; break;
    case FileStatus::exists: reason = "destination_exists"; break;
    case FileStatus::cleanupIncomplete: reason = "cleanup_incomplete"; break;
    case FileStatus::invalid: reason = "invalid_input_or_io"; break;
    default: return;
    }
    const auto kind = action == FileAction::split ? "split" : action == FileAction::merge ? "merge" : "auto_merge";
    append(QStringLiteral("file %1 failed reason=%2 files=%3").arg(QString::fromLatin1(kind), reason).arg(count));
}

void DiagnosticLog::language(int index) {
    if (recording_) append(QStringLiteral("desktop language=%1").arg(index));
}

void DiagnosticLog::search(const QString& text) {
    setFilterFixedString(text.trimmed());
}

void DiagnosticLog::clearLog() {
    if (reading()) return;
    batch_.stop();
    pending_.clear();
    current_.setStringList({});
}

QString DiagnosticLog::selection() const {
    QStringList rows;
    for (int row = 0; row < rowCount(); ++row) rows.append(index(row, 0).data().toString());
    return rows.join(u'\n');
}

void DiagnosticLog::copyRows(int row) {
    flush();
    const auto text = row < 0 ? selection() : index(row, 0).data().toString();
    if (!text.isEmpty()) AppClipboard::copy(text);
}

void DiagnosticLog::live() {
    if (!reading()) return;
    setSourceModel(&current_);
    loaded_.setStringList({});
    emit viewChanged();
}

void DiagnosticLog::file(const QUrl& url, bool save) {
    if (busy_) return;
    flush();
    const auto path = url.toLocalFile();
    if (!url.isLocalFile() || !url.host().isEmpty() || path.isEmpty() || (save && rowCount() == 0)) {
        emit fileDone(false);
        return;
    }
    busy_ = true;
    emit busyChanged();
    io_.start([this, path, save, bytes = save ? selection().toUtf8() : QByteArray{}] {
        bool ok = false;
        QStringList rows;
        if (save) {
            QSaveFile out(path);
            ok = out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit();
        } else {
            QFile in(path);
            constexpr auto maxSize = limit * (512 * 3 + 2); // UTF-8 plus CRLF
            if (in.open(QIODevice::ReadOnly) && in.size() > 0 && in.size() <= maxSize) {
                const auto data = in.read(maxSize + 1);
                if (in.error() == QFile::NoError && data.size() <= maxSize && data.isValidUtf8() &&
                    !data.contains('\0') && data.count('\n') <= limit) {
                    rows = QString::fromUtf8(data).replace("\r\n", "\n").split(u'\n', Qt::SkipEmptyParts);
                    ok = !rows.isEmpty() && rows.size() <= limit;
                    for (const auto& line : rows) {
                        const auto end = line.indexOf(u' ');
                        if (line.size() > 512 || (end != 24 && end != 29) ||
                            !QDateTime::fromString(line.left(end), Qt::ISODateWithMs).isValid()) {
                            ok = false;
                            break;
                        }
                    }
                }
            }
        }
        QMetaObject::invokeMethod(this, [this, ok, save, rows = std::move(rows)] {
            if (ok && !save) {
                loaded_.setStringList(rows);
                setSourceModel(&loaded_);
                emit viewChanged();
            }
            busy_ = false;
            emit busyChanged();
            emit fileDone(ok);
        }, Qt::QueuedConnection);
    });
}
} // namespace mb2::desktop

void mb2::desktop::DiagnosticLog::service(int service, int action, int code, bool finished) {
    if (!recording_) return;
    static const QStringList names{"SDK", "MegaCrypter", "GitHub", "mail.tm", "SmartProxy feeds", "DLC", "Automation"};
    append(names.value(service) + (finished ? QStringLiteral(" response op=%1 status=%2").arg(action).arg(code)
                                            : QStringLiteral(" request op=%1").arg(action)));
}

void mb2::desktop::DiagnosticLog::streaming(int method, int status, qint64 start, qint64 end, qint64 bytes) {
    if (!recording_) return;
    append(QStringLiteral("Streaming %1 %2 range=%3-%4 bytes=%5")
        .arg(method == 1 ? "GET" : method == 2 ? "HEAD" : "OTHER")
        .arg(status ? QStringLiteral("response HTTP %1").arg(status) : QStringLiteral("request"))
        .arg(start).arg(end).arg(bytes));
}
