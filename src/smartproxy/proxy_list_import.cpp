#include "smartproxy/proxy_list_import.hpp"
#include "smartproxy/proxy_credential_format.hpp"

#include <sodium/utils.h>

#include <algorithm>
#include <array>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

namespace mb2::smartproxy {
namespace {

class DecodeBuffer {
public:
    DecodeBuffer() = default;
    DecodeBuffer(const DecodeBuffer&) = delete;
    DecodeBuffer& operator=(const DecodeBuffer&) = delete;
    ~DecodeBuffer() { sodium_memzero(bytes.data(), bytes.size()); }

    std::array<std::byte, platform::maxCredentialBytes> bytes;
};

struct ParsedLine {
    std::optional<ProxyEndpoint> endpoint;
    platform::Secret credential{};
    ProxyImportIssue issue = ProxyImportIssue::invalidEndpoint;
};

std::string_view trimHorizontal(std::string_view text) noexcept
{
    constexpr std::string_view spaces = " \t";
    const auto first = text.find_first_not_of(spaces);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

constexpr bool decimal(char ch) noexcept { return ch >= '0' && ch <= '9'; }

constexpr char asciiLower(char ch) noexcept
{
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

bool resemblesAuthority(std::string_view text) noexcept
{
    const auto separator = text.rfind(':');
    if (separator == 0 || separator == std::string_view::npos) {
        return false;
    }
    const auto port = text.substr(separator + 1);
    if (port.empty() || port.size() > 5 || !std::ranges::all_of(port, decimal)) {
        return false;
    }
    const auto host = text.substr(0, separator);
    if (host.starts_with('[') && host.ends_with(']')) {
        return true;
    }
    return std::ranges::all_of(host, [](char ch) {
        const char lower = asciiLower(ch);
        return decimal(ch) || (lower >= 'a' && lower <= 'z') || ch == '-' || ch == '.';
    });
}

std::optional<ProxyEndpoint> parseAddress(std::string_view address, bool legacySocks, bool authenticated,
                                          std::string_view fallback)
{
    const auto separator = address.find("://");
    // A legacy URI may have a root slash just before @. Strip it only
    // from the address, never from either Base64 field.
    if ((authenticated || separator != std::string_view::npos) && address.ends_with('/')) {
        address.remove_suffix(1);
    }
    if (separator == std::string_view::npos) {
        if (!legacySocks && !fallback.empty())
            return ProxyEndpoint::parse(std::string(fallback).append("://").append(address));
        const auto scheme = legacySocks ? "socks5h://" : "http://";
        return ProxyEndpoint::parse(std::string(scheme).append(address));
    }

    const auto scheme = address.substr(0, separator);
    if (std::ranges::equal(scheme, std::string_view("socks"), {}, asciiLower) ||
        std::ranges::equal(scheme, std::string_view("socks5"), {}, asciiLower)) {
        return ProxyEndpoint::parse(std::string("socks5h://").append(address.substr(separator + 3)));
    }

    auto endpoint = ProxyEndpoint::parse(address);
    if (legacySocks && endpoint && !detail::isSocksProtocol(endpoint->protocol())) {
        return std::nullopt;
    }
    return endpoint;
}

std::optional<std::size_t> decodeBase64(std::string_view encoded, std::span<std::byte> destination)
{
    const int variant = encoded.ends_with('=') ? sodium_base64_VARIANT_ORIGINAL
                                              : sodium_base64_VARIANT_ORIGINAL_NO_PADDING;
    std::size_t length = 0;
    auto* out = reinterpret_cast<unsigned char*>(destination.data());
    if (sodium_base642bin(out, destination.size(), encoded.data(), encoded.size(), nullptr,
                          &length, nullptr, variant) != 0) {
        return std::nullopt;
    }
    return length;
}

std::optional<platform::Secret> decodeCredential(std::string_view encoded, ProxyProtocol protocol, bool plain = false)
{
    const auto separator = encoded.find(':');
    if (separator == 0 || separator == std::string_view::npos) {
        return std::nullopt;
    }
    const bool isSocks = detail::isSocksProtocol(protocol);
    DecodeBuffer scratch;
    auto payload = std::span(scratch.bytes).subspan(detail::credentialHeaderSize);
    const auto read = [plain](std::string_view field, std::span<std::byte> target) -> std::optional<std::size_t> {
        if (!plain) return decodeBase64(field, target);
        if (field.size() > target.size()) return std::nullopt;
        std::ranges::copy(std::as_bytes(std::span(field)), target.begin());
        return field.size();
    };
    const auto username = read(encoded.substr(0, separator), payload);
    if (!username || !*username ||
        !detail::validCredentialText(payload.first(*username), isSocks)) {
        return std::nullopt;
    }
    const auto passwordBytes = payload.subspan(*username);
    const auto password = read(encoded.substr(separator + 1), passwordBytes);
    if (!password || !detail::validSocksFields(protocol, *username, *password) ||
        !detail::validCredentialText(passwordBytes.first(*password), true)) {
        return std::nullopt;
    }

    // Lengths fit in 16 bits because both fields share maxCredentialBytes bytes.
    auto bytes = std::span(scratch.bytes);
    const auto header = bytes.first(detail::credentialHeaderSize);
    header.front() = detail::credentialVersion;
    detail::writeCredentialLength(header, detail::credentialUsernameLengthOffset, *username);
    detail::writeCredentialLength(header, detail::credentialPasswordLengthOffset, *password);
    return platform::Secret(bytes.first(detail::credentialHeaderSize + *username + *password));
}

ParsedLine parseLine(std::string_view line, ProxyImportOptions options)
{
    const bool legacySocks = line.starts_with('*');
    if (legacySocks) {
        line = trimHorizontal(line.substr(1));
    }
    if (options.inlineCredentials) {
        const auto marker = line.find("://");
        const auto start = marker != line.npos && marker == line.find(':') ? marker + 3 : 0;
        const auto body = line.substr(start);
        const auto at = body.rfind('@');
        const auto port = body.find(':', body.starts_with('[') ? body.find(']') : 0);
        const auto fields = port == body.npos ? body.npos : body.find(':', port + 1);
        std::optional<ProxyEndpoint> endpoint;
        std::string_view credentials;
        auto destination = at == body.npos ? std::string_view{} : body.substr(at + 1);
        if (start && destination.ends_with('/')) destination.remove_suffix(1);
        const bool prefix = at != body.npos && resemblesAuthority(destination) &&
                            body.substr(0, at).find(':') != body.npos;
        if (fields != body.npos && resemblesAuthority(body.substr(0, fields)) &&
            body.substr(fields + 1).find(':') != body.npos) {
            // Never guess a destination when both ends look like a proxy.
            if (prefix) return {.endpoint = std::nullopt, .issue = ProxyImportIssue::ambiguousCredential};
            endpoint = parseAddress(line.substr(0, start + fields), legacySocks, true, options.defaultScheme);
            credentials = body.substr(fields + 1);
        } else if (prefix) {
            const auto address = std::string(line.substr(0, start)).append(destination);
            endpoint = parseAddress(address, legacySocks, true, options.defaultScheme);
            credentials = body.substr(0, at);
        }
        if (endpoint) {
            auto secret = decodeCredential(credentials, endpoint->protocol(), true);
            if (!secret) return {.endpoint = std::nullopt, .issue = ProxyImportIssue::invalidCredential};
            return {.endpoint = std::move(endpoint), .credential = std::move(*secret)};
        }
    }
    const auto separator = line.find('@');
    const bool authenticated = separator != std::string_view::npos;
    const auto encoded = authenticated ? line.substr(separator + 1) : std::string_view{};
    if (authenticated && (encoded.find('@') != std::string_view::npos || resemblesAuthority(encoded))) {
        return {.endpoint = std::nullopt, .issue = ProxyImportIssue::ambiguousCredential};
    }

    auto endpoint = parseAddress(line.substr(0, separator), legacySocks, authenticated, options.defaultScheme);
    if (!endpoint || !authenticated) {
        return {.endpoint = std::move(endpoint)};
    }
    auto credential = decodeCredential(encoded, endpoint->protocol());
    if (!credential) {
        return {.endpoint = std::nullopt, .issue = ProxyImportIssue::invalidCredential};
    }
    return {.endpoint = std::move(endpoint), .credential = std::move(*credential)};
}

} // namespace

ProxyImportRecord::ProxyImportRecord(std::size_t line,
                                     ProxyEndpoint endpoint,
                                     platform::Secret credential) noexcept
    : mLine(line), mEndpoint(std::move(endpoint)), mCredential(std::move(credential))
{
}

ProxyImportPreview ProxyImportRecord::preview() const noexcept
{
    return {mLine, mEndpoint.protocol(), mEndpoint.host(), mEndpoint.port(), !mCredential.bytes().empty()};
}

std::optional<ProxyEndpoint> ProxyImportRecord::takeUnauthenticatedEndpoint() &&
{
    if (mEndpoint.port() == 0 || !mCredential.bytes().empty()) {
        return std::nullopt;
    }
    return std::move(mEndpoint);
}

StoredProxyCredential ProxyImportRecord::storeNativeCredential(CredentialId routeId,
                                                                std::string_view vaultOpaqueId)
{
    if (mEndpoint.port() == 0 || mCredential.bytes().empty() || routeId == CredentialId{}) {
        return {platform::CredentialStatus::invalidInput, std::nullopt};
    }
    const auto status = platform::writeCredential({platform::CredentialKind::proxyCredential, vaultOpaqueId},
                                                   mCredential.bytes());
    if (status != platform::CredentialStatus::success) {
        return {status, std::nullopt};
    }
    mCredential = {};
    mEndpoint.mCredential = routeId;
    return {status, std::move(mEndpoint)};
}

ProxyListImport parseAuthorizedProxyList(std::string_view text, std::size_t maxRecords, ProxyImportOptions options)
{
    if (text.size() > maxProxyImportBytes) {
        return {.status = ProxyListStatus::inputTooLarge};
    }
    maxRecords = std::min(maxRecords, maxProxyImportRecords);
    if (text.starts_with("\xef\xbb\xbf")) {
        text.remove_prefix(3);
    }

    std::set<std::tuple<ProxyProtocol, std::string, std::uint16_t>> imported;
    ProxyListImport batch;
    std::size_t lineNumber = 0;
    while (!text.empty()) {
        if (++lineNumber > maxProxyImportLines) {
            return {.status = ProxyListStatus::tooManyLines};
        }
        const auto newline = text.find('\n');
        const auto raw = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        if (raw.size() > maxProxyImportLineBytes) {
            batch.diagnostics.push_back({lineNumber, ProxyImportIssue::lineTooLong});
            continue;
        }
        const auto line = trimHorizontal(raw.ends_with('\r') ? raw.substr(0, raw.size() - 1) : raw);
        if (line.empty() || line.starts_with('#')) {
            continue;
        }

        auto item = parseLine(line, options);
        if (!item.endpoint) {
            batch.diagnostics.push_back({lineNumber, item.issue});
            continue;
        }
        const auto& endpoint = *item.endpoint;
        if (!imported.emplace(endpoint.protocol(), std::string(endpoint.host()), endpoint.port()).second) {
            batch.diagnostics.push_back({lineNumber, ProxyImportIssue::duplicateEndpoint});
            continue;
        }
        if (batch.records.size() == maxRecords) {
            return {.status = ProxyListStatus::tooManyRecords};
        }
        batch.records.push_back(ProxyImportRecord(lineNumber, std::move(*item.endpoint), std::move(item.credential)));
    }
    return batch;
}

} // namespace mb2::smartproxy
