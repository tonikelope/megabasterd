#pragma once

#include <QLocalServer>
#include <QLockFile>

namespace mb2::desktop {

class DesktopInstance final : public QObject
{
    Q_OBJECT
public:
    explicit DesktopInstance(const QString& profile);
    ~DesktopInstance() override;
    enum class Result { primary, activated, differentVersion, failed };
    Result start();

signals:
    void activate();

private:
    QLockFile lock_;
    QString versionPath_;
    QString serverName_;
    QLocalServer server_;
};

} // namespace mb2::desktop
