#pragma once

#include "core/bandwidth.hpp"
#include "profile_archive.hpp"
#include "diagnostic_log.hpp"
#include "dlc_importer.hpp"
#include "automation.hpp"
#include "account_web.hpp"
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QVariant>
#include <QUrl>
#include <QTranslator>
#include <memory>

namespace mb2::desktop {

// QTranslator borrows its buffer. Keep the data alive through translator destruction.
struct TranslationPreview {
    QByteArray data;
    QTranslator translator;
    QString name;
    static std::unique_ptr<TranslationPreview> read(const QString& path);
};

class DesktopPreferences final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject* accountWeb READ accountWeb CONSTANT)
    Q_PROPERTY(QObject* automation READ automation CONSTANT)
    Q_PROPERTY(QObject* dlc READ dlc CONSTANT)
    Q_PROPERTY(QObject* diagnostics READ diagnostics CONSTANT)
    Q_PROPERTY(QStringList mailProviderNames READ mailProviderNames CONSTANT)
    Q_PROPERTY(int mailProviderIndex READ mailProviderIndex WRITE setMailProviderIndex NOTIFY mailProviderChanged)
    Q_PROPERTY(QStringList languageNames READ languageNames NOTIFY languageChanged)
    Q_PROPERTY(QString translationFile READ translationFile NOTIFY languageChanged)
    Q_PROPERTY(int languageIndex READ languageIndex WRITE setLanguageIndex NOTIFY languageChanged)
    Q_PROPERTY(int downloadLimit READ downloadLimit WRITE setDownloadLimit NOTIFY limitsChanged)
    Q_PROPERTY(bool recoverDownloads READ recoverDownloads WRITE setRecoverDownloads NOTIFY limitsChanged)
    Q_PROPERTY(int downloadIdleMinutes READ downloadIdleMinutes WRITE setDownloadIdleMinutes NOTIFY limitsChanged)
    Q_PROPERTY(bool recoverUploads READ recoverUploads WRITE setRecoverUploads NOTIFY limitsChanged)
    Q_PROPERTY(int slowUploadKiB READ slowUploadKiB WRITE setSlowUploadKiB NOTIFY limitsChanged)
    Q_PROPERTY(int uploadLimit READ uploadLimit WRITE setUploadLimit NOTIFY limitsChanged)
    Q_PROPERTY(int parallelDownloads READ parallelDownloads WRITE setParallelDownloads NOTIFY limitsChanged)
    Q_PROPERTY(int splitFolderMiB READ splitFolderMiB WRITE setSplitFolderMiB NOTIFY limitsChanged)
    Q_PROPERTY(int parallelUploads READ parallelUploads WRITE setParallelUploads NOTIFY limitsChanged)
    Q_PROPERTY(QString downloadAccount READ downloadAccount WRITE setDownloadAccount NOTIFY downloadAccountChanged)
    Q_PROPERTY(int downloadSlots READ downloadSlots WRITE setDownloadSlots NOTIFY limitsChanged)
    Q_PROPERTY(int uploadSlots READ uploadSlots WRITE setUploadSlots NOTIFY limitsChanged)
    Q_PROPERTY(int globalUploadSlots READ globalUploadSlots WRITE setGlobalUploadSlots NOTIFY limitsChanged)
    Q_PROPERTY(int slotMaximum READ slotMaximum CONSTANT)
    Q_PROPERTY(int proxySlotLimit READ proxySlotLimit WRITE setProxySlotLimit NOTIFY limitsChanged)
    Q_PROPERTY(int globalDownloadSlots READ globalDownloadSlots WRITE setGlobalDownloadSlots NOTIFY limitsChanged)
    Q_PROPERTY(QUrl destination READ destination NOTIFY destinationChanged)
    Q_PROPERTY(QString temporaryFolderText READ temporaryFolderText NOTIFY temporaryFolderChanged)
    Q_PROPERTY(QUrl temporaryFolderUrl READ temporaryFolderUrl NOTIFY temporaryFolderChanged)
    Q_PROPERTY(QString destinationText READ destinationText NOTIFY destinationChanged)
    Q_PROPERTY(int appearance READ appearance WRITE setAppearance NOTIFY appearanceChanged)
    Q_PROPERTY(int zoomPercent READ zoomPercent WRITE setZoomPercent NOTIFY zoomChanged)
    Q_PROPERTY(int minimumZoom READ minimumZoom CONSTANT)
    Q_PROPERTY(int maximumZoom READ maximumZoom CONSTANT)
    Q_PROPERTY(bool copyNotifications READ copyNotifications WRITE setCopyNotifications NOTIFY copyNotificationsChanged)
    Q_PROPERTY(bool transferNotifications READ transferNotifications WRITE setTransferNotifications NOTIFY transferNotificationsChanged)
    Q_PROPERTY(bool trayEnabled READ trayEnabled WRITE setTrayEnabled NOTIFY trayEnabledChanged)
    Q_PROPERTY(bool uploadPreviews READ uploadPreviews WRITE setUploadPreviews NOTIFY uploadPreviewsChanged)
    Q_PROPERTY(bool reloadFolders READ reloadFolders WRITE setReloadFolders NOTIFY reloadFoldersChanged)
    Q_PROPERTY(bool autoFolders READ autoFolders WRITE setAutoFolders NOTIFY autoFoldersChanged)
    Q_PROPERTY(bool autoMerge READ autoMerge WRITE setAutoMerge NOTIFY autoMergeChanged)
    Q_PROPERTY(bool deleteJoinedParts READ deleteJoinedParts WRITE setDeleteJoinedParts NOTIFY deleteJoinedPartsChanged)
    Q_PROPERTY(bool freezeDownloads READ freezeDownloads WRITE setFreezeDownloads NOTIFY freezeDownloadsChanged)
    Q_PROPERTY(bool keepFinishedDownloads READ keepFinishedDownloads WRITE setKeepFinishedDownloads NOTIFY keepFinishedDownloadsChanged)
    Q_PROPERTY(int directRecheckMinutes READ directRecheckMinutes WRITE setDirectRecheckMinutes NOTIFY directRecheckMinutesChanged)
    Q_PROPERTY(bool autoProxySlots READ autoProxySlots WRITE setAutoProxySlots NOTIFY autoProxySlotsChanged)
    Q_PROPERTY(bool freezeUploads READ freezeUploads WRITE setFreezeUploads NOTIFY freezeUploadsChanged)
    Q_PROPERTY(bool keepFinishedUploads READ keepFinishedUploads WRITE setKeepFinishedUploads NOTIFY keepFinishedUploadsChanged)
    Q_PROPERTY(bool uploadPublicLinks READ uploadPublicLinks WRITE setUploadPublicLinks NOTIFY uploadPublicLinksChanged)
    Q_PROPERTY(bool exitAfterTransfers READ exitAfterTransfers WRITE setExitAfterTransfers NOTIFY exitAfterTransfersChanged)
    Q_PROPERTY(bool keepCrypterParts READ keepCrypterParts WRITE setKeepCrypterParts NOTIFY keepCrypterPartsChanged)
    Q_PROPERTY(bool uploadMetadata READ uploadMetadata WRITE setUploadMetadata NOTIFY uploadMetadataChanged)
    Q_PROPERTY(bool verifySplitParts READ verifySplitParts WRITE setVerifySplitParts NOTIFY verifySplitPartsChanged)
    Q_PROPERTY(bool watchEnabled READ watchEnabled WRITE setWatchEnabled NOTIFY watchChanged)
    Q_PROPERTY(int watchInterval READ watchInterval WRITE setWatchInterval NOTIFY watchChanged)
    Q_PROPERTY(QString watchPath READ watchPath NOTIFY watchChanged)
    Q_PROPERTY(QUrl watchUrl READ watchUrl NOTIFY watchChanged)
    Q_PROPERTY(QString watchError READ watchError NOTIFY watchErrorChanged)
    Q_PROPERTY(bool trustRecoveryGroup READ trustRecoveryGroup WRITE setTrustRecoveryGroup NOTIFY trustRecoveryGroupChanged)
    Q_PROPERTY(QString workLabel READ workLabel NOTIFY workChanged)
    Q_PROPERTY(bool clipboardEnabled READ clipboardEnabled WRITE setClipboardEnabled NOTIFY clipboardEnabledChanged)
    Q_PROPERTY(int detectedCount READ detectedCount NOTIFY detectedChanged)
    Q_PROPERTY(bool trayAvailable READ trayAvailable NOTIFY trayAvailableChanged)

