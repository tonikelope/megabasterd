#pragma once
#include <QNetworkAccessManager>
#include <QTemporaryDir>
#include <QProcess>
#include <QFile>
#include <QCryptographicHash>
#include <memory>

namespace mb2::desktop {
struct ReleasePackage {
    QString version;
    QString file;
    QByteArray digest;
    qint64 size = 0;
};
ReleasePackage selectRelease(const QByteArray& json, const QString& current, const QString& platform);

class ReleaseUpdate final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool automatic READ automatic CONSTANT)
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
public:
    ReleaseUpdate();
    ~ReleaseUpdate() override;
    bool automatic() const { return !platform_.isEmpty(); }
    Q_INVOKABLE void openRelease() const;
    QString state() const { return state_; }
    QString version() const { return package_.version; }
    int progress() const { return progress_; }
    Q_INVOKABLE void check();
    Q_INVOKABLE void download();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void install();
    bool restart();
signals:
    void changed();
    void restartRequested();
    void updateAvailable(const QString& version);
private:
    friend struct ReleaseUpdateTest;
    void setState(QString state);
    void request(const QUrl& url);
    void checkWebRelease();
    void acceptReleaseRedirect(const QUrl& url);
    void checkWebAsset(const QString& tag, const QString& version);
    void checkWebSize(ReleasePackage candidate);
    static QByteArray webDigest(const QByteArray& html, const QString& file);
    void unpack();
    void run(QString command, QStringList arguments, bool probe);
    QString platform_, target_, staged_, state_ = "idle";
    int progress_ = 0;
    ReleasePackage package_;
    bool updateAnnounced_ = false;
    std::unique_ptr<QTemporaryDir> work_;
    QFile zip_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    QNetworkAccessManager network_;
    QNetworkReply* active_ = nullptr;
    QProcess* child_ = nullptr;
};
}
