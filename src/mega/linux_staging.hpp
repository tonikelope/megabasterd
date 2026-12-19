#pragma once

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace mb2::mega_service::linux_io {
namespace fs = std::filesystem;

inline bool smb(const struct statfs& volume)
{
    const auto type = static_cast<unsigned int>(volume.f_type);
    return type == 0xff534d42U || type == 0xfe534d42U;
}

inline fs::path cachePath()
{
    const auto* xdg = std::getenv("XDG_CACHE_HOME");
    const auto* home = std::getenv("HOME");
    if (xdg && *xdg == '/') return fs::path(xdg) / "megabasterd2";
    if (home && *home == '/') return fs::path(home) / ".cache" / "megabasterd2";
    return {};
}

// CIFS can synthesize ownership and modes even after mkdir(0700).
inline fs::path workspace(const fs::path& parent)
{
    struct statfs volume{};
    if (::statfs(parent.c_str(), &volume) != 0) return {};
    if (!smb(volume)) return parent;
    const auto cache = cachePath();
    if (cache.empty()) return {};
    std::error_code ec;
    fs::create_directories(cache, ec);
    if (ec) return {};
    const auto local = fs::canonical(cache, ec);
    struct stat info{};
    if (ec || ::statfs(local.c_str(), &volume) != 0 || smb(volume) ||
        ::stat(local.c_str(), &info) != 0 || info.st_uid != ::geteuid() || (info.st_mode & 0022)) return {};
    return local;
}

class Destination {
public:
    explicit Destination(const fs::path& parent)
    {
        struct statfs volume{};
        if (::statfs(parent.c_str(), &volume) != 0) return;
        if (!smb(volume)) {
            valid_ = true;
            return;
        }
        fd_ = ::open(parent.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        valid_ = fd_ >= 0 && ::fstatfs(fd_, &volume) == 0 && smb(volume);
    }
    Destination(const Destination&) = delete;
    Destination& operator=(const Destination&) = delete;
    ~Destination() { if (fd_ >= 0) ::close(fd_); }
    bool valid() const { return valid_; }
    bool network() const { return fd_ >= 0; }
    fs::path pinned() const { return fs::path("/proc/self/fd") / std::to_string(fd_); }
    bool matches(const fs::path& parent) const
    {
        std::error_code ec;
        return valid_ && network() && fs::equivalent(parent, pinned(), ec) && !ec;
    }

private:
    int fd_ = -1;
    bool valid_ = false;
};

// SMB can report delayed server or quota errors only at flush or close.
class Output {
public:
    explicit Output(const fs::path& path)
        : fd_(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666)), ok_(fd_ >= 0) {}
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    ~Output() { if (fd_ >= 0) ::close(fd_); }
    explicit operator bool() const { return ok_; }
    bool write(const char* bytes, std::size_t count)
    {
        while (count) {
            const auto sent = ::write(fd_, bytes, count);
            if (sent < 0 && errno == EINTR) continue;
            if (sent <= 0) return false;
            bytes += sent;
            count -= static_cast<std::size_t>(sent);
        }
        return true;
    }
    void close()
    {
        ok_ = ::fsync(fd_) == 0;
        if (::close(fd_) != 0) ok_ = false;
        fd_ = -1;
    }

private:
    int fd_;
    bool ok_;
};
} // namespace mb2::mega_service::linux_io
