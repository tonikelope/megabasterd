#pragma once

#include "core/cancellation.hpp"
#include "mega/mega_service.hpp"
#include "mega/upload_plan.hpp"
#include "mega/import_source.hpp"
#include "mega/slow_upload.hpp"
#include "mega/upload_capacity.hpp"
#include "platform/credential_store.hpp"
#include "smartproxy/proxy_endpoint.hpp"

#include <atomic>
#include <chrono>
#include <array>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mb2::mega_service {

enum class AccountStatus {
    success,
    invalidInput,
    invalidState,
    identityMismatch,
    mfaRequired,
    expiredSession,
    timedOut,
    cancelled,
    sdkError,
    credentialFailure,
};

enum class NodeIssue { none, nameTaken, unavailable, noSpace };

struct AccountResult {
    [[nodiscard]] NodeIssue nodeIssue() const noexcept;
    AccountStatus status;
    int sdkError = 0;
    std::optional<platform::CredentialStatus> credentialStatus{};
};

struct UploadFolderResult {
    AccountResult result;
    std::optional<std::uint64_t> handle{};
    bool created = false;
};

enum class RemoteNodeKind { file, folder, other };

struct RemoteNode {
    std::uint64_t handle;
    RemoteNodeKind kind;
    std::string displayName;
    std::int64_t bytes;
    std::optional<std::uint64_t> publicHandle{};
    bool activeLink = false;
};

struct DriveItem {
    std::uint64_t handle;
    std::string name;
    bool folder;
};

struct DriveSelection {
    std::uint64_t identity;
    std::uint64_t parent;
    std::vector<DriveItem> items;
    bool move;
};

struct DriveDestination {
    std::uint64_t identity;
    std::uint64_t folder;
    // An empty name denotes the cloud root. Other folders must still match the displayed name.
    std::string name;
};

enum class DriveFailure {
    none, invalid, unavailable, cancelled, conflict, destination, noSpace, protectedItem, unverified, sdk
};

struct DriveResult {
    DriveFailure failure = DriveFailure::none;
    std::size_t placed = 0;
    std::size_t trashed = 0;
    std::size_t deleted = 0;
};

enum class LinkAction { create, copy, revoke, copyAll };

struct LinkTarget {
    std::uint64_t parent;
    std::uint64_t handle;
    std::string name;
    std::optional<std::uint64_t> publicHandle;
    bool folder = false;
};

struct LinkResult {
    AccountResult result{AccountStatus::invalidInput};
    std::size_t completed{};
    std::vector<platform::Secret> links{};
};

// Retain a fixed-size review per account. The full tree is read again on the
// account worker before changing links, including nodes already in the desired state.
struct DriveLinkReview {
    std::uint64_t identity = 0;
    LinkAction action = LinkAction::create;
    std::uint32_t files = 0, folders = 0;
    std::array<unsigned char, 32> digest{};
    [[nodiscard]] std::uint32_t size() const { return files + folders; }
    bool operator==(const DriveLinkReview&) const = default;
};

struct DriveLinkBatch {
    DriveLinkReview approved;
    core::StopToken cancel; // Stop between requests, without invalidating the active session.
    std::function<void(std::size_t, std::uint64_t)> progress;
};

struct DriveNode {
    RemoteNode node;
    std::uint64_t parent;
    std::string publicHandle;
};

struct DriveSnapshot {
    static constexpr std::size_t maxNodes = 500000;
    static constexpr std::size_t maxNameBytes = 64 * 1024 * 1024;
    std::uint64_t root{};
    std::uint64_t identity{};
    std::vector<DriveNode> nodes;
};

// Exact contents presented for a single-account, two-confirmation erase.
// The SDK Vault and incoming shares are outside this scope.
struct EmptyDrivePreview {
    struct Entry {
        std::uint64_t id, parent;
        std::string name;
        std::int64_t size, modified;
        int versions;
        bool folder;
        bool operator==(const Entry&) const = default;
    };
    std::uint64_t identity = 0, root = 0, bin = 0;
    std::int64_t used = -1;
    std::vector<Entry> entries;
    bool operator==(const EmptyDrivePreview&) const = default;
};

struct RootPage {
    AccountResult result;
    std::vector<RemoteNode> nodes{};
    std::optional<std::size_t> nextOffset{};
    std::optional<RemoteNode> folder{};
};

