#pragma once

#include "smartproxy/proxy_endpoint.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace mb2::smartproxy {

class RouteStatistics;

enum class RouteMode {
    direct,
    requiredProxy,
};

enum class RouteOutcome {
    completed,
    cancelled,
    proxyConnectionFailed,
    proxyUnavailable,
    proxyAuthenticationRejected,
    originRateLimited,
    originQuotaExceeded,
    originTlsRejected,
    originIntegrityFailed,
    originRequestFailed,
};

// CONNECT errors belong to the proxy, even if the same HTTP status from
// the origin would mean a service wait. curl codes are stable across SDKs.
inline RouteOutcome proxyFailure(long tunnel, long curlCode) noexcept
{
    if (tunnel == 407) return RouteOutcome::proxyAuthenticationRejected;
    if ((tunnel >= 400 && tunnel < 500 && tunnel != 408 && tunnel != 429) ||
        (!tunnel && (curlCode == 5 || curlCode == 7 || curlCode == 97)))
        return RouteOutcome::proxyUnavailable;
    return RouteOutcome::proxyConnectionFailed;
}

class RoutePolicy {
    struct Entry;
    struct Assignment;
    struct State;

public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct Limits {
        std::size_t authorizedEndpoints;
        std::size_t concurrentRequests;
        std::size_t concurrentRequestsPerEndpoint;
        Clock::duration proxyCooldown;
        bool rotateAfterSuccess = false;
    };

    class Lease {
    public:
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&&) noexcept;
        Lease& operator=(Lease&&) noexcept;
        ~Lease();

        // The authorized endpoint is immutable until release. A direct lease has no endpoint.
        [[nodiscard]] const ProxyEndpoint* endpoint() const noexcept;
        [[nodiscard]] bool active() const noexcept;
        TimePoint complete(RouteOutcome outcome, TimePoint now = Clock::now(), std::uint64_t bytes = 0) noexcept;

    private:
        friend class RoutePolicy;
        Lease(std::shared_ptr<State> state, std::shared_ptr<Entry> entry,
              std::shared_ptr<Assignment> assignment = {}) noexcept;

        TimePoint started_{};
        std::shared_ptr<State> mState;
        std::shared_ptr<Entry> mEntry;
        std::shared_ptr<Assignment> mAssignment;
    };

    explicit RoutePolicy(Limits limits);
    RoutePolicy(const RoutePolicy&) = delete;
    RoutePolicy& operator=(const RoutePolicy&) = delete;

    // Atomically replaces the user-authorized set. Invalid input leaves the current set in place.
    [[nodiscard]] bool replaceRoutes(const std::vector<ProxyEndpoint>& endpoints,
                                     const std::vector<std::shared_ptr<RouteStatistics>>& session = {});

    // Empty means that admission is unavailable. A required-proxy acquire cannot return direct.
    [[nodiscard]] std::optional<Lease> acquire(RouteMode mode, TimePoint now = Clock::now(), std::optional<unsigned> worker = {});

private:
    std::shared_ptr<State> mState;
};

} // namespace mb2::smartproxy
