#include "sealed_file.hpp"
#include <QSaveFile>
#include <QUuid>
#include <sodium.h>

namespace mb2::desktop::sealed {
constexpr int keyLen = crypto_secretbox_KEYBYTES;
constexpr int nonceLen = crypto_secretbox_NONCEBYTES;
constexpr int tagLen = crypto_secretbox_MACBYTES;
using platform::CredentialStatus;
platform::CredentialId Format::credential(const QByteArray& id) const {
    return {kind, {id.constData(), static_cast<size_t>(id.size())}};
}

Buffer::~Buffer() { if (!data.isEmpty()) sodium_memzero(data.data(), data.size()); }

bool valid(const QByteArray& id) { return id.size() == 32 && QByteArray::fromHex(id).toHex() == id; }
bool commit(const QString& path, QByteArrayView data) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data.data(), data.size()) == data.size() && file.commit();
}

bool Format::read(QFile& file, QByteArray& keyId, Buffer& plain) const {
    if (!file.seek(0) || file.read(8) != prefix || sodium_init() < 0) return false;
    keyId = file.read(32);
    if (!valid(keyId)) return false;
    const auto key = platform::readCredential(credential(keyId));
    if (key.status != CredentialStatus::success || key.secret.bytes().size() != keyLen) return false;
    const auto nonce = file.read(nonceLen);
    const auto cipher = file.readAll();
    if (nonce.size() != nonceLen || cipher.size() < tagLen || file.error() != QFile::NoError) return false;
    plain.data.resize(cipher.size() - tagLen);
    if (crypto_secretbox_open_easy(plain.raw(), reinterpret_cast<const unsigned char*>(cipher.constData()), cipher.size(),
            reinterpret_cast<const unsigned char*>(nonce.constData()),
            reinterpret_cast<const unsigned char*>(key.secret.bytes().data())) != 0) return false;
    return true;
}

bool Format::write(const QString& path, QByteArray& keyId, Buffer& plain) const {
    if (sodium_init() < 0) return false;
    const bool fresh = keyId.isEmpty();
    const QByteArray id = fresh ? QUuid::createUuid().toRfc4122().toHex() : keyId;
    Buffer random;
    if (fresh) {
        random.data.resize(keyLen);
        crypto_secretbox_keygen(random.raw());
        if (platform::readCredential(credential(id)).status != CredentialStatus::notFound ||
            platform::writeCredential(credential(id), std::as_bytes(std::span(random.data.constData(), size_t(keyLen))))
                != CredentialStatus::success) return false;
    }
    const auto key = platform::readCredential(credential(id));
    bool ok = key.status == CredentialStatus::success && key.secret.bytes().size() == keyLen;
    if (ok) {
        QByteArray payload = QByteArray(prefix) + id;
        const auto size = payload.size();
        payload.resize(size + nonceLen + tagLen + plain.data.size());
        auto* nonce = reinterpret_cast<unsigned char*>(payload.data()) + size;
        randombytes_buf(nonce, nonceLen);
        ok = crypto_secretbox_easy(nonce + nonceLen, plain.raw(), plain.data.size(), nonce,
            reinterpret_cast<const unsigned char*>(key.secret.bytes().data())) == 0 && commit(path, payload);
    }
    if (ok) keyId = id;
    else if (fresh) (void)platform::eraseCredential(credential(id));
    return ok;
}
} // namespace mb2::desktop::sealed
