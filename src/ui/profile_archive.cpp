#include "profile_archive.hpp"
#include "platform/credential_store_backend.hpp"
#include "persistence/sqlite_support.hpp"
#include "sealed_file.hpp"
#include "proxy_sources.hpp"
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtEndian>
#include <sodium.h>
#include <stdexcept>
#include <utility>

namespace mb2::desktop::profile {
namespace {
namespace sql = persistence::sqlite;
using Records = QMap<QString, QByteArray>;
constexpr qsizetype maxBytes = 512 * 1024 * 1024;
constexpr QByteArrayView magic{"MB2PROF1"};
using Cipher = crypto_secretstream_xchacha20poly1305_state;
constexpr qsizetype tagBytes = crypto_secretstream_xchacha20poly1305_ABYTES;
constexpr qsizetype headerBytes = crypto_secretstream_xchacha20poly1305_HEADERBYTES;
constexpr qsizetype saltBytes = crypto_pwhash_SALTBYTES;
struct Stream {
    Cipher state{};
    ~Stream() { sodium_memzero(&state, sizeof(state)); }
};

void require(bool ok) {
    if (!ok) throw std::runtime_error("Profile operation failed");
}

struct Snapshot {
    Records files;
    Records secrets;
    QJsonObject preferences;
    ~Snapshot() {
        for (auto& bytes : secrets) bytes.fill(0);
    }
};

const QStringList profileFiles{
    "accounts.ids", "accounts.ids.refresh.ini", "accounts.ids.routes", "network.ini", "network.ini.permissions",
    "file-work.dat", "transfer-history.sqlite3", "uploads.sqlite3", "smartproxy.sqlite3", "smartproxy.sqlite3.sources.json",
    "smartproxy.sqlite3.results.json"
};

bool knownFile(const QString& name) {
    static const QRegularExpression cache(R"(\Aaccount-cache/[0-9a-f]{32}\.mb2\z)");
    return profileFiles.contains(name) || cache.match(name).hasMatch();
}

bool knownSecret(const QString& name) {
    static const QRegularExpression key(R"(\A(session|proxy|routes|action|report|retry|uploads|cache|account|transfer):[a-f0-9]{32}\z)");
    return key.match(name).hasMatch();
}

void derive(sealed::Buffer& key, const platform::Secret& password, const QByteArray& salt) {
    const auto pass = password.bytes();
    require(!pass.empty() && pass.size() <= 4096 && salt.size() == saltBytes);
    key.data.resize(crypto_secretstream_xchacha20poly1305_KEYBYTES);
    require(crypto_pwhash(key.raw(), crypto_secretstream_xchacha20poly1305_KEYBYTES,
        reinterpret_cast<const char*>(pass.data()), pass.size(), reinterpret_cast<const unsigned char*>(salt.constData()),
        3, 64 * 1024 * 1024, crypto_pwhash_ALG_ARGON2ID13) == 0);
}

void saveArchive(const Request& request, const Snapshot& source) {
    QSaveFile file(request.file);
    require(file.open(QIODevice::WriteOnly));
    QByteArray salt(saltBytes, 0), header(headerBytes, 0);
    randombytes_buf(salt.data(), saltBytes);
    sealed::Buffer key;
    derive(key, request.password, salt);
    Stream stream;
    require(crypto_secretstream_xchacha20poly1305_init_push(&stream.state,
        reinterpret_cast<unsigned char*>(header.data()), key.raw()) == 0);
    require(file.write(magic.data(), magic.size()) == magic.size() &&
            file.write(salt) == salt.size() && file.write(header) == header.size());
    const auto record = [&](const QString& name, const QByteArray& data, bool final) {
        sealed::Buffer plain;
        plain.data = name.toUtf8() + '\0';
        plain.data.append(data);
        require(plain.data.size() + file.pos() + tagBytes + 4 <= maxBytes);
        QByteArray encrypted(plain.data.size() + tagBytes, 0);
        require(crypto_secretstream_xchacha20poly1305_push(&stream.state,
            reinterpret_cast<unsigned char*>(encrypted.data()), nullptr, plain.raw(),
            static_cast<unsigned long long>(plain.data.size()), nullptr, 0,
            final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL : crypto_secretstream_xchacha20poly1305_TAG_MESSAGE) == 0);
        const auto size = qToLittleEndian(static_cast<quint32>(encrypted.size()));
        require(file.write(reinterpret_cast<const char*>(&size), 4) == 4 && file.write(encrypted) == encrypted.size());
    };
    for (auto it = source.files.begin(); it != source.files.end(); ++it) record(it.key(), it.value(), false);
    for (auto it = source.secrets.begin(); it != source.secrets.end(); ++it) record(it.key(), it.value(), false);
    record("preferences", QJsonDocument(source.preferences).toJson(QJsonDocument::Compact), true);
    require(file.commit());
}

void loadArchive(const Request& request, Snapshot& dest) {
    QFile file(request.file);
    require(file.open(QIODevice::ReadOnly) && file.size() <= maxBytes && file.read(magic.size()) == magic);
    sealed::Buffer key;
    derive(key, request.password, file.read(saltBytes));
    const auto header = file.read(headerBytes);
    Stream stream;
    require(header.size() == headerBytes && crypto_secretstream_xchacha20poly1305_init_pull(&stream.state,
        reinterpret_cast<const unsigned char*>(header.constData()), key.raw()) == 0);
    while (true) {
        const auto word = file.read(4);
        require(word.size() == 4);
        const auto size = static_cast<qsizetype>(qFromLittleEndian<quint32>(word.constData()));
        require(size > tagBytes && size <= maxBytes && size <= file.size() - file.pos());
        const auto encrypted = file.read(size);
        sealed::Buffer plain;
        plain.data.resize(size - tagBytes);
        unsigned char tag = 0;
        require(encrypted.size() == size && crypto_secretstream_xchacha20poly1305_pull(&stream.state, plain.raw(),
            nullptr, &tag, reinterpret_cast<const unsigned char*>(encrypted.constData()),
            static_cast<unsigned long long>(size), nullptr, 0) == 0);
        const auto split = plain.data.indexOf('\0');
        require(split > 0 && split < 128);
        const auto name = QString::fromLatin1(plain.data.constData(), split);
        auto data = plain.data.mid(split + 1);
        if (tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL) {
            require(name == "preferences" && file.atEnd() && file.error() == QFile::NoError);
            auto parsed = QJsonDocument::fromJson(data);
            require(parsed.isObject());
            dest.preferences = parsed.object();
            return;
        }
        require(tag == crypto_secretstream_xchacha20poly1305_TAG_MESSAGE);
        if (knownSecret(name)) {
            require(!dest.secrets.contains(name) && !data.isEmpty() &&
                static_cast<std::size_t>(data.size()) <= platform::detail::itemCapacity(name.toStdString()));
            dest.secrets.insert(name, std::move(data));
        } else {
            require(knownFile(name) && !dest.files.contains(name));
            dest.files.insert(name, std::move(data));
        }
    }
}

void checkPath(const QString& path) {
    const QFileInfo info(path);
    require(!info.isSymLink() && !info.isJunction());
}

void checkDatabase(const QString& path) {
    for (const auto* suffix : {"-wal", "-shm", "-journal"}) checkPath(path + suffix);
    auto db = sql::open(QFileInfo(path).filesystemFilePath());
    auto query = sql::prepare(db.get(), "PRAGMA quick_check");
    require(sqlite3_step(query.get()) == SQLITE_ROW && sql::readText(query.get(), 0) == "ok" &&
            sqlite3_step(query.get()) == SQLITE_DONE);
    query.reset();
    sql::check(sqlite3_wal_checkpoint_v2(db.get(), nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr), "Checkpoint");
    db.reset();
    for (const auto* suffix : {"-wal", "-shm", "-journal"}) require(!QFileInfo::exists(path + suffix));
}

void snapshotFiles(const QDir& root, QSettings& settings, Snapshot& snapshot) {
    checkPath(root.absolutePath());
    checkPath(root.filePath("account-cache"));
    QStringList names = profileFiles;
    for (const auto& leaf : QDir(root.filePath("account-cache")).entryList({"*.mb2"}, QDir::Files))
        if (knownFile("account-cache/" + leaf)) names.append("account-cache/" + leaf);
    qsizetype total = 0;
    for (const auto& name : names) {
        const auto path = root.filePath(name);
        checkPath(path);
        if (!QFileInfo::exists(path)) continue;
        if (name.endsWith(".sqlite3")) checkDatabase(path);
        QFile file(path);
        require(file.open(QIODevice::ReadOnly) && file.size() <= maxBytes - total);
        const auto data = file.read(maxBytes - total + 1);
        require(data.size() == file.size() && file.error() == QFile::NoError);
        total += data.size();
        snapshot.files.insert(name, data);
    }
    settings.setFallbacksEnabled(false);
    settings.sync();
    for (const auto& key : settings.allKeys()) {
        const auto value = settings.value(key);
        if (value.typeId() == QMetaType::QByteArray)
            snapshot.preferences.insert(key, QJsonObject{{"bytes", QString::fromLatin1(value.toByteArray().toBase64())}});
        else snapshot.preferences.insert(key, QJsonValue::fromVariant(value));
    }
    require(settings.status() == QSettings::NoError);
}

void snapshotVault(Snapshot& snapshot) {
    std::vector<std::string> names;
    require(platform::detail::profileItemNames(names));
    for (const auto& id : names) {
        const auto name = QString::fromStdString(id);
        if (!knownSecret(name)) continue;
        const auto item = platform::detail::readNativeCredential(id);
        require(item.status == platform::CredentialStatus::success);
        const auto bytes = item.secret.bytes();
        snapshot.secrets.insert(name, QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())));
    }
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly) && file.size() <= maxBytes);
    auto data = file.readAll();
    require(file.error() == QFile::NoError && data.size() == file.size());
    return data;
}

