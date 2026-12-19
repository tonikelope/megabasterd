#pragma once

#include "persistence/transfer_store.hpp"
#include <QObject>
#include <QThreadPool>
#include <QUrl>
#include <QStringList>
#include <QQueue>
#include <QVariantMap>
#include <future>
#include <atomic>
#ifdef MB2_DESKTOP_TEST
#include <functional>
#include <utility>
#endif

namespace mb2::desktop {
struct DownloadedParts {
    QString path;
    QStringList receipts;
};
DownloadedParts collectPart(persistence::TransferStore& store, const persistence::HistoryEntry& entry);

class FileTools final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool checksumFailed READ checksumFailed NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString automaticFile READ automaticFile NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
public:
    ~FileTools() override;
    void openRecovery(const QString& path);
    Q_INVOKABLE void requestShutdown();
    Q_INVOKABLE void discardFailure(const QString& id);
    Q_INVOKABLE bool draining() const { return storage_.activeThreadCount() != 0; }
    static QString describe(persistence::FileStatus status);
#ifdef MB2_DESKTOP_TEST
    std::function<void()> beforeRemoval;
    std::function<void()> beforeVerification;
    static std::pair<qint64, qint64> takeCopyTotals();
#endif
    bool busy() const { return busy_; }
    bool checksumFailed() const { return checksumFailed_; }
    int progress() const { return progress_; }
    QString message() const { return message_; }
    QString automaticFile() const { return automaticFile_; }
    Q_INVOKABLE void queueMerge(const QString& path, const QStringList& receipts, bool cleanup);
    Q_INVOKABLE void keepAutomaticParts();
    Q_INVOKABLE void stopAutomatic();

    Q_INVOKABLE QUrl parentFolder(const QUrl& file) const;
    Q_INVOKABLE bool accepts(const QList<QUrl>& files, bool merge) const;
    Q_INVOKABLE QString displayPath(const QUrl& location) const;
    Q_INVOKABLE void start(const QList<QUrl>& sources, const QUrl& folder, int sizeMiB, bool merge,
                           bool removeParts = false, bool createChecksum = false);
    Q_INVOKABLE void cancel() { cancelled_.store(true); }
    Q_INVOKABLE void reset();
signals:
    void changed();
    void recoveryFailed(QString id, QString name, QString reason);
    void automaticFailed();
    void checksumMismatch(QString fileName);
    void resultsReady(std::vector<mb2::persistence::HistoryEntry> results);
private:
    void run(const QList<QUrl>& sources, const QUrl& folder, int sizeMiB, bool merge,
             bool removeParts, QStringList receipts, bool createChecksum = false);
    void nextMerge();
    struct Pending { QString path; QStringList receipts; bool cleanup; };
    QQueue<Pending> waiting_;
    QString recoveryPath_;
    QByteArray recoveryKey_;
    QQueue<QVariantMap> plans_;
    QList<QVariantMap> failed_;
    QThreadPool storage_;
    std::shared_future<bool> savePlans();
    std::atomic_bool closing_{false};
    bool loading_ = false, recovering_ = false;
    QString automaticFile_;
    QThreadPool pool_;
    std::atomic_bool cancelled_{false};
    std::atomic_bool keepAutomatic_{false};
    bool busy_ = false, checksumFailed_ = false;
    int progress_ = 0;
    QString message_;
};
} // namespace mb2::desktop
