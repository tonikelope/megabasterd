#include "desktop_tray.hpp"

#include <QAction>
#include <QEvent>
#include <QTimer>
#include <QScopedValueRollback>
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QCursor>
#include <QPainter>
#include <QScreen>
#include <QWidget>
#include <algorithm>
#include <QSystemTrayIcon>
#include <QWindow>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace mb2::desktop {
namespace {
class ActivityCard final : public QWidget {
public:
    ActivityCard() : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint |
                                      Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput)
    {
#ifdef MB2_DESKTOP_TEST
        setAttribute(Qt::WA_DontShowOnScreen);
#endif
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_QuitOnClose, false);
        setFocusPolicy(Qt::NoFocus);
        resize(372, 168);
    }

    void setActivity(bool dark, int downloads, const QString& downSpeed, int uploads, const QString& upSpeed, int readers)
    {
        dark_ = dark;
        streaming_ = readers >= 0;
        resize(372, streaming_ ? 218 : 168);
        rows_[2] = {QCoreApplication::translate("Main", "Streaming"), QString::number(readers), QStringLiteral("✓"),
                    QColor(dark ? "#ffb56a" : "#a65300")};
        rows_[0] = {QCoreApplication::translate("QueueView", "Downloads"), QString::number(downloads), downSpeed,
                    QColor(dark ? "#51d9c2" : "#00756c")};
        rows_[1] = {QCoreApplication::translate("QueueView", "Uploads"), QString::number(uploads), upSpeed,
                    QColor(dark ? "#bea5ff" : "#6a4abe")};
        update();
    }

private:
    struct Row { QString title, count, speed; QColor accent; };
    Row rows_[3];
    bool streaming_ = false;
    bool dark_ = false;

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor ink(dark_ ? "#f5f7fb" : "#19212f");
        const QColor muted(dark_ ? "#b9c3d4" : "#526179");
        const QColor line(dark_ ? "#414955" : "#dce2eb");
        p.setBrush(QColor(dark_ ? "#20242b" : "#ffffff"));
        p.setPen(line);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 16, 16);
        const auto label = [&](const QRect& box, const QString& text, int px, QFont::Weight weight,
                               QColor color, Qt::Alignment align = Qt::AlignLeft) {
            auto f = font();
            f.setPixelSize(px);
            f.setWeight(weight);
            p.setFont(f);
            p.setPen(color);
            p.drawText(box, align | Qt::AlignVCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, box.width()));
        };
        QGuiApplication::windowIcon().paint(&p, QRect(18, 12, 26, 26));
        const auto name = QStringLiteral("MegaBasterd2");
        label({53, 8, 224, 34}, name, 16, QFont::Bold, ink);
        const int byline = 59 + p.fontMetrics().horizontalAdvance(name);
        label({byline, 9, 285 - byline, 34}, QStringLiteral("(by tonikelope)"), 13, QFont::Medium, muted);
        label({289, 8, 63, 34}, QGuiApplication::applicationVersion(), 13, QFont::Medium, muted, Qt::AlignRight);
        p.setPen(line);
        p.drawLine(18, 49, 354, 49);
        for (int i = 0; i < (streaming_ ? 3 : 2); ++i) {
            const auto& row = rows_[i];
            const int y = 81 + i * 50;
            QColor tint = row.accent;
            tint.setAlpha(dark_ ? 35 : 25);
            p.setBrush(tint);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRect(18, y - 18, 36, 36), 11, 11);
            p.drawRoundedRect(QRect(182, y - 13, 53, 26), 13, 13);
            p.save();
            p.translate(36, y);
            if (i) p.scale(1, -1);
            p.setPen(QPen(row.accent, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (i == 2) {
                p.drawPolygon(QPolygon({QPoint(-6,-9),QPoint(9,0),QPoint(-6,9)}));
            } else {
            p.drawLine(0, -9, 0, 4);
            p.drawLine(-6, -2, 0, 4);
            p.drawLine(6, -2, 0, 4);
            p.drawLine(-8, 9, 8, 9);
            }
            p.restore();
            label({65, y - 17, 114, 34}, row.title, 14, QFont::DemiBold, ink);
            label({184, y - 13, 49, 26}, row.count, 14, QFont::Bold, row.accent, Qt::AlignHCenter);
            label({239, y - 17, 115, 34}, row.speed, 15, QFont::Bold, row.accent, Qt::AlignRight);
        }
    }
};
} // namespace


