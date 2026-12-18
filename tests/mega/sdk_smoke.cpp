#include "mega/mega_service.hpp"
#include "mega/private_download.hpp"
#include "mega/transfer_wait.hpp"
#include "mega/mega_public_folder.hpp"
#include "smartproxy/proxy_catalog.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace service = mb2::mega_service;
namespace fs = std::filesystem;

bool rejectsDanglingSymlink(std::string_view key, std::string_view link) {
    std::random_device random;
    const auto directory = fs::temp_directory_path() / ("mb2-test-" + std::to_string(random()) +
                                                        "-" + std::to_string(random()));
    std::error_code error;
    if (!fs::create_directory(directory, error)) {
        return false;
    }
    const auto destination = directory / "destination";
    const auto standard = service::downloadPublicFile(key, link, destination, {},
                                                       std::chrono::seconds{5});
    const bool standardRejectedLocally = standard.status == service::Status::sdkError &&
                                         standard.sdkError == -2 && !fs::exists(destination);
    bool routeRejectedLocally = true;
    if (service::supportsSmartProxyDownloads()) {
        auto endpoint = mb2::smartproxy::ProxyEndpoint::parse("http://127.0.0.1:8080");
        const mb2::smartproxy::CatalogEntry catalog{1, std::move(endpoint.value()), {}, true};
        const auto routed = service::downloadPublicFileViaSmartProxy(
            key, link, destination, std::span(&catalog, 1), {}, std::chrono::seconds{5});
        routeRejectedLocally = routed.status == service::Status::sdkError && routed.sdkError == -2 &&
                               !fs::exists(destination);
    }
    fs::create_symlink(directory / "missing", destination, error);
    auto accepted = false;
    if (!error) {
        service::MegaPublicFolderSession folder("unused-cache");
        const auto folderResult = service::downloadPublicFolderFile(folder, 0, destination);
        accepted = service::downloadPublicFile(key, link, destination).status !=
                       service::Status::unsafeDestination ||
                   folderResult.transfer.status != service::Status::unsafeDestination ||
                   folderResult.sessionOpen;
    } else {
#ifdef _WIN32
        // Windows grants symlink creation only with the relevant privilege or Developer Mode.
        if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted ||
            (error.category() == std::system_category() && error.value() == 1314)) {
            std::clog
                << "Dangling symlink check skipped because Windows denied symlink creation.\n";
        } else {
            accepted = true;
        }
#else
        accepted = true;
#endif
    }
    if (!error) {
        fs::remove(destination, error);
        if (error) {
            return false;
        }
    }
    return fs::remove(directory, error) && !error && !accepted && standardRejectedLocally &&
           routeRejectedLocally;
}

// No SDK pause for a native slot wait: pausing it would prevent the next
// dispatch callback. WS must actually pause. Neither consumes a bandwidth share.
bool slotWaitBandwidth()
{
    using service::detail::DispatchState;
    auto pool = std::make_shared<mb2::core::BandwidthPool>();
    pool->bytesPerSecond = 1024;
    mb2::core::BandwidthShare peer(pool), share(pool);
    struct Api {
        bool paused = false;
        int transitions = 0;
        bool setMaxUploadSpeed(std::int64_t) { return true; }
        bool setMaxDownloadSpeed(std::int64_t) { return true; }
        void pauseTransfers(bool value, int) { paused = value; ++transitions; }
        void retryPendingConnections(bool, bool) {}
    };
    struct Completion {
        Api& api;
        mb2::core::BandwidthShare& peer;
        DispatchState initial;
        int step = 0;
        std::optional<bool> wait(std::chrono::steady_clock::time_point, mb2::core::StopToken) {
            if (++step == 1) {
                if (peer.rate() != 1024 || api.paused != (initial == DispatchState::pauseSdk)) return false;
                return {};
            }
            return !api.paused && peer.rate() == 512 && api.transitions == (initial == DispatchState::pauseSdk ? 2 : 0);
        }
    };
    for (auto state : {DispatchState::waiting, DispatchState::pauseSdk}) {
        Api api;
        Completion test{api, peer, state};
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        const auto direction = state == DispatchState::waiting ? mega::MegaTransfer::TYPE_DOWNLOAD
                                                               : mega::MegaTransfer::TYPE_UPLOAD;
        const auto result = service::detail::waitForTransfer(api, direction, test, deadline, {}, {}, share,
            nullptr, {}, [&](bool) { return test.step ? DispatchState::running : state; });
        if (!result.value_or(false) || test.step != 2) return false;
    }
    return true;
}

