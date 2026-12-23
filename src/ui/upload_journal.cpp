#include "upload_journal.hpp"
#include "upload_cleanup.hpp"
#include "file_revision.hpp"
#include "upload_imports.hpp"
#include "video_metadata.hpp"
#include "persistence/sqlite_support.hpp"
#include "persistence/blob_usage.hpp"
#include "persistence/manifest_blocks.hpp"
#include <cstring>
#include "persistence/transfer_store.hpp"
#include "platform/credential_store.hpp"

#include <QDataStream>
#include <QtEndian>
#include <QIODevice>
#include <QUuid>
#include <sodium.h>
#include <algorithm>
#include <limits>
#include <mutex>
#include <set>
#include <utility>
#include <stdexcept>

namespace mb2::desktop {
namespace {
namespace db = persistence::sqlite;
namespace fs = std::filesystem;
using namespace mega_service;
constexpr int nonceBytes = crypto_secretbox_NONCEBYTES, tagBytes = crypto_secretbox_MACBYTES;
constexpr int checkpointLimit = 32 * 1024 * 1024;
using Blocks = db::ManifestBlocks;
using Store = Blocks::Store;
constexpr quint32 originalVersion = 0x4d425501, shareVersion = 0x4d425502;
constexpr quint32 directoryVersion = 0x4d425503, metadataVersion = 0x4d425504, importVersion = 0x4d425505;
constexpr quint32 receiptVersion = 0x4d425506, rootVersion = 0x4d425507, fileReceiptVersion = 0x4d425508;
constexpr quint32 receiptTag = 0x4d425201, fileReceiptTag = 0x4d425202;
constexpr quint64 invalidHandle = (quint64{1} << 48) - 1;
constexpr quint32 maxEntries = uploadEntryLimit;
void require(bool valid)
{
    if (!valid) throw std::runtime_error("Invalid or unavailable upload queue");
}
std::string_view view(const QByteArray& id)
{
    return {id.constData(), static_cast<std::size_t>(id.size())};
}
bool validId(const QByteArray& id)
{
    return id.size() == 32 && QByteArray::fromHex(id).toHex() == id;
}
void done(sqlite3_stmt* statement)
{
    const int result = sqlite3_step(statement);
    if (result != SQLITE_DONE) db::fail("Persist upload", result);
    db::check(sqlite3_reset(statement), "Reset upload statement");
}
void writePart(QDataStream& stream, const UploadPart& part)
{
    stream << qint64(part.sourceBytes) << qint64(part.offset) << qint64(part.bytes)
           << qint32(part.index) << qint32(part.count) << qint64(part.modified.time_since_epoch().count());
}
UploadPart readPart(QDataStream& stream)
{
    qint64 source = 0, offset = 0, bytes = 0, modified = 0;
    qint32 index = 0, count = 0;
    stream >> source >> offset >> bytes >> index >> count >> modified;
    require(stream.status() == QDataStream::Ok && source >= 0 && offset >= 0 && offset <= source &&
        bytes >= 0 && bytes <= source - offset && index >= 1 && count >= index && count <= int(maxEntries));
    return {source, offset, bytes, index, count, fs::file_time_type{fs::file_time_type::duration{modified}}};
}
struct Buffer {
    QByteArray data;
    ~Buffer() { if (!data.isEmpty()) sodium_memzero(data.data(), data.size()); }
    unsigned char* raw() { return reinterpret_cast<unsigned char*>(data.data()); }
};
QByteArray sealBuffer(Buffer& clear, const unsigned char* key)
{
    QByteArray blob(nonceBytes + tagBytes + clear.data.size(), Qt::Uninitialized);
    auto* out = reinterpret_cast<unsigned char*>(blob.data());
    randombytes_buf(out, nonceBytes);
    require(!crypto_secretbox_easy(out + nonceBytes, clear.raw(), clear.data.size(), out, key));
    return blob;
}
// Keep small and legacy envelopes intact. Larger records stream into
// ordered SQLite rows. The authenticated envelope carries the exact length
// and libsodium stream header. Never publish a partial stream to callers.
class ManifestDevice final : public QIODevice {
    static constexpr int blockBytes = 1024 * 1024;
    static constexpr quint32 signature = 0x4d424c01;
    static constexpr int overhead = crypto_secretstream_xchacha20poly1305_ABYTES;
    static constexpr int headerBytes = crypto_secretstream_xchacha20poly1305_HEADERBYTES;
    static_assert(crypto_secretstream_xchacha20poly1305_KEYBYTES == crypto_secretbox_KEYBYTES);
    struct State {
        crypto_secretstream_xchacha20poly1305_state stream{};
        ~State() { sodium_memzero(&stream, sizeof(stream)); }
    } state_;
    Blocks& blocks_;
    const unsigned char* key_;
    Buffer buffer_;
    QByteArray header_;
    qint64 remaining_ = 0;
    qsizetype offset_ = 0;

    void push(bool final)
    {
        if (header_.isEmpty()) {
            header_.resize(headerBytes);
            require(!crypto_secretstream_xchacha20poly1305_init_push(&state_.stream,
                reinterpret_cast<unsigned char*>(header_.data()), key_));
        }
        const auto size = buffer_.data.size();
        QByteArray encrypted(size + overhead, Qt::Uninitialized);
        auto* output = reinterpret_cast<unsigned char*>(encrypted.data());
        require(!crypto_secretstream_xchacha20poly1305_push(&state_.stream, output, nullptr,
            buffer_.raw(), size, nullptr, 0, final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL :
                                                     crypto_secretstream_xchacha20poly1305_TAG_MESSAGE));
        blocks_.append({output, static_cast<std::size_t>(encrypted.size())});
        sodium_memzero(buffer_.raw(), size);
        buffer_.data.resize(0);
    }

    void pull()
    {
        require(!header_.isEmpty());
        const auto size = std::min<qint64>(remaining_, blockBytes);
        const auto encrypted = blocks_.read(static_cast<std::size_t>(size) + overhead);
        if (!buffer_.data.isEmpty()) sodium_memzero(buffer_.raw(), buffer_.data.size());
        buffer_.data.resize(size);
        unsigned char tag = 0;
        require(!crypto_secretstream_xchacha20poly1305_pull(&state_.stream, buffer_.raw(), nullptr,
            &tag, encrypted.data(), encrypted.size(), nullptr, 0));
        const bool final = remaining_ == size;
        require(tag == (final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL :
                                crypto_secretstream_xchacha20poly1305_TAG_MESSAGE));
        if (final) blocks_.finish();
        offset_ = 0;
    }

