#pragma once

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace mb2::core {
// The MEGA SDK creates every new file with 0600 and every new folder with 0700
// (PosixFileSystemAccess::defaultfilepermissions/defaultfolderpermissions) and
// drops the process umask to 0 around each open()/mkdir() (src/posix/fs.cpp), so
// those bits reach the kernel literally and the umask never applies. A shared
// destination (NAS export, group-writable tree) therefore receives owner-only
// entries, while the 8.x client wrote them with the umask applied.
//
// Hand the SDK the modes a normal program would get instead. The SDK ORs its own
// minimums in on top (FileSystemAccess::mMinimumFilePermissions 0600,
// mMinimumDirectoryPermissions 0700), so the owner never loses access: umask 077
// still produces 0600/0700.
constexpr unsigned fileModeFor(unsigned umask) noexcept { return 0666u & ~umask; }
constexpr unsigned folderModeFor(unsigned umask) noexcept { return 0777u & ~umask; }

#ifndef _WIN32
inline unsigned readProcessUmask() noexcept {
    // umask() is the only portable way to read it and the pair is not atomic:
    // the mask is briefly 0, so this must not run concurrently with transfers.
    const mode_t current = ::umask(0);
    ::umask(current);
    return static_cast<unsigned>(current);
}

// Captured during static initialisation, while the process is single-threaded
// and no transfer can be running. Reading it later would be unreliable: the SDK
// sets umask(0) around every open()/mkdir() it performs.
inline const unsigned processUmask = readProcessUmask();
#else
// The SDK permission setters are documented no-ops on Windows.
inline constexpr unsigned processUmask = 0;
#endif
} // namespace mb2::core
