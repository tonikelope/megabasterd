#include "core/output_permissions.hpp"

#include <cstdlib>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#endif

// A file/folder the SDK creates must look like any other program's, i.e. 0666 /
// 0777 with the process umask applied. The SDK does not get that for free: it
// sets umask(0) around each open()/mkdir() (src/posix/fs.cpp), so whatever mode
// it was configured with lands on disk literally - which is why
// applyOutputPermissions passes pre-masked values.
int main() {
#ifndef _WIN32
    // Independent read of the mask an early capture was supposed to see.
    const mode_t ambientMask = ::umask(0);
    ::umask(ambientMask);
    // Hard-coded contract, deliberately not derived from the constants under
    // test: a normal program produces 0777/0666 masked by the umask, plus the
    // owner bits the SDK forces on top (mMinimumDirectoryPermissions 0700,
    // mMinimumFilePermissions 0600), which only matter for exotic masks.
    const auto expectedFolder = (static_cast<mode_t>(0777) & ~ambientMask) | 0700;
    const auto expectedFile = (static_cast<mode_t>(0666) & ~ambientMask) | 0600;

    namespace fs = std::filesystem;
    auto pattern = (fs::temp_directory_path() / "mb2-output-permissions-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) return 1;
    const fs::path root(pattern);
    // mkdtemp's own 0700 is umask-masked too: a mask that clears owner-write
    // (0222, for example) would leave the fixture unusable.
    if (::chmod(root.c_str(), 0700) != 0) return 1;

    // Mimic the SDK: drop the mask, create with the configured modes, restore.
    const fs::path folder = root / "out";
    const fs::path file = root / "payload";
    const mode_t saved = ::umask(0);
    const auto folderMode =
        static_cast<mode_t>(mb2::core::folderModeFor(mb2::core::processUmask)) | 0700;
    const auto fileMode = static_cast<mode_t>(mb2::core::fileModeFor(mb2::core::processUmask)) | 0600;
    const int dirResult = ::mkdir(folder.c_str(), folderMode);
    const int fd = dirResult == 0
                       ? ::open(file.c_str(), O_RDONLY | O_CREAT | O_EXCL, fileMode)
                       : -1;
    ::umask(saved);
    if (dirResult != 0) return 2;
    if (fd < 0) return 3;
    ::close(fd);

    struct stat info {};
    if (::stat(folder.c_str(), &info) != 0 || (info.st_mode & 0777) != expectedFolder) return 4;
    if (::stat(file.c_str(), &info) != 0 || (info.st_mode & 0777) != expectedFile) return 5;

    // Restore owner access before cleanup: a strict mask can leave the fixture
    // unreadable to us.
    (void)::chmod(folder.c_str(), 0700);
    std::error_code cleanup;
    fs::remove_all(root, cleanup);
#endif

    return 0;
}
