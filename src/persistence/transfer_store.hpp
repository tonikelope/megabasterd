#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mb2::persistence {

namespace sqlite { class ManifestBlocks; }

enum class Direction { download = 0, upload = 1 };
enum class Outcome { completed = 0, failed = 1, cancelled = 2 };

// Stored as stable codes. Messages are translated only when displayed.
enum class FileAction { none = 0, split = 1, merge = 2, automaticMerge = 3 };
enum class FileStatus {
    success = 0, stopped = 1, invalid = 2, missing = 3, mismatch = 4, exists = 5, cleanupIncomplete = 6
};

enum class DownloadRoute { standard = 0, authorizedProxies = 1 };

// Presentation only. Authorization and routing always come from the protected source.
enum class DownloadOrigin { unknown = 0, mega = 1, crypter = 2, folder = 3, selection = 4 };

struct DownloadTarget {
    std::filesystem::path destination;
    DownloadRoute route;
    bool privateNode = false;
};

struct UploadTarget {
    std::string ownerKey, node;
    std::string label; // In-memory only. Never write an email address to the history table.
    std::string videoLabels{};
    bool deletedFromMega = false;
};

struct HistoryEntry {
    std::string transferId;
    std::chrono::sys_seconds finishedAt;
    Direction direction;
    Outcome outcome;
    std::int64_t bytes;
    std::string fileName;
    bool hasLink = false;
    // The local path is shared by the queue and the history. Keys stay in the vault.
    std::optional<DownloadTarget> visibleTarget{};
    bool hasUploadRetry = false;
    std::optional<UploadTarget> uploadTarget{};
    DownloadOrigin origin = DownloadOrigin::unknown;
    FileAction fileAction = FileAction::none;
    FileStatus fileStatus = FileStatus::success;
    bool historyRemoved = false;
    bool retryableDownload = false;
};

// Position in the existing terminal_transfer_recent index. Timestamps alone
// are ambiguous for folder batches. The anchor row need not still exist.
struct HistoryCursor {
    std::int64_t finishedAt, sequence;
    bool operator==(const HistoryCursor&) const = default;
};

struct HistoryPage {
    std::vector<HistoryEntry> entries;
    std::optional<HistoryCursor> older;
    // One sentinel keeps bulk copy available until the last public link is loaded.
    std::string oldestLink;
};

struct RecordedHistory {
    bool inserted;
    bool retiredDownload;
};

enum class QueueState { preparing = 0, ready = 1, retiring = 2 };

// This key is an opaque service identifier. Never persist URLs, user names,
// session tokens, proxy addresses or raw account IDs for scheduling.
struct DownloadWait {
    std::string scope;
    int status;
    std::int64_t untilMs;
    unsigned attempts;
};

struct DownloadSchedule {
    bool held = false;
    bool prioritized = false;
    bool frozen = false; // Held on admission, distinct from an individual hold.
    bool operator==(const DownloadSchedule&) const = default;
};

struct QueuedDownload {
    std::string transferId;
    std::filesystem::path destination;
    QueueState state;
    DownloadRoute route = DownloadRoute::standard;
    DownloadSchedule schedule{};
    bool privateNode = false;
    std::string resumeId{};
    std::filesystem::path temporaryFolder{};
    DownloadOrigin origin = DownloadOrigin::unknown;
    bool directFirst = false;
    std::int64_t directAfterMs = 0;
    int folderDepth = 0;
};

struct PartialCleanup {
    std::string transferId;
    std::filesystem::path destination;
    std::string resumeId;
    std::filesystem::path temporaryFolder{};
};

// Use one handle per owning worker. The credential vault owns links, keyed by transfer ID.
class TransferStore {
public:
    explicit TransferStore(const std::filesystem::path& database);
    ~TransferStore();

    TransferStore(const TransferStore&) = delete;
    TransferStore& operator=(const TransferStore&) = delete;

    // Only completed downloads can contribute a receipt. Clearing their history
    // also withdraws consent to automatically join these files later.
    [[nodiscard]] std::vector<std::string> registerPart(std::string_view transferId,
        std::string_view group, int position, int count, std::string_view stamp);

