#pragma once

#include "mega/mega_account.hpp"

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <sodium.h>

namespace mb2::mega_service::detail {

// Hash lengths and bytes explicitly. SDK order may change between calls, but moving,
// renaming, replacing or changing a link anywhere in the drive invalidates approval.
inline std::optional<DriveLinkReview> reviewLinks(DriveSnapshot& tree, LinkAction action,
        core::StopToken stop, std::vector<LinkTarget>* targets = nullptr)
{
    constexpr auto invalid = (std::uint64_t{1} << 48) - 1;
    const bool create = action == LinkAction::create;
    if ((!create && action != LinkAction::revoke) || !tree.identity ||
        tree.identity == std::numeric_limits<std::uint64_t>::max() || tree.root >= invalid ||
        tree.nodes.size() > DriveSnapshot::maxNodes || stop.stop_requested() || sodium_init() < 0) return {};
    DriveLinkReview review{tree.identity, action};
    crypto_generichash_state state;
    if (crypto_generichash_init(&state, nullptr, 0, review.digest.size())) return {};
    const auto number = [&](std::uint64_t value) {
        unsigned char bytes[8];
        for (auto& b : bytes) {
            b = static_cast<unsigned char>(value);
            value >>= 8;
        }
        crypto_generichash_update(&state, bytes, sizeof(bytes));
    };
    number(tree.root);
    number(tree.identity);
    number(create);
    number(tree.nodes.size());
    std::ranges::sort(tree.nodes, {}, [](const DriveNode& entry) { return entry.node.handle; });
    std::unordered_map<std::uint64_t, std::size_t> index;
    index.reserve(tree.nodes.size());
    std::size_t names = 0;
    for (std::size_t i = 0; i < tree.nodes.size(); ++i) {
        const auto& entry = tree.nodes[i];
        const auto& node = entry.node;
        if (stop.stop_requested() || node.handle >= invalid || node.handle == tree.root ||
            entry.parent >= invalid || !index.emplace(node.handle, i).second ||
            node.displayName.empty() || node.displayName.find('\0') != std::string::npos ||
            node.displayName.size() > DriveSnapshot::maxNameBytes - names ||
            (node.publicHandle && *node.publicHandle >= invalid) || (node.activeLink && !node.publicHandle) ||
            (node.kind != RemoteNodeKind::file && node.kind != RemoteNodeKind::folder)) return {};
        names += node.displayName.size();
        number(node.handle);
        number(entry.parent);
        number(node.kind == RemoteNodeKind::folder);
        number(static_cast<std::uint64_t>(node.bytes));
        number(node.displayName.size());
        crypto_generichash_update(&state, reinterpret_cast<const unsigned char*>(node.displayName.data()),
                                  node.displayName.size());
        number(node.publicHandle.value_or(invalid));
        number(node.activeLink);
        if (node.publicHandle.has_value() != create) {
            if (node.kind == RemoteNodeKind::folder) ++review.folders;
            else ++review.files;
        }
    }

    // Reject orphans and cycles without recursion, including when a parent sorts after a child.
    std::vector<unsigned char> mark(tree.nodes.size());
    std::vector<std::size_t> path;
    for (std::size_t i = 0; i < tree.nodes.size(); ++i) {
        path.clear();
        for (auto j = i; mark[j] != 2;) {
            if (stop.stop_requested() || mark[j]) return {};
            mark[j] = 1;
            path.push_back(j);
            const auto parent = tree.nodes[j].parent;
            if (parent == tree.root) break;
            const auto found = index.find(parent);
            if (found == index.end() || tree.nodes[found->second].node.kind != RemoteNodeKind::folder) return {};
            j = found->second;
        }
        for (const auto j : path) mark[j] = 2;
    }
    if (crypto_generichash_final(&state, review.digest.data(), review.digest.size()) || stop.stop_requested()) return {};
    if (targets) {
        targets->clear();
        targets->reserve(review.size());
        for (auto& entry : tree.nodes) {
            auto& node = entry.node;
            if (node.publicHandle.has_value() != create)
                targets->push_back({entry.parent, node.handle, std::move(node.displayName), node.publicHandle});
        }
    }
    return review;
}

} // namespace mb2::mega_service::detail
