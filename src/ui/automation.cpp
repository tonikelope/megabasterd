#include "http_audit.hpp"
#include "automation.hpp"
#include "platform/credential_store.hpp"

#include <QDir>
#include <QFileInfo>
#include "misc_network.hpp"
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QTimer>
#include <QUuid>
#include <memory>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace mb2::desktop {
namespace {
using namespace platform;
constexpr int cooldownMs = 120000;
constexpr const char* names[] = {"quota", "downloads", "uploads", "transfers", "checks", "search",
                                 "quotaHook", "downloadsHook", "uploadsHook", "transfersCommand",
                                 "checksCommand", "searchCommand"};
static_assert(std::size(names) == Automation::Count);
bool known(int event) { return event >= 0 && event < Automation::Count; }
QString setting(int event) { return QStringLiteral("automation/") + QString::fromLatin1(names[event]); }
auto settings(const QString& profile)
{
    return profile.isEmpty() ? std::make_unique<QSettings>() : std::make_unique<QSettings>(profile, QSettings::IniFormat);
}
CredentialId actionKey(const QByteArray& id)
{
    return {CredentialKind::automation, {id.constData(), static_cast<std::size_t>(id.size())}};
}

// The command is entirely user-supplied. Never interpolate a link, file name,
// error, account or other externally controlled value. Do not start a shell.
bool configureCommand(QProcess& process, const QString& command)
{
    auto args = QFileInfo(command).isFile() ? QStringList{command} : QProcess::splitCommand(command);
    if (args.isEmpty()) return false;
    process.setProgram(args.takeFirst());
    process.setArguments(args);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    return true;
}
} // namespace

Automation::Automation(const QString& profile) : profile_(profile)
{
    storage_.setMaxThreadCount(1);
    storage_.setExpiryTimeout(2000);
    const auto config = settings(profile_);
    bool empty = true;
    for (int i = 0; i < Count; ++i) {
        actions_[i].id = config->value(setting(i)).toByteArray();
        if (!actions_[i].id.isEmpty()) empty = false;
    }
    if (empty) { ready_ = true; return; }
    storage_.start([this] {
        std::array<QString, Count> values;
        std::array<bool, Count> active{};
        [[maybe_unused]] CredentialBatch batch;
        for (int i = 0; i < Count; ++i) {
            if (actions_[i].id.isEmpty()) continue;
            const auto stored = readCredential(actionKey(actions_[i].id));
            const auto bytes = stored.secret.bytes();
            // The protected record binds the event and enable flag to the exact user input.
            if (stored.status != CredentialStatus::success || bytes.size() < 3 || bytes[0] != std::byte(i)) continue;
            auto text = QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()) + 2, qsizetype(bytes.size() - 2));
            if (!valid(i, text)) continue;
            values[i] = std::move(text);
            active[i] = bytes[1] == std::byte{1};
        }
        QMetaObject::invokeMethod(this, [this, values, active] {
            for (int i = 0; i < Count; ++i) {
                actions_[i].text = values[i];
                actions_[i].active = active[i];
            }
            ready_ = true;
            for (int i = 0; i < Count; ++i) {
                auto& action = actions_[i];
                if (!action.id.isEmpty() && action.text.isEmpty()) emit activity(Event(i), Activity::Unavailable);
                if (std::exchange(action.deferred, false)) dispatch(Event(i), action.incident);
            }
            emit readyChanged();
            emit pendingChanged();
        }, Qt::QueuedConnection);
    });
}

Automation::~Automation() { storage_.waitForDone(); }

QString Automation::value(int event) const { return known(event) ? actions_[event].text : QString{}; }
bool Automation::enabled(int event) const { return known(event) && actions_[event].active; }

QString Automation::program(const QUrl& file) const
{
    if (!file.isLocalFile()) return {};
    return u'"' + QDir::toNativeSeparators(file.toLocalFile()) + u'"';
}

