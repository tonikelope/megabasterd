#pragma once

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace mb2::mega_service::linux_io {
namespace fs = std::filesystem;

inline bool syntheticPermissions(const struct statfs& volume, const fs::path& path)
{
    const auto type = static_cast<unsigned int>(volume.f_type);
    // CIFS, FAT, exFAT and NTFS can synthesize ownership and modes even
    // after mkdir(0700). Block-backed FUSE includes exfat-fuse and ntfs-3g.
    if (type == 0x65735546U) {
        struct stat info{};
        return ::stat(path.c_str(), &info) != 0 || major(info.st_dev) != 0;
    }
    return type == 0xff534d42U || type == 0xfe534d42U || type == 0x4d44U ||
           type == 0x2011bab0U || type == 0x5346544eU || type == 0x7366746eU;
}

class Destination {
public:
    explicit Destination(const fs::path& parent)
    {
        struct statfs volume{};
        if (::statfs(parent.c_str(), &volume) != 0) return;
        if (!syntheticPermissions(volume, parent)) {
            valid_ = true;
            return;
        }
        fd_ = ::open(parent.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        valid_ = fd_ >= 0 && ::fstatfs(fd_, &volume) == 0 && syntheticPermissions(volume, pinned());
    }
    Destination(const Destination&) = delete;
    Destination& operator=(const Destination&) = delete;
    ~Destination() { if (fd_ >= 0) ::close(fd_); }
    bool valid() const { return valid_; }
    bool pinnedVolume() const { return fd_ >= 0; }
    fs::path pinned() const { return fs::path("/proc/self/fd") / std::to_string(fd_); }
    bool matches(const fs::path& parent) const
    {
        std::error_code ec;
        return valid_ && pinnedVolume() && fs::equivalent(parent, pinned(), ec) && !ec;
    }

private:
    int fd_ = -1;
    bool valid_ = false;
};

} // namespace mb2::mega_service::linux_io
