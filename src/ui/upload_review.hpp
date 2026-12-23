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
        QString name;
        int parent, depth;
        bool folder;
        qint64 size;
        qint64 selectedBytes = 0;
        QVector<int> children{};
        int end = 0;
        bool expanded = false;
        int row = -1;
        QStringList labels{};
        Qt::CheckState check = Qt::Checked;
    };
    void rebuild();
    void recount();
    void mark(int index, bool include);
    QVector<Node> nodes_;
    QVector<int> roots_, visible_;
    int selected_ = 0, folders_ = 0;
    qint64 bytes_ = 0, totalBytes_ = 0;
    int totalFiles_ = 0, totalFolders_ = 0;
};

} // namespace mb2::desktop
