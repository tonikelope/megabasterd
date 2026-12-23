#pragma once

#include "platform/credential_store.hpp"
#include "doctor_store.hpp"
#include "mail_inbox.hpp"
#include "account_links.hpp"
#include "account_checks.hpp"
#include <QSettings>
#include <QTimer>
#include "mega/mega_account.hpp"
#include <QUrl>
#include <QStandardItemModel>
#include <QItemSelectionModel>
#include <QPointer>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QVariantList>
#include <memory>

namespace mb2::desktop {
class AccountController;
class TransferController;

// Parsing a draft never starts an SDK session. The account picker only receives email addresses.
class AccountBook final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject* accountLinks READ accountLinks CONSTANT)
    Q_PROPERTY(QObject* checks READ checks CONSTANT)
    Q_PROPERTY(QObject* mailbox READ mailbox CONSTANT)
    Q_PROPERTY(QStringList folderChoices READ folderChoices NOTIFY folderChoicesChanged)
    Q_PROPERTY(QAbstractItemModel* drive READ drive CONSTANT)
    Q_PROPERTY(QItemSelectionModel* driveSelection READ driveSelection CONSTANT)
    Q_PROPERTY(bool loadingDrive READ loadingDrive NOTIFY driveChanged)
    Q_PROPERTY(bool driveError READ driveError NOTIFY driveChanged)
    Q_PROPERTY(bool searching READ searching NOTIFY searchChanged)
    Q_PROPERTY(QString searchStatus READ searchStatus NOTIFY searchChanged)
    Q_PROPERTY(QVariantList matches READ matches NOTIFY searchChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool doctorPasswordRequired READ doctorPasswordRequired NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(int updateCount READ updateCount NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool canSave READ canSave NOTIFY changed)
public:
    AccountBook(AccountController& owner, QString indexPath);
    ~AccountBook() override;
    void load();
    void setTransferController(TransferController& transfers);
    Q_INVOKABLE bool connectOnDemand(QObject* session, const QString& pin = {});
    QObject* accountLinks() { return &accountLinks_; }
    AccountChecks* checks() { return &checks_; }
    QObject* mailbox() { return &mailbox_; }
    Q_INVOKABLE void openMailbox(QObject* session, const QString& password, bool useSaved);
    QAbstractItemModel* drive() { return &tree_; }
    QItemSelectionModel* driveSelection() { return &driveSelection_; }
    bool loadingDrive() const { return loading_; }
    bool driveError() const { return error_; }
    Q_INVOKABLE QVariantMap uploadOwners(const QVariantList& sessions) const;
    void resolvePublicBatch(QList<QVariantMap> targets, const QVariantList& sessions,
                            std::function<void(QHash<QString, QString>)> complete);
    Q_INVOKABLE void requestUploadDeletion(const QVariantMap& destination, const QVariantList& sessions);
    Q_INVOKABLE void confirmUploadDeletion(bool approved);
    Q_INVOKABLE void copyUploadLink(const QVariantMap& destination, const QVariantList& sessions);
    Q_INVOKABLE void confirmUploadLink(bool approved);
    Q_INVOKABLE int uploadAccount(const QVariantMap& destination, const QVariantList& sessions) const;
    Q_INVOKABLE void showContents(QObject* session, const QList<int>& results = {},
                                  const QString& uploadNode = {}, bool reselect = false);
    Q_INVOKABLE void copyMatches(const QList<int>& results, bool emails) const;
    Q_INVOKABLE QObject* matchAccount(int result) const;
    Q_INVOKABLE void copyItems(const QModelIndexList& indexes, const QString& field) const;
    Q_INVOKABLE QVariantMap selectNodes(const QModelIndexList& indexes, bool previewCached = false);
    Q_INVOKABLE void loadFolders(QObject* destination);
    Q_INVOKABLE bool actOnNodes(const QString& token, const QString& action, const QString& name,
                                QObject* destination, int folder);
    QStringList folderChoices() const { return folderLabels_; }
    Q_INVOKABLE bool openParent(const QModelIndex& item, bool enter);
    Q_INVOKABLE bool controlPressed() const;
    Q_INVOKABLE QString passwordFor(QObject* session) const;
    bool searching() const { return searching_; }
    QString searchStatus() const { return searchStatus_; }
    QVariantList matches() const { return matches_; }
    Q_INVOKABLE void searchFiles(QString query);
    Q_INVOKABLE void cancelSearch();
    bool busy() const { return busy_; }
    bool doctorPasswordRequired() const { return !doctorSource_.isEmpty() && fingerprint_.isEmpty(); }
    bool canSave() const { return canSave_; }
    int count() const { return static_cast<int>(draft_.size()); }
    int updateCount() const { return static_cast<int>(updates_.size()); }
    QString message() const { return message_; }
    Q_INVOKABLE void preview(const QString& text, const QVariantList& sessions);
    Q_INVOKABLE void exportBackup(const QUrl& file, const QString& password, const QVariantList& selected);
    Q_INVOKABLE void previewBackup(const QUrl& file, const QString& password, const QVariantList& sessions);
    Q_INVOKABLE void previewDoctor(const QUrl& folder, const QVariantList& sessions);
    Q_INVOKABLE void unlockDoctor(const QString& password, const QVariantList& sessions);
    Q_INVOKABLE void clear();
    Q_INVOKABLE void apply(bool remember, bool update = false);
    Q_INVOKABLE void remove(QObject* session);
    Q_INVOKABLE void removeMany(const QVariantList& sessions);
    Q_INVOKABLE void copyEmails(const QVariantList& sessions) const;
    Q_INVOKABLE QString formatSize(qint64 bytes) const;
    Q_INVOKABLE QString freeSpace(const QVariantList& sessions) const;

signals:
    void searchChanged();
    void searchFinished();
    void driveChanged();
    void revealNode(const QModelIndex& item);
    void uploadLocated(bool found);
    void uploadDeletionReady(QString email, QString name, bool folder);
    void uploadLinkProblem(QString message);
    void uploadLinkPrivate(QString name);
    void selectionRefreshed(const QVariantMap& request);
    void folderChoicesChanged();
    void changed();
    void added(QVariantList accounts);
    void passwordsUpdated();
    void backupSaved();
    void removed(QVariantList accounts);

private:
    void recoverUploads();
    QTimer recoveryTimer_;
    QSet<QByteArray> attempted_;
    QHash<QByteArray, int> retrySeconds_;
    QHash<quint64, QString> neededDownloads_;
    QSet<quint64> refreshedDownloads_;
    QPointer<AccountController> connecting_;
    struct Entry {
        QString email;
        std::shared_ptr<const platform::Secret> password;
        QByteArray id;
        std::optional<cache::Summary> snapshot{};
        std::shared_ptr<const cache::Imported> imported{};
        bool excluded = false;
    };
    struct PendingDeletion {
        QPointer<AccountController> account;
        quint64 identity;
        QString id, node;
        mega_service::LinkTarget target;
    };
    std::optional<PendingDeletion> deletion_;
    QMetaObject::Connection deletionLogin_;
    quint64 deletionSerial_{};
    QMetaObject::Connection linkLogin_;
    quint64 linkSerial_{};
    QPointer<AccountController> privateOwner_;
    quint64 privateIdentity_{};
    std::optional<mega_service::LinkTarget> privateNode_;
    QString privateResultId_;
    void resolveUploadLink(const QVariantMap& destination, const QVariantList& sessions,
                           std::function<void(QString)> batch);
    void copyResolvedUpload(const QString& id, AccountController& account, quint64 node, const QString& link);
    bool downloadSelection();
    void trackOnDemandSession(AccountController* account);
    void trimOnDemandSessions();
    QList<QPointer<AccountController>> onDemandSessions_;
    QTimer trimTimer_;
    QPointer<TransferController> transfers_;
    void publish(const QList<Entry>& entries);
    void reset();
    void readDoctor(QString directory, const QVariantList& sessions, std::shared_ptr<const platform::Secret> pass);
    struct NodeRequest {
        QString token, revision;
        QList<QPersistentModelIndex> indexes;
        bool cached = false;
    } selection_;
    QPointer<AccountController> destination_;
    QString destinationRevision_;
    QStringList folderLabels_;
    std::vector<mega_service::DriveDestination> folders_;
    core::StopSource folderStop_;
    MailInbox mailbox_;
    AccountController& owner_;
    AccountLinks accountLinks_;
    AccountChecks checks_;
    std::unique_ptr<QSettings> refreshFlags_;
    QString indexPath_;
    QThreadPool pool_;
    core::StopSource searchStop_, treeStop_;
    QStandardItemModel tree_;
    QItemSelectionModel driveSelection_{&tree_, this};
    QPointer<AccountController> target_;
    bool loading_ = false, error_ = false;
    quint64 treeIdentity_ = 0;
    QList<QPointer<AccountController>> searchAccounts_;
    QVariantList matches_;
    QString searchStatus_;
    bool searching_ = false;
    QList<QByteArray> ids_;
    QList<Entry> draft_;
    struct Update {
        QPointer<AccountController> account;
        Entry prior;
        std::shared_ptr<const platform::Secret> replacement;
    };
    QList<Update> updates_;
    doctor::Store store_;
    QString doctorSource_;
    QByteArray fingerprint_;
    QString message_;
    bool busy_ = false, canSave_ = true;
};
} // namespace mb2::desktop
