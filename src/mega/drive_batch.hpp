#pragma once

#include "mega/mega_account.hpp"

#include <limits>
#include <unordered_set>
#include <unordered_map>

namespace mb2::mega_service::drive {

// Only a successful lookup without a handle means absent. Never create on a failed lookup,
// and never continue at the old parent when part of the path could not be resolved.
template<class Lookup, class Create>
UploadFolderResult ensureDirectory(std::uint64_t parent, std::string_view directory,
                                   core::StopToken stop, Lookup lookup, Create create) {
    if (!validUploadDirectory(directory) || directory.empty()) return {{AccountStatus::invalidInput}};
    bool changed = false;
    for (;;) {
        if (stop.stop_requested()) return {{AccountStatus::cancelled}, {}, changed};
        const auto end = directory.find('/');
        const std::string name(directory.substr(0, end));
        auto step = lookup(parent, name);
        if (step.result.status == AccountStatus::success && !step.handle) {
            if (stop.stop_requested()) return {{AccountStatus::cancelled}, {}, changed};
            step = create(parent, name);
            changed |= step.created;
            if (step.result.status == AccountStatus::success && step.handle) {
                // A concurrent client may have created another folder with the same name.
                const auto expected = step.handle;
                step = lookup(parent, name);
                if (step.result.status == AccountStatus::success && step.handle != expected)
                    return {{AccountStatus::invalidState}, {}, changed};
            }
        }
        if (step.result.status != AccountStatus::success) return {step.result, {}, changed};
        if (!step.handle || *step.handle == parent) return {{AccountStatus::invalidState}, {}, changed};
        if (stop.stop_requested()) return {{AccountStatus::cancelled}, {}, changed};
        parent = *step.handle;
        if (end == directory.npos) return {step.result, parent, changed};
        directory.remove_prefix(end + 1);
    }
}

// Keep validation and the copy/verify/trash barrier independent of SDK callbacks.
// No destination failure may start the retirement phase of a cross-account move.
// Never issue a wildcard delete. Each confirmed child is visited before its parent.
// The caller also checks that a folder is still empty at the instant of dispatch.
template<class Remove>
DriveFailure emptyConfirmed(const EmptyDrivePreview& approved, const EmptyDrivePreview& current,
                            core::StopToken stop, Remove remove) {
    if (stop.stop_requested()) return DriveFailure::cancelled;
    if (!approved.identity || approved.used < 0 || approved.root == approved.bin ||
        approved.entries.empty() || approved.entries.size() > DriveSnapshot::maxNodes ||
        approved != current) return DriveFailure::unavailable;
    std::unordered_set<std::uint64_t> seen{approved.root, approved.bin};
    for (const auto& entry : approved.entries) {
        if (!seen.contains(entry.parent) || !seen.insert(entry.id).second) return DriveFailure::invalid;
    }
    for (auto it = approved.entries.rbegin(); it != approved.entries.rend(); ++it) {
        if (stop.stop_requested()) return DriveFailure::cancelled;
        const auto result = remove(*it);
        if (result != DriveFailure::none) return result;
    }
    return DriveFailure::none;
}

inline DriveFailure validate(const DriveSelection& selection, const DriveDestination& target) {
    constexpr auto invalid = (std::uint64_t{1} << 48) - 1;
    if (!selection.identity || !target.identity || selection.parent >= invalid || target.folder >= invalid ||
        selection.items.empty() || selection.items.size() > DriveSnapshot::maxNodes ||
        target.name.find(char{}) != target.name.npos)
        return DriveFailure::invalid;
    const bool local = selection.identity == target.identity;
    if (local && selection.parent == target.folder) return DriveFailure::destination;
    std::unordered_set<std::uint64_t> ids;
    std::unordered_set<std::string_view> names;
    for (const auto& item : selection.items) {
        if (item.handle >= invalid || item.handle == selection.parent || item.name.empty() ||
            item.name.find(char{}) != item.name.npos || !ids.insert(item.handle).second)
            return DriveFailure::invalid;
        if (local && item.handle == target.folder) return DriveFailure::destination;
        if (!names.insert(item.name).second) return DriveFailure::conflict;
    }
    return DriveFailure::none;
}

template<class Inspect, class Place, class Verify, class Trash>
DriveResult execute(const DriveSelection& selection, const DriveDestination& target, core::StopToken stop,
                    Inspect inspect, Place place, Verify verify, Trash trash) {
    DriveResult result{validate(selection, target)};
    if (result.failure != DriveFailure::none) return result;
    const auto stopped = [&] {
        if (stop.stop_requested()) result.failure = DriveFailure::cancelled;
        return result.failure != DriveFailure::none;
    };
    for (const auto& item : selection.items) {
        if (stopped()) return result;
        result.failure = inspect(item);
    }
    std::vector<std::uint64_t> copies(selection.items.size(), std::numeric_limits<std::uint64_t>::max());
    const bool retire = selection.move && selection.identity != target.identity;
    for (std::size_t i = 0; i < copies.size(); ++i) {
        if (stopped()) return result;
        result.failure = place(selection.items[i], copies[i]);
        if (result.failure == DriveFailure::none) ++result.placed;
    }
    if (!retire || stopped()) return result;
    // Check ALL siblings first, then recheck each pair immediately before the reversible move.
    for (std::size_t i = 0; i < copies.size(); ++i) {
        if (stopped()) return result;
        result.failure = verify(selection.items[i], copies[i]);
    }
    for (std::size_t i = 0; i < copies.size(); ++i) {
        if (stopped()) return result;
        result.failure = verify(selection.items[i], copies[i]);
        if (stopped()) return result;
        result.failure = trash(selection.items[i]);
        if (result.failure == DriveFailure::none) ++result.trashed;
    }
    return result;
}

// Inspect both current trees directly. No node key is copied into a descriptor or written to disk.
// Stop on ambiguous sibling names, missing child lists or different content, including empty folders.
template<class Side, class Node>
bool sameTree(Side& from, Node& a, Side& to, Node& b, core::StopToken stop,
              std::size_t& remaining, unsigned depth = 0) {
    if (stop.stop_requested() || depth > 256 || !remaining || !a.getName() || !b.getName() ||
        std::string_view(a.getName()) != b.getName() || a.isFile() != b.isFile() ||
        a.isFolder() != b.isFolder() || !from.safe(a) || !to.safe(b)) return false;
    --remaining;
    if (a.isFile()) {
        const auto* key = a.getNodeKey();
        const auto* other = b.getNodeKey();
        return a.getSize() >= 0 && a.getSize() == b.getSize() && key && other &&
               key->size() == 32 && *key == *other;
    }
    if (!a.isFolder()) return false;
    auto left = from.children(a);
    auto right = to.children(b);
    if (!left || !right || left->size() < 0 || left->size() != right->size() ||
        static_cast<std::size_t>(left->size()) > remaining) return false;
    std::unordered_map<std::string_view, Node*> matches;
    for (int i = 0; i < right->size(); ++i) {
        auto* child = right->get(i);
        if (stop.stop_requested() || !child || !child->getName() || child->getParentHandle() != b.getHandle() ||
            !matches.emplace(child->getName(), child).second) return false;
    }
    for (int i = 0; i < left->size(); ++i) {
        auto* child = left->get(i);
        if (!child || !child->getName() || child->getParentHandle() != a.getHandle()) return false;
        const auto it = matches.find(child->getName());
        if (it == matches.end() || !sameTree(from, *child, to, *it->second, stop, remaining, depth + 1))
            return false;
        matches.erase(it);
    }
    return matches.empty();
}

} // namespace mb2::mega_service::drive
