#include "mega/public_link.hpp"
#include "transfer_controller.hpp"
#include "watch_folder.hpp"
#include "misc_network.hpp"
#include "http_audit.hpp"
#include "file_tools.hpp"
#include "account_book.hpp"
#include "proxy_controller.hpp"
#include "desktop_preferences.hpp"
#include "download_name.hpp"
#include "upload_queue.hpp"
#include "video_metadata.hpp"

#include "mega/mega_service.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "mega/mega_account.hpp"
#include "mega/sdk_checkpoint.hpp"
#include "mega/mega_public_folder.hpp"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QDesktopServices>
#include <QCoreApplication>
#include <QDir>
#include <QSet>
#include <QTemporaryDir>
#include <QThreadStorage>
#include <charconv>
#include "mega/megacrypter.hpp"
#include "mega/mc_checkpoint.hpp"
#include "platform/credential_store.hpp"

#include <QDateTime>
#include "link_clipboard.hpp"
#include <QGuiApplication>
#include <QLocale>
#include <QMetaObject>
#include <QRunnable>
#include <QStandardPaths>
#include <QStyleHints>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <set>
#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace mb2::desktop {
namespace {

enum Role { FileName = Qt::UserRole + 1, TransferStatus, TransferDetail, CanCancel, TransferProgress,
            CanRetry, CanSchedule, QueueHeld, QueuePrioritized, Active, Suspended, Rate, Remaining, SlotLimit, CanCopy, DirectionRole, CanDismiss, DownloadDirectory, RetryResult, CanReconnect, Completed, UploadDestination, Origin, FileOperationFailed, ResultLabel, ResultId, QueueDirection, TransferSize, ProxyCount, FolderRoot, FolderMember, ActiveConnections };
constexpr std::size_t queueCapacity = persistence::TransferStore::maxQueueRows;
constexpr std::size_t historyPageSize = 250;

// Both views use the same wording. A complete sentence lets translators
// choose word order and agreement independently for each outcome.
QString resultLabel(bool upload, persistence::Outcome outcome)
{
    switch (outcome) {
    case persistence::Outcome::completed:
        return upload ? TransferController::tr("Upload completed") : TransferController::tr("Download completed");
    case persistence::Outcome::cancelled:
        return upload ? TransferController::tr("Upload cancelled") : TransferController::tr("Download cancelled");
    case persistence::Outcome::failed:
        return upload ? TransferController::tr("Upload failed") : TransferController::tr("Download failed");
    }
    return {};
}

QHash<int, QByteArray> transferRoles()
{
    return {{FileName, "fileName"}, {TransferStatus, "transferStatus"},
            {TransferDetail, "transferDetail"}, {CanCancel, "canCancel"},
            {TransferSize, "transferSize"}, {ProxyCount, "proxyCount"}, {ActiveConnections, "activeConnections"},
            {TransferProgress, "transferProgress"}, {CanRetry, "canRetry"},
            {CanSchedule, "canSchedule"}, {QueueHeld, "queueHeld"}, {QueuePrioritized, "queuePrioritized"},
            {Active, "activeTransfer"}, {Suspended, "suspendedTransfer"}, {Rate, "rateText"},
            {Remaining, "remainingText"}, {SlotLimit, "slotLimit"}, {CanCopy, "canCopyOriginal"}, {DirectionRole, "directionName"},
            {CanDismiss, "canDismiss"}, {DownloadDirectory, "downloadDirectory"}, {RetryResult, "retryResult"},
            {CanReconnect, "canReconnect"}, {Completed, "completedTransfer"},
            {UploadDestination, "uploadDestination"}, {Origin, "downloadOrigin"}};
}

QVariantMap destinationInfo(const persistence::HistoryEntry& entry)
{
    if (!entry.uploadTarget) return {};
    const auto& target = *entry.uploadTarget;
    QVariantMap result{{"key", QString::fromStdString(target.ownerKey)}, {"email", QString::fromStdString(target.label)},
            {"node", QString::fromStdString(target.node)}, {"id", QString::fromStdString(entry.transferId)}};
    result.insert("deletedFromMega", target.deletedFromMega);
    if (!target.videoLabels.empty()) {
        result.insert("videoLabels", video::labelsFromPrefix(target.videoLabels));
    }
    return result;
}

persistence::HistoryEntry historyEntry(std::string id, std::string fileName, persistence::Outcome outcome,
                                       std::int64_t bytes = 0)
{
    return {std::move(id), std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),
            persistence::Direction::download, outcome, bytes, std::move(fileName)};
}

std::string_view bytesOf(const QByteArray& buffer)
{
    return {buffer.constData(), static_cast<std::size_t>(buffer.size())};
}

// A locked vault must not disable verified chunk receipts. Derive a stable
// workspace name from the full protected descriptor and destination, without
// writing the source itself. The SDK and MegaCrypter revalidate every receipt.
std::string localWorkspace(const QByteArray& descriptor, const QString& destination)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData("mb2-local-recovery-v1");
    hash.addData(QCryptographicHash::hash(descriptor, QCryptographicHash::Sha256));
    hash.addData(QDir::cleanPath(destination).toUtf8());
    return hash.result().first(16).toHex().toStdString();
}

platform::CredentialId transferCredential(std::string_view id)
{
    return {platform::CredentialKind::transferLink, id};
}

// Only drop the last durable reference after the worker has confirmed the vault
// no longer returns this unique transfer secret. Otherwise recovery retries it.
bool eraseTransferSecret(std::string_view id)
{
    const auto key = transferCredential(id);
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto status = platform::eraseCredential(key);
        if (status != platform::CredentialStatus::success && status != platform::CredentialStatus::notFound) return false;
        const auto check = platform::readCredential(key).status;
        if (check == platform::CredentialStatus::notFound) return true;
        if (check != platform::CredentialStatus::success) return false;
    }
    return false;
}

void cleanRetired(persistence::TransferStore& store, std::string_view id)
{
    if (eraseTransferSecret(id)) store.forgetRetiredDownload(id);
}

std::set<std::string> purgePartials(persistence::TransferStore& store)
{
    std::set<std::string> deferred;
    for (const auto& job : store.discardedPartials()) {
        if (megacrypter::discardPartial(job.destination, job.resumeId, job.temporaryFolder)) store.forgetPartial(job.transferId);
        else deferred.insert(job.transferId);
    }
    return deferred;
}

bool purgeDismissedLinks(persistence::TransferStore& store)
{
    [[maybe_unused]] platform::CredentialBatch vaultBatch;
    const auto deferred = purgePartials(store);
    auto ids = store.dismissedLinks();
    // Never hold a SQLite write transaction across vault or filesystem I/O.
    // Forget the credential even when an external drive is temporarily offline.
    const auto pending = std::erase_if(ids, [&](const auto& id) {
        return !eraseTransferSecret(id) || deferred.contains(id);
    });
    store.forgetLinks(ids);
    return pending == 0 && deferred.empty();
}

std::vector<persistence::QueuedDownload> recoverDownloads(persistence::TransferStore& store)
{
    std::vector<persistence::QueuedDownload> active;
    store.retireIncompleteReplacements();
    for (auto& job : store.downloads()) {
        if (job.state == persistence::QueueState::retiring) {
            cleanRetired(store, job.transferId);
            continue;
        }
        if (job.state == persistence::QueueState::preparing) {
            const auto sealed = platform::readCredential(transferCredential(job.transferId));
            if (sealed.status == platform::CredentialStatus::notFound) {
                store.retireDownload(job.transferId);
                store.forgetRetiredDownload(job.transferId);
                continue;
            }
            if (sealed.status == platform::CredentialStatus::success) {
                job.resumeId = store.enableResume(job.transferId);
                if (!job.resumeId.empty())
                    job.state = persistence::QueueState::ready;
            }
        }
        active.push_back(std::move(job));
    }
    return active;
}

bool samePath(const QString& left, const QString& right)
{
#ifdef Q_OS_WIN
    return left.compare(right, Qt::CaseInsensitive) == 0;
#else
    return left == right;
#endif
}

constexpr std::string_view folderTag = "mb2-folder:";

bool prepareTreePath(const std::filesystem::path& path, unsigned depth)
{
    // Only create the remote part of the tree, never follow a pre-existing junction.
    auto parent = path.parent_path();
    std::vector<std::filesystem::path> parts;
    for (unsigned i = 0; i < depth; ++i) {
        if (parent.filename().empty()) return false;
        parts.push_back(parent.filename());
        parent = parent.parent_path();
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(parent, ec)) return false;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        parent /= *it;
        std::filesystem::create_directory(parent, ec);
        const QFileInfo part{QString::fromStdU16String(parent.u16string())};
        if (ec || part.isSymLink() || part.isJunction() || !part.isDir()) return false;
    }
    if (std::filesystem::exists(path, ec) || ec) return false;
    return true;
}

struct FolderWorker {
    mega_service::AccountRoute proxy = mega_service::detail::dataProxy();
    bool signedIn = false;
    std::weak_ptr<const int> registration;
    QTemporaryDir directory;
    QByteArray digest;
    std::unique_ptr<mega_service::MegaPublicFolderSession> session;
};

// A worker reuses its own SDK session across files in a share. The pool releases idle
// workers after two seconds. No session or SDK listener crosses a thread boundary.
mega_service::FileResult downloadNode(std::string_view token, const std::filesystem::path& path,
    core::StopToken stop, const mega_service::DownloadProgressObserver& observe,
    std::optional<std::span<const smartproxy::CatalogEntry>> routes,
    mega_service::SmartProxyOptions options, mega_service::TransferControl control)
{
    using namespace mega_service;
    token.remove_prefix(folderTag.size());
    const auto number = [&token](auto& value) {
        const auto sep = token.find(':');
        if (sep == std::string_view::npos) return false;
        const auto parsed = std::from_chars(token.data(), token.data() + sep, value);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + sep) return false;
        token.remove_prefix(sep + 1);
        return true;
    };
    std::uint64_t handle = 0;
    unsigned depth = 0;
    if (!number(handle) || !number(depth) || depth > 128 || !isPublicFolderLink(token))
        return {Status::invalidInput};

    if (!prepareTreePath(path, depth)) return {Status::unsafeDestination};
    // A native thread_local destructor runs under the Windows loader lock.
    // MegaApi joins its threads on destruction. They need that same lock to
    // exit. Qt drains QThreadStorage on the owning pool thread before exit.
    static QThreadStorage<std::unique_ptr<FolderWorker>> sessions;
    auto& worker = sessions.localData();
    const auto digest = QCryptographicHash::hash(QByteArrayView{token.data(), static_cast<qsizetype>(token.size())},
                                                 QCryptographicHash::Sha256);
    if (!worker || worker->proxy != mega_service::detail::dataProxy() || worker->digest != digest || !worker->session || !worker->session->isOpen() ||
        worker->signedIn != (control.account != nullptr) ||
        (control.account && (!control.account->validFor(true) ||
                             worker->registration.lock() != control.account->session.lock()))) {
        worker = std::make_unique<FolderWorker>();
        if (!worker->directory.isValid()) return {Status::unsafeDestination};
        worker->session = std::make_unique<MegaPublicFolderSession>(
            std::filesystem::path{worker->directory.path().toStdU16String()});
        const auto opened = worker->session->open(token, stop, std::chrono::seconds{60}, control.account);
        if (opened.result.status != PublicFolderStatus::success) {
            if (stop.stop_requested()) return {Status::cancelled};
            if (opened.result.status == PublicFolderStatus::timedOut) return {Status::timedOut};
            return {Status::sdkError, opened.result.sdkError};
        }
        worker->digest = digest;
        if (control.account) {
            worker->signedIn = true;
            worker->registration = control.account->session;
        }
    }
    return downloadPublicFolderFile(*worker->session, handle, path, stop, std::chrono::hours{24},
                                    observe, routes, options, control).transfer;
}

} // namespace

DownloadScope DownloadScope::from(std::string_view link)
{
    const auto key = [](const QByteArray& label) {
        return QCryptographicHash::hash(label, QCryptographicHash::Sha256).first(16).toHex();
    };
    static const auto storage = key("mega-public");
    const auto bound = LinkAccount::peel(link);
    if (link.starts_with(unresolved)) link.remove_prefix(unresolved.size());
    const auto storageKey = bound ? LinkAccount::key(bound->identity) : storage;
    if (const auto item = PrivateDownloadItem::decode(link)) return {LinkAccount::key(item->node.identity), {}};
    if (!megacrypter::accepts(link)) return {storageKey, {}};
    const auto encoded = QByteArray::fromRawData(link.data(), static_cast<qsizetype>(link.size()));
    const auto host = QUrl::fromEncoded(encoded, QUrl::StrictMode).host().toLower();
    return {storageKey, key("crypter:" + host.toUtf8())};
}

static bool hasOriginal(const persistence::HistoryEntry& entry)
{
    return entry.hasLink && entry.fileAction == persistence::FileAction::none &&
           entry.direction == persistence::Direction::download &&
           (!entry.visibleTarget || !entry.visibleTarget->privateNode);
}

// Resolve by transfer ID. History is sorted by finish time and queue rows can move.
QModelIndex HistoryModel::result(const std::string& id) const
{
    return owner_ ? owner_->index(owner_->resultRow(id)) : QModelIndex{};
}

void HistoryModel::indexRows(int begin, int end)
{
    for (int i = begin; i < end; ++i)
        positions_.insert_or_assign(history_[i].transferId, firstPosition_ + i);
}

int HistoryModel::rowForId(const std::string& id) const
{
    const auto it = positions_.find(id);
    return it == positions_.end() ? -1 : static_cast<int>(it->second - firstPosition_);
}

void HistoryModel::refreshResult(const std::string& id)
{
    const int row = rowForId(id);
    if (row < 0) return;
    const auto pos = index(row);
    emit dataChanged(pos, pos, {CanRetry, CanDismiss, CanCopy, UploadDestination, TransferDetail});
}

void TransferController::retryHistory(const QString& id)
{
    const auto pos = history_.result(id.toStdString());
    if (pos.isValid() && pos.data(RetryResult).toBool() && pos.data(CanRetry).toBool())
        retry(pos.row());
}

int HistoryModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(history_.size());
}

QVariant HistoryModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    const auto& entry = history_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case FileName:
        return QString::fromStdString(entry.fileName);
    case FileOperationFailed: return entry.fileAction != persistence::FileAction::none && entry.outcome == persistence::Outcome::failed;
    case DirectionRole:
        if (entry.fileAction == persistence::FileAction::split) return QStringLiteral("split");
        if (entry.fileAction == persistence::FileAction::merge) return QStringLiteral("merge");
        if (entry.fileAction == persistence::FileAction::automaticMerge) return QStringLiteral("autoMerge");
        return entry.direction == persistence::Direction::upload ? QStringLiteral("up") : QStringLiteral("down");
    case CanDismiss: {
        if (owner_ && (owner_->clearingHistory_ || owner_->pendingHistoryRemovals_.contains(entry.transferId))) return false;
        if (entry.direction != persistence::Direction::download || !entry.hasLink ||
            entry.outcome == persistence::Outcome::completed) return true;
        const auto pos = result(entry.transferId);
        return !pos.isValid() || (!owner_->rows_.at(pos.row()).retrying && !owner_->rows_.at(pos.row()).removingHistory);
    }
    case CanCopy:
        return hasOriginal(entry) && (!owner_ || (!owner_->clearingHistory_ &&
            !owner_->pendingHistoryRemovals_.contains(entry.transferId)));
    case DownloadDirectory:
        return entry.visibleTarget ? QDir::toNativeSeparators(
            QString::fromStdU16String(entry.visibleTarget->destination.parent_path().u16string())) : QString{};
    case Origin: return static_cast<int>(entry.origin);
    case Completed: return entry.outcome == persistence::Outcome::completed;
    case ResultLabel:
        if (entry.fileAction != persistence::FileAction::none) return data(index, TransferStatus);
        return resultLabel(entry.direction == persistence::Direction::upload, entry.outcome);
    case ResultId: return QString::fromStdString(entry.transferId);
    case CanRetry:
        if (owner_ && (owner_->clearingHistory_ || owner_->pendingHistoryRemovals_.contains(entry.transferId))) return false;
        return entry.fileAction == persistence::FileAction::none && entry.outcome != persistence::Outcome::completed &&
               result(entry.transferId).data(CanRetry).toBool();
    case UploadDestination: {
        if (entry.direction == persistence::Direction::upload) {
            const auto source = result(entry.transferId);
            if (source.isValid()) return source.data(UploadDestination);
        }
        return destinationInfo(entry);
    }
    case TransferStatus:
        switch (entry.outcome) {
        case persistence::Outcome::completed: return TransferController::tr("Complete");
        case persistence::Outcome::failed: return TransferController::tr("Failed");
        case persistence::Outcome::cancelled: return TransferController::tr("Cancelled");
        }
        return {};
    case TransferSize:
        return entry.bytes > 0 || entry.outcome == persistence::Outcome::completed
            ? QLocale{}.formattedDataSize(entry.bytes) : QString{};
    case TransferDetail: {
        if (entry.fileAction != persistence::FileAction::none && entry.outcome == persistence::Outcome::failed)
            return FileTools::describe(entry.fileStatus) + " / " +
                QLocale{}.toString(QDateTime::fromSecsSinceEpoch(entry.finishedAt.time_since_epoch().count()), QLocale::ShortFormat);
        const auto timestamp = QDateTime::fromSecsSinceEpoch(entry.finishedAt.time_since_epoch().count());
        const auto localTime = QLocale{}.toString(timestamp, QLocale::ShortFormat);
        if (entry.outcome == persistence::Outcome::failed) {
            const auto details = result(entry.transferId).data(TransferDetail).toString();
            if (!details.isEmpty()) return TransferController::tr("%1 / %2").arg(details, localTime);
        }
        return localTime;
    }
    case CanCancel:
    case CanSchedule:
    case QueueHeld:
    case QueuePrioritized:
        return false;
    case TransferProgress:
        return -1.0;
    default:
        return {};
    }
}

QHash<int, QByteArray> HistoryModel::roleNames() const
{
    auto roles = transferRoles();
    roles.insert(ResultLabel, "resultLabel");
    roles.insert(ResultId, "resultId");
    roles.insert(FileOperationFailed, "fileOperationFailed");
    return roles;
}

