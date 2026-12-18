#pragma once

#include "mega/mega_public_folder.hpp"
#include "mega/public_link.hpp"

namespace mb2::mega_service::detail {

// Borrowed views. Keep the original URL alive while using these fields.
struct FolderLink {
    std::string_view handle;
    std::string_view key;
    std::string_view selectedHandle{};
    std::optional<PublicFolderNodeKind> selectedKind{};
};

inline std::optional<FolderLink> parseFolderLink(std::string_view link) noexcept {
    constexpr std::size_t handleLength = 8, folderKeyLength = 22;
    auto suffix = publicLinkPath(link);
    FolderLink result;
    char separator = '#';
    if (suffix.starts_with("folder/")) {
        suffix.remove_prefix(std::string_view("folder/").size());
    } else if (suffix.starts_with("#F!")) {
        suffix.remove_prefix(3);
        separator = '!';
    } else if (suffix.starts_with("#F*")) {
        // MegaBasterd 8.x generated links for files inside a folder in this format.
        suffix.remove_prefix(3);
        if (suffix.size() <= handleLength || suffix[handleLength] != '!') {
            return std::nullopt;
        }
        result.selectedHandle = suffix.substr(0, handleLength);
        result.selectedKind = PublicFolderNodeKind::file;
        suffix.remove_prefix(handleLength + 1);
        separator = '!';
    } else {
        return std::nullopt;
    }

    if (suffix.size() < handleLength + 1 + folderKeyLength) return std::nullopt;
    result.handle = suffix.substr(0, handleLength);
    suffix.remove_prefix(handleLength);
    // MegaBasterd serializes a selected folder as #F!root@child!key.
    if (separator == '!' && result.selectedHandle.empty() && suffix.front() == '@') {
        suffix.remove_prefix(1);
        result.selectedHandle = suffix.substr(0, handleLength);
        result.selectedKind = PublicFolderNodeKind::folder;
        suffix.remove_prefix(handleLength);
    }
    if (suffix.size() < 1 + folderKeyLength || suffix.front() != separator) return std::nullopt;
    result.key = suffix.substr(1, folderKeyLength);
    suffix.remove_prefix(1 + folderKeyLength);

    if (!suffix.empty()) {
        if (!result.selectedHandle.empty()) {
            return std::nullopt;
        }
        if (separator == '#' && suffix.starts_with("/file/")) {
            result.selectedKind = PublicFolderNodeKind::file;
            suffix.remove_prefix(std::string_view("/file/").size());
        } else if (separator == '#' && suffix.starts_with("/folder/")) {
            result.selectedKind = PublicFolderNodeKind::folder;
            suffix.remove_prefix(std::string_view("/folder/").size());
        } else if (separator == '!' && (suffix.front() == '!' || suffix.front() == '?')) {
            suffix.remove_prefix(1);
        } else {
            return std::nullopt;
        }
        if (!validBase64UrlField(suffix, handleLength)) {
            return std::nullopt;
        }
        result.selectedHandle = suffix;
    }

    if (!validBase64UrlField(result.handle, handleLength) ||
        !validBase64UrlField(result.key, folderKeyLength) ||
        (!result.selectedHandle.empty() &&
         !validBase64UrlField(result.selectedHandle, handleLength))) {
        return std::nullopt;
    }
    return result;
}

// A saved handle can still exist in the share after being moved outside
// the selected branch. Resolve its current ancestry before using the node.
template<class Parent>
bool inFolderSelection(std::uint64_t root, std::uint64_t selected, bool fileOnly,
                       std::uint64_t handle, Parent parent)
{
    if (handle == selected) return true;
    if (fileOnly) return false;
    if (root == selected) return true; // The caller already checked the share root.
    for (unsigned depth = 0; depth < 128 && handle != root; ++depth) {
        const auto next = parent(handle);
        if (!next || *next == handle) return false;
        handle = *next;
        if (handle == selected) return true;
    }
    return false;
}

} // namespace mb2::mega_service::detail
