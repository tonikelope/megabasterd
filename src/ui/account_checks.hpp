#pragma once
#include "account_cache.hpp"
#include "session_check.hpp"
#include <QScopeGuard>

#include <QAbstractListModel>
#include <QPointer>
#include <QStringList>
#include <QThreadPool>
#include <QVariantList>
#include <functional>

namespace mb2::desktop {
class AccountController;
enum class AccountCheckState { waiting, running, updated, signIn, busy, error, stopped, expired, changed, cleared, cleanupFailed, different,
                       verification, timeout, loginFailed, vault };

// A scope is a snapshot of the marked rows or the current filter. Store only
// summaries here. At most one extra SDK client and one working tree are needed.
class AccountChecks final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool stopping READ stopping NOTIFY changed)
    Q_PROPERTY(bool finished READ finished NOTIFY changed)
    Q_PROPERTY(bool successful READ successful NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    Q_PROPERTY(int pending READ pending NOTIFY changed)
    Q_PROPERTY(int done READ done NOTIFY changed)
    Q_PROPERTY(int expired READ expired NOTIFY changed)
    Q_PROPERTY(bool cleaning READ cleaning NOTIFY changed)
    Q_PROPERTY(int updated READ updated NOTIFY changed)
    Q_PROPERTY(QString freeSpace READ freeSpace NOTIFY changed)
    Q_PROPERTY(QStringList resultGroups READ resultGroups NOTIFY changed)
    Q_PROPERTY(int selectedGroup READ selectedGroup WRITE setSelectedGroup NOTIFY changed)
public:
    explicit AccountChecks(AccountController& owner);
    ~AccountChecks() override;
    enum Role { Email = Qt::UserRole + 1, Status, Space, Active, NeedsAttention, Detail };
    QHash<int, QByteArray> roleNames() const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Q_INVOKABLE bool prepare(const QVariantList& sessions);
    Q_INVOKABLE void start(bool onlyNew);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void reset();
    Q_INVOKABLE void clearExpired();
    Q_INVOKABLE QObject* accountAt(int index) const;
    Q_INVOKABLE void copyReport() const;
    Q_INVOKABLE void requestExit() { if (successful()) emit exitRequested(); }
    int expired() const;
    bool cleaning() const { return phase_ == Phase::cleaning; }
    bool busy() const { return phase_ == Phase::running || cleaning(); }
    bool stopping() const { return busy() && stop_.stop_requested(); }
    bool finished() const { return phase_ == Phase::finished; }
    bool successful() const { return finished() && !stop_.stop_requested() && updated_ == total() && total(); }
    int total() const { return static_cast<int>(rows_.size()); }
    int pending() const { return pending_; }
    int done() const { return done_; }
    int updated() const { return updated_; }
    QString freeSpace() const;
    QString report() const;
    QStringList resultGroups() const;
    int selectedGroup() const { return selectedGroup_; }
    void setSelectedGroup(int group);
    static QString stateText(AccountCheckState state);
signals:
    void changed();
    void completed();
    void reviewFinished();
    void exitRequested();
private:
    enum class Phase { idle, ready, running, finished, cleaning };
    using State = AccountCheckState;
    struct Reply {
        State state;
        std::optional<cache::Summary> summary{};
        QByteArray rejectedSession{};
        cache::Location temporary{};
        int sdkError = 0;
    };
    struct Row {
        QPointer<AccountController> account;
        QString email;
        std::uint64_t revision;
        bool pending;
        State state = State::waiting;
        std::optional<cache::Summary> summary{};
        QByteArray rejectedSession{};
        int sdkError = 0;
    };
    void advance();
    void accept(Reply reply);
    void finish();
    static bool needsAttention(const Row& row);
    static QString status(const Row& row) { return stateText(row.state); }
    static QByteArray fingerprint(std::span<const std::byte> bytes);
    static QString stats(const Row& row);
    // Capture one account on the UI thread, not a second list of credentials.
    struct Check {
        QString email;
        quint64 expected;
        cache::Location location;
        std::shared_ptr<const platform::Secret> password;
        bool active;
        template<class Session> Reply run(Session& session, core::StopToken stop) const;
    };
    AccountController& owner_;
    QList<Row> rows_;
    // Groups are contiguous ranges of the final result set. Display, account
    // navigation and export use the same range, including after session cleanup.
    struct Range { int start, count; };
    QList<Range> groups_;
    int selectedGroup_ = 0;
    Range visibleRows() const;
    void groupResults();
    Phase phase_ = Phase::idle;
    core::StopSource stop_;
    int pending_ = 0, done_ = 0, updated_ = 0;
    qint64 free_ = 0;
    QThreadPool pool_;
    QMetaObject::Connection completion_;
#ifdef MB2_DESKTOP_TEST
    friend struct AccountTest;
    std::function<Reply(const Check&, core::StopToken)> fixture_;
#endif
};