void mergeProxies(const Snapshot& current, Snapshot& incoming, const QDir& stage) {
    // Never install a password for a discarded entry. Local secrets are restored below.
    const auto discardPassword = [&](const QString& name) {
        auto it = incoming.secrets.find(name);
        if (it == incoming.secrets.end()) return;
        it.value().fill(0);
        incoming.secrets.erase(it);
    };
    const QString dbName = "smartproxy.sqlite3", feedName = dbName + ".sources.json";
    const auto target = stage.filePath(dbName);
    const auto from = stage.filePath("incoming.sqlite3");
    if (current.files.contains(dbName)) {
        require(sealed::commit(target, current.files.value(dbName)));
        { smartproxy::ProxyCatalog migrated(QFileInfo(target).filesystemFilePath()); }
        if (incoming.files.contains(dbName)) {
            require(sealed::commit(from, incoming.files.value(dbName)));
            checkDatabase(from);
            // Upgrade the staged copy through the normal schema migrations before merging.
            { smartproxy::ProxyCatalog migrated(QFileInfo(from).filesystemFilePath()); }
            auto db = sql::open(QFileInfo(target).filesystemFilePath());
            auto attach = sql::prepare(db.get(), "ATTACH DATABASE ? AS restored");
            sql::bindText(attach.get(), 1, from.toStdString());
            require(sqlite3_step(attach.get()) == SQLITE_DONE);
            attach.reset();
            sql::Transaction transaction(db.get());
            {
                auto skipped = sql::prepare(db.get(), R"sql(
                    SELECT r.vault_id FROM restored.proxies AS r
                    WHERE r.vault_id IS NOT NULL AND
                          (r.state != 1 OR EXISTS (SELECT 1 FROM main.proxies AS p WHERE p.uri=r.uri))
                )sql");
                int step;
                while ((step = sqlite3_step(skipped.get())) == SQLITE_ROW)
                    discardPassword("proxy:" + QString::fromStdString(sql::readText(skipped.get(), 0)));
                require(step == SQLITE_DONE);
            }
            sql::execute(db.get(), R"sql(
                INSERT INTO main.proxies(uri,vault_id,state)
                SELECT uri,vault_id,state FROM restored.proxies WHERE state=1
                ON CONFLICT(uri) DO NOTHING;
                INSERT OR IGNORE INTO main.proxy_ranking
                    (endpoint,success,failures,auth,service,rate_limits,quotas,elapsed,recent,observations,speed,measured,blocked)
                    SELECT endpoint,success,failures,auth,service,rate_limits,quotas,elapsed,recent,observations,speed,measured,blocked
                    FROM restored.proxy_ranking;
                INSERT OR IGNORE INTO main.proxy_auth_hold(endpoint,suspended) SELECT endpoint,suspended FROM restored.proxy_auth_hold;
                INSERT OR IGNORE INTO main.proxy_quota(endpoint,deadline) SELECT endpoint,deadline FROM restored.proxy_quota;
            )sql");
            auto count = sql::prepare(db.get(), "SELECT count(*) FROM main.proxies");
            require(sqlite3_step(count.get()) == SQLITE_ROW && sqlite3_column_int64(count.get(), 0) <=
                    static_cast<sqlite3_int64>(smartproxy::maxProxyImportRecords));
            count.reset();
            transaction.commit();
        }
        checkDatabase(target);
        incoming.files.insert(dbName, readFile(target));
    }
    const auto feeds = stage.filePath(feedName);
    if (incoming.files.contains(feedName)) require(sealed::commit(feeds, incoming.files.value(feedName)));
    auto options = ProxySources::load(feeds);
    if (current.files.contains(feedName)) {
        const auto local = stage.filePath("current.json");
        require(sealed::commit(local, current.files.value(feedName)));
        const auto previous = ProxySources::load(local);
        for (auto it = previous.feeds.begin(); it != previous.feeds.end(); ++it)
            options.feeds.insert(it.key(), it.value());
        options.excluded.unite(previous.excluded);
    }
    options.save(feeds);
    incoming.files.insert(feedName, readFile(feeds));
    const QString tests = "smartproxy.sqlite3.results.json";
    auto results = QJsonDocument::fromJson(incoming.files.value(tests)).object();
    const auto localTests = QJsonDocument::fromJson(current.files.value(tests)).object();
    for (auto it = localTests.begin(); it != localTests.end(); ++it) results.insert(it.key(), it.value());
    incoming.files.insert(tests, QJsonDocument(results).toJson(QJsonDocument::Compact));

    // Keep local general proxy profiles by identity and name.
    const QString network = "network.ini";
    if (current.files.contains(network)) {
        const auto local = stage.filePath("current.ini"), next = stage.filePath(network);
        require(sealed::commit(local, current.files.value(network)));
        if (incoming.files.contains(network)) require(sealed::commit(next, incoming.files.value(network)));
        QSettings existing(local, QSettings::IniFormat), combined(next, QSettings::IniFormat);
        auto ids = existing.value("ids").toStringList();
        QStringList names;
        for (const auto& id : std::as_const(ids)) {
            combined.setValue(id, existing.value(id));
            names.append(existing.value(id).toMap().value("name").toString());
        }
        for (const auto& id : combined.value("ids").toStringList()) {
            if (ids.contains(id)) {
                discardPassword("routes:" + id);
                continue;
            }
            const auto name = combined.value(id).toMap().value("name").toString();
            if (names.contains(name)) {
                if (combined.value("selected").toString() == id) combined.setValue("selected", ids.at(names.indexOf(name)));
                discardPassword("routes:" + id);
                combined.remove(id);
            } else {
                ids.append(id);
                names.append(name);
            }
        }
        combined.setValue("ids", ids);
        combined.sync();
        require(existing.status() == QSettings::NoError && combined.status() == QSettings::NoError);
        incoming.files.insert(network, readFile(next));
    }
    for (auto it = current.secrets.begin(); it != current.secrets.end(); ++it)
        if (it.key().startsWith("proxy:") || it.key().startsWith("routes:"))
            incoming.secrets.insert(it.key(), it.value());
}

