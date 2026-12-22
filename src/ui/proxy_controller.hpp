#pragma once

#include "core/cancellation.hpp"
#include "proxy_sources.hpp"
#include "proxy_test_file.hpp"
#include "proxy_test_trace.hpp"
#include <QVariantList>
#include <QPointer>
#include "mega/mega_service.hpp"
#include "smartproxy/proxy_catalog.hpp"

#include <QAbstractListModel>
#include <QSortFilterProxyModel>
#include <QLockFile>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#include <filesystem>
#include <functional>
#include <memory>
#include <vector>
#include <string_view>

namespace mb2::desktop {

smartproxy::RouteOutcome probeMega(const smartproxy::ProxyEndpoint&, std::string_view user,
                                   std::string_view password, int seconds, core::StopToken, QString& reason, const ProxyTestFile* file = nullptr,
                                   ProxyTestTrace* trace = nullptr);

class ProxyController final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel* displayList READ displayList CONSTANT)
    Q_PROPERTY(QString sources READ sources NOTIFY busyChanged)
    Q_PROPERTY(int interval READ interval NOTIFY busyChanged)
    Q_PROPERTY(int timeout READ timeout NOTIFY busyChanged)
    Q_PROPERTY(int cooldown READ cooldown NOTIFY busyChanged)
    Q_PROPERTY(bool randomOrder READ randomOrder NOTIFY busyChanged)
    Q_PROPERTY(bool rotateAfterSuccess READ rotateAfterSuccess NOTIFY busyChanged)
    Q_PROPERTY(bool directFirst READ directFirst NOTIFY busyChanged)
    Q_PROPERTY(bool requiredByDefault READ requiredByDefault NOTIFY busyChanged)
    Q_PROPERTY(bool refreshOnStartup READ refreshOnStartup NOTIFY busyChanged)
    Q_PROPERTY(bool blockFailedTests READ blockFailedTests NOTIFY busyChanged)
    Q_PROPERTY(bool testBlocked READ testBlocked NOTIFY busyChanged)
    Q_PROPERTY(int testConcurrency READ testConcurrency NOTIFY busyChanged)
    Q_PROPERTY(int totalBlocked READ totalBlocked NOTIFY statisticsChanged)
    Q_PROPERTY(int blockedCount READ blockedCount NOTIFY statisticsChanged)
    Q_PROPERTY(int testPassed READ testPassed NOTIFY testProgress)
    Q_PROPERTY(int testingNumber READ testingNumber NOTIFY busyChanged)
    Q_PROPERTY(bool testing READ testing NOTIFY busyChanged)
    Q_PROPERTY(bool cancellingTest READ cancellingTest NOTIFY busyChanged)
    Q_PROPERTY(QString testSummary READ testSummary NOTIFY testProgress)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool canEdit READ canEdit NOTIFY busyChanged)
    Q_PROPERTY(bool canExport READ canExport NOTIFY busyChanged)
    Q_PROPERTY(bool canReload READ canReload NOTIFY busyChanged)
    Q_PROPERTY(bool routingSupported READ routingSupported CONSTANT)
    Q_PROPERTY(bool routingAvailable READ routingAvailable NOTIFY busyChanged)
    Q_PROPERTY(int routedCount READ routedCount NOTIFY busyChanged)
    Q_PROPERTY(int verifiedCount READ verifiedCount NOTIFY statisticsChanged)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)

