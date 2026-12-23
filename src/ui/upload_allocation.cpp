#include "account_controller.hpp"
#include "upload_queue.hpp"
#include <QUuid>
#include <QScopedValueRollback>
#include "desktop_preferences.hpp"
#include "upload_cleanup.hpp"
#include "mega/upload_allocation.hpp"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <set>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <limits>

namespace mb2::desktop {
void AccountController::setAllocationExcluded(bool value)
{
    if ((!signedIn_ && !imported()) || accountName_.isEmpty() || excluded_ == value) return;
    const auto key = credentialId_.isEmpty() ? QCryptographicHash::hash(accountName_.toCaseFolded().toUtf8(),
        QCryptographicHash::Sha256).first(16).toHex() : credentialId_;
    excluded_ = value;
    ++revision_;
    QSettings{}.setValue(QStringLiteral("allocationExcluded/") + QString::fromLatin1(key), value);
    emit stateChanged();
}

namespace {
// Run on the existing cancellable planner. Keep only the 40-byte digest
// in the upload journal and stage it like the optional metadata TXT.
mega_service::UploadPlan splitPlan(mega_service::UploadSelection selection, int partMiB,
                                   int onlyPart, bool checksum, bool removeUnsplit, core::StopToken stop, std::string_view path,
                                   const cleanup::Progress& progress)
{
    using namespace mega_service;
    auto plan = prepareUploadParts(std::move(selection), std::int64_t{partMiB} * 1048576, onlyPart, stop, path);
    // Capture whole-file identities before saving the cut. Recovery uses the
    // saved permissions, never a new interpretation of an old deletion flag.
    if (removeUnsplit && plan.error == PlanError::none &&
        std::ranges::any_of(plan.items, [](const auto& file) { return file.part.count > 1; })) {
        for (auto& file : plan.items) {
            if (file.part.count > 1) continue;
            file.removeVersion = cleanup::sourceVersion(file, stop);
            if (file.removeVersion.empty() || !uploadSelectionUnchanged(file, stop))
                return {stop.stop_requested() ? PlanError::cancelled : PlanError::unreadable};
        }
    }
    if (plan.error == PlanError::none && progress)
        for (const auto& item : plan.items)
            if (item.part.count > 1) progress(item, cleanup::Phase::waiting, -1);
    if (!checksum || onlyPart > 1 || plan.error != PlanError::none) return plan;

    std::set<std::pair<std::string, QString>> names;
    for (const auto& item : plan.items)
        names.emplace(item.remoteDirectory, video::uploadName(item).toCaseFolded());
    QByteArray buffer(2 * 1024 * 1024, Qt::Uninitialized);
    UploadPlan result{PlanError::none};
    result.items.reserve(plan.items.size());
    auto count = plan.items.size();
    for (auto& item : plan.items) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        result.items.push_back(std::move(item));
        const auto& original = result.items.back();
        if (original.part.index != 1 || original.part.count < 2) continue;
        if (++count > uploadEntryLimit) return {PlanError::tooMany};
        const auto name = QString::fromStdString(uploadBaseName(original.source)) + ".sha1";
        if (!validUploadName(name.toStdString()) ||
            !names.emplace(original.remoteDirectory, name.toCaseFolded()).second) return {PlanError::conflict};

        QFile file(QString::fromStdU16String(original.source.u16string()));
        if (!uploadSelectionUnchanged(original, stop) || !file.open(QIODevice::ReadOnly) ||
            file.size() != original.part.sourceBytes) return {PlanError::unreadable};
        if (progress) progress(original, cleanup::Phase::hashing, 0);
        QCryptographicHash sha(QCryptographicHash::Sha1);
        for (auto left = file.size(); left > 0;) {
            if (stop.stop_requested()) return {PlanError::cancelled};
            const auto n = std::min<qint64>(left, buffer.size());
            if (file.read(buffer.data(), n) != n) return {PlanError::unreadable};
            sha.addData(QByteArrayView{buffer.constData(), n});
            left -= n;
            if (progress) progress(original, cleanup::Phase::hashing, 1.0 - double(left) / original.part.sourceBytes);
        }
        if (progress) progress(original, cleanup::Phase::waiting, -1);
        if (stop.stop_requested()) return {PlanError::cancelled};
        if (!uploadSelectionUnchanged(original, stop)) return {PlanError::unreadable};
        result.items.push_back({original.source, original.part, original.target, {}, original.remoteDirectory,
                                sha.result().toHex().toStdString()});
    }
    return result;
}
} // namespace

