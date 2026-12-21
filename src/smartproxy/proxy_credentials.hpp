#pragma once

#include "platform/credential_store.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace mb2::smartproxy {

struct CatalogEntry;
struct FeedCredential;
std::string sealFeedCredential(const platform::Secret& secret, const platform::Secret& key,
                               std::string_view source, std::string_view uri);
platform::Secret openFeedCredential(const FeedCredential& feed, const platform::Secret& key,
                                    std::string_view uri);
struct ProxyCredentialLoad;

enum class ProxyCredentialStatus {
    loaded,
    notRequired,
    notReady,
    missing,
    locked,
    unavailable,
    accessDenied,
    invalid,
};

class ProxyCredentials {
  public:
    ProxyCredentials(const ProxyCredentials &) = delete;
    ProxyCredentials &operator=(const ProxyCredentials &) = delete;
    ProxyCredentials(ProxyCredentials &&other) noexcept;
    ProxyCredentials &operator=(ProxyCredentials &&other) noexcept;

    // Length-delimited views borrow the zeroizing payload held by this object.
    [[nodiscard]] std::string_view username() const & noexcept;
    [[nodiscard]] std::string_view password() const & noexcept;
    std::string_view username() const && = delete;
    std::string_view password() const && = delete;

  private:
    friend ProxyCredentialLoad loadProxyCredentials(const CatalogEntry &entry);

    ProxyCredentials(platform::Secret payload, std::size_t usernameSize) noexcept;

    platform::Secret payload_;
    std::size_t usernameSize_;
};

struct ProxyCredentialLoad {
    ProxyCredentialStatus status;
    std::optional<ProxyCredentials> credentials{};
};

// Run on a worker thread. The native vault may block while reading a credential.
[[nodiscard]] ProxyCredentialLoad loadProxyCredentials(const CatalogEntry &entry);

} // namespace mb2::smartproxy
