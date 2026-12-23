#pragma once

#include "persistence/sqlite_support.hpp"
#include <span>

namespace mb2::persistence::sqlite {

// Block rows belong to their parent transaction. The encrypted descriptor
// is written last. A failed parent insert cannot leave orphan blocks.
class ManifestBlocks {
public:
    enum class Store { jobs, drafts, retries };
    static void ensure(sqlite3* db, Store store)
    {
        const auto sql = "CREATE TABLE IF NOT EXISTS " + table(store) +
            "(owner TEXT NOT NULL REFERENCES " +
            (store == Store::jobs ? "jobs(id)" : store == Store::drafts ? "pending_cuts(id)" : "upload_retry(transfer_id)") +
            " ON DELETE CASCADE DEFERRABLE INITIALLY DEFERRED,"
            " member INTEGER NOT NULL CHECK(member>=0), ordinal INTEGER NOT NULL CHECK(ordinal>=0),"
            " data BLOB NOT NULL, PRIMARY KEY(owner,member,ordinal)) STRICT, WITHOUT ROWID";
        execute(db, sql.c_str());
    }

    ManifestBlocks(sqlite3* db, Store store, std::string_view owner, std::int64_t member = 0)
        : db_(db), store_(store), owner_(owner), member_(member) {}

    void erase()
    {
        auto stmt = prepare(db_, ("DELETE FROM " + table(store_) + " WHERE owner=? AND member=?").c_str());
        bind(stmt.get());
        const int rc = sqlite3_step(stmt.get());
        if (rc != SQLITE_DONE) fail("Clear manifest blocks", rc);
    }

    void append(std::span<const unsigned char> data)
    {
        if (!output_) {
            output_ = prepare(db_, ("INSERT INTO " + table(store_) + "(owner,member,ordinal,data) VALUES(?,?,?,?)").c_str());
            bind(output_.get());
        }
        check(sqlite3_bind_int64(output_.get(), 3, next_++), "Bind block number");
        check(sqlite3_bind_blob64(output_.get(), 4, data.data(), data.size(), SQLITE_TRANSIENT), "Bind block");
        const int rc = sqlite3_step(output_.get());
        if (rc != SQLITE_DONE) fail("Save manifest block", rc);
        check(sqlite3_reset(output_.get()), "Reset block insert");
    }

    std::span<const unsigned char> read(std::size_t expected)
    {
        if (!input_) {
            input_ = prepare(db_, ("SELECT ordinal,data FROM " + table(store_) +
                " WHERE owner=? AND member=? ORDER BY ordinal").c_str());
            bind(input_.get());
        }
        if (sqlite3_step(input_.get()) != SQLITE_ROW || sqlite3_column_int64(input_.get(), 0) != next_++ ||
            sqlite3_column_bytes(input_.get(), 1) != static_cast<int>(expected))
            throw std::runtime_error("Incomplete upload manifest");
        const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(input_.get(), 1));
        if (!data) throw std::runtime_error("Missing upload block");
        return {data, expected};
    }

    void finish()
    {
        if (!input_ || sqlite3_step(input_.get()) != SQLITE_DONE)
            throw std::runtime_error("Unexpected upload block");
        input_.reset();
        next_ = 0;
    }

private:
    static std::string table(Store store)
    {
        return store == Store::jobs ? "job_blocks" : store == Store::drafts ? "draft_blocks" : "retry_blocks";
    }

    void bind(sqlite3_stmt* stmt) const
    {
        bindText(stmt, 1, owner_);
        check(sqlite3_bind_int64(stmt, 2, member_), "Bind manifest member");
    }
    sqlite3* db_;
    Store store_;
    std::string owner_;
    std::int64_t member_, next_ = 0;
    Statement input_{nullptr, sqlite3_finalize}, output_{nullptr, sqlite3_finalize};
};

} // namespace mb2::persistence::sqlite
