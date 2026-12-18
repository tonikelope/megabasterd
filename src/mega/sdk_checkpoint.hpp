#pragma once

#include "mega/download_transport.hpp"

namespace mb2::mega_service::detail {

// Owned by one dispatch, including all SDK callbacks. The queue retains only
// the workspace identifier, never the temporary URL or plaintext key.
SdkResume sdkResume(std::string id, core::StopToken stop);
bool canRetrySdkDownload(const FileResult& result, const std::filesystem::path& destination,
                         std::string_view id, const std::filesystem::path& temporaryFolder);

} // namespace mb2::mega_service::detail
