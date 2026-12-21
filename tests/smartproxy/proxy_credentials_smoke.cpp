#include "smartproxy/proxy_credentials.hpp"

#include "platform/credential_store_backend.hpp"
#include "smartproxy/proxy_catalog.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace mb2::smartproxy;
namespace platform = mb2::platform;

constexpr std::int64_t routeId = 42;
constexpr auto routeCredential = static_cast<CredentialId>(routeId);
constexpr std::string_view vaultId = "0123456789abcdef0123456789abcdef";
constexpr std::string_view nativeKey = "proxy:0123456789abcdef0123456789abcdef";
constexpr std::string_view http = "http://proxy.example.test:8080";
constexpr std::string_view https = "https://proxy.example.test:8443";
constexpr std::string_view socks = "socks5://proxy.example.test:1080";
constexpr std::string_view socksRemoteDns = "socks5h://proxy.example.test:1080";

struct NativeFixture {
    platform::CredentialStatus nextStatus = platform::CredentialStatus::notFound;
    platform::Secret payload;
    std::size_t reads = 0;
    std::size_t writes = 0;
    bool expectedKey = true;
    const std::byte *issuedPayload = nullptr;
};

NativeFixture native;

void require(bool condition, std::string_view failure) {
    if (!condition) {
        throw std::runtime_error(std::string(failure));
    }
}

ProxyEndpoint endpoint(std::string_view uri, std::optional<CredentialId> credential) {
    const auto parsed = ProxyEndpoint::parse(uri, credential);
    require(parsed.has_value(), "Synthetic proxy route was not parsed.");
    return *parsed;
}

CatalogEntry entry(std::string_view uri = http) {
    return {routeId, endpoint(uri, routeCredential), std::string(vaultId), true};
}

void assertStatus(const CatalogEntry &catalog, ProxyCredentialStatus status) {
    const auto result = loadProxyCredentials(catalog);
    require(result.status == status &&
                result.credentials.has_value() == (status == ProxyCredentialStatus::loaded),
            "Proxy credential status or secret lifetime was incorrect.");
}

std::vector<std::byte> payload(std::string_view username, std::string_view password) {
    std::vector<std::byte> bytes{
        std::byte{1},
        static_cast<std::byte>(username.size() >> 8),
        static_cast<std::byte>(username.size() & 0xff),
        static_cast<std::byte>(password.size() >> 8),
        static_cast<std::byte>(password.size() & 0xff),
    };
    const auto userBytes = std::as_bytes(std::span(username));
    const auto passwordBytes = std::as_bytes(std::span(password));
    bytes.insert(bytes.end(), userBytes.begin(), userBytes.end());
    bytes.insert(bytes.end(), passwordBytes.begin(), passwordBytes.end());
    return bytes;
}

void setPayload(std::span<const std::byte> bytes) {
    native.payload = platform::Secret(bytes);
    native.nextStatus = platform::CredentialStatus::success;
}

void checksFeedBinding() {
    std::array<std::byte, 32> key{};
    setPayload(key);
    auto route = entry();
    auto feed = std::make_shared<FeedCredential>();
    feed->keyId = vaultId;
    feed->source = "https://lists.example.test/a";
    feed->ciphertext = sealFeedCredential(platform::Secret(payload("feed-user", "secret:p@ss")),
                                          native.payload, feed->source, http);
    route.feedCredential = feed;
    route.vaultId = "feed:test";
    const auto loaded = loadProxyCredentials(route);
    require(loaded.credentials && loaded.credentials->username() == "feed-user" &&
            loaded.credentials->password() == "secret:p@ss", "Feed vault round trip failed");
    route.endpoint = endpoint(https, routeCredential);
    assertStatus(route, ProxyCredentialStatus::invalid);
    route.endpoint = endpoint(http, routeCredential);
    feed->source.back() = 'b';
    assertStatus(route, ProxyCredentialStatus::invalid);
    feed->source.back() = 'a';
    feed->ciphertext.back() ^= 1;
    assertStatus(route, ProxyCredentialStatus::invalid);
    native.nextStatus = platform::CredentialStatus::locked;
    assertStatus(route, ProxyCredentialStatus::locked);
    native.nextStatus = platform::CredentialStatus::notFound;
    assertStatus(route, ProxyCredentialStatus::missing);
}

