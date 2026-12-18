#include "folder_cache.hpp"
#include "mega/folder_link.hpp"
#include "sealed_file.hpp"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <sodium.h>

namespace mb2::desktop {
namespace {

constexpr qint64 maxAge = 24 * 60 * 60;
constexpr qint64 maxFile = 64 * 1024 * 1024;
constexpr int overhead = crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES;
constexpr quint32 version = 1;
constexpr int maxName = 1024;

bool recent(qint64 stamp, qint64 now)
{
    return stamp > now - maxAge && stamp <= now;
}

bool regular(const QFileInfo& info)
{
    return info.isFile() && !info.isSymLink() && !info.isJunction();
}

bool usable(const QFileInfo& info, qint64 now)
{
    return regular(info) && info.size() > overhead && info.size() <= maxFile &&
        recent(info.lastModified().toSecsSinceEpoch(), now);
}

// Domain-separated BLAKE2b output. The public filename and the secretbox
// key use disjoint halves. Even links into the same share are independent
// when they carry a different secret, selector or expected node kind.
struct Snapshot {
    QString path;
    unsigned char digest[64]{};
    const unsigned char* key() const { return digest + 32; }
    ~Snapshot() { sodium_memzero(digest, sizeof digest); }

    Snapshot(const QString& directory, std::string_view link)
    {
        if (directory.isEmpty()) return;
        const auto parts = mega_service::detail::parseFolderLink(link);
        if (!parts) return;
        using Kind = mega_service::PublicFolderNodeKind;
        const char kind = parts->selectedKind == Kind::file ? 'f' :
                          parts->selectedKind == Kind::folder ? 'd' : '-';
        crypto_generichash_state state;
        crypto_generichash_init(&state, nullptr, 0, sizeof digest);
        for (const auto field : {std::string_view{"mb2-folder-tree-v1"}, parts->handle,
                parts->key, std::string_view{&kind, 1}, parts->selectedHandle})
            if (!field.empty()) crypto_generichash_update(&state, reinterpret_cast<const unsigned char*>(field.data()), field.size());
        crypto_generichash_final(&state, digest, sizeof digest);
        sodium_memzero(&state, sizeof state);
        const auto id = QByteArray::fromRawData(reinterpret_cast<const char*>(digest), 32).toHex();
        path = QDir(directory).filePath(QString::fromLatin1(id) + QStringLiteral(".tree"));
    }
};
} // namespace

FolderCache::FolderCache(const QString& directory)
{
    if (directory.isEmpty() || !QDir::isAbsolutePath(directory) || sodium_init() < 0) return;
    const QFileInfo info(directory);
    if (info.isSymLink() || info.isJunction() || (info.exists() && !info.isDir())) return;
    directory_ = directory;
    if (!info.exists()) return;
    const auto now = QDateTime::currentSecsSinceEpoch();
    const auto files = QDir(directory).entryInfoList({QStringLiteral("*.tree")},
        QDir::Files | QDir::NoSymLinks, QDir::Time);
    static const QRegularExpression own{QStringLiteral(R"(\A[0-9a-f]{64}\.tree\z)")};
    for (const auto& file : files) {
        if (!own.match(file.fileName()).hasMatch() || !regular(file)) continue;
        if (!usable(file, now)) {
            QFile::remove(file.filePath());
            continue;
        }
        entries_.append({file.filePath(), file.size()});
        bytes_ += file.size();
    }
    trim();
}

void FolderCache::trim()
{
    while (entries_.size() > 128 || bytes_ > 256 * 1024 * 1024) {
        const auto oldest = entries_.takeLast();
        bytes_ -= oldest.bytes;
        QFile::remove(oldest.path);
    }
}

bool FolderCache::available(std::string_view link) const
{
    if (entries_.isEmpty()) return false;
    const Snapshot entry(directory_, link);
    return !entry.path.isEmpty() && usable(QFileInfo(entry.path), QDateTime::currentSecsSinceEpoch());
}

bool FolderCache::read(std::string_view link, Tree& tree, core::StopToken stop) const
{
    const Snapshot entry(directory_, link);
    const auto now = QDateTime::currentSecsSinceEpoch();
    const QFileInfo directory(directory_);
    if (entry.path.isEmpty() || stop.stop_requested() || directory.isSymLink() || directory.isJunction() ||
        !usable(QFileInfo(entry.path), now)) return false;
    QFile file(entry.path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto data = file.read(maxFile + 1);
    if (data.size() <= overhead || data.size() > maxFile || file.error() != QFile::NoError) return false;
    const auto* nonce = reinterpret_cast<const unsigned char*>(data.constData());
    sealed::Buffer clear;
    clear.data.resize(data.size() - overhead);
    if (crypto_secretbox_open_easy(clear.raw(), nonce + crypto_secretbox_NONCEBYTES,
            data.size() - crypto_secretbox_NONCEBYTES, nonce, entry.key()) != 0) return false;

    QDataStream in(&clear.data, QIODevice::ReadOnly);
    quint32 format = 0;
    qint64 written = 0;
    qint32 count = 0;
    in >> format >> written >> count;
    if (format != version || !recent(written, now) || count < 1 ||
        count > PublicFolderController::maxNodes || count > clear.data.size() / 23) return false;
    Tree decoded;
    decoded.reserve(count);
    PublicFolderController::Builder builder{decoded, {}};
    // Preorder. Each end is exclusive and must be contained in its parent.
    // Rebuild totals, collision-safe paths and selection just as for fresh SDK pages.
    const auto readNode = [&](auto& self, int parent, int limit, QSet<QString>& used) -> bool {
        if (stop.stop_requested()) return false;
        quint64 handle = 0;
        qint64 bytes = 0;
        qint32 end = 0;
        quint16 length = 0;
        in >> handle >> bytes >> end >> length;
        if (in.status() != QDataStream::Ok || bytes < -1 || end <= decoded.size() || end > limit ||
            (bytes >= 0 && end != decoded.size() + 1) || !length || length > maxName) return false;
        std::string name(length, '\0');
        if (in.readRawData(name.data(), length) != length) return false;
        using Kind = mega_service::PublicFolderNodeKind;
        const auto index = builder.append({handle, bytes < 0 ? Kind::folder : Kind::file, name, bytes}, parent, used);
        if (index < 0 || decoded.at(index).name.toStdString() != name) return false;
        QSet<QString> children;
        while (decoded.size() < end)
            if (!self(self, index, end, children)) return false;
        return builder.finish(index);
    };
    QSet<QString> names;
    if (!readNode(readNode, -1, count, names) || decoded.size() != count ||
        in.status() != QDataStream::Ok || !in.atEnd() || stop.stop_requested()) return false;
    tree = std::move(decoded);
    return true;
}

void FolderCache::write(std::string_view link, const Tree& tree, core::StopToken stop)
{
    const Snapshot entry(directory_, link);
    if (entry.path.isEmpty() || tree.isEmpty() || tree.size() > PublicFolderController::maxNodes ||
        tree.front().end != tree.size() || stop.stop_requested()) return;
    sealed::Buffer clear;
    QDataStream out(&clear.data, QIODevice::WriteOnly);
    out << version << QDateTime::currentSecsSinceEpoch() << qint32(tree.size());
    for (const auto& node : tree) {
        if (stop.stop_requested()) return;
        const auto name = node.name.toUtf8();
        if (name.isEmpty() || name.size() > maxName) return;
        out << quint64(node.handle) << qint64(node.folder ? -1 : node.size) << qint32(node.end)
            << quint16(name.size());
        if (out.writeRawData(name.constData(), int(name.size())) != name.size() ||
            clear.data.size() > maxFile - overhead) return;
    }
    if (out.status() != QDataStream::Ok || !QDir().mkpath(directory_)) return;
    const QFileInfo directory(directory_), file(entry.path);
    if (!directory.isDir() || directory.isSymLink() || directory.isJunction() ||
        file.isSymLink() || file.isJunction() || (file.exists() && !file.isFile())) return;
    QByteArray data(clear.data.size() + overhead, Qt::Uninitialized);
    auto* nonce = reinterpret_cast<unsigned char*>(data.data());
    randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
    if (crypto_secretbox_easy(nonce + crypto_secretbox_NONCEBYTES, clear.raw(), clear.data.size(),
            nonce, entry.key()) != 0 || stop.stop_requested() || !sealed::commit(entry.path, data)) return;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->path != entry.path) continue;
        bytes_ -= it->bytes;
        entries_.erase(it);
        break;
    }
    entries_.prepend({entry.path, data.size()});
    bytes_ += data.size();
    trim();
}

} // namespace mb2::desktop
