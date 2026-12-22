#pragma once

#include "platform/credential_store.hpp"
#include "core/cancellation.hpp"
#include <QList>
#include <QString>
#include <memory>
#include <optional>

namespace mb2::desktop::backup {
// Independent of the machine vault, SDK sessions, cached trees and allocation settings.
struct Account {
    QString email;
    std::shared_ptr<const platform::Secret> password;
};
inline constexpr int maxAccounts = 10000;
bool save(const QString& path, const QList<Account>& accounts, const platform::Secret& passphrase,
          core::StopToken stop = {});
std::optional<QList<Account>> load(const QString& path, const platform::Secret& passphrase);
} // namespace mb2::desktop::backup
