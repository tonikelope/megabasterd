#pragma once

#include <QObject>
#ifdef Q_OS_WIN
#include <QRect>
#endif
#include <QPointer>

#include <memory>

class QMenu;
class QSystemTrayIcon;
class QWindow;
class QTimer;
class QWidget;

namespace mb2::desktop {

class DesktopTray final : public QObject
{
    Q_OBJECT

public:
    explicit DesktopTray(QWindow* window, QObject* parent = nullptr);
    ~DesktopTray() override;

    Q_INVOKABLE bool available() const;
    Q_INVOKABLE void setEnabled(bool enabled);

    void updateActivity(int downloads, const QString& downSpeed, int uploads, const QString& upSpeed, int readers = -1);
    void showWindow();
    void notifyUpdate(const QString& version);
    void requestExit();
    void transfersFinished(bool quit, bool downloads, bool uploads, bool downloadFailed, bool uploadFailed);

signals:
    void maximizedChanged(bool maximized);

private:
#ifdef MB2_DESKTOP_TEST
    friend struct TrayTest;
#endif
#ifdef Q_OS_WIN
    struct WindowsHover;
    std::unique_ptr<WindowsHover> nativeHover_;
    void pollWindowsHover(const QPoint& cursor, const QRect& icon, QStringView surface);
    void* trayHandle() const;
    bool anchoredAtCursor_ = false;
    QRect notifiedIcon_;
#endif
    void createTray();
    void inspectHover(const QPoint& cursor, const QRect& icon);
    void dismissCard();
    std::unique_ptr<QWidget> card_;
    QTimer* hover_ = nullptr;
    bool hovering_ = false;
    bool menuOpen_ = false;
    bool suppressed_ = false;
    int downloads_ = 0, uploads_ = 0, readers_ = -1;
    QString downSpeed_, upSpeed_;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool quitting_ = false;

    QString tooltip_;
    QPointer<QWindow> window_;
    std::unique_ptr<QMenu> menu_;
    std::unique_ptr<QSystemTrayIcon> tray_;
    bool hiddenByTray_ = false;
    bool restoreMaximized_ = false;
};

} // namespace mb2::desktop
