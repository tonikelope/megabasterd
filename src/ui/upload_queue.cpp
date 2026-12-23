#include "upload_queue.hpp"
#include <map>
#include "persistence/transfer_store.hpp"
#include "upload_cleanup.hpp"
#include "file_revision.hpp"
#include <QCoreApplication>
#include "desktop_preferences.hpp"
#include "link_clipboard.hpp"
#include "account_controller.hpp"
#include "transfer_controller.hpp"

#include <QFileInfo>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <limits>
#include <stdexcept>
#include <QUuid>
#include <QMetaObject>
#include <QLocale>
#include <QScopedValueRollback>
#include <algorithm>

namespace mb2::desktop {
namespace {
enum Role { FileName = Qt::UserRole + 1, Destination, Size, Held, Owner, Detached, Interrupted, Identifier, Sharing, Confirmed, Frozen, PublishedFile, RemoteFolder, Cleanup, VideoId, IsFolder, VideoLabels };
}

// Each plan owns its preview until it commits or fails. Keep model work on the
// GUI thread, even when the last reference is released by a cancelled worker.
cleanup::Progress UploadQueue::splitProgress()
{
    auto lifetime = std::shared_ptr<QObject>(new QObject, [](QObject* object) { object->deleteLater(); });
    auto rows = std::make_shared<QList<QPersistentModelIndex>>();
    connect(lifetime.get(), &QObject::destroyed, this, [this, rows] {
        for (auto it = rows->crbegin(); it != rows->crend(); ++it)
            if (it->isValid()) splitRows_.removeRow(it->row());
    });
    using Key = std::pair<std::filesystem::path, int>;
    return [this, lifetime, rows, indices = std::map<Key, int>{}, timer = QElapsedTimer{},
            lastRow = -1, lastPhase = cleanup::Phase::waiting]
           (const mega_service::UploadItem& item, cleanup::Phase phase, double value) mutable {
        const auto [it, added] = indices.try_emplace({item.source, item.part.index}, int(indices.size()));
        // Throttle only repeated byte counts. A resumed part can start at any percentage.
        if (lastRow == it->second && lastPhase == phase && value > 0 && value < 1 &&
            timer.isValid() && timer.elapsed() < 100) return;
        lastRow = it->second;
        lastPhase = phase;
        timer.start();
        const auto name = added ? video::uploadName(item) : QString{};
        QMetaObject::invokeMethod(this, [this, rows, row = it->second, name, bytes = item.part.bytes,
                                         phase, value, added] {
            if (added) {
                auto* entry = new QStandardItem(name);
                entry->setData(QLocale{}.formattedDataSize(bytes), Qt::UserRole + 1);
                entry->setData(int(phase), Qt::UserRole + 2);
                entry->setData(value, Qt::UserRole + 3);
                splitRows_.appendRow(entry);
                rows->append(QPersistentModelIndex(entry->index()));
                return;
            }
            splitRows_.setItemData(rows->at(row), {{Qt::UserRole + 2, int(phase)}, {Qt::UserRole + 3, value}});
        }, Qt::QueuedConnection);
    };
}

UploadQueue::UploadQueue(QObject* parent) : QAbstractListModel(parent)
{
    connect(this, &UploadQueue::selectionChanged, this, &UploadQueue::selectionTextChanged);
    connect(this, &UploadQueue::selectionChanged, this, &UploadQueue::remoteRootChanged);
    splitRows_.setItemRoleNames({{Qt::DisplayRole, "pieceName"}, {Qt::UserRole + 1, "pieceSize"},
                                 {Qt::UserRole + 2, "piecePhase"}, {Qt::UserRole + 3, "pieceProgress"}});
    connect(this, &UploadQueue::changed, this, [this] { reservations_.reset(); });
    meterTimer_.setInterval(250);
    connect(&meterTimer_, &QTimer::timeout, this, [this] {
        const auto now = TransferMeter::Clock::now();
        const auto active = running_;
        for (auto* account : active) account->refreshUploadProgress(now);
    });
    storage_.setMaxThreadCount(1);
    storage_.setExpiryTimeout(2000);
    cutter_.setMaxThreadCount(1);
    cutter_.setExpiryTimeout(2000);
    planner_.setMaxThreadCount(2);
    planner_.setExpiryTimeout(2000);
}

UploadQueue::~UploadQueue()
{
    recoveryClosing_.store(true);
    recoveryStop_.request_stop();
    inspectionStop_.request_stop();
    planner_.waitForDone();
    cutter_.waitForDone();
    storage_.waitForDone();
}

void UploadQueue::copyVideoReport(const QString& selection) const
{
    if (!video_.text.isEmpty()) AppClipboard::copy(selection.isEmpty() ? video_.text : selection);
}

imports::Resolver UploadQueue::importResolver() const
{
#ifdef MB2_DESKTOP_TEST
    if (resolveFixture_) return resolveFixture_;
#endif
    return imports::resolver({});
}

QString UploadQueue::importName() const
{
    if (!importingLinks() || !selection_) return {};
    QStringList names;
    for (const auto& source : selection_->sources) {
        if (names.size() == 3) break;
        if (source.remote) names.append(QString::fromStdString(source.remote->info.name));
    }
    auto text = names.join(QStringLiteral(", "));
    if (selection_->sources.size() > 3) text += QStringLiteral("…");
    return text;
}

bool UploadQueue::selectionFits(QObject* target, qint64 bytes)
{
    const auto* account = qobject_cast<AccountController*>(target);
    if (!account || account->queue_ != this || !selection_ || bytes < 0) return false;
    return account->available_ < 0 || account->available_ - reserved(account->identity_) >= bytes;
}

qint64 UploadQueue::smallestFile() const
{
    if (!selection_ || selection_->sources.empty() || selection_->folders || importingLinks()) return 0;
    qint64 smallest = selection_->sources.front().part.sourceBytes;
    for (const auto& source : selection_->sources) smallest = std::min<qint64>(smallest, source.part.sourceBytes);
    return smallest;
}

qint64 UploadQueue::largestFile() const
{
    if (!selection_ || selection_->folders || importingLinks()) return 0;
    qint64 largest = 0;
    for (const auto& source : selection_->sources) largest = std::max<qint64>(largest, source.part.sourceBytes);
    return largest;
}

void UploadQueue::clearSelection()
{
    inspectionStop_.request_stop();
    inspecting_ = false;
    selection_.reset();
    review_.clear();
    reports_.clear();
    reportBytes_ = 0;
    reviewed_ = {};
    selectionFiles_.clear();
    selectionText_.clear();
    if (videoSelected_ || folderVideos_ || !video_.text.isEmpty()) {
        video_ = {};
        videoSelected_ = folderVideos_ = false;
        emit metadataChanged();
    }
    emit selectionChanged();
}

QString UploadQueue::selectedName() const
{
    if (selectedSources() != 1 || importingLinks()) return {};
    return QString::fromStdU16String(selection_->sources.front().path.filename().u16string());
}

bool UploadQueue::editDraft()
{
    if (!selection_ || importingLinks() || stopping_ || !review_.any()) return false;
    auto original = reviewed_.original;
    if (!original) original = std::make_shared<const mega_service::UploadSelection>(std::move(*selection_));
    auto files = selectionFiles_;
    inspectSelection(files, {std::move(original), review_.mask(), files, reviewed_.remoteRoot}, true);
    return true;
}

void UploadQueue::appendDraft(const QList<QUrl>& files)
{
    using namespace mega_service;
    if (!selection_ || importingLinks() || stopping_ || inspecting_) return;
    QList<QUrl> combined = selectionFiles_;
    QSet<QUrl> seen(combined.cbegin(), combined.cend());
    std::vector<std::filesystem::path> paths;
    for (const auto& file : files) {
        if (!file.isLocalFile() || seen.contains(file)) continue;
        seen.insert(file);
        combined.append(file);
        paths.emplace_back(file.toLocalFile().toStdU16String());
    }
    if (paths.empty()) return;
    auto original = reviewed_.original;
    if (!original) original = std::make_shared<const UploadSelection>(*selection_);
    inspecting_ = true;
    selectionText_ = tr("Preparing files…");
    inspectionStop_.request_stop();
    inspectionStop_ = core::StopSource{};
    emit selectionChanged();
    planner_.start([this, combined, paths = std::move(paths), original, stop = inspectionStop_.get_token()] {
        std::shared_ptr<UploadSelection> merged;
        try {
            auto extra = inspectUploads(paths, stop);
            if (extra.error == PlanError::none &&
                extra.bytes <= std::numeric_limits<qint64>::max() - original->bytes) {
                merged = std::make_shared<UploadSelection>(*original);
                merged->files += extra.files;
                merged->folders += extra.folders;
                merged->bytes += extra.bytes;
                for (auto& src : extra.sources) merged->sources.push_back(std::move(src));
            }
        } catch (const std::exception&) { merged.reset(); }
        QMetaObject::invokeMethod(this, [this, stop, combined, merged] {
            if (stop.stop_requested() || stopping_) return;
            inspecting_ = false;
            if (!merged) {
                selectionText_ = tr("Some files could not be read.");
                emit selectionChanged();
                return;
            }
            auto checked = review_.mask();
            checked.resize(merged->files + merged->folders, true);
            inspectSelection(combined, {merged, std::move(checked), combined, {}});
        }, Qt::QueuedConnection);
    });
}

bool UploadQueue::beginReview()
{
    if (!selection_ || importingLinks() || stopping_) return false;
    return review_.load(reviewed_.original ? *reviewed_.original : *selection_, reviewed_.checked);
}

bool UploadQueue::setDraftRoot(const QString& name)
{
    if (!canNameFolder() || inspecting_ || stopping_ || (!name.isEmpty() && !validFolderName(name))) return false;
    const auto normalized = name.normalized(QString::NormalizationForm_C);
    if (normalized == reviewed_.remoteRoot) return true;
    if (!reviewed_.original) {
        reviewed_.original = std::make_shared<const mega_service::UploadSelection>(*selection_);
        reviewed_.files = selectionFiles_;
        reviewed_.checked = review_.mask();
    }
    reviewed_.remoteRoot = normalized;
    selection_->remoteRoot = normalized.toStdString();
    emit remoteRootChanged();
    return true;
}

bool UploadQueue::validFolderName(const QString& name) const
{
    return mega_service::validUploadRoot(name.normalized(QString::NormalizationForm_C).toStdString());
}

bool UploadQueue::applyReview(const QString& name)
{
    if (!canReview() || !review_.any() || stopping_ ||
        (!name.isEmpty() && (!canNameFolder() || !validFolderName(name)))) return false;
    auto original = reviewed_.original;
    if (!original) original = std::make_shared<const mega_service::UploadSelection>(std::move(*selection_));
    const auto files = selectionFiles_;
    inspectSelection(files, {std::move(original), review_.mask(), files, name.normalized(QString::NormalizationForm_C)});
    return true;
}

bool UploadQueue::parkReview()
{
    // At most one draft is open in the account browser. Its mask refers
    // to the original snapshot, never to the order of a later directory walk.
    parked_ = reviewed_;
    return bool(parked_.original);
}

void UploadQueue::inspect(const QList<QUrl>& files, bool resumeReview)
{
    if (!resumeReview) return inspectSelection(files, {});
    auto previous = std::exchange(parked_, {});
    if (!previous.original || previous.files != files) {
        clearSelection();
        selectionText_ = tr("Some files could not be read.");
        emit selectionChanged();
        return;
    }
    inspectSelection(files, std::move(previous));
}

void UploadQueue::inspectSelection(const QList<QUrl>& files, Reviewed review, bool inlineEdit)
{
    using namespace mega_service;
    // Inline edits and appends reuse the exact same inspected manifest for prior files.
    const bool extending = review.original && files.size() > selectionFiles_.size() &&
                           files.mid(0, selectionFiles_.size()) == selectionFiles_;
    const auto cached = inlineEdit || extending ? reports_ : video::Reports{};
    if (!inlineEdit) {
        clearSelection();
        reports_ = cached;
        for (const auto& saved : cached) reportBytes_ += static_cast<qsizetype>(saved->compressedReport.size());
    }
    else {
        inspectionStop_.request_stop();
        selection_.reset();
        video_ = {};
        videoSelected_ = folderVideos_ = false;
        emit metadataChanged();
    }
    if (files.isEmpty() || stopping_) return;
    reviewed_ = std::move(review);
    selectionFiles_ = files;
    inspecting_ = true;
    inspectionStop_ = core::StopSource{};
    selectionText_ = tr("Preparing files…");
    emit selectionChanged();
    const bool remote = importingLinks();
    planner_.start([this, files, remote, inlineEdit, cached, reviewed = reviewed_, resolve = remote ? importResolver() : imports::Resolver{},
                    stop = inspectionStop_.get_token()] {
        UploadSelection selection{PlanError::unreadable};
        try {
            if (reviewed.original) {
                selection = filterUploads(*reviewed.original, reviewed.checked, stop);
                selection.remoteRoot = reviewed.remoteRoot.toStdString();
                if (!selection.validRoot()) selection = {PlanError::unreadable};
            } else if (remote) selection = imports::inspect(files, resolve, stop);
            else {
                std::vector<std::filesystem::path> paths;
                for (const auto& file : files) {
                    if (stop.stop_requested()) return;
                    if (!file.isLocalFile()) break;
                    paths.emplace_back(file.adjusted(QUrl::StripTrailingSlash).toLocalFile().toStdU16String());
                }
                if (paths.size() == static_cast<std::size_t>(files.size())) {
                    QElapsedTimer timer;
                    timer.start();
                    selection = inspectUploads(paths, stop, [&](std::size_t filesSeen, std::size_t foldersSeen, qint64 bytes) {
                        if (timer.elapsed() < 150) return;
                        timer.restart();
                        QMetaObject::invokeMethod(this, [this, stop, filesSeen, foldersSeen, bytes] {
                            if (stop.stop_requested() || !inspecting_) return;
                            selectionText_ = tr("Preparing files…") + QStringLiteral("   ") +
                                UploadReview::describe(int(filesSeen), int(foldersSeen), bytes);
                            emit selectionTextChanged();
                        }, Qt::QueuedConnection);
                    });
                }
            }
        } catch (const std::exception&) {}
        if (stop.stop_requested()) return;
        std::shared_ptr<UploadReview::Prepared> prepared;
        if (!inlineEdit && !remote && selection.error == PlanError::none) {
            try {
                prepared = UploadReview::prepare(reviewed.original ? *reviewed.original : selection, reviewed.checked, stop);
            } catch (const std::exception&) {}
            if (stop.stop_requested()) return;
            if (!prepared) selection = {PlanError::unreadable};
        }
        bool single = false, children = false;
        if (!remote && selection.error == PlanError::none) {
            for (const auto& source : selection.sources) {
                if (stop.stop_requested()) return;
                if (source.branches.empty()) {
                    if (!single) single = video::likelyVideo(QString::fromStdU16String(source.path.filename().u16string()));
                } else if (!children) {
                    children = std::ranges::any_of(source.branches, [](const auto& branch) {
                        return !branch.entries.empty() && !branch.entries.front().directory &&
                            video::likelyVideo(QString::fromStdU16String(branch.entries.front().relative.u16string()));
                    });
                }
            }
        }
        if ((single || children) && video::probeExecutable().isEmpty()) single = children = false;
        const auto probe = single && selection.sources.size() == 1 ?
            QString::fromStdU16String(selection.sources.front().path.u16string()) : QString{};
        // Use the original manifest order, independent of sorting, selection and collapsed branches.
        QList<QPair<int, QString>> probes;
        if (!remote && selection.error == PlanError::none && !video::probeExecutable().isEmpty()) {
            int node = 0;
            const auto& original = reviewed.original ? *reviewed.original : selection;
            for (const auto& source : original.sources) {
                if (stop.stop_requested()) return;
                const auto add = [&](const std::filesystem::path& path) {
                    const auto name = QString::fromStdU16String(path.u16string());
                    if (video::likelyVideo(name)) probes.append(qMakePair(node, name));
                };
                if (source.branches.empty()) add(source.path);
                ++node;
                for (const auto& branch : source.branches) {
                    for (const auto& entry : branch.entries) {
                        if (stop.stop_requested()) return;
                        if (!entry.directory && entry.relative.has_extension() &&
                            video::likelyVideo(QString::fromStdU16String(entry.relative.filename().u16string())))
                            probes.append(qMakePair(node, QString::fromStdU16String((source.path / entry.relative).u16string())));
                        ++node;
                    }
                }
            }
        }
        QMetaObject::invokeMethod(this, [this, stop, single, children, prepared = std::move(prepared), selection = std::move(selection)]() mutable {
            if (stop.stop_requested()) return;
            inspecting_ = false;
            if (selection.error == PlanError::none) {
                selectionText_ = UploadReview::describe(static_cast<int>(selection.files),
                    static_cast<int>(selection.folders), selection.bytes);
                selection_.emplace(std::move(selection));
                if (prepared) review_.install(std::move(prepared));
                videoSelected_ = single;
                folderVideos_ = children;
                if (single || children) emit metadataChanged();
            } else {
                selectionText_ = selection.error == PlanError::tooMany ? tr("The selected files exceed the upload queue limit.") :
                    selection.error == PlanError::conflict ? tr("A file with this name is already in the upload list.") :
                    importingLinks() ? tr("Could not read the MEGA links.") : tr("Some files could not be read.");
            }
            emit selectionChanged();
        }, Qt::QueuedConnection);
        // Keep optional metadata independent from file selection, split defaults and upload readiness.
        video::HeaderCache headers(16 * 1024 * 1024);
        for (const auto& [node, path] : probes) {
            if (stop.stop_requested()) return;
            if (const auto saved = cached.value(path); saved && path != probe) {
                if (!inlineEdit) QMetaObject::invokeMethod(this, [this, stop, node = node, saved] {
                    if (!stop.stop_requested() && selection_) review_.setVideoLabels(node, video::labelsFromPrefix(saved->labels));
                }, Qt::QueuedConnection);
                continue;
            }
            video::Metadata info;
            try { info = video::read(path, stop, &headers); } catch (const std::exception&) {}
            if (stop.stop_requested()) return;
            const auto snapshot = video::snapshot(info);
            QMetaObject::invokeMethod(this, [this, stop, node = node, path = path, selected = path == probe,
                                            snapshot, info = std::move(info)]() mutable {
                if (stop.stop_requested() || !selection_) return;
                review_.setVideoLabels(node, info.labels);
                if (const auto previous = reports_.take(path))
                    reportBytes_ -= static_cast<qsizetype>(previous->compressedReport.size());
                const auto bytes = snapshot ? static_cast<qsizetype>(snapshot->compressedReport.size()) : 0;
                if (snapshot && bytes <= 32 * 1024 * 1024 - reportBytes_) {
                    reportBytes_ += bytes;
                    reports_.insert(path, snapshot);
                }
                if (selected) {
                    videoSelected_ = !info.text.isEmpty();
                    video_ = std::move(info);
                    emit metadataChanged();
                }
            }, Qt::QueuedConnection);
        }
    });
}

static QString remoteName(const mega_service::UploadItem& file)
{
    return video::uploadName(file);
}

static QString remoteJobPath(const mega_service::UploadItem& file)
{
    if (file.remoteDirectory.empty()) return remoteName(file);
    return QString::fromStdString(mega_service::canonicalUploadName(file.remoteDirectory)) + u'/' + remoteName(file);
}

void UploadQueue::discardFailure(const QString& id)
{
    const auto key = id.toLatin1();
    if (!failedPlans_.remove(key)) return;
    persist([key](UploadJournal& journal) {
        for (const auto& draft : journal.cuts()) {
            if (draft.records.empty() || draft.records.front()->id != key) continue;
            for (const auto& [source, version] : draft.versions) {
                std::vector<const mega_service::UploadItem*> parts;
                for (const auto& record : draft.records)
                    if (record->file.source == source && record->file.part.count > 1) parts.push_back(&record->file);
                cleanup::discardCheckpoint(source, version, parts);
            }
        }
        journal.forgetCut(key);
    });
}

void UploadQueue::recoverCuts(UploadJournal& journal, const cleanup::Progress& progress)
{
    auto cuts = journal.cuts();
    if (cuts.empty()) return;
    QMetaObject::invokeMethod(this, [this] {
        recoveringCut_ = true;
        allocationMessage_ = tr("Preparing files…");
        emit allocationChanged();
    }, Qt::QueuedConnection);
    for (auto& draft : cuts) {
        if (recoveryClosing_.load()) break;
        if (!draft.request.id.isEmpty()) {
            auto& r = draft.request;
            bool valid = true;
            for (qsizetype i = 0; i < r.files.size(); ++i) {
                if (r.selection && r.selection->sources.at(size_t(i)).remote) continue;
                const auto path = std::filesystem::path(r.files[i].adjusted(QUrl::StripTrailingSlash).toLocalFile().toStdU16String());
                auto stamp = detail::fileVersion(path);
                std::string identity;
                if (stamp.empty()) stamp = detail::directoryVersion(path, identity);
                if (stamp.empty() || stamp != r.versions[i].toStdString()) { valid = false; break; }
            }
            QMetaObject::invokeMethod(this, [this, request = std::move(r), valid] {
                if (valid) pendingRequests_.append(request);
                else {
                    storageWarning_ = tr("Some files could not be read.");
                    failedPlans_.insert(request.id);
                    emit recoveryFailed(QString::fromLatin1(request.id), request.files.front().fileName(), storageWarning_);
                }
            }, Qt::QueuedConnection);
            continue;
        }
        const auto id = draft.records.front()->id;
        // Never apply saved deletion permissions to a replacement of the same size and timestamp.
        bool changedSource = false, unavailable = false;
        QElapsedTimer retry;
        retry.start();
        for (const auto& [source, expected] : draft.versions) {
            auto current = detail::fileVersion(source);
            // Windows can deny the metadata handle briefly after process exit.
            // Bound the delay per batch, on the storage worker, not per file.
            while (current.empty() && retry.elapsed() < 1500 && !recoveryStop_.stop_requested()) {
                QThread::msleep(25);
                current = detail::fileVersion(source);
            }
            if (recoveryStop_.stop_requested()) break;
            unavailable = current.empty();
            changedSource = !unavailable && current != expected;
            if (unavailable || changedSource) break;
        }
        if (recoveryClosing_.load()) break;
        if (changedSource || unavailable) {
            const auto sourceName = QString::fromStdU16String(draft.records.front()->file.source.filename().u16string());
            qWarning("Split recovery: source %s", unavailable ? "unavailable, plan retained" : "replaced, plan rejected");
            QMetaObject::invokeMethod(this, [this, unavailable, id, sourceName] {
                failedPlans_.insert(id);
                emit recoveryFailed(QString::fromLatin1(id), sourceName, tr("Some files could not be read."));
                storageWarning_ = unavailable
                    ? tr("The upload list could not be restored. Your saved data has been preserved.")
                    : tr("Some files could not be read.");
                emit changed();
            }, Qt::QueuedConnection);
            continue;
        }
        mega_service::UploadPlan plan{};
        std::set<size_t> sent;
        for (const auto& job : draft.records) {
            if (draft.delivered.contains(job->id)) sent.insert(plan.items.size());
            plan.items.push_back(job->file);
            if (job->file.part.count > 1) progress(job->file, cleanup::Phase::waiting, 0);
        }
        auto pending = cleanup::prepare(plan, true, draft.removeOriginal, draft.removeUploaded,
                                        recoveryStop_.get_token(), progress, recoveryKeep_, {}, sent, draft.verifyParts);
        std::erase_if(draft.records, [&](const auto& job) {
            if (!draft.delivered.contains(job->id)) return false;
            draft.frozen.remove(job->id);
            return true;
        });
        if (recoveryClosing_.load()) break;
        if (!pending || recoveryStop_.stop_requested() || plan.error != mega_service::PlanError::none) {
            // Lost access to a temporary file or a full disk must not erase the
            // authenticated plan. Only explicit cancellation retires it here.
            if (recoveryStop_.stop_requested()) journal.forgetCut(id);
            else qWarning("Split recovery deferred, plan status %d", int(plan.error));
            if (!recoveryStop_.stop_requested()) QMetaObject::invokeMethod(this, [this, id] {
                failedPlans_.insert(id);
                emit recoveryFailed(QString::fromLatin1(id), {}, tr("Some files could not be read."));
                storageWarning_ = tr("Some files could not be read.");
                emit changed();
            }, Qt::QueuedConnection);
            continue;
        }
        std::vector<std::function<bool()>> retire;
        for (size_t i = 0; i < plan.items.size(); ++i) {
            auto job = std::make_shared<SavedUpload>(*draft.records.at(i));
            job->file = std::move(plan.items[i]);
            if (job->file.retireOriginal) retire.push_back(std::move(job->file.retireOriginal));
            draft.records[i] = std::move(job);
        }
        journal.append(draft.records, draft.frozen, {}, id);
        cleanup::accept(pending);
        for (const auto& action : retire) {
            bool removed = false;
            try { removed = action(); } catch (const std::exception&) {}
            if (!removed) QMetaObject::invokeMethod(this, [this] {
                storageWarning_ = QCoreApplication::translate("UploadOptions", "Local file kept");
                emit changed();
            }, Qt::QueuedConnection);
        }
    }
}

void UploadQueue::openJournal(QString path, std::filesystem::path historyPath)
{
    if (durable_ || stopping_ || path.isEmpty()) return;
    durable_ = restoring_ = true;
    trackResults_ = !historyPath.empty();
    emit changed();
    storage_.start([this, path = std::move(path), historyPath = std::move(historyPath), progress = splitProgress()] {
        std::vector<UploadRecord> saved;
        QSet<QByteArray> frozen;
        try {
            auto journal = std::make_unique<UploadJournal>(path);
            try { recoverCuts(*journal, progress); }
            catch (const std::exception&) {
                qWarning("Split journal recovery failed");
                QMetaObject::invokeMethod(this, [this] {
                    storageWarning_ = tr("The upload list could not be restored. Your saved data has been preserved.");
                    emit changed();
                }, Qt::QueuedConnection);
            }
            saved = journal->restore(&frozen);
            // A crash can land between the history commit and the journal erase.
            // Only a matching terminal upload can retire a started job.
            if (!historyPath.empty() && std::ranges::any_of(saved, [](const auto& job) { return job->started; })) {
                persistence::TransferStore results{historyPath};
                QList<QByteArray> retired;
                std::erase_if(saved, [&](const auto& job) {
                    if (!job->started || !results.hasUploadResult(job->id.toStdString())) return false;
                    retired.append(job->id);
                    return true;
                });
                journal->erase(retired);
            }
            journal_ = std::move(journal);
        } catch (const std::exception&) {}
        const bool ok = journal_ != nullptr;
        QMetaObject::invokeMethod(this, [this, saved = std::move(saved), frozen = std::move(frozen), ok] {
            if (recoveringCut_) {
                recoveringCut_ = false;
                allocationMessage_.clear();
                emit allocationChanged();
            }
            restoring_ = false;
            if (!ok) {
                storageWarning_ = tr("The upload list could not be restored. Your saved data has been preserved.");
            } else if (!saved.empty() && !stopping_) {
                beginInsertRows({}, 0, static_cast<int>(saved.size()) - 1);
                for (auto it = saved.rbegin(); it != saved.rend(); ++it)
                    jobs_.push_front({{}, *it, true, false, frozen.contains((*it)->id)});
                for (const auto& job : saved) reconnect_.insert(job->id);
                endInsertRows();
                emit restored();
            }
            if (saved.empty() && !pendingRequests_.empty()) emit restored();
            emit changed();
        }, Qt::QueuedConnection);
    });
}

UploadStart UploadQueue::persist(std::function<void(UploadJournal&)> operation, UploadRecord starting,
                                 std::function<void(bool)> acknowledged)
{
    if (!durable_) {
        if (acknowledged) acknowledged(true);
        return {};
    }
    auto completed = std::make_shared<std::promise<UploadWriters>>();
    auto ready = completed->get_future().share();
    storage_.start([this, completed, operation = std::move(operation), starting = std::move(starting),
                    acknowledged = std::move(acknowledged)]() mutable {
        bool saved = false;
        try {
            if (!journal_) throw std::runtime_error("Upload journal unavailable");
            operation(*journal_);
            completed->set_value(starting ? UploadWriters{journal_->receiptWriter(*starting, true),
                                                          journal_->checkpoints(*starting)} : UploadWriters{});
            saved = true;
        } catch (const std::exception&) {
            completed->set_exception(std::current_exception());
        }
        // Release staged files on this worker before the UI can offer a retry.
        operation = {};
        if (!saved || acknowledged) {
            QMetaObject::invokeMethod(this, [this, saved, acknowledged] {
                if (!saved) writeFailed_ = true;
                if (!saved) storageWarning_ = tr("Changes to the upload list could not be saved.");
                if (acknowledged) acknowledged(saved);
                if (!saved) emit changed();
            }, Qt::QueuedConnection);
        }
    });
    return ready;
}

void UploadQueue::dropRecords(QList<QByteArray> ids)
{
    if (!ids.isEmpty()) persist([ids = std::move(ids)](auto& journal) { journal.erase(ids); });
}

bool UploadQueue::overlaps(const std::vector<mega_service::UploadItem>& batch,
                           const QList<AccountController*>& accounts, bool cloudRoot, const UploadTarget* target) const
{
    // One account may be open in two sessions. Destination handles identify the actual folder.
    QHash<std::pair<quint64, quint64>, QSet<QString>> names;
    for (const auto& job : jobs_) names[{job.record->identity, job.record->destination}].insert(remoteJobPath(job.record->file));
    for (const auto& record : std::as_const(activeRecords_)) names[{record->identity, record->destination}].insert(remoteJobPath(record->file));
    for (const auto& item : batch) {
        const auto* account = accounts.at(static_cast<qsizetype>(item.target));
        const auto match = names.constFind({account->identity_, target ? target->handle : cloudRoot ? *account->cloudRoot_ : *account->currentFolder_});
        if (match != names.cend() && match->contains(remoteJobPath(item))) return true;
    }
    return false;
}

int UploadQueue::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : count(); }