void validatesCatalogBeforeVault() {
    const auto noCredential = CatalogEntry{routeId, endpoint(http, {}), {}, true};
    const auto initialReads = native.reads;
    assertStatus(noCredential, ProxyCredentialStatus::notRequired);

    auto invalidEntry = entry();
    invalidEntry.ready = false;
    assertStatus(invalidEntry, ProxyCredentialStatus::notReady);
    invalidEntry.ready = true;
    invalidEntry.vaultId.clear();
    assertStatus(invalidEntry, ProxyCredentialStatus::invalid);
    invalidEntry = noCredential;
    invalidEntry.vaultId = vaultId;
    assertStatus(invalidEntry, ProxyCredentialStatus::invalid);
    invalidEntry = entry();
    invalidEntry.id = routeId + 1;
    assertStatus(invalidEntry, ProxyCredentialStatus::invalid);
    invalidEntry.id = 0;
    assertStatus(invalidEntry, ProxyCredentialStatus::invalid);
    invalidEntry = entry();
    invalidEntry.vaultId = "invalid-opaque-vault-id";
    assertStatus(invalidEntry, ProxyCredentialStatus::invalid);
    require(native.reads == initialReads, "An incomplete catalog row reached the native vault.");
}

void preservesVaultFailureStates() {
    constexpr std::array statuses{
        std::pair{platform::CredentialStatus::notFound, ProxyCredentialStatus::missing},
        std::pair{platform::CredentialStatus::locked, ProxyCredentialStatus::locked},
        std::pair{platform::CredentialStatus::accessDenied, ProxyCredentialStatus::accessDenied},
        std::pair{platform::CredentialStatus::unavailable, ProxyCredentialStatus::unavailable},
        std::pair{platform::CredentialStatus::invalidInput, ProxyCredentialStatus::invalid},
    };
    for (const auto &[vault, loader] : statuses) {
        native.nextStatus = vault;
        assertStatus(entry(), loader);
    }
    require(native.expectedKey, "The loader used a key outside the proxy credential namespace.");
}

void roundTripsImporterWithoutCopyingPlaintext() {
    static_assert(!std::is_copy_constructible_v<ProxyCredentials>);
    static_assert(!std::is_copy_assignable_v<ProxyCredentials>);

    auto imported = parseAuthorizedProxyList("http://proxy.example.test:8080@dXNlcg==:cGFzcw==\n");
    require(imported.records.size() == 1, "Synthetic authenticated import was rejected.");
    auto stored = imported.records.front().storeNativeCredential(routeCredential, vaultId);
    require(stored.status == platform::CredentialStatus::success && stored.endpoint &&
                native.writes == 1,
            "Synthetic authenticated import failed to store its payload.");
    auto loaded =
        loadProxyCredentials({routeId, std::move(*stored.endpoint), std::string(vaultId), true});
    require(loaded.status == ProxyCredentialStatus::loaded && loaded.credentials &&
                native.issuedPayload,
            "The loader did not accept the importer payload.");
    const auto *base = reinterpret_cast<const char *>(native.issuedPayload);
    auto &result = *loaded.credentials;
    require(result.username() == "user" && result.password() == "pass" &&
                result.username().data() == base + 5 && result.password().data() == base + 9,
            "Credential fields did not borrow the native zeroizing payload.");

    auto moved = std::move(result);
    require(moved.username() == "user" && result.username().empty() && result.password().empty(),
            "A moved-from result retained a plaintext view.");
    result = std::move(moved);
    require(result.password() == "pass" && moved.username().empty(),
            "Credential move assignment did not transfer sole ownership.");
}

