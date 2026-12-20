#include "platform/credential_store_backend.hpp"

#include "platform/windows_profile.hpp"
#include "persistence/sqlite_support.hpp"

#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <sodium.h>
#include <windows.h>

#include <wincred.h>
#include <dpapi.h>

namespace mb2::platform {
namespace {
namespace sql = persistence::sqlite;
std::filesystem::path profile;
std::mutex vaultMutex;
}

void useWindowsProfile(const std::filesystem::path& directory) {
    std::lock_guard lock(vaultMutex);
    if (!profile.empty() || !directory.is_absolute()) throw std::invalid_argument("Invalid credential profile");
    profile = directory / "protected-items.sqlite3";
}

namespace detail {
namespace {

static_assert(maxCredentialBytes <= CRED_MAX_CREDENTIAL_BLOB_SIZE);

std::wstring targetName(const std::string &key) {
    const auto target = std::string(credentialService) + "/" + key;
    return {target.begin(), target.end()};
}

CredentialStatus statusFor(DWORD code) {
    switch (code) {
    case ERROR_NOT_FOUND:
        return CredentialStatus::notFound;
    case ERROR_ACCESS_DENIED:
        return CredentialStatus::accessDenied;
    default:
        return CredentialStatus::unavailable;
    }
}

struct ReleaseCredential {
    void operator()(CREDENTIALW *credential) const noexcept {
        if (credential->CredentialBlob) {
            SecureZeroMemory(credential->CredentialBlob, credential->CredentialBlobSize);
        }
        CredFree(credential);
    }
};

CredentialRead readLegacy(const std::string &key) {
    const auto target = targetName(key);
    CREDENTIALW *result = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &result)) {
        return {statusFor(GetLastError())};
    }
    const std::unique_ptr<CREDENTIALW, ReleaseCredential> entry(result);
    if (!entry || !entry->CredentialBlob) {
        return {CredentialStatus::unavailable};
    }
    return copyNativeCredential(
        {reinterpret_cast<const std::byte *>(entry->CredentialBlob), entry->CredentialBlobSize});
}

CredentialStatus writeLegacy(const std::string &key, std::span<const std::byte> bytes) {
    if (bytes.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) return CredentialStatus::invalidInput;
    auto target = targetName(key);
    CREDENTIALW entry{};
    entry.Type = CRED_TYPE_GENERIC;
    entry.TargetName = target.data();
    entry.CredentialBlobSize = static_cast<DWORD>(bytes.size());
    entry.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<std::byte *>(bytes.data()));
    entry.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&entry, 0) ? CredentialStatus::success : statusFor(GetLastError());
}

CredentialStatus eraseLegacy(const std::string &key) {
    const auto target = targetName(key);
    return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) ? CredentialStatus::success
                                                             : statusFor(GetLastError());
}

// No machine-wide key and no prompts. The credential type and opaque identifier
// bind a record to its purpose. The inner digest also catches malformed cleartext
// on systems where DPAPI can accept a damaged blob.
constexpr int maxProtectedBytes = static_cast<int>(protectedItemCapacity);
struct LocalBlob {
    DATA_BLOB value{};
    ~LocalBlob() {
        if (value.pbData) {
            SecureZeroMemory(value.pbData, value.cbData);
            LocalFree(value.pbData);
        }
    }
};

struct Packet {
    std::array<unsigned char, crypto_hash_sha256_BYTES + protectedItemCapacity> data{};
    ~Packet() { sodium_memzero(data.data(), data.size()); }
};

DATA_BLOB entropy(const std::string& context) {
    return {static_cast<DWORD>(context.size()), reinterpret_cast<BYTE*>(const_cast<char*>(context.data()))};
}

sql::Connection openProfile() {
    if (sodium_init() < 0) throw std::runtime_error("Cryptography unavailable");
    auto db = sql::open(profile);
    sql::execute(db.get(), "PRAGMA secure_delete=ON;");
    sql::execute(db.get(), "CREATE TABLE IF NOT EXISTS protected_item ("
                           "name TEXT PRIMARY KEY, encrypted BLOB NOT NULL "
                           "CHECK(length(encrypted) BETWEEN 1 AND 16384)) STRICT;");
    return db;
}

CredentialStatus saveProtected(sqlite3* db, const std::string& key, std::span<const std::byte> bytes) {
    const auto context = std::string(credentialService) + "/profile-v1/" + key;
    auto binding = entropy(context);
    Packet packet;
    auto* clear = packet.data.data() + crypto_hash_sha256_BYTES;
    std::memcpy(clear, bytes.data(), bytes.size());
    crypto_hash_sha256(packet.data.data(), clear, bytes.size());
    DATA_BLOB input{static_cast<DWORD>(crypto_hash_sha256_BYTES + bytes.size()), packet.data.data()};
    LocalBlob sealed;
    if (!CryptProtectData(&input, nullptr, &binding, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed.value) ||
        !sealed.value.cbData || sealed.value.cbData > maxProtectedBytes) return CredentialStatus::unavailable;
    auto insert = sql::prepare(db, "INSERT INTO protected_item VALUES(?1,?2) "
                                  "ON CONFLICT(name) DO UPDATE SET encrypted=excluded.encrypted");
    sql::bindText(insert.get(), 1, key);
    sql::check(sqlite3_bind_blob(insert.get(), 2, sealed.value.pbData, static_cast<int>(sealed.value.cbData),
                                 SQLITE_STATIC), "Bind protected credential");
    return sqlite3_step(insert.get()) == SQLITE_DONE && sqlite3_changes(db) == 1
        ? CredentialStatus::success : CredentialStatus::unavailable;
}