    qint64 writeData(const char* data, qint64 length) override
    {
        require(length >= 0 && length <= std::numeric_limits<qint64>::max() - remaining_);
        for (qint64 pos = 0; pos < length;) {
            if (buffer_.data.size() == blockBytes) push(false);
            const auto part = std::min<qint64>(length - pos, blockBytes - buffer_.data.size());
            buffer_.data.append(data + pos, part);
            pos += part;
        }
        remaining_ += length;
        return length;
    }

    qint64 readData(char* data, qint64 length) override
    {
        const auto size = std::min(length, remaining_);
        for (qint64 pos = 0; pos < size;) {
            if (offset_ == buffer_.data.size()) pull();
            const auto part = std::min<qint64>(size - pos, buffer_.data.size() - offset_);
            std::memcpy(data + pos, buffer_.data.constData() + offset_, static_cast<std::size_t>(part));
            pos += part;
            offset_ += part;
            remaining_ -= part;
        }
        return size;
    }

public:
    ManifestDevice(Blocks& blocks, const unsigned char* key) : blocks_(blocks), key_(key)
    {
        require(open(WriteOnly | Unbuffered));
    }

    QByteArray seal()
    {
        require(isWritable() && remaining_ > 0);
        close();
        if (header_.isEmpty()) return sealBuffer(buffer_, key_);
        push(true);
        Buffer descriptor;
        QDataStream out(&descriptor.data, WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << signature << remaining_ << header_;
        require(out.status() == QDataStream::Ok);
        return sealBuffer(descriptor, key_);
    }

    ManifestDevice(Blocks& blocks, const unsigned char* key, const unsigned char* blob, int length)
        : blocks_(blocks), key_(key)
    {
        require(blob && length > nonceBytes + tagBytes);
        buffer_.data.resize(length - nonceBytes - tagBytes);
        require(!crypto_secretbox_open_easy(buffer_.raw(), blob + nonceBytes, length - nonceBytes, blob, key_));
        remaining_ = buffer_.data.size();
        if (remaining_ >= 4 && qFromBigEndian<quint32>(buffer_.data.constData()) == signature) {
            QDataStream in(buffer_.data);
            in.setVersion(QDataStream::Qt_6_0);
            quint32 magic = 0;
            in >> magic >> remaining_ >> header_;
            require(in.status() == QDataStream::Ok && in.atEnd() && magic == signature &&
                    remaining_ > blockBytes && header_.size() == headerBytes);
            require(!crypto_secretstream_xchacha20poly1305_init_pull(&state_.stream,
                reinterpret_cast<const unsigned char*>(header_.constData()), key_));
            offset_ = buffer_.data.size();
        }
        require(open(ReadOnly | Unbuffered));
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return remaining_; }
    bool atEnd() const override { return !remaining_; }
};

void validateReceipts(const SavedUpload& record)
{
    require(record.receipts.size() <= record.receiptLimit());
    if (record.receipts.empty()) return;
    std::set<std::uint64_t> seen{record.destination};
    require(record.receipts.back() != mega_service::pendingMember);
    for (std::size_t i = 0; i < record.receipts.size(); ++i) {
        const auto handle = record.receipts[i];
        if (handle == mega_service::pendingMember) {
            require(i && !record.file.tree.empty() && !record.file.tree[i].directory);
        } else require(handle < invalidHandle && seen.insert(handle).second);
    }
}
constexpr quint32 cleanupTag = 0x4d424301;
constexpr quint32 videoTag = 0x4d425601;

// These optional fields follow the original authenticated record. A queued
// part may outlive its unsplit source. Do not probe a part as a complete film.
void writeVideo(QDataStream& out, const UploadVideoInfo& info)
{
    if (!info) return;
    out << videoTag << QByteArray::fromStdString(info->labels)
        << QByteArray::fromStdString(info->compressedReport);
}

UploadVideoInfo readVideo(QDataStream& in)
{
    QByteArray labels, report;
    in >> labels >> report;
    require(in.status() == QDataStream::Ok && labels.size() <= video::maxResponse &&
            !labels.contains('\0') && !labels.contains('\n') && !labels.contains('\r') &&
            report.size() > 4 && report.size() <= video::maxResponse + 4096);
    // Inspect the qCompress size prefix once, decompress only on explicit copy.
    const auto size = qFromBigEndian<quint32>(report.constData());
    require(size && size <= video::maxResponse);
    return std::make_shared<const UploadVideo>(labels.toStdString(), report.toStdString());
}

QByteArray pack(const SavedUpload& record, const QByteArray& id, const unsigned char* key, Blocks& blocks)
{
    require(validUploadRoot(record.file.remoteRoot) && (record.file.remoteRoot.empty() || !record.file.tree.empty()));
    require(validId(id) && record.identity && imports::valid(record.file) &&
        (!record.file.remote || !record.shareAfterUpload) &&
        video::validReport(record.file) && std::in_range<quint32>(record.file.tree.size()) && validUploadDirectory(record.file.remoteDirectory));
    ManifestDevice output(blocks, key);
    QDataStream stream(&output);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << (record.publishedFile() ? fileReceiptVersion : rootVersion) << id << record.identity << record.destination << record.importId << record.folder
           << QString::fromStdU16String(record.file.source.u16string());
    writePart(stream, record.file.part);
    stream << record.shareAfterUpload << QByteArray::fromStdString(record.file.remoteDirectory)
           << QByteArray::fromStdString(record.file.generatedText) << bool(record.file.remote);
    if (record.file.remote) {
        const auto& info = record.file.remote->info;
        const auto link = record.file.remote->url();
        stream << QString::fromStdString(info.name) << quint64(info.handle) << info.folder
               << quint32(info.files) << quint32(info.folders)
               << QByteArray::fromRawData(link.data(), static_cast<qsizetype>(link.size()));
        stream.writeRawData(reinterpret_cast<const char*>(info.digest.data()), int(info.digest.size()));
    }
    stream << quint32(record.file.tree.size());
    for (const auto& entry : record.file.tree) {
        stream << QString::fromStdU16String(entry.relative.u16string()) << entry.directory;
        writePart(stream, entry.part);
        require(stream.status() == QDataStream::Ok);
    }
    // A retry gets a new job ID. Seal the verified prefix into its new
    // manifest along with the exact source, account and destination.
    validateReceipts(record);
    stream << quint32(record.receipts.size());
    for (const auto handle : record.receipts) stream << quint64(handle);
    stream << QByteArray::fromStdString(record.file.remoteRoot);
    if (!record.file.removeVersion.empty() || record.file.detachedReport) {
        require(record.file.detachedReport
            ? !record.file.remote && record.file.tree.empty() && !record.file.generatedText.empty() && record.file.removeVersion.empty()
            : cleanup::eligible(record.file) && record.file.removeVersion.size() == 32);
        stream << cleanupTag << QByteArray::fromStdString(record.file.removeVersion);
    }
    if (record.file.video) {
        require(!record.file.remote && record.file.tree.empty() && record.file.generatedText.empty());
        writeVideo(stream, record.file.video);
    }
    require(stream.status() == QDataStream::Ok);
    return output.seal();
}
std::shared_ptr<SavedUpload> unpack(const QByteArray& id, const unsigned char* blob, int length, bool started,
                                    const unsigned char* key, Blocks& blocks)
{
    require(validId(id));
    ManifestDevice input(blocks, key, blob, length);
    QDataStream stream(&input);
    stream.setVersion(QDataStream::Qt_6_0);
    auto record = std::make_shared<SavedUpload>();
    auto& file = record->file;
    quint32 format = 0, count = 0;
    QString source;
    stream >> format >> record->id >> record->identity >> record->destination >> record->importId >> record->folder >> source;
    require((format == fileReceiptVersion || format == rootVersion || format == receiptVersion || format == importVersion || format == metadataVersion || format == directoryVersion ||
             format == shareVersion || format == originalVersion) && record->id == id && record->identity && !source.contains(QChar::Null));
    file.source = fs::path{source.toStdU16String()};
    require(file.source == file.source.lexically_normal());
    file.part = readPart(stream);
    file.target = 0;
    // Older encrypted jobs must remain private.
    if (format != originalVersion) {
        quint8 share = 0;
        stream >> share;
        require(share <= 1);
        record->shareAfterUpload = share == 1;
    }
    // Versions 1 and 2 targeted the saved handle itself, including split files.
    if (format >= directoryVersion) {
        QByteArray directory;
        stream >> directory;
        file.remoteDirectory = directory.toStdString();
        require(validUploadDirectory(file.remoteDirectory));
    }
    if (format >= metadataVersion) {
        QByteArray text;
        stream >> text;
        file.generatedText = text.toStdString();
        if (!text.isEmpty()) sodium_memzero(text.data(), text.size());
    }
    if (format >= importVersion) {
        quint8 remote = 0;
        stream >> remote;
        require(remote <= 1);
        if (remote) {
            require(!record->shareAfterUpload);
            auto sourceInfo = std::make_shared<ImportSource>();
            auto& info = sourceInfo->info;
            QString name;
            quint64 handle = 0;
            quint8 folder = 0;
            Buffer link;
            stream >> name >> handle >> folder >> info.files >> info.folders >> link.data;
            require(folder <= 1 && link.data.size() <= 128 && !link.data.isEmpty() &&
                    stream.readRawData(reinterpret_cast<char*>(info.digest.data()), int(info.digest.size())) == int(info.digest.size()));
            info.name = name.toStdString();
            info.handle = handle;
            info.folder = folder != 0;
            info.bytes = file.part.bytes;
            sourceInfo->link = platform::Secret(std::as_bytes(std::span(link.data.constData(), link.data.size())));
            file.remote = std::move(sourceInfo);
        }
    }
    stream >> count;
    require(imports::valid(file) && (!count || !file.remote) && (!count || file.generatedText.empty()) && video::validReport(file));
    // A name length, directory flag and fixed-width UploadPart occupy at
    // least 45 bytes. Reject impossible counts before allocating memory.
    require(stream.status() == QDataStream::Ok && count <= stream.device()->bytesAvailable() / 45);
    file.tree.reserve(count);
    qint64 total = 0;
    for (quint32 i = 0; i < count; ++i) {
        QString name;
        bool directory = false;
        stream >> name >> directory;
        fs::path relative{name.toStdU16String()};
        require(!name.contains(QChar::Null) && !relative.has_root_path() &&
                relative == relative.lexically_normal() && std::ranges::find(relative, "..") == relative.end() &&
                (i == 0 ? relative.empty() && directory : !relative.empty()));
        const auto part = readPart(stream);
        if (!directory) {
            require(part.bytes <= file.part.bytes - total && part.bytes == part.sourceBytes);
            total += part.bytes;
        }
        file.tree.push_back({std::move(relative), directory, part});
    }
    if (format >= receiptVersion) {
        quint32 confirmed = 0;
        stream >> confirmed;
        if (format == fileReceiptVersion) require(!count && confirmed == 1 && record->receiptLimit() == 1);
        else require(confirmed <= count);
        require(stream.status() == QDataStream::Ok && confirmed <= stream.device()->bytesAvailable() / 8);
        record->receipts.reserve(confirmed);
        for (quint32 i = 0; i < confirmed; ++i) {
            quint64 handle = 0;
            stream >> handle;
            record->receipts.push_back(handle);
        }
        validateReceipts(*record);
    }
    if (format >= rootVersion) {
        QByteArray root;
        stream >> root;
        file.remoteRoot = root.toStdString();
        require(validUploadRoot(file.remoteRoot) && (file.remoteRoot.empty() || count));
    }
    if (format >= rootVersion && !stream.atEnd()) {
        quint32 tag = 0;
        stream >> tag;
        require(!file.remote);
        const bool cleanup = tag == cleanupTag;
        if (cleanup) {
            QByteArray versionKey;
            stream >> versionKey;
            require(versionKey.isEmpty() ? !count && !file.generatedText.empty() :
                    versionKey.size() == 32 && cleanup::eligible(file));
            file.detachedReport = versionKey.isEmpty();
            file.removeVersion = versionKey.toStdString();
        }
        if (!cleanup || !stream.atEnd()) {
            if (cleanup) stream >> tag;
            require(tag == videoTag && !count && file.generatedText.empty());
            file.video = readVideo(stream);
        }
    }
    require(stream.status() == QDataStream::Ok && stream.atEnd() && (!count || total == file.part.bytes));
    record->started = started;
    record->restored = true;
    return record;
}
platform::Secret uploadKey(platform::CredentialId id, bool empty)
{
    using platform::CredentialStatus;
    auto current = platform::readCredential(id);
    if (current.status == CredentialStatus::notFound && empty) {
        unsigned char random[crypto_secretbox_KEYBYTES];
        crypto_secretbox_keygen(random);
        platform::Secret candidate(std::as_bytes(std::span(random)));
        sodium_memzero(random, sizeof(random));
        require(platform::writeCredential(id, candidate.bytes()) == CredentialStatus::success);
        return candidate;
    }
    require(current.status == CredentialStatus::success && current.secret.bytes().size() == crypto_secretbox_KEYBYTES);
    return std::move(current.secret);
}
platform::Secret archiveKey(persistence::TransferStore& store)
{
    require(sodium_init() >= 0);
    auto vault = store.uploadVault();
    if (vault.keyId.empty()) {
        vault.keyId = QUuid::createUuid().toRfc4122().toHex().toStdString();
        store.createUploadVault(vault.keyId);
    }
    return uploadKey({platform::CredentialKind::uploadRetry, vault.keyId}, vault.empty);
}

bool purgeArchive(persistence::TransferStore& store)
{
    try {
        const auto vault = store.uploadVault();
        if (!vault.empty || vault.keyId.empty()) return true;
        const platform::CredentialId id{platform::CredentialKind::uploadRetry, vault.keyId};
        const auto status = platform::eraseCredential(id);
        if (status != platform::CredentialStatus::success && status != platform::CredentialStatus::notFound) return false;
        if (platform::readCredential(id).status != platform::CredentialStatus::notFound) return false;
        store.removeEmptyUploadVault(vault.keyId);
        return true;
    } catch (const std::exception&) { return false; }
}

} // namespace

persistence::RecordedHistory UploadRetries::save(persistence::TransferStore& store,
    const persistence::HistoryEntry& entry, const SavedUpload& record)
{
    const auto key = archiveKey(store);
    return store.recordUploadRetry(entry, [&](Blocks& blocks) {
        return pack(record, QByteArray::fromStdString(entry.transferId),
                    reinterpret_cast<const unsigned char*>(key.bytes().data()), blocks).toStdString();
    });
}

bool UploadRetries::purgeEmpty(persistence::TransferStore& store)
{
    return purgeArchive(store);
}

UploadRetries UploadRetries::load(persistence::TransferStore& store)
{
    UploadRetries retries;
    try {
        const auto vault = store.uploadVault();
        if (vault.empty) {
            // No records need decrypting. An offline keyring can delay cleanup
            // of the marker without preventing restoration of the transfer list.
            if (!vault.keyId.empty()) (void)purgeEmpty(store);
            return retries;
        }
        require(sodium_init() >= 0);
        const auto key = uploadKey({platform::CredentialKind::uploadRetry, vault.keyId}, false);
        store.visitUploadManifests([&](std::string_view id, std::span<const std::byte> data, Blocks& blocks) {
            try {
                auto record = unpack(QByteArray(id.data(), static_cast<qsizetype>(id.size())),
                    reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()), false,
                    reinterpret_cast<const unsigned char*>(key.bytes().data()), blocks);
                retries.records.emplace(id, std::move(record));
            } catch (const std::exception&) {
                // One damaged manifest must not hide another attempt or prevent downloads from loading.
                retries.complete = false;
            }
        });
    } catch (const std::exception&) { retries.complete = false; }
    return retries;
}

struct UploadJournal::State {
    // All operations on this connection, including independent SDK workers
    // appending receipts, must serialize with the queue's transactions.
    std::mutex mutex;
    db::Connection connection;
    QByteArray keyId;
    platform::Secret secret;
    sqlite3* handle() { return connection.get(); }
    platform::CredentialId credential() const { return {platform::CredentialKind::uploadQueue, view(keyId)}; }

