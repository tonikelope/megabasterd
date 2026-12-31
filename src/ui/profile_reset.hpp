#pragma once
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>

namespace mb2::desktop {
// Called only after all profile writers are gone, with the single-instance lock still held.
// Never recurse through the profile. Unknown files and user-selected directories are off limits.
inline bool resetProfile(const QString& path, const QString& cache, QSettings& settings, bool all,
                         bool (*eraseSecrets)(bool))
{
    const auto safe = [](const QFileInfo& entry) {
        return !entry.isSymLink() && !entry.isJunction();
    };
    const QDir root(path);
    if (path.isEmpty() || !root.isAbsolute() || root.isRoot() || !root.exists() ||
        !safe(QFileInfo(path)) || !eraseSecrets) return false;
    QStringList names{"accounts.ids", "accounts.ids.refresh.ini", "network.ini.permissions"};
    if (all) {
        names << "translation.qm" << "file-work.dat" << "accounts.ids.routes" << "smartproxy.sqlite3.sources.json" << "smartproxy.sqlite3.results.json";
        for (const auto* base : {"transfer-history.sqlite3", "uploads.sqlite3", "smartproxy.sqlite3", "protected-items.sqlite3"})
            for (const auto* suffix : {"", "-shm", "-wal", "-journal"}) names.append(QString::fromLatin1(base) + suffix);
    }
    QStringList files;
    const auto consider = [&](QFileInfo entry) {
        if (!safe(entry)) return false;
        if (!entry.exists()) return true;
        if (!entry.isFile() || !entry.isWritable()) return false;
        files.append(entry.absoluteFilePath());
        return true;
    };
    for (const auto& name : names) if (!consider(QFileInfo(root, name))) return false;
    const auto collect = [&](const QString& folder, const QRegularExpression& own) {
        if (!safe(QFileInfo(folder))) return false;
        const QDir dir(folder);
        if (!dir.exists()) return !QFileInfo::exists(folder);
        if (!dir.isReadable()) return false;
        for (const auto& entry : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::System))
            if (own.match(entry.fileName()).hasMatch() && !consider(entry)) return false;
        return true;
    };
    if (!collect(root.filePath("account-cache"), QRegularExpression(R"(\A[0-9a-f]{32}\.mb2\z)"))) return false;
    if (all && !cache.isEmpty() && (!QDir::isAbsolutePath(cache) || QDir(cache).isRoot() || !safe(QFileInfo(cache)) ||
        !collect(QDir(cache).filePath("folder-trees"), QRegularExpression(R"(\A[0-9a-f]{64}\.tree\z)")))) return false;
    settings.sync();
    if (!settings.isWritable() || settings.status() != QSettings::NoError || !eraseSecrets(all)) return false;
    bool ok = true;
    for (const auto& file : files)
        if (!safe(QFileInfo(file)) || !QFile::remove(file)) ok = false;
    if (all) settings.clear();
    else {
        settings.remove("allocationExcluded");
        settings.remove("desktop/downloadAccount");
    }
    settings.sync();
    return ok && settings.status() == QSettings::NoError;
}
}