QHash<int, QByteArray> UploadQueue::roleNames() const
{
    return {{FileName, "uploadFile"}, {Destination, "destination"}, {Size, "sizeText"}, {Held, "held"}, {Owner, "uploadOwner"}, {Detached, "savedJob"},
            {Interrupted, "interruptedJob"}, {Identifier, "uploadId"}, {Sharing, "shareAfterUpload"},
            {Confirmed, "confirmedNodes"}, {Frozen, "uploadFrozen"}, {PublishedFile, "publishedFile"}, {RemoteFolder, "remoteFolder"}, {Cleanup, "uploadCleanup"},
            {VideoId, "uploadVideoId"}, {VideoLabels, "uploadVideoLabels"}, {IsFolder, "uploadFolder"}};
}

QVariant UploadQueue::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= count()) return {};
    const auto& job = jobs_[index.row()];
    const auto& record = *job.record;
    switch (role) {
    case Qt::DisplayRole:
    case FileName:
        return remoteName(record.file);
    case IsFolder: return !record.file.tree.empty();
    case RemoteFolder: return record.folder;
    case VideoLabels: return record.file.video ? video::labelsFromPrefix(record.file.video->labels) : QStringList{};
    case VideoId: return !job.awaitingCommit && record.file.video ? QString::fromLatin1(record.id) : QString{};
    case Cleanup: return job.awaitingCommit ? QVariantMap{} : cleanupInfo(job.record);
    case Destination: {
        return job.account ? job.account->accountName() + u' ' + record.folder : record.folder;
    }
    case Size: return QLocale{}.formattedDataSize(record.file.uploadBytes());
    case Detached: return job.detached;
    case Interrupted: return job.detached && record.started;
    case Sharing: return record.shareAfterUpload;
    case Confirmed: return int(record.confirmedCount());
    case PublishedFile: return record.publishedFile();
    case Identifier: return QString::fromLatin1(record.id);
    case Frozen: return job.frozen;
    case Held: return job.detached || job.frozen || (!job.explicitRetry && held_.contains(job.account));
    case Owner: return QVariant::fromValue(static_cast<QObject*>(job.account.data()));
    default: return {};
    }
}

