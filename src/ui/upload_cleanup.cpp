#include "upload_cleanup.hpp"
#include "file_revision.hpp"
#include "mega/download_transport.hpp"
#include "native_file_copy.hpp"
#include <QCryptographicHash>
#include <QTemporaryDir>
#include <QSaveFile>
#include <QDataStream>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QLockFile>
#include <QThread>
#include <QThreadPool>
#include <QFileInfo>
#include <QDir>
#include <cstring>
#include <map>
#include <algorithm>

namespace mb2::desktop::cleanup {
namespace {
namespace fs = std::filesystem;
using namespace mega_service;

struct CreatedGroup {
    fs::path source;
    std::function<void()> clearCheckpoint;
    std::string original;
    std::vector<std::pair<fs::path, std::string>> pieces;
};

void rollback(const std::vector<CreatedGroup>& groups) noexcept {
    for (const auto& group : groups) {
        try {
            if (group.clearCheckpoint) group.clearCheckpoint();
            // If the original is gone or changed the parts might be the only copy.
            if (detail::fileVersion(group.source) != group.original) continue;
            for (const auto& [path, id] : group.pieces) (void)detail::removeVersion(path, id);
        } catch (...) { /* On uncertainty keep the files. */ }
    }
}

template<class Parts>
QString checkpointHash(const QString& name, const std::string& original, const Parts& parts)
{
    QCryptographicHash key(QCryptographicHash::Sha256);
    key.addData(name.toUtf8());
    key.addData(QByteArray::fromStdString(original));
    for (const auto* item : parts)
        key.addData(QByteArray::number(item->part.index) + ':' + QByteArray::number(qint64(item->part.offset))
                    + ':' + QByteArray::number(qint64(item->part.bytes)) + ':' + QByteArray::number(item->part.count) + ';');
    return QString::fromLatin1(key.result().toHex());
}

bool splitFile(const fs::path& path, std::vector<UploadItem*>& parts, bool removeOriginal,
               bool removeUploaded, core::StopToken stop, CreatedGroup& created, const Progress& progress, const Keep& keep,
               UploadItem* base, const Ready& ready, const std::set<size_t>& delivered, bool verifyParts) {
    auto& first = *parts.front();
    const auto original = detail::fileVersion(path);
    if (original.empty() || !uploadSelectionUnchanged(first, stop)) return false;
    const auto name = QString::fromStdU16String(path.u16string());
    // A checkpoint is local to this exact file revision and part geometry.
    // Never trust a temporary path supplied by another directory or profile.
    const auto hash = checkpointHash(name, original, parts);
    const auto parent = QFileInfo(name).dir();
    QLockFile lock(parent.filePath(".mb2-split-" + hash + ".lock"));
    lock.setStaleLockTime(0);
    if (!lock.tryLock()) return false;
    const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (profile.isEmpty()) return false;
    const auto checkpoint = QDir(profile).filePath("split-" + hash + ".resume");
    QVariantMap saved;
    if (QFileInfo::exists(checkpoint)) {
        QFile state(checkpoint);
        if (!state.open(QIODevice::ReadOnly) || state.size() > 32 * 1024 * 1024) return false;
        QDataStream in(&state);
        in.setVersion(QDataStream::Qt_6_0);
        in >> saved;
        if (in.status() != QDataStream::Ok || saved.isEmpty() || !in.atEnd()) return false;
    }
    auto leaf = saved.value("directory").toString();
    if (leaf.isEmpty()) {
        QTemporaryDir temp(parent.filePath(".mb2-split-XXXXXX"));
        if (!temp.isValid()) return false;
        leaf = QFileInfo(temp.path()).fileName();
        temp.setAutoRemove(false);
    }
    if (!leaf.startsWith(".mb2-split-") || leaf.size() != 17 ||
        !std::ranges::all_of(leaf.last(6), [](QChar c) { return c.isLetterOrNumber(); })) return false;
    const QDir stage(parent.filePath(leaf));
    std::string identity;
    if (detail::directoryVersion(fs::path(stage.path().toStdU16String()), identity).empty() ||
        (!saved.isEmpty() && saved.value("identity").toByteArray() != QByteArray::fromStdString(identity))) return false;
    saved.insert("directory", leaf);
    saved.insert("identity", QByteArray::fromStdString(identity));
    bool completed = false;
    const bool preserve = !saved.value("files").toMap().isEmpty();
    auto files = saved.value("files").toMap();
    const auto persist = [&] {
        saved.insert("files", files);
        QSaveFile state(checkpoint);
        if (QDir().mkpath(profile) && state.open(QIODevice::WriteOnly)) {
            QDataStream out(&state);
            out.setVersion(QDataStream::Qt_6_0);
            out << saved;
            return out.status() == QDataStream::Ok && state.commit();
        }
        return false;
    };
    const auto finish = qScopeGuard([&] {
        if (completed) return; // PendingParts owns the checkpoint until the queue commits.
        if ((stop.stop_requested() ? keep && keep->load() : preserve) && !files.empty()) {
            if (persist()) return;
            qWarning("Could not save split checkpoint. Local pieces retained.");
            return;
        }
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            if (QString::number(it.key().toInt()) != it.key()) continue;
            const auto temp = fs::path(stage.filePath(it.key()).toStdU16String());
            (void)detail::removeVersion(temp, it.value().toMap().value("version").toByteArray().toStdString());
        }
        if (QFileInfo::exists(checkpoint)) QFile::remove(checkpoint);
        parent.rmdir(leaf);
    });
    QFile source(name);
    if (!source.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) return false;
    detail::FileReader reader(source);
    QByteArray data(2 * 1024 * 1024, Qt::Uninitialized);
    QByteArray compare((removeOriginal || preserve) ? data.size() : 0, Qt::Uninitialized);
    created.source = path;
    created.original = original;
    created.pieces.reserve(parts.size());
    qint64 cursor = 0;
    decltype(created.pieces) verified;
    std::set<size_t> recovered;
    bool completeSet = true;
    const auto publish = [&](UploadItem* item) {
        const auto slot = size_t(item - base);
        const auto part = item->part;
        const auto dest = name + QString::fromStdString(part.suffix());
        const auto piece = fs::path(dest.toStdU16String());
        const auto staged = fs::path(stage.filePath(QString::number(part.index)).toStdU16String());
        const auto number = QString::number(part.index);
        auto entry = files.value(number).toMap();
        if (!recovered.contains(slot)) {
            const auto expected = entry.value("version").toByteArray();
            if (expected.isEmpty() || detail::fileVersion(staged) != expected.toStdString()) return false;
            QFile candidate(stage.filePath(number));
            if (!candidate.open(QIODevice::ReadOnly)) return false;
            const auto identityBeforeMove = detail::fileIdentity(candidate, detail::IdentityUse::rename);
            candidate.close();
            if (identityBeforeMove.empty()) return false;
            // A crash between rename and journal commit must never turn our
            // own piece into a name collision, or authorize an unrelated file.
            entry.insert("publishingId", QByteArray::fromStdString(identityBeforeMove));
            files.insert(number, entry);
            if (!persist() || mega_service::detail::publishWithoutReplacement(staged, piece)) return false;
            if (removeOriginal) {
                QFile published(dest);
                if (!published.open(QIODevice::ReadOnly) || detail::fileIdentity(published, detail::IdentityUse::rename) != identityBeforeMove) return false;
            }
        }
        const auto id = detail::fileVersion(piece);
        if (recovered.contains(slot) && id != entry.value("publishedVersion").toByteArray().toStdString()) return false;
        if (id.empty() || fs::file_size(piece) != static_cast<std::uintmax_t>(part.bytes)) return false;
        created.pieces.emplace_back(piece, id);
        item->source = piece;
        item->part = {part.bytes, 0, part.bytes, 1, 1, fs::last_write_time(piece)};
        if (removeUploaded) item->removeVersion = id;
        if (removeOriginal) verified.emplace_back(piece, id);
        // Keep the last piece for the final capacity check and source retirement.
        if (ready && item != parts.back()) {
            if (!detail::syncParent(path)) return false;
            ready(slot, *item);
            created.pieces.pop_back();
        }
        return true;
    };
    for (auto* item : parts) {
        const auto part = item->part;
        if (stop.stop_requested() || (removeOriginal &&
            (part.offset != cursor || part.count != static_cast<int>(parts.size())))) return false;
        const auto slot = size_t(item - base);
        if (delivered.contains(slot)) {
            cursor += part.bytes;
            completeSet = false;
            continue;
        }
        const auto dest = name + QString::fromStdString(part.suffix());
        if (QFileInfo(dest).isSymLink()) return false;
        if (QFileInfo::exists(dest)) {
            const auto number = QString::number(part.index);
            auto entry = files.value(number).toMap();
            // Older split checkpoints stored the creation time as well.
            const bool legacy = !entry.contains("publishingId");
            const auto expected = entry.value(legacy ? "publishing" : "publishingId").toByteArray();
            const auto use = legacy ? detail::IdentityUse::checkpoint : detail::IdentityUse::rename;
            const auto piece = fs::path(dest.toStdU16String());
            const auto version = detail::fileVersion(piece);
            QFile candidate(dest);
            if (expected.isEmpty() || version.empty() || QFileInfo::exists(stage.filePath(number)) ||
                !candidate.open(QIODevice::ReadOnly) || candidate.size() != part.bytes ||
                detail::fileIdentity(candidate, use) != expected.toStdString() || !source.seek(part.offset)) return false;
            compare.resize(data.size());
            for (qint64 pos = 0; pos < part.bytes;) {
                const auto n = std::min<qint64>(part.bytes - pos, data.size());
                if (stop.stop_requested() || source.read(data.data(), n) != n ||
                    candidate.read(compare.data(), n) != n || std::memcmp(data.data(), compare.data(), size_t(n))) return false;
                pos += n;
                if (progress) progress(*item, Phase::checking, double(pos) / part.bytes);
            }
            candidate.close();
            if (detail::fileVersion(piece) != version || detail::fileVersion(path) != original) return false;
            entry.insert("publishedVersion", QByteArray::fromStdString(version));
            files.insert(number, entry);
            recovered.insert(slot);
            cursor += part.bytes;
            if (ready && !publish(item)) return false;
            continue;
        }
        {
            const auto number = QString::number(part.index);
            QFile output(stage.filePath(number));
            const auto local = fs::path(output.fileName().toStdU16String());
            qint64 written = 0;
            if (files.contains(number)) {
                const auto entry = files.value(number).toMap();
                // An unclean exit leaves the active part without a final change stamp.
                // A preallocated length is only an upper bound, never proof of progress.
                const auto active = entry.value("active").toByteArray();
                written = active.isEmpty() ? entry.value("bytes").toLongLong() : QFileInfo(output).size();
                const auto version = detail::fileVersion(local);
                if (version.empty() || (active.isEmpty() && version != entry.value("version").toByteArray().toStdString()) ||
                    written < 0 || written > part.bytes || fs::hard_link_count(local) != 1 ||
                    !output.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered) ||
                    (!active.isEmpty() && detail::fileIdentity(output) != active.toStdString()) ||
                    output.size() < written || output.size() > part.bytes || !source.seek(part.offset)) return false;
                for (qint64 offset = 0; offset < written;) {
                    if (stop.stop_requested()) return false;
                    const auto n = std::min<qint64>(written - offset, data.size());
                    if (source.read(data.data(), n) != n || output.read(compare.data(), n) != n) return false;
                    if (std::memcmp(data.data(), compare.data(), size_t(n))) {
                        if (active.isEmpty()) return false;
                        written = offset;
                        if (!output.seek(offset)) return false;
                        break;
                    }
                    offset += n;
                    if (progress) progress(*item, Phase::checking, double(offset) / written);
                }
            } else if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered)) return false;
            const auto remember = qScopeGuard([&] {
                if (output.isOpen()) {
                    if (keep && keep->load()) (void)detail::FileReader::flush(output, true);
                    output.close();
                }
                files.insert(number, QVariantMap{{"bytes", written},
                    {"version", QByteArray::fromStdString(detail::fileVersion(local))}});
            });
            if (written < part.bytes) {
                const auto id = detail::fileIdentity(output);
                if (id.empty()) return false;
                files.insert(number, QVariantMap{{"active", QByteArray::fromStdString(id)}});
                if (!persist()) return false;
            }
            if (progress && written < part.bytes) progress(*item, Phase::cutting, double(written) / part.bytes);
            for (auto& pos = written; pos < part.bytes;) {
                if (stop.stop_requested()) return false;
                auto n = reader.tryClone(output, part.offset + pos, pos, part.bytes - pos, part.bytes);
                if (!n) {
                    n = std::min<qint64>(part.bytes - pos, data.size());
                    if (!reader.copy(output, part.offset + pos, pos, data.data(), n)) return false;
                }
                pos += n;
                if (progress) progress(*item, Phase::cutting, double(pos) / part.bytes);
            }
            if (!detail::FileReader::flush(output, true) || output.size() != part.bytes) return false;
            output.close();
            if (output.error() != QFileDevice::NoError) return false;
            cursor += part.bytes;
        }
        // Capture the closed file's version before reporting completion.
        if (progress) progress(*item, Phase::written, 1);
        // Recovered bytes above always require comparison. Only the extra
        // read after a successful write is optional.
        if (removeOriginal && verifyParts) {
            if (progress) progress(*item, Phase::checking, 0);
            QFile verify(stage.filePath(QString::number(part.index)));
            if (!verify.open(QIODevice::ReadOnly) || !source.seek(part.offset)) return false;
            for (qint64 pos = 0; pos < part.bytes;) {
                if (stop.stop_requested()) return false;
                const auto n = std::min<qint64>(part.bytes - pos, data.size());
                if (source.read(data.data(), n) != n || verify.read(compare.data(), n) != n ||
                    std::memcmp(data.constData(), compare.constData(), static_cast<std::size_t>(n))) return false;
                pos += n;
                if (progress) progress(*item, Phase::checking, double(pos) / part.bytes);
            }
        }
        if (removeOriginal && progress) progress(*item, Phase::ready, 1);
        if (stop.stop_requested() || detail::fileVersion(path) != original) return false;
        if (ready && !publish(item)) return false;
    }
    if ((removeOriginal && cursor != source.size()) || detail::fileVersion(path) != original) return false;
    if (!ready) {
        for (auto* item : parts) {
            if (delivered.contains(size_t(item - base))) continue;
            if (stop.stop_requested() || !publish(item)) return false;
        }
    }
    if (removeOriginal && completeSet) {
        if (!detail::syncParent(path)) return false;
        (ready ? *parts.back() : first).retireOriginal = [path, original, verified = std::move(verified)] {
            for (const auto& [piece, id] : verified) if (detail::fileVersion(piece) != id) return false;
            return detail::removeVersion(path, original);
        };
    }
    const auto statePath = fs::path(checkpoint.toStdU16String());
    created.clearCheckpoint = [statePath, version = detail::fileVersion(statePath), parent, leaf] {
        if (detail::removeVersion(statePath, version)) parent.rmdir(leaf);
    };
    completed = true;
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