DesktopTray::DesktopTray(QWindow* window, QObject* parent)
    : QObject(parent), window_(window)
{
    if (window) {
        restoreMaximized_ = window->windowStates().testFlag(Qt::WindowMaximized);
        window->installEventFilter(this);
        connect(window, &QWindow::windowStateChanged, this, [this](Qt::WindowState state) {
            // Minimize and hide can both drop the maximized bit on some platforms.
            if (quitting_ || hiddenByTray_ || !window_) return;
            if (state != Qt::WindowMinimized) {
                if (window_->isVisible() && (state == Qt::WindowMaximized || state == Qt::WindowNoState)) {
                    const bool maximized = state == Qt::WindowMaximized;
                    if (restoreMaximized_ != maximized) {
                        restoreMaximized_ = maximized;
                        emit maximizedChanged(maximized);
                    }
                }
                return;
            }
            // Let DWM finish the native minimize animation before removing the taskbar entry.
#ifdef Q_OS_WIN
            constexpr int hideDelay = 300;
#else
            constexpr int hideDelay = 0;
#endif
            QTimer::singleShot(hideDelay, this, [this] {
                if (!quitting_ && window_ && available() && tray_ && tray_->isVisible() &&
                    window_->windowStates().testFlag(Qt::WindowMinimized)) {
                    hiddenByTray_ = true;
                    window_->hide();
                }
            });
        });
        connect(window, &QObject::destroyed, this, [this] {
            dismissCard();
            if (hover_) hover_->stop();
            if (tray_) {
                tray_->hide();
            }
        });
    }
}

DesktopTray::~DesktopTray() = default;

bool DesktopTray::available() const
{
    return window_ && QSystemTrayIcon::isSystemTrayAvailable();
}

void DesktopTray::setEnabled(bool enabled)
{
    if (!enabled || !available()) {
        dismissCard();
        if (hover_) hover_->stop();
        if (tray_) {
            tray_->hide();
        }
        if (hiddenByTray_) {
            showWindow();
        }
        return;
    }
    if (!tray_) {
        createTray();
    }
    tray_->show();
}

void DesktopTray::updateActivity(int downloads, const QString& downSpeed, int uploads, const QString& upSpeed, int readers)
{
    auto text = QStringLiteral("MegaBasterd2 (by tonikelope) - %1\n↓ %2  %3  /  %4\n↑ %5  %6  /  %7")
        .arg(QGuiApplication::applicationVersion(), QCoreApplication::translate("QueueView", "Downloads"),
             QString::number(downloads), downSpeed, QCoreApplication::translate("QueueView", "Uploads"),
             QString::number(uploads), upSpeed);
    if (readers >= 0) text += QStringLiteral("\n▶ %1  %2  /  ✓").arg(QCoreApplication::translate("Main", "Streaming")).arg(readers);
    readers_ = readers;
    if (text == tooltip_) return;
    tooltip_ = text;
    downloads_ = downloads;
    uploads_ = uploads;
    downSpeed_ = downSpeed;
    upSpeed_ = upSpeed;
    if (card_ && card_->isVisible()) {
        card_->setAccessibleName(text);
        static_cast<ActivityCard*>(card_.get())->setActivity(window_ && window_->property("dark").toBool(),
                                                           downloads, downSpeed, uploads, upSpeed, readers);
    }
#ifndef Q_OS_WIN
    if (tray_) tray_->setToolTip(tooltip_);
#endif
}