// Exercise the real service wait loop with deterministic SDK calls and no network.
bool reconnectDownloads() {
    struct Api {
        bool paused = false;
        int reconnects = 0;
        bool setMaxUploadSpeed(std::int64_t) { return true; }
        bool setMaxDownloadSpeed(std::int64_t) { return true; }
        void pauseTransfers(bool value, int) { paused = value; }
        void retryPendingConnections(bool disconnect, bool includeTransfers) {
            reconnects += disconnect && !includeTransfers && !paused ? 1 : 100;
        }
    } api;
    struct Completion {
        Api& api;
        service::DownloadReconnect& reset;
        std::atomic_bool& pause;
        int step = 0;
        std::optional<bool> wait(std::chrono::steady_clock::time_point, mb2::core::StopToken) {
            switch (++step) {
            case 1:
                if (!reset.active() || !reset.request() || !reset.request()) return false;
                pause.store(true);
                return {};
            case 2:
                if (!api.paused || api.reconnects) return false;
                pause.store(false);
                return {};
            case 3:
                if (api.paused || api.reconnects != 1) return false;
                return {};
            case 4:
                return api.reconnects == 1;
            default: // Even if passed the same control, uploads never register a request.
                return !reset.request();
            }
        }
    };
    service::DownloadReconnect reset;
    if (reset.request()) return false;
    std::atomic_bool pause{false};
    Completion test{api, reset, pause};
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
    mb2::core::BandwidthShare share{nullptr};
    for (auto direction : {mega::MegaTransfer::TYPE_DOWNLOAD, mega::MegaTransfer::TYPE_UPLOAD}) {
        auto result = service::detail::waitForTransfer(api, direction, test, deadline, {}, {&pause, &reset}, share);
        if (!result.value_or(false) || reset.active() || test.step < 4 || reset.request()) return false;
    }
    if (test.step != 5 || api.reconnects != 1) return false;

    // The global budget can withdraw capacity mid-transfer. A reconnect
    // requested in that gap must not disconnect the next granted range.
    struct SlotWait {
        Api& api;
        service::DownloadReconnect& reset;
        int step = 0;
        std::optional<bool> wait(std::chrono::steady_clock::time_point, mb2::core::StopToken) {
            switch (++step) {
            case 1:
            case 3:
                if (reset.active() || reset.request()) {
                    std::cerr << "A download waiting for a slot accepted a reconnect.\n";
                    return false;
                }
                return {};
            case 2:
                if (!reset.active() || api.reconnects != 1) return false;
                return {};
            case 4:
                if (api.reconnects != 1 || !reset.request()) return false;
                return {};
            default:
                return api.reconnects == 2;
            }
        }
    } slots{api, reset};
    using service::detail::DispatchState;
    auto result = service::detail::waitForTransfer(api, mega::MegaTransfer::TYPE_DOWNLOAD,
        slots, deadline, {}, {nullptr, &reset}, share, nullptr, {}, [&](bool) {
            return slots.step == 0 || slots.step == 2 ? DispatchState::waiting : DispatchState::running;
        });
    return result.value_or(false) && slots.step == 5 && !reset.active();
}