void enforcesProtocolBounds() {
    constexpr auto four = "socks4a://proxy.example.test:1080";
    setPayload(payload("user", ""));
    assertStatus(entry(four), ProxyCredentialStatus::loaded);
    setPayload(payload("user", "ignored"));
    assertStatus(entry(four), ProxyCredentialStatus::invalid);
    setPayload(payload(std::string(256, 'u'), ""));
    assertStatus(entry(four), ProxyCredentialStatus::invalid);
    setPayload(payload("raw\xC3\xA9", ""));
    assertStatus(entry(), ProxyCredentialStatus::loaded);
    assertStatus(entry(https), ProxyCredentialStatus::loaded);
    assertStatus(entry(socks), ProxyCredentialStatus::invalid);

    const auto largePassword = std::string(platform::maxCredentialBytes - 6, 'p');
    setPayload(payload("u", largePassword));
    auto largestHttp = loadProxyCredentials(entry());
    require(largestHttp.credentials &&
                largestHttp.credentials->password().size() == largePassword.size(),
            "The maximum valid vault payload was rejected.");
    assertStatus(entry(socks), ProxyCredentialStatus::invalid);
    setPayload(payload("u", largePassword + 'p'));
    assertStatus(entry(), ProxyCredentialStatus::invalid);

    setPayload(payload(std::string(255, 'u'), std::string(255, 'p')));
    assertStatus(entry(socks), ProxyCredentialStatus::loaded);
    assertStatus(entry(socksRemoteDns), ProxyCredentialStatus::loaded);
    setPayload(payload(std::string(256, 'u'), "p"));
    assertStatus(entry(socks), ProxyCredentialStatus::invalid);
    setPayload(payload("u", std::string(256, 'p')));
    assertStatus(entry(socksRemoteDns), ProxyCredentialStatus::invalid);

    setPayload(payload("user:name", "pa:ss"));
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    assertStatus(entry(https), ProxyCredentialStatus::invalid);
    assertStatus(entry(socks), ProxyCredentialStatus::loaded);
    assertStatus(entry(socksRemoteDns), ProxyCredentialStatus::loaded);
}

void rejectsMalformedPayloads() {
    auto valid = payload("user", "pass");
    for (std::size_t length = 0; length < valid.size(); ++length) {
        setPayload(std::span(valid).first(length));
        assertStatus(entry(), ProxyCredentialStatus::invalid);
    }

    auto malformed = valid;
    malformed.push_back(std::byte{0});
    setPayload(malformed);
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    malformed = valid;
    malformed[0] = std::byte{2};
    setPayload(malformed);
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    malformed = valid;
    malformed[1] = std::byte{0xff};
    malformed[2] = std::byte{0xff};
    setPayload(malformed);
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    malformed = valid;
    malformed[3] = std::byte{0xff};
    malformed[4] = std::byte{0xff};
    setPayload(malformed);
    assertStatus(entry(), ProxyCredentialStatus::invalid);

    setPayload(payload("", "p"));
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    setPayload(payload(std::string_view("u\0", 2), "p"));
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    assertStatus(entry(socks), ProxyCredentialStatus::invalid);
    setPayload(payload("u", "p\r\n"));
    assertStatus(entry(), ProxyCredentialStatus::invalid);
    setPayload(payload("u", "p\x7f"));
    assertStatus(entry(socks), ProxyCredentialStatus::invalid);
}

} // namespace

namespace mb2::platform::detail {

CredentialRead readNativeCredential(const std::string &key) {
    ++native.reads;
    native.expectedKey &= key == nativeKey;
    native.issuedPayload = nullptr;
    if (native.nextStatus != CredentialStatus::success) {
        return {native.nextStatus};
    }
    CredentialRead copy{CredentialStatus::success, Secret(native.payload.bytes())};
    native.issuedPayload = copy.secret.bytes().data();
    return copy;
}

CredentialStatus writeNativeCredential(const std::string &key, std::span<const std::byte> bytes) {
    ++native.writes;
    native.expectedKey &= key == nativeKey;
    setPayload(bytes);
    return CredentialStatus::success;
}

CredentialStatus eraseNativeCredential(const std::string &) {
    return CredentialStatus::unavailable;
}

} // namespace mb2::platform::detail

int main() {
    try {
        validatesCatalogBeforeVault();
        preservesVaultFailureStates();
        roundTripsImporterWithoutCopyingPlaintext();
        enforcesProtocolBounds();
        rejectsMalformedPayloads();
        checksFeedBinding();
        require(native.expectedKey, "Unexpected credential lookup namespace.");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
