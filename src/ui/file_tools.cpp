#include "file_tools.hpp"
#include "native_file_copy.hpp"
#include "file_revision.hpp"
#include "mega/download_transport.hpp"
#include "download_name.hpp"
#include "persistence/transfer_store.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <algorithm>
#include <limits>
#include <cstring>
#include <optional>

namespace mb2::desktop {
namespace {
constexpr int maxParts = 10000;
using Status = persistence::FileStatus;
struct Input {
    QFileInfo file;
    qint64 size;
    QDateTime modified;
    QString canonical;
    QDateTime created;
    std::string version;

    std::filesystem::path path() const { return std::filesystem::path(file.absoluteFilePath().toStdU16String()); }
    bool removeIfUnchanged() const { return detail::removeVersion(path(), version); }

    explicit Input(const QFileInfo& info, bool track)
        : file(info), size(info.size()), modified(info.lastModified()),
          canonical(track ? info.canonicalFilePath() : QString{}), created(track ? info.birthTime() : QDateTime{}),
          version(track ? detail::fileVersion(path()) : std::string{}) {}

    bool unchanged() const {
        const QFileInfo current(file.absoluteFilePath());
        return !canonical.isEmpty() && current.isFile() && !current.isSymLink() && !current.isJunction() &&
            current.size() == size && current.lastModified() == modified && current.birthTime() == created &&
            current.canonicalFilePath() == canonical && !version.empty() && detail::fileVersion(path()) == version;
    }
};
struct Part {
    QString name;
    int index, count;
};
std::optional<Part> parsePart(const QString& fileName) {
    static const QRegularExpression pattern(QStringLiteral(R"(^(.+)\.part([1-9][0-9]{0,4})-([1-9][0-9]{0,4})\z)"));
    const auto match = pattern.match(fileName);
    if (!match.hasMatch()) return {};
    Part part{match.captured(1), match.captured(2).toInt(), match.captured(3).toInt()};
    QSet<QString> unused;
    if (part.index > part.count || part.count > maxParts ||
        safeName(part.name.toStdString(), unused) != part.name) return {};
    return part;
}

QString fingerprint(const Input& input, bool legacy = false) {
    auto metadata = input.canonical.toUtf8() + '\0' + QByteArray::number(input.size) + '/' +
        QByteArray::number(input.modified.toMSecsSinceEpoch()) + '/' + QByteArray::number(input.created.toMSecsSinceEpoch());
    if (!legacy) {
        metadata.append('\0');
        metadata.append(QByteArray::fromStdString(input.version));
    }
    return QString::fromLatin1(QCryptographicHash::hash(metadata, QCryptographicHash::Sha256).toHex());
}

struct Output {
    QString name;
    qint64 length;
};
bool collides(const QString& path) {
    const QFileInfo f(path);
    return f.exists() || f.isSymLink();
}

// Before removing any parts, read the staged file
// back against every part, including sets without a SHA-1 sidecar.
template<class Report>
Status verifyMerge(const QString& path, const QList<Input>& inputs, qint64 total, QByteArray& buffer,
                   const std::atomic_bool& stop, Report report) {
    QFile result(path);
    if (!result.open(QIODevice::ReadOnly) || result.size() != total) return Status::invalid;
    QByteArray other(buffer.size(), Qt::Uninitialized);
    qint64 done = 0;
    int previous = 49;
    for (const auto& input : inputs) {
        if (stop.load()) return Status::stopped;
        QFile file(input.file.absoluteFilePath());
        if (!input.unchanged() || !file.open(QIODevice::ReadOnly)) return Status::invalid;
        auto left = input.size;
        while (left) {
            if (stop.load()) return Status::stopped;
            const auto n = std::min<qint64>(left, buffer.size());
            if (file.read(buffer.data(), n) != n || result.read(other.data(), n) != n) return Status::invalid;
            if (std::memcmp(buffer.constData(), other.constData(), static_cast<std::size_t>(n)) != 0)
                return Status::invalid;
            done += n;
            left -= n;
            const int percent = 49 + static_cast<int>(50.0 * static_cast<double>(done) / static_cast<double>(total));
            if (percent != previous) report(previous = percent);
        }
    }
    return result.atEnd() && result.error() == QFile::NoError ? Status::success : Status::invalid;
}

Status cleanMerge(const Input& published, const QList<Input>& inputs, const std::optional<Input>& digest,
                  const QString& checksum, const QByteArray& expected, qint64 total, const std::atomic_bool& stop,
                  bool removeDigest, const std::atomic_bool* keep) {
    if (published.size != total || !published.unchanged() || !detail::syncParent(published.path()))
        return Status::cleanupIncomplete;
    const auto sameDigest = [&] {
        if (!digest) return !collides(checksum);
        QFile file(digest->file.absoluteFilePath());
        return digest->unchanged() && file.open(QIODevice::ReadOnly) && file.size() <= 128 &&
            file.read(129).trimmed().toLower() == expected && file.error() == QFile::NoError;
    };
    // Preflight the complete set. Never glob, remove late arrivals, or
    // delete the checksum when the full set could not be retired.
    for (const auto& input : inputs)
        if (stop.load() || !input.unchanged()) return Status::cleanupIncomplete;
    if (!sameDigest()) return Status::mismatch;
    bool removed = false;
    for (const auto& input : inputs) {
        if (stop.load() || !published.unchanged() || !input.unchanged()) return Status::cleanupIncomplete;
        if (keep && keep->load()) return removed ? Status::cleanupIncomplete : Status::success;
        if (digest ? !digest->unchanged() : collides(checksum))
            return removed ? Status::cleanupIncomplete : Status::mismatch;
        if (!input.removeIfUnchanged()) return Status::cleanupIncomplete;
        removed = true;
    }
    if (removeDigest && digest && (stop.load() || !published.unchanged() || !sameDigest() ||
                   !digest->removeIfUnchanged())) return Status::cleanupIncomplete;
    return Status::success;
}

// The checksum is an optional companion. A missing file never gates the job.
// Validate a sidecar delivered during the copy before publishing the result.
bool readChecksum(const QString& path, std::optional<Input>& sidecar, QByteArray& expected) {
    if (!collides(path)) return true;
    QFile file(path);
    sidecar.emplace(QFileInfo(file), true);
    if (!sidecar->unchanged() || sidecar->size > 128 || !file.open(QIODevice::ReadOnly)) return false;
    expected = file.read(129).trimmed().toLower();
    return file.error() == QFile::NoError && expected.size() == 40 && sidecar->unchanged();
}

template<class Report, class BeforeVerification, class BeforeRemoval>
Status process(const QList<QUrl>& sources, const QUrl& destination, int sizeMiB,
               bool merge, bool removeParts, bool createChecksum, const QStringList& receipts,
               const std::atomic_bool& keepAutomatic, const std::atomic_bool& stop,
               Report report, BeforeVerification beforeVerification, BeforeRemoval beforeRemoval) {
    const bool automatic = !receipts.isEmpty();
    const bool cleanup = merge && removeParts;
    const bool generate = !merge && createChecksum;
    qint64 partCount = 0;
    if (sources.isEmpty() || !destination.isLocalFile() || (merge && sources.size() != 1) ||
        (!merge && (sizeMiB < 1 || sizeMiB > 1048576))) return Status::invalid;
    const QDir folder(destination.toLocalFile());
    if (!folder.isAbsolute() || !folder.exists()) return Status::invalid;
    const qint64 partSize = qint64{sizeMiB} * 1024 * 1024;
    QList<Input> inputs;
    QList<Output> outputs;
    QSet<QString> names;
    qint64 total = 0;
    QByteArray expected;
    std::optional<Input> sidecar;
    QString checksum;
    bool mismatch = false, legacyReceipt = false;
    const auto addInput = [&](const QFileInfo& f) {
        if (f.isSymLink() || !f.isFile() || !f.isReadable() || f.size() < 0 ||
            f.size() > std::numeric_limits<qint64>::max() - total) return false;
        inputs.emplaceBack(f, cleanup || automatic);
        total += f.size();
        return true;
    };
    const auto addOutput = [&](const QString& name, qint64 length) {
        const auto key = name.toCaseFolded();
        if (names.contains(key) || collides(folder.filePath(name))) return false;
        names.insert(key);
        outputs.append({name, length});
        return true;
    };
    for (const auto& source : sources) {
        if (stop.load()) return Status::stopped;
        if (!source.isLocalFile()) return Status::invalid;
        const QFileInfo file(source.toLocalFile());
        if (!file.isAbsolute()) return Status::invalid;
        if (merge) {
            const auto partInfo = parsePart(file.fileName());
            if (!partInfo) return Status::missing;
            const auto count = partInfo->count;
            const auto name = partInfo->name;
            if (automatic && receipts.size() != count) return Status::missing;
            const auto prefix = file.dir().filePath(name);
            for (int i = 1; i <= count; ++i) {
                if (stop.load()) return Status::stopped;
                const auto part = prefix + QStringLiteral(".part%1-%2").arg(i).arg(count);
                if (!addInput(QFileInfo(part))) return Status::missing;
                if (automatic) {
                    const auto& input = inputs.back();
                    if (!input.unchanged()) return Status::missing;
                    if (fingerprint(input) != receipts[i - 1]) {
                        // Older receipts only bound the path, size and timestamps.
                        // Allow assembly, never unattended removal of that set.
                        if (fingerprint(input, true) != receipts[i - 1]) return Status::missing;
                        legacyReceipt = true;
                    }
                }
                if (count > 1 && (!inputs.back().size || inputs.back().size > inputs.front().size ||
                    (i < count && inputs.back().size != inputs.front().size))) return Status::missing;
            }
            if (!addOutput(name, total)) return Status::exists;
            checksum = prefix + QStringLiteral(".sha1");
            mismatch = !readChecksum(checksum, sidecar, expected);
        } else {
            if (!addInput(file)) return Status::invalid;
            qint64 left = inputs.back().size;
            const auto count = left == 0 ? 1 : (left - 1) / partSize + 1;
            if (count > maxParts - partCount) return Status::invalid;
            partCount += count;
            for (int i = 1; i <= count; ++i) {
                if (stop.load()) return Status::stopped;
                const auto length = std::min(partSize, left);
                const auto suffix = QStringLiteral(".part%1-%2").arg(i).arg(count);
                if (!addOutput(file.fileName() + suffix, length)) return Status::exists;
                left -= length;
            }
            if (generate && !addOutput(file.fileName() + QStringLiteral(".sha1"), 40)) return Status::exists;
        }
    }
    // Stage on the destination volume. Never replace a destination file.
    QTemporaryDir stage(folder.filePath(QStringLiteral(".mb2-parts-XXXXXX")));
    if (!stage.isValid()) return Status::invalid;
    QCryptographicHash hash(QCryptographicHash::Sha1);
    QByteArray buffer(2 * 1024 * 1024, Qt::Uninitialized);
    qsizetype next = 0;
    qint64 remaining = 0;
    QFile output;
    qint64 done = 0;
    int lastPercent = 0;
    for (const auto& input : inputs) {
        QFile file(input.file.absoluteFilePath());
        if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) ||
            file.size() != input.size) return Status::invalid;
        detail::FileReader reader(file);
        if (generate) hash.reset();
        auto left = input.size;
        do {
            if (stop.load()) return Status::stopped;
            if (!output.isOpen()) {
                if (next >= outputs.size()) return Status::invalid;
                remaining = outputs[next].length;
                output.setFileName(stage.filePath(QString::number(next++)));
                if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered)) return Status::invalid;
            }
            if (left > 0 && remaining > 0) {
                const auto size = outputs[next - 1].length;
                const auto src = input.size - left;
                const auto dst = size - remaining;
                auto n = !generate && expected.isEmpty() ? reader.tryClone(output, src, dst, std::min(left, remaining), size) : 0;
                if (!n) {
                    n = std::min({left, remaining, qint64{buffer.size()}});
                    if (!reader.copy(output, src, dst, buffer.data(), n)) return Status::invalid;
                    if (generate || !expected.isEmpty()) hash.addData(QByteArrayView{buffer.constData(), n});
                }
                left -= n;
                remaining -= n;
                done += n;
                const auto percent = static_cast<int>((cleanup ? 49.0 : 99.0) * static_cast<double>(done) / static_cast<double>(total));
                if (percent != lastPercent) report(lastPercent = percent);
            }
            if (!remaining) {
                if (!detail::FileReader::flush(output, cleanup)) return Status::invalid;
                output.close();
                if (output.error() != QFileDevice::NoError) return Status::invalid;
            }
        } while (left);
        if (generate) {
            if (stop.load()) return Status::stopped;
            if (remaining || next >= outputs.size()) return Status::invalid;
            QFile digest(stage.filePath(QString::number(next++)));
            const auto hex = hash.result().toHex();
            if (!digest.open(QIODevice::WriteOnly | QIODevice::NewOnly) || digest.write(hex) != hex.size() ||
                !digest.flush()) return Status::invalid;
            digest.close();
            if (digest.error() != QFileDevice::NoError) return Status::invalid;
        }
        const QFileInfo after(file);
        if (after.size() != input.size || after.lastModified() != input.modified) return Status::invalid;
    }
    if (next != outputs.size() || remaining || done != total) return Status::invalid;
    if (!expected.isEmpty() && hash.result().toHex() != expected) mismatch = true;
    beforeVerification();
    if (cleanup) {
        const auto verified = verifyMerge(stage.filePath(QStringLiteral("0")), inputs, total, buffer, stop, report);
        if (verified != Status::success) return verified;
    }
    if (stop.load()) return Status::stopped;
    if (automatic) {
        for (const auto& input : inputs) if (!input.unchanged()) return Status::missing;
    }
    // A companion arriving after the streaming copy requires one extra
    // sequential read. Files without a companion skip hashing entirely.
    const auto verifyArrival = [&](const QString& path) {
        if (sidecar || !collides(checksum)) return Status::success;
        if (!readChecksum(checksum, sidecar, expected) || !sidecar) return Status::mismatch;
        QFile joined(path);
        if (!joined.open(QIODevice::ReadOnly) || joined.size() != total) return Status::invalid;
        hash.reset();
        for (auto left = total; left > 0;) {
            if (stop.load()) return Status::stopped;
            const auto n = std::min<qint64>(left, buffer.size());
            if (joined.read(buffer.data(), n) != n) return Status::invalid;
            hash.addData(QByteArrayView{buffer.constData(), n});
            left -= n;
        }
        return hash.result().toHex() == expected && sidecar->unchanged() ? Status::success : Status::mismatch;
    };
    if (merge && !mismatch) {
        const auto verified = verifyArrival(stage.filePath(QStringLiteral("0")));
        if (verified == Status::mismatch) mismatch = true;
        else if (verified != Status::success) return verified;
    }
    if (sidecar && !sidecar->unchanged()) mismatch = true;
    if (stop.load()) return Status::stopped;
    for (qsizetype i = 0; i < outputs.size(); ++i) {
        const auto path = folder.filePath(outputs[i].name);
        if (collides(path)) return Status::exists;
        const std::filesystem::path staged(stage.filePath(QString::number(i)).toStdU16String());
        if (const auto error = mega_service::detail::publishWithoutReplacement(
                staged, std::filesystem::path(path.toStdU16String())))
            return error == std::errc::file_exists ? Status::exists : Status::invalid;
    }
    // A checksum is advisory. Publish the complete joined bytes, but bypass
    // every removal on a bad, unreadable, or replaced checksum.
    if (mismatch) return Status::mismatch;
    if (cleanup) {
        const auto path = folder.filePath(outputs.front().name);
        const Input published(QFileInfo(path), true);
        beforeRemoval();
        // A newly arrived companion can validate the result but must not be
        // removed. Automatic merges always keep the companion.
        const bool removeDigest = !automatic && sidecar.has_value();
        const auto verified = verifyArrival(path);
        if (verified == Status::mismatch) return verified;
        if (verified != Status::success) return Status::cleanupIncomplete;
        if (automatic && keepAutomatic.load()) return Status::success;
        if (legacyReceipt) return Status::cleanupIncomplete;
        return cleanMerge(published, inputs, sidecar, checksum, expected, total, stop, removeDigest,
                          automatic ? &keepAutomatic : nullptr);
    }
    return Status::success;
}
} // namespace

