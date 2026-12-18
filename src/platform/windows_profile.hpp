#pragma once

#ifdef _WIN32
#include <filesystem>

namespace mb2::platform {
// Select once on the desktop thread before constructing workers. Tools without
// a desktop profile keep using the Windows Credential Manager adapter.
void useWindowsProfile(const std::filesystem::path& directory);
}
#endif
