#pragma once

#include <atomic>
#ifndef _WIN32
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mb2::core {
// Desktop preferences are loaded before recovery and can change while workers run.
inline std::atomic_bool trustRecoveryGroup{false};

constexpr bool recoveryModeAllowed(unsigned mode, bool trustGroup) noexcept {
    return (mode & (trustGroup ? 0007u : 0077u)) == 0;
}

#ifndef _WIN32
inline bool recoveryEntryAllowed(const std::filesystem::path& path, bool directory) {
    struct stat status{};
    if (::lstat(path.c_str(), &status) || status.st_uid != ::geteuid()) return false;
    if (!directory) return S_ISREG(status.st_mode) && status.st_nlink == 1;
    return S_ISDIR(status.st_mode) && recoveryModeAllowed(status.st_mode, trustRecoveryGroup.load());
}
#endif
} // namespace mb2::core