bool UploadQueue::completeSelection() const
{
    return selection_ && std::ranges::find(reviewed_.checked, false) == reviewed_.checked.end();
}

QVariantMap UploadQueue::cleanupInfo(const UploadRecord& record, bool active)
{
    if (!record || record->publishedFile() || !cleanup::eligible(record->file)) return {};
    const bool folder = !record->file.tree.empty();
    const bool enabled = !record->file.removeVersion.empty();
    // Never retrofit deletion onto files already published in a prior attempt.
    // Revocation remains possible through the last active transfer callback.
    if (folder && !enabled && (active || record->started || !record->receipts.empty())) return {};
    return {{"id", QString::fromLatin1(record->id)}, {"enabled", enabled}, {"folder", folder}};
}

UploadRecord UploadQueue::jobById(const QByteArray& id) const
{
    if (stopping_ || id.isEmpty()) return {};
    for (auto it = activeRecords_.cbegin(); it != activeRecords_.cend(); ++it) {
        const auto* owner = it.key();
        if (it.value()->id == id && owner->uploadRecord_ == it.value() && !owner->cleanupFinal_ &&
            !owner->shuttingDown_ && !owner->stop_.stop_requested()) return it.value();
    }
    for (const auto& job : jobs_)
        if (!job.awaitingCommit && job.record->id == id) return job.record;
    return {};
}