using UploadProgressObserver = DownloadProgressObserver;
// The SDK adapter supplies a read-only snapshot and two fresh paths inside the staging directory.
// The desktop codec never needs access to a MEGA session or the source directory.
using UploadPreviewWriter = bool (*)(const std::filesystem::path&, std::string_view,
                                     const std::filesystem::path&, const std::filesystem::path&, core::StopToken);

enum class UploadDisposition { none, published, staged, unknown };

struct AccountUploadResult {
    AccountResult result;
    std::optional<RemoteNode> node{};
    std::int64_t bytes = 0;
    bool sessionOpen = false;
    UploadDisposition disposition = UploadDisposition::none;
    std::string stagingName{};
    std::optional<std::uint64_t> stagingFolderHandle{};
    bool targetOverridden = false;
    bool treeConflict = false;
    bool receiptFailed = false;
};

// An explicit proxy is pinned for the lifetime of a single signed-in SDK session.
struct AccountProxy {
    smartproxy::ProxyEndpoint endpoint;
    std::string username;
    platform::Secret password;
    [[nodiscard]] bool valid() const;
};
using AccountRoute = std::shared_ptr<const AccountProxy>;

// Run account operations on a worker thread. Keep their private cache directory alive
// until after the session is destroyed. It must be an existing dedicated directory.
class DriveDownloads;
class MegaAccountSession {
  public:
    explicit MegaAccountSession(std::filesystem::path privateCacheDirectory, AccountRoute route = {},
                                std::shared_ptr<DriveDownloads> downloads = {});
    ~MegaAccountSession();

    MegaAccountSession(const MegaAccountSession &) = delete;
    MegaAccountSession &operator=(const MegaAccountSession &) = delete;

    [[nodiscard]] bool isOpen() const;
    [[nodiscard]] std::uint64_t identity() const;
    [[nodiscard]] std::string accountEmail() const;
    [[nodiscard]] AccountResult requestOwnEmail(std::uint64_t expected, std::string& email,
                                                 core::StopToken stop);
    [[nodiscard]] platform::Secret recoveryKey(std::uint64_t expected, std::string_view password) const;

    [[nodiscard]] AccountResult login(std::string_view email, std::string_view password,
                                      std::string_view mfaPin = {}, core::StopToken stop = {},
                                      std::chrono::milliseconds timeout = std::chrono::seconds{60});

    [[nodiscard]] AccountResult
    fastLogin(std::span<const std::byte> sessionToken, core::StopToken stop = {},
              std::chrono::milliseconds timeout = std::chrono::seconds{60});

    [[nodiscard]] AccountResult
    restoreSession(platform::CredentialId id, core::StopToken stop = {},
                   std::chrono::milliseconds timeout = std::chrono::seconds{60});
    [[nodiscard]] std::shared_ptr<const int> pinUploadRoute();
    // Authenticate a separate upload SDK without changing the account SDK's proxy.
    [[nodiscard]] AccountResult openUploadSession(MegaAccountSession& source, std::uint64_t expected,
                                                  core::StopToken stop);
    [[nodiscard]] AccountResult saveSession(platform::CredentialId id);

    [[nodiscard]] AccountResult fetchNodes(core::StopToken stop = {},
                                           std::chrono::milliseconds timeout = std::chrono::seconds{
                                               60});

    // Publish only a session whose address and account identity the caller has verified.
    [[nodiscard]] bool allowPrivateDownloads(std::uint64_t verifiedIdentity);

    // Pages hold at most 512 nodes. Refresh from offset zero if the remote tree changes.
    [[nodiscard]] RootPage listRootPage(std::size_t offset, std::size_t pageSize,
                                        core::StopToken stop = {});
    [[nodiscard]] RootPage listFolderPage(std::uint64_t folderHandle, std::size_t offset,
                                          std::size_t pageSize, core::StopToken stop = {});

