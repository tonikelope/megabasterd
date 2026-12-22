#pragma once

#include "core/output_permissions.hpp"

#include <megaapi.h>

namespace mb2::mega_service::detail {
// Apply the output modes to an SDK session that is about to write files, before
// it may run a transfer. Without this the SDK writes 0600 files and 0700 folders
// whatever the umask says (see core/output_permissions.hpp for why).
inline void applyOutputPermissions(mega::MegaApi& sdk) {
#ifndef _WIN32
    sdk.setDefaultFilePermissions(static_cast<int>(core::fileModeFor(core::processUmask)));
    sdk.setDefaultFolderPermissions(static_cast<int>(core::folderModeFor(core::processUmask)));
#else
    // Documented no-ops on Windows.
    (void)sdk;
#endif
}
} // namespace mb2::mega_service::detail