DownloadedParts collectPart(persistence::TransferStore& store, const persistence::HistoryEntry& entry) {
    if (!entry.visibleTarget || entry.direction != persistence::Direction::download ||
        entry.outcome != persistence::Outcome::completed) return {};
    const auto path = QString::fromStdU16String(entry.visibleTarget->destination.u16string());
    const QFileInfo file(path);
    const auto part = parsePart(file.fileName());
    if (!part || !file.isAbsolute() || file.size() != entry.bytes) return {};
    const Input input(file, true);
    if (!input.unchanged()) return {};
    const auto prefix = file.canonicalPath() + "/" + part->name;
    const auto group = QCryptographicHash::hash(prefix.toUtf8() + '\0' + QByteArray::number(part->count),
                                                QCryptographicHash::Sha256).toHex();
    const auto stamps = store.registerPart(entry.transferId, group.toStdString(), part->index, part->count,
                                           fingerprint(input).toStdString());
    if (stamps.empty()) return {};
    DownloadedParts set{path, {}};
    for (const auto& stamp : stamps) set.receipts.append(QString::fromStdString(stamp));
    return set;
}

#ifdef MB2_DESKTOP_TEST
std::pair<qint64, qint64> FileTools::takeCopyTotals() {
    return {detail::FileReader::nativeBytes.exchange(0), detail::FileReader::clonedBytes.exchange(0)};
}
#endif

