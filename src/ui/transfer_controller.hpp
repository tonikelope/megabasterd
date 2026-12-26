#pragma once
#include <QSet>
#include <QHash>

#include "core/cancellation.hpp"
#include "platform/credential_store.hpp"
#include "upload_link.hpp"
#include "link_clipboard.hpp"
#include "transfer_meter.hpp"
#include "upload_journal.hpp"
#include "link_account.hpp"
#include "private_download_item.hpp"
#include "download_waits.hpp"
#include "persistence/transfer_store.hpp"

#include <QAbstractListModel>
#include <QByteArray>
#include <QLockFile>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <QSortFilterProxyModel>
#include <QUrl>
#include <QDir>
#include <QVector>

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mb2::desktop {

struct InboxBatch;

class ProxyController;
class DesktopPreferences;
class FileTools;

class TransferController;

class HistoryModel final : public QAbstractListModel
{
public:
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

    bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;
    void restore(persistence::HistoryPage page);
    std::string idAt(int row) const;
    int rowForId(const std::string& id) const;
    void remove(const std::string& id);
    void add(std::vector<persistence::HistoryEntry> history);

private:
    friend class TransferController;
    TransferController* owner_{};
    QModelIndex result(const std::string& id) const;
    void refreshResult(const std::string& id);
    // Absolute positions keep both ends of a paged deque cheap to extend.
    std::unordered_map<std::string, std::int64_t> positions_;
    std::int64_t firstPosition_ = 0;
    void indexRows(int begin, int end);
    std::deque<persistence::HistoryEntry> history_;
    std::optional<persistence::HistoryCursor> older_;
    std::string oldestLink_;
    std::size_t loadedLinks_ = 0;
    bool fetching_ = false;
    void appendPage(persistence::HistoryPage page);
};

class TransferController final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool systemDark READ systemDark NOTIFY systemPaletteChanged)
    Q_PROPERTY(QUrl defaultFolder READ defaultFolder CONSTANT)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)
    Q_PROPERTY(bool canClearHistory READ canClearHistory NOTIFY queueChanged)
    Q_PROPERTY(QString historyMessage READ historyMessage NOTIFY historyMessageChanged)
    Q_PROPERTY(QAbstractItemModel* history READ history CONSTANT)
    Q_PROPERTY(bool canQueue READ canQueue NOTIFY queueChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY queueChanged)
    Q_PROPERTY(int activeCount READ activeCount NOTIFY queueChanged)
    Q_PROPERTY(int runningCount READ runningCount NOTIFY queueChanged)
    Q_PROPERTY(int pausedCount READ pausedCount NOTIFY queueChanged)
    Q_PROPERTY(int reconnectableCount READ reconnectableCount NOTIFY throughputChanged)
    Q_PROPERTY(bool hasFrozen READ hasFrozen NOTIFY queueChanged)
    Q_PROPERTY(bool suspended READ suspended NOTIFY queueChanged)
    Q_PROPERTY(QAbstractItemModel* downloads READ downloads CONSTANT)
    Q_PROPERTY(QAbstractItemModel* uploads READ uploads CONSTANT)
    Q_PROPERTY(qint64 publicQuotaUntil READ publicQuotaUntil NOTIFY serviceWaitsChanged)
    Q_PROPERTY(QString publicQuotaTime READ publicQuotaTime NOTIFY serviceWaitsChanged)
    Q_PROPERTY(QString downloadActivity READ downloadActivity NOTIFY throughputChanged)
    Q_PROPERTY(QString downloadSpeed READ downloadSpeed NOTIFY throughputChanged)
    Q_PROPERTY(bool hasDownloadLinks READ hasDownloadLinks NOTIFY queueChanged)
    Q_PROPERTY(bool hasHistoryDownloadLinks READ hasHistoryDownloadLinks NOTIFY queueChanged)
    Q_PROPERTY(bool hasUploadLinks READ hasUploadLinks NOTIFY queueChanged)
    Q_PROPERTY(int finishedCount READ finishedCount NOTIFY queueChanged)
    Q_PROPERTY(int queuedCount READ queuedCount NOTIFY queueChanged)

