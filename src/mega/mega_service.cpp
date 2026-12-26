#include "mega/sdk_audit.hpp"
#include "mega/sdk_path.hpp"
#include "mega/public_link.hpp"
#include "mega/sdk_playback.hpp"
#include "core/temporary_folder.hpp"
#include "core/recovery_permissions.hpp"
#include "mega/private_download.hpp"
#include "mega/output_permissions.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "mega/transfer_wait.hpp"
#include "mega/sdk_slot_window.hpp"
#include "mega/download_transport.hpp"
#include "mega/mega_service.hpp"
#include "mega/mega_public_folder.hpp"
#include "mega/sdk_download_listener.hpp"

#ifdef MB2_SDK_ROUTE_PROVIDER
#include "mega/sdk_proxy_routes.hpp"
#endif

#include <megaapi.h>

#include <algorithm>
#include <cstdlib>
#include <random>
#include <fstream>
#include <memory>
#include <optional>
#include <system_error>
#include <tuple>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sddl.h>

#include <random>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <stdio.h>
#elif defined(__APPLE__)
#include <cerrno>
#include <stdio.h>
#endif

#include "mega/volume_staging.hpp"
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mega {
class MegaDownloadRouteProvider;
}

namespace mb2::mega_service {
namespace {

using Clock = std::chrono::steady_clock;
using detail::Completion;
using detail::DownloadListener;
namespace fs = std::filesystem;
using RouteProvider = std::shared_ptr<mega::MegaDownloadRouteProvider>;

class PrivateDirectory {
  public:
    explicit PrivateDirectory(const fs::path &parent) {
#ifdef _WIN32
        std::random_device random;
        for (auto attempt = 0; attempt < 8; ++attempt) {
            auto candidate = parent / (L".megabasterd2-" + std::to_wstring(random()) + L"-" +
                                       std::to_wstring(random()));
            if (detail::createPrivateDirectory(candidate)) {
                path_ = std::move(candidate);
                break;
            }
        }
#else
        auto candidate = (parent / ".megabasterd2-XXXXXX").native();
        if (mkdtemp(candidate.data())) {
            path_ = fs::path(std::move(candidate));
        }
#endif
        if (!path_.empty()) identity_.emplace(path_);
    }

    ~PrivateDirectory() {
        if (identity_ && identity_->matches(path_)) {
            std::error_code cleanupError;
            fs::remove_all(path_, cleanupError);
        }
    }

    PrivateDirectory(const PrivateDirectory &) = delete;
    PrivateDirectory &operator=(const PrivateDirectory &) = delete;

    const fs::path &path() const { return path_; }

  private:
    fs::path path_;
    std::optional<staging::DirectoryIdentity> identity_;
};

#ifndef _WIN32
// Ask the kernel for the effective mode, group and ACL at the destination.
// Reading umask via umask(0) races other threads and misses default ACLs.
detail::Publication prepareOutput(detail::OutputPermissions& permissions,
                                  const fs::path& staged, const fs::path& parent) {
    std::optional<PrivateDirectory> scratch;
    int sample = -1;
#if defined(__linux__) && defined(O_TMPFILE)
    sample = ::open(parent.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0666);
#endif
    if (sample < 0) {
        const auto& folder = scratch.emplace(parent).path();
        if (folder.empty()) return detail::Publication::error;
        const auto path = folder / "mode";
        sample = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (sample < 0) return detail::Publication::error;
    }
    const auto action = permissions.prepare(staged, sample);
    ::close(sample);
    return action;
}
#endif

struct ResolvedNode {
    int error;
    std::unique_ptr<mega::MegaNode> node;
};

class PublicNodeListener final : public mega::MegaRequestListener {
  public:
    void onRequestFinish(mega::MegaApi *, mega::MegaRequest *request,
                         mega::MegaError *error) override {
        const auto code = error->getErrorCode();
        if (code != mega::MegaError::API_OK) {
            result.finish({code, nullptr});
            return;
        }

        auto node = std::unique_ptr<mega::MegaNode>(request->getPublicMegaNode());
        if (!node || !node->isFile() || node->getSize() < 0) {
            result.finish({mega::MegaError::API_EINTERNAL, nullptr});
            return;
        }
        if (request->getFlag() || !node->isNodeKeyDecrypted()) {
            result.finish({mega::MegaError::API_EKEY, nullptr});
            return;
        }
        result.finish({code, std::move(node)});
    }

