#pragma once

#include "core/cancellation.hpp"
#include "link_account.hpp"
#include "mega/mega_public_folder.hpp"

#include <QAbstractListModel>
#include <QThreadPool>
#include <QSet>
#include <QUrl>
#include <functional>
#include <memory>

namespace mb2::desktop {

class TransferController;
struct InboxBatch;

class PublicFolderController final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool cacheChoice READ cacheChoice NOTIFY stateChanged)
    Q_PROPERTY(bool pruned READ pruned NOTIFY selectionChanged)
    Q_PROPERTY(bool opened READ opened NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(QString message READ message NOTIFY stateChanged)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    Q_PROPERTY(int fileCount READ fileCount NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedSize READ selectedSize NOTIFY selectionChanged)

public:
    explicit PublicFolderController(QObject* parent = nullptr);
    ~PublicFolderController() override;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    void setTransferController(TransferController& transfers) { transfers_ = &transfers; }
    void setCacheDirectory(const QString& path) { cacheDirectory_ = path; }
    bool cacheChoice() const { return !pendingLinks_.isEmpty(); }
    bool pruned() const { return !original_.empty(); }
    bool opened() const { return !nodes_.empty(); }
    bool busy() const { return busy_; }
    QString message() const { return message_; }
    int selectedCount() const { return opened() ? nodes_.front().selected : 0; }
    int fileCount() const { return opened() ? nodes_.front().files : 0; }
    QString selectedSize() const;
    Q_INVOKABLE bool acceptsLink(const QString& link) const;
    Q_INVOKABLE void addFiles(const QStringList& links, const QUrl& directory, bool proxy);
    Q_INVOKABLE void openLinks(const QStringList& links, bool reload = false);
    Q_INVOKABLE void chooseCache(bool useSaved);
    Q_INVOKABLE void open(const QString& link);
    Q_INVOKABLE bool selectDownloadAccount(QObject* session);
    Q_INVOKABLE void close();
    Q_INVOKABLE void cancel() { stop_.request_stop(); }
    Q_INVOKABLE void requestShutdown() { closing_ = true; cancel(); }
    Q_INVOKABLE void keepSelected();
    Q_INVOKABLE void keepOnly(int row);
    Q_INVOKABLE void restoreTree();
    Q_INVOKABLE void setSelected(int row, bool selected);
    Q_INVOKABLE void toggleExpanded(int row);
    Q_INVOKABLE bool queue(const QUrl& directory, bool proxy);

signals:
    void queuedFiles();
    void reviewSelection();
    void selectionChanged();
    void stateChanged();

private:
    friend class WatchFolder;
    std::shared_ptr<InboxBatch> inbox_;
    LinkAccount downloadAccount_;
    friend struct FolderTest;
    friend class FolderCache;
    static constexpr int maxDepth = 128;
    static constexpr int maxNodes = 500000;
    struct Node {
        QString name;
        std::uint64_t handle;
        int parent;
        int depth;
        bool folder;
        int end = 0;
        bool expanded = false;
        int files = 0;
        int selected = 0;
        qint64 size = 0;
        qint64 selectedBytes = 0;
        int source = 0;
    };
    using Tree = QVector<Node>;
    struct Builder {
        Tree& tree;
        QSet<quint64> visited;
        int append(const mega_service::PublicFolderNode& item, int parent, QSet<QString>& used);
        bool finish(int index);
    };
    using Children = std::function<mega_service::PublicFolderPage(std::uint64_t, std::size_t)>;
    static mega_service::PublicFolderStatus readTree(Tree& tree, const mega_service::PublicFolderNode& root,
                                                     const Children& children, core::StopToken stop);
    enum class Policy { ask, saved, fresh };
    void startLinks(QStringList links, Policy policy);
    QString cacheDirectory_;
    QStringList pendingLinks_;
    void replace(Tree nodes, QList<QByteArray> links, QString message);
    void appendVisible(QVector<int>& target, int begin, int end) const;
    void finishTreeReset();
    struct Totals { qint64 size; int files; };
    QVector<Totals> original_;
#ifdef MB2_DESKTOP_TEST
    std::function<mega_service::PublicFolderStatus(Tree&, std::string_view)> fixture_;
#endif
    TransferController* transfers_ = nullptr;
    Tree nodes_;
    QVector<int> visible_;
    QList<QByteArray> links_;
    QString message_;
    QUrl automaticDestination_;
    bool automaticProxy_ = false;
    bool busy_ = false;
    bool closing_ = false;
    core::StopSource stop_;
    QThreadPool pool_;
};

} // namespace mb2::desktop
