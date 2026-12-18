#include "platform/credential_store_backend.hpp"

#include "platform/session_cleanup.hpp"
#include <algorithm>
#include <mutex>
#include <utility>

namespace mb2::platform {
namespace {

std::mutex sessionWrites;

std::string nativeKey(CredentialId id) {
    if (id.opaqueId.size() != 32 || !std::ranges::all_of(id.opaqueId, [](char value) {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
        })) {
        return {};
    }
    switch (id.kind) {
    case CredentialKind::megaSession:
        return std::string("session:").append(id.opaqueId);
    case CredentialKind::proxyCredential:
        return std::string("proxy:").append(id.opaqueId);
    case CredentialKind::serviceProxy:
        return std::string("routes:").append(id.opaqueId);
    case CredentialKind::automation:
        return std::string("action:").append(id.opaqueId);
    case CredentialKind::uploadReport:
        return std::string("report:").append(id.opaqueId);
    case CredentialKind::uploadRetry:
        return std::string("retry:").append(id.opaqueId);
    case CredentialKind::uploadQueue:
        return std::string("uploads:").append(id.opaqueId);
    case CredentialKind::accountCache:
        return std::string("cache:").append(id.opaqueId);
    case CredentialKind::importedAccount:
        return std::string("account:").append(id.opaqueId);
    case CredentialKind::transferLink:
        return std::string("transfer:").append(id.opaqueId);
    }
    return {};
}

} // namespace

Secret::Secret(std::span<const std::byte> bytes) : bytes_(bytes.begin(), bytes.end()) {}

Secret::~Secret() { clear(); }

Secret::Secret(Secret &&other) noexcept : bytes_(std::move(other.bytes_)) {}

Secret &Secret::operator=(Secret &&other) noexcept {
    if (this != &other) {
        clear();
        bytes_ = std::move(other.bytes_);
    }
    return *this;
}

std::span<const std::byte> Secret::bytes() const noexcept { return bytes_; }

void Secret::clear() noexcept {
    // Volatile writes keep this local buffer wipe observable to the compiler.
    volatile auto *bytes = bytes_.data();
    for (std::size_t index = 0; index < bytes_.size(); ++index) {
        bytes[index] = std::byte{};
    }
}

CredentialRead readCredential(CredentialId id) {
    const auto key = nativeKey(id);
    if (key.empty()) {
        return {CredentialStatus::invalidInput};
    }
    return detail::readNativeCredential(key);
}

CredentialStatus writeCredential(CredentialId id, std::span<const std::byte> secret) {
    if (secret.empty() || secret.size() > maxCredentialBytes) {
        return CredentialStatus::invalidInput;
    }
    const auto key = nativeKey(id);
    std::unique_lock lock(sessionWrites, std::defer_lock);
    if (id.kind == CredentialKind::megaSession) lock.lock();
    return key.empty() ? CredentialStatus::invalidInput
                       : detail::writeNativeCredential(key, secret);
}

CredentialStatus eraseCredential(CredentialId id) {
    const auto key = nativeKey(id);
    std::unique_lock lock(sessionWrites, std::defer_lock);
    if (id.kind == CredentialKind::megaSession) lock.lock();
    return key.empty() ? CredentialStatus::invalidInput : detail::eraseNativeCredential(key);
}

SessionRemoval removeMatchingSession(CredentialId id,
    const std::function<bool(std::span<const std::byte>)>& matches) {
    if (id.kind != CredentialKind::megaSession || !matches) return SessionRemoval::failed;
    const auto key = nativeKey(id);
    if (key.empty()) return SessionRemoval::failed;
    std::lock_guard lock(sessionWrites);
    const auto current = detail::readNativeCredential(key);
    if (current.status == CredentialStatus::notFound) return SessionRemoval::changed;
    if (current.status != CredentialStatus::success) return SessionRemoval::failed;
    if (!matches(current.secret.bytes())) return SessionRemoval::changed;
    return detail::eraseNativeCredential(key) == CredentialStatus::success ?
        SessionRemoval::removed : SessionRemoval::failed;
}

} // namespace mb2::platform
