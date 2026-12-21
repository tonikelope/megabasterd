#pragma once

#include "smartproxy/route_policy.hpp"

#include <bit>
#include <chrono>
#include <algorithm>
#include <cstdint>
#include <mutex>

namespace mb2::smartproxy {
// Per-endpoint session data. No request URLs, headers, addresses or credentials.
class RouteStatistics {
public:
    static constexpr auto speedLifetime = std::chrono::minutes{5};
    struct Sample {
        std::uint64_t active = 0;
        std::uint64_t success = 0;
        std::uint64_t proxyErrors = 0;
        std::uint64_t serviceErrors = 0;
        std::uint64_t authenticationErrors = 0;
        std::uint64_t rateLimits = 0;
        std::uint64_t quotaLimits = 0;
        std::uint64_t elapsedMs = 0;
        bool verified = false;
        bool testFailed = false;
        bool testBlocked = false;
        bool authenticationRejected = false;
        bool suspended() const noexcept {
            return (testBlocked || authenticationRejected) && blockedUntil == RoutePolicy::TimePoint::max();
        }
        std::uint64_t bytesPerSecond = 0;
        RoutePolicy::TimePoint measuredAt = RoutePolicy::TimePoint::min();
        bool quotaBlocked = false;
        RoutePolicy::TimePoint blockedUntil = RoutePolicy::TimePoint::min();
        std::uint16_t recent = 0;
        unsigned observations = 0;
        void observe(bool ok) noexcept {
            recent = static_cast<std::uint16_t>((recent << 1) | unsigned(ok));
            observations = std::min(16u, observations + 1);
        }
        // Only transport outcomes enter the rolling window. Speed fades out
        // after five minutes. Apply load only when assigning new downloads.
        int score(RoutePolicy::TimePoint now, bool shareLoad = false) const noexcept {
            if (!verified || now < blockedUntil || !observations) return 0;
            const int good = std::popcount(recent);
            const int reliability = 60 * good / static_cast<int>(observations);
            const auto rate = bytesPerSecond && now - measuredAt < speedLifetime
                ? bytesPerSecond / (shareLoad ? active + 1 : 1) : 0;
            const auto scale = rate + 512 * 1024;
            const int speed = static_cast<int>((30 * rate + scale / 2) / scale);
            return reliability + std::min(good, 10) + speed;
        }
        bool operator==(const Sample&) const = default;
    };
    bool unblock(RoutePolicy::TimePoint now) {
        std::lock_guard lock(mutex_);
        if (values_.blockedUntil <= now) return false;
        values_.testBlocked = false;
        values_.quotaBlocked = false;
        values_.authenticationRejected = false;
        values_.blockedUntil = RoutePolicy::TimePoint::min();
        failures_ = 0;
        return true;
    }
    void resetRanking() {
        std::lock_guard lock(mutex_);
        const auto active = values_.active;
        const bool keepBlock = values_.testBlocked;
        const auto until = !keepBlock && values_.suspended() ? RoutePolicy::TimePoint::min() : values_.blockedUntil;
        const auto quota = values_.quotaBlocked;
        values_ = {};
        values_.active = active;
        values_.testFailed = values_.testBlocked = keepBlock;
        values_.blockedUntil = until;
        values_.quotaBlocked = quota;
        failures_ = 0;
    }
    // Only called while constructing an unpublished catalog.
    void restoreRanking(Sample saved) {
        saved.active = 0;
        values_ = saved;
        if (!saved.verified) failures_ = std::min(9u, saved.observations - static_cast<unsigned>(std::bit_width(unsigned(saved.recent))));
    }
    // Quota is local to this exit. Preserve successful tunnel health and
    // authentication history, including when another slot finishes later.
    void deferQuota(RoutePolicy::TimePoint until) {
        std::lock_guard lock(mutex_);
        if (until >= values_.blockedUntil) {
            values_.blockedUntil = until;
            values_.quotaBlocked = true;
        }
    }
    void begin() {
        std::lock_guard lock(mutex_);
        ++values_.active;
    }
    bool available(RoutePolicy::TimePoint now) const {
        std::lock_guard lock(mutex_);
        return now >= values_.blockedUntil;
    }
    RoutePolicy::TimePoint end(RouteOutcome outcome, std::chrono::milliseconds duration,
                               RoutePolicy::TimePoint now, RoutePolicy::Clock::duration maximum, std::uint64_t bytes = 0) {
        std::lock_guard lock(mutex_);
        if (!values_.active) return values_.blockedUntil;
        --values_.active;
        return record(outcome, duration, now, maximum, bytes);
    }
    // Probes share transport health but never consume a download reservation or
    // manufacture throughput. A late reply cannot clear a newer incident.
    bool probe(RouteOutcome outcome, std::chrono::milliseconds duration, RoutePolicy::TimePoint now,
               RoutePolicy::Clock::duration maximum, RoutePolicy::TimePoint expectedBlock, bool blockFailure = false,
               bool individual = false) {
        std::lock_guard lock(mutex_);
        if (values_.blockedUntil != expectedBlock || (!individual && values_.quotaBlocked && now < expectedBlock) ||
            outcome == RouteOutcome::cancelled) return false;
        if (outcome == RouteOutcome::completed) {
            values_.testBlocked = false;
            values_.blockedUntil = RoutePolicy::TimePoint::min();
            values_.quotaBlocked = false;
        } else if (outcome == RouteOutcome::originQuotaExceeded && !values_.suspended()) {
            values_.quotaBlocked = true;
            values_.blockedUntil = std::max(values_.blockedUntil, now + maximum);
        }
        record(outcome, duration, now, maximum, 0, true);
        if (outcome != RouteOutcome::completed) {
            values_.verified = false;
            values_.testFailed = true;
            if (blockFailure) {
                values_.testBlocked = true;
                values_.quotaBlocked = false;
                values_.blockedUntil = RoutePolicy::TimePoint::max();
            }
        }
        return true;
    }
    Sample sample() const {
        std::lock_guard lock(mutex_);
        return values_;
    }
private:
    RoutePolicy::TimePoint record(RouteOutcome outcome, std::chrono::milliseconds duration,
                                  RoutePolicy::TimePoint now, RoutePolicy::Clock::duration maximum,
                                  std::uint64_t bytes, bool manual = false) {
        switch (outcome) {
        case RouteOutcome::completed:
            ++values_.success;
            if (now >= values_.blockedUntil) {
                values_.observe(true);
                values_.verified = true;
                values_.testFailed = false;
                values_.authenticationRejected = false;
                failures_ = 0;
                // Use whole, uncapped ranges only. Small tails mostly measure setup latency.
                if (bytes >= 64 * 1024 && duration.count() > 0 && now >= values_.measuredAt) {
                    const auto rate = static_cast<std::uint64_t>(
                        std::min<double>(1e12, static_cast<double>(bytes) * 1000 / duration.count()));
                    const bool fresh = values_.bytesPerSecond && now - values_.measuredAt < speedLifetime;
                    values_.bytesPerSecond = fresh ? (3 * values_.bytesPerSecond + rate) / 4 : rate;
                    values_.measuredAt = now;
                }
            }
            if (duration.count() > 0) values_.elapsedMs += static_cast<std::uint64_t>(duration.count());
            break;
        case RouteOutcome::proxyUnavailable:
        case RouteOutcome::proxyConnectionFailed:
        case RouteOutcome::proxyAuthenticationRejected:
            ++values_.proxyErrors;
            values_.verified = false;
            values_.bytesPerSecond = 0;
            if (outcome == RouteOutcome::proxyAuthenticationRejected) ++values_.authenticationErrors;
            // Do not count parallel failures of the same tunnel as consecutive
            // incidents. A previously good route gets a shorter first timeout.
            if (values_.suspended()) break;
            if (now >= values_.blockedUntil || manual) {
                values_.quotaBlocked = false;
                values_.observe(false);
                // Only two independent credential rejections suspend a route.
                // Simultaneous failures from a single wave count once.
                const bool rejected = outcome == RouteOutcome::proxyAuthenticationRejected;
                if (rejected && values_.authenticationRejected) {
                    values_.blockedUntil = RoutePolicy::TimePoint::max();
                    break;
                }
                values_.authenticationRejected = rejected;
                auto delay = maximum;
                if (outcome == RouteOutcome::proxyConnectionFailed) {
                    const RoutePolicy::Clock::duration backoff = std::chrono::seconds{(values_.success ? 10LL : 30LL) << failures_};
                    delay = std::min(maximum, backoff);
                }
                failures_ = std::min(failures_ + 1, 9u);
                values_.blockedUntil = std::max(values_.blockedUntil, now >= RoutePolicy::TimePoint::max() - delay ?
                    RoutePolicy::TimePoint::max() : now + delay);
            } else if (outcome == RouteOutcome::proxyAuthenticationRejected && !values_.authenticationRejected) {
                // Upgrade a short connection backoff once, never shorten a
                // longer deadline already recorded by another download.
                values_.authenticationRejected = true;
                const auto until = now >= RoutePolicy::TimePoint::max() - maximum ?
                    RoutePolicy::TimePoint::max() : now + maximum;
                if (until > values_.blockedUntil) values_.quotaBlocked = false;
                values_.blockedUntil = std::max(values_.blockedUntil, until);
            }
            break;
        case RouteOutcome::cancelled:
            break;
        default:
            ++values_.serviceErrors;
            if (outcome == RouteOutcome::originRateLimited) ++values_.rateLimits;
            if (outcome == RouteOutcome::originQuotaExceeded) ++values_.quotaLimits;
            break;
        }
        return values_.blockedUntil;
    }
    mutable std::mutex mutex_;
    unsigned failures_ = 0;
    Sample values_;
};
} // namespace mb2::smartproxy