    explicit State(const QString& path) : connection(db::open(fs::path{path.toStdU16String()}))
    {
        require(sodium_init() >= 0);
        db::execute(handle(), "PRAGMA synchronous=FULL; PRAGMA secure_delete=ON; PRAGMA foreign_keys=ON;"
            "CREATE TABLE IF NOT EXISTS vault(id INTEGER PRIMARY KEY CHECK(id=1),key_id TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS pending_cuts(id TEXT PRIMARY KEY,data BLOB NOT NULL);"
            "CREATE TABLE IF NOT EXISTS cut_jobs(batch TEXT REFERENCES pending_cuts(id) ON DELETE CASCADE,job TEXT,PRIMARY KEY(batch,job));"
            "CREATE TABLE IF NOT EXISTS jobs(id TEXT PRIMARY KEY, position INTEGER NOT NULL,"
            " started INTEGER NOT NULL DEFAULT 0 CHECK(started IN(0,1)), data BLOB NOT NULL);"
            "CREATE INDEX IF NOT EXISTS jobs_position ON jobs(position);"
            "CREATE TABLE IF NOT EXISTS frozen_uploads(job TEXT PRIMARY KEY REFERENCES jobs(id) ON DELETE CASCADE) WITHOUT ROWID;"
            "CREATE TABLE IF NOT EXISTS upload_progress(job TEXT PRIMARY KEY REFERENCES jobs(id) ON DELETE CASCADE,"
            " data BLOB NOT NULL) WITHOUT ROWID;"
            "CREATE TABLE IF NOT EXISTS upload_members(job TEXT NOT NULL REFERENCES jobs(id) ON DELETE CASCADE,"
            " ordinal INTEGER NOT NULL CHECK(ordinal>0),data BLOB NOT NULL,PRIMARY KEY(job,ordinal)) WITHOUT ROWID;"
            "CREATE TABLE IF NOT EXISTS receipts(job TEXT NOT NULL REFERENCES jobs(id) ON DELETE CASCADE,"
            " ordinal INTEGER NOT NULL CHECK(ordinal>=0),data BLOB NOT NULL,PRIMARY KEY(job,ordinal)) WITHOUT ROWID;");
        Blocks::ensure(handle(), Store::jobs);
        Blocks::ensure(handle(), Store::drafts);
        db::ensureBlobUsage(handle(), db::BlobTable::jobs);
        auto keyRow = db::prepare(handle(), "SELECT key_id FROM vault WHERE id=1");
        const int result = sqlite3_step(keyRow.get());
        if (result == SQLITE_ROW) keyId = QByteArray::fromStdString(db::readText(keyRow.get(), 0));
        else {
            require(result == SQLITE_DONE && empty());
            keyId = QUuid::createUuid().toRfc4122().toHex();
            auto write = db::prepare(handle(), "INSERT INTO vault VALUES(1,?)");
            db::bindText(write.get(), 1, view(keyId));
            done(write.get());
        }
        require(validId(keyId));
    }
    bool empty()
    {
        auto check = db::prepare(handle(), "SELECT EXISTS(SELECT 1 FROM jobs) OR EXISTS(SELECT 1 FROM pending_cuts)");
        require(sqlite3_step(check.get()) == SQLITE_ROW);
        return sqlite3_column_int(check.get(), 0) == 0;
    }
    const unsigned char* key()
    {
        if (secret.bytes().empty()) secret = uploadKey(credential(), empty());
        return reinterpret_cast<const unsigned char*>(secret.bytes().data());
    }
};

UploadJournal::UploadJournal(const QString& path) : state_(std::make_shared<State>(path)) {}
UploadJournal::~UploadJournal() = default;

std::vector<UploadRecord> UploadJournal::restore(QSet<QByteArray>* frozen)
{
    std::lock_guard lock(state_->mutex);
    if (frozen) frozen->clear();
    std::vector<UploadRecord> entries;
    if (state_->empty()) return entries;
    const auto* key = state_->key();
    auto query = db::prepare(state_->handle(), "SELECT id,data,started,"
        " EXISTS(SELECT 1 FROM frozen_uploads WHERE job=jobs.id) FROM jobs ORDER BY position,rowid");
    auto parts = db::prepare(state_->handle(), "SELECT ordinal,data FROM receipts WHERE job=? ORDER BY ordinal");
    int rc;
    while ((rc = sqlite3_step(query.get())) == SQLITE_ROW) {
        const auto size = sqlite3_column_bytes(query.get(), 1);
        require(entries.size() < maxEntries + 10);
        const auto id = db::readText(query.get(), 0);
        Blocks blocks(state_->handle(), Store::jobs, id);
        auto record = unpack(QByteArray::fromStdString(id),
            static_cast<const unsigned char*>(sqlite3_column_blob(query.get(), 1)), size,
            sqlite3_column_int(query.get(), 2) != 0, key, blocks);
        if (frozen && !record->started && sqlite3_column_int(query.get(), 3))
            frozen->insert(record->id);
        if (record->started && record->receiptLimit()) {
            db::bindText(parts.get(), 1, view(record->id));
            int step;
            while ((step = sqlite3_step(parts.get())) == SQLITE_ROW) {
                const auto ordinal = static_cast<std::size_t>(sqlite3_column_int64(parts.get(), 0));
                const auto length = sqlite3_column_bytes(parts.get(), 1);
                const auto* blob = static_cast<const unsigned char*>(sqlite3_column_blob(parts.get(), 1));
                require(ordinal < record->receiptLimit() &&
                        blob && length > nonceBytes + tagBytes && length <= 128);
                Buffer clear;
                clear.data.resize(length - nonceBytes - tagBytes);
                require(!crypto_secretbox_open_easy(clear.raw(), blob + nonceBytes, length - nonceBytes, blob, key));
                QDataStream stream(clear.data);
                stream.setVersion(QDataStream::Qt_6_0);
                quint32 tag = 0, index = 0;
                QByteArray job;
                quint64 handle = 0;
                stream >> tag >> job >> index >> handle;
                require(stream.status() == QDataStream::Ok && stream.atEnd() &&
                        tag == (record->file.tree.empty() ? fileReceiptTag : receiptTag) &&
                        job == record->id && index == ordinal && handle < invalidHandle);
                if (ordinal >= record->receipts.size())
                    record->receipts.resize(ordinal + 1, mega_service::pendingMember);
                require(record->receipts[ordinal] == mega_service::pendingMember);
                record->receipts[ordinal] = handle;
            }
            if (step != SQLITE_DONE) db::fail("Read upload progress", step);
            db::check(sqlite3_reset(parts.get()), "Reset upload progress");
            validateReceipts(*record);
        }
        entries.push_back(std::move(record));
    }
    if (rc != SQLITE_DONE) db::fail("Restore uploads", rc);
    return entries;
}

// Bind the entire plan, including deletion permissions, to a single authenticated
// envelope. Keep it separate from runnable jobs until every part is ready.
static QByteArray sourceStamp(const QUrl& url)
{
    const fs::path path(url.adjusted(QUrl::StripTrailingSlash).toLocalFile().toStdU16String());
    auto stamp = detail::fileVersion(path);
    if (stamp.empty()) {
        std::string identity;
        stamp = detail::directoryVersion(path, identity);
    }
    return QByteArray::fromStdString(stamp);
}

void UploadJournal::saveRequest(UploadRequest r)
{
    require(validId(r.id) && !r.files.empty());
    if (r.selection && !r.selection->sources.empty() && !r.selection->sources.front().remote) {
        r.files.clear();
        for (const auto& source : r.selection->sources)
            r.files.append(QUrl::fromLocalFile(QString::fromStdU16String(source.path.u16string())));
    }
    require(!r.files.empty() && size_t(r.files.size()) <= maxEntries);
    for (const auto& file : r.files) {
        if (!file.isLocalFile() && r.selection && r.selection->sources.front().remote) {
            r.versions.append(QByteArray{});
            continue;
        }
        require(file.isLocalFile());
        r.versions.append(sourceStamp(file));
        require(!r.versions.back().isEmpty());
    }
    std::lock_guard lock(state_->mutex);
    const auto* key = state_->key();
    db::Transaction tx(state_->handle());
    Blocks blocks(state_->handle(), Store::drafts, view(r.id));
    ManifestDevice output(blocks, key);
    QDataStream out(&output);
    out.setVersion(QDataStream::Qt_6_0);
    // Keep the original format unless this operation explicitly skips the reread.
    out << quint32(r.verifyParts ? 0x50524531 : 0x50524532) << r.id << r.account << r.identity << r.folder << r.destinationPath << r.files << r.candidates
        << r.versions << r.directory << r.part << r.only << r.automatic << r.distribute << r.together
        << r.share << r.metadata << r.checksum << r.removeOriginal << r.removeUploaded << r.createParts << r.simple;
    require(out.status() == QDataStream::Ok);
    out << bool(r.selection);
    if (r.selection) {
        // Preserve the filtered tree, including unchecked siblings and the
        // edited remote name. Never re-enumerate a reviewed directory.
        auto plan = prepareUploads(*r.selection, false, {}, {});
        require(plan.error == PlanError::none && plan.items.size() == size_t(r.files.size()));
        out << quint64(r.selection->files) << quint64(r.selection->folders) << qint64(r.selection->bytes);
        std::int64_t member = 0;
        for (auto& item : plan.items) {
            SavedUpload snapshot{r.id, 1, 1, {}, "/", std::move(item)};
            Blocks child(state_->handle(), Store::drafts, view(r.id), ++member);
            out << pack(snapshot, r.id, key, child);
            require(out.status() == QDataStream::Ok);
        }
    }
    // Legacy requests granted deletion only for sources actually cut.
    if (r.removeUnsplit) out << true;
    require(out.status() == QDataStream::Ok);
    const auto blob = output.seal();
    auto stmt = db::prepare(state_->handle(), "INSERT INTO pending_cuts(id,data) VALUES(?,?)");
    db::bindText(stmt.get(), 1, view(r.id));
    db::check(sqlite3_bind_blob(stmt.get(), 2, blob.constData(), int(blob.size()), SQLITE_TRANSIENT), "Save request");
    done(stmt.get());
    tx.commit();
}

static void deleteCut(sqlite3* handle, const QByteArray& id);

void UploadJournal::saveCut(const SplitDraft& draft, const QByteArray& replace)
{
    require(!draft.records.empty() && draft.records.size() <= maxEntries);
    std::lock_guard lock(state_->mutex);
    const auto* key = state_->key();
    db::Transaction tx(state_->handle());
    if (!replace.isEmpty()) deleteCut(state_->handle(), replace);
    const auto id = draft.records.front()->id;
    std::map<std::filesystem::path, std::string> versions;
    Blocks blocks(state_->handle(), Store::drafts, view(id));
    ManifestDevice output(blocks, key);
    std::int64_t member = 0;
    QDataStream out(&output);
    out.setVersion(QDataStream::Qt_6_0);
    out << quint32(draft.verifyParts ? 0x43555431 : 0x43555432) << id << draft.removeOriginal << draft.removeUploaded << quint32(draft.records.size());
    for (const auto& job : draft.records) {
        const auto& file = job->file;
        if (file.generatedText.empty()) {
            auto [it, inserted] = versions.try_emplace(file.source);
            if (inserted) it->second = detail::fileVersion(file.source);
            require(!it->second.empty());
            out << QByteArray::fromStdString(it->second);
        } else {
            out << QByteArray{};
        }
        Blocks child(state_->handle(), Store::drafts, view(id), ++member);
        out << job->id << draft.frozen.contains(job->id) << pack(*job, job->id, key, child);
        require(out.status() == QDataStream::Ok);
    }
    const auto blob = output.seal();
    auto stmt = db::prepare(state_->handle(), "INSERT INTO pending_cuts(id,data) VALUES(?,?)");
    db::bindText(stmt.get(), 1, view(id));
    db::check(sqlite3_bind_blob(stmt.get(), 2, blob.constData(), int(blob.size()), SQLITE_TRANSIENT), "Save cut");
    done(stmt.get());
    tx.commit();
}

std::vector<SplitDraft> UploadJournal::cuts()
{
    std::lock_guard lock(state_->mutex);
    auto query = db::prepare(state_->handle(), "SELECT id,data FROM pending_cuts ORDER BY rowid");
    std::vector<SplitDraft> drafts;
    int result;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) {
        const auto* key = state_->key();
        const auto size = sqlite3_column_bytes(query.get(), 1);
        const auto* blob = static_cast<const unsigned char*>(sqlite3_column_blob(query.get(), 1));
        const auto owner = db::readText(query.get(), 0);
        Blocks blocks(state_->handle(), Store::drafts, owner);
        ManifestDevice input(blocks, key, blob, size);
        QDataStream in(&input);
        in.setVersion(QDataStream::Qt_6_0);
        auto& draft = drafts.emplace_back();
        quint32 tag = 0, count = 0;
        QByteArray batch;
        in >> tag >> batch;
        if (tag == 0x50524531 || tag == 0x50524532) {
            auto& r = draft.request;
            r.verifyParts = tag == 0x50524531;
            r.id = batch;
            in >> r.account >> r.identity >> r.folder >> r.destinationPath >> r.files >> r.candidates >> r.versions >> r.directory
               >> r.part >> r.only >> r.automatic >> r.distribute >> r.together >> r.share >> r.metadata
               >> r.checksum >> r.removeOriginal >> r.removeUploaded >> r.createParts >> r.simple;
            bool snapshot = false;
            if (!in.atEnd()) in >> snapshot;
            if (snapshot) {
                auto selected = std::make_shared<UploadSelection>();
                quint64 files = 0, folders = 0;
                qint64 bytes = 0;
                in >> files >> folders >> bytes;
                selected->files = size_t(files);
                selected->folders = size_t(folders);
                selected->bytes = bytes;
                for (qsizetype i = 0; i < r.files.size(); ++i) {
                    QByteArray data;
                    in >> data;
                    Blocks child(state_->handle(), Store::drafts, owner, i + 1);
                    const auto saved = unpack(batch, reinterpret_cast<const unsigned char*>(data.constData()), int(data.size()), false, key, child);
                    auto& item = saved->file;
                    auto& source = selected->sources.emplace_back();
                    source.path = item.source;
                    source.part = item.part;
                    source.remote = item.remote;
                    selected->remoteRoot = item.remoteRoot;
                    if (item.tree.empty()) continue;
                    for (size_t j = 1; j < item.tree.size(); ++j) {
                        auto& entry = item.tree[j];
                        if (!entry.relative.has_parent_path()) source.branches.emplace_back();
                        require(!source.branches.empty());
                        auto& branch = source.branches.back();
                        if (!entry.directory) branch.bytes += entry.part.bytes;
                        branch.entries.push_back(std::move(entry));
                    }
                    if (source.branches.empty()) source.branches.emplace_back();
                }
                r.selection = selected;
            }
            if (!in.atEnd()) in >> r.removeUnsplit;
            require(in.status() == QDataStream::Ok && in.atEnd() && !r.files.empty() &&
                    r.files.size() == r.versions.size() && batch.toStdString() == db::readText(query.get(), 0));
            continue;
        }
        in >> draft.removeOriginal >> draft.removeUploaded >> count;
        draft.verifyParts = tag == 0x43555431;
        require((tag == 0x43555431 || tag == 0x43555432) && batch.toStdString() == db::readText(query.get(), 0) && count && count <= maxEntries);
        for (quint32 i = 0; i < count; ++i) {
            QByteArray id, data;
            bool frozen = false;
            QByteArray version;
            in >> version >> id >> frozen >> data;
            require(in.status() == QDataStream::Ok && (i || id == batch));
            Blocks child(state_->handle(), Store::drafts, owner, i + 1);
            draft.records.push_back(unpack(id, reinterpret_cast<const unsigned char*>(data.constData()), int(data.size()), false, key, child));
            const auto& file = draft.records.back()->file;
            if (file.generatedText.empty()) {
                require(!version.isEmpty());
                draft.versions.emplace(file.source, version.toStdString());
            }
            if (frozen) draft.frozen.insert(id);
        }
        require(in.atEnd());
        auto sent = db::prepare(state_->handle(), "SELECT job FROM cut_jobs WHERE batch=?");
        db::bindText(sent.get(), 1, view(batch));
        int status;
        while ((status = sqlite3_step(sent.get())) == SQLITE_ROW)
            draft.delivered.insert(QByteArray::fromStdString(db::readText(sent.get(), 0)));
        require(status == SQLITE_DONE && size_t(draft.delivered.size()) < draft.records.size());
    }
    require(result == SQLITE_DONE);
    return drafts;
}

