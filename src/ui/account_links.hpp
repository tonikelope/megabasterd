#pragma once

#include "mega/mega_account.hpp"
#include <QAbstractListModel>
#include <QPointer>
#include <QVariantList>

namespace mb2::desktop {
class AccountController;

// Reviews are short-lived and scoped to the accounts behind the selected table rows.
class AccountLinks final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool stopping READ stopping NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool applying READ applying NOTIFY changed)
    Q_PROPERTY(bool revoke READ revoke NOTIFY changed)
    Q_PROPERTY(int current READ current NOTIFY changed)
    Q_PROPERTY(qint64 total READ total NOTIFY changed)
    Q_PROPERTY(qint64 done READ done NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
public:
    explicit AccountLinks(AccountController& owner);
    ~AccountLinks() override;
    enum Role { Email = Qt::UserRole + 1, Files, Folders, Completed, Checked };
    QHash<int, QByteArray> roleNames() const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Q_INVOKABLE bool review(const QVariantList& selection, bool revoke);
    Q_INVOKABLE void apply();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void reset();
    bool busy() const { return phase_ == Phase::review || phase_ == Phase::apply; }
    bool stopping() const { return busy() && stop_.stop_requested(); }
    bool ready() const { return phase_ == Phase::ready; }
    bool applying() const { return phase_ == Phase::apply; }
    bool revoke() const { return action_ == mega_service::LinkAction::revoke; }
    int current() const { return current_; }
    qint64 total() const { return total_; }
    qint64 done() const { return done_; }
    QString message() const { return message_; }

signals:
    void changed();

private:
    struct Row {
        QPointer<AccountController> account;
        QString email;
        std::uint64_t identity = 0, revision = 0;
        std::optional<mega_service::DriveLinkReview> plan{};
        int completed = 0;
        bool valid() const;
    };
    void advance();
    void complete(const QString& message);
    void updateProgress(int count);
    void next();
    enum class Phase { idle, review, ready, apply, finished };
    Phase phase_ = Phase::idle;
    AccountController& owner_;
    mega_service::LinkAction action_ = mega_service::LinkAction::create;
    QList<Row> rows_;
    QPointer<AccountController> reviewing_;
    QString message_;
    core::StopSource stop_;
    int current_ = -1;
    qint64 total_ = 0, done_ = 0;
    QMetaObject::Connection progress_, finish_;
};
} // namespace mb2::desktop
