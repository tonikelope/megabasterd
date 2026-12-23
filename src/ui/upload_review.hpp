#pragma once

#include "mega/upload_plan.hpp"
#include <QAbstractListModel>
#include <QVector>

namespace mb2::desktop {

// In-memory editor over the inspected manifest. Identity is the original
// preorder position, never a display name, sorted row or a second disk scan.
class UploadReview final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString summary READ summary NOTIFY changed)
    Q_PROPERTY(bool any READ any NOTIFY changed)
    Q_PROPERTY(bool all READ all NOTIFY changed)
public:
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex& parent = {}) const override;
    QHash<int, QByteArray> roleNames() const override;
    QVariant data(const QModelIndex& index, int role) const override;
    struct Prepared;
    static std::shared_ptr<Prepared> prepare(const mega_service::UploadSelection& original,
        const std::vector<bool>& checked, core::StopToken stop = {});
    void install(std::shared_ptr<Prepared> prepared);
    bool load(const mega_service::UploadSelection& original, const std::vector<bool>& checked);
    void clear();
    void setVideoLabels(int node, QStringList labels);
    std::vector<bool> mask() const;
    static QString describe(int files, int folders, qint64 size);
    QString summary() const;
    bool any() const { return selected_ > 0; }
    bool all() const { return selected_ == nodes_.size(); }
    Q_INVOKABLE void setSelected(int row, bool include);
    Q_INVOKABLE void selectAll(bool include);
    Q_INVOKABLE void keepOnly(int row);
    Q_INVOKABLE void toggleExpanded(int row);
signals:
    void changed();
    void edited();
private:
    struct Node {
        qsizetype start;
        int length, parent, depth, end;
        qint64 size, selectedBytes = 0;
        int selected = 0, row = -1;
        bool folder, expanded;
        Qt::CheckState check(int i) const {
            return !selected ? Qt::Unchecked : selected == end - i ? Qt::Checked : Qt::PartiallyChecked;
        }
    };
    void mark(int index, bool include);
    void update(int row, bool include, bool exclusive);
    QString names_;
    QVector<Node> nodes_;
    std::vector<bool> included_;
    QVector<int> visible_;
    QHash<int, QStringList> labels_;
    QHash<int, QVector<int>> children_;
    int selected_ = 0, folders_ = 0;
    qint64 bytes_ = 0, totalBytes_ = 0;
    int totalFiles_ = 0, totalFolders_ = 0;
};

} // namespace mb2::desktop