static void deleteCut(sqlite3* handle, const QByteArray& id)
{
    auto stmt = db::prepare(handle, "DELETE FROM pending_cuts WHERE id=?");
    db::bindText(stmt.get(), 1, view(id));
    done(stmt.get());
}

void UploadJournal::forgetCut(const QByteArray& id)
{
    std::lock_guard lock(state_->mutex);
    deleteCut(state_->handle(), id);
    if (state_->empty()) {
        state_->secret = {};
        const auto status = platform::eraseCredential(state_->credential());
        require(status == platform::CredentialStatus::success || status == platform::CredentialStatus::notFound);
    }
}

void UploadJournal::append(const std::vector<UploadRecord>& entries, const QSet<QByteArray>& frozen,
                           const QByteArray& replaceStarted, const QByteArray& finishedCut, const QByteArray& partialCut)
{
    if (entries.empty()) return;
    std::lock_guard lock(state_->mutex);
    auto* handle = state_->handle();
    db::Transaction tx(handle);
    if (!partialCut.isEmpty()) {
        require(entries.size() == 1 && finishedCut.isEmpty());
        auto mark = db::prepare(handle, "INSERT INTO cut_jobs(batch,job) VALUES(?,?)");
        db::bindText(mark.get(), 1, view(partialCut));
        db::bindText(mark.get(), 2, view(entries.front()->id));
        done(mark.get());
    }
    if (!finishedCut.isEmpty()) deleteCut(handle, finishedCut);
    // Retrying before a restart can encounter the previous attempt if history
    // failed. Retire only that started job, atomically with its replacement.
    if (!replaceStarted.isEmpty()) {
        require(entries.size() == 1 && validId(replaceStarted) && entries.front()->id != replaceStarted);
        auto retire = db::prepare(handle, "DELETE FROM jobs WHERE id=? AND started=1");
        db::bindText(retire.get(), 1, view(replaceStarted));
        done(retire.get());
    }
    const auto* key = state_->key();
    auto size = db::prepare(handle, "SELECT items FROM blob_usage WHERE name='jobs'");
    require(sqlite3_step(size.get()) == SQLITE_ROW &&
            sqlite3_column_int64(size.get(), 0) + qint64(entries.size()) <= maxEntries + 10);
    size.reset();
    auto insert = db::prepare(handle, "INSERT INTO jobs(id,position,data) SELECT ?,coalesce(max(position),0)+1,? FROM jobs");
    for (const auto& record : entries) {
        Blocks blocks(handle, Store::jobs, view(record->id));
        const auto blob = pack(*record, record->id, key, blocks);
        db::bindText(insert.get(), 1, view(record->id));
        db::check(sqlite3_bind_blob(insert.get(), 2, blob.constData(), static_cast<int>(blob.size()), SQLITE_TRANSIENT), "Bind upload");
        done(insert.get());
    }
    if (!frozen.isEmpty()) {
        auto freeze = db::prepare(handle, "INSERT INTO frozen_uploads(job) VALUES(?)");
        for (const auto& id : frozen) {
            db::bindText(freeze.get(), 1, view(id));
            done(freeze.get());
        }
    }
    tx.commit();
}

