#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace mb2::core {

// Temporary dispatch ceiling after a storage rate limit. Leave the SDK
// connection count intact: changing it would restart the transfer.
class SlotRecovery {
public:
    using Clock = std::chrono::steady_clock;
    explicit SlotRecovery(int initial) : limit_(initial) {}
    bool active() const { return limit_ > 0; }
    void suspend() { started_ = false; }
    int apply(int wanted, Clock::time_point now, std::int64_t completed, int granted) {
        if (!limit_) return wanted;
        if (!started_ || granted <= 0 || granted < std::min(wanted, limit_) || completed < baseBytes_) {
            started_ = true;
            baseTime_ = now;
            baseBytes_ = completed;
        } else if (completed > baseBytes_ && now - baseTime_ >= std::chrono::seconds{5}) {
            // One step per successful interval, never catch up after a stall.
            if (wanted > limit_) limit_ = std::min(wanted, limit_ + std::max(1, limit_ / 4));
            baseTime_ = now;
            baseBytes_ = completed;
        }
        return std::min(wanted, limit_);
    }

private:
    int limit_;
    bool started_ = false;
    Clock::time_point baseTime_{};
    std::int64_t baseBytes_ = 0;
};

// Grow only while the current request has actually been granted. Ignore
// samples that span a pause, a competing transfer or a service stall.
class SlotRamp {
public:
    using Clock = std::chrono::steady_clock;
    explicit SlotRamp(int start) : wanted_(start), before_(start) {}
    int wanted() const { return wanted_; }

    void sample(Clock::time_point now, std::int64_t completed, int granted, int available,
                std::int64_t speedLimit, int ceiling) {
        if (granted < wanted_ || completed < baseBytes_ || !started_ ||
            now - baseTime_ >= std::chrono::seconds{12}) {
            baseTime_ = now;
            baseBytes_ = completed;
            started_ = true;
            testing_ = false;
            return;
        }
        if (completed == baseBytes_ || now < retryAt_) return;
        const double seconds = std::chrono::duration<double>(now - baseTime_).count();
        if (testing_ && seconds < 1.5) return;
        const double speed = static_cast<double>(completed - baseBytes_) / std::max(0.01, seconds);
        baseBytes_ = completed;
        baseTime_ = now;
        if ((speedLimit && speed >= 0.9 * static_cast<double>(speedLimit)) ||
            (testing_ && speed < baseline_ * 1.05)) {
            if (testing_ && speed < baseline_ * 0.95) wanted_ = before_;
            retryAt_ = now + std::chrono::seconds{12};
            testing_ = false;
            return;
        }
        if (wanted_ >= ceiling || available <= 0) return;
        before_ = wanted_;
        wanted_ = std::min(ceiling, wanted_ + std::min(available, std::max(1, wanted_ / 2)));
        testing_ = true;
        baseline_ = speed;
    }

private:
    int wanted_, before_;
    Clock::time_point baseTime_{}, retryAt_{};
    std::int64_t baseBytes_ = 0;
    double baseline_ = 0;
    bool started_ = false, testing_ = false;
};

} // namespace mb2::core
