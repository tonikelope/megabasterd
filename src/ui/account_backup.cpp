#include "account_backup.hpp"
#include "account_email.hpp"
#include "sealed_file.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryFile>
#include <QtEndian>
#include <cstring>
#include <sodium.h>

namespace mb2::desktop::backup {
namespace {
// The version fixes the KDF parameters. Input cannot set the work or memory cost.
constexpr QByteArrayView magic{"MB2ACCT1"};
constexpr qsizetype headerBytes = magic.size() + crypto_pwhash_SALTBYTES + crypto_secretbox_NONCEBYTES;
constexpr qsizetype overhead = headerBytes + crypto_secretbox_MACBYTES;
constexpr qsizetype maxAddress = 1280, maxSecret = 4096;
constexpr qsizetype maxSize = overhead + 4 + maxAccounts * (4 + maxAddress + maxSecret);

bool derive(sealed::Buffer& key, const platform::Secret& passphrase, const unsigned char* salt)
{
    const auto pass = passphrase.bytes();
    if (pass.empty() || pass.size() > 4096) return false;
    key.data.resize(crypto_secretbox_KEYBYTES);
    return crypto_pwhash(key.raw(), crypto_secretbox_KEYBYTES, reinterpret_cast<const char*>(pass.data()),
                         pass.size(), salt, 3, 64 * 1024 * 1024, crypto_pwhash_ALG_ARGON2ID13) == 0;
}

bool validSecret(QByteArrayView pass)
{
    return !pass.isEmpty() && pass.size() <= maxSecret && pass.isValidUtf8() &&
           !pass.contains('\0') && !pass.contains('\n') && !pass.contains('\r');
}

bool validPath(const QString& path)
{
    return QDir::isAbsolutePath(path) && path.endsWith(QStringLiteral(".mb2accounts"), Qt::CaseInsensitive);
}
} // namespace

bool save(const QString& path, const QList<Account>& accounts, const platform::Secret& passphrase,
          core::StopToken stop)
{
    if (stop.stop_requested() || !validPath(path) || accounts.isEmpty() || accounts.size() > maxAccounts || sodium_init() < 0) return false;
    const QFileInfo target{path};
    if (target.exists() || target.isSymLink()) return false;
    qsizetype length = 4;
    QSet<QString> seen;
    for (const auto& row : accounts) {
        const auto address = row.email.toCaseFolded();
        if (!row.password || !validAccountEmail(row.email) || seen.contains(address)) return false;
        seen.insert(address);
        const auto bytes = row.password->bytes();
        if (!validSecret({reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())})) return false;
        length += 4 + row.email.toUtf8().size() + static_cast<qsizetype>(bytes.size());
    }

    sealed::Buffer clear, key;
    clear.data.resize(length);
    auto* out = clear.raw();
    qToBigEndian(static_cast<quint32>(accounts.size()), out);
    out += 4;
    for (const auto& row : accounts) {
        const auto name = row.email.toUtf8();
        const auto pass = row.password->bytes();
        qToBigEndian(static_cast<quint16>(name.size()), out);
        qToBigEndian(static_cast<quint16>(pass.size()), out + 2);
        out += 4;
        std::memcpy(out, name.constData(), static_cast<size_t>(name.size()));
        out += name.size();
        std::memcpy(out, pass.data(), pass.size());
        out += pass.size();
    }

    QByteArray payload(magic.data(), magic.size());
    payload.resize(overhead + length);
    auto* salt = reinterpret_cast<unsigned char*>(payload.data()) + magic.size();
    auto* nonce = salt + crypto_pwhash_SALTBYTES;
    randombytes_buf(salt, crypto_pwhash_SALTBYTES);
    randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
    if (stop.stop_requested() || !derive(key, passphrase, salt) || stop.stop_requested() ||
        crypto_secretbox_easy(nonce + crypto_secretbox_NONCEBYTES, clear.raw(), length, nonce, key.raw()) != 0)
        return false;

    // Publish only a complete encrypted file. Refuse an existing name even if
    // another process creates the destination while Argon2 is running.
    QTemporaryFile file(target.dir().filePath(QStringLiteral(".mb2-accounts-XXXXXX")));
    if (!file.open() || file.write(payload) != payload.size() || !file.flush()) return false;
    file.close();
    if (file.error() != QFile::NoError || stop.stop_requested() || !file.rename(path)) return false;
    file.setAutoRemove(false);
    return true;
}

std::optional<QList<Account>> load(const QString& path, const platform::Secret& passphrase)
{
    const QFileInfo info(path);
    if (!validPath(path) || !info.isFile() || info.isSymLink() || sodium_init() < 0) return {};
    QFile file(path);
    if (!file.open(QFile::ReadOnly)) return {};
    const auto size = file.size();
    if (size <= overhead + 4 || size > maxSize) return {};
    const auto payload = file.read(size);
    if (payload.size() != size || !file.atEnd() || file.error() != QFile::NoError ||
        !QByteArrayView(payload).startsWith(magic)) return {};
    const auto* salt = reinterpret_cast<const unsigned char*>(payload.constData()) + magic.size();
    const auto* nonce = salt + crypto_pwhash_SALTBYTES;
    sealed::Buffer clear, key;
    if (!derive(key, passphrase, salt)) return {};
    clear.data.resize(size - overhead);
    if (crypto_secretbox_open_easy(clear.raw(), nonce + crypto_secretbox_NONCEBYTES, size - headerBytes,
                                   nonce, key.raw()) != 0) return {};
    QByteArrayView input(clear.data);
    const auto count = qFromBigEndian<quint32>(input.data());
    if (!count || count > maxAccounts) return {};
    input = input.sliced(4);
    QSet<QString> seen;
    QList<Account> result;
    result.reserve(count);
    for (quint32 i = 0; i < count; ++i) {
        if (input.size() < 4) return {};
        const auto nameLen = qFromBigEndian<quint16>(input.data());
        const auto passLen = qFromBigEndian<quint16>(input.data() + 2);
        if (!nameLen || nameLen > maxAddress || input.size() < 4 + nameLen + passLen) return {};
        const auto name = input.sliced(4, nameLen);
        const auto secret = input.sliced(4 + nameLen, passLen);
        if (!name.isValidUtf8() || !validSecret(secret)) return {};
        const auto email = QString::fromUtf8(name);
        const auto address = email.toCaseFolded();
        if (!validAccountEmail(email) || seen.contains(address)) return {};
        seen.insert(address);
        result.append(Account{email, std::make_shared<platform::Secret>(
            std::as_bytes(std::span(secret.data(), static_cast<size_t>(secret.size()))))});
        input = input.sliced(4 + nameLen + passLen);
    }
    if (!input.isEmpty()) return {};
    return result;
}
} // namespace mb2::desktop::backup
