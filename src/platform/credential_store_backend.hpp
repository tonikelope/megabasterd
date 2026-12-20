#pragma once

#include "platform/credential_store.hpp"

#include <string>
#include <vector>

namespace mb2::platform::detail {

inline constexpr char credentialService[] = "com.tonikelope.megabasterd2.credentials";

// Only metadata from the active MegaBasterd2 service or profile.
bool profileItemNames(std::vector<std::string>& names);

CredentialRead readNativeCredential(const std::string &key);
CredentialStatus writeNativeCredential(const std::string &key, std::span<const std::byte> bytes);
CredentialStatus eraseNativeCredential(const std::string &key);

// Match the existing protected profile record capacity. Native backends
// enforce their own encoded size constraints before committing a write.
inline constexpr std::size_t protectedItemCapacity = 16384;
inline std::size_t itemCapacity(std::string_view key) {
    return key.starts_with("transfer:") ? protectedItemCapacity : maxCredentialBytes;
}

inline CredentialRead copyNativeCredential(std::span<const std::byte> bytes, std::size_t capacity = maxCredentialBytes) {
    if (bytes.empty() || bytes.size() > capacity) {
        return {CredentialStatus::unavailable};
    }
    return {CredentialStatus::success, Secret(bytes)};
}

} // namespace mb2::platform::detail