void AccountController::uploadBatch(const QList<QUrl>& files, const QVariantList& sessions,
                                    bool automatic, int partMiB, bool distribute, bool together, bool shareAfterUpload, int onlyPart,
                                    const QString& remotePath, bool includeMetadata, bool checksum, bool removeOriginal, bool removeUploaded, bool createParts, bool verifyParts)
{
    if (files.isEmpty() || partMiB < 0) return;
    if (onlyPart && !partMiB) return;
    if (removeOriginal && (!partMiB || onlyPart)) return;
    const qint64 folderCap = qint64{1048576} * (preferences_ ? preferences_->splitFolderMiB() :
                                                DesktopPreferences::defaultSplitFolderMiB);
    QScopedValueRollback restore(queue_->request_);
    auto& request = queue_->request_;
    if (request.id.isEmpty()) {
        request.files = files;
        request.directory = remotePath;
        request.automatic = automatic;
        request.part = partMiB;
        request.only = onlyPart;
        request.distribute = distribute;
        request.together = together;
        request.share = shareAfterUpload;
        request.metadata = includeMetadata;
        request.checksum = checksum;
        request.removeOriginal = removeOriginal;
        request.removeUnsplit = removeOriginal && files.size() > 1;
        request.verifyParts = verifyParts;
        request.removeUploaded = removeUploaded;
        request.createParts = createParts;
    }
    if (automatic) {
        auto directory = remotePath.normalized(QString::NormalizationForm_C).toStdString();
        if (!mega_service::validUploadPath(directory)) {
            planningMessage_ = tr("The destination folder is unavailable.");
            emit stateChanged();
            return;
        }
        queue_->allocate(files, sessions, partMiB, distribute, together, shareAfterUpload, onlyPart, std::move(directory), includeMetadata, checksum, removeOriginal, removeUploaded, folderCap, createParts, verifyParts);
        return;
    }
    prepareBatch(files, shareAfterUpload, remotePath, includeMetadata,
        [partMiB, onlyPart, checksum, distribute, folderCap, removeUnsplit = request.removeUnsplit](mega_service::UploadSelection selection, core::StopToken stop, std::string_view path,
                                                               const cleanup::Progress& progress) {
            if (!partMiB) {
                auto plan = mega_service::prepareUploads(std::move(selection), distribute, stop, path);
                if (distribute) return mega_service::splitUploadFolders(std::move(plan), folderCap, stop);
                return plan;
            }
            return splitPlan(std::move(selection), partMiB, onlyPart, checksum, removeUnsplit, stop, path, progress);
        }, partMiB > 0 && (createParts || removeOriginal || removeUploaded), removeOriginal, removeUploaded, verifyParts);
}

struct UploadQueue::AllocationRun {
    struct Candidate {
        QPointer<AccountController> account;
        QString name;
        qint64 cached = -1;
        qint64 verified = -1;
        qint64 assigned = 0;
        quint64 identity = 0;
        std::optional<quint64> folder{};
        bool checked = false, used = false, opened = false, released = false, probing = false;
        quint64 probeRevision = 0;
    };
    std::vector<Candidate> rows;
    QSet<quint64> identities;
    std::vector<mega_service::UploadItem> items;
    std::size_t next = 0, index = 0;
    bool splitFolders = false, includeMetadata = false;
    bool together = false, share = false, secondPass = false, failed = false;
    qint64 total = 0, assigned = 0;
    bool materialize = false, removeOriginal = false, removeUploaded = false, verifyParts = true;
    cleanup::Pending pending;
    cleanup::Progress progress;
    cleanup::Keep keep = std::make_shared<std::atomic_bool>(false);
    core::StopSource stop;
};

// Local reservations are per account. Release this batch before its final
// capacity check; other allocations continue to see the outstanding bytes.
UploadStart UploadQueue::rememberRequest(const void* batch)
{
    if (!durable_ || request_.files.empty()) return {};
    if (!request_.id.isEmpty()) {
        activeCuts_.insert(batch, request_.id);
        return {};
    }
    auto request = request_;
    request.id = QUuid::createUuid().toRfc4122().toHex();
    activeCuts_.insert(batch, request.id);
    return persist([request = std::move(request)](auto& journal) { journal.saveRequest(request); });
}

