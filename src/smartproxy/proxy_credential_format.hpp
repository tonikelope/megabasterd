#pragma once

#include "smartproxy/proxy_endpoint.hpp"

#include <algorithm>
#include <cstddef>
#include <span>

namespace mb2::smartproxy::detail {

inline constexpr std::byte credentialVersion{1};
inline constexpr std::size_t credentialUsernameLengthOffset = 1;
inline constexpr std::size_t credentialPasswordLengthOffset = 3;
inline constexpr std::size_t credentialHeaderSize = 5;
inline constexpr std::size_t maxSocksCredentialFieldSize = 255;

constexpr bool isSocksProtocol(ProxyProtocol protocol) noexcept {
    return protocol == ProxyProtocol::socks4RemoteDns || protocol == ProxyProtocol::socks5 ||
           protocol == ProxyProtocol::socks5RemoteDns;
}

// SOCKS4 carries a USERID but has no password field. Never silently ignore
// a configured password, including when restoring a saved catalog.
constexpr bool validSocksFields(ProxyProtocol protocol, std::size_t user, std::size_t password) noexcept {
    if (!isSocksProtocol(protocol)) return true;
    if (!user || user > maxSocksCredentialFieldSize) return false;
    return protocol == ProxyProtocol::socks4RemoteDns ? password == 0
                                                      : password > 0 && password <= maxSocksCredentialFieldSize;
}

// V1 stores each byte count in two big-endian bytes. Callers provide a complete header.
constexpr std::size_t readCredentialLength(std::span<const std::byte> header,
                                           std::size_t offset) noexcept {
    return (std::to_integer<std::size_t>(header[offset]) << 8) |
           std::to_integer<std::size_t>(header[offset + 1]);
}

constexpr void writeCredentialLength(std::span<std::byte> header, std::size_t offset,
                                     std::size_t length) noexcept {
    header[offset] = static_cast<std::byte>(length >> 8);
    header[offset + 1] = static_cast<std::byte>(length & 0xff);
}

inline bool validCredentialText(std::span<const std::byte> bytes, bool allowColon) noexcept {
    return std::ranges::all_of(bytes, [allowColon](std::byte byte) {
        const auto ch = std::to_integer<unsigned int>(byte);
        return ch >= 32 && ch != 127 && (allowColon || ch != ':');
    });
}

} // namespace mb2::smartproxy::detail