void applyFiles(const Snapshot& before, const Snapshot& after, const QDir& root, QSettings& settings) {
    for (auto it = after.files.begin(); it != after.files.end(); ++it) {
        const auto path = root.filePath(it.key());
        if (it.key().startsWith("account-cache/")) require(root.mkpath("account-cache"));
        checkPath(path);
        require(sealed::commit(path, it.value()));
    }
    for (const auto& name : before.files.keys()) {
        if (after.files.contains(name)) continue;
        const auto path = root.filePath(name);
        checkPath(path);
        require(!QFileInfo::exists(path) || QFile::remove(path));
    }
    settings.clear();
    for (auto it = after.preferences.begin(); it != after.preferences.end(); ++it) {
        const auto value = it.value();
        if (value.isObject()) {
            require(value.toObject().contains("bytes"));
            settings.setValue(it.key(), QByteArray::fromBase64(value.toObject().value("bytes").toString().toLatin1()));
        } else if (value.isArray()) {
            settings.setValue(it.key(), value.toVariant().toStringList());
        } else settings.setValue(it.key(), value.toVariant());
    }
    settings.sync();
    require(settings.status() == QSettings::NoError);
}

void applyVault(const Snapshot& before, const Snapshot& after) {
    for (auto it = after.secrets.begin(); it != after.secrets.end(); ++it) {
        if (before.secrets.value(it.key()) == it.value()) continue;
        const auto& data = it.value();
        require(platform::detail::writeNativeCredential(it.key().toStdString(),
            std::as_bytes(std::span(data.constData(), static_cast<std::size_t>(data.size())))) ==
            platform::CredentialStatus::success);
    }
    for (const auto& key : before.secrets.keys()) {
        if (after.secrets.contains(key)) continue;
        const auto result = platform::detail::eraseNativeCredential(key.toStdString());
        require(result == platform::CredentialStatus::success || result == platform::CredentialStatus::notFound);
    }
}

