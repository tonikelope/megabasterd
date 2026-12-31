#include "desktop_preferences.hpp"
#include "settings_zip.hpp"
#include "smartproxy/proxy_list_import.hpp"
#include "core/temporary_folder.hpp"
#include "core/recovery_permissions.hpp"
#ifndef _WIN32
#include "mega/volume_staging.hpp"
#endif
#include "mail_provider.hpp"
#include "account_email.hpp"
#include "link_clipboard.hpp"
#include "proxy_controller.hpp"

#include <QCryptographicHash>
#include <QtEndian>
#include <QJsonObject>
#include <QJsonDocument>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QSaveFile>

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QUrl>
#include <QRunnable>
#include <QSettings>

#include <algorithm>
#include <memory>
#include <utility>

namespace mb2::desktop {
namespace {

// This local preference deliberately stays out of portable settings exports.
bool validDownloadKey(const QString& key)
{
    return key.size() == 32 && std::ranges::all_of(key, [](QChar c) {
        return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f');
    });
}

std::unique_ptr<QSettings> openSettings(const QString& iniFile)
{
    if (iniFile.isEmpty()) {
        return std::make_unique<QSettings>();
    }
    return std::make_unique<QSettings>(iniFile, QSettings::IniFormat);
}

} // namespace

DesktopPreferences::DesktopPreferences(QObject* parent) : DesktopPreferences(QString{}, parent)
{}

DesktopPreferences::DesktopPreferences(QString iniFile, QObject* parent)
    : QObject(parent), iniFile_(std::move(iniFile)), automation_(iniFile_)
{
    connect(&AppClipboard::instance(), &AppClipboard::workChanged, this, &DesktopPreferences::workChanged);
    connect(&AppClipboard::instance(), &AppClipboard::copied, this, &DesktopPreferences::copied);
    storage_.setMaxThreadCount(1);
    storage_.setExpiryTimeout(2000);
    const auto settings = openSettings(iniFile_);
    connect(&automation_, &Automation::activity, &diagnostics_, &DiagnosticLog::automation);
    connect(&automation_, &Automation::recovery, &diagnostics_, &DiagnosticLog::recovery);
    diagnostics_.setRecording(settings->value(QStringLiteral("desktop/debugLog"), false).toBool());
    connect(&diagnostics_, &DiagnosticLog::recordingChanged, this, [this] {
        save(QStringLiteral("desktop/debugLog"), diagnostics_.recording());
    });
    downloads_->bytesPerSecond = 1024LL * std::clamp(settings->value(QStringLiteral("desktop/downKiB"), 0).toInt(), 0, 1000000);
    uploads_->bytesPerSecond = 1024LL * std::clamp(settings->value(QStringLiteral("desktop/upKiB"), 0).toInt(), 0, 1000000);
    recoverDownloads_ = settings->value(QStringLiteral("desktop/recoverDownloads"), true).toBool();
    downloadIdleMinutes_ = std::clamp(settings->value(QStringLiteral("desktop/downloadIdleMinutes"), 10).toInt(), 1, 60);
    recoverUploads_ = settings->value(QStringLiteral("desktop/recoverUploads"), false).toBool();
    slowUploadKiB_ = std::clamp(settings->value(QStringLiteral("desktop/slowUploadKiB"), 0).toInt(), 0, 1000000);
    *recoveryThreshold_ = recoverUploads_ ? slowUploadKiB_ * 1024 : 0;
    parallelDownloads_ = std::clamp(settings->value(QStringLiteral("desktop/parallelDownloads"), 3).toInt(), 1, 10);
    splitFolderMiB_ = std::clamp(settings->value(QStringLiteral("desktop/splitFolderMiB"), defaultSplitFolderMiB).toInt(), 1, 1000000);
    parallelUploads_ = std::clamp(settings->value(QStringLiteral("desktop/parallelUploads"), 3).toInt(), 1, 10);
    const auto key = settings->value(QStringLiteral("desktop/downloadAccount")).toString();
    if (validDownloadKey(key)) downloadAccount_ = key;
    destination_ = settings->value(QStringLiteral("desktop/downloadFolder"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).toString();
    if (destination_.isEmpty()) destination_ = QDir::homePath();
#ifndef _WIN32
    core::trustRecoveryGroup = settings->value(QStringLiteral("desktop/trustRecoveryGroup"), false).toBool();
#endif
    const auto folder = settings->value(QStringLiteral("desktop/temporaryFolder")).toString();
    if (core::validTemporaryFolder(std::filesystem::path{folder.toStdU16String()})) temporaryFolder_ = folder;
    const auto code = settings->value(QStringLiteral("desktop/language")).toString();
    for (int i = 1; i < languageNames().size(); ++i)
        if (languageCode(i) == code) languageIndex_ = i;
    const auto provider = mail::indexOf(settings->value(QStringLiteral("desktop/mailProvider")).toString());
    if (provider >= 0) mailProviderIndex_ = provider;
    appearance_ = std::clamp(settings->value(QStringLiteral("desktop/appearance"), 0).toInt(), 0, 2);
    bool validZoom = false;
    const auto storedZoom = settings->value(QStringLiteral("desktop/zoom"), 100).toInt(&validZoom);
    if (validZoom) {
        zoomPercent_ = std::clamp(storedZoom, minimumZoom(), maximumZoom());
    }
    uploadPreviews_ = settings->value(QStringLiteral("desktop/uploadPreviews"), true).toBool();
    reloadFolders_ = settings->value(QStringLiteral("desktop/reloadFolders"), false).toBool();
    autoFolders_ = settings->value(QStringLiteral("desktop/autoFolders"), false).toBool();
    autoMerge_ = settings->value(QStringLiteral("desktop/autoMerge"), true).toBool();
    deleteJoinedParts_ = settings->value(QStringLiteral("desktop/deleteJoinedParts"), true).toBool();
    const bool legacyFreeze = settings->value(QStringLiteral("desktop/freezeNew"), false).toBool();
    freezeDownloads_ = settings->value(QStringLiteral("desktop/freezeDownloads"), legacyFreeze).toBool();
    keepFinishedDownloads_ = settings->value(QStringLiteral("desktop/keepFinishedDownloads"), false).toBool();
    directRecheckMinutes_ = std::clamp(settings->value(QStringLiteral("desktop/directRecheckMinutes"),
                                                        defaultRecheckMinutes).toInt(), 1, 1440);
    freezeUploads_ = settings->value(QStringLiteral("desktop/freezeUploads"), legacyFreeze).toBool();
    keepFinishedUploads_ = settings->value(QStringLiteral("desktop/keepFinishedUploads"), false).toBool();
    uploadPublicLinks_ = settings->value(QStringLiteral("desktop/uploadPublicLinks"), true).toBool();
    exitAfterTransfers_ = settings->value(QStringLiteral("desktop/exitAfterTransfers"), false).toBool();
    keepCrypterParts_ = settings->value(QStringLiteral("desktop/keepCrypterParts"), true).toBool();
    uploadMetadata_ = settings->value(QStringLiteral("desktop/uploadMetadata"), false).toBool();
    verifySplitParts_ = settings->value(QStringLiteral("desktop/verifySplitParts"), true).toBool();
    settings->remove(QStringLiteral("desktop/rememberUploadDetails"));
    watchPath_ = settings->value(QStringLiteral("desktop/watchPath")).toString();
    watchInterval_ = std::clamp(settings->value(QStringLiteral("desktop/watchSeconds"), 30).toInt(), 5, 3600);
    watchEnabled_ = !watchPath_.isEmpty() && settings->value(QStringLiteral("desktop/watchEnabled"), false).toBool();
    clipboardEnabled_ = settings->value(QStringLiteral("desktop/clipboard"), false).toBool();
    if (clipboardEnabled_) watchClipboard();
    copyNotifications_ = settings->value(QStringLiteral("desktop/copyNotifications"), true).toBool();
    transferNotifications_ = settings->value(QStringLiteral("desktop/transferNotifications"), true).toBool();
    windowMaximized_ = settings->value(QStringLiteral("desktop/maximized"), false).toBool();
    trayEnabled_ = settings->value(QStringLiteral("desktop/tray"), true).toBool();
    restoreTranslation(settings->value(QStringLiteral("desktop/translationCopy")).toString());
}

DesktopPreferences::~DesktopPreferences()
{
    storage_.waitForDone();
}

QStringList DesktopPreferences::mailProviderNames() const
{
    QStringList names;
    for (const auto& provider : mail::providers) names.append(QString::fromLatin1(provider.name));
    return names;
}

QString DesktopPreferences::mailProviderId() const
{
    return QString::fromLatin1(mail::providers[mailProviderIndex_].id);
}

void DesktopPreferences::setMailProviderIndex(int index)
{
    if (index < 0 || index >= static_cast<int>(mail::providers.size()) || index == mailProviderIndex_) return;
    mailProviderIndex_ = index;
    save(QStringLiteral("desktop/mailProvider"), mailProviderId());
    emit mailProviderChanged();
}

void DesktopPreferences::copySelection(const QString& text)
{
    AppClipboard::copy(text);
}

QString DesktopPreferences::workLabel() const { return AppClipboard::workLabel(); }
void DesktopPreferences::cancelWork() { AppClipboard::cancelWork(); }

void DesktopPreferences::watchClipboard()
{
    auto* clipboard = QGuiApplication::clipboard();
    clipboardConnection_ = connect(clipboard, &QClipboard::dataChanged, this, [this, clipboard] {
        if (!clipboardEnabled_) return;
        const auto* data = clipboard->mimeData();
        if (!data || !data->hasText() || data->hasFormat(linkClipboardTag)) return;
        const auto text = data->text();
        // An imported password might itself contain a link. Ignore the entire clipboard in that case.
        for (auto line : QStringView(text).tokenize(u'\n')) {
            const auto separator = line.indexOf(u'#');
            if (separator > 0 && validAccountEmail(line.first(separator).trimmed())) return;
        }
        const auto found = linksIn(text);
        const int before = detectedCount();
        for (const auto& link : found) {
            if (detectedCount() >= 4096) break;
            if (!detected_.contains(link)) detected_.append(link);
        }
        if (before != detectedCount()) emit detectedChanged();
    });
}

QString DesktopPreferences::takeDetected()
{
    const auto links = detected_.join('\n');
    detected_.clear();
    emit detectedChanged();
    return links;
}

QString DesktopPreferences::watchPath() const { return QDir::toNativeSeparators(watchPath_); }

void DesktopPreferences::setWatchError(QString message)
{
    if (watchError_ == message) return;
    watchError_ = std::move(message);
    emit watchErrorChanged();
}

void DesktopPreferences::setWatchEnabled(bool enabled)
{
    if (enabled == watchEnabled_ || (enabled && watchPath_.isEmpty())) return;
    watchEnabled_ = enabled;
    save(QStringLiteral("desktop/watchEnabled"), enabled);
    emit watchChanged();
}

void DesktopPreferences::setWatchInterval(int seconds)
{
    seconds = std::clamp(seconds, 5, 3600);
    if (seconds == watchInterval_) return;
    watchInterval_ = seconds;
    save(QStringLiteral("desktop/watchSeconds"), seconds);
    emit watchChanged();
}

bool DesktopPreferences::validWatchPath(const QString& path, const QString& destination)
{
    const QFileInfo target{path};
    if (!target.isAbsolute() || !target.isDir() || !target.isReadable() || !target.isWritable() ||
        target.isRoot() || target.isSymLink() || target.isJunction() || target.canonicalFilePath().isEmpty()) return false;
    // Do not feed downloaded TXT files back into the queue.
    auto parent = QDir(target.canonicalFilePath());
    const QFileInfo downloads{destination};
    do {
        if (QFileInfo(parent.absolutePath()) == downloads) return false;
    } while (parent.cdUp());
    return true;
}

bool DesktopPreferences::setWatchFolder(const QUrl& folder)
{
    const auto path = folder.toLocalFile();
    if (!folder.isLocalFile() || !validWatchPath(path, destination_)) return false;
    watchPath_ = QFileInfo(path).canonicalFilePath();
    save(QStringLiteral("desktop/watchPath"), watchPath_);
    emit watchChanged();
    return true;
}

bool DesktopPreferences::trustRecoveryGroup() const { return core::trustRecoveryGroup.load(); }

void DesktopPreferences::setTrustRecoveryGroup(bool enabled)
{
    if (core::trustRecoveryGroup.exchange(enabled) == enabled) return;
    save(QStringLiteral("desktop/trustRecoveryGroup"), enabled);
    emit trustRecoveryGroupChanged();
}

void DesktopPreferences::setClipboardEnabled(bool enabled)
{
    if (clipboardEnabled_ == enabled) return;
    clipboardEnabled_ = enabled;
    if (enabled) {
        watchClipboard();
    } else {
        disconnect(clipboardConnection_);
        takeDetected();
    }
    save(QStringLiteral("desktop/clipboard"), enabled);
    emit clipboardEnabledChanged();
}

void DesktopPreferences::setDownloadLimit(int value)
{
    if (value < 0 || value > 1000000 || value == downloadLimit()) return;
    downloads_->bytesPerSecond = 1024LL * value;
    save(QStringLiteral("desktop/downKiB"), value);
    emit limitsChanged();
}

void DesktopPreferences::setUploadLimit(int value)
{
    if (value < 0 || value > 1000000 || value == uploadLimit()) return;
    uploads_->bytesPerSecond = 1024LL * value;
    save(QStringLiteral("desktop/upKiB"), value);
    emit limitsChanged();
}

void DesktopPreferences::setRecoverDownloads(bool enabled)
{
    if (enabled == recoverDownloads_) return;
    recoverDownloads_ = enabled;
    save(QStringLiteral("desktop/recoverDownloads"), enabled);
    emit limitsChanged();
}

void DesktopPreferences::setDownloadIdleMinutes(int value)
{
    if (value < 1 || value > 60 || value == downloadIdleMinutes_) return;
    downloadIdleMinutes_ = value;
    save(QStringLiteral("desktop/downloadIdleMinutes"), value);
    emit limitsChanged();
}

void DesktopPreferences::setRecoverUploads(bool enabled)
{
    if (enabled == recoverUploads_) return;
    recoverUploads_ = enabled;
    *recoveryThreshold_ = enabled ? slowUploadKiB_ * 1024 : 0;
    save(QStringLiteral("desktop/recoverUploads"), enabled);
    emit limitsChanged();
}

void DesktopPreferences::setSlowUploadKiB(int value)
{
    if (value < 0 || value > 1000000 || value == slowUploadKiB_) return;
    slowUploadKiB_ = value;
    *recoveryThreshold_ = recoverUploads_ ? value * 1024 : 0;
    save(QStringLiteral("desktop/slowUploadKiB"), value);
    emit limitsChanged();
}

void DesktopPreferences::setParallelDownloads(int value)
{
    value = std::clamp(value, 1, 10);
    if (value == parallelDownloads_) return;
    parallelDownloads_ = value;
    save(QStringLiteral("desktop/parallelDownloads"), value);
    emit limitsChanged();
}

void DesktopPreferences::setSplitFolderMiB(int value)
{
    value = std::clamp(value, 1, 1000000);
    if (value == splitFolderMiB_) return;
    splitFolderMiB_ = value;
    save(QStringLiteral("desktop/splitFolderMiB"), value);
    emit limitsChanged();
}

void DesktopPreferences::setParallelUploads(int value)
{
    value = std::clamp(value, 1, 10);
    if (value == parallelUploads_) return;
    parallelUploads_ = value;
    save(QStringLiteral("desktop/parallelUploads"), value);
    emit limitsChanged();
}

void DesktopPreferences::setDownloadAccount(QString value)
{
    if (value == downloadAccount_ || (!value.isEmpty() && !validDownloadKey(value))) return;
    downloadAccount_ = std::move(value);
    save(QStringLiteral("desktop/downloadAccount"), downloadAccount_);
    emit downloadAccountChanged();
}

void DesktopPreferences::setUploadPreviews(bool enabled)
{
    if (enabled == uploadPreviews_) return;
    uploadPreviews_ = enabled;
    save(QStringLiteral("desktop/uploadPreviews"), enabled);
    emit uploadPreviewsChanged();
}

void DesktopPreferences::setReloadFolders(bool enabled)
{
    if (enabled == reloadFolders_) return;
    reloadFolders_ = enabled;
    save(QStringLiteral("desktop/reloadFolders"), enabled);
    emit reloadFoldersChanged();
}

void DesktopPreferences::setDeleteJoinedParts(bool enabled)
{
    if (enabled == deleteJoinedParts_) return;
    deleteJoinedParts_ = enabled;
    save(QStringLiteral("desktop/deleteJoinedParts"), enabled);
    emit deleteJoinedPartsChanged();
}

void DesktopPreferences::setAutoMerge(bool enabled)
{
    if (enabled == autoMerge_) return;
    autoMerge_ = enabled;
    save(QStringLiteral("desktop/autoMerge"), enabled);
    emit autoMergeChanged();
}

void DesktopPreferences::setAutoFolders(bool enabled)
{
    if (enabled == autoFolders_) return;
    autoFolders_ = enabled;
    save(QStringLiteral("desktop/autoFolders"), enabled);
    emit autoFoldersChanged();
}

void DesktopPreferences::setFreezeDownloads(bool enabled)
{
    if (enabled == freezeDownloads_) return;
    freezeDownloads_ = enabled;
    save(QStringLiteral("desktop/freezeDownloads"), enabled);
    emit freezeDownloadsChanged();
}
void DesktopPreferences::setKeepFinishedDownloads(bool enabled)
{
    if (enabled == keepFinishedDownloads_) return;
    keepFinishedDownloads_ = enabled;
    save(QStringLiteral("desktop/keepFinishedDownloads"), enabled);
    emit keepFinishedDownloadsChanged();
}

void DesktopPreferences::setDirectRecheckMinutes(int minutes)
{
    if (minutes < 1 || minutes > 1440 || minutes == directRecheckMinutes_) return;
    directRecheckMinutes_ = minutes;
    save(QStringLiteral("desktop/directRecheckMinutes"), minutes);
    emit directRecheckMinutesChanged();
}

void DesktopPreferences::setFreezeUploads(bool enabled)
{
    if (enabled == freezeUploads_) return;
    freezeUploads_ = enabled;
    save(QStringLiteral("desktop/freezeUploads"), enabled);
    emit freezeUploadsChanged();
}
void DesktopPreferences::setKeepFinishedUploads(bool enabled)
{
    if (enabled == keepFinishedUploads_) return;
    keepFinishedUploads_ = enabled;
    save(QStringLiteral("desktop/keepFinishedUploads"), enabled);
    emit keepFinishedUploadsChanged();
}

void DesktopPreferences::setUploadPublicLinks(bool enabled)
{
    if (enabled == uploadPublicLinks_) return;
    uploadPublicLinks_ = enabled;
    save(QStringLiteral("desktop/uploadPublicLinks"), enabled);
    emit uploadPublicLinksChanged();
}

void DesktopPreferences::setExitAfterTransfers(bool enabled)
{
    if (enabled == exitAfterTransfers_) return;
    exitAfterTransfers_ = enabled;
    save(QStringLiteral("desktop/exitAfterTransfers"), enabled);
    emit exitAfterTransfersChanged();
}

void DesktopPreferences::setKeepCrypterParts(bool enabled)
{
    if (enabled == keepCrypterParts_) return;
    keepCrypterParts_ = enabled;
    save(QStringLiteral("desktop/keepCrypterParts"), enabled);
    emit keepCrypterPartsChanged();
}

void DesktopPreferences::setVerifySplitParts(bool enabled)
{
    if (enabled == verifySplitParts_) return;
    verifySplitParts_ = enabled;
    save(QStringLiteral("desktop/verifySplitParts"), enabled);
    emit verifySplitPartsChanged();
}

void DesktopPreferences::setUploadMetadata(bool enabled)
{
    if (enabled == uploadMetadata_) return;
    uploadMetadata_ = enabled;
    save(QStringLiteral("desktop/uploadMetadata"), enabled);
    emit uploadMetadataChanged();
}


void DesktopPreferences::checkFolderAccess()
{
#ifndef _WIN32
    const auto selected = temporaryFolder_.isEmpty() ? destination_ : temporaryFolder_;
    if (sharedDownloadFolder_) {
        sharedDownloadFolder_ = false;
        Q_EMIT folderAccessChanged();
    }
    // Query only the active location, off the UI thread. Never create a probe file.
    storage_.start([this, selected] {
        const std::filesystem::path path(selected.toStdU16String());
        struct stat info{};
        if (!path.is_absolute() || ::stat(path.c_str(), &info) || !S_ISDIR(info.st_mode) ||
            ((info.st_mode & 0050) != 0050 && (info.st_mode & 0005) != 0005) ||
            !mega_service::staging::syntheticPermissions(path)) return;
        QMetaObject::invokeMethod(this, [this, selected] {
            if (selected != (temporaryFolder_.isEmpty() ? destination_ : temporaryFolder_)) return;
            sharedDownloadFolder_ = true;
            Q_EMIT folderAccessChanged();
        }, Qt::QueuedConnection);
    });
#endif
}

QString DesktopPreferences::temporaryFolderText() const { return QDir::toNativeSeparators(temporaryFolder_); }

bool DesktopPreferences::setTemporaryFolder(const QUrl& folder)
{
    if (!folder.isLocalFile() || !folder.host().isEmpty()) return false;
    const std::filesystem::path path{folder.toLocalFile().toStdU16String()};
    if (!core::validTemporaryFolder(path)) return false;
    std::error_code ec;
    const auto resolved = std::filesystem::canonical(path, ec);
    if (ec || !core::validTemporaryFolder(resolved)) return false;
    const QFileInfo target{resolved};
    if (!target.isDir() || !target.isWritable()) return false;
    temporaryFolder_ = target.absoluteFilePath();
    save(QStringLiteral("desktop/temporaryFolder"), temporaryFolder_);
    emit temporaryFolderChanged();
    return true;
}

void DesktopPreferences::resetTemporaryFolder()
{
    if (temporaryFolder_.isEmpty()) return;
    temporaryFolder_.clear();
    save(QStringLiteral("desktop/temporaryFolder"), temporaryFolder_);
    emit temporaryFolderChanged();
}

QString DesktopPreferences::destinationText() const { return QDir::toNativeSeparators(destination_); }

bool DesktopPreferences::setDestination(const QUrl& folder)
{
    const QFileInfo target{folder.toLocalFile()};
    if (!folder.isLocalFile() || !target.isAbsolute() || !target.isDir() || !target.isWritable()) return false;
    destination_ = target.absoluteFilePath();
    save(QStringLiteral("desktop/downloadFolder"), destination_);
    emit destinationChanged();
    return true;
}

void DesktopPreferences::restoreGeneralDefaults()
{
    // Apply each preference through its live setter. Do not clear the shared
    // profile, which also owns accounts, encrypted proxies and queue state.
    setClipboardEnabled(false);
    setWatchEnabled(false);
    setWatchInterval(30);
    watchPath_.clear();
    save(QStringLiteral("desktop/watchPath"), QString{});
    emit watchChanged();
    setExitAfterTransfers(false);
    setCopyNotifications(true);
    setTransferNotifications(true);
    setTrayEnabled(true);
    setDownloadAccount({});
    setTrustRecoveryGroup(false);
    resetTemporaryFolder();
    auto folder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (folder.isEmpty()) folder = QDir::homePath();
    if (folder != destination_) {
        destination_ = folder;
        save(QStringLiteral("desktop/downloadFolder"), folder);
        emit destinationChanged();
    }
    setDownloadLimit(0);
    setUploadLimit(0);
    setRecoverDownloads(true);
    setDownloadIdleMinutes(10);
    setRecoverUploads(false);
    setSlowUploadKiB(0);
    setParallelDownloads(3);
    setSplitFolderMiB(defaultSplitFolderMiB);
    setParallelUploads(3);
    setUploadPreviews(true);
    setReloadFolders(false);
    setAutoFolders(false);
    setAutoMerge(true);
    setDeleteJoinedParts(true);
    setFreezeDownloads(false);
    setKeepFinishedDownloads(false);
    setFreezeUploads(false);
    setKeepFinishedUploads(false);
    setUploadPublicLinks(true);
    setKeepCrypterParts(true);
    setUploadMetadata(false);
    setVerifySplitParts(true);
    diagnostics_.setRecording(false);
    setAppearance(0);
    setMailProviderIndex(0);
    setLanguageIndex(0);
    setZoomPercent(100);
}

bool DesktopPreferences::restoreSmartProxyDefaults(QObject* proxyController)
{
    auto* proxy = qobject_cast<ProxyController*>(proxyController);
    if (!proxy || !proxy->restoreDefaults()) return false;
    setDirectRecheckMinutes(defaultRecheckMinutes);
    return true;
}

bool DesktopPreferences::requestArchive(const QUrl& file, bool saving, const QString& password, QObject* controller)
{
    auto* proxy = qobject_cast<ProxyController*>(controller);
    if (automation_.pending() || !iniFile_.isEmpty() || !archive_.file.isEmpty() || resetScope_ || !proxy || !proxy->canEdit() ||
        !file.isLocalFile() || !file.toLocalFile().endsWith(".mb2backup", Qt::CaseInsensitive) ||
        password.isEmpty() || password.size() > 1024) return false;
    auto bytes = password.toUtf8();
    archive_.password = platform::Secret(std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size()))));
    bytes.fill(0);
    archive_.file = file.toLocalFile();
    archive_.saving = saving;
    archive_.results = proxy->testSnapshot();
    return true;
}