void UploadJournal::setRemoval(const QByteArray& id, const std::string& version)
{
    // Do not remove and re-add a job. Receipts, resume offsets, holds and
    // ordering may already have changed independently of the manifest.
    std::lock_guard lock(state_->mutex);
    auto* handle = state_->handle();
    db::Transaction tx(handle);
    auto read = db::prepare(handle, "SELECT data,started FROM jobs WHERE id=?");
    db::bindText(read.get(), 1, view(id));
    require(sqlite3_step(read.get()) == SQLITE_ROW);
    const auto* key = state_->key();
    Blocks blocks(handle, Store::jobs, view(id));
    auto current = unpack(id, static_cast<const unsigned char*>(sqlite3_column_blob(read.get(), 0)),
                          sqlite3_column_bytes(read.get(), 0), sqlite3_column_int(read.get(), 1) != 0, key, blocks);
    read.reset();
    require(!current->publishedFile() && cleanup::eligible(current->file));
    current->file.removeVersion = version;
    blocks.erase();
    const auto blob = pack(*current, id, key, blocks);
    auto update = db::prepare(handle, "UPDATE jobs SET data=? WHERE id=?");
    db::check(sqlite3_bind_blob(update.get(), 1, blob.constData(), static_cast<int>(blob.size()), SQLITE_TRANSIENT), "Update upload");
    db::bindText(update.get(), 2, view(id));
    done(update.get());
    require(sqlite3_changes(handle) == 1);
    tx.commit();
}

