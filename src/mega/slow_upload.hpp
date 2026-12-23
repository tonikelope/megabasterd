#pragma once
#include "mega/upload_checkpoint_store.hpp"
#include "core/slot_budget.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace mb2::mega_service {

struct UploadEvent {
    enum class Phase { temporaryError, stalled, resumed, firstProgress };
    Phase phase;
    int error{};
    std::int64_t elapsedMs{};
};

struct DownloadProgress;
struct UploadRecovery {
    // Shared with settings so switching recovery off also affects a running upload.
    std::shared_ptr<const std::atomic<int>> minimumBytesPerSecond{};
    std::function<void(int, std::int64_t)> reconnected{};
    std::function<void(int)> slotChanged{};
    UploadCheckpoints checkpoints{};
    std::size_t ordinal{};
    std::function<void(UploadEvent)> trace{};
    std::shared_ptr<core::SlotBudget> folderSlots{};
    std::function<void(std::size_t, int)> memberSlots{};
    std::function<void(std::size_t, const DownloadProgress*)> memberProgress{};
    std::shared_ptr<std::atomic<int>> connections{};
    std::function<std::shared_ptr<std::atomic<int>>(std::size_t)> memberConnections{};
};

namespace detail {

// WS uploads do not run through TransferSlot::dispatchWindow. The SDK
// applies PUT connection changes to its live WS pool. Zero means pause,
// never pass it to setMaxConnections (the SDK rejects zero).
class WsUploadWindow {
    core::SlotClaim claim_, folder_;
    int ceiling_, previous_ = -1;
public:
    WsUploadWindow(std::shared_ptr<core::SlotBudget> budget, int requested, std::int64_t bytes,
                   std::shared_ptr<core::SlotBudget> folder = {})
        : claim_(std::move(budget)), folder_(std::move(folder)), ceiling_(std::clamp(requested, 1, 20)) {
        if (bytes > 0) ceiling_ = static_cast<int>(std::min<std::int64_t>(ceiling_, 1 + (bytes - 1) / 1048576));
    }
    int ceiling() const { return ceiling_; }
    template<class Apply>
    bool poll(bool paused, Apply apply) {
        const int grant = claim_.update(folder_.update(paused ? 0 : ceiling_, 0), 0);
        if (grant != previous_) {
            apply(grant); // Publish zero as a wait, never as an SDK connection limit.
            previous_ = grant;
        }
        return grant != 0;
    }
};

// Read by the service thread. SDK callbacks only publish numeric values.
class UploadActivity {
    using Clock = std::chrono::steady_clock;
    Clock::time_point since_;
    std::int64_t previous_ = 0;
    bool stalled_ = false, started_ = false;
public:
    std::atomic<std::int64_t> position{0};
    std::atomic<int> error{0};
    explicit UploadActivity(Clock::time_point now = Clock::now()) : since_(now) {}
    void sample(Clock::time_point now, bool paused, const UploadRecovery& recovery) {
        if (!recovery.trace) return;
        if (const auto code = error.exchange(0)) recovery.trace({UploadEvent::Phase::temporaryError, code});
        const auto bytes = position.load();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - since_).count();
        if (paused || bytes != previous_) {
            if (!paused && bytes > previous_ && (stalled_ || !started_)) {
                recovery.trace({stalled_ ? UploadEvent::Phase::resumed : UploadEvent::Phase::firstProgress, 0, elapsed});
                started_ = true;
            }
            previous_ = bytes;
            stalled_ = false;
            since_ = now;
        } else if (!stalled_ && elapsed >= 15000) {
            stalled_ = true;
            recovery.trace({UploadEvent::Phase::stalled, 0, elapsed});
        }
    }
};

// One monitor per SDK file. The SDK listener only publishes progress.
// Sampling and issuing reconnects belong to the service thread.
class SlowUpload {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr int maxAttempts = 10;
    static constexpr auto interval = std::chrono::seconds{30};

    void progress(std::int64_t bytes, std::int64_t total, bool active) noexcept {
        if (!active || bytes < 0 || bytes >= total) {
            inactive();
            return;
        }
        position_.store(bytes, std::memory_order_relaxed);
    }
    void inactive() noexcept {
        position_.store(-1, std::memory_order_relaxed);
        interrupted_.store(true, std::memory_order_release);
    }

    template<class Reconnect>
    void sample(Clock::time_point now, bool paused, std::int64_t cap, const UploadRecovery& policy,
                Reconnect reconnect) {
        const auto threshold = policy.minimumBytesPerSecond
            ? policy.minimumBytesPerSecond->load(std::memory_order_relaxed) : 0;
        const auto interrupted = interrupted_.exchange(false, std::memory_order_acquire);
        const auto bytes = position_.load(std::memory_order_relaxed);
        if (attempts_ >= maxAttempts || paused || threshold <= 0 || bytes < 0 ||
            (cap > 0 && cap <= threshold)) {
            startBytes_ = -1;
            return;
        }
        if (interrupted || startBytes_ < 0 || bytes < startBytes_ || threshold != threshold_ ||
            cap != cap_ || now - since_ >= interval * 2) {
            startBytes_ = bytes;
            since_ = now;
            threshold_ = threshold;
            cap_ = cap;
            return;
        }
        const auto elapsed = now - since_;
        if (elapsed < interval) return;
        const auto speed = static_cast<std::int64_t>(
            static_cast<double>(bytes - startBytes_) / std::chrono::duration<double>(elapsed).count());
        startBytes_ = bytes;
        since_ = now;
        if (speed >= threshold || position_.load(std::memory_order_relaxed) != bytes) return;
        reconnect();
        ++attempts_;
        if (policy.reconnected) policy.reconnected(attempts_, speed);
    }

private:
    std::atomic<std::int64_t> position_{-1};
    std::atomic_bool interrupted_{false};
    Clock::time_point since_{};
    std::int64_t startBytes_ = -1, cap_ = 0;
    int attempts_ = 0, threshold_ = 0;
};

} // namespace detail
} // namespace mb2::mega_service
