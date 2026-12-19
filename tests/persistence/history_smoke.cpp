#include <algorithm>
#include "persistence/transfer_store.hpp"

#include <sqlite3.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace mb2::persistence;
using namespace std::chrono_literals;

class ScratchDirectory {
public:
    ScratchDirectory()
    {
        const auto temporary = fs::temp_directory_path();
        std::random_device random;
        for (int attempt = 0; attempt < 8; ++attempt) {
            path = temporary / ("mb2-history-test-" + std::to_string(random()));
            if (fs::create_directory(path)) {
                return;
            }
        }
        throw std::runtime_error("Cannot create history smoke test directory");
    }

    ~ScratchDirectory() { if (!cleaned) cleanup(); }

    bool cleanup()
    {
        std::error_code error;
        fs::remove(path / "stress.sqlite", error);
        fs::remove(path / "usage.sqlite", error);
        fs::remove(path / "cancel.sqlite", error);
        fs::remove(path / "pages.sqlite", error);
        fs::remove(path / "frozen.sqlite", error);
        fs::remove(path / "history.sqlite", error);
        fs::remove(path / "retries.sqlite", error);
        fs::remove(path / "report-removal.sqlite", error);
        fs::remove(path / "partials.sqlite", error);
        fs::remove(path / "recovered-session.db", error);
        fs::remove(path / "replacement.sqlite", error);
        fs::remove(path / "queue.sqlite", error);
        fs::remove(path / "legacy.sqlite", error);
        fs::remove(path / "legacy-route.sqlite", error);
        fs::remove(path / "directory-alias", error);
        fs::remove(path / "aliased.sqlite", error);
        fs::remove(path / "database-alias.sqlite", error);
        cleaned = fs::remove(path, error);
        return cleaned;
    }

