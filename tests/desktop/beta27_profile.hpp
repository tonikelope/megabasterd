#pragma once

#include "../../src/ui/desktop_preferences.hpp"
#include "../../src/ui/profile_archive.hpp"
#include <QSettings>
#include "../../src/ui/doctor_store.hpp"
#include "../../src/ui/upload_journal.hpp"
#include "persistence/transfer_store.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <iostream>

namespace mb2::desktop::compatibility {

// These bytes were produced once by 4e3da49 on Windows. The sample contains
// fictional data and disposable test keys only. Never regenerate it using the
// reader under test. The caller has already selected a temporary Windows vault.
inline bool loadBeta27(const QString& fixture)
{
    using Kind = platform::CredentialKind;
    using namespace persistence;
    const auto fail = [](const char* part) {
        std::cerr << "Windows beta 27 profile compatibility failed at " << part << '\n';
        return false;
    };
    QFile sample(fixture);
    if (!sample.open(QIODevice::ReadOnly)) return fail("fixture");
    const auto bytes = sample.readAll();
    if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() !=
        "4f4b39d9fdbc793fe195c596bd762eec0e5d7482fba13fb073a42f018a144949") return fail("fixture checksum");
    const auto profile = QJsonDocument::fromJson(bytes).object();
    const auto field = [&](const char* name) { return profile.value(QLatin1String(name)).toString().toLatin1(); };
    const auto data = [&](const char* name) { return qUncompress(QByteArray::fromBase64(field(name))); };
    const auto seed = [&](Kind kind, const QByteArray& id, const char* name) {
        const auto key = QByteArray::fromHex(field(name));
        const platform::CredentialId label{kind, {id.constData(), static_cast<size_t>(id.size())}};
        return key.size() == 32 && id.size() == 32 &&
            platform::readCredential(label).status == platform::CredentialStatus::notFound &&
            platform::writeCredential(label, std::as_bytes(std::span(key.constData(), size_t(key.size()))))
                == platform::CredentialStatus::success;
    };
    const QTemporaryDir folder;
    if (!folder.isValid()) return fail("temporary directory");
    const auto write = [](const QString& name, const QByteArray& content) {
        QFile file(name);
        return !content.isEmpty() && file.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
               file.write(content) == content.size() && file.flush();
    };
    const QByteArray id("0123456789abcdef0123456789abcdef");
    const auto index = data("accounts");
    const auto bookPath = folder.filePath("accounts.ids");
    const auto journalPath = folder.filePath("uploads.sqlite3");
    const auto historyPath = folder.filePath("transfer-history.sqlite3");
    const auto settings = folder.filePath("settings.ini");
    const cache::Location location{folder.path(), id, {}};
    if (!seed(Kind::importedAccount, index.mid(8, 32), "bookTestKey") ||
        !seed(Kind::accountCache, id, "cacheTestKey") ||
        !seed(Kind::uploadQueue, field("queueId"), "queueTestKey")) return fail("test keys");
    if (!QDir(folder.path()).mkdir("account-cache") || !write(location.fileName(), data("snapshot")) ||
        !write(bookPath, index) || !write(historyPath, data("history")) ||
        !write(journalPath, data("uploads")) || !write(settings, data("settings"))) return fail("profile files");