void UploadQueue::copyJobVideo(const QString& id) const
{
    if (const auto record = jobById(id.toLatin1())) {
        const auto text = video::reportText(record->file.video);
        if (!text.isEmpty()) AppClipboard::copy(text);
    }
}

bool UploadQueue::setUploadCleanup(const QString& id, bool enabled)
{
    const auto target = jobById(id.toLatin1());
    if (cleanupInfo(target, activeRecords_.key(target) != nullptr).isEmpty()) return false;
    if (enabled == !target->file.removeVersion.empty()) return true;
    if (!enabled) {
        // Revocation takes effect on the GUI thread before any disk write.
        changeCleanup(target, {});
        return true;
    }
    // A drive can be asleep or on a slow share. Never stat it on the GUI thread.
    planner_.start([this, target] {
        auto version = cleanup::sourceVersion(target->file);
        QMetaObject::invokeMethod(this, [this, target, version = std::move(version)]() mutable {
            if (jobById(target->id) != target) return;
            if (version.empty() || (!target->file.tree.empty() && activeRecords_.key(target))) {
                storageWarning_ = target->file.tree.empty()
                    ? QCoreApplication::translate("UploadOptions", "Local file kept")
                    : QCoreApplication::translate("UploadOptions", "Local folder kept");
                emit changed();
            } else changeCleanup(target, std::move(version));
        }, Qt::QueuedConnection);
    });
    return true;
}

