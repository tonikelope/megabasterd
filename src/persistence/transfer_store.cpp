#include "persistence/transfer_store.hpp"
#include "core/temporary_folder.hpp"
#include "persistence/sqlite_support.hpp"
#include "persistence/blob_usage.hpp"
#include "persistence/manifest_blocks.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace mb2::persistence {
using sqlite::bindInteger;
using sqlite::bindText;
using sqlite::execute;
using sqlite::fail;
using sqlite::prepare;
using sqlite::readText;
using sqlite::Transaction;

namespace {

constexpr std::size_t maxPageSize = 1000;
constexpr int schemaVersion = 4;
constexpr int maxRetries = 10000;

// Only generated badges belong in history, never paths or probe reports.
bool validVideoLabels(std::string_view labels)
{
    if (labels.size() > 4096) return false;
    while (!labels.empty()) {
        const auto end = labels.find("] ");
        if (labels.front() != '[' || end == std::string_view::npos || end < 2) return false;
        const auto tag = labels.substr(1, end - 1);
        if (tag != "HDR" && tag != "HDR10" && tag != "HLG" && tag != "Dolby Vision" &&
            tag != "2160p+" && !(tag.size() >= 4 && tag.size() <= 5 && tag.back() == 'p' &&
                tag.substr(0, tag.size() - 1).find_first_not_of("0123456789") == std::string_view::npos))
            return false;
        labels.remove_prefix(end + 2);
    }
    return true;
}

bool validId(std::string_view id)
{
    return id.size() == 32 && std::ranges::all_of(id, [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}

std::filesystem::path readTemporaryFolder(sqlite3_stmt* statement, int column)
{
    if (sqlite3_column_type(statement, column) == SQLITE_NULL) return {};
    const auto text = readText(statement, column);
    const std::filesystem::path folder{std::u8string(text.begin(), text.end())};
    if (!core::validTemporaryFolder(folder)) throw std::runtime_error("Invalid temporary folder");
    return folder;
}

bool valid(const HistoryEntry& entry)
{
    const bool validName = !entry.fileName.empty() && entry.fileName.size() <= 4096 &&
                           entry.fileName.find('\0') == std::string::npos &&
                           entry.fileName.find('/') == std::string::npos;
    return validId(entry.transferId) && validName && entry.bytes >= 0;
}

bool updateById(sqlite3* database, const char* statement, std::string_view id)
{
    if (!validId(id)) {
        throw std::invalid_argument("Invalid transfer ID");
    }
    auto query = prepare(database, statement);
    bindText(query.get(), 1, id);
    const int result = sqlite3_step(query.get());
    if (result != SQLITE_DONE) {
        fail("Update transfer by ID", result);
    }
    return sqlite3_changes(database) == 1;
}

} // namespace

class TransferStore::Database {
public:
    explicit Database(const std::filesystem::path& filename) : connection_(sqlite::open(filename))
    {
        auto* const db = get();
        execute(db, "PRAGMA foreign_keys = ON;");
        Transaction upgrade(db);
        const auto version = sqlite::schemaVersion(db);
        if (version < 0 || version > schemaVersion) {
            throw std::runtime_error("Unsupported transfer database schema version");
        }
        if (version == 0) {
            execute(db, R"sql(
                CREATE TABLE terminal_transfer (
                    sequence INTEGER PRIMARY KEY,
                    transfer_id TEXT UNIQUE NOT NULL CHECK(length(transfer_id) = 32),
                    finished_at INTEGER NOT NULL,
                    direction INTEGER NOT NULL CHECK(direction IN (0, 1)),
                    outcome INTEGER NOT NULL CHECK(outcome IN (0, 1, 2)),
                    bytes INTEGER NOT NULL CHECK(bytes >= 0),
                    file_name TEXT NOT NULL CHECK(length(file_name) BETWEEN 1 AND 4096)
                ) STRICT;
                CREATE INDEX terminal_transfer_recent ON terminal_transfer(finished_at DESC, sequence DESC);
            )sql");
        }
        if (version < 2) {
            execute(db, R"sql(
                CREATE TABLE queued_download (
                    sequence INTEGER PRIMARY KEY,
                    transfer_id TEXT UNIQUE NOT NULL CHECK(length(transfer_id) = 32),
                    destination TEXT,
                    state INTEGER NOT NULL CHECK(state IN (0, 1, 2)),
                    CHECK((state = 2 AND destination IS NULL) OR
                          (state != 2 AND destination IS NOT NULL AND
                           length(destination) BETWEEN 1 AND 131072))
                ) STRICT;
                PRAGMA user_version = 2;
            )sql");
        }
        if (version < 3) {
            execute(db, R"sql(
                ALTER TABLE queued_download ADD COLUMN route INTEGER NOT NULL DEFAULT 0 CHECK(route IN (0, 1));
                PRAGMA user_version = 3;
            )sql");
        }
        if (version < 4) {
            execute(db, R"sql(
                ALTER TABLE queued_download ADD COLUMN held INTEGER NOT NULL DEFAULT 0 CHECK(held IN (0, 1));
                ALTER TABLE queued_download ADD COLUMN prioritized INTEGER NOT NULL DEFAULT 0 CHECK(prioritized IN (0, 1));
                PRAGMA user_version = 4;
            )sql");
        }
        execute(db, "CREATE TABLE IF NOT EXISTS queue_display (id INTEGER PRIMARY KEY CHECK(id=1), "
                    "dismissed_through INTEGER NOT NULL) STRICT;");
        execute(db, "CREATE TABLE IF NOT EXISTS result_link (transfer_id TEXT PRIMARY KEY "
                    "REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE) STRICT;");
        execute(db, R"sql(
            CREATE TABLE IF NOT EXISTS deferred_download_result (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                finished_at INTEGER NOT NULL,
                outcome INTEGER NOT NULL CHECK(outcome BETWEEN 0 AND 2),
                bytes INTEGER NOT NULL CHECK(bytes >= 0),
                file_name TEXT NOT NULL CHECK(length(file_name) BETWEEN 1 AND 4096),
                keep_blocks INTEGER NOT NULL CHECK(keep_blocks IN (0,1))
            ) STRICT;
            CREATE TABLE IF NOT EXISTS download_target (
                transfer_id TEXT PRIMARY KEY REFERENCES result_link(transfer_id) ON DELETE CASCADE,
                destination TEXT NOT NULL,
                route INTEGER NOT NULL CHECK(route IN (0, 1))
            ) STRICT;
            CREATE TABLE IF NOT EXISTS history_location (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                destination TEXT NOT NULL
            ) STRICT;
            CREATE TABLE IF NOT EXISTS file_operation (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                action INTEGER NOT NULL CHECK(action BETWEEN 1 AND 3),
                status INTEGER NOT NULL CHECK(status BETWEEN 0 AND 6),
                destination TEXT
            ) STRICT;
            CREATE TABLE IF NOT EXISTS downloaded_part (
                group_id TEXT NOT NULL CHECK(length(group_id)=64),
                ordinal INTEGER NOT NULL CHECK(ordinal BETWEEN 1 AND 10000),
                stamp TEXT NOT NULL CHECK(length(stamp)=64),
                transfer_id TEXT UNIQUE NOT NULL REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                PRIMARY KEY(group_id, ordinal)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_replacement (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                original TEXT NOT NULL UNIQUE CHECK(length(original)=32)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_partial (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                resume_id TEXT NOT NULL UNIQUE CHECK(length(resume_id)=32)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS result_partial (
                transfer_id TEXT PRIMARY KEY REFERENCES download_target(transfer_id) ON DELETE CASCADE,
                resume_id TEXT NOT NULL UNIQUE CHECK(length(resume_id)=32),
                discard INTEGER NOT NULL CHECK(discard IN (0,1))
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_folder (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                folder TEXT NOT NULL
            ) STRICT;
            CREATE TABLE IF NOT EXISTS partial_folder (
                transfer_id TEXT PRIMARY KEY REFERENCES result_partial(transfer_id) ON DELETE CASCADE,
                folder TEXT NOT NULL
            ) STRICT;
            CREATE TABLE IF NOT EXISTS download_wait (
                scope TEXT PRIMARY KEY NOT NULL CHECK(length(scope)=32),
                status INTEGER NOT NULL CHECK(status IN (429, 509)),
                until_ms INTEGER NOT NULL CHECK(until_ms>0),
                attempts INTEGER NOT NULL CHECK(attempts BETWEEN 1 AND 3)
            );
            CREATE TABLE IF NOT EXISTS queued_direct_first (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_direct_recheck (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                retry_ms INTEGER NOT NULL CHECK(retry_ms>0)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_frozen (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_folder_depth (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                depth INTEGER NOT NULL CHECK(depth BETWEEN 1 AND 128)
            );
            CREATE TABLE IF NOT EXISTS queued_origin (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE,
                origin INTEGER NOT NULL CHECK(origin BETWEEN 1 AND 4)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS result_origin (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                origin INTEGER NOT NULL CHECK(origin BETWEEN 1 AND 4)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS queued_private (
                transfer_id TEXT PRIMARY KEY REFERENCES queued_download(transfer_id) ON DELETE CASCADE
            ) STRICT;
            CREATE TABLE IF NOT EXISTS result_private (
                transfer_id TEXT PRIMARY KEY REFERENCES result_link(transfer_id) ON DELETE CASCADE
            ) STRICT;
            CREATE TABLE IF NOT EXISTS upload_retry_vault (
                id INTEGER PRIMARY KEY CHECK(id=1), key_id TEXT NOT NULL CHECK(length(key_id)=32)
            ) STRICT;
            CREATE TABLE IF NOT EXISTS upload_retry (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                data BLOB NOT NULL
            ) STRICT;
            CREATE TABLE IF NOT EXISTS upload_target (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                owner_key TEXT NOT NULL CHECK(length(owner_key)=32),
                node TEXT NOT NULL CHECK(length(node) IN (0,8))
            ) STRICT;
            CREATE TABLE IF NOT EXISTS result_hidden (
                transfer_id TEXT PRIMARY KEY REFERENCES terminal_transfer(transfer_id) ON DELETE CASCADE,
                in_queue INTEGER NOT NULL DEFAULT 0,
                in_history INTEGER NOT NULL DEFAULT 0
            ) STRICT;
        )sql");
        // Older clients insert named columns and get the empty default.
        {
            auto column = prepare(db, "SELECT 1 FROM pragma_table_info('upload_target') WHERE name='video_labels'");
            const int rc = sqlite3_step(column.get());
            if (rc == SQLITE_DONE)
                execute(db, "ALTER TABLE upload_target ADD COLUMN video_labels TEXT NOT NULL DEFAULT ''");
            else if (rc != SQLITE_ROW) fail("Inspect upload labels", rc);
        }
        {
            auto column = prepare(db, "SELECT 1 FROM pragma_table_info('upload_target') WHERE name='deleted_from_mega'");
            const int rc = sqlite3_step(column.get());
            if (rc == SQLITE_DONE)
                execute(db, "ALTER TABLE upload_target ADD COLUMN deleted_from_mega INTEGER NOT NULL DEFAULT 0");
            else if (rc != SQLITE_ROW) fail("Inspect upload deletion status", rc);
        }
        execute(db, "CREATE INDEX IF NOT EXISTS terminal_upload_recent "
                    "ON terminal_transfer(finished_at DESC,sequence DESC) WHERE direction=1;");
        sqlite::ManifestBlocks::ensure(db, sqlite::ManifestBlocks::Store::retries);
        sqlite::ensureBlobUsage(db, sqlite::BlobTable::retries);
        upgrade.commit();
    }

    sqlite3* get() const { return connection_.get(); }

private:
    sqlite::Connection connection_;
};

TransferStore::TransferStore(const std::filesystem::path& database)
    : database_(std::make_unique<Database>(database))
{}

TransferStore::~TransferStore() = default;

// One-way cleanup for old profiles. Never open or deserialize the retired payloads.
void TransferStore::retireLegacyDetails(const std::function<bool(std::string_view)>& eraseKey)
{
    auto* db = database_->get();
    const auto exists = [&] {
        auto q = prepare(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='upload_report_vault'");
        return sqlite3_step(q.get()) == SQLITE_ROW;
    };
    if (!exists()) return;
    std::string key;
    {
        auto q = prepare(db, "SELECT key_id FROM upload_report_vault WHERE id=1");
        if (sqlite3_step(q.get()) == SQLITE_ROW) key = readText(q.get(), 0);
    }
    Transaction tx(db);
    execute(db, "DROP TABLE IF EXISTS upload_report; DROP TABLE IF EXISTS cleared_upload_report;"
                "DELETE FROM blob_usage WHERE name='upload_report';");
    tx.commit();
    if (key.empty() || (validId(key) && eraseKey(key)))
        execute(db, "DROP TABLE IF EXISTS upload_report_vault");
}

TransferStore::UploadVault TransferStore::uploadVault() const
{
    auto query = prepare(database_->get(), "SELECT (SELECT key_id FROM upload_retry_vault WHERE id=1), NOT EXISTS(SELECT 1 FROM upload_retry)");
    const auto rc = sqlite3_step(query.get());
    if (rc != SQLITE_ROW) fail("Read upload vault", rc);
    UploadVault vault{{}, sqlite3_column_int(query.get(), 1) != 0};
    if (sqlite3_column_type(query.get(), 0) != SQLITE_NULL) vault.keyId = readText(query.get(), 0);
    if (!(vault.empty && vault.keyId.empty()) && !validId(vault.keyId))
        throw std::runtime_error("Missing or invalid upload vault");
    return vault;
}

void TransferStore::createUploadVault(std::string_view keyId)
{
    if (!validId(keyId) || !updateById(database_->get(), "INSERT INTO upload_retry_vault(id,key_id) VALUES(1,?)", keyId))
        throw std::runtime_error("Cannot initialize upload vault");
}

void TransferStore::removeEmptyUploadVault(std::string_view keyId)
{
    if (!validId(keyId) || !updateById(database_->get(), "DELETE FROM upload_retry_vault WHERE key_id=? AND NOT EXISTS(SELECT 1 FROM upload_retry)", keyId))
        throw std::runtime_error("Cannot remove upload vault");
}

void TransferStore::visitUploadData(
    const std::function<void(std::string_view, std::span<const std::byte>)>& visit) const
{
    visitUploadManifests([&](auto id, auto data, auto&) { visit(id, data); });
}

void TransferStore::visitUploadManifests(const std::function<void(std::string_view, std::span<const std::byte>,
                                                                 sqlite::ManifestBlocks&)>& visit) const
{
    const auto select = std::string{"SELECT r.transfer_id,r.data FROM upload_retry r"} + R"sql(
        JOIN terminal_transfer t ON t.transfer_id=r.transfer_id
        WHERE t.direction=1 AND t.outcome IN (1,2)
          AND t.sequence > COALESCE((SELECT dismissed_through FROM queue_display WHERE id=1),0)
          AND NOT EXISTS(SELECT 1 FROM result_hidden h WHERE h.transfer_id=t.transfer_id AND h.in_queue)
    )sql";
    auto query = prepare(database_->get(), select.c_str());
    int rc, count = 0;
    while ((rc = sqlite3_step(query.get())) == SQLITE_ROW) {
        const auto size = sqlite3_column_bytes(query.get(), 1);
        if (++count > maxRetries)
            throw std::runtime_error("Invalid upload storage size");
        const auto id = readText(query.get(), 0);
        sqlite::ManifestBlocks blocks(database_->get(), sqlite::ManifestBlocks::Store::retries, id);
        if (size <= 0) {
            visit(id, {}, blocks);
            continue;
        }
        const auto* data = static_cast<const std::byte*>(sqlite3_column_blob(query.get(), 1));
        if (!data) throw std::runtime_error("Unreadable upload data");
        visit(id, {data, static_cast<std::size_t>(size)}, blocks);
    }
    if (rc != SQLITE_DONE) fail("Read upload data", rc);
}

bool TransferStore::deferDownloadResult(const HistoryEntry& entry, bool retainPartial)
{
    if (!valid(entry) || entry.direction != Direction::download || entry.fileAction != FileAction::none)
        throw std::invalid_argument("Invalid deferred download result");

    auto* db = database_->get();
    Transaction tx(db);
    // Older builds also understand individual holds. Releasing a frozen batch
    // must not reactivate a download whose transfer has already ended.
    if (!updateById(db, "UPDATE queued_download SET held=1 WHERE transfer_id=? AND state=1", entry.transferId))
        return false;
    updateById(db, "DELETE FROM queued_frozen WHERE transfer_id=?", entry.transferId);
    auto query = prepare(db, "INSERT INTO deferred_download_result VALUES(?,?,?,?,?,?) "
                             "ON CONFLICT(transfer_id) DO NOTHING");
    bindText(query.get(), 1, entry.transferId);
    bindInteger(query.get(), 2, entry.finishedAt.time_since_epoch().count());
    bindInteger(query.get(), 3, static_cast<int>(entry.outcome));
    bindInteger(query.get(), 4, entry.bytes);
    bindText(query.get(), 5, entry.fileName);
    bindInteger(query.get(), 6, retainPartial);
    const auto rc = sqlite3_step(query.get());
    if (rc != SQLITE_DONE) fail("Hold ended download", rc);
    tx.commit();
    return true;
}

std::vector<HistoryEntry> TransferStore::recoverDownloadResults(std::string_view id)
{
    if (!id.empty() && !validId(id)) throw std::invalid_argument("Invalid deferred transfer ID");
    std::vector<std::pair<HistoryEntry, bool>> pending;
    {
        auto query = prepare(database_->get(), R"sql(
            SELECT transfer_id,finished_at,outcome,bytes,file_name,keep_blocks
            FROM deferred_download_result WHERE ?1 IS NULL OR transfer_id=?1 ORDER BY rowid
        )sql");
        if (!id.empty()) bindText(query.get(), 1, id);
        int rc;
        while ((rc = sqlite3_step(query.get())) == SQLITE_ROW) {
            HistoryEntry entry{readText(query.get(), 0),
                std::chrono::sys_seconds{std::chrono::seconds{sqlite3_column_int64(query.get(), 1)}},
                Direction::download, static_cast<Outcome>(sqlite3_column_int(query.get(), 2)),
                sqlite3_column_int64(query.get(), 3), readText(query.get(), 4), true};
            pending.emplace_back(std::move(entry), sqlite3_column_int(query.get(), 5) != 0);
        }
        if (rc != SQLITE_DONE) fail("Read deferred downloads", rc);
    }
    std::vector<HistoryEntry> remaining;
    for (auto& [entry, keep] : pending) {
        try {
            // Moving the retained link removes the queue row and its receipt
            // in the same commit, including after an interrupted recovery.
            record(entry, true, {}, keep);
        } catch (const std::runtime_error&) {
            remaining.push_back(std::move(entry));
        }
    }
    return remaining;
}

void TransferStore::recordFileOperations(std::span<const HistoryEntry> entries)
{
    // Use the existing history sequence, retention and deletion rules. The
    // legacy direction column is binary. Hide these rows from both queues in
    // this transaction, including for readers predating file operations.
    auto* db = database_->get();
    Transaction tx(db);
    auto add = prepare(db, "INSERT INTO terminal_transfer(transfer_id,finished_at,direction,outcome,bytes,file_name)"
                           " VALUES(?,?,0,?,?,?)");
    auto info = prepare(db, "INSERT INTO file_operation(transfer_id,action,status,destination) VALUES(?,?,?,?)");
    auto hide = prepare(db, "INSERT INTO result_hidden(transfer_id,in_queue) VALUES(?,1)");
    const auto apply = [](sqlite3_stmt* statement) {
        if (const auto rc = sqlite3_step(statement); rc != SQLITE_DONE) fail("Record file operation", rc);
        sqlite::check(sqlite3_reset(statement), "Reset file operation");
    };
    for (const auto& entry : entries) {
        if (!valid(entry) || entry.fileAction == FileAction::none || entry.hasLink || entry.uploadTarget)
            throw std::invalid_argument("Invalid file history record");
        bindText(add.get(), 1, entry.transferId);
        bindInteger(add.get(), 2, entry.finishedAt.time_since_epoch().count());
        bindInteger(add.get(), 3, static_cast<int>(entry.outcome));
        bindInteger(add.get(), 4, entry.bytes);
        bindText(add.get(), 5, entry.fileName);
        apply(add.get());
        bindText(info.get(), 1, entry.transferId);
        bindInteger(info.get(), 2, static_cast<int>(entry.fileAction));
        bindInteger(info.get(), 3, static_cast<int>(entry.fileStatus));
        if (entry.visibleTarget) {
            const auto path = entry.visibleTarget->destination.u8string();
            bindText(info.get(), 4, {reinterpret_cast<const char*>(path.data()), path.size()});
        } else sqlite::check(sqlite3_bind_null(info.get(), 4), "Clear local destination");
        apply(info.get());
        bindText(hide.get(), 1, entry.transferId);
        apply(hide.get());
    }
    tx.commit();
}

RecordedHistory TransferStore::recordUploadRetry(const HistoryEntry& entry, const RetryWriter& writer)
{
    if (!writer) throw std::invalid_argument("Missing upload writer");
    Transaction terminal(database_->get());
    const auto saved = recordInTransaction(entry, true, {}, true, writer);
    terminal.commit();
    return saved;
}

RecordedHistory TransferStore::record(const HistoryEntry& entry, bool retainLink,
                                      std::span<const std::byte> encryptedRetry, bool retainPartial)
{
    Transaction terminal(database_->get());
    const auto saved = recordInTransaction(entry, retainLink, encryptedRetry, retainPartial);
    terminal.commit();
    return saved;
}

std::vector<RecordedHistory> TransferStore::recordCancelledDownloads(std::span<const HistoryEntry> entries,
                                                                     bool retainPartial)
{
    std::vector<RecordedHistory> saved;
    saved.reserve(entries.size());
    Transaction terminal(database_->get());
    for (const auto& entry : entries) {
        if (entry.direction != Direction::download || entry.outcome != Outcome::cancelled)
            throw std::invalid_argument("Expected cancelled downloads");
        saved.push_back(recordInTransaction(entry, true, {}, retainPartial));
    }
    terminal.commit();
    return saved;
}

RecordedHistory TransferStore::recordInTransaction(const HistoryEntry& entry, bool retainLink,
                                                    std::span<const std::byte> encryptedRetry, bool retainPartial, const RetryWriter& writer)
{
    if (!valid(entry) || entry.fileAction != FileAction::none || ((writer || !encryptedRetry.empty()) && (entry.direction != Direction::upload ||
            entry.outcome == Outcome::completed))) {
        throw std::invalid_argument("Invalid transfer history record");
    }

    const auto database = database_->get();
    auto query = prepare(database, R"sql(
        INSERT INTO terminal_transfer (transfer_id, finished_at, direction, outcome, bytes, file_name)
        VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(transfer_id) DO NOTHING;
    )sql");
    bindText(query.get(), 1, entry.transferId);
    bindInteger(query.get(), 2, entry.finishedAt.time_since_epoch().count());
    bindInteger(query.get(), 3, static_cast<int>(entry.direction));
    bindInteger(query.get(), 4, static_cast<int>(entry.outcome));
    bindInteger(query.get(), 5, entry.bytes);
    bindText(query.get(), 6, entry.fileName);
    const int result = sqlite3_step(query.get());
    if (result != SQLITE_DONE) {
        fail("Record terminal transfer", result);
    }
    const bool inserted = sqlite3_changes(database) == 1;
    if (inserted && entry.direction == Direction::download)
        updateById(database, "INSERT INTO result_origin SELECT transfer_id,origin FROM queued_origin WHERE transfer_id=?", entry.transferId);
    if (inserted && entry.direction == Direction::upload && entry.origin == DownloadOrigin::folder)
        updateById(database, "INSERT INTO result_origin(transfer_id, origin) VALUES(?,3)", entry.transferId);
    if (inserted && entry.direction == Direction::upload && entry.uploadTarget) {
        const auto& target = *entry.uploadTarget;
        if (target.ownerKey.size() == 32 && target.ownerKey.find_first_not_of("0123456789abcdef") == std::string::npos) {
            auto add = prepare(database, "INSERT INTO upload_target(transfer_id,owner_key,node,video_labels) VALUES(?,?,?,?)");
            bindText(add.get(), 1, entry.transferId);
            bindText(add.get(), 2, target.ownerKey);
            const bool validNode = target.node.size() == 8 && target.node.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
            bindText(add.get(), 3, validNode ? target.node : std::string{});
            bindText(add.get(), 4, validVideoLabels(target.videoLabels)
                ? target.videoLabels : std::string{});
            const int rc = sqlite3_step(add.get());
            if (rc != SQLITE_DONE) fail("Record upload target", rc);
        }
    }
    const auto saveData = [&](std::span<const std::byte> blob) {
        if (!inserted || blob.empty()) return;
        auto save = prepare(database, R"sql(
            INSERT INTO upload_retry(transfer_id,data)
            SELECT ?,? FROM blob_usage WHERE name='upload_retry' AND items < ?
              AND EXISTS(SELECT 1 FROM upload_retry_vault)
        )sql");
        bindText(save.get(), 1, entry.transferId);
        sqlite::check(sqlite3_bind_blob(save.get(), 2, blob.data(),
                                       static_cast<int>(blob.size()), SQLITE_STATIC), "Bind upload details");
        bindInteger(save.get(), 3, maxRetries);
        const auto rc = sqlite3_step(save.get());
        if (rc != SQLITE_DONE) fail("Save upload details", rc);
        if (!sqlite3_changes(database)) throw std::runtime_error("Upload storage unavailable or full");
    };
    if (inserted && writer) {
        sqlite::ManifestBlocks blocks(database, sqlite::ManifestBlocks::Store::retries, entry.transferId);
        const auto header = writer(blocks);
        if (header.empty()) throw std::runtime_error("Missing upload manifest");
        saveData(std::as_bytes(std::span(header)));
    } else saveData(encryptedRetry);
    // The link stays in the vault. A visible result can open its original folder after a restart.
    // Moving the reference and finishing the queue item are one SQLite transaction.
    const bool kept = inserted && retainLink && entry.direction == Direction::download &&
        updateById(database, "INSERT INTO result_link SELECT transfer_id FROM queued_download "
                                 "WHERE transfer_id = ? AND state = 1", entry.transferId);
    if (kept) {
        updateById(database, "INSERT INTO download_target SELECT transfer_id, destination, route "
                                 "FROM queued_download WHERE transfer_id = ?", entry.transferId);
        updateById(database, "INSERT INTO result_private SELECT transfer_id FROM queued_private "
                                 "WHERE transfer_id = ?", entry.transferId);
        // Preserve the cleanup request across a crash between committing history and filesystem I/O.
        auto partial = prepare(database, "INSERT INTO result_partial SELECT transfer_id,resume_id,?1 "
                                         "FROM queued_partial WHERE transfer_id=?2");
        bindInteger(partial.get(), 1, entry.outcome == Outcome::completed || (entry.outcome == Outcome::cancelled && !retainPartial));
        bindText(partial.get(), 2, entry.transferId);
        const int code = sqlite3_step(partial.get());
        if (code != SQLITE_DONE) fail("Move download workspace", code);
        if (sqlite3_changes(database))
            updateById(database, "INSERT INTO partial_folder SELECT * FROM queued_folder WHERE transfer_id=?",
                       entry.transferId);
        updateById(database, "DELETE FROM queued_download WHERE transfer_id = ?", entry.transferId);
    }
    const bool retired = !kept && retireDownload(entry.transferId);
    return {inserted, retired};
}

std::vector<std::string> TransferStore::registerPart(std::string_view transferId, std::string_view group,
                                                    int position, int count, std::string_view stamp)
{
    if (!validId(transferId) || group.size() != 64 || stamp.size() != 64 ||
        position < 1 || position > count || count > 10000) return {};
    auto* db = database_->get();
    Transaction tx(db);
    auto put = prepare(db, R"sql(
        INSERT INTO downloaded_part(group_id, ordinal, stamp, transfer_id)
        SELECT ?1, ?2, ?3, transfer_id FROM terminal_transfer
        WHERE transfer_id=?4 AND direction=0 AND outcome=0
        ON CONFLICT(group_id, ordinal) DO UPDATE SET stamp=excluded.stamp, transfer_id=excluded.transfer_id
    )sql");
    bindText(put.get(), 1, group);
    bindInteger(put.get(), 2, position);
    bindText(put.get(), 3, stamp);
    bindText(put.get(), 4, transferId);
    if (const auto code = sqlite3_step(put.get()); code != SQLITE_DONE) fail("Store download part", code);
    if (!sqlite3_changes(db)) return {};

    std::vector<std::string> receipts;
    auto ready = prepare(db, "SELECT COUNT(*) FROM downloaded_part WHERE group_id=?");
    bindText(ready.get(), 1, group);
    if (const auto code = sqlite3_step(ready.get()); code != SQLITE_ROW) fail("Count download parts", code);
    if (sqlite3_column_int(ready.get(), 0) == count) {
        auto parts = prepare(db, "SELECT ordinal,stamp FROM downloaded_part WHERE group_id=? ORDER BY ordinal");
        bindText(parts.get(), 1, group);
        int code;
        while ((code = sqlite3_step(parts.get())) == SQLITE_ROW) {
            if (sqlite3_column_int(parts.get(), 0) != static_cast<int>(receipts.size()) + 1) return {};
            receipts.push_back(readText(parts.get(), 1));
        }
        if (code != SQLITE_DONE) fail("Read download parts", code);
        // Consume once. A later set in the same directory needs fresh receipts.
        auto clear = prepare(db, "DELETE FROM downloaded_part WHERE group_id=?");
        bindText(clear.get(), 1, group);
        if (const auto status = sqlite3_step(clear.get()); status != SQLITE_DONE) fail("Release download parts", status);
    }
    tx.commit();
    return receipts;
}

static std::vector<HistoryEntry> readResults(sqlite3* db, std::int64_t limit, bool visible,
                                             std::optional<HistoryCursor> before = {},
                                             std::optional<HistoryCursor>* older = nullptr,
                                             std::optional<Direction> direction = {})
{
    std::string sql = R"sql(
        SELECT terminal_transfer.transfer_id, finished_at, direction, outcome, bytes, file_name,
               EXISTS(SELECT 1 FROM result_link AS l WHERE l.transfer_id = terminal_transfer.transfer_id),
               coalesce(r.destination,loc.destination,op.destination), r.route,
               EXISTS(SELECT 1 FROM result_private AS p WHERE p.transfer_id = terminal_transfer.transfer_id),
               ?2 AND direction=1 AND retry.transfer_id IS NOT NULL,
               dest.owner_key, dest.node, (SELECT origin FROM result_origin WHERE transfer_id=terminal_transfer.transfer_id),
               op.action, op.status, terminal_transfer.sequence, h.in_history,
               NOT COALESCE(h.in_queue,0) AND terminal_transfer.sequence >
                   COALESCE((SELECT dismissed_through FROM queue_display WHERE id=1),0), dest.video_labels, dest.deleted_from_mega
        FROM terminal_transfer LEFT JOIN download_target r
          ON r.transfer_id = terminal_transfer.transfer_id
        LEFT JOIN history_location loc ON loc.transfer_id = terminal_transfer.transfer_id
        LEFT JOIN file_operation op ON op.transfer_id = terminal_transfer.transfer_id
        LEFT JOIN upload_target dest ON dest.transfer_id = terminal_transfer.transfer_id
        LEFT JOIN result_hidden h ON h.transfer_id=terminal_transfer.transfer_id
        LEFT JOIN upload_retry retry ON retry.transfer_id=terminal_transfer.transfer_id AND ?2
        WHERE (finished_at, sequence) < (?3, ?4)
        AND (?2 = 0 OR sequence > COALESCE(
            (SELECT dismissed_through FROM queue_display WHERE id = 1), 0))
        AND COALESCE(CASE ?2 WHEN 1 THEN h.in_queue ELSE h.in_history END,0)=0
    )sql";
    // A literal predicate lets SQLite use the partial index even on the first step.
    if (direction) sql += *direction == Direction::upload ? " AND direction=1" : " AND direction=0";
    sql += " ORDER BY finished_at DESC, sequence DESC LIMIT ?1";
    auto query = prepare(db, sql.c_str());
    bindInteger(query.get(), 1, older ? limit + 1 : limit);
    bindInteger(query.get(), 2, visible ? 1 : 0);
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
    bindInteger(query.get(), 3, before ? before->finishedAt : maximum);
    bindInteger(query.get(), 4, before ? before->sequence : maximum);
    std::vector<HistoryEntry> entries;
    int result;
    std::int64_t sequence = 0;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) {
        if (older && static_cast<std::int64_t>(entries.size()) == limit) {
            *older = HistoryCursor{entries.back().finishedAt.time_since_epoch().count(), sequence};
            return entries;
        }
        if (older) sequence = sqlite3_column_int64(query.get(), 16);
        entries.push_back({readText(query.get(), 0),
                           std::chrono::sys_seconds{std::chrono::seconds{sqlite3_column_int64(query.get(), 1)}},
                           static_cast<Direction>(sqlite3_column_int(query.get(), 2)),
                           static_cast<Outcome>(sqlite3_column_int(query.get(), 3)),
                           sqlite3_column_int64(query.get(), 4), readText(query.get(), 5), sqlite3_column_int(query.get(), 6) != 0});
        auto& entry = entries.back();
        entry.hasUploadRetry = sqlite3_column_int(query.get(), 10) != 0;
        entry.origin = static_cast<DownloadOrigin>(sqlite3_column_int(query.get(), 13));
        entry.fileAction = static_cast<FileAction>(sqlite3_column_int(query.get(), 14));
        entry.fileStatus = static_cast<FileStatus>(sqlite3_column_int(query.get(), 15));
        entry.historyRemoved = sqlite3_column_int(query.get(), 17) != 0;
        entry.retryableDownload = entry.hasLink && entry.direction == Direction::download &&
            entry.outcome != Outcome::completed && sqlite3_column_int(query.get(), 18) != 0;
        if (entry.direction == Direction::upload && sqlite3_column_bytes(query.get(), 11) == 32)
            entry.uploadTarget = UploadTarget{readText(query.get(), 11),
                sqlite3_column_bytes(query.get(), 12) == 8 ? readText(query.get(), 12) : std::string{}, {}};
        if (entry.uploadTarget) entry.uploadTarget->deletedFromMega = sqlite3_column_int(query.get(), 20) != 0;
        if (entry.uploadTarget &&
            sqlite3_column_bytes(query.get(), 19) > 0 && sqlite3_column_bytes(query.get(), 19) <= 4096) {
            auto labels = readText(query.get(), 19);
            if (validVideoLabels(labels)) entry.uploadTarget->videoLabels = std::move(labels);
        }
        if (entry.direction == Direction::download &&
            sqlite3_column_bytes(query.get(), 7) > 0) {
            const auto route = sqlite3_column_int(query.get(), 8);
            const auto text = readText(query.get(), 7);
            if ((route == 0 || route == 1) && text.size() <= 131072 && text.find('\0') == text.npos) {
                try {
                    std::filesystem::path path{std::u8string(text.begin(), text.end())};
                    if (path.is_absolute() && !path.filename().empty() && path.lexically_normal() == path)
                        entry.visibleTarget = DownloadTarget{std::move(path), static_cast<DownloadRoute>(route),
                                                             sqlite3_column_int(query.get(), 9) != 0};
                } catch (const std::filesystem::filesystem_error&) {
                    // Ignore an invalid saved path without hiding the history or guessing a new target.
                }
            }
        }
    }
    if (result != SQLITE_DONE) {
        fail("Read transfer history", result);
    }
    return entries;
}

std::vector<HistoryEntry> TransferStore::recent(std::size_t limit) const
{
    return readResults(database_->get(), static_cast<std::int64_t>(std::min(limit, maxPageSize)), false);
}

static std::vector<std::string> readOlderLinks(sqlite3* db, HistoryCursor before, bool oldestOnly)
{
    // Use the time/sequence index in reverse for an early exit on startup.
    // No original URL, account credential or private-node descriptor is read here.
    auto query = prepare(db, R"sql(
        SELECT t.transfer_id FROM terminal_transfer t JOIN result_link l USING(transfer_id)
        WHERE (t.finished_at, t.sequence) < (?1, ?2) AND t.direction=0
        AND EXISTS (SELECT 1 FROM result_link)
        AND NOT EXISTS (SELECT 1 FROM result_private p WHERE p.transfer_id=t.transfer_id)
        AND NOT EXISTS (SELECT 1 FROM result_hidden h WHERE h.transfer_id=t.transfer_id AND h.in_history)
        ORDER BY t.finished_at, t.sequence LIMIT ?3
    )sql");
    bindInteger(query.get(), 1, before.finishedAt);
    bindInteger(query.get(), 2, before.sequence);
    bindInteger(query.get(), 3, oldestOnly ? 1 : -1);
    std::vector<std::string> ids;
    int rc;
    while ((rc = sqlite3_step(query.get())) == SQLITE_ROW) ids.push_back(readText(query.get(), 0));
    if (rc != SQLITE_DONE) fail("Read original link references", rc);
    return ids;
}

HistoryPage TransferStore::historyPage(std::size_t limit, std::optional<HistoryCursor> before) const
{
    HistoryPage page;
    if (limit) page.entries = readResults(database_->get(),
        static_cast<std::int64_t>(std::min(limit, maxPageSize)), false, before, &page.older);
    if (!before && page.older) {
        auto oldest = readOlderLinks(database_->get(), *page.older, true);
        if (!oldest.empty()) page.oldestLink = std::move(oldest.front());
    }
    return page;
}

std::vector<std::string> TransferStore::olderLinkIds(HistoryCursor before) const
{
    auto ids = readOlderLinks(database_->get(), before, false);
    std::ranges::reverse(ids);
    return ids;
}

bool TransferStore::hasUploadResult(std::string_view id) const
{
    auto query = prepare(database_->get(),
        "SELECT 1 FROM terminal_transfer WHERE transfer_id=? AND direction=?");
    bindText(query.get(), 1, id);
    bindInteger(query.get(), 2, static_cast<int>(Direction::upload));
    const auto rc = sqlite3_step(query.get());
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) fail("Check committed upload", rc);
    return rc == SQLITE_ROW;
}

std::vector<HistoryEntry> TransferStore::visibleResults(std::optional<Direction> direction) const
{
    return readResults(database_->get(), -1, true, {}, nullptr, direction);
}

// Only drop the shared metadata when neither view nor the credential cleanup needs it.
// SQLite may reuse the highest rowid, so the bulk dismissal watermark must follow it.
static void pruneResults(sqlite3* db, std::string_view id = {})
{
    constexpr auto sql = R"sql(
        DELETE FROM terminal_transfer
        WHERE transfer_id IN (SELECT transfer_id FROM result_hidden WHERE in_history)
        AND (sequence <= (SELECT dismissed_through FROM queue_display WHERE id=1) OR
          transfer_id IN (SELECT transfer_id FROM result_hidden WHERE in_queue))
        AND NOT EXISTS (SELECT 1 FROM result_link WHERE result_link.transfer_id=terminal_transfer.transfer_id)
    )sql";
    if (id.empty()) execute(db, sql);
    else updateById(db, (std::string{sql} + " AND transfer_id=?").c_str(), id);
    if (sqlite3_changes(db))
        execute(db, "UPDATE queue_display SET dismissed_through=min(dismissed_through, "
                    "COALESCE((SELECT max(sequence) FROM terminal_transfer),0));");
}

static bool hideResult(sqlite3* db, const char* statement, std::string_view id)
{
    Transaction tx(db);
    if (!updateById(db, statement, id)) return false;
    updateById(db, "DELETE FROM downloaded_part WHERE transfer_id=? AND "
        "EXISTS(SELECT 1 FROM result_hidden h WHERE h.transfer_id=downloaded_part.transfer_id AND h.in_history)", id);
    updateById(db, "DELETE FROM upload_retry WHERE transfer_id=? AND "
        "EXISTS(SELECT 1 FROM result_hidden h WHERE h.transfer_id=upload_retry.transfer_id AND h.in_queue)", id);
    pruneResults(db, id);
    tx.commit();
    return true;
}

bool TransferStore::markUploadDeleted(std::string_view id, std::string_view owner, std::string_view node)
{
    if (id.empty() || owner.size() != 32 || node.size() != 8) return false;
    auto* db = database_->get();
    auto query = prepare(db, "UPDATE upload_target SET deleted_from_mega=1 "
                             "WHERE transfer_id=? AND owner_key=? AND node=?");
    bindText(query.get(), 1, id);
    bindText(query.get(), 2, owner);
    bindText(query.get(), 3, node);
    return sqlite3_step(query.get()) == SQLITE_DONE && sqlite3_changes(db) == 1;
}

bool TransferStore::dismissResult(std::string_view id)
{
    return hideResult(database_->get(),
        "INSERT INTO result_hidden(transfer_id,in_queue) SELECT transfer_id,1 FROM terminal_transfer "
        "WHERE transfer_id=? ON CONFLICT(transfer_id) DO UPDATE SET in_queue=1", id);
}

bool TransferStore::removeHistory(std::string_view id, DownloadRetention downloads)
{
    if (!recoverDownloadResults(id).empty()) return false;
    if (downloads == DownloadRetention::removeWithHistory)
        return hideResult(database_->get(),
            "INSERT INTO result_hidden(transfer_id,in_history,in_queue) SELECT transfer_id,1,direction=0 "
            "FROM terminal_transfer WHERE transfer_id=? ON CONFLICT(transfer_id) DO UPDATE "
            "SET in_history=1,in_queue=max(result_hidden.in_queue,excluded.in_queue)", id);
    return hideResult(database_->get(),
        "INSERT INTO result_hidden(transfer_id,in_history) SELECT transfer_id,1 FROM terminal_transfer "
        "WHERE transfer_id=? ON CONFLICT(transfer_id) DO UPDATE SET in_history=1", id);
}

void TransferStore::clearHistory(DownloadRetention downloads)
{
    if (!recoverDownloadResults().empty()) throw std::runtime_error("Pending result could not be saved");
    auto* db = database_->get();
    Transaction tx(db);
    execute(db, "DELETE FROM downloaded_part");
    // Cover older entries beyond the desktop's visible page in the same commit.
    auto hide = prepare(db, R"sql(
        INSERT INTO result_hidden(transfer_id,in_history,in_queue)
        SELECT transfer_id,1,?1 AND direction=0 FROM terminal_transfer WHERE 1
        ON CONFLICT(transfer_id) DO UPDATE SET in_history=1,in_queue=max(result_hidden.in_queue,excluded.in_queue)
    )sql");
    bindInteger(hide.get(), 1, downloads == DownloadRetention::removeWithHistory);
    const int code = sqlite3_step(hide.get());
    if (code != SQLITE_DONE) fail("Clear transfer history", code);
    pruneResults(db);
    tx.commit();
}


void TransferStore::dismissResults(std::optional<Direction> direction, std::optional<Outcome> outcome)
{
    auto* db = database_->get();
    Transaction tx(db);
    if (direction || outcome) {
        auto query = prepare(db, R"sql(
            INSERT INTO result_hidden(transfer_id,in_queue)
            SELECT transfer_id,1 FROM terminal_transfer
            WHERE (?1=-1 OR direction=?1) AND (?2=-1 OR outcome=?2)
            AND sequence > COALESCE((SELECT dismissed_through FROM queue_display WHERE id=1),0)
            ON CONFLICT(transfer_id) DO UPDATE SET in_queue=1
        )sql");
        bindInteger(query.get(), 1, direction ? static_cast<int>(*direction) : -1);
        bindInteger(query.get(), 2, outcome ? static_cast<int>(*outcome) : -1);
        const int result = sqlite3_step(query.get());
        if (result != SQLITE_DONE) fail("Dismiss results by direction", result);
    } else {
        execute(db, "INSERT OR REPLACE INTO queue_display(id, dismissed_through) "
                    "SELECT 1, COALESCE(max(sequence), 0) FROM terminal_transfer;");
    }
    execute(db, "DELETE FROM upload_retry WHERE transfer_id IN (SELECT transfer_id FROM result_hidden WHERE in_queue)"
                " OR transfer_id IN (SELECT transfer_id FROM terminal_transfer WHERE sequence <= "
                "(SELECT dismissed_through FROM queue_display WHERE id=1))");
    pruneResults(db);
    tx.commit();
}

std::vector<std::string> TransferStore::dismissedLinks() const
{
    auto query = prepare(database_->get(), R"sql(
        WITH candidates AS (
            SELECT transfer_id FROM result_hidden WHERE in_history
            UNION SELECT transfer_id FROM result_private
        )
        SELECT c.transfer_id FROM candidates AS c
        CROSS JOIN terminal_transfer t ON t.transfer_id=c.transfer_id
        CROSS JOIN result_link l ON l.transfer_id=c.transfer_id
        LEFT JOIN result_hidden h ON h.transfer_id=c.transfer_id
        WHERE t.sequence <= (SELECT dismissed_through FROM queue_display WHERE id=1) OR h.in_queue
    )sql");
    std::vector<std::string> ids;
    int result;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) ids.push_back(readText(query.get(), 0));
    if (result != SQLITE_DONE) fail("Read retired link identifiers", result);
    return ids;
}

static void dropLink(sqlite3* db, std::string_view id)
{
    // A private download has no original public URL. Retire its node descriptor as
    // soon as the retry action disappears, retaining only the local destination.
    updateById(db, "INSERT OR IGNORE INTO history_location SELECT transfer_id,destination FROM download_target "
                   "WHERE transfer_id=? AND NOT EXISTS (SELECT 1 FROM result_hidden h "
                   "WHERE h.transfer_id=download_target.transfer_id AND h.in_history)", id);
    updateById(db, "DELETE FROM result_link WHERE transfer_id = ?", id);
}

void TransferStore::forgetLinks(std::span<const std::string> ids)
{
    if (ids.empty()) return;
    auto* db = database_->get();
    Transaction tx(db);
    for (const auto& id : ids) dropLink(db, id);
    pruneResults(db);
    tx.commit();
}

void TransferStore::forgetLink(std::string_view id)
{
    auto* db = database_->get();
    Transaction tx(db);
    dropLink(db, id);
    pruneResults(db, id);
    tx.commit();
}

bool TransferStore::acceptedDownload(std::string_view id) const
{
    if (!validId(id)) return false;
    auto query = prepare(database_->get(), R"sql(
        SELECT EXISTS(SELECT 1 FROM queued_download WHERE transfer_id=?1 AND state=1)
            OR EXISTS(SELECT 1 FROM terminal_transfer WHERE transfer_id=?1)
    )sql");
    bindText(query.get(), 1, id);
    const int code = sqlite3_step(query.get());
    if (code != SQLITE_ROW) fail("Check saved download", code);
    return sqlite3_column_int(query.get(), 0) != 0;
}

bool TransferStore::prepareDownload(std::string_view id, const std::filesystem::path& destination,
                                    DownloadRoute route, bool privateNode, bool frozen,
                                    const std::filesystem::path& temporaryFolder, std::string_view replacing,
                                    DownloadOrigin origin, bool directFirst, int folderDepth)
{
    if (!replacing.empty() && (!validId(replacing) || replacing == id || !recoverDownloadResults(replacing).empty()))
        return false;
    const auto path = destination.u8string();
    if ((!temporaryFolder.empty() && !core::validTemporaryFolder(temporaryFolder)) ||
        !validId(id) || !destination.is_absolute() || destination.filename().empty() ||
        path.empty() || path.size() > 131072 || path.find(u8'\0') != std::u8string::npos ||
        (privateNode && route != DownloadRoute::standard) ||
        (directFirst && route != DownloadRoute::authorizedProxies) ||
        (route != DownloadRoute::standard && route != DownloadRoute::authorizedProxies)) {
        throw std::invalid_argument("Invalid queued download");
    }
    const auto database = database_->get();
    std::optional<Transaction> admission;
    if (directFirst || privateNode || frozen || !temporaryFolder.empty() || !replacing.empty() ||
        origin != DownloadOrigin::unknown) admission.emplace(database);
    auto query = prepare(database, R"sql(
        INSERT INTO queued_download (transfer_id, destination, state, route, held)
        SELECT ?1, ?2, 0, ?3, ?5
        WHERE (SELECT count(*) FROM queued_download) < ?4
            AND NOT EXISTS (SELECT 1 FROM terminal_transfer WHERE transfer_id = ?1)
        ON CONFLICT(transfer_id) DO NOTHING;
    )sql");
    bindText(query.get(), 1, id);
    bindText(query.get(), 2, {reinterpret_cast<const char*>(path.data()), path.size()});
    bindInteger(query.get(), 3, static_cast<int>(route));
    bindInteger(query.get(), 4, maxQueueRows);
    bindInteger(query.get(), 5, frozen);
    const int result = sqlite3_step(query.get());
    if (result != SQLITE_DONE) {
        fail("Prepare queued download", result);
    }
    if (sqlite3_changes(database) != 1) return false;
    // A missing marker (including every pre-upgrade proxy job) means proxy-only.
    if (directFirst && !updateById(database, "INSERT INTO queued_direct_first VALUES (?)", id)) return false;
    // Keep only the job type here. The node identity belongs in the credential vault.
    if (origin != DownloadOrigin::unknown) {
        auto source = prepare(database, "INSERT INTO queued_origin VALUES (?1,?2)");
        bindText(source.get(), 1, id);
        bindInteger(source.get(), 2, static_cast<int>(origin));
        const int rc = sqlite3_step(source.get());
        if (rc != SQLITE_DONE) fail("Store download origin", rc);
        if (origin == DownloadOrigin::folder && folderDepth > 0 && folderDepth <= 128) {
            auto depth = prepare(database, "INSERT INTO queued_folder_depth VALUES (?1,?2)");
            bindText(depth.get(), 1, id);
            bindInteger(depth.get(), 2, folderDepth);
            const int saved = sqlite3_step(depth.get());
            if (saved != SQLITE_DONE) fail("Store download folder depth", saved);
        }
    }
    if (privateNode && !updateById(database, "INSERT INTO queued_private VALUES (?)", id)) return false;
    // Older versions see a conventional hold, even if they ignore this marker.
    if (frozen && !updateById(database, "INSERT INTO queued_frozen VALUES (?)", id)) return false;
    if (!temporaryFolder.empty()) {
        const auto text = temporaryFolder.u8string();
        auto folder = prepare(database, "INSERT INTO queued_folder VALUES (?1,?2)");
        bindText(folder.get(), 1, id);
        bindText(folder.get(), 2, {reinterpret_cast<const char*>(text.data()), text.size()});
        const int code = sqlite3_step(folder.get());
        if (code != SQLITE_DONE) fail("Store temporary folder", code);
    }
    if (!replacing.empty()) {
        auto replace = prepare(database, "INSERT INTO queued_replacement SELECT ?1,transfer_id "
                                         "FROM result_link WHERE transfer_id=?2");
        bindText(replace.get(), 1, id);
        bindText(replace.get(), 2, replacing);
        const int code = sqlite3_step(replace.get());
        if (code != SQLITE_DONE) fail("Prepare download retry", code);
        if (!sqlite3_changes(database)) return false;
    }
    if (admission) admission->commit();
    return true;
}

void TransferStore::retireIncompleteReplacements()
{
    execute(database_->get(), "UPDATE queued_download SET state=2,destination=NULL WHERE state=0 "
                              "AND transfer_id IN (SELECT transfer_id FROM queued_replacement)");
}

// Commit the new intent and hide only the original queue row together. Keep
// its history and let normal dismissed-link cleanup retire the old credential.
static void commitReplacement(sqlite3* db, std::string_view id)
{
    if (updateById(db, "INSERT INTO result_hidden(transfer_id,in_queue) "
                        "SELECT original,1 FROM queued_replacement WHERE transfer_id=? "
                        "ON CONFLICT(transfer_id) DO UPDATE SET in_queue=1", id))
        updateById(db, "DELETE FROM queued_replacement WHERE transfer_id=?", id);
}

bool TransferStore::setDownloadReady(std::string_view id)
{
    auto* db = database_->get();
    Transaction tx(db);
    if (!updateById(db, "UPDATE queued_download SET state=1 WHERE transfer_id=? AND state=0", id)) return false;
    commitReplacement(db, id);
    tx.commit();
    return true;
}

std::string TransferStore::enableResume(std::string_view id, std::string_view previous,
                                        std::filesystem::path* inheritedFolder, std::string_view recovered)
{
    if (!recovered.empty() && !validId(recovered)) return {};
    if (!validId(id) || (!previous.empty() && !validId(previous))) return {};
    auto* db = database_->get();
    Transaction tx(db);
    // New downloads and older queued links without a workspace use the same path.
    if (!updateById(db, "UPDATE queued_download SET state=1 WHERE transfer_id=? AND state IN (0,1)", id)) return {};
    auto resumeId = std::string{id};
    if (previous.empty() && !recovered.empty()) {
        // Never take over another live queue or history entry's workspace.
        auto owner = prepare(db, "SELECT 1 FROM queued_partial WHERE resume_id=?1 "
                                 "UNION ALL SELECT 1 FROM result_partial WHERE resume_id=?1 LIMIT 1");
        bindText(owner.get(), 1, recovered);
        const int result = sqlite3_step(owner.get());
        if (result == SQLITE_DONE) resumeId = recovered;
        else if (result != SQLITE_ROW) fail("Check recovered workspace ownership", result);
    }
    std::optional<std::filesystem::path> inherited;
    if (!previous.empty()) {
        auto find = prepare(db, R"sql(
            SELECT p.resume_id, w.folder FROM result_partial p
            LEFT JOIN partial_folder w USING(transfer_id)
            JOIN download_target t USING(transfer_id)
            JOIN queued_download q ON q.transfer_id=?1 AND q.destination=t.destination AND q.route=t.route
            WHERE p.transfer_id=?2 AND p.discard=0
              AND EXISTS(SELECT 1 FROM queued_private WHERE transfer_id=?1)
                = EXISTS(SELECT 1 FROM result_private WHERE transfer_id=?2)
        )sql");
        bindText(find.get(), 1, id);
        bindText(find.get(), 2, previous);
        const int code = sqlite3_step(find.get());
        if (code == SQLITE_ROW) {
            resumeId = readText(find.get(), 0);
            if (!validId(resumeId)) throw std::runtime_error("Invalid download workspace");
            // The receipts and their folder must move together, including a
            // retry that predates the preference and used the final directory.
            inherited = readTemporaryFolder(find.get(), 1);
            updateById(db, "DELETE FROM queued_folder WHERE transfer_id=?", id);
            if (!inherited->empty()) {
                auto copy = prepare(db, "INSERT INTO queued_folder SELECT ?1,folder FROM partial_folder WHERE transfer_id=?2");
                bindText(copy.get(), 1, id);
                bindText(copy.get(), 2, previous);
                const int copied = sqlite3_step(copy.get());
                if (copied != SQLITE_DONE) fail("Claim temporary folder", copied);
            }
            forgetPartial(previous);
        } else if (code != SQLITE_DONE) fail("Find download workspace", code);
    }
    auto claim = prepare(db, "INSERT INTO queued_partial VALUES (?1,?2) ON CONFLICT(transfer_id) DO NOTHING");
    bindText(claim.get(), 1, id);
    bindText(claim.get(), 2, resumeId);
    const int code = sqlite3_step(claim.get());
    if (code != SQLITE_DONE) fail("Claim download workspace", code);
    if (!sqlite3_changes(db)) return {};
    commitReplacement(db, id);
    tx.commit();
    if (inheritedFolder && inherited) *inheritedFolder = std::move(*inherited);
    return resumeId;
}

std::vector<PartialCleanup> TransferStore::discardedPartials() const
{
    auto query = prepare(database_->get(), R"sql(
        SELECT p.transfer_id, t.destination, p.resume_id, w.folder FROM result_partial p
        LEFT JOIN partial_folder w USING(transfer_id)
        JOIN download_target t USING(transfer_id) JOIN terminal_transfer r USING(transfer_id)
        WHERE p.discard OR r.sequence <= (SELECT dismissed_through FROM queue_display WHERE id=1)
           OR EXISTS (SELECT 1 FROM result_hidden h WHERE h.transfer_id=p.transfer_id AND h.in_queue)
    )sql");
    std::vector<PartialCleanup> entries;
    int code;
    while ((code = sqlite3_step(query.get())) == SQLITE_ROW) {
        const auto text = readText(query.get(), 1);
        auto id = readText(query.get(), 0);
        auto resumeId = readText(query.get(), 2);
        if (!validId(id) || !validId(resumeId) || text.size() > 131072 || text.find('\0') != text.npos) continue;
        std::filesystem::path path{std::u8string(text.begin(), text.end())};
        if (path.is_absolute() && !path.filename().empty() && path.lexically_normal() == path)
            entries.push_back({std::move(id), std::move(path), std::move(resumeId), readTemporaryFolder(query.get(), 3)});
    }
    if (code != SQLITE_DONE) fail("Read discarded workspaces", code);
    return entries;
}

void TransferStore::forgetPartial(std::string_view id)
{
    updateById(database_->get(), "DELETE FROM result_partial WHERE transfer_id=?", id);
}

bool TransferStore::updateDownloadSchedule(std::string_view id, DownloadSchedule schedule)
{
    if (!validId(id)) {
        throw std::invalid_argument("Invalid transfer ID");
    }
    auto* const db = database_->get();
    Transaction tx(db);
    auto query = prepare(db, R"sql(
        UPDATE queued_download SET held = ?2, prioritized = ?3 WHERE transfer_id = ?1 AND state != 2;
    )sql");
    bindText(query.get(), 1, id);
    bindInteger(query.get(), 2, schedule.held);
    bindInteger(query.get(), 3, schedule.prioritized);
    const auto result = sqlite3_step(query.get());
    if (result != SQLITE_DONE) {
        fail("Update transfer by ID schedule", result);
    }
    if (sqlite3_changes(db) != 1) return false;
    if (!schedule.held || !schedule.frozen)
        updateById(db, "DELETE FROM queued_frozen WHERE transfer_id=?", id);
    tx.commit();
    return true;
}

bool TransferStore::unfreezeDownloads(const std::vector<std::string>& ids)
{
    auto* const db = database_->get();
    Transaction tx(db);
    auto release = prepare(db, "UPDATE queued_download SET held=0 WHERE transfer_id=?1 AND state!=2 "
                               "AND EXISTS(SELECT 1 FROM queued_frozen WHERE transfer_id=?1);");
    auto clear = prepare(db, "DELETE FROM queued_frozen WHERE transfer_id=?;");
    for (const auto& id : ids) {
        if (!validId(id)) return false;
        for (auto* stmt : {release.get(), clear.get()}) {
            bindText(stmt, 1, id);
            if (sqlite3_step(stmt) != SQLITE_DONE) return false;
            sqlite3_reset(stmt);
        }
    }
    tx.commit();
    return true;
}

bool TransferStore::orderDownloads(const std::vector<std::string>& ids)
{
    if (ids.size() < 2) return true;
    auto* const db = database_->get();
    Transaction order(db);
    // Temporary negative keys avoid primary-key collisions. The transaction leaves
    // untouched positions (active, retired or still preparing) exactly where they were.
    auto reserve = prepare(db, "UPDATE queued_download SET sequence=-sequence WHERE transfer_id=? "
                               "AND state!=2 AND sequence>0 RETURNING -sequence;");
    std::vector<sqlite3_int64> positions;
    for (const auto& id : ids) {
        if (!validId(id)) return false;
        bindText(reserve.get(), 1, id);
        if (sqlite3_step(reserve.get()) != SQLITE_ROW) return false;
        positions.push_back(sqlite3_column_int64(reserve.get(), 0));
        if (sqlite3_step(reserve.get()) != SQLITE_DONE) return false;
        sqlite3_reset(reserve.get());
    }
    std::ranges::sort(positions);
    auto assign = prepare(db, "UPDATE queued_download SET sequence=?2 WHERE transfer_id=?1 AND sequence<0;");
    for (std::size_t i = 0; i < ids.size(); ++i) {
        bindText(assign.get(), 1, ids[i]);
        bindInteger(assign.get(), 2, positions[i]);
        if (sqlite3_step(assign.get()) != SQLITE_DONE || sqlite3_changes(db) != 1) return false;
        sqlite3_reset(assign.get());
    }
    order.commit();
    return true;
}

bool TransferStore::retireDownload(std::string_view id)
{
    return updateById(database_->get(),
                          "UPDATE queued_download SET state = 2, destination = NULL WHERE transfer_id = ? AND state != 2;", id);
}

bool TransferStore::forgetRetiredDownload(std::string_view id)
{
    return updateById(database_->get(),
                          "DELETE FROM queued_download WHERE transfer_id = ? AND state = 2;", id);
}

void TransferStore::rememberWait(const DownloadWait& wait, std::string_view exhaustedId,
                                 std::int64_t directAfterMs)
{
    std::optional<Transaction> tx;
    if (!exhaustedId.empty()) {
        if (wait.status != 509 || !validId(exhaustedId) || directAfterMs <= wait.untilMs)
            throw std::invalid_argument("Invalid direct quota");
        tx.emplace(database_->get());
        // Move only an existing direct-first grant. A plain proxy job, including
        // one from an older profile, must never acquire permission from a timer.
        auto recheck = prepare(database_->get(), R"sql(
            INSERT INTO queued_direct_recheck(transfer_id, retry_ms)
            SELECT transfer_id, ?2 FROM queued_download
            WHERE transfer_id=?1 AND route=1 AND
              (EXISTS(SELECT 1 FROM queued_direct_first WHERE transfer_id=?1)
               OR EXISTS(SELECT 1 FROM queued_direct_recheck WHERE transfer_id=?1))
            ON CONFLICT(transfer_id) DO UPDATE SET retry_ms=max(retry_ms,excluded.retry_ms);
        )sql");
        bindText(recheck.get(), 1, exhaustedId);
        bindInteger(recheck.get(), 2, directAfterMs);
        const auto result = sqlite3_step(recheck.get());
        if (result != SQLITE_DONE) fail("Save direct recheck", result);
        updateById(database_->get(), "DELETE FROM queued_direct_first WHERE transfer_id=?", exhaustedId);
    }
    if (!validId(wait.scope) || (wait.status != 429 && wait.status != 509) ||
        wait.untilMs <= 0 || !wait.attempts || wait.attempts > 3)
        throw std::invalid_argument("Invalid service delay");
    auto query = prepare(database_->get(), R"sql(
        INSERT INTO download_wait(scope, status, until_ms, attempts) VALUES (?1, ?2, ?3, ?4)
        ON CONFLICT(scope) DO UPDATE SET status=excluded.status,
            until_ms=excluded.until_ms, attempts=excluded.attempts
        WHERE excluded.until_ms > download_wait.until_ms;
    )sql");
    bindText(query.get(), 1, wait.scope);
    bindInteger(query.get(), 2, wait.status);
    bindInteger(query.get(), 3, wait.untilMs);
    bindInteger(query.get(), 4, wait.attempts);
    const auto rc = sqlite3_step(query.get());
    if (rc != SQLITE_DONE) fail("Save download wait", rc);
    if (tx) tx->commit();
}

void TransferStore::retryDirectQuota(std::string_view scope, std::int64_t nowMs)
{
    auto* db = database_->get();
    Transaction tx(db);
    updateById(db, "DELETE FROM download_wait WHERE scope=? AND status=509", scope);
    // Only jobs with an existing direct-first grant have a recheck row.
    auto query = prepare(db, "UPDATE queued_direct_recheck SET retry_ms=?1 WHERE retry_ms>?1");
    bindInteger(query.get(), 1, nowMs);
    const auto rc = sqlite3_step(query.get());
    if (rc != SQLITE_DONE) fail("Retry direct quota", rc);
    tx.commit();
}

std::vector<DownloadWait> TransferStore::loadWaits(std::int64_t nowMs)
{
    auto* const db = database_->get();
    auto purge = prepare(db, "DELETE FROM download_wait WHERE until_ms <= ?1");
    bindInteger(purge.get(), 1, nowMs);
    const auto rc = sqlite3_step(purge.get());
    if (rc != SQLITE_DONE) fail("Expire download waits", rc);
    auto query = prepare(db, "SELECT scope, status, until_ms, attempts FROM download_wait");
    std::vector<DownloadWait> waits;
    int result;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) {
        auto key = readText(query.get(), 0);
        const auto status = sqlite3_column_int(query.get(), 1);
        const auto until = sqlite3_column_int64(query.get(), 2);
        const auto attempts = sqlite3_column_int(query.get(), 3);
        if (validId(key) && (status == 429 || status == 509) && until > nowMs && attempts >= 1 && attempts <= 3)
            waits.push_back({std::move(key), status, until, static_cast<unsigned>(attempts)});
    }
    if (result != SQLITE_DONE) fail("Read download waits", result);
    return waits;
}

std::vector<QueuedDownload> TransferStore::downloads() const
{
    auto query = prepare(database_->get(), R"sql(
        SELECT transfer_id, destination, state, route, held, prioritized,
               EXISTS(SELECT 1 FROM queued_private AS p WHERE p.transfer_id = queued_download.transfer_id),
               EXISTS(SELECT 1 FROM queued_frozen AS f WHERE f.transfer_id = queued_download.transfer_id),
               (SELECT resume_id FROM queued_partial p WHERE p.transfer_id=queued_download.transfer_id),
               (SELECT folder FROM queued_folder w WHERE w.transfer_id=queued_download.transfer_id),
               (SELECT origin FROM queued_origin o WHERE o.transfer_id=queued_download.transfer_id),
               EXISTS(SELECT 1 FROM queued_direct_first d WHERE d.transfer_id=queued_download.transfer_id),
               (SELECT retry_ms FROM queued_direct_recheck r WHERE r.transfer_id=queued_download.transfer_id),
               (SELECT depth FROM queued_folder_depth d WHERE d.transfer_id=queued_download.transfer_id)
          FROM queued_download ORDER BY sequence;
    )sql");
    std::vector<QueuedDownload> entries;
    int result;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) {
        auto id = readText(query.get(), 0);
        const auto state = sqlite3_column_int(query.get(), 2);
        const auto route = sqlite3_column_int(query.get(), 3);
        const auto held = sqlite3_column_int(query.get(), 4);
        const auto prioritized = sqlite3_column_int(query.get(), 5);
        const bool privateNode = sqlite3_column_int(query.get(), 6) != 0;
        auto resumeId = sqlite3_column_type(query.get(), 8) == SQLITE_NULL ? std::string{} : readText(query.get(), 8);
        if ((!resumeId.empty() && !validId(resumeId)) || !validId(id) || state < 0 || state > 2 || route < 0 || route > 1 ||
            (privateNode && route != 0) || held < 0 || held > 1 || prioritized < 0 || prioritized > 1) {
            throw std::runtime_error("Invalid persisted download state");
        }
        if (state == static_cast<int>(QueueState::retiring)) {
            entries.push_back({std::move(id), {}, QueueState::retiring});
            continue;
        }
        const auto text = readText(query.get(), 1);
        auto destination = std::filesystem::path{std::u8string(text.begin(), text.end())};
        if (!destination.is_absolute() || destination.filename().empty() ||
            text.size() > 131072 || text.find('\0') != std::string::npos) {
            throw std::runtime_error("Invalid persisted download");
        }
        entries.push_back({std::move(id), std::move(destination),
                           static_cast<QueueState>(state), static_cast<DownloadRoute>(route),
                           {held == 1, prioritized == 1, held == 1 && sqlite3_column_int(query.get(), 7) != 0}, privateNode,
                           std::move(resumeId), readTemporaryFolder(query.get(), 9),
                           static_cast<DownloadOrigin>(sqlite3_column_int(query.get(), 10)),
                           route == 1 && sqlite3_column_int(query.get(), 11) != 0,
                           route == 1 ? sqlite3_column_int64(query.get(), 12) : 0, sqlite3_column_int(query.get(), 13)});
    }
    if (result != SQLITE_DONE) {
        fail("Read queued downloads", result);
    }
    return entries;
}

} // namespace mb2::persistence