FileTools::~FileTools() {
    cancel();
    pool_.waitForDone();
}

QUrl FileTools::parentFolder(const QUrl& file) const {
    return QUrl::fromLocalFile(QFileInfo(file.toLocalFile()).absolutePath());
}

bool FileTools::accepts(const QList<QUrl>& files, bool merge) const {
    if (busy_ || files.isEmpty() || files.size() > maxParts || (merge && files.size() != 1)) return false;
    return std::ranges::all_of(files, [](const QUrl& url) { return url.isLocalFile(); });
}

QString FileTools::displayPath(const QUrl& location) const {
    return QDir::toNativeSeparators(location.toLocalFile());
}

void FileTools::reset() {
    if (busy_) return;
    message_.clear();
    checksumFailed_ = false;
    automaticFile_.clear();
    progress_ = 0;
    emit changed();
}

void FileTools::start(const QList<QUrl>& sources, const QUrl& folder, int sizeMiB, bool merge, bool removeParts, bool createChecksum) {
    if (busy_) return;
    automaticFile_.clear();
    run(sources, folder, sizeMiB, merge, removeParts, {}, createChecksum);
}

void FileTools::queueMerge(const QString& path, const QStringList& receipts, bool cleanup) {
    const auto parsed = parsePart(QFileInfo(path).fileName());
    if (!parsed || parsed->count != receipts.size()) return;
    waiting_.enqueue({path, receipts, cleanup});
    nextMerge();
}

