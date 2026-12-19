#pragma once
#include "mega/playback.hpp"
#include <functional>
#include <vector>
#include <atomic>

namespace mb2::megacrypter {
enum class Failure {
    none, passwordRequired, wrongPassword, invalidReply, service, network,
    integrity, unavailable, quota, write
};
struct Result {
    mega_service::FileResult file{};
    Failure failure = Failure::none;
    int serviceCode = 0;
    // A recoverable local I/O problem must not retire the durable download.
    bool retryLocal = false;
    mega_service::DownloadLimit limit{};
    bool apiLimit = false;
};
// Supply the durable queue ID only if the corresponding link is in the vault.
// A stop request can mean either application shutdown or explicit cancellation.
struct Recovery {
    std::string_view id{};
    const std::atomic_bool* preserveOnStop = nullptr;
};
bool discardPartial(const std::filesystem::path& destination, std::string_view id,
                    const std::filesystem::path& temporaryFolder = {});
// Exact ASCII DNS names only. A link never grants its origin permission.
bool validSidDomain(std::string_view host);
void setSidDomains(std::vector<std::string> hosts);
bool sidAllowed(std::string_view link);
[[nodiscard]] bool accepts(std::string_view link);
[[nodiscard]] Result inspect(std::string_view link, core::StopToken stop);
[[nodiscard]] Result play(std::string_view link, std::span<const std::byte> password, core::StopToken stop,
                          const mega_service::Playback& playback, core::Bandwidth bandwidth = {},
                          std::span<const smartproxy::CatalogEntry> routes = {},
                          mega_service::SmartProxyOptions options = {},
                          const mega_service::PublicLinkGrant* sid = nullptr);
[[nodiscard]] Result download(
    std::string_view link, std::span<const std::byte> password, const std::filesystem::path& destination,
    core::StopToken stop, const mega_service::DownloadProgressObserver& progress,
    mega_service::TransferControl control = {},
    std::optional<std::span<const smartproxy::CatalogEntry>> routes = {},
    mega_service::SmartProxyOptions options = {},
    const std::function<std::filesystem::path(const std::string&)>& chooseName = {},
    Recovery recovery = {});
} // namespace mb2::megacrypter
