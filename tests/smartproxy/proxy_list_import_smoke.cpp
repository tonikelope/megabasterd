#include "smartproxy/proxy_list_import.hpp"
#include "smartproxy/proxy_catalog.hpp"
#include "smartproxy/proxy_credentials.hpp"

#include "platform/credential_store_backend.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace mb2::smartproxy;
using mb2::platform::CredentialStatus;

constexpr std::string_view vaultId = "0123456789abcdef0123456789abcdef";
constexpr auto routeId = static_cast<CredentialId>(654);
constexpr char expectedPayload[] = "\x01\x00\x04\x00\x03" "Thisab?";
constexpr auto expectedKey = "proxy:0123456789abcdef0123456789abcdef";

struct FixtureVault {
    CredentialStatus nextStatus = CredentialStatus::locked;
    std::size_t writes = 0;
    bool receivedExpected = true;
    bool catalogMode = false;
    bool interruptWrite = false;
    bool eraseLocked = false;
    std::map<std::string, std::vector<std::byte>> saved;
};

FixtureVault fixtureVault;

void require(bool condition, std::string_view description)
{
    if (!condition) {
        throw std::runtime_error(std::string(description));
    }
}

void acceptsDocumentedFormats()
{
    auto four = parseAuthorizedProxyList(
        "socks4://proxy.test:1080\nsocks4a://proxy.test:1080\n"
        "socks4a://named.test:1234/@dXNlcg==:\nsocks4://wrong.test:1234@dXNlcg==:cGFzcw==\n");
    require(four.records.size() == 2 && four.diagnostics.size() == 2 &&
                four.records.front().preview().protocol == ProxyProtocol::socks4RemoteDns &&
                four.records.back().preview().needsCredentialVault &&
                four.diagnostics.back().issue == ProxyImportIssue::invalidCredential,
            "SOCKS4 aliases, user IDs or password rejection failed");
    auto imported = parseAuthorizedProxyList(
        "\xef\xbb\xbf" "#https://example.test/remote-list.txt\r\n"
        "\r\n"
        "\t127.0.0.1:8080 \r\n"
        "*127.0.0.1:1080\n"
        "socks://[2001:0db8::1]:1081\n"
        "HTTP://proxy.example.test:8081/\n"
        "https://proxy.example.test:8443\n"
        "*SoCkS5://proxy.example.test:1082\n"
        "socks5h://proxy.example.test:1083\n"
        "  # comment\n");
    require(imported.status == ProxyListStatus::parsed && imported.records.size() == 7 &&
                imported.diagnostics.empty(),
            "Documented list formats, comments, or CRLF were parsed incorrectly");
    const auto bare = imported.records[0].preview();
    const auto prefixed = imported.records[1].preview();
    const auto alias = imported.records[2].preview();
    require(bare.line == 3 && bare.protocol == ProxyProtocol::httpConnect && bare.host == "127.0.0.1" &&
                bare.port == 8080 && !bare.needsCredentialVault &&
                prefixed.protocol == ProxyProtocol::socks5RemoteDns &&
                alias.protocol == ProxyProtocol::socks5RemoteDns && alias.host == "2001:db8::1",
            "Legacy authorities, line positions or SOCKS mode were not preserved");
    auto plain = std::move(imported.records[3]).takeUnauthenticatedEndpoint();
    require(plain && plain->protocol() == ProxyProtocol::httpConnect && !plain->credential() &&
                imported.records[4].preview().protocol == ProxyProtocol::httpsConnect &&
                imported.records[5].preview().protocol == ProxyProtocol::socks5RemoteDns &&
                imported.records[6].preview().protocol == ProxyProtocol::socks5RemoteDns,
            "Explicit protocol or credential-free endpoint was altered");
    require(!std::move(imported.records[3]).takeUnauthenticatedEndpoint(),
            "A consumed import record produced another endpoint");
}