void DesktopTray::dismissCard()
{
    if (card_) card_->hide();
    suppressed_ = hovering_;
    hovering_ = false;
    if (hover_) {
        hover_->setInterval(240);
#ifndef Q_OS_WIN
        hover_->stop();
#endif
    }
}

void DesktopTray::inspectHover(const QPoint& cursor, const QRect& icon)
{
    if (!icon.contains(cursor)) {
        if (hovering_) dismissCard();
        suppressed_ = false;
        return;
    }
    if (menuOpen_ || suppressed_ || !window_ || (menu_ && menu_->isVisible())) return;
    if (!hovering_) {
        hovering_ = true;
        hover_->setInterval(150);
        return;
    }
    auto* screen = QGuiApplication::screenAt(cursor);
    if (!screen) return;
    if (!card_) card_ = std::make_unique<ActivityCard>();
    auto& card = static_cast<ActivityCard&>(*card_);
    if (!card.isVisible())
        card.setActivity(window_->property("dark").toBool(), downloads_, downSpeed_, uploads_, upSpeed_, readers_);
    const auto area = screen->availableGeometry().adjusted(6, 6, -6, -6);
    if (area.width() < card.width() || area.height() < card.height()) return;
    const auto x = icon.center().x() - card.width() / 2;
    const auto above = icon.top() - card.height() - 9;
    const auto y = above < area.top() ? icon.bottom() + 9 : above;
    const QPoint point(std::clamp(x, area.left(), area.right() - card.width() + 1),
                       std::clamp(y, area.top(), area.bottom() - card.height() + 1));
    if (card.pos() != point) card.move(point);
    if (!card.isVisible()) {
        card.setAccessibleName(tooltip_);
        card.show();
    }
}

#ifdef Q_OS_WIN
bool DesktopTray::nativeEventFilter(const QByteArray&, void* message, qintptr*)
{
    // Qt 6.10 qwindowssystemtrayicon.cpp registers WM_APP + 101 for its tray window.
    // Explorer can report the overflow arrow as the rectangle of a hidden icon.
    // Only a shell mouse notification for our Qt tray window can start a hover.
    const auto& msg = *static_cast<MSG*>(message);
    if (msg.message != WM_APP + 101 || LOWORD(msg.lParam) != WM_MOUSEMOVE ||
        !tray_ || !tray_->isVisible()) return false;
    wchar_t name[256]{};
    if (!GetClassNameW(msg.hwnd, name, 256) ||
        !QString::fromWCharArray(name).contains(QStringLiteral("TrayIconMessageWindowClass"))) return false;
    const auto icon = tray_->geometry();
    if (icon.contains(QCursor::pos())) {
        notifiedIcon_ = icon;
        if (!hover_->isActive()) hover_->start();
    }
    return false;
}
#endif

void DesktopTray::createTray()
{
#ifdef Q_OS_WIN
    qGuiApp->installNativeEventFilter(this);
#endif
    hover_ = new QTimer(this);
    hover_->setInterval(240);
    connect(hover_, &QTimer::timeout, this, [this] {
        if (!tray_ || !tray_->isVisible() || !window_) return;
        const auto cursor = QCursor::pos();
        const auto icon = tray_->geometry();
#ifdef Q_OS_WIN
        if (icon != notifiedIcon_ || !icon.contains(cursor)) {
            hover_->stop();
            notifiedIcon_ = {};
            inspectHover(cursor, {});
            return;
        }
#endif
        inspectHover(cursor, icon);
    });
    menu_ = std::make_unique<QMenu>();
    QAction* show = menu_->addAction(tr("Show"));
    QAction* hide = menu_->addAction(tr("Hide"));
    menu_->addSeparator();
    QAction* quit = menu_->addAction(tr("Quit"));
    connect(show, &QAction::triggered, this, &DesktopTray::showWindow);
    connect(hide, &QAction::triggered, this, [this] {
        if (window_) {
            hiddenByTray_ = true;
            window_->hide();
        }
    });
    connect(quit, &QAction::triggered, this, &DesktopTray::requestExit);
    connect(menu_.get(), &QMenu::aboutToShow, this, [this, show, hide, quit] {
        dismissCard();
        menuOpen_ = true;
        show->setText(tr("Show"));
        hide->setText(tr("Hide"));
        quit->setText(tr("Quit"));
        show->setEnabled(window_);
        hide->setEnabled(window_ && window_->isVisible());
        quit->setEnabled(window_);
    });

    connect(menu_.get(), &QMenu::aboutToHide, this, [this] {
        menuOpen_ = false;
        suppressed_ = true;
    });
    tray_ = std::make_unique<QSystemTrayIcon>(QGuiApplication::windowIcon());
#ifndef Q_OS_WIN
    tray_->setToolTip(tooltip_.isEmpty() ? tr("MegaBasterd2") : tooltip_);
    tray_->installEventFilter(this);
#endif
    tray_->setContextMenu(menu_.get());
    connect(tray_.get(), &QSystemTrayIcon::messageClicked, this, &DesktopTray::showWindow);
    connect(tray_.get(), &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            showWindow();
        }
    });
}