public:
    explicit TransferController(QObject* parent = nullptr);
    explicit TransferController(std::filesystem::path historyPath, QObject* parent = nullptr);
    const std::filesystem::path& historyPath() const noexcept { return historyPath_; }
    ~TransferController() override;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] bool systemDark() const;
    [[nodiscard]] QUrl defaultFolder() const;
    [[nodiscard]] QString message() const;
    [[nodiscard]] QString historyMessage() const;
    [[nodiscard]] QAbstractItemModel* history();
    [[nodiscard]] qint64 publicQuotaUntil() const;
    Q_INVOKABLE void retryDirectQuota();
    [[nodiscard]] QString publicQuotaTime() const;
    [[nodiscard]] bool canQueue() const;
    [[nodiscard]] bool busy() const;
    [[nodiscard]] int activeCount() const;
    [[nodiscard]] int runningCount() const;
    [[nodiscard]] int pausedCount() const;
    [[nodiscard]] int queuedCount() const;

    [[nodiscard]] QString downloadActivity() const;
    [[nodiscard]] QString downloadSpeed() const;
    [[nodiscard]] bool suspended() const noexcept { return suspended_; }
    bool hasFrozen() const;
    Q_INVOKABLE void unfreeze();
    Q_INVOKABLE void suspendAll(bool paused);
    Q_INVOKABLE void pause(int row, bool paused);
    [[nodiscard]] int reconnectableCount() const;
    Q_INVOKABLE bool reconnectDownload(int row);
    Q_INVOKABLE int reconnectActiveDownloads();
    Q_INVOKABLE bool moveTransfer(int row, int target);
    Q_INVOKABLE bool usesDownloadAccount(const QString& link) const;
    Q_INVOKABLE bool isMegaCrypter(const QString& link) const;
    Q_INVOKABLE void unlockLink(const QString& id, const QString& password);
    Q_INVOKABLE bool validateLink(const QString& link);
    Q_INVOKABLE void clearLinkError();
    Q_INVOKABLE bool enqueue(const QString& link, const QUrl& localPath);
    Q_INVOKABLE bool enqueue(const QString& link, const QUrl& localPath, bool requireProxy);
    struct FolderItem { std::uint64_t handle; QString relative; int depth; QByteArray source; bool wholeFolder = false; };
    bool enqueueFolder(const QUrl& directory, const QVector<FolderItem>& files, bool proxy,
                       const LinkAccount& account = {});
    bool enqueuePrivate(const QVector<FolderItem>& files);
    void resumeAccount(quint64 identity);
    bool waitingForAccount(quint64 identity) const;
    bool needsAccount(quint64 identity) const;
    std::shared_ptr<mega_service::DriveDownloads> accountDownloads() const { return accountDownloads_; }
    bool hasDownloadLinks() const { return downloadLinks_ > 0; }
    bool hasUploadLinks() const { return uploadLinks_ > 0; }
    Q_INVOKABLE void retryHistory(const QString& id);
    int finishedCount() const { return rowCount() - activeCount() - queuedCount(); }
    Q_INVOKABLE void openDownloadFolder(int row);
    Q_INVOKABLE void openHistoryFolder(int row);
    Q_INVOKABLE void viewHistoryLink(int row);
    Q_INVOKABLE void copyOriginal(int row);
    Q_INVOKABLE void copyDownloadLinks();
    bool hasHistoryDownloadLinks() const;
    Q_INVOKABLE void copyHistoryDownloadLinks();
    Q_INVOKABLE QStringList selectableHistoryIds() const;
    Q_INVOKABLE void copyHistorySelection(const QStringList& ids, QObject* book, const QVariantList& sessions);
    Q_INVOKABLE void copyUploadLinks();
    Q_INVOKABLE void copyResultEmail(const QString& address);
    QString resolvedUploadText(const QString& resultId, const QString& url,
                               const LinkAccount& owner, quint64 node) const;
    Q_INVOKABLE void copyResultVideo(const QString& resultId) const;
    Q_INVOKABLE bool copyResultLink(const QString& resultId);
    Q_INVOKABLE void copyText(const QString& text) const;
    bool canDeleteUpload(const QString& id, const QByteArray& owner, const QString& node) const;
    void markUploadDeleted(const QString& id, const QByteArray& owner, const QString& node);
    void invalidateUploadLinks(quint64 identity, const QList<quint64>& nodes);
    Q_INVOKABLE void cancelDownloads();
    QAbstractItemModel* downloads() { return &downloadRows_; }
    QAbstractItemModel* uploads() { return &uploadRows_; }
    void recordUpload(QString name, qint64 bytes, bool complete, bool cancelled, int connections,
                      QString detail = {}, UploadLink link = {}, UploadRecord retry = {}, UploadSummary summary = {},
                      std::shared_ptr<UploadCommit> handoff = {});
    Q_INVOKABLE QString retryUploadId(int row) const;
    UploadRecord retryUploadRecord(const QString& id) const;
    void removeRetriedUpload(const QString& id);
    Q_INVOKABLE int sourceRow(int row, int filter) const;
    Q_INVOKABLE QString folderSpeed(const QString& root) const;
    Q_INVOKABLE QStringList folderContents(const QString& root) const;
    Q_INVOKABLE int folderFiles(const QString& root) const;
    Q_INVOKABLE QString speedText(qint64 rate) const;
    Q_INVOKABLE void dismissFinished(int filter = 0, int outcome = -1);
    Q_INVOKABLE void dismissResult(int row);
    Q_INVOKABLE void removeHistory(int row);
    Q_INVOKABLE void removeHistoryById(const QString& id);
    bool canClearHistory() const;
    Q_INVOKABLE void clearHistory();
    Q_INVOKABLE void cancel(int row);
    Q_INVOKABLE void retry(int row);
    Q_INVOKABLE void retryLegacy(const QString& id, const QString& destination, bool proxy);
    Q_INVOKABLE void setSchedule(int row, bool held, bool prioritized);
    Q_INVOKABLE bool savingSources() const;
    Q_INVOKABLE bool unsavedWork() const;
    Q_INVOKABLE void requestShutdown();
    void setPreferences(DesktopPreferences& preferences);
    void observeFileTools(FileTools& tools);
    void setProxyController(ProxyController& controller);