void UploadQueue::changeCleanup(const UploadRecord& original, std::string version)
{
    auto updated = std::make_shared<SavedUpload>(*original);
    updated->file.removeVersion = std::move(version);
    const auto save = [updated](UploadJournal& journal) {
        journal.setRemoval(updated->id, updated->file.removeVersion);
    };
    for (auto it = activeRecords_.begin(); it != activeRecords_.end(); ++it) {
        if (it.value() != original) continue;
        auto* owner = it.key();
        it.value() = updated;
        owner->uploadRecord_ = updated;
        owner->cleanupSaved_ = persist(save);
        emit owner->stateChanged();
        return;
    }
    for (int row = 0; row < count(); ++row) {
        auto& job = jobs_[row];
        if (job.record != original) continue;
        job.record = updated;
        persist(save);
        emit dataChanged(index(row), index(row), {Cleanup});
        return;
    }
}

void UploadQueue::setLimit(int limit, int globalSlots)
{
    totalSlots_ = std::clamp(globalSlots, 1, core::SlotBudget::maximum);
    limit_ = std::clamp(limit, 1, std::min(10, totalSlots_));
    capacity_->distribute(totalSlots_, running());
    dispatch();
}

void UploadQueue::enqueue(std::vector<mega_service::UploadItem> jobs, const QList<AccountController*>& accounts,
                          bool shareAfterUpload, bool cloudRoot, cleanup::Pending parts, const void* batch, const UploadTarget* target)
{
    if (jobs.empty() || stopping_) return;
    if (!durable_) cleanup::accept(parts);
    const bool staged = durable_ && parts;
    QSet<QByteArray> ids;
    if (durable_) ids.reserve(static_cast<qsizetype>(jobs.size()));
    QSet<AccountController*> affected;
    std::vector<UploadRecord> added;
    QSet<QByteArray> frozenIds;
    added.reserve(jobs.size());
    std::vector<std::function<bool()>> retire;
    beginInsertRows({}, count(), count() + static_cast<int>(jobs.size()) - 1);
    for (auto& file : jobs) {
        auto* account = accounts.at(static_cast<qsizetype>(file.target));
        ++account->queuedUploads_;
        if (file.retireOriginal) retire.push_back(std::move(file.retireOriginal));
        affected.insert(account);
        auto folder = target ? target->path : cloudRoot ? QStringLiteral("/") : account->folderPath();
        if (!file.remoteDirectory.empty())
            folder = uploadPath(folder, QString::fromStdString(file.remoteDirectory));
        // Session-only accounts are recoverable by opaque SDK identity without saving their address.
        auto record = std::make_shared<SavedUpload>(SavedUpload{
            QUuid::createUuid().toRfc4122().toHex(), account->identity_, target ? target->handle : cloudRoot ? *account->cloudRoot_ : *account->currentFolder_,
            QString::fromLatin1(account->importId_), std::move(folder), std::move(file)});
        record->shareAfterUpload = shareAfterUpload && !record->file.remote;
        added.push_back(record);
        const bool frozen = account->preferences_ && account->preferences_->freezeUploads();
        if (frozen) frozenIds.insert(record->id);
        if (durable_) ids.insert(record->id);
        jobs_.push_back({account, std::move(record), false, false, frozen, staged});
    }
    endInsertRows();
    persist([this, added = std::move(added), frozenIds = std::move(frozenIds),
             retire = std::move(retire), parts = std::move(parts), cut = activeCuts_.take(batch)](auto& journal) {
        try { journal.append(added, frozenIds, {}, cut); }
        catch (...) {
            if (!cut.isEmpty()) journal.forgetCut(cut);
            throw;
        }
        // Only a committed batch owns the pieces. Until then the preparation
        // guard can roll them back if their source and identities still match.
        cleanup::accept(parts);
        // Only the first successful append may retire the verified original.
        // Never repeat this action when restoring or retrying a job.
        for (const auto& action : retire) {
            bool removed = false;
            try { removed = action(); } catch (const std::exception&) {}
            if (!removed) QMetaObject::invokeMethod(this, [this] {
                storageWarning_ = QCoreApplication::translate("UploadOptions", "Local file kept");
                emit changed();
            }, Qt::QueuedConnection);
        }
    }, {}, [this, staged, ids = std::move(ids)](bool saved) {
        if (staged || !saved) finishAppend(ids, saved);
    });
    for (auto* account : affected) {
        if (!account->uploading_ && !held_.contains(account)) account->message_ = tr("Waiting to upload");
        emit account->stateChanged();
    }
    emit changed();
    emit batchAdded();
    dispatch();
}

