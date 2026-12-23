#include "upload_review.hpp"

#include <QCoreApplication>
#include <QLocale>
#include <algorithm>
#include <limits>

namespace mb2::desktop {
namespace {
enum Role { Name = Qt::UserRole + 1, Size, Folder, Depth, Expanded, Expandable, Check, Selectable, Bytes, VideoLabels };
}

int UploadReview::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(visible_.size());
}

QHash<int, QByteArray> UploadReview::roleNames() const
{
    return {{Name, "nodeName"}, {Size, "nodeSize"}, {Folder, "isFolder"}, {Depth, "level"},
            {Expanded, "expanded"}, {Expandable, "expandable"}, {Check, "selection"}, {Selectable, "selectableNode"}, {Bytes, "nodeBytes"}, {VideoLabels, "nodeVideoLabels"}};
}

QVariant UploadReview::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= visible_.size()) return {};
    const int i = visible_.at(index.row());
    const auto& node = nodes_.at(i);
    switch (role) {
    case Qt::DisplayRole:
    case Name: return names_.mid(node.start, node.length);
    case Bytes: return node.size;
    case VideoLabels: return labels_.value(i);
    case Size: {
        const QLocale locale;
        const auto total = locale.formattedDataSize(node.size);
        return node.check(i) == Qt::PartiallyChecked ?
            locale.formattedDataSize(node.selectedBytes) + QStringLiteral(" / ") + total : total;
    }
    case Folder: return node.folder;
    case Depth: return node.depth;
    case Expanded: return node.expanded;
    case Expandable: return node.end > i + 1;
    case Check: return node.check(i);
    case Selectable: return true;
    default: return {};
    }
}

QString UploadReview::describe(int files, int folders, qint64 size)
{
    const QLocale locale;
    const auto sep = QStringLiteral("   /   ");
    return QCoreApplication::translate("mb2::desktop::UploadQueue", "Files") + u' ' + locale.toString(files) +
        sep + QCoreApplication::translate("mb2::desktop::UploadQueue", "Folders") + u' ' + locale.toString(folders) +
        sep + QCoreApplication::translate("mb2::desktop::UploadQueue", "Total size") + u' ' + locale.formattedDataSize(size);
}

QString UploadReview::summary() const
{
    const QLocale locale;
    const auto value = [this](const QString& checked, const QString& total) {
        return all() ? total : checked + QStringLiteral(" / ") + total;
    };
    const auto gap = QStringLiteral("     ");
    return QCoreApplication::translate("mb2::desktop::UploadQueue", "Total size") + u' ' +
        value(locale.formattedDataSize(bytes_), locale.formattedDataSize(totalBytes_)) + gap +
        QCoreApplication::translate("mb2::desktop::UploadQueue", "Files") + u' ' +
        value(locale.toString(selected_ - folders_), locale.toString(totalFiles_)) + gap +
        QCoreApplication::translate("mb2::desktop::UploadQueue", "Folders") + u' ' +
        value(locale.toString(folders_), locale.toString(totalFolders_));
}

// A compact preorder index is sufficient for totals and selection even
// when no display rows have been created for a subtree.
struct UploadReview::Prepared {
    QString names;
    QVector<Node> nodes;
    std::vector<bool> included;
    QVector<int> visible;
    QHash<int, QVector<int>> children;
    int selected = 0, folders = 0, totalFolders = 0;
    qint64 bytes = 0, totalBytes = 0;

    static QVector<int> siblings(const QVector<Node>& nodes, QStringView names, int first, int end) {
        QVector<int> order;
        for (int i = first; i < end; i = nodes.at(i).end) order.push_back(i);
        std::ranges::sort(order, [&](int left, int right) {
            const auto& a = nodes.at(left);
            const auto& b = nodes.at(right);
            if (a.folder != b.folder) return a.folder;
            const auto cmp = names.mid(a.start, a.length).compare(names.mid(b.start, b.length), Qt::CaseInsensitive);
            return cmp ? cmp < 0 : left < right;
        });
        return order;
    }
};

