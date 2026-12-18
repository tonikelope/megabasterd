#pragma once

#include "smartproxy/route_statistics.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace mb2::smartproxy {

// Keep the latest useful observation for each eligible route. If a fast
// proxy slows down and the next fastest fails, other routes can still help.
// No addresses or credentials. Allocate only when preparing the provider.
class RangePace {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    explicit RangePace(std::size_t capacity) { samples_.reserve(capacity); }

    // Register the same one-based ordinals as the provider before publishing it.
    void addRoute(std::shared_ptr<RouteStatistics> health = {}) {
        samples_.push_back({std::move(health)});
    }

    void completed(unsigned route, std::uint64_t bytes, Time began, Time now) {
        if (!route || route > samples_.size() || bytes < 64 * 1024 || now <= began) return;
        const double rate = static_cast<double>(bytes) / std::chrono::duration<double>(now - began).count();
        std::lock_guard lock(mutex_);
        auto& sample = samples_[route - 1];
        // Concurrent requests on a shared endpoint can report out of order.
        if (now > sample.at) {
            sample.rate = rate;
            sample.at = now;
        }
    }

    void blocked(unsigned route, Time now) {
        if (!route || route > samples_.size()) return;
        std::lock_guard lock(mutex_);
        auto& sample = samples_[route - 1];
        if (now >= sample.at) {
            sample.rate = 0;
            sample.at = now;
        }
    }

    class Window {
    public:
        bool retire(RangePace& pace, unsigned route, std::uint64_t bytes, bool limited, Time now,
                    std::uint64_t remaining = 0) {
            if (limited || !started_ || bytes < base_) {
                slowWindows_ = 0;
                started_ = !limited;
                at_ = now;
                base_ = bytes;
                return false;
            }
            // Restart at fast bursts, even if curl split off a small final packet.
            // One second of data at the minimum rate is enough to rebase, but
            // only while the observed rate actually meets that minimum.
            constexpr auto interval = std::chrono::seconds{10};
            constexpr std::uint64_t minimumRate = 8192;
            const auto elapsed = now - at_;
            const auto delta = bytes - base_;
            if (elapsed < interval) {
                if (delta >= minimumRate && delta >= minimumRate * std::chrono::duration<double>(elapsed).count()) {
                    slowWindows_ = 0;
                    at_ = now;
                    base_ = bytes;
                }
                return false;
            }
            const double rate = static_cast<double>(delta) / std::chrono::duration<double>(elapsed).count();
            at_ = now;
            base_ = bytes;
            if (rate < minimumRate / 8) {
                if (slowWindows_ < 3) ++slowWindows_;
            } else slowWindows_ = 0;
            if (rate >= minimumRate) return false;

            // Prefer finishing a short tail over replaying its partial chunk.
            // If three windows trickle and even the remaining bytes would take
            // over two minutes at the latest rate, allow an idle spare as well.
            const bool longTail = slowWindows_ >= 3 && remaining > rate * 120;
            std::lock_guard lock(pace.mutex_);
            const bool trySpare = slowWindows_ >= 2 && now >= pace.nextSpare_ &&
                                  (remaining >= 64 * 1024 || longTail);
            for (std::size_t i = 0; i < pace.samples_.size(); ++i) {
                const auto& peer = pace.samples_[i];
                if (i + 1 == route || peer.at > now) continue;
                // An expired speed cannot justify an immediate switch. It
                // also must not permanently exclude a healthy idle route.
                const bool recent = peer.rate > 0 && now - peer.at < std::chrono::seconds{30};
                if (recent && peer.rate > 8 * rate &&
                    (!peer.health || peer.health->available(peer.at))) return true;
                if (!trySpare || recent || !peer.health) continue;
                const auto stats = peer.health->sample();
                if (stats.active || stats.blockedUntil > now ||
                    (!stats.verified && (peer.at != Time::min() || stats.proxyErrors || stats.serviceErrors))) continue;
                // Several workers may slow at once. Allow one exploratory
                // handoff per interval, without delaying proven alternatives.
                pace.nextSpare_ = now + interval;
                return true;
            }
            return false;
        }
    private:
        bool started_ = false;
        unsigned slowWindows_ = 0;
        Time at_{};
        std::uint64_t base_ = 0;
    };

private:
    struct Sample {
        std::shared_ptr<RouteStatistics> health;
        double rate = 0;
        Time at = Time::min();
    };
    Time nextSpare_ = Time::min();
    std::mutex mutex_;
    std::vector<Sample> samples_;
};
} // namespace mb2::smartproxy
