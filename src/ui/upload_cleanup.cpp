#include "upload_cleanup.hpp"
#include "file_revision.hpp"
#include "mega/download_transport.hpp"
#include "native_file_copy.hpp"
#include <QCryptographicHash>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QFileInfo>
#include <QDir>
#include <cstring>
#include <map>

namespace mb2::desktop::cleanup {
namespace {
namespace fs = std::filesystem;
using namespace mega_service;

struct CreatedGroup {
    fs::path source;
    std::string original;
    std::vector<std::pair<fs::path, std::string>> pieces;
};

void rollback(const std::vector<CreatedGroup>& groups) noexcept {
    for (const auto& group : groups) {
        try {
            // If the original is gone or changed the parts might be the only copy.
            if (detail::fileVersion(group.source) != group.original) continue;
            for (const auto& [path, id] : group.pieces) (void)detail::removeVersion(path, id);
        } catch (...) { /* On uncertainty keep the files. */ }
    }
}

bool splitFile(const fs::path& path, std::vector<UploadItem*>& parts, bool removeOriginal,
               bool removeUploaded, core::StopToken stop, CreatedGroup& created) {
    auto& first = *parts.front();
    const auto original = detail::fileVersion(path);
    if (original.empty() || !uploadSelectionUnchanged(first, stop)) return false;
    const auto name = QString::fromStdU16String(path.u16string());
    QTemporaryDir stage(QFileInfo(name).dir().filePath(QStringLiteral(".mb2-split-XXXXXX")));
    QFile source(name);
    if (!stage.isValid() || !source.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return false;
    detail::FileReader reader(source);
    QByteArray data(2 * 1024 * 1024, Qt::Uninitialized);
    QByteArray compare(removeOriginal ? data.size() : 0, Qt::Uninitialized);
    created.source = path;
    created.original = original;
    created.pieces.reserve(parts.size());
    qint64 cursor = 0;
    for (auto* item : parts) {
        const auto& part = item->part;
        if (stop.stop_requested() || (removeOriginal &&
            (part.offset != cursor || part.count != static_cast<int>(parts.size())))) return false;
        const auto dest = name + QString::fromStdString(part.suffix());
        if (QFileInfo::exists(dest) || QFileInfo(dest).isSymLink()) return false;
        QFile output(stage.filePath(QString::number(part.index)));
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered)) return false;
        for (qint64 pos = 0; pos < part.bytes;) {
            if (stop.stop_requested()) return false;
            auto n = reader.tryClone(output, part.offset + pos, pos, part.bytes - pos, part.bytes);
            if (!n) {
                n = std::min<qint64>(part.bytes - pos, data.size());
                if (!reader.copy(output, part.offset + pos, pos, data.data(), n)) return false;
            }
            pos += n;
        }
        if (!detail::FileReader::flush(output, true) || output.size() != part.bytes) return false;
        output.close();
        if (output.error() != QFileDevice::NoError) return false;
        cursor += part.bytes;
    }
    if ((removeOriginal && cursor != source.size()) || detail::fileVersion(path) != original) return false;
    for (auto* item : parts) {
        const auto part = item->part;
        const auto dest = name + QString::fromStdString(part.suffix());
        const auto piece = fs::path(dest.toStdU16String());
        if (stop.stop_requested() || mega_service::detail::publishWithoutReplacement(
                fs::path(stage.filePath(QString::number(part.index)).toStdU16String()), piece)) return false;
        const auto id = detail::fileVersion(piece);
        if (id.empty() || fs::file_size(piece) != static_cast<std::uintmax_t>(part.bytes)) return false;
        created.pieces.emplace_back(piece, id);
        if (removeOriginal) {
            QFile saved(dest);
            if (!saved.open(QIODevice::ReadOnly) || !source.seek(part.offset)) return false;
            for (qint64 pos = 0; pos < part.bytes;) {
                if (stop.stop_requested()) return false;
                const auto n = std::min<qint64>(part.bytes - pos, data.size());
                if (source.read(data.data(), n) != n || saved.read(compare.data(), n) != n ||
                    std::memcmp(data.constData(), compare.constData(), static_cast<std::size_t>(n))) return false;
                pos += n;
            }
        }
        item->source = piece;
        item->part = {part.bytes, 0, part.bytes, 1, 1, fs::last_write_time(piece)};
        if (removeUploaded) item->removeVersion = id;
    }
    if (removeOriginal) {
        if (!detail::syncParent(path)) return false;
        first.retireOriginal = [path, original, verified = created.pieces] {
            for (const auto& [piece, id] : verified) if (detail::fileVersion(piece) != id) return false;
            return detail::removeVersion(path, original);
        };
    }
    return true;
}
// This pass runs only for an explicitly opted-in local folder. Take an
// ordered digest over the immutable manifest, including empty directories.
// Count immediate children to refuse unchecked, hidden or newly added entries.
// Store only the digest in the encrypted queue, never a second tree.
std::string treeVersion(const UploadItem& item, core::StopToken stop,
                        std::vector<std::string>* versions = nullptr) {
    const auto& base = item.source;
    if (!base.is_absolute() || !base.has_filename() || base.lexically_normal() != base ||
        base == base.root_path() || item.tree.size() > uploadEntryLimit) return {};
    QCryptographicHash digest(QCryptographicHash::Sha256);
    std::size_t members = 1; // Root has no parent in this manifest.
    std::int64_t remaining = item.part.bytes;
    const auto inspect = [&](const UploadTreeEntry& entry, std::uint64_t) -> std::optional<std::uint64_t> {
        const auto path = entry.relative.empty() ? base : base / entry.relative;
        std::string directoryIdentity;
        const auto id = entry.directory ? detail::directoryVersion(path, directoryIdentity) : detail::fileVersion(path);
        if (id.empty()) return {};
        if (entry.directory) {
            for ([[maybe_unused]] const auto& child : fs::directory_iterator(path)) {
                if (stop.stop_requested() || ++members > item.tree.size()) return {};
            }
        } else {
            if (entry.part.bytes < 0 || entry.part.bytes > remaining) return {};
            remaining -= entry.part.bytes;
        }
        // Fixed-size type and identity, followed by a zero-terminated name.
        const auto relative = entry.relative.generic_u8string();
        digest.addData(entry.directory ? QByteArrayView("D") : QByteArrayView("F"));
        digest.addData(QByteArrayView(id.data(), qsizetype(id.size())));
        digest.addData(QByteArrayView(reinterpret_cast<const char*>(relative.c_str()), qsizetype(relative.size() + 1)));
        if (versions) versions->push_back(entry.directory ? directoryIdentity : id);
        return 1;
    };
    if (!walkUploadTree(base, item.tree, 1, stop, inspect) || members != item.tree.size() ||
        remaining || stop.stop_requested()) return {};
    return digest.result().toStdString();
}

bool removeTree(const UploadItem& item, core::StopToken stop) {
    std::vector<std::string> versions;
    versions.reserve(item.tree.size());
    if (treeVersion(item, stop, &versions) != item.removeVersion) return false;
    // The full preflight precedes the first deletion. Never discover new
    // deletion targets by walking the live folder. Children precede parents.
    for (std::size_t i = item.tree.size(); i-- > 0;) {
        if (stop.stop_requested()) return false;
        const auto& entry = item.tree[i];
        const auto path = entry.relative.empty() ? item.source : item.source / entry.relative;
        if (entry.directory ? !detail::removeEmptyDirectory(path, versions[i])
                            : !detail::removeVersion(path, versions[i])) return false;
    }
    return true;
}
} // namespace

