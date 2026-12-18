#pragma once

#include "mega/import_source.hpp"
#include <sodium.h>
#include <limits>
#include <map>
#include <unordered_set>

namespace mb2::mega_service::detail {

// Compare the complete subtree before dispatch and after the SDK copy. Handles and the root name
// change in the destination. File keys, sizes, nested names and empty folders must all survive.
template<class Side, class Node>
bool describeTree(Side& side, Node& root, ImportInfo& result, core::StopToken stop, std::size_t limit)
{
    if (stop.stop_requested() || !root.getName() || !*root.getName() || sodium_init() < 0) return false;
    ImportInfo info;
    info.handle = root.getHandle();
    info.name = root.getName();
    info.folder = root.isFolder();
    struct Hash {
        crypto_generichash_state state;
        ~Hash() { sodium_memzero(&state, sizeof(state)); }
        void field(std::string_view text) {
            crypto_generichash_update(&state, reinterpret_cast<const unsigned char*>(text.data()), text.size());
        }
        void number(std::uint64_t n) {
            unsigned char bytes[8];
            for (auto& byte : bytes) {
                byte = static_cast<unsigned char>(n);
                n >>= 8;
            }
            crypto_generichash_update(&state, bytes, sizeof(bytes));
        }
    } hash;
    if (crypto_generichash_init(&hash.state, nullptr, 0, info.digest.size())) return false;
    std::unordered_set<std::uint64_t> seen;
    const auto visit = [&](auto&& recurse, Node& node, unsigned depth) -> bool {
        if (depth > 256 || stop.stop_requested() || seen.size() >= limit || !side.safe(node) ||
            !seen.insert(node.getHandle()).second) return false;
        hash.number(node.isFile());
        if (node.isFile()) {
            const auto* key = node.getNodeKey();
            const auto bytes = node.getSize();
            if (!key || key->size() != 32 || bytes < 0 ||
                bytes > std::numeric_limits<std::int64_t>::max() - info.bytes) return false;
            hash.number(bytes);
            hash.field(*key);
            info.bytes += bytes;
            ++info.files;
            return true;
        }
        if (!node.isFolder()) return false;
        ++info.folders;
        auto list = side.children(node);
        if (!list || list->size() < 0 || static_cast<std::size_t>(list->size()) > limit - seen.size()) return false;
        std::map<std::string_view, Node*> ordered;
        for (int i = 0; i < list->size(); ++i) {
            auto* child = list->get(i);
            if (stop.stop_requested() || !child || !child->getName() || !*child->getName() ||
                child->getParentHandle() != node.getHandle() ||
                !ordered.emplace(child->getName(), child).second) return false;
        }
        hash.number(ordered.size());
        for (const auto& [name, child] : ordered) {
            hash.number(name.size());
            hash.field(name);
            if (!recurse(recurse, *child, depth + 1)) return false;
        }
        return true;
    };
    if (!visit(visit, root, 0) || crypto_generichash_final(&hash.state, info.digest.data(), info.digest.size()))
        return false;
    result = std::move(info);
    return true;
}

} // namespace mb2::mega_service::detail
