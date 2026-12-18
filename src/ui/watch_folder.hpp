#pragma once

#include "public_folder_controller.hpp"

#include <QTimer>
#include <functional>
#include <memory>

namespace mb2::desktop {

class DesktopPreferences;
class ProxyController;

// GUI-thread acknowledgements arrive only after both the vault and SQLite
// have accepted an item. Queuing a batch in the view is not a receipt.
struct InboxBatch {
    QByteArray token;
    qsizetype remaining = 0;
    bool ok = true;
    std::function<void(bool)> finished;
    std::string entryId(const QByteArray& source, std::uint64_t handle) const;
    void acknowledge(bool accepted);
};

class WatchFolder final : public QObject
{
public:
    using FindAccount = std::function<QObject*(const QString&)>;
    WatchFolder(DesktopPreferences&, TransferController&, ProxyController&, FindAccount);
    ~WatchFolder() override;

private:
    friend struct FolderTest;
    struct Input {
        QString path;
        qint64 size, modified;
        QByteArray token;
    };
    void reset();
    void scan();
    void next();
    void submit(QStringList links);
    void complete(bool accepted);
    void advance(bool success);

    DesktopPreferences& prefs_;
    TransferController& transfers_;
    ProxyController& proxies_;
    FindAccount findAccount_;
    PublicFolderController resolver_;
    QThreadPool io_;
    QTimer timer_;
    quint64 generation_ = 0;
    QList<Input> inputs_;
    Input current_{};
    QString error_;
};

} // namespace mb2::desktop
