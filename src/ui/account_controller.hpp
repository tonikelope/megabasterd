#pragma once
#include "proxy_test_file.hpp"

#include "core/cancellation.hpp"
#include "platform/credential_store.hpp"
#include "mega/upload_plan.hpp"
#include <QVariantList>
#include "upload_queue.hpp"
#include "transfer_meter.hpp"
#include "upload_link.hpp"
#include "link_account.hpp"
#include "account_cache.hpp"

#include <QAbstractListModel>
#include <QByteArray>
#include <QString>
#include <QThreadPool>
#include <QUrl>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace mb2::desktop {

enum class AccountCheckState;

class AccountController final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QObject* uploadQueue READ uploadQueue CONSTANT)
    Q_PROPERTY(QObject* uploadAccount READ uploadAccount CONSTANT)
    Q_PROPERTY(bool imported READ imported CONSTANT)
    Q_PROPERTY(bool remembered READ remembered CONSTANT)
    Q_PROPERTY(QString downloadKey READ downloadKey NOTIFY stateChanged)
    Q_PROPERTY(QString accountName READ accountName NOTIFY stateChanged)
    Q_PROPERTY(QStringList uploadVideoLabels READ uploadVideoLabels NOTIFY stateChanged)
    Q_PROPERTY(QString uploadVideoId READ uploadVideoId NOTIFY stateChanged)
    Q_PROPERTY(int memberCount READ memberCount NOTIFY stateChanged)
    Q_PROPERTY(int memberRevision READ memberRevision NOTIFY uploadMembersChanged)
    Q_PROPERTY(QVariantList uploadMembers READ uploadMembers NOTIFY uploadMembersChanged)
    Q_PROPERTY(QString uploadSizeText READ uploadSizeText NOTIFY localizedDetailsChanged)
    Q_PROPERTY(QVariantMap uploadCleanup READ uploadCleanup NOTIFY stateChanged)
    Q_PROPERTY(qint64 uploadRate READ uploadRate NOTIFY progressChanged)
    Q_PROPERTY(bool canPauseUpload READ canPauseUpload NOTIFY stateChanged)
    Q_PROPERTY(int uploadConnections READ uploadConnections NOTIFY progressChanged)
    Q_PROPERTY(int uploadSlots READ uploadSlots NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap activeRestart READ activeRestart NOTIFY stateChanged)
    Q_PROPERTY(int queuedUploads READ queuedUploads NOTIFY stateChanged)
    Q_PROPERTY(qint64 freeBytes READ freeBytes NOTIFY stateChanged)
    Q_PROPERTY(bool cached READ cached NOTIFY stateChanged)
    Q_PROPERTY(QString checkResult READ checkResult NOTIFY localizedDetailsChanged)
    Q_PROPERTY(bool checkSucceeded READ checkSucceeded NOTIFY stateChanged)
    Q_PROPERTY(qint64 displayedUsed READ displayedUsed NOTIFY stateChanged)
    Q_PROPERTY(qint64 displayedFree READ displayedFree NOTIFY stateChanged)
    Q_PROPERTY(QString cacheDetails READ cacheDetails NOTIFY localizedDetailsChanged)
    Q_PROPERTY(QString cacheDate READ cacheDate NOTIFY localizedDetailsChanged)
    Q_PROPERTY(QString storageText READ storageText NOTIFY localizedDetailsChanged)
    Q_PROPERTY(bool allocationExcluded READ allocationExcluded WRITE setAllocationExcluded NOTIFY stateChanged)
    Q_PROPERTY(QString uploadDestinationFolder READ uploadDestinationFolder NOTIFY stateChanged)
    Q_PROPERTY(QString uploadName READ uploadName NOTIFY stateChanged)
    Q_PROPERTY(int emptyStep READ emptyStep NOTIFY stateChanged)
    Q_PROPERTY(QString emptySummary READ emptySummary NOTIFY localizedDetailsChanged)
    Q_PROPERTY(bool managingLinks READ managingLinks NOTIFY stateChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY stateChanged)
    Q_PROPERTY(bool mfaRequired READ mfaRequired NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool needsShutdown READ needsShutdown NOTIFY stateChanged)
    Q_PROPERTY(bool hasMore READ hasMore NOTIFY stateChanged)
    Q_PROPERTY(QString message READ message NOTIFY localizedDetailsChanged)
    Q_PROPERTY(QString folderRevision READ folderRevision NOTIFY stateChanged)
    Q_PROPERTY(QString folderPath READ folderPath NOTIFY stateChanged)
    Q_PROPERTY(bool canGoUp READ canGoUp NOTIFY stateChanged)
    Q_PROPERTY(bool canAppend READ canAppend NOTIFY stateChanged)
    Q_PROPERTY(QString planningMessage READ planningMessage NOTIFY localizedDetailsChanged)
    Q_PROPERTY(bool canUpload READ canUpload NOTIFY stateChanged)
    Q_PROPERTY(bool uploadPaused READ uploadPaused NOTIFY stateChanged)
    Q_PROPERTY(bool preparing MEMBER preparing_ NOTIFY stateChanged)
    Q_PROPERTY(bool uploading READ uploading NOTIFY stateChanged)
    Q_PROPERTY(bool uploadingFolder READ uploadingFolder NOTIFY stateChanged)
    Q_PROPERTY(double uploadProgress READ uploadProgress NOTIFY progressChanged)

