#pragma once
#include <filesystem>
#include <QFile>
#include <string>

namespace mb2::desktop::detail {
// Opaque identity and change stamp. Empty means the file cannot be verified.
[[nodiscard]] std::string fileVersion(const std::filesystem::path& path);
// Stable across writes. Always verify recovered bytes before reuse.
enum class IdentityUse { checkpoint, rename };
[[nodiscard]] std::string fileIdentity(QFile& file, IdentityUse use = IdentityUse::checkpoint);
// Reject final symlinks, replacements and in-place changes. On Windows the
// checked handle is also the one marked for deletion.
[[nodiscard]] bool removeVersion(const std::filesystem::path& path, const std::string& expected);
// Removing a child changes directory timestamps. Use the directory's stable
// identity, and only the operating system's empty-directory removal primitive.
[[nodiscard]] std::string directoryVersion(const std::filesystem::path& path, std::string& identity);
[[nodiscard]] bool removeEmptyDirectory(const std::filesystem::path& path, const std::string& expected);
[[nodiscard]] bool syncParent(const std::filesystem::path& path);
} // namespace mb2::desktop::detail
