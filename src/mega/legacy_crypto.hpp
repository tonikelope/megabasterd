#pragma once

#include <QByteArray>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <memory>
#include <optional>

namespace mb2::legacy {
enum class Padding { pkcs7, none };

inline std::optional<QByteArray> decryptBlocks(const QByteArray& data, const QByteArray& key,
                                               const QByteArray& iv, const EVP_CIPHER* cipher,
                                               Padding padding, int limit)
{
    if (!cipher || key.size() != EVP_CIPHER_key_length(cipher) || iv.size() != EVP_CIPHER_iv_length(cipher)
        || data.isEmpty() || data.size() % 16 || data.size() > limit)
        return std::nullopt;
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    auto ptr = [](const QByteArray& b) { return reinterpret_cast<const unsigned char*>(b.constData()); };
    QByteArray output(data.size() + 16, Qt::Uninitialized);
    auto* out = reinterpret_cast<unsigned char*>(output.data());
    int size = 0, last = 0;
    if (!ctx || EVP_DecryptInit_ex(ctx.get(), cipher, nullptr, ptr(key), iv.isEmpty() ? nullptr : ptr(iv)) != 1
        || (padding == Padding::none && EVP_CIPHER_CTX_set_padding(ctx.get(), 0) != 1)
        || EVP_DecryptUpdate(ctx.get(), out, &size, ptr(data), static_cast<int>(data.size())) != 1
        || EVP_DecryptFinal_ex(ctx.get(), out + size, &last) != 1) {
        OPENSSL_cleanse(out, static_cast<std::size_t>(output.size()));
        return std::nullopt;
    }
    output.resize(size + last);
    return output;
}

inline std::optional<QByteArray> decryptCbc(const QByteArray& data, const QByteArray& key,
                                            const QByteArray& iv, Padding padding)
{
    return decryptBlocks(data, key, iv, EVP_aes_256_cbc(), padding, 262144);
}

} // namespace mb2::legacy