CredentialRead readProtected(sqlite3* db, const std::string& key) {
    auto query = sql::prepare(db, "SELECT encrypted FROM protected_item WHERE name=?1");
    sql::bindText(query.get(), 1, key);
    const int code = sqlite3_step(query.get());
    if (code == SQLITE_DONE) return {CredentialStatus::notFound};
    if (code != SQLITE_ROW || sqlite3_column_type(query.get(), 0) != SQLITE_BLOB) return {CredentialStatus::unavailable};
    const int size = sqlite3_column_bytes(query.get(), 0);
    const auto* data = static_cast<const BYTE*>(sqlite3_column_blob(query.get(), 0));
    if (size <= 0 || size > maxProtectedBytes || !data) return {CredentialStatus::unavailable};
    DATA_BLOB input{static_cast<DWORD>(size), const_cast<BYTE*>(data)};
    const auto context = std::string(credentialService) + "/profile-v1/" + key;
    auto binding = entropy(context);
    LocalBlob packet;
    if (!CryptUnprotectData(&input, nullptr, &binding, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &packet.value) ||
        packet.value.cbData <= crypto_hash_sha256_BYTES ||
        packet.value.cbData > crypto_hash_sha256_BYTES + itemCapacity(key)) return {CredentialStatus::unavailable};
    const auto* clear = packet.value.pbData + crypto_hash_sha256_BYTES;
    const auto length = packet.value.cbData - crypto_hash_sha256_BYTES;
    std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
    crypto_hash_sha256(digest.data(), clear, length);
    const bool valid = sodium_memcmp(digest.data(), packet.value.pbData, digest.size()) == 0;
    sodium_memzero(digest.data(), digest.size());
    if (!valid) return {CredentialStatus::unavailable};
    return copyNativeCredential(std::as_bytes(std::span(clear, length)), itemCapacity(key));
}
} // namespace

bool profileItemNames(std::vector<std::string>& names) {
    std::lock_guard lock(vaultMutex);
    if (profile.empty()) return false;
    auto db = openProfile();
    auto query = sql::prepare(db.get(), "SELECT name FROM protected_item");
    int step;
    while ((step = sqlite3_step(query.get())) == SQLITE_ROW)
        names.emplace_back(sql::readText(query.get(), 0));
    return step == SQLITE_DONE;
}

CredentialRead readNativeCredential(const std::string& key) {
    std::lock_guard lock(vaultMutex);
    if (profile.empty()) return readLegacy(key);
    try {
        auto result = readProtected(openProfile().get(), key);
        if (result.status != CredentialStatus::notFound) return result;
        return readLegacy(key);
    } catch (const std::exception&) {
        return {CredentialStatus::unavailable};
    }
}

CredentialStatus writeNativeCredential(const std::string& key, std::span<const std::byte> bytes) {
    std::lock_guard lock(vaultMutex);
    if (profile.empty()) return writeLegacy(key, bytes);
    try {
        // Update an existing native entry in place. Never silently create a
        // second copy of a secret when its original store cannot be read.
        const auto legacy = readLegacy(key).status;
        if (legacy == CredentialStatus::success) return writeLegacy(key, bytes);
        if (legacy != CredentialStatus::notFound) return legacy;
        return saveProtected(openProfile().get(), key, bytes);
    } catch (const std::exception&) {
        return CredentialStatus::unavailable;
    }
}

CredentialStatus eraseNativeCredential(const std::string& key) {
    std::lock_guard lock(vaultMutex);
    if (profile.empty()) return eraseLegacy(key);
    try {
        auto db = openProfile();
        auto remove = sql::prepare(db.get(), "DELETE FROM protected_item WHERE name=?1");
        sql::bindText(remove.get(), 1, key);
        if (sqlite3_step(remove.get()) != SQLITE_DONE) return CredentialStatus::unavailable;
        return sqlite3_changes(db.get()) == 1 ? CredentialStatus::success : eraseLegacy(key);
    } catch (const std::exception&) {
        return CredentialStatus::unavailable;
    }
}
} // namespace detail

bool resetDesktopCredentials(bool all) {
    std::lock_guard lock(vaultMutex);
    if (profile.empty()) return false;
    try {
        if (!std::filesystem::exists(profile)) return true;
        const auto db = detail::openProfile();
        sql::execute(db.get(), all ? "DELETE FROM protected_item" :
            "DELETE FROM protected_item WHERE name GLOB 'session:*' OR name GLOB 'account:*' OR name GLOB 'cache:*'");
        return true;
    } catch (const std::exception&) {
        return false;
    }
}
} // namespace mb2::platform