void discardCheckpoint(const std::filesystem::path& source, const std::string& version,
                       const std::vector<const mega_service::UploadItem*>& parts)
{
    if (parts.empty() || version.empty()) return;
    const auto name = QString::fromStdU16String(source.u16string());
    const auto hash = checkpointHash(name, version, parts);
    const auto parent = QFileInfo(name).dir();
    QLockFile lock(parent.filePath(".mb2-split-" + hash + ".lock"));
    lock.setStaleLockTime(0);
    if (!lock.tryLock()) return;
    const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QFile file(QDir(profile).filePath("split-" + hash + ".resume"));
    if (profile.isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() > 32 * 1024 * 1024) return;
    QVariantMap saved;
    QDataStream in(&file);
    in.setVersion(QDataStream::Qt_6_0);
    in >> saved;
    if (in.status() != QDataStream::Ok || !in.atEnd()) return;
    file.close();
    const auto leaf = saved.value("directory").toString();
    if (!leaf.startsWith(".mb2-split-") || leaf.size() != 17 ||
        !std::ranges::all_of(leaf.last(6), [](QChar c) { return c.isLetterOrNumber(); })) return;
    const QDir stage(parent.filePath(leaf));
    const auto path = std::filesystem::path(stage.path().toStdU16String());
    std::string identity;
    if (!detail::directoryVersion(path, identity).empty() &&
        identity == saved.value("identity").toByteArray().toStdString()) {
        const auto files = saved.value("files").toMap();
        for (const auto* part : parts) {
            const auto num = QString::number(part->part.index);
            const auto entry = files.value(num).toMap();
            QFile piece(stage.filePath(num));
            const auto local = std::filesystem::path(piece.fileName().toStdU16String());
            auto stamp = entry.value("version").toByteArray().toStdString();
            if (stamp.empty()) {
                const auto active = entry.value("active").toByteArray();
                stamp = detail::fileVersion(local);
                if (active.isEmpty() || !piece.open(QIODevice::ReadOnly) ||
                    detail::fileIdentity(piece) != active.toStdString()) continue;
                piece.close();
            }
            (void)detail::removeVersion(local, stamp);
        }
        (void)detail::removeEmptyDirectory(path, identity);
    }
    file.remove();
}