public:
    explicit AccountController(QObject* parent = nullptr);
    ~AccountController() override;
    void setPreferences(class DesktopPreferences& preferences);
    UploadQueue* uploadQueue() const { return queue_; }
    QObject* uploadAccount() { return parallelOwner_ ? parallelOwner_ : this; }
    QStringList uploadVideoLabels() const { return uploading_ ? uploadVideoLabels_ : QStringList{}; }
    QString uploadVideoId() const;
    int memberCount() const { return static_cast<int>(memberRows_.size()); }
    int memberRevision() const { return memberRevision_; }
    Q_INVOKABLE QVariantMap folderMember(int row) const;
    QVariantList uploadMembers() const { return uploadMembers_; }
    QString uploadSizeText() const;
    QVariantMap uploadCleanup() const;
    qint64 uploadRate() const { return uploading_ && !paused_.load() ? uploadRate_ : 0; }
    bool uploadingFolder() const { return uploadRecord_ && !uploadRecord_->file.tree.empty(); }
    bool canPauseUpload() const { return uploading_ && uploadRecord_ && !uploadRecord_->file.remote; }
    int uploadConnections() const { return uploadConnections_; }
    int uploadSlots() const { return uploadSlots_; }
    qint64 freeBytes() const { return available_; }
    Q_INVOKABLE QObject* createSession() {
        auto* child = new AccountController(this);
        child->preferences_ = preferences_;
        connect(child, &AccountController::temporaryDriveClosed, this, &AccountController::temporaryDriveClosed);
        connect(child, &AccountController::driveReady, this, &AccountController::driveReady);
        connect(child, &AccountController::linksInvalidated, this, &AccountController::linksInvalidated);
        connect(child, &AccountController::uploadEnded, this, &AccountController::uploadEnded);
        return child;
    }
    bool imported() const { return importedPassword_ != nullptr; }
    bool remembered() const { return !importId_.isEmpty(); }
    [[nodiscard]] LinkAccount downloadAccount() const {
        return signedIn_ && !shuttingDown_ ? LinkAccount{identity_, accountName_} : LinkAccount{};
    }
    [[nodiscard]] QString downloadKey() const {
        const auto account = downloadAccount();
        return account.valid() ? QString::fromLatin1(LinkAccount::key(account.identity)) : QString{};
    }
    [[nodiscard]] QString accountName() const { return signedIn_ || imported() ? accountName_ : QString{}; }
    Q_INVOKABLE void signInImported(const QString& pin, bool rememberSession = false, bool foreground = false);
    [[nodiscard]] QString uploadDestinationFolder() const { return uploadRecord_ ? uploadRecord_->folder : QString{}; }
    [[nodiscard]] QString uploadName() const { return uploadName_; }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] bool signedIn() const;
    [[nodiscard]] bool mfaRequired() const;
    [[nodiscard]] bool busy() const;
    [[nodiscard]] bool needsShutdown() const;
    [[nodiscard]] bool hasMore() const;
    [[nodiscard]] QString message() const;
    [[nodiscard]] QString folderPath() const;
    [[nodiscard]] bool canGoUp() const;
    [[nodiscard]] bool canUpload() const;
    void createProxyTestFile(core::StopSource stop, core::StopSource release,
                             std::function<void(ProxyTestFile)> ready, std::function<void(bool)> done);
    [[nodiscard]] bool canAppend() const;
    QString planningMessage() const { return preparing_ ? tr("Preparing files…") : planningMessage_; }
    Q_INVOKABLE void cancelPreparation(bool keepParts = false) {
        if (planningStop_.stop_requested()) return;
        if (!shuttingDown_ && activeCut_) queue_->abandonCut(activeCut_);
        if (keepParts_) keepParts_->store(keepParts);
        planningStop_.request_stop();
    }
    [[nodiscard]] bool uploading() const noexcept { return uploading_; }
    [[nodiscard]] double uploadProgress() const noexcept { return progress_; }

    Q_INVOKABLE void signIn(const QString& email, const QString& password, const QString& pin, bool rememberSession = false);
    Q_INVOKABLE void restore(const QString& email, bool foreground = false);
    Q_INVOKABLE void saveSession();
    Q_INVOKABLE void refresh(bool foreground = false);
    Q_INVOKABLE void loadMore();
    Q_INVOKABLE void enterFolder(int row);
    QString folderRevision() const { return QString::number(revision_); }
    Q_INVOKABLE QString nodeNameError(int row, const QString& revision, const QString& name) const;
    Q_INVOKABLE bool changeNodeName(int row, const QString& revision, const QString& name);
    Q_INVOKABLE void copyNode(int row, const QString& revision, bool path) const;
    bool managingLinks() const { return managingLinks_; }
    Q_INVOKABLE QVariantMap linkOptions(QList<int> rows) const;
    int emptyStep() const { return erase_ && eraseRevision_ == revision_ ? eraseStep_ : 0; }
    QString emptySummary() const;
    Q_INVOKABLE void reviewEmpty();
    Q_INVOKABLE void dismissEmpty();
    Q_INVOKABLE bool confirmEmpty(int step);
    Q_INVOKABLE bool changeLinks(const QList<int>& rows, const QString& revision, bool revoke);
    Q_INVOKABLE bool copyLinks(const QList<int>& rows, const QString& revision);
    Q_INVOKABLE bool copyAccountLinks();
    Q_INVOKABLE void up();
    int queuedUploads() const { return queuedUploads_; }
    bool cached() const { return snapshot_.has_value(); }
    QString checkResult() const;
    bool checkSucceeded() const;
    qint64 displayedUsed() const { return used_ >= 0 || !snapshot_ ? used_ : snapshot_->used; }
    qint64 displayedFree() const { return available_ >= 0 || !snapshot_ ? available_ : snapshot_->free(); }
    QString cacheDetails() const;
    QString cacheDate() const;
    QString storageText() const;
    bool allocationExcluded() const { return excluded_; }
    void setAllocationExcluded(bool value);
    Q_INVOKABLE void queryStorage();
    Q_INVOKABLE bool viewInBrowser(QObject* browser);
    Q_INVOKABLE bool validUploadPath(const QString& path) const;
    Q_INVOKABLE void uploadToFolder(const QList<QUrl>& files, bool share, const QString& remotePath, bool splitFolder = false,
                                     bool includeMetadata = false);
    Q_INVOKABLE void uploadBatch(const QList<QUrl>& files, const QVariantList& sessions, bool automatic, int partMiB,
                                 bool distribute = false, bool together = false, bool shareAfterUpload = false, int onlyPart = 0,
                                 const QString& remotePath = {}, bool includeMetadata = false, bool checksum = false,
                                 bool removeOriginal = false, bool removeUploaded = false, bool createParts = false, bool verifyParts = true);
    Q_INVOKABLE void upload(const QUrl& localFile);
    Q_INVOKABLE QString uploadDisplayName(const QUrl& localFile) const;
    [[nodiscard]] bool uploadPaused() const noexcept { return uploading_ && paused_.load(); }
    Q_INVOKABLE void pauseUpload(bool paused);
    QVariantMap activeRestart() const;
    Q_INVOKABLE bool restartUpload(const QString& token);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE bool showRecoveryKey(const QString& password);
    Q_INVOKABLE void dismissRecoveryKey() { ++keyRequest_; }
    Q_INVOKABLE void requestShutdown();