public:
    using CatalogSnapshot = std::shared_ptr<const std::vector<smartproxy::CatalogEntry>>;

    explicit ProxyController(QObject* parent = nullptr);
    explicit ProxyController(std::filesystem::path catalogPath, QObject* parent = nullptr);
    ~ProxyController() override;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
    [[nodiscard]] bool catalogBusy() const noexcept { return busy_; }
    [[nodiscard]] bool busy() const noexcept { return catalogBusy() || testing(); }
    bool testing() const noexcept { return preparingTest_ || cleaningTest_ || pendingTests_ > 0; }
    void retranslate();
    QString testSummary() const;
    int testConcurrency() const { return options_.testConcurrency; }
    int testPassed() const { return preparingTest_ ? 0 : passed_; }
    int totalBlocked() const { return totalBlocked_; }
    int blockedCount() const { return blockedCount_; }
    bool refreshOnStartup() const { return options_.refreshOnStartup; }
    bool blockFailedTests() const { return options_.blockFailedTests; }
    bool testBlocked() const { return options_.testBlocked; }
    Q_INVOKABLE bool setBlockFailedTests(bool enabled) { return saveSwitch(&ProxySources::blockFailedTests, enabled); }
    Q_INVOKABLE bool setTestBlocked(bool enabled) { return saveSwitch(&ProxySources::testBlocked, enabled); }
    int testingNumber() const { return testing() ? targetRow_ + 1 : 0; }
    Q_INVOKABLE void testProxy(const QString& address, QObject* book = nullptr, const QVariantList& sessions = {});
    Q_INVOKABLE void testList(int concurrency = 20, QObject* book = nullptr, const QVariantList& sessions = {});
    bool cancellingTest() const noexcept { return testing() && testStop_.stop_requested(); }
    Q_INVOKABLE void cancelTest() {
        if (testing() && testStop_.request_stop()) emit busyChanged();
    }
    // A transfer owns its immutable snapshot. Only a catalog operation or
    // shutdown prevents publishing a replacement for future attempts.
    [[nodiscard]] bool canReload() const noexcept { return !busy() && !closing_; }
    [[nodiscard]] bool canEdit() const noexcept { return lock_ && canReload(); }
    [[nodiscard]] bool routingSupported() const noexcept;
    [[nodiscard]] bool routingAvailable() const;
    [[nodiscard]] auto coolingUntil() const noexcept { return coolingUntil_; }
    [[nodiscard]] QString message() const { return message_; }

    [[nodiscard]] QString sources() const;
    [[nodiscard]] int interval() const { return options_.refreshMinutes; }
    [[nodiscard]] int timeout() const { return options_.connectSeconds; }
    [[nodiscard]] int cooldown() const { return options_.cooldownSeconds; }
    [[nodiscard]] bool randomOrder() const { return options_.random; }
    [[nodiscard]] bool rotateAfterSuccess() const { return options_.rotateAfterSuccess; }
    [[nodiscard]] bool requiredByDefault() const { return options_.required; }
    [[nodiscard]] mega_service::SmartProxyOptions routeOptions() const {
        mega_service::SmartProxyOptions options{timeout(), cooldown(), randomOrder()};
        options.rotateAfterSuccess = rotateAfterSuccess();
        return options;
    }
    [[nodiscard]] bool directFirst() const { return options_.directFirst; }
    Q_INVOKABLE bool setDirectFirst(bool enabled);
    Q_INVOKABLE bool setRequiredByDefault(bool enabled);
    Q_INVOKABLE bool saveAdvanced(int minutes, int seconds, int blockSeconds, bool randomize, bool rotate);
    Q_INVOKABLE bool saveSources(const QString& text, bool replace, bool startup, const QString& scheme = QStringLiteral("auto"));
    Q_INVOKABLE bool addAddresses(const QString& text, const QString& scheme, const QString& user,
                                  const QString& password, int port);
    void configure(const QString& text, int minutes, int seconds, int blockSeconds,
                               bool randomize, bool required, bool rotate = false, bool append = false, std::optional<bool> startup = {}, QString pasteScheme = {});
    bool restoreSettings(ProxySources options);
    bool restoreDefaults();
    bool saveSwitch(bool ProxySources::*field, bool enabled);
    Q_INVOKABLE void refresh(bool foreground = false);
    Q_INVOKABLE void importFile(const QUrl& localFile);
    Q_INVOKABLE void reload();
    QAbstractItemModel* displayList() { return &display_; }
    Q_INVOKABLE void removeDisplayed(int row);
    Q_INVOKABLE void unblockAll();
    Q_INVOKABLE void unblockDisplayed(int row, const QString& address);
    Q_INVOKABLE void resetRanking();
    Q_INVOKABLE void removeAll();
    Q_INVOKABLE void remove(int row);
    Q_INVOKABLE void requestShutdown();

    [[nodiscard]] CatalogSnapshot beginRoutedDownload();
    void endRoutedDownload();
    int routedCount() const { return routesInUse_; }
    int verifiedCount() const { return verifiedCount_; }
    [[nodiscard]] bool canExport() const noexcept { return !busy_ && !closing_; }
    QByteArray testSnapshot() const;
    Q_INVOKABLE void exportAll(const QUrl& file);
    Q_INVOKABLE void exportWorking(const QUrl& file);

signals:
    void testProgress();
    void testAccountRequired(int concurrency, const QString& address);
    void testStarted(int count, int concurrency, int seconds);
    void testEvent(const ProxyTestTrace& trace);
    void busyChanged();
    void messageChanged();
    void statisticsChanged();
    void cooldownChanged();

private:
    enum class ExportScope { all, working };
    void exportList(const QUrl& file, ExportScope scope);
    struct Snapshot {
        std::shared_ptr<QLockFile> lock;
        std::vector<smartproxy::CatalogEntry> entries;
        QString message;
        ProxySources options{};
    };

    void schedule(std::function<Snapshot(core::StopToken)> task, QString errorMessage, bool foreground = false);
    void setMessage(QString message);

    std::filesystem::path path_;
    std::shared_ptr<QLockFile> lock_;
    CatalogSnapshot entries_;
    QString message_;
    ProxySources options_;
    QTimer autoRefresh_;
    bool busy_ = false;
    bool closing_ = false;
    void refreshStatistics(bool resetting = false);
    std::vector<smartproxy::RouteStatistics::Sample> samples_;
    std::vector<int> scores_;
    QSortFilterProxyModel display_;
    void saveRanking();
    void saveTestResults();
    QTimer rankingTimer_;
    QTimer metricsTimer_;
    QTimer wakeMetrics_;
    smartproxy::RoutePolicy::TimePoint coolingUntil_ = smartproxy::RoutePolicy::TimePoint::min();
    int verifiedCount_ = 0;
    int routesInUse_ = 0;
    core::StopSource stop_;
    void startNextTest();
    void beginProbes();
    void prepareTestFile(QObject* book, const QVariantList& sessions, int target = -1);
    bool preparingTest_ = false, cleaningTest_ = false;
    core::StopSource releaseFile_;
    std::optional<ProxyTestFile> testFile_;
    enum class Notice { none, noAccount, noFile, verifiedFile };
    Notice probeNotice_ = Notice::none;
    core::StopSource testStop_;
    QThreadPool probes_;
    QTimer testRefresh_;
    int totalBlocked_ = 0;
    int blockedCount_ = 0;
    int targetRow_ = -1, testEnd_ = 0;
    int nextTest_ = 0, pendingTests_ = 0, passed_ = 0, failed_ = 0, skipped_ = 0;
    enum class ProbeState { untested, passed, failed, skipped };
    struct ProbeResult {
        ProbeState state = ProbeState::untested;
        QString label;
        qint64 checkedAt = 0;
        void skip() {
            state = ProbeState::skipped;
            label = QStringLiteral("—");
        }
    };
    std::vector<ProbeResult> results_;
    QThreadPool storage_;
};

} // namespace mb2::desktop
