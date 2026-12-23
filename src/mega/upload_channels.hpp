#pragma once
#include "mega/upload_cancellation.hpp"
#include "core/slot_budget.hpp"
#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <utility>

namespace mb2::mega_service::detail {

// All channel state is protected by the account mutex. The SDK keeps a connection
// limit per WS pool, but one speed limit for the entire account.
class UploadChannels {
    struct Entry { int grant{}, ceiling{}; };
    std::map<const void*, Entry> active_;
    // A session owns one live window, shared by all its WS files. The
    // SDK samples this atomically without acquiring the account mutex.
    std::shared_ptr<std::atomic<int>> window_;
    int appliedSlots_ = 0;
    std::int64_t appliedSpeed_ = -1;
    std::uint64_t generation_ = 0;
public:
    struct Retired {};
    std::uint64_t generation() const noexcept { return generation_; }
    void retire() noexcept {
        ++generation_;
        active_.clear();
        if (window_) window_->store(0);
        window_.reset();
        appliedSlots_ = 0;
        appliedSpeed_ = -1;
    }
    template<class Api>
    class Channel {
        UploadChannels& group_;
        Api& api_;
        UploadStopTarget& target_;
        const std::uint64_t generation_;
        bool pauseRequested_ = false, paused_ = false;
    public:
        Channel(UploadChannels& group, Api& api, UploadStopTarget& target, int ceiling)
            : group_(group), api_(api), target_(target), generation_(group.generation_) {
            if (!group_.window_) group_.window_ = std::make_shared<std::atomic<int>>(0);
            group_.active_.emplace(this, Entry{0, ceiling});
        }
        Channel(const Channel&) = delete;
        Channel& operator=(const Channel&) = delete;
        ~Channel() {
            if (generation_ == group_.generation_) {
                grant(0);
                group_.active_.erase(this);
            }
        }
        void check() const {
            if (generation_ != group_.generation_) throw Retired{};
        }
        // A pause can arrive between submission and onTransferStart. Retry it
        // once the SDK assigns the file a tag. Never pause or resume a sibling.
        void applyPause() {
            const int tag = target_.tag();
            if (paused_ != pauseRequested_ && tag >= 0) {
                api_.pauseTransferByTag(tag, pauseRequested_);
                paused_ = pauseRequested_;
            }
        }
        void pauseTransfers(bool value, int) {
            pauseRequested_ = value;
            applyPause();
        }
        void retryPendingConnections(bool disconnect, bool includeTransfers) {
            if (group_.active_.size() == 1) api_.retryPendingConnections(disconnect, includeTransfers);
        }
        const auto& window() const { return group_.window_; }
        void grant(int value) {
            auto& file = group_.active_.at(this);
            const int next = std::clamp(value, 0, file.ceiling);
            if (next != file.grant) {
                group_.window_->fetch_add(next - file.grant);
                file.grant = next;
            }
        }
        void reconcile(int direction, int ceiling) {
            applyPause();
            // The public setter persists a preference and resizes live pools.
            // Only a configuration change belongs here, never a transient
            // grant while another worker is returning or claiming slots.
            const int limit = std::clamp(ceiling, 1, core::SlotBudget::maximum);
            if (limit != group_.appliedSlots_) {
                api_.setMaxConnections(direction, limit);
                group_.appliedSlots_ = limit;
            }
        }
        bool setMaxUploadSpeed(std::int64_t rate) {
            const auto count = std::max<std::int64_t>(1, std::count_if(group_.active_.begin(), group_.active_.end(),
                [](const auto& entry) { return entry.second.grant > 0; }));
            const auto total = std::min(rate, std::numeric_limits<std::int64_t>::max() / count) * count;
            if (total == group_.appliedSpeed_) return true;
            if (!api_.setMaxUploadSpeed(total)) return false;
            group_.appliedSpeed_ = total;
            return true;
        }
    };
};

// The SDK owns the event loop. While waiting for its callbacks, let other
// files submit work. Reacquire the mutex and validate the session before
// touching any SDK object, including during cancellation or timeout.
template<class Channel, class Result>
struct SharedUploadWait {
    Channel& channel;
    Result& result;
    std::unique_lock<std::mutex>& lock;
    auto wait(std::chrono::steady_clock::time_point deadline, core::StopToken stop) {
        lock.unlock();
        try {
            auto terminal = result.wait(deadline, stop);
            lock.lock();
            channel.check();
            return terminal;
        } catch (...) {
            if (!lock.owns_lock()) lock.lock();
            channel.check();
            throw;
        }
    }
};

} // namespace mb2::mega_service::detail
