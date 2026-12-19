#include "release_update.hpp"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <cstdlib>

#include <QTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QNetworkProxy>
#include <QThread>

namespace mb2::desktop {
struct ReleaseUpdateTest {
    static bool receive(ReleaseUpdate& updater, const QByteArray& body, bool cancel = false) {
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost)) return false;
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto* client = server.nextPendingConnection();
            QObject::connect(client, &QTcpSocket::readyRead, client, [client, body] {
                client->readAll();
                client->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\n\r\n" + body);
                client->disconnectFromHost();
            });
        });
        updater.network_.setProxy(QNetworkProxy::NoProxy);
        updater.work_ = std::make_unique<QTemporaryDir>();
        if (!updater.work_->isValid()) return false;
        updater.zip_.setFileName(updater.work_->filePath("download.zip"));
        updater.hash_.reset();
        if (!updater.zip_.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
        QEventLoop loop;
        QObject::connect(&updater, &ReleaseUpdate::changed, &loop, [&] {
            if (updater.state() == "ready" || updater.state() == "error") loop.quit();
        });
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        updater.request(QUrl(QString("http://127.0.0.1:%1/test").arg(server.serverPort())));
        if (cancel) updater.cancel();
        else loop.exec();
        return !updater.active_ && !updater.child_ && !updater.zip_.isOpen();
    }

    static bool webFallback() {
        const auto previous = QCoreApplication::applicationVersion();
        QCoreApplication::setApplicationVersion("1.2.3");
        ReleaseUpdate updater;
        updater.platform_.clear();
        const QString file = "v1.2.4/MegaBasterd2-1.2.4-Windows-x64.zip";
        const QByteArray anchor = "<li><a href=\"/tonikelope/megabasterd/releases/download/" + file.toUtf8() + "\">zip</a>";
        const QByteArray digest = "<span>sha256:" + QByteArray(64, 'a') + "</span></li>";
        const auto row = anchor + digest;
        if (ReleaseUpdate::webDigest(row, file) != QByteArray::fromHex(QByteArray(64, 'a')) ||
            !ReleaseUpdate::webDigest(row + row, file).isEmpty() ||
            !ReleaseUpdate::webDigest(anchor + "</li><li>" + digest, file).isEmpty() ||
            !ReleaseUpdate::webDigest(row, file + ".exe").isEmpty()) return false;
        const QString base = "https://github.com/tonikelope/megabasterd/releases/tag/";
        for (const auto& bad : QStringList{base + "1.2.4-beta", base + "1.2.4?x", "https://example.org/tag/1.2.4"}) {
            updater.acceptReleaseRedirect(QUrl(bad));
            if (updater.state() != "error") return false;
        }
        updater.acceptReleaseRedirect(QUrl(base + "1.2.3"));
        if (updater.state() != "current") return false;
        updater.acceptReleaseRedirect(QUrl(base + "v1.2.4"));
        updater.download();
        QCoreApplication::setApplicationVersion(previous);
        return updater.state() == "available" && updater.version() == "1.2.4" && !updater.automatic() &&
               !updater.active_ && updater.package_.digest.isEmpty();
    }
    static bool notices() {
        for (int run = 0; run < 2; ++run) {
            QStringList notifications;
            ReleaseUpdate updater;
            QObject::connect(&updater, &ReleaseUpdate::updateAvailable, &updater,
                [&](const QString& version) { notifications.append(version); });
            updater.setState("current");
            updater.setState("error");
            updater.setState("available");
            if (!notifications.isEmpty()) return false;
            updater.package_.version = "2.0.0";
            updater.setState("available");
            updater.setState("downloading");
            updater.setState("available");
            updater.setState("checking");
            updater.package_.version = "2.0.1";
            updater.setState("available");
            if (notifications != QStringList{"2.0.0"}) return false;
        }
        return true;
    }
    static bool simulate() {
        if (!webFallback() || !notices()) return false;
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
        QTemporaryDir root;
        if (!root.isValid()) return false;
        ReleaseUpdate updater;
        updater.work_ = std::make_unique<QTemporaryDir>(root.path() + "/work-XXXXXX");
        updater.zip_.setFileName(updater.work_->filePath("package.zip"));
        if (!updater.work_->isValid()) return false;
#ifdef Q_OS_WIN
        updater.target_ = root.filePath("MegaBasterd2.exe");
        if (!QFile::copy(QCoreApplication::applicationFilePath(), updater.target_)) return false;
        QProcess archive;
        archive.setWorkingDirectory(root.path());
        archive.start(qEnvironmentVariable("SystemRoot") + "/System32/tar.exe",
                      {"-a", "-cf", updater.zip_.fileName(), "MegaBasterd2.exe"});
        if (!archive.waitForFinished() || archive.exitCode()) return false;
        const auto marker = root.filePath("restarted");
#else
        updater.target_ = root.filePath("installed");
        const auto marker = updater.target_ + "/bin/restarted";
        updater.package_.file = "v2.0.10/MegaBasterd2-2.0.10-Linux-x64.zip";
        if (!QDir().mkpath(updater.target_)) return false;
        if (QProcess::execute("/usr/bin/python3", {"-c", R"PY(
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w') as archive:
    app = zipfile.ZipInfo('MegaBasterd2-2.0.10-Linux-x64/bin/megabasterd2')
    app.external_attr = 0o100755 << 16
    archive.writestr(app, '#!/bin/sh\nif [ "$1" = "--check-startup" ]; then test -z "$MB2_PROBE_FAILURE"; exit $?; fi\ntouch restarted\n')
)PY", updater.zip_.fileName()}) != 0) return false;
#endif
        QFile original(updater.zip_.fileName());
        if (!original.open(QIODevice::ReadOnly)) return false;
        const auto data = original.readAll();
        original.close();
        updater.package_.digest = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        updater.package_.size = data.size();
        if (!receive(updater, data, true) || updater.work_) return false;
        for (const auto& invalid : {data.left(data.size() / 2), data + "!", QByteArray(data.size(), 'x')}) {
            if (!receive(updater, invalid) || updater.state() != "error" || updater.work_) return false;
        }
        qputenv("MB2_PROBE_FAILURE", "1");
        const bool rejected = receive(updater, data) && updater.state() == "error" && !updater.work_;
        qunsetenv("MB2_PROBE_FAILURE");
        if (!rejected || !QFileInfo::exists(updater.target_)) return false;
        if (!receive(updater, data) || updater.state() != "ready") return false;
        updater.install();
        QFile collision(updater.target_ + ".previous-2.0.9");
        if (!collision.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
        collision.close();
        if (updater.restart() || !QFileInfo::exists(updater.target_) || !collision.remove()) return false;
        if (!updater.restart()) return false;
        for (int i = 0; i < 250 && !QFileInfo::exists(marker); ++i)
            QThread::msleep(20);
        return QFileInfo::exists(marker) &&
               QFileInfo::exists(updater.target_ + ".previous-2.0.9");
#else
        return true;
#endif
    }
};
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (QCoreApplication::applicationFilePath().endsWith("/MegaBasterd2.exe", Qt::CaseInsensitive)) {
        if (app.arguments().contains("--check-startup")) return qEnvironmentVariableIsSet("MB2_PROBE_FAILURE") ? EXIT_FAILURE : EXIT_SUCCESS;
        QFile marker("restarted");
        return marker.open(QIODevice::NewOnly | QIODevice::WriteOnly) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#endif
    using namespace mb2::desktop;
    const auto release = [](QString version, QString platform, bool beta = false) {
        QJsonObject asset{{"name", "MegaBasterd2-" + version + "-" + platform + ".zip"},
                          {"state", "uploaded"}, {"size", 42}, {"digest", "sha256:" + QString(64, 'a')}};
        return QJsonObject{{"tag_name", "v" + version}, {"prerelease", beta}, {"draft", false},
                           {"assets", QJsonArray{asset}}};
    };
    const auto stable = QJsonDocument(QJsonArray{
        release("1.0.18", "Windows-x64"), release("1.0.19", "Windows-x64", true),
        release("1.0.17", "Windows-x64")}).toJson();
    if (selectRelease(stable, "1.0.17", "Windows-x64").version != "1.0.18" ||
        selectRelease(stable, "1.0.18", "Windows-x64").size ||
        selectRelease(stable, "2.0.16", "Windows-x64").size) {
        qCritical("Stable release selection offered a downgrade, duplicate or prerelease");
        return EXIT_FAILURE;
    }
    QJsonArray rows{release("8.61", "Windows-x64"), release("2.0.20", "Windows-x64", true),
                    release("2.0.10", "Windows-x64"), release("2.0.9", "Windows-x64"),
                    release("2.0.11", "Linux-x64")};
    const auto json = QJsonDocument(rows).toJson();
    if (selectRelease(json, "2.0.8", "Windows-x64").version != "2.0.10" ||
        selectRelease(json, "2.0.10", "Windows-x64").size ||
        selectRelease(json, "2.0.9", "").version != "2.0.10" ||
        selectRelease(json, "2.0.8", "Linux-x64").version != "2.0.11" ||
        selectRelease("{}", "2.0.8", "").size != -1 ||
        selectRelease(QByteArray(json).replace("sha256:", "broken:"), "2.0.8", "Windows-x64").size != -1)
        return EXIT_FAILURE;
    const auto installer = QByteArray(json).replace("Windows-x64.zip", "Windows-x64-Setup.exe");
    if (selectRelease(installer, "2.0.8", "Windows-x64-Setup").version != "2.0.10" ||
        selectRelease(json, "2.0.8", "Windows-x64-Setup").size ||
        selectRelease(installer, "2.0.8", "Windows-x64").size)
        return EXIT_FAILURE;
    app.setApplicationVersion("2.0.9");
    return ReleaseUpdateTest::simulate() ? EXIT_SUCCESS : EXIT_FAILURE;
}
