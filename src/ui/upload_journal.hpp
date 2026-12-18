#pragma once
#include "mega/upload_plan.hpp"
#include "mega/upload_checkpoint_store.hpp"
#include "upload_link.hpp"
#include <QByteArray>
#include <QString>
#include <QList>
#include <QSet>
#include <algorithm>
#include <map>
#include <memory>
#include <string>

namespace mb2::persistence { class TransferStore; struct HistoryEntry; }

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
    static QByteArray seal(persistence::TransferStore& store, const std::string& id, const SavedUpload& record);
    static bool purgeEmpty(persistence::TransferStore& store);
};

// An opt-in report is a display snapshot only. It never contains an UploadLink
// or a runnable job, and its credential is independent of the retry archive.
struct UploadReports {
    std::map<std::string, std::shared_ptr<const UploadSummary>, std::less<>> records;
    bool complete = true;
    static UploadReports load(persistence::TransferStore& store,
                              const std::vector<persistence::HistoryEntry>& visible);
    static QByteArray seal(persistence::TransferStore& store, const persistence::HistoryEntry& entry,
                           const UploadSummary& summary);
    static bool purgeEmpty(persistence::TransferStore& store);
};

struct SplitDraft {
    std::map<std::filesystem::path, std::string> versions;
    std::vector<UploadRecord> records;
    QSet<QByteArray> frozen;
    bool removeOriginal = false;
    bool removeUploaded = false;
};

class UploadJournal final {
public:
    explicit UploadJournal(const QString& path);
    ~UploadJournal();
    UploadJournal(const UploadJournal&) = delete;
    UploadJournal& operator=(const UploadJournal&) = delete;
    std::vector<UploadRecord> restore(QSet<QByteArray>* frozen = nullptr);
    void saveCut(const SplitDraft& draft);
    std::vector<SplitDraft> cuts();
    void forgetCut(const QByteArray& id);
    void append(const std::vector<UploadRecord>& entries, const QSet<QByteArray>& frozen = {},
                const QByteArray& replaceStarted = {}, const QByteArray& finishedCut = {});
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
