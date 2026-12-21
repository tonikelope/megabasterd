#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QThreadPool>
#include <QUrl>
#include <array>

namespace mb2::desktop {

class Automation final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    Q_PROPERTY(bool pending READ pending NOTIFY pendingChanged)
public:
    enum Event { Quota, Downloads, Uploads, Transfers, Checks, Search, Count };
    Q_ENUM(Event)
    enum class Activity { Unavailable, Saving, Saved, SaveFailed, Deferred, Busy, Cooldown,
                          Launch, Test, Success, Failure };
    Q_ENUM(Activity)
    enum class Recovery { Disabled, Busy, Cooldown, Started, LaunchFailed, TimedOut, Failed, Succeeded,
                          Stale, Checking, Offline, Reachable, Deferred, Automatic, Manual, Saved, SaveFailed, Restored };
    Q_ENUM(Recovery)
    explicit Automation(const QString& profile);
    ~Automation() override;
    bool ready() const { return ready_; }
    bool pending() const { return !ready_ || pending_ > 0; }
    Q_INVOKABLE QString value(int event) const;
    Q_INVOKABLE bool enabled(int event) const;
    Q_INVOKABLE bool valid(int event, const QString& text) const;
    Q_INVOKABLE QString program(const QUrl& file) const;
    Q_INVOKABLE void save(int event, const QString& text, bool enable);
    Q_INVOKABLE void test(int event, const QString& text);
    Q_INVOKABLE void drained(bool downloads, bool uploads, bool idle, bool clean);
    Q_INVOKABLE void checksFinished() { trigger(Checks); }
    Q_INVOKABLE void searchFinished() { trigger(Search); }
    void quotaReached(quint64 incident = 0) { trigger(Quota, incident); }
    void completed(bool upload);
    void cancelDeferredQuota(quint64 incident) {
        auto& action = actions_[Quota];
        if (action.incident == incident) action.deferred = false;
    }
#ifdef MB2_DESKTOP_TEST
    int quotaTimeoutMs = 300000;
#else
    static constexpr int quotaTimeoutMs = 300000;
#endif
signals:
    void recovery(Recovery event, quint64 incident, int detail = 0);
    void quotaCommandSucceeded(quint64 incident);
    void activity(Event event, Activity state);
    void readyChanged();
    void pendingChanged();
    void saved(int event, bool ok);
    void executed(int event, bool ok, bool manual);
private:
    struct Action {
        QString text;
        QByteArray id;
        bool active{}, saving{}, running{}, deferred{};
        quint64 incident{};
        QElapsedTimer cooldown;
    };
    void trigger(Event event, quint64 incident = 0);
    void launch(int event, const QString& text, bool manual, quint64 incident = 0);
    void dispatched(int event, bool ok, bool manual);
    QString profile_;
    std::array<Action, Count> actions_{};
    QThreadPool storage_;
    bool monitoringQuota_{};
    int pending_{};
    bool ready_{}, downloaded_{}, uploaded_{}, any_{};
};

} // namespace mb2::desktop
