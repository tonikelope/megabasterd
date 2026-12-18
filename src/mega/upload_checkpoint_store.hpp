#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace mb2::mega_service {
using UploadDigest = std::array<unsigned char, 32>;

struct UploadCheckpointKey {
    std::size_t ordinal{};
    std::uint64_t parent{};
    std::int64_t size{};
    UploadDigest digest{};
    bool nativeVersion = false;
};

// Only the account worker calls these. No SDK objects or callback-owned buffers
// cross the storage boundary.
struct UploadCheckpoints {
    std::function<std::string(const UploadCheckpointKey&)> load{};
    std::function<void(const UploadCheckpointKey&, std::string_view)> save{};
    std::function<bool()> hasContentDigest{};
};
} // namespace mb2::mega_service