int main(int, char **argv) {
    if (!reconnectDownloads()) return 30;
    if (!slotWaitBandwidth()) return 31;
    // The pinned SDK rejects the malformed link locally before enqueueing any service command.
    constexpr auto localOnlyKey = std::string_view{};
    constexpr auto malformedLink = "https://mega.nz/file/?";
    constexpr std::string_view embeddedNull("invalid\0file", 12);
    using namespace std::chrono_literals;

    mb2::core::StopSource cancelled;
    cancelled.request_stop();

    if (service::inspectPublicFile("invalid key", malformedLink).status !=
            service::Status::invalidInput ||
        service::inspectPublicFile(localOnlyKey, embeddedNull).status !=
            service::Status::invalidInput ||
        service::inspectPublicFile(localOnlyKey, malformedLink, {}, 0ms).status !=
            service::Status::invalidInput) {
        std::cerr << "Invalid inputs must be rejected before the SDK starts.\n";
        return 1;
    }
    if (service::inspectPublicFile(localOnlyKey, malformedLink, cancelled.get_token()).status !=
        service::Status::cancelled) {
        std::cerr << "An already cancelled request must complete without starting the SDK.\n";
        return 1;
    }
    service::DriveDownloads accounts;
    auto detached = accounts.publicLink(42, false);
    auto marker = std::make_shared<const int>(0);
    service::PublicLinkGrant fake{42, true, {}, std::make_shared<char>('x'), marker};
    if (detached.validFor(false) || !fake.validFor(true) || fake.validFor(false)) return 31;
    marker.reset();
    if (fake.validFor(true)) return 32;
    service::TransferControl accountOnly;
    accountOnly.account = &detached;
    const auto target = fs::temp_directory_path() / ("mb2-expired-" + std::to_string(std::random_device{}()));
    const auto noLogin = service::downloadPublicFile(localOnlyKey, malformedLink, target, {}, 5s, {}, accountOnly);
    if (noLogin.status != service::Status::sdkError || !service::downloadSessionExpired(noLogin.sdkError) ||
        fs::exists(target)) return 33;
    service::MegaPublicFolderSession folder("unused-cache");
    const auto expired = folder.open("https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA", {}, 5s, &fake);
    if (expired.result.status != service::PublicFolderStatus::sdkError ||
        !service::downloadSessionExpired(expired.result.sdkError) || folder.isOpen()) return 34;
    bool progressCalled = false;
    const auto rejectedRoute = service::downloadPublicFileViaSmartProxy(
        localOnlyKey, malformedLink, std::filesystem::path(argv[0]), {}, {}, 5s,
        [&progressCalled](const service::DownloadProgress &) { progressCalled = true; });
    if (rejectedRoute.status != service::Status::routeUnavailable || progressCalled) {
        std::cerr << "A required proxy must fail before the SDK starts if the catalog is empty.\n";
        return 1;
    }
    if (service::supportsSmartProxyDownloads()) {
        namespace proxy = mb2::smartproxy;
        const auto endpoint = proxy::ProxyEndpoint::parse("https://example.test:8080");
        if (!endpoint) return 35;
        auto metrics = std::make_shared<proxy::RouteStatistics>();
        metrics->begin();
        metrics->end(proxy::RouteOutcome::proxyConnectionFailed, {}, proxy::RoutePolicy::Clock::now(), 60s);
        const proxy::CatalogEntry cooling[] = {{1, *endpoint, {}, true, metrics}};
        const auto delayed = service::downloadPublicFileViaSmartProxy(localOnlyKey, malformedLink, target,
                                                                      cooling, {}, 5s);
        const auto delayedFolder = service::downloadPublicFolderFile(folder, 1, target, {}, 5s, {},
                                                                      std::span{cooling});
        if (delayed.status != service::Status::routeCooling ||
            delayedFolder.transfer.status != service::Status::routeCooling || fs::exists(target) ||
            metrics->sample().proxyErrors != 1 || metrics->sample().active) return 36;
    }
    const auto rejectedDownload = service::downloadPublicFile(
        localOnlyKey, malformedLink, std::filesystem::path(argv[0]), {}, 5s,
        [&progressCalled](const service::DownloadProgress &) { progressCalled = true; });
    if (rejectedDownload.status != service::Status::unsafeDestination || progressCalled) {
        std::cerr << "Existing destinations must be rejected before starting a transfer.\n";
        return 1;
    }
    if (!rejectsDanglingSymlink(localOnlyKey, malformedLink)) {
        std::cerr << "Downloads must reject a dangling destination symlink.\n";
        return 1;
    }
#ifdef _WIN32
    if (service::downloadPublicFile(localOnlyKey, malformedLink, "nul.txt").status !=
        service::Status::unsafeDestination) {
        std::cerr << "Downloads must reject reserved Windows device filenames.\n";
        return 1;
    }
#endif

    const auto result = service::inspectPublicFile(localOnlyKey, malformedLink, {}, 5s);
    if (result.status != service::Status::sdkError || result.sdkError != -2 || result.bytes != 0 ||
        !result.path.empty()) {
        std::cerr << "The SDK must return its local invalid-link result.\n";
        return 1;
    }
    return 0;
}