void restore(const Request& request, const QDir& root, QSettings& settings, Snapshot& current, bool native) {
    Snapshot incoming;
    loadArchive(request, incoming);
    QTemporaryDir stage(root.filePath(".restore-XXXXXX"));
    require(stage.isValid());
    QDir work(stage.path());
    for (auto it = incoming.files.begin(); it != incoming.files.end(); ++it) {
        if (!it.key().endsWith(".sqlite3")) continue;
        const auto check = work.filePath("check.sqlite3");
        require(sealed::commit(check, it.value()));
        checkDatabase(check);
    }
    mergeProxies(current, incoming, work);
    bool vaultStarted = false;
    try {
        applyFiles(current, incoming, root, settings);
        if (native) {
            vaultStarted = true;
            applyVault(current, incoming);
        }
    } catch (...) {
        // A locked vault must not prevent restoring the original files.
        if (vaultStarted) {
            try { applyVault(incoming, current); } catch (...) {}
        }
        applyFiles(incoming, current, root, settings);
        throw;
    }
}
} // namespace

bool run(const Request& request, const QString& root, QSettings& settings) {
    try {
        require(sodium_init() >= 0 && !root.isEmpty() && QDir(root).isAbsolute() && !QDir(root).isRoot());
        require(request.file.endsWith(".mb2backup", Qt::CaseInsensitive));
        [[maybe_unused]] platform::CredentialBatch batch;
        Snapshot current;
        snapshotFiles(QDir(root), settings, current);
        snapshotVault(current);
        current.files.insert("smartproxy.sqlite3.results.json", request.results);
        if (request.saving) saveArchive(request, current);
        else restore(request, QDir(root), settings, current, true);
        return true;
    } catch (...) {
        return false;
    }
}

