#include "smartproxy/proxy_catalog.hpp"
#include "persistence/sqlite_support.hpp"

#include <sodium/core.h>
#include <sodium/randombytes.h>
#include <sodium/utils.h>

#include <algorithm>
#include <array>
#include <unordered_map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace mb2::smartproxy {
namespace {

namespace sql = persistence::sqlite;
using platform::CredentialStatus;

std::string newVaultId()
{
    static const int initialized = sodium_init();
    if (initialized < 0) {
        throw std::runtime_error("Could not initialize the proxy credential ID generator");
    }
    std::array<unsigned char, 16> random{};
    std::array<char, 33> hex{};
    randombytes_buf(random.data(), random.size());
    sodium_bin2hex(hex.data(), hex.size(), random.data(), random.size());
    return hex.data();
}

platform::CredentialId credential(std::string_view vaultId)
{
    return {platform::CredentialKind::proxyCredential, vaultId};
}

std::string vaultIdOf(sqlite3_stmt* statement, int column)
{
    return sqlite3_column_type(statement, column) == SQLITE_NULL ? std::string{} : sql::readText(statement, column);
}

void update(sqlite3* database, const char* command, std::int64_t id)
{
    auto row = sql::prepare(database, command);
    sql::bindInteger(row.get(), 1, id);
    const auto result = sqlite3_step(row.get());
    if (result != SQLITE_DONE) {
        sql::fail("Update authorized proxy entry", result);
    }
}

void markReady(sqlite3* database, std::int64_t id)
{
    update(database, "UPDATE proxies SET state = 1 WHERE id = ?1 AND state = 0;", id);
}

void markRetired(sqlite3* database, std::int64_t id)
{
    update(database, "UPDATE proxies SET state = 2 WHERE id = ?1 AND state != 2;", id);
}

bool cleanRetired(sqlite3* database, std::int64_t id, std::string_view vaultId)
{
    if (!vaultId.empty()) {
        const auto result = platform::eraseCredential(credential(vaultId));
        if (result != CredentialStatus::success && result != CredentialStatus::notFound) {
            return false;
        }
    }
    update(database, "DELETE FROM proxies WHERE id = ?1 AND state = 2;", id);
    return true;
}

struct PendingCredential {
    std::int64_t id;
    std::size_t record;
    std::string vaultId;
    std::optional<CredentialStatus> status;
};

} // namespace

class ProxyCatalog::Database {
public:
    explicit Database(const std::filesystem::path& path) : database(sql::open(path))
    {
        sql::Transaction initial(database.get());
        const auto version = sql::schemaVersion(database.get());
        if (version == 0) {
            sql::execute(database.get(), R"sql(
                CREATE TABLE proxies (
                    id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id > 0),
                    uri TEXT UNIQUE NOT NULL,
                    vault_id TEXT UNIQUE CHECK(vault_id IS NULL OR
                        (length(vault_id) = 32 AND vault_id NOT GLOB '*[^0-9a-f]*')),
                    state INTEGER NOT NULL CHECK(state IN (0, 1, 2)),
                    CHECK(state != 0 OR vault_id IS NOT NULL)
                ) STRICT;
                PRAGMA user_version = 1;
            )sql");
        } else if (version != 1) {
            throw std::runtime_error("Unsupported proxy database schema version");
        }
        sql::execute(database.get(), R"sql(
            CREATE TABLE IF NOT EXISTS proxy_test_failure (endpoint TEXT PRIMARY KEY, blocked INTEGER) STRICT;
            CREATE TABLE IF NOT EXISTS proxy_auth_hold (endpoint TEXT PRIMARY KEY, suspended INTEGER) STRICT;
            CREATE TABLE IF NOT EXISTS proxy_quota (endpoint TEXT PRIMARY KEY, deadline INTEGER) STRICT;
            CREATE TABLE IF NOT EXISTS proxy_ranking (
                endpoint TEXT PRIMARY KEY, success INTEGER, failures INTEGER, auth INTEGER,
                service INTEGER, rate_limits INTEGER, quotas INTEGER, elapsed INTEGER,
                recent INTEGER, observations INTEGER, speed INTEGER, measured INTEGER, blocked INTEGER
            ) STRICT;
            -- Old local-DNS entries were never eligible for routing. Keep the
            -- working identity and its ranking when both spellings existed.
            DELETE FROM proxies WHERE uri GLOB 'socks5://*' AND vault_id IS NULL
                AND EXISTS (SELECT 1 FROM proxies AS canonical WHERE canonical.state=1
                    AND canonical.uri='socks5h://' || substr(proxies.uri,10));
            UPDATE OR IGNORE proxies SET uri='socks5h://' || substr(uri,10)
                WHERE uri GLOB 'socks5://*' AND state<>2;
        )sql");
        initial.commit();
    }

    sql::Connection database;
};

