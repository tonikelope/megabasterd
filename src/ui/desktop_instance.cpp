#include "desktop_instance.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QCoreApplication>
#include <QSaveFile>
#include <QFile>
#include <QLocalSocket>
#include <QThread>

namespace mb2::desktop {

DesktopInstance::DesktopInstance(const QString& profile)
    : lock_(QDir(profile).filePath(QStringLiteral("desktop.lock"))),
      versionPath_(QDir(profile).filePath(QStringLiteral("desktop.version"))),
      serverName_(QStringLiteral("megabasterd2-") + QString::fromLatin1(
          QCryptographicHash::hash(QDir(profile).absolutePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(32)))
{
    lock_.setStaleLockTime(0);
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&server_, &QLocalServer::newConnection, this, [this] {
        while (auto* socket = server_.nextPendingConnection()) {
            socket->disconnectFromServer();
            socket->deleteLater();
            emit activate();
        }
    });
}

DesktopInstance::~DesktopInstance()
{
    if (lock_.isLocked()) QFile::remove(versionPath_);
}

DesktopInstance::Result DesktopInstance::start()
{
    // Only the profile lock owner can remove a stale local socket after a crash.
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (lock_.tryLock()) {
            // Publish the version while holding the profile lock, before accepting activations.
            QSaveFile info(versionPath_);
            const auto signature = QByteArray::number(QCoreApplication::applicationPid()) + '/' +
                                   QCoreApplication::applicationVersion().toUtf8();
            if (!info.open(QIODevice::WriteOnly) || info.write(signature) != signature.size() || !info.commit())
                return Result::failed;
            QLocalServer::removeServer(serverName_);
            return server_.listen(serverName_) ? Result::primary : Result::failed;
        }
        if (lock_.error() != QLockFile::LockFailedError) return Result::failed;
        qint64 pid = 0;
        QFile info(versionPath_);
        if (!lock_.getLockInfo(&pid, nullptr, nullptr) || !info.open(QIODevice::ReadOnly) ||
            info.read(128) != QByteArray::number(pid) + '/' + QCoreApplication::applicationVersion().toUtf8()) {
            // Older builds have no version marker. Allow a new primary time to publish it.
            if (attempt >= 5) return Result::differentVersion;
            QThread::msleep(40);
            continue;
        }
        info.close();
        QLocalSocket client;
        client.connectToServer(serverName_);
        if (client.waitForConnected(100)) {
            client.disconnectFromServer();
            return Result::activated;
        }
        QThread::msleep(40);
    }
    return Result::failed;
}

} // namespace mb2::desktop
