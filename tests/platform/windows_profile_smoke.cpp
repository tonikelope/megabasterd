#include "platform/credential_store.hpp"
#include "platform/windows_profile.hpp"
#include "persistence/sqlite_support.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace mb2::platform;
namespace fs = std::filesystem;
namespace sql = mb2::persistence::sqlite;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::string identifier() {
    std::random_device random;
    std::uniform_int_distribution<int> value(0, 15);
    std::string id(32, '0');
    std::ranges::generate(id, [&] { return "0123456789abcdef"[value(random)]; });
    return id;
}

struct Fixture {
    const fs::path directory = fs::temp_directory_path() / ("mb2-profile-" + identifier());
    const fs::path db = directory / "protected-items.sqlite3";
    Fixture() { require(fs::create_directory(directory), "Cannot create isolated profile"); }
    ~Fixture() {
        std::error_code ec;
        for (const auto& suffix : {"", "-journal", "-wal", "-shm"}) fs::remove(fs::path(db) += suffix, ec);
        fs::remove(directory, ec);
    }
};

bool write(CredentialId id, std::string_view data) {
    return writeCredential(id, std::as_bytes(std::span(data))) == CredentialStatus::success;
}
bool matches(CredentialId id, std::string_view expected) {
    const auto item = readCredential(id);
    return item.status == CredentialStatus::success &&
        std::ranges::equal(item.secret.bytes(), std::as_bytes(std::span(expected)));
}

void verify() {
    const Fixture test;
    const auto token = identifier();
    const CredentialId earlier{CredentialKind::transferLink, token};
    require(readCredential(earlier).status == CredentialStatus::notFound, "Occupied test identifier");
    require(write(earlier, "earlier"), "Could not stage an earlier version credential");
    struct Cleanup {
        CredentialId id;
        ~Cleanup() { (void)eraseCredential(id); }
    } guard{earlier};
    useWindowsProfile(test.directory);
    require(matches(earlier, "earlier") && write(earlier, "updated") && matches(earlier, "updated"),
            "Earlier version read or update failed");
    require(eraseCredential(earlier) == CredentialStatus::success &&
            readCredential(earlier).status == CredentialStatus::notFound, "Earlier version cleanup failed");

    const std::string marker = "test-only-private-marker-" + identifier();
    std::string binary(maxCredentialBytes, '\0');
    binary.replace(0, marker.size(), marker);
    binary.back() = static_cast<char>(0xff);
    std::vector<std::string> ids;
    for (int i = 0; i < 128; ++i) {
        const auto& id = ids.emplace_back(identifier());
        const CredentialId job{CredentialKind::transferLink, id};
        require(readCredential(job).status == CredentialStatus::notFound && write(job, binary),
                "Cannot store simultaneous queue references");
    }
    const CredentialId first{CredentialKind::transferLink, ids[0]};
    const CredentialId second{CredentialKind::transferLink, ids[1]};
    const CredentialId session{CredentialKind::megaSession, ids[0]};
    require(write(session, "session-fixture") && write(second, "replacement") &&
            matches(first, binary) && matches(second, "replacement") && matches(session, "session-fixture"),
            "Typed record isolation failed");
    {
        std::ifstream file(test.db, std::ios::binary);
        std::string content{std::istreambuf_iterator<char>(file), {}};
        require(!content.empty() && content.find(marker) == std::string::npos, "Raw fixture found on disk");
    }
    {
        auto db = sql::open(test.db);
        auto count = sql::prepare(db.get(), "SELECT count(*) FROM protected_item");
        require(sqlite3_step(count.get()) == SQLITE_ROW && sqlite3_column_int(count.get(), 0) == 129,
                "Unexpected protected item count");
        count.reset();
        auto swap = sql::prepare(db.get(), "UPDATE protected_item SET encrypted="
            "(SELECT encrypted FROM protected_item WHERE name=?1) WHERE name=?2");
        sql::bindText(swap.get(), 1, "transfer:" + ids[0]);
        sql::bindText(swap.get(), 2, "transfer:" + ids[1]);
        require(sqlite3_step(swap.get()) == SQLITE_DONE && sqlite3_changes(db.get()) == 1, "Cannot swap ciphertext");
        sql::execute(db.get(), "UPDATE protected_item SET encrypted=zeroblob(48) WHERE name LIKE 'session:%'");
        sql::execute(db.get(), "CREATE TRIGGER reject_update BEFORE UPDATE ON protected_item "
                               "BEGIN SELECT RAISE(ABORT,'test'); END");
    }
    require(!write(first, "discard") && matches(first, binary), "Failed update lost the previous value");
    for (const auto& id : {second, session}) {
        const auto corrupt = readCredential(id);
        require(corrupt.status == CredentialStatus::unavailable && corrupt.secret.bytes().empty(),
                "A substituted or damaged record was accepted");
    }
    require(eraseCredential(session) == CredentialStatus::success, "Cannot discard unreadable fixture");
    for (const auto& id : ids) {
        const CredentialId job{CredentialKind::transferLink, id};
        if (id != ids[1]) require(matches(job, binary), "Unrelated queue reference changed");
        require(eraseCredential(job) == CredentialStatus::success &&
                readCredential(job).status == CredentialStatus::notFound, "Cannot retire queue reference");
    }
    auto db = sql::open(test.db);
    auto empty = sql::prepare(db.get(), "SELECT count(*) FROM protected_item");
    require(sqlite3_step(empty.get()) == SQLITE_ROW && sqlite3_column_int(empty.get(), 0) == 0,
            "The isolated profile retained data");
    std::cout << "Windows profile: legacy CRUD, 128 concurrent references, binary data, type isolation, "
                 "rollback, ciphertext substitution, corruption and cleanup passed\n";
}
} // namespace

int main() {
    try {
        verify();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