UploadStart UploadQueue::reserveParts(const void* batch, const std::vector<mega_service::UploadItem>& items,
                               const QList<AccountController*>& accounts, bool cloudRoot, bool share,
                               bool removeOriginal, bool removeUploaded, bool verifyParts, cleanup::Ready& ready, const UploadTarget* target)
{
    SplitDraft draft;
    draft.removeOriginal = removeOriginal;
    draft.verifyParts = verifyParts;
    draft.removeUploaded = removeUploaded;
    auto& held = cuttingBytes_[batch];
    for (const auto& item : items) {
        auto* account = accounts.at(qsizetype(item.target));
        if (durable_) {
            auto folder = target ? target->path : cloudRoot ? QStringLiteral("/") : account->folderPath();
            if (!item.remoteDirectory.empty())
                folder = uploadPath(folder, QString::fromStdString(item.remoteDirectory));
            auto job = std::make_shared<SavedUpload>(SavedUpload{
                QUuid::createUuid().toRfc4122().toHex(), account->identity_,
                target ? target->handle : cloudRoot ? *account->cloudRoot_ : *account->currentFolder_,
                QString::fromLatin1(account->importId_), folder, item});
            job->shareAfterUpload = share && !item.remote;
            if (account->preferences_ && account->preferences_->freezeUploads()) draft.frozen.insert(job->id);
            draft.records.push_back(std::move(job));
        }
        auto& bytes = held[account->identity_];
        bytes += std::clamp<qint64>(item.uploadBytes(), 0, std::numeric_limits<qint64>::max() - bytes);
    }
    if (!durable_ || std::ranges::none_of(items, [](const auto& item) { return item.part.count > 1; })) return {};
    const auto cut = draft.records.front()->id;
    const auto replace = activeCuts_.value(batch);
    activeCuts_.insert(batch, cut);
    // An early successful upload could delete a piece before retirement
    // checks the complete local set. Commit both cleanup choices together.
    if (!(removeOriginal && removeUploaded) && size_t(draft.frozen.size()) < draft.records.size()) {
        QList<QPointer<AccountController>> owners;
        for (auto* account : accounts) owners.append(QPointer<AccountController>(account));
        ready = [this, batch, owners, cut, records = draft.records, frozen = draft.frozen]
                (size_t index, const mega_service::UploadItem& file) {
            auto job = std::make_shared<SavedUpload>(*records.at(index));
            job->file = file;
            const bool freeze = frozen.contains(job->id);
            // The journal locks each transaction. Commit ownership before allowing
            // the cutter to release the local rollback guard, even during shutdown.
            journal_->append({job}, freeze ? QSet<QByteArray>{job->id} : QSet<QByteArray>{}, {}, {}, cut);
            QMetaObject::invokeMethod(this, [this, batch, owner = owners.at(qsizetype(file.target)), job, freeze] {
                if (stopping_) return;
                auto* account = owner.data();
                if (account && account->identity_ != job->identity) account = nullptr;
                if (auto heldIt = cuttingBytes_.find(batch); heldIt != cuttingBytes_.end())
                    heldIt.value()[job->identity] -= job->file.uploadBytes();
                if (allocation_.get() == batch) {
                    auto& row = allocation_->rows.at(job->file.target);
                    row.assigned -= job->file.uploadBytes();
                    row.used = row.assigned > 0;
                    allocation_->total -= job->file.uploadBytes();
                    allocation_->assigned -= job->file.uploadBytes();
                }
                reservations_.reset();
                beginInsertRows({}, count(), count());
                if (account) ++account->queuedUploads_;
                jobs_.push_back({account, job, !account, false, freeze});
                endInsertRows();
                if (account) emit account->stateChanged();
                emit changed();
                emit batchAdded();
                dispatch();
            }, Qt::QueuedConnection);
        };
    }
    return persist([draft = std::move(draft), replace](UploadJournal& journal) { journal.saveCut(draft, replace); });
}

void UploadQueue::abandonCut(const void* batch)
{
    const auto id = activeCuts_.take(batch);
    if (!id.isEmpty() && !stopping_)
        persist([id](UploadJournal& journal) { journal.forgetCut(id); });
}