void credentialVaultHandoff()
{
    auto imported = parseAuthorizedProxyList(
        "http://proxy.example.test:8080@VGhpcw==:YWI/\n"
        "*127.0.0.1:1080@dXNlcg==:cGFzcw==\n"
        "https://proxy.example.test:8443@dXNlcg:cGFzcw\n"
        "127.0.0.1:8081@dXNlcg==:\n"
        "socks5://127.0.0.1:1081@dXNlcjpuYW1l:cGFzcw==\n");
    require(imported.records.size() == 5 && imported.diagnostics.empty(),
            imported.diagnostics.empty()
                ? std::string("Unexpected number of authenticated import records")
                : "Legacy authentication was rejected on line " + std::to_string(imported.diagnostics.front().line));
    require(imported.records.back().preview().protocol == ProxyProtocol::socks5RemoteDns &&
                imported.records.back().preview().needsCredentialVault,
            "SOCKS5 normalization lost authentication");
    auto& authenticated = imported.records.front();
    require(authenticated.preview().needsCredentialVault &&
                !std::move(authenticated).takeUnauthenticatedEndpoint() && fixtureVault.writes == 0,
            "Parser wrote secrets or produced an endpoint before the credential was secured");
    require(authenticated.storeNativeCredential(CredentialId{}, vaultId).status == CredentialStatus::invalidInput &&
                authenticated.storeNativeCredential(routeId, "not-an-id").status == CredentialStatus::invalidInput &&
                fixtureVault.writes == 0,
            "Invalid credential associations reached the vault backend");

    const auto locked = authenticated.storeNativeCredential(routeId, vaultId);
    require(locked.status == CredentialStatus::locked && !locked.endpoint &&
                authenticated.preview().needsCredentialVault && fixtureVault.writes == 1,
            "Vault failure consumed the stage or authorized the endpoint");
    fixtureVault.nextStatus = CredentialStatus::success;
    const auto saved = authenticated.storeNativeCredential(routeId, vaultId);
    require(saved.status == CredentialStatus::success && saved.endpoint && saved.endpoint->credential() == routeId &&
                fixtureVault.writes == 2 && fixtureVault.receivedExpected &&
                !authenticated.preview().needsCredentialVault,
            "Successful handoff did not preserve the exact credential or opaque route identity");
    require(authenticated.storeNativeCredential(routeId, vaultId).status == CredentialStatus::invalidInput &&
                fixtureVault.writes == 2,
            "Consumed staging was written twice");
}

void pastedCredentials()
{
    const auto text = "one.test:1080:This:ab?\nhttps://This:ab?@two.test:443\n"
                      "socks5://[::1]:1080:user:p@ss:word\nsocks4a://four.test:99:user:\n"
                      "five.test:1080@VGhpcw==:YWI/\nplain.test:8000\n"
                      "socks4://bad.test:99:user:pass\nbad.test:80::pass\n";
    auto batch = parseAuthorizedProxyList(text, maxProxyImportRecords,
                                         {.defaultScheme = "socks5h", .inlineCredentials = true});
    require(batch.records.size() == 6 && batch.diagnostics.size() == 2 &&
            batch.records[0].uri() == "socks5h://one.test:1080" &&
            batch.records[1].uri() == "https://two.test:443" &&
            !batch.records.back().preview().needsCredentialVault,
            "Mixed paste lost protocols or accepted invalid credentials");
    for (auto i : {0, 1, 4}) {
        const auto saved = batch.records[i].storeNativeCredential(routeId, vaultId);
        require(saved.endpoint && fixtureVault.receivedExpected, "Pasted vault bytes differ");
    }
    require(batch.records[2].preview().needsCredentialVault && batch.records[3].preview().needsCredentialVault,
            "SOCKS paste lost credentials");
    const auto tricky = parseAuthorizedProxyList(
        "http://user:pass@one.test:81/\nuser:123:pass@two.test:82\n"
        "three.test:80:name:pass@four.test:99\n", maxProxyImportRecords, {.inlineCredentials = true});
    require(tricky.records.size() == 1 && tricky.records.front().uri() == "http://one.test:81" &&
            tricky.diagnostics.size() == 2, "Ambiguous credential changed the destination");
    require(parseAuthorizedProxyList(text).records.size() == 2, "Plain credentials accepted outside paste");
}