    // Recording a terminal event retires any matching queue entry in the same commit.
    // A replay preserves the first committed result.
    // On a failed terminal write keep the download out of dispatch. Recovery
    // returns only receipts whose history transaction still cannot commit.
    bool deferDownloadResult(const HistoryEntry& entry, bool retainPartial);
    std::vector<HistoryEntry> recoverDownloadResults(std::string_view id = {});
    // A single atomic save for a group of already cancelled downloads.
    std::vector<RecordedHistory> recordCancelledDownloads(std::span<const HistoryEntry> entries, bool retainPartial);
    void recordFileOperations(std::span<const HistoryEntry> entries);
    RecordedHistory record(const HistoryEntry& entry, bool retainLink = false,
                           std::span<const std::byte> encryptedRetry = {}, bool retainPartial = true);

    using RetryWriter = std::function<std::string(sqlite::ManifestBlocks&)>;
    RecordedHistory recordUploadRetry(const HistoryEntry& entry, const RetryWriter& writer);
    void visitUploadManifests(const std::function<void(std::string_view, std::span<const std::byte>,
                                                       sqlite::ManifestBlocks&)>& visit) const;

    struct UploadVault { std::string keyId; bool empty; };
    UploadVault uploadVault() const;
    void retireLegacyDetails(const std::function<bool(std::string_view)>& eraseKey);
    void createUploadVault(std::string_view keyId);
    void removeEmptyUploadVault(std::string_view keyId);
    void visitUploadData(
        const std::function<void(std::string_view, std::span<const std::byte>)>& visit) const;
    std::vector<std::string> dismissedLinks() const;
    void forgetLink(std::string_view id);
    void forgetLinks(std::span<const std::string> ids);
    std::vector<HistoryEntry> recent(std::size_t limit) const;
    HistoryPage historyPage(std::size_t limit, std::optional<HistoryCursor> before = {}) const;
    std::vector<std::string> olderLinkIds(HistoryCursor before) const;
    std::vector<HistoryEntry> visibleResults(std::optional<Direction> direction = {}) const;
    bool hasUploadResult(std::string_view id) const;
    void dismissResults(std::optional<Direction> direction = {}, std::optional<Outcome> outcome = {});
    bool dismissResult(std::string_view id);
    bool markUploadDeleted(std::string_view id, std::string_view owner, std::string_view node);
    // When History is the only view of finished downloads, their retry data
    // has no remaining owner after removal.
    enum class DownloadRetention { keepForQueue, removeWithHistory };
    bool removeHistory(std::string_view id, DownloadRetention downloads = DownloadRetention::keepForQueue);
    void clearHistory(DownloadRetention downloads = DownloadRetention::keepForQueue);
    static constexpr int maxQueueRows = 4096;

    [[nodiscard]] bool acceptedDownload(std::string_view id) const;
    bool prepareDownload(std::string_view id, const std::filesystem::path& destination,
                         DownloadRoute route = DownloadRoute::standard, bool privateNode = false,
                         bool frozen = false, const std::filesystem::path& temporaryFolder = {},
                         std::string_view replacing = {}, DownloadOrigin origin = DownloadOrigin::unknown,
                         bool directFirst = false, int folderDepth = 0);
    // Startup only. Until the new item is ready the original result owns the retry.
    void retireIncompleteReplacements();
    bool setDownloadReady(std::string_view id);
    // Claim a retry's existing workspace only after its replacement link is in the vault.
    std::string enableResume(std::string_view id, std::string_view previous = {},
                             std::filesystem::path* inheritedFolder = nullptr, std::string_view recovered = {});
    std::vector<PartialCleanup> discardedPartials() const;
    void forgetPartial(std::string_view id);
    bool updateDownloadSchedule(std::string_view id, DownloadSchedule schedule);
    bool unfreezeDownloads(const std::vector<std::string>& ids);
    bool orderDownloads(const std::vector<std::string>& ids);
    bool retireDownload(std::string_view id);
    bool forgetRetiredDownload(std::string_view id);
    std::vector<QueuedDownload> downloads() const;
    void rememberWait(const DownloadWait& wait, std::string_view exhaustedId = {},
                      std::int64_t directAfterMs = 0);
    void retryDirectQuota(std::string_view scope, std::int64_t nowMs);
    std::vector<DownloadWait> loadWaits(std::int64_t nowMs);

private:
    RecordedHistory recordInTransaction(const HistoryEntry& entry, bool retainLink,
                                        std::span<const std::byte> encryptedRetry, bool retainPartial, const RetryWriter& writer = {});
    class Database;
    std::unique_ptr<Database> database_;
};

} // namespace mb2::persistence
