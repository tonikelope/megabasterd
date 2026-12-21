#pragma once

#include "core/cancellation.hpp"
#include "core/bandwidth.hpp"
#include "mega/transfer_control.hpp"
#include "mega/download_trace.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace mb2::smartproxy {
struct CatalogEntry;
}

namespace mb2::mega_service {

enum class Status {
    success,
    invalidInput,
    timedOut,
    cancelled,
    sdkError,
    unsafeDestination,
    routeUnavailable,
    temporaryUnavailable,
    routeCooling,
};

struct FileResult {
    Status status;
    int sdkError = 0;
    std::int64_t bytes = 0;
    std::filesystem::path path{};
    std::string displayName{};
};

struct DownloadProgress {
    std::int64_t transferredBytes;
    std::int64_t totalBytes;
    std::int64_t bytesPerSecond;
};

using DownloadProgressObserver = std::function<void(const DownloadProgress &)>;

class MegaPublicFolderSession;
struct PublicFolderDownload;

// Optional compatibility setting for the historical SDK constructor parameter.
std::string applicationKeyFromEnvironment();

// Both operations block the calling thread. Run them outside the UI thread.
FileResult inspectPublicFile(std::string_view appKey, std::string_view link,
                             core::StopToken stop = {},
                             std::chrono::milliseconds timeout = std::chrono::seconds{30},
                             const PublicLinkGrant* account = nullptr);

// The destination is an explicit filename selected locally by the caller.
// The observer runs on the SDK worker thread. Keep it short and non-blocking.
FileResult downloadPublicFile(std::string_view appKey, std::string_view link,
                              const std::filesystem::path &destinationFile,
                              core::StopToken stop = {},
                              std::chrono::milliseconds timeout = std::chrono::minutes{30},
                              DownloadProgressObserver observer = {}, TransferControl control = {},
                              int connections = 4, core::Bandwidth bandwidth = {});

struct SmartProxyOptions {
    int connectSeconds = 15;
    int cooldownSeconds = 300;
    bool randomOrder = false;
    int connections = 0;
    int crypterWorkers = 2;
    core::Bandwidth bandwidth{};
    bool rotateAfterSuccess = false;
    bool autoSlots = false;
    DownloadTrace trace{};
    int eligible = 0;
};

[[nodiscard]] bool supportsSmartProxyDownloads() noexcept;

// Requires a user-authorized snapshot for file data. Resolve vault credentials on the calling
// worker before starting the SDK. Distinguish a shared cooldown from missing configuration before service I/O.
FileResult downloadPublicFileViaSmartProxy(
    std::string_view appKey, std::string_view link, const std::filesystem::path &destinationFile,
    std::span<const smartproxy::CatalogEntry> authorizedRoutes, core::StopToken stop = {},
    std::chrono::milliseconds timeout = std::chrono::minutes{30},
    DownloadProgressObserver observer = {}, TransferControl control = {},
    SmartProxyOptions options = {});

// Select a file in the open folder session, validate it in private staging,
// and publish only to a fresh, explicitly chosen destination.
PublicFolderDownload downloadPublicFolderFile(
    MegaPublicFolderSession &folder, std::uint64_t fileHandle,
    const std::filesystem::path &destinationFile, core::StopToken stop = {},
    std::chrono::milliseconds timeout = std::chrono::minutes{30},
    DownloadProgressObserver observer = {},
    std::optional<std::span<const smartproxy::CatalogEntry>> routes = {}, SmartProxyOptions options = {},
    TransferControl control = {});

} // namespace mb2::mega_service