void FileTools::keepAutomaticParts() {
    keepAutomatic_.store(true);
    for (auto& pending : waiting_) pending.cleanup = false;
}

void FileTools::stopAutomatic() {
    waiting_.clear();
    if (busy_ && !automaticFile_.isEmpty()) cancel();
}

void FileTools::nextMerge() {
    if (busy_ || waiting_.isEmpty()) return;
    auto task = waiting_.dequeue();
    const auto source = QUrl::fromLocalFile(task.path);
    automaticFile_ = parsePart(QFileInfo(task.path).fileName())->name;
    run({source}, parentFolder(source), 0, true, task.cleanup, std::move(task.receipts));
}

QString FileTools::describe(persistence::FileStatus status)
{
    switch (status) {
    case Status::success: return tr("Files are ready.");
    case Status::cleanupIncomplete: return tr("File merged. Some source files could not be deleted.");
    case Status::stopped: return tr("File operation cancelled.");
    case Status::invalid: return tr("Check the files, available space and destination.");
    case Status::missing: return tr("Missing or invalid parts.");
    case Status::mismatch: return tr("SHA-1 verification failed. The merged file, the parts and the .sha1 file have been kept.");
    case Status::exists: return tr("A destination file already exists.");
    }
    return {};
}

static std::vector<persistence::HistoryEntry> fileResults(const QList<QUrl>& sources,
        const QUrl& folder, int sizeMiB, bool merge, bool automatic, Status status)
{
    using namespace persistence;
    const auto time = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto outcome = status == Status::success ? Outcome::completed :
                         status == Status::stopped ? Outcome::cancelled : Outcome::failed;
    const auto target = folder.toLocalFile();
    std::vector<HistoryEntry> results;
    results.reserve(sources.size());
    for (const auto& source : sources) {
        const auto info = QFileInfo(source.toLocalFile());
        const auto part = merge ? parsePart(info.fileName()) : std::nullopt;
        const auto name = part ? part->name : info.fileName();
        if (name.isEmpty()) continue;
        HistoryEntry entry{QUuid::createUuid().toRfc4122().toHex().toStdString(), time,
            Direction::download, outcome, 0, name.toStdString()};
        entry.fileAction = automatic ? FileAction::automaticMerge : merge ? FileAction::merge : FileAction::split;
        entry.fileStatus = status;
        const bool produced = status == Status::success || status == Status::cleanupIncomplete || status == Status::mismatch;
        if (produced && QDir::isAbsolutePath(target)) {
            const auto joined = QDir(target).filePath(name);
            entry.bytes = std::max<qint64>(0, merge ? QFileInfo(joined).size() : info.size());
            const qint64 chunk = qint64{std::max(sizeMiB, 1)} * 1048576;
            const auto count = entry.bytes ? 1 + (entry.bytes - 1) / chunk : 1;
            const auto path = merge ? joined : joined + QStringLiteral(".part1-%1").arg(count);
            entry.visibleTarget = DownloadTarget{std::filesystem::path{path.toStdU16String()}.lexically_normal(),
                                                DownloadRoute::standard, false};
        }
        results.push_back(std::move(entry));
    }
    return results;
}