signals:
    void originalLinkReady(QString name, QString link);
    void passwordRequested(QString id, QString name, bool incorrect);
    void messageChanged();
    void confirmLegacyRetry(QString id, QString destination, bool proxy);
    void uploadLinkNotice(QString text);
    void historyMessageChanged();
    void throughputChanged();
    void queueChanged();
    void serviceWaitsChanged();
    void shutdownReady();
    void accountNeeded(quint64 identity, QString email);
    void finishedForList(bool upload, const QString& name, const QString& size, int outcome, const QString& labels = {});
    void transfersRecorded(bool successful, bool downloads, bool uploads, bool downloadFailed, bool uploadFailed);
    void partsReady(QString path, QStringList receipts);
    void transfersFinished(bool quit, bool downloads, bool uploads, bool downloadFailed, bool uploadFailed);
    void systemPaletteChanged();

private:
    enum class State { waiting, locked, running, cancelling, complete, cancelled, failed };
    enum class JobStorage { preparing, sessionOnly, vault };
    friend struct AccountTest;
    struct ActiveProgress : TransferMeter
    {
        mega_service::DownloadReconnect reconnect;
        mega_service::LimitNotice limit;
        std::atomic_bool sdkOwnsWait{false};
        bool sdkWaiting = false;
        bool reconnectDisplayed = false;
        unsigned traceId = 0;
        std::shared_ptr<std::atomic_int> delivering{};
        std::shared_ptr<std::atomic_int> connectionMeter{};
        // Only the UI timer updates these. The workers just publish byte counts.
        using Clock = std::chrono::steady_clock;
        std::optional<Clock::time_point> lastActivity;
        std::optional<Clock::time_point> lastAttempt;
        std::uint64_t activity = 0;
        std::int64_t lastBytes = -1;
        std::atomic_bool paused{false};
        std::atomic_bool preserveOnStop{false};
        std::array<std::int64_t, 3> displayed{-1, -1, 0};

    };

    struct Row
    {
        QString fileName;
        State state = State::waiting;
        QString detail;
        double progress = -1;
        qint64 speed = 0;
        qint64 seconds = -1;
        int connections = 0;
        std::string linkId{};
        std::shared_ptr<platform::Secret> temporarySource{};
        std::shared_ptr<persistence::PartialCleanup> localRecovery{};
        bool upload = false;
        std::string resultId{};
        UploadLink shared{};
        QVariantMap uploadDestination{};
        QString downloadTarget{};
        bool requireProxy = false;
        bool directFirst = false;
        bool retrying = false;
        UploadRecord retryUpload{};
        bool privateNode = false;
        persistence::DownloadOrigin origin = persistence::DownloadOrigin::unknown;
        std::shared_ptr<const UploadSummary> summary{};
        DownloadScope scope{};
        QString downloadAccount{};
        bool removingHistory = false;
        bool historyRemoved = false;
        int proxyCount = 0;
        int activeConnections = -1;
        qint64 totalBytes = -1;
        QString folderRoot{};
        int folderDepth = 0;

        void groupFolder(int depth)
        {
            if (origin != persistence::DownloadOrigin::folder || downloadTarget.isEmpty()) return;
            const auto path = QDir::fromNativeSeparators(downloadTarget);
            // Old queue records only know the immediate parent.
            folderDepth = depth > 0 && depth <= 128 ? depth : 1;
            const auto split = path.lastIndexOf('/');
            if (split <= 0) return;
            const auto directory = path.left(split);
            const auto name = directory.section('/', -folderDepth, -1);
            if (!name.isEmpty() && !name.startsWith('/')) folderRoot = directory.left(directory.size() - name.size()) + name.section('/', 0, 0);
        }

        const DownloadScope& waitScope() const {
            // SmartProxy jobs are anonymous. Observe their storage wait even
            // before the protected source and its API host are loaded.
            static const auto anonymous = DownloadScope::from({});
            return requireProxy && scope.storage.isEmpty() ? anonymous : scope;
        }

        bool finished() const {
            return state == State::complete || state == State::failed || state == State::cancelled;
        }

        bool canCopy() const {
            return upload ? shared.url != nullptr : !privateNode && (!linkId.empty() || temporarySource);
        }
    };
    void countLinks(int first, int last, int delta);
    int downloadLinks_ = 0, uploadLinks_ = 0;

    struct Job
    {
        int row;
        QByteArray link;
        QString path;
        std::string id;
        std::string fileName;
        JobStorage storage;
        persistence::DownloadRoute route = persistence::DownloadRoute::standard;
        persistence::DownloadSchedule schedule{};
        bool scheduleSaving = false;
        std::shared_ptr<platform::Secret> password{};
        bool passwordRequired = false;
        quint64 waitingAccount = 0;
        std::string resumeId{};
        std::filesystem::path temporaryFolder{};
        bool directFirst = false;
        qint64 directAfterMs = 0;
        int retrySlots = 0;
        void noteThrottle(mega_service::DownloadLimit limit, bool api, int slotsUsed) {
            if (api || limit.status != 429) return;
            // The previous retry may already have recovered some capacity.
            retrySlots = std::max(1, (slotsUsed > 0 ? slotsUsed : retrySlots) / 2);
        }
        bool wouldUseDirect(bool enabled, qint64 now) const {
            return enabled && (directFirst || (directAfterMs > 0 && now >= directAfterMs));
        }
        bool chooseDirect(bool enabled, qint64 now) {
            directFirst = wouldUseDirect(enabled, now);
            return directFirst;
        }
        bool consumeDirectQuota(mega_service::DownloadLimit limit, bool api) {
            if (!directFirst || api || limit.status != 509) return false;
            directFirst = false;
            return true;
        }
    };

    std::shared_ptr<mega_service::DriveDownloads> accountDownloads_ = std::make_shared<mega_service::DriveDownloads>();
    bool queueFiles(const QUrl& directory, const QVector<FolderItem>& files, bool proxy, bool privateNode,
                    const LinkAccount& account = {}, std::shared_ptr<InboxBatch> inbox = {});
    bool destinationInUse(const QString& path) const;
    QString legacyTarget(int row) const;
    void restartDownload(int row, QString newTarget = {}, bool proxy = false);
    void appendDownload(QString path, QByteArray link, bool proxy, QPersistentModelIndex previous = {},
                        bool wholeFolder = false, std::shared_ptr<InboxBatch> inbox = {}, std::string inboxId = {}, int folderDepth = 0);
    void setMessage(QString message, bool linkError = false);
    bool clearingHistory_ = false;
    std::unordered_set<std::string> pendingHistoryRemovals_;
    std::weak_ptr<AppClipboard::Work> historyCopy_;
    void removeUnreferencedResults();
    void changeHistory(std::string id);
    void finishHistoryRemoval(const std::string& id, bool saved);
    void setState(int row, State state, QString detail = {});
    [[nodiscard]] QString statusText(State state) const;
    friend class HistoryModel;
    friend class PublicFolderController;
    void rememberWait(const QByteArray& key, mega_service::DownloadLimit limit, Job* exhausted, bool providerApi);
    void updateWaits();
    const persistence::DownloadWait* serviceWait(int row) const;
    static QString waitMessage(const persistence::DownloadWait& wait, const QByteArray& providerApi = {});
    qint64 proxyRetryTime(const Job& job, qint64 now) const;
    bool dispatchable(const Job& job, qint64 now) const;
    void startNext();
    void prepareDownload(int row, std::string id, QString path, QByteArray link,
                         persistence::DownloadRoute route, QPersistentModelIndex previous, bool frozen,
                         std::shared_ptr<InboxBatch> inbox);
    void preparationDone(int row, bool stored, QByteArray link, std::string resumeId,
                         std::filesystem::path temporaryFolder);
    void notifySchedule(int row);
    void remapRows(int row, int target, int count = 1);
    void savePendingOrder();
    [[nodiscard]] bool canEditSchedule(const Job& job) const;
    bool canReconnect(int row) const;
    void refreshActiveProgress();
    void sampleActiveProgress(ActiveProgress::Clock::time_point now);
    void finish(int row, State state, QString detail, std::optional<Job> blocked = {});
    void restoreHistory();
    void restoreDownloadRetries(const std::vector<persistence::HistoryEntry>& entries);
    void restorationDone(persistence::HistoryPage history,
                         std::vector<persistence::HistoryEntry> visible,
                         std::vector<persistence::QueuedDownload> downloads,
                         std::shared_ptr<QLockFile> lock, bool success, bool ownedByAnother, UploadRetries retries);
    void recordHistory(std::vector<persistence::HistoryEntry> entries, UploadRecord retry = {},
                       std::shared_ptr<UploadCommit> handoff = {});
    void historyDone(std::vector<persistence::HistoryEntry> entries, bool success);
    static QString uploadClipboardText(const Row& item);
    void copyUploaded(std::optional<int> row);
    void copySources(std::optional<int> row, bool fromHistory = false,
                     const QSet<QString>& selected = {}, const QHash<QString,QString>& uploaded = {},
                     AppClipboard::Request request = {});
    void openDestination(const QPersistentModelIndex& pos, const QString& directory);
    void signalIfIdle();

    std::string appKey_;
    QUrl defaultFolder_;
    QString message_;
    bool linkError_ = false;
    QString historyMessage_;
    std::filesystem::path historyPath_;
    HistoryModel history_;
    QSortFilterProxyModel downloadRows_;
    QSortFilterProxyModel uploadRows_;
    int storageTasks_ = 0;
    bool queueInitialized_ = false;
    bool ownedByAnother_ = false;
    bool vaultNoticeShown_ = false;
    std::shared_ptr<QLockFile> queueLock_;
    QVector<Row> rows_;
    // Row IDs are immutable after insertion. Only the UI thread reads the model.
    mutable std::unordered_map<std::string, int> resultRows_;
    mutable int indexedRows_ = 0;
    [[nodiscard]] int resultRow(const std::string& id) const;
    void checkQuotaConnection(quint64 incident, int attempt);
    void releaseDirectQuota(bool automatic);
#ifdef MB2_DESKTOP_TEST
    QUrl quotaFixture_;
#endif
    quint64 quotaIncident_{};
    std::deque<Job> pending_;
    struct Running {
        QString path;
        core::StopSource stop;
        std::shared_ptr<ActiveProgress> progress;
        bool routed;
        bool volatileSource = false;
        bool manuallyPaused = false;
        qint64 directRetryMs = 0;
    };
    std::map<int, Running> active_;
    bool orderDeferred_ = false;
    bool suspended_ = false;
    int maxConcurrent = 3;
    DesktopPreferences* preferences_ = nullptr;
    QPointer<ProxyController> proxyController_;
    bool shuttingDown_ = false;
    DownloadWaits waits_;
    QTimer waitTimer_;
    QTimer directTimer_;
    QTimer progressTimer_;
    QThreadPool pool_;
    QThreadPool storagePool_;
};

} // namespace mb2::desktop