static void identifyOrigins(std::vector<persistence::HistoryEntry>& history)
{
    // Only the loaded page can need legacy provider identification.
    using Source = persistence::DownloadOrigin;
    for (auto& entry : history) {
        if (entry.direction != persistence::Direction::download || !entry.hasLink ||
            entry.origin != Source::unknown) continue;
        try {
            const auto saved = platform::readCredential(transferCredential(entry.transferId));
            const auto bytes = saved.secret.bytes();
            if (bytes.empty()) continue;
            std::string_view value{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
            if (value.starts_with(LinkAccount::tag) && !LinkAccount::peel(value)) continue;
            if (value.starts_with(DownloadScope::unresolved)) value.remove_prefix(DownloadScope::unresolved.size());
            if (megacrypter::accepts(value)) entry.origin = Source::crypter;
            else if (value.starts_with(folderTag)) entry.origin = Source::selection;
            else if (value.starts_with(PrivateDownloadItem::tag) || mega_service::isDownloadFileLink(value))
                entry.origin = Source::mega;
        } catch (const std::exception&) {}
    }
}

bool HistoryModel::canFetchMore(const QModelIndex& parent) const
{
    return !parent.isValid() && older_ && !fetching_ && owner_ && !owner_->shuttingDown_ && owner_->queueLock_;
}

void HistoryModel::fetchMore(const QModelIndex& parent)
{
    if (!canFetchMore(parent)) return;
    fetching_ = true;
    ++owner_->storageTasks_;
    owner_->storagePool_.start([this, before = *older_] {
        std::optional<persistence::HistoryPage> page;
        try {
            [[maybe_unused]] platform::CredentialBatch vaultBatch;
            auto results = persistence::TransferStore{owner_->historyPath_}.historyPage(historyPageSize, before);
            identifyOrigins(results.entries);
            page.emplace(std::move(results));
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(owner_, [this, before, page = std::move(page)]() mutable {
            --owner_->storageTasks_;
            fetching_ = false;
            // A clear operation may have run while the page was queued.
            if (!owner_->shuttingDown_ && older_ == before) {
                if (page) appendPage(std::move(*page));
                else {
                    owner_->historyMessage_ = TransferController::tr("Transfer history could not be opened.");
                    emit owner_->historyMessageChanged();
                }
            }
            emit owner_->queueChanged();
            owner_->signalIfIdle();
        }, Qt::QueuedConnection);
    });
}

void HistoryModel::restore(persistence::HistoryPage page)
{
    beginResetModel();
    older_ = page.older;
    oldestLink_ = std::move(page.oldestLink);
    loadedLinks_ = static_cast<std::size_t>(std::ranges::count_if(page.entries, hasOriginal));
    history_.assign(std::make_move_iterator(page.entries.begin()), std::make_move_iterator(page.entries.end()));
    positions_.clear();
    firstPosition_ = 0;
    positions_.reserve(history_.size());
    indexRows(0, rowCount());
    endResetModel();
}

void HistoryModel::appendPage(persistence::HistoryPage page)
{
    older_ = page.older;
    if (!older_) oldestLink_.clear();
    // A live completion can sort below the page cursor after a clock
    // adjustment. SQLite will return it again when we reach that page.
    std::erase_if(page.entries, [this](const auto& entry) {
        return positions_.contains(entry.transferId);
    });
    if (page.entries.empty()) {
        if (older_) fetchMore({});
        return;
    }
    if (owner_) owner_->restoreDownloadRetries(page.entries);
    // Usually this is one append. If live rows overlap the page, insert
    // contiguous runs around them. Live rows win ties (higher DB sequence).
    using Entry = persistence::HistoryEntry;
    auto first = page.entries.begin();
    while (first != page.entries.end()) {
        const auto pos = std::ranges::upper_bound(history_, first->finishedAt, std::greater{}, &Entry::finishedAt);
        const auto last = pos == history_.end() ? page.entries.end() :
            std::ranges::lower_bound(first, page.entries.end(), pos->finishedAt, std::greater{}, &Entry::finishedAt);
        const int start = static_cast<int>(pos - history_.begin());
        const int count = static_cast<int>(last - first);
        beginInsertRows({}, start, start + count - 1);
        for (auto it = first; it != last; ++it) {
            if (it->transferId == oldestLink_) oldestLink_.clear();
            if (hasOriginal(*it)) ++loadedLinks_;
        }
        history_.insert(pos, std::make_move_iterator(first), std::make_move_iterator(last));
        indexRows(start, rowCount());
        endInsertRows();
        first = last;
    }
}

void HistoryModel::add(std::vector<persistence::HistoryEntry> history)
{
    // Finish a batch in SQLite sequence order, newest first for equal timestamps.
    if (!history.empty() && (history_.empty() || history.front().finishedAt >= history_.front().finishedAt)
        && std::ranges::is_sorted(history, {}, &persistence::HistoryEntry::finishedAt)) {
        beginInsertRows({}, 0, static_cast<int>(history.size()) - 1);
        for (auto& entry : history) {
            if (hasOriginal(entry)) ++loadedLinks_;
            history_.push_front(std::move(entry));
        }
        firstPosition_ -= static_cast<int>(history.size());
        indexRows(0, static_cast<int>(history.size()));
        endInsertRows();
        return;
    }
    // A delayed batch can land in the middle of a large loaded history.
    // Insert each contiguous run once and reindex only the nearer end.
    using Entry = persistence::HistoryEntry;
    std::ranges::reverse(history);
    std::ranges::stable_sort(history, std::greater{}, &Entry::finishedAt);
    auto first = history.begin();
    while (first != history.end()) {
        const auto pos = std::ranges::lower_bound(history_, first->finishedAt, std::greater{}, &Entry::finishedAt);
        const auto last = pos == history_.end() ? history.end() :
            std::ranges::upper_bound(first, history.end(), pos->finishedAt, std::greater{}, &Entry::finishedAt);
        const int row = static_cast<int>(pos - history_.begin());
        const int count = static_cast<int>(last - first);
        const bool front = row < rowCount() - row;
        beginInsertRows({}, row, row + count - 1);
        loadedLinks_ += static_cast<std::size_t>(std::count_if(first, last, hasOriginal));
        history_.insert(pos, std::make_move_iterator(first), std::make_move_iterator(last));
        if (front) {
            firstPosition_ -= count;
            indexRows(0, row + count);
        } else indexRows(row, rowCount());
        endInsertRows();
        first = last;
    }
}

TransferController::TransferController(QObject* parent)
    : TransferController(std::filesystem::path{QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                                                   .toStdU16String()} / "transfer-history.sqlite3", parent)
{
}

TransferController::TransferController(std::filesystem::path historyPath, QObject* parent)
    : QAbstractListModel(parent),
      appKey_(mega_service::applicationKeyFromEnvironment()),
      defaultFolder_(QUrl::fromLocalFile(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))),
      historyPath_(std::move(historyPath))
{
    history_.owner_ = this;
    // Invalidate before any proxy model or history binding can request a new row.
    const auto invalidateResults = [this] {
        resultRows_.clear();
        indexedRows_ = 0;
    };
    connect(this, &QAbstractItemModel::rowsRemoved, this, invalidateResults);
    connect(this, &QAbstractItemModel::rowsMoved, this, invalidateResults);
    connect(this, &QAbstractItemModel::modelReset, this, invalidateResults);
    connect(this, &QAbstractItemModel::rowsInserted, this,
            [this, invalidateResults](const QModelIndex&, int first, int) {
                if (first < indexedRows_) invalidateResults();
            });
    connect(this, &QAbstractItemModel::modelReset, &history_, [this] {
        if (history_.rowCount())
            emit history_.dataChanged(history_.index(0), history_.index(history_.rowCount() - 1),
                                       {CanRetry, CanDismiss, CanCopy, UploadDestination, TransferDetail});
    });
    connect(this, &QAbstractItemModel::dataChanged, &history_,
        [this](const QModelIndex& first, const QModelIndex& last, const QList<int>& roles) {
            if (!roles.contains(CanRetry)) return;
            for (int i = first.row(); i <= last.row(); ++i)
                if (data(index(i), RetryResult).toBool()) history_.refreshResult(rows_.at(i).resultId);
        });
    for (auto* model : {&downloadRows_, &uploadRows_}) {
        model->setSourceModel(this);
        model->setFilterRole(QueueDirection);
        model->setFilterFixedString(model == &uploadRows_ ? QStringLiteral("up") : QStringLiteral("down"));
    }
    // Update only the changed range. Queue progress and reordering do not change link counts.
    connect(this, &QAbstractItemModel::rowsInserted, this,
            [this](const QModelIndex&, int first, int last) { countLinks(first, last, 1); });
    connect(this, &QAbstractItemModel::rowsAboutToBeRemoved, this,
            [this](const QModelIndex&, int first, int last) { countLinks(first, last, -1); });
    connect(this, &QAbstractItemModel::modelReset, this, [this] {
        downloadLinks_ = uploadLinks_ = 0;
        countLinks(0, rowCount() - 1, 1);
    });
    pool_.setMaxThreadCount(maxConcurrent);
    pool_.setExpiryTimeout(2000);
    storagePool_.setMaxThreadCount(1);
    storagePool_.setExpiryTimeout(2000);
    directTimer_.setSingleShot(true);
    directTimer_.setTimerType(Qt::PreciseTimer);
    connect(&directTimer_, &QTimer::timeout, this, &TransferController::startNext);
    waitTimer_.setSingleShot(true);
    waitTimer_.setTimerType(Qt::PreciseTimer);
    connect(&waitTimer_, &QTimer::timeout, this, [this] {
        if (preferences_ && !publicQuotaUntil()) preferences_->automation()->cancelDeferredQuota(quotaIncident_);
        updateWaits();
        startNext();
    });
    progressTimer_.setInterval(250);
    connect(&progressTimer_, &QTimer::timeout, this, &TransferController::refreshActiveProgress);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &TransferController::systemPaletteChanged);
    restoreHistory();
}

void TransferController::countLinks(int first, int last, int delta)
{
    for (int i = first; i <= last; ++i) {
        const auto& row = rows_.at(i);
        if (row.canCopy() && (row.upload || !row.finished()))
            (row.upload ? uploadLinks_ : downloadLinks_) += delta;
    }
}

TransferController::~TransferController()
{
    for (auto& pair : active_) pair.second.stop.request_stop();
    pool_.waitForDone();
    storagePool_.waitForDone();
    for (auto& job : pending_) {
        job.link.fill('\0');
    }
}

int TransferController::resultRow(const std::string& id) const
{
    if (id.empty()) return -1;
    // Build on demand and index only the new suffix as transfers arrive.
    // Own the keys because moving a Row can invalidate a string_view.
    const int count = rowCount();
    if (!indexedRows_ && count) resultRows_.reserve(count);
    for (; indexedRows_ < count; ++indexedRows_) {
        const auto& key = rows_.at(indexedRows_).resultId;
        if (!key.empty()) resultRows_.try_emplace(key, indexedRows_);
    }
    const auto found = resultRows_.find(id);
    return found == resultRows_.end() ? -1 : found->second;
}

int TransferController::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

static QString retryTime(qint64 untilMs)
{
    const auto until = QDateTime::fromMSecsSinceEpoch(untilMs);
    auto time = until.time().toString(QStringLiteral("HH:mm:ss"));
    if (until.date() != QDate::currentDate())
        time += QStringLiteral(" (%1)").arg(QLocale{}.toString(until.date(), QLocale::ShortFormat));
    return time;
}

QVariant TransferController::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()) {
        return {};
    }

    const auto& row = rows_.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case FileName:
        return row.fileName;
    case Origin: return static_cast<int>(row.origin);
    case FolderRoot: return row.folderRoot;
    case FolderMember:
        return row.folderRoot.isEmpty() ? row.fileName :
            QDir::fromNativeSeparators(row.downloadTarget).mid(row.folderRoot.size() + 1);
    case Completed: return row.state == State::complete;
    case QueueDirection:
        if (row.upload) return QStringLiteral("up");
        return row.finished() ? QString{} : QStringLiteral("down");
    case UploadDestination: {
        auto result = row.uploadDestination;
        if (row.summary && row.summary->video && !result.isEmpty()) result.insert("video", true);
        if (row.summary && !row.summary->destination.isEmpty()) result.insert("path", row.summary->destination);
        return result;
    }
    case DirectionRole: return row.upload ? QStringLiteral("up") : QStringLiteral("down");
    case CanDismiss:
        return row.finished();
    case DownloadDirectory:
        return row.downloadTarget.isEmpty() ? QString{} : QDir::toNativeSeparators(QFileInfo(row.downloadTarget).path());
    case CanCopy: return row.canCopy();
    case SlotLimit: return row.connections;
    case TransferSize: return row.totalBytes < 0 ? QString{} : QLocale{}.formattedDataSize(row.totalBytes);
    case ActiveConnections: return row.activeConnections;
    case ProxyCount: return row.proxyCount;
    case Active: return row.state == State::running;
    case CanReconnect: return canReconnect(index.row());
    case Suspended: return active_.contains(index.row()) && active_.at(index.row()).manuallyPaused;
    case Rate:
        return !data(index, Suspended).toBool() && !suspended_ && row.state == State::running && row.progress >= 0
            ? QLocale{}.formattedDataSize(row.speed) + QStringLiteral("/s") : QString{};
    case Remaining:
        return row.seconds >= 0 && !suspended_ && !data(index, Suspended).toBool()
            ? QStringLiteral("%1:%2").arg(row.seconds / 60).arg(row.seconds % 60, 2, 10, QLatin1Char('0')) : QString{};
    case TransferStatus: {
        if (row.state == State::running && (suspended_ || data(index, Suspended).toBool())) return tr("Paused");
        if (row.state == State::waiting || row.state == State::locked) {
            const auto job = std::ranges::find(pending_, index.row(), &Job::row);
            if (job != pending_.cend() && job->schedule.held) {
                return job->schedule.frozen ? tr("Frozen") : tr("Held");
            }
            if (const auto* wait = serviceWait(index.row())) return waitMessage(*wait, row.scope.api);
            if (row.state == State::waiting && job != pending_.cend()) {
                const auto until = proxyRetryTime(*job, QDateTime::currentMSecsSinceEpoch());
                if (until == std::numeric_limits<qint64>::max()) return QStringLiteral("SmartProxy / HTTP 407 / ∞");
                if (until) return QStringLiteral("SmartProxy / ") + tr("Waiting for retry") + " " + retryTime(until);
            }
        } else if (const auto* wait = serviceWait(index.row())) return waitMessage(*wait, row.scope.api);
        return statusText(row.state);
    }
    case TransferDetail: {
        auto detail = row.detail;
        if (const auto it = active_.find(index.row()); it != active_.end() && row.state == State::running) {
            const auto& sample = it->second.progress->displayed;
            if (sample[0] >= 0)
                detail = QLocale{}.formattedDataSize(sample[1] > 0 ? std::min(sample[0], sample[1]) : sample[0]);
        }
        if (detail.isEmpty() && row.state == State::waiting) {
            const auto job = std::ranges::find(pending_, index.row(), &Job::row);
            if (job != pending_.cend() && job->schedule.prioritized) {
                detail = tr("Priority");
            }
        }
        if (row.privateNode && detail.isEmpty()) return tr("Private download");
        if (!row.downloadAccount.isEmpty() && (row.state == State::waiting || row.state == State::running))
            return detail.isEmpty() ? row.downloadAccount : detail + QStringLiteral(" / ") + row.downloadAccount;
        return detail;
    }
    case CanCancel:
        return row.state == State::waiting || row.state == State::locked || row.state == State::running;
    case RetryResult: return row.state == State::failed || row.state == State::cancelled;
    case CanRetry:
        if (row.upload) return static_cast<bool>(row.retryUpload);
        if (row.state == State::failed || row.state == State::cancelled)
            return !row.retrying && !row.removingHistory && (!row.linkId.empty() || row.temporarySource);
        [[fallthrough]];
    case CanSchedule:
    case QueueHeld:
    case QueuePrioritized: {
        if (row.state != State::waiting && row.state != State::locked) {
            return false;
        }
        const auto job = std::ranges::find(pending_, index.row(), &Job::row);
        if (job == pending_.cend()) {
            return false;
        }
        if (role == CanSchedule) {
            return canEditSchedule(*job);
        }
        if (role == QueuePrioritized) {
            return job->schedule.prioritized;
        }
        return role == QueueHeld ? job->schedule.held : row.state == State::locked && !job->schedule.held;
    }
    case TransferProgress:
        return row.progress;
    default:
        return {};
    }
}

QHash<int, QByteArray> TransferController::roleNames() const
{
    auto roles = transferRoles();
    roles.insert(FolderRoot, "folderRoot");
    roles.insert(FolderMember, "folderMember");
    return roles;
}

bool TransferController::systemDark() const
{
    return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
}

QUrl TransferController::defaultFolder() const
{
    return defaultFolder_;
}

QString TransferController::message() const
{
    return message_;
}

QString TransferController::historyMessage() const
{
    return historyMessage_;
}

QAbstractItemModel* TransferController::history()
{
    return &history_;
}

bool TransferController::canQueue() const
{
    return queueInitialized_ && !ownedByAnother_ && !shuttingDown_ && pending_.size() < queueCapacity &&
           rows_.size() < std::numeric_limits<int>::max();
}

bool TransferController::busy() const
{
    return !active_.empty() || storageTasks_ > 0;
}

int TransferController::activeCount() const
{
    return static_cast<int>(active_.size());
}

// Active includes occupied worker slots until cancellation has settled.
// Text in the queue should only count jobs in the displayed state.
int TransferController::runningCount() const
{
    return static_cast<int>(std::ranges::count_if(active_, [this](const auto& task) {
        return rows_.at(task.first).state == State::running && !task.second.progress->paused.load();
    }));
}

int TransferController::pausedCount() const
{
    return static_cast<int>(std::ranges::count_if(active_, [this](const auto& task) {
        return rows_.at(task.first).state == State::running && task.second.progress->paused.load();
    }));
}

int TransferController::queuedCount() const
{
    return static_cast<int>(pending_.size());
}

bool TransferController::usesDownloadAccount(const QString& link) const
{
    const auto encoded = link.trimmed().toUtf8();
    return !megacrypter::accepts(bytesOf(encoded)) || megacrypter::sidAllowed(bytesOf(encoded));
}

bool TransferController::isMegaCrypter(const QString& link) const
{
    return megacrypter::accepts(bytesOf(link.trimmed().toUtf8()));
}

bool TransferController::validateLink(const QString& link)
{
    const auto trimmed = link.trimmed();
    const bool valid = isMegaCrypter(trimmed) || mega_service::isDownloadFileLink(bytesOf(trimmed.toUtf8()));

    setMessage(valid ? QString{} : tr("Enter a complete HTTPS link for MEGA or MegaCrypter."), !valid);
    return valid;
}

void TransferController::clearLinkError()
{
    if (linkError_) setMessage({});
}

void TransferController::observeFileTools(FileTools& tools)
{
    connect(&tools, &FileTools::resultsReady, this, [this](std::vector<persistence::HistoryEntry> entries) {
        if (entries.empty()) return;
        const auto& first = entries.front();
        if (preferences_ && first.outcome == persistence::Outcome::failed)
            preferences_->diagnostics()->fileFailure(first.fileAction, first.fileStatus, static_cast<int>(entries.size()));
        ++storageTasks_;
        storagePool_.start([this, entries = std::move(entries), persist = bool(queueLock_)]() mutable {
            bool saved = false;
            try {
                if (persist) {
                    persistence::TransferStore{historyPath_}.recordFileOperations(entries);
                    saved = true;
                }
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, entries = std::move(entries), saved]() mutable {
                historyDone(std::move(entries), saved);
            }, Qt::QueuedConnection);
        });
    });
}

void TransferController::setPreferences(DesktopPreferences& preferences)
{
    preferences_ = &preferences;
    connect(preferences.automation(), &Automation::saved, this, [this](int event, bool ok) {
        // A completion from an old command must not clear a current wait.
        if (ok && event == Automation::Quota && publicQuotaUntil()) ++quotaIncident_;
    });
    connect(preferences.automation(), &Automation::quotaCommandSucceeded, this, [this](quint64 incident) {
        checkQuotaConnection(incident, 1);
    });
    const auto update = [this] {
        maxConcurrent = preferences_->parallelDownloads();
        pool_.setMaxThreadCount(maxConcurrent);
        startNext();
    };
    connect(&preferences, &DesktopPreferences::limitsChanged, this, update);
    update();
}

void TransferController::setProxyController(ProxyController& controller)
{
    proxyController_ = &controller;
    connect(&controller, &ProxyController::busyChanged, this, &TransferController::startNext, Qt::QueuedConnection);
    connect(&controller, &ProxyController::cooldownChanged, this, [this] {
        if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1), {TransferStatus});
        startNext();
    }, Qt::QueuedConnection);
}

bool TransferController::enqueue(const QString& link, const QUrl& localPath)
{
    return enqueue(link, localPath, proxyController_ && proxyController_->requiredByDefault());
}

