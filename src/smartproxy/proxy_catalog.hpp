#pragma once

#include "core/cancellation.hpp"
#include "smartproxy/proxy_list_import.hpp"

#include "smartproxy/route_statistics.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mb2::smartproxy {

// Encrypted feed data travels with its immutable route, never as URL userinfo.
struct FeedCredential {
    std::string keyId;
    std::string source;
    std::string ciphertext;
};

struct CatalogEntry {
    std::int64_t id;
    ProxyEndpoint endpoint;
    std::string vaultId;
    bool ready;
    // Live statistics shared across immutable catalog snapshots.
    std::shared_ptr<RouteStatistics> statistics{};

    std::shared_ptr<const FeedCredential> feedCredential{};

    [[nodiscard]] bool supportsRouting() const noexcept {
        return ready && endpoint.protocol() != ProxyProtocol::socks5;
    }
};

struct CatalogImportResult {
    ProxyListStatus status;
    std::size_t saved = 0;
    std::size_t skipped = 0;
    std::size_t credentialsUnavailable = 0;
};

enum class CatalogRemoval { removed, cleanupPending, notFound };

// App-owned metadata. Use one live profile owner around calls that touch the native vault.
class ProxyCatalog {
public:
    explicit ProxyCatalog(const std::filesystem::path& path);
    ~ProxyCatalog();
    ProxyCatalog(const ProxyCatalog&) = delete;
    ProxyCatalog& operator=(const ProxyCatalog&) = delete;

    [[nodiscard]] std::vector<CatalogEntry> entries() const;
    CatalogImportResult importAuthorizedList(std::string_view text, core::StopToken stop = {}, ProxyImportOptions options = {});
    CatalogRemoval remove(std::int64_t id);
    CatalogRemoval removeAll(core::StopToken stop);
    void recover(core::StopToken stop = {});
    void restoreRanking(std::vector<CatalogEntry>& entries) const;
    void saveRanking(const std::vector<CatalogEntry>& entries);

private:
    class Database;
    std::unique_ptr<Database> database_;
};

} // namespace mb2::smartproxy