void accept(const Pending& pending) {
    if (!pending) return;
    for (auto& group : pending->groups) {
        // Queue ownership is already durable. Cleanup failures must not roll
        // back files referenced by committed rows.
        group.pieces.clear();
        try { if (group.clearCheckpoint) group.clearCheckpoint(); }
        catch (...) { qWarning("Split checkpoint cleanup deferred"); }
    }
    pending->groups.clear();
}

Pending prepare(UploadPlan& plan, bool split, bool removeOriginal, bool removeUploaded, core::StopToken stop, const Progress& progress, const Keep& keep,
                const Ready& ready, const std::set<size_t>& delivered, bool verifyParts) {
    if ((!split && !removeOriginal && !removeUploaded) || plan.error != PlanError::none) return {};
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
    auto sent = delivered;
    Ready submit;
    if (ready) submit = [&](size_t index, const UploadItem& file) {
        sent.insert(index);
        ready(index, file);
    };
    for (auto& [path, parts] : groups) {
        if (!split || !splitFile(path, parts, removeOriginal, removeUploaded, stop, pending->groups.emplace_back(), progress, keep, plan.items.data(), submit, delivered, verifyParts)) {
            plan.error = stop.stop_requested() ? PlanError::cancelled : PlanError::unreadable;
            return {};
        }
    }
    if (!sent.empty()) {
        size_t index = 0;
        std::erase_if(plan.items, [&](const auto&) { return sent.contains(index++); });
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
