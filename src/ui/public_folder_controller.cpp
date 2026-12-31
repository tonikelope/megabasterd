#include "public_folder_controller.hpp"
#include "transfer_controller.hpp"
#include "mega/private_download.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "account_controller.hpp"
#include <QDateTime>
#include "mega/megacrypter.hpp"

#include <QDir>
#include "download_name.hpp"
#include "folder_cache.hpp"
#include <QSet>
#include <limits>

#include <QLocale>
#include <QMetaObject>
#include <QRunnable>
#include <QTemporaryDir>
#include <QVariant>

#include <chrono>
#include <exception>
#include <filesystem>
#include <string_view>
#include <utility>
#include <utility>

namespace mb2::desktop {
namespace {

using mega_service::PublicFolderNodeKind;
using mega_service::PublicFolderStatus;
enum Role { NodeName = Qt::UserRole + 1, NodeSize, IsFolder, Depth, Expanded, Selection, HasFiles, Expandable };

std::string_view bytes(const QByteArray& buffer)
{
    return {buffer.constData(), static_cast<std::size_t>(buffer.size())};
}

QString displayFailure(PublicFolderStatus status)
{
    switch (status) {
    case PublicFolderStatus::success:
        return {};
    case PublicFolderStatus::invalidInput:
    case PublicFolderStatus::invalidLink:
        return PublicFolderController::tr("Enter a complete MEGA folder link.");
    case PublicFolderStatus::invalidState:
        return PublicFolderController::tr("Open the MEGA folder again to continue.");
    case PublicFolderStatus::notFound:
        return PublicFolderController::tr("The requested item is unavailable in this folder.");
    case PublicFolderStatus::timedOut:
        return PublicFolderController::tr("MEGA did not respond in time.");
    case PublicFolderStatus::cancelled:
        return PublicFolderController::tr("The folder request was cancelled.");
    case PublicFolderStatus::sdkError:
        return PublicFolderController::tr("MEGA could not open or list this folder.");
    }
    return {};
}

} // namespace

PublicFolderController::PublicFolderController(QObject* parent) : QAbstractListModel(parent)
{
    pool_.setMaxThreadCount(1);
}

PublicFolderController::~PublicFolderController()
{
    cancel();
    pool_.waitForDone();
    for (auto& link : links_) link.fill('\0');
}

int PublicFolderController::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(visible_.size());
}

QHash<int, QByteArray> PublicFolderController::roleNames() const
{
    return {{NodeName, "nodeName"}, {NodeSize, "nodeSize"}, {IsFolder, "isFolder"},
            {Depth, "level"}, {Expanded, "expanded"}, {Selection, "selection"}, {HasFiles, "selectableNode"}, {Expandable, "expandable"}};
}

QVariant PublicFolderController::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= visible_.size()) return {};
    const auto& node = nodes_.at(visible_.at(index.row()));
    switch (role) {
    case Qt::DisplayRole:
    case NodeName: return node.name;
    case NodeSize: return QLocale{}.formattedDataSize(node.size);
    case IsFolder: return node.folder;
    case Depth: return node.depth;
    case Expanded: return node.expanded;
    case Selection: return !node.selected ? Qt::Unchecked :
                           node.selected == node.files ? Qt::Checked : Qt::PartiallyChecked;
    case HasFiles: return node.files > 0;
    case Expandable: return node.folder && node.end > visible_.at(index.row()) + 1;
    default: return {};
    }
}

QString PublicFolderController::selectedSize() const
{
    return QLocale{}.formattedDataSize(opened() ? nodes_.front().selectedBytes : 0);
}

int PublicFolderController::Builder::append(const mega_service::PublicFolderNode& item, int parent,
                                             QSet<QString>& used)
{
    const int level = parent < 0 ? 0 : tree.at(parent).depth + 1;
    if (level > maxDepth || tree.size() >= maxNodes || visited.contains(item.handle)) return -1;
    visited.insert(item.handle);
    const int index = static_cast<int>(tree.size());
    auto& node = tree.emplaceBack(Node{safeName(item.displayName, used), item.handle, parent, level,
                                       item.kind == PublicFolderNodeKind::folder});
    node.expanded = node.folder && parent < 0;
    if (!node.folder) {
        node.files = 1;
        node.size = std::max<qint64>(item.bytes, 0);
    }
    return index;
}

