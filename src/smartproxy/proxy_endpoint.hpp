#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mb2::smartproxy {

enum class ProxyProtocol {
    httpConnect,
    httpsConnect,
    socks5,
    socks5RemoteDns,
    socks4RemoteDns,
};

enum class CredentialId : std::uint64_t {};

class ProxyEndpoint {
public:
    ProxyEndpoint(const ProxyEndpoint&) = default;
    ProxyEndpoint& operator=(const ProxyEndpoint&) = default;
    ProxyEndpoint(ProxyEndpoint&&) noexcept;
    ProxyEndpoint& operator=(ProxyEndpoint&&) noexcept;

    // A validated authority. The caller authorizes the route by placing it in the policy.
    static std::optional<ProxyEndpoint> parse(std::string_view uri,
                                              std::optional<CredentialId> credential = {});

    [[nodiscard]] ProxyProtocol protocol() const noexcept { return mProtocol; }
    [[nodiscard]] std::string_view host() const noexcept { return mHost; }
    [[nodiscard]] std::uint16_t port() const noexcept { return mPort; }
    [[nodiscard]] std::string uri() const;
    [[nodiscard]] std::optional<CredentialId> credential() const noexcept { return mCredential; }

    friend bool operator==(const ProxyEndpoint&, const ProxyEndpoint&) = default;

private:
    friend class ProxyImportRecord;

    ProxyEndpoint(ProxyProtocol protocol,
                  std::string host,
                  std::uint16_t port,
                  std::optional<CredentialId> credential);

    ProxyProtocol mProtocol;
    std::string mHost;
    std::uint16_t mPort;
    std::optional<CredentialId> mCredential;
};

} // namespace mb2::smartproxy
