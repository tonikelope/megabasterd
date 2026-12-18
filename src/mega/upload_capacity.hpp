#pragma once
#include <algorithm>
#include <atomic>

namespace mb2::mega_service {

// File preparation is separate from row admission. Share this upper bound
// across active rows so a big tree cannot start dozens of unnecessary readers.
// WsUploadWindow controls actual network grants, including live reductions.
class UploadCapacity {
    std::atomic<int> perRow_;
public:
    explicit UploadCapacity(int total) : perRow_(total) {}
    void distribute(int total, int rows) { perRow_.store(std::max(1, total / std::max(1, rows))); }
    int members(int perFile) const { return std::clamp(perFile, 1, std::min(20, perRow_.load())); }
};

} // namespace mb2::mega_service
