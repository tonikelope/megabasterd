#pragma once

#include <algorithm>
#include <string_view>

namespace mb2::mega_service {

inline bool isAsciiEqualIgnoringCase(std::string_view text, std::string_view lowercase) noexcept {
    return std::ranges::equal(text, lowercase, [](char left, char right) {
        if (left >= 'A' && left <= 'Z') {
            left = static_cast<char>(left - 'A' + 'a');
        }
        return left == right;
    });
}

inline bool validBase64UrlField(std::string_view field, std::size_t length) noexcept {
    return field.size() == length && std::ranges::all_of(field, [](char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '_';
           });
}

inline bool isMegaLinkHost(std::string_view host) noexcept {
    if (isAsciiEqualIgnoringCase(host.substr(0, 4), "www.")) host.remove_prefix(4);
    return isAsciiEqualIgnoringCase(host, "mega.nz") || isAsciiEqualIgnoringCase(host, "mega.app") ||
           isAsciiEqualIgnoringCase(host, "mega.co.nz");
}

// Keep the original URL intact for the SDK and the clipboard. A host must match in full.
inline std::string_view publicLinkPath(std::string_view link) noexcept {
    constexpr std::string_view scheme = "https://";
    if (link.size() > 128 || !isAsciiEqualIgnoringCase(link.substr(0, scheme.size()), scheme)) return {};
    link.remove_prefix(scheme.size());
    const auto slash = link.find('/');
    if (slash == std::string_view::npos || !isMegaLinkHost(link.substr(0, slash))) return {};
    return link.substr(slash + 1);
}

// SDK-generated links point to the exported root. A file selector inside a folder URL
// is an input format only and must never be treated as an exported file link.
inline bool hasPublicNodeKey(std::string_view link, bool folder) noexcept {
    auto path = publicLinkPath(link);
    const std::string_view legacy = folder ? "#F!" : "#!";
    const std::string_view modern = folder ? "folder/" : "file/";
    const bool old = path.starts_with(legacy);
    if (!old && !path.starts_with(modern)) return false;
    path.remove_prefix(old ? legacy.size() : modern.size());
    if (path.size() < 9 || path[8] != (old ? '!' : '#') || !validBase64UrlField(path.substr(0, 8), 8))
        return false;
    path.remove_prefix(9);
    if (!folder && path.ends_with('=')) path.remove_suffix(1);
    return validBase64UrlField(path, folder ? 22 : 43);
}

inline bool isPublicFileLink(std::string_view link) noexcept {
    return hasPublicNodeKey(link, false);
}

} // namespace mb2::mega_service