signals:
    void browserStarted(bool success);
    void stateChanged();
    void localizedDetailsChanged();
    void contentsUpdated();
    void temporaryDriveClosed(AccountController* account);
    void driveReady(quint64 identity);
    void uploadOwnersChanged();
    void progressChanged();
    void uploadMembersChanged();
    void uploadEnded(QString name, qint64 bytes, bool complete, bool cancelled, int connections,
                      QString detail = {}, UploadLink link = {}, UploadRecord retry = {}, UploadSummary summary = {},
                      std::shared_ptr<UploadCommit> handoff = {});
    void linksInvalidated(quint64 identity, QList<quint64> nodes);
    void shutdownReady();
    void recoveryKeyReady(const QString& key);
    void driveLinkProgress(int completed);
    void driveLinksFinished(bool success, int completed);
    void refreshFinished(bool success, bool expired);

private:
    friend struct AccountTest;
    friend class AccountBook;
    friend class AccountLinks;
    friend class AccountChecks;
    friend class UploadQueue;
#ifdef MB2_DESKTOP_TEST
    std::function<bool(const QString&, core::StopToken)> uploadFixture_;
    std::function<mega_service::AccountUploadResult(const SavedUpload&, mega_service::UploadReceipts&,
        const mega_service::SaveUploadReceipt&, core::StopToken)> treeFixture_;
    std::function<void()> allocationFixture_;
    std::function<void()> signInFixture_;
    std::function<QByteArray(const QString&)> probeUploadFixture_;
    std::function<bool(const QString&)> probeDeleteFixture_;
    std::function<std::optional<mega_service::LinkTarget>(quint64, quint64)> uploadedTargetFixture_;
    bool localDriveFixture_ = false;
    std::function<std::optional<mega_service::DriveLinkReview>(mega_service::LinkAction)> linkReviewFixture_;
    std::function<mega_service::LinkResult(const mega_service::DriveLinkBatch&)> linkBatchFixture_;