std::shared_ptr<UploadReview::Prepared> UploadReview::prepare(
    const mega_service::UploadSelection& original, const std::vector<bool>& checked, core::StopToken stop)
{
    const auto count = original.files + original.folders;
    // QAbstractItemModel addresses rows with signed int.
    if (!count || count > std::numeric_limits<int>::max() || (!checked.empty() && checked.size() != count))
        return {};
    auto result = std::make_shared<Prepared>();
    auto& nodes = result->nodes;
    QVector<int> parents;
    nodes.reserve(static_cast<int>(count));
    result->included.resize(count);
    const auto append = [&](const std::filesystem::path& path, bool folder, int depth, qint64 bytes) {
        const int i = static_cast<int>(nodes.size());
        if (depth < 0 || depth > 256 || depth > parents.size() || i >= static_cast<int>(count)) return false;
        while (parents.size() > depth) nodes[parents.takeLast()].end = i;
        const int parent = parents.empty() ? -1 : parents.back();
        const auto start = result->names.size();
#ifdef Q_OS_WIN
        const auto leaf = path.filename();
        result->names.append(QStringView(leaf.native().data(), static_cast<qsizetype>(leaf.native().size())));
#else
        result->names.append(QString::fromStdU16String(path.filename().u16string()));
#endif
        nodes.push_back(Node{start, int(result->names.size() - start), parent, depth, i + 1,
                             folder ? 0 : bytes, 0, 0, -1, folder, folder && !depth});
        if (folder) parents.push_back(i);
        return true;
    };
    for (const auto& source : original.sources) {
        if (stop.stop_requested() || source.remote || !append(source.path, !source.branches.empty(), 0, source.part.bytes)) return {};
        for (const auto& branch : source.branches) {
            for (const auto& entry : branch.entries) {
                if (stop.stop_requested()) return {};
                const int depth = static_cast<int>(std::distance(entry.relative.begin(), entry.relative.end()));
                if (depth < 1 || !append(entry.relative, entry.directory, depth, entry.part.bytes)) return {};
            }
        }
    }
    if (nodes.size() != static_cast<int>(count)) return {};
    while (!parents.isEmpty()) nodes[parents.takeLast()].end = static_cast<int>(count);
    result->totalBytes = original.bytes;
    result->totalFolders = static_cast<int>(original.folders);
    for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
        if (stop.stop_requested()) return {};
        auto& n = nodes[i];
        if (n.end == i + 1 ? checked.empty() || checked[i] : n.selected > 0) {
            result->included[i] = true;
            ++n.selected;
            ++result->selected;
            if (n.folder) ++result->folders;
            else {
                n.selectedBytes = n.size;
                result->bytes += n.size;
            }
        }
        if (n.parent >= 0) {
            auto& parent = nodes[n.parent];
            parent.size += n.size;
            parent.selectedBytes += n.selectedBytes;
            parent.selected += n.selected;
        }
    }
    for (int root : Prepared::siblings(nodes, result->names, 0, static_cast<int>(count))) {
        if (stop.stop_requested()) return {};
        nodes[root].row = static_cast<int>(result->visible.size());
        result->visible.append(root);
        if (nodes[root].end == root + 1) continue;
        auto& order = result->children[root];
        order = Prepared::siblings(nodes, result->names, root + 1, nodes[root].end);
        for (int i : std::as_const(order)) {
            nodes[i].row = static_cast<int>(result->visible.size());
            result->visible.append(i);
        }
    }
    return result;
}

void UploadReview::install(std::shared_ptr<Prepared> prepared)
{
    beginResetModel();
    names_ = std::move(prepared->names);
    nodes_ = std::move(prepared->nodes);
    included_ = std::move(prepared->included);
    visible_ = std::move(prepared->visible);
    children_ = std::move(prepared->children);
    labels_.clear();
    selected_ = prepared->selected;
    folders_ = prepared->folders;
    bytes_ = prepared->bytes;
    totalBytes_ = prepared->totalBytes;
    totalFolders_ = prepared->totalFolders;
    totalFiles_ = static_cast<int>(nodes_.size()) - totalFolders_;
    endResetModel();
    emit changed();
}

bool UploadReview::load(const mega_service::UploadSelection& original, const std::vector<bool>& checked)
{
    auto prepared = prepare(original, checked);
    if (!prepared) return false;
    install(std::move(prepared));
    return true;
}

void UploadReview::clear()
{
    if (!nodes_.empty()) install(std::make_shared<Prepared>());
}

