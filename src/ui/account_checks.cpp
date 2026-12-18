#include "account_checks.hpp"
#include "account_controller.hpp"
#include "desktop_preferences.hpp"
#include "session_check.hpp"
#include "platform/session_cleanup.hpp"
#include "upload_queue.hpp"

#include "link_clipboard.hpp"
#include <QCoreApplication>
#include <QLocale>
#include <QTemporaryDir>
#include <algorithm>
#include <limits>

namespace mb2::desktop {
using mega_service::AccountStatus;

AccountChecks::AccountChecks(AccountController& owner) : owner_(owner)
{
    pool_.setMaxThreadCount(1);
    pool_.setExpiryTimeout(2000);
}

AccountChecks::~AccountChecks()
{
    disconnect(completion_);
    stop_.request_stop();
    pool_.waitForDone();
}

QHash<int, QByteArray> AccountChecks::roleNames() const
{
    return {{Email, "accountEmail"}, {Status, "checkStatus"}, {Space, "spaceText"},
            {Active, "checking"}, {NeedsAttention, "needsAttention"}, {Detail, "statistics"}};
}

AccountChecks::Range AccountChecks::visibleRows() const
{
    return selectedGroup_ ? groups_.at(selectedGroup_ - 1) : Range{0, total()};
}

int AccountChecks::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : visibleRows().count;
}

QStringList AccountChecks::resultGroups() const
{
    if (!finished() || groups_.size() < 2) return {};
    const auto count = [](int n) { return QStringLiteral(" (%1)").arg(n); };
    QStringList labels{tr("All accounts") + count(total())};
    for (const auto& range : groups_) labels << status(rows_.at(range.start)) + count(range.count);
    return labels;
}

void AccountChecks::setSelectedGroup(int group)
{
    if (!finished() || group == selectedGroup_ || group < 0 || group > groups_.size() || groups_.size() < 2) return;
    beginResetModel();
    selectedGroup_ = group;
    endResetModel();
    emit changed();
}

QString AccountChecks::stateText(AccountCheckState state)
{
    switch (state) {
    case State::waiting: return tr("Not checked");
    case State::running: return AccountController::tr("Working with MEGA…");
    case State::updated: return tr("Updated");
    case State::verification: return QCoreApplication::translate("AccountPage", "Verification code");
    case State::timeout: return AccountController::tr("MEGA did not respond in time. Try again.");
    case State::loginFailed: return tr("Could not sign in");
    case State::vault: return AccountController::tr("The system credential store could not complete this action.");
    case State::signIn: return tr("Sign in required");
    case State::expired: return tr("Session expired");
    case State::changed: return tr("Session changed");
    case State::cleared: return tr("Session cleared");
    case State::cleanupFailed: return tr("Could not clear session");
    case State::different: return AccountController::tr("This session belongs to a different MEGA account.");
    case State::busy: return QCoreApplication::translate("AccountList", "Busy");
    case State::error: return tr("Could not update");
    case State::stopped: return QCoreApplication::translate("mb2::desktop::AccountLinks", "Stopped");
    }
    return {};
}

bool AccountChecks::needsAttention(const Row& row)
{
    return row.state != State::waiting && row.state != State::running &&
           row.state != State::updated && row.state != State::stopped;
}

QString AccountChecks::stats(const Row& row)
{
    if (row.sdkError) return QStringLiteral("MEGA SDK %1").arg(row.sdkError);
    if (!row.summary) return {};
    const auto& s = *row.summary;
    const auto sep = QStringLiteral("  /  ");
    return QCoreApplication::translate("AccountList", "Used space") + u' ' + QLocale{}.formattedDataSize(s.used) +
        sep + QCoreApplication::translate("AccountList", "Free space") + u' ' + QLocale{}.formattedDataSize(s.free()) +
        sep + AccountController::tr("Files") + u' ' + QString::number(s.files) +
        sep + AccountController::tr("Folders") + u' ' + QString::number(s.folders) +
        sep + AccountController::tr("Public links") + u' ' + QString::number(s.links);
}

