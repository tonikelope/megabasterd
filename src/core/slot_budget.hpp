#pragma once

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace mb2::core {

class SlotClaim;

// One budget for each direction. Callers may lower the limit at any time.
// Keep outstanding reservations until their owners observe the new window.
class SlotBudget {
public:
    static constexpr int maximum = 100;
    static constexpr int proxyInitial = 64;
    static constexpr int initial = 32;

    explicit SlotBudget(int limit = initial) : limit_(std::clamp(limit, 1, maximum)) {}

    int limit() {
        std::lock_guard lock(mutex_);
        return limit_;
    }

    void setLimit(int limit) {
        std::lock_guard lock(mutex_);
        limit_ = std::clamp(limit, 1, maximum);
        rebalance();
    }

    // SmartProxy can borrow additional capacity while actually routing data.
    // The two ceilings never add up, including while a limit is reduced live.
    void setProxyLimit(int limit) {
        std::lock_guard lock(mutex_);
        proxyLimit_ = std::clamp(limit, 1, maximum);
        rebalance();
    }

private:
    friend class SlotClaim;
    struct Entry {
        int wanted = 0;
        int target = 0;
        int reserved = 0;
        bool proxy = false;
    };

    // Max-min fairness. Give every transfer a slot before granting a second
    // one. Small files and limited routes leave the rest for other transfers.
    void rebalance() {
        for (auto* entry : entries_) entry->target = 0;
        int normal = limit_, proxy = proxyLimit_ ? proxyLimit_ : limit_;
        int remaining = std::max(normal, proxy);
        while (remaining > 0) {
            const int before = remaining;
            for (auto* entry : entries_) {
                auto& group = entry->proxy ? proxy : normal;
                if (!group || entry->target >= entry->wanted) continue;
                --group;
                ++entry->target;
                if (!--remaining) return;
            }
            if (before == remaining) break;
        }
    }

    std::mutex mutex_;
    std::vector<Entry*> entries_;
    int limit_, proxyLimit_ = 0;
    int reserved_ = 0;
};

// One claim per active transfer. The transport serializes dispatch and calls
// update before starting new ranges, including after pauses and retries.
class SlotClaim {
public:
    explicit SlotClaim(std::shared_ptr<SlotBudget> budget, bool proxy = false) : budget_(std::move(budget)) {
        entry_.proxy = proxy;
    }
    SlotClaim(const SlotClaim&) = delete;
    SlotClaim& operator=(const SlotClaim&) = delete;
    ~SlotClaim() {
        if (!budget_) return;
        std::lock_guard lock(budget_->mutex_);
        if (!enrolled_) return;
        auto& entries = budget_->entries_;
        entries.erase(std::find(entries.begin(), entries.end(), &entry_));
        budget_->reserved_ -= entry_.reserved;
        budget_->rebalance();
    }

    // Return the new dispatch window, not the number of transfers to cancel.
    // A reduced window can be smaller than outstanding work. Reserve enough
    // for both until the old requests drain, before lending those slots out.
    [[nodiscard]] int update(int wanted, int occupied) {
        wanted = std::clamp(wanted, 0, SlotBudget::maximum);
        if (!budget_) return wanted;
        std::lock_guard lock(budget_->mutex_);
        if (!enrolled_) {
            if (!wanted && !occupied) return 0;
            budget_->entries_.push_back(&entry_);
            enrolled_ = true;
        }
        if (entry_.wanted != wanted) {
            entry_.wanted = wanted;
            budget_->rebalance();
        }
        const int others = budget_->reserved_ - entry_.reserved;
        int remaining = std::max(budget_->limit_, budget_->proxyLimit_) - others;
        if (budget_->proxyLimit_ && budget_->proxyLimit_ != budget_->limit_) {
            int group = entry_.proxy ? budget_->proxyLimit_ : budget_->limit_;
            for (const auto* sibling : budget_->entries_)
                if (sibling != &entry_ && sibling->proxy == entry_.proxy) group -= sibling->reserved;
            remaining = std::min(remaining, group);
        }
        const int window = std::clamp(remaining, 0, entry_.target);
        entry_.reserved = std::max(window, occupied);
        budget_->reserved_ = others + entry_.reserved;
        return window;
    }

private:
    std::shared_ptr<SlotBudget> budget_;
    SlotBudget::Entry entry_;
    bool enrolled_ = false;
};

} // namespace mb2::core
