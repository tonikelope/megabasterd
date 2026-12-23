#pragma once
#include "mega/upload_checkpoint_store.hpp"
#include "core/cancellation.hpp"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <memory>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mb2::mega_service {
struct ImportSource;
// Queue rows (including generated parts) and nodes inside a folder have
// different costs. A folder manifest occupies one row, regardless of depth.
inline constexpr std::size_t uploadEntryLimit = 10000;
struct UploadPart {
    std::int64_t sourceBytes = 0;
    std::int64_t offset = 0;
    std::int64_t bytes = 0;
    int index = 1;
    int count = 1;
    std::filesystem::file_time_type modified{};
    [[nodiscard]] std::string suffix() const;
};
struct UploadTreeEntry {
    std::filesystem::path relative;
    bool directory;
    UploadPart part{};
};
// Index by immutable manifest ordinal. Files may finish out of order.
// A hole is never a handle, and an unconfirmed folder cannot have children.
inline constexpr std::uint64_t pendingMember = ~std::uint64_t{0};
using UploadReceipts = std::vector<std::uint64_t>;
using SaveUploadReceipt = std::function<void(std::size_t, std::uint64_t)>;
// Shared by the parts of a video and its result. Only the formatted, compressed
// display report is eligible for encrypted storage. Never store raw probe JSON.
struct UploadVideo {
    std::string labels;
    std::string compressedReport;
};
using UploadVideoInfo = std::shared_ptr<const UploadVideo>;

struct UploadItem {
    std::filesystem::path source;
    UploadPart part;
    std::size_t target;
    std::vector<UploadTreeEntry> tree{}; // Parent before children, empty for an individual file.
    std::string remoteDirectory{}; // Relative to the queued parent handle, without outer slashes.
    // Generated reports keep the original file stamp. Materialise only the report at dispatch.
    std::string generatedText{};
    std::shared_ptr<const ImportSource> remote{};
    std::string remoteRoot{}; // Optional name of a local folder's root node on MEGA.
    // Explicit, per-job consent is bound to the exact local file version.
    std::string removeVersion{};
    bool detachedReport = false;
    // One-shot transient action, consumed only after all split jobs are saved.
    std::function<bool()> retireOriginal{};
    // Presentation only. Never change the path used by the SDK or cleanup.
    UploadVideoInfo video{};
    [[nodiscard]] std::int64_t uploadBytes() const noexcept {
        return generatedText.empty() ? part.bytes : static_cast<std::int64_t>(generatedText.size());
    }
};
enum class PlanError { none, unreadable, capacity, tooMany, cancelled, conflict };
struct UploadBranch {
    std::int64_t bytes = 0;
    std::vector<UploadTreeEntry> entries;
};
struct UploadSelection {
    struct Source {
        std::filesystem::path path;
        UploadPart part{};
        std::vector<UploadBranch> branches{}; // Nonempty for every directory, including empty ones.
        std::shared_ptr<const ImportSource> remote{};
    };
    PlanError error = PlanError::none;
    std::vector<Source> sources{};
    std::size_t files = 0, folders = 0;
    std::int64_t bytes = 0;
    std::string remoteRoot{};
    [[nodiscard]] bool validRoot() const;
};
using ScanProgress = std::function<void(std::size_t, std::size_t, std::int64_t)>;
[[nodiscard]] UploadSelection inspectUploads(const std::vector<std::filesystem::path>& files,
                                             core::StopToken stop = {}, const ScanProgress& progress = {});
// One flag per source followed by its entries in inspection order.
// A partially selected directory is included along with its checked children.
// No directory is enumerated again while applying or planning this selection.
[[nodiscard]] UploadSelection filterUploads(const UploadSelection& inspected, const std::vector<bool>& keep,
                                             core::StopToken stop = {});
struct UploadPlan {
    PlanError error = PlanError::none;
    std::vector<UploadItem> items{};
};
[[nodiscard]] UploadPlan prepareUploads(UploadSelection selection, bool splitFolder = false,
                                        core::StopToken stop = {}, std::string_view remotePath = {});
// Expand only oversized directories, using the existing filtered manifest.
[[nodiscard]] UploadPlan splitUploadFolders(UploadPlan plan, std::int64_t maxBytes, core::StopToken stop = {});
[[nodiscard]] std::string_view relativeUploadPath(std::string_view path);
// MEGA stores NFC names. Keep the local path and the manifest's relative
// paths byte-for-byte unchanged when deriving a remote name.
[[nodiscard]] std::string canonicalUploadName(std::string name);
[[nodiscard]] bool distinctUploadNames(const std::vector<UploadTreeEntry>& tree, core::StopToken stop);
[[nodiscard]] std::string uploadBaseName(const std::filesystem::path& path);
[[nodiscard]] bool validUploadPath(std::string_view path);
[[nodiscard]] bool validUploadDirectory(std::string_view directory);
[[nodiscard]] bool validUploadName(std::string_view name);
[[nodiscard]] inline bool validUploadRoot(std::string_view name) {
    return name.empty() || (name.size() <= 255 && validUploadName(name));
}
[[nodiscard]] bool uploadSelectionUnchanged(const UploadItem& item, core::StopToken stop = {});
[[nodiscard]] bool walkUploadTree(const std::filesystem::path& source,
    const std::vector<UploadTreeEntry>& tree, std::uint64_t destination, core::StopToken stop,
    const std::function<std::optional<std::uint64_t>(const UploadTreeEntry&, std::uint64_t)>& visit);
struct CloseFile {
    void operator()(std::FILE *file) const noexcept { std::fclose(file); }
};

using FileReader = std::unique_ptr<std::FILE, CloseFile>;

[[nodiscard]] FileReader openUploadSource(const std::filesystem::path& path);
enum class CopyStatus { success, stopped, readError, writeError };
// A direct source must stay open until the SDK has finished with the path.
[[nodiscard]] CopyStatus prepareUploadSource(std::FILE* source, const std::filesystem::path& original,
    const std::filesystem::path& snapshot, std::int64_t offset, std::int64_t total,
    core::StopToken stop, std::chrono::steady_clock::time_point deadline,
    const UploadCheckpoints& storage, UploadCheckpointKey& scope, std::filesystem::path& input);
[[nodiscard]] CopyStatus copyUploadRange(std::FILE* source, const std::filesystem::path& destination,
    std::int64_t offset, std::int64_t bytes, core::StopToken stop,
    std::chrono::steady_clock::time_point deadline, UploadDigest* digest = nullptr);
} // namespace mb2::mega_service