    Completion<ResolvedNode> result;
};

bool validText(std::string_view text, std::size_t limit) {
    return !text.empty() && text.size() <= limit &&
           std::ranges::all_of(text, [](unsigned char ch) { return ch > 0x20 && ch != 0x7f; });
}

bool validLeaf(const fs::path &path) {
    if (path.empty() || path == "." || path == "..") {
        return false;
    }
    const auto name = path.u8string();
    if (std::ranges::any_of(name, [](char8_t ch) { return ch < 0x20 || ch == 0x7f; })) {
        return false;
    }
#ifdef _WIN32
    if (name.back() == u8'.' || name.back() == u8' ' ||
        name.find_first_of(u8"<>:\"/\\|?*") != name.npos) {
        return false;
    }
    auto deviceName = name.substr(0, name.find(u8'.'));
    if (const auto last = deviceName.find_last_not_of(u8' '); last != deviceName.npos) {
        deviceName.resize(last + 1);
    }
    std::ranges::transform(deviceName, deviceName.begin(), [](char8_t ch) {
        return ch >= u8'a' && ch <= u8'z' ? static_cast<char8_t>(ch - u8'a' + u8'A') : ch;
    });
    if (deviceName == u8"CON" || deviceName == u8"PRN" || deviceName == u8"AUX" ||
        deviceName == u8"NUL" || deviceName == u8"CONIN$" || deviceName == u8"CONOUT$") {
        return false;
    }
    if (deviceName.starts_with(u8"COM") || deviceName.starts_with(u8"LPT")) {
        const auto suffix = std::u8string_view(deviceName).substr(3);
        return !((suffix.size() == 1 && suffix[0] >= u8'0' && suffix[0] <= u8'9') ||
                 suffix == u8"¹" || suffix == u8"²" || suffix == u8"³");
    }
#endif
    return true;
}

std::optional<fs::path> prepareDestination(const fs::path &requested) {
    const auto leaf = requested.filename();
    if (!validLeaf(leaf) || (requested.has_root_name() && !requested.is_absolute())) {
        return std::nullopt;
    }
#ifdef _WIN32
    if (requested.native().starts_with(LR"(\\.\)") || requested.native().starts_with(LR"(\\?\)")) {
        return std::nullopt;
    }
#endif

    std::error_code error;
    const auto absolute = fs::absolute(requested, error);
    if (error) {
        return std::nullopt;
    }
    const auto parent = fs::canonical(absolute.parent_path(), error);
    if (error || !fs::is_directory(parent, error) || error) {
        return std::nullopt;
    }

    auto destination = parent / leaf;
    const auto existing = fs::symlink_status(destination, error);
    if (existing.type() != fs::file_type::not_found ||
        (error && error != std::errc::no_such_file_or_directory)) {
        return std::nullopt;
    }
    return destination;
}

FileResult stopped(core::StopToken stop) {
    return {stop.stop_requested() ? Status::cancelled : Status::timedOut};
}

FileResult runSdkFile(std::string_view appKey, std::string_view link,
                            const fs::path &sdkBasePath, const fs::path &stagedPath,
                            core::StopToken stop, Clock::time_point deadline,
                            DownloadProgressObserver observer, const RouteProvider& routeProvider, TransferControl control, int connections, core::Bandwidth bandwidth,
                            const DriveGrant* grant = nullptr, const Playback* playback = nullptr) {
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return stopped(stop);
    }
    // Destroy the SDK and join its callback thread before destroying listeners and its cancel
    // token.
    if (control.account && (grant || !control.account->validFor(false)))
        return {Status::sdkError, mega::MegaError::API_ESID};
    mega::SynchronousRequestListener configured;
    mega::SynchronousRequestListener signedIn;
    PublicNodeListener publicNode;
    detail::PlaybackListener player;
    DownloadListener download(std::move(observer), control.resume, control.limit);
    auto cancel =
        stagedPath.empty()
            ? nullptr
            : std::unique_ptr<mega::MegaCancelToken>(mega::MegaCancelToken::createInstance());
    const auto base = sdkPath(sdkBasePath);
    static std::once_flag configureLogging;
    std::call_once(configureLogging, [] { mega::MegaApi::setLogToConsole(false); });
    mega::MegaApi api(appKey.empty() ? nullptr : std::string(appKey).c_str(), base.c_str(),
                      "MegaBasterd2");
    api.addRequestListener(&audit::requests);
#ifdef MB2_SDK_ROUTE_PROVIDER
    // HTTPS is the pinned SDK's normal mode. CurlHttpIO checks the data URL scheme for each lease.
    if (routeProvider && !api.setPublicDownloadRouteProvider(routeProvider)) {
        return {Status::routeUnavailable};
    }
#else
    if (routeProvider) {
        return {Status::routeUnavailable};
    }
#endif
    std::unique_ptr<mega::MegaNode> publicFile;
    mega::MegaNode* file = nullptr;
    if (grant || control.account || detail::dataProxy()) {
        detail::applyAccountProxy(api, configured, grant ? grant->route : control.account ? control.account->route : detail::dataProxy());
        while (configured.trywait(100)) {
            if (stop.stop_requested() || Clock::now() >= deadline) return stopped(stop);
        }
        if (!configured.getError() || configured.getError()->getErrorCode() != mega::MegaError::API_OK)
            return {Status::sdkError, mega::MegaError::API_EFAILED};
    }
    if (grant) {
        file = grant->node.get();
    } else {
        if (const auto* account = control.account) {
            // setAccountAuth is folder-only in the pinned SDK. A public file
            // needs a real session, without fetching or caching the account tree.
            if (!account->validFor(false)) return {Status::sdkError, mega::MegaError::API_ESID};
            api.fastLogin(account->token.get(), &signedIn);
            while (signedIn.trywait(100)) {
                if (stop.stop_requested() || Clock::now() >= deadline) return stopped(stop);
            }
            const auto code = signedIn.getError() ? signedIn.getError()->getErrorCode() : mega::MegaError::API_EFAILED;
            if (code != mega::MegaError::API_OK)
                return {Status::sdkError, code == mega::MegaError::API_ENOENT ? mega::MegaError::API_ESID : code};
            if (api.getMyUserHandleBinary() != account->identity || !account->validFor(false))
                return {Status::sdkError, mega::MegaError::API_ESID};
        }
        std::string source(link);
        if (isLegacyFolderFileLink(link)) {
            source = "https://mega.nz/" + std::string(publicLinkPath(link));
            if (source[source.size() - 14] == '=')
                source.erase(source.size() - 14, 1);
        }
        api.getPublicNode(source.c_str(), &publicNode);
        auto resolved = publicNode.result.wait(deadline, stop);
        if (!resolved) return stopped(stop);
        if (resolved->error != mega::MegaError::API_OK) return {Status::sdkError, resolved->error};
        publicFile = std::move(resolved->node);
        file = publicFile.get();
    }
    const auto size = file->getSize();
    if (stagedPath.empty()) {
        const auto* name = file->getName();
        FileResult info{Status::success, 0, size, {}, name ? name : ""};
        if (!playback) return info;
        const auto read = [&](std::int64_t offset, std::span<std::byte> output) {
            if (!validPlaybackRead(size, offset, output.size()) ||
                (control.account && !control.account->validFor(false))) return false;
            core::BandwidthShare share{bandwidth};
            if (!api.setMaxDownloadSpeed(share.rate()) && share.rate() > 0) return false;
            const auto received = player.receive(output, stop, [&] {
                api.startStreaming(file, offset, static_cast<std::int64_t>(output.size()), &player);
            });
            return received && (!control.account || control.account->validFor(false));
        };
        if (!(*playback)(info, read))
            return {stop.stop_requested() ? Status::cancelled : Status::sdkError};
        return info;
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return stopped(stop);
    }

