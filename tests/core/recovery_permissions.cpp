#include "core/recovery_permissions.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace mb2::core;

int main() {
    if (trustRecoveryGroup.load()) return 1;
    for (unsigned mode = 0; mode <= 0777; ++mode) {
        if (recoveryModeAllowed(mode, false) != (mode % 64 == 0) ||
            recoveryModeAllowed(mode, true) != (mode % 8 == 0)) return 2;
    }
#ifndef _WIN32
    namespace fs = std::filesystem;
    auto pattern = (fs::temp_directory_path() / "mb2-permissions-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) return 3;
    const fs::path root(pattern);
    const auto folder = root / "resume";
    const auto file = folder / "chunks";
    fs::create_directory(folder);
    std::ofstream(file) << "fixture";
    fs::create_directory_symlink(folder, root / "alias");
    fs::create_symlink(file, root / "link");
    const auto check = [&] {
        if (::chmod(folder.c_str(), 0700) || !recoveryEntryAllowed(folder, true)) return 4;
        if (::chmod(folder.c_str(), 0770) || recoveryEntryAllowed(folder, true)) return 5;
        trustRecoveryGroup = true;
        if (!recoveryEntryAllowed(folder, true) || !recoveryEntryAllowed(file, false) ||
            recoveryEntryAllowed(root / "alias", true) || recoveryEntryAllowed(root / "link", false) ||
            recoveryEntryAllowed(file, true) || recoveryEntryAllowed(folder, false)) return 6;
        fs::create_hard_link(file, root / "hardlink");
        if (recoveryEntryAllowed(file, false)) return 7;
        if (::chmod(folder.c_str(), 0771) || recoveryEntryAllowed(folder, true)) return 8;
        trustRecoveryGroup = false;
        if (::chmod(folder.c_str(), 0770) || recoveryEntryAllowed(folder, true)) return 9;
        return 0;
    };
    const int result = check();
    fs::remove_all(root);
    return result;
#else
    return 0;
#endif
}
