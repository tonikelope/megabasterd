#pragma once

#include <sqlite3.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mb2::persistence::sqlite {

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

[[noreturn]] inline void fail(const char* operation, int code)
{
    throw std::runtime_error(std::string(operation) + ": " + sqlite3_errstr(code));
}

inline void check(int code, const char* operation)
{
    if (code != SQLITE_OK) {
        fail(operation, code);
    }
}

inline void execute(sqlite3* database, const char* sql)
{
    check(sqlite3_exec(database, sql, nullptr, nullptr, nullptr), "Execute SQLite command");
}

inline Connection open(const std::filesystem::path& filename)
{
    namespace fs = std::filesystem;
    const auto leaf = filename.filename();
    if (leaf.empty() || leaf == "." || leaf == ".." ||
        filename.native().find(fs::path::value_type{}) != fs::path::string_type::npos) {
        throw std::invalid_argument("Invalid SQLite database path");
    }
    // macOS commonly exposes the temporary and app directories through system aliases.
    // Resolve the existing directory while leaving the database filename subject to NOFOLLOW.
    const auto parent = fs::canonical(filename.has_parent_path() ? filename.parent_path() : fs::path{"."});
    const auto utf8 = (parent / leaf).u8string();
    sqlite3* database = nullptr;
    constexpr int options = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW;
    const int result = sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()), &database, options, nullptr);
    Connection connection(database, sqlite3_close);
    check(result, "Open SQLite database");
    check(sqlite3_busy_timeout(database, 2000), "Configure SQLite lock timeout");
    execute(database, "PRAGMA trusted_schema = OFF;");
    return connection;
}

inline Statement prepare(sqlite3* database, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    const int code = sqlite3_prepare_v2(database, sql, -1, &statement, nullptr);
    Statement handle(statement, sqlite3_finalize);
    check(code, "Prepare SQLite query");
    return handle;
}

class Transaction {
public:
    explicit Transaction(sqlite3* database) : database_(database)
    {
        execute(database_, "BEGIN IMMEDIATE;");
    }

    ~Transaction()
    {
        if (database_) {
            sqlite3_exec(database_, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
    }

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit()
    {
        execute(database_, "COMMIT;");
        database_ = nullptr;
    }

private:
    sqlite3* database_;
};

inline void bindText(sqlite3_stmt* statement, int index, std::string_view value)
{
    check(sqlite3_bind_text64(statement, index, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8),
          "Bind SQLite text");
}

inline void bindInteger(sqlite3_stmt* statement, int index, std::int64_t value)
{
    check(sqlite3_bind_int64(statement, index, value), "Bind SQLite number");
}

inline std::string readText(sqlite3_stmt* statement, int column)
{
    const auto* text = sqlite3_column_text(statement, column);
    const auto length = sqlite3_column_bytes(statement, column);
    if (!text || length <= 0) {
        throw std::runtime_error("Missing SQLite text");
    }
    return {reinterpret_cast<const char*>(text), static_cast<std::size_t>(length)};
}

inline int schemaVersion(sqlite3* database)
{
    auto query = prepare(database, "PRAGMA user_version;");
    const auto result = sqlite3_step(query.get());
    if (result != SQLITE_ROW) {
        fail("Read SQLite schema version", result);
    }
    return sqlite3_column_int(query.get(), 0);
}

} // namespace mb2::persistence::sqlite
