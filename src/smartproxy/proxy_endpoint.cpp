#include "smartproxy/proxy_endpoint.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <ranges>
#include <utility>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

namespace mb2::smartproxy {
namespace {

constexpr char asciiLower(char value) noexcept
{
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}

constexpr bool decimal(char value) noexcept
{
    return value >= '0' && value <= '9';
}

constexpr bool letter(char value) noexcept
{
    return value >= 'a' && value <= 'z';
}

constexpr std::array protocols{
    std::pair{"http", ProxyProtocol::httpConnect},
    std::pair{"https", ProxyProtocol::httpsConnect},
    std::pair{"socks5", ProxyProtocol::socks5},
    std::pair{"socks5h", ProxyProtocol::socks5RemoteDns},
    // Both legacy spellings use 4 for IPv4 literals and 4a for hostnames.
    // Keep a single canonical URI so mixed lists cannot duplicate a route.
    std::pair{"socks4a", ProxyProtocol::socks4RemoteDns},
    std::pair{"socks4", ProxyProtocol::socks4RemoteDns},
};

bool integerAddressPart(std::string_view label) noexcept
{
    if (label.starts_with("0x") && label.size() > 2) {
        label.remove_prefix(2);
        return std::ranges::all_of(label, [](char value) {
            return decimal(value) || (value >= 'a' && value <= 'f');
        });
    }
    return std::ranges::all_of(label, decimal);
}

bool validDnsName(std::string_view name) noexcept
{
    if (name.ends_with('.')) {
        name.remove_suffix(1);
    }
    if (name.empty() || name.size() > 253 || name.ends_with('.')) {
        return false;
    }

    bool looksNumeric = true;
    while (!name.empty()) {
        const auto separator = name.find('.');
        const auto label = name.substr(0, separator);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
            !std::ranges::all_of(label, [](char value) {
                return letter(value) || decimal(value) || value == '-';
            })) {
            return false;
        }
        looksNumeric &= integerAddressPart(label);
        if (separator == std::string_view::npos) {
            break;
        }
        name.remove_prefix(separator + 1);
    }

    // Reject legacy numeric spellings that different URL parsers could dial differently.
    return !looksNumeric;
}

std::optional<ProxyProtocol> parseProtocol(std::string_view scheme) noexcept
{
    for (const auto& [name, protocol] : protocols) {
        if (std::ranges::equal(scheme, std::string_view(name), {}, asciiLower)) {
            return protocol;
        }
    }
    return std::nullopt;
}

bool isCanonicalIpv4(const std::string& text) noexcept
{
    in_addr binary{};
    std::array<char, INET_ADDRSTRLEN> normalized{};
    return inet_pton(AF_INET, text.c_str(), &binary) == 1 &&
           inet_ntop(AF_INET, &binary, normalized.data(), normalized.size()) && text == normalized.data();
}

bool validIpv6Literal(std::string_view text)
{
    const auto lastColon = text.rfind(':');
    const auto compression = text.find("::");
    if (lastColon == std::string_view::npos ||
        (compression != std::string_view::npos && text.find("::", compression + 1) != std::string_view::npos)) {
        return false;
    }
    const auto tail = text.substr(lastColon + 1);
    if (tail.find('.') != std::string_view::npos) {
        if (!isCanonicalIpv4(std::string(tail))) {
            return false;
        }
        text = text.substr(0, lastColon);
    }
    // Apply the same lexical limits before delegating group count and compression to the OS.
    for (const auto digits : text | std::views::split(':')) {
        if (digits.size() > 4 || !std::ranges::all_of(digits, [](char value) {
                return decimal(value) || (value >= 'a' && value <= 'f');
            })) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> normalizeHost(std::string_view host, bool ipv6)
{
    if (host.empty() || host.size() > 254 || host.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    std::string text(host);
    if (ipv6) {
        std::ranges::transform(text, text.begin(), asciiLower);
        if (!validIpv6Literal(text)) {
            return std::nullopt;
        }
        in6_addr binary{};
        std::array<char, INET6_ADDRSTRLEN> normalized{};
        if (inet_pton(AF_INET6, text.c_str(), &binary) != 1 ||
            !inet_ntop(AF_INET6, &binary, normalized.data(), normalized.size())) {
            return std::nullopt;
        }
        text.assign(normalized.data());
        return text;
    }

    if (isCanonicalIpv4(text)) {
        return text;
    }

    std::ranges::transform(text, text.begin(), asciiLower);
    return validDnsName(text) ? std::optional(std::move(text)) : std::nullopt;
}

} // namespace

ProxyEndpoint::ProxyEndpoint(ProxyProtocol protocol,
                             std::string host,
                             std::uint16_t port,
                             std::optional<CredentialId> credential)
    : mProtocol(protocol), mHost(std::move(host)), mPort(port), mCredential(credential)
{
}

ProxyEndpoint::ProxyEndpoint(ProxyEndpoint&& other) noexcept
    : mProtocol(other.mProtocol),
      mHost(std::move(other.mHost)),
      mPort(std::exchange(other.mPort, std::uint16_t{})),
      mCredential(other.mCredential)
{
}

ProxyEndpoint& ProxyEndpoint::operator=(ProxyEndpoint&& other) noexcept
{
    if (this != &other) {
        mProtocol = other.mProtocol;
        mHost = std::move(other.mHost);
        mPort = std::exchange(other.mPort, std::uint16_t{});
        mCredential = other.mCredential;
    }
    return *this;
}

std::string ProxyEndpoint::uri() const
{
    if (mPort == 0) {
        return {};
    }
    const auto scheme = std::ranges::find_if(protocols, [this](const auto& entry) {
        return entry.second == mProtocol;
    });
    const bool ipv6 = mHost.find(':') != std::string::npos;
    auto address = std::string(scheme->first).append("://");
    if (ipv6) {
        address.append("[").append(mHost).append("]");
    } else {
        address.append(mHost);
    }
    return address.append(":").append(std::to_string(mPort));
}

std::optional<ProxyEndpoint> ProxyEndpoint::parse(std::string_view uri,
                                                 std::optional<CredentialId> credential)
{
    constexpr std::size_t maximumUriSize = std::string_view("socks5h://").size() + 254 + 1 + 5;
    if (uri.size() > maximumUriSize || credential == CredentialId{}) {
        return std::nullopt;
    }
    const auto schemeEnd = uri.find("://");
    if (schemeEnd == std::string_view::npos) {
        return std::nullopt;
    }
    const auto protocol = parseProtocol(uri.substr(0, schemeEnd));
    const auto authority = uri.substr(schemeEnd + 3);
    const auto portSeparator = authority.rfind(':');
    if (!protocol || portSeparator == std::string_view::npos) {
        return std::nullopt;
    }

    const auto portText = authority.substr(portSeparator + 1);
    if (portText.size() > 5) {
        return std::nullopt;
    }
    std::uint16_t port = 0;
    const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size() || port == 0) {
        return std::nullopt;
    }

    auto host = authority.substr(0, portSeparator);
    const bool ipv6 = host.starts_with('[') && host.ends_with(']');
    if (ipv6) {
        host.remove_prefix(1);
        host.remove_suffix(1);
    }
    auto normalized = normalizeHost(host, ipv6);
    if (!normalized) {
        return std::nullopt;
    }
    return ProxyEndpoint(*protocol, std::move(*normalized), port, credential);
}

} // namespace mb2::smartproxy