QVariant AccountChecks::data(const QModelIndex& index, int role) const
{
    const auto range = visibleRows();
    if (!index.isValid() || index.row() < 0 || index.row() >= range.count) return {};
    const auto& row = rows_.at(range.start + index.row());
    switch (role) {
    case Email: return row.email;
    case Status: return status(row);
    case Space: return row.summary ? QLocale{}.formattedDataSize(row.summary->free()) : QString{};
    case Active: return row.state == State::running;
    case NeedsAttention: return needsAttention(row);
    case Detail: return stats(row);
    default: return {};
    }
}

QString AccountChecks::freeSpace() const
{
    return updated_ && free_ >= 0 ? QLocale{}.formattedDataSize(free_) : QString{};
}

QObject* AccountChecks::accountAt(int index) const
{
    const auto range = visibleRows();
    if (!finished() || index < 0 || index >= range.count) return nullptr;
    const auto& row = rows_.at(range.start + index);
    return row.account && row.account->accountName() == row.email ? row.account.data() : nullptr;
}

QString AccountChecks::report() const
{
    if (!finished()) return {};
    QStringList lines;
    if (!selectedGroup_) {
        lines << tr("Updated accounts") + u' ' + QString::number(updated_) + QStringLiteral(" / ") + QString::number(total());
        if (!freeSpace().isEmpty())
            lines << QCoreApplication::translate("AccountList", "Total free space") + u' ' + freeSpace();
    }
    const auto range = visibleRows();
    for (const auto& group : groups_) {
        if (selectedGroup_ && group.start != range.start) continue;
        if (!lines.isEmpty()) lines << QString{};
        lines << status(rows_.at(group.start)) + QStringLiteral(" (%1)").arg(group.count);
        for (int i = group.start; i < group.start + group.count; ++i) {
            const auto& row = rows_.at(i);
            auto line = row.email;
            if (row.summary || row.sdkError) line += QStringLiteral("  /  ") + stats(row);
            lines << line;
        }
    }
    return lines.join(u'\n');
}

void AccountChecks::copyReport() const
{
    if (finished()) AppClipboard::copy(report());
}

bool AccountChecks::prepare(const QVariantList& sessions)
{
    if (phase_ != Phase::idle || sessions.isEmpty()) return false;
    QHash<QString, qsizetype> seen;
    QList<Row> rows;
    for (const auto& item : sessions) {
        auto* a = qobject_cast<AccountController*>(item.value<QObject*>());
        if (!a || (a != &owner_ && a->parent() != &owner_)) return false;
        const auto email = a->accountName();
        if (email.isEmpty()) continue;
        const auto key = email.toCaseFolded();
        const auto i = seen.value(key, -1);
        Row row{a, email, a->revision_, a->refreshPending_ || a->displayedFree() < 0};
        if (i < 0) {
            seen.insert(key, rows.size());
            rows.append(std::move(row));
        } else if (a->signedIn() && (!rows.at(i).account->signedIn() ||
                   (rows.at(i).account->busy() && !a->busy()))) {
            rows[i] = std::move(row);
        }
    }
    if (rows.isEmpty()) return false;
    beginResetModel();
    rows_ = std::move(rows);
    pending_ = static_cast<int>(std::ranges::count(rows_, true, &Row::pending));
    phase_ = Phase::ready;
    endResetModel();
    emit changed();
    return true;
}

void AccountChecks::start(bool onlyNew)
{
    if (phase_ != Phase::ready || (onlyNew && !pending_)) return;
    if (onlyNew) {
        beginResetModel();
        rows_.removeIf([](const Row& row) { return !row.pending; });
        endResetModel();
    }
    phase_ = Phase::running;
    stop_ = core::StopSource{};
    emit changed();
    QMetaObject::invokeMethod(this, &AccountChecks::advance, Qt::QueuedConnection);
}

void AccountChecks::cancel()
{
    // Do not tear down an open SDK session to interrupt a non-cancellable request.
    // The current active refresh may finish. No further account will start.
    if (busy() && stop_.request_stop()) emit changed();
}

void AccountChecks::reset()
{
    if (busy()) return;
    beginResetModel();
    phase_ = Phase::idle;
    rows_.clear();
    groups_.clear();
    selectedGroup_ = 0;
    pending_ = done_ = updated_ = 0;
    free_ = 0;
    endResetModel();
    emit changed();
}

