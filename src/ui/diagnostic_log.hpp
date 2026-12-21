#pragma once

#include "mega/download_trace.hpp"
#include "automation.hpp"
#include "mega/slow_upload.hpp"
#include "persistence/transfer_store.hpp"
#include <QSortFilterProxyModel>
#include <QStringListModel>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

namespace mb2::desktop {
struct ProxyTestTrace;
class ProxyController;

// Only typed events enter the log. Never accept SDK messages, URLs, paths,
// credential identifiers, usernames, account handles or proxy addresses.
class DiagnosticLog final : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(bool recording READ recording WRITE setRecording NOTIFY recordingChanged)
    Q_PROPERTY(bool reading READ reading NOTIFY viewChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
public:
    Q_PROPERTY(int capacity READ capacity CONSTANT)
    int capacity() const { return limit; }
    DiagnosticLog();
    ~DiagnosticLog() override;
    bool recording() const { return recording_; }
    bool reading() const { return sourceModel() == &loaded_; }
    bool busy() const { return busy_; }
    void setRecording(bool enabled);
    void download(int origin, int state, int slotsCount, bool proxy);
    void observeProxyTests(ProxyController& proxies);
    void proxyTest(const ProxyTestTrace& trace);
    void network(unsigned task, mega_service::DownloadEvent event);
    void result(int status, int error, int service = 0);
    void quotaSwitch(unsigned task, bool direct);
    void automation(Automation::Event event, Automation::Activity state);
    void recovery(Automation::Recovery event, quint64 incident, int detail = 0);
    void limits(int status, int seconds, bool providerApi = false);
    void reconnect(unsigned task, int idleMinutes);
    void uploadActivity(mega_service::UploadEvent event);
    void upload(bool complete, bool cancelled, int connections, bool linked);
    void account(int action, int status, int error);
    void language(int index);
    void service(int service, int action, int code, bool finished);
    void streaming(int method, int status, qint64 start, qint64 end, qint64 bytes);
    void uploadRecoveryFailure(bool plan);
    void fileFailure(persistence::FileAction action, persistence::FileStatus status, int count);
    Q_INVOKABLE void search(const QString& text);
    Q_INVOKABLE void clearLog();
    Q_INVOKABLE void copyRows();
    Q_INVOKABLE void copyLine(const QString& text);
    Q_INVOKABLE void file(const QUrl& url, bool save);
    Q_INVOKABLE void live();
signals:
    void recordingChanged();
    void busyChanged();
    void viewChanged();
    void fileDone(bool ok);

private:
    static constexpr int limit = 10000;
    void append(const QString& line);
    void flush();
    QString selection() const;
    bool recording_ = false, busy_ = false;
    QStringList pending_;
    QStringListModel current_, loaded_;
    QTimer batch_;
    QThreadPool io_;
};
} // namespace mb2::desktop
