#include "mega/upload_allocation.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <numeric>
#include <set>

namespace mb2::mega_service {
namespace fs = std::filesystem;

UploadPlan prepareUploadParts(UploadSelection selection, std::int64_t partBytes, int onlyPart,
                              core::StopToken stop, std::string_view remotePath) {
    if (selection.error != PlanError::none) return {selection.error};
    if (selection.sources.empty() || !selection.remoteRoot.empty() || !validUploadPath(remotePath) || partBytes <= 0 ||
        onlyPart < 0 || (onlyPart && selection.sources.size() != 1)) return {PlanError::unreadable};
    const auto prefix = canonicalUploadName(std::string(relativeUploadPath(remotePath)));
    if ((!relativeUploadPath(remotePath).empty() && prefix.empty()) || !validUploadDirectory(prefix))
        return {PlanError::unreadable};
    constexpr auto limit = uploadEntryLimit;
    std::set<std::pair<std::string, std::string>> names;
    UploadPlan result{PlanError::none};
    std::size_t count = 0;
    for (auto& source : selection.sources) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        if (source.remote || !source.branches.empty()) return {PlanError::unreadable};
        const auto& file = source.path;
        auto part = source.part;
        const auto bytes = part.sourceBytes;
        const auto pieces = bytes ? 1 + (bytes - 1) / partBytes : 1;
        if (pieces > static_cast<std::int64_t>(limit - count)) return {PlanError::tooMany};
        count += static_cast<std::size_t>(pieces);
        part.count = static_cast<int>(pieces);
        // MegaDoctor groups parts by source name unless the user supplied a folder ending in /.
        const auto baseName = uploadBaseName(file);
        if (!validUploadName(baseName)) return {PlanError::unreadable};
        auto directory = prefix;
        if (pieces > 1 && (prefix.empty() || !remotePath.ends_with('/'))) {
            if (!directory.empty()) directory += '/';
            directory += baseName;
            if (!validUploadDirectory(directory)) return {PlanError::unreadable};
        }
        if (onlyPart > part.count) return {PlanError::unreadable};
        if (onlyPart) part.offset = (onlyPart - 1) * partBytes;
        for (part.index = onlyPart ? onlyPart : 1; part.index <= (onlyPart ? onlyPart : part.count); ++part.index) {
            if (stop.stop_requested()) return {PlanError::cancelled};
            part.bytes = std::min(partBytes, bytes - part.offset);
            if (!names.emplace(directory, baseName + part.suffix()).second) return {PlanError::conflict};
            result.items.push_back({file, part, 0, {}, directory});
            part.offset += part.bytes;
        }
    }
    return result;
}

UploadPlan planUploads(const std::vector<fs::path>& files, const std::vector<UploadTarget>& targets,
                       std::int64_t partBytes, core::StopToken stop, Allocation allocation) {
    if (partBytes < 0) return {PlanError::unreadable};
    return allocateUploads(inspectUploads(files, stop), targets, partBytes, stop, allocation);
}

UploadPlan allocateUploads(UploadSelection selection, const std::vector<UploadTarget>& targets,
                           std::int64_t partBytes, core::StopToken stop, Allocation allocation, int onlyPart,
                           std::string_view remotePath) {
    if (!validUploadPath(remotePath)) return {PlanError::unreadable};
    const auto prefix = canonicalUploadName(std::string(relativeUploadPath(remotePath)));
    if ((!relativeUploadPath(remotePath).empty() && prefix.empty()) || !validUploadDirectory(prefix))
        return {PlanError::unreadable};
    if (onlyPart < 0 || (onlyPart && (!partBytes || selection.sources.size() != 1))) return {PlanError::unreadable};
    if (selection.error != PlanError::none) return {selection.error};
    if (selection.sources.empty() || !selection.validRoot() || partBytes < 0) return {PlanError::unreadable};
    std::vector<std::size_t> order(targets.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        return targets[a].email < targets[b].email;
    });
    // The same account can be open in more than one session. Never count its space twice.
    std::set<std::uint64_t> seen;
    std::vector<std::int64_t> remaining(targets.size(), -1);
    for (const auto& target : targets) if (target.excluded) seen.insert(target.identity);
    for (auto index : order) {
        const auto& target = targets[index];
        if (target.available >= 0 && seen.insert(target.identity).second)
            remaining[index] = target.available;
    }

    UploadPlan result{PlanError::none};
    std::int64_t combined = 0;
    const bool oneAccount = allocation == Allocation::singleAccount || allocation == Allocation::splitFolderOneAccount;
    const bool splitFolder = allocation == Allocation::splitFolder || allocation == Allocation::splitFolderOneAccount;
    const auto reserve = [&](std::int64_t n) -> std::optional<std::size_t> {
        if (oneAccount) {
            if (n > std::numeric_limits<std::int64_t>::max() - combined) return {};
            combined += n;
            return 0; // Pick once after the complete batch is measured.
        }
        for (auto j : order) if (remaining[j] >= n) {
            remaining[j] -= n;
            return j;
        }
        return {};
    };
    if (allocation == Allocation::distributeBranches && selection.folders) {
        // Keep each first-level subtree intact within its account's copy of the root.
        std::set<std::string> names;
        for (auto& source : selection.sources) {
            if (stop.stop_requested()) return {PlanError::cancelled};
            if (source.remote || partBytes || !names.insert(uploadBaseName(source.path)).second) return {PlanError::unreadable};
            if (source.branches.empty()) {
                const auto slot = reserve(source.part.bytes);
                if (!slot) return {PlanError::capacity};
                result.items.push_back({source.path, source.part, *slot, {}, prefix});
                continue;
            }
            std::map<std::size_t, std::size_t> outputs;
            for (auto& branch : source.branches) {
                if (stop.stop_requested()) return {PlanError::cancelled};
                const auto slot = reserve(branch.bytes);
                if (!slot) return {PlanError::capacity};
                const auto [it, inserted] = outputs.emplace(*slot, result.items.size());
                if (inserted) result.items.push_back({source.path, {}, *slot, {UploadTreeEntry{{}, true}}, prefix});
                auto& item = result.items[it->second];
                if (inserted) item.remoteRoot = selection.remoteRoot;
                item.part.bytes += branch.bytes;
                item.part.sourceBytes = item.part.bytes;
                for (auto& entry : branch.entries) item.tree.push_back(std::move(entry));
            }
        }
        for (const auto& item : result.items)
            if (!item.tree.empty() && !distinctUploadNames(item.tree, stop))
                return {stop.stop_requested() ? PlanError::cancelled : PlanError::conflict};
        return result;
    }
    result = partBytes ? prepareUploadParts(std::move(selection), partBytes, onlyPart, stop, remotePath)
                       : prepareUploads(std::move(selection), splitFolder, stop, remotePath);
    if (result.error != PlanError::none) return result;
    for (auto& item : result.items) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        const auto slot = reserve(item.part.bytes);
        if (!slot) return {PlanError::capacity};
        item.target = *slot;
    }
    if (oneAccount) {
        const auto found = std::ranges::find_if(order, [&](auto j) { return remaining[j] >= combined; });
        if (found == order.end()) return {PlanError::capacity};
        for (auto& item : result.items) item.target = *found;
    }
    return result;
}

} // namespace mb2::mega_service
