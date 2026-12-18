#pragma once

#include <QStringView>
#include <QCryptographicHash>
#include <QUuid>
#include <algorithm>

namespace mb2::desktop {
inline QByteArray accountKey(const QString& email)
{
    return QCryptographicHash::hash(email.toCaseFolded().toUtf8(), QCryptographicHash::Sha256).first(16).toHex();
}

inline QByteArray sessionKey(const QByteArray& account)
{
#ifdef MB2_DESKTOP_TEST
    // Keep saved-session tests isolated even if a fixture address exists on this machine.
    static const auto scope = QUuid::createUuid().toRfc4122();
    return QCryptographicHash::hash(scope + account, QCryptographicHash::Sha256).first(16).toHex();
#else
    return account;
#endif
}

inline bool validAccountEmail(QStringView email)
{
    const auto at = email.indexOf(u'@');
    return email.size() <= 320 && at > 0 && at < email.size() - 1 && at == email.lastIndexOf(u'@') &&
           std::ranges::none_of(email, [](QChar c) { return c.isSpace() || !c.isPrint(); });
}
// The vault lookup key identifies the requested address. A restored session must
// independently identify the same account before it can populate any drive cache.
inline bool matchesSession(const QByteArray& key, quint64 expected, const QString& email, quint64 identity)
{
    return identity && (!expected || expected == identity) && validAccountEmail(email) && key == accountKey(email);
}
} // namespace mb2::desktop