bool DesktopTray::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == tray_.get() && event->type() == QEvent::ToolTip) {
        const auto cursor = QCursor::pos();
        const auto icon = tray_->geometry();
        if (icon.contains(cursor)) {
            suppressed_ = false;
            hovering_ = true;
            inspectHover(cursor, icon);
            if (card_ && card_->isVisible()) {
                hover_->start(150);
                return true;
            }
        }
    }
    if (watched == window_ && event->type() == QEvent::Close) {
        window_->setProperty("systemShutdown", qGuiApp->isSavingSession());
        if (quitting_ || qGuiApp->isSavingSession() || window_->property("closingAfterWork").toBool() ||
            window_->property("confirmingExit").toBool() || !available() || !tray_ || !tray_->isVisible())
            return false;
        event->ignore();
        hiddenByTray_ = true;
        window_->hide();
        return true;
    }
    return QObject::eventFilter(watched, event);
}

void DesktopTray::notifyUpdate(const QString& version)
{
    if (!window_ || quitting_ || window_->property("closingAfterWork").toBool() ||
        !tray_ || !tray_->isVisible() || !available() || !QSystemTrayIcon::supportsMessages()) return;
    tray_->showMessage(tr("MegaBasterd2"), QCoreApplication::translate("AboutDialog", "New version %1").arg(version));
}

void DesktopTray::transfersFinished(bool quit, bool downloads, bool uploads)
{
    if (!window_ || quitting_ || window_->property("closingAfterWork").toBool()) return;
    if (quit) {
        requestExit();
    } else if ((downloads || uploads) && tray_ && tray_->isVisible() && available() &&
               QSystemTrayIcon::supportsMessages()) {
        const auto message = downloads && uploads ? tr("All transfers have finished.") :
            downloads ? tr("Downloads have finished.") : tr("Uploads have finished.");
        tray_->showMessage(tr("MegaBasterd2"), message);
    }
}

void DesktopTray::requestExit()
{
    if (!window_ || quitting_) return;
    // The close can open a confirmation or start a drain. If the user
    // cancels, the next ordinary close must still minimize to the tray.
    QScopedValueRollback<bool> request(quitting_, true);
    showWindow();
    window_->close();
}

void DesktopTray::showWindow()
{
    dismissCard();
    if (window_) {
        const auto states = window_->windowStates();
        if (!window_->isVisible() || states.testFlag(Qt::WindowMinimized)) {
            if (states.testFlag(Qt::WindowFullScreen)) window_->showFullScreen();
            else if (restoreMaximized_ || states.testFlag(Qt::WindowMaximized)) {
                window_->showMaximized();
                // Windows can emit WindowNoState synchronously when making a
                // minimized native window visible. Recheck after that transition.
                if (window_->windowState() == Qt::WindowNoState) window_->showMaximized();
            } else window_->showNormal();
        }
        hiddenByTray_ = false;
        window_->raise();
        if (!window_->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) window_->requestActivate();
    }
}

} // namespace mb2::desktop
