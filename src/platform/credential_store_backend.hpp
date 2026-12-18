#pragma once

#include "platform/credential_store.hpp"

#include <string>

namespace mb2::platform::detail {

inline constexpr char credentialService[] = "com.tonikelope.megabasterd2.credentials";

CredentialRead readNativeCredential(const std::string &key);
CredentialStatus writeNativeCredential(const std::string &key, std::span<const std::byte> bytes);
CredentialStatus eraseNativeCredential(const std::string &key);

inline CredentialRead copyNativeCredential(std::span<const std::byte> bytes) {
    if (bytes.empty() || bytes.size() > maxCredentialBytes) {
        return {CredentialStatus::unavailable};
    }
    return {CredentialStatus::success, Secret(bytes)};
}

} // namespace mb2::platform::detail
