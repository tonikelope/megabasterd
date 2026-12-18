#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>

namespace mb2::mega_service {

// Retry intervals are in seconds. Zero means the service did not give one.
struct DownloadLimit {
    int status = 0;
    int seconds = 0;

    static DownloadLimit from(int code, std::int64_t seconds) noexcept {
        if (code != 429 && code != 509) return {};
        return {code, static_cast<int>(std::clamp<std::int64_t>(seconds, 0, std::numeric_limits<int>::max()))};
    }

    explicit operator bool() const noexcept { return status != 0; }

    int delay(unsigned previous) const noexcept {
        if (seconds > 0) return seconds;
        // Match the SDK default for overquota and MegaBasterd's bounded
        // exponential wait for throttling without server guidance.
        return status == 509 ? 3600 : 2 << std::min(previous, 2u);
    }
};

// A single aggregate for the SDK callback thread and the blocking caller.
// Never replace a long wait with a shorter response from a sibling request.
class LimitNotice {
public:
    void report(DownloadLimit value) noexcept {
        if (!value) return;
        auto current = value_.load();
        while ((!current || value.delay(0) > current.delay(0)) &&
               !value_.compare_exchange_weak(current, value)) {}
    }
    DownloadLimit get() const noexcept { return value_.load(); }
    DownloadLimit take() noexcept { return value_.exchange(DownloadLimit{}); }

private:
    std::atomic<DownloadLimit> value_{DownloadLimit{}};
};

} // namespace mb2::mega_service