bool TransferController::enqueue(const QString& link, const QUrl& localPath, bool requireProxy)
{
    if (!canQueue() || !validateLink(link)) {
        return false;
    }
    const auto target = localPath.adjusted(QUrl::NormalizePathSegments);
    const auto path = target.toLocalFile();
    if (!target.isLocalFile() || !std::filesystem::path{path.toStdU16String()}.is_absolute() ||
        target.fileName().isEmpty()) {
        setMessage(tr("Choose an absolute local file path for the download."));
        return false;
    }
    if (destinationInUse(path)) {
        setMessage(tr("A transfer already uses that save location."));
        return false;
    }
    if (requireProxy && (!proxyController_ || !proxyController_->routingAvailable())) {
        setMessage(tr("Import an eligible authorized proxy before requesting SmartProxy."));
        return false;
    }

    appendDownload(path, link.trimmed().toUtf8(), requireProxy);
    emit queueChanged();
    return true;
}

bool TransferController::destinationInUse(const QString& path) const
{
    return std::ranges::any_of(active_, [&path](const auto& pair) { return samePath(pair.second.path, path); }) ||
           std::ranges::any_of(pending_, [&path](const Job& job) { return samePath(job.path, path); });
}

void TransferController::appendDownload(QString path, QByteArray link, bool proxy, QPersistentModelIndex previous, bool wholeFolder,
                                         std::shared_ptr<InboxBatch> inbox, std::string inboxId, int folderDepth)
{
    const auto row = rowCount();
    const auto id = inbox ? std::move(inboxId) : QUuid::createUuid().toRfc4122().toHex().toStdString();
    // Retries also enter here. A signed-in transfer uses its own account route.
    const auto descriptor = bytesOf(link);
    if (descriptor.starts_with(LinkAccount::tag) || descriptor.starts_with(PrivateDownloadItem::tag)) proxy = false;
    const auto route = proxy ? persistence::DownloadRoute::authorizedProxies : persistence::DownloadRoute::standard;
    const auto name = QFileInfo(path).fileName();
    const bool frozen = !previous.isValid() && preferences_ && preferences_->freezeDownloads();
    pending_.push_back(Job{row, {}, path, id, name.toStdString(), JobStorage::preparing, route,
                           {frozen, false, frozen}});
    beginInsertRows({}, row, row);
    rows_.append(Row{name, State::waiting, {}});
    auto& added = rows_.back();
    added.resultId = added.linkId = id;
    added.downloadTarget = path;
    added.requireProxy = proxy;
    // Take the decision at admission, never opt a saved proxy-only download into direct access.
    added.directFirst = proxy && proxyController_ && proxyController_->directFirst() &&
                        (!previous.isValid() || rows_.at(previous.row()).directFirst);
    pending_.back().directFirst = added.directFirst;
    added.privateNode = link.startsWith(PrivateDownloadItem::tag);
    added.scope = DownloadScope::from(bytesOf(link));
    auto source = bytesOf(link);
    if (const auto bound = LinkAccount::peel(source)) added.downloadAccount = bound->email;
    using Source = persistence::DownloadOrigin;
    added.origin = wholeFolder ? Source::folder : source.starts_with(folderTag) ? Source::selection :
        (source.starts_with(DownloadScope::unresolved) || megacrypter::accepts(source)) ? Source::crypter : Source::mega;
    if (wholeFolder) added.groupFolder(previous.isValid() ? rows_.at(previous.row()).folderDepth : folderDepth);
    added.temporarySource = std::make_shared<platform::Secret>(
        std::as_bytes(std::span<const char>{link.constData(), static_cast<std::size_t>(link.size())}));
    endInsertRows();
    prepareDownload(row, id, path, std::move(link), route, std::move(previous), frozen, std::move(inbox));
}

bool TransferController::enqueueFolder(const QUrl& directory,
                                       const QVector<FolderItem>& files, bool proxy, const LinkAccount& account)
{
    return queueFiles(directory, files, proxy, false, account);
}

bool TransferController::enqueuePrivate(const QVector<FolderItem>& files)
{
    return queueFiles(preferences_ ? preferences_->destination() : defaultFolder_, files, false, true);
}

bool TransferController::queueFiles(const QUrl& directory, const QVector<FolderItem>& files, bool proxy,
                                    bool privateNode, const LinkAccount& account, std::shared_ptr<InboxBatch> inbox)
{
    if (account.identity && (privateNode || !account.valid())) return false;
    if (!canQueue() || files.isEmpty() || files.size() > static_cast<qsizetype>(queueCapacity) - queuedCount() - activeCount()) {
        setMessage(tr("The selection exceeds the queue capacity of %1 files.").arg(queueCapacity));
        return false;
    }
    // Only anonymous links can use SmartProxy.
    // Do not require a proxy list when every selected file uses an account.
    const auto usesAccount = [&account](const FolderItem& file) {
        if (!account.identity) return false;
        auto source = bytesOf(file.source);
        if (source.starts_with(DownloadScope::unresolved)) source.remove_prefix(DownloadScope::unresolved.size());
        return mega_service::isDownloadFileLink(source) || mega_service::isPublicFolderLink(source) ||
               megacrypter::sidAllowed(source);
    };
    proxy = proxy && !privateNode && !std::ranges::all_of(files, usesAccount);
    if (proxy && (!proxyController_ || !proxyController_->routingAvailable())) {
        setMessage(tr("Import an eligible authorized proxy before requesting SmartProxy."));
        return false;
    }
    const QDir root{directory.toLocalFile()};
    if (!directory.isLocalFile() || directory.toLocalFile().isEmpty() || !root.isAbsolute()) {
        setMessage(tr("Choose a local destination folder."));
        return false;
    }
    QSet<QString> paths;
    QHash<QString, int> nextSuffix;
    const auto key = [](const QString& name) {
#ifdef Q_OS_WIN
        return name.toCaseFolded();
#else
        return name;
#endif
    };
    for (const auto& job : pending_) paths.insert(key(job.path));
    for (const auto& task : active_) paths.insert(key(task.second.path));
    if (!root.exists() && !QDir{}.mkpath(root.absolutePath())) {
        setMessage(tr("Choose a writable download folder in Settings."));
        return false;
    }
    QStringList targets;
    for (const auto& file : files) {
        auto full = root.filePath(file.relative);
        if (privateNode != file.source.startsWith(PrivateDownloadItem::tag) ||
            (privateNode && !PrivateDownloadItem::decode(bytesOf(file.source))) ||
            QDir::isAbsolutePath(file.relative) || file.relative.contains('\\') ||
            file.relative.split('/').contains(QStringLiteral("..")) || file.relative.count('/') != file.depth) {
            setMessage(tr("A transfer already uses that save location."));
            return false;
        }
        const int ext = static_cast<int>(full.lastIndexOf('.'));
        const int cut = ext > full.lastIndexOf('/') + 1 ? ext : static_cast<int>(full.size());
        const auto prefix = full.left(cut);
        const auto suffix = full.mid(cut);
        // Keep numbering local to this batch. Repeated filenames must not
        // rescan all earlier candidates on the GUI thread.
        if (paths.contains(key(full)) || QFileInfo::exists(full)) {
            auto& next = nextSuffix[key(full)];
            if (!next) next = 2;
            do {
                full = prefix + QStringLiteral(" (%1)").arg(next++) + suffix;
            } while (paths.contains(key(full)) || QFileInfo::exists(full));
        }
        paths.insert(key(full));
        targets.append(full);
    }
    setMessage({});
    int targetIndex = 0;
    if (inbox) inbox->remaining = files.size();
    for (const auto& file : files) {
        auto sealed = file.source;
        if (!privateNode && mega_service::isPublicFolderLink(bytesOf(file.source))) {
            sealed = QByteArray{folderTag.data()} + QByteArray::number(static_cast<qulonglong>(file.handle))
                   + ':' + QByteArray::number(file.depth) + ':' + file.source;
        }
        // Hash before binding an account. Retrying an interrupted import must
        // recognize saved nodes even after a login, rename or directory reorder.
        const auto inboxId = inbox ? inbox->entryId(file.source, file.handle) : std::string{};
        if (usesAccount(file))
            sealed = account.wrap(sealed);
        appendDownload(targets.at(targetIndex++), std::move(sealed), proxy, {}, file.wholeFolder, inbox, inboxId, file.depth);
    }
    emit queueChanged();
    return true;
}

void TransferController::cancelDownloads()
{
    if (shuttingDown_) return;
    // Remove ready jobs as one batch. Never dispatch a waiting job while cancelling its siblings.
    std::vector<persistence::HistoryEntry> cancelled;
    cancelled.reserve(pending_.size());
    std::erase_if(pending_, [this, &cancelled](Job& job) {
        if (job.storage == JobStorage::preparing) {
            setState(job.row, State::cancelling);
            return false;
        }
        job.link.fill('\0');
        cancelled.push_back(historyEntry(std::move(job.id), std::move(job.fileName), persistence::Outcome::cancelled));
        setState(job.row, State::cancelled);
        return true;
    });
    if (!cancelled.empty()) recordHistory(std::move(cancelled));
    for (auto& [row, task] : active_) {
        if (rows_.at(row).state != State::running) continue;
        setState(row, State::cancelling);
        task.stop.request_stop();
    }
    emit queueChanged();
}

void TransferController::cancel(int row)
{
    if (row < 0 || row >= rows_.size()) {
        return;
    }
    if (active_.contains(row) && rows_.at(row).state == State::running) {
        setState(row, State::cancelling);
        active_.at(row).stop.request_stop();
        emit queueChanged();
        return;
    }
    auto queued = std::ranges::find(pending_, row, &Job::row);
    if (queued != pending_.end()) {
        if (queued->storage == JobStorage::preparing) {
            setState(row, State::cancelling);
            return;
        }
        queued->link.fill('\0');
        recordHistory({historyEntry(std::move(queued->id), std::move(queued->fileName), persistence::Outcome::cancelled)});
        pending_.erase(queued);
        setState(row, State::cancelled);
        startNext();
        emit queueChanged();
    }
}

void TransferController::unlockLink(const QString& id, const QString& password)
{
    if (shuttingDown_ || password.isEmpty()) return;
    const auto job = std::ranges::find(pending_, id.toStdString(), &Job::id);
    if (job == pending_.end() || !job->passwordRequired || rows_.at(job->row).state != State::locked) return;
    auto utf8 = password.toUtf8();
    job->password = std::make_shared<platform::Secret>(std::as_bytes(std::span(utf8.constData(), static_cast<std::size_t>(utf8.size()))));
    utf8.fill(char{});
    job->passwordRequired = false;
    retry(job->row);
}

QString TransferController::legacyTarget(int row) const
{
    const auto directory = preferences_ ? preferences_->destination() : defaultFolder_;
    if (!directory.isLocalFile() || directory.toLocalFile().isEmpty()) return {};
    const QDir folder{directory.toLocalFile()};
    QSet<QString> used;
    return folder.isAbsolute() ? QDir::toNativeSeparators(folder.filePath(safeName(rows_.at(row).fileName.toStdString(), used)))
                               : QString{};
}

void TransferController::retryLegacy(const QString& id, const QString& destination, bool proxy)
{
    if (shuttingDown_ || id.isEmpty() || destination.isEmpty()) return;
    const int row = resultRow(id.toStdString());
    if (row < 0 || rows_.at(row).upload || !rows_.at(row).downloadTarget.isEmpty()) return;
    if (destination != legacyTarget(row) || !data(index(row), RetryResult).toBool()) return;
    restartDownload(row, QDir::fromNativeSeparators(destination), proxy);
}

