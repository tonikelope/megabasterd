#pragma once

#include "core/recovery_permissions.hpp"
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

// Read only for importing existing pre-fix recovery data. Never create it.
inline fs::path legacyCachePath()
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

#ifndef _WIN32
inline bool syntheticPermissions(const fs::path& path)
{
#if defined(__APPLE__)
    struct statfs volume{};
    if (::statfs(path.c_str(), &volume)) return false;
    const std::string_view type(volume.f_fstypename);
    return type == "msdos" || type == "exfat" || type == "ntfs" || type == "smbfs" ||
           (volume.f_flags & MNT_IGNORE_OWNERSHIP);
#elif defined(__linux__)
    struct statfs volume{};
    return ::statfs(path.c_str(), &volume) == 0 && linux_io::syntheticPermissions(volume, path);
#else
    (void)path;
    return false;
#endif
}

// A mount-wide mask is not a per-file permission. Still require real
// directories, regular single-link files and the mount's mapped owner.
inline bool recoveryEntry(const fs::path& path, bool directory)
{
    if (core::recoveryEntryAllowed(path, directory)) return true;
    struct stat entry{}, parent{};
    if (::lstat(path.c_str(), &entry) ||
        (directory ? !S_ISDIR(entry.st_mode) : !S_ISREG(entry.st_mode) || entry.st_nlink != 1))
        return false;
    return syntheticPermissions(path) && !::stat(path.parent_path().c_str(), &parent) &&
           entry.st_dev == parent.st_dev && entry.st_uid == parent.st_uid;
}
#endif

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
