#include "mega/download_transport.hpp"
#include <mega.h>
#include "mega/linux_staging.hpp"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <thread>

namespace fs = std::filesystem;
using namespace mb2::mega_service;

static std::atomic_uint changes{};
// Catch even a short-lived umask(0) window in the statically linked SDK.
extern "C" mode_t __real_umask(mode_t);
extern "C" mode_t __wrap_umask(mode_t mask) {
    ++changes;
    return __real_umask(mask);
}

static mode_t mode(const fs::path& path) {
    struct stat s{};
    return ::stat(path.c_str(), &s) ? 07777 : s.st_mode & 0777;
}

static bool exercise(const fs::path& parent, mode_t expected) {
    mega::LinuxFileSystemAccess sdk;
    const auto local = [](const fs::path& p) { return mega::LocalPath::fromAbsolutePath(p.string()); };
    if (!sdk.mkdirlocal(local(parent), false, false) || mode(parent) != 0700) return false;
    const auto out = parent / "final";
    const auto write = [&](const fs::path& stage) {
        const auto path = stage / "download";
        auto file = sdk.newfileaccess();
        if (mode(stage) != 0700 ||
            !file->fopen(local(path), mega::OPEN_WRONLY, mega::FSLogging::noLogging) ||
            mode(path) != 0600) return FileResult{Status::sdkError};
        return FileResult{Status::success};
    };
    if (mb2::mega_service::detail::publishVerified(out, {}, write).status != Status::success || mode(out) != expected)
        return false;
    const auto stage = parent / "resume";
    const auto part = stage / "download";
    if (!mb2::mega_service::detail::createPrivateDirectory(stage) || !sdk.copylocal(local(out), local(part), 1) ||
        mode(part) != 0600) return false;
    const auto resume = [&](const fs::path&) { return stage; };
    const auto collision = parent / "collision";
    auto clash = mb2::mega_service::detail::publishVerified(collision, {}, [&](const fs::path&) {
        std::ofstream(collision) << "keep";
        return FileResult{Status::success};
    }, resume);
    if (clash.status != Status::unsafeDestination || fs::file_size(collision) != 4 ||
        mode(part) != 0600) return false;
    const auto done = [](const fs::path&) { return FileResult{Status::success}; };
    const auto resumed = parent / "resumed";
    if (mb2::mega_service::detail::publishVerified(resumed, {}, done, resume).status != Status::success ||
        mode(resumed) != expected) return false;
    fs::create_hard_link(resumed, part);
    if (mb2::mega_service::detail::publishVerified(parent / "alias", {}, done, resume).status == Status::success ||
        mode(resumed) != expected) return false;
    return true;
}

int main() {
    // FAT, exFAT, NTFS, NTFS3 and both network filesystem identifiers.
    struct statfs volume{};
    for (const auto type : {0x4d44U, 0x2011bab0U, 0x5346544eU, 0x7366746eU, 0xff534d42U, 0xfe534d42U}) {
        volume.f_type = type;
        if (!linux_io::syntheticPermissions(volume, {})) return 3;
    }
    volume.f_type = 0xef53; // ext4
    if (linux_io::syntheticPermissions(volume, {})) return 4;
    auto pattern = (fs::temp_directory_path() / "mb2-publish-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) return 1;
    const fs::path root(pattern);
    const auto saved = __real_umask(0022);
    bool ok = true;
    for (mode_t mask : {0000, 0002, 0007, 0022, 0027, 0077}) {
        __real_umask(mask);
        const auto dir = root / std::to_string(mask);
        fs::create_directory(dir);
        std::ofstream(dir / "reference").close();
        const auto expected = mode(dir / "reference");
        bool other = false;
        std::thread worker([&] { other = exercise(dir / "b", expected); });
        const bool first = exercise(dir / "a", expected);
        worker.join();
        if (!first || !other || changes || __real_umask(mask) != mask) {
            std::cerr << "Publication failed for umask " << std::oct << mask
                      << ", process mask changes " << changes << '\n';
            ok = false;
        }
    }
    __real_umask(saved);
    fs::remove_all(root);
    return ok ? 0 : 2;
}