bool PublicFolderController::Builder::finish(int index)
{
    auto& node = tree[index];
    node.end = static_cast<int>(tree.size());
    node.selected = node.files;
    node.selectedBytes = node.size;
    if (node.parent >= 0) {
        auto& parent = tree[node.parent];
        if (node.size > std::numeric_limits<qint64>::max() - parent.size) return false;
        parent.files += node.files;
        parent.size += node.size;
    }
    return true;
}

PublicFolderStatus PublicFolderController::readTree(Tree& tree, const mega_service::PublicFolderNode& root,
                                                    const Children& children, core::StopToken stop)
{
    Builder builder{tree, {}};
    const auto visit = [&](auto& self, const auto& item, int parent, QSet<QString>& used) -> PublicFolderStatus {
        if (stop.stop_requested()) return PublicFolderStatus::cancelled;
        const int idx = builder.append(item, parent, used);
        if (idx < 0) return PublicFolderStatus::invalidState;
        if (tree[idx].folder) {
            QSet<QString> names;
            std::size_t offset = 0;
            for (;;) {
                auto page = children(item.handle, offset);
                if (page.result.status != PublicFolderStatus::success) return page.result.status;
                for (const auto& child : page.nodes) {
                    if (child.kind == PublicFolderNodeKind::other) continue;
                    auto status = self(self, child, idx, names);
                    if (status != PublicFolderStatus::success) return status;
                }
                if (!page.nextOffset) break;
                if (*page.nextOffset <= offset) return PublicFolderStatus::invalidState;
                offset = *page.nextOffset;
            }
        }
        return builder.finish(idx) ? PublicFolderStatus::success : PublicFolderStatus::invalidState;
    };
    QSet<QString> names;
    return visit(visit, root, -1, names);
}

void PublicFolderController::replace(Tree nodes, QList<QByteArray> links, QString message)
{
    beginResetModel();
    for (auto& link : links_) link.fill('\0');
    pendingLinks_.clear();
    links_ = std::move(links);
    nodes_ = std::move(nodes);
    message_ = std::move(message);
    original_ = {};
    finishTreeReset();
}

void PublicFolderController::appendVisible(QVector<int>& target, int begin, int end) const
{
    for (int i = begin; i < end;) {
        const auto& node = nodes_.at(i);
        const bool include = !pruned() || node.files > 0;
        if (include) target.append(i);
        i = include && node.expanded ? i + 1 : node.end;
    }
}

void PublicFolderController::keepSelected()
{
    if (!selectedCount() || selectedCount() == fileCount()) return;
    beginResetModel();
    // Only the totals change. Keep stable node indices, names and expansion
    // state, and avoid copying link material or reading the share again.
    if (!pruned()) {
        original_.reserve(nodes_.size());
        for (const auto& node : std::as_const(nodes_)) original_.append({node.size, node.files});
    }
    for (auto& node : nodes_) {
        node.files = node.selected;
        node.size = node.selectedBytes;
    }
    finishTreeReset();
}

void PublicFolderController::keepOnly(int row)
{
    if (row < 0 || row >= visible_.size() || !nodes_.at(visible_.at(row)).files) return;
    setSelected(0, false);
    setSelected(row, true);
    keepSelected();
}

void PublicFolderController::restoreTree()
{
    if (!pruned()) return;
    beginResetModel();
    for (int i = 0; i < nodes_.size(); ++i) {
        auto& node = nodes_[i];
        node.files = node.selected = original_[i].files;
        node.size = node.selectedBytes = original_[i].size;
    }
    original_ = {};
    finishTreeReset();
}

void PublicFolderController::finishTreeReset()
{
    visible_.clear();
    appendVisible(visible_, 0, static_cast<int>(nodes_.size()));
    endResetModel();
    emit selectionChanged();
    emit stateChanged();
}

bool PublicFolderController::selectDownloadAccount(QObject* session)
{
    if (busy_ || closing_) return false;
    auto* account = qobject_cast<AccountController*>(session);
    auto selected = account ? account->downloadAccount() : LinkAccount{};
    if (session && !selected.valid()) return false;
    downloadAccount_ = std::move(selected);
    return true;
}

void PublicFolderController::close()
{
    if (busy_) return;
    downloadAccount_ = {};
    replace({}, {}, {});
}