void rejectsMalformedOrAmbiguousRecords()
{
    const auto imported = parseAuthorizedProxyList(
        "http://name:1234@127.0.0.1:8080\n"
        "user@pass@127.0.0.1:8080\n"
        "proxy.example.test:80@dXNl:1234\n"
        "http://proxy.example.test:80/private\n"
        "*http://proxy.example.test:80\n"
        "socks4a://proxy.example.test:90/path\n"
        "proxy.example.test:80@dXNlcg==:???\n"
        "proxy.example.test:80@dXNlch==:cGFzcw==\n"
        "proxy.example.test:80@dXNlcjpuYW1l:cGFzcw==\n"
        "proxy.example.test:80@dXNlcg==:cGFzcwAN\n"
        "socks5h://proxy.example.test:1080@dXNlcg==:\n"
        "proxy.example.test:80@\n"
        "proxy.example.test:80@dXNlcg==:cGFzcw==garbage\n"
        "proxy.example.test:80@VGhpcw==:c2Vj/cmV0\n");
    constexpr ProxyImportIssue orderedIssues[]{
        ProxyImportIssue::ambiguousCredential, ProxyImportIssue::ambiguousCredential,
        ProxyImportIssue::ambiguousCredential, ProxyImportIssue::invalidEndpoint,
        ProxyImportIssue::invalidEndpoint, ProxyImportIssue::invalidEndpoint,
        ProxyImportIssue::invalidCredential, ProxyImportIssue::invalidCredential,
        ProxyImportIssue::invalidCredential, ProxyImportIssue::invalidCredential,
        ProxyImportIssue::invalidCredential, ProxyImportIssue::invalidCredential,
        ProxyImportIssue::invalidCredential, ProxyImportIssue::invalidCredential,
    };
    require(imported.records.empty() && imported.diagnostics.size() == std::size(orderedIssues),
            "Malformed or ambiguous lines were accepted");
    for (std::size_t offset = 0; offset < std::size(orderedIssues); ++offset) {
        require(imported.diagnostics[offset].line == offset + 1 &&
                    imported.diagnostics[offset].issue == orderedIssues[offset],
                "Diagnostic disclosed unexpected classification or line source");
    }

    std::string tooLongSocksName;
    for (int count = 0; count < 85; ++count) {
        tooLongSocksName += "QUFB";
    }
    tooLongSocksName += "QQ";
    const auto socks = parseAuthorizedProxyList("*proxy.example.test:1080@" + tooLongSocksName + ":cGFzcw==");
    require(socks.records.empty() && socks.diagnostics.size() == 1 &&
                socks.diagnostics.front().issue == ProxyImportIssue::invalidCredential,
            "Oversized SOCKS5 authentication component was accepted");

    const auto http = parseAuthorizedProxyList("proxy.example.test:80@dXNlcg==:" + std::string(3500, 'Q'));
    require(http.records.empty() && http.diagnostics.size() == 1 &&
                http.diagnostics.front().issue == ProxyImportIssue::invalidCredential,
            "Oversized native vault credential was accepted");
}

