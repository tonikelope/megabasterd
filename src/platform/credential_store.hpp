#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace mb2::platform {

enum class CredentialKind { megaSession, proxyCredential, transferLink, importedAccount, accountCache, uploadQueue, serviceProxy, uploadRetry, legacyUploadDetails, automation };

struct CredentialId {
    CredentialKind kind;
    // Generate this identifier internally. It is exactly 32 lowercase hexadecimal characters.
    std::string_view opaqueId;
};

enum class CredentialStatus { success, notFound, invalidInput, locked, unavailable, accessDenied };

// Match the maximum generic credential size on Windows across all backends.
inline constexpr std::size_t maxCredentialBytes = 2560;

class Secret {
  public:
    Secret() = default;
    explicit Secret(std::span<const std::byte> bytes);
    ~Secret();

    Secret(const Secret &) = delete;
    Secret &operator=(const Secret &) = delete;
    Secret(Secret &&other) noexcept;
    Secret &operator=(Secret &&other) noexcept;

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

  private:
    void clear() noexcept;
    std::vector<std::byte> bytes_;
};

struct CredentialRead {
    CredentialStatus status;
    Secret secret{};
};

// A worker can reuse its OS connection during a batch. No secrets or
// authentication decisions are retained after the outermost scope.
class CredentialBatch final {
public:
#ifdef __linux__
    CredentialBatch() noexcept;
    ~CredentialBatch();
#else
    CredentialBatch() noexcept = default;
#endif
    CredentialBatch(const CredentialBatch&) = delete;
    CredentialBatch& operator=(const CredentialBatch&) = delete;
};

// Calls may block on the system credential store. Call them from a worker thread.
[[nodiscard]] CredentialRead readCredential(CredentialId id);
[[nodiscard]] CredentialStatus writeCredential(CredentialId id, std::span<const std::byte> secret);
[[nodiscard]] CredentialStatus eraseCredential(CredentialId id);
// For the active desktop profile only, after the SDK sessions and stores have closed.
[[nodiscard]] bool resetDesktopCredentials(bool all);

} // namespace mb2::platform