void TransferController::restartDownload(int row, QString newTarget, bool proxy)
{
    if (!data(index(row), CanRetry).toBool() || rows_.at(row).upload || !canQueue()) return;
    auto& source = rows_[row];
    const bool legacy = source.downloadTarget.isEmpty();
    if (legacy && newTarget.isEmpty()) {
        const auto target = legacyTarget(row);
        if (target.isEmpty()) setMessage(tr("Choose a writable download folder in Settings."));
        else emit confirmLegacyRetry(QString::fromStdString(source.resultId), target,
                                     proxyController_ && proxyController_->requiredByDefault());
        return;
    }
    const auto path = legacy ? newTarget : source.downloadTarget;
    if (!legacy) proxy = source.requireProxy;
    const bool privateNode = source.privateNode;
    source.retrying = true;
    ++storageTasks_;
    storagePool_.start([this, pos = QPersistentModelIndex{index(row)}, id = source.linkId,
                        secret = source.temporarySource, path, legacy, proxy, privateNode]() mutable {
        QString error;
        try {
            if (!secret) {
                auto saved = platform::readCredential(transferCredential(id));
                if (saved.status == platform::CredentialStatus::success)
                    secret = std::make_shared<platform::Secret>(std::move(saved.secret));
            }
            if (!secret || secret->bytes().empty())
                error = privateNode ? tr("Could not read the saved private download.") : tr("The original link is unavailable.");
            else if (privateNode != std::string_view(reinterpret_cast<const char*>(secret->bytes().data()),
                                                     secret->bytes().size()).starts_with(PrivateDownloadItem::tag))
                error = tr("Could not read the saved private download.");
            else if (QFileInfo::exists(path)) error = tr("The destination already exists or could not be used safely.");
            else if (legacy && !QFileInfo(path).dir().exists())
                error = tr("Choose a writable download folder in Settings.");
        } catch (const std::exception&) {
            error = privateNode ? tr("Could not read the saved private download.") : tr("The original link is unavailable.");
        }
        QMetaObject::invokeMethod(this, [this, pos, secret = std::move(secret), error, path, legacy, proxy]() mutable {
            --storageTasks_;
            // A user may remove or move the result while the credential store is busy.
            if (pos.isValid() && !shuttingDown_) {
                if (error.isEmpty() && !canQueue())
                    error = tr("The selection exceeds the queue capacity of %1 files.").arg(queueCapacity);
                if (error.isEmpty() && destinationInUse(path))
                    error = tr("A transfer already uses that save location.");
                if (!error.isEmpty()) {
                    rows_[pos.row()].retrying = false;
                    emit dataChanged(pos, pos, {CanRetry});
                    setMessage(std::move(error));
                } else {
                    setMessage({});
                    const auto bytes = secret->bytes();
                    QByteArray link{reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())};
                    if (legacy && bytesOf(link).starts_with(folderTag)) {
                        // Only the file name survived. Retain the exact selected node, but never
                        // recreate unknown ancestors above the newly confirmed download directory.
                        const auto begin = link.indexOf(':', static_cast<qsizetype>(folderTag.size()));
                        const auto end = link.indexOf(':', begin + 1);
                        if (begin >= 0 && end > begin) link.replace(begin + 1, end - begin - 1, "0");
                    }
                    appendDownload(path, std::move(link), proxy, pos, rows_[pos.row()].origin == persistence::DownloadOrigin::folder);
                }
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
    emit dataChanged(index(row), index(row), {CanRetry});
    emit queueChanged();
}

void TransferController::retry(int row)
{
    if (shuttingDown_ || row < 0 || row >= rows_.size()) return;
    if (rows_.at(row).state == State::failed || rows_.at(row).state == State::cancelled) {
        restartDownload(row);
        return;
    }
    if (rows_.at(row).state == State::locked) {
        auto task = std::ranges::find(pending_, row, &Job::row);
        if (task != pending_.end() && task->passwordRequired) {
            emit passwordRequested(QString::fromStdString(task->id), rows_.at(row).fileName, false);
            return;
        }
        setState(row, State::waiting);
        startNext();
        emit queueChanged();
    }
}

bool TransferController::canEditSchedule(const Job& job) const
{
    const auto state = rows_.at(job.row).state;
    return !shuttingDown_ && !job.scheduleSaving && job.storage != JobStorage::preparing &&
           (state == State::waiting || state == State::locked);
}

void TransferController::notifySchedule(int row)
{
    emit dataChanged(index(row), index(row), {TransferStatus, TransferDetail, CanRetry, CanSchedule,
                                             QueueHeld, QueuePrioritized});
}

// Worker callbacks carry persistent indices. Only the GUI thread resolves them.
// A negative target means removing a terminal row.
void TransferController::remapRows(int row, int target, int count)
{
    const auto mapped = [row, target, count](int current) {
        if (target < 0) return current >= row + count ? current - count : current;
        if (current == row) return target;
        if (current > row && current <= target) return current - 1;
        if (current < row && current >= target) return current + 1;
        return current;
    };
    decltype(active_) running;
    for (auto& [pos, task] : active_) running.emplace(mapped(pos), std::move(task));
    active_.swap(running);
    for (auto& job : pending_) job.row = mapped(job.row);
}

bool TransferController::moveTransfer(int row, int target)
{
    if (row < 0 || target < 0 || row >= rowCount() || target >= rowCount() ||
        row == target || shuttingDown_) return false;
    const bool pending = std::ranges::find(pending_, row, &Job::row) != pending_.end();
    if (!beginMoveRows({}, row, row, {}, target > row ? target + 1 : target)) return false;
    rows_.move(row, target);
    remapRows(row, target);
    if (pending) std::ranges::sort(pending_, {}, &Job::row);
    endMoveRows();
    if (pending) savePendingOrder();
    return true;
}

void TransferController::savePendingOrder()
{
    orderDeferred_ = std::ranges::any_of(pending_, [](const Job& job) {
        return job.storage == JobStorage::preparing;
    });
    if (orderDeferred_) return;
    std::vector<std::string> ids;
    for (const auto& job : pending_) if (job.storage == JobStorage::vault) ids.push_back(job.id);
    if (ids.size() > 1) {
        ++storageTasks_;
        storagePool_.start(QRunnable::create([this, ids = std::move(ids)] {
            bool saved = false;
            try {
                saved = persistence::TransferStore{historyPath_}.orderDownloads(ids);
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, saved] {
                --storageTasks_;
                if (!saved) setMessage(tr("The new order applies only to this session."));
                emit queueChanged();
                signalIfIdle();
            }, Qt::QueuedConnection);
        }));
    }
    emit queueChanged();
}

bool TransferController::hasFrozen() const
{
    return !shuttingDown_ && std::ranges::any_of(pending_, [](const Job& job) {
        return job.schedule.frozen && !job.scheduleSaving;
    });
}

void TransferController::unfreeze()
{
    if (shuttingDown_) return;
    std::vector<std::string> ids;
    for (auto& job : pending_) {
        if (!job.schedule.frozen || job.scheduleSaving) continue;
        job.scheduleSaving = true;
        ids.push_back(job.id);
    }
    if (ids.empty()) return;
    ++storageTasks_;
    emit queueChanged();
    if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1), {CanSchedule});
    // The single storage worker runs this after all preparations already
    // submitted. Later additions and manual holds must not be released.
    const bool persist = static_cast<bool>(queueLock_);
    storagePool_.start(QRunnable::create([this, ids = std::move(ids), persist]() mutable {
        bool saved = !persist;
        try {
            if (persist) saved = persistence::TransferStore{historyPath_}.unfreezeDownloads(ids);
        } catch (const std::exception&) {
            // Leave all these jobs held if the transaction failed.
        }
        std::ranges::sort(ids);
        QMetaObject::invokeMethod(this, [this, ids = std::move(ids), saved] {
            --storageTasks_;
            for (auto& job : pending_) {
                if (!job.scheduleSaving || !std::ranges::binary_search(ids, job.id)) continue;
                job.scheduleSaving = false;
                if (saved) job.schedule.held = job.schedule.frozen = false;
            }
            if (!saved) setMessage(tr("The queue settings for this download could not be saved."));
            if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1),
                                            {TransferStatus, CanRetry, CanSchedule, QueueHeld});
            startNext();
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    }));
}

void TransferController::setSchedule(int row, bool held, bool prioritized)
{
    const auto job = std::ranges::find(pending_, row, &Job::row);
    if (job == pending_.end() || !canEditSchedule(*job)) return;
    const persistence::DownloadSchedule schedule{held, prioritized, held && job->schedule.frozen};
    if (job->schedule == schedule) {
        return;
    }
    if (job->storage == JobStorage::sessionOnly) {
        job->schedule = schedule;
        notifySchedule(row);
        emit queueChanged();
        startNext();
        return;
    }

    job->scheduleSaving = true;
    const auto id = job->id;
    ++storageTasks_;
    notifySchedule(row);
    emit queueChanged();
    storagePool_.start(QRunnable::create([this, id, schedule] {
        bool saved = false;
        try {
            persistence::TransferStore store{historyPath_};
            saved = store.updateDownloadSchedule(id, schedule);
        } catch (const std::exception&) {
            // The queue retains its previous schedule if the database update fails.
        }
        QMetaObject::invokeMethod(this, [this, id, schedule, saved] {
            --storageTasks_;
            const auto current = std::ranges::find(pending_, id, &Job::id);
            if (current != pending_.end()) {
                current->scheduleSaving = false;
                if (saved) {
                    current->schedule = schedule;
                } else {
                    setMessage(tr("The queue settings for this download could not be saved."));
                }
                notifySchedule(current->row);
            }
            startNext();
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    }));
}

bool TransferController::savingSources() const
{
    return std::ranges::any_of(pending_, [](const Job& job) { return job.storage == JobStorage::preparing; });
}

bool TransferController::unsavedWork() const
{
    return std::ranges::any_of(pending_, [](const Job& job) { return job.storage == JobStorage::sessionOnly; }) ||
           std::ranges::any_of(active_, [](const auto& entry) { return entry.second.volatileSource; });
}

void TransferController::requestShutdown()
{
    shuttingDown_ = true;
    std::vector<persistence::HistoryEntry> cancelled;
    cancelled.reserve(pending_.size());
    std::erase_if(pending_, [this, &cancelled](Job& job) {
        if (job.storage == JobStorage::preparing) {
            return false;
        }
        if (job.storage == JobStorage::sessionOnly) {
            job.link.fill('\0');
            cancelled.push_back(historyEntry(std::move(job.id), std::move(job.fileName), persistence::Outcome::cancelled));
            setState(job.row, State::cancelled);
        }
        return true;
    });
    if (!cancelled.empty()) {
        recordHistory(std::move(cancelled));
    }
    if (!active_.empty()) setMessage(tr("Stopping the active transfer before closing…"));
    for (const auto& [row, task] : active_) {
        if (rows_.at(row).state == State::running) {
            task.progress->preserveOnStop.store(true, std::memory_order_relaxed);
        }
        cancel(row);
    }
    emit queueChanged();
    signalIfIdle();
}

void TransferController::setMessage(QString message, bool linkError)
{
    linkError_ = linkError;
    if (message_ != message) {
        message_ = std::move(message);
        emit messageChanged();
    }
}

void TransferController::setState(int row, State state, QString detail)
{
    auto& item = rows_[row];
    const bool preserveProgress = state == State::waiting ||
        (item.state == State::waiting && state == State::running);
    if (preferences_ && !item.upload && item.state != state)
        preferences_->diagnostics()->download(static_cast<int>(item.origin), static_cast<int>(state),
                                              item.connections, item.requireProxy && !item.directFirst);
    const bool wasFinished = item.finished();
    item.state = state;
    if (state != State::running) { item.proxyCount = 0; item.activeConnections = -1; }
    if (item.finished() != wasFinished && !item.upload && item.canCopy())
        downloadLinks_ += wasFinished ? 1 : -1;
    item.detail = std::move(detail);
    if (!preserveProgress) item.progress = state == State::complete ? 1.0 : -1;
    item.speed = 0;
    item.seconds = -1;
    if (state == State::cancelling) emit throughputChanged();
    emit dataChanged(index(row), index(row), {SlotLimit, ActiveConnections, ProxyCount, TransferStatus, TransferDetail, CanCancel, CanDismiss, Completed, QueueDirection, RetryResult, TransferProgress,
                                             CanRetry, CanSchedule, QueueHeld, QueuePrioritized, Active, Suspended, Rate, Remaining, CanReconnect});
}

QString TransferController::statusText(State state) const
{
    switch (state) {
    case State::waiting: return tr("Queued");
    case State::locked: return tr("Waiting for retry");
    case State::running: return tr("Running");
    case State::cancelling: return tr("Stopping…");
    case State::complete: return tr("Complete");
    case State::cancelled: return tr("Cancelled");
    case State::failed: return tr("Failed");
    }
    return {};
}

void TransferController::prepareDownload(int row, std::string id, QString path, QByteArray link,
                                         persistence::DownloadRoute route, QPersistentModelIndex previous, bool frozen,
                                         std::shared_ptr<InboxBatch> inbox)
{
    ++storageTasks_;
    const bool persist = static_cast<bool>(queueLock_);
    const auto prior = previous.isValid() && !rows_.at(previous.row()).temporarySource
        ? rows_.at(previous.row()).resultId : std::string{};
    auto folder = preferences_ ? std::filesystem::path{preferences_->temporaryFolder().toStdU16String()}
                               : std::filesystem::path{};
    storagePool_.start(QRunnable::create([this, pos = QPersistentModelIndex{index(row)}, id = std::move(id), path = std::move(path),
                                          link = std::move(link), persist, route, previous, prior, frozen, inbox, origin = rows_[row].origin,
                                          depth = rows_[row].folderDepth, directFirst = rows_[row].directFirst, folder = std::move(folder)]() mutable {
        bool stored = false;
        bool duplicate = false;
        std::string resumeId;
        const auto text = bytesOf(link);
        const auto localId = localWorkspace(link, path);
        if (persist) {
            try {
                persistence::TransferStore store{historyPath_};
                duplicate = inbox && store.acceptedDownload(id);
                if (!duplicate && store.prepareDownload(id, std::filesystem::path{path.toStdU16String()}, route,
                                          text.starts_with(PrivateDownloadItem::tag), frozen, folder, prior, origin, directFirst, depth)) {
                    const auto secret = std::as_bytes(std::span<const char>{text.data(), text.size()});
                    try {
                        if (platform::writeCredential(transferCredential(id), secret) == platform::CredentialStatus::success) {
                            const auto recovered = prior.empty() && megacrypter::Checkpoint::hasData(
                                std::filesystem::path{path.toStdU16String()}, localId, folder);
                            resumeId = store.enableResume(id, prior, &folder, recovered ? localId : std::string{});
                            stored = !resumeId.empty();
                        }
                    } catch (const std::exception&) {
                        // A fresh job can recover a sealed preparation. A failed
                        // retry must leave the previous result as its only owner.
                        if (prior.empty()) throw;
                    }
                    if (!stored && store.retireDownload(id)) cleanRetired(store, id);
                }
            } catch (const std::exception&) {
                // Startup retires any uncommitted replacement if storage is still offline.
                stored = false;
            }
        }
        const bool rejected = !stored && (inbox || !prior.empty());
        if (!stored && !rejected) resumeId = localId;
        if (stored || rejected) {
            link.fill('\0');
            link.clear();
        }
        QMetaObject::invokeMethod(this, [this, pos, stored, rejected, previous, inbox, duplicate, link = std::move(link),
                                         resumeId = std::move(resumeId), folder = std::move(folder)]() mutable {
            if (inbox) inbox->acknowledge(stored || duplicate);
            if (rejected) {
                // Never start a second, session-only copy alongside a durable result.
                const int row = pos.row();
                const auto job = std::ranges::find(pending_, row, &Job::row);
                if (pos.isValid() && job != pending_.end()) {
                    beginRemoveRows({}, row, row);
                    pending_.erase(job);
                    rows_.removeAt(row);
                    remapRows(row, -1);
                    endRemoveRows();
                }
                if (previous.isValid()) {
                    rows_[previous.row()].retrying = false;
                    emit dataChanged(previous, previous, {CanRetry});
                    setMessage(tr("Could not save the retry. The original download is still available."));
                }
                --storageTasks_;
                if (orderDeferred_) savePendingOrder();
                startNext();
                emit queueChanged();
                signalIfIdle();
                return;
            }
            if (previous.isValid() && !shuttingDown_) dismissResult(previous.row());
            preparationDone(pos.row(), stored, std::move(link), std::move(resumeId), std::move(folder));
        }, Qt::QueuedConnection);
    }));
}

void TransferController::preparationDone(int row, bool stored, QByteArray link, std::string resumeId,
                                         std::filesystem::path temporaryFolder)
{
    --storageTasks_;
    const auto job = std::ranges::find(pending_, row, &Job::row);
    if (job != pending_.end()) {
        if (stored) rows_[row].temporarySource.reset();
        job->storage = stored ? JobStorage::vault : JobStorage::sessionOnly;
        job->link = std::move(link);
        job->temporaryFolder = std::move(temporaryFolder);
        job->resumeId = std::move(resumeId);
        if (!stored) {
            rows_[row].localRecovery = std::make_shared<persistence::PartialCleanup>(persistence::PartialCleanup{
                job->id, std::filesystem::path{job->path.toStdU16String()}, job->resumeId, job->temporaryFolder});
        }
        if (rows_.at(row).state == State::cancelling || (shuttingDown_ && !stored)) {
            cancel(row);
        } else if (shuttingDown_) {
            pending_.erase(job);
        } else if (!stored && !vaultNoticeShown_) {
            vaultNoticeShown_ = true;
            setMessage(tr("The source could not be saved. After restarting, add the same file with the same destination and temporary folder to resume verified blocks."));
        }
        notifySchedule(row);
    }
    if (orderDeferred_) savePendingOrder();
    startNext();
    emit queueChanged();
    signalIfIdle();
}

bool TransferController::needsAccount(quint64 identity) const
{
    const auto key = LinkAccount::key(identity);
    return std::ranges::any_of(rows_, [&](const Row& row) {
        if (row.upload || row.state == State::complete || row.state == State::failed ||
            row.state == State::cancelled) return false;
        // A restored queue can still be resolving which account a row needs.
        return row.scope.storage.isEmpty() || row.scope.storage == key;
    });
}

bool TransferController::waitingForAccount(quint64 identity) const
{
    return !shuttingDown_ && identity && std::ranges::any_of(pending_, [identity](const Job& job) {
        return job.waitingAccount == identity;
    });
}

void TransferController::resumeAccount(quint64 identity)
{
    if (!identity || shuttingDown_) return;
    bool changed = false;
    for (auto& job : pending_) {
        if (job.waitingAccount == identity && rows_.at(job.row).state == State::locked) {
            job.waitingAccount = 0;
            setState(job.row, State::waiting);
            changed = true;
        }
    }
    if (changed) {
        startNext();
        emit queueChanged();
    }
}

const persistence::DownloadWait* TransferController::serviceWait(int row) const
{
    const auto& item = rows_.at(row);
    if (item.state == State::running) {
        const auto it = active_.find(row);
        if (it == active_.end() || !it->second.progress->sdkWaiting) return nullptr;
    } else if (item.state != State::waiting) return nullptr;
    return waits_.active(item.waitScope(), QDateTime::currentMSecsSinceEpoch(),
                         item.requireProxy && proxyController_ && proxyController_->routingSupported());
}

QString TransferController::waitMessage(const persistence::DownloadWait& wait, const QByteArray& providerApi)
{
    if (!providerApi.isEmpty() && providerApi.toStdString() == wait.scope)
        return QStringLiteral("MegaCrypter / ") + (wait.status == 509 ? tr("Quota reached. Retry at %1.")
            : tr("Too many requests. Retry at %1.")).arg(retryTime(wait.untilMs));
    static const auto publicStorage = DownloadScope::from({}).storage.toStdString();
    if (wait.status == 509 && wait.scope == publicStorage)
        return tr("Direct MEGA download quota reached. Retry at %1.").arg(retryTime(wait.untilMs));
    return (wait.status == 509 ? tr("Quota reached. Retry at %1.") : tr("Too many requests. Retry at %1."))
        .arg(retryTime(wait.untilMs));
}

qint64 TransferController::publicQuotaUntil() const
{
    const auto* wait = waits_.directQuota(QDateTime::currentMSecsSinceEpoch());
    return wait && wait->status == 509 ? wait->untilMs : 0;
}

QString TransferController::publicQuotaTime() const
{
    const auto until = publicQuotaUntil();
    return until ? retryTime(until) : QString{};
}

void TransferController::checkQuotaConnection(quint64 incident, int attempt)
{
    using R = Automation::Recovery;
    if (shuttingDown_ || !preferences_) return;
    if (incident != quotaIncident_ || !publicQuotaUntil()) {
        preferences_->diagnostics()->recovery(R::Stale, incident);
        return;
    }
    // A reconnect command can exit while the tunnel is still coming up.
    // Probe only MEGA over the download route. No external IP lookup.
    int delay = 15000;
    QUrl url(QStringLiteral("https://mega.nz/"));
#ifdef MB2_DESKTOP_TEST
    if (quotaFixture_.host() == QStringLiteral("127.0.0.1")) {
        url = quotaFixture_;
        delay = 50;
    }
#endif
    QTimer::singleShot(delay, this, [this, incident, attempt, url] {
        if (shuttingDown_ || !preferences_) return;
        auto* log = preferences_->diagnostics();
        if (incident != quotaIncident_ || !publicQuotaUntil()) {
            log->recovery(R::Stale, incident);
            return;
        }
        log->recovery(R::Checking, incident, attempt);
        auto* network = new MiscNetwork(this);
        QNetworkRequest request(url);
        request.setTransferTimeout(5000);
        auto* reply = network->downloadHead(request);
        audit::monitor(reply, audit::Service::automation);
        QTimer::singleShot(5000, reply, &QNetworkReply::abort);
        connect(reply, &QNetworkReply::finished, this, [this, network, reply, incident, attempt] {
            network->deleteLater();
            if (shuttingDown_ || !preferences_) return;
            auto* journal = preferences_->diagnostics();
            if (incident != quotaIncident_ || !publicQuotaUntil()) {
                journal->recovery(R::Stale, incident);
                return;
            }
            const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->error() == QNetworkReply::NoError && http >= 200 && http < 400) {
                journal->recovery(R::Reachable, incident, http);
                releaseDirectQuota(true);
            } else {
                journal->recovery(R::Offline, incident, http);
                if (attempt < 3 && http != 429 && http != 509) checkQuotaConnection(incident, attempt + 1);
                else journal->recovery(R::Deferred, incident);
            }
        });
    });
}

void TransferController::retryDirectQuota()
{
    releaseDirectQuota(false);
}

void TransferController::releaseDirectQuota(bool automatic)
{
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (shuttingDown_ || !waits_.directQuota(now)) return;
    const auto incident = quotaIncident_++;
    if (preferences_) preferences_->automation()->cancelDeferredQuota(incident);
    if (preferences_) preferences_->diagnostics()->recovery(
        automatic ? Automation::Recovery::Automatic : Automation::Recovery::Manual, incident);
    waits_.clearDirectQuota();
    for (auto& [row, running] : active_) {
        if (running.routed) running.directRetryMs = now;
    }
    for (auto& job : pending_) job.directAfterMs = std::min(job.directAfterMs, now);
    if (queueLock_) {
        ++storageTasks_;
        storagePool_.start([this, now, incident] {
            bool saved = false;
            try {
                persistence::TransferStore{historyPath_}.retryDirectQuota(DownloadWaits::publicStorage().toStdString(), now);
                saved = true;
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, saved, incident] {
                --storageTasks_;
                if (preferences_) preferences_->diagnostics()->recovery(
                    saved ? Automation::Recovery::Saved : Automation::Recovery::SaveFailed, incident);
                if (!saved) setMessage(tr("The queue settings for this download could not be saved."));
                signalIfIdle();
            }, Qt::QueuedConnection);
        });
    }
    updateWaits();
    startNext();
}

void TransferController::updateWaits()
{
    const int interval = waits_.nextInterval(QDateTime::currentMSecsSinceEpoch());
    if (interval > 0) {
        waitTimer_.start(interval);
    } else {
        waitTimer_.stop();
    }
    emit serviceWaitsChanged();
    // Refresh on a deadline change, never on every progress sample.
    if (rowCount()) emit dataChanged(index(0), index(rowCount() - 1), {TransferStatus, CanReconnect});
}

void TransferController::rememberWait(const QByteArray& key, mega_service::DownloadLimit limit, Job* exhausted, bool providerApi)
{
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool direct = !providerApi && limit.status == 509 && key == DownloadWaits::publicStorage();
    if (direct && !waits_.directQuota(now)) ++quotaIncident_;
    if (preferences_) {
        preferences_->diagnostics()->limits(limit.status, limit.seconds, providerApi);
        if (!providerApi && limit.status == 509) preferences_->automation()->quotaReached(direct ? quotaIncident_ : 0);
    }
    const auto& target = limit.status == 429 && key == DownloadWaits::publicStorage()
        ? DownloadWaits::serviceKey() : key;
    auto wait = waits_.report(target, limit, now);
    if (!wait && exhausted && !key.isEmpty()) {
        // Another file may already have registered a longer wait for this host.
        // Persist this file's route change too, without shortening that deadline.
        if (direct) {
            if (const auto* current = waits_.directQuota(now)) wait = *current;
        }
    }
    if (!wait) return;
    if (exhausted) {
        // The direct leg stays parked across restarts. Authorized proxies
        // can start immediately, without shortening the direct retry deadline.
        const int minutes = preferences_ ? preferences_->directRecheckMinutes() : DesktopPreferences::defaultRecheckMinutes;
        exhausted->directAfterMs = wait->untilMs + 60000LL * minutes;
    }
    updateWaits();
    if (!queueLock_) return;
    ++storageTasks_;
    storagePool_.start([this, entry = *wait, exhaustedId = exhausted ? exhausted->id : std::string{},
                        directAfterMs = exhausted ? exhausted->directAfterMs : 0] {
        bool saved = false;
        try {
            persistence::TransferStore{historyPath_}.rememberWait(entry, exhaustedId, directAfterMs);
            saved = true;
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, saved] {
            --storageTasks_;
            if (!saved) setMessage(tr("The queue settings for this download could not be saved."));
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
}

qint64 TransferController::proxyRetryTime(const Job& job, qint64 now) const
{
    if (job.route != persistence::DownloadRoute::authorizedProxies || !proxyController_ ||
        (job.wouldUseDirect(proxyController_->directFirst(), now) && !waits_.directQuota(now))) return 0;
    const auto until = proxyController_->coolingUntil();
    const auto clock = smartproxy::RoutePolicy::Clock::now();
    if (until <= clock) return 0;
    const qint64 retry = until == smartproxy::RoutePolicy::TimePoint::max() ? std::numeric_limits<qint64>::max()
        : now + std::chrono::ceil<std::chrono::milliseconds>(until - clock).count();
    return proxyController_->directFirst() && job.directAfterMs > now ? std::min(retry, job.directAfterMs) : retry;
}

bool TransferController::dispatchable(const Job& job, qint64 now) const
{
    const auto& row = rows_.at(job.row);
    if (job.schedule.held || row.state != State::waiting || waits_.active(row.waitScope(), now,
        job.route == persistence::DownloadRoute::authorizedProxies && proxyController_ && proxyController_->routingSupported())) return false;
    if (job.route == persistence::DownloadRoute::authorizedProxies && proxyController_ &&
        proxyController_->routingSupported() && proxyController_->catalogBusy() &&
        (!job.wouldUseDirect(proxyController_->directFirst(), now) || waits_.directQuota(now))) return false;
    return !proxyRetryTime(job, now);
}

void TransferController::startNext()
{
    if (shuttingDown_ || suspended_ || activeCount() >= maxConcurrent || pending_.empty() ||
        std::ranges::any_of(pending_, &Job::scheduleSaving)) {
        return;
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    qint64 recheck = 0;
    const auto available = [this, now, &recheck](const Job& job) {
        if (dispatchable(job, now)) return true;
        // The catalog wakes us when its first endpoint recovers. A saved
        // direct-first window can expire sooner, even while all routes cool.
        if (job.directAfterMs > now && (!recheck || job.directAfterMs < recheck) &&
            !job.schedule.held && rows_.at(job.row).state == State::waiting &&
            proxyRetryTime(job, now) == job.directAfterMs) recheck = job.directAfterMs;
        return false;
    };
    auto next = std::ranges::find_if(pending_, [&available](const Job& job) {
        return job.schedule.prioritized && available(job);
    });
    if (next == pending_.end()) {
        next = std::ranges::find_if(pending_, available);
    }
    if (recheck) directTimer_.start(std::chrono::milliseconds{recheck - now});
    if (next == pending_.end() || next->storage == JobStorage::preparing) {
        return;
    }
    ProxyController::CatalogSnapshot routes;
    if (next->route == persistence::DownloadRoute::authorizedProxies) {
        // An existing direct wait also applies to newly queued and restored files.
        // Preserve their direct-first preference for when the wait ends.
        const bool direct = !waits_.directQuota(now) && next->chooseDirect(proxyController_ && proxyController_->directFirst(), now);
        rows_[next->row].directFirst = direct;
        if (!direct && proxyController_) {
            routes = proxyController_->beginRoutedDownload();
        }
        if (!direct && !routes) {
            setState(next->row, State::locked, tr("This download requires an authorized SmartProxy route."));
            QMetaObject::invokeMethod(this, [this] { startNext(); }, Qt::QueuedConnection);
            return;
        }
    }
    auto job = std::move(*next);
    pending_.erase(next);
    auto& task = active_[job.row];
    task.path = job.path;
    task.volatileSource = job.storage == JobStorage::sessionOnly;
    task.routed = static_cast<bool>(routes);
    task.progress = std::make_shared<ActiveProgress>();
    auto options = proxyController_ ? proxyController_->routeOptions() : mega_service::SmartProxyOptions{};
    options.connections = 6; // Initial worker count for direct MegaCrypter requests.
    if (preferences_) options.bandwidth = preferences_->downloadPool();
    options.crypterWorkers = options.connections;
    if (routes) {
        options.trace.delivering = task.progress->delivering = std::make_shared<std::atomic_int>(0);
        options.trace.routeQuota = std::make_shared<std::atomic_bool>(false);
    }
    options.autoSlots = static_cast<bool>(routes);
    options.trace.connections = task.progress->connectionMeter = std::make_shared<std::atomic_int>(0);
    rows_[job.row].connections = 0;
    setState(job.row, State::running);
    if (!progressTimer_.isActive()) progressTimer_.start();
    emit queueChanged();
    QMetaObject::invokeMethod(this, [this] { startNext(); }, Qt::QueuedConnection);

    const QPersistentModelIndex pos{index(job.row)};
    static std::atomic_uint nextTraceId{0};
    task.progress->traceId = ++nextTraceId;
    options.trace.sink = [this, pos, traceId = task.progress->traceId](mega_service::DownloadEvent event) {
        QMetaObject::invokeMethod(this, [this, pos, traceId, event] {
            using Phase = mega_service::DownloadEvent::Phase;
            if (preferences_) preferences_->diagnostics()->network(traceId, event);
            // Retiring a proxy reports the remaining workers, not the global slot grant.
            // A late event from a previous attempt must not update a restarted row.
            if (event.phase != Phase::concurrency || event.count < 0 || !pos.isValid()) return;
            const auto running = active_.find(pos.row());
            if (running != active_.end() && running->second.progress->traceId == traceId &&
                rows_.at(pos.row()).state == State::running && rows_.at(pos.row()).connections != event.count) {
                rows_[pos.row()].connections = event.count;
                emit dataChanged(pos, pos, {SlotLimit});
            }
        }, Qt::QueuedConnection);
    };
    const bool privateNode = rows_.at(job.row).privateNode;
    const auto known = rows_.at(job.row).scope;
    pool_.start(QRunnable::create([this, pos, privateNode, proxySettings = mega_service::detail::snapshot(), job = std::move(job), routes = std::move(routes), options,
                                  scope = known, waits = known.storage.isEmpty() ? waits_ : DownloadWaits{},
                                  stop = task.stop.get_token(), progress = task.progress]() mutable {
        mega_service::detail::TrafficScope proxyScope(mega_service::detail::Traffic::download, proxySettings);
        auto state = State::failed;
        std::int64_t bytes = 0;
        QString detail;
        try {
            platform::Secret saved;
            auto link = bytesOf(job.link);
            if (job.storage == JobStorage::vault) {
                auto result = platform::readCredential(transferCredential(job.id));
                if (result.status != platform::CredentialStatus::success) {
                    auto reason = privateNode ? tr("Could not read the saved private download.") :
                                  result.status == platform::CredentialStatus::notFound ?
                                      tr("The saved link is missing from the credential vault.") :
                                      tr("The credential vault could not return this link.");
                    QMetaObject::invokeMethod(this, [this, pos, job = std::move(job), reason = std::move(reason)]() mutable {
                        const auto row = pos.row();
                        finish(row, State::locked, std::move(reason), std::move(job));
                    }, Qt::QueuedConnection);
                    return;
                }
                saved = std::move(result.secret);
                const auto data = saved.bytes();
                link = {reinterpret_cast<const char*>(data.data()), data.size()};
            }
            // Restore scope lazily. Do not unlock an entire queue just to
            // recover a service timer after restarting the application.
            std::optional<LinkAccount> bound;
            if (link.starts_with(LinkAccount::tag)) {
                bound = LinkAccount::peel(link);
                if (!bound || privateNode)
                    throw std::invalid_argument("Invalid account download");
            }
            const bool deferredName = link.starts_with(DownloadScope::unresolved);
            if (deferredName) {
                link.remove_prefix(DownloadScope::unresolved.size());
                if (!megacrypter::accepts(link)) throw std::invalid_argument("Invalid pending download");
            }
            if (bound && !link.starts_with(folderTag) && !mega_service::isDownloadFileLink(link) &&
                !megacrypter::accepts(link)) throw std::invalid_argument("Invalid account source");
            const bool restored = scope.storage.isEmpty();
            if (restored) {
                scope = DownloadScope::from(link);
                if (bound) scope.storage = LinkAccount::key(bound->identity);
                const auto origin = link.starts_with(folderTag) ? persistence::DownloadOrigin::selection :
                    megacrypter::accepts(link) ? persistence::DownloadOrigin::crypter : persistence::DownloadOrigin::mega;
                QMetaObject::invokeMethod(this, [this, pos, scope, bound, origin] {
                    if (!pos.isValid()) return;
                    auto& row = rows_[pos.row()];
                    row.scope = scope;
                    if (row.origin == persistence::DownloadOrigin::unknown) {
                        row.origin = origin;
                        emit dataChanged(pos, pos, {Origin});
                    }
                    if (bound) {
                        row.downloadAccount = bound->email;
                        emit dataChanged(pos, pos, {TransferDetail});
                    }
                }, Qt::QueuedConnection);
            }
            const auto defer = [&](mega_service::DownloadLimit limit, bool api, bool rotate = false) {
                QMetaObject::invokeMethod(this, [this, pos, scope, limit, api, rotate, traceId = progress->traceId, routed = static_cast<bool>(routes), job = std::move(job)]() mutable {
                    const auto row = pos.row();
                    rows_[row].scope = scope;
                    if (preferences_ && rotate) preferences_->diagnostics()->quotaSwitch(traceId, false);
                    if (limit) {
                        job.noteThrottle(limit, api, rows_[row].connections);
                        const auto exhausted = !routed && job.consumeDirectQuota(limit, api);
                        if (exhausted) {
                            rows_[row].directFirst = false;
                            if (preferences_) preferences_->diagnostics()->quotaSwitch(traceId, true);
                        }
                        // A routed SDK limit without a corresponding data-plane 509
                        // is a service response, not evidence against any endpoint.
                        const auto& key = api ? scope.api : routed ? DownloadWaits::serviceKey() : scope.storage;
                        rememberWait(key, limit, exhausted ? &job : nullptr, api);
                    }
                    finish(row, State::waiting, {}, std::move(job));
                }, Qt::QueuedConnection);
            };
            if (restored) {
                if (waits.active(scope, QDateTime::currentMSecsSinceEpoch(), static_cast<bool>(routes))) {
                    defer({}, false);
                    return;
                }
            }
            const auto path = std::filesystem::path{job.path.toStdU16String()};
            // Older vault-backed entries acquire their first checkpoint on dispatch.
            if (job.storage == JobStorage::vault && job.resumeId.empty()) {
                try { job.resumeId = persistence::TransferStore{historyPath_}.enableResume(job.id); }
                catch (const std::exception&) {}
            }
            if (job.resumeId.empty()) {
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job)]() mutable {
                    finish(pos.row(), State::locked, tr("Could not save download progress. Check local storage and retry."), std::move(job));
                }, Qt::QueuedConnection);
                return;
            }
            mega_service::TransferControl control{&progress->paused, &progress->reconnect, &job.temporaryFolder};
            std::optional<mega_service::detail::SdkResume> resume;
            if (!megacrypter::accepts(link)) {
                resume = mega_service::detail::sdkResume(job.resumeId, stop);
                control.resume = &*resume;
            }
            control.limit = &progress->limit;
            control.slotTrace = &options.trace;
            control.retrySlots = job.retrySlots;
            control.smartQueue = job.route == persistence::DownloadRoute::authorizedProxies;
            progress->sdkOwnsWait.store(!resume && !control.smartQueue && !megacrypter::accepts(link));
            const auto observe = [progress](const mega_service::DownloadProgress& update) { progress->update(update); };
            mega_service::FileResult outcome{mega_service::Status::invalidInput};
            const auto needAccount = [&](quint64 identity, const QString& email) {
                job.waitingAccount = identity;
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job), email]() mutable {
                    const auto identityNeeded = job.waitingAccount;
                    finish(pos.row(), State::locked, tr("Refresh %1 in MegaDoctor to continue.").arg(email), std::move(job));
                    if (waitingForAccount(identityNeeded)) emit accountNeeded(identityNeeded, email);
                }, Qt::QueuedConnection);
            };
            mega_service::PublicLinkGrant accountGrant;
            if (bound) {
                const bool folder = link.starts_with(folderTag) || megacrypter::accepts(link);
                accountGrant = accountDownloads_->publicLink(bound->identity, folder);
                if (!accountGrant.validFor(folder) && !stop.stop_requested()) {
                    needAccount(bound->identity, bound->email);
                    return;
                }
                control.account = &accountGrant;
            }
            if (privateNode || link.starts_with(PrivateDownloadItem::tag)) {
                const auto source = PrivateDownloadItem::decode(link);
                if (!source || !privateNode || routes) {
                    detail = tr("This private download is no longer available.");
                } else {
                    const auto grant = accountDownloads_->authorize(source->node);
                    using Access = mega_service::DriveGrant::State;
                    if (grant.state == Access::disconnected && !stop.stop_requested()) {
                        needAccount(source->node.identity, source->account);
                        return;
                    }
                    if (stop.stop_requested()) outcome = {mega_service::Status::cancelled};
                    else if (grant.state == Access::changed) detail = tr("The source file or folder has changed.");
                    else if (!prepareTreePath(path, source->depth)) outcome = {mega_service::Status::unsafeDestination};
                    else if (grant.state == Access::emptyFolder) {
                        std::error_code error;
                        outcome = {std::filesystem::create_directory(path, error) && !error ?
                                   mega_service::Status::success : mega_service::Status::unsafeDestination};
                    } else {
                        outcome = mega_service::downloadPrivateFile(grant, path, stop, observe,
                            control, options.connections, options.bandwidth);
                    }
                }
            } else if (link.starts_with(folderTag)) {
                outcome = downloadNode(link, path, stop, observe,
                    routes ? std::optional{std::span<const smartproxy::CatalogEntry>{*routes}} : std::nullopt,
                    options, control);
            } else if (megacrypter::accepts(link)) {
                const auto password = job.password ? job.password->bytes() : std::span<const std::byte>{};
                std::function<std::filesystem::path(const std::string&)> chooseName;
                if (!password.empty() || deferredName) {
                    chooseName = [this, pos, &job, stop](const std::string& original) -> std::filesystem::path {
                        QSet<QString> used;
                        const auto directory = QFileInfo(job.path).dir();
                        while (!stop.stop_requested()) {
                            const auto name = safeName(original, used);
                            if (directory.exists(name)) continue;
                            const auto target = directory.filePath(name);
                            // Two pending or protected links may reveal the same
                            // name at once. Reserve it on the owning thread before
                            // starting the data request. Shutdown can stop the wait.
                            auto reply = std::make_shared<std::promise<bool>>();
                            auto ready = reply->get_future();
                            QMetaObject::invokeMethod(this, [this, pos, name, target, reply, stop] {
                                const auto row = pos.row();
                                const auto it = active_.find(row);
                                if (!pos.isValid() || it == active_.end() || stop.stop_requested() ||
                                    (!samePath(it->second.path, target) && destinationInUse(target))) {
                                    reply->set_value(false);
                                    return;
                                }
                                rows_[row].fileName = name;
                                rows_[row].downloadTarget = target;
                                it->second.path = target;
                                reply->set_value(true);
                                emit dataChanged(index(row), index(row), {FileName, Qt::DisplayRole});
                            }, Qt::QueuedConnection);
                            while (ready.wait_for(std::chrono::milliseconds{50}) != std::future_status::ready)
                                if (stop.stop_requested()) return {};
                            if (!ready.get()) continue;
                            job.fileName = name.toStdString();
                            job.path = target;
                            return std::filesystem::path{name.toStdU16String()};
                        }
                        return {};
                    };
                }
                // Decide whether to retain a cancellation when history commits. An application
                // shutdown instead keeps the same queue entry, independent of this preference.
                const std::atomic_bool preserve{true};
                auto mc = megacrypter::download(link, password, path, stop, observe, control,
                    routes ? std::optional{std::span<const smartproxy::CatalogEntry>{*routes}} : std::nullopt,
                    options, chooseName, {job.resumeId, &preserve});
                if (mc.failure != megacrypter::Failure::none)
                    QMetaObject::invokeMethod(this, [this, status = int(mc.failure), code = mc.serviceCode] {
                        if (preferences_) preferences_->diagnostics()->result(status, 0, code);
                    }, Qt::QueuedConnection);
                if (mc.limit && !stop.stop_requested()) {
                    defer(mc.limit, mc.apiLimit);
                    return;
                }
                // Keep the in-memory secret for the same protected job across a timed route wait.
                if (mc.file.status != mega_service::Status::routeCooling) job.password.reset();
                outcome = std::move(mc.file);
                using Failure = megacrypter::Failure;
                switch (mc.failure) {
                case Failure::passwordRequired:
                case Failure::wrongPassword:
                    job.passwordRequired = true;
                    detail = mc.failure == Failure::wrongPassword ? tr("Incorrect MegaCrypter password.") :
                             tr("This MegaCrypter link requires a password.");
                    break;
                case Failure::network: detail = tr("MegaCrypter connection failed."); break;
                case Failure::quota: detail = tr("Transfer quota reached. Retry later."); break;
                case Failure::service: detail = tr("MegaCrypter error %1").arg(mc.serviceCode); break;
                case Failure::invalidReply: detail = tr("Invalid MegaCrypter response."); break;
                case Failure::integrity: detail = tr("The file failed MEGA integrity verification."); break;
                case Failure::write: detail = tr("The file could not be written."); break;
                case Failure::none:
                case Failure::unavailable: break;
                }
                if (mc.retryLocal && outcome.status == mega_service::Status::unsafeDestination)
                    detail = tr("The destination already exists or could not be used safely.");
                if (!stop.stop_requested() && (mc.retryLocal || job.passwordRequired ||
                                               mc.failure == Failure::network || mc.failure == Failure::quota)) {
                    QMetaObject::invokeMethod(this, [this, pos, job = std::move(job), reason = detail,
                        incorrect = mc.failure == Failure::wrongPassword]() mutable {
                        const auto row = pos.row();
                        const auto id = QString::fromStdString(job.id);
                        const bool ask = job.passwordRequired && rows_.at(row).state != State::cancelling;
                        finish(row, State::locked, reason, std::move(job));
                        if (ask && !shuttingDown_) emit passwordRequested(id, rows_.at(row).fileName, incorrect);
                    }, Qt::QueuedConnection);
                    return;
                }
            } else outcome = routes ? mega_service::downloadPublicFileViaSmartProxy(
                                              appKey_, link, path, *routes, stop, std::chrono::hours{24}, observe, control, options) :
                                          mega_service::downloadPublicFile(
                                              appKey_, link, path, stop, std::chrono::hours{24}, observe, control,
                                              options.connections, options.bandwidth);
            using mega_service::Status;
            if (outcome.status != Status::success && outcome.status != Status::cancelled)
                QMetaObject::invokeMethod(this, [this, status = int(outcome.status), code = outcome.sdkError] {
                    if (preferences_) preferences_->diagnostics()->result(status, code);
                }, Qt::QueuedConnection);
            if (bound && outcome.status == Status::sdkError && !stop.stop_requested() &&
                mega_service::downloadSessionExpired(outcome.sdkError)) {
                needAccount(bound->identity, bound->email);
                return;
            }
            if (resume && outcome.status != Status::success && !stop.stop_requested() && resume->writeFailed()) {
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job)]() mutable {
                    finish(pos.row(), State::locked, tr("Could not save download progress. Check local storage and retry."), std::move(job));
                }, Qt::QueuedConnection);
                return;
            }
            if ((resume || control.smartQueue) && outcome.status != Status::success && !stop.stop_requested()) {
                if (const auto limit = progress->limit.get()) {
                    const bool rotate = limit.status == 509 && options.trace.routeQuota && options.trace.routeQuota->load();
                    defer(rotate ? mega_service::DownloadLimit{} : limit, false, rotate);
                    return;
                }
            }
            switch (outcome.status) {
            case Status::success:
                state = State::complete;
                bytes = outcome.bytes;
                detail = QLocale{}.formattedDataSize(outcome.bytes);
                break;
            case Status::cancelled:
                state = State::cancelled;
                break;
            case Status::invalidInput:
                if (detail.isEmpty()) detail = tr("Invalid public file link.");
                break;
            case Status::timedOut:
                detail = tr("The transfer timed out.");
                break;
            case Status::unsafeDestination:
                detail = tr("The destination already exists or could not be used safely.");
                break;
            case Status::temporaryUnavailable:
                detail = tr("Temporary folder unavailable. Check %1 and retry.")
                    .arg(QDir::toNativeSeparators(job.temporaryFolder.empty() ? QFileInfo(QString::fromStdU16String(path.u16string())).absolutePath() :
                        QString::fromStdU16String(job.temporaryFolder.u16string())));
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job), reason = std::move(detail)]() mutable {
                    finish(pos.row(), State::locked, std::move(reason), std::move(job));
                }, Qt::QueuedConnection);
                return;
            case Status::routeCooling:
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job)]() mutable {
                    // finish refreshes the shared route deadlines before scheduling again.
                    finish(pos.row(), State::waiting, {}, std::move(job));
                }, Qt::QueuedConnection);
                return;
            case Status::routeUnavailable:
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job)]() mutable {
                    const auto row = pos.row();
                    finish(row, State::locked, tr("No eligible SmartProxy route or proxy credential is available."),
                           std::move(job));
                }, Qt::QueuedConnection);
                return;
            case Status::sdkError:
                if (detail.isEmpty()) detail = tr("MEGA error %1").arg(outcome.sdkError);
                break;
            }
            // Preserve a completed stage if publication races another writer,
            // including repeated retries while the destination is occupied.
            if (resume && state == State::failed && !stop.stop_requested() &&
                mega_service::detail::canRetrySdkDownload(outcome, path, job.resumeId, job.temporaryFolder)) {
                QMetaObject::invokeMethod(this, [this, pos, job = std::move(job), reason = std::move(detail)]() mutable {
                    finish(pos.row(), State::locked, std::move(reason), std::move(job));
                }, Qt::QueuedConnection);
                return;
            }
        } catch (const std::exception&) {
            detail = tr("The transfer could not be started or saved.");
        }
        job.link.fill('\0');
        if (job.storage == JobStorage::vault && state != State::complete && stop.stop_requested() &&
            progress->preserveOnStop.load(std::memory_order_relaxed)) {
            QMetaObject::invokeMethod(this, [this, pos] {
                finish(pos.row(), State::waiting, {});
            }, Qt::QueuedConnection);
            return;
        }
        const auto terminalOutcome = state == State::complete ? persistence::Outcome::completed :
                                     state == State::cancelled ? persistence::Outcome::cancelled : persistence::Outcome::failed;
        if (state != State::complete) bytes = std::max<std::int64_t>(0, progress->sample()[1]);
        auto entry = historyEntry(std::move(job.id), std::move(job.fileName), terminalOutcome, bytes);
        QMetaObject::invokeMethod(this, [this, pos, state, detail = std::move(detail), entry = std::move(entry)]() mutable {
            recordHistory({std::move(entry)});
            finish(pos.row(), state, std::move(detail));
        }, Qt::QueuedConnection);
    }));
}

