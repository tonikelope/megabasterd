#include "file_revision.hpp"
#include "mega/sdk_path.hpp"
#include <QCryptographicHash>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mb2::desktop::detail {
namespace fs = std::filesystem;
namespace {
template<std::size_t N>
std::string digest(const quint64 (&fields)[N]) {
    return QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char*>(fields), sizeof(fields)),
                                    QCryptographicHash::Sha256).toStdString();
}

std::string version(const fs::path& path, const std::string* remove, std::string* identity = nullptr) {
    const bool directory = identity != nullptr;
#ifdef Q_OS_WIN
    const auto h = CreateFileW(mega_service::windowsPath(path).c_str(), GENERIC_READ | (remove ? DELETE : 0),
        FILE_SHARE_READ | (directory ? FILE_SHARE_WRITE : 0), nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    struct Guard { HANDLE h; ~Guard() { CloseHandle(h); } } guard{h};
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
        (!info.nFileIndexLow && !info.nFileIndexHigh) ||
        !GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic))) return {};
    const quint64 fields[] = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
        info.nFileSizeHigh, info.nFileSizeLow, quint64(basic.CreationTime.QuadPart),
        quint64(basic.LastWriteTime.QuadPart), quint64(basic.ChangeTime.QuadPart)};
    const quint64 stable[] = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                              quint64(basic.CreationTime.QuadPart)};
#else
    struct stat s{};
    if (lstat(path.c_str(), &s) || (directory ? !S_ISDIR(s.st_mode) : !S_ISREG(s.st_mode))) return {};
#ifdef __APPLE__
    const auto modified = s.st_mtimespec, changed = s.st_ctimespec;
#else
    const auto modified = s.st_mtim, changed = s.st_ctim;
#endif
    if (directory && !s.st_ino) return {};
    const quint64 fields[] = {quint64(s.st_dev), quint64(s.st_ino), quint64(s.st_size),
        quint64(modified.tv_sec), quint64(modified.tv_nsec), quint64(changed.tv_sec), quint64(changed.tv_nsec)};
    const quint64 stable[] = {quint64(s.st_dev), quint64(s.st_ino)};
#endif
    if (identity) *identity = digest(stable);
    const auto key = directory && remove ? *identity : digest(fields);
    if (remove) {
        if (*remove != key) return {};
#ifdef Q_OS_WIN
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof(disposition))) return {};
#else
        if (directory ? rmdir(path.c_str()) : unlink(path.c_str())) return {};
#endif
    }
    return key;
}

} // namespace

std::string fileVersion(const fs::path& path) {
    return version(path, nullptr);
}

std::string fileIdentity(QFile& file, [[maybe_unused]] IdentityUse use) {
    const auto fd = file.handle();
    if (fd < 0) return {};
#ifdef Q_OS_WIN
    const auto h = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        info.nNumberOfLinks != 1 || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (!info.nFileIndexLow && !info.nFileIndexHigh)) return {};
    // NTFS can inherit a recently deleted destination's creation timestamp
    // during rename. Volume and file index stay with the open file.
    if (use == IdentityUse::rename) {
        const quint64 key[] = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
        return digest(key);
    }
    const quint64 stable[] = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
        info.ftCreationTime.dwLowDateTime, info.ftCreationTime.dwHighDateTime};
#else
    struct stat s{};
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_nlink != 1 || !s.st_ino) return {};
    const quint64 stable[] = {quint64(s.st_dev), quint64(s.st_ino)};
#endif
    return digest(stable);
}

bool removeVersion(const fs::path& path, const std::string& expected) {
    return !expected.empty() && !version(path, &expected).empty();
}

std::string directoryVersion(const fs::path& path, std::string& identity) {
    return version(path, nullptr, &identity);
}

bool removeEmptyDirectory(const fs::path& path, const std::string& expected) {
    std::string identity;
    return !expected.empty() && path.has_filename() && path != path.root_path() &&
           !version(path, &expected, &identity).empty();
}

bool syncParent(const fs::path& path) {
#ifdef Q_OS_WIN
    // publishWithoutReplacement uses MoveFileExW with MOVEFILE_WRITE_THROUGH.
    (void)path;
    return true;
#else
    const auto fd = open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool saved = fsync(fd) == 0;
    return close(fd) == 0 && saved;
#endif
}
} // namespace mb2::desktop::detail