#endif
    QByteArray importId_;
    cache::Location cacheLocation_;
    std::optional<cache::Summary> snapshot_;
    qint64 used_ = -1, capacity_ = -1;
    std::shared_ptr<const platform::Secret> importedPassword_;
    enum class Action { signIn, restore, save, refresh, loadMore, browse, storage, editNode, links, upload, signOut };
    struct Backend;
    using UploadPlanner = std::function<mega_service::UploadPlan(mega_service::UploadSelection,
                                                               core::StopToken, std::string_view, const cleanup::Progress&)>;
    void prepareBatch(const QList<QUrl>& files, bool share, const QString& remotePath, bool includeMetadata,
                      UploadPlanner planner, bool split = false, bool removeOriginal = false, bool removeUploaded = false, bool verifyParts = true);
    struct BatchPlan;
    void finishPlan(const std::shared_ptr<BatchPlan>& batch);
    struct Result;
    struct FolderLocation {
        std::uint64_t handle;
        QString name;
    };
    using FolderPath = std::vector<FolderLocation>;

    struct VisibleNode {
        std::uint64_t handle;
        QString name;
        QString detail;
        bool folder;
        std::optional<std::uint64_t> publicHandle{};
        bool activeLink = false;
    };

    struct LinkJob {
        std::uint64_t identity;
        mega_service::LinkAction action;
        std::vector<mega_service::LinkTarget> targets;
        std::optional<mega_service::DriveLinkBatch> drive{};
        // Only a publication requested from a transfer result supplies this.
        std::function<bool(const QString&)> deliverUploadLink{};
    };
    void readUploadLink(quint64 node, core::StopToken stop, std::function<void(std::optional<mega_service::LinkTarget>,
                        std::shared_ptr<const platform::Secret>)> done, bool lookupOnly = false);
    void reviewDriveLinks(mega_service::LinkAction action,
        std::function<void(std::optional<mega_service::DriveLinkReview>)> done);
    bool managingLinks_ = false;
    bool requestLinks(const QList<int>& rows, const QString& revision, mega_service::LinkAction action);

    struct NodeEdit {
        std::uint64_t identity;
        std::uint64_t parent;
        std::optional<std::uint64_t> handle;
        QString expected;
        QString name;
    };

    void start(Action action, QByteArray email = {}, QByteArray password = {}, QByteArray pin = {},
               std::optional<FolderPath> path = {}, QString uploadPath = {}, std::optional<NodeEdit> edit = {},
               std::optional<LinkJob> links = {}, bool rememberSession = false, bool foreground = false);
    std::shared_future<bool> reportUpload(Result& result, UploadRecord original, bool published, bool cancelled, QString detail);
    void finish(Action action, Result result, QByteArray credentialId);
    void beginUpload(UploadRecord item, UploadStart saved);
    void updatePause();
    void clearNodes();
    void clearTemporaryDrive();
    UploadQueue* queue_ = nullptr;
    // Only the account owns credentials, cache and storage. Extra file workers
    // have independent controls but share the already authenticated SDK backend.
    AccountController* parallelOwner_ = nullptr;
    QList<AccountController*> parallel_;
    bool refreshAfterBatch_ = false;
    AccountController* uploadWorker();
    void retireWorker();
    void refreshAfterUploads();
    int queuedUploads_ = 0;
    bool individuallyPaused_ = false;
    UploadRecord uploadRecord_;
    QStringList uploadVideoLabels_;
    UploadStart uploadSaved_, cleanupSaved_;
    bool cleanupFinal_ = false;
    std::int64_t available_ = -1;
    std::uint64_t identity_ = 0;
    std::uint64_t uploadOwnerId() const { return identity_ ? identity_ : snapshot_ ? snapshot_->identity : 0; }
    std::uint64_t revision_ = 0;
    // A check may use a short-lived SDK client. Keep its outcome on the
    // account, independent of the lifetime of the check dialog and row delegate.
    std::optional<AccountCheckState> checkState_;
    std::uint64_t checkRevision_ = 0;
    bool excluded_ = false;
    void appendNodes(std::vector<VisibleNode> nodes, std::optional<std::size_t> nextOffset);

    std::shared_ptr<Backend> backend_;
    std::shared_ptr<mega_service::DriveDownloads> downloads_;
    bool transferSelection(mega_service::DriveSelection selection, AccountController* destination,
                           const mega_service::DriveDestination& folder, bool permanentDelete,
                           std::function<void(bool, QString)> completed = {});
    QString afterRefresh_;
    std::shared_ptr<const mega_service::EmptyDrivePreview> erase_;
    std::uint64_t eraseRevision_ = 0, reviewEpoch_ = 0;
    int eraseStep_ = 0;
    std::vector<VisibleNode> nodes_;
    std::optional<std::size_t> nextOffset_;
    FolderPath path_;
    std::optional<std::uint64_t> currentFolder_, cloudRoot_;
    QByteArray credentialId_;
    QString message_;
    void releaseOnDemandSession();
    bool onDemandSession_ = false;
    bool signedIn_ = false;
    bool mfaRequired_ = false;
    bool loginTimedOut_ = false;
    bool busy_ = false;
    QString accountName_;
    QString uploadName_;
    class DesktopPreferences* preferences_ = nullptr;
    int peakSlots_ = 0;
    int uploadSlots_ = 0;
    int uploadConnections_ = -1;
    std::shared_ptr<std::atomic<int>> connectionMeter_;
    int reconnectAttempt_ = 0;
    qint64 reconnectSpeed_ = 0;
    QString reconnectDetail_;
    void refreshUploadProgress(TransferMeter::Clock::time_point now);
    struct FolderMeters;
    std::shared_ptr<FolderMeters> folderMeters_;
    QVariantList uploadMembers_;
    std::vector<std::size_t> memberRows_;
    int memberRevision_ = 0;
    std::shared_ptr<TransferMeter> uploadMeter_;
    qint64 uploadRate_ = 0;
    std::atomic_bool paused_{false};
    bool preparing_ = false;
    QString planningMessage_;
    cleanup::Keep keepParts_;
    const void* activeCut_ = nullptr;
    core::StopSource planningStop_;
    bool refreshPending_ = false;
    bool uploading_ = false;
    bool restartRequested_ = false;
    double progress_ = -1;
    bool needsShutdown_ = false;
    quint64 keyRequest_ = 0;
    bool readingKey_ = false;
    bool shuttingDown_ = false;
    core::StopSource stop_;
    QThreadPool pool_;
};

} // namespace mb2::desktop