bool DesktopPreferences::exportSettings(const QUrl& target, QObject* proxyController) const
{
    const auto* proxy = qobject_cast<ProxyController*>(proxyController);
    if (!target.isLocalFile() || !proxy || !proxy->canEdit()) return false;
    const auto json = QJsonDocument{QJsonObject{
        {"format", "MegaBasterd2"}, {"version", 1},
        {"desktop", QJsonObject{{"language", languageCode(languageIndex_)}, {"appearance", appearance_}, {"zoom", zoomPercent_},
                               {"mailProvider", mailProviderId()},
                               {"parallelDownloads", parallelDownloads_},
                               {"splitFolderMiB", splitFolderMiB_},
                               {"parallelUploads", parallelUploads_},
                               {"downKiB", downloadLimit()}, {"upKiB", uploadLimit()},
                               {"recoverDownloads", recoverDownloads_}, {"downloadIdleMinutes", downloadIdleMinutes_},
                               {"recoverUploads", recoverUploads_}, {"slowUploadKiB", slowUploadKiB_},
                               {"uploadPreviews", uploadPreviews_},
                               {"reloadFolders", reloadFolders_},
                               {"autoFolders", autoFolders_},
                               {"autoMerge", autoMerge_},
                               {"deleteJoinedParts", deleteJoinedParts_},
                               {"freezeDownloads", freezeDownloads_},
                               {"keepFinishedDownloads", keepFinishedDownloads_},
                               {"directRecheckMinutes", directRecheckMinutes_},
                               {"debugLog", diagnostics_.recording()},
                               {"freezeUploads", freezeUploads_},
                               {"keepFinishedUploads", keepFinishedUploads_},
                               {"uploadPublicLinks", uploadPublicLinks_},
                               {"exitAfterTransfers", exitAfterTransfers_},
                               {"keepCrypterParts", keepCrypterParts_},
                               {"uploadMetadata", uploadMetadata_},
                               {"verifySplitParts", verifySplitParts_},
                               {"downloadFolder", destination_},
                               {"temporaryFolder", temporaryFolder_},
                               {"watchPath", watchPath_}, {"watchSeconds", watchInterval_},
                               {"copyNotifications", copyNotifications_},
                               {"transferNotifications", transferNotifications_},
                               {"tray", trayEnabled_}, {"clipboard", clipboardEnabled_}}},
        {"smartProxy", QJsonObject{{"feeds", proxy->sources()}, {"interval", proxy->interval()},
                                  {"testConcurrency", proxy->testConcurrency()},
                                  {"refreshOnStartup", proxy->refreshOnStartup()},
                                  {"blockFailedTests", proxy->blockFailedTests()},
                                  {"testBlocked", proxy->testBlocked()},
                                  {"timeout", proxy->timeout()}, {"cooldown", proxy->cooldown()},
                                  {"rotateAfterSuccess", proxy->rotateAfterSuccess()},
                                  {"random", proxy->randomOrder()}, {"required", proxy->requiredByDefault()},
                                  {"directFirst", proxy->directFirst()}}}
    }}.toJson(QJsonDocument::Indented);
    const auto data = target.toLocalFile().endsWith(".json", Qt::CaseInsensitive) ? json : settings_zip::encode(json);
    if (data.isEmpty() || json.size() > settings_zip::limit) return false;
    QSaveFile file{target.toLocalFile()};
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

bool DesktopPreferences::importSettings(const QUrl& source, QObject* proxyController)
{
    auto* proxy = qobject_cast<ProxyController*>(proxyController);
    if (!source.isLocalFile() || !proxy || !proxy->canEdit()) return false;
    QFile file{source.toLocalFile()};
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto bytes = file.read(settings_zip::limit + settings_zip::overhead + 1);
    if (file.error() != QFileDevice::NoError) return false;
    const auto data = bytes.startsWith("PK") ? settings_zip::decode(bytes) : bytes;
    if (data.isEmpty() || data.size() > settings_zip::limit) return false;
    const auto root = QJsonDocument::fromJson(data).object();
    const auto ui = root.value("desktop").toObject();
    const auto net = root.value("smartProxy").toObject();
    const int provider = ui.contains("mailProvider") ?
        mail::indexOf(ui.value("mailProvider").toString()) : mailProviderIndex_;
    if (provider < 0) return false;
    int language = languageIndex_;
    if (ui.contains("language")) {
        if (!ui.value("language").isString()) return false;
        const auto code = ui.value("language").toString();
        language = 0;
        while (language < languageNames().size() && languageCode(language) != code) ++language;
        if (language == languageNames().size()) return false;
    }
    const int appearance = ui.value("appearance").toInt(-1);
    const int zoom = ui.value("zoom").toInt(-1);
    ProxySources options;
    options.refreshMinutes = net.value("interval").toInt(-1);
    options.refreshOnStartup = net.value("refreshOnStartup").toBool(proxy->refreshOnStartup());
    options.blockFailedTests = net.value("blockFailedTests").toBool(proxy->blockFailedTests());
    options.testBlocked = net.value("testBlocked").toBool(proxy->testBlocked());
    options.testConcurrency = net.contains("testConcurrency") ? net.value("testConcurrency").toInt(-1)
                                                               : proxy->testConcurrency();
    options.connectSeconds = net.value("timeout").toInt(-1);
    options.cooldownSeconds = net.value("cooldown").toInt(-1);
    if (root.value("format").toString() != QStringLiteral("MegaBasterd2") || root.value("version").toInt() != 1 ||
        appearance < 0 || appearance > 2 || zoom < minimumZoom() || zoom > maximumZoom() ||
        !ui.value("tray").isBool() || !ui.value("clipboard").isBool() ||
        (net.contains("refreshOnStartup") && !net.value("refreshOnStartup").isBool()) ||
        (net.contains("blockFailedTests") && !net.value("blockFailedTests").isBool()) ||
        (net.contains("testBlocked") && !net.value("testBlocked").isBool()) ||
        (net.contains("directFirst") && !net.value("directFirst").isBool()) ||
        (net.contains("rotateAfterSuccess") && !net.value("rotateAfterSuccess").isBool()) ||
        !net.value("random").isBool() || !net.value("required").isBool() || !net.value("feeds").isString() ||
        options.refreshMinutes < 0 || options.refreshMinutes > 1440 ||
        options.testConcurrency < 1 || options.testConcurrency > 100 ||
        options.connectSeconds < ProxySources::minTimeout || options.connectSeconds > ProxySources::maxTimeout ||
        options.cooldownSeconds < 1 || options.cooldownSeconds > 3600) return false;
    const int down = ui.contains("downKiB") ? ui.value("downKiB").toInt(-1) : downloadLimit();
    const int up = ui.contains("upKiB") ? ui.value("upKiB").toInt(-1) : uploadLimit();
    if (down < 0 || up < 0 || down > 1000000 || up > 1000000) return false;
    const int idle = ui.contains("downloadIdleMinutes") ? ui.value("downloadIdleMinutes").toInt(-1) : downloadIdleMinutes_;
    if (idle < 1 || idle > 60 || (ui.contains("recoverDownloads") && !ui.value("recoverDownloads").isBool()))
        return false;
    const int minimum = ui.contains("slowUploadKiB") ? ui.value("slowUploadKiB").toInt(-1) : 0;
    if (minimum < 0 || minimum > 1000000 ||
        (ui.contains("recoverUploads") && !ui.value("recoverUploads").isBool())) return false;
    const auto parallelDownloads = ui.value("parallelDownloads").toInt(-1);
    const auto splitFolderMiB = ui.contains("splitFolderMiB") ? ui.value("splitFolderMiB").toInt(-1) : splitFolderMiB_;
    if (splitFolderMiB < 1 || splitFolderMiB > 1000000) return false;
    const auto parallelUploads = ui.contains("parallelUploads") ? ui.value("parallelUploads").toInt(-1) : parallelUploads_;
    if (parallelDownloads < 1 || parallelDownloads > 10) return false;
    if (parallelUploads < 1 || parallelUploads > 10) return false;
    if (ui.contains("uploadPreviews") && !ui.value("uploadPreviews").isBool()) return false;
    if (ui.contains("reloadFolders") && !ui.value("reloadFolders").isBool()) return false;
    if (ui.contains("autoFolders") && !ui.value("autoFolders").isBool()) return false;
    if (ui.contains("autoMerge") && !ui.value("autoMerge").isBool()) return false;
    if (ui.contains("deleteJoinedParts") && !ui.value("deleteJoinedParts").isBool()) return false;
    if (ui.contains("freezeNew") && !ui.value("freezeNew").isBool()) return false;
    if (ui.contains("freezeDownloads") && !ui.value("freezeDownloads").isBool()) return false;
    if (ui.contains("keepFinishedDownloads") && !ui.value("keepFinishedDownloads").isBool()) return false;
    if (ui.contains("debugLog") && !ui.value("debugLog").isBool()) return false;
    const int recheck = ui.contains("directRecheckMinutes")
        ? ui.value("directRecheckMinutes").toInt(-1) : defaultRecheckMinutes;
    if (recheck < 1 || recheck > 1440) return false;
    if (ui.contains("freezeUploads") && !ui.value("freezeUploads").isBool()) return false;
    if (ui.contains("keepFinishedUploads") && !ui.value("keepFinishedUploads").isBool()) return false;
    if (ui.contains("uploadPublicLinks") && !ui.value("uploadPublicLinks").isBool()) return false;
    if (ui.contains("copyNotifications") && !ui.value("copyNotifications").isBool()) return false;
    if (ui.contains("transferNotifications") && !ui.value("transferNotifications").isBool()) return false;
    if (ui.contains("exitAfterTransfers") && !ui.value("exitAfterTransfers").isBool()) return false;
    if (ui.contains("keepCrypterParts") && !ui.value("keepCrypterParts").isBool()) return false;
    if (ui.contains("uploadMetadata") && !ui.value("uploadMetadata").isBool()) return false;
    if (ui.contains("verifySplitParts") && !ui.value("verifySplitParts").isBool()) return false;
    const auto temporary = ui.value("temporaryFolder").toString();
    if (ui.contains("temporaryFolder") && (!ui.value("temporaryFolder").isString() ||
        (!temporary.isEmpty() && !core::validTemporaryFolder(std::filesystem::path{temporary.toStdU16String()}))))
        return false;
    const int watchSeconds = ui.value("watchSeconds").toInt(ui.contains("watchSeconds") ? -1 : 30);
    if (watchSeconds < 5 || watchSeconds > 3600 || (ui.contains("watchPath") &&
        (!ui.value("watchPath").isString() || ui.value("watchPath").toString().contains(QChar::Null)))) return false;
    const auto directory = ui.value("downloadFolder").toString();
    if (directory.isEmpty() || directory.contains(QChar::Null)) return false;
    const auto feeds = net.value("feeds").toString().toUtf8();
    const auto urls = ProxySources::urls({feeds.constData(), static_cast<std::size_t>(feeds.size())}, &options.schemes);
    if (urls.size() > static_cast<qsizetype>(smartproxy::maxProxyImportRecords)) return false;
    QStringList canonical;
    for (const auto& url : urls) {
        options.feeds.insert(url, {});
        canonical.append(options.directive(url));
    }
    if (canonical.join('\n').toUtf8() != feeds) return false;
    options.random = net.value("random").toBool();
    options.rotateAfterSuccess = net.value("rotateAfterSuccess").toBool(false);
    options.required = net.value("required").toBool();
    options.directFirst = net.value("directFirst").toBool(proxy->directFirst());
    if (!proxy->restoreSettings(std::move(options))) return false;
    // Stop before changing the destination, including for legacy files without watchPath.
    setWatchEnabled(false);
    setDownloadLimit(down);
    setUploadLimit(up);
    setDownloadIdleMinutes(idle);
    setRecoverDownloads(ui.value("recoverDownloads").toBool(recoverDownloads_));
    const auto recover = ui.value("recoverUploads").toBool(false);
    if (!recover) setRecoverUploads(false);
    setSlowUploadKiB(minimum);
    if (recover) setRecoverUploads(true);
    setParallelDownloads(parallelDownloads);
    setSplitFolderMiB(splitFolderMiB);
    setParallelUploads(parallelUploads);
    setUploadPreviews(ui.value("uploadPreviews").toBool(true));
    setReloadFolders(ui.value("reloadFolders").toBool(false));
    setAutoFolders(ui.value("autoFolders").toBool(false));
    setAutoMerge(ui.value("autoMerge").toBool(autoMerge_));
    setDeleteJoinedParts(ui.value("deleteJoinedParts").toBool(deleteJoinedParts_));
    setFreezeDownloads(ui.value("freezeDownloads").toBool(ui.value("freezeNew").toBool(false)));
    setKeepFinishedDownloads(ui.value("keepFinishedDownloads").toBool(false));
    diagnostics_.setRecording(ui.value("debugLog").toBool(diagnostics_.recording()));
    setDirectRecheckMinutes(recheck);
    setFreezeUploads(ui.value("freezeUploads").toBool(ui.value("freezeNew").toBool(false)));
    setKeepFinishedUploads(ui.value("keepFinishedUploads").toBool(false));
    setUploadPublicLinks(ui.value("uploadPublicLinks").toBool(uploadPublicLinks_));
    setExitAfterTransfers(ui.value("exitAfterTransfers").toBool(false));
    setKeepCrypterParts(ui.value("keepCrypterParts").toBool(true));
    setUploadMetadata(ui.value("uploadMetadata").toBool(false));
    setVerifySplitParts(ui.value("verifySplitParts").toBool(true));
    setTrustRecoveryGroup(false);
    // A profile copied from another machine can name a directory that is absent here.
    if (temporary.isEmpty()) resetTemporaryFolder();
    else setTemporaryFolder(QUrl::fromLocalFile(temporary));
    if (!directory.startsWith("//") && !directory.startsWith("\\\\"))
        setDestination(QUrl::fromLocalFile(directory));
    setAppearance(appearance);
    setLanguageIndex(language);
    setMailProviderIndex(provider);
    setZoomPercent(zoom);
    setCopyNotifications(ui.value("copyNotifications").toBool(true));
    setTransferNotifications(ui.value("transferNotifications").toBool(true));
    setTrayEnabled(ui.value("tray").toBool());
    setClipboardEnabled(ui.value("clipboard").toBool());
    // An imported ZIP must never authorize moving local documents.
    if (ui.contains("watchPath")) {
        setWatchInterval(watchSeconds);
        const auto inbox = QDir::fromNativeSeparators(ui.value("watchPath").toString());
        if (inbox.startsWith("//") || !setWatchFolder(QUrl::fromLocalFile(inbox))) {
            watchPath_.clear();
            save(QStringLiteral("desktop/watchPath"), QString{});
            emit watchChanged();
        }
    }
    return true;
}

namespace {
struct Language { const char* code; const char* name; };
constexpr Language languages[] = {
    {"", ""},
    {"af_ZA", "Afrikaans"},
    {"bg_BG", "Български"},
    {"ca_ES", "Català"},
    {"cs_CZ", "Čeština"},
    {"da_DK", "Dansk"},
    {"de_DE", "Deutsch"},
    {"el_GR", "Ελληνικά"},
    {"en", "English"},
    {"es", "Español"},
    {"fi_FI", "Suomi"},
    {"fr_FR", "Français"},
    {"gd_GB", "Gàidhlig"},
    {"gl_ES", "Galego"},
    {"hu_HU", "Magyar"},
    {"it_IT", "Italiano"},
    {"ja_JP", "日本語"},
    {"lt_LT", "Lietuvių"},
    {"nb_NO", "Norsk bokmål"},
    {"nl_NL", "Nederlands"},
    {"pl_PL", "Polski"},
    {"pt_BR", "Português (Brasil)"},
    {"pt_PT", "Português (Portugal)"},
    {"ru_RU", "Русский"},
    {"sk_SK", "Slovenčina"},
    {"sv_SE", "Svenska"},
    {"ta_IN", "தமிழ்"},
    {"tr_TR", "Türkçe"},
    {"uk_UA", "Українська"},
    {"vi_VN", "Tiếng Việt"},
    {"zh_CN", "简体中文"},
    {"zh_TW", "繁體中文"},
};
} // namespace

QStringList DesktopPreferences::languageNames()
{
    QStringList names{tr("System default")};
    for (const auto& language : languages)
        if (*language.code) names.append(QString::fromUtf8(language.name));
    return names;
}

QString DesktopPreferences::languageCode(int index)
{
    if (index < 0 || static_cast<std::size_t>(index) >= std::size(languages)) return {};
    return QString::fromLatin1(languages[index].code);
}

QString DesktopPreferences::matchLanguage(const QStringList& locales)
{
    for (const auto& locale : locales) {
        const auto requested = QLocale(locale);
        // A script tag can override the territory (e.g. zh-Hans-HK).
        if (requested.language() == QLocale::Chinese)
            return requested.script() == QLocale::TraditionalHanScript ? QStringLiteral("zh_TW")
                                                                       : QStringLiteral("zh_CN");
        QString fallback;
        for (const auto& language : languages) {
            if (!*language.code) continue;
            const auto code = QString::fromLatin1(language.code);
            const auto supported = QLocale(code);
            if (supported.language() != requested.language()) continue;
            if (requested.territory() == supported.territory()) return code;
            if (fallback.isEmpty() || code == QStringLiteral("pt_PT")) fallback = code;
        }
        if (!fallback.isEmpty()) return fallback;
    }
    return QStringLiteral("en");
}

// Qt 6 qtranslator.cpp (do_load) follows dependency records even for an
// in-memory QM. Do not let an external catalog load additional files on startup.
static bool standaloneCatalog(QByteArrayView bytes)
{
    constexpr qsizetype magicLength = 16;
    constexpr unsigned char dependencies = 0x96;
    qsizetype pos = magicLength;
    while (pos < bytes.size()) {
        if (bytes.size() - pos < 5 || static_cast<unsigned char>(bytes[pos]) == dependencies) return false;
        const auto size = qFromBigEndian<quint32>(bytes.data() + pos + 1);
        pos += 5;
        if (size > bytes.size() - pos) return false;
        pos += size;
    }
    return true;
}

std::unique_ptr<TranslationPreview> TranslationPreview::read(const QString& path, const QByteArray& expectedHash)
{
    constexpr qint64 limit = 16 * 1024 * 1024;
    QFile file(path);
    const QFileInfo info(file);
    if (!path.endsWith(".qm", Qt::CaseInsensitive) || (!expectedHash.isEmpty() && info.isSymLink()) || !info.isFile() ||
        !file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > limit) return {};
    auto preview = std::make_unique<TranslationPreview>();
    preview->data = file.read(limit + 1);
    if (preview->data.size() > limit || preview->data.size() != file.size() || !standaloneCatalog(preview->data) ||
        (!expectedHash.isEmpty() && QCryptographicHash::hash(preview->data, QCryptographicHash::Sha256).toHex() != expectedHash) ||
        !preview->translator.load(reinterpret_cast<const uchar*>(preview->data.constData()),
                                  static_cast<int>(preview->data.size())) || preview->translator.isEmpty()) return {};
    // A partial catalog is useful, but a Qt library or unrelated app catalog is not.
    static constexpr struct { const char* context; const char* source; } messages[] = {
#include "translation_keys.inc"
    };
    if (std::ranges::none_of(messages, [&](const auto& entry) {
            return !preview->translator.translate(entry.context, entry.source).isEmpty();
        })) return {};
    preview->name = info.fileName();
    return preview;
}

QString DesktopPreferences::translationPath() const
{
    if (!iniFile_.isEmpty()) return iniFile_ + QStringLiteral(".translation.qm");
    const auto root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root.isEmpty() ? QString{} : QDir(root).filePath(QStringLiteral("translation.qm"));
}

void DesktopPreferences::restoreTranslation(const QString& metadata)
{
    if (metadata.isEmpty()) return;
    // Never follow a saved user path (removable drive, network share, changed file).
    // Only the local bytes explicitly approved in the preview may be loaded.
    if (metadata.size() > 64 && metadata.size() <= 64 + 1024) {
        preview_ = TranslationPreview::read(translationPath(), metadata.left(64).toLatin1());
        if (preview_) {
            savedTranslation_ = preview_->name = metadata.mid(64);
            kept_ = true;
            return;
        }
    }
    translationError_ = true;
    openSettings(iniFile_)->remove(QStringLiteral("desktop/translationCopy"));
}

bool DesktopPreferences::keepTranslation(bool keep)
{
    const auto persist = [&] {
        if (keep && !preview_) return false;
        if (keep == kept_ && (keep || savedTranslation_.isEmpty())) return true;
        const auto key = QStringLiteral("desktop/translationCopy");
        const auto path = translationPath();
        auto settings = openSettings(iniFile_);
        if (path.isEmpty() || !settings->isWritable()) return false;
        if (keep) {
            const QFileInfo target(path);
            if (target.isSymLink() || !QDir{}.mkpath(target.absolutePath())) return false;
            QSaveFile copy(path);
            if (!copy.open(QIODevice::WriteOnly) || copy.write(preview_->data) != preview_->data.size() ||
                !copy.commit()) return false;
            const auto digest = QCryptographicHash::hash(preview_->data, QCryptographicHash::Sha256).toHex();
            settings->setValue(key, QString::fromLatin1(digest) + preview_->name);
        } else {
            settings->remove(key);
        }
        settings->sync();
        if (settings->status() != QSettings::NoError) return false;
        savedTranslation_ = keep ? preview_->name : QString{};
        kept_ = keep;
        if (!keep && QFileInfo::exists(path) && !QFile::remove(path)) return false;
        return true;
    };
    translationError_ = !persist();
    emit translationStorageChanged();
    return !translationError_;
}

void DesktopPreferences::clearTranslation()
{
    if (!keepTranslation(false)) return;
    if (preview_) setPreview(nullptr);
}

bool DesktopPreferences::loadTranslation(const QUrl& file)
{
    if (!file.isLocalFile()) return false;
    auto next = TranslationPreview::read(file.toLocalFile());
    if (!next) return false;
    setPreview(std::move(next));
    return true;
}

void DesktopPreferences::setPreview(std::unique_ptr<TranslationPreview> next)
{
    if (preview_) QCoreApplication::removeTranslator(&preview_->translator);
    preview_ = std::move(next);
    kept_ = false;
    translationError_ = false;
    emit translationStorageChanged();
    emit languageChanged();
}

void DesktopPreferences::setLanguageIndex(int value)
{
    if (value < 0 || static_cast<std::size_t>(value) >= std::size(languages)) return;
    if (value == languageIndex_) { clearTranslation(); return; }
    if (!keepTranslation(false)) return;
    if (preview_) {
        QCoreApplication::removeTranslator(&preview_->translator);
        preview_.reset();
    }
    languageIndex_ = value;
    diagnostics_.language(value);
    save(QStringLiteral("desktop/language"), languageCode(value));
    emit languageChanged();
}

void DesktopPreferences::setAppearance(int appearance)
{
    if (appearance < 0 || appearance > 2 || appearance == appearance_) {
        return;
    }
    appearance_ = appearance;
    save(QStringLiteral("desktop/appearance"), appearance_);
    emit appearanceChanged();
}

void DesktopPreferences::setZoomPercent(int percent)
{
    const auto bounded = std::clamp(percent, minimumZoom(), maximumZoom());
    if (bounded == zoomPercent_) {
        return;
    }
    zoomPercent_ = bounded;
    save(QStringLiteral("desktop/zoom"), zoomPercent_);
    emit zoomChanged();
}

void DesktopPreferences::adjustZoom(int delta)
{
    setZoomPercent(zoomPercent_ + std::clamp(delta, -100, 100));
}

void DesktopPreferences::setCopyNotifications(bool enabled)
{
    if (copyNotifications_ == enabled) return;
    copyNotifications_ = enabled;
    save(QStringLiteral("desktop/copyNotifications"), enabled);
    emit copyNotificationsChanged();
}

void DesktopPreferences::setTransferNotifications(bool enabled)
{
    if (transferNotifications_ == enabled) return;
    transferNotifications_ = enabled;
    save(QStringLiteral("desktop/transferNotifications"), enabled);
    emit transferNotificationsChanged();
}

void DesktopPreferences::setWindowMaximized(bool maximized)
{
    if (windowMaximized_ == maximized) return;
    windowMaximized_ = maximized;
    save(QStringLiteral("desktop/maximized"), maximized);
}

void DesktopPreferences::setTrayEnabled(bool enabled)
{
    if (enabled == trayEnabled_) {
        return;
    }
    trayEnabled_ = enabled;
    save(QStringLiteral("desktop/tray"), enabled);
    emit trayEnabledChanged(enabled);
}

void DesktopPreferences::setTrayAvailable(bool available)
{
    if (available == trayAvailable_) {
        return;
    }
    trayAvailable_ = available;
    emit trayAvailableChanged();
}

void DesktopPreferences::save(QString key, QVariant value)
{
    storage_.start(QRunnable::create([file = iniFile_, key = std::move(key), value = std::move(value)] {
        const auto settings = openSettings(file);
        settings->setValue(key, value);
        settings->sync();
    }));
}

} // namespace mb2::desktop