void UploadQueue::finishAppend(const QSet<QByteArray>& ids, bool saved)
{
    // Match the exact submission even after moves, cancellation or detachment.
    // An ordinary upload already taken by dispatch has its own markStarted
    // barrier. A staged upload must not start or expose retry data before commit.
    QSet<AccountController*> affected;
    for (int end = count() - 1; end >= 0;) {
        if (!ids.contains(jobs_[end].record->id)) {
            --end;
            continue;
        }
        int first = end;
        while (first && ids.contains(jobs_[first - 1].record->id)) --first;
        if (saved) {
            for (int row = first; row <= end; ++row) jobs_[row].awaitingCommit = false;
            emit dataChanged(index(first), index(end), {VideoId, Cleanup});
        } else {
            beginRemoveRows({}, first, end);
            for (int row = first; row <= end; ++row) {
                if (auto* account = jobs_[row].account.data()) {
                    if (--account->queuedUploads_ == 0) held_.remove(account);
                    affected.insert(account);
                }
            }
            jobs_.erase(jobs_.begin() + first, jobs_.begin() + end + 1);
            endRemoveRows();
        }
        end = first - 1;
    }
    for (auto* account : affected) {
        if (!account->uploading_ && !account->queuedUploads()) account->message_ = storageWarning_;
        emit account->stateChanged();
    }
    dispatch();
}

UploadQueue::Job UploadQueue::take(int row)
{
    beginRemoveRows({}, row, row);
    auto item = std::move(jobs_[row]);
    jobs_.erase(jobs_.begin() + row);
    if (item.account && --item.account->queuedUploads_ == 0) held_.remove(item.account);
    endRemoveRows();
    return item;
}

QVariantList UploadQueue::activeWorkers() const
{
    QVariantList result;
    result.reserve(running_.size());
    for (auto* worker : running_) result.append(QVariant::fromValue(worker));
    return result;
}

void UploadQueue::dispatch()
{
    if (suspended_ || stopping_ || dispatching_) return;
    QScopedValueRollback guard(dispatching_, true);
    // Prefer an idle destination on the first pass, then fill every free
    // position with the next eligible file, even on the same account.
    for (int pass = 0; pass < 2 && running() < limit_; ++pass) {
        for (int row = 0; row < count() && running() < limit_ && !suspended_ && !stopping_;) {
            // The journal serializes writes. Do not overtake staged parts or a retry before commit.
            if (jobs_[row].awaitingCommit) break;
            if (jobs_[row].detached || jobs_[row].frozen) { ++row; continue; }
            auto* account = jobs_[row].account.data();
            if (!account) {
                jobs_[row].detached = true;
                emit dataChanged(index(row), index(row));
                ++row;
                continue;
            }
            if ((!jobs_[row].explicitRetry && held_.contains(account)) || account->shuttingDown_ ||
                (account->busy_ && !account->uploading_) ||
                (!pass && (account->uploading_ || !account->parallel_.isEmpty()))) {
                ++row;
                continue;
            }
            // Never redirect a queued job if the session or destination changed unexpectedly.
            if (!account->signedIn_ || !account->currentFolder_ || account->identity_ != jobs_[row].record->identity) {
                detach(account);
                continue;
            }
            if (std::ranges::any_of(running_, [account](auto* worker) {
                    return worker->identity_ == account->identity_ && worker->uploadAccount() != account;
                })) {
                ++row;
                continue;
            }
            auto item = take(row);
            account = account->uploadWorker();
            running_.append(account);
            capacity_->distribute(totalSlots_, running());
            if (!meterTimer_.isActive()) meterTimer_.start();
            activeRecords_.insert(account, item.record);
            auto saved = persist([id = item.record->id, reset = item.resetProgress](auto& journal) {
                journal.markStarted(id, reset);
            }, item.record);
            account->beginUpload(std::move(item.record), std::move(saved));
            emit changed();
        }
    }
}