    // Use only the temporary Windows vault populated by seed() above.
    {
        QSettings prefs(settings, QSettings::IniFormat);
        if (!mb2::desktop::profile::legacyReferences(folder.path(), prefs))
            return fail("legacy profile credential references");
        const QByteArray passphrase("synthetic round trip");
        mb2::desktop::profile::Request backup{folder.filePath("legacy.mb2backup"), true,
            platform::Secret(std::as_bytes(std::span(passphrase.constData(), size_t(passphrase.size())))), {}};
        if (!mb2::desktop::profile::run(backup, folder.path(), prefs)) return fail("profile export");
        prefs.clear();
        const auto key = index.mid(8, 32);
        if (!QFile::remove(bookPath) || !QFile::remove(historyPath) || !QFile::remove(journalPath) ||
            !QFile::remove(location.fileName()) ||
            platform::eraseCredential({Kind::importedAccount, key.toStdString()}) != platform::CredentialStatus::success)
            return fail("stage empty profile");
        backup.saving = false;
        if (!mb2::desktop::profile::run(backup, folder.path(), prefs)) return fail("profile restore");
    }
    // Reopen after a write to catch first-run resets as well as read failures.
    for (int pass = 0; pass < 2; ++pass) {
        doctor::Store book;
        QList<QByteArray> ids;
        if (!book.load(bookPath, ids) || ids != QList<QByteArray>{id}) return fail("account index");
        const auto row = book.records.value(id);
        if (!row.excluded || row.email != "synthetic@example.test" || !row.password ||
            !row.data || row.data->info.free() != 15000000 || row.data->nodes.size() != 1 ||
            row.data->nodes[0].path != "/antiguo.pdf") return fail("imported account");
        const auto secret = row.password->bytes();
        if (std::string_view(reinterpret_cast<const char*>(secret.data()), secret.size()) != "fictional-beta27")
            return fail("synthetic password");
        const auto drive = location.read();
        const auto files = location.find("Árbol", {}, 2, {});
        if (!drive || drive->identity != 42 || drive->free() != 300 || !files || files->size() != 1 ||
            files->front().path != QStringLiteral("/Fotos/Árbol.jpg") || files->front().sdkId != 3 ||
            files->front().link != "abcdEF12") return fail("encrypted drive");
        DesktopPreferences prefs(settings);
        if (prefs.directRecheckMinutes() != (pass ? 95 : 60) || prefs.downloadSlots() != 7 || prefs.uploadSlots() != 5 || prefs.autoMerge() ||
            !prefs.freezeUploads() || !prefs.copyNotifications() || !prefs.transferNotifications()) return fail("preferences");
        TransferStore transfers(std::filesystem::path{historyPath.toStdU16String()});
        const auto history = transfers.recent(10);
        const auto downloads = transfers.downloads();
        if (history.size() != 1 || history.front().fileName != "Árbol.jpg" ||
            history.front().outcome != Outcome::completed || history.front().bytes != 300) return fail("history");
        if (downloads.size() != 1 || downloads.front().state != QueueState::ready ||
            downloads.front().destination.filename() != "pendiente.pdf" || !downloads.front().schedule.frozen ||
            downloads.front().directAfterMs != (pass ? 1800005701000LL : 0) ||
            downloads.front().directFirst != (pass == 0) || downloads.front().origin != DownloadOrigin::crypter ||
            downloads.front().route != DownloadRoute::authorizedProxies) return fail("download queue");
        UploadJournal journal(journalPath);
        const auto uploads = journal.restore();
        if (uploads.size() != 1 || !uploads.front()->started || !uploads.front()->shareAfterUpload ||
            uploads.front()->identity != 42 || uploads.front()->destination != 2 || uploads.front()->folder != "Fotos" ||
            uploads.front()->file.source.filename() != "entrada.bin" || uploads.front()->file.uploadBytes() != 9)
            return fail("upload journal");
        if (!pass) {
            if (!book.save(bookPath, ids)) return fail("account save");
            prefs.setFreezeDownloads(true);
            prefs.setDirectRecheckMinutes(95);
            transfers.rememberWait({std::string(32, 'f'), 509, 1800000001000LL, 1},
                                   downloads.front().transferId, 1800005701000LL);
            journal.reorder({uploads.front()->id});
        } else if (!prefs.freezeDownloads()) return fail("preference update");
    }
    std::cout << "Beta 27 compatibility passed for accounts, drive, preferences, queues and history\n";
    return true;
}

} // namespace mb2::desktop::compatibility