QString TransferController::downloadActivity() const
{
    QStringList operations;
    for (const auto& [id, task] : active_) {
        if (suspended_ || task.manuallyPaused || id < 0 || id >= rowCount()) continue;
        const auto& row = rows_.at(id);
        const auto operation = row.proxyCount > 0 ? QStringLiteral("SmartProxy") :
            data(index(id), TransferStatus).toString();
        if (!operation.isEmpty() && !operations.contains(operation)) operations.append(operation);
    }
    return operations.join(QStringLiteral(" / "));
}

QStringList TransferController::folderContents(const QString& root) const
{
    QStringList names;
    if (root.isEmpty()) return names;
    const QDir folder(root);
    for (const auto& row : rows_) {
        if (row.folderRoot != root || row.upload || row.state == State::complete ||
            row.state == State::cancelled || row.state == State::failed) continue;
        names.append(folder.relativeFilePath(row.downloadTarget));
    }
    return names;
}

int TransferController::folderFiles(const QString& root) const
{
    if (root.isEmpty()) return 0;
    int count = 0;
    for (const auto& job : pending_) if (rows_.at(job.row).folderRoot == root) ++count;
    for (const auto& [row, task] : active_) if (rows_.at(row).folderRoot == root) ++count;
    return count;
}

QString TransferController::folderSpeed(const QString& root) const
{
    qint64 rate = 0;
    for (const auto& [id, task] : active_) {
        const auto& row = rows_.at(id);
        if (row.folderRoot == root && !task.progress->paused.load()) rate += row.speed;
    }
    return speedText(rate);
}

