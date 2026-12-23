#pragma once

#include "upload_journal.hpp"
#include "mega/upload_capacity.hpp"
#include "core/slot_budget.hpp"
#include "upload_cleanup.hpp"
#include "upload_review.hpp"
#include "upload_imports.hpp"
#include "video_metadata.hpp"
#include <QAbstractListModel>
#include <QStandardItemModel>
#include <QPointer>
#include <QSet>
#include <QUrl>
#include <QThreadPool>
#include <QTimer>
#include <deque>
#include <functional>
#include <future>
#include <filesystem>
#include <QVariantList>
#include <QHash>

namespace mb2::desktop {
class AccountController;
struct UploadWriters {
    mega_service::SaveUploadReceipt receipt;
    mega_service::UploadCheckpoints checkpoints;
};
using UploadStart = std::shared_future<UploadWriters>;

// GUI-thread coordinator. All SDK calls remain on the owning session's worker.
class UploadQueue final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel* splitRows READ splitRows CONSTANT)
    Q_PROPERTY(bool checkingSpace READ checkingSpace NOTIFY allocationChanged)
    Q_PROPERTY(bool allocating READ allocating NOTIFY allocationChanged)
    Q_PROPERTY(QString allocationMessage READ allocationMessage NOTIFY allocationChanged)
    Q_PROPERTY(bool inspecting READ inspecting NOTIFY selectionChanged)
    Q_PROPERTY(bool importingLinks READ importingLinks NOTIFY selectionChanged)
    Q_PROPERTY(QString importName READ importName NOTIFY selectionChanged)
    Q_PROPERTY(QList<QUrl> draftFiles READ draftFiles NOTIFY selectionChanged)
    Q_PROPERTY(bool selectionReady READ selectionReady NOTIFY selectionChanged)
    Q_PROPERTY(qint64 selectionBytes READ selectionBytes NOTIFY selectionChanged)
    Q_PROPERTY(qint64 smallestFile READ smallestFile NOTIFY selectionChanged)
    Q_PROPERTY(qint64 largestFile READ largestFile NOTIFY selectionChanged)
    Q_PROPERTY(UploadReview* review READ review CONSTANT)
    Q_PROPERTY(bool canReview READ canReview NOTIFY selectionChanged)
    Q_PROPERTY(int selectedSources READ selectedSources NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedName READ selectedName NOTIFY selectionChanged)
    Q_PROPERTY(bool canNameFolder READ canNameFolder NOTIFY selectionChanged)
    Q_PROPERTY(QString remoteRoot READ remoteRoot NOTIFY remoteRootChanged)
    Q_PROPERTY(bool foldersSelected READ foldersSelected NOTIFY selectionChanged)
    Q_PROPERTY(bool completeSelection READ completeSelection NOTIFY selectionChanged)
    Q_PROPERTY(bool videoSelected READ videoSelected NOTIFY metadataChanged)
    Q_PROPERTY(bool folderVideos READ folderVideos NOTIFY metadataChanged)
    Q_PROPERTY(QString videoSummary READ videoSummary NOTIFY metadataChanged)
    Q_PROPERTY(QString videoReport READ videoReport NOTIFY metadataChanged)
    Q_PROPERTY(QStringList videoLabels READ videoLabels NOTIFY metadataChanged)
    Q_PROPERTY(QString selectionText READ selectionText NOTIFY selectionTextChanged)
    Q_PROPERTY(QString storageWarning READ storageWarning NOTIFY changed)
    Q_PROPERTY(bool restoring READ restoring NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(int running READ running NOTIFY changed)
    Q_PROPERTY(QVariantList activeWorkers READ activeWorkers NOTIFY changed)
    Q_PROPERTY(qint64 uploadRate READ uploadRate NOTIFY throughputChanged)
    Q_PROPERTY(bool hasFrozen READ hasFrozen NOTIFY changed)
    Q_PROPERTY(bool suspended READ suspended NOTIFY changed)
public:
    explicit UploadQueue(QObject* parent);
    ~UploadQueue() override;
    QAbstractItemModel* splitRows() { return &splitRows_; }
    bool allocating() const { return bool(allocation_) || recoveringCut_; }
    bool checkingSpace() const { return allocating() && !spaceAccount_.isEmpty(); }
    QString allocationMessage() const {
        if (checkingSpace()) return tr("Checking available space…") + QStringLiteral("  /  ") + spaceAccount_;
        return allocating() ? tr("Preparing files…") : allocationMessage_;
    }
    Q_INVOKABLE void cancelAllocation(bool keepParts = false);
    bool inspecting() const { return inspecting_; }
    Q_INVOKABLE QList<QUrl> importLinks(const QString& text) const { return imports::links(text); }
    bool importingLinks() const { return !selectionFiles_.isEmpty() && !selectionFiles_.front().isLocalFile(); }
    QString importName() const;
    Q_INVOKABLE bool selectionFits(QObject* target, qint64 bytes);
    bool selectionReady() const { return selection_.has_value(); }
    qint64 selectionBytes() const { return selection_ ? selection_->bytes : 0; }
    qint64 smallestFile() const;
    qint64 largestFile() const;
    bool completeSelection() const;
    bool foldersSelected() const { return selection_ && selection_->folders > 0; }
    QString selectionText() const {
        if (inspecting_) return tr("Preparing files…");
        return selection_ ? UploadReview::describe(static_cast<int>(selection_->files),
            static_cast<int>(selection_->folders), selection_->bytes) : selectionText_;
    }
    bool videoSelected() const { return videoSelected_; }
    bool folderVideos() const { return folderVideos_; }
    QString videoSummary() const { return video_.summary; }
    Q_INVOKABLE void copyVideoReport(const QString& selection) const;
    QString videoReport() const { return video_.text; }
    QStringList videoLabels() const { return video_.labels; }
    UploadReview* review() { return &review_; }
    int selectedSources() const { return selection_ ? static_cast<int>(selection_->sources.size()) : 0; }
    QString selectedName() const;
    bool canReview() const {
        return selection_ && !importingLinks() && (reviewed_.original || foldersSelected() || selectedSources() > 1);
    }
    QList<QUrl> draftFiles() const { return selectionFiles_; }
    Q_INVOKABLE bool beginReview();
    Q_INVOKABLE bool editDraft();
    Q_INVOKABLE void appendDraft(const QList<QUrl>& files);
    bool canNameFolder() const {
        return !importingLinks() && foldersSelected() && selectedSources() == 1 &&
            (!reviewed_.original || reviewed_.original->sources.size() == 1);
    }
    QString remoteRoot() const { return reviewed_.remoteRoot; }
    Q_INVOKABLE bool setDraftRoot(const QString& name);
    Q_INVOKABLE bool validFolderName(const QString& name) const;
    Q_INVOKABLE bool applyReview(const QString& name = {});
    Q_INVOKABLE bool parkReview();
    Q_INVOKABLE void discardParkedReview() { parked_ = {}; }
    Q_INVOKABLE void inspect(const QList<QUrl>& files, bool resumeReview = false);
    Q_INVOKABLE void clearSelection();
    int count() const { return static_cast<int>(jobs_.size()); }
    int activeCount() const;
    int running() const { return static_cast<int>(running_.size()); }
    QVariantList activeWorkers() const;
    qint64 uploadRate() const;
    bool suspended() const { return suspended_; }
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void setLimit(int limit, int globalSlots = core::SlotBudget::initial);
    void openJournal(QString path, std::filesystem::path historyPath = {});
    QString storageWarning() const { return storageWarning_; }
    bool restoring() const { return restoring_; }
    Q_INVOKABLE QStringList folderContents(const QString& id) const;
    Q_INVOKABLE int matchingSession(const QString& id, const QVariantList& sessions) const;
    Q_INVOKABLE QVariantMap retryInfo(QObject* model, const QString& id, const QVariantList& sessions) const;
    Q_INVOKABLE QString retryFinished(QObject* model, const QString& id, QObject* selected, bool share);
    Q_INVOKABLE bool resumeSaved(const QString& id, QObject* selected);
    void enqueue(std::vector<mega_service::UploadItem> jobs, const QList<AccountController*>& accounts,
                 bool shareAfterUpload = false, bool cloudRoot = false, cleanup::Pending parts = {}, const void* batch = nullptr, const UploadTarget* target = nullptr);
    void finished(AccountController* account, bool published, bool interrupted = false, UploadRecord recovery = {},
                  std::shared_future<bool> resultSaved = {}, bool missingSource = false);
    Q_INVOKABLE void copyJobVideo(const QString& id) const;
    Q_INVOKABLE bool setUploadCleanup(const QString& id, bool enabled);
    Q_INVOKABLE bool move(int from, int to);
    Q_INVOKABLE bool remove(int row);
    Q_INVOKABLE void resumeAccount(int row);
    bool hasFrozen() const;
    Q_INVOKABLE void unfreeze();
    Q_INVOKABLE void suspend(bool pause);
    Q_INVOKABLE void cancelAll();
    Q_INVOKABLE void discardFailure(const QString& id);
    Q_INVOKABLE bool draining() const {
        return restoring_ || storage_.activeThreadCount() || planner_.activeThreadCount() || cutter_.activeThreadCount();
    }
    Q_INVOKABLE bool unsavedWork() const {
        return (writeFailed_ || !durable_) && (running() || count() || allocating());
    }
    Q_INVOKABLE void stopScheduling() {
        if (stopping_) return;
        stopping_ = true;
        recoveryClosing_.store(true);
        recoveryStop_.request_stop();
        inspectionStop_.request_stop();
        cancelAllocation(true);
    }
    std::uint64_t generation() const { return generation_; }
signals:
    void allocationChanged();
    void allocationLoginStarted(AccountController* account, QPrivateSignal);
    void selectionChanged();
    void selectionTextChanged();
    void remoteRootChanged();
    void metadataChanged();
    void changed();
    void throughputChanged();
    void batchAdded();
    void restored();
    void recoveryFailed(QString id, QString name, QString reason);
private:
    friend class AccountController;
    friend class AccountBook;
    UploadRequest request_;
    QList<UploadRequest> pendingRequests_;
    UploadStart rememberRequest(const void* batch);
    bool writeFailed_ = false;
    QSet<QByteArray> reconnect_;
    QSet<QByteArray> failedPlans_;
    QHash<const void*, QByteArray> activeCuts_;
    bool recoveringCut_ = false;
    core::StopSource recoveryStop_;
    cleanup::Keep recoveryKeep_ = std::make_shared<std::atomic_bool>(true);
    std::atomic_bool recoveryClosing_{false};
    void abandonCut(const void* batch);
    void recoverCuts(UploadJournal& journal, const cleanup::Progress& progress);
    QStandardItemModel splitRows_;
    cleanup::Progress splitProgress();
    imports::Resolver importResolver() const;
#ifdef MB2_DESKTOP_TEST
    friend struct AccountTest;
    imports::Resolver resolveFixture_;
#endif
    struct AllocationRun;
    std::shared_ptr<AllocationRun> allocation_;
    QString allocationMessage_;
    QString spaceAccount_;
    void allocate(const QList<QUrl>& files, const QVariantList& sessions, int partMiB,
                  bool splitFolder, bool together, bool share, int onlyPart, std::string remotePath,
                  bool includeMetadata, bool checksum, bool removeOriginal, bool removeUploaded, qint64 folderCap, bool createParts, bool verifyParts);
    void advanceAllocation();
    void endAllocation(QString message);
    std::optional<QHash<quint64, qint64>> reservations_;
    qint64 reserved(quint64 identity);
    QThreadPool planner_, cutter_;
    QHash<const void*, QHash<quint64, qint64>> cuttingBytes_;
    UploadStart reserveParts(const void* batch, const std::vector<mega_service::UploadItem>& items,
                      const QList<AccountController*>& accounts, bool cloudRoot, bool share,
                      bool removeOriginal, bool removeUploaded, bool verifyParts, cleanup::Ready& ready, const UploadTarget* target = nullptr);
    core::StopSource inspectionStop_;
    bool inspecting_ = false;
    QString selectionText_;
    video::Metadata video_;
    video::Reports reports_;
    qsizetype reportBytes_ = 0;
    bool videoSelected_ = false, folderVideos_ = false;
    QList<QUrl> selectionFiles_;
    std::optional<mega_service::UploadSelection> selection_;
    struct Reviewed {
        std::shared_ptr<const mega_service::UploadSelection> original;
        std::vector<bool> checked;
        QList<QUrl> files;
        QString remoteRoot;
    };
    Reviewed reviewed_, parked_;
    UploadReview review_{this};
    void inspectSelection(const QList<QUrl>& files, Reviewed review, bool inlineEdit = false);
    bool acceptsDraft(const QList<QUrl>& files) const {
        return !reviewed_.original || (selection_ && selectionFiles_ == files);
    }
    bool overlaps(const std::vector<mega_service::UploadItem>& batch,
                  const QList<AccountController*>& accounts, bool cloudRoot = false, const UploadTarget* target = nullptr) const;
    struct Job {
        QPointer<AccountController> account;
        UploadRecord record;
        bool detached = false;
        bool explicitRetry = false;
        bool frozen = false;
        bool awaitingCommit = false;
        bool resetProgress = false;
    };
    int findSession(const UploadRecord& record, const QVariantList& sessions) const;
    bool restartActive(AccountController* account, const UploadRecord& original);
    static QVariantMap cleanupInfo(const UploadRecord& record, bool active = false);
    UploadRecord jobById(const QByteArray& id) const;
    void changeCleanup(const UploadRecord& original, std::string version);
    void finishAppend(const QSet<QByteArray>& ids, bool saved);
    void dispatch();
    UploadStart persist(std::function<void(UploadJournal&)> operation, UploadRecord starting = {},
                        std::function<void(bool)> acknowledged = {});
    void dropRecords(QList<QByteArray> ids);
    void releaseFrozen(const QSet<QByteArray>& ids);
    void detach(AccountController* account);
    QThreadPool storage_;
    std::unique_ptr<UploadJournal> journal_;
    QHash<AccountController*, UploadRecord> activeRecords_;
    QString storageWarning_;
    bool durable_ = false, restoring_ = false, trackResults_ = false;
    Job take(int row);
    void discard(AccountController* account);
    std::deque<Job> jobs_;
    QTimer meterTimer_;
    QList<AccountController*> running_;
    QSet<AccountController*> held_;
    int limit_ = 3;
    int totalSlots_ = core::SlotBudget::initial;
    std::shared_ptr<mega_service::UploadCapacity> capacity_ = std::make_shared<mega_service::UploadCapacity>(totalSlots_);
    std::uint64_t generation_ = 0;
    bool suspended_ = false, stopping_ = false, dispatching_ = false;
};
} // namespace mb2::desktop