bool UploadQueue::restartActive(AccountController* account, const UploadRecord& original)
{
    if (!original || stopping_ || !account->signedIn_ || !account->currentFolder_ ||
        account->identity_ != original->identity || activeRecords_.value(account) != original) return false;
    // Keep the reservation and durable job ID. A crash here still requires an explicit restart.
    auto next = std::make_shared<SavedUpload>(*original);
    next->restored = next->started = true;
    beginInsertRows({}, 0, 0);
    running_.removeOne(account);
    capacity_->distribute(totalSlots_, running());
    if (running_.isEmpty()) meterTimer_.stop();
    activeRecords_.remove(account);
    auto* worker = account;
    if (worker->parallelOwner_) account = worker->parallelOwner_;
    ++account->queuedUploads_;
    jobs_.push_front({account, std::move(next), false, true, false, false, true});
    endInsertRows();
    worker->retireWorker();
    account->message_ = tr("Waiting to upload");
    emit changed();
    dispatch();
    return true;
}

void UploadQueue::finished(AccountController* account, bool published, bool interrupted, UploadRecord recovery,
                           std::shared_future<bool> resultSaved, bool missingSource)
{
    running_.removeOne(account);
    capacity_->distribute(totalSlots_, running());
    if (running_.isEmpty()) meterTimer_.stop();
    const auto record = activeRecords_.take(account);
    if (record && !stopping_ && interrupted) {
        // Session loss needs the same explicit restart as an interrupted process.
        auto retry = std::make_shared<SavedUpload>(recovery && recovery->id == record->id ? *recovery : *record);
        retry->restored = retry->started = true;
        beginInsertRows({}, 0, 0);
        jobs_.push_front({{}, std::move(retry), true});
        endInsertRows();
    } else if (record && (published || !stopping_)) {
        if (resultSaved.valid()) {
            // Wait off the GUI thread. If the history writer fails or disappears,
            // persist() reports the failure and the original stays recoverable.
            persist([id = record->id, saved = std::move(resultSaved)](UploadJournal& journal) {
                if (!saved.get()) throw std::runtime_error("Upload result not committed");
                journal.erase({id});
            });
        } else {
            dropRecords({record->id});
        }
    }
    if (account->parallelOwner_) {
        auto* worker = account;
        account = worker->parallelOwner_;
        if (!worker->shuttingDown_) worker->retireWorker();
    }
    if (stopping_) return;
    if (account->queuedUploads()) {
        if (!account->signedIn_ || !account->currentFolder_) detach(account);
        else if (!published && !(record && record->restored && missingSource)) {
            held_.insert(account);
            emit dataChanged(index(0), index(count() - 1), {Held});
        } else if (!account->uploading_) account->message_ = tr("Waiting to upload");
    }
    account->refreshAfterUploads();
    emit changed();
    dispatch();
}

bool UploadQueue::move(int from, int to)
{
    if (from < 0 || to < 0 || from >= count() || to >= count() || from == to) return false;
    if (!beginMoveRows({}, from, from, {}, to + (to > from ? 1 : 0))) return false;
    if (from < to) std::rotate(jobs_.begin() + from, jobs_.begin() + from + 1, jobs_.begin() + to + 1);
    else std::rotate(jobs_.begin() + to, jobs_.begin() + from, jobs_.begin() + from + 1);
    endMoveRows();
    if (durable_) {
        QList<QByteArray> order;
        for (const auto& item : jobs_) order.append(item.record->id);
        persist([order](auto& journal) { journal.reorder(order); });
    }
    return true;
}

bool UploadQueue::remove(int row)
{
    if (row < 0 || row >= count()) return false;
    auto job = take(row);
    dropRecords({job.record->id});
    if (job.account) {
        if (!job.account->queuedUploads() && !job.account->uploading_) job.account->message_.clear();
        emit job.account->stateChanged();
    }
    emit changed();
    return true;
}

void UploadQueue::detach(AccountController* account)
{
    for (auto& job : jobs_) {
        if (job.account != account) continue;
        job.account.clear();
        job.detached = true;
        --account->queuedUploads_;
    }
    held_.remove(account);
    if (count()) emit dataChanged(index(0), index(count() - 1));
    emit account->stateChanged();
    emit changed();
}

QStringList UploadQueue::folderContents(const QString& id) const
{
    const auto key = id.toLatin1();
    QStringList names;
    for (const auto& job : jobs_) {
        if (job.record->id != key) continue;
        for (const auto& file : job.record->file.tree)
            if (!file.directory) names.append(QString::fromStdU16String(file.relative.generic_u16string()));
        break;
    }
    return names;
}

int UploadQueue::matchingSession(const QString& id, const QVariantList& sessions) const
{
    const auto key = id.toLatin1();
    auto job = std::ranges::find_if(jobs_, [&](const Job& item) { return item.record->id == key; });
    return job == jobs_.end() ? -1 : findSession(job->record, sessions);
}

int UploadQueue::findSession(const UploadRecord& record, const QVariantList& sessions) const
{
    int match = -1;
    for (qsizetype i = 0; i < sessions.size(); ++i) {
        auto* account = qobject_cast<AccountController*>(sessions.at(i).value<QObject*>());
        if (!account || account->queue_ != this) continue;
        if (account->signedIn_ && account->identity_ == record->identity) return static_cast<int>(i);
        if (!account->signedIn_ && !account->importId_.isEmpty() &&
            account->importId_ == record->importId.toLatin1()) match = static_cast<int>(i);
    }
    return match;
}

QVariantMap UploadQueue::retryInfo(QObject* model, const QString& id, const QVariantList& sessions) const
{
    auto* results = qobject_cast<TransferController*>(model);
    const auto record = results ? results->retryUploadRecord(id) : UploadRecord{};
    if (!record) return {};
    return {{QStringLiteral("owner"), findSession(record, sessions)},
            {QStringLiteral("folder"), record->folder}, {QStringLiteral("remote"), bool(record->file.remote)},
            {QStringLiteral("publishedFile"), record->publishedFile()},
            {QStringLiteral("confirmed"), int(record->confirmedCount())}};
}