void UploadJournal::unfreeze(const QSet<QByteArray>& ids)
{
    if (ids.empty()) return;
    std::lock_guard lock(state_->mutex);
    auto* handle = state_->handle();
    db::Transaction tx(handle);
    auto release = db::prepare(handle, "DELETE FROM frozen_uploads WHERE job=?");
    for (const auto& id : ids) {
        db::bindText(release.get(), 1, view(id));
        done(release.get());
    }
    tx.commit();
}

void UploadJournal::markStarted(const QByteArray& id, bool resetProgress)
{
    std::lock_guard lock(state_->mutex);
    db::Transaction tx(state_->handle());
    auto update = db::prepare(state_->handle(), "UPDATE jobs SET started=1 WHERE id=? "
        "AND NOT EXISTS(SELECT 1 FROM frozen_uploads WHERE job=jobs.id)");
    db::bindText(update.get(), 1, view(id));
    done(update.get());
    require(sqlite3_changes(state_->handle()) == 1);
    if (resetProgress) {
        // Explicit restart is different from resuming an interrupted job.
        auto members = db::prepare(state_->handle(), "DELETE FROM upload_members WHERE job=?");
        db::bindText(members.get(), 1, view(id));
        done(members.get());
        auto remove = db::prepare(state_->handle(), "DELETE FROM upload_progress WHERE job=?");
        db::bindText(remove.get(), 1, view(id));
        done(remove.get());
    }
    tx.commit();
}