    fs::path path;
    bool cleaned = false;
};

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verifyReportRemoval(const fs::path& path)
{
    using Data = TransferStore::UploadData;
    TransferStore store{path};
    store.createUploadVault(Data::retry, std::string(32,'d'));
    store.createUploadVault(Data::report, std::string(32,'e'));
    const auto now = std::chrono::sys_seconds{202s};
    const std::byte opaque[]{std::byte{1}, std::byte{2}};
    const HistoryEntry retry{std::string(32,'1'), now, Direction::upload, Outcome::failed, 0, "part.bin"};
    const HistoryEntry done{std::string(32,'2'), now, Direction::upload, Outcome::completed, 2, "part.bin"};
    const HistoryEntry later{std::string(32,'3'), now, Direction::upload, Outcome::completed, 2, "part.bin"};
    const HistoryEntry down{std::string(32,'4'), now, Direction::download, Outcome::completed, 2, "part.bin"};
    store.record(retry, false, opaque, true, opaque);
    store.record(done, false, {}, true, opaque);
    store.record(down);
    const std::string shown[]{retry.transferId, done.transferId};
    store.record(later, false, {}, true, opaque);
    const auto file = path.u8string();
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(reinterpret_cast<const char*>(file.c_str()), &raw, SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, &sqlite3_close);
    require(rc == SQLITE_OK && sqlite3_exec(raw,
        "CREATE TRIGGER stop_clear BEFORE DELETE ON upload_report WHEN OLD.transfer_id LIKE '2%' "
        "BEGIN SELECT RAISE(ABORT,'test'); END", nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot inject report failure");
    bool failed = false;
    try { store.clearUploadReport(shown); } catch (const std::runtime_error&) { failed = true; }
    int count = 0;
    store.visitUploadData(Data::report, [&](auto, auto) { ++count; });
    require(failed && count == 3 && sqlite3_exec(raw, "DROP TRIGGER stop_clear", nullptr, nullptr, nullptr) == SQLITE_OK,
            "Incomplete report removal did not roll back");
    store.clearUploadReport(shown);
    TransferStore reopened{path};
    require(!reopened.uploadVault(Data::retry).empty && reopened.recent(5).size() == 4,
            "Clearing the upload report erased a history retry");
    std::string report;
    reopened.visitUploadData(Data::report, [&](auto id, auto) { report += id; });
    require(report == later.transferId, "Clearing a report erased a later completion");
    const auto rows = reopened.visibleResults();
    require(rows.size() == 3 && std::ranges::count(rows, true, &HistoryEntry::reportCleared) == 1 &&
            std::ranges::find(rows, true, &HistoryEntry::reportCleared)->transferId == retry.transferId,
            "The report returned after restart or hid another result");
    reopened.clearHistory();
    require(reopened.uploadVault(Data::retry).empty && reopened.visibleResults().size() == 2,
            "Retained an orphan retry or lost another upload report");
    const std::string last[]{later.transferId};
    reopened.clearUploadReport(last);
    require(reopened.uploadVault(Data::report).empty && reopened.visibleResults().size() == 1 &&
            reopened.visibleResults().front().transferId == down.transferId, "History-first cleanup affected another row");
    std::cout << "Report cleanup: rollback, snapshot, restart, retry and both removal orders passed\n";
}

void verifyUploadRetries(const fs::path& path)
{
    using Data = TransferStore::UploadData;
    TransferStore store{path};
    const auto now = std::chrono::sys_seconds{202s};
    HistoryEntry failed{std::string(32,'1'), now, Direction::upload, Outcome::failed, 0, "part.bin"};
    HistoryEntry cancelled{std::string(32,'2'), now, Direction::upload, Outcome::cancelled, 0, "folder"};
    cancelled.origin = DownloadOrigin::folder;
    const std::byte opaque[]{std::byte{1}, std::byte{}, std::byte{3}};
    const auto remaining = [&] {
        std::string ids;
        TransferStore{path}.visitUploadData(Data::retry, [&](auto id, auto blob) {
            require(blob.size() == 3 && blob[0] == opaque[0] && blob[1] == opaque[1] && blob[2] == opaque[2],
                    "Retry bytes changed");
            ids += id.front();
        });
        return ids;
    };
    bool rolledBack = false;
    try { store.record(failed, false, opaque); } catch (const std::runtime_error&) { rolledBack = true; }
    require(rolledBack && store.recent(4).empty(), "Failed retry save committed an incomplete attempt");
    const auto key = std::string(32, 'f');
    store.createUploadVault(Data::retry, key);
    rolledBack = false;
    try { store.record(failed, false, opaque, true, opaque); } catch (const std::runtime_error&) { rolledBack = true; }
    require(rolledBack && remaining().empty() && store.recent(4).empty(), "Report and retry did not roll back together");
    store.createUploadVault(Data::report, std::string(32,'d'));
    require(store.record(failed, false, opaque, true, opaque).inserted &&
            store.record(cancelled, false, opaque, true, opaque).inserted &&
            !store.record(failed, false, {opaque, 1}).inserted && remaining().size() == 2 &&
            store.uploadVault(Data::retry).keyId == key && !store.uploadVault(Data::retry).empty, "Failed to retain individual attempts");
    const auto restored = TransferStore{path}.recent(4);
    require(restored.size() == 2 && restored.front().origin == DownloadOrigin::folder &&
            restored.back().origin == DownloadOrigin::unknown, "Folder type changed after reopening history");
    require(store.removeHistory(failed.transferId) && remaining().size() == 2, "History removal erased a visible retry");
    store.dismissResults(Direction::download);
    require(remaining().size() == 2, "Download dismissal erased uploads");
    store.dismissResults(Direction::upload, Outcome::cancelled);
    require(remaining() == "1" && store.recent(4).size() == 1, "Cancel filter removed the wrong retry");
    unsigned reports = 0;
    store.visitUploadData(Data::report, [&](auto id, auto blob) {
        ++reports;
        require(id == failed.transferId && blob.size() == sizeof(opaque), "Report matched the wrong result");
    });
    require(reports == 1, "Report lost or retained after dismissal");
    require(store.dismissResult(failed.transferId) && store.uploadVault(Data::retry).empty, "Retry survived single dismissal");
    failed.transferId.back() = 'a';
    require(store.record(failed, false, opaque).inserted, "Cannot save new retry");
    store.dismissResults();
    require(store.uploadVault(Data::report).empty, "Report survived dismissal");
    store.removeEmptyUploadVault(Data::report, std::string(32,'d'));
    store.removeEmptyUploadVault(Data::retry, key);
    require(store.uploadVault(Data::retry).keyId.empty() && remaining().empty(), "Retry survived bulk dismissal");
    std::cout << "Retry archive: rollback, replay, independent history and filtered cleanup passed\n";
}

void verifyFrozen(const fs::path& filename)
{
    const auto target = filename.parent_path() / "data.bin";
    constexpr auto a = "1123456789abcdef0123456789abcdef";
    constexpr auto b = "2123456789abcdef0123456789abcdef";
    constexpr auto c = "3123456789abcdef0123456789abcdef";
    {
        TransferStore store(filename);
        store.rememberWait({a, 509, 1800000001000LL, 2});
        store.rememberWait({a, 429, 1800000000000LL, 1});
        store.rememberWait({b, 429, 1800000000000LL, 1});
        try {
            store.rememberWait({"raw link", 429, 1800000000000LL, 1});
            throw std::runtime_error("Accepted a non-opaque service identifier");
        } catch (const std::invalid_argument&) {}
    }
    {
        TransferStore store(filename);
        auto waits = store.loadWaits(1800000000000LL);
        require(waits.size() == 1 && waits[0].scope == a && waits[0].status == 509 &&
                waits[0].untilMs == 1800000001000LL && waits[0].attempts == 2 &&
                store.loadWaits(1800000001000LL).empty(), "Download waits did not survive restart or expire");
        require(store.prepareDownload(a, target, DownloadRoute::standard, true, true, {}, {}, DownloadOrigin::folder, false, 2) &&
                store.setDownloadReady(a) && store.updateDownloadSchedule(a, {true, true, true}) &&
                store.prepareDownload(b, target, DownloadRoute::standard, false, true) &&
                store.prepareDownload(c, target, DownloadRoute::authorizedProxies, false, true) &&
                store.updateDownloadSchedule(c, {false, false}) && store.updateDownloadSchedule(c, {true, false}),
                "Failed to persist frozen queue");
    }
    TransferStore reopened(filename);
    auto rows = reopened.downloads();
    require(rows.size() == 3 && rows[0].privateNode && rows[0].folderDepth == 2 && !rows[1].folderDepth &&
            rows[0].schedule == DownloadSchedule{true, true, true} &&
            rows[1].schedule.frozen && rows[2].schedule == DownloadSchedule{true, false}, "Lost hold type");
    require(!reopened.unfreezeDownloads({a, "invalid"}) && reopened.downloads()[0].schedule.frozen,
            "Incomplete unfreeze was not rolled back");
    require(reopened.unfreezeDownloads({a, c}), "Could not unfreeze group");
    rows = reopened.downloads();
    require(rows[0].schedule == DownloadSchedule{false, true} && rows[1].schedule.frozen &&
            rows[2].schedule.held, "Batch release changed priority, a later arrival or a manual hold");
}

void verifyEncryptedUsage(const fs::path& path)
{
    using Data = TransferStore::UploadData;
    { TransferStore initial(path); }
    const auto file = path.u8string();
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(reinterpret_cast<const char*>(file.c_str()), &raw,
                                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> observer(raw, &sqlite3_close);
    const auto sql = [&](const char* command) {
        require(sqlite3_exec(raw, command, nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot stage usage test");
    };
    require(rc == SQLITE_OK, "Cannot open usage test");
    // Simulate an existing profile without a usage summary.
    sql("DROP TRIGGER usage_upload_report_insert; DROP TRIGGER usage_upload_report_delete;"
        "DROP TRIGGER usage_upload_report_update; DELETE FROM blob_usage WHERE name='upload_report';"
        "BEGIN; WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<9998) "
        "INSERT INTO terminal_transfer(transfer_id,finished_at,direction,outcome,bytes,file_name) "
        "SELECT printf('%032x',i),10,1,0,10,'test.bin' FROM n;"
        "INSERT INTO upload_report SELECT transfer_id,zeroblob(128) FROM terminal_transfer; COMMIT;");
    TransferStore db(path);
    db.createUploadVault(Data::report, std::string(32,'d'));
    db.createUploadVault(Data::retry, std::string(32,'e'));
    const auto now = std::chrono::sys_seconds{202s};
    const std::byte opaque[]{std::byte{1}, std::byte{2}};
    const HistoryEntry retry{std::string(32,'a'), now, Direction::upload, Outcome::failed, 0, "part.bin"};
    const HistoryEntry second{std::string(32,'b'), now, Direction::upload, Outcome::completed, 2, "part.bin"};
    const HistoryEntry last{std::string(32,'c'), now, Direction::upload, Outcome::completed, 2, "part.bin"};
    require(db.record(retry, false, opaque, true, opaque).inserted &&
            db.record(second, false, {}, true, opaque).inserted, "Cannot fill report storage");
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 32; ++i) {
        bool full = false;
        try { db.record(last, false, {}, true, opaque); } catch (const std::runtime_error&) { full = true; }
        require(full && !db.hasUploadResult(last.transferId), "Over-limit insert partially committed");
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "History: 32 full report checks in "
              << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << " us\n";
    const std::string drop[]{second.transferId};
    db.clearUploadReport(drop);
    require(db.record(last, false, {}, true, opaque).inserted, "Removed report did not free capacity");
    const auto checkUsage = [&] {
        sqlite3_stmt* statement = nullptr;
        const auto code = sqlite3_prepare_v2(raw,
            "SELECT count(*) FROM blob_usage WHERE "
            "(name='upload_report' AND items=(SELECT count(*) FROM upload_report) AND "
            "bytes=(SELECT coalesce(sum(length(data)),0) FROM upload_report)) OR "
            "(name='upload_retry' AND items=(SELECT count(*) FROM upload_retry) AND "
            "bytes=(SELECT coalesce(sum(length(data)),0) FROM upload_retry))", -1, &statement, nullptr);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> result(statement, &sqlite3_finalize);
        require(code == SQLITE_OK && sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int(statement, 0) == 2,
                "Stored usage does not match encrypted data");
    };
    checkUsage();
    sql("BEGIN; UPDATE upload_report SET data=zeroblob(55) WHERE transfer_id LIKE 'a%';"
        "DELETE FROM upload_retry; ROLLBACK;");
    checkUsage();
    sql("PRAGMA foreign_keys=ON; UPDATE upload_report SET data=zeroblob(55) WHERE transfer_id LIKE 'a%'");
    checkUsage();
    sql("DELETE FROM terminal_transfer WHERE transfer_id LIKE 'a%'");
    checkUsage();
    { TransferStore reopened(path); }
    checkUsage();
}

void verifyCancelledBatch(const fs::path& path)
{
    TransferStore db(path);
    const auto file = path.u8string();
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(reinterpret_cast<const char*>(file.c_str()), &raw, SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> observer(raw, &sqlite3_close);
    const auto sql = [&](const char* command) {
        require(sqlite3_exec(raw, command, nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot stage cancellation test");
    };
    require(rc == SQLITE_OK, "Cannot open cancellation test");
    const std::string first(32, 'f');
    require(db.prepareDownload(first, path.parent_path() / "data.bin") && db.setDownloadReady(first),
            "Cannot seed download batch");
    sql("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<127) "
        "INSERT INTO queued_download(transfer_id,destination,state) SELECT printf('%032x',i),"
        "(SELECT destination FROM queued_download LIMIT 1),1 FROM n");
    std::vector<HistoryEntry> jobs;
    for (const auto& job : db.downloads())
        jobs.push_back({job.transferId, std::chrono::sys_seconds{100s}, Direction::download,
                        Outcome::cancelled, 0, "data.bin"});
    require(jobs.size() == 128, "Missing pending downloads");
    sql("CREATE TRIGGER reject_download BEFORE INSERT ON terminal_transfer WHEN NEW.transfer_id LIKE '%40' "
        "BEGIN SELECT RAISE(ABORT,'error'); END");
    bool rejected = false;
    try { db.recordCancelledDownloads(jobs, true); } catch (const std::runtime_error&) { rejected = true; }
    require(rejected && db.recent(128).empty() && db.downloads().size() == jobs.size(),
            "Rejected batch partially committed");
    sql("DROP TRIGGER reject_download");
    const auto start = std::chrono::steady_clock::now();
    const auto results = db.recordCancelledDownloads(jobs, true);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "History: 128 queued cancellations in "
              << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << " us\n";
    const auto recent = db.recent(jobs.size());
    require(results.size() == jobs.size() && recent.size() == jobs.size() && db.downloads().empty(),
            "Cancellation count changed");
    for (std::size_t i = 0; i < jobs.size(); ++i)
        require(results[i].inserted && !results[i].retiredDownload && recent[i].hasLink &&
                recent[i].transferId == jobs[jobs.size() - 1 - i].transferId, "Lost cancellation, original or order");
    const auto repeated = db.recordCancelledDownloads(jobs, true);
    require(std::ranges::none_of(repeated, &RecordedHistory::inserted) && db.recent(129).size() == jobs.size(),
            "A replay duplicated a cancelled download");
}

void verifyPages(const fs::path& filename)
{
    TransferStore db(filename);
    const auto file = filename.parent_path() / "data.bin";
    const auto add = [&](char ch, bool privateNode, int second = 100) {
        const std::string id(32, ch);
        const HistoryEntry entry{id, std::chrono::sys_seconds{std::chrono::seconds{second}},
                                 Direction::download, Outcome::cancelled, 0, "data.bin"};
        require(db.prepareDownload(id, file, DownloadRoute::standard, privateNode) && db.setDownloadReady(id) &&
                db.record(entry, true).inserted, "Cannot stage paged history");
        return id;
    };
    const auto oldest = add('1', false, 90);
    const auto hidden = add('2', false);
    const auto secret = add('3', true);
    const auto middle = add('4', false);
    const auto anchor = add('5', false);
    const auto newest = add('6', false, 120);
    require(db.removeHistory(hidden) && db.dismissResult(middle), "Cannot stage independent visibility");
    const auto first = db.historyPage(2);
    require(first.entries.size() == 2 && first.entries[0].transferId == newest &&
            first.entries[1].transferId == anchor && first.older &&
            first.oldestLink == oldest && db.olderLinkIds(*first.older) == std::vector<std::string>{middle, oldest},
            "Off-screen originals missing, duplicated or included a private or removed source");
    require(db.removeHistory(anchor), "Could not remove cursor");
    add('7', false, 130);
    const auto next = db.historyPage(2, first.older);
    require(next.entries.size() == 2 && next.entries[0].transferId == middle && next.entries[1].transferId == secret &&
            next.entries[1].visibleTarget && next.entries[1].visibleTarget->privateNode &&
            next.oldestLink.empty() && next.older && db.olderLinkIds(*next.older) == std::vector<std::string>{oldest}, "Changing the first page shifted a later page");
    const auto last = db.historyPage(1, next.older);
    require(last.entries.size() == 1 && last.entries.front().transferId == oldest && !last.older &&
            !db.historyPage(0).older && db.historyPage(0).entries.empty(), "Bad end of history");
    db.clearHistory();
    require(db.olderLinkIds(*first.older).empty() && db.historyPage(2, first.older).entries.empty(), "Cleared history came back on a later page");
}

void verifyLifecycle(const fs::path& filename)
{
    std::set<std::string> history, visible;
    std::mt19937 rng(1018);
    int serial = 0;
    for (int pass = 0; pass < 24; ++pass) {
        TransferStore store(filename);
        const auto pick = [&](const auto& rows) {
            return *std::next(rows.begin(), rng() % rows.size());
        };
        for (int step = 0; step < 32; ++step) {
            const auto operation = rng() % 32;
            if (operation == 0) {
                store.clearHistory();
                history.clear();
            } else if (operation == 1) {
                store.dismissResults();
                visible.clear();
            } else if (operation < 10 && !history.empty()) {
                const auto id = pick(history);
                require(store.removeHistory(id), "History removal failed after reopen");
                history.erase(id);
            } else if (operation < 18 && !visible.empty()) {
                const auto id = pick(visible);
                require(store.dismissResult(id), "Result removal failed after reopen");
                visible.erase(id);
            } else {
                auto id = std::to_string(++serial);
                id.insert(0, 32 - id.size(), '0');
                const HistoryEntry job{id, std::chrono::sys_seconds{150s}, Direction::download,
                    rng() % 2 ? Outcome::completed : Outcome::cancelled, 0, "same.bin"};
                require(store.record(job).inserted && !store.record(job).inserted, "Terminal event duplicated");
                history.insert(id);
                visible.insert(id);
            }
            const auto matches = [](const auto& records, const auto& expected) {
                std::set<std::string> ids;
                for (const auto& record : records) ids.insert(record.transferId);
                return records.size() == ids.size() && ids == expected;
            };
            if (!matches(store.recent(1000), history) || !matches(store.visibleResults(), visible))
                throw std::runtime_error("History drift seed=1018 step=" + std::to_string(pass * 32 + step));
        }
    }
}

void verifyHistory(const fs::path& filename)
{
    const auto finished = std::chrono::sys_seconds{150s};
    constexpr std::int64_t fileSize = 5LL * 1024 * 1024 * 1024;
    const HistoryEntry completed{"0123456789abcdef0123456789abcdef", finished,
                                 Direction::download, Outcome::completed, fileSize, "á.bin"};
    const HistoryEntry cancelled{"0123456789abcdef0123456789abcdea", finished,
                                 Direction::download, Outcome::cancelled, 0, "cancelled.bin"};

    {
        TransferStore firstWriter(filename);
        TransferStore secondWriter(filename);
        require(firstWriter.record(completed).inserted, "First transfer was not recorded");
        require(secondWriter.record(cancelled).inserted, "Second transfer was not recorded");
        auto duplicate = completed;
        duplicate.outcome = Outcome::failed;
        require(!secondWriter.record(duplicate).inserted, "Duplicate changed a terminal result");
    }
    TransferStore reopened(filename);
    const auto entries = reopened.recent(3);
    require(entries.size() == 2, "History was not durable");
    require(entries[0].transferId == cancelled.transferId, "Equal timestamps were not ordered");
    require(entries[1].fileName == completed.fileName && entries[1].bytes == fileSize &&
                entries[1].outcome == Outcome::completed,
            "History lost Unicode, 64-bit size, or the terminal outcome");
    require(reopened.recent(0).empty() && reopened.recent(1).size() == 1,
            "History result limits were ignored");
    auto twin = cancelled;
    twin.transferId.back() = 'b';
    require(reopened.record(twin).inserted && reopened.dismissResult(cancelled.transferId) &&
            reopened.visibleResults().size() == 2 && reopened.visibleResults()[0].transferId == twin.transferId &&
            reopened.recent(3).size() == 3, "Queue removal matched a name or cleared history");
    require(reopened.removeHistory(twin.transferId) && reopened.recent(3).size() == 2 &&
            reopened.visibleResults().size() == 2, "History removal affected the queue");
    reopened.dismissResults();
    require(reopened.removeHistory(cancelled.transferId) && reopened.removeHistory(completed.transferId) &&
            reopened.recent(3).empty(), "Retained history after removal");
    twin.transferId.back() = 'c';
    require(reopened.record(twin).inserted && TransferStore{filename}.visibleResults().size() == 1,
            "Clearing both views hid a new result");
    reopened.dismissResults();
    const auto target = filename.parent_path() / fs::path{u8"España.bin"};
    for (auto outcome : {Outcome::failed, Outcome::cancelled, Outcome::completed}) {
        ++twin.transferId.back();
        twin.outcome = outcome;
        require(reopened.prepareDownload(twin.transferId, target, DownloadRoute::authorizedProxies) &&
                reopened.setDownloadReady(twin.transferId) && reopened.record(twin, true).inserted,
                "Could not record a retained link");
        const auto visible = TransferStore{filename}.visibleResults();
        require(visible.size() == 1 && visible.front().hasLink && reopened.recent(1).front().visibleTarget,
                "Missing location in transfers or history");
        const auto& saved = visible.front().visibleTarget;
        require(saved && saved->destination == target && saved->route == DownloadRoute::authorizedProxies,
                "Restart lost a visible download folder or proxy requirement");
        require(reopened.dismissResult(twin.transferId), "Could not dismiss a retryable result");
        require(reopened.dismissedLinks().empty() && reopened.recent(1).front().hasLink &&
                reopened.recent(1).front().visibleTarget->destination == target,
                "Hiding the transfer removed the original link from history");
        require(reopened.removeHistory(twin.transferId) &&
                reopened.dismissedLinks() == std::vector<std::string>{twin.transferId},
                "History removal left a protected source with no visible owner");
        reopened.forgetLink(twin.transferId);
        require(reopened.dismissedLinks().empty(), "Retained credentials after dismissal");
    }
    twin.transferId = "45010203040506070809101112131415";
    require(reopened.prepareDownload(twin.transferId, target, DownloadRoute::standard, true) &&
            TransferStore{filename}.downloads().front().privateNode &&
            reopened.setDownloadReady(twin.transferId) && reopened.record(twin, true).inserted,
            "Could not move a private descriptor from queue to results");
    const auto saved = TransferStore{filename}.visibleResults();
    require(saved.size() == 1 && saved.front().visibleTarget && saved.front().visibleTarget->privateNode,
            "Lost private download marker after restart");
    require(reopened.dismissResult(twin.transferId), "Private result removal failed");
    reopened.forgetLink(twin.transferId);
    constexpr auto disposable = "75010203040506070809101112131415";
    require(reopened.prepareDownload(disposable, target, DownloadRoute::standard, true) &&
            reopened.retireDownload(disposable) && reopened.forgetRetiredDownload(disposable) &&
            reopened.prepareDownload(disposable, target) && !reopened.downloads().front().privateNode,
            "Orphan private marker survived cleanup");
}

void verifyPartialRecovery(const fs::path& path)
{
    const std::string first(32, '1'), other(32, '2'), next(32, '3'), last(32,'4'), legacy(32,'5');
    const auto target = path.parent_path() / "data.bin";
    {
        TransferStore queue{path.parent_path() / "recovered-session.db"};
        const std::string workspace(32, '9');
        require(queue.prepareDownload(first, target) && queue.enableResume(first, {}, nullptr, workspace) == workspace,
                "Re-entered source did not claim local receipts");
        require(queue.record(HistoryEntry{first, std::chrono::sys_seconds{150s}, Direction::download,
                             Outcome::failed, 42, "data.bin"}, true, {}, false).inserted &&
                queue.discardedPartials().empty(), "Failed download discarded receipts");
        require(queue.prepareDownload(other, path.parent_path() / "other.bin") &&
                queue.enableResume(other, {}, nullptr, workspace) == other, "Stole a pending retry workspace");
        require(queue.prepareDownload(next, target) && queue.enableResume(next, first) == workspace,
                "Retry did not claim failed download progress");
    }
    const auto folder = path.parent_path() / u8"carpeta temporal á";
    const auto cancelled = [](const std::string& id) {
        return HistoryEntry{id, std::chrono::sys_seconds{150s}, Direction::download,
                            Outcome::cancelled, 42, "data.bin"};
    };
    {
        TransferStore queue{path};
        try {
            queue.prepareDownload(first, target, DownloadRoute::standard, false, false, "../relative");
            throw std::runtime_error("Relative workspace accepted");
        } catch (const std::invalid_argument&) {}
        require(queue.prepareDownload(first, target, DownloadRoute::standard, false, false, folder)
                && queue.enableResume(first) == first,
                "Could not enable restart recovery");
        require(queue.enableResume(first).empty() && queue.downloads().at(0).resumeId == first,
                "Repeated admission changed ownership");
    }
    {
        TransferStore queue{path};
        require(queue.downloads().at(0).temporaryFolder == folder &&
                queue.downloads().at(0).resumeId == first && queue.record(cancelled(first), true).inserted &&
                queue.removeHistory(first) && queue.discardedPartials().empty(), "History deletion lost a retry");
        require(queue.prepareDownload(other, path.parent_path() / "other.bin") &&
                queue.enableResume(other, first) == other, "Stole a workspace from a different target");
        auto root = path.parent_path() / "later";
        require(queue.prepareDownload(next, target, DownloadRoute::standard, false, false, root) &&
                queue.enableResume(next, first, &root) == first && root == folder &&
                queue.dismissResult(first) && queue.discardedPartials().empty(), "Dismissal lost the claimed workspace");
        queue.forgetLink(first);
    }
    {
        TransferStore queue{path};
        require(queue.downloads().at(1).resumeId == first && queue.record(cancelled(next), true).inserted &&
                queue.prepareDownload(last, target) && queue.enableResume(last, next) == first &&
                queue.record(cancelled(last), true, {}, false).inserted, "Second retry lost its workspace");
        require(queue.record(cancelled(other), true).inserted, "Second target did not finish");
        require(queue.prepareDownload(legacy, target) && queue.setDownloadReady(legacy) &&
                queue.enableResume(legacy, last) == legacy, "Discarded workspace returned on a legacy job");
    }
    {
        TransferStore queue{path};
        const auto jobs = queue.discardedPartials();
        require(jobs.size() == 1 && jobs.front().resumeId == first && jobs.front().transferId == last &&
                jobs.front().destination == target && jobs.front().temporaryFolder == folder,
                "Post-crash cleanup lost its destination or folder");
        queue.forgetPartial(last);
        queue.dismissResults();
        const auto bulk = queue.discardedPartials();
        require(bulk.size() == 1 && bulk.front().resumeId == other, "Bulk dismissal forgot a workspace");
        queue.forgetLink(other);
        require(queue.discardedPartials().empty(), "Forgotten link leaked a cleanup reference");
    }
    {
        TransferStore queue{path};
        const std::string account(32, '6'), publicJob(32, '7'), retry(32, '8');
        require(queue.prepareDownload(account, target, DownloadRoute::standard, true, false, folder) &&
                queue.enableResume(account) == account, "Could not enable private SDK recovery");
        const auto jobs = TransferStore{path}.downloads();
        require(std::ranges::any_of(jobs, [&](const auto& job) {
            return job.privateNode && job.transferId == account && job.resumeId == account;
        }), "Reopening lost private SDK workspace ownership");
        require(queue.record(cancelled(account), true).inserted &&
                queue.prepareDownload(publicJob, target) && queue.enableResume(publicJob, account) == publicJob &&
                queue.prepareDownload(retry, target, DownloadRoute::standard, true) &&
                queue.enableResume(retry, account) == account,
                "A public retry took a private SDK workspace");
    }
}

void verifyReplacement(const fs::path& path)
{
    const std::string first(32, 'a'), interrupted(32, 'b'), next(32, 'c');
    const auto target = path.parent_path() / "resume.bin";
    const auto folder = path.parent_path() / "original-folder";
    {
        TransferStore queue{path};
        const HistoryEntry cancelled{first, std::chrono::sys_seconds{150s}, Direction::download,
                                     Outcome::cancelled, 42, "resume.bin"};
        require(queue.prepareDownload(first, target, DownloadRoute::standard, false, false, folder)
                && queue.enableResume(first) == first && queue.record(cancelled, true).inserted,
                "Could not create original result");
        require(!queue.prepareDownload(interrupted, target, DownloadRoute::standard, false, false, {}, next) &&
                queue.downloads().empty(), "Unknown original left a replacement in the queue");
        require(queue.prepareDownload(interrupted, target, DownloadRoute::standard, false, false, {}, first),
                "Could not prepare replacement");
        // Stop before the queue commits the retry, even if its key is already sealed.
    }
    {
        TransferStore queue{path};
        queue.retireIncompleteReplacements();
        const auto jobs = queue.downloads();
        require(jobs.size() == 1 && jobs.front().state == QueueState::retiring &&
                queue.visibleResults().size() == 1 && queue.visibleResults().front().transferId == first &&
                queue.discardedPartials().empty() && queue.dismissedLinks().empty() &&
                queue.forgetRetiredDownload(interrupted), "Uncommitted retry displaced its original");
        require(queue.prepareDownload(next, target, DownloadRoute::standard, false, false, {}, first),
                "Could not retry after an interrupted replacement");
        const auto file = path.u8string();
        sqlite3* raw = nullptr;
        const auto opened = sqlite3_open_v2(reinterpret_cast<const char*>(file.c_str()), &raw,
                                            SQLITE_OPEN_READWRITE, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{raw, sqlite3_close};
        require(opened == SQLITE_OK && sqlite3_exec(database.get(),
            "CREATE TRIGGER deny_hide BEFORE INSERT ON result_hidden BEGIN SELECT RAISE(ABORT,'test'); END",
            nullptr, nullptr, nullptr) == SQLITE_OK, "Could not inject a commit failure");
        bool failed = false;
        try { queue.enableResume(next, first); }
        catch (const std::runtime_error&) { failed = true; }
        require(failed && queue.downloads().at(0).state == QueueState::preparing &&
                queue.visibleResults().size() == 1 && queue.dismissedLinks().empty() &&
                queue.discardedPartials().empty(), "Failed commit did not roll back the retry");
        require(sqlite3_exec(database.get(), "DROP TRIGGER deny_hide", nullptr, nullptr, nullptr) == SQLITE_OK &&
                queue.enableResume(next, first) == first, "Rollback lost the original workspace");
        // Stop after commit, before retiring the old link.
    }
    {
        TransferStore queue{path};
        queue.retireIncompleteReplacements();
        const auto jobs = queue.downloads();
        const auto history = queue.recent(10);
        require(jobs.size() == 1 && jobs.front().state == QueueState::ready &&
                jobs.front().transferId == next && jobs.front().resumeId == first &&
                jobs.front().temporaryFolder == folder && queue.visibleResults().empty() &&
                history.size() == 1 && history.front().transferId == first &&
                queue.discardedPartials().empty() && queue.dismissedLinks().empty() && history.front().hasLink,
                "Committed retry lost its workspace or left a duplicate visible result");
        queue.forgetLink(first);
        require(queue.downloads().at(0).resumeId == first && queue.recent(10).size() == 1,
                "Original key cleanup affected the new download");
    }
}

void verifyQueue(const fs::path& filename)
{
    const auto destination = filename.parent_path() / fs::path(u8"canción.bin");
    constexpr auto oldest = "0123456789abcdef0123456789abcdef";
    constexpr auto newest = "1263456789abcdef0123456789abcdea";
    auto peer = destination.parent_path() / "incoming.bin";
    {
        TransferStore store(filename);
        require(store.prepareDownload(oldest, destination, DownloadRoute::authorizedProxies),
                "Failed to reserve routed download intent");
        require(store.setDownloadReady(oldest), "Failed to commit sealed download intent");
        require(store.prepareDownload(newest, peer), "Failed to reserve second download");
        require(store.updateDownloadSchedule(oldest, {true, true}), "Could not hold and prioritize an intent");
        require(store.orderDownloads({newest, oldest}) && store.downloads().front().transferId == newest,
                "Reordering did not move the download");
        require(!store.orderDownloads({newest, newest}) && store.downloads().front().transferId == newest,
                "An invalid reorder did not roll back");
        require(store.orderDownloads({oldest, newest}), "Could not restore the pending download order");
        require(!store.prepareDownload(oldest, peer), "A duplicate ID replaced a destination");
        require(!store.forgetRetiredDownload(oldest), "Cleanup forgot a ready download");
    }
    {
        TransferStore store(filename);
        const auto entries = store.downloads();
        require(entries.size() == 2 && entries[0].transferId == oldest &&
                    entries[0].destination == destination && entries[0].state == QueueState::ready &&
                    entries[0].route == DownloadRoute::authorizedProxies && entries[0].schedule == DownloadSchedule{true, true} &&
                    entries[1].transferId == newest && entries[1].state == QueueState::preparing &&
                    entries[1].route == DownloadRoute::standard && entries[1].schedule == DownloadSchedule{},
                "Restart lost queue order, path, preparation state, route, or schedule");
        require(store.updateDownloadSchedule(oldest, {false, true}) &&
                    store.downloads().front().schedule == DownloadSchedule{false, true},
                "Releasing a hold did not preserve priority");
        const auto terminal = store.record({oldest, std::chrono::sys_seconds{150s}, Direction::download,
                                            Outcome::completed, 5, "canción.bin"});
        require(terminal.inserted && terminal.retiredDownload,
                "Failed to atomically complete a queued download");
        require(!store.setDownloadReady(oldest), "A late preparation requeued a completed transfer");
        require(!store.updateDownloadSchedule(oldest, {true, false}), "A retired transfer accepted a queue update");
        require(store.retireDownload(newest), "Failed to mark incomplete preparation for cleanup");
    }
    TransferStore reopened(filename);
    const auto retired = reopened.downloads();
    require(reopened.recent(3).size() == 1 && retired.size() == 2 &&
                retired[0].state == QueueState::retiring && retired[0].destination.empty() &&
                retired[1].state == QueueState::retiring,
            "Restart did not preserve the history commit and vault cleanup markers");
    require(reopened.forgetRetiredDownload(oldest) && reopened.forgetRetiredDownload(newest) &&
                reopened.downloads().empty() && !reopened.prepareDownload(oldest, destination),
            "Vault cleanup lost terminal history or left queue entries behind");
}

void verifyLegacyUpgrade(const fs::path& filename)
{
    const auto path = filename.u8string();
    sqlite3* raw = nullptr;
    const auto opened = sqlite3_open_v2(reinterpret_cast<const char*>(path.c_str()), &raw,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{raw, sqlite3_close};
    require(opened == SQLITE_OK, "Failed to create a schema-v1 fixture");
    require(sqlite3_exec(database.get(), R"sql(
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
        INSERT INTO terminal_transfer VALUES (1, '0123456789abcdef0123456789abcdef', 150, 0, 0, 7, 'old.bin');
        PRAGMA user_version = 1;
    )sql", nullptr, nullptr, nullptr) == SQLITE_OK, "Failed to seed schema-v1 history");

    TransferStore migrated(filename);
    const auto history = migrated.recent(1);
    require(history.size() == 1 && history.front().fileName == "old.bin" && history.front().bytes == 7,
            "Queue migration lost the previous history");
    require(migrated.prepareDownload("1123456789abcdef0123456789abcdef", filename.parent_path() / "download.bin"),
            "The migrated database did not accept new queue entries");
}

void verifyRouteUpgrade(const fs::path& filename)
{
    constexpr std::string_view id = "dd23456789abcdef0123456789abcdef";
    const auto destination = filename.parent_path() / "existing-download.bin";
    {
        TransferStore current(filename);
        require(current.prepareDownload(id, destination) && current.setDownloadReady(id),
                "Could not seed a v2 queue entry");
    }
    {
        const auto path = filename.u8string();
        sqlite3* raw = nullptr;
        const auto result = sqlite3_open_v2(reinterpret_cast<const char*>(path.c_str()), &raw,
                                            SQLITE_OPEN_READWRITE, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{raw, sqlite3_close};
        require(result == SQLITE_OK && sqlite3_exec(database.get(), R"sql(
            ALTER TABLE queued_download DROP COLUMN route;
            ALTER TABLE queued_download DROP COLUMN held;
            ALTER TABLE queued_download DROP COLUMN prioritized;
            PRAGMA user_version = 2;
        )sql", nullptr, nullptr, nullptr) == SQLITE_OK, "Could not downgrade the fixture to the v2 layout");
    }
    const TransferStore upgraded(filename);
    const auto restored = upgraded.downloads();
    require(restored.size() == 1 && restored.front().transferId == id &&
                restored.front().state == QueueState::ready && restored.front().route == DownloadRoute::standard &&
                restored.front().schedule == DownloadSchedule{},
            "Migration changed the transport or schedule of a pre-existing queued download");
}

#ifndef _WIN32
void verifyPathAliases(const fs::path& directory)
{
    const auto alias = directory / "directory-alias";
    fs::create_directory_symlink(directory, alias);
    const auto database = directory / "aliased.sqlite";
    {
        TransferStore aliased(alias / database.filename());
        require(aliased.downloads().empty() && fs::is_regular_file(database),
                "A database could not be opened through a directory alias");
    }
    const auto linkedFile = directory / "database-alias.sqlite";
    fs::create_symlink(database, linkedFile);
    try {
        TransferStore linked(linkedFile);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("The database filename followed a symlink");
}
#endif

} // namespace

int main()
{
    try {
        ScratchDirectory scratch;
        verifyQueue(scratch.path / "queue.sqlite");
        verifyPartialRecovery(scratch.path / "partials.sqlite");
        verifyReplacement(scratch.path / "replacement.sqlite");
        verifyFrozen(scratch.path / "frozen.sqlite");
        verifyEncryptedUsage(scratch.path / "usage.sqlite");
        verifyCancelledBatch(scratch.path / "cancel.sqlite");
        verifyLifecycle(scratch.path / "stress.sqlite");
        verifyPages(scratch.path / "pages.sqlite");
        verifyHistory(scratch.path / "history.sqlite");
        verifyUploadRetries(scratch.path / "retries.sqlite");
        verifyReportRemoval(scratch.path / "report-removal.sqlite");
        verifyLegacyUpgrade(scratch.path / "legacy.sqlite");
        verifyRouteUpgrade(scratch.path / "legacy-route.sqlite");
#ifndef _WIN32
        verifyPathAliases(scratch.path);
#endif
        require(scratch.cleanup(), "History test left temporary files behind");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
