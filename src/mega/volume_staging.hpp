#pragma once

#include <filesystem>
#include <cstdlib>
#include <string_view>
#ifdef _WIN32
#include "mega/sdk_path.hpp"
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include "mega/linux_staging.hpp"
#elif defined(__APPLE__)
#include <sys/mount.h>
#endif
#endif

namespace mb2::mega_service::staging {
namespace fs = std::filesystem;

// Drive letters and mount points can change while the transfer is running.
class DirectoryIdentity {
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION info_{};
    bool read(const fs::path& path)
    {
        const auto dir = CreateFileW(windowsPath(path).c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (dir == INVALID_HANDLE_VALUE) return false;
        const auto ok = GetFileInformationByHandle(dir, &info_);
        CloseHandle(dir);
        return ok && (info_.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    }
#else
    struct stat info_{};
    bool read(const fs::path& path)
    {
        return !::stat(path.c_str(), &info_) && S_ISDIR(info_.st_mode);
    }
#endif
    bool valid_;
public:
    explicit DirectoryIdentity(const fs::path& path) : valid_(read(path)) {}
    bool valid() const { return valid_; }
    bool matches(const fs::path& path) const
    {
        const DirectoryIdentity current(path);
        if (!valid_ || !current.valid_) return false;
#ifdef _WIN32
        return info_.dwVolumeSerialNumber == current.info_.dwVolumeSerialNumber &&
               info_.nFileIndexHigh == current.info_.nFileIndexHigh &&
               info_.nFileIndexLow == current.info_.nFileIndexLow;
#else
        return info_.st_dev == current.info_.st_dev && info_.st_ino == current.info_.st_ino;
#endif
    }
};

inline fs::path cachePath()
{
#ifdef _WIN32
    std::wstring base(32768, L'\0');
    const auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), static_cast<DWORD>(base.size()));
    if (!n || n >= base.size()) return {};
    base.resize(n);
    if (fs::path(base).is_absolute()) return fs::path(base) / L"MegaBasterd2" / L"Checkpoints";
#elif defined(__APPLE__)
    const auto* home = std::getenv("HOME");
    if (home && *home == '/') return fs::path(home) / "Library/Caches/megabasterd2";
#elif defined(__linux__)
    const auto* xdg = std::getenv("XDG_CACHE_HOME");
    const auto* home = std::getenv("HOME");
    if (xdg && *xdg == '/') return fs::path(xdg) / "megabasterd2";
    if (home && *home == '/') return fs::path(home) / ".cache" / "megabasterd2";
#endif
    return {};
}

inline bool supportsPrivateFiles(const fs::path& path)
{
#ifdef _WIN32
    const auto dir = CreateFileW(windowsPath(path).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return false;
    DWORD flags = 0;
    const auto ok = GetVolumeInformationByHandleW(dir, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0);
    CloseHandle(dir);
    return ok && (flags & FILE_PERSISTENT_ACLS);
#elif defined(__APPLE__)
    struct statfs volume{};
    if (::statfs(path.c_str(), &volume)) return false;
    const std::string_view type(volume.f_fstypename);
    return type != "msdos" && type != "exfat" && type != "ntfs" && type != "smbfs" &&
           !(volume.f_flags & MNT_IGNORE_OWNERSHIP);
#elif defined(__linux__)
    struct statfs volume{};
    return ::statfs(path.c_str(), &volume) == 0 && !linux_io::needsLocalStage(volume, path);
#else
    (void)path;
    return true;
#endif
}

inline fs::path workspace(const fs::path& parent)
{
    std::error_code ec;
    if (!fs::is_directory(parent, ec)) return {};
    if (supportsPrivateFiles(parent)) return parent;
    const auto cache = cachePath();
    if (cache.empty()) return {};
    fs::create_directories(cache, ec);
    if (ec) return {};
    const auto local = fs::canonical(cache, ec);
    if (ec || !supportsPrivateFiles(local)) return {};
#ifndef _WIN32
    struct stat info{};
    if (::stat(local.c_str(), &info) || info.st_uid != ::geteuid() || (info.st_mode & 0022)) return {};
#else
    const auto attrs = GetFileAttributesW(windowsPath(cache).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
#endif
    return local;
}

#ifdef _WIN32
class Output {
public:
    explicit Output(const fs::path& path)
        : file_(CreateFileW(windowsPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr)), ok_(file_ != INVALID_HANDLE_VALUE) {}
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    ~Output() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
    explicit operator bool() const { return ok_; }
    bool write(const char* bytes, std::size_t count)
    {
        DWORD written = 0;
        return count <= MAXDWORD && WriteFile(file_, bytes, static_cast<DWORD>(count), &written, nullptr)
            && written == count;
    }
    void close()
    {
        ok_ = FlushFileBuffers(file_) != FALSE;
        if (!CloseHandle(file_)) ok_ = false;
        file_ = INVALID_HANDLE_VALUE;
    }
private:
    HANDLE file_;
    bool ok_;
};
#else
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
#endif
} // namespace mb2::mega_service::staging