    (void)connections;
    detail::observeDownload(api, control);
    const auto path = sdkPath(stagedPath);
    core::StopCallback stopDownload(stop, [&cancel] { cancel->cancel(); });
    core::BandwidthShare share{bandwidth};
    if (!api.setMaxDownloadSpeed(share.rate()) && share.rate() > 0) return {Status::sdkError};
    if (control.account && (!control.account->validFor(false) ||
                            api.getMyUserHandleBinary() != control.account->identity))
        return {Status::sdkError, mega::MegaError::API_ESID};
    api.startDownload(file, path.c_str(), nullptr, nullptr, false, cancel.get(),
                      mega::MegaTransfer::COLLISION_CHECK_ALWAYSERROR,
                      mega::MegaTransfer::COLLISION_RESOLUTION_NEW_WITH_N, false, &download);
    auto result = detail::waitForTransfer(api, mega::MegaTransfer::TYPE_DOWNLOAD, download.result,
                                          deadline, stop, control, share);
    if (!result) {
        cancel->cancel();
        return stopped(stop);
    }
    if (result->status == Status::sdkError && stop.stop_requested() &&
        result->sdkError == mega::MegaError::API_EINCOMPLETE) {
        return stopped(stop);
    }
    if (result->status == Status::success && result->bytes != size) {
        return {Status::sdkError, mega::MegaError::API_EINTERNAL};
    }
    return std::move(*result);
}

template <typename Download>
FileResult stageAndPublish(const fs::path& destination, core::StopToken stop, Download download,
                           const fs::path* temporaryFolder, const detail::ResumeStage& resume = {}) {
    std::optional<PrivateDirectory> temporary;
    auto parent = destination.parent_path();
    const staging::DirectoryIdentity original(parent);
    if (!original.valid()) return {Status::unsafeDestination};
    const bool custom = temporaryFolder && !temporaryFolder->empty();
    if (custom) {
        std::error_code ec;
        if (!core::validTemporaryFolder(*temporaryFolder) ||
            fs::canonical(*temporaryFolder, ec) != *temporaryFolder || ec ||
            !fs::is_directory(*temporaryFolder, ec) || ec) return {Status::temporaryUnavailable};
        parent = *temporaryFolder;
    }
#ifdef __linux__
    // Bind publication to the same mounted volume that we validated at admission.
    const linux_io::Destination mount(destination.parent_path());
    if (!mount.valid()) return {Status::unsafeDestination};
#endif
    parent = detail::checkpointParent(parent);
    if (parent.empty()) return {Status::temporaryUnavailable};
    const auto stage = resume ? resume(parent) : temporary.emplace(parent).path();
    if (stage.empty() && custom) return {Status::temporaryUnavailable};
    if (stage.empty() || stage.parent_path() != parent || stage == destination) {
        return {Status::unsafeDestination};
    }
#ifndef _WIN32
    // A non-resumable transfer also contains plaintext. mkdtemp can inherit
    // broader ACLs just like a persistent checkpoint on a mounted dataset.
    if (!resume && !core::recoveryEntryAllowed(stage, true)) return {Status::temporaryUnavailable};
#endif
    auto result = download(stage);
    if (result.status != Status::success) {
        return result;
    }
    if (stop.stop_requested()) {
        return stopped(stop);
    }
    if (!original.matches(destination.parent_path())) return {Status::unsafeDestination};
    const auto stagedPath = stage / "download";
    std::error_code error;
    if (fs::symlink_status(stagedPath, error).type() != fs::file_type::regular || error ||
        fs::file_size(stagedPath, error) != static_cast<std::uintmax_t>(result.bytes) || error) {
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    }
#ifdef _WIN32
    if (fs::hard_link_count(stagedPath, error) != 1 || error) return {Status::unsafeDestination};
#else
    if (!core::recoveryEntryAllowed(stagedPath, false)) return {Status::unsafeDestination};
#endif
#ifdef __linux__
    if (mount.requiresCopy()) {
        if (!mount.matches(destination.parent_path()))
            return {Status::sdkError, mega::MegaError::API_EWRITE};
        // An open directory handle keeps a lazy unmount from redirecting the copy
        // into the local directory underneath the mount.
        auto published = detail::copyAndPublish(stagedPath, mount.pinned() / destination.filename(), stop, std::move(result));
        if (published.status == Status::success) published.path = destination;
        return published;
    }
#endif
#ifndef _WIN32
#ifdef __APPLE__
    // A rename across directories would retain the temporary volume's ACL.
    if (parent != destination.parent_path())
        return detail::copyAndPublish(stagedPath, destination, stop, std::move(result));
#endif
    detail::OutputPermissions permissions;
    const auto action = prepareOutput(permissions, stagedPath, destination.parent_path());
    if (action == detail::Publication::error)
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    if (action == detail::Publication::copy)
        return detail::copyAndPublish(stagedPath, destination, stop, std::move(result));
#endif
    if (const auto publishError = detail::publishWithoutReplacement(stagedPath, destination)) {
        if ((custom || parent != destination.parent_path()) && publishError == std::errc::cross_device_link)
            return detail::copyAndPublish(stagedPath, destination, stop, std::move(result));
        return {publishError == std::errc::file_exists ? Status::unsafeDestination : Status::sdkError,
                publishError == std::errc::file_exists ? 0 : mega::MegaError::API_EWRITE};
    }
#ifndef _WIN32
    permissions.committed();
#endif
    result.path = destination;
    return result;
}

FileResult runFile(std::string_view appKey, std::string_view link,
                         const fs::path *destination, core::StopToken stop,
                         std::chrono::milliseconds timeout, DownloadProgressObserver observer,
                         const RouteProvider& routeProvider = {}, TransferControl control = {}, int connections = 4, core::Bandwidth bandwidth = {},
                         const DriveGrant* grant = nullptr, const Playback* playback = nullptr) {
    if ((!appKey.empty() && !validText(appKey, 256)) || (!grant && !validText(link, 4096)) ||
        timeout <= std::chrono::milliseconds::zero()) {
        return {Status::invalidInput};
    }
    if (stop.stop_requested()) {
        return stopped(stop);
    }
    const auto started = Clock::now();
    const auto maxWait =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - started);
    const auto deadline = started + std::min(timeout, maxWait);

