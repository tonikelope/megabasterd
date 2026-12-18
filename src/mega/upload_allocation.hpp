#pragma once
#include "mega/upload_plan.hpp"

namespace mb2::mega_service {
enum class Allocation { independent, distributeBranches, singleAccount, splitFolder, splitFolderOneAccount };
struct UploadTarget {
    std::string email;
    std::uint64_t identity;
    std::int64_t available;
    bool excluded;
};
[[nodiscard]] UploadPlan prepareUploadParts(UploadSelection selection, std::int64_t partBytes, int onlyPart,
                                            core::StopToken stop = {}, std::string_view remotePath = {});
[[nodiscard]] UploadPlan allocateUploads(UploadSelection selection, const std::vector<UploadTarget>& targets,
                                         std::int64_t partBytes, core::StopToken stop = {},
                                         Allocation allocation = Allocation::independent, int onlyPart = 0,
                                         std::string_view remotePath = {});
[[nodiscard]] UploadPlan planUploads(const std::vector<std::filesystem::path>& files,
    const std::vector<UploadTarget>& targets, std::int64_t partBytes, core::StopToken stop = {},
    Allocation allocation = Allocation::independent);
} // namespace mb2::mega_service
