#pragma once

#include "mega/download_limit.hpp"
#include "mega/download_trace.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>

namespace mb2::mega_service {
namespace detail {
struct SdkResume;
// A transfer waiting inside the SDK must keep polling its slot window.
// WS transfers require an explicit SDK pause until a slot becomes available.
enum class DispatchState { running, waiting, pauseSdk };
}
struct PublicLinkGrant;

// Scoped to a single download. A reconnect targets all its current data
// requests, never the next range, a metadata lookup or a future retry.
class DownloadReconnect {
    // Registration and broadcast must be atomic with respect to each other.
    // The high half is the generation, the low half counts active requests.
    static constexpr std::uint64_t generation = std::uint64_t{1} << 32;
    std::atomic<std::uint64_t> state_{0};
    std::atomic<std::uint64_t> activity_{0};
    std::atomic<std::int64_t> payload_{0};

public:
    class Request {
        DownloadReconnect* owner_;
        std::uint64_t seen_;
    public:
        explicit Request(DownloadReconnect* owner) noexcept
            : owner_(owner), seen_(owner ? owner->state_.fetch_add(1, std::memory_order_relaxed) / generation : 0) {}
        Request(const Request&) = delete;
        Request& operator=(const Request&) = delete;
        ~Request() {
            if (owner_) owner_->state_.fetch_sub(1, std::memory_order_relaxed);
        }

        // Range downloads may receive bytes long before they commit a whole
        // block. Count activity during bandwidth pacing as well.
        void received(std::int64_t bytes = 0) const noexcept {
            if (!owner_) return;
            if (bytes > 0) owner_->payload_.fetch_add(bytes, std::memory_order_relaxed);
            owner_->activity_.fetch_add(1, std::memory_order_relaxed);
        }

        bool take() noexcept {
            if (!owner_) return false;
            const auto current = owner_->state_.load(std::memory_order_relaxed) / generation;
            if (current == seen_) return false;
            seen_ = current;
            return true;
        }
    };

    // Only successful HTTP data callbacks count. A pacing heartbeat is not traffic.
    std::int64_t payload() const noexcept {
        return payload_.load(std::memory_order_relaxed);
    }

    std::uint64_t activity() const noexcept {
        return activity_.load(std::memory_order_relaxed);
    }

    bool active() const noexcept {
        return state_.load(std::memory_order_relaxed) % generation != 0;
    }

    bool request() noexcept {
        auto state = state_.load(std::memory_order_relaxed);
        while (state % generation) {
            if (state_.compare_exchange_weak(state, state + generation, std::memory_order_relaxed)) return true;
        }
        return false;
    }
};

// Non-owning. The controls and per-job folder outlive the blocking transfer call.
struct TransferControl {
    const std::atomic_bool* pause;
    DownloadReconnect* reconnect;
    const std::filesystem::path* temporaryFolder;
    const detail::SdkResume* resume = nullptr;
    LimitNotice* limit = nullptr;
    const PublicLinkGrant* account = nullptr;
    const DownloadTrace* slotTrace = nullptr;
    int adaptiveStart = 0;
    int retrySlots = 0;
    bool smartQueue = false;
    constexpr TransferControl(const std::atomic_bool* paused = nullptr, DownloadReconnect* reset = nullptr,
                              const std::filesystem::path* folder = nullptr)
        : pause(paused), reconnect(reset), temporaryFolder(folder) {}

    bool paused() const noexcept { return pause && pause->load(std::memory_order_relaxed); }
};

} // namespace mb2::mega_service