qint64 UploadQueue::reserved(quint64 identity)
{
    // One pass over all active, queued and detached jobs per queue change, not per candidate.
    if (!reservations_) {
        auto& totals = reservations_.emplace();
        const auto count = [&](const UploadRecord& record) {
            auto& total = totals[record->identity];
            total += std::clamp<qint64>(record->remainingBytes(), 0, std::numeric_limits<qint64>::max() - total);
        };
        for (const auto& job : jobs_) count(job.record);
        for (const auto& active : activeRecords_) count(active);
    }
    auto bytes = reservations_->value(identity);
    for (const auto& held : std::as_const(cuttingBytes_))
        bytes += std::min(held.value(identity), std::numeric_limits<qint64>::max() - bytes);
    return bytes;
}

void UploadQueue::allocate(const QList<QUrl>& files, const QVariantList& sessions, int partMiB,
                           bool splitFolder, bool together, bool share, int onlyPart, std::string remotePath,
                           bool includeMetadata, bool checksum, bool removeOriginal, bool removeUploaded, qint64 folderCap, bool createParts, bool verifyParts)
{
    using namespace mega_service;
    if (stopping_ || allocation_ || files.isEmpty() || partMiB < 0 || !acceptsDraft(files)) return;
    auto run = allocation_ = std::make_shared<AllocationRun>();
    run->together = together;
    run->splitFolders = splitFolder && !together;
    run->includeMetadata = includeMetadata;
    run->share = share;
    if (partMiB) run->progress = splitProgress();
    run->materialize = partMiB > 0 && (createParts || removeOriginal || removeUploaded);
    run->removeOriginal = removeOriginal;
    run->verifyParts = verifyParts;
    run->removeUploaded = removeUploaded;
    QSet<QString> excluded;
    for (const auto& entry : sessions) {
        auto* account = qobject_cast<AccountController*>(entry.value<QObject*>());
        if (!account || account->queue_ != this || account->accountName().isEmpty()) continue;
        const auto name = account->accountName().toCaseFolded();
        if (account->excluded_) excluded.insert(name);
        else if (!account->shuttingDown_ && !account->mfaRequired_ &&
                 (account->canAppend() || (account->imported() && !account->signedIn_ && !account->busy())))
            run->rows.push_back({account, name, account->displayedFree()});
    }
    std::erase_if(run->rows, [&](const auto& row) { return excluded.contains(row.name); });
    std::stable_sort(run->rows.begin(), run->rows.end(), [](const auto& a, const auto& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.account->signedIn() && !b.account->signedIn();
    });
    const auto unique = std::unique(run->rows.begin(), run->rows.end(),
        [](const auto& a, const auto& b) { return a.name == b.name; });
    run->rows.erase(unique, run->rows.end());
    if (run->rows.empty()) return endAllocation(tr("No eligible accounts"));
    std::vector<std::filesystem::path> paths;
    if (!request_.selection && (!selection_ || selectionFiles_ != files)) {
        for (const auto& url : files) {
            if (!url.isLocalFile()) return endAllocation(tr("Some files could not be read."));
            paths.emplace_back(url.adjusted(QUrl::StripTrailingSlash).toLocalFile().toStdU16String());
        }
    }
    const auto preview = selectedSources() == 1 && selectionFiles_ == files ? video_ : video::Metadata{};
    const auto reports = selectionFiles_ == files ? reports_ : video::Reports{};
    std::optional<UploadSelection> inspected;
    if (request_.selection) inspected = *request_.selection;
    else if (selection_ && selectionFiles_ == files) {
        inspected = std::move(selection_);
        clearSelection();
    }
    allocationMessage_ = tr("Preparing files…");
    emit allocationChanged();
    if (request_.id.isEmpty()) {
        for (const auto& row : run->rows) {
            if (!row.account->importId_.isEmpty()) request_.candidates.append(row.account->importId_);
            else if (row.account->identity_) request_.candidates.append("@" + QByteArray::number(qulonglong(row.account->identity_)));
        }
    }
    if (inspected && !request_.selection) request_.selection = std::make_shared<const UploadSelection>(*inspected);
    const auto savedRequest = rememberRequest(run.get());
    planner_.start([this, run, savedRequest, paths = std::move(paths), inspected = std::move(inspected), splitFolder, partMiB,
                    onlyPart, remotePath = std::move(remotePath), preview, reports, includeMetadata, checksum, folderCap, removeUnsplit = request_.removeUnsplit]() mutable {
        UploadPlan plan{PlanError::unreadable};
        try {
            if (savedRequest.valid()) static_cast<void>(savedRequest.get());
            const auto stop = run->stop.get_token();
            if (!inspected) inspected = inspectUploads(paths, stop);
            // Materialise the immutable file/part manifests once. Resolve accounts lazily on the GUI thread.
            plan = partMiB ? splitPlan(std::move(*inspected), partMiB, onlyPart, checksum, removeUnsplit, stop, remotePath, run->progress)
                           : prepareUploads(std::move(*inspected), splitFolder, stop, remotePath);
            if (splitFolder) plan = splitUploadFolders(std::move(plan), folderCap, stop);
            video::addReports(plan, preview, stop, includeMetadata, reports);
            if (!partMiB) (void)cleanup::prepare(plan, false, false, run->removeUploaded, stop);
        } catch (const std::exception&) { plan = {PlanError::unreadable}; }
        QMetaObject::invokeMethod(this, [this, run, plan = std::move(plan)]() mutable {
            if (allocation_ != run || stopping_) return;
            if (plan.error == PlanError::tooMany || plan.items.size() + jobs_.size() > mega_service::uploadEntryLimit)
                return endAllocation(tr("The selected files exceed the upload queue limit."));
            if (plan.error == PlanError::conflict) return endAllocation(tr("A file with this name is already in the upload list."));
            if (plan.error != PlanError::none || plan.items.empty()) return endAllocation(tr("Some files could not be read."));
            run->items = std::move(plan.items);
            for (const auto& item : run->items) {
                const auto bytes = item.uploadBytes();
                if (bytes < 0 || bytes > std::numeric_limits<qint64>::max() - run->total)
                    return endAllocation(tr("The selected files exceed the upload queue limit."));
                run->total += bytes;
            }
            advanceAllocation();
        }, Qt::QueuedConnection);
    });
}

