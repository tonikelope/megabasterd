#pragma once
#include "mega/mega_service.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace mb2::desktop {

// One per active file. Worker callbacks only publish counters. Use the same
// monotonic UI clock for both directions and never feed a display rate back
// to the transport, slot allocation, or recovery thresholds.
class TransferMeter {
public:
    using Clock = std::chrono::steady_clock;
    using Sample = std::array<std::int64_t, 3>;
    void update(const mega_service::DownloadProgress& p) noexcept {
        total_.store(p.totalBytes, std::memory_order_relaxed);
        hint_.store(p.bytesPerSecond, std::memory_order_relaxed);
        bytes_.store(p.transferredBytes, std::memory_order_release);
    }
    Sample sample() const noexcept {
        return {bytes_.load(std::memory_order_acquire), total_.load(std::memory_order_relaxed),
                hint_.load(std::memory_order_relaxed)};
    }
    void reset(std::int64_t payload = 0) noexcept {
        previous_ = payload > 0 ? payload : bytes_.load(std::memory_order_acquire);
        average_ = 0;
        last_ = {};
    }

    // Only the first estimate comes from the transport. Some providers report
    // a lifetime average, which is too slow to reflect a mid-transfer change.
    std::int64_t display(Clock::time_point now, const Sample& data, bool paused, std::int64_t payload = 0) noexcept {
        const auto [committed, total, estimate] = data;
        const auto bytes = payload > 0 ? payload : committed;
        const auto hint = payload > 0 ? 0 : estimate;
        if (paused || bytes < 0 || (total > 0 && committed >= total) || bytes < previous_) {
            reset(payload);
            return 0;
        }
        // Filter bursty callbacks once per file. Totals sum these displayed
        // rates directly, so pausing a row removes its contribution at once.
        // At 250 ms this admits 18% of a step, reaching 91% after 3 seconds.
        constexpr double damping = 1.25;
        constexpr double idleGrace = 1.0;
        constexpr double idleDecay = 0.4;
        const double seconds = std::chrono::duration<double>(now - last_).count();
        if (bytes == previous_) {
            if (seconds >= 3) average_ = 0;
            if (average_ == 0) return 0;
            // Some providers report only once a second. Avoid a sawtooth
            // between reports, but fade faster than the live rate on stalls.
            return std::llround(average_ * std::exp(-std::max(0.0, seconds - idleGrace) / idleDecay));
        }
        if (previous_ < 0 || last_ == Clock::time_point{} || seconds >= 3 || (average_ == 0 && hint > 0)) {
            // Resumed bytes (including a restored MegaCrypter prefix) carry
            // a zero hint and must not be counted as new network traffic.
            average_ = bytes > 0 ? static_cast<double>(std::max<std::int64_t>(0, hint)) : 0;
        } else if (seconds > 0) {
            const double recent = static_cast<double>(bytes - previous_) / seconds;
            average_ = average_ == 0 ? recent : average_ + (recent - average_) * -std::expm1(-seconds / damping);
        }
        previous_ = bytes;
        last_ = now;
        return std::llround(average_);
    }

private:
    std::atomic<std::int64_t> bytes_{-1}, total_{-1}, hint_{0};
    std::int64_t previous_ = -1;
    double average_ = 0;
    Clock::time_point last_{};
};
} // namespace mb2::desktop
