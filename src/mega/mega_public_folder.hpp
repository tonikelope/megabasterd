#pragma once

#include "mega/mega_service.hpp"
#include "mega/import_source.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mega { class MegaDownloadRouteProvider; }

namespace mb2::mega_service {

enum class PublicFolderStatus {
    success,
    invalidInput,
    invalidLink,
    invalidState,
    notFound,
    timedOut,
    cancelled,
    sdkError,
};

struct PublicFolderResult {
    PublicFolderStatus status;
    int sdkError = 0;
};

enum class PublicFolderNodeKind { file, folder, other };

struct PublicFolderNode {
    std::uint64_t handle;
    PublicFolderNodeKind kind;
    std::string displayName;
    std::int64_t bytes;
};

struct PublicFolderOpen {
    PublicFolderResult result;
    std::optional<PublicFolderNode> root{};
    std::optional<PublicFolderNode> requestedNode{};
};

struct PublicFolderPage {
    PublicFolderResult result;
    std::vector<PublicFolderNode> nodes{};
    std::optional<std::size_t> nextOffset{};
};

struct PublicFolderSelection {
    PublicFolderResult result;
    std::optional<PublicFolderNode> file{};
};

struct PublicFolderDownload {
    FileResult transfer;
    bool sessionOpen;
};

[[nodiscard]] bool isPublicFolderLink(std::string_view link) noexcept;

// Invoke on a worker thread. Keep the existing private cache directory alive until the
// session is destroyed. Node handles and selections belong to the currently opened share.
class MegaPublicFolderSession {
  public:
    explicit MegaPublicFolderSession(std::filesystem::path privateCacheDirectory);
    ~MegaPublicFolderSession();

    MegaPublicFolderSession(const MegaPublicFolderSession &) = delete;
    MegaPublicFolderSession &operator=(const MegaPublicFolderSession &) = delete;

    [[nodiscard]] bool isOpen() const noexcept;

    [[nodiscard]] PublicFolderOpen open(std::string_view httpsLink, core::StopToken stop = {},
                                        std::chrono::milliseconds timeout = std::chrono::seconds{
                                            60}, const PublicLinkGrant* account = nullptr);

    // Returns a page of at most 512 children, with folders first. Revisit the first page
    // after the folder contents change.
    [[nodiscard]] PublicFolderPage listChildren(std::uint64_t parentHandle, std::size_t offset,
                                                std::size_t pageSize, core::StopToken stop = {});

    [[nodiscard]] PublicFolderSelection selectFile(std::uint64_t fileHandle,
                                                   core::StopToken stop = {});

    // The caller owns an existing private, empty staging directory. A successful transfer returns
    // the staged file. An interrupted, unacknowledged SDK transfer closes the folder session.
    // The observer runs on the SDK worker thread and must not re-enter the session.
    [[nodiscard]] PublicFolderDownload downloadFile(
        std::uint64_t fileHandle, const std::filesystem::path &privateEmptyStagingDirectory,
        core::StopToken stop = {}, std::chrono::milliseconds timeout = std::chrono::minutes{30},
        DownloadProgressObserver observer = {},
        std::shared_ptr<mega::MegaDownloadRouteProvider> provider = {},
        TransferControl control = {}, int connections = 0, core::Bandwidth bandwidth = {});

    void close();

  private:
    friend ImportGrant resolvePublicImport(std::string_view, const std::filesystem::path&,
        const std::shared_ptr<const AccountProxy>&, core::StopToken, bool);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mb2::mega_service
