#pragma once
#include "mega/mega_service.hpp"
#include <memory>

namespace mega { class MegaDownloadRouteProvider; struct DownloadCheckpoint; }

namespace mb2::mega_service::detail {
using Provider = std::shared_ptr<mega::MegaDownloadRouteProvider>;
struct RoutePreparation {
    Provider provider{};
    Status status = Status::routeUnavailable;
};
RoutePreparation prepareAuthorizedRoutes(std::span<const smartproxy::CatalogEntry>, core::StopToken, SmartProxyOptions&);
// A persistent workspace is supplied only after validating the destination.
// The provider keeps ownership and must clean up just its own files.
using ResumeStage = std::function<std::filesystem::path(const std::filesystem::path& parent)>;
struct SdkResume {
    ResumeStage stage;
    std::shared_ptr<mega::DownloadCheckpoint> checkpoint;
    std::function<bool(const std::filesystem::path&)> owns;
    std::function<bool()> writeFailed{};
};
std::filesystem::path checkpointParent(const std::filesystem::path& parent);
bool createPrivateDirectory(const std::filesystem::path& path);
// Commit an already written file without copying bytes or replacing a target.
std::error_code publishWithoutReplacement(const std::filesystem::path& staged,
                                          const std::filesystem::path& destination);
#if !defined(_WIN32) && !defined(__APPLE__)
// Fallback for volumes without an exclusive rename operation.
std::error_code publishByLink(const std::filesystem::path& staged, const std::filesystem::path& destination);
#endif
FileResult publishVerified(const std::filesystem::path&, core::StopToken,
                           const std::function<FileResult(const std::filesystem::path&)>&, const ResumeStage& resume = {},
                           const std::filesystem::path* temporaryFolder = nullptr);
// Cross-volume publication always uses a private file on the destination volume.
FileResult copyAndPublish(const std::filesystem::path& source, const std::filesystem::path& destination,
                          core::StopToken stop, FileResult result);
} // namespace mb2::mega_service::detail
