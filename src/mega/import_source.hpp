#pragma once

#include "core/cancellation.hpp"
#include "platform/credential_store.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace mega { class MegaNode; class MegaApi; }

namespace mb2::mega_service {
struct AccountProxy;

struct ImportInfo {
    std::string name;
    std::uint64_t handle = 0;
    bool folder = false;
    std::int64_t bytes = 0;
    std::uint32_t files = 0, folders = 0;
    std::array<unsigned char, 32> digest{};
    bool operator==(const ImportInfo&) const = default;
};

// Keep link keys out of display names, history, file paths and the account cache.
struct ImportSource {
    ImportInfo info;
    platform::Secret link;
    std::string_view url() const {
        return {reinterpret_cast<const char*>(link.bytes().data()), link.bytes().size()};
    }
};

struct ImportGrant {
    ImportInfo info;
    std::shared_ptr<mega::MegaNode> node;
};

[[nodiscard]] ImportGrant resolvePublicImport(std::string_view link, const std::filesystem::path& directory,
    const std::shared_ptr<const AccountProxy>& route, core::StopToken stop, bool authorize);

namespace detail {
[[nodiscard]] bool describeImport(mega::MegaApi& api, mega::MegaNode& root, ImportInfo& result, core::StopToken stop);
}
} // namespace mb2::mega_service