    // Resolve only owned Cloud Drive nodes under the expected parent. Never replace another item.
    [[nodiscard]] DriveResult transferNodes(MegaAccountSession& destination, const DriveSelection& selection,
                                            const DriveDestination& target, core::StopToken stop = {});
    [[nodiscard]] std::optional<EmptyDrivePreview> previewEmptyDrive(core::StopToken stop = {});
    [[nodiscard]] DriveFailure emptyDrive(const EmptyDrivePreview& confirmed, core::StopToken stop = {});
    [[nodiscard]] DriveResult deleteNodes(const DriveSelection& selection, core::StopToken stop = {});
    [[nodiscard]] static std::string encodeNodeHandle(std::uint64_t handle);
    [[nodiscard]] static std::optional<std::uint64_t> decodePublicHandle(std::string_view text);
    [[nodiscard]] UploadFolderResult ensureUploadFolder(std::uint64_t parent, std::string_view directory,
                                                         core::StopToken stop = {}, const std::atomic_bool* pause = nullptr,
                                                         bool createMissing = true);
    [[nodiscard]] AccountResult createFolder(std::uint64_t parent, const std::string& name,
                                              core::StopToken stop = {});
    [[nodiscard]] AccountResult renameNode(std::uint64_t parent, std::uint64_t handle,
                                          const std::string& expected, const std::string& name,
                                          core::StopToken stop = {});

    // Creation is always read-only. Copy never enables or renews a public link.
    [[nodiscard]] std::optional<LinkTarget> uploadedTarget(std::uint64_t identity, std::uint64_t handle);
    [[nodiscard]] LinkResult manageLinks(LinkAction action, std::span<const LinkTarget> targets,
                                         core::StopToken stop = {});

    [[nodiscard]] std::optional<DriveLinkReview> reviewDriveLinks(LinkAction action, core::StopToken stop = {});
    // Bulk operations never collect link keys or change an existing link's permissions.
    [[nodiscard]] LinkResult changeDriveLinks(const DriveLinkBatch& batch, core::StopToken stop = {});

    struct Storage {
        AccountResult result;
        std::uint64_t identity{};
        std::int64_t available = -1;
        std::int64_t used = -1;
        std::int64_t capacity = -1;
    };
    // Visit the SDK's current Cloud Drive in memory, without fetching files or link keys.
    [[nodiscard]] std::optional<DriveSnapshot> snapshot(core::StopToken stop = {});
    [[nodiscard]] platform::Secret webSession(std::uint64_t expected, core::StopToken stop);
    [[nodiscard]] Storage storage(core::StopToken stop = {});

    [[nodiscard]] AccountUploadResult importPublic(const ImportGrant& grant, std::uint64_t folderHandle,
                                                    core::StopToken stop = {});
    [[nodiscard]] AccountUploadResult uploadTree(const std::filesystem::path& source,
        const std::vector<UploadTreeEntry>& tree, std::int64_t bytes, std::uint64_t destination,
        core::StopToken stop, UploadProgressObserver observer, const std::atomic_bool* pause,
        int connections, core::Bandwidth bandwidth, UploadPreviewWriter previews = nullptr,
        UploadReceipts* receipts = nullptr, SaveUploadReceipt save = {}, UploadRecovery recovery = {},
        const std::string& remoteRoot = {}, UploadCapacity* capacity = nullptr);

    // Upload one absolute, regular local file to a folder from this account's Cloud Drive.
    // The observer runs on the SDK worker thread and must not call this session.
    // Publishing renames only the uploaded node. Other clients can still create duplicate names.
    // A staged or unknown result may leave a file under stagingName. Refresh before retrying.
    // MEGA may place the staged file in the Rubbish Bin if the selected folder disappears.
    // A published handle makes the call verification-only. A new upload records
    // its handle after publication and before optional previews and link sharing.
    [[nodiscard]] AccountUploadResult
    uploadFile(const std::filesystem::path &localFile, std::uint64_t folderHandle,
               core::StopToken stop = {},
               std::chrono::milliseconds timeout = std::chrono::minutes{30},
               UploadProgressObserver observer = {}, const std::atomic_bool* pause = nullptr,
               int connections = 4, core::Bandwidth bandwidth = {},
               std::optional<UploadPart> part = {}, UploadPreviewWriter previews = nullptr,
               UploadRecovery recovery = {}, std::optional<std::uint64_t> publishedHandle = {},
               SaveUploadReceipt save = {});

    // Only for disposable logins owned by a single account check.
    void endTemporarySession() noexcept;

    // Leave the remote session and any explicitly stored token valid.
    [[nodiscard]] AccountResult
    localSignOut(core::StopToken stop = {},
                 std::chrono::milliseconds timeout = std::chrono::seconds{60});

  private:
    [[nodiscard]] LinkResult processLinks(LinkAction action, std::span<const LinkTarget> targets,
                                          core::StopToken stop, const DriveLinkBatch* batch);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mb2::mega_service