public:
    explicit DesktopPreferences(QObject* parent = nullptr);
    explicit DesktopPreferences(QString iniFile, QObject* parent = nullptr);
    ~DesktopPreferences() override;
    Q_INVOKABLE bool requestProfileReset(bool all, const QString& confirmation) {
        if (automation_.pending() || !archive_.file.isEmpty() || confirmation != QStringLiteral("MegaBasterd2") || resetScope_) return false;
        resetScope_ = all ? 2 : 1;
        return true;
    }
    int resetScope() const { return resetScope_; }
    AccountWeb* accountWeb() { return &accountWeb_; }
    Automation* automation() { return &automation_; }
    DlcImporter* dlc() { return &dlc_; }
    DiagnosticLog* diagnostics() { return &diagnostics_; }

    [[nodiscard]] int appearance() const noexcept { return appearance_; }
    [[nodiscard]] int zoomPercent() const noexcept { return zoomPercent_; }
    [[nodiscard]] int minimumZoom() const noexcept { return 80; }
    [[nodiscard]] int maximumZoom() const noexcept { return 150; }
    [[nodiscard]] bool copyNotifications() const noexcept { return copyNotifications_; }
    [[nodiscard]] bool transferNotifications() const noexcept { return transferNotifications_; }
    [[nodiscard]] bool trayEnabled() const noexcept { return trayEnabled_; }
    [[nodiscard]] bool trayAvailable() const noexcept { return trayAvailable_; }

    QStringList mailProviderNames() const;
    int mailProviderIndex() const { return mailProviderIndex_; }
    QString mailProviderId() const;
    void setMailProviderIndex(int index);
    bool uploadPreviews() const { return uploadPreviews_; }
    bool reloadFolders() const { return reloadFolders_; }
    bool autoFolders() const { return autoFolders_; }
    bool autoMerge() const { return autoMerge_; }
    bool deleteJoinedParts() const { return deleteJoinedParts_; }
    bool freezeDownloads() const { return freezeDownloads_; }
    bool keepFinishedDownloads() const { return keepFinishedDownloads_; }
    static constexpr int defaultRecheckMinutes = 60;
    int directRecheckMinutes() const { return directRecheckMinutes_; }
    bool autoProxySlots() const { return autoProxySlots_; }
    bool freezeUploads() const { return freezeUploads_; }
    bool keepFinishedUploads() const { return keepFinishedUploads_; }
    bool uploadPublicLinks() const { return uploadPublicLinks_; }
    bool exitAfterTransfers() const { return exitAfterTransfers_; }
    bool keepCrypterParts() const { return keepCrypterParts_; }
    bool uploadMetadata() const { return uploadMetadata_; }
    bool verifySplitParts() const { return verifySplitParts_; }
    void setUploadPreviews(bool enabled);
    void setReloadFolders(bool enabled);
    void setAutoFolders(bool enabled);
    void setAutoMerge(bool enabled);
    void setDeleteJoinedParts(bool enabled);
    void setFreezeDownloads(bool enabled);
    void setKeepFinishedDownloads(bool enabled);
    void setDirectRecheckMinutes(int minutes);
    void setAutoProxySlots(bool enabled);
    void setFreezeUploads(bool enabled);
    void setKeepFinishedUploads(bool enabled);
    void setUploadPublicLinks(bool enabled);
    void setExitAfterTransfers(bool enabled);
    void setKeepCrypterParts(bool enabled);
    void setUploadMetadata(bool enabled);
    void setVerifySplitParts(bool enabled);
    bool watchEnabled() const { return watchEnabled_; }
    int watchInterval() const { return watchInterval_; }
    QString watchPath() const;
    QUrl watchUrl() const { return QUrl::fromLocalFile(watchPath_); }
    QString watchError() const { return watchError_; }
    void setWatchError(QString message);
    void setWatchEnabled(bool enabled);
    void setWatchInterval(int seconds);
    static bool validWatchPath(const QString& path, const QString& destination);
    Q_INVOKABLE bool setWatchFolder(const QUrl& folder);
    bool trustRecoveryGroup() const;
    void setTrustRecoveryGroup(bool enabled);
    QString workLabel() const;
    Q_INVOKABLE void cancelWork();
    bool clipboardEnabled() const { return clipboardEnabled_; }
    int detectedCount() const { return static_cast<int>(detected_.size()); }
    void setClipboardEnabled(bool enabled);
    static QStringList extractLinks(const QString& text);
    Q_INVOKABLE QStringList linksIn(const QString& text) const { return extractLinks(text); }
    Q_INVOKABLE QString takeDetected();
    Q_INVOKABLE void restoreGeneralDefaults();
    Q_INVOKABLE bool restoreSmartProxyDefaults(QObject* proxyController);
    Q_INVOKABLE bool requestArchive(const QUrl& file, bool saving, const QString& password, QObject* proxies);
    profile::Request takeArchive() { return std::move(archive_); }
    bool exportSettings(const QUrl& target, QObject* proxyController) const;
    Q_INVOKABLE bool importSettings(const QUrl& source, QObject* proxyController);
    static QStringList languageNames();
    static QString languageCode(int index);
    static QString matchLanguage(const QStringList& locales);
    int languageIndex() const { return languageIndex_; }
    void setLanguageIndex(int index);
    QString translationFile() const { return preview_ ? preview_->name : QString{}; }
    QTranslator* previewTranslator() const { return preview_ ? &preview_->translator : nullptr; }
    void setPreview(std::unique_ptr<TranslationPreview> next);
    Q_INVOKABLE bool loadTranslation(const QUrl& file);
    Q_INVOKABLE void clearTranslation() { if (preview_) setPreview(nullptr); }
    int downloadLimit() const { return static_cast<int>(downloads_->bytesPerSecond.load() / 1024); }
    int uploadLimit() const { return static_cast<int>(uploads_->bytesPerSecond.load() / 1024); }
    core::Bandwidth downloadPool() const { return downloads_; }
    core::Bandwidth uploadPool() const { return uploads_; }
    void setDownloadLimit(int value);
    void setUploadLimit(int value);
    bool recoverDownloads() const { return recoverDownloads_; }
    int downloadIdleMinutes() const { return downloadIdleMinutes_; }
    void setRecoverDownloads(bool enabled);
    void setDownloadIdleMinutes(int value);
    bool recoverUploads() const { return recoverUploads_; }
    int slowUploadKiB() const { return slowUploadKiB_; }
    std::shared_ptr<const std::atomic<int>> recoveryThreshold() const { return recoveryThreshold_; }
    void setRecoverUploads(bool enabled);
    void setSlowUploadKiB(int value);
    int parallelDownloads() const noexcept { return parallelDownloads_; }
    static constexpr int defaultSplitFolderMiB = 20450;
    int splitFolderMiB() const noexcept { return splitFolderMiB_; }
    void setSplitFolderMiB(int value);
    int parallelUploads() const noexcept { return parallelUploads_; }
    void setParallelDownloads(int value);
    void setParallelUploads(int value);
    QString downloadAccount() const { return downloadAccount_; }
    void setDownloadAccount(QString value);
    int downloadSlots() const noexcept { return downloadSlots_; }
    void setDownloadSlots(int value);
    int uploadSlots() const noexcept { return uploadSlots_; }
    void setUploadSlots(int value);
    int globalUploadSlots() const noexcept { return globalUploadSlots_; }
    void setGlobalUploadSlots(int value);
    int slotMaximum() const noexcept { return core::SlotBudget::maximum; }
    int proxySlotLimit() const noexcept { return proxySlotLimit_; }
    void setProxySlotLimit(int value);
    int globalDownloadSlots() const noexcept { return globalDownloadSlots_; }
    void setGlobalDownloadSlots(int value);
    QUrl destination() const { return QUrl::fromLocalFile(destination_); }
    QString destinationText() const;
    const QString& temporaryFolder() const { return temporaryFolder_; }
    QString temporaryFolderText() const;
    QUrl temporaryFolderUrl() const { return QUrl::fromLocalFile(temporaryFolder_); }
    Q_INVOKABLE bool setTemporaryFolder(const QUrl& folder);
    Q_INVOKABLE void resetTemporaryFolder();
    Q_INVOKABLE bool setDestination(const QUrl& folder);
    void setAppearance(int appearance);
    void setZoomPercent(int percent);
    void setCopyNotifications(bool enabled);
    void setTransferNotifications(bool enabled);
    [[nodiscard]] bool windowMaximized() const noexcept { return windowMaximized_; }
    void setWindowMaximized(bool maximized);
    void setTrayEnabled(bool enabled);
    Q_INVOKABLE void copySelection(const QString& text);
    void setTrayAvailable(bool available);
    Q_INVOKABLE void adjustZoom(int delta);

