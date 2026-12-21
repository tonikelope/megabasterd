#include "proxy_test_file.hpp"
#include "mega/public_link.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <openssl/evp.h>
#include <memory>

namespace mb2::desktop {
QByteArray ProxyTestFile::contents()
{
    QByteArray bytes(size, '\0');
    for (int i = 0; i < size; ++i) bytes[i] = static_cast<char>(i & 255);
    return bytes;
}

std::optional<ProxyTestFile> ProxyTestFile::parse(const QByteArray& link)
{
    const std::string_view text(link.constData(), static_cast<std::size_t>(link.size()));
    if (!mega_service::isPublicFileLink(text)) return {};
    auto path = mega_service::publicLinkPath(text);
    path.remove_prefix(path.starts_with("#!") ? 2 : 5);
    const QByteArray handle(path.data(), 8);
    const auto raw = QByteArray::fromBase64(QByteArray(path.data() + 9, 43), QByteArray::Base64UrlEncoding);
    if (raw.size() != 32) return {};

    // MEGA serves ciphertext. Compute the expected 256 bytes locally once per list.
    // The fragment never enters a request, a proxy worker or the results table.
    unsigned char key[16], iv[16]{};
    for (int i = 0; i < 16; ++i) key[i] = raw[i] ^ raw[16 + i];
    for (int i = 0; i < 8; ++i) iv[i] = static_cast<unsigned char>(raw[16 + i]);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    auto bytes = contents();
    auto* data = reinterpret_cast<unsigned char*>(bytes.data());
    int written = 0;
    if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_128_ctr(), nullptr, key, iv) != 1 ||
        EVP_EncryptUpdate(ctx.get(), data, &written, data, size) != 1 || written != size) return {};
    return ProxyTestFile{handle, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256)};
}

std::optional<ProxyTestFile> ProxyTestFile::load(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 128) return {};
    return parse(file.read(128));
}

bool ProxyTestFile::save(const QString& path, const QByteArray& link)
{
    if (!parse(link)) return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(link) == link.size() && file.commit();
}
} // namespace mb2::desktop
