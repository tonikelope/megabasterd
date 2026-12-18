// Offline microbenchmark. Build with the application's optimization settings.
// Measures bookkeeping only. Does not benchmark the network, disk or SDK speed.
#include "ui/transfer_meter.hpp"
#include <iostream>
#include <random>
#include <vector>

using namespace std::chrono;
using mb2::desktop::TransferMeter;

int main() {
    using namespace mb2::core;
    constexpr int files = 10;
    auto pool = std::make_shared<SlotBudget>(32);
    std::array<TransferMeter, files> meters;
    std::vector<std::unique_ptr<SlotClaim>> claims;
    std::array<int, files> busy{};
    std::array<std::int64_t, files> done{};
    std::mt19937 rng{20261216};
    for (int i = 0; i < files; ++i) claims.emplace_back(std::make_unique<SlotClaim>(pool));
    const auto start = steady_clock::now();
    int cap = 32, occupied = 0, peak = 0;
    for (int n = 0; n < 1000000; ++n) {
        if (n % 100 == 0) {
            cap = 1 + rng() % SlotBudget::maximum;
            pool->setLimit(cap);
        }
        const unsigned f = rng() % files;
        const int before = occupied;
        const int grant = claims[f]->update(rng() % 65, busy[f]);
        if (busy[f] < grant) { ++busy[f]; ++occupied; }
        else if (busy[f]) { --busy[f]; --occupied; }
        // Lowering a cap allows outstanding ranges to drain but not to grow.
        if (occupied > std::max(cap, before) || occupied < 0 || grant < 0 || grant > cap) return 1;
        peak = std::max(peak, occupied);
    }
    const auto end = steady_clock::now();
    claims.clear();
    if (SlotClaim(pool).update(64, 0) != cap) return 2;
    constexpr int ticks = 100000;
    const auto sampling = steady_clock::now();
    std::int64_t sum = 0;
    for (int tick = 0; tick < ticks; ++tick) {
        const auto now = start + milliseconds(250LL * tick);
        for (int i = 0; i < files; ++i) {
            const auto delta = 16384 * (i + 1);
            done[i] += delta;
            meters[i].update({done[i], 1LL << 40, delta * 4});
            const auto value = meters[i].display(now, meters[i].sample(), false);
            if (value != delta * 4) return 3;
            sum += value;
        }
    }
    const auto sampled = steady_clock::now();
    std::cout << "claims=1000000 cap_changes=10000 peak=" << peak
              << " elapsed_ms=" << duration<double, std::milli>(end - start).count()
              << " samples=" << ticks * files << " meters_ms=" << duration<double, std::milli>(sampled - sampling).count()
              << " checksum=" << sum << '\n';
}