void FileTools::run(const QList<QUrl>& sources, const QUrl& folder, int sizeMiB, bool merge,
                    bool removeParts, QStringList receipts, bool createChecksum) {
    keepAutomatic_.store(false);
    cancelled_.store(false);
    busy_ = true;
    message_.clear();
    checksumFailed_ = false;
    progress_ = 0;
    emit changed();
    pool_.start([this, sources, folder, sizeMiB, merge, removeParts, createChecksum, receipts = std::move(receipts)] {
        Status status = Status::invalid;
        try {
            status = process(sources, folder, sizeMiB, merge, removeParts, createChecksum, receipts, keepAutomatic_, cancelled_, [this](int value) {
                QMetaObject::invokeMethod(this, [this, value] {
                    progress_ = value;
                    emit changed();
                }, Qt::QueuedConnection);
            }, [this] {
#ifdef MB2_DESKTOP_TEST
                if (beforeVerification) beforeVerification();
#endif
            }, [this] {
#ifdef MB2_DESKTOP_TEST
                if (beforeRemoval) beforeRemoval();
#endif
            });
        } catch (const std::exception&) {}
        auto results = fileResults(sources, folder, sizeMiB, merge, !receipts.isEmpty(), status);
        QMetaObject::invokeMethod(this, [this, status, results = std::move(results)]() mutable {
            busy_ = false;
            checksumFailed_ = status == Status::mismatch;
            message_ = describe(status);
            if (status == Status::success || status == Status::cleanupIncomplete || checksumFailed_) progress_ = 100;
            if (checksumFailed_ && !results.empty()) emit checksumMismatch(QString::fromStdString(results.front().fileName));
            if (!results.empty()) emit resultsReady(std::move(results));
            if (!automaticFile_.isEmpty() && status != Status::success) emit automaticFailed();
            if (!waiting_.isEmpty()) nextMerge();
            else emit changed();
        }, Qt::QueuedConnection);
    });
}
} // namespace mb2::desktop
