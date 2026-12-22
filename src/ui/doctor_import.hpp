#pragma once
#include "account_cache.hpp"
#include "platform/credential_store.hpp"
#include "core/cancellation.hpp"
#include <QHash>
#include <QSet>
#include <memory>

namespace mb2::desktop::doctor {
struct Account {
    QString email;
    std::shared_ptr<const platform::Secret> password;
    std::shared_ptr<const cache::Imported> data;
    bool excluded = false;
};
struct Batch {
    QList<Account> accounts;
    int skipped = 0, unmatched = 0, nodes = 0, links = 0, spaces = 0, exclusions = 0;
    QByteArray fingerprint;
};
// Fixed data files only. No JVM, object instantiation, session tokens or network.
struct PasswordRequired {};
Batch read(const QString& directory, QSet<QString> existing, const platform::Secret* master = nullptr,
           core::StopToken stop = {});
QByteArray fingerprint(const QString& directory);
} // namespace mb2::desktop::doctor