    const auto localPath = destination ? prepareDestination(*destination) : std::nullopt;
    if (destination && !localPath) {
        return {Status::unsafeDestination};
    }

    std::error_code error;
    const auto temp = fs::temp_directory_path(error);
    if (error) {
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    }
    const auto tempRoot = fs::canonical(temp, error);
    if (error) {
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    }
    const auto cacheParent = detail::checkpointParent(tempRoot);
    if (cacheParent.empty()) return {Status::temporaryUnavailable};
    const PrivateDirectory cache(cacheParent);
    if (cache.path().empty()) {
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    }
#ifndef _WIN32
    if (!core::recoveryEntryAllowed(cache.path(), true)) return {Status::temporaryUnavailable};
#endif
    // The pinned SDK opens its anonymous transfer cache on the first download and protects it
    // with a public constant. Its DB paths are children of the supplied base path, so use a
    // private regular file as that base. A null base would make it write in the current directory.
    const auto sdkBasePath = cache.path() / "sdk-database-disabled";
    std::ofstream sentinel(sdkBasePath, std::ios::binary);
    sentinel.close();
    if (!sentinel || fs::symlink_status(sdkBasePath, error).type() != fs::file_type::regular || error) {
        return {Status::sdkError, mega::MegaError::API_EWRITE};
    }
    if (!localPath) {
        return runSdkFile(appKey, link, sdkBasePath, {}, stop, deadline, {}, routeProvider, control, connections, bandwidth, grant, playback);
    }

