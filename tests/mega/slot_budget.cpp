#include "core/slot_budget.hpp"
#include "core/slot_ramp.hpp"

#include <atomic>
#include <iostream>
#include <thread>
#include <random>
#include <array>
#include <vector>

using mb2::core::SlotBudget;
using mb2::core::SlotClaim;

static bool exerciseRamp() {
    using namespace std::chrono_literals;
    using mb2::core::SlotRamp;
    const auto t = SlotRamp::Clock::time_point{};
    mb2::core::SlotRecovery retry(2);
    if (retry.apply(6, t, 500, -1) != 2 || retry.apply(6, t + 5s, 500, 2) != 2 ||
        retry.apply(6, t + 6s, 600, 2) != 3 || retry.apply(6, t + 7s, 700, 3) != 3 ||
        retry.apply(6, t + 12s, 900, 2) != 3) return false;
    retry.suspend();
    if (retry.apply(6, t + 100s, 1100, 3) != 3 || retry.apply(6, t + 105s, 1200, 3) != 4 ||
        retry.apply(6, t + 110s, 1300, 4) != 5 || retry.apply(6, t + 115s, 1400, 5) != 6 ||
        retry.apply(6, t + 120s, 1500, 6) != 6 || retry.apply(1, t + 125s, 1600, 6) != 1) return false;
    SlotRamp ramp(6);
    ramp.sample(t, 0, 0, 40, 0, 64);
    ramp.sample(t + 1s, 1000, 6, 40, 0, 64);
    if (ramp.wanted() != 9) return false;
    ramp.sample(t + 2s, 2100, 9, 40, 0, 64);
    if (ramp.wanted() != 9) return false; // wait for a full measurement window
    ramp.sample(t + 3s, 3400, 9, 40, 0, 64);
    if (ramp.wanted() != 13) return false;
    ramp.sample(t + 5s, 4800, 13, 40, 0, 64);
    if (ramp.wanted() != 9) return false; // roll back after a slowdown
    ramp.sample(t + 7s, 7000, 9, 40, 0, 64);
    if (ramp.wanted() != 9) return false;
    ramp.sample(t + 18s, 14000, 9, 40, 0, 64);
    ramp.sample(t + 19s, 15000, 9, 40, 1050, 64);
    if (ramp.wanted() != 9) return false; // already near the speed limit
    ramp.sample(t + 32s, 22000, 4, 40, 0, 64);
    ramp.sample(t + 33s, 23000, 4, 40, 0, 64);
    if (ramp.wanted() != 9) return false; // another file holds the rest
    ramp.sample(t + 34s, 24000, 9, 2, 0, 64);
    if (ramp.wanted() != 11) return false; // only two more ranges left
    SlotRamp fast(48);
    fast.sample(t, 0, 0, 40, 0, 64);
    fast.sample(t + 1s, 1000, 48, 40, 0, 64);
    fast.sample(t + 3s, 5000, 64, 40, 0, 64);
    return fast.wanted() == 64;
}

int main() {
    if (!exerciseRamp()) return 9;
    for (unsigned seed = 1; seed <= 32; ++seed) {
        std::mt19937 rng(seed);
        const int cap = 1 + int(rng() % 64);
        auto pool = std::make_shared<SlotBudget>(cap);
        std::array<std::unique_ptr<SlotClaim>, 16> claims;
        std::array<int, 16> active{};
        for (int step = 0; step < 1000; ++step) {
            const auto i = rng() % claims.size();
            if (!claims[i]) claims[i] = std::make_unique<SlotClaim>(pool);
            if (rng() % 5 == 0) {
                claims[i].reset();
                active[i] = 0;
            } else {
                const int wanted = int(rng() % 65);
                const int grant = claims[i]->update(wanted, active[i]);
                if (grant < 0 || grant > wanted) return 13;
                active[i] = grant;
            }
            int sum = 0;
            for (int value : active) sum += value;
            if (sum > cap) return 14;
        }
        for (auto& claim : claims) claim.reset();
        if (SlotClaim(pool).update(cap, 0) != cap) return 15;
    }
    {
        auto mixed = std::make_shared<SlotBudget>();
        mixed->setProxyLimit(SlotBudget::proxyInitial);
        SlotClaim direct(mixed), relay(mixed, true), other(mixed, true);
        if (direct.update(100, 0) != 32 || relay.update(100, 0) != 32 ||
            direct.update(0, 0) || relay.update(100, 0) != 64) return 10;
        mixed->setProxyLimit(100);
        if (relay.update(100, 0) != 100 || other.update(100, 0) != 0 ||
            relay.update(100, 72) != 50 || other.update(100, 0) != 28) return 11;
        mixed->setProxyLimit(4);
        if (relay.update(0, 0) || other.update(100, 0) != 4 ||
            direct.update(100, 0) != 28 || other.update(0, 0) || direct.update(100, 0) != 32) return 12;
    }
    auto down = std::make_shared<SlotBudget>(40);
    auto up = std::make_shared<SlotBudget>(6);
    SlotClaim upload(up), first(down);
    if (upload.update(20, 0) != 6 || first.update(64, 0) != 40) return 1;
    {
        SlotClaim second(down);
        if (second.update(64, 0) != 0 || first.update(64, 40) != 20 ||
            second.update(64, 0) != 0 || first.update(64, 37) != 20 ||
            second.update(64, 0) != 3 || first.update(64, 20) != 20 ||
            second.update(64, 3) != 20) return 2;
        SlotClaim tiny(down);
        if (tiny.update(2, 0) || first.update(64, 19) != 19 || tiny.update(2, 0) != 1 ||
            second.update(64, 19) != 19 || tiny.update(2, 1) != 2) return 3;
        down->setLimit(5);
        if (first.update(64, 19) || second.update(64, 19) || tiny.update(2, 2)) return 4;
        if (first.update(64, 0) || second.update(64, 0) != 2 || tiny.update(2, 1) != 1 ||
            first.update(64, 0) != 2 || upload.update(6, 6) != 6) return 5;
        if (first.update(0, 0) != 0 || second.update(64, 2) != 3 || tiny.update(2, 1) != 2) return 6;
    }
    if (first.update(60, 0) != 5 || first.update(0, 0)) return 7;
    std::atomic_int inFlight = 0;
    std::atomic_bool violation = false;
    std::vector<std::thread> tasks;
    for (int i = 0; i < 10; ++i) {
        tasks.emplace_back([&, i] {
            for (int j = 0; j < 200; ++j) {
                SlotClaim job(down);
                int active = 0;
                for (int round = 0; round < 12; ++round) {
                    const int grant = job.update((i + round) % 7 + 1, active);
                    if (grant > active) {
                        if (++inFlight > 5) violation = true;
                        ++active;
                    } else if (active) {
                        --inFlight;
                        --active;
                    }
                    std::this_thread::yield();
                }
                inFlight -= active;
            }
        });
    }
    for (auto& task : tasks) task.join();
    if (violation || inFlight || first.update(64, 0) != 5) return 8;
    std::cout << "Slot budget: 40 -> 20/20 -> 19/19/2, isolated uploads, draining and contention passed\n";
}
