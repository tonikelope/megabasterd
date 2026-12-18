#pragma once
#include "doctor_import.hpp"

namespace mb2::desktop::doctor {
// A single authenticated index avoids two system keychain calls per offline account.
// IDs not in records are ordinary accounts with individual keychain entries.
struct Store {
    QByteArray keyId;
    QHash<QByteArray, Account> records;
    bool load(const QString& path, QList<QByteArray>& ids);
    bool save(const QString& path, const QList<QByteArray>& ids);
};
} // namespace mb2::desktop::doctor