    return stageAndPublish(*localPath, stop, [&](const fs::path& staging) {
        return runSdkFile(appKey, link, sdkBasePath, staging / "download", stop, deadline,
                                std::move(observer), routeProvider, control, connections, bandwidth, grant);
    }, control.temporaryFolder, control.resume ? control.resume->stage : detail::ResumeStage{});
}

} // namespace

std::string applicationKeyFromEnvironment() {
#ifdef _WIN32
    char *value = nullptr;
    std::size_t length = 0;
    const auto error = _dupenv_s(&value, &length, "MB2_MEGA_APP_KEY");
    const auto storage = std::unique_ptr<char, decltype(&std::free)>(value, &std::free);
    return error == 0 && storage ? std::string(storage.get()) : std::string{};
#else
    const auto *value = std::getenv("MB2_MEGA_APP_KEY");
    return value ? std::string(value) : std::string{};
#endif
}

FileResult playPublicFile(std::string_view appKey, std::string_view link, core::StopToken stop,
                          const Playback& play, const PublicLinkGrant* account, core::Bandwidth bandwidth,
                          std::span<const smartproxy::CatalogEntry> routes, SmartProxyOptions options) {
    RouteProvider provider;
    if (!routes.empty()) {
        if (account) return {Status::invalidInput};
        auto prepared = detail::prepareAuthorizedRoutes(routes, stop, options);
        if (!prepared.provider) return {prepared.status};
        provider = std::move(prepared.provider);
    }
    if (!isDownloadFileLink(link) || !play) return {Status::invalidInput};
    TransferControl control;
    control.account = account;
    return runFile(appKey, link, nullptr, stop, std::chrono::seconds{30}, {}, provider, control, 1,
                   std::move(bandwidth), nullptr, &play);
}