ProxyCatalog::ProxyCatalog(const std::filesystem::path& path) : database_(std::make_unique<Database>(path)) {}
ProxyCatalog::~ProxyCatalog() = default;

namespace {
using WallClock = std::chrono::system_clock;
using Millis = std::chrono::milliseconds;
std::string rankingKey(const CatalogEntry& entry)
{
    // Remote IDs can change when a feed is reordered. A local credential
    // replacement must not inherit the previous identity's history.
    return entry.vaultId + "|" + entry.endpoint.uri();
}
} // namespace

void ProxyCatalog::saveRanking(const std::vector<CatalogEntry>& entries)
{
    auto* db = database_->database.get();
    sql::Transaction transaction(db);
    sql::execute(db, "DELETE FROM proxy_ranking; DELETE FROM proxy_quota; DELETE FROM proxy_auth_hold; DELETE FROM proxy_test_failure;");
    auto failed = sql::prepare(db, "INSERT INTO proxy_test_failure VALUES(?,?)");
    auto auth = sql::prepare(db, "INSERT INTO proxy_auth_hold VALUES(?,?)");
    auto quota = sql::prepare(db, "INSERT INTO proxy_quota VALUES(?,?)");
    auto insert = sql::prepare(db, "INSERT INTO proxy_ranking VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
    const auto now = RoutePolicy::Clock::now();
    const auto wall = std::chrono::duration_cast<Millis>(WallClock::now().time_since_epoch()).count();
    for (const auto& entry : entries) {
        if (!entry.statistics || !entry.supportsRouting()) continue;
        const auto s = entry.statistics->sample();
        if (!s.success && !s.proxyErrors && !s.serviceErrors && !s.testFailed && s.blockedUntil <= now) continue;
        const auto speed = s.bytesPerSecond && now - s.measuredAt < RouteStatistics::speedLifetime;
        auto* stmt = insert.get();
        sql::check(sqlite3_reset(stmt), "Reset proxy statistics statement");
        sql::bindText(stmt, 1, rankingKey(entry));
        sql::bindInteger(stmt, 2, s.success);
        sql::bindInteger(stmt, 3, s.proxyErrors);
        sql::bindInteger(stmt, 4, s.authenticationErrors);
        sql::bindInteger(stmt, 5, s.serviceErrors);
        sql::bindInteger(stmt, 6, s.rateLimits);
        sql::bindInteger(stmt, 7, s.quotaLimits);
        sql::bindInteger(stmt, 8, s.elapsedMs);
        sql::bindInteger(stmt, 9, s.recent);
        sql::bindInteger(stmt, 10, s.observations);
        sql::bindInteger(stmt, 11, speed ? s.bytesPerSecond : 0);
        sql::bindInteger(stmt, 12, speed ? wall - std::chrono::duration_cast<Millis>(std::max(now, s.measuredAt) - s.measuredAt).count() : 0);
        if (s.testFailed) {
            sql::check(sqlite3_reset(failed.get()), "Reset proxy test state");
            sql::bindText(failed.get(), 1, rankingKey(entry));
            sql::bindInteger(failed.get(), 2, s.testBlocked ? 1 : 0);
            const auto code = sqlite3_step(failed.get());
            if (code != SQLITE_DONE) sql::fail("Store proxy test state", code);
        }
        if (s.authenticationRejected) {
            sql::check(sqlite3_reset(auth.get()), "Reset proxy authentication state");
            sql::bindText(auth.get(), 1, rankingKey(entry));
            sql::bindInteger(auth.get(), 2, s.suspended() ? 1 : 0);
            const auto code = sqlite3_step(auth.get());
            if (code != SQLITE_DONE) sql::fail("Store proxy authentication state", code);
        }
        const auto deadline = !s.suspended() && s.blockedUntil > now ? wall + std::chrono::ceil<Millis>(s.blockedUntil - now).count() : 0;
        sql::bindInteger(stmt, 13, deadline);
        if (deadline && s.quotaBlocked) {
            sql::check(sqlite3_reset(quota.get()), "Reset proxy quota statement");
            sql::bindText(quota.get(), 1, rankingKey(entry));
            sql::bindInteger(quota.get(), 2, deadline);
            const auto code = sqlite3_step(quota.get());
            if (code != SQLITE_DONE) sql::fail("Store proxy quota", code);
        }
        const auto result = sqlite3_step(stmt);
        if (result != SQLITE_DONE) sql::fail("Store proxy statistics", result);
    }
    transaction.commit();
}

void ProxyCatalog::restoreRanking(std::vector<CatalogEntry>& entries) const
{
    auto query = sql::prepare(database_->database.get(), "SELECT r.*, q.deadline, a.suspended, f.blocked FROM proxy_ranking r LEFT JOIN proxy_test_failure f ON r.endpoint=f.endpoint LEFT JOIN proxy_quota q ON r.endpoint=q.endpoint LEFT JOIN proxy_auth_hold a ON r.endpoint=a.endpoint");
    auto* stmt = query.get();
    int result = sqlite3_step(stmt);
    if (result == SQLITE_DONE) return;
    std::unordered_map<std::string, CatalogEntry*> catalog;
    for (auto& entry : entries)
        if (entry.supportsRouting()) catalog.emplace(rankingKey(entry), &entry);
    const auto now = RoutePolicy::Clock::now();
    const auto wall = std::chrono::duration_cast<Millis>(WallClock::now().time_since_epoch()).count();
    const auto value = [stmt](int col) { return sqlite3_column_int64(stmt, col); };
    for (; result == SQLITE_ROW; result = sqlite3_step(stmt)) {
        const auto it = catalog.find(sql::readText(stmt, 0));
        if (it == catalog.end()) continue;
        bool valid = true;
        for (int i = 1; i <= 12; ++i) valid &= value(i) >= 0;
        if (!valid || value(3) > value(2) || value(5) > value(4) || value(6) > value(4) ||
            value(9) > 16 || value(8) >= (1LL << value(9)) || value(10) > 1000000000000LL) continue;
        RouteStatistics::Sample s;
        s.success = value(1);
        s.proxyErrors = value(2);
        s.authenticationErrors = value(3);
        s.serviceErrors = value(4);
        s.rateLimits = value(5);
        s.quotaLimits = value(6);
        s.elapsedMs = value(7);
        s.recent = static_cast<std::uint16_t>(value(8));
        s.observations = static_cast<unsigned>(value(9));
        if (value(12) > wall && value(12) <= wall + 3600000)
            s.blockedUntil = now + Millis{value(12) - wall};
        s.authenticationRejected = s.authenticationErrors && sqlite3_column_type(stmt, 14) == SQLITE_INTEGER;
        s.testFailed = sqlite3_column_type(stmt, 15) == SQLITE_INTEGER;
        s.testBlocked = s.testFailed && value(15) == 1;
        if (s.testBlocked || (s.authenticationRejected && value(14) == 1)) s.blockedUntil = RoutePolicy::TimePoint::max();
        s.quotaBlocked = !s.suspended() && value(12) > wall && s.blockedUntil > now && value(13) == value(12);
        s.verified = !s.testFailed && (s.recent & 1) && (s.blockedUntil <= now || s.quotaBlocked);
        if (s.verified && value(10) && value(11) <= wall && Millis{wall - value(11)} < RouteStatistics::speedLifetime) {
            s.measuredAt = now - Millis{wall - value(11)};
            s.bytesPerSecond = value(10);
        }
        it->second->statistics = std::make_shared<RouteStatistics>();
        it->second->statistics->restoreRanking(s);
    }
    if (result != SQLITE_DONE) sql::fail("Read proxy statistics", result);
}

std::vector<CatalogEntry> ProxyCatalog::entries() const
{
    auto row = sql::prepare(database_->database.get(), R"sql(
        SELECT id, uri, vault_id, state FROM proxies WHERE state != 2
            AND uri NOT GLOB 'socks5://*' ORDER BY id;
    )sql");
    std::vector<CatalogEntry> result;
    int step;
    while ((step = sqlite3_step(row.get())) == SQLITE_ROW) {
        const auto id = sqlite3_column_int64(row.get(), 0);
        auto vaultId = vaultIdOf(row.get(), 2);
        const auto routeId = vaultId.empty() ? std::nullopt : std::optional(static_cast<CredentialId>(id));
        auto endpoint = ProxyEndpoint::parse(sql::readText(row.get(), 1), routeId);
        if (id <= 0 || !endpoint) {
            throw std::runtime_error("Invalid authorized proxy entry");
        }
        result.push_back({id, std::move(*endpoint), std::move(vaultId), sqlite3_column_int(row.get(), 3) == 1});
    }
    if (step != SQLITE_DONE) {
        sql::fail("Read authorized proxy entries", step);
    }
    return result;
}

CatalogImportResult ProxyCatalog::importAuthorizedList(std::string_view text, core::StopToken stop, ProxyImportOptions options)
{
    auto batch = parseAuthorizedProxyList(text, maxProxyImportRecords, options);
    CatalogImportResult report{.status = batch.status, .skipped = batch.diagnostics.size()};
    if (batch.status != ProxyListStatus::parsed || batch.records.empty() || stop.stop_requested()) {
        return report;
    }

    auto* const db = database_->database.get();
    std::vector<PendingCredential> pending;
    {
        sql::Transaction reserve(db);
        auto count = sql::prepare(db, "SELECT count(*) FROM proxies;");
        const auto counted = sqlite3_step(count.get());
        if (counted != SQLITE_ROW) {
            sql::fail("Count authorized proxy entries", counted);
        }
        auto rows = sqlite3_column_int64(count.get(), 0);
        count.reset();
        auto insert = sql::prepare(db, R"sql(
            INSERT INTO proxies (uri, vault_id, state) VALUES (?1, ?2, ?3)
            ON CONFLICT(uri) DO NOTHING;
        )sql");
        for (std::size_t index = 0; index < batch.records.size() && !stop.stop_requested(); ++index) {
            if (rows >= static_cast<std::int64_t>(maxProxyImportRecords)) {
                report.skipped += batch.records.size() - index;
                break;
            }
            auto& record = batch.records[index];
            sql::bindText(insert.get(), 1, record.uri());
            auto vaultId = record.preview().needsCredentialVault ? newVaultId() : std::string{};
            if (vaultId.empty()) {
                sql::check(sqlite3_bind_null(insert.get(), 2), "Bind credential-free proxy");
            } else {
                sql::bindText(insert.get(), 2, vaultId);
            }
            sql::bindInteger(insert.get(), 3, vaultId.empty() ? 1 : 0);
            const auto step = sqlite3_step(insert.get());
            if (step != SQLITE_DONE) {
                sql::fail("Reserve authorized proxy entry", step);
            }
            if (sqlite3_changes(db) == 0) {
                ++report.skipped;
            } else {
                ++rows;
                if (vaultId.empty()) {
                    ++report.saved;
                } else {
                    pending.push_back({sqlite3_last_insert_rowid(db), index, std::move(vaultId), {}});
                }
            }
            sql::check(sqlite3_reset(insert.get()), "Reset proxy import statement");
        }
        reserve.commit();
    }

    for (auto& item : pending) {
        if (stop.stop_requested()) {
            break;
        }
        item.status = batch.records[item.record].storeNativeCredential(static_cast<CredentialId>(item.id), item.vaultId).status;
    }
    if (!pending.empty()) {
        sql::Transaction finalize(db);
        for (const auto& item : pending) {
            if (item.status == CredentialStatus::success) {
                markReady(db, item.id);
                ++report.saved;
            } else if (item.status) {
                markRetired(db, item.id);
                ++report.credentialsUnavailable;
            } else {
                update(db, "DELETE FROM proxies WHERE id = ?1 AND state = 0;", item.id);
            }
        }
        finalize.commit();
        for (const auto& item : pending) {
            if (stop.stop_requested()) {
                break;
            }
            if (item.status && item.status != CredentialStatus::success) {
                cleanRetired(db, item.id, item.vaultId);
            }
        }
    }
    return report;
}

CatalogRemoval ProxyCatalog::remove(std::int64_t id)
{
    auto* const db = database_->database.get();
    auto row = sql::prepare(db, "SELECT vault_id FROM proxies WHERE id = ?1;");
    sql::bindInteger(row.get(), 1, id);
    const auto step = sqlite3_step(row.get());
    if (step == SQLITE_DONE) {
        return CatalogRemoval::notFound;
    }
    if (step != SQLITE_ROW) {
        sql::fail("Find authorized proxy entry", step);
    }
    const auto vaultId = vaultIdOf(row.get(), 0);
    row.reset();
    {
        sql::Transaction retire(db);
        // Retire any shadowed legacy spelling with the visible entry so it
        // cannot reappear after removal. recover() handles its vault cleanup.
        update(db, R"sql(
            UPDATE proxies SET state=2 WHERE uri=(
                SELECT 'socks5://' || substr(uri,11) FROM proxies
                WHERE id=?1 AND uri GLOB 'socks5h://*'
            );
        )sql", id);
        markRetired(db, id);
        retire.commit();
    }
    return cleanRetired(db, id, vaultId) ? CatalogRemoval::removed : CatalogRemoval::cleanupPending;
}

CatalogRemoval ProxyCatalog::removeAll(core::StopToken stop)
{
    auto* const db = database_->database.get();
    // Retire the entire snapshot before touching credentials. If the vault
    // is locked the next recover() resumes cleanup without restoring rows.
    {
        sql::Transaction retire(db);
        sql::execute(db, "DELETE FROM proxies WHERE vault_id IS NULL; UPDATE proxies SET state=2 WHERE state!=2;");
        retire.commit();
    }
    recover(stop);
    auto pending = sql::prepare(db, "SELECT 1 FROM proxies WHERE state=2 LIMIT 1");
    return sqlite3_step(pending.get()) == SQLITE_DONE ? CatalogRemoval::removed : CatalogRemoval::cleanupPending;
}

void ProxyCatalog::recover(core::StopToken stop)
{
    struct Unfinished {
        std::int64_t id;
        std::string vaultId;
        bool retired;
    };
    auto* const db = database_->database.get();
    auto row = sql::prepare(db, "SELECT id, vault_id, state FROM proxies WHERE state != 1 ORDER BY id;");
    std::vector<Unfinished> unfinished;
    int step;
    while ((step = sqlite3_step(row.get())) == SQLITE_ROW) {
        unfinished.push_back({sqlite3_column_int64(row.get(), 0), vaultIdOf(row.get(), 1), sqlite3_column_int(row.get(), 2) == 2});
    }
    if (step != SQLITE_DONE) {
        sql::fail("Read unfinished proxy entries", step);
    }
    row.reset();
    for (const auto& item : unfinished) {
        if (stop.stop_requested()) {
            break;
        }
        if (item.retired) {
            cleanRetired(db, item.id, item.vaultId);
            continue;
        }
        const auto retrieved = platform::readCredential(credential(item.vaultId));
        if (retrieved.status == CredentialStatus::success) {
            markReady(db, item.id);
        } else if (retrieved.status == CredentialStatus::notFound) {
            update(db, "DELETE FROM proxies WHERE id = ?1 AND state = 0;", item.id);
        }
    }
}

} // namespace mb2::smartproxy
