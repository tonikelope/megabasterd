#pragma once

#include "core/bandwidth.hpp"
#include "core/slot_ramp.hpp"
#include "mega/transfer_control.hpp"
#include <megaapi.h>
#ifdef MB2_LIVE_SLOT_WINDOW
#include <mega/transfer_activity.h>
#endif
#include <functional>
#include <mutex>

namespace mb2::mega_service::detail {

// One SDK instance carries at most one file per direction. The client can be
// destroyed synchronously on cancellation or retained by an account. A weak
// registration never keeps a completed transfer or its slot reservations alive.
class SdkSlotWindow {
    struct State {
        core::Bandwidth pool;
        core::SlotClaim claim;
        core::SlotRamp ramp;
        core::SlotRecovery recovery;
        std::int64_t size;
        std::function<void(int)> notify;
        int previous = -1;
        bool adaptive;
        std::mutex mutex;
        bool paused = false, draining = false;

        State(const core::Bandwidth& bandwidth, std::int64_t bytes, int start,
              std::function<void(int)> changed, int retrySlots)
            : pool(bandwidth), claim(pool ? pool->slotBudget : nullptr, start > 0), ramp(start), recovery(retrySlots), size(bytes),
              notify(std::move(changed)), adaptive(start > 0) {}

        unsigned request(int capacity, int busy, std::int64_t completed) {
            std::lock_guard lock(mutex);
            if (paused) return 0;
            constexpr std::int64_t MiB = 1024 * 1024;
            if (size > 0) capacity = static_cast<int>(std::min<std::int64_t>(capacity, 1 + (size - 1) / MiB));
            if (adaptive) {
                const auto rate = pool ? pool->bytesPerSecond.load() / std::max(1, pool->active.load()) : 0;
                const auto available = static_cast<int>(std::clamp<std::int64_t>((size - completed) / MiB, 0, capacity));
                ramp.sample(core::SlotRamp::Clock::now(), completed, previous, available, rate, capacity);
            }
            const int wanted = adaptive ? std::min(capacity, ramp.wanted()) : capacity;
            const auto grant = claim.update(recovery.active() ? recovery.apply(wanted, core::SlotRecovery::Clock::now(), completed, previous) : wanted, busy);
            draining = !grant && busy > 0;
            if (grant != previous) {
                previous = grant;
                if (notify) notify(grant);
            }
            return static_cast<unsigned>(grant);
        }
    };
    std::shared_ptr<State> state_;

public:
    DispatchState poll(bool paused) {
        if (!state_) return DispatchState::running;
        std::lock_guard lock(state_->mutex);
        if (paused && !state_->paused) {
            state_->draining = false;
            state_->recovery.suspend();
            (void)state_->claim.update(0, 0);
            if (state_->previous != 0 && state_->notify) state_->notify(0);
            state_->previous = 0;
        }
        state_->paused = paused;
        return state_->previous == 0 && !state_->draining ? DispatchState::waiting : DispatchState::running;
    }

    SdkSlotWindow(mega::MegaApi& api, int direction, const core::Bandwidth& pool,
                  std::int64_t size, int start, std::function<void(int)> notify, int retrySlots = 0,
                  std::shared_ptr<std::atomic_int> connections = {}) {
#ifdef MB2_LIVE_SLOT_WINDOW
        if (!pool && !start && !notify && !retrySlots && !connections) {
            api.setTransferSlotWindow(direction, {});
            return;
        }
        state_ = std::make_shared<State>(pool, size, start, std::move(notify), retrySlots);
        auto claim = [ref = std::weak_ptr<State>(state_)](
            unsigned maximum, unsigned busy, long long completed) noexcept {
            if (const auto state = ref.lock()) {
                try { return state->request(static_cast<int>(maximum), static_cast<int>(busy), completed); }
                catch (...) { return 0u; }
            }
            // Cancellation may race the last SDK callback. An expired
            // transfer must never acquire a fresh set of ranges.
            return 0u;
        };
        if (connections) {
            connections->store(0);
            api.setTransferSlotWindow(direction, mega::activity::RangeWindow{
                claim, std::make_shared<mega::activity::Downloads>(std::move(connections))});
        } else api.setTransferSlotWindow(direction, claim);
#else
        (void)api; (void)direction; (void)pool; (void)size; (void)start; (void)notify; (void)retrySlots; (void)connections;
#endif
    }

    SdkSlotWindow(mega::MegaApi& api, const core::Bandwidth& pool, std::int64_t size, TransferControl control)
        : SdkSlotWindow(api, mega::MegaTransfer::TYPE_DOWNLOAD, pool, size, control.adaptiveStart,
                        [trace = control.slotTrace ? *control.slotTrace : DownloadTrace{}](int count) {
                            trace({.phase = DownloadEvent::Phase::concurrency, .count = count});
                        }, control.retrySlots, control.slotTrace ? control.slotTrace->connections : nullptr) {}
};

} // namespace mb2::mega_service::detail
