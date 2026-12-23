#pragma once
#include "mega/upload_plan.hpp"
#include "mega/upload_checkpoint_store.hpp"
#include "upload_link.hpp"
#include <QByteArray>
#include <QString>
#include <QList>
#include <QSet>
#include <QUrl>
#include <algorithm>
#include <map>
#include <memory>
#include <string>

namespace mb2::persistence { class TransferStore; struct HistoryEntry; struct RecordedHistory; }

namespace mb2::desktop {

inline QString uploadPath(const QString& folder, const QString& name)
{
    return folder.endsWith(u'/') ? folder + name : folder + u'/' + name;
}

// A link to an SDK session is never serialized. Handles remain exact 64-bit values.
struct SavedUpload {
    QByteArray id;
    quint64 identity = 0;
    quint64 destination = 0;
    QString importId; // Opaque local reference, never an address or password.
    QString folder;
    mega_service::UploadItem file;
    bool started = false;
    bool restored = false;
    bool shareAfterUpload = false;
    mega_service::UploadReceipts receipts{};

    [[nodiscard]] std::size_t receiptLimit() const {
        if (file.remote || !file.generatedText.empty()) return 0;
        return file.tree.empty() ? 1 : file.tree.size();
    }
    [[nodiscard]] bool publishedFile() const {
        return file.tree.empty() && receipts.size() == 1 && receiptLimit() == 1;
    }

    [[nodiscard]] std::size_t confirmedCount() const {
        return receipts.size() - std::count(receipts.begin(), receipts.end(), mega_service::pendingMember);
    }

    // Confirmed files already count against the account's free space. Folder
    // jobs can also contain empty folders and zero-byte files.
    [[nodiscard]] std::int64_t remainingBytes() const {
        if (publishedFile()) return 0;
        auto bytes = file.uploadBytes();
        for (std::size_t i = 0; i < receipts.size() && i < file.tree.size(); ++i)
            if (receipts[i] != mega_service::pendingMember && !file.tree[i].directory) bytes -= file.tree[i].part.bytes;
        return bytes;
    }
};
using UploadRecord = std::shared_ptr<const SavedUpload>;

// Terminal attempts are not runnable jobs. Keep their key separate from
// the active queue and bind the authenticated manifest to the result UUID.
struct UploadRetries {
    std::map<std::string, UploadRecord, std::less<>> records;
    bool complete = true;
    static UploadRetries load(persistence::TransferStore& store);
    static persistence::RecordedHistory save(persistence::TransferStore& store, const persistence::HistoryEntry& entry, const SavedUpload& record);
    static bool purgeEmpty(persistence::TransferStore& store);
};

struct UploadTarget {
    quint64 handle;
    QString path;
};

struct UploadRequest {
    QString destinationPath;
    std::shared_ptr<const mega_service::UploadSelection> selection;
    QByteArray id, account;
    quint64 identity = 0, folder = 0;
    QList<QUrl> files;
    QList<QByteArray> candidates, versions;
    QString directory;
    int part = 0, only = 0;
    bool automatic = false, distribute = false, together = false, share = false;
    bool metadata = false, checksum = false, removeOriginal = false, removeUploaded = false, createParts = false;
    bool simple = false;
    bool removeUnsplit = false;
    bool verifyParts = true;
};

struct SplitDraft {
    UploadRequest request;
    QSet<QByteArray> delivered;
    std::map<std::filesystem::path, std::string> versions;
    std::vector<UploadRecord> records;
    QSet<QByteArray> frozen;
    bool removeOriginal = false;
    bool verifyParts = true;
    bool removeUploaded = false;
};

class UploadJournal final {
public:
    explicit UploadJournal(const QString& path);
    ~UploadJournal();
    UploadJournal(const UploadJournal&) = delete;
    UploadJournal& operator=(const UploadJournal&) = delete;
    std::vector<UploadRecord> restore(QSet<QByteArray>* frozen = nullptr);
    void saveRequest(UploadRequest request);
    void saveCut(const SplitDraft& draft, const QByteArray& replace = {});
    std::vector<SplitDraft> cuts();
    void forgetCut(const QByteArray& id);
    void append(const std::vector<UploadRecord>& entries, const QSet<QByteArray>& frozen = {},
                const QByteArray& replaceStarted = {}, const QByteArray& finishedCut = {}, const QByteArray& partialCut = {});
    void setRemoval(const QByteArray& id, const std::string& version);
    void unfreeze(const QSet<QByteArray>& ids);
    void markStarted(const QByteArray& id, bool resetProgress = false);
    [[nodiscard]] mega_service::SaveUploadReceipt receiptWriter(const SavedUpload& record, bool parallel = false);
    [[nodiscard]] mega_service::UploadCheckpoints checkpoints(const SavedUpload& record);
    void erase(const QList<QByteArray>& ids);
    void reorder(const QList<QByteArray>& ids);
private:
    struct State;
    // A worker can finish its current checkpoint during application shutdown.
    std::shared_ptr<State> state_;
};
} // namespace mb2::desktop
