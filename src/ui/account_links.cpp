#include "account_links.hpp"
#include "account_controller.hpp"
#include "upload_queue.hpp"

#include <QSet>

namespace mb2::desktop {

AccountLinks::AccountLinks(AccountController& owner) : owner_(owner) {}
AccountLinks::~AccountLinks() { stop_.request_stop(); }

QHash<int, QByteArray> AccountLinks::roleNames() const
{
    return {{Email, "accountEmail"}, {Files, "files"}, {Folders, "folders"},
            {Completed, "completed"}, {Checked, "reviewed"}};
}

int AccountLinks::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant AccountLinks::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
    const auto& row = rows_.at(index.row());
    switch (role) {
        case Email: return row.email;
        case Files: return row.plan ? row.plan->files : 0;
        case Folders: return row.plan ? row.plan->folders : 0;
        case Checked: return row.plan.has_value();
        case Completed: return row.completed;
        default: return {};
    }
}

bool AccountLinks::Row::valid() const
{
    return account && account->identity_ == identity && account->revision_ == revision &&
           account->accountName_ == email && account->canUpload() && !account->queue_->allocating();
}

void AccountLinks::reset()
{
    if (busy()) return;
    beginResetModel();
    rows_.clear();
    phase_ = Phase::idle;
    message_.clear();
    done_ = total_ = 0;
    current_ = -1;
    endResetModel();
    emit changed();
}

bool AccountLinks::review(const QVariantList& selection, bool revoke)
{
    if (phase_ != Phase::idle || selection.isEmpty()) return false;
    action_ = revoke ? mega_service::LinkAction::revoke : mega_service::LinkAction::create;
    QSet<quint64> identities;
    QList<Row> accounts;
    for (const auto& item : selection) {
        auto* account = qobject_cast<AccountController*>(item.value<QObject*>());
        if (!account || (account != &owner_ && account->parent() != &owner_)) return false;
        if (!account->canUpload() || !account->identity_ || account->queue_->allocating()) {
            complete(account->accountName() + QStringLiteral(" / ") +
                tr("Sign in and wait for pending transfers to finish."));
            return true;
        }
        if (identities.contains(account->identity_)) continue;
        identities.insert(account->identity_);
        accounts.append({account, account->accountName(), account->identity_, account->revision_});
    }
    beginResetModel();
    rows_ = std::move(accounts);
    phase_ = Phase::review;
    stop_ = core::StopSource{};
    current_ = 0;
    endResetModel();
    advance();
    return true;
}

void AccountLinks::apply()
{
    if (!ready() || total_ == 0) return;
    // Reject a stale selection before changing even the first account.
    for (int i = 0; i < rowCount(); ++i) {
        if (!rows_[i].valid() || !rows_[i].plan) {
            current_ = i;
            return complete(AccountController::tr("The account contents have changed. Refresh and try again."));
        }
    }
    current_ = 0;
    phase_ = Phase::apply;
    advance();
}

void AccountLinks::cancel()
{
    if (!busy() || stopping()) return;
    stop_.request_stop();
    // In the write phase the SDK finishes the in-flight request and refreshes the cache.
    if (reviewing_ && reviewing_->revision_ == rows_[current_].revision) reviewing_->cancel();
    emit changed();
}

void AccountLinks::complete(const QString& message)
{
    disconnect(progress_);
    disconnect(finish_);
    phase_ = Phase::finished;
    message_ = message;
    emit changed();
}

void AccountLinks::next()
{
    ++current_;
    QMetaObject::invokeMethod(this, &AccountLinks::advance, Qt::QueuedConnection);
}

void AccountLinks::updateProgress(int count)
{
    if (!applying() || current_ < 0 || current_ >= rowCount()) return;
    auto& row = rows_[current_];
    if (count <= row.completed || count > static_cast<int>(row.plan->size())) return;
    done_ += count - row.completed;
    row.completed = count;
    emit dataChanged(index(current_), index(current_), {Completed});
    emit changed();
}

void AccountLinks::advance()
{
    if (!busy()) return;
    if (stopping() && (!applying() || done_ < total_)) return complete(tr("Stopped"));
    while (applying() && current_ < rowCount() && !rows_[current_].plan->size()) ++current_;
    if (current_ >= rowCount()) {
        current_ = -1;
        if (applying()) return complete(revoke() ? AccountController::tr("Links revoked") :
                                                   AccountController::tr("Links created"));
        if (!total_) return complete(tr("No changes needed."));
        phase_ = Phase::ready;
        emit changed();
        return;
    }
    auto& row = rows_[current_];
    if (!row.valid()) return complete(AccountController::tr("The account contents have changed. Refresh and try again."));
    auto* account = row.account.data();
    if (phase_ == Phase::review) {
        reviewing_ = account;
        account->reviewDriveLinks(action_, [this, guard = QPointer<AccountLinks>(this)](auto review) {
            if (!guard) return;
            reviewing_.clear();
            if (stopping()) return complete(tr("Stopped"));
            auto& checked = rows_[current_];
            if (!checked.valid() || !review || review->identity != checked.identity || review->action != action_)
                return complete(AccountController::tr("The account contents have changed. Refresh and try again."));
            checked.plan = *review;
            total_ += review->size();
            emit dataChanged(index(current_), index(current_));
            next();
        });
        row.revision = account->revision_;
    } else {
        progress_ = connect(account, &AccountController::driveLinkProgress, this, &AccountLinks::updateProgress);
        finish_ = connect(account, &AccountController::driveLinksFinished, this, [this, account](bool ok, int count) {
            disconnect(progress_);
            disconnect(finish_);
            updateProgress(count);
            if (stopping() && done_ < total_) return complete(tr("Stopped"));
            if (!ok) return complete(account->message().isEmpty() ?
                AccountController::tr("MEGA could not complete the account request.") : account->message());
            next();
        });
        AccountController::LinkJob job{row.identity, action_, {},
            mega_service::DriveLinkBatch{*row.plan, stop_.get_token(), {}}};
        account->start(AccountController::Action::links, {}, {}, {}, {}, {}, {}, std::move(job));
    }
    emit changed();
}
} // namespace mb2::desktop
