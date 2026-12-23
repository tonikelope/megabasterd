#pragma once

#include "core/cancellation.hpp"
#include "core/bandwidth.hpp"
#include "mega/slow_upload.hpp"
#include "mega/transfer_control.hpp"
#include "mega/download_transport.hpp"
#include <megaapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>

namespace mb2::mega_service::detail {

template<class Api>
bool setBandwidth(Api& api, int direction, std::int64_t rate)
{
    if constexpr (requires { api.setMaxDownloadSpeed(rate); }) {
        if (direction == mega::MegaTransfer::TYPE_DOWNLOAD) return api.setMaxDownloadSpeed(rate);
    }
    return api.setMaxUploadSpeed(rate);
}

// Upload channels scope pause and speed to the appropriate job. The SDK thread
// delivers callbacks. Only the waiting service thread changes the pause state.
template<class Api, class Completion>
auto waitForTransfer(Api& api, int direction, Completion& completion,
                     std::chrono::steady_clock::time_point& deadline,
                     core::StopToken stop, TransferControl control, core::BandwidthShare& share,
                     SlowUpload* monitor = nullptr, const UploadRecovery& recovery = {},
                     const std::function<DispatchState(bool)>& poll = {})
    -> decltype(completion.wait(deadline, stop))
{
    using Clock = std::chrono::steady_clock;
    std::int64_t applied = -1;
    if (!control.pause && !control.reconnect && !control.resume && !control.limit && !share && !monitor && !poll) return completion.wait(deadline, stop);
    std::optional<DownloadReconnect::Request> download;
    bool paused = false;
    while (!stop.stop_requested()) {
        const auto now = Clock::now();
        if (now >= deadline) break;
        // A SmartProxy job must return to the scheduler to select a new route.
        // Ordinary session-only jobs keep the SDK timer and temporary bytes.
        if (direction == mega::MegaTransfer::TYPE_DOWNLOAD && control.limit && (control.resume || control.smartQueue) &&
            control.limit->get()) break;
        if (control.resume && control.resume->writeFailed && control.resume->writeFailed()) break;
        const bool manual = control.paused();
        const auto dispatch = poll ? poll(manual) : DispatchState::running;
        const bool requested = manual || dispatch == DispatchState::pauseSdk;
        const bool idle = manual || dispatch != DispatchState::running;
        share.include(!idle);
        const auto rate = share.rate();
        if (rate != applied || requires { api.reconcile(direction, 1); }) {
            setBandwidth(api, direction, rate);
            applied = rate;
        }
        if (requested != paused) {
            api.pauseTransfers(requested, direction);
            paused = requested;
        }
        // A transfer with no dispatch grant and no outstanding ranges has
        // nothing to reconnect. Retire its registration so an idle timeout
        // cannot disconnect its next range. Keep an explicit pause distinct.
        if (!manual && direction == mega::MegaTransfer::TYPE_DOWNLOAD && control.reconnect) {
            if (idle) {
                download.reset();
            } else {
                if (!download) download.emplace(control.reconnect);
                if (download->take()) api.retryPendingConnections(true, false);
            }
        }
        if (monitor && direction == mega::MegaTransfer::TYPE_UPLOAD) {
            monitor->sample(now, idle, rate, recovery, [&] {
                // Reset only this account's connections. Leave SDK transfer backoff and retries intact.
                api.retryPendingConnections(true, false);
            });
        }
        auto result = completion.wait(std::min(deadline, now + std::chrono::milliseconds{180}), stop);
        if (idle) {
            const auto elapsed = Clock::now() - now;
            deadline += std::min(elapsed, Clock::time_point::max() - deadline);
        }
        if (result) {
            if (paused) api.pauseTransfers(false, direction);
            return result;
        }
    }
    return {};
}

} // namespace mb2::mega_service::detail