bool PublicFolderController::acceptsLink(const QString& link) const
{
    auto encoded = link.trimmed().toUtf8();
    const bool accepted = mega_service::isPublicFolderLink(bytes(encoded));
    encoded.fill('\0');
    return accepted;
}

void PublicFolderController::open(const QString& link)
{
    if (busy_ || closing_) {
        return;
    }
    auto encoded = link.trimmed().toUtf8();
    if (!mega_service::isPublicFolderLink(bytes(encoded))) {
        encoded.fill('\0');
        message_ = displayFailure(PublicFolderStatus::invalidLink);
        emit stateChanged();
        return;
    }
    encoded.fill('\0');
    openLinks({link.trimmed()});
}

void PublicFolderController::addFiles(const QStringList& links, const QUrl& directory, bool proxy)
{
    if (busy_ || closing_ || links.empty()) return;
    automaticDestination_ = directory;
    automaticProxy_ = proxy;
    startLinks(links, Policy::fresh);
    if (!busy_) {
        automaticDestination_.clear();
        emit reviewSelection();
    }
}

void PublicFolderController::openLinks(const QStringList& links, bool reload)
{
    startLinks(links, reload ? Policy::fresh : Policy::ask);
}

void PublicFolderController::chooseCache(bool useSaved)
{
    if (busy_ || closing_ || pendingLinks_.isEmpty()) return;
    startLinks(std::exchange(pendingLinks_, {}), useSaved ? Policy::saved : Policy::fresh);
}

