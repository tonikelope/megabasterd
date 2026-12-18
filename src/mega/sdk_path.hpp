#pragma once

#include <filesystem>
#include <string>

namespace mb2::mega_service {
// Qt may supply C:/... on Windows. SDK paths can gain an extended-length
// prefix, after which Windows stops accepting forward slashes.
#ifdef _WIN32
inline std::wstring windowsPath(std::filesystem::path path) {
    const auto& encoded = path.make_preferred().native();
    if (encoded.starts_with(LR"(\\?\)")) {
        return encoded;
    }
    if (encoded.starts_with(LR"(\\)")) {
        return LR"(\\?\UNC\)" + encoded.substr(2);
    }
    return LR"(\\?\)" + encoded;
}
#endif

inline std::string sdkPath(const std::filesystem::path& path) {
#ifdef _WIN32
    const auto encoded = std::filesystem::path(path).make_preferred().u8string();
#else
    const auto encoded = path.u8string();
#endif
    return {reinterpret_cast<const char*>(encoded.data()), encoded.size()};
}
} // namespace mb2::mega_service