// Exercise the same archive and merge logic without opening the real profile or vault.
bool selfTest(const QString& fixtures) {
    try {
        require(sodium_init() >= 0);
        QTemporaryDir tmp;
        require(tmp.isValid());
        QDir root(tmp.path());
        QSettings prefs(root.filePath("test.ini"), QSettings::IniFormat);
        prefs.setValue("desktop/zoom", 125);
        const QByteArray pass("test-password"), wrong("wrong-password");
        const auto secret = [](const QByteArray& p) {
            return platform::Secret(std::as_bytes(std::span(p.constData(), static_cast<std::size_t>(p.size()))));
        };
        Request request{root.filePath("copy.mb2backup"), true, secret(pass), {}};
        const auto path = QFileInfo(root.filePath("smartproxy.sqlite3")).filesystemFilePath();
        {
            smartproxy::ProxyCatalog db(path);
            require(db.importAuthorizedList("localhost:1001\nlocalhost:1002").saved == 2);
        }
        require(sealed::commit(root.filePath("accounts.ids"), QByteArray("synthetic-profile")));
        Snapshot source;
        snapshotFiles(root, prefs, source);
        const QString key = "proxy:1234567890abcdef1234567890abcdef";
        source.secrets.insert(key, "synthetic-secret");
        require(sealed::commit(request.file, QByteArray::fromBase64(readFile(QDir(fixtures).filePath("profile-v1.mb2backup.b64")))));
        Snapshot frozen;
        loadArchive(request, frozen);
        require(frozen.preferences.value("desktop/zoom").toInt() == 125 &&
                frozen.files.value("accounts.ids") == "synthetic-profile" && frozen.secrets == source.secrets);
        saveArchive(request, source);
        auto encrypted = readFile(request.file);
        require(!encrypted.contains("synthetic") && !encrypted.contains("localhost"));
        {
            smartproxy::ProxyCatalog db(path);
            require(db.importAuthorizedList("localhost:1003").saved == 1);
            require(db.remove(db.entries().front().id) == smartproxy::CatalogRemoval::removed);
        }
        prefs.setValue("desktop/zoom", 90);
        require(QFile::remove(root.filePath("accounts.ids")));
        Snapshot local;
        snapshotFiles(root, prefs, local);
        local.secrets.insert(key, "preserved");
        request.password = secret(wrong);
        bool rejected = false;
        try { restore(request, root, prefs, local, false); } catch (...) { rejected = true; }
        require(rejected && prefs.value("desktop/zoom").toInt() == 90 && !root.exists("accounts.ids"));
        request.password = secret(pass);
        Snapshot roundTrip;
        loadArchive(request, roundTrip);
        require(roundTrip.secrets == source.secrets);
        // A shared URI and a shared profile name must not import discarded passwords.
        {
            QTemporaryDir directory;
            require(directory.isValid());
            QDir stage(directory.path());
            Snapshot existing, imported;
            existing.files = local.files;
            imported.files = source.files;
            const QString duplicate(32, 'b'), fresh(32, 'c'), retained(32, 'd');
            const auto database = stage.filePath("fixture.sqlite3");
            require(sealed::commit(database, imported.files.value("smartproxy.sqlite3")));
            {
                auto db = sql::open(QFileInfo(database).filesystemFilePath());
                sql::execute(db.get(), R"sql(
                    UPDATE proxies SET vault_id=CASE WHEN uri LIKE '%:1002'
                        THEN 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb'
                        ELSE 'cccccccccccccccccccccccccccccccc' END;
                )sql");
            }
            checkDatabase(database);
            imported.files.insert("smartproxy.sqlite3", readFile(database));
            const auto profiles = [&](const QString& file, const QStringList& ids) {
                QSettings config(stage.filePath(file), QSettings::IniFormat);
                config.setValue("ids", ids);
                for (const auto& id : ids)
                    config.setValue(id, QVariantMap{{"name", id == fresh ? "new" : "same"}, {"auth", true}});
                config.sync();
                return readFile(config.fileName());
            };
            existing.files.insert("network.ini", profiles("local.ini", {retained}));
            imported.files.insert("network.ini", profiles("saved.ini", {duplicate, fresh}));
            for (const auto& prefix : {QStringLiteral("proxy:"), QStringLiteral("routes:")}) {
                existing.secrets.insert(prefix + retained, "local");
                imported.secrets.insert(prefix + duplicate, "discard");
                imported.secrets.insert(prefix + fresh, "new");
            }
            mergeProxies(existing, imported, stage);
            for (const auto& prefix : {QStringLiteral("proxy:"), QStringLiteral("routes:")})
                require(!imported.secrets.contains(prefix + duplicate) &&
                        imported.secrets.value(prefix + retained) == "local" &&
                        imported.secrets.value(prefix + fresh) == "new");
        }
        restore(request, root, prefs, local, false);
        require(readFile(root.filePath("accounts.ids")) == "synthetic-profile" &&
                prefs.value("desktop/zoom").toInt() == 125 && smartproxy::ProxyCatalog(path).entries().size() == 3);
        encrypted[encrypted.size() - 1] ^= 1;
        require(sealed::commit(request.file, encrypted));
        try { Snapshot damaged; loadArchive(request, damaged); } catch (...) { return true; }
    } catch (...) {}
    return false;
}
}
