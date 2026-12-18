#pragma once

#include "core/cancellation.hpp"
#include <filesystem>
#include <string_view>

namespace mb2::desktop {

// Decode only the immutable snapshot. Both output paths belong to its temporary directory.
bool writeUploadPreviews(const std::filesystem::path& snapshot, std::string_view displayName,
                         const std::filesystem::path& thumbnail, const std::filesystem::path& preview,
                         core::StopToken stop);

} // namespace mb2::desktop