template<class Session>
AccountChecks::Reply AccountChecks::Check::run(Session& session, core::StopToken stop) const
{
    using mega_service::AccountStatus;
    using platform::CredentialStatus;
    if (active || stop.stop_requested()) return {State::stopped};
    const auto key = accountKey(email);
    const auto failure = [](const mega_service::AccountResult& result, State fallback = State::error) -> Reply {
        switch (result.status) {
        case AccountStatus::sdkError: return {fallback, {}, {}, {}, result.sdkError};
        case AccountStatus::credentialFailure: return {State::vault};
        case AccountStatus::cancelled: return {State::stopped};
        case AccountStatus::mfaRequired: return {State::verification};
        case AccountStatus::timedOut: return {State::timeout};
        case AccountStatus::identityMismatch: return {State::different};
        case AccountStatus::expiredSession: return {State::signIn};
        default: return {fallback};
        }
    };
    bool restored = false;
    if (location.persistent()) {
        const auto id = sessionKey(key);
        auto saved = platform::readCredential({platform::CredentialKind::megaSession,
            {id.constData(), static_cast<std::size_t>(id.size())}});
        if (stop.stop_requested()) return {State::stopped};
        if (saved.status == CredentialStatus::success) {
            const auto result = session.fastLogin(saved.secret.bytes(), stop);
            // Only a missing or explicitly expired token allows a fresh login.
            // Never retry an identity, transport, vault or MFA failure with a password.
            if (result.status == AccountStatus::expiredSession) {
                if (!password) return {State::expired, {}, fingerprint(saved.secret.bytes())};
            } else if (result.status != AccountStatus::success) {
                return failure(result);
            } else {
                restored = true;
            }
        } else if (saved.status != CredentialStatus::notFound) {
            return {State::vault};
        }
    }
    if (!restored) {
        if (stop.stop_requested()) return {State::stopped};
        if (!password || password->bytes().empty()) return {State::signIn};
        const auto bytes = password->bytes();
        const auto result = session.login(email.toStdString(),
            {reinterpret_cast<const char*>(bytes.data()), bytes.size()}, {}, stop);
        if (result.status != AccountStatus::success) return failure(result, State::loginFailed);
    }
    // A one-shot password login owns its remote session. Never revoke a reused session.
    const auto cleanup = qScopeGuard([&] {
        if (!restored) session.endTemporarySession();
    });
    const auto load = loadAccount(session, key, expected, stop);
    if (load.status != AccountStatus::success) return failure(load);
    const auto space = session.storage(stop);
    if (space.result.status != AccountStatus::success) return failure(space.result);
    if (space.identity != session.identity()) return {State::different};
    if (stop.stop_requested()) return {State::stopped};
    const auto tree = session.snapshot(stop);
    if (!tree || stop.stop_requested()) return {State::error};
    Reply reply{State::error};
    if (location.persistent()) {
        reply.summary = location.replace(space, *tree, stop);
    } else {
        reply.temporary = cache::Location::temporary(space, *tree, stop);
        if (reply.temporary.memory) reply.summary = reply.temporary.read();
    }
    if (reply.summary) reply.state = State::updated;
    return reply;
}
} // namespace mb2::desktop