bool Automation::valid(int event, const QString& text) const
{
    if (!known(event) || text.trimmed().isEmpty() || text.contains(QChar::Null) || text.contains('\r') ||
        text.contains('\n') || text.toUtf8().size() > qsizetype(maxCredentialBytes - 2)) return false;
    if (command(event)) {
        const auto args = QProcess::splitCommand(text);
        return !(text.count('"') % 2) && !args.isEmpty() && !args.front().trimmed().isEmpty();
    }
    const QUrl url(text, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() && url.port() != 0 &&
           url.userInfo().isEmpty() && !url.hasFragment() &&
           (url.scheme() == "https" || url.scheme() == "http");
}

void Automation::save(int event, const QString& input, bool enable)
{
    const auto text = input.trimmed();
    if (!ready_ || !known(event) || actions_[event].saving ||
        ((enable || !text.isEmpty()) && !valid(event, text))) { emit saved(event, false); return; }
    auto& action = actions_[event];
    action.saving = true;
    ++pending_;
    emit pendingChanged();
    emit activity(Event(event), Activity::Saving);
    const auto id = action.id.isEmpty() ? QUuid::createUuid().toRfc4122().toHex() : action.id;
    storage_.start([this, id, event, text, enable, fresh = action.id.isEmpty()] {
        const auto key = actionKey(id);
        const auto config = settings(profile_);
        bool ok = false;
        if (text.isEmpty()) {
            const auto status = fresh ? CredentialStatus::notFound : eraseCredential(key);
            ok = status == CredentialStatus::success || status == CredentialStatus::notFound;
            if (ok) config->remove(setting(event));
        } else {
            auto bytes = text.toUtf8();
            bytes.prepend(char(enable)).prepend(char(event));
            ok = writeCredential(key, std::as_bytes(std::span(bytes.constData(), std::size_t(bytes.size())))) ==
                 CredentialStatus::success;
            bytes.fill('\0');
            if (ok && fresh) config->setValue(setting(event), id);
        }
        config->sync();
        if (ok && config->status() != QSettings::NoError && fresh) {
            if (!text.isEmpty()) (void)eraseCredential(key);
            ok = false;
        }
        QMetaObject::invokeMethod(this, [this, event, ok, text, id, enable] {
            auto& current = actions_[event];
            current.saving = false;
            if (ok) {
                current.id = text.isEmpty() ? QByteArray{} : id;
                if (current.text != text) current.cooldown.invalidate();
                current.text = text;
                current.active = enable;
            }
            --pending_;
            emit activity(Event(event), ok ? Activity::Saved : Activity::SaveFailed);
            emit saved(event, ok);
            emit pendingChanged();
        }, Qt::QueuedConnection);
    });
}

void Automation::completed(bool upload)
{
    if (upload) uploaded_ = true;
    else downloaded_ = true;
    any_ = true;
}

void Automation::drained(bool downloads, bool uploads, bool idle, bool clean)
{
    if (downloads && std::exchange(downloaded_, false)) trigger(Downloads);
    if (uploads && std::exchange(uploaded_, false)) trigger(Uploads);
    if (idle && std::exchange(any_, false) && clean) trigger(Transfers);
}

void Automation::trigger(Event event, quint64 incident)
{
    dispatch(event, incident);
    dispatch(Event(event + QuotaHook), incident);
}

void Automation::dispatch(Event event, quint64 incident)
{
    auto& action = actions_[event];
    // Loading the protected settings is asynchronous. Coalesce each kind
    // of event until its saved enabled flag and command are available.
    if (!ready_) {
        if (!action.id.isEmpty()) {
            action.deferred = true;
            action.incident = incident;
            emit activity(event, Activity::Deferred);
        }
        return;
    }
    if (!action.active || action.saving || action.running || (event == Quota && monitoringQuota_)) {
        if (action.active) emit activity(event, Activity::Busy);
        if (event == Quota && incident) emit recovery(!action.active ? Recovery::Disabled : Recovery::Busy, incident);
        return;
    }
    if (command(event) || event == QuotaHook) {
        if (action.cooldown.isValid() && action.cooldown.elapsed() < cooldownMs) {
            emit activity(event, Activity::Cooldown);
            if (event == Quota && incident) emit recovery(Recovery::Cooldown, incident, int(cooldownMs - action.cooldown.elapsed()));
            return;
        }
        action.cooldown.start();
    }
    launch(event, action.text, false, incident);
}

void Automation::test(int event, const QString& input)
{
    const auto text = input.trimmed();
    if (!valid(event, text) || actions_[event].running || (event == Quota && monitoringQuota_)) { emit executed(event, false, true); return; }
    launch(event, text, true);
}

void Automation::launch(int event, const QString& text, bool manual, quint64 incident)
{
    actions_[event].running = true;
    emit activity(Event(event), manual ? Activity::Test : Activity::Launch);
    ++pending_;
    emit pendingChanged();
    if (event == Quota && incident && !manual) {
        // Observe completion asynchronously. A long-running script must not
        // block credential storage or keep the application open.
        auto* process = new QProcess;
        if (!configureCommand(*process, text)) {
            delete process;
            emit recovery(Recovery::LaunchFailed, incident);
            dispatched(event, false, false);
            return;
        }
        monitoringQuota_ = true;
        auto* watchdog = new QTimer(process);
        watchdog->setSingleShot(true);
        connect(watchdog, &QTimer::timeout, process, &QProcess::kill);
        connect(process, &QProcess::started, this, [this, incident, watchdog] {
            watchdog->start(quotaTimeoutMs);
            emit recovery(Recovery::Started, incident, watchdog->interval());
            dispatched(Quota, true, false);
        });
        connect(process, &QProcess::errorOccurred, process, [process](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) process->deleteLater();
        });
        connect(process, &QProcess::errorOccurred, this, [this, incident](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            monitoringQuota_ = false;
            emit recovery(Recovery::LaunchFailed, incident);
            dispatched(Quota, false, false);
        });
        connect(process, &QProcess::finished, process, &QObject::deleteLater);
        connect(process, &QProcess::finished, this, [this, incident, watchdog](int code, QProcess::ExitStatus status) {
            monitoringQuota_ = false;
            // A slow command must not launch again immediately on another 509.
            actions_[Quota].cooldown.start();
            const auto outcome = !watchdog->isActive() ? Recovery::TimedOut :
                status != QProcess::NormalExit || code != 0 ? Recovery::Failed : Recovery::Succeeded;
            watchdog->stop();
            emit recovery(outcome, incident, code);
            if (outcome == Recovery::Succeeded) emit quotaCommandSucceeded(incident);
        });
        process->start();
        return;
    }
    if (command(event)) {
        storage_.start([this, event, text, manual] {
            QProcess process;
            const bool ok = configureCommand(process, text) && process.startDetached();
            QMetaObject::invokeMethod(this, [this, event, ok, manual] { dispatched(event, ok, manual); },
                                      Qt::QueuedConnection);
        });
        return;
    }
    // One isolated GET, no account data, redirects, cookies or automatic retries.
    auto* manager = new MiscNetwork(this);
    QNetworkRequest request{QUrl(text, QUrl::StrictMode)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    auto* reply = manager->get(request);
    mb2::audit::monitor(reply, mb2::audit::Service::automation);
    reply->setReadBufferSize(8192);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] { reply->readAll(); });
    QTimer::singleShot(15000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, manager, reply, event, manual] {
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = reply->error() == QNetworkReply::NoError && http >= 200 && http < 300;
        manager->deleteLater();
        dispatched(event, ok, manual);
    });
}

void Automation::dispatched(int event, bool ok, bool manual)
{
    actions_[event].running = false;
    --pending_;
    emit pendingChanged();
    emit activity(Event(event), ok ? Activity::Success : Activity::Failure);
    emit executed(event, ok, manual);
}
} // namespace mb2::desktop
