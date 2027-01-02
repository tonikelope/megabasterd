#include "../../src/ui/desktop_tray.hpp"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QScreen>
#include <QTimer>
#include <QDir>
#include <QWidget>
#include <QIcon>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QThread>
#include <QWindow>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <QCursor>
#endif

#include <cstdlib>
#include <iostream>

namespace mb2::desktop {

namespace {
class TestWindow final : public QWindow {
public:
    bool ignoreExit = false;
    int attempts = 0;
    void closeEvent(QCloseEvent* event) override {
        ++attempts;
        if (ignoreExit) event->ignore();
        else event->accept();
    }
};

bool waitVisible(const QWindow& window, bool visible, bool maximized = false)
{
    QElapsedTimer timer;
    timer.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (window.isVisible() == visible && (!maximized || window.windowState() == Qt::WindowMaximized))
            return true;
        QThread::msleep(2);
    } while (timer.elapsed() < 1500);
    return false;
}
} // namespace

struct TrayTest {
    static bool run() {
        const auto fail = [](int at) {
            std::cerr << "System tray test failed at " << at << '\n';
            return false;
        };
        TestWindow host;
        // No real profile, interactive menu, notifications or user input.
        // Match the framed ApplicationWindow. A frameless maximized tool can cover
        // the whole monitor on Windows, so Qt reports it as fullscreen on restore.
        host.setFlags(Qt::Tool | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                      Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint | Qt::WindowDoesNotAcceptFocus);
        host.setOpacity(0);
        host.resize(40, 40);
        DesktopTray tray(&host);
        tray.setEnabled(true);
        host.show();
        if (!waitVisible(host, true)) return fail(__LINE__);
        bool remembered = false;
        QObject::connect(&tray, &DesktopTray::maximizedChanged, &host, [&](bool value) { remembered = value; });
        host.showMaximized();
        if (!waitVisible(host, true) || !remembered) return fail(__LINE__);
        tray.hiddenByTray_ = true;
        host.hide();
        host.setWindowState(Qt::WindowNoState);
        tray.showWindow();
        tray.showWindow();
        if (!waitVisible(host, true) || !remembered || host.windowState() != Qt::WindowMaximized) return fail(__LINE__);
        host.showNormal();
        if (!waitVisible(host, true) || remembered) return fail(__LINE__);
        const bool native = tray.available();
        if (!native) tray.createTray();
#ifdef Q_OS_WIN
        if (native) {
            for (int pass = 0; pass < 2; ++pass) {
                if (pass) {
                    tray.setEnabled(false);
                    tray.setEnabled(true);
                }
                const auto hwnd = static_cast<HWND>(tray.trayHandle());
                if (!hwnd) return fail(__LINE__);
                const auto cursor = QCursor::pos();
                const QRect arrow(cursor - QPoint(10, 10), QSize(20, 20));
                tray.pollWindowsHover(cursor, arrow, u"Shell_TrayWnd");
                tray.pollWindowsHover(cursor, arrow, u"Shell_TrayWnd");
                if (tray.hover_->isActive() || tray.hovering_) return fail(__LINE__);
                // A synthetic callback must never turn an ordinary application
                // window into an icon, even if the pointer stays completely still.
                for (auto event : {UINT(WM_MOUSEMOVE), UINT(NIN_POPUPOPEN)}) {
                    SendMessageW(hwnd, WM_APP + 101, 0, event);
                    if (!tray.hover_->isActive()) return fail(__LINE__);
                    tray.pollWindowsHover(cursor, tray.notifiedIcon_, u"Qt6101QWindowIcon");
                    if (tray.hover_->isActive() || tray.hovering_ ||
                        (tray.card_ && tray.card_->isVisible())) return fail(__LINE__);
                }
                for (QStringView surface : {u"Shell_TrayWnd", u"Shell_SecondaryTrayWnd",
                                            u"NotifyIconOverflowWindow", u"TopLevelWindowForOverflowXamlIsland"}) {
                    SendMessageW(hwnd, WM_APP + 101, 0, WM_MOUSEMOVE);
                    if (!tray.hover_->isActive() || tray.notifiedIcon_.isEmpty()) return fail(__LINE__);
                    const bool overflow = surface.contains(u"Overflow");
                    tray.anchoredAtCursor_ = overflow;
                    tray.notifiedIcon_ = overflow ? QRect(cursor - QPoint(5, 5), QSize(11, 11)) : arrow;
                    const auto geometry = overflow ? QRect{} : arrow;
                    tray.pollWindowsHover(cursor, geometry, surface);
                    tray.pollWindowsHover(cursor, geometry, surface);
                    if (!tray.card_ || !tray.card_->isVisible()) return fail(__LINE__);
                    if (pass) tray.pollWindowsHover(cursor + QPoint(100, 100), geometry, surface);
                    else tray.pollWindowsHover(cursor, geometry, u"Qt6101QWindowIcon");
                    if (tray.card_->isVisible() || tray.hover_->isActive()) return fail(__LINE__);
                }
            }
            std::cout << "Tray HWND: startup rejection, taskbars, overflow, departure and re-enable passed.\n";
        }
#endif
        const auto bounds = QGuiApplication::primaryScreen()->availableGeometry();
        const auto path = qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR");
        for (const bool dark : {false, true}) {
            host.setProperty("dark", dark);
            tray.updateActivity(3, QStringLiteral("11 MiB/s"), 2, QStringLiteral("7 MiB/s"));
            const QRect rect{dark ? bounds.bottomRight() - QPoint{25,25} : bounds.topLeft(), QSize{24,24}};
            tray.inspectHover(rect.center(), rect);
            if (tray.card_ && tray.card_->isVisible()) return fail(__LINE__);
            tray.inspectHover(rect.center(), rect);
            auto* card = tray.card_.get();
            if (!card || !card->isVisible() || !bounds.contains(card->geometry()) ||
                !card->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus) ||
                !card->windowFlags().testFlag(Qt::WindowTransparentForInput) ||
                !card->accessibleName().startsWith("MegaBasterd2 (by tonikelope) - ") ||
                !card->accessibleName().contains("3  /  11 MiB/s") ||
                !card->accessibleName().contains("2  /  7 MiB/s")) return fail(__LINE__);
            if (!path.isEmpty() && !card->grab().save(QDir(path).filePath(dark ? "tray-dark.png" : "tray-light.png")))
                return fail(__LINE__);
            const auto normal = card->height();
            tray.updateActivity(4, "120.56 MiB/s", 0, "0 B/s", 8);
            if (card->height() <= normal || !card->accessibleName().contains("Streaming  8")) return fail(__LINE__);
            tray.updateActivity(4, "120.56 MiB/s", 0, "0 B/s");
            if (card->height() != normal || card->accessibleName().contains("Streaming")) return fail(__LINE__);
            if (!card->accessibleName().contains("4  /  120.56 MiB/s")) return fail(__LINE__);
            tray.inspectHover(bounds.center(), rect);
            if (card->isVisible()) return fail(__LINE__);
        }
        std::cout << "Tray card hover, live counts and speeds, screen edges, no focus and dismissal passed.\n";
        tray.menu_->aboutToShow();
        const QRect testIcon(32, 32, 20, 20);
        for (int tick = 0; tick < 3; ++tick) tray.inspectHover(testIcon.center(), testIcon);
        if (tray.hovering_ || (tray.card_ && tray.card_->isVisible())) return fail(__LINE__);
        tray.menu_->aboutToHide();
        if (!native) {
            tray.tray_.reset();
            if (tray.tray_ || !host.close() || !waitVisible(host, false) || host.attempts != 1) return fail(__LINE__);
            std::cout << "No system tray available. Window closes normally.\n";
            return true;
        }
        auto* icon = tray.tray_.get();
        if (!icon || !icon->isVisible() || icon->icon().isNull() || !icon->contextMenu()) return fail(__LINE__);
        tray.updateActivity(3, QStringLiteral("11 MiB/s"), 2, QStringLiteral("7 MiB/s"));
#ifndef Q_OS_WIN
        if (!icon->toolTip().contains("3  /  11 MiB/s") || !icon->toolTip().contains("2  /  7 MiB/s"))
            return fail(__LINE__);
#endif
        auto& menu = *icon->contextMenu();
        const auto actions = menu.actions();
        if (actions.size() != 4 || !actions[2]->isSeparator()) return fail(__LINE__);
        menu.aboutToShow();
        if (actions[0]->icon().isNull() || actions[1]->icon().isNull() || actions[3]->icon().isNull())
            return fail(__LINE__);
        menu.setActiveAction(actions[0]);
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&menu, &leave);
        if (menu.activeAction()) return fail(__LINE__);
        const QRect simulatedIcon(32, 32, 20, 20);
        for (int tick = 0; tick < 3; ++tick) tray.inspectHover(simulatedIcon.center(), simulatedIcon);
        if (tray.hovering_ || (tray.card_ && tray.card_->isVisible())) return fail(__LINE__);
        menu.aboutToHide();
        if (!actions[0]->isEnabled() || !actions[1]->isEnabled() || !actions[3]->isEnabled()) return fail(__LINE__);
        actions[1]->trigger();
        if (!waitVisible(host, false) || host.attempts) return fail(__LINE__);
        menu.aboutToShow();
        if (actions[1]->isEnabled() || !actions[0]->isEnabled()) return fail(__LINE__);
        menu.aboutToHide();
        actions[0]->trigger();
        if (!waitVisible(host, true)) return fail(__LINE__);
        host.showMaximized();
        if (!waitVisible(host, true) || !remembered) return fail(__LINE__);
        host.showMinimized();
        if (!waitVisible(host, false)) return fail(__LINE__);
        const bool beforeRestore = tray.restoreMaximized_;
        icon->activated(QSystemTrayIcon::Trigger);
        if (!waitVisible(host, true, true) || host.windowState() != Qt::WindowMaximized) {
            qWarning() << "Tray restore" << beforeRestore << tray.restoreMaximized_ << host.isVisible()
                       << host.windowStates() << tray.hiddenByTray_;
            return fail(__LINE__);
        }
        host.close();
        if (!waitVisible(host, false) || host.attempts) return fail(__LINE__);
        icon->activated(QSystemTrayIcon::DoubleClick);
        if (!waitVisible(host, true, true) || host.windowState() != Qt::WindowMaximized) return fail(__LINE__);
        host.showNormal();
        if (!waitVisible(host, true) || remembered) return fail(__LINE__);
        host.close();
        if (!waitVisible(host, false) || host.attempts) return fail(__LINE__);
        icon->messageClicked();
        if (!waitVisible(host, true) || host.windowState() != Qt::WindowNoState) return fail(__LINE__);
        host.ignoreExit = true;
        actions[3]->trigger();
        if (!waitVisible(host, true) || host.attempts != 1) return fail(__LINE__);
        host.close();
        if (!waitVisible(host, false) || host.attempts != 1) return fail(__LINE__);
        tray.setEnabled(false);
        if (icon->isVisible() || !waitVisible(host, true)) return fail(__LINE__);
        tray.setEnabled(true);
        if (!icon->isVisible()) return fail(__LINE__);
        host.ignoreExit = false;
        tray.transfersFinished(true, true, true, false, false);
        if (!waitVisible(host, false) || host.attempts != 2) return fail(__LINE__);
        std::cout << "System tray available. Menu, minimize, activate, close, message click, cancelled quit, "
                     "disable while hidden, enable and exit after transfers passed.\n";
        return true;
    }
};

int checkDesktopTray(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(MB2_APPLICATION_VERSION));
    const auto path = app.arguments().at(2);
    QIcon icon(path);
    if (icon.availableSizes().isEmpty())
        icon = QIcon(QFileInfo(path).absolutePath() + QStringLiteral("/app-spade.png"));
    app.setWindowIcon(icon);
    if (app.windowIcon().pixmap(16).isNull()) return EXIT_FAILURE;
    std::cout << "Qt platform: " << app.platformName().toStdString() << '\n';
    return TrayTest::run() ? EXIT_SUCCESS : EXIT_FAILURE;
}
} // namespace mb2::desktop
