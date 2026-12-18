#include "account_cache.hpp"
#include "platform/credential_store.hpp"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QSaveFile>
#include <sodium.h>
#include <limits>

namespace mb2::desktop::cache {
namespace {
using namespace mega_service;
using platform::CredentialStatus;
constexpr quint32 version = 0x4d423201;
constexpr int nonceSize = crypto_secretbox_NONCEBYTES, tagSize = crypto_secretbox_MACBYTES;
constexpr int headerSize = 4 + 8 * 5 + 4 * 4;
constexpr int maxPayload = 96 * 1024 * 1024;
constexpr int prefixSize = nonceSize + tagSize + headerSize;
struct Folder {
    qsizetype parent;
    QString name;
    qsizetype match;
    qint64 bytes = 0;

    void add(qint64 value) {
        if (value < 0 || bytes < 0 || value > std::numeric_limits<qint64>::max() - bytes)
            bytes = -1;
        else
            bytes += value;
    }
};

platform::CredentialId key(const QByteArray& id)
{
    return {platform::CredentialKind::accountCache, {id.constData(), static_cast<std::size_t>(id.size())}};
}

platform::Secret loadKey(const QByteArray& id, bool create)
{
    if (sodium_init() < 0) return {};
    auto current = platform::readCredential(key(id));
    if (current.status == CredentialStatus::success && current.secret.bytes().size() == crypto_secretbox_KEYBYTES)
        return std::move(current.secret);
    if (!create || current.status != CredentialStatus::notFound) return {};
    unsigned char bytes[crypto_secretbox_KEYBYTES];
    crypto_secretbox_keygen(bytes);
    platform::Secret secret(std::as_bytes(std::span(bytes)));
    sodium_memzero(bytes, sizeof(bytes));
    if (platform::writeCredential(key(id), secret.bytes()) != CredentialStatus::success) return {};
    return secret;
}

unsigned char* raw(QByteArray& data) { return reinterpret_cast<unsigned char*>(data.data()); }
const unsigned char* raw(const QByteArray& data) { return reinterpret_cast<const unsigned char*>(data.constData()); }
const unsigned char* raw(const platform::Secret& secret) {
    return reinterpret_cast<const unsigned char*>(secret.bytes().data());
}

// A fresh random nonce for every snapshot. Its low bit distinguishes header and tree.
// Exchanging either part between files fails authentication.
bool seal(QSaveFile& out, QByteArray& data, const QByteArray& nonce, const platform::Secret& secret)
{
    QByteArray encrypted(data.size() + tagSize, Qt::Uninitialized);
    const auto rc = crypto_secretbox_easy(raw(encrypted), raw(data), data.size(), raw(nonce), raw(secret));
    sodium_memzero(data.data(), data.size());
    return !rc && out.write(encrypted) == encrypted.size();
}

bool unseal(QFile& in, int size, QByteArray& data, const QByteArray& nonce, const platform::Secret& secret)
{
    const auto encrypted = in.read(size + tagSize);
    if (encrypted.size() != size + tagSize) return false;
    data.resize(size);
    return crypto_secretbox_open_easy(raw(data), raw(encrypted), encrypted.size(), raw(nonce), raw(secret)) == 0;
}

} // namespace

struct Snapshot {
    Summary info;
    quint64 root = 0;
    QByteArray payload;
    ~Snapshot() { if (!payload.isEmpty()) sodium_memzero(payload.data(), payload.size()); }
    bool open(const Location& location, bool nodes)
    {
        if (!location.persistent()) return false;
        QFile in(location.fileName());
        if (!in.open(QIODevice::ReadOnly) || in.size() < prefixSize + tagSize ||
            in.size() > prefixSize + tagSize + maxPayload) return false;
        const auto secret = loadKey(location.id, false);
        if (secret.bytes().empty()) return false;
        auto nonce = in.read(nonceSize);
        QByteArray header;
        if (nonce.size() != nonceSize || !unseal(in, headerSize, header, nonce, secret)) return false;
        QDataStream stream(header);
        stream.setVersion(QDataStream::Qt_6_0);
        quint32 format = 0, length = 0;
        stream >> format >> info.identity >> root >> info.updated >> info.used >> info.capacity
               >> info.files >> info.folders >> info.links >> length;
        if (stream.status() != QDataStream::Ok || format != version || length > maxPayload ||
            in.size() != prefixSize + tagSize + length || quint64(info.files) + info.folders > DriveSnapshot::maxNodes ||
            info.used < 0 || info.capacity < 0) return false;
        nonce[0] ^= 1;
        return !nodes || unseal(in, static_cast<int>(length), payload, nonce, secret);
    }
};

bool Location::persistent() const
{
    return !directory.isEmpty() && QDir::isAbsolutePath(directory) && id.size() == 32 &&
        QByteArray::fromHex(id).toHex() == id;
}

QString Location::fileName() const
{
    return QDir(directory).filePath(QStringLiteral("account-cache/") + QString::fromLatin1(id) + QStringLiteral(".mb2"));
}

std::optional<Summary> Location::read() const
{
    if (memory) return memory->info;
    if (imported && !QFile::exists(fileName()))
        return imported->info.updated ? std::optional<Summary>{imported->info} : std::nullopt;
    Snapshot snapshot;
    if (!snapshot.open(*this, false)) return {};
    return snapshot.info;
}

static bool encodeTree(Snapshot& snapshot, const MegaAccountSession::Storage& storage,
                       const DriveSnapshot& tree, core::StopToken stop)
{
    if (!tree.root || storage.result.status != AccountStatus::success || storage.used < 0 || storage.capacity < 0 ||
        storage.identity != tree.identity || !storage.identity || tree.nodes.size() > DriveSnapshot::maxNodes ||
        stop.stop_requested()) return {};
    snapshot.root = tree.root;
    auto& info = snapshot.info;
    info = {storage.identity, QDateTime::currentMSecsSinceEpoch(), storage.used, storage.capacity};
    QDataStream writer(&snapshot.payload, QIODevice::WriteOnly);
    writer.setVersion(QDataStream::Qt_6_0);
    // SDK tree traversal is post-order. Assigning parents in reverse validates every path in linear time.
    QHash<quint64, bool> folders;
    folders.insert(tree.root, true);
    for (auto it = tree.nodes.rbegin(); it != tree.nodes.rend(); ++it) {
        const auto& node = it->node;
        const bool folder = node.kind == RemoteNodeKind::folder;
        if (stop.stop_requested() || folders.contains(node.handle) || !folders.value(it->parent) ||
            node.displayName.empty() || node.displayName.size() > 65535 || it->publicHandle.size() > 8 ||
            (!folder && (node.kind != RemoteNodeKind::file || node.bytes < 0))) return {};
        folders.insert(node.handle, folder);
        if (folder) ++info.folders;
        else ++info.files;
        if (!it->publicHandle.empty()) ++info.links;
        writer << quint64(node.handle) << quint64(it->parent) << qint64(node.bytes) << folder
               << QByteArray::fromStdString(node.displayName) << QByteArray::fromStdString(it->publicHandle);
        if (writer.status() != QDataStream::Ok || snapshot.payload.size() > maxPayload) return {};
    }
    return !stop.stop_requested();
}

Location Location::temporary(const MegaAccountSession::Storage& storage, const DriveSnapshot& tree, core::StopToken stop)
{
    Location view;
    auto snapshot = std::make_shared<Snapshot>();
    if (encodeTree(*snapshot, storage, tree, stop)) view.memory = std::move(snapshot);
    return view;
}

std::optional<Summary> Location::replace(const MegaAccountSession::Storage& storage,
                                         const DriveSnapshot& tree, core::StopToken stop) const
{
    Snapshot snapshot;
    if (!persistent() || !encodeTree(snapshot, storage, tree, stop)) return {};
    const auto& info = snapshot.info;
    QByteArray header;
    QDataStream meta(&header, QIODevice::WriteOnly);
    meta.setVersion(QDataStream::Qt_6_0);
    meta << version << info.identity << quint64(tree.root) << info.updated << info.used << info.capacity
         << info.files << info.folders << info.links << quint32(snapshot.payload.size());
    if (header.size() != headerSize || stop.stop_requested() || !QDir(directory).mkpath(QStringLiteral("account-cache"))) return {};
    QSaveFile out(fileName());
    if (!out.open(QIODevice::WriteOnly)) return {};
    const auto secret = loadKey(id, true);
    if (secret.bytes().empty()) return {};
    QByteArray nonce(nonceSize, Qt::Uninitialized);
    randombytes_buf(raw(nonce), nonce.size());
    if (out.write(nonce) != nonceSize || !seal(out, header, nonce, secret)) return {};
    nonce[0] ^= 1;
    if (!seal(out, snapshot.payload, nonce, secret) || stop.stop_requested() || !out.commit()) return {};
    return info;
}

std::optional<QList<Match>> Location::find(const QString& name, const QSet<QByteArray>& publicIds,
                                            int limit, core::StopToken stop) const
{
    if (limit < 1 || stop.stop_requested()) return {};
    if (imported && !QFile::exists(fileName())) {
        // MegaDoctor saved measured folder sizes. A link-only entry may be
        // missing descendants, so never infer a total from an imported path.
        QList<Match> matches;
        for (const auto& node : imported->nodes) {
            if (stop.stop_requested()) return {};
            if (publicIds.isEmpty() ? node.path.contains(name, Qt::CaseInsensitive) || node.handle.compare(name, Qt::CaseInsensitive) == 0
                                 : !node.link.isEmpty() && publicIds.contains(node.link.toLatin1())) {
                matches.append({node.path, node.folder, node.size, node.handle, node.link});
                if (matches.size() >= limit) break;
            }
        }
        return matches;
    }
    Snapshot disk;
    if (!memory && !disk.open(*this, true)) return {};
    const auto& snapshot = memory ? *memory : disk;
    QDataStream stream(snapshot.payload);
    stream.setVersion(QDataStream::Qt_6_0);
    // Current and previous SDK snapshots store parents before children.
    // A folder's own getSize() does not give the total of its current files.
    QHash<quint64, qsizetype> byHandle;
    QList<Folder> folders;
    QList<Match> matches;
    bool needTotals = false;
    for (quint32 i = 0; i < snapshot.info.files + snapshot.info.folders; ++i) {
        if (stop.stop_requested()) return {};
        quint64 handleId = 0, parentId = 0;
        qint64 size = -1;
        bool folder = false;
        QByteArray label, link;
        stream >> handleId >> parentId >> size >> folder >> label >> link;
        if (stream.status() != QDataStream::Ok) return {};
        const auto parent = parentId == snapshot.root ? qsizetype{-1} : byHandle.value(parentId, -1);
        if (parent < 0 && parentId != snapshot.root) return {};
        if (!folder && parent >= 0) folders[parent].add(size);
        if (!folder && matches.size() >= limit) continue;

        QString nodeName = QString::fromUtf8(label);
        qsizetype match = -1;
        if (matches.size() < limit && (publicIds.isEmpty()
                ? nodeName.contains(name, Qt::CaseInsensitive) : publicIds.contains(link))) {
            QString path = u'/' + nodeName;
            for (auto next = parent; next >= 0; next = folders.at(next).parent) {
                if (path.size() > 32768 || stop.stop_requested()) return {};
                path.prepend(u'/' + folders.at(next).name);
            }
            match = matches.size();
            matches.append({path, folder, size, {}, QString::fromLatin1(link), handleId, parentId, nodeName});
            needTotals |= folder;
            // A limited search must still count children beyond its last hit.
            if (matches.size() >= limit && !needTotals) break;
        }
        if (folder) {
            byHandle.insert(handleId, folders.size());
            folders.append(Folder{parent, std::move(nodeName), match});
        }
    }
    if (needTotals) {
        for (auto i = folders.size(); i > 0; --i) {
            if (stop.stop_requested()) return {};
            const auto& folder = folders.at(i - 1);
            if (folder.match >= 0) matches[folder.match].bytes = folder.bytes;
            if (folder.parent >= 0) folders[folder.parent].add(folder.bytes);
        }
    }
    return matches;
}

bool Location::erase() const
{
    if (!persistent()) return false;
    const auto status = platform::eraseCredential(key(id));
    return (!QFile::exists(fileName()) || QFile::remove(fileName())) &&
           (status == CredentialStatus::success || status == CredentialStatus::notFound);
}
} // namespace mb2::desktop::cache