void PublicFolderController::startLinks(QStringList links, Policy policy)
{
    if (busy_ || closing_ || links.empty()) return;
    if (links.size() > persistence::TransferStore::maxQueueRows) {
        message_ = tr("Too many links. Split the list into smaller batches.");
        emit stateChanged();
        return;
    }
    busy_ = true;
    stop_ = core::StopSource{};
    replace({}, {}, {});
    auto service = transfers_ ? transfers_->waits_ : DownloadWaits{};
    pool_.start([this, identity = downloadAccount_.identity, registry = transfers_ ? transfers_->accountDownloads() : nullptr,
                 links = std::move(links), policy, path = cacheDirectory_, stop = stop_.get_token(),
                 service = std::move(service)]() mutable {
        mega_service::detail::TrafficScope downloadRoute(mega_service::detail::Traffic::download);
        using namespace mega_service;
        std::optional<FolderCache> cache;
        if (!path.isEmpty() && policy == Policy::ask) {
            for (const auto& text : links) {
                if (stop.stop_requested()) break;
                const auto encoded = text.toUtf8();
                if (!isPublicFolderLink(bytes(encoded))) continue;
                if (!cache) cache.emplace(path);
                if (!cache->available(bytes(encoded))) continue;
                // Ask once for the whole batch, before any network request.
                // Release the worker while the user decides or closes the page.
                QMetaObject::invokeMethod(this, [this, links] {
                    busy_ = false;
                    if (!closing_ && !stop_.stop_requested()) pendingLinks_ = links;
                    emit stateChanged();
                }, Qt::QueuedConnection);
                return;
            }
        }
        Tree tree;
        QList<QByteArray> sources;
        const bool batch = links.size() > 1;
        if (batch) {
            tree.append(Node{tr("Selected links"), 0, -1, 0, true});
            tree[0].expanded = true;
            tree[0].source = -1;
        }
        QSet<QString> names;
        // Preserve the actual error without logging URLs, file keys or names.
        struct Failure { int first, last; QString reason; };
        QList<Failure> failed;
        PublicFolderStatus status = PublicFolderStatus::sdkError;
        for (int i = 0; i < links.size() && !stop.stop_requested(); ++i) {
            const auto encoded = links[i].toUtf8();
            const auto link = bytes(encoded);
            bool pendingName = false;
            int sdkError = 0;
            Tree part;
            status = PublicFolderStatus::sdkError;
            const bool folder = isPublicFolderLink(link);
            if (folder && !path.isEmpty() && !cache) cache.emplace(path);
            const bool saved = folder && cache && policy == Policy::saved && cache->read(link, part, stop);
            if (stop.stop_requested()) break;
            try {
                if (saved) status = PublicFolderStatus::success;
#ifdef MB2_DESKTOP_TEST
                else if (fixture_) status = fixture_(part, link);
#endif
                else if (folder) {
                    QTemporaryDir directory;
                    if (directory.isValid()) {
                        MegaPublicFolderSession session{std::filesystem::path{directory.path().toStdU16String()}};
                        const auto grant = identity && registry ? registry->publicLink(identity, true) : PublicLinkGrant{};
                        const auto opened = session.open(link, stop, std::chrono::seconds{60}, identity ? &grant : nullptr);
                        status = opened.result.status;
                        sdkError = opened.result.sdkError;
                        if (status == PublicFolderStatus::success && opened.root) {
                            status = readTree(part, opened.requestedNode ? *opened.requestedNode : *opened.root,
                                [&](auto handle, auto offset) { return session.listChildren(handle, offset, 512, stop); }, stop);
                        }
                    }
                } else {
                    const bool mc = megacrypter::accepts(link);
                    megacrypter::Result result{};
                    if (mc) {
                        auto scope = DownloadScope::from(link);
                        scope.storage.clear(); // Metadata uses only the provider API.
                        pendingName = service.active(scope, QDateTime::currentMSecsSinceEpoch()) != nullptr;
                        if (!pendingName) {
                            result = megacrypter::inspect(link, stop);
                            if (result.limit && result.apiLimit && !stop.stop_requested()) {
                                pendingName = true;
                                service.report(scope.api, result.limit, QDateTime::currentMSecsSinceEpoch());
                                QMetaObject::invokeMethod(this, [this, key = scope.api, limit = result.limit] {
                                    if (transfers_) transfers_->rememberWait(key, limit, nullptr, true);
                                }, Qt::QueuedConnection);
                            }
                        }
                    } else {
                        const auto grant = identity && registry ? registry->publicLink(identity, false) : PublicLinkGrant{};
                        result.file = inspectPublicFile(applicationKeyFromEnvironment(), link, stop, std::chrono::seconds{30},
                                                        identity ? &grant : nullptr);
                        sdkError = result.file.sdkError;
                        if (result.file.status == Status::timedOut) status = PublicFolderStatus::timedOut;
                    }
                    const bool locked = pendingName || result.failure == megacrypter::Failure::passwordRequired;
                    if (locked || (result.file.status == Status::success && !result.file.displayName.empty())) {
                        auto name = locked ? QStringLiteral("MegaCrypter %1.bin").arg(i + 1).toStdString() :
                                             result.file.displayName;
                        const PublicFolderNode file{0, PublicFolderNodeKind::file, name, result.file.bytes};
                        status = readTree(part, file, {}, stop);
                    }
                }
            } catch (const std::exception&) { status = PublicFolderStatus::sdkError; }
            if (status != PublicFolderStatus::success || part.isEmpty() ||
                (batch && (tree.size() + part.size() > maxNodes ||
                 tree[0].size > std::numeric_limits<qint64>::max() - part.front().size))) {
                const auto reason = sdkError ? TransferController::tr("MEGA error %1").arg(sdkError) :
                    status == PublicFolderStatus::timedOut ? displayFailure(status) : QString{};
                if (!failed.isEmpty() && failed.last().last == i && failed.last().reason == reason)
                    failed.last().last = i + 1;
                else
                    failed.append(Failure{i + 1, i + 1, reason});
                continue;
            }
            if (folder && cache && !saved) cache->write(link, part, stop);
            if (stop.stop_requested()) break;
            const auto source = pendingName ? QByteArray(DownloadScope::unresolved.data()) + encoded : encoded;
            if (!batch) {
                tree = std::move(part);
                sources.append(source);
                break;
            }
            const auto base = static_cast<int>(tree.size());
            part[0].name = safeName(part[0].name.toStdString(), names);
            tree[0].files += part.front().files;
            tree[0].size += part.front().size;
            for (auto& node : part) {
                node.source = static_cast<int>(sources.size());
                node.parent = node.parent < 0 ? 0 : node.parent + base;
                node.end += base;
                node.depth++;
                tree.append(std::move(node));
            }
            sources.append(source);
        }
        if (batch) {
            tree[0].selected = tree[0].files;
            tree[0].selectedBytes = tree[0].size;
            tree[0].end = static_cast<int>(tree.size());
        }
        QString message;
        if (!batch && !failed.empty()) {
            message = failed.first().reason.isEmpty() ? displayFailure(status) : failed.first().reason;
        } else if (!failed.empty()) {
            QStringList ranges;
            for (const auto& failure : std::as_const(failed)) {
                auto range = QString::number(failure.first);
                if (failure.last != failure.first) range += "-" + QString::number(failure.last);
                if (!failure.reason.isEmpty()) range += " (" + failure.reason + ")";
                ranges.append(range);
            }
            message = tr("Could not read the links at these positions: %1.").arg(ranges.join(", "));
        }
        else if (!tree.empty() && !tree.front().files) message = tr("This folder contains no files.");
        QMetaObject::invokeMethod(this, [this, tree = std::move(tree), sources = std::move(sources), message]() mutable {
            busy_ = false;
            if (stop_.stop_requested() || sources.empty()) {
                for (auto& source : sources) source.fill('\0');
                replace({}, {}, stop_.stop_requested() ? displayFailure(PublicFolderStatus::cancelled) : message);
            } else {
                replace(std::move(tree), std::move(sources), message);
            }
            if (!automaticDestination_.isEmpty()) {
                const auto directory = std::exchange(automaticDestination_, QUrl{});
                if (closing_ || stop_.stop_requested()) return;
                if (message_.isEmpty() && queue(directory, automaticProxy_)) emit queuedFiles();
                else emit reviewSelection();
            }
        }, Qt::QueuedConnection);
    });
}