FileResult downloadPrivateFile(const DriveGrant& grant, const fs::path& destination,
                               core::StopToken stop, DownloadProgressObserver observer,
                               TransferControl control, int connections, core::Bandwidth bandwidth) {
    if (grant.state != DriveGrant::State::file || !grant.node || !grant.node->isForeign() ||
        !grant.node->isFile() || grant.node->getSize() < 0 || (grant.route && !grant.route->valid()))
        return {Status::invalidInput};
    return runFile({}, {}, &destination, stop, std::chrono::hours{24}, std::move(observer),
                   {}, control, connections, std::move(bandwidth), &grant);
}

FileResult inspectPublicFile(std::string_view appKey, std::string_view link, core::StopToken stop,
                             std::chrono::milliseconds timeout, const PublicLinkGrant* account) {
    TransferControl control;
    control.account = account;
    return runFile(appKey, link, nullptr, stop, timeout, {}, {}, control);
}

FileResult downloadPublicFile(std::string_view appKey, std::string_view link,
                              const fs::path &destinationFile, core::StopToken stop,
                              std::chrono::milliseconds timeout,
                              DownloadProgressObserver observer, TransferControl control, int connections, core::Bandwidth bandwidth) {
    return runFile(appKey, link, &destinationFile, stop, timeout, std::move(observer), {}, control, connections, bandwidth);
}

bool supportsSmartProxyDownloads() noexcept {
#ifdef MB2_SDK_ROUTE_PROVIDER
    return true;
#else
    return false;
#endif
}

std::error_code detail::publishWithoutReplacement(const fs::path &staged, const fs::path &destination) {
#ifdef _WIN32
    if (!MoveFileExW(windowsPath(staged).c_str(), windowsPath(destination).c_str(),
                     MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        if (error == ERROR_NOT_SAME_DEVICE) return std::make_error_code(std::errc::cross_device_link);
        return {static_cast<int>(error), std::system_category()};
    }
    return {};
#elif defined(__APPLE__)
    return renamex_np(staged.c_str(), destination.c_str(), RENAME_EXCL) == 0
               ? std::error_code{}
               : std::error_code(errno, std::generic_category());
#else
#if defined(__linux__)
    if (renameat2(AT_FDCWD, staged.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) == 0) {
        return {};
    }
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) {
        return {errno, std::generic_category()};
    }
#endif
    return detail::publishByLink(staged, destination);
#endif
}

#if !defined(_WIN32) && !defined(__APPLE__)
std::error_code detail::publishByLink(const fs::path& staged, const fs::path& destination) {
    std::error_code error;
    fs::create_hard_link(staged, destination, error);
    if (error) return error;
    // Publication has committed. Retire our private name here, since the
    // checkpoint cleaner must reject multiply linked files. Never undo a
    // published destination or start a second download on a cleanup error.
    if (fs::equivalent(staged, destination, error)) (void)::unlink(staged.c_str());
    return {};
}
#endif

fs::path detail::checkpointParent(const fs::path& parent) {
    return staging::workspace(parent);
}

bool detail::createPrivateDirectory(const fs::path& path) {
#ifdef _WIN32
    PSECURITY_DESCRIPTOR rawDescriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;OW)", SDDL_REVISION_1, &rawDescriptor, nullptr)) {
        return false;
    }
    const auto descriptor =
        std::unique_ptr<void, decltype(&LocalFree)>(rawDescriptor, &LocalFree);
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
    return CreateDirectoryW(windowsPath(path).c_str(), &attributes) != FALSE;
#else
    return ::mkdir(path.c_str(), 0700) == 0;
#endif
}