QString TransferController::downloadSpeed() const
{
    qint64 rate = 0;
    for (const auto& [i, task] : active_) {
        if (!task.progress->paused.load()) rate += rows_.at(i).speed;
    }
    return QLocale{}.formattedDataSize(rate) + QStringLiteral("/s");
}

bool TransferController::canReconnect(int row) const
{
    const auto it = active_.find(row);
    if (it == active_.end() || shuttingDown_ || rows_.at(row).state != State::running) return false;
    const auto& progress = *it->second.progress;
    // The service notice arrives before the scheduler records its retry time.
    // Use the same gate for manual, group and automatic reconnection.
    if (progress.paused.load() || progress.limit.get() || !progress.reconnect.active() || serviceWait(row))
        return false;
    const auto sample = progress.sample();
    return sample[1] <= 0 || sample[0] < sample[1];
}

int TransferController::reconnectableCount() const
{
    return static_cast<int>(std::ranges::count_if(active_, [this](const auto& task) {
        return canReconnect(task.first);
    }));
}

bool TransferController::reconnectDownload(int row)
{
    if (!canReconnect(row)) return false;
    auto& progress = *active_.at(row).progress;
    if (!progress.reconnect.request()) return false;
    progress.lastAttempt.reset();
    return true;
}

int TransferController::reconnectActiveDownloads()
{
    int requested = 0;
    for (const auto& task : active_)
        if (reconnectDownload(task.first)) ++requested;
    return requested;
}

void TransferController::pause(int row, bool paused)
{
    const auto it = active_.find(row);
    if (it == active_.end() || shuttingDown_) return;
    it->second.manuallyPaused = paused;
    it->second.progress->lastActivity.reset();
    it->second.progress->paused.store(paused || suspended_);
    it->second.progress->reset(it->second.progress->reconnect.payload());
    it->second.progress->displayed[2] = 0;
    rows_[row].speed = 0;
    rows_[row].seconds = -1;
    emit dataChanged(index(row), index(row), {TransferStatus, Suspended, Rate, Remaining, CanReconnect});
    emit throughputChanged();
    emit queueChanged();
}

void TransferController::suspendAll(bool paused)
{
    if (shuttingDown_ || suspended_ == paused) return;
    suspended_ = paused;
    for (const auto& [row, task] : active_) {
        task.progress->lastActivity.reset();
        task.progress->paused.store(paused || task.manuallyPaused);
        task.progress->reset(task.progress->reconnect.payload());
        task.progress->displayed[2] = 0;
        rows_[row].speed = 0;
        rows_[row].seconds = -1;
        emit dataChanged(index(row), index(row), {TransferStatus, Suspended, Rate, Remaining, CanReconnect});
    }
    emit throughputChanged();
    emit queueChanged();
    if (!paused) startNext();
}

void TransferController::refreshActiveProgress()
{
    sampleActiveProgress(ActiveProgress::Clock::now());
}

void TransferController::sampleActiveProgress(ActiveProgress::Clock::time_point now)
{
    const bool recover = !preferences_ || preferences_->recoverDownloads();
    const auto interval = std::chrono::minutes{preferences_ ? preferences_->downloadIdleMinutes() : 10};
    bool changed = false;
    const QLocale locale;
    for (const auto& [id, task] : active_) {
        auto& current = *task.progress;
        // Session-only SDK transfers retain their live API and temporary
        // bytes. Propagate their wait to the rest of the queue as well.
        if (current.sdkOwnsWait.load()) {
            if (auto limit = current.limit.take()) {
                current.sdkWaiting = true;
                rememberWait(rows_.at(id).scope.storage, limit, nullptr, false);
                notifySchedule(id);
            }
            if (current.sdkWaiting && !serviceWait(id)) current.sdkWaiting = false;
        }
        // A slot can stall before the first byte, with no progress callback.
        const bool available = canReconnect(id);
        if (available != current.reconnectDisplayed) {
            current.reconnectDisplayed = available;
            emit dataChanged(index(id), index(id), {CanReconnect});
            changed = true;
        }
        auto sample = current.sample();
        const auto pulse = current.reconnect.activity();
        if (!available) {
            current.lastActivity.reset();
            current.lastAttempt.reset();
        } else {
            // The SDK drops uncommitted bytes when a channel times out.
            // A rollback is not activity. Count new data from the new offset.
            const bool advanced = sample[0] > current.lastBytes;
            current.lastBytes = sample[0];
            if (!current.lastActivity || advanced || current.activity != pulse) {
                current.activity = pulse;
                current.lastActivity = now;
                current.lastAttempt = now;
            }
            if (!recover) current.lastAttempt.reset();
            else if (!current.lastAttempt) current.lastAttempt = now;
            else if (now - *current.lastAttempt >= interval && current.reconnect.request()) {
                current.lastAttempt = now;
                if (preferences_) preferences_->diagnostics()->reconnect(current.traceId, static_cast<int>(interval.count()));
            }
        }
        // MegaCrypter can take seconds to fill a 1 MiB chunk. Measure incoming
        // bytes between writes without ever advancing the verified file offset.
        sample[2] = current.display(now, sample, current.paused.load() || current.sdkWaiting || current.limit.get(),
                                    current.reconnect.payload());
        const int connected = current.connectionMeter ? current.connectionMeter->load() : -1;
        if (rows_[id].activeConnections != connected && rows_[id].state == State::running) {
            rows_[id].activeConnections = connected;
            emit dataChanged(index(id), index(id), {ActiveConnections});
        }
        const int delivering = current.delivering && !current.paused.load() && !current.sdkWaiting && !current.limit.get()
            ? std::max(0, current.delivering->load(std::memory_order_relaxed)) : 0;
        if (rows_[id].proxyCount != delivering && rows_[id].state == State::running) {
            changed = true;
            rows_[id].proxyCount = delivering;
            emit dataChanged(index(id), index(id), {ProxyCount});
        }
        if (sample[0] < 0 || sample == current.displayed || rows_.at(id).state != State::running) continue;
        const bool samePosition = current.displayed[0] == sample[0] && current.displayed[1] == sample[1];
        current.displayed = sample;
        const auto [received, total, rate] = sample;
        auto& row = rows_[id];
        row.speed = std::max<qint64>(0, rate);
        row.seconds = total > received && rate > 0 ? (total - received) / rate : -1;
        if (samePosition) {
            changed = true;
            emit dataChanged(index(id), index(id), {Rate, Remaining});
            continue;
        }
        if (total > 0) {
            const auto transferred = std::min(received, total);
            row.progress = static_cast<double>(transferred) / static_cast<double>(total);
            row.totalBytes = total;
            row.detail = locale.formattedDataSize(transferred);
        } else {
            row.detail = locale.formattedDataSize(received);
        }
        changed = true;
        emit dataChanged(index(id), index(id), {TransferSize, TransferDetail, TransferProgress, Rate, Remaining});
    }
    if (changed) emit throughputChanged();
}

void TransferController::finish(int row, State state, QString detail, std::optional<Job> blocked)
{
    const auto task = active_.find(row);
    if (task == active_.end()) return;
    const bool preserve = task->second.progress->preserveOnStop.load();
    const bool routed = task->second.routed;
    if (state == State::complete)
        waits_.succeeded(rows_.at(row).scope, QDateTime::currentMSecsSinceEpoch());
    if (blocked && state == State::waiting && task->second.manuallyPaused)
        blocked->schedule.held = true;
    if (blocked && task->second.directRetryMs)
        blocked->directAfterMs = std::min(blocked->directAfterMs, task->second.directRetryMs);
    active_.erase(task);
    if (active_.empty()) progressTimer_.stop();
    emit throughputChanged();
    if (routed && proxyController_) {
        proxyController_->endRoutedDownload();
    }
    if (blocked) {
        if ((rows_.at(row).state == State::cancelling && !preserve) ||
            (shuttingDown_ && blocked->storage == JobStorage::sessionOnly)) {
            blocked->link.fill('\0');
            recordHistory({historyEntry(std::move(blocked->id), std::move(blocked->fileName), persistence::Outcome::cancelled)});
            state = State::cancelled;
            detail.clear();
        } else if (!shuttingDown_) {
            blocked->row = row;
            const auto position = std::ranges::lower_bound(pending_, row, std::less{}, &Job::row);
            pending_.insert(position, std::move(*blocked));
        }
    }
    setState(row, state, std::move(detail));
    startNext();
    emit queueChanged();
    signalIfIdle();
}

// Even if History is still unavailable on the next launch, an ended
// download belongs to History. Never put it back in the dispatch list.
static void restoreDeferredResults(std::vector<persistence::HistoryEntry> deferred,
                                   std::vector<persistence::QueuedDownload>& downloads,
                                   persistence::HistoryPage& history)
{
    std::map<std::string_view, persistence::HistoryEntry*> byId;
    for (auto& entry : deferred) byId.emplace(entry.transferId, &entry);
    std::erase_if(downloads, [&](const auto& job) {
        const auto it = byId.find(job.transferId);
        if (it == byId.end()) return false;
        auto& entry = *it->second;
        entry.origin = job.origin;
        entry.visibleTarget = persistence::DownloadTarget{job.destination, job.route, job.privateNode};
        return true;
    });
    for (auto& entry : deferred) {
        if (!entry.visibleTarget) continue;
        entry.retryableDownload = entry.hasLink && entry.outcome != persistence::Outcome::completed;
        history.entries.push_back(std::move(entry));
    }
    std::ranges::stable_sort(history.entries, std::greater{}, &persistence::HistoryEntry::finishedAt);
}

void TransferController::restoreHistory()
{
    ++storageTasks_;
    storagePool_.start(QRunnable::create([this] {
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        persistence::HistoryPage history;
        std::vector<persistence::HistoryEntry> visible;
        UploadRetries retries;
        std::vector<persistence::QueuedDownload> downloads;
        std::vector<persistence::DownloadWait> waits;
        std::shared_ptr<QLockFile> lock;
        bool success = false;
        bool ownedByAnother = false;
        bool deferredResults = false;
        try {
            std::filesystem::create_directories(historyPath_.parent_path());
            auto candidate = std::make_shared<QLockFile>(QString::fromStdU16String(historyPath_.u16string()) + QStringLiteral(".lock"));
            candidate->setStaleLockTime(0);
            if (candidate->tryLock()) {
                persistence::TransferStore store{historyPath_};
                auto deferred = store.recoverDownloadResults();
                purgeDismissedLinks(store);
                history = store.historyPage(historyPageSize);
                visible = store.visibleResults(persistence::Direction::upload);
                downloads = recoverDownloads(store);
                if (!deferred.empty()) {
                    deferredResults = true;
                    restoreDeferredResults(std::move(deferred), downloads, history);
                }
                identifyOrigins(history.entries);
                retries = UploadRetries::load(store);
                try {
                    store.retireLegacyDetails([](std::string_view key) {
                        const auto status = platform::eraseCredential({platform::CredentialKind::legacyUploadDetails, std::string(key)});
                        return status == platform::CredentialStatus::success || status == platform::CredentialStatus::notFound;
                    });
                } catch (const std::exception&) {
                    // Cleanup can be retried on the next launch without blocking queue recovery.
                }
                for (const auto& entry : visible) {
                    const auto it = retries.records.find(entry.transferId);
                    if (it != retries.records.end() && video::uploadName(it->second->file).toStdString() != entry.fileName) {
                        retries.records.erase(it);
                        retries.complete = false;
                    }
                }
                // Earlier versions kept some cancelled video reports only in the encrypted retry.
                const auto restoreLabels = [&](auto& entries) {
                    for (auto& entry : entries) {
                        if (!entry.uploadTarget || !entry.uploadTarget->videoLabels.empty() ||
                            entry.outcome == persistence::Outcome::completed) continue;
                        const auto it = retries.records.find(entry.transferId);
                        if (it == retries.records.end() || !it->second->file.video ||
                            LinkAccount::key(it->second->identity).toStdString() != entry.uploadTarget->ownerKey ||
                            video::uploadName(it->second->file).toStdString() != entry.fileName) continue;
                        entry.uploadTarget->videoLabels = it->second->file.video->labels;
                    }
                };
                restoreLabels(visible);
                restoreLabels(history.entries);
                waits = store.loadWaits(QDateTime::currentMSecsSinceEpoch());
                lock = std::move(candidate);
                success = true;
            } else {
                ownedByAnother = candidate->error() == QLockFile::LockFailedError;
            }
        } catch (const std::exception&) {
            success = false;
        }
        QMetaObject::invokeMethod(this, [this, history = std::move(history), visible = std::move(visible), downloads = std::move(downloads),
                                        lock = std::move(lock), success, ownedByAnother, retries = std::move(retries),
                                        waits = std::move(waits), deferredResults]() mutable {
            if (deferredResults) {
                historyMessage_ = tr("Some recent transfers could not be saved to history.");
                emit historyMessageChanged();
            }
            waits_.restore(waits);
            if (publicQuotaUntil() && preferences_)
                preferences_->diagnostics()->recovery(Automation::Recovery::Restored, ++quotaIncident_);
            if (!waits.empty()) updateWaits();
            restorationDone(std::move(history), std::move(visible), std::move(downloads), std::move(lock), success, ownedByAnother, std::move(retries));
        }, Qt::QueuedConnection);
    }));
}

void TransferController::restoreDownloadRetries(const std::vector<persistence::HistoryEntry>& entries)
{
    if (shuttingDown_) return;
    const auto count = static_cast<int>(std::ranges::count(entries, true, &persistence::HistoryEntry::retryableDownload));
    if (!count) return;
    beginInsertRows({}, rowCount(), rowCount() + count - 1);
    for (const auto& item : entries) {
        if (!item.retryableDownload) continue;
        const auto state = item.outcome == persistence::Outcome::cancelled ? State::cancelled : State::failed;
        rows_.append(Row{QString::fromStdString(item.fileName), state, {}});
        auto& row = rows_.back();
        row.resultId = row.linkId = item.transferId;
        row.origin = item.origin;
        row.removingHistory = clearingHistory_;
        if (item.visibleTarget) {
            row.downloadTarget = QString::fromStdU16String(item.visibleTarget->destination.u16string());
            row.privateNode = item.visibleTarget->privateNode;
            row.requireProxy = item.visibleTarget->route == persistence::DownloadRoute::authorizedProxies;
        }
    }
    endInsertRows();
}

void TransferController::restorationDone(persistence::HistoryPage history,
                                         std::vector<persistence::HistoryEntry> visible,
                                         std::vector<persistence::QueuedDownload> downloads,
                                         std::shared_ptr<QLockFile> lock, bool success, bool ownedByAnother, UploadRetries retries)
{
    --storageTasks_;
    queueLock_ = std::move(lock);
    queueInitialized_ = true;
    ownedByAnother_ = ownedByAnother;
    if (!success) {
        historyMessage_ = tr("Transfer history could not be opened.");
        emit historyMessageChanged();
        if (ownedByAnother_) {
            setMessage(tr("Another MegaBasterd2 window has this transfer queue open."));
        }
    } else if (!retries.complete) {
        historyMessage_ = UploadQueue::tr("The upload list could not be restored. Your saved data has been preserved.");
        emit historyMessageChanged();
    }
    if (!shuttingDown_) {
        for (auto& job : downloads) {
            const auto row = rowCount();
            const auto fileName = QString::fromStdU16String(job.destination.filename().u16string());
            const auto state = job.state == persistence::QueueState::ready ? State::waiting : State::locked;
            pending_.push_back(Job{row, {}, QString::fromStdU16String(job.destination.u16string()),
                                   std::move(job.transferId), fileName.toStdString(), JobStorage::vault,
                                   job.route, job.schedule});
            pending_.back().resumeId = std::move(job.resumeId);
            pending_.back().temporaryFolder = std::move(job.temporaryFolder);
            pending_.back().directFirst = job.directFirst;
            pending_.back().directAfterMs = job.directAfterMs;
            beginInsertRows({}, row, row);
            rows_.append(Row{fileName, state, {}});
            rows_.back().resultId = rows_.back().linkId = pending_.back().id;
            rows_.back().privateNode = job.privateNode;
            rows_.back().origin = job.origin;
            rows_.back().downloadTarget = pending_.back().path;
            rows_.back().groupFolder(job.folderDepth);
            rows_.back().requireProxy = job.route == persistence::DownloadRoute::authorizedProxies;
            rows_.back().directFirst = job.directFirst;
            endInsertRows();
        }
        restoreDownloadRetries(history.entries);
        if (!visible.empty()) {
            beginInsertRows({}, rowCount(), rowCount() + static_cast<int>(visible.size()) - 1);
            for (const auto& item : visible) {
                const auto state = item.outcome == persistence::Outcome::completed ? State::complete :
                                   item.outcome == persistence::Outcome::cancelled ? State::cancelled : State::failed;
                rows_.append(Row{QString::fromStdString(item.fileName), state,
                    state == State::complete ? QLocale{}.formattedDataSize(item.bytes) : QString{},
                    state == State::complete ? 1.0 : -1.0});
                rows_.back().upload = true;
                rows_.back().historyRemoved = item.historyRemoved;
                rows_.back().uploadDestination = destinationInfo(item);
                rows_.back().origin = item.origin;
                if (state == State::complete) {
                    UploadSummary summary;
                    summary.bytes = item.bytes;
                    rows_.back().summary = std::make_shared<const UploadSummary>(std::move(summary));
                }
                if (rows_.back().upload && state != State::complete) {
                    const auto retry = retries.records.find(item.transferId);
                    if (retry != retries.records.end()) rows_.back().retryUpload = std::move(retry->second);
                    else if (item.hasUploadRetry) {
                        auto& detail = rows_.back().detail;
                        if (!detail.isEmpty()) detail += QStringLiteral(" / ");
                        detail += tr("Could not restore the retry details.");
                    }
                }
                rows_.back().resultId = item.transferId;
            }
            endInsertRows();
        }
    }
    // Retry fields must be available on the first history binding.
    history_.restore(std::move(history));
    if (!shuttingDown_) startNext();
    emit queueChanged();
    signalIfIdle();
}

