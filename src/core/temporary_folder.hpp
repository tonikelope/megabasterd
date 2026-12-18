#pragma once

#include <filesystem>

namespace mb2::core {

// Purely lexical so an imported profile or a persisted job cannot cause a UNC
// lookup. Resolve an existing, writable directory separately when selecting it.
inline bool validTemporaryFolder(const std::filesystem::path& path)
{
    const auto& text = path.native();
    if (!path.is_absolute() || text.size() > 32767 ||
        text.find(std::filesystem::path::value_type{}) != text.npos || path.lexically_normal() != path) return false;
#ifdef _WIN32
    if (path.root_name().native().size() != 2 || text[1] != L':' || text.find(L':', 2) != text.npos) return false;
#else
    if (text.starts_with("//")) return false;
#endif
    return true;
}
} // namespace mb2::core
