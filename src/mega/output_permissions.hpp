#pragma once

#ifndef _WIN32
#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <array>
#include <sys/xattr.h>
#endif

namespace mb2::mega_service::detail {
enum class Publication { rename, copy, error };

// Keep the SDK and recovery data private. Only a verified, single-link file
// may acquire its final permissions, just before the exclusive rename.
class OutputPermissions {
    int file_ = -1;
    mode_t original_{};
    bool changed_ = false;

#ifdef __linux__
    static bool sameAcl(int file, int sample) {
        // A mode alone cannot describe named users/groups. On unusual or
        // oversized ACLs let a fresh destination file inherit the full policy.
        std::array<char, 4096> a{}, b{};
        const auto read = [](int fd, auto& data) {
            const auto n = ::fgetxattr(fd, "system.posix_acl_access", data.data(), data.size());
            return n < 0 && (errno == ENODATA || errno == ENOTSUP) ? ssize_t{0} : n;
        };
        const auto n = read(file, a);
        return n >= 0 && n == read(sample, b) && a == b;
    }
#endif

public:
    OutputPermissions() = default;
    OutputPermissions(const OutputPermissions&) = delete;
    OutputPermissions& operator=(const OutputPermissions&) = delete;
    ~OutputPermissions() {
        if (changed_) (void)::fchmod(file_, original_);
        if (file_ >= 0) ::close(file_);
    }

    void committed() { changed_ = false; }

    Publication prepare(const std::filesystem::path& staged, int sample) {
        file_ = ::open(staged.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        struct stat source{}, target{};
        if (file_ < 0 || ::fstat(file_, &source) || !S_ISREG(source.st_mode) ||
            source.st_uid != ::geteuid() || source.st_nlink != 1 || ::fstat(sample, &target))
            return Publication::error;
        if (source.st_dev != target.st_dev || source.st_gid != target.st_gid)
            return Publication::copy;
        original_ = source.st_mode & 0777;
        const auto mode = target.st_mode & 0666;
        if ((source.st_mode & 07777) != mode) {
            if (::fchmod(file_, mode)) return Publication::error;
            changed_ = true;
        }
#ifdef __linux__
        if (!sameAcl(file_, sample)) {
            if (changed_ && ::fchmod(file_, original_)) return Publication::error;
            changed_ = false;
            return Publication::copy;
        }
#endif
        return Publication::rename;
    }
};
} // namespace mb2::mega_service::detail
#endif