QString TransferController::speedText(qint64 rate) const
{
    return QLocale{}.formattedDataSize(rate) + QStringLiteral("/s");
}

int TransferController::sourceRow(int row, int filter) const
{
    if (!filter) return row;
    const auto& proxy = filter == 1 ? downloadRows_ : uploadRows_;
    return proxy.mapToSource(proxy.index(row, 0)).row();
}

void TransferController::recordUpload(QString name, qint64 bytes, bool complete, bool cancelled, int connections,
                                      QString detail, UploadLink link, UploadRecord retry, UploadSummary summary,
                                      std::shared_ptr<UploadCommit> handoff)
{
    const auto state = complete ? State::complete : cancelled ? State::cancelled : State::failed;
    const auto outcome = complete ? persistence::Outcome::completed :
                        cancelled ? persistence::Outcome::cancelled : persistence::Outcome::failed;
    if (preferences_) preferences_->diagnostics()->upload(complete, cancelled, connections, bool(link.url));
    const auto id = handoff ? handoff->id : QUuid::createUuid().toRfc4122().toHex();
    auto entry = historyEntry(id.toStdString(), name.toStdString(), outcome, std::max<qint64>(0, bytes));
    if (!complete && summary.bytes > 0) entry.bytes = summary.bytes;
    entry.direction = persistence::Direction::upload;
    if (summary.folder || (retry && !retry->file.tree.empty())) entry.origin = persistence::DownloadOrigin::folder;
    if (!summary.video && retry) summary.video = retry->file.video;
    const auto identity = summary.identity ? summary.identity : link.identity;
    if (identity || !summary.account.isEmpty()) {
        entry.uploadTarget = persistence::UploadTarget{
            identity ? LinkAccount::key(identity).toStdString() : std::string{},
            complete ? summary.handle.toStdString() : std::string{}, summary.account.toStdString(),
            summary.video && !summary.folder ? summary.video->labels : std::string{}};
    }
    const auto row = rowCount();
    beginInsertRows({}, row, row);
    rows_.append(Row{name, state, complete && detail.isEmpty() ? QLocale{}.formattedDataSize(entry.bytes) : std::move(detail),
                     complete ? 1.0 : -1.0});
    rows_.back().resultId = entry.transferId;
    rows_.back().upload = true;
    rows_.back().uploadDestination = destinationInfo(entry);
    if (complete) summary.bytes = entry.bytes;
    rows_.back().summary = std::make_shared<const UploadSummary>(std::move(summary));
    if (complete) rows_.back().shared = std::move(link);
    else rows_.back().retryUpload = std::move(retry);
    rows_.back().connections = connections;
    const auto manifest = rows_.back().retryUpload;
    endInsertRows();
    recordHistory({std::move(entry)}, manifest, std::move(handoff));
    emit queueChanged();
}

QString TransferController::retryUploadId(int row) const
{
    return row >= 0 && row < rowCount() && rows_.at(row).retryUpload
        ? QString::fromStdString(rows_.at(row).resultId) : QString{};
}

UploadRecord TransferController::retryUploadRecord(const QString& id) const
{
    if (shuttingDown_ || id.isEmpty()) return {};
    const int row = resultRow(id.toStdString());
    return row >= 0 ? rows_.at(row).retryUpload : UploadRecord{};
}

void TransferController::removeRetriedUpload(const QString& id)
{
    const int row = resultRow(id.toStdString());
    if (row >= 0 && rows_.at(row).retryUpload) dismissResult(row);
}

void TransferController::openDownloadFolder(int row)
{
    if (shuttingDown_ || row < 0 || row >= rowCount() || rows_.at(row).upload) return;
    const auto pos = QPersistentModelIndex{index(row)};
    openDestination(pos, pos.data(DownloadDirectory).toString());
}

void TransferController::openHistoryFolder(int row)
{
    const auto pos = QPersistentModelIndex{history_.index(row)};
    openDestination(pos, pos.data(DownloadDirectory).toString());
}