mega_service::SaveUploadReceipt UploadJournal::receiptWriter(const SavedUpload& record, bool parallel)
{
    if (!record.receiptLimit()) return {};
    require(validId(record.id) && std::in_range<quint32>(record.file.tree.size()));
    validateReceipts(record);
    // Append one authenticated row per confirmed node, rather than rewriting
    // a large folder manifest after every small file.
    const auto tag = record.file.tree.empty() ? fileReceiptTag : receiptTag;
    return [state = state_, id = record.id, count = record.receiptLimit(), next = record.receipts.size(),
            destination = record.destination, tag, parallel]
            (std::size_t index, std::uint64_t handle) mutable {
        require((index == next || (parallel && next && index)) && index < count && handle < invalidHandle && handle != destination);
        Buffer clear;
        QDataStream stream(&clear.data, QIODevice::WriteOnly);
        stream.setVersion(QDataStream::Qt_6_0);
        stream << tag << id << quint32(index) << quint64(handle);
        require(stream.status() == QDataStream::Ok);
        std::lock_guard lock(state->mutex);
        db::Transaction tx(state->handle());
        auto insert = db::prepare(state->handle(), "INSERT INTO receipts(job,ordinal,data) "
            "SELECT id,?,? FROM jobs WHERE id=? AND started=1");
        // Never create a key for a late callback after its job was removed.
        require(!state->empty());
        const auto blob = sealBuffer(clear, state->key());
        db::bindInteger(insert.get(), 1, static_cast<qint64>(index));
        db::check(sqlite3_bind_blob(insert.get(), 2, blob.constData(), static_cast<int>(blob.size()), SQLITE_TRANSIENT),
                  "Bind upload progress");
        db::bindText(insert.get(), 3, view(id));
        done(insert.get());
        require(sqlite3_changes(state->handle()) == 1);
        auto remove = db::prepare(state->handle(), index ? "DELETE FROM upload_members WHERE job=? AND ordinal=?"
                                                       : "DELETE FROM upload_progress WHERE job=?");
        db::bindText(remove.get(), 1, view(id));
        if (index) db::bindInteger(remove.get(), 2, static_cast<qint64>(index));
        done(remove.get());
        tx.commit();
        ++next;
    };
}