void enforcesBatchBounds()
{
    const auto lines = parseAuthorizedProxyList(std::string(maxProxyImportLineBytes + 1, 'a') +
                                                 "\n127.0.0.1:8080\nHTTP://127.0.0.1:8080\n", 1);
    require(lines.records.size() == 1 && lines.diagnostics.size() == 2 &&
                lines.diagnostics[0].issue == ProxyImportIssue::lineTooLong &&
                lines.diagnostics[1].issue == ProxyImportIssue::duplicateEndpoint,
            "Per-line and unique endpoint limits did not preserve subsequent valid records");
    const auto records = parseAuthorizedProxyList("127.0.0.1:8080\n127.0.0.1:8081\n", 1);
    require(records.status == ProxyListStatus::tooManyRecords && records.records.empty(),
            "Record cap returned a partial import");
    const auto giant = parseAuthorizedProxyList(std::string(maxProxyImportBytes + 1, ' '));
    require(giant.status == ProxyListStatus::inputTooLarge && giant.records.empty(),
            "Byte cap returned a partial import");
    const auto tooManyLines = parseAuthorizedProxyList("127.0.0.1:8080\n" + std::string(maxProxyImportLines, '\n'));
    require(tooManyLines.status == ProxyListStatus::tooManyLines && tooManyLines.records.empty(),
            "Physical line cap returned a partial import");
}

void verifyLegacyCatalog(ProxyCatalog& catalog)
{
    // One slash belongs to the URI. The other slash is part of the Base64 payload.
    const auto report = catalog.importAuthorizedList(
        "https://proxy.example.test:8443/@VGhpcw==:YWI/\r\n"
        "* [2001:0db8::1]:9090/@VGhpcw:YWI/\n"
        "SoCkS://proxy.example.test:1080/@VGhpcw==:YWI/\n"
        "socks5h://proxy.example.test:1081/@VGhpcw==:YWI/\n"
        "http://proxy.example.test:8118/@VGhpcw==:YWI/\n"
        "http://proxy.example.test:8118@VGhpcw==:YWI/\n"
        "http://proxy.example.test:8119/path/@VGhpcw==:YWI/\n"
        "http://proxy.example.test:8120//@VGhpcw==:YWI/\n"
        "https://proxy.example.test:8444/@VGhpcw==:YWI/!\n"
        "https://name:1234/@proxy.example.test:8080\n");
    require(report.saved == 5 && report.skipped == 5 && !report.credentialsUnavailable &&
            fixtureVault.saved.size() == 5, "Legacy proxy slash or authentication handling failed");
    for (const auto& entry : catalog.entries()) {
        if (entry.vaultId.empty()) continue;
        const auto loaded = loadProxyCredentials(entry);
        require(loaded.status == ProxyCredentialStatus::loaded && loaded.credentials &&
                loaded.credentials->username() == "This" && loaded.credentials->password() == "ab?" &&
                entry.endpoint.uri().find('@') == std::string::npos, "Malformed legacy catalog credential");
        require(catalog.remove(entry.id) == CatalogRemoval::removed, "Could not retire fixture credential");
    }
    require(fixtureVault.saved.empty(), "Legacy catalog retained credentials after removal");
}