QString UploadQueue::retryFinished(QObject* model, const QString& id, QObject* selected, bool share)
{
    auto* results = qobject_cast<TransferController*>(model);
    auto* account = qobject_cast<AccountController*>(selected);
    const auto original = results ? results->retryUploadRecord(id) : UploadRecord{};
    if (stopping_ || restoring_ || !original || !account || account->queue_ != this ||
        !account->canAppend() || !original->identity || original->identity != account->identity_)
        return AccountController::tr("This action is unavailable in the current session.");
    if (count() >= static_cast<int>(mega_service::uploadEntryLimit)) return tr("The selected files exceed the upload queue limit.");

    // A user may now be browsing a different folder. Bind to the original parent and exact part.
    const auto name = remoteJobPath(original->file);
    const auto conflict = [&](const UploadRecord& record) {
        return record->identity == original->identity && record->destination == original->destination &&
               remoteJobPath(record->file) == name;
    };
    if (std::ranges::any_of(activeRecords_, conflict) ||
        std::ranges::any_of(jobs_, [&](const Job& job) { return conflict(job.record); }))
        return AccountController::tr("A file with this name is already in the upload list.");

    // A terminal result has no reservation. Recheck the account before
    // replacing it, charging only nodes that have no publication receipt.
    const auto needed = original->remainingBytes();
    if (needed > 0 && account->available_ >= 0 && needed > account->available_ - reserved(original->identity))
        return AccountController::tr("No account has enough free space.");

    auto record = std::make_shared<SavedUpload>(*original);
    record->id = QUuid::createUuid().toRfc4122().toHex();
    record->restored = true; // Revalidate the source manifest on the session worker.
    record->started = false;
    record->shareAfterUpload = share && !record->file.remote;
    record->importId = QString::fromLatin1(account->importId_);
    beginInsertRows({}, count(), count());
    ++account->queuedUploads_;
    jobs_.push_back({account, record, false, true, false, true});
    endInsertRows();
    // Keep the encrypted result recoverable until its replacement is durable.
    // The row may have moved or been cancelled while storage was busy.
    const auto previous = trackResults_ && original->id == id.toLatin1() ? original->id : QByteArray{};
    persist([record, previous](auto& journal) { journal.append({record}, {}, previous); }, {},
            [this, record, id, results = QPointer<TransferController>(results)](bool saved) {
        const auto row = std::ranges::find(jobs_, record, &Job::record);
        if (row == jobs_.end()) {
            dispatch(); // A cancelled replacement can no longer hold up the next row.
            return;
        }
        auto owner = row->account;
        if (!saved) {
            take(static_cast<int>(row - jobs_.begin()));
        } else {
            row->awaitingCommit = false;
            if (results) results->removeRetriedUpload(id);
            if (owner && !owner->uploading_) owner->message_ = tr("Waiting to upload");
        }
        if (owner) emit owner->stateChanged();
        dispatch();
    });
    emit account->stateChanged();
    emit changed();
    emit batchAdded();
    return {};
}

bool UploadQueue::resumeSaved(const QString& id, QObject* selected)
{
    auto* account = qobject_cast<AccountController*>(selected);
    if (stopping_ || !account || account->queue_ != this || !account->canAppend() || !account->identity_) return false;
    const auto key = id.toLatin1();
    const auto requested = std::ranges::find_if(jobs_, [&](const Job& item) { return item.record->id == key; });
    if (requested == jobs_.end() || !requested->detached || requested->record->identity != account->identity_) return false;
    reconnect_.remove(key);
    // An individually frozen or interrupted row needs its own confirmation.
    const bool frozen = requested->frozen;
    const bool single = frozen || requested->record->started;
    for (auto& job : jobs_) {
        if (!job.detached || job.record->identity != account->identity_ ||
            (single ? job.record->id != key : job.record->started || job.frozen)) continue;
        job.account = account;
        job.detached = false;
        ++account->queuedUploads_;
    }
    if (!account->uploading_) account->message_ = tr("Waiting to upload");
    emit dataChanged(index(0), index(count() - 1));
    emit account->stateChanged();
    emit changed();
    if (frozen) releaseFrozen({key});
    else dispatch();
    return true;
}

int UploadQueue::activeCount() const
{
    return static_cast<int>(std::ranges::count_if(running_, [](const auto* account) { return !account->uploadPaused(); }));
}

qint64 UploadQueue::uploadRate() const
{
    // The account book may contain thousands of inactive sessions.
    qint64 rate = 0;
    for (const auto* account : running_) rate += account->uploadRate();
    return rate;
}

bool UploadQueue::hasFrozen() const
{
    return !stopping_ && std::ranges::any_of(jobs_, &Job::frozen);
}

void UploadQueue::unfreeze()
{
    if (!hasFrozen()) return;
    // Do not release accounts held after a failed transfer. Restored jobs
    // still require an explicit account and interrupted-file confirmation.
    QSet<QByteArray> ids;
    for (const auto& job : jobs_) if (job.frozen) ids.insert(job.record->id);
    releaseFrozen(ids);
}

void UploadQueue::releaseFrozen(const QSet<QByteArray>& ids)
{
    // Do not dispatch until the release is durable. Rows may move, disappear or
    // be appended during the write, so only release the original snapshot.
    persist([ids](auto& journal) { journal.unfreeze(ids); }, {}, [this, ids](bool saved) {
        if (!saved || stopping_) return;
        int first = count(), last = -1;
        for (int i = 0; i < count(); ++i) {
            auto& job = jobs_[i];
            if (!job.frozen || !ids.contains(job.record->id)) continue;
            job.frozen = false;
            first = std::min(first, i);
            last = i;
        }
        if (last < 0) return;
        emit dataChanged(index(first), index(last), {Held, Frozen});
        emit changed();
        dispatch();
    });
}

void UploadQueue::resumeAccount(int row)
{
    if (row < 0 || row >= count()) return;
    auto* account = jobs_[row].account.data();
    if (!account || stopping_) return;
    if (jobs_[row].frozen) {
        releaseFrozen({jobs_[row].record->id});
        return;
    }
    if (!held_.remove(account)) return;
    account->message_ = tr("Waiting to upload");
    emit account->stateChanged();
    emit dataChanged(index(0), index(count() - 1), {Held});
    dispatch();
}

void UploadQueue::suspend(bool pause)
{
    if (suspended_ == pause) return;
    suspended_ = pause;
    for (auto* account : running_) account->updatePause();
    emit changed();
    dispatch();
}

void UploadQueue::discard(AccountController* account)
{
    if (jobs_.empty()) return;
    QSet<AccountController*> affected;
    QList<QByteArray> removed;
    beginResetModel();
    std::erase_if(jobs_, [&](const Job& job) {
        if (account && job.account != account) return false;
        removed.append(job.record->id);
        if (job.account) {
            affected.insert(job.account);
            --job.account->queuedUploads_;
            held_.remove(job.account);
        }
        return true;
    });
    endResetModel();
    dropRecords(std::move(removed));
    for (auto* owner : affected) {
        if (!owner->uploading_ && !account) owner->message_.clear();
        emit owner->stateChanged();
    }
    emit changed();
}

void UploadQueue::cancelAll()
{
    ++generation_;
    cancelAllocation();
    discard(nullptr);
    for (auto* account : running_) account->cancel();
    suspended_ = false;
    emit changed();
}
} // namespace mb2::desktop