void UploadReview::setVideoLabels(int node, QStringList labels)
{
    if (node < 0 || node >= nodes_.size() || nodes_.at(node).folder || labels_.value(node) == labels) return;
    if (labels.empty()) labels_.remove(node);
    else labels_.insert(node, std::move(labels));
    const int row = nodes_.at(node).row;
    if (row >= 0) emit dataChanged(index(row), index(row), {VideoLabels});
}

std::vector<bool> UploadReview::mask() const
{
    return included_;
}

void UploadReview::mark(int first, bool include)
{
    const int end = first < 0 ? static_cast<int>(nodes_.size()) : nodes_.at(first).end;
    const auto previous = selected_;
    const auto previousBytes = bytes_;
    for (int i = std::max(first, 0); i < end; ++i) {
        auto& n = nodes_[i];
        const int delta = int(include) - int(n.selected != 0);
        selected_ += delta;
        if (n.folder) folders_ += delta;
        else bytes_ += delta * n.size;
        included_[i] = include;
        n.selected = include ? n.end - i : 0;
        n.selectedBytes = include ? n.size : 0;
    }
    // A nonempty folder is selected iff any descendant remains selected.
    for (int p = first < 0 ? -1 : nodes_.at(first).parent; p >= 0; p = nodes_.at(p).parent) {
        auto& n = nodes_[p];
        const int descendants = n.selected - int(n.selected != 0) + (selected_ - previous);
        const int delta = int(descendants > 0) - int(n.selected != 0);
        selected_ += delta;
        folders_ += delta;
        included_[p] = descendants > 0;
        n.selected = descendants + int(descendants > 0);
        n.selectedBytes += bytes_ - previousBytes;
    }
}

void UploadReview::update(int row, bool include, bool exclusive)
{
    if (row < 0 || row >= visible_.size()) return;
    if (exclusive) mark(-1, false);
    const int first = visible_.at(row);
    mark(first, include);
    if (exclusive) emit dataChanged(index(0), index(rowCount() - 1), {Check, Size});
    else {
        int last = row;
        while (last + 1 < rowCount() && nodes_.at(visible_.at(last + 1)).depth > nodes_.at(first).depth) ++last;
        emit dataChanged(index(row), index(last), {Check, Size});
        for (int p = nodes_.at(first).parent; p >= 0; p = nodes_.at(p).parent) {
            const auto parentIndex = index(nodes_.at(p).row);
            emit dataChanged(parentIndex, parentIndex, {Check, Size});
        }
    }
    emit changed();
    emit edited();
}

void UploadReview::setSelected(int row, bool include) { update(row, include, false); }
void UploadReview::keepOnly(int row) { update(row, true, true); }

void UploadReview::selectAll(bool include)
{
    if (nodes_.empty()) return;
    mark(-1, include);
    emit dataChanged(index(0), index(rowCount() - 1), {Check, Size});
    emit changed();
    emit edited();
}

void UploadReview::toggleExpanded(int row)
{
    if (row < 0 || row >= visible_.size()) return;
    const int i = visible_.at(row);
    auto& node = nodes_[i];
    if (node.end == i + 1) return;
    const int first = row + 1;
    if (node.expanded) {
        int end = first;
        while (end < rowCount() && nodes_.at(visible_.at(end)).depth > node.depth) ++end;
        beginRemoveRows({}, first, end - 1);
        for (int j = first; j < end; ++j) nodes_[visible_.at(j)].row = -1;
        visible_.remove(first, end - first);
        node.expanded = false;
        for (int j = first; j < rowCount(); ++j) nodes_[visible_.at(j)].row = j;
        endRemoveRows();
    } else {
        if (!children_.contains(i))
            children_.insert(i, Prepared::siblings(nodes_, names_, i + 1, node.end));
        QVector<int> added;
        const auto visit = [&](auto& self, int parent) -> void {
            const auto siblings = children_.constFind(parent);
            if (siblings == children_.cend()) return;
            for (int child : siblings.value()) {
                added.append(child);
                if (nodes_.at(child).expanded) self(self, child);
            }
        };
        visit(visit, i);
        beginInsertRows({}, first, row + static_cast<int>(added.size()));
        visible_.insert(first, added.size(), 0);
        std::copy(added.cbegin(), added.cend(), visible_.begin() + first);
        node.expanded = true;
        for (int j = first; j < rowCount(); ++j) nodes_[visible_.at(j)].row = j;
        endInsertRows();
    }
    emit dataChanged(index(row), index(row), {Expanded});
}
} // namespace mb2::desktop