void TransferController::openDestination(const QPersistentModelIndex& pos, const QString& path)
{
    if (shuttingDown_ || !pos.isValid() || path.isEmpty()) return;
    ++storageTasks_;
    storagePool_.start([this, pos, path] {
        const QFileInfo directory{path};
        QUrl url;
        if (directory.isAbsolute() && directory.isDir()) {
            auto folder = directory.absoluteFilePath();
            if (!folder.endsWith('/')) folder += '/';
            url = QUrl::fromLocalFile(folder);
        }
        QMetaObject::invokeMethod(this, [this, pos, url] {
            --storageTasks_;
            if (pos.isValid() && !shuttingDown_) {
                const bool opened = url.isLocalFile() && QDesktopServices::openUrl(url);
                const auto error = QCoreApplication::translate("mb2::desktop::AccountController", "The destination folder is unavailable.");
                if (pos.model() == &history_) {
                    historyMessage_ = opened ? QString{} : error;
                    emit historyMessageChanged();
                } else if (!opened) setMessage(error);
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
    emit queueChanged();
}

bool TransferController::canDeleteUpload(const QString& id, const QByteArray& owner, const QString& node) const
{
    const auto key = id.toStdString();
    const auto row = history_.rowForId(key);
    if (shuttingDown_ || clearingHistory_ || pendingHistoryRemovals_.contains(key) ||
        row < 0 || owner.size() != 32 || node.size() != 8) return false;
    const auto& item = history_.history_[row];
    return item.direction == persistence::Direction::upload && item.outcome == persistence::Outcome::completed &&
        item.uploadTarget && !item.uploadTarget->deletedFromMega &&
        item.uploadTarget->ownerKey == owner.toStdString() && item.uploadTarget->node == node.toStdString();
}

void TransferController::markUploadDeleted(const QString& id, const QByteArray& owner, const QString& node)
{
    const auto key = id.toStdString();
    const auto row = history_.rowForId(key);
    if (row >= 0) {
        auto& target = history_.history_[row].uploadTarget;
        if (target && target->ownerKey == owner.toStdString() && target->node == node.toStdString())
            target->deletedFromMega = true;
    }
    const auto pos = resultRow(key);
    if (pos >= 0) {
        rows_[pos].uploadDestination.insert("deletedFromMega", true);
        emit dataChanged(index(pos), index(pos), {UploadDestination, CanCopy});
    }
    history_.refreshResult(key);
    ++storageTasks_;
    storagePool_.start([this, key, owner, node] {
        bool saved = false;
        try {
            persistence::TransferStore store{historyPath_};
            saved = store.markUploadDeleted(key, owner.toStdString(), node.toStdString());
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, saved, key] {
            --storageTasks_;
            if (!saved && history_.rowForId(key) >= 0) {
                historyMessage_ = tr("Transfer history could not be opened.");
                emit historyMessageChanged();
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
    emit queueChanged();
}

void TransferController::copyResultEmail(const QString& address)
{
    if (validAccountEmail(address)) AppClipboard::copy(address);
}

void TransferController::copyResultVideo(const QString& resultId) const
{
    if (resultId.isEmpty()) return;
    const int row = resultRow(resultId.toStdString());
    if (row < 0 || !rows_.at(row).upload || !rows_.at(row).summary) return;
    const auto text = video::reportText(rows_.at(row).summary->video);
    if (!text.isEmpty()) AppClipboard::copy(text);
}

bool TransferController::copyResultLink(const QString& resultId)
{
    if (resultId.isEmpty()) return false;
    const int row = resultRow(resultId.toStdString());
    if (row < 0) return false;
    const auto& item = rows_.at(row);
    if (!item.upload || !item.shared.url || item.state != State::complete) return false;
    copyUploaded(row);
    return true;
}

void TransferController::copyOriginal(int row)
{
    if (row < 0 || row >= rowCount()) return;
    if (rows_[row].upload) copyUploaded(row);
    else copySources(row);
}

void TransferController::invalidateUploadLinks(quint64 identity, const QList<quint64>& nodes)
{
    const QSet<quint64> affected(nodes.begin(), nodes.end());
    const auto previous = uploadLinks_;
    for (int i = 0; i < rowCount(); ++i) {
        auto& link = rows_[i].shared;
        if (!link.url || link.identity != identity || (!affected.empty() && !affected.contains(link.node))) continue;
        countLinks(i, i, -1);
        link = {};
        emit dataChanged(index(i), index(i), {CanCopy});
    }
    if (previous != uploadLinks_) {
        emit queueChanged();
    }
}

static QString singleLine(QString value)
{
    for (auto& ch : value) {
        if (ch.category() == QChar::Other_Control || (ch.isSpace() && ch != u' ')) ch = u' ';
    }
    return value;
}

// MegaDoctor Transference.formatCompletedTransferLogLine. Use the same
// 1024-based KB/MB units and the locale decimal separator, without grouping.
static QString uploadSize(qint64 bytes)
{
    static constexpr const char* units[]{"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    auto value = static_cast<double>(std::max<qint64>(0, bytes));
    while (value >= 1024 && unit < 4) { value /= 1024; ++unit; }
    QLocale locale;
    locale.setNumberOptions(locale.numberOptions() | QLocale::OmitGroupSeparator);
    auto text = locale.toString(value, 'f', 2);
    while (text.endsWith(locale.zeroDigit())) text.chop(locale.zeroDigit().size());
    if (text.endsWith(locale.decimalPoint())) text.chop(locale.decimalPoint().size());
    return text + u' ' + QString::fromLatin1(units[unit]);
}

static QString clipboardLine(const UploadSummary& s, const QString& name, const QString& url)
{
    if (s.localPath.isEmpty() && s.destination.isEmpty() && s.handle.isEmpty() && s.account.isEmpty())
        return url;
    QString line = singleLine(s.localPath.isEmpty() ? name : s.localPath);
    if (!s.destination.isEmpty()) line += QStringLiteral(" -> ") + singleLine(s.destination);
    line += u' ';
    if (!s.handle.isEmpty()) line += QStringLiteral(" <H:") + singleLine(s.handle) + u'>';
    if (s.bytes >= 0) line += QStringLiteral(" (") + uploadSize(s.bytes) + u')';
    if (!s.account.isEmpty()) line += QStringLiteral("   [") + singleLine(s.account) + u']';
    return line + QStringLiteral("   ") + url;
}

QString TransferController::resolvedUploadText(const QString& resultId, const QString& url,
                                                const LinkAccount& owner, quint64 node) const
{
    // Match the resolved SDK node and account before including any saved
    // details. The queue and history can each be cleared independently.
    if (resultId.isEmpty() || !owner.valid() || !node) return url;
    const auto id = resultId.toStdString();
    const auto key = LinkAccount::key(owner.identity);
    const auto handle = mega_service::MegaAccountSession::encodeNodeHandle(node);
    const auto matches = [&](const QVariantMap& destination) {
        return destination.value("key").toByteArray() == key &&
               destination.value("node").toString().toStdString() == handle;
    };
    UploadSummary fallback;
    fallback.handle = QString::fromStdString(handle);
    fallback.account = owner.email;
    if (const int row = resultRow(id); row >= 0) {
        const auto& item = rows_.at(row);
        if (!item.upload || item.state != State::complete || !matches(item.uploadDestination)) return url;
        if (item.summary && !item.summary->localPath.isEmpty())
            return clipboardLine(*item.summary, item.fileName, url);
        if (item.summary) fallback.bytes = item.summary->bytes;
        const auto tags = item.uploadDestination.value("videoLabels").toStringList();
        return video::labelPrefix({tags, {}, {}}) + clipboardLine(fallback, item.fileName, url);
    }
    if (const auto row = history_.rowForId(id); row >= 0) {
        const auto& entry = history_.history_[row];
        if (entry.direction != persistence::Direction::upload ||
            entry.outcome != persistence::Outcome::completed || !matches(destinationInfo(entry))) return url;
        fallback.bytes = entry.bytes;
        return QString::fromStdString(entry.uploadTarget->videoLabels) +
               clipboardLine(fallback, QString::fromStdString(entry.fileName), url);
    }
    return url;
}

void TransferController::copyText(const QString& text) const
{
    if (!text.isEmpty()) AppClipboard::copy(text);
}

void TransferController::copyUploadLinks() { copyUploaded({}); }

QString TransferController::uploadClipboardText(const Row& item)
{
    if (!item.upload || item.state != State::complete || !item.shared.url) return {};
    const auto bytes = item.shared.url->bytes();
    if (bytes.empty()) return {};
    const auto url = QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
    return item.summary ? clipboardLine(*item.summary, item.fileName, url) : url;
}

void TransferController::copyUploaded(std::optional<int> row)
{
    if (shuttingDown_) return;
    QStringList links;
    const auto end = row ? *row + 1 : rowCount();
    for (auto i = row.value_or(0); i < end; ++i) {
        const auto& item = rows_[i];
        if (!item.upload || item.state != State::complete || !item.shared.url) continue;
        const auto text = uploadClipboardText(item);
        if (!text.isEmpty()) links.append(text);
    }
    links.sort(Qt::CaseSensitive);
    if (links.empty()) emit uploadLinkNotice(tr("No links available"));
    else AppClipboard::copyPublicLinks(links.join(QStringLiteral("\n\n")), links.size());
}

void TransferController::copyDownloadLinks() { copySources({}); }

static QString originalUrl(const std::string& id, const std::shared_ptr<platform::Secret>& temporary)
{
    QString text;
    try {
        platform::Secret saved;
        if (!temporary)
            saved = std::move(platform::readCredential(transferCredential(id)).secret);
        const auto buffer = temporary ? temporary->bytes() : saved.bytes();
        if (!buffer.empty()) {
            auto value = std::string_view{reinterpret_cast<const char*>(buffer.data()), buffer.size()};
            if (value.starts_with(LinkAccount::tag) && !LinkAccount::peel(value)) value = {};
            if (value.starts_with(DownloadScope::unresolved)) {
                value.remove_prefix(DownloadScope::unresolved.size());
                if (!megacrypter::accepts(value)) value = {};
            } else if (value.starts_with(folderTag)) {
                const auto url = value.find("https://", folderTag.size());
                value = url == value.npos ? std::string_view{} : value.substr(url);
            }
            if (value.starts_with("https://") && value.find_first_of("\r\n") == value.npos)
                text = QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
        }
    } catch (const std::exception&) {}
    return text;
}

void TransferController::viewHistoryLink(int row)
{
    const auto pos = QPersistentModelIndex{history_.index(row)};
    if (shuttingDown_ || !pos.isValid() || !pos.data(CanCopy).toBool()) return;
    const auto id = history_.idAt(row);
    const int source = resultRow(id);
    auto temporary = source >= 0 ? rows_.at(source).temporarySource : nullptr;
    ++storageTasks_;
    const auto work = AppClipboard::beginWork(QCoreApplication::translate("Main", "Reading…"));
    storagePool_.start([this, pos, id, temporary, work] {
        const auto text = work->stop.stop_requested() ? QString{} : originalUrl(id, temporary);
        QMetaObject::invokeMethod(this, [this, pos, text, work] {
            --storageTasks_;
            if (pos.isValid() && pos.data(CanCopy).toBool() && !shuttingDown_ && !work->stop.stop_requested()) {
                historyMessage_ = text.isEmpty() ? tr("The original link is unavailable.") : QString{};
                emit historyMessageChanged();
                if (!text.isEmpty()) emit originalLinkReady(pos.data(FileName).toString(), text);
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
    emit queueChanged();
}

bool TransferController::hasHistoryDownloadLinks() const
{
    return !history_.oldestLink_.empty() || history_.loadedLinks_ != 0;
}

void TransferController::copyHistoryDownloadLinks() { copySources({}, true); }

QStringList TransferController::selectableHistoryIds() const
{
    QStringList ids;
    for (const auto& entry : history_.history_) {
        if (entry.outcome != persistence::Outcome::completed || entry.fileAction != persistence::FileAction::none) continue;
        if (hasOriginal(entry) || (entry.direction == persistence::Direction::upload && entry.uploadTarget && !entry.uploadTarget->deletedFromMega))
            ids.append(QString::fromStdString(entry.transferId));
    }
    return ids;
}

void TransferController::copyHistorySelection(const QStringList& ids, QObject* book, const QVariantList& sessions)
{
    if (shuttingDown_ || ids.isEmpty()) return;
    const QSet<QString> selected(ids.cbegin(),ids.cend());
    QList<QVariantMap> missing;
    for (const auto& entry : history_.history_) {
        if (entry.direction != persistence::Direction::upload || entry.outcome != persistence::Outcome::completed ||
            entry.fileAction != persistence::FileAction::none || !entry.uploadTarget || entry.uploadTarget->deletedFromMega ||
            !selected.contains(QString::fromStdString(entry.transferId))) continue;
        const int row = resultRow(entry.transferId);
        if (row < 0 || !rows_.at(row).shared.url) missing.append(destinationInfo(entry));
    }
    auto* accounts = qobject_cast<AccountBook*>(book);
    if (!accounts || missing.isEmpty()) { copySources({}, true, selected); return; }
    const auto request = AppClipboard::beginRequest();
    historyCopy_ = request;
    accounts->resolvePublicBatch(std::move(missing), sessions,
        [owner = QPointer<TransferController>(this), selected, request](const auto& resolved) {
            if (owner && AppClipboard::current(request)) owner->copySources({}, true, selected, resolved, request);
        });
}

void TransferController::copySources(std::optional<int> row, bool fromHistory,
                                     const QSet<QString>& selected, const QHash<QString,QString>& uploaded,
                                     AppClipboard::Request request)
{
    if (shuttingDown_) return;
    if (!request) request = AppClipboard::beginRequest();
    struct Source {
        std::string id;
        std::shared_ptr<platform::Secret> temporary;
        QString publicUrl{};
        bool upload = false;
        bool belowCursor = false;
    };
    std::vector<Source> sources;
    std::optional<persistence::HistoryCursor> older;
    if (fromHistory) {
        historyCopy_ = request;
        // History has its own order, visibility and retention. A session-only
        // source may still live in the controller instead of the vault.
        std::map<std::string_view, std::shared_ptr<platform::Secret>> temporary;
        for (const auto& item : std::as_const(rows_))
            if (item.temporarySource && item.finished() && !item.privateNode)
                temporary.emplace(item.resultId, item.temporarySource);
        for (const auto& entry : history_.history_) {
            if (!selected.isEmpty()) {
                const auto id = QString::fromStdString(entry.transferId);
                if (!selected.contains(id) || entry.outcome != persistence::Outcome::completed ||
                    entry.fileAction != persistence::FileAction::none) continue;
                if (entry.direction == persistence::Direction::upload) {
                    if (entry.uploadTarget && entry.uploadTarget->deletedFromMega) continue;
                    auto link = uploaded.value(id);
                    const int index = resultRow(entry.transferId);
                    if (index >= 0 && rows_.at(index).shared.url && rows_.at(index).state == State::complete) {
                        link = uploadClipboardText(rows_.at(index));
                    }
                    sources.push_back({entry.transferId, {}, link, true});
                    continue;
                }
            }
            if (!hasOriginal(entry)) continue;
            const auto it = temporary.find(entry.transferId);
            const bool below = history_.older_ &&
                entry.finishedAt.time_since_epoch().count() < history_.older_->finishedAt;
            sources.push_back({entry.transferId, it == temporary.end() ? nullptr : it->second, {}, false, below});
        }
        if (selected.isEmpty() && !history_.oldestLink_.empty()) older = history_.older_;
    } else {
        const auto first = row.value_or(0);
        const auto end = row ? first + 1 : downloadRows_.rowCount();
        for (int i = first; i < end; ++i) {
            const auto& item = rows_.at(row ? i : sourceRow(i, 1));
            if (!item.upload && item.canCopy())
                sources.push_back({item.linkId, item.temporarySource});
        }
    }
    if (sources.empty() && !older) {
        setMessage(tr("No links available"));
        return;
    }
    ++storageTasks_;
    const bool missing = sources.size() < static_cast<std::size_t>(selected.size());
    storagePool_.start([this, fromHistory, older, request, batch = !selected.isEmpty(), missing,
                        sources = std::move(sources)] {
        [[maybe_unused]] platform::CredentialBatch vaultBatch;
        QStringList links;
        QSet<QString> seen;
        bool incomplete = missing;
        const auto appendLink = [&](QString text) {
            if (text.isEmpty()) incomplete = true;
            else if (batch || !seen.contains(text)) {
                if (!batch) seen.insert(text);
                links.append(std::move(text));
            }
        };
        // A live result below the cursor also occurs in the older SQLite
        // stream. Resolve it there, once, in chronological order.
        std::unordered_map<std::string_view, const Source*> delayed;
        for (const auto& source : sources) {
            if (request->stop.stop_requested()) break;
            if (older && source.belowCursor) {
                delayed.emplace(source.id, &source);
                continue;
            }
            appendLink(source.upload ? source.publicUrl : originalUrl(source.id, source.temporary));
        }
        // Keep the click-time boundary even if the UI loads more pages while the vault is busy.
        if (older && !request->stop.stop_requested()) {
            try {
                const auto ids = persistence::TransferStore{historyPath_}.olderLinkIds(*older);
                for (const auto& id : ids) {
                    if (request->stop.stop_requested()) break;
                    const auto found = delayed.find(id);
                    appendLink(originalUrl(id, found == delayed.end() ? nullptr : found->second->temporary));
                    if (found != delayed.end()) delayed.erase(found);
                }
            } catch (const std::exception&) {
                incomplete = true;
            }
        }
        // Preserve session-only sources and the loaded subset on a store error.
        if (!delayed.empty()) {
            for (const auto& source : sources) {
                if (request->stop.stop_requested()) break;
                if (delayed.contains(source.id)) appendLink(originalUrl(source.id, source.temporary));
            }
        }
        QMetaObject::invokeMethod(this, [this, fromHistory, incomplete, batch, request, links = std::move(links)] {
            --storageTasks_;
            if (!shuttingDown_ && AppClipboard::current(request)) {
                if (batch && !incomplete && !links.isEmpty()) AppClipboard::copyPublicLinks(links.join(QStringLiteral("\n\n")), links.size());
                else if (!links.isEmpty()) AppClipboard::copy(links.join(QStringLiteral("\n\n")),
                    incomplete ? tr("Some links could not be copied.") : links.size() == 1 ? tr("Original link copied.") : tr("Download links copied."));
                const auto error = links.isEmpty() ? (batch ? tr("No links available") : tr("The original link is unavailable.")) :
                    incomplete ? tr("Some links could not be copied.") : QString{};
                if (fromHistory) {
                    historyMessage_ = error;
                    emit historyMessageChanged();
                } else {
                    setMessage(error);
                }
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
}

std::string HistoryModel::idAt(int row) const
{
    return row >= 0 && row < rowCount() ? history_[static_cast<std::size_t>(row)].transferId : std::string{};
}

void HistoryModel::remove(const std::string& id)
{
    const int row = rowForId(id);
    if (row < 0) return;
    beginRemoveRows({}, row, row);
    if (hasOriginal(history_[row])) --loadedLinks_;
    positions_.erase(id);
    history_.erase(history_.begin() + row);
    if (row < rowCount() / 2) {
        ++firstPosition_;
        indexRows(0, row);
    } else indexRows(row, rowCount());
    endRemoveRows();
    if (history_.empty() && canFetchMore({})) fetchMore({});
}

void TransferController::removeHistory(int row)
{
    const auto id = history_.idAt(row);
    if (!id.empty()) changeHistory(id);
}

void TransferController::removeHistoryById(const QString& id)
{
    const auto key = id.toStdString();
    if (!key.empty() && history_.rowForId(key) >= 0) changeHistory(key);
}

bool TransferController::canClearHistory() const
{
    return !clearingHistory_ && pendingHistoryRemovals_.empty() && std::ranges::none_of(rows_, [](const Row& row) {
        return row.retrying || row.removingHistory;
    });
}

void TransferController::clearHistory()
{
    if (history_.rowCount() && canClearHistory()) changeHistory({});
}

void TransferController::changeHistory(std::string id)
{
    if (!queueLock_ || shuttingDown_ || clearingHistory_) return;
    // Mark only the results already finished at the time of this request.
    // A transfer can finish while the storage worker is talking to the vault.
    if (id.empty()) {
        if (AppClipboard::current(historyCopy_.lock())) AppClipboard::discard();
        clearingHistory_ = true;
        for (auto& row : rows_) row.removingHistory = row.finished();
    } else {
        if (pendingHistoryRemovals_.contains(id)) return;
        const auto pos = history_.result(id);
        if (pos.isValid()) {
            auto& row = rows_[pos.row()];
            if (row.retrying || row.removingHistory) return;
            if (row.finished()) row.removingHistory = true;
        }
        pendingHistoryRemovals_.insert(id);
    }
    ++storageTasks_;
    storagePool_.start([this, id] {
        bool saved = false;
        bool cleaned = false;
        try {
            persistence::TransferStore store{historyPath_};
            constexpr auto retention = persistence::TransferStore::DownloadRetention::removeWithHistory;
            if (id.empty()) {
                store.clearHistory(retention);
                saved = true;
            } else {
                saved = store.removeHistory(id, retention);
            }
            if (saved) {
                const bool purged = purgeDismissedLinks(store);
                cleaned = UploadRetries::purgeEmpty(store) && purged;
            }
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, id, saved, cleaned] {
            --storageTasks_;
            pendingHistoryRemovals_.erase(id);
            finishHistoryRemoval(id, saved);
            if (!saved || !cleaned) {
                historyMessage_ = saved ? tr("List updated. Cleanup will resume on the next start.")
                                        : tr("Some recent transfers could not be saved to history.");
                emit historyMessageChanged();
            }
            emit queueChanged();
            signalIfIdle();
        }, Qt::QueuedConnection);
    });
    if (id.empty()) {
        if (history_.rowCount()) emit history_.dataChanged(history_.index(0), history_.index(history_.rowCount() - 1),
                                                            {CanDismiss, CanRetry, CanCopy});
    } else history_.refreshResult(id);
    emit queueChanged();
}

void TransferController::removeUnreferencedResults()
{
    const auto retired = [&](int i) {
        const auto& row = rows_.at(i);
        return row.historyRemoved && !row.upload;
    };
    // Removing spans preserves persistent indexes held by active SDK callbacks.
    for (int end = rowCount() - 1; end >= 0;) {
        if (!retired(end)) {
            --end;
            continue;
        }
        int first = end;
        while (first && retired(first - 1)) --first;
        beginRemoveRows({}, first, end);
        rows_.remove(first, end - first + 1);
        remapRows(first, -1, end - first + 1);
        endRemoveRows();
        end = first - 1;
    }
}

void TransferController::finishHistoryRemoval(const std::string& id, bool saved)
{
    for (auto& row : rows_) {
        if (!row.removingHistory || (!id.empty() && row.resultId != id)) continue;
        row.removingHistory = false;
        if (saved) row.historyRemoved = true;
    }
    if (saved) removeUnreferencedResults();
    if (id.empty()) {
        clearingHistory_ = false;
        if (saved) history_.restore({});
        else if (history_.rowCount())
            emit history_.dataChanged(history_.index(0), history_.index(history_.rowCount() - 1), {CanDismiss, CanRetry, CanCopy});
    } else if (saved) history_.remove(id);
    else history_.refreshResult(id);
}

void TransferController::dismissResult(int row)
{
    if (shuttingDown_ || !data(index(row), CanDismiss).toBool()) return;
    const auto id = rows_.at(row).resultId;
    beginRemoveRows({}, row, row);
    rows_.removeAt(row);
    remapRows(row, -1);
    endRemoveRows();
    history_.refreshResult(id);
    if (queueLock_) {
        ++storageTasks_;
        storagePool_.start([this, id] {
            bool saved = false;
            bool cleaned = false;
            try {
                persistence::TransferStore store{historyPath_};
                saved = store.dismissResult(id);
                const bool retriesClean = UploadRetries::purgeEmpty(store);
                cleaned = purgeDismissedLinks(store) && retriesClean;
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, saved, cleaned] {
                --storageTasks_;
                if (!saved) setMessage(tr("The list was cleared only for this session."));
                else if (!cleaned) setMessage(tr("List updated. Cleanup will resume on the next start."));
                emit queueChanged();
                signalIfIdle();
            }, Qt::QueuedConnection);
        });
    }
    emit queueChanged();
}

void TransferController::dismissFinished(int filter, int outcome)
{
    if (busy() || shuttingDown_ || !finishedCount() || filter < 0 || filter > 2 || outcome < -1 || outcome > 2) return;
    const auto status = outcome == 0 ? State::complete : outcome == 1 ? State::failed : State::cancelled;
    beginResetModel();
    QVector<Row> kept;
    QVector<int> newIndex(rowCount(), -1);
    for (int i = 0; i < rowCount(); ++i) {
        if ((!filter || rows_.at(i).upload == (filter == 2)) &&
            (outcome < 0 ? data(index(i), CanDismiss).toBool() : rows_.at(i).state == status)) continue;
        newIndex[i] = static_cast<int>(kept.size());
        kept.append(std::move(rows_[i]));
    }
    for (auto& job : pending_) job.row = newIndex.at(job.row);
    rows_.swap(kept);
    endResetModel();
    if (queueLock_) {
        ++storageTasks_;
        storagePool_.start([this, filter, outcome] {
            bool saved = false;
            bool cleaned = false;
            try {
                persistence::TransferStore store{historyPath_};
                std::optional<persistence::Direction> direction;
                if (filter) direction = filter == 1 ? persistence::Direction::download : persistence::Direction::upload;
                std::optional<persistence::Outcome> selected;
                if (outcome >= 0) selected = static_cast<persistence::Outcome>(outcome);
                store.dismissResults(direction, selected);
                saved = true;
                const bool retriesClean = UploadRetries::purgeEmpty(store);
                cleaned = purgeDismissedLinks(store) && retriesClean;
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, saved, cleaned] {
                --storageTasks_;
                if (!saved) setMessage(tr("The list was cleared only for this session."));
                else if (!cleaned) setMessage(tr("List updated. Cleanup will resume on the next start."));
                emit queueChanged();
                signalIfIdle();
            }, Qt::QueuedConnection);
        });
    }
    emit queueChanged();
}

void TransferController::recordHistory(std::vector<persistence::HistoryEntry> entries, UploadRecord retry,
                                       std::shared_ptr<UploadCommit> handoff)
{
    Q_ASSERT(!retry || entries.size() == 1);
    // Retained rows are a session view. They never own a retry, link or queue slot.
    if (!shuttingDown_ && preferences_) {
        for (const auto& entry : entries) {
            if (entry.fileAction != persistence::FileAction::none) continue;
            const bool upload = entry.direction == persistence::Direction::upload;
            if (upload ? preferences_->keepFinishedUploads() : preferences_->keepFinishedDownloads())
                emit finishedForList(upload, QString::fromStdString(entry.fileName),
                    entry.bytes > 0 ? QLocale{}.formattedDataSize(entry.bytes) : QString{}, static_cast<int>(entry.outcome),
                    entry.uploadTarget ? QString::fromStdString(entry.uploadTarget->videoLabels) : QString{});
        }
    }
    // Keep the live history consistent with the durable view, including mass cancellation.
    if (!entries.empty() && entries.front().direction == persistence::Direction::download) {
        const auto describe = [](persistence::HistoryEntry& entry, const Row& row) {
            entry.origin = row.origin;
            entry.hasLink = row.canCopy();
            if (!row.downloadTarget.isEmpty())
                entry.visibleTarget = persistence::DownloadTarget{
                    std::filesystem::path{row.downloadTarget.toStdU16String()},
                    row.requireProxy ? persistence::DownloadRoute::authorizedProxies : persistence::DownloadRoute::standard,
                    row.privateNode};
        };
        for (auto& entry : entries) {
            const int row = resultRow(entry.transferId);
            if (row >= 0 && !rows_.at(row).upload) describe(entry, rows_.at(row));
        }
    }
    ++storageTasks_;
    const bool persist = static_cast<bool>(queueLock_);
    const bool keepBlocks = shuttingDown_ || !preferences_ || preferences_->keepCrypterParts();
    {
        for (const auto& entry : entries) {
            if (entry.outcome != persistence::Outcome::completed &&
                (entry.outcome != persistence::Outcome::cancelled || keepBlocks)) continue;
            const auto row = resultRow(entry.transferId);
            if (row < 0 || !rows_.at(row).localRecovery) continue;
            const auto recovery = std::move(rows_[row].localRecovery);
            storagePool_.start([recovery] {
                megacrypter::discardPartial(recovery->destination, recovery->resumeId, recovery->temporaryFolder);
            });
        }
    }
    const bool autoMerge = preferences_ && preferences_->autoMerge();
    storagePool_.start(QRunnable::create([this, pending = std::move(entries), persist, keepBlocks, autoMerge, retry = std::move(retry),
                                        handoff = std::move(handoff)]() mutable {
        bool partFailure = false;
        std::string unsaved = retry ? pending.front().transferId : std::string{};
        std::vector<persistence::HistoryEntry> recorded, deferred;
        QList<DownloadedParts> ready;
        bool success = false;
        try {
            if (persist) {
                persistence::TransferStore history{historyPath_};
                recorded.reserve(pending.size());
                // Only Cancel All and shutdown submit multiple finished transfers.
                // Bound the write lock and release it before touching the vault or files.
                constexpr std::size_t batchSize = 128;
                std::vector<persistence::RecordedHistory> batch;
                for (std::size_t i = 0; i < pending.size(); ++i) {
                    auto& entry = pending[i];
                    const auto offset = i % batchSize;
                    if (!offset && pending.size() > 1 && !retry) {
                        batch.clear();
                        const auto group = std::span{pending}.subspan(i, std::min(batchSize, pending.size() - i));
                        try {
                            batch = history.recordCancelledDownloads(group, keepBlocks);
                        } catch (const std::runtime_error&) {
                            // The group rolled back. Retry individually to isolate the failed row.
                        }
                    }
                    persistence::RecordedHistory result{};
                    if (!batch.empty()) {
                        result = batch[offset];
                    } else if (retry) {
                        QByteArray manifest;
                        try { manifest = UploadRetries::seal(history, entry.transferId, *retry); }
                        catch (const std::exception&) {}
                        const bool requireRetry = handoff && entry.outcome == persistence::Outcome::failed;
                        bool stored = false;
                        if (!manifest.isEmpty()) {
                            try {
                                result = history.record(entry, true, std::as_bytes(std::span(manifest.constData(), manifest.size())));
                                if (result.inserted) unsaved.clear();
                                stored = true;
                            } catch (const std::exception&) {}
                        }
                        if (!stored && !requireRetry) result = history.record(entry, true);
                        if (!unsaved.empty()) UploadRetries::purgeEmpty(history);
                        if (!stored && requireRetry) throw std::runtime_error("Cannot commit upload retry");
                    } else if (entry.direction == persistence::Direction::download) {
                        try {
                            result = history.record(entry, true, {}, keepBlocks);
                        } catch (const std::runtime_error&) {
                            // One failed result must not abort a batch cancellation. Keep
                            // the original intent and partial ownership until replay commits.
                            try { history.deferDownloadResult(entry, keepBlocks); }
                            catch (const std::runtime_error&) {
                                try { history.updateDownloadSchedule(entry.transferId, {true}); }
                                catch (const std::runtime_error&) {}
                            }
                            deferred.push_back(std::move(entry));
                            continue;
                        }
                    } else result = history.record(entry, true, {}, keepBlocks);
                    if (result.retiredDownload) {
                        cleanRetired(history, entry.transferId);
                    }
                    if (result.inserted) {
                        if (autoMerge && entry.outcome == persistence::Outcome::completed &&
                            entry.direction == persistence::Direction::download) {
                            try {
                                auto group = collectPart(history, entry);
                                if (!group.receipts.isEmpty()) ready.append(std::move(group));
                            } catch (const std::exception&) {
                                // Failure to register a split part must not hide a committed download.
                                partFailure = true;
                            }
                        }
                        recorded.push_back(std::move(entry));
                    }
                }
                if (!retry) purgePartials(history);
                success = deferred.empty() && !partFailure;
            }
        } catch (const std::exception&) {
            success = false;
        }
        // An unavailable database still leaves a useful session history. Never
        // signal successful persistence or run completion actions for these rows.
        if (!success && recorded.empty() && deferred.empty() && !pending.empty() &&
            pending.front().direction == persistence::Direction::download)
            deferred = std::move(pending);
        if (handoff) {
            handoff->stored.set_value(!recorded.empty());
            if (recorded.empty()) unsaved.clear(); // The job is still recoverable in the journal.
        }
        QMetaObject::invokeMethod(this, [this, recorded = std::move(recorded), ready = std::move(ready),
                                         deferred = std::move(deferred), success,
                                         unsaved = std::move(unsaved)]() mutable {
            if (!deferred.empty()) history_.add(std::move(deferred));
            if (success && !shuttingDown_ && preferences_ && preferences_->autoMerge()) {
                for (auto& group : ready)
                    emit partsReady(std::move(group.path), std::move(group.receipts));
            }
            if (!unsaved.empty()) {
                const int row = resultRow(unsaved);
                if (row >= 0 && rows_.at(row).retryUpload) {
                    auto& detail = rows_[row].detail;
                    if (!detail.isEmpty()) detail += QStringLiteral(" / ");
                    detail += tr("Retry is only available in this session.");
                    const auto pos = index(row);
                    emit dataChanged(pos, pos, {TransferDetail});
                }
            }
            historyDone(std::move(recorded), success);
        }, Qt::QueuedConnection);
    }));
}

void TransferController::historyDone(std::vector<persistence::HistoryEntry> entries, bool success)
{
    --storageTasks_;
    // Restored history, local file tools and cancellation alone do not trigger a tray notice.
    // Failed or cancelled transfers still prevent an automatic exit.
    if (!shuttingDown_ && (!entries.empty() || !success) &&
        (entries.empty() || entries.front().fileAction == persistence::FileAction::none)) {
        bool clean = success, downloads = false, uploads = false;
        for (const auto& entry : entries) {
            if (entry.outcome != persistence::Outcome::completed) clean = false;
            else if (preferences_) preferences_->automation()->completed(entry.direction == persistence::Direction::upload);
            if (entry.outcome == persistence::Outcome::cancelled) continue;
            if (entry.direction == persistence::Direction::download) downloads = true;
            else uploads = true;
        }
        emit transfersRecorded(clean, downloads, uploads);
    }
    history_.add(std::move(entries));
    if (!success) {
        historyMessage_ = tr("Some recent transfers could not be saved to history.");
        emit historyMessageChanged();
    }
    emit queueChanged();
    signalIfIdle();
}

void TransferController::signalIfIdle()
{
    if (shuttingDown_ && !busy()) {
        emit shutdownReady();
    }
}

} // namespace mb2::desktop
