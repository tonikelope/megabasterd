#pragma once

#include "persistence/sqlite_support.hpp"

#include <optional>

namespace mb2::persistence::sqlite {

// All three stores use a data BLOB. Keep one row per table so checking a
// storage budget does not scan encrypted records. Only fixed schema names
// are used here. Join an existing upgrade transaction when available.
enum class BlobTable { reports, retries, jobs };

inline void ensureBlobUsage(sqlite3* db, BlobTable table)
{
    const std::string name = table == BlobTable::reports ? "upload_report" :
                             table == BlobTable::retries ? "upload_retry" : "jobs";
    execute(db, "CREATE TABLE IF NOT EXISTS blob_usage (name TEXT PRIMARY KEY, "
                "items INTEGER NOT NULL CHECK(items>=0), bytes INTEGER NOT NULL CHECK(bytes>=0)) "
                "STRICT, WITHOUT ROWID");
    auto current = prepare(db, "SELECT 1 FROM blob_usage WHERE name=?");
    bindText(current.get(), 1, name);
    const int rc = sqlite3_step(current.get());
    if (rc == SQLITE_ROW) return;
    if (rc != SQLITE_DONE) fail("Read usage summary", rc);

    // Already initialized journals can be opened by readers without a write lock.
    // Rebuild under the lock if two openers saw a missing row concurrently.
    std::optional<Transaction> upgrade;
    if (sqlite3_get_autocommit(db)) upgrade.emplace(db);
    // One initial scan for pre-existing profiles. SQLite also runs these
    // updates on cascaded deletes and rolls them back with the original write.
    const std::string where = " WHERE name='" + name + "'; END;";
    const std::string trigger = "CREATE TRIGGER IF NOT EXISTS usage_" + name;
    const auto init = "INSERT OR REPLACE INTO blob_usage SELECT '" + name + "',count(*),coalesce(sum(length(data)),0) FROM " + name + ";"
        + trigger + "_insert AFTER INSERT ON " + name +
        " BEGIN UPDATE blob_usage SET items=items+1,bytes=bytes+length(NEW.data)" + where
        + trigger + "_delete AFTER DELETE ON " + name +
        " BEGIN UPDATE blob_usage SET items=items-1,bytes=bytes-length(OLD.data)" + where
        + trigger + "_update AFTER UPDATE OF data ON " + name +
        " BEGIN UPDATE blob_usage SET bytes=bytes-length(OLD.data)+length(NEW.data)" + where;
    execute(db, init.c_str());
    if (upgrade) upgrade->commit();
}

} // namespace mb2::persistence::sqlite
