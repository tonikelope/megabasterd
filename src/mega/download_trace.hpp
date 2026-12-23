#pragma once

#include <atomic>
#include <memory>
#include <cstdint>
#include <functional>

namespace mb2::mega_service {

// Ephemeral ordinals identify routes within one download, never vault IDs or addresses.
struct DownloadEvent {
    enum class Phase { catalog, concurrency, info, resolve, data, route, unavailable, reassign };
    Phase phase;
    unsigned worker = 0;
    unsigned ordinal = 0;
    long http = 0;
    long tunnel = 0;
    unsigned curl = 0;
    std::int64_t elapsedMs = 0;
    int count = 0;
    int eligible = 0;
    int cooling = 0;
    std::int64_t start = -1;
    std::uint64_t size = 0;
    unsigned request = 0;
    std::int64_t blockedMs = 0;
    bool slow = false;
};
struct DownloadTrace {
    std::function<void(DownloadEvent)> sink{};
    // Per transfer, not the number of credentials, sockets or configured slots.
    std::shared_ptr<std::atomic_int> delivering{};
    std::shared_ptr<std::atomic_bool> routeQuota{};
    std::shared_ptr<std::atomic_int> connections{};
    void operator()(const DownloadEvent& event) const noexcept {
        if (sink) {
            try { sink(event); } catch (...) { /* Reporting cannot interrupt the transfer. */ }
        }
    }
};

} // namespace mb2::mega_service