bool eligible(const UploadItem& item) {
    return !item.remote && item.generatedText.empty() &&
           item.part.count == 1 && !item.part.offset && item.part.sourceBytes == item.part.bytes;
}

std::string sourceVersion(const UploadItem& item, core::StopToken stop) {
    if (!eligible(item) || stop.stop_requested()) return {};
    try {
        return item.tree.empty() ? detail::fileVersion(item.source) : treeVersion(item, stop);
    } catch (const std::exception&) { return {}; }
}

struct PendingParts {
    std::vector<CreatedGroup> groups;
    ~PendingParts() {
        // A rejected split can leave a final group with no published parts.
        // Reopening that source in a deferred rollback can block a legitimate
        // delete on Windows. Only clean up files we actually published.
        if (!groups.empty() && groups.back().pieces.empty()) groups.pop_back();
        if (groups.empty()) return;
        // A cancellation can discard the callback on the GUI thread. Do not
        // synchronously walk a slow volume from an event handler.
        if (QThread::isMainThread()) {
            QThreadPool::globalInstance()->start([files = std::move(groups)] { rollback(files); });
        } else rollback(groups);
    }
};

void accept(const Pending& pending) {
    if (pending) pending->groups.clear();
}

Pending prepare(UploadPlan& plan, bool split, bool removeOriginal, bool removeUploaded, core::StopToken stop) {
    if ((!removeOriginal && !removeUploaded) || plan.error != PlanError::none) return {};
    std::map<fs::path, std::vector<UploadItem*>> groups;
    for (auto& item : plan.items) {
        if (item.remote || (split && !item.tree.empty()) || stop.stop_requested()) {
            plan.error = PlanError::cancelled;
            return {};
        }
        if (!item.generatedText.empty()) {
            // The body is already in the encrypted manifest. A preceding
            // authorized deletion must not break the TXT or SHA-1 upload.
            item.detachedReport = true;
        } else if (item.part.count > 1) {
            groups[item.source].push_back(&item);
        } else if (!split && removeUploaded) {
            item.removeVersion = sourceVersion(item, stop);
            if (item.removeVersion.empty() || (item.tree.empty() && !uploadSelectionUnchanged(item, stop))) {
                plan.error = stop.stop_requested() ? PlanError::cancelled : PlanError::unreadable;
                return {};
            }
        }
    }
    if (groups.empty()) return {};
    auto pending = std::make_shared<PendingParts>();
    for (auto& [path, parts] : groups) {
        if (!split || !splitFile(path, parts, removeOriginal, removeUploaded, stop, pending->groups.emplace_back())) {
            plan.error = stop.stop_requested() ? PlanError::cancelled : PlanError::unreadable;
            return {};
        }
    }
    return pending;
}

bool removePublished(const UploadItem& item, bool confirmed, core::StopToken stop) {
    if (!confirmed || item.removeVersion.empty() || !eligible(item) || stop.stop_requested()) return false;
    try {
        if (!item.tree.empty()) return removeTree(item, stop);
        return uploadSelectionUnchanged(item, stop) && !stop.stop_requested() &&
               detail::removeVersion(item.source, item.removeVersion);
    } catch (...) { return false; }
}
} // namespace mb2::desktop::cleanup
