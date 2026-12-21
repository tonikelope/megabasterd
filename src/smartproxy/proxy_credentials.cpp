#include "smartproxy/proxy_credentials.hpp"

#include "smartproxy/proxy_catalog.hpp"
#include "smartproxy/proxy_credential_format.hpp"

#include <sodium.h>
#include <array>
#include <span>
#include <utility>

namespace mb2::smartproxy {
namespace {

std::string_view asText(std::span<const std::byte> bytes) noexcept {
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

std::optional<std::size_t> validateCredential(std::span<const std::byte> bytes,
                                              ProxyProtocol protocol) noexcept {
    if (bytes.size() <= detail::credentialHeaderSize ||
        bytes.size() > platform::maxCredentialBytes || bytes.front() != detail::credentialVersion) {
        return std::nullopt;
    }
    const auto header = bytes.first(detail::credentialHeaderSize);
    const auto usernameSize =
        detail::readCredentialLength(header, detail::credentialUsernameLengthOffset);
    const auto passwordSize =
        detail::readCredentialLength(header, detail::credentialPasswordLengthOffset);
    const auto payload = bytes.subspan(detail::credentialHeaderSize);
    if (usernameSize == 0 || usernameSize > payload.size() ||
        passwordSize != payload.size() - usernameSize) {
        return std::nullopt;
    }

    const bool socks = detail::isSocksProtocol(protocol);
    const bool http =
        protocol == ProxyProtocol::httpConnect || protocol == ProxyProtocol::httpsConnect;
    if ((!socks && !http) ||
        !detail::validSocksFields(protocol, usernameSize, passwordSize) ||
        !detail::validCredentialText(payload.first(usernameSize), socks) ||
        !detail::validCredentialText(payload.subspan(usernameSize), true)) {
        return std::nullopt;
    }
    return usernameSize;
}

ProxyCredentialStatus credentialStatus(platform::CredentialStatus status) noexcept {
    switch (status) {
    case platform::CredentialStatus::success:
        return ProxyCredentialStatus::loaded;
    case platform::CredentialStatus::notFound:
        return ProxyCredentialStatus::missing;
    case platform::CredentialStatus::locked:
        return ProxyCredentialStatus::locked;
    case platform::CredentialStatus::unavailable:
        return ProxyCredentialStatus::unavailable;
    case platform::CredentialStatus::accessDenied:
        return ProxyCredentialStatus::accessDenied;
    case platform::CredentialStatus::invalidInput:
        return ProxyCredentialStatus::invalid;
    }
    return ProxyCredentialStatus::invalid;
}

constexpr auto nonceSize = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
constexpr auto overhead = nonceSize + crypto_aead_xchacha20poly1305_ietf_ABYTES;
const unsigned char* raw(const void* ptr) { return static_cast<const unsigned char*>(ptr); }
std::string binding(std::string_view source, std::string_view uri) {
    return std::string("MB2-feed-v1\n").append(source).append("\n").append(uri);
}
} // namespace

std::string sealFeedCredential(const platform::Secret& secret, const platform::Secret& key,
                               std::string_view source, std::string_view uri) {
    if (sodium_init() < 0 || key.bytes().size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES ||
        secret.bytes().empty() || secret.bytes().size() > platform::maxCredentialBytes) return {};
    const auto context = binding(source, uri);
    std::string result(overhead + secret.bytes().size(), '\0');
    auto* out = reinterpret_cast<unsigned char*>(result.data());
    randombytes_buf(out, nonceSize);
    if (crypto_aead_xchacha20poly1305_ietf_encrypt(out + nonceSize, nullptr,
        raw(secret.bytes().data()), secret.bytes().size(), raw(context.data()), context.size(),
        nullptr, out, raw(key.bytes().data())) != 0) return {};
    return result;
}

platform::Secret openFeedCredential(const FeedCredential& feed, const platform::Secret& key,
                                    std::string_view uri) {
    const auto& box = feed.ciphertext;
    if (sodium_init() < 0 || key.bytes().size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES ||
        box.size() <= overhead || box.size() > overhead + platform::maxCredentialBytes) return {};
    const auto context = binding(feed.source, uri);
    struct Clear {
        std::array<unsigned char, platform::maxCredentialBytes> data;
        ~Clear() { sodium_memzero(data.data(), data.size()); }
    } plain;
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(plain.data.data(), nullptr, nullptr,
        raw(box.data()) + nonceSize, box.size() - nonceSize, raw(context.data()), context.size(),
        raw(box.data()), raw(key.bytes().data())) != 0) return {};
    return platform::Secret(std::as_bytes(std::span(plain.data).first(box.size() - overhead)));
}

ProxyCredentials::ProxyCredentials(platform::Secret payload, std::size_t usernameSize) noexcept
    : payload_(std::move(payload)), usernameSize_(usernameSize) {}

ProxyCredentials::ProxyCredentials(ProxyCredentials &&other) noexcept
    : payload_(std::move(other.payload_)), usernameSize_(std::exchange(other.usernameSize_, 0)) {}

ProxyCredentials &ProxyCredentials::operator=(ProxyCredentials &&other) noexcept {
    if (this != &other) {
        payload_ = std::move(other.payload_);
        usernameSize_ = std::exchange(other.usernameSize_, 0);
    }
    return *this;
}

std::string_view ProxyCredentials::username() const & noexcept {
    return usernameSize_ == 0
               ? std::string_view{}
               : asText(payload_.bytes().subspan(detail::credentialHeaderSize, usernameSize_));
}

std::string_view ProxyCredentials::password() const & noexcept {
    return usernameSize_ == 0
               ? std::string_view{}
               : asText(payload_.bytes().subspan(detail::credentialHeaderSize + usernameSize_));
}

ProxyCredentialLoad loadProxyCredentials(const CatalogEntry &entry) {
    if (!entry.ready) {
        return {ProxyCredentialStatus::notReady};
    }
    if (entry.id <= 0 || entry.endpoint.port() == 0 || entry.endpoint.host().empty()) {
        return {ProxyCredentialStatus::invalid};
    }
    if (entry.vaultId.empty()) {
        return {entry.endpoint.credential() || entry.feedCredential ? ProxyCredentialStatus::invalid
                                            : ProxyCredentialStatus::notRequired};
    }
    if (entry.endpoint.credential() != static_cast<CredentialId>(entry.id)) {
        return {ProxyCredentialStatus::invalid};
    }

    auto stored =
        platform::readCredential({platform::CredentialKind::proxyCredential,
                                  entry.feedCredential ? entry.feedCredential->keyId : entry.vaultId});
    if (stored.status != platform::CredentialStatus::success) {
        return {credentialStatus(stored.status)};
    }
    if (entry.feedCredential)
        stored.secret = openFeedCredential(*entry.feedCredential, stored.secret, entry.endpoint.uri());
    const auto usernameSize = validateCredential(stored.secret.bytes(), entry.endpoint.protocol());
    if (!usernameSize) {
        return {ProxyCredentialStatus::invalid};
    }
    return {ProxyCredentialStatus::loaded,
            ProxyCredentials(std::move(stored.secret), *usernameSize)};
}

} // namespace mb2::smartproxy