QByteArray AccountChecks::fingerprint(std::span<const std::byte> bytes)
{
    return QCryptographicHash::hash(QByteArrayView{reinterpret_cast<const char*>(bytes.data()),
        static_cast<qsizetype>(bytes.size())}, QCryptographicHash::Sha256);
}

int AccountChecks::expired() const
{
    if (!finished() || stop_.stop_requested() || done_ != total()) return 0;
    const auto range = visibleRows();
    if (selectedGroup_ && rows_.at(range.start).state != State::expired) return 0;
    for (const auto& group : groups_) {
        if (rows_.at(group.start).state == State::expired) return group.count;
    }
    return 0;
}

void AccountChecks::clearExpired()
{
    if (!expired()) return;
    struct Candidate {
        int row;
        QByteArray key, stamp;
        State result = State::cleanupFailed;
    };
    QList<Candidate> candidates;
    if (selectedGroup_) {
        beginResetModel();
        selectedGroup_ = 0;
        endResetModel();
    }
    phase_ = Phase::cleaning;
    for (int i = 0; i < total(); ++i) {
        auto& row = rows_[i];
        if (row.state != State::expired) continue;
        auto* account = row.account.data();
        if (!account || account->signedIn() || account->busy() || account->shuttingDown_ ||
            account->accountName() != row.email || account->revision_ != row.revision ||
            row.rejectedSession.size() != 32) {
            row.state = State::changed;
            row.rejectedSession.clear();
            continue;
        }
        account->busy_ = true;
        ++account->revision_;
        candidates.push_back({i, sessionKey(accountKey(row.email)), std::move(row.rejectedSession)});
    }
    for (const auto& job : candidates) emit rows_.at(job.row).account->stateChanged();
    emit changed();
    pool_.start([this, candidates = std::move(candidates), stop = stop_.get_token()]() mutable {
        for (auto& job : candidates) {
            if (stop.stop_requested()) break;
            try {
                const platform::CredentialId id{platform::CredentialKind::megaSession,
                    {job.key.constData(), static_cast<std::size_t>(job.key.size())}};
                const auto removed = platform::removeMatchingSession(id, [&job](auto bytes) {
                    return job.stamp == fingerprint(bytes);
                });
                if (removed == platform::SessionRemoval::removed) job.result = State::cleared;
                else if (removed == platform::SessionRemoval::changed) job.result = State::changed;
            } catch (const std::exception&) {}
        }
        QMetaObject::invokeMethod(this, [this, candidates = std::move(candidates)] {
            for (const auto& job : candidates) {
                auto& row = rows_[job.row];
                row.state = job.result;
                if (row.account) {
                    row.account->busy_ = false;
                    emit row.account->stateChanged();
                }
            }
            beginResetModel();
            groupResults();
            phase_ = Phase::finished;
            endResetModel();
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void AccountChecks::advance()
{
    if (!busy()) return;
    if (stopping() || done_ >= total()) return finish();
    auto& row = rows_[done_];
    auto* a = row.account.data();
    if (!a || a->accountName() != row.email || a->revision_ != row.revision || a->shuttingDown_)
        return accept({State::error});
    if (a->busy() || a->queue_->allocating()) return accept({State::busy});
    row.state = State::running;
    const bool active = a->signedIn();
    emit dataChanged(index(done_), index(done_));
#ifdef MB2_DESKTOP_TEST
    // The test target can never use a real SDK account from this command.
    const auto fixture = fixture_;
#else
    if (active) {
        completion_ = connect(a, &AccountController::refreshFinished, this, [this, a](bool ok, bool expired) {
            disconnect(completion_);
            if (ok) return accept({State::updated, a->snapshot_});
            auto& current = rows_[done_];
            if (expired && !a->signedIn() && a->imported() && !stopping() &&
                current.revision + 1 == a->revision_) {
                // An open session expired during refresh. Re-enter as signed out,
                // subject to the same revision, busy, cancellation and identity checks.
                current.revision = a->revision_;
                QMetaObject::invokeMethod(this, &AccountChecks::advance, Qt::QueuedConnection);
                return;
            }
            accept({a->signedIn() ? State::error : State::signIn});
        });
        a->refresh();
        return;
    }
#endif
    Check check{row.email, a->snapshot_ ? a->snapshot_->identity : 0, a->cacheLocation_,
                a->importedPassword_, active};
    a->busy_ = true;
    row.revision = ++a->revision_;
    emit a->stateChanged();
    pool_.start([this, check = std::move(check), stop = stop_.get_token()
#ifdef MB2_DESKTOP_TEST
                 , fixture
#endif
    ] {
        Reply result{State::error};
        try {
            if (!stop.stop_requested()) {
#ifdef MB2_DESKTOP_TEST
                if (fixture) result = fixture(check, stop);
#else
                QTemporaryDir directory;
                if (directory.isValid()) {
                    mega_service::MegaAccountSession session(
                        std::filesystem::path{directory.path().toStdU16String()});
                    result = check.run(session, stop);
                }
#endif
            }
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, result]() mutable {
            if (stopping() && result.state != State::updated) result = {State::stopped};
            const auto& row = rows_.at(done_);
            auto* account = row.account.data();
            if (account) {
                account->busy_ = false;
                if (account->revision_ != row.revision || account->accountName() != row.email)
                    result = {State::error};
                else if (result.state != State::stopped && !account->shuttingDown_) {
                    account->checkState_ = result.state;
                    account->checkRevision_ = row.revision;
                    account->message_.clear();
                }
                if (result.state == State::verification) account->mfaRequired_ = true;
                if (result.state == State::updated && result.summary && !account->shuttingDown_) {
                    if (result.temporary.memory) account->cacheLocation_ = std::move(result.temporary);
                    account->mfaRequired_ = false;
                    account->snapshot_ = result.summary;
                    account->used_ = result.summary->used;
                    account->capacity_ = result.summary->capacity;
                    account->available_ = result.summary->free();
                    emit account->contentsUpdated();
                }
                emit account->stateChanged();
            }
            accept(result);
        }, Qt::QueuedConnection);
    });
}

void AccountChecks::accept(Reply result)
{
    auto& row = rows_[done_];
    row.state = result.state;
    row.sdkError = result.sdkError;
    if (row.sdkError && owner_.preferences_) {
        using Action = AccountController::Action;
        const auto action = row.state == State::loginFailed ? Action::signIn : Action::refresh;
        owner_.preferences_->diagnostics()->account(static_cast<int>(action),
            static_cast<int>(mega_service::AccountStatus::sdkError), row.sdkError);
    }
    row.rejectedSession = std::move(result.rejectedSession);
    if (row.state == State::updated && result.summary) {
        row.summary = result.summary;
        ++updated_;
        const auto bytes = row.summary->free();
        if (free_ < 0 || bytes < 0 || bytes > std::numeric_limits<qint64>::max() - free_) free_ = -1;
        else free_ += bytes;
    }
    emit dataChanged(index(done_), index(done_));
    if (row.state != State::stopped) ++done_;
    emit changed();
    if (row.state == State::stopped || stopping() || done_ == total()) return finish();
    QMetaObject::invokeMethod(this, &AccountChecks::advance, Qt::QueuedConnection);
}

void AccountChecks::groupResults()
{
    selectedGroup_ = 0;
    groups_.clear();
    // Keep distinct failures together. Unchecked accounts stay separate from
    // authentication errors. Successfully refreshed accounts retain space order.
    const auto rank = [](State state) {
        switch (state) {
        case State::signIn: return 0;
        case State::expired: return 1;
        case State::stopped: return 100;
        case State::waiting: return 101;
        case State::updated: return 102;
        default: return 2 + static_cast<int>(state);
        }
    };
    std::stable_sort(rows_.begin(), rows_.end(), [&](const Row& a, const Row& b) {
        if (a.state != b.state) return rank(a.state) < rank(b.state);
        return (a.summary ? a.summary->free() : -1) > (b.summary ? b.summary->free() : -1);
    });
    for (int i = 0; i < total(); ++i) {
        if (!i || rows_.at(i).state != rows_.at(i - 1).state) groups_.append(Range{i, 1});
        else ++groups_.last().count;
    }
}

void AccountChecks::finish()
{
    beginResetModel();
    groupResults();
    phase_ = Phase::finished;
    endResetModel();
    emit changed();
    if (!stop_.stop_requested() && total() && done_ == total()) emit reviewFinished();
    emit completed();
}
} // namespace mb2::desktop
