#pragma once

#include "platform/credential_store.hpp"
#include "smartproxy/proxy_endpoint.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace mb2::smartproxy {

enum class ProxyImportIssue {
    lineTooLong,
    invalidEndpoint,
    ambiguousCredential,
    invalidCredential,
    duplicateEndpoint,
};

struct ProxyImportDiagnostic {
    std::size_t line;
    ProxyImportIssue issue;
};

enum class ProxyListStatus {
    parsed,
    inputTooLarge,
    tooManyLines,
    tooManyRecords,
};

struct ProxyImportPreview {
    std::size_t line;
    ProxyProtocol protocol;
    std::string_view host;
    std::uint16_t port;
    bool needsCredentialVault;
};

struct StoredProxyCredential {
    platform::CredentialStatus status;
    std::optional<ProxyEndpoint> endpoint;
};

struct ProxyListImport;

struct ProxyImportOptions {
    std::string_view defaultScheme{};
    bool inlineCredentials = false;
};

class ProxyImportRecord {
public:
    ProxyImportRecord(const ProxyImportRecord&) = delete;
    ProxyImportRecord& operator=(const ProxyImportRecord&) = delete;
    ProxyImportRecord(ProxyImportRecord&&) noexcept = default;
    ProxyImportRecord& operator=(ProxyImportRecord&&) noexcept = default;

    // The preview borrows the authority from the record and carries no authentication data.
    [[nodiscard]] ProxyImportPreview preview() const noexcept;
    [[nodiscard]] platform::Secret takeCredential() && { return std::move(mCredential); }
    [[nodiscard]] std::string uri() const { return mEndpoint.uri(); }
    [[nodiscard]] std::optional<ProxyEndpoint> takeUnauthenticatedEndpoint() &&;

    // The caller supplies fresh internal identifiers and records their association. Native vault
    // calls may block. A successful write consumes the record and clears its transient bytes.
    // A failed write leaves the staged credential available for an explicit retry or destruction.
    // Vault payload v1 is 01, BE16 username length, BE16 password length, username, password.
    [[nodiscard]] StoredProxyCredential storeNativeCredential(CredentialId routeId,
                                                               std::string_view vaultOpaqueId);

private:
    friend ProxyListImport parseAuthorizedProxyList(std::string_view text, std::size_t maxRecords, ProxyImportOptions options);
    ProxyImportRecord(std::size_t line, ProxyEndpoint endpoint, platform::Secret credential) noexcept;

    std::size_t mLine;
    ProxyEndpoint mEndpoint;
    platform::Secret mCredential;
};

struct ProxyListImport {
    ProxyListStatus status = ProxyListStatus::parsed;
    std::vector<ProxyImportRecord> records{};
    std::vector<ProxyImportDiagnostic> diagnostics{};
};

inline constexpr std::size_t maxProxyImportBytes = 8 * 1024 * 1024;
inline constexpr std::size_t maxProxyImportLines = 32'768;
inline constexpr std::size_t maxProxyImportLineBytes = 4'096;
inline constexpr std::size_t maxProxyImportRecords = 16'384;

// Parses already-authorized local text. Blank and # lines (including legacy remote list directives)
// are ignored. Bare authorities use HTTP; *, socks://, socks5:// and socks5h:// select SOCKS5
// with remote DNS. Explicit http:// and https:// keep their protocol. URI authorities may end
// in a single slash, including before a legacy @base64user:base64password trailer.
// Pasted and subscribed lists opt into plain credentials. Conflicting schemes and paths are rejected.
// SOCKS4/4a accept an optional user ID with an empty password and use proxy DNS for names.
// Oversized inputs and aggregate limit failures discard the batch. Line errors have no raw text.
[[nodiscard]] ProxyListImport parseAuthorizedProxyList(std::string_view text,
                                                        std::size_t maxRecords = maxProxyImportRecords,
                                                        ProxyImportOptions options = {});

} // namespace mb2::smartproxy
