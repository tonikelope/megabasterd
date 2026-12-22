#pragma once

#include "account_email.hpp"
#include "mega/mega_account.hpp"

namespace mb2::desktop {

// Verify both new logins and restored sessions before letting an SDK client
// replace a local snapshot or supply Cloud Drive nodes to the download queue.
template<class Session>
mega_service::AccountResult loadAccount(Session& session, const QByteArray& key, quint64 expected,
                                        core::StopToken stop)
{
    using mega_service::AccountStatus;
    const auto identity = session.identity();
    if (stop.stop_requested()) return {AccountStatus::cancelled};
    if (!identity || identity == ~quint64{}) return {AccountStatus::expiredSession};
    if (expected && expected != identity) return {AccountStatus::identityMismatch};
    const auto result = session.fetchNodes(stop);
    if (result.status != AccountStatus::success) return result;
    if (stop.stop_requested()) return {AccountStatus::cancelled};
    if (identity != session.identity()) return {AccountStatus::identityMismatch};
    auto email = session.accountEmail();
    if (email.empty()) {
        const auto lookup = session.requestOwnEmail(identity, email, stop);
        if (lookup.status != AccountStatus::success) return lookup;
    }
    if (stop.stop_requested()) return {AccountStatus::cancelled};
    const auto address = QString::fromStdString(email);
    if (!validAccountEmail(address)) return {AccountStatus::sdkError};
    if (!matchesSession(key, identity, address, session.identity()))
        return {AccountStatus::identityMismatch};
    return result;
}

template<class Session>
mega_service::AccountResult admitAccount(Session& session, const QByteArray& key, quint64 expected,
                                        core::StopToken stop, bool remember,
                                        std::optional<mega_service::AccountResult>& saved)
{
    using mega_service::AccountStatus;
    const auto identity = session.identity();
    const auto result = loadAccount(session, key, expected, stop);
    if (result.status != AccountStatus::success) return result;
    if (!session.allowPrivateDownloads(identity)) return {AccountStatus::expiredSession};
    if (stop.stop_requested()) return {AccountStatus::cancelled};
    if (remember) {
        const auto id = sessionKey(key);
        saved = session.saveSession({platform::CredentialKind::megaSession,
                                     {id.constData(), static_cast<std::size_t>(id.size())}});
        if (saved->status == AccountStatus::expiredSession) return *saved;
    }
    return result;
}

} // namespace mb2::desktop