mega_service::UploadCheckpoints UploadJournal::checkpoints(const SavedUpload& record)
{
    if (!record.receiptLimit()) return {};
    require(validId(record.id) && record.identity && std::in_range<quint32>(record.receiptLimit()));
    // The pinned SDK cache format is architecture-dependent. Bump this tag
    // when changing the SDK serialization or the digest scheme.
    const auto context = [id = record.id, account = record.identity, target = record.destination,
                          count = record.receiptLimit()](const UploadCheckpointKey& scope) {
        require(scope.ordinal < count && scope.size > 0 && scope.parent < invalidHandle);
        QByteArray prefix;
        QDataStream out(&prefix, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << quint32(scope.nativeVersion ? 0x4d425002 : 0x4d425001) << quint8(sizeof(void*)) << id << account << target
            << quint32(scope.ordinal) << quint64(scope.parent) << qint64(scope.size);
        require(out.status() == QDataStream::Ok);
        prefix.append(reinterpret_cast<const char*>(scope.digest.data()), scope.digest.size());
        return prefix;
    };
    // An older serial folder may still have one job-level checkpoint. Its
    // authenticated prefix includes the ordinal, parent and source digest.
    const auto read = [state = state_, id = record.id](Buffer& clear, std::size_t ordinal) {
        std::lock_guard lock(state->mutex);
        auto query = db::prepare(state->handle(), ordinal ?
            "SELECT data FROM upload_members WHERE job=?1 AND ordinal=?2 UNION ALL "
            "SELECT data FROM upload_progress WHERE job=?1 LIMIT 1" :
            "SELECT data FROM upload_progress WHERE job=?");
        db::bindText(query.get(), 1, view(id));
        if (ordinal) db::bindInteger(query.get(), 2, static_cast<qint64>(ordinal));
        const int result = sqlite3_step(query.get());
        if (result == SQLITE_DONE) return false;
        require(result == SQLITE_ROW);
        const int length = sqlite3_column_bytes(query.get(), 0);
        const auto* blob = static_cast<const unsigned char*>(sqlite3_column_blob(query.get(), 0));
        if (!blob || length <= nonceBytes + tagBytes + 4 || length > checkpointLimit) return false;
        clear.data.resize(length - nonceBytes - tagBytes);
        if (crypto_secretbox_open_easy(clear.raw(), blob + nonceBytes, length - nonceBytes,
                                       blob, state->key())) return false;
        return true;
    };
    return {
        [read, context](const UploadCheckpointKey& scope) -> std::string {
            Buffer clear;
            const auto prefix = context(scope);
            if (!read(clear, scope.ordinal) || clear.data.size() <= prefix.size() || !clear.data.startsWith(prefix)) return {};
            return {clear.data.constData() + prefix.size(),
                    static_cast<std::size_t>(clear.data.size() - prefix.size())};
        },
        [state = state_, id = record.id, context](const UploadCheckpointKey& scope, std::string_view data) {
            Buffer clear;
            clear.data = context(scope);
            require(!data.empty() && data.size() <= static_cast<std::size_t>(
                checkpointLimit - nonceBytes - tagBytes - clear.data.size()));
            clear.data.append(data.data(), static_cast<qsizetype>(data.size()));
            std::lock_guard lock(state->mutex);
            require(!state->empty());
            const auto blob = sealBuffer(clear, state->key());
            auto upsert = db::prepare(state->handle(), scope.ordinal ?
                "INSERT INTO upload_members(job,ordinal,data) SELECT id,?3,?1 FROM jobs WHERE id=?2 AND started=1 "
                "AND NOT EXISTS(SELECT 1 FROM receipts WHERE job=jobs.id AND ordinal=?3) "
                "ON CONFLICT(job,ordinal) DO UPDATE SET data=excluded.data" :
                "INSERT INTO upload_progress(job,data) SELECT id,?1 FROM jobs WHERE id=?2 AND started=1 "
                "AND NOT EXISTS(SELECT 1 FROM receipts WHERE job=jobs.id AND ordinal=?3) "
                "ON CONFLICT(job) DO UPDATE SET data=excluded.data");
            db::check(sqlite3_bind_blob(upsert.get(), 1, blob.constData(), static_cast<int>(blob.size()),
                                        SQLITE_TRANSIENT), "Bind SDK upload checkpoint");
            db::bindText(upsert.get(), 2, view(id));
            db::bindInteger(upsert.get(), 3, static_cast<qint64>(scope.ordinal));
            done(upsert.get());
            require(sqlite3_changes(state->handle()) == 1);
        },
        [read] {
            Buffer clear;
            return read(clear, 0) && clear.data.startsWith(QByteArray::fromHex("4d425001"));
        }
    };
}

void UploadJournal::erase(const QList<QByteArray>& ids)
{
    if (ids.empty()) return;
    std::lock_guard lock(state_->mutex);
    auto* handle = state_->handle();
    db::Transaction tx(handle);
    auto remove = db::prepare(handle, "DELETE FROM jobs WHERE id=?");
    for (const auto& id : ids) {
        db::bindText(remove.get(), 1, view(id));
        done(remove.get());
    }
    const bool clear = state_->empty();
    tx.commit();
    if (clear) {
        state_->secret = {};
        const auto status = platform::eraseCredential(state_->credential());
        require(status == platform::CredentialStatus::success || status == platform::CredentialStatus::notFound);
    }
}

void UploadJournal::reorder(const QList<QByteArray>& ids)
{
    std::lock_guard lock(state_->mutex);
    auto* handle = state_->handle();
    db::Transaction tx(handle);
    auto update = db::prepare(handle, "UPDATE jobs SET position=? WHERE id=?");
    qint64 rank = 0;
    for (const auto& id : ids) {
        db::bindInteger(update.get(), 1, ++rank);
        db::bindText(update.get(), 2, view(id));
        done(update.get());
    }
    tx.commit();
}
} // namespace mb2::desktop
