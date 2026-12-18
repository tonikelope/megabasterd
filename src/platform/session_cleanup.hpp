#pragma once

#include "platform/credential_store.hpp"
#include <functional>

namespace mb2::platform {

enum class SessionRemoval { removed, changed, failed };

// The predicate must not call the credential store. It runs under the same
// lock as local SDK session writes. No account password is read here.
[[nodiscard]] SessionRemoval removeMatchingSession(CredentialId id,
    const std::function<bool(std::span<const std::byte>)>& matches);

} // namespace mb2::platform
