#include "upload_review.hpp"

#include <QCoreApplication>
#include <QLocale>
#include <algorithm>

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
    const auto& node = nodes_.at(visible_.at(index.row()));
    switch (role) {
    case Qt::DisplayRole:
    case Name: return node.name;
    case Bytes: return node.size;
    case VideoLabels: return node.labels;
    case Size: {
        const QLocale locale;
        const auto total = locale.formattedDataSize(node.size);
        return node.check == Qt::PartiallyChecked ?
            locale.formattedDataSize(node.selectedBytes) + QStringLiteral(" / ") + total : total;
    }
    case Folder: return node.folder;
    case Depth: return node.depth;
    case Expanded: return node.expanded;
    case Expandable: return !node.children.empty();
    case Check: return node.check;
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

bool UploadReview::load(const mega_service::UploadSelection& original, const std::vector<bool>& checked)
{
    const auto count = original.files + original.folders;
    if (!count || count > mega_service::uploadTreeLimit || (!checked.empty() && checked.size() != count))
        return false;
    QVector<Node> nodes;
    QVector<int> roots, parents;
    nodes.reserve(static_cast<int>(count));
    const auto append = [&](const std::filesystem::path& path, bool folder, int depth, qint64 bytes) {
        const int index = static_cast<int>(nodes.size());
        if (depth < 0 || depth > 256 || depth > parents.size() || index >= static_cast<int>(count)) return false;
        while (parents.size() > depth) nodes[parents.takeLast()].end = index;
        const int parent = parents.empty() ? -1 : parents.back();
        if (parent < 0) roots.push_back(index);
        else nodes[parent].children.push_back(index);
        auto& node = nodes.emplaceBack(Node{QString::fromStdU16String(path.filename().u16string()), parent,
                                             depth, folder, folder ? 0 : bytes});
        node.end = index + 1;
        if (folder) parents.push_back(index);
        node.expanded = depth == 0;
        if (!checked.empty() && !checked[index]) node.check = Qt::Unchecked;
        return true;
    };
    for (const auto& source : original.sources) {
        if (source.remote || !append(source.path, !source.branches.empty(), 0, source.part.bytes)) return false;
        for (const auto& branch : source.branches) {
            for (const auto& entry : branch.entries) {
                const auto depth = static_cast<int>(std::distance(entry.relative.begin(), entry.relative.end()));
                if (depth < 1 || !append(entry.relative, entry.directory, depth, entry.part.bytes)) return false;
            }
        }
    }
    if (nodes.size() != static_cast<int>(count)) return false;
    while (!parents.isEmpty()) nodes[parents.takeLast()].end = static_cast<int>(count);
    const auto before = [&](int left, int right) {
        const auto& a = nodes.at(left);
        const auto& b = nodes.at(right);
        if (a.folder != b.folder) return a.folder;
        const auto order = a.name.compare(b.name, Qt::CaseInsensitive);
        return order ? order < 0 : left < right;
    };
    std::ranges::sort(roots, before);
    for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
        auto& node = nodes[i];
        if (node.parent >= 0) nodes[node.parent].size += node.size;
        std::ranges::sort(node.children, before);
    }
    beginResetModel();
    totalBytes_ = original.bytes;
    totalFiles_ = static_cast<int>(original.files);
    totalFolders_ = static_cast<int>(original.folders);
    nodes_ = std::move(nodes);
    roots_ = std::move(roots);
    rebuild();
    recount();
    endResetModel();
    emit changed();
    return true;
}

void UploadReview::clear()
{
    if (nodes_.empty()) return;
    beginResetModel();
    totalBytes_ = totalFiles_ = totalFolders_ = 0;
    nodes_ = {};
    roots_ = visible_ = {};
    selected_ = folders_ = 0;
    bytes_ = 0;
    endResetModel();
    emit changed();
}

void UploadReview::setVideoLabels(int node, QStringList labels)
{
    if (node < 0 || node >= nodes_.size() || nodes_.at(node).folder) return;
    auto& target = nodes_[node];
    if (labels == target.labels) return;
    target.labels = std::move(labels);
    if (target.row >= 0 && target.row < visible_.size() && visible_.at(target.row) == node)
        emit dataChanged(index(target.row), index(target.row), {VideoLabels});
}

void UploadReview::rebuild()
{
    visible_.clear();
    const auto visit = [&](auto& self, const QVector<int>& siblings) -> void {
        for (int i : siblings) {
            nodes_[i].row = static_cast<int>(visible_.size());
            visible_.push_back(i);
            if (nodes_.at(i).expanded) self(self, nodes_.at(i).children);
        }
    };
    visit(visit, roots_);
}

void UploadReview::recount()
{
    selected_ = folders_ = 0;
    bytes_ = 0;
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        auto& node = *it;
        // An empty folder has its own check state. Non-empty parents
        // follow their descendants, including those hidden by a collapse.
        if (!node.children.empty()) {
            node.check = nodes_.at(node.children.front()).check;
            for (int child : std::as_const(node.children)) {
                if (node.check != nodes_.at(child).check) {
                    node.check = Qt::PartiallyChecked;
                    break;
                }
            }
        }
        node.selectedBytes = node.check == Qt::Unchecked ? 0 : node.size;
        if (node.check == Qt::PartiallyChecked) {
            node.selectedBytes = 0;
            for (int child : std::as_const(node.children)) node.selectedBytes += nodes_.at(child).selectedBytes;
        }
        if (node.check == Qt::Unchecked) continue;
        ++selected_;
        if (node.folder) ++folders_;
        else bytes_ += node.size;
    }
}

std::vector<bool> UploadReview::mask() const
{
    std::vector<bool> keep;
    keep.reserve(nodes_.size());
    for (const auto& node : nodes_) keep.push_back(node.check != Qt::Unchecked);
    return keep;
}

void UploadReview::mark(int first, bool include)
{
    const int end = first < 0 ? static_cast<int>(nodes_.size()) : nodes_.at(first).end;
    for (int i = std::max(first, 0); i < end; ++i) nodes_[i].check = include ? Qt::Checked : Qt::Unchecked;
}

void UploadReview::setSelected(int row, bool include)
{
    if (row < 0 || row >= visible_.size()) return;
    mark(visible_.at(row), include);
    recount();
    emit dataChanged(index(0), index(rowCount() - 1), {Check, Size});
    emit changed();
    emit edited();
}

void UploadReview::selectAll(bool include)
{
    if (nodes_.empty()) return;
    mark(-1, include);
    recount();
    emit dataChanged(index(0), index(rowCount() - 1), {Check, Size});
    emit changed();
    emit edited();
}

void UploadReview::keepOnly(int row)
{
    if (row < 0 || row >= visible_.size()) return;
    mark(-1, false);
    setSelected(row, true);
}

void UploadReview::toggleExpanded(int row)
{
    if (row < 0 || row >= visible_.size()) return;
    auto& node = nodes_[visible_.at(row)];
    if (node.children.empty()) return;
    beginResetModel();
    node.expanded = !node.expanded;
    rebuild();
    endResetModel();
}
} // namespace mb2::desktop
