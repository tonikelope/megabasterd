#pragma once
#include "core/cancellation.hpp"
#include "proxy_controller.hpp"
#include "mega/private_download.hpp"
#include "diagnostic_log.hpp"
#include <QTcpServer>
#include <QSettings>
#include <QQueue>

namespace mb2::desktop {
class Streaming final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList sidDomains READ sidDomains NOTIFY permissionsChanged)
    Q_PROPERTY(QString url READ url NOTIFY videosChanged)
    Q_PROPERTY(QVariantList videos READ videos NOTIFY videosChanged)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(int buffered READ buffered NOTIFY changed)
    Q_PROPERTY(int capacity READ capacity NOTIFY changed)
    Q_PROPERTY(int port READ port NOTIFY changed)
    Q_PROPERTY(QStringList profiles READ profiles NOTIFY profilesChanged)
    Q_PROPERTY(int selected READ selected NOTIFY profilesChanged)
    Q_PROPERTY(int effectiveMask READ effectiveMask NOTIFY profilesChanged)
    Q_PROPERTY(int mask READ mask NOTIFY profilesChanged)
    Q_PROPERTY(bool all READ all NOTIFY profilesChanged)
public:
    Streaming(ProxyController&, DiagnosticLog&, bool test);
    ~Streaming() override;
    static bool configure();
    static bool configure(QSettings& config);
    QString url() const;
    QString message() const { return error_; }
    bool active() const { return session_ != nullptr; }
    int readers() const;
    int buffered() const { return buffered_; }
    int capacity() const { return config_.value("capacity",64).toInt(); }
    int port() const { return config_.value("port", 8181).toInt(); }
    QStringList profiles() const;
    int selected() const { return ids().indexOf(config_.value("selected").toString()); }
    int effectiveMask() const;
    int mask() const { return config_.value("mask", selected() < 0 || all() ? 0 : 15).toInt(); }
    bool all() const { return config_.value("all").toBool(); }
    Q_INVOKABLE QVariantMap profile(int index) const;
    Q_INVOKABLE bool save(int index, QString name, QString host, int port, QString protocol, QString user, QString password);
    Q_INVOKABLE bool testProxy(int index, QString host, int port, QString protocol, QString user, QString password);
    Q_INVOKABLE void cancelProxyTest() { probeStop_.request_stop(); }
    Q_INVOKABLE bool choose(int index, bool everything, int mask);
    Q_INVOKABLE void remove(int index);
    void setRegistry(std::shared_ptr<mega_service::DriveDownloads> value) { registry_ = std::move(value); }
    QStringList sidDomains() const { return domains_; }
    Q_INVOKABLE bool validDomain(QString domain) const;
    Q_INVOKABLE bool permit(QString domain, bool allow);
    Q_INVOKABLE void start(QString links, int port, bool smart, int mib, QString key = {}, QObject* selected = nullptr);
    Q_INVOKABLE void stop();
    QVariantList videos() const { return videos_; }
    Q_INVOKABLE void copy(int index);
signals:
    void changed();
    void permissionsChanged();
    void profilesChanged();
    void proxyTestFinished(QString result);
    void videosChanged();
private:
    struct Part { std::string link; qint64 size; int number; bool authenticated; };
    struct Video {
        QString name;
        QByteArray path;
        std::vector<Part> parts;
        qint64 size = 0;
        int count = 0;
    };
    struct Session {
        quint64 identity = 0;
        core::StopSource cancel;
        std::vector<Video> videos;
        qint64 capacity = 0;
        std::atomic<qint64> used{0};
        ProxyController::CatalogSnapshot routes;
        mega_service::SmartProxyOptions options;
    };
    struct Client;
    void accept();
    void request(const std::shared_ptr<Client>&);
    void pump(const std::shared_ptr<Client>&);
    void produce(const std::shared_ptr<Client>&, const std::shared_ptr<Session>&);
    QStringList ids() const { return config_.value("ids").toStringList(); }
    void updatePermissions();
    QStringList domains_;
    std::shared_ptr<mega_service::DriveDownloads> registry_;
    QSettings config_;
    ProxyController& proxies_;
    DiagnosticLog& log_;
    bool test_;
    bool probing_ = false;
    core::StopSource probeStop_;
    QThreadPool probePool_;
    QTcpServer server_;
    QThreadPool pool_;
    std::shared_ptr<Session> session_;
    QList<std::shared_ptr<Client>> clients_;
    std::weak_ptr<Client> current_;
    QString error_;
    QVariantList videos_;
    int buffered_ = 0;
};
}
