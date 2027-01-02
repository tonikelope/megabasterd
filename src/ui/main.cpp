#include "streaming.hpp"
#include "account_controller.hpp"
#include "video_metadata.hpp"
#include <QFile>
#include <QProcess>
#include <QProgressDialog>
#include <QEventLoop>
#include <QThreadPool>
#include "account_book.hpp"
#include "profile_reset.hpp"
#include "file_tools.hpp"
#include "diagnostic_log.hpp"
#include "desktop_preferences.hpp"
#include "desktop_tray.hpp"
#include "desktop_instance.hpp"
#include "release_update.hpp"
#include "platform/windows_profile.hpp"

#include <QDir>
#include <QStandardPaths>
#include "proxy_controller.hpp"
#include "public_folder_controller.hpp"
#include "watch_folder.hpp"
#include <QJSValue>
#include "transfer_controller.hpp"

#include <QApplication>
#include <QAbstractItemModel>
#include <QIcon>
#include <QImage>
#include <QSslSocket>
#include <QMessageBox>
#include <QQuickWindow>
#include <QEventLoop>
#include <QTimer>
#include <QFontDatabase>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QTranslator>
#include <QSettings>
#include <QTemporaryDir>
#include <QVariant>
#include <QWindow>
#ifdef Q_OS_LINUX
#include <QCursor>
#include <QScreen>
#include <QSplashScreen>
#endif

#include <cstdlib>
#include <filesystem>
#include <optional>

#ifdef Q_OS_WIN
#include <QWinEventNotifier>
#include <qt_windows.h>
#include "platform/windows_startup_splash.hpp"

namespace {
void signalPortableReady()
{
    const auto name = qEnvironmentVariable("MB2_DESKTOP_READY");
    if (!name.startsWith(QStringLiteral("Local\\MegaBasterd2-Ready-{")) || !name.endsWith('}')) return;
    qunsetenv("MB2_DESKTOP_READY");
    if (const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.toStdWString().c_str())) {
        SetEvent(event);
        CloseHandle(event);
    }
}
}
#endif