signals:
    void mailProviderChanged();
    void languageChanged();
    void uploadPreviewsChanged();
    void reloadFoldersChanged();
    void autoFoldersChanged();
    void autoMergeChanged();
    void deleteJoinedPartsChanged();
    void freezeDownloadsChanged();
    void keepFinishedDownloadsChanged();
    void directRecheckMinutesChanged();
    void autoProxySlotsChanged();
    void freezeUploadsChanged();
    void keepFinishedUploadsChanged();
    void uploadPublicLinksChanged();
    void exitAfterTransfersChanged();
    void keepCrypterPartsChanged();
    void uploadMetadataChanged();
    void verifySplitPartsChanged();
    void watchChanged();
    void watchErrorChanged();
    void trustRecoveryGroupChanged();
    void clipboardEnabledChanged();
    void detectedChanged();
    void downloadAccountChanged();
    void limitsChanged();
    void destinationChanged();
    void temporaryFolderChanged();
    void appearanceChanged();
    void zoomChanged();
    void copyNotificationsChanged();
    void transferNotificationsChanged();
    void trayEnabledChanged(bool enabled);
    void workChanged();
    void copied(const QString& feedback);
    void trayAvailableChanged();

private:
    void watchClipboard();
    QStringList detected_;
    QMetaObject::Connection clipboardConnection_;
    bool recoverDownloads_ = true;
    int downloadIdleMinutes_ = 10;
    bool recoverUploads_ = false;
    int slowUploadKiB_ = 0;
    std::shared_ptr<std::atomic<int>> recoveryThreshold_ = std::make_shared<std::atomic<int>>(0);
    bool uploadPreviews_ = true;
    bool reloadFolders_ = false;
    bool autoFolders_ = false;
    bool autoMerge_ = true;
    bool deleteJoinedParts_ = true;
    bool freezeDownloads_ = false;
    bool keepFinishedDownloads_ = false;
    int directRecheckMinutes_ = defaultRecheckMinutes;
    bool autoProxySlots_ = true;
    bool freezeUploads_ = false;
    bool keepFinishedUploads_ = false;
    bool uploadPublicLinks_ = true;
    bool exitAfterTransfers_ = false;
    bool keepCrypterParts_ = true;
    bool uploadMetadata_ = false;
    bool verifySplitParts_ = true;
    bool watchEnabled_ = false;
    int watchInterval_ = 30;
    QString watchPath_, watchError_;
    bool clipboardEnabled_ = false;
    void save(QString key, QVariant value);

    DiagnosticLog diagnostics_;
    DlcImporter dlc_;
    const QString iniFile_;
    Automation automation_;
    AccountWeb accountWeb_;
    profile::Request archive_;
    int resetScope_ = 0;
    QThreadPool storage_;
    core::Bandwidth downloads_ = std::make_shared<core::BandwidthPool>();
    core::Bandwidth uploads_ = std::make_shared<core::BandwidthPool>();
    int mailProviderIndex_ = 0;
    int parallelDownloads_ = 3;
    int splitFolderMiB_ = defaultSplitFolderMiB;
    int parallelUploads_ = 3;
    QString downloadAccount_;
    int downloadSlots_ = 6;
    int uploadSlots_ = 6;
    int globalUploadSlots_ = core::SlotBudget::initial;
    int proxySlotLimit_ = core::SlotBudget::proxyInitial;
    int globalDownloadSlots_ = core::SlotBudget::initial;
    QString destination_;
    QString temporaryFolder_;
    std::unique_ptr<TranslationPreview> preview_;
    int languageIndex_ = 0;
    int appearance_ = 0;
    int zoomPercent_ = 100;
    bool copyNotifications_ = true;
    bool transferNotifications_ = true;
    bool windowMaximized_ = false;
    bool trayEnabled_ = true;
    bool trayAvailable_ = false;
};

} // namespace mb2::desktop