void catalogSurvivesInterruptedCredentialCommit()
{
    namespace fs = std::filesystem;
    struct Scratch {
        fs::path directory;
        ~Scratch()
        {
            std::error_code error;
            fs::remove(directory / "authorized.sqlite3", error);
            fs::remove(directory, error);
        }
    } scratch{fs::temp_directory_path() / ("mb2-proxy-catalog-" + std::to_string(std::random_device{}()))};
    require(fs::create_directory(scratch.directory), "Could not create the proxy catalog fixture directory");
    const auto database = scratch.directory / "authorized.sqlite3";
    fixtureVault.catalogMode = true;
    fixtureVault.interruptWrite = true;
    {
        ProxyCatalog catalog(database);
        bool interrupted = false;
        try {
            static_cast<void>(catalog.importAuthorizedList("http://proxy.example.test:8080@VGhpcw==:YWI/\n"
                                                           "socks5h://[2001:0db8::1]:1081\n"));
        } catch (const std::runtime_error&) {
            interrupted = true;
        }
        const auto entries = catalog.entries();
        require(interrupted && entries.size() == 2 && !entries[0].ready && entries[1].ready &&
                    entries[1].endpoint.uri() == "socks5h://[2001:db8::1]:1081",
                "Interrupted vault import did not preserve the pending association and plain route");
    }
    fixtureVault.interruptWrite = false;

    ProxyCatalog reopened(database);
    reopened.recover();
    const auto recovered = reopened.entries();
    require(recovered.size() == 2 && recovered[0].ready && recovered[0].endpoint.credential() ==
                    static_cast<CredentialId>(recovered[0].id) && recovered[1].ready,
            "Catalog recovery did not restore the sealed route under its original identity");
    const auto originalId = recovered[0].id;
    require(fixtureVault.saved.contains("proxy:" + recovered[0].vaultId), "Sealed entry lost its vault association");

    const auto duplicate = reopened.importAuthorizedList("HTTP://PROXY.example.test:8080@VGhpcw==:YWI/\n");
    require(duplicate.saved == 0 && duplicate.skipped == 1 && fixtureVault.saved.size() == 1,
            "Duplicate import replaced an authorized route or its credential");
    std::ifstream contents(database, std::ios::binary);
    const std::string localBytes((std::istreambuf_iterator<char>(contents)), std::istreambuf_iterator<char>());
    require(!localBytes.empty() && localBytes.find("Thisab?") == std::string::npos &&
                localBytes.find("VGhpcw==:YWI/") == std::string::npos,
            "Proxy import leaked encoded or decoded authentication into SQLite");
    contents.close();

    fixtureVault.eraseLocked = true;
    require(reopened.remove(originalId) == CatalogRemoval::cleanupPending && reopened.entries().size() == 1 &&
                fixtureVault.saved.size() == 1,
            "A failed vault removal left an eligible proxy route");
    fixtureVault.eraseLocked = false;
    reopened.recover();
    require(fixtureVault.saved.empty() && reopened.remove(originalId) == CatalogRemoval::notFound,
            "Deferred credential cleanup did not survive reopening");
    require(reopened.importAuthorizedList("proxy.example.test:8080").saved == 1 &&
                reopened.entries().back().id > originalId,
            "New authorizations recycled an old route ID");
    verifyLegacyCatalog(reopened);
}

} // namespace

namespace mb2::platform::detail {

CredentialRead readNativeCredential(const std::string& key)
{
    const auto saved = fixtureVault.saved.find(key);
    if (saved != fixtureVault.saved.end()) {
        return copyNativeCredential(saved->second);
    }
    return {CredentialStatus::notFound};
}

CredentialStatus writeNativeCredential(const std::string& key, std::span<const std::byte> bytes)
{
    ++fixtureVault.writes;
    if (fixtureVault.catalogMode) {
        fixtureVault.saved[key] = {bytes.begin(), bytes.end()};
        if (fixtureVault.interruptWrite) {
            throw std::runtime_error("Synthetic interruption after vault commit");
        }
        return CredentialStatus::success;
    }
    const auto payload = std::as_bytes(std::span(expectedPayload, sizeof(expectedPayload) - 1));
    fixtureVault.receivedExpected &= key == expectedKey && std::ranges::equal(bytes, payload);
    return fixtureVault.nextStatus;
}

CredentialStatus eraseNativeCredential(const std::string& key)
{
    if (fixtureVault.eraseLocked) {
        return CredentialStatus::locked;
    }
    return fixtureVault.saved.erase(key) ? CredentialStatus::success : CredentialStatus::notFound;
}

} // namespace mb2::platform::detail

int main()
{
    try {
        acceptsDocumentedFormats();
        credentialVaultHandoff();
        pastedCredentials();
        rejectsMalformedOrAmbiguousRecords();
        enforcesBatchBounds();
        catalogSurvivesInterruptedCredentialCommit();
        std::cout << "SmartProxy list import passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