FileResult detail::copyAndPublish(const fs::path& source, const fs::path& destination,
                                  core::StopToken stop, FileResult result) {
    // Never let an interrupted copy expose a truncated final file. The owner
    // of the original workspace decides when to retire the source and receipts.
    if (stop.stop_requested()) return stopped(stop);
    const FileResult writeError{Status::sdkError, mega::MegaError::API_EWRITE};
    const staging::DirectoryIdentity original(destination.parent_path());
    if (!original.valid()) return writeError;
    PrivateDirectory temporary(destination.parent_path());
    if (temporary.path().empty()) return writeError;
    const auto staged = temporary.path() / "download";
    std::ifstream input(source, std::ios::binary);
    // Never truncate an existing entry, even on volumes without private directories.
    staging::Output output(staged);
    if (!input || !output) return writeError;
    constexpr std::streamsize blockSize = 1024 * 1024;
    auto buffer = std::make_unique_for_overwrite<char[]>(blockSize);
    for (auto left = result.bytes; left > 0;) {
        if (stop.stop_requested()) return stopped(stop);
        const auto count = std::min<std::int64_t>(left, blockSize);
        if (!input.read(buffer.get(), count) || !output.write(buffer.get(), count)) return writeError;
        left -= count;
    }
    output.close();
    std::error_code ec;
    if (!original.matches(destination.parent_path()) || !output || input.peek() != std::char_traits<char>::eof() || input.bad() ||
        fs::file_size(staged, ec) != static_cast<std::uintmax_t>(result.bytes) || ec) return writeError;
    if (stop.stop_requested()) return stopped(stop);
    if (const auto error = detail::publishWithoutReplacement(staged, destination)) {
        return error == std::errc::file_exists ? FileResult{Status::unsafeDestination} : writeError;
    }
    result.path = destination;
    return result;
}

FileResult detail::publishVerified(const fs::path& file, core::StopToken stop,
                                   const std::function<FileResult(const fs::path&)>& download, const ResumeStage& resume,
                                   const fs::path* temporaryFolder) {
    if (stop.stop_requested()) return stopped(stop);
    const auto target = prepareDestination(file);
    if (!target) return {Status::unsafeDestination};
    return stageAndPublish(*target, stop, download, temporaryFolder, resume);
}

detail::RoutePreparation detail::prepareAuthorizedRoutes(
    std::span<const smartproxy::CatalogEntry> authorizedRoutes, core::StopToken stop, SmartProxyOptions& options) {
#ifdef MB2_SDK_ROUTE_PROVIDER
    if (authorizedRoutes.empty() || authorizedRoutes.size() > smartproxy::maxProxyImportRecords) {
        return {};
    }
    // Snapshot once. Concurrent completions must not change the sort order mid-sort.
    using Health = smartproxy::RouteStatistics;
    struct Candidate {
        const smartproxy::CatalogEntry* entry;
        std::tuple<int, int, std::uint64_t> priority;
    };
    std::vector<Candidate> routes;
    routes.reserve(authorizedRoutes.size());
    bool deferred = false;
    bool selectable = false;
    const auto now = smartproxy::RoutePolicy::Clock::now();
    for (const auto& entry : authorizedRoutes) {
        if (stop.stop_requested()) return {};
        const auto s = entry.statistics ? entry.statistics->sample() : Health::Sample{};
        if (s.blockedUntil > now) {
            deferred |= entry.supportsRouting();
            continue;
        }
        selectable |= entry.supportsRouting();
        // Keep working routes ahead of untried ones and failed routes last.
        // Prefer spare bandwidth over piling multiple downloads onto one exit.
        const int group = s.verified ? 0 : (s.testFailed || s.proxyErrors) ? 2 : 1;
        routes.push_back({&entry, {group, -s.score(now, true), group == 2 ? s.proxyErrors : s.active}});
    }
    const auto candidates = routes.size();
    const auto cooling = static_cast<int>(authorizedRoutes.size() - candidates);
    if (options.randomOrder && candidates > 1) {
        std::mt19937 engine(std::random_device{}());
        std::shuffle(routes.begin(), routes.end(), engine);
    }
    // Randomization breaks ties only. Skip sorting a cold catalog entirely.
    const auto better = [](const Candidate& a, const Candidate& b) { return a.priority < b.priority; };
    if (!std::is_sorted(routes.begin(), routes.end(), better))
        std::stable_sort(routes.begin(), routes.end(), better);
    std::vector<SdkProxyRouteInput> inputs;
    inputs.reserve(candidates);
    for (const auto& candidate : routes) {
        if (stop.stop_requested()) return {};
        const auto& entry = *candidate.entry;
        const auto localDns = entry.endpoint.protocol() == smartproxy::ProxyProtocol::socks5;
        inputs.push_back({entry, localDns ? smartproxy::ProxyCredentialLoad{smartproxy::ProxyCredentialStatus::notRequired} :
                                           smartproxy::loadProxyCredentials(entry)});
    }
    if (options.autoSlots) options.connections = core::SlotBudget::maximum;
    const auto prepared = prepareSdkProxyRoutes(std::move(inputs), {
        .authorizedEndpoints = smartproxy::maxProxyImportRecords,
        .concurrentRequests = static_cast<std::size_t>(std::max(16, 6 * std::clamp(options.connections, 1, core::SlotBudget::maximum))),
        .concurrentRequestsPerEndpoint = static_cast<std::size_t>(std::max(16, 6 * std::clamp(options.connections, 1, core::SlotBudget::maximum))),
        .proxyCooldown = std::chrono::seconds{options.cooldownSeconds},
        .rotateAfterSuccess = options.rotateAfterSuccess}, std::chrono::seconds{options.connectSeconds}, options.trace);
    const auto eligible = prepared.provider ? static_cast<int>(candidates - prepared.rejected.size()) : 0;
    options.trace({.phase = DownloadEvent::Phase::catalog, .count = static_cast<int>(authorizedRoutes.size()),
                   .eligible = eligible, .cooling = cooling});
    // A concurrent transfer can put the last route in cooldown between
    // desktop dispatch and credential lookup. No request was attempted here.
    if (deferred && !selectable) return {{}, Status::routeCooling};
    if (prepared.status != SdkProxyRoutePreparationStatus::ready || !prepared.provider) {
        return {};
    }
    // A worker needs its own eligible endpoint. A short list must not leave the
    // extra workers unable to acquire a lease or send their requests directly.
    options.eligible = eligible;
    if (eligible < 1) return {};
    options.connections = std::min(options.connections ? options.connections : 2, eligible);
    options.crypterWorkers = std::min(options.crypterWorkers, eligible);
    return {prepared.provider, Status::success};
#else
    static_cast<void>(options);
    static_cast<void>(authorizedRoutes);
    static_cast<void>(stop);
    return {};
#endif
}

