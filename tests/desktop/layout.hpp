#pragma once

#include <QFontDatabase>
#include <QTextStream>

namespace mb2::desktop::layout {

// Walk visual children, including delegates. Elision can be intentional (e.g.
// paths with a tooltip), so report candidates for review rather than failing.
inline void inspect(QQuickItem* item, QTextStream& report, const QString& id, QString owner = {})
{
    if (!item->isVisible() || item->opacity() == 0) return;
    if (!item->objectName().isEmpty()) owner = item->objectName();
    if (item->metaObject()->indexOfProperty("truncated") >= 0) {
        const auto text = item->property("text").toString().simplified();
        const auto width = item->property("contentWidth").toReal();
        const auto height = item->property("contentHeight").toReal();
        if (!text.isEmpty() && (item->property("truncated").toBool() ||
            width > item->width() + 2 || height > item->height() + 2)) {
            report << id << '\t' << owner << '\t' << item->width() << 'x' << item->height()
                   << '\t' << width << 'x' << height << '\t' << text << '\n';
        }
    }
    for (auto* child : item->childItems()) inspect(child, report, id, owner);
}

inline bool capture(const QString& main, const QString& catalog, const QString& destination)
{
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QTemporaryDir directory;
    const QDir output{destination};
    if (!directory.isValid() || !output.mkpath(".")) return false;
    const auto path = std::filesystem::path{directory.path().toStdU16String()};
#ifdef Q_OS_WIN
    mb2::platform::useWindowsProfile(path);
#endif
    QTranslator translator;
    if (catalog != "en" && (!translator.load(catalog) || !QCoreApplication::installTranslator(&translator)))
        return false;
    const auto locale = catalog == "en" ? QStringLiteral("en") : translator.language();
    if (locale.isEmpty()) return false;
    QLocale::setDefault(QLocale(locale));
    if (QFontDatabase::addApplicationFont(QFileInfo(main).dir().filePath("assets/CoronaPokerSans-Tamil.ttf")) < 0)
        return false;

    TransferController transfers{path / "history.sqlite"};
    ProxyController proxies{path / "proxies.sqlite"};
    DesktopPreferences preferences{directory.filePath("preferences.ini")};
    preferences.setTrayAvailable(true);
    AccountController account;
    AccountBook book{account, directory.filePath("accounts.ids")};
    FileTools files;
    PublicFolderController folder;
    Streaming streaming(proxies, *preferences.diagnostics(), true);
    transfers.setPreferences(preferences);
    account.setPreferences(preferences);
    QQmlApplicationEngine engine;
    engine.setUiLanguage(locale);
    engine.setInitialProperties({{"startupCheck", true}, {"tamilInterface", locale.startsWith("ta")},
        {"transferController", QVariant::fromValue(&transfers)}, {"preferences", QVariant::fromValue(&preferences)},
        {"accountController", QVariant::fromValue(&account)}, {"accountBook", QVariant::fromValue(&book)},
        {"proxyController", QVariant::fromValue(&proxies)}, {"streaming", QVariant::fromValue(&streaming)},
        {"fileTools", QVariant::fromValue(&files)}, {"publicFolderController", QVariant::fromValue(&folder)}});
    engine.load(QUrl::fromLocalFile(main));
    if (engine.rootObjects().isEmpty()) return false;
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!window) return false;
    window->setFlags(Qt::Tool | Qt::WindowDoesNotAcceptFocus | Qt::FramelessWindowHint);
    window->setPosition(-30000, -30000);
    window->show();
    QFile findings(output.filePath("layout.tsv"));
    if (!findings.open(QIODevice::WriteOnly)) return false;
    QTextStream report(&findings);
    struct View { int width, height, zoom; };
    for (auto view : {View{1100,720,100}, View{700,530,100}, View{1050,795,150}}) {
        preferences.setZoomPercent(view.zoom);
        window->resize(view.width, view.height);
        for (int page : {0, 1, 2, 3, 4, 6, 7, 8, 9}) {
            for (int section = 0; section < (page == 4 ? 3 : 1); ++section) {
                window->setProperty("settingsSection", section);
                window->setProperty("page", page);
                QEventLoop frame;
                QTimer::singleShot(100, &frame, &QEventLoop::quit);
                frame.exec();
                const auto name = QStringLiteral("%1-%2-%3-%4").arg(window->width())
                    .arg(preferences.zoomPercent()).arg(page).arg(section);
                if (!window->grabWindow().save(output.filePath(name + ".png"))) return false;
                inspect(window->contentItem(), report, name);
            }
        }
    }
    return true;
}

} // namespace mb2::desktop::layout
