#pragma once

#include "core/slot_budget.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>

namespace mb2::core {

// One pool per direction. A single share belongs to an entire file, even when
// the transport splits it into several simultaneous requests.
struct BandwidthPool {
    std::atomic<std::int64_t> bytesPerSecond{0};
    std::atomic<int> active{0};
    const std::shared_ptr<SlotBudget> slotBudget = std::make_shared<SlotBudget>();
};
using Bandwidth = std::shared_ptr<BandwidthPool>;

class BandwidthShare {
public:
    explicit BandwidthShare(const Bandwidth& pool) : pool_(pool) { include(true); }
    BandwidthShare(const BandwidthShare&) = delete;
    BandwidthShare& operator=(const BandwidthShare&) = delete;
    ~BandwidthShare() { include(false); }

    void include(bool value) {
        if (pool_ && counted_ != value) {
            pool_->active.fetch_add(value ? 1 : -1, std::memory_order_relaxed);
            counted_ = value;
        }
    }

    std::int64_t rate() const {
        if (!pool_) return 0;
        const auto cap = pool_->bytesPerSecond.load(std::memory_order_relaxed);
        if (!cap) return 0;
        return std::max<std::int64_t>(1, cap / std::max(1, pool_->active.load(std::memory_order_relaxed)));
    }

    std::shared_ptr<SlotBudget> slotBudget() const { return pool_ ? pool_->slotBudget : nullptr; }
    explicit operator bool() const { return static_cast<bool>(pool_); }

private:
    Bandwidth pool_;
    bool counted_ = false;
};

} // namespace mb2::core
