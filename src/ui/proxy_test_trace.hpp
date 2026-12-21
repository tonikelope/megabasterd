#pragma once

#include "smartproxy/route_policy.hpp"

namespace mb2::desktop {

// Only numeric diagnostics leave the worker. The ordinal is the unsorted
// catalog row for this run, independent of changes in the displayed ranking.
struct ProxyTestTrace {
    enum class State { started, blocked, quota, unsupported, finished, cancelled, unavailable, stale };
    struct Request {
        bool performed = false;
        long tunnel = 0, http = 0;
        int curl = 0;
        long long elapsedMs = 0, bytes = 0;
        long proxyError = 0;
    };
    int ordinal = 0;
    smartproxy::ProxyProtocol protocol{};
    int timeout = 0;
    bool download = false;
    State state = State::started;
    Request first{}, storage{};
    int apiError = 0;
    smartproxy::RouteOutcome outcome = smartproxy::RouteOutcome::cancelled;
    long long elapsedMs = 0;
};

} // namespace mb2::desktop