void PublicFolderController::setSelected(int row, bool selected)
{
    if (row < 0 || row >= visible_.size()) return;
    const int first = visible_[row];
    const auto& branch = nodes_[first];
    const int files = (selected ? branch.files : 0) - branch.selected;
    const auto size = (selected ? branch.size : 0) - branch.selectedBytes;
    if (!files) return;
    for (int i = first; i < branch.end; ++i) {
        auto& node = nodes_[i];
        node.selected = selected ? node.files : 0;
        node.selectedBytes = selected ? node.size : 0;
    }
    for (int i = branch.parent; i >= 0; i = nodes_[i].parent) {
        nodes_[i].selected += files;
        nodes_[i].selectedBytes += size;
    }
    const auto last = std::lower_bound(visible_.cbegin() + row, visible_.cend(), branch.end);
    emit dataChanged(index(0), index(static_cast<int>(last - visible_.cbegin()) - 1), {Selection});
    emit selectionChanged();
}

void PublicFolderController::toggleExpanded(int row)
{
    if (row < 0 || row >= visible_.size()) return;
    auto& node = nodes_[visible_[row]];
    if (!node.folder) return;
    node.expanded = !node.expanded;
    if (node.expanded) {
        QVector<int> extra;
        appendVisible(extra, visible_[row] + 1, node.end);
        if (!extra.empty()) {
            beginInsertRows({}, row + 1, row + static_cast<int>(extra.size()));
            visible_.insert(row + 1, extra.size(), 0);
            std::copy(extra.cbegin(), extra.cend(), visible_.begin() + row + 1);
            endInsertRows();
        }
    } else {
        const auto last = std::lower_bound(visible_.cbegin() + row + 1, visible_.cend(), node.end);
        const int count = static_cast<int>(last - visible_.cbegin()) - row - 1;
        if (count > 0) {
            beginRemoveRows({}, row + 1, row + count);
            visible_.remove(row + 1, count);
            endRemoveRows();
        }
    }
    emit dataChanged(index(row), index(row), {Expanded});
}

bool PublicFolderController::queue(const QUrl& directory, bool proxy)
{
    if (!transfers_ || !selectedCount() || !directory.isLocalFile() || busy_) return false;
    QVector<TransferController::FolderItem> files;
    files.reserve(selectedCount());
    for (const auto& node : std::as_const(nodes_)) {
        if (node.folder || !node.selected) continue;
        QString relative = node.name;
        int depth = 0;
        bool wholeFolder = false;
        for (int i = node.parent; i >= 0 && nodes_[i].source >= 0; i = nodes_[i].parent) {
            wholeFolder = nodes_[i].selected == nodes_[i].files;
            relative.prepend(nodes_[i].name + '/');
            ++depth;
        }
        files.append({node.handle, relative, depth, links_[node.source], wholeFolder});
    }
    if (!transfers_->queueFiles(directory, files, proxy, false, downloadAccount_, std::exchange(inbox_, {}))) {
        message_ = transfers_->message();
        emit stateChanged();
        return false;
    }
    close();
    return true;
}

} // namespace mb2::desktop