void UploadQueue::endAllocation(QString message)
{
    reservations_.reset();
    abandonCut(allocation_.get());
    allocation_.reset();
    spaceAccount_.clear();
    allocationMessage_ = std::move(message);
    emit allocationChanged();
}

void UploadQueue::cancelAllocation(bool keepParts)
{
    if (recoveringCut_ && !recoveryStop_.stop_requested()) {
        recoveryKeep_->store(keepParts);
        recoveryStop_.request_stop();
    }
    if (!allocation_) return;
    allocation_->keep->store(keepParts);
    allocation_->stop.request_stop();
    for (const auto& row : allocation_->rows) {
        auto* session = row.account.data();
        if (row.probing && session && session->revision_ == row.probeRevision && !session->uploading_)
            session->cancel();
    }
    endAllocation(tr("Upload cancelled."));
}

void UploadQueue::advanceAllocation()
{
    const auto run = allocation_;
    if (!run || stopping_) return;
    const auto resume = [this, run] { if (allocation_ == run) advanceAllocation(); };
    QElapsedTimer slice;
    slice.start();
    // Helpers.findFirstAccountWithSpace: alphabetical first fit, recheck promising snapshots
    // and unknowns, then revisit the skipped snapshots once. Never erase the persistent cache.
    while (run->next < run->items.size()) {
        if (slice.elapsed() >= 6) return QTimer::singleShot(0, this, resume);
        if (run->index == run->rows.size()) {
            if (run->secondPass && run->splitFolders && !run->items[run->next].tree.empty()) {
                // A verified account can have less free space than its snapshot.
                // Only repartition this uncommitted subtree. Preserve the prior reservations.
                qint64 largest = -1;
                for (const auto& candidate : run->rows)
                    largest = std::max(largest, candidate.verified - candidate.assigned);
                if (largest >= 0 && largest < run->items[run->next].uploadBytes()) {
                    auto parent = std::move(run->items[run->next]);
                    planner_.start([this, run, largest, parent = std::move(parent)]() mutable {
                        mega_service::UploadPlan children{mega_service::PlanError::none};
                        try {
                            const auto stop = run->stop.get_token();
                            children.items.push_back(std::move(parent));
                            children = mega_service::splitUploadFolders(std::move(children), largest, stop);
                            video::addReports(children, {}, stop, run->includeMetadata);
                            (void)cleanup::prepare(children, false, false, run->removeUploaded, stop);
                        } catch (const std::exception&) { children = {mega_service::PlanError::unreadable}; }
                        QMetaObject::invokeMethod(this, [this, run, children = std::move(children)]() mutable {
                            if (allocation_ != run || stopping_) return;
                            if (children.error != mega_service::PlanError::none || children.items.empty())
                                return endAllocation(tr("Some files could not be read."));
                            if (jobs_.size() + run->items.size() - 1 + children.items.size() > mega_service::uploadEntryLimit)
                                return endAllocation(tr("The selected files exceed the upload queue limit."));
                            auto pos = run->items.erase(run->items.begin() + run->next);
                            run->items.insert(pos, std::make_move_iterator(children.items.begin()),
                                             std::make_move_iterator(children.items.end()));
                            run->index = 0;
                            run->secondPass = false;
                            advanceAllocation();
                        }, Qt::QueuedConnection);
                    });
                    return;
                }
            }
            if (run->secondPass)
                return endAllocation(run->failed ? tr("Could not check the available space. Review the accounts in MegaDoctor.")
                                                 : tr("No account has enough free space."));
            run->secondPass = true;
            run->index = 0;
        }
        // A part and all its companions (TXT and/or SHA-1) must fit together.
        auto end = run->together ? run->items.size() : run->next + 1;
        qint64 required = run->together ? run->total : run->items[run->next].uploadBytes();
        while (end < run->items.size() && !run->items[end].generatedText.empty()) {
            const auto bytes = run->items[end++].uploadBytes();
            if (bytes < 0 || bytes > std::numeric_limits<qint64>::max() - required)
                return endAllocation(tr("The selected files exceed the upload queue limit."));
            required += bytes;
        }
        auto& row = run->rows[run->index];
        auto* account = row.account.data();
        // Avoid allocating a case-folded email for each full account on every later part.
        if (row.checked && (row.verified < row.assigned || row.verified - row.assigned < required)) {
            ++run->index;
            continue;
        }
        if (!account || account->shuttingDown_ || account->excluded_ || account->accountName().toCaseFolded() != row.name) {
            row.probing = false;
            ++run->index;
            continue;
        }
        if (row.released && row.verified >= required) {
            if (account->busy_) return QTimer::singleShot(50, this, resume);
            run->identities.remove(row.identity);
            row.checked = row.released = false;
            row.cached = row.verified;
        }
        if (!row.checked) {
            if (row.probing && account->revision_ != row.probeRevision) {
                row.probing = false;
                row.checked = run->failed = true;
                ++run->index;
                continue;
            }
            if (row.probing && account->busy_) return QTimer::singleShot(25, this, resume);
            if (!row.probing) {
                if (!run->secondPass && row.cached >= 0 && row.cached < required) {
                    ++run->index;
                    continue;
                }
                // A session with pending jobs is already reserved. Never interrupt its SDK operation.
                if (!account->busy() && !account->mfaRequired_ && (account->canUpload() ||
                    (!account->signedIn_ && account->imported()))) {
                    spaceAccount_ = account->accountName();
                    emit allocationChanged();
                    if (run != allocation_) return;
                    // Look ahead only when the batch needs more capacity. Reserve in the
                    // original order, irrespective of which quota request completes first.
                    auto remaining = run->total - run->assigned;
                    int inFlight = 0;
                    for (auto i = run->index; i < run->rows.size() && inFlight < 4; ++i) {
                        auto& candidate = run->rows[i];
                        auto* next = candidate.account.data();
                        if (!next || candidate.checked || candidate.released) continue;
                        if (i != run->index && (run->together || remaining <= 0 ||
                            run->next + 1 == run->items.size() || run->secondPass)) break;
                        if (i != run->index && candidate.cached >= 0 && candidate.cached < required) continue;
                        if (!candidate.probing) {
                            if (next->shuttingDown_ || next->busy() || next->excluded_ || next->mfaRequired_ ||
                                next->accountName().toCaseFolded() != candidate.name ||
                                !(next->canUpload() || (!next->signedIn_ && next->imported()))) continue;
                            candidate.probing = true;
#ifdef MB2_DESKTOP_TEST
                            if (next->allocationFixture_) next->allocationFixture_();
                            else if (next->uploadFixture_) { /* Synthetic sessions have a known quota. */ }
                            else
#endif
                            if (next->signedIn_) next->queryStorage();
                            else {
                                candidate.opened = true;
                                next->signInImported({});
                                emit allocationLoginStarted(next, QPrivateSignal{});
                            }
                            if (run != allocation_) return;
                            candidate.probeRevision = next->revision_;
                        }
                        // A synchronous result can be consumed before we speculate any further.
                        if (i == run->index && !next->busy_) break;
                        ++inFlight;
                        if (candidate.cached < 0 || candidate.cached >= remaining) break;
                        remaining -= candidate.cached;
                    }
                    return QTimer::singleShot(0, this, resume);
                }
            }
            // Imported estimates order the search but cannot authorize a reservation.
            const auto available = account->available_;
            row.probing = false;
            row.checked = true;
            if (account->canAppend() && !account->excluded_ && account->identity_ && available >= 0 &&
                !run->identities.contains(account->identity_)) {
                row.identity = account->identity_;
                row.folder = account->cloudRoot_;
                run->identities.insert(row.identity);
                row.verified = available - reserved(row.identity);
            } else if (available < 0 || !account->signedIn_) run->failed = true;
        }
        if (row.verified < row.assigned || row.verified - row.assigned < required) {
            // A stale snapshot must not turn a scan into thousands of idle native sessions.
            // Re-open this account only if a later, smaller item fits the verified amount.
            if (row.opened && !row.used && !row.released && account->signedIn_ && !account->busy()) {
                row.released = true;
                account->signOut();
            }
            ++run->index;
            continue;
        }
        row.used = true;
        row.assigned += required;
        run->assigned += required;
        while (run->next < end) run->items[run->next++].target = run->index;
        run->index = 0;
        run->secondPass = false;
    }
    // Recheck the complete batch against the current queue after asynchronous account probes.
    reservations_.reset();
    QList<AccountController*> owners;
    owners.reserve(static_cast<qsizetype>(run->rows.size()));
    bool replan = false;
    for (auto& row : run->rows) {
        auto* account = row.account.data();
        owners.append(account);
        if (!row.used) continue;
        if (!account || !account->canAppend() || account->excluded_ ||
            account->accountName().toCaseFolded() != row.name || account->identity_ != row.identity ||
            !row.folder || account->cloudRoot_ != row.folder || account->available_ < 0) {
            // Do not open a replacement session or follow an identity change.
            row.verified = -1;
            run->failed = true;
        } else {
            // A smaller remainder can still accommodate a later part or branch.
            row.verified = std::min<qint64>(row.verified, account->available_ - reserved(row.identity));
        }
        if (row.verified < row.assigned) replan = true;
    }
    if (replan) {
        // Only the uncommitted batch moves. Keep the original manifests and
        // checked quotas. Each retry strictly reduces at least one budget.
        for (auto& row : run->rows) {
            row.assigned = 0;
            row.used = false;
        }
        run->assigned = 0;
        run->next = run->index = 0;
        run->secondPass = false;
        return QTimer::singleShot(0, this, resume);
    }
    if (jobs_.size() + run->items.size() > mega_service::uploadEntryLimit) return endAllocation(tr("The selected files exceed the upload queue limit."));
    if (overlaps(run->items, owners, true)) return endAllocation(tr("A file with this name is already in the upload list."));
    if (run->materialize) {
        // Do not create parts for an allocation which cannot fit. Keep the
        // assigned quotas and recheck them once more after staging.
        run->materialize = false;
        spaceAccount_.clear();
        allocationMessage_ = tr("Preparing files…");
        emit allocationChanged();
        cleanup::Ready ready;
        auto saved = reserveParts(run.get(), run->items, owners, true, run->share, run->removeOriginal,
                                  run->removeUploaded, run->verifyParts, ready);
        cutter_.start([this, run, saved, ready, items = std::move(run->items)]() mutable {
            mega_service::UploadPlan plan{mega_service::PlanError::none, std::move(items)};
            cleanup::Pending pending;
            try {
                if (saved.valid()) static_cast<void>(saved.get());
                pending = cleanup::prepare(plan, true, run->removeOriginal, run->removeUploaded, run->stop.get_token(), run->progress, run->keep, ready, {}, run->verifyParts);
            } catch (const std::exception&) { plan.error = mega_service::PlanError::unreadable; }
            QMetaObject::invokeMethod(this, [this, run, plan = std::move(plan), pending = std::move(pending)]() mutable {
                cuttingBytes_.remove(run.get());
                if (allocation_ != run || stopping_) return;
                if (plan.error != mega_service::PlanError::none) return endAllocation(tr("Some files could not be read."));
                run->items = std::move(plan.items);
                run->next = run->items.size();
                run->pending = std::move(pending);
                advanceAllocation();
            }, Qt::QueuedConnection);
        });
        return;
    }
    enqueue(std::move(run->items), owners, run->share, true, std::move(run->pending), run.get());
    endAllocation({});
}

} // namespace mb2::desktop