FileResult downloadPublicFileViaSmartProxy(
    std::string_view appKey, std::string_view link, const fs::path& destinationFile,
    std::span<const smartproxy::CatalogEntry> authorizedRoutes, core::StopToken stop,
    std::chrono::milliseconds timeout, DownloadProgressObserver observer, TransferControl control,
    SmartProxyOptions options) {
    if (stop.stop_requested()) {
        return stopped(stop);
    }
    if (control.account) return {Status::invalidInput};
    auto [provider, status] = detail::prepareAuthorizedRoutes(authorizedRoutes, stop, options);
    if (stop.stop_requested()) return stopped(stop);
    if (!provider) return {status};
    control.slotTrace = &options.trace;
    return runFile(appKey, link, &destinationFile, stop, timeout, std::move(observer), provider, control,
                         options.connections ? options.connections : 2, options.bandwidth);
}

PublicFolderDownload downloadPublicFolderFile(MegaPublicFolderSession &folder, std::uint64_t fileHandle,
                                             const fs::path &destinationFile, core::StopToken stop,
                                             std::chrono::milliseconds timeout,
                                             DownloadProgressObserver observer,
                                             std::optional<std::span<const smartproxy::CatalogEntry>> routes, SmartProxyOptions options,
                                             TransferControl control) {
    RouteProvider provider;
    if (routes && control.account) return {{Status::invalidInput}, folder.isOpen()};
    if (routes) {
        auto prepared = detail::prepareAuthorizedRoutes(*routes, stop, options);
        if (!prepared.provider && !stop.stop_requested()) return {{prepared.status}, folder.isOpen()};
        provider = std::move(prepared.provider);
        control.slotTrace = &options.trace;
    }
    if (stop.stop_requested()) {
        return {stopped(stop), folder.isOpen()};
    }
    const auto destination = prepareDestination(destinationFile);
    if (!destination) {
        return {{Status::unsafeDestination}, folder.isOpen()};
    }
    auto transfer = stageAndPublish(*destination, stop, [&](const fs::path &staging) {
        return folder.downloadFile(fileHandle, staging, stop, timeout, std::move(observer), provider, control,
                                   options.connections ? options.connections : (provider ? 2 : 4), options.bandwidth).transfer;
    }, control.temporaryFolder, control.resume ? control.resume->stage : detail::ResumeStage{});
    return {std::move(transfer), folder.isOpen()};
}

} // namespace mb2::mega_service