int main(int argc, char* argv[])
{
    QApplication application{argc, argv};
    // Keep the existing Qt profile identifier for settings and lock files.
    application.setApplicationName(QStringLiteral("MegaBasterd 2"));
    application.setApplicationVersion(QStringLiteral(MB2_APPLICATION_VERSION));
    // Windows appends the display name to a different window title.
    const auto updateDisplayName = [&] {
        application.setApplicationDisplayName(QStringLiteral("MegaBasterd2 %1 - %2").arg(
            QCoreApplication::translate("Main", "(by tonikelope)"), application.applicationVersion()));
    };
    updateDisplayName();
    application.setOrganizationName(QStringLiteral("MegaBasterd"));
    application.setDesktopFileName(QStringLiteral("io.github.tonikelope.megabasterd2"));
    QTranslator translator;
    std::unique_ptr<mb2::desktop::TranslationPreview> startupTranslation;
    const auto args = application.arguments();
    const auto installStartupLanguage = [&] {
        using Languages = mb2::desktop::DesktopPreferences;
        auto code = QSettings{}.value(QStringLiteral("desktop/language")).toString();
        if (code.isEmpty()) code = Languages::matchLanguage(QLocale::system().uiLanguages());
        for (int i = 1; i < Languages::languageNames().size(); ++i) {
            if (Languages::languageCode(i) != code) continue;
            if (translator.load(QStringLiteral(":/i18n/megabasterd2_") + code + QStringLiteral(".qm")))
                application.installTranslator(&translator);
            break;
        }
        updateDisplayName();
    };
    const auto previewIndex = args.indexOf(QStringLiteral("--translation"));
    if (previewIndex > 0) {
        const auto path = args.value(previewIndex + 1);
        startupTranslation = mb2::desktop::TranslationPreview::read(path);
        if (!startupTranslation) {
            qCritical() << "Cannot load translation catalog" << path;
            if (!args.contains(QStringLiteral("--check-startup"))) {
#ifdef Q_OS_WIN
                signalPortableReady();
#endif
                installStartupLanguage();
                QMessageBox error(QMessageBox::Critical, application.applicationDisplayName(),
                    QCoreApplication::translate("Main", "Cannot load the translation file."), QMessageBox::Ok);
                error.setTextFormat(Qt::PlainText);
                error.setInformativeText(path);
                error.exec();
            }
            return EXIT_FAILURE;
        }
    }
    const bool startupCheck = application.arguments().contains(QStringLiteral("--check-startup"));
    std::optional<mb2::desktop::DesktopInstance> instance;
    if (!startupCheck) {
        const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (profile.isEmpty() || !QDir{}.mkpath(profile)) return EXIT_FAILURE;
        instance.emplace(profile);
        using Result = mb2::desktop::DesktopInstance::Result;
        const auto result = instance->start();
#ifdef Q_OS_WIN
        if (result != Result::primary) signalPortableReady();
#endif
        if (result == Result::differentVersion) {
            installStartupLanguage();
            QMessageBox::information(nullptr, application.applicationDisplayName(),
                QCoreApplication::translate("Main", "Another version of MegaBasterd2 is running. Choose Quit from its system tray menu, then open this version again."));
            return EXIT_FAILURE;
        }
        if (result != Result::primary) return result == Result::activated ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#ifdef Q_OS_WIN
    std::optional<mb2::desktop::WindowsStartupSplash> installedSplash;
    const QDir installRoot(application.applicationDirPath() + "/..");
    if (!startupCheck && !qEnvironmentVariableIsSet("MB2_DESKTOP_READY") &&
        installRoot.exists("unins000.exe") && installRoot.exists("LICENSE")) {
        installedSplash.emplace(GetModuleHandleW(nullptr));
    }
#endif
    // Give the title bar and tray the same pre-scaled frames as the executable.
    QIcon desktopIcon{QStringLiteral(":/qt/qml/MegaBasterd/Desktop/assets/app-spade.ico")};
    if (desktopIcon.availableSizes().isEmpty())
        desktopIcon = QIcon{QStringLiteral(":/qt/qml/MegaBasterd/Desktop/assets/app-spade.png")};
    application.setWindowIcon(desktopIcon);
#ifdef Q_OS_LINUX
    std::unique_ptr<QSplashScreen> linuxSplash;
    if (!startupCheck) {
        auto* screen = QGuiApplication::screenAt(QCursor::pos());
        if (!screen) screen = application.primaryScreen();
        if (screen) {
            const auto icon = desktopIcon.pixmap(QSize(188, 188), screen->devicePixelRatio());
            if (!icon.isNull()) {
                linuxSplash = std::make_unique<QSplashScreen>(
                    screen, icon, Qt::Tool | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput);
                linuxSplash->setAttribute(Qt::WA_ShowWithoutActivating);
                linuxSplash->show();
                linuxSplash->repaint();
            }
        }
    }
#endif
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    const int tamil = QFontDatabase::addApplicationFont(
        QStringLiteral(":/qt/qml/MegaBasterd/Desktop/assets/CoronaPokerSans-Tamil.ttf"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (tamil >= 0)
        QFontDatabase::setApplicationFallbackFontFamilies(
            QChar::Script_Tamil, QFontDatabase::applicationFontFamilies(tamil));
#endif
    std::optional<QTemporaryDir> temporary;
    if (startupCheck) {
#ifdef Q_OS_WIN
        const auto sizes = application.windowIcon().availableSizes();
        for (const int side : {16, 20, 24, 32, 48, 64, 128, 256}) {
            const QSize size(side, side);
            const auto frame = application.windowIcon().pixmap(size, 1.0).toImage();
            if (!sizes.contains(size) || frame.size() != size || !frame.hasAlphaChannel() ||
                frame.pixelColor(0, 0).alpha() > 5) {
                qCritical() << "Missing or invalid application icon frame" << side;
                return EXIT_FAILURE;
            }
        }
#endif
        temporary.emplace();
        if (!temporary->isValid()) return EXIT_FAILURE;
        // Test actual extraction and loading from the portable package with
        // a system-only PATH. Do it once per build, never on a normal launch.
        if (application.arguments().value(2) == QStringLiteral("en")) {
            QFile clip(temporary->filePath(QStringLiteral("probe.y4m")));
            const QByteArray header("YUV4MPEG2 W1280 H720 F25:1 Ip A1:1 C420jpeg\nFRAME\n");
            if (!clip.open(QIODevice::WriteOnly) || clip.write(header) != header.size() ||
                !clip.resize(header.size() + 1280 * 720 * 3 / 2)) return EXIT_FAILURE;
            clip.close();
            const auto info = mb2::desktop::video::read(clip.fileName(), {});
            if (!info.labels.contains(QStringLiteral("720p")) || !info.text.contains("width = 1280")) {
                qCritical() << "Bundled FFprobe did not read the startup fixture";
                return EXIT_FAILURE;
            }
        }
    }
#ifdef Q_OS_WIN
    const auto credentialDirectory = startupCheck ? temporary->path() :
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    mb2::platform::useWindowsProfile(std::filesystem::path{credentialDirectory.toStdU16String()});
#endif
    if (!startupCheck && !mb2::desktop::Streaming::configure()) {
        installStartupLanguage();
        if (startupTranslation) application.installTranslator(&startupTranslation->translator);
        QMessageBox::critical(nullptr, "MegaBasterd2", QObject::tr("Cannot load proxy credentials. Unlock the system credential store and retry."));
        return EXIT_FAILURE;
    }
    mb2::desktop::ReleaseUpdate updater;
    const auto runDesktop = [&](mb2::desktop::DesktopPreferences& preferences,
                                mb2::desktop::ProxyController& proxies,
                                mb2::desktop::TransferController& transfers) {
        using Languages = mb2::desktop::DesktopPreferences;
        QString code = Languages::languageCode(preferences.languageIndex());
        if (startupCheck && tamil < 0) return EXIT_FAILURE;
        if (startupCheck && application.arguments().size() == 3) {
            code = application.arguments().constLast();
            bool valid = false;
            for (int i = 1; i < Languages::languageNames().size(); ++i)
                valid |= Languages::languageCode(i) == code;
            if (!valid) return EXIT_FAILURE;
            for (int i = 1; i < Languages::languageNames().size(); ++i)
                if (Languages::languageCode(i) == code) preferences.setLanguageIndex(i);
        }
        if (code.isEmpty()) code = Languages::matchLanguage(QLocale::system().uiLanguages());
        else QLocale::setDefault(QLocale{code});
        if (code != QStringLiteral("en")) {
            if (translator.load(QStringLiteral(":/i18n/megabasterd2_") + code + QStringLiteral(".qm"))) {
                if (startupCheck && translator.translate("Main", "Transfers").isEmpty()) return EXIT_FAILURE;
                application.installTranslator(&translator);
            } else if (startupCheck) return EXIT_FAILURE;
        }
        if (startupTranslation) preferences.setPreview(std::move(startupTranslation));
        if (auto* external = preferences.previewTranslator()) application.installTranslator(external);
        updateDisplayName();
        preferences.diagnostics()->observeProxyTests(proxies);
        transfers.setProxyController(proxies);
        mb2::desktop::AccountController account;
        transfers.setPreferences(preferences);
        account.setPreferences(preferences);
        QObject::connect(&account, &mb2::desktop::AccountController::linksInvalidated,
                         &transfers, &mb2::desktop::TransferController::invalidateUploadLinks);
        QObject::connect(&account, &mb2::desktop::AccountController::uploadEnded,
                         &transfers, &mb2::desktop::TransferController::recordUpload);
        mb2::desktop::FileTools fileTools;
        transfers.observeFileTools(fileTools);
        mb2::desktop::AccountBook accountBook{account,
            startupCheck ? temporary->filePath(QStringLiteral("accounts.ids")) :
                QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("accounts.ids"))};
        mb2::desktop::PublicFolderController publicFolder;
        publicFolder.setTransferController(transfers);
        accountBook.setTransferController(transfers);
        mb2::desktop::Streaming streaming(proxies,*preferences.diagnostics(),startupCheck);
        streaming.setRegistry(transfers.accountDownloads());
        QQmlApplicationEngine engine;
        engine.setUiLanguage(code);
        engine.setInitialProperties({{QStringLiteral("streaming"), QVariant::fromValue(&streaming)},{QStringLiteral("releaseUpdate"), QVariant::fromValue(&updater)},
                                     {QStringLiteral("startupCheck"), startupCheck},
                                     {QStringLiteral("startMaximized"), preferences.windowMaximized()},
                                     {QStringLiteral("tamilInterface"), tamil >= 0 && (code == QStringLiteral("ta_IN") ||
                                         (preferences.previewTranslator() && preferences.previewTranslator()->language().startsWith("ta")))},
                                     {QStringLiteral("transferController"), QVariant::fromValue(&transfers)},
                                     {QStringLiteral("accountController"), QVariant::fromValue(&account)},
                                     {QStringLiteral("accountBook"), QVariant::fromValue(&accountBook)},
                                     {QStringLiteral("fileTools"), QVariant::fromValue(&fileTools)},
                                     {QStringLiteral("proxyController"), QVariant::fromValue(&proxies)},
                                     {QStringLiteral("publicFolderController"), QVariant::fromValue(&publicFolder)},
                                     {QStringLiteral("preferences"), QVariant::fromValue(&preferences)}});
        engine.loadFromModule(QStringLiteral("MegaBasterd.Desktop"), QStringLiteral("Main"));
        if (engine.rootObjects().isEmpty()) {
            return EXIT_FAILURE;
        }
        // Translation changes must not recreate the QML tree, the queue or any SDK session.
        auto* const ui = engine.rootObjects().constFirst();
        QObject::connect(&preferences, &Languages::languageChanged, &engine, [&] {
            auto selected = Languages::languageCode(preferences.languageIndex());
            const bool system = selected.isEmpty();
            if (system) selected = Languages::matchLanguage(QLocale::system().uiLanguages());
            QLocale::setDefault(system ? QLocale::system() : QLocale{selected});
            // Installing a translator can trigger QML bindings immediately. Keep the
            // Tamil typeface active until all outgoing Tamil text has been replaced.
            auto* external = preferences.previewTranslator();
            const bool useTamil = tamil >= 0 && (selected == QStringLiteral("ta_IN") ||
                                                 (external && external->language().startsWith("ta")));
            if (useTamil) ui->setProperty("tamilInterface", true);
            application.removeTranslator(&translator);
            if (selected != QStringLiteral("en") &&
                translator.load(QStringLiteral(":/i18n/megabasterd2_") + selected + QStringLiteral(".qm")))
                application.installTranslator(&translator);
            if (external) application.installTranslator(external);
            updateDisplayName();
            engine.setUiLanguage(selected);
            engine.retranslate();
            // The language list includes a translated label. Refresh it only after
            // both the built-in and the optional preview translator are in place.
            emit preferences.languageNamesChanged();
            // The delegates also read strings formatted in C++ models. Preserve indexes,
            // scroll positions and selections by notifying without resetting the models.
            const auto updateModel = [](QAbstractItemModel* model) {
                if (model && model->rowCount() > 0)
                    emit model->dataChanged(model->index(0, 0), model->index(model->rowCount() - 1, 0));
            };
            updateModel(&transfers);
            updateModel(transfers.history());
            updateModel(account.uploadQueue());
            updateModel(&publicFolder);
            proxies.retranslate();
            updateModel(&account);
            // Refresh formatted values even when the queue is idle.
            emit transfers.throughputChanged();
            emit account.uploadQueue()->selectionTextChanged();
            emit account.uploadQueue()->allocationChanged();
            emit account.uploadQueue()->throughputChanged();
            emit account.uploadQueue()->review()->changed();
            emit account.localizedDetailsChanged();
            for (auto* session : account.findChildren<mb2::desktop::AccountController*>()) {
                updateModel(session);
                emit session->localizedDetailsChanged();
            }
            if (!useTamil) ui->setProperty("tamilInterface", false);
        });
        if (startupCheck) {
#ifdef Q_OS_WIN
            signalPortableReady();
#endif
            if (!QSslSocket::supportsSsl()) return EXIT_FAILURE;
            auto* root = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
            if (code == QStringLiteral("es") && !preferences.previewTranslator() &&
                !application.applicationDisplayName().contains(QStringLiteral("(por tonikelope)"))) return EXIT_FAILURE;
            if (!root || application.windowIcon().isNull() || root->title() != application.applicationDisplayName())
                return EXIT_FAILURE;
#ifdef Q_OS_WIN
            wchar_t caption[256]{};
            GetWindowTextW(reinterpret_cast<HWND>(root->winId()), caption, 256);
            if (QString::fromWCharArray(caption) != root->title()) {
                qCritical() << "Unexpected native window title" << QString::fromWCharArray(caption);
                return EXIT_FAILURE;
            }
#endif
            auto* nav = root->findChild<QObject*>(QStringLiteral("megaDoctorNav"));
            auto* icon = root->findChild<QObject*>(QStringLiteral("megaDoctorIcon"));
            auto* importer = root->findChild<QObject*>(QStringLiteral("doctorMode"));
            auto* preview = root->findChild<QObject*>(QStringLiteral("importAccountsDialog"));
            if (!root->findChild<QObject*>(QStringLiteral("queueView")) ||
                !root->findChild<QObject*>(QStringLiteral("doctorTree")) ||
                !root->findChild<QObject*>(QStringLiteral("doctorNodeDialog")) ||
                !root->findChild<QObject*>(QStringLiteral("doctorInbox")) ||
                !root->findChild<QObject*>(QStringLiteral("accountBackupDialog")) ||
                !root->findChild<QObject*>(QStringLiteral("exportAccountsButton")) ||
                !root->findChild<QObject*>(QStringLiteral("openAccountBackup")) ||
                !root->findChild<QObject*>(QStringLiteral("doctorEmptyDialog")) ||
                !root->findChild<QObject*>(QStringLiteral("autoAllocation")) ||
                !root->findChild<QObject*>(QStringLiteral("accountResultGroups")) ||
                !root->findChild<QObject*>(QStringLiteral("globalDownloadSpeed")) ||
                !root->findChild<QObject*>(QStringLiteral("globalUploadSpeed")) ||
                !root->findChild<QObject*>(QStringLiteral("selectVisibleAccounts")) ||
                !root->findChild<QObject*>(QStringLiteral("newDownload")) ||
                !root->findChild<QObject*>(QStringLiteral("downloadEditor")) ||
                !root->findChild<QObject*>(QStringLiteral("publicFileLink")) ||
                !root->findChild<QObject*>(QStringLiteral("chooseUploadFiles")) ||
                !root->findChild<QObject*>(QStringLiteral("allUploadEntries")) ||
                !root->findChild<QObject*>(QStringLiteral("draftUploadTree")) ||
                !root->findChild<QObject*>(QStringLiteral("uploadRootName")) ||
                !root->findChild<QObject*>(QStringLiteral("requireSmartProxy")) ||
                !root->findChild<QObject*>(QStringLiteral("exitAfterTransfers")) ||
                !root->findChild<QObject*>(QStringLiteral("keepCrypterParts")) ||
                !root->findChild<QObject*>(QStringLiteral("confirmExit")) ||
                !nav || !icon || !importer || !preview || nav->property("text").toString() != "MegaDoctor" ||
                !QMetaObject::invokeMethod(nav, "clicked") || root->property("page").toInt() != 2)
                return EXIT_FAILURE;
            auto* createDownload = root->findChild<QObject*>(QStringLiteral("newDownload"));
            if (!createDownload) return EXIT_FAILURE;
            const auto initialText = createDownload->property("text").toString();
            const auto proxyLabelsMatch = [root] {
                auto* title = root->findChild<QObject*>(QStringLiteral("generalProxyTitle"));
                auto* all = root->findChild<QObject*>(QStringLiteral("generalProxyAll"));
                auto* list = root->findChild<QObject*>(QStringLiteral("generalProxyList"));
                return title && all && list &&
                    title->property("text").toString() == QCoreApplication::translate("Main", "General proxy") &&
                    all->property("text").toString() == QCoreApplication::translate("Main", "All") &&
                    list->property("currentText").toString() == QCoreApplication::translate("Main", "Direct connection");
            };
            if (!proxyLabelsMatch()) return EXIT_FAILURE;
            const bool hadPreview = preferences.previewTranslator() != nullptr;
            const auto externalLabel = hadPreview ? preferences.previewTranslator()->translate("Main", "New download") : QString{};
            if (!externalLabel.isEmpty() && !initialText.contains(externalLabel)) return EXIT_FAILURE;
            const auto localizedValuesMatch = [&] {
                const auto matches = [root](const QString& name, const QString& value) {
                    const auto* label = root->findChild<QObject*>(name);
                    return label && label->property("text").toString() == value;
                };
                auto* uploads = account.uploadQueue();
                auto* queue = root->findChild<QObject*>(QStringLiteral("transferQueuePage"));
                return queue && queue->property("multipleConnections").toString() == QCoreApplication::translate("QueueView", "%1 connections")
                    && matches(QStringLiteral("globalDownloadSpeed"), transfers.downloadSpeed())
                    && matches(QStringLiteral("globalUploadSpeed"), transfers.speedText(uploads->uploadRate()))
                    && matches(QStringLiteral("uploadSelectionSummary"), uploads->selectionText());
            };
            const auto initialIndex = preferences.languageIndex();
            const auto switchTo = code == "en" ? QStringLiteral("es") : QStringLiteral("en");
            for (int i = 1; i < Languages::languageNames().size(); ++i)
                if (Languages::languageCode(i) == switchTo) preferences.setLanguageIndex(i);
            const auto expected = switchTo == "es" ? QStringLiteral("Nueva descarga") : QStringLiteral("New download");
            if (!proxyLabelsMatch() || !localizedValuesMatch() || !createDownload->property("text").toString().contains(expected)
                || root->property("page").toInt() != 2)
                return EXIT_FAILURE;
            preferences.setLanguageIndex(initialIndex);
            // Changing languages deliberately ends an external preview.
            const auto restoredText = createDownload->property("text").toString();
            const auto expectedLabel = translator.translate("Main", "New download");
            const auto restoredLabel = code == "en" ? QStringLiteral("New download") : expectedLabel;
            if (!proxyLabelsMatch() || !localizedValuesMatch() || (!hadPreview ? restoredText != initialText
                : restoredLabel.isEmpty() || !restoredText.contains(restoredLabel))
                || root != engine.rootObjects().constFirst())
                return EXIT_FAILURE;
            // Exercise the same live replacement path as the file picker in the packaged binary.
            const auto catalogPath = temporary->filePath(QStringLiteral("Prueba ñ.qm"));
            const auto catalog = QUrl::fromLocalFile(catalogPath);
            const auto labelBefore = createDownload->property("text").toString();
            const auto* languageBox = root->findChild<QObject*>("interfaceLanguage");
            const auto languageBoxMatches = [&] {
                return languageBox && languageBox->property("model").toStringList() == Languages::languageNames()
                    && languageBox->property("currentIndex").toInt() == initialIndex;
            };
            if (!languageBoxMatches()) return EXIT_FAILURE;
            if (!root->findChild<QObject*>("loadTranslation") ||
                !QFile::copy(QStringLiteral(":/i18n/megabasterd2_es.qm"), catalogPath) ||
                !preferences.loadTranslation(catalog) || preferences.languageIndex() != initialIndex || !languageBoxMatches() ||
                !createDownload->property("text").toString().contains(QStringLiteral("Nueva descarga")) ||
                preferences.loadTranslation(QUrl::fromLocalFile(catalogPath + ".missing.qm")) ||
                preferences.translationFile() != catalog.fileName() || !proxyLabelsMatch() ||
                !createDownload->property("text").toString().contains(QStringLiteral("Nueva descarga")))
                return EXIT_FAILURE;
            auto* keep = root->findChild<QObject*>("keepTranslation");
            if (!keep || !preferences.keepTranslation(true) || !keep->property("checked").toBool())
                return EXIT_FAILURE;
            auto* resetTranslation = root->findChild<QObject*>("clearTranslation");
            if (!resetTranslation || !QMetaObject::invokeMethod(resetTranslation, "clicked")) return EXIT_FAILURE;
            if (!languageBoxMatches() || preferences.previewTranslator() || preferences.translationKept() || createDownload->property("text").toString() != labelBefore ||
                root->property("page").toInt() != 2 || !localizedValuesMatch()) return EXIT_FAILURE;
            const QImage original(QStringLiteral(":/qt/qml/MegaBasterd/Desktop/assets/megadoctor-frame.png"));
            auto* titleIcon = root->findChild<QObject*>(QStringLiteral("doctorTitleIcon"));
            auto* title = root->findChild<QObject*>(QStringLiteral("doctorTitle"));
            auto* navLabel = nav->property("contentItem").value<QObject*>();
            if (!navLabel || !title || !titleIcon || titleIcon->property("status").toInt() != 1 ||
                titleIcon->property("color") != title->property("color") ||
                icon->property("color") != navLabel->property("color") ||
                original.size() != QSize(270,150) || icon->property("status").toInt() != 1 ||
                !original.rect().contains(icon->property("sourceClipRect").toRect())) return EXIT_FAILURE;
            const QString capture = qEnvironmentVariable("MB2_STARTUP_CAPTURE");
            if (!capture.isEmpty()) {
                root->setFlags(Qt::Tool | Qt::WindowDoesNotAcceptFocus | Qt::FramelessWindowHint);
                root->resize(1920, 1080);
                root->setPosition(-30000, -30000);
                root->show();
                QEventLoop frame;
                QTimer::singleShot(450, &frame, &QEventLoop::quit);
                frame.exec();
                if (!root->grabWindow().save(capture)) return EXIT_FAILURE;
                auto* filter = root->findChild<QObject*>(QStringLiteral("selectVisibleAccounts"));
                auto* empty = root->findChild<QObject*>(QStringLiteral("emptyAccountList"));
                if (filter->property("visible").toBool() || !empty || !empty->property("visible").toBool() ||
                    empty->property("text").toString().contains(u'\n') ||
                    root->findChild<QObject*>(QStringLiteral("addAccount"))) {
                    qWarning() << "Unexpected account actions on empty profile" << code;
                    return EXIT_FAILURE;
                }
                root->hide();
            }
            auto* openAccounts = root->findChild<QObject*>(QStringLiteral("importAccountsButton"));
            if (!openAccounts || !QMetaObject::invokeMethod(openAccounts, "clicked") ||
                !QMetaObject::invokeMethod(importer, "clicked") || !preview->property("fromDoctor").toBool())
                return EXIT_FAILURE;
            QMetaObject::invokeMethod(preview, "close");
            return EXIT_SUCCESS;
        }
        QObject::connect(account.uploadQueue(), &mb2::desktop::UploadQueue::recoveryFailed, preferences.diagnostics(),
                         [log = preferences.diagnostics()](const QString& id) { log->uploadRecoveryFailure(!id.isEmpty()); });
        account.uploadQueue()->openJournal(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("uploads.sqlite3")), transfers.historyPath());
        const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (!cache.isEmpty()) publicFolder.setCacheDirectory(QDir(cache).filePath(QStringLiteral("folder-trees")));
        fileTools.openRecovery(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("file-work.dat")));
        accountBook.load();
        auto* const window = qobject_cast<QWindow*>(engine.rootObjects().constFirst());
        mb2::desktop::WatchFolder watch{preferences, transfers, proxies, [window](const QString& key) -> QObject* {
            const auto sessions = window->property("sessions").value<QJSValue>();
            const auto length = sessions.property(QStringLiteral("length")).toUInt();
            for (uint i = 0; i < length; ++i) {
                auto* session = qobject_cast<mb2::desktop::AccountController*>(sessions.property(i).toQObject());
                if (session && session->signedIn() && session->downloadKey() == key) return session;
            }
            return nullptr;
        }};
        mb2::desktop::DesktopTray tray{window};
        QObject::connect(&updater, &mb2::desktop::ReleaseUpdate::updateAvailable,
                         &tray, &mb2::desktop::DesktopTray::notifyUpdate);
        QObject::connect(&tray, &mb2::desktop::DesktopTray::maximizedChanged,
                         &preferences, &mb2::desktop::DesktopPreferences::setWindowMaximized);
        QTimer trayUpdate;
        trayUpdate.setInterval(400);
        trayUpdate.setSingleShot(true);
        const auto refreshTray = [&] {
            auto* uploads = account.uploadQueue();
            tray.updateActivity(transfers.runningCount(), transfers.downloadSpeed(), uploads->activeCount(),
                                transfers.speedText(uploads->uploadRate()),
                                streaming.url().isEmpty() ? -1 : streaming.readers());
        };
        const auto scheduleTray = [&] { if (!trayUpdate.isActive()) trayUpdate.start(); };
        QObject::connect(&streaming, &mb2::desktop::Streaming::changed, &trayUpdate, scheduleTray);
        QObject::connect(&trayUpdate, &QTimer::timeout, &tray, refreshTray);
        QObject::connect(&transfers, &mb2::desktop::TransferController::queueChanged, &trayUpdate, scheduleTray);
        QObject::connect(&transfers, &mb2::desktop::TransferController::throughputChanged, &trayUpdate, scheduleTray);
        QObject::connect(account.uploadQueue(), &mb2::desktop::UploadQueue::changed, &trayUpdate, scheduleTray);
        QObject::connect(account.uploadQueue(), &mb2::desktop::UploadQueue::throughputChanged, &trayUpdate, scheduleTray);
        QObject::connect(&preferences, &Languages::languageChanged, &trayUpdate, scheduleTray);
        refreshTray();
#ifdef Q_OS_LINUX
        if (linuxSplash) {
            const auto closeSplash = [&linuxSplash] { linuxSplash.reset(); };
            QObject::connect(static_cast<QQuickWindow*>(window), &QQuickWindow::frameSwapped, window, closeSplash,
                             Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
            QObject::connect(window, &QWindow::visibilityChanged, window,
                             [closeSplash](QWindow::Visibility visibility) {
                if (visibility == QWindow::Hidden || visibility == QWindow::Minimized) closeSplash();
            });
            QTimer::singleShot(3000, window, closeSplash);
        }
#endif
#ifdef Q_OS_WIN
        // The native launcher is visible until the first Qt frame. The timer
        // covers a minimized or occluded window which never swaps a frame.
        if (qEnvironmentVariableIsSet("MB2_DESKTOP_READY")) {
            QObject::connect(static_cast<QQuickWindow*>(window), &QQuickWindow::frameSwapped, window,
                             &signalPortableReady, Qt::SingleShotConnection);
            QTimer::singleShot(3000, window, &signalPortableReady);
        }
        if (installedSplash) {
            auto* quickWindow = static_cast<QQuickWindow*>(window);
            const auto closeSplash = [&installedSplash] { installedSplash->close(); };
            QObject::connect(quickWindow, &QQuickWindow::frameSwapped, window, closeSplash,
                             Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
            QObject::connect(window, &QWindow::visibilityChanged, window,
                             [closeSplash](QWindow::Visibility visibility) {
                if (visibility == QWindow::Hidden || visibility == QWindow::Minimized) closeSplash();
            });
            // An occluded window may not swap a frame. Never leave the splash behind.
            QTimer::singleShot(3000, window, closeSplash);
        }
        // Avoid unpacking a second runtime when this exact build is already
        // running in our Windows session. DesktopInstance still owns the lock.
        const std::unique_ptr<void, decltype(&CloseHandle)> installedMutex(
            CreateMutexW(nullptr, FALSE, L"Local\\MegaBasterd2-Installed-Running"), CloseHandle);
        const auto eventName = QStringLiteral("Local\\MegaBasterd2-Show-") + application.applicationVersion();
        const std::unique_ptr<void, decltype(&CloseHandle)> activate(
            CreateEventW(nullptr, FALSE, FALSE, eventName.toStdWString().c_str()), CloseHandle);
        QWinEventNotifier notifier;
        if (activate) {
            notifier.setHandle(activate.get());
            QObject::connect(&notifier, &QWinEventNotifier::activated, &tray, [&tray] { tray.showWindow(); });
            notifier.setEnabled(true);
        }
#endif
        QObject::connect(&transfers, &mb2::desktop::TransferController::transfersFinished,
                         &tray, &mb2::desktop::DesktopTray::transfersFinished);
        QObject::connect(accountBook.checks(), &mb2::desktop::AccountChecks::exitRequested,
                         &tray, &mb2::desktop::DesktopTray::requestExit);
        QObject::connect(&*instance, &mb2::desktop::DesktopInstance::activate, &tray, &mb2::desktop::DesktopTray::showWindow);
        preferences.setTrayAvailable(tray.available());
        tray.setEnabled(preferences.trayEnabled());
        QObject::connect(&preferences, &mb2::desktop::DesktopPreferences::trayEnabledChanged,
                         &tray, &mb2::desktop::DesktopTray::setEnabled);
        QTimer::singleShot(2000, &updater, [&updater] { if (updater.state() == "idle") updater.check(); });
        return application.exec();
    };
    if (startupCheck) {
        const auto base = std::filesystem::path{temporary->path().toStdU16String()};
        mb2::desktop::DesktopPreferences preferences{temporary->filePath(QStringLiteral("settings.ini"))};
        mb2::desktop::ProxyController proxies{base / "proxies.sqlite3"};
        mb2::desktop::TransferController transfers{base / "queue.sqlite3"};
        return runDesktop(preferences, proxies, transfers);
    }
    mb2::desktop::profile::Request archive;
    int reset = 0;
    {
        mb2::desktop::DesktopPreferences preferences;
        mb2::desktop::ProxyController proxies;
        mb2::desktop::TransferController transfers;
        const int result = runDesktop(preferences, proxies, transfers);
        if (result != EXIT_SUCCESS) return result;
        archive = preferences.takeArchive();
        if (archive.file.isEmpty() && !preferences.resetScope() && updater.state() != "installing") return result;
        reset = preferences.resetScope();
    }
    if (!archive.file.isEmpty()) {
        application.setQuitOnLastWindowClosed(false);
        const auto root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QProgressDialog progress(archive.saving ? QCoreApplication::translate("Main", "Export settings")
                                              : QCoreApplication::translate("Main", "Import settings"),
                                 QString{}, 0, 0);
        progress.setWindowFlag(Qt::WindowCloseButtonHint, false);
        progress.setMinimumDuration(0);
        progress.setCancelButton(nullptr);
        progress.show();
        bool ok = false;
        QEventLoop loop;
        QThreadPool pool;
        pool.start([&] {
            QSettings settings;
            ok = mb2::desktop::profile::run(archive, root, settings);
            QMetaObject::invokeMethod(&loop, "quit", Qt::QueuedConnection);
        });
        loop.exec();
        pool.waitForDone();
        progress.hide();
        if (!ok) {
            QMessageBox::warning(nullptr, application.applicationDisplayName(),
                QCoreApplication::translate("Main", "Could not read or write these settings."));
            return EXIT_FAILURE;
        }
        QMessageBox::information(nullptr, application.applicationDisplayName(),
            archive.saving ? QCoreApplication::translate("Main", "Settings exported.")
                           : QCoreApplication::translate("Main", "Settings imported."));
        auto launcher = qEnvironmentVariable("MB2_PORTABLE_PATH");
        if (launcher.isEmpty()) launcher = application.applicationFilePath();
        instance.reset();
        return QProcess::startDetached(launcher, {}) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (!reset) {
        instance.reset();
        if (updater.restart()) return EXIT_SUCCESS;
        QMessageBox::warning(nullptr, application.applicationDisplayName(),
            QCoreApplication::translate("AboutDialog", "Update failed. Try again or visit GitHub Releases."));
        return EXIT_FAILURE;
    }
    QSettings settings;
    if (mb2::desktop::resetProfile(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation),
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation), settings, reset == 2,
            mb2::platform::resetDesktopCredentials)) return EXIT_SUCCESS;
    QMessageBox::warning(nullptr, application.applicationDisplayName(),
        QCoreApplication::translate("AccountSecurity", "The local reset could not be completed."));
    return EXIT_FAILURE;
}
