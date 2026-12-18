#pragma once

#include "platform/credential_store.hpp"
#include <QFile>

namespace mb2::desktop::sealed {

struct Buffer {
    QByteArray data;
    ~Buffer();
    unsigned char* raw() { return reinterpret_cast<unsigned char*>(data.data()); }
};

// Keys are looked up in separate namespaces. All calls run on a storage worker.
struct Format {
    const char* prefix;
    platform::CredentialKind kind;
    platform::CredentialId credential(const QByteArray& id) const;
    bool read(QFile& file, QByteArray& keyId, Buffer& plain) const;
    bool write(const QString& path, QByteArray& keyId, Buffer& plain) const;
};

bool commit(const QString& path, QByteArrayView data);
bool valid(const QByteArray& id);
} // namespace mb2::desktop::sealed
