#include "mega/sdk_account_proxy.hpp"
#include "streaming.hpp"
#include "profile_archive.hpp"
#include <QStandardPaths>
#include "mega/megacrypter_request.hpp"
#include <QSaveFile>
#include <QStorageInfo>
#include "../../tests/desktop/dlc_import.hpp"
#include "../../tests/desktop/automation.hpp"
#ifdef Q_OS_WIN
#include "../../tests/desktop/beta27_profile.hpp"
#endif
#include "mega/upload_allocation.hpp"
#include "mega/upload_tree.hpp"
#include "mega/mc_checkpoint.hpp"
#include "account_controller.hpp"
#include "account_book.hpp"
#include "session_check.hpp"
#include "upload_journal.hpp"
#include "upload_cleanup.hpp"
#include "video_metadata.hpp"
#include "upload_previews.hpp"
#include <QImage>
#include <QProcess>
#include "persistence/sqlite_support.hpp"
#include "file_tools.hpp"
#include "desktop_preferences.hpp"
#include "desktop_instance.hpp"
#include "platform/windows_profile.hpp"
#include "desktop_tray.hpp"
#include "proxy_controller.hpp"
#include "smartproxy/proxy_credentials.hpp"
#include "public_folder_controller.hpp"
#include "watch_folder.hpp"
#include "folder_cache.hpp"
#include <QDateTime>
#include "transfer_controller.hpp"
#include "platform/credential_store.hpp"

#include <sodium.h>
#include <QEventLoop>
#include <QCryptographicHash>
#include <openssl/evp.h>
#include <QClipboard>
#include "link_clipboard.hpp"
#include <QDataStream>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFontInfo>
#include <QFontDatabase>
#include <QTextLayout>
#include <QGuiApplication>
#include <QLocale>
#include <QMimeData>
#include <QDir>
#include <QDesktopServices>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStringList>
#include <QTemporaryDir>
#include <future>
#include <thread>
#include <QTimer>
#include <QNetworkReply>
#include <QTcpServer>
#include <QTcpSocket>
#include <QSemaphore>
#include <QElapsedTimer>
#include <QThread>
#include <QTranslator>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <span>
#include <string_view>

class FolderOpenProbe final : public QObject {
    Q_OBJECT
public:
    QUrl opened;
    Q_INVOKABLE void receive(const QUrl& url) { opened = url; }
};

namespace mb2::desktop {

struct AccountTest {
    static void proxyFixture(AccountController& account, int& uploads, int& removed) {
        auto names = std::make_shared<QSet<QString>>();
        auto current = std::make_shared<QString>();
        account.probeUploadFixture_ = [&uploads, names, current](const QString& name) -> QByteArray {
            ++uploads;
            QFile file(name);
            const auto leaf = QFileInfo(name).fileName();
            if (!leaf.startsWith("smart_proxy_test_do_not_remove_") || names->contains(leaf) || !current->isEmpty() ||
                !file.open(QIODevice::ReadOnly) || file.size() != 256 || file.readAll() != ProxyTestFile::contents()) return {};
            names->insert(leaf);
            *current = leaf;
            return "https://mega.nz/file/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        };
        account.probeDeleteFixture_ = [&removed, current](const QString& name) {
            if (name != *current) return false;
            current->clear();
            ++removed;
            return true;
        };
    }
    static bool historyLookup(TransferController& queue) {
        constexpr int count = 10000;
        const auto append = [&](int first, int last) {
            queue.beginInsertRows({}, queue.rowCount(), queue.rowCount() + last - first);
            for (int i = first; i <= last; ++i) {
                auto& row = queue.rows_.emplaceBack();
                row.upload = true;
                row.state = TransferController::State::complete;
                row.resultId = std::to_string(i);
                row.uploadDestination.insert("ordinal", i);
            }
            queue.endInsertRows();
        };
        if (queue.rowCount()) return false;
        append(1, count);
        persistence::HistoryPage page;
        for (int i = count + 1; i > 0; --i)
            page.entries.push_back({std::to_string(i), {}, persistence::Direction::upload,
                                    persistence::Outcome::completed, 1, "same.bin"});
        auto& history = queue.history_;
        history.restore(std::move(page));
        const int role = history.roleNames().key("uploadDestination");
        const auto ordinal = [&](int i) {
            return history.index(count + 1 - i).data(role).toMap().value("ordinal").toInt();
        };
        QElapsedTimer timer;
        timer.start();
        for (int i = count; i > 0; --i) if (ordinal(i) != i) return false;
        std::cout << "History lookup: " << count << " destinations in " << timer.nsecsElapsed() / 1000 << " us\n";
        if (ordinal(count + 1) != 0) return false;
        append(count + 1, count + 1);
        if (ordinal(count + 1) != count + 1 || !queue.moveTransfer(count, 0) ||
            ordinal(count + 1) != count + 1 || ordinal(1) != 1) return false;
        queue.beginRemoveRows({}, 0, 1);
        queue.rows_.remove(0, 2);
        queue.endRemoveRows();
        if (ordinal(count + 1) || ordinal(1) || ordinal(2) != 2 || ordinal(count) != count) return false;
        queue.beginResetModel();
        queue.rows_.clear();
        queue.endResetModel();
        append(count, count);
        if (ordinal(2) || ordinal(count) != count) return false;
        const auto consistent = [&] {
            for (int i = 0; i < history.rowCount(); ++i)
                if (history.rowForId(history.idAt(i)) != i) return false;
            return history.rowForId("absent") == -1;
        };
        if (!consistent()) return false;
        const auto entry = [](std::string id, int t) {
            return persistence::HistoryEntry{std::move(id), std::chrono::sys_seconds{std::chrono::seconds{t}},
                persistence::Direction::upload, persistence::Outcome::completed, 1, "same.bin"};
        };
        history.add({entry("first", 3), entry("second", 3)});
        history.add({entry("end", -3), entry("begin", 1), entry("middle", -1)});
        if (!consistent() || history.idAt(0) != "second" || history.idAt(2) != "begin" ||
            history.idAt(history.rowCount() - 2) != "middle") return false;
        for (const auto* id : {"first", "end", "middle", "second", "absent"}) {
            history.remove(id);
            if (!consistent() || history.rowForId(id) != -1) return false;
        }
        history.restore({});
        return history.rowForId("begin") == -1 && history.rowCount() == 0;
    }

    static persistence::HistoryEntry publishPart(TransferController& queue, const QString& file, int ordinal,
                                                 std::chrono::seconds offset = {}) {
        const QFileInfo info(file);
        persistence::HistoryEntry entry{QString("%1").arg(ordinal, 32, 16, QLatin1Char('0')).toStdString(),
            std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) + offset,
            persistence::Direction::download, persistence::Outcome::completed, info.size(), info.fileName().toStdString()};
        entry.visibleTarget = persistence::DownloadTarget{std::filesystem::path{file.toStdU16String()}, persistence::DownloadRoute::standard};
        queue.recordHistory({entry});
        return entry;
    }

    static void setUploadRate(AccountController& owner, qint64 rate) {
        if (!owner.uploadMeter_) return;
        owner.uploadSlots_ = 6;
        owner.connectionMeter_->store(3);
        emit owner.stateChanged();
        owner.uploadMeter_->update({1048576, 4194304, rate});
        owner.refreshUploadProgress(TransferMeter::Clock::now());
    }
    static bool localRecovery(const QString& base, const QString& directory, const QString& mode) {
        if (QUrl(base).host() != QStringLiteral("127.0.0.1")) return false;
        const QDir root(directory);
        TransferController queue{std::filesystem::path{directory.toStdU16String()} / "recovery.sqlite"};
        const auto until = [](auto ready) {
            QElapsedTimer timer;
            timer.start();
            while (!ready() && timer.elapsed() < 8000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                QThread::msleep(3);
            }
            return ready();
        };
        if (!until([&] { return queue.canQueue() && !queue.busy(); })) return false;
        queue.queueLock_.reset(); // Simulate an unavailable profile without accessing the system vault.
        const auto path = root.filePath("local.bin");
        if (!queue.enqueue(base + "/!localresumeabcdefghijklmnop!abcdef12", QUrl::fromLocalFile(path), false)) return false;
        if (mode == "resume") return until([&] { return !queue.busy() && QFileInfo::exists(path); });
        if (!until([&] {
                const auto stages = root.entryList({"*.mctemp"}, QDir::Dirs | QDir::Hidden);
                return stages.size() == 1 && QFileInfo(root.filePath(stages.first() + "/download")).size() == 393216;
            })) return false;
        if (mode == "crash") std::_Exit(42);
        queue.requestShutdown();
        return until([&] { return !queue.busy(); }) && !QFileInfo::exists(path);
    }

    static bool waitLoopback(const QString& base, const QString& directory, int port, int backup) {
        if (QUrl(base).host() != QStringLiteral("127.0.0.1")) return false;
        using State = TransferController::State;
        DesktopPreferences reconnect{QDir(directory).filePath("reconnect.ini")};
        ProxyController proxies{std::filesystem::path{directory.toStdU16String()} / "routes.sqlite"};
        TransferController queue{std::filesystem::path{directory.toStdU16String()} / "queue.sqlite"};
        PublicFolderController folders;
        folders.setTransferController(queue);
        const auto until = [](auto condition) {
            QElapsedTimer clock;
            clock.start();
            while (!condition() && clock.elapsed() < 15000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                QThread::msleep(3);
            }
            return condition();
        };
        const auto reject = [&](int line) {
            std::cerr << "Loopback queue assertion at " << line << ", busy " << queue.busy()
                      << ", pending " << queue.pending_.size() << ", active " << queue.active_.size() << '\n';
            for (const auto& job : queue.pending_) {
                const auto* wait = queue.serviceWait(job.row);
                std::cerr << "Job held " << job.schedule.held << ", saving " << job.scheduleSaving
                          << ", storage " << int(job.storage) << ", retry " << int(job.route)
                          << ", suspended " << queue.suspended_ << ", dispatchable "
                          << queue.dispatchable(job, QDateTime::currentMSecsSinceEpoch()) << ", deadline "
                          << (wait ? wait->status : 0) << ", remaining "
                          << (wait ? wait->untilMs - QDateTime::currentMSecsSinceEpoch() : 0)
                          << ", timer " << queue.waitTimer_.remainingTime() << '\n';
            }
            for (const auto& entry : queue.rows_)
                std::cerr << "Row state " << static_cast<int>(entry.state) << " / " << entry.detail.toStdString() << '\n';
            return false;
        };
        if (!until([&] { return !queue.busy(); }) || !queue.queueLock_) return reject(__LINE__);
        queue.queueLock_.reset(); // Never put local fixture links in the user's credential vault.
        // Each transfer must expose its own wait, even if the other has
        // already finished. Capture state changes on the model thread.
        bool quotaWait[2]{};
        QObject observer;
        QObject::connect(&queue, &TransferController::queueChanged, &observer, [&] {
            if (queue.rowCount() != 2) return;
            for (int row = 0; row < 2; ++row) {
                if (const auto* wait = queue.serviceWait(row); wait && wait->status == 509)
                    quotaWait[row] = true;
            }
        });
        folders.addFiles({base + "/!batchAabcdefghijklmnop!abcdef12", base + "/!batchBabcdefghijklmnop!abcdef12"},
                         QUrl::fromLocalFile(directory), false);
        if (!until([&] { return !folders.busy() && !queue.busy(); }) || queue.queuedCount() != 2 ||
            !queue.serviceWait(0) || !queue.serviceWait(1) || queue.serviceWait(0)->status != 429) return reject(__LINE__);
        if (!until([&] { return !queue.busy() && !queue.queuedCount(); }) || queue.rowCount() != 2 ||
            !quotaWait[0] || !quotaWait[1] ||
            queue.rows_.at(0).state != State::complete || queue.rows_.at(1).state != State::complete ||
            queue.rows_.at(0).fileName == queue.rows_.at(1).fileName) return reject(__LINE__);

        // The real admission path must create receipts even without a vault.
        queue.suspendAll(true);
        folders.addFiles({base + "/!queueclipabcdefghijklmnop!abcdef12"}, QUrl::fromLocalFile(directory), false);
        if (!until([&] { return !folders.busy() && !queue.busy() && queue.pending_.size() == 1; })) return reject(__LINE__);
        auto& pending = queue.pending_.front();
        if (pending.resumeId.empty()) return reject(__LINE__);
        const int row = pending.row;
        const auto path = pending.path;
        const auto role = [&](const char* name) {
            return queue.index(row).data(queue.roleNames().key(name, -1)).toBool();
        };
        // A shared storage wait may leave a runnable job queued while
        // busy() is false. Require an actual dispatch and a write failure.
        queue.setPreferences(reconnect);
        auto* journal = reconnect.diagnostics();
        journal->setRecording(true);
        queue.quotaFixture_ = QUrl(base + "/blocked");
        queue.rememberWait(queue.rows_.at(row).scope.storage, {509, 3600}, nullptr, false);
        queue.suspendAll(false);
        if (queue.busy() || !queue.serviceWait(row) || queue.serviceWait(row)->status != 509 ||
            queue.rows_.at(row).state != State::waiting) return reject(__LINE__);
        // A stale completion cannot release a newer quota window. The matching
        // completion must dispatch the job without waiting out the hour.
        Q_EMIT reconnect.automation()->quotaCommandSucceeded(queue.quotaIncident_ - 1);
        if (!queue.publicQuotaUntil() || queue.busy()) return reject(__LINE__);
        Q_EMIT reconnect.automation()->quotaCommandSucceeded(queue.quotaIncident_);
        const auto logged = [&](const QString& word) {
            for (int i = 0; i < journal->rowCount(); ++i)
                if (journal->index(i, 0).data().toString().contains(word)) return true;
            return false;
        };
        if (!until([&] { return logged("Deferred"); }) || !queue.publicQuotaUntil() ||
            !logged("Stale") || !logged("Offline HTTP=509")) return reject(__LINE__);
        queue.quotaFixture_ = QUrl(base + "/reconnect");
        Q_EMIT reconnect.automation()->quotaCommandSucceeded(queue.quotaIncident_);
        if (!until([&] { return !queue.publicQuotaUntil(); })) return reject(__LINE__);
        journal->setRecording(false);
        if (!logged("Offline HTTP=503") || !logged("Reachable HTTP=204") || !logged("Automatic") ||
            logged("127.0.0.1") || logged("/reconnect")) return reject(__LINE__);
        if (!until([&] { return !queue.busy() && queue.rows_.at(row).state != State::waiting; }) ||
            queue.rows_.at(row).state != State::locked ||
            !role("canRetry") || role("completedTransfer") || QFile::exists(path) ||
            queue.rows_.at(row).detail != TransferController::tr("The file could not be written.")) return reject(__LINE__);
        queue.retry(row);
        if (!until([&] { return !queue.busy() && !queue.queuedCount(); }) || queue.rowCount() != 3 ||
            !role("completedTransfer") || role("canRetry") || !QFile::exists(path)) return reject(__LINE__);
        // Metadata limits stay with the provider. They must not be reported
        // as a MEGA data quota or invoke the reconnect automation.
        {
            TransferController metadata{std::filesystem::path{directory.toStdU16String()} / "metadata.sqlite"};
            if (!until([&] { return !metadata.busy(); })) return reject(__LINE__);
            metadata.queueLock_.reset();
            metadata.setPreferences(reconnect);
            metadata.suspendAll(true);
            PublicFolderController loader;
            loader.setTransferController(metadata);
            journal->clearLog();
            journal->setRecording(true);
            loader.addFiles({base + "/!providerquotaabcdefghijklmnop!abcdef12"},
                            QUrl::fromLocalFile(directory), false);
            if (!until([&] { return !loader.busy() && !metadata.busy() && metadata.queuedCount() == 1; }))
                return reject(__LINE__);
            journal->setRecording(false);
            const auto* wait = metadata.serviceWait(0);
            if (!wait || wait->status != 509 || metadata.publicQuotaUntil() ||
                !logged("HTTP=509 seconds=90 MegaCrypter API") ||
                !TransferController::waitMessage(*wait, metadata.rows_[0].scope.api).startsWith("MegaCrypter / Quota"))
                return reject(__LINE__);
            metadata.cancelDownloads();
            if (!until([&] { return !metadata.busy(); })) return reject(__LINE__);
        }
        if (!proxies.routingSupported()) return true;
        if (port < 1024 || port > 65535 || !until([&] { return !proxies.busy(); }) ||
            !proxies.setDirectFirst(false)) return reject(__LINE__);
        proxies.configure(QStringLiteral("127.0.0.1:%1").arg(port), 0, 3, 1, false, true);
        if (!until([&] { return !proxies.busy(); }) || proxies.directFirst() || !proxies.routingAvailable())
            return reject(__LINE__);
        queue.setProxyController(proxies);
        queue.suspendAll(true);
        if (!queue.enqueue(base + "/!coolrecoverabcdefghijklmnop!abcdef12",
                           QUrl::fromLocalFile(QDir(directory).filePath("protected.bin")), true) ||
            !until([&] { return !queue.busy() && queue.pending_.size() == 1; })) return reject(__LINE__);
        if (queue.pending_.front().resumeId.empty()) return reject(__LINE__);
        const auto id = QString::fromStdString(queue.pending_.front().id);
        queue.suspendAll(false);
        if (!until([&] { return !queue.busy() && !queue.pending_.empty() && queue.pending_.front().passwordRequired; }))
            return reject(__LINE__);
        queue.unlockLink(id, QStringLiteral("test-ñ-key"));
        if (!until([&] { return !queue.busy() && !queue.pending_.empty(); }) ||
            queue.rows_.at(3).state != State::waiting || !queue.pending_.front().password ||
            queue.downloads()->rowCount() != 1) return reject(__LINE__);
        if (!until([&] { return !queue.busy() && !queue.queuedCount(); }) ||
            queue.rows_.at(3).state != State::complete || queue.downloads()->rowCount()) return reject(__LINE__);
        if (!proxies.setDirectFirst(true)) return reject(__LINE__);
        proxies.configure(QStringLiteral("127.0.0.1:%1\n127.0.0.1:%2").arg(port).arg(backup), 0, 3, 60, false, true);
        if (!until([&] { return !proxies.busy(); }) || !proxies.directFirst() || proxies.rowCount() != 2)
            return reject(__LINE__);
        for (const auto& suffix : {QStringLiteral("quotaexit"), QStringLiteral("quotaagain")}) {
            if (!queue.enqueue(base + "/!" + suffix + "abcdefghijklmnop!abcdef12",
                               QUrl::fromLocalFile(QDir(directory).filePath(suffix + ".bin")), true) ||
                !until([&] { return !queue.busy() && !queue.queuedCount(); }) ||
                queue.rows_.last().state != State::complete || !queue.publicQuotaUntil()) return reject(__LINE__);
        }
        const int reason = proxies.roleNames().key("quotaBlocked", -1);
        const int deadline = proxies.roleNames().key("blockedUntil", -1);
        int blocked = 0;
        for (int i = 0; i < proxies.rowCount(); ++i) {
            if (!proxies.index(i).data(reason).toBool()) continue;
            if (proxies.index(i).data(deadline).toLongLong() <= QDateTime::currentMSecsSinceEpoch()) return reject(__LINE__);
            ++blocked;
        }
        if (blocked != 1) return reject(__LINE__);
        const auto snapshot = proxies.beginRoutedDownload();
        if (!snapshot) return reject(__LINE__);
        auto restored = *snapshot;
        proxies.endRoutedDownload();
        const auto db = std::filesystem::path{directory.toStdU16String()} / "quota.sqlite";
        smartproxy::ProxyCatalog(db).saveRanking(restored);
        for (auto& entry : restored) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
        smartproxy::ProxyCatalog(db).restoreRanking(restored);
        if (std::ranges::count_if(restored, [](const auto& entry) {
                const auto sample = entry.statistics->sample();
                return sample.quotaBlocked && sample.blockedUntil > smartproxy::RoutePolicy::Clock::now();
            }) != 1) return reject(__LINE__);
        std::cout << "Protected proxy recovery passed\n";
        return true;
    }

    static bool dispatchDuringProbe(TransferController& queue, ProxyController& proxies) {
        using C = TransferController;
        queue.setProxyController(proxies);
        queue.beginInsertRows({}, 0, 0);
        queue.rows_.emplaceBack().requireProxy = true;
        // The incomplete local envelope stops before network I/O.
        queue.pending_.push_back(C::Job{0, QByteArray::fromStdString(std::string(LinkAccount::tag)), {},
            std::string(32, 'f'), "parallel.bin", C::JobStorage::sessionOnly, persistence::DownloadRoute::authorizedProxies});
        queue.endInsertRows();
        queue.startNext();
        return proxies.testing() && queue.activeCount() == 1 && proxies.routedCount() == 1;
    }

    static bool proxyCooldown(TransferController& queue, ProxyController& proxies) {
        using C = TransferController;
        using Route = persistence::DownloadRoute;
        const auto entries = proxies.beginRoutedDownload();
        if (!entries || entries->size() != 1 || queue.rowCount()) return false;
        const auto stats = entries->front().statistics;
        stats->begin();
        const auto until = stats->end(smartproxy::RouteOutcome::proxyConnectionFailed, {},
            smartproxy::RoutePolicy::Clock::now(), std::chrono::milliseconds{400});
        proxies.endRoutedDownload();
        queue.setProxyController(proxies);
        queue.beginInsertRows({}, 0, 0);
        queue.rows_.emplaceBack().requireProxy = true;
        // A truncated local envelope must fail before any network call. Its
        // failure also proves the queue restarted without a click or polling.
        queue.pending_.push_back(C::Job{0, QByteArray::fromStdString(std::string(LinkAccount::tag)), {},
            std::string(32, 'f'), "offline.bin", C::JobStorage::sessionOnly, Route::authorizedProxies});
        queue.endInsertRows();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        auto direct = queue.pending_.front();
        direct.route = Route::standard;
        auto first = queue.pending_.front();
        first.directFirst = true;
        if (queue.dispatchable(queue.pending_.front(), now) || !queue.dispatchable(direct, now) ||
            !queue.dispatchable(first, now)) return false;
        auto recheck = queue.pending_.front();
        recheck.directAfterMs = now + 100;
        if (queue.proxyRetryTime(recheck, now) != recheck.directAfterMs ||
            queue.dispatchable(recheck, now) || !queue.dispatchable(recheck, recheck.directAfterMs)) return false;
        recheck.schedule.held = true;
        if (queue.dispatchable(recheck, recheck.directAfterMs)) return false;
        const auto status = queue.roleNames().key("transferStatus");
        if (!queue.data(queue.index(0), status).toString().contains("SmartProxy")) return false;
        queue.startNext();
        if (queue.activeCount() || queue.queuedCount() != 1 || proxies.routedCount()) return false;
        QEventLoop loop;
        bool early = false;
        QObject::connect(&queue, &C::queueChanged, &loop, [&] {
            if (queue.activeCount() && smartproxy::RoutePolicy::Clock::now() < until) early = true;
            if (queue.rows_[0].state == C::State::failed) loop.quit();
        });
        QTimer::singleShot(4000, &loop, &QEventLoop::quit);
        loop.exec();
        return !early && queue.rows_[0].state == C::State::failed && !proxies.routedCount();
    }

    static bool directCheckpoint(TransferController& queue, const std::filesystem::path& db) {
        const auto& jobs = queue.pending_;
        const auto found = std::ranges::find_if(jobs, [](const auto& job) { return job.directFirst; });
        if (found == jobs.end() || std::ranges::count_if(jobs, [](const auto& j) { return j.directFirst; }) != 1)
            return false;
        for (const auto& queued : jobs) {
            const bool proxied = QFileInfo(queued.path).fileName() == "proxied.bin";
            if (proxied != (queued.route == persistence::DownloadRoute::authorizedProxies) ||
                queued.directFirst != proxied || queued.storage == TransferController::JobStorage::preparing)
                return false;
        }
        auto job = *found;
        job.noteThrottle({429, 5}, true, 6);
        job.noteThrottle({509, 30}, false, 6);
        if (job.retrySlots) return false;
        job.noteThrottle({429, 5}, false, 6);
        if (job.retrySlots != 3 || found->retrySlots) return false;
        job.noteThrottle({429, 5}, false, 3);
        if (job.retrySlots != 1) return false;
        job.noteThrottle({429, 5}, false, 8);
        if (job.retrySlots != 4) return false;
        if (job.route != persistence::DownloadRoute::authorizedProxies || job.consumeDirectQuota({429, 5}, false) ||
            job.consumeDirectQuota({509, 10}, true) || !job.directFirst || !job.consumeDirectQuota({509, 15}, false) ||
            job.directFirst || job.consumeDirectQuota({509, 15}, false)) return false;
        // Without Secret Service, retired metadata may remain until the vault
        // comes back. Check the real in-memory routes, then exercise the same
        // storage transition in an isolated database without writing secrets.
        const auto savedJobs = persistence::TransferStore{db}.downloads();
        for (const auto& queued : jobs) {
            const auto saved = std::ranges::find(savedJobs, queued.id, &persistence::QueuedDownload::transferId);
            if (queued.storage == TransferController::JobStorage::vault) {
                if (saved == savedJobs.end() || saved->state != persistence::QueueState::ready ||
                    saved->route != queued.route || saved->directFirst != queued.directFirst) return false;
            } else if (saved != savedJobs.end() && saved->state != persistence::QueueState::retiring) return false;
        }
        const bool durable = job.storage == TransferController::JobStorage::vault;
        const auto checkpoint = durable ? db : db.parent_path() / "quota-checkpoint.sqlite3";
        persistence::TransferStore store{checkpoint};
        if (!durable && (!store.prepareDownload(job.id, db.parent_path() / "proxied.bin", job.route, false,
                                                false, {}, {}, persistence::DownloadOrigin::mega, true) ||
                         store.enableResume(job.id) != job.id)) return false;
        // A pre-upgrade proxy-only row has no permission to try a direct transfer.
        const std::string legacyId(32, 'c');
        if (!store.prepareDownload(legacyId, db.parent_path() / "legacy.bin",
                                   persistence::DownloadRoute::authorizedProxies)) return false;
        const auto saved = store.downloads();
        const auto legacy = std::ranges::find(saved, legacyId, &persistence::QueuedDownload::transferId);
        if (legacy == saved.end() || legacy->directFirst ||
            legacy->route != persistence::DownloadRoute::authorizedProxies) return false;
        const auto row = std::ranges::find(saved, job.id, &persistence::QueuedDownload::transferId);
        if (row == saved.end() || !row->directFirst) return false;
        const auto ms = QDateTime::currentMSecsSinceEpoch();
        const persistence::DownloadWait service{std::string(32, 'f'), 509, ms + 15000, 1};
        const auto due = service.untilMs + 60000LL;
        store.rememberWait(service, job.id, due);
        store.rememberWait(service, legacyId, due); // A service event cannot authorize direct access.
        persistence::TransferStore reopened{checkpoint};
        const auto pending = reopened.downloads();
        const auto routed = std::ranges::find(pending, job.id, &persistence::QueuedDownload::transferId);
        const auto waits = reopened.loadWaits(ms);
        if (waits.size() != 1 || waits[0].untilMs != ms + 15000 || routed == pending.end() ||
            routed->directFirst || routed->resumeId != row->resumeId || routed->route != row->route ||
            std::ranges::any_of(pending, [](const auto& j) { return j.directFirst; })) return false;
        const auto locked = std::ranges::find(pending, legacyId, &persistence::QueuedDownload::transferId);
        if (locked == pending.end() || locked->directAfterMs || routed->directAfterMs != due) return false;
        job.directAfterMs = routed->directAfterMs;
        if (job.chooseDirect(true, due - 1) || job.chooseDirect(false, due) ||
            !job.chooseDirect(true, due) || !job.consumeDirectQuota({509, 30}, false)) return false;
        const auto later = due + 90000LL;
        reopened.rememberWait({service.scope, 509, due + 30000, 1}, job.id, later);
        const auto again = store.downloads();
        const auto updated = std::ranges::find(again, job.id, &persistence::QueuedDownload::transferId);
        if (updated == again.end() || updated->directAfterMs != later || updated->resumeId != routed->resumeId ||
            updated->directFirst || updated->route != job.route) return false;
        const std::string throttle(32, 'a');
        store.rememberWait({throttle, 429, later, 1});
        store.retryDirectQuota(service.scope, ms);
        persistence::TransferStore retried{checkpoint};
        const auto remaining = retried.loadWaits(ms);
        const auto retriedJobs = retried.downloads();
        const auto direct = std::ranges::find(retriedJobs, job.id, &persistence::QueuedDownload::transferId);
        const auto proxy = std::ranges::find(retriedJobs, legacyId, &persistence::QueuedDownload::transferId);
        if (remaining.size() != 1 || remaining.front().scope != throttle || remaining.front().status != 429 ||
            direct == retriedJobs.end() || direct->directAfterMs != ms || direct->resumeId != routed->resumeId ||
            proxy == retriedJobs.end() || proxy->directAfterMs || proxy->directFirst) return false;
        std::cout << "Verified two quota windows, preserved checkpoint and proxy-only consent after reopening\n";
        return true;
    }

    static bool progressFixture(TransferController& queue, auto capture) {
        if (queue.rowCount() || queue.busy()) return false;
        queue.beginInsertRows({}, 0, 1);
        for (const bool privateNode : {true, false}) {
            auto& row = queue.rows_.emplaceBack();
            row.fileName = privateNode ? "Manual de instalación y configuración del equipo.pdf" : "Viaje.mp4";
            row.downloadTarget = "C:/Downloads/" + row.fileName;
            row.origin = privateNode ? persistence::DownloadOrigin::mega : persistence::DownloadOrigin::crypter;
            row.privateNode = privateNode;
            if (!privateNode) row.linkId = std::string(32, 'f');
            row.state = TransferController::State::running;
            row.progress = privateNode ? 0.72 : 0.33;
            row.connections = 6;
        }
        queue.endInsertRows();
        Q_EMIT queue.queueChanged();
        const bool ok = capture();
        queue.beginRemoveRows({}, 0, 1);
        queue.rows_.clear();
        queue.endRemoveRows();
        Q_EMIT queue.queueChanged();
        return ok;
    }

    static bool uploadProgressFixture(QObject* window, AccountController& account, auto capture) {
        AccountController first, second;
        setExample(first, true, 1);
        setExample(second, true, 2);
        first.uploadName_ = "Manual.pdf";
        second.uploadName_ = "Viaje.mp4";
        first.uploading_ = second.uploading_ = true;
        first.progress_ = 0.67;
        second.progress_ = 0.15;
        auto* jobs = account.uploadQueue();
        if (jobs->running()) return false;
        window->setProperty("sessions", QVariantList{QVariant::fromValue(&first), QVariant::fromValue(&second)});
        jobs->running_ = {&first, &second};
        Q_EMIT jobs->changed();
        const bool ok = capture();
        jobs->running_.clear();
        Q_EMIT jobs->changed();
        first.uploading_ = second.uploading_ = false;
        window->setProperty("sessions", QVariantList{QVariant::fromValue(&account)});
        QCoreApplication::processEvents();
        return ok;
    }

    static bool waitFixture(TransferController& queue, auto capture) {
        using C = TransferController;
        const auto first = DownloadScope::from("https://a.example.test/!abcdefghijklmnop!abcdef12");
        const auto second = DownloadScope::from("https://b.example.test/!abcdefghijklmnop!abcdef12");
        const auto folder = DownloadScope::from("mb2-folder:fixture");
        const auto account = [](quint64 id) {
            PrivateDownloadItem item{{id, 1, 2, 4, "a.bin", false}, QStringLiteral("test@example.test")};
            const auto sealed = item.encode();
            return DownloadScope::from({sealed.constData(), static_cast<std::size_t>(sealed.size())});
        };
        const auto drive = account(123);
        if (queue.rowCount() || queue.busy() || queue.suspended() || first.api.isEmpty() ||
            first.api == second.api || first.storage != folder.storage ||
            first.storage == drive.storage || drive.storage == account(124).storage) return false;
        DownloadWaits waits;
        const auto api = waits.report(first.api, {429, 0}, 10000);
        if (!api || api->untilMs != 12000 || waits.active(second, 10001) ||
            waits.active(folder, 10001) || waits.report(first.api, {429, 1}, 10000) ||
            waits.active(first, 12000)) return false;
        const auto again = waits.report(first.api, {429, 0}, 12000);
        const auto last = waits.report(first.api, {429, 0}, 16000);
        if (!again || again->untilMs != 16000 || !last || last->untilMs != 24000) return false;
        waits.succeeded(first, 24000);
        if (waits.nextInterval(24000)) return false;

        auto proxy = queue.proxyController_;
        queue.proxyController_ = nullptr; // A protected route cannot reach the network in this test.
        queue.beginInsertRows({}, 0, 2);
        for (const auto& scope : {folder, first, drive}) {
            const int pos = queue.rowCount();
            auto& row = queue.rows_.emplaceBack();
            row.fileName = QStringList{"Documentos.zip", "Fotografías.zip", "Proyecto.pdf"}[pos];
            row.scope = scope;
            queue.pending_.push_back(C::Job{pos, {}, {}, {}, {}, C::JobStorage::sessionOnly,
                persistence::DownloadRoute::authorizedProxies, {pos == 2, pos == 0, pos == 2}});
        }
        queue.endInsertRows();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto accountWait = queue.waits_.report(drive.storage, {509, 60}, now);
        if (!accountWait || !C::waitMessage(*accountWait).startsWith("Cuota agotada.")) return false;
        queue.waits_.report(first.api, {429, 180}, now);
        if (!queue.publicQuotaTime().isEmpty()) return false;
        queue.waits_ = {};
        queue.waits_.report(folder.storage, {509, 120}, now);
        queue.waits_.report(first.api, {429, 180}, now);
        queue.rows_[0].scope = {}; // Restart before the protected source has been read.
        queue.rows_[0].requireProxy = true;
        if (queue.waits_.active(folder, now, true) || !queue.waits_.active(first, now, true) ||
            queue.waits_.active(first, now, true)->status != 429) return false;
        auto overlap = queue.waits_;
        overlap.report(DownloadWaits::serviceKey(), {429, 3}, now);
        if (!overlap.active(folder, now, true) || overlap.active(folder, now, true)->status != 429 ||
            overlap.active(folder, now + 3001, true) || !overlap.active(folder, now + 3001)) return false;
        const auto retryAt = queue.publicQuotaTime();
        if (retryAt.isEmpty() || !queue.serviceWait(0) ||
            !C::waitMessage(*queue.serviceWait(0)).contains(retryAt)) return false;
        auto limited = queue.pending_[0];
        limited.directFirst = true;
        if (!limited.consumeDirectQuota({509, 5}, false)) return false;
        auto lock = std::move(queue.queueLock_);
        queue.rememberWait(folder.storage, {509, 5}, &limited, false);
        queue.queueLock_ = std::move(lock);
        if (limited.directAfterMs != now + 120000 + 60 * 60000LL || queue.publicQuotaTime() != retryAt)
            return false;
        queue.updateWaits();
        Q_EMIT queue.queueChanged();
        const bool passed = [&] {
            queue.startNext();
            QCoreApplication::processEvents();
            const auto status = queue.roleNames().key("transferStatus");
            if (queue.dispatchable(queue.pending_[0], now) || queue.dispatchable(queue.pending_[1], now) ||
                queue.dispatchable(queue.pending_[2], now) || queue.waits_.active(drive, now) ||
                !queue.data(queue.index(0), status).toString().startsWith(mb2::desktop::TransferController::tr("Direct MEGA download quota reached. Retry at %1.").section("%1", 0, 0)) ||
                !queue.data(queue.index(1), status).toString().contains("Demasiadas solicitudes") ||
                !capture()) return false;
            queue.suspendAll(true);
            queue.waits_.report(DownloadWaits::serviceKey(), {429, 240}, now);
            queue.waits_.report(drive.storage, {509, 180}, now);
            queue.pending_[0].directAfterMs = limited.directAfterMs;
            auto heldLock = std::move(queue.queueLock_);
            queue.retryDirectQuota();
            queue.queueLock_ = std::move(heldLock);
            if (queue.publicQuotaUntil() || !queue.waits_.active(drive, now) || !queue.waits_.active(folder, now) ||
                queue.waits_.active(folder, now)->status != 429 || queue.pending_[1].directAfterMs ||
                !queue.pending_[0].wouldUseDirect(true, QDateTime::currentMSecsSinceEpoch())) return false;
            queue.waits_ = {};
            queue.waits_.report(folder.storage, {429, 1}, QDateTime::currentMSecsSinceEpoch());
            if (!queue.publicQuotaTime().isEmpty() || queue.publicQuotaUntil()) return false;
            queue.updateWaits();
            queue.suspendAll(true);
            QEventLoop loop;
            QObject::connect(&queue.waitTimer_, &QTimer::timeout, &loop, &QEventLoop::quit);
            QTimer::singleShot(3000, &loop, &QEventLoop::quit);
            loop.exec();
            if (queue.waitTimer_.isActive() || queue.serviceWait(0) ||
                queue.rows_.at(0).state != C::State::waiting) return false;
            queue.suspendAll(false);
            QCoreApplication::processEvents();
            return queue.rows_.at(0).state == C::State::locked && queue.rows_.at(1).state == C::State::locked &&
                queue.rows_.at(2).state == C::State::waiting && queue.pending_[2].schedule.frozen;
        }();
        queue.waitTimer_.stop();
        queue.waits_ = {};
        queue.beginRemoveRows({}, 0, 2);
        queue.pending_.clear();
        queue.rows_.clear();
        queue.endRemoveRows();
        queue.proxyController_ = proxy;
        Q_EMIT queue.queueChanged();
        return passed;
    }

    // Explicit online fixture only. Measure SDK progress instead of wall-clock
    // sleeps or interface speed estimates. Never print the link or file names.
    static bool verifyLiveCompletion(TransferController& queue, DesktopPreferences& prefs,
                                     const QString& destination, QList<qint64> expected, const QString& mode) {
        const bool stall = mode == "stall";
        const bool routes = mode == "routes" || mode == "failover";
        const auto count = expected.size();
        if (!count || queue.queuedCount() != count || queue.rowCount() != count) return false;
        // Hold the first few blocks long enough to make one mid-file request.
        // Leave the actual SDK, quota handling and finalization paths intact.
        QTimer poll;
        qint64 mark = 0;
        bool requested = false;
        qint64 peak = 0;
        QElapsedTimer clock;
        QObject::connect(&poll, &QTimer::timeout, &queue, [&] {
            for (const auto& [row, task] : queue.active_) {
                if (!queue.canReconnect(row)) continue;
                const auto received = task.progress->sample()[0];
                if (stall) {
                    // Observe the production timer. Never request a reconnect or
                    // advance its clock from this branch of the live test.
                    peak = std::max(peak, static_cast<qint64>(received));
                    const auto& p = *task.progress;
                    if (!p.lastActivity || !p.lastAttempt || *p.lastAttempt <= *p.lastActivity) continue;
                    const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(
                        *p.lastAttempt - *p.lastActivity).count();
                    std::cout << "SDK automatic recovery, idle ms " << gap << ", peak bytes " << peak << std::endl;
                    if (gap < 60000 || peak <= 0) return poll.stop();
                } else if (received < 256 * 1024 || !queue.reconnectDownload(row)) {
                    continue;
                }
                mark = received;
                requested = true;
                poll.stop();
                prefs.setDownloadLimit(0);
                return;
            }
        });
        if (!routes) poll.start(10);
        clock.start();
        queue.suspendAll(false);
        QEventLoop loop;
        QObject::connect(&queue, &TransferController::queueChanged, &loop, [&] {
            if (!queue.busy()) loop.quit();
        });
        QTimer::singleShot(150000, &loop, &QEventLoop::quit);
        if (queue.busy()) loop.exec();
        poll.stop();
        if (routes) std::cout << "SDK proxy sample, history ";
        else std::cout << "SDK automatic folder, reconnect after " << mark << " bytes, history ";
        std::cout << queue.history()->rowCount() << " / " << count
                  << ", elapsed ms " << clock.elapsed() << std::endl;
        if ((!routes && !requested) || queue.busy() || queue.history()->rowCount() != count || queue.rowCount() != count)
            return false;
        QSet<QString> paths;
        QList<QByteArray> hashes;
        const auto prefix = QDir(destination).canonicalPath() + '/';
        for (const auto& row : queue.rows_) {
            const QFileInfo target(row.downloadTarget);
            const auto path = target.canonicalFilePath();
            if (row.state != TransferController::State::complete || !target.isFile() || target.isSymLink() ||
                !path.startsWith(prefix) || paths.contains(path) || !expected.removeOne(target.size())) return false;
            QFile contents(path);
            QCryptographicHash file(QCryptographicHash::Sha256);
            if (!contents.open(QIODevice::ReadOnly) || !file.addData(&contents)) return false;
            hashes.append(file.result());
            paths.insert(path);
        }
        std::sort(hashes.begin(), hashes.end());
        QCryptographicHash batch(QCryptographicHash::Sha256);
        for (const auto& hash : std::as_const(hashes)) batch.addData(hash);
        std::cout << "SDK data digest " << batch.result().toHex().constData() << std::endl;
        return expected.isEmpty();
    }

    static bool liveFolderReconnect(TransferController& queue, DesktopPreferences& prefs) {
        constexpr qint64 MiB = 1024 * 1024;
        enum class Stage { start, single, pair, group, draining, restored, done };
        Stage stage = Stage::start;
        QEventLoop loop;
        QTimer poll;
        QElapsedTimer clock;
        qint64 a = 0, b = 0, markA = 0, markB = 0;
        int active = -1;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (clock.elapsed() >= 50000 || !queue.busy()) return loop.quit();
            const auto bytes = [&](int row) -> qint64 {
                const auto it = queue.active_.find(row);
                return it == queue.active_.end() ? 0 : std::max<std::int64_t>(0, it->second.progress->sample()[0]);
            };
            a = bytes(0);
            b = bytes(1);
            if (a + b >= 80 * MiB || queue.history()->rowCount()) return loop.quit();
            const auto together = queue.active_.size() == 2;
            const auto one = queue.reconnectableCount() == 1;
            const auto pair = together && queue.reconnectableCount() == 2;
            const bool advanced = a >= markA + MiB && b >= markB + MiB;
            const auto prior = stage;
            if (stage == Stage::start && one && queue.queuedCount() == 1) {
                active = queue.canReconnect(0) ? 0 : 1;
                if ((active ? b : a) <= 0) return;
                if (queue.reconnectDownload(1 - active) || !queue.reconnectDownload(active)) return loop.quit();
                markA = a; markB = b;
                stage = Stage::single;
            } else if (stage == Stage::single && (active ? b - markB : a - markA) >= MiB) {
                prefs.setParallelDownloads(2);
                stage = Stage::pair;
            } else if (stage == Stage::pair && pair && a > 0 && b > 0) {
                if (queue.reconnectActiveDownloads() != 2) return loop.quit();
                markA = a; markB = b;
                stage = Stage::group;
            } else if (stage == Stage::group && advanced) {
                queue.pause(0, true);
                stage = Stage::draining;
            } else if (stage == Stage::draining && together && one) {
                if (queue.reconnectDownload(queue.canReconnect(0) ? 1 : 0)) return loop.quit();
                queue.pause(0, false);
                markA = a; markB = b;
                stage = Stage::restored;
            } else if (stage == Stage::restored && pair && advanced) {
                stage = Stage::done;
                loop.quit();
            }
            if (prior != stage)
                std::cout << "SDK trace step " << static_cast<int>(stage) << ", bytes " << a << " + " << b
                          << ", elapsed ms " << clock.elapsed() << '\n';
        });
        clock.start();
        poll.start(50);
        queue.suspendAll(false);
        loop.exec();
        poll.stop();
        std::cout << "SDK folder reconnect stage " << static_cast<int>(stage)
                  << " / 6, bytes " << a << " + " << b << ", elapsed ms " << clock.elapsed() << '\n';
        queue.cancel(0);
        queue.cancel(1);
        return stage == Stage::done;
    }

    static bool reconnectFixture(TransferController& queue, auto click, auto capture) {
        if (queue.rowCount() || queue.busy() || queue.suspended()) return false;
        using Request = mega_service::DownloadReconnect::Request;
        queue.beginInsertRows({}, 0, 2);
        for (const auto& file : {"Fotografías de verano.zip", "Proyecto de vídeo.mp4", "Documentos.pdf"}) {
            auto& task = queue.active_[queue.rowCount()];
            task.progress = std::make_shared<TransferController::ActiveProgress>();
            auto& row = queue.rows_.emplaceBack();
            row.fileName = QString::fromUtf8(file);
            row.state = TransferController::State::running;
            row.connections = 4;
        }
        queue.endInsertRows();
        Q_EMIT queue.queueChanged();
        const auto first = queue.active_.at(0).progress;
        const auto second = queue.active_.at(1).progress;
        const auto third = queue.active_.at(2).progress;
        const bool passed = [&] {
            if (queue.reconnectActiveDownloads() || queue.reconnectDownload(-1)) return false;
            Request a{&first->reconnect}, b{&second->reconnect}, c{&third->reconnect};
            queue.pause(2, true);
            first->update({10485760, 33554432, 13107200});
            third->update({1048576, 4194304, 2097152});
            queue.refreshActiveProgress();
            QCoreApplication::processEvents();
            // The second download is stalled before it has delivered any bytes.
            if (queue.reconnectableCount() != 2 || queue.runningCount() != 2 || queue.pausedCount() != 1 || !capture() ||
                !click("reconnectDownload1") || a.take() || !b.take() || c.take()) return false;
            if (!click("reconnectActiveDownloads") || !a.take() || !b.take() || c.take()) return false;
            // Drive the real UI timer with a monotonic test clock. No wall-clock sleeps.
            using namespace std::chrono_literals;
            const auto now = TransferController::ActiveProgress::Clock::now();
            TransferMeter meter;
            auto tick = [&](auto delay, qint64 bytes, qint64 hint = 0, bool paused = false) {
                meter.update({bytes, 200000, hint});
                return meter.display(now + delay, meter.sample(), paused);
            };
            if (tick(0s, 50000) || tick(250ms, 50250) != 1000) return false;
            const auto peak = tick(500ms, 52250, 9000000);
            if (peak < 2200 || peak > 2300 || tick(1500ms, 52250) != peak ||
                tick(2500ms, 52250) >= peak / 10 || tick(3500ms, 52250) || tick(7s, 54000, 1750) != 1750 ||
                tick(8s, 56000, 2000, true) || tick(9s, 56000, 2000) ||
                tick(10s, 57000, 1000) != 1000 || tick(11s, 100, 1000) ||
                tick(12s, 200000, 90000)) return false;
            // Alternate 1 and 9 kB/s around 5 kB/s, then sustain 10 kB/s.
            // Check the live filter, not just its first response to a spike.
            TransferMeter burst;
            qint64 delivered = 1;
            burst.update({delivered, 200000, 5000});
            if (burst.display(now, burst.sample(), false) != 5000) return false;
            qint64 low = 5000, high = 5000, rate = 0;
            for (int step = 1; step <= 52; ++step) {
                delivered += step > 40 ? 2500 : (step % 2 ? 250 : 2250);
                burst.update({delivered, 200000, 999999});
                rate = burst.display(now + step * 250ms, burst.sample(), false);
                if (step > 20 && step <= 40) {
                    low = std::min(low, rate);
                    high = std::max(high, rate);
                }
            }
            if (low < 4550 || high > 5450 || rate < 9500 || rate > 10000 ||
                burst.display(now + 14s, burst.sample(), false) != rate ||
                burst.display(now + 15s, burst.sample(), false) >= rate / 10 ||
                burst.display(now + 16s, burst.sample(), false)) return false;
            qInfo() << "Displayed speed for alternating 1/9 kB/s:" << low << high << "after 3s at 10 kB/s:" << rate;
            TransferMeter slowRoute;
            mega_service::DownloadReconnect feed;
            Request route{&feed};
            slowRoute.update({0, 1048576, 0});
            if (slowRoute.display(now, slowRoute.sample(), false, feed.payload())) return false;
            for (int step = 1; step <= 16; ++step) {
                route.received(16384);
                route.received();
                if (slowRoute.display(now + step * 250ms, slowRoute.sample(), false, feed.payload()) != 65536 ||
                    slowRoute.sample()[0] != 0) return false;
            }
            slowRoute.update({262144, 1048576, 9999999});
            if (slowRoute.display(now + 4250ms, slowRoute.sample(), false, feed.payload()) != 65536 ||
                slowRoute.display(now + 7s, slowRoute.sample(), false, feed.payload())) return false;
            auto* prefs = queue.preferences_;
            if (!prefs || !prefs->recoverDownloads() || prefs->downloadIdleMinutes() != 10) return false;
            queue.sampleActiveProgress(now);
            a.received(); // A partial MegaCrypter range has not yet been committed.
            queue.sampleActiveProgress(now + 599s);
            if (a.take() || b.take() || c.take()) return false;
            queue.sampleActiveProgress(now + 600s);
            if (a.take() || !b.take() || c.take()) return false; // no first byte
            queue.sampleActiveProgress(now + 605s);
            if (a.take() || b.take() || c.take() || queue.rows_[0].speed || queue.rows_[0].seconds >= 0) return false;
            prefs->setRecoverDownloads(false);
            queue.sampleActiveProgress(now + 1210s);
            if (a.take() || b.take() || c.take()) return false;
            prefs->setDownloadIdleMinutes(1);
            prefs->setRecoverDownloads(true);
            queue.sampleActiveProgress(now + 1211s);
            first->update({11534336, 33554432, 1048576});
            queue.sampleActiveProgress(now + 1270s);
            if (a.take() || b.take() || c.take() || queue.rows_[0].speed != 1048576) return false;
            second->limit.report({509, 120});
            queue.sampleActiveProgress(now + 1271s);
            if (a.take() || b.take() || c.take()) return false;
            if (queue.reconnectDownload(1) || queue.reconnectableCount() != 1) {
                std::cerr << "A manual reconnect was accepted during a service wait\n";
                return false;
            }
            (void)second->limit.take();
            first->update({33554432, 33554432, 0});
            queue.sampleActiveProgress(now + 1330s);
            if (a.take() || b.take() || c.take() || queue.reconnectDownload(0) ||
                queue.reconnectableCount() != 1) return false;
            second->update({262144, 4194304, 0});
            queue.sampleActiveProgress(now + 1331s);
            second->update({0, 4194304, 0}); // uncommitted SDK range discarded
            queue.sampleActiveProgress(now + 1361s);
            if (a.take() || b.take() || c.take()) return false;
            queue.sampleActiveProgress(now + 1391s);
            if (a.take() || !b.take() || c.take()) return false;
            prefs->setDownloadIdleMinutes(10);
            queue.suspendAll(true);
            queue.sampleActiveProgress(now + 2400s);
            if (a.take() || b.take() || c.take()) return false;
            if (queue.reconnectActiveDownloads() || queue.reconnectDownload(1) ||
                queue.runningCount() || queue.pausedCount() != 3) return false;
            queue.suspendAll(false);
            queue.sampleActiveProgress(now + 3600s);
            if (a.take() || b.take() || c.take()) return false;
            if (!queue.moveTransfer(0, 1) || !queue.reconnectDownload(0) ||
                !b.take() || a.take() || c.take()) return false;
            queue.cancel(0);
            // The first file has all bytes and is waiting for final verification.
            return queue.runningCount() == 1 && queue.pausedCount() == 1 &&
                !queue.reconnectActiveDownloads() && !a.take() && !b.take() && !c.take();
        }();
        queue.beginRemoveRows({}, 0, 2);
        queue.rows_.clear();
        queue.active_.clear();
        queue.endRemoveRows();
        Q_EMIT queue.queueChanged();
        Q_EMIT queue.throughputChanged();
        return passed;
    }

    static void checkFixture(AccountChecks& checks, std::function<int(const QString&, bool, core::StopToken)> run) {
        checks.fixture_ = [run = std::move(run)](const AccountChecks::Check& check, core::StopToken stop) {
            const int free = run(check.email, check.active, stop);
            using State = AccountChecks::State;
            if (free == -3) {
                constexpr std::string_view rejected = "fixture-expired";
                return AccountChecks::Reply{State::expired, {}, AccountChecks::fingerprint(std::as_bytes(std::span(rejected)))};
            }
            if (free < 0) return AccountChecks::Reply{free == -1 ? State::signIn : State::error};
            return AccountChecks::Reply{State::updated, cache::Summary{42, 1797242400000LL,
                20971520000LL - free, 20971520000LL, 21, 3, 2}};
        };
    }
    // Inject only the SDK boundary. Read the actual imported secret, check the
    // normal identity guards and write a real tree to the isolated test profile.
    struct CheckSession {
        using Status = mega_service::AccountStatus;
        using Result = mega_service::AccountResult;
        std::string address, password;
        Status loginResult = Status::success, restoreResult = Status::success;
        int logins = 0, restores = 0, closed = 0;
        bool wrongAccount = false, omitOnFetch = false, missing = false;
        int lookups = 0;
        Result fastLogin(std::span<const std::byte>, core::StopToken) {
            ++restores;
            return {restoreResult};
        }
        Result login(std::string_view email, std::string_view secret, std::string_view pin, core::StopToken) {
            ++logins;
            if (email != address || secret != password || !pin.empty()) return {Status::invalidInput};
            return {loginResult, loginResult == Status::sdkError ? -9 : 0};
        }
        void endTemporarySession() { ++closed; }
        quint64 identity() const { return 42; }
        std::string accountEmail() const { return missing ? "" : wrongAccount ? "other@example.test" : address; }
        Result requestOwnEmail(quint64 id, std::string& email, core::StopToken) {
            ++lookups;
            if (id != identity()) return {Status::invalidState};
            email = wrongAccount ? "other@example.test" : address;
            return {Status::success};
        }
        Result fetchNodes(core::StopToken) {
            // The account response has an email, then the node tree replaces it with an empty field.
            missing = omitOnFetch;
            return {Status::success};
        }
        mega_service::MegaAccountSession::Storage storage(core::StopToken) {
            return {{Status::success}, 42, 600, 400, 1000};
        }
        std::optional<mega_service::DriveSnapshot> snapshot(core::StopToken) {
            return mega_service::DriveSnapshot{1, 42,
                {{{2, mega_service::RemoteNodeKind::file, "Updated.pdf", 400}, 1, {}}}};
        }
    };
    static void checkUsingSdkFixture(AccountChecks& checks, std::shared_ptr<CheckSession> session) {
        checks.fixture_ = [session = std::move(session)](const AccountChecks::Check& check, core::StopToken stop) {
            return check.run(*session, stop);
        };
    }
    static bool checkedTree(AccountController& account) {
        const auto matches = account.cacheLocation_.find("Updated.pdf", {}, 5, {});
        return matches && matches->size() == 1 && account.displayedFree() == 600 &&
               !account.signedIn() && !account.mfaRequired() && !account.busy();
    }
    static void needPin(AccountController& account, bool enabled) {
        account.mfaRequired_ = enabled;
        account.message_ = enabled ? AccountController::tr("Enter your email and password again with a verification code.") : QString{};
        emit account.stateChanged();
    }
    static void waitForRefresh(AccountController& account, bool value) { account.refreshPending_ = value; }
    static bool seedCheck(AccountController& account) {
        using namespace mega_service;
        MegaAccountSession::Storage storage{{AccountStatus::success}, 42, 300, 700, 1000};
        DriveSnapshot tree{1, 42, {{{2, RemoteNodeKind::folder, "Private directory", 0}, 1, {}}}};
        account.snapshot_ = account.cacheLocation_.replace(storage, tree, {});
        return account.snapshot_.has_value();
    }
    static void setImportFixture(UploadQueue& queue, imports::Resolver resolve) {
        queue.resolveFixture_ = std::move(resolve);
    }
    static void setLinkFixture(AccountController& account, std::uint32_t files, std::uint32_t folders,
        std::function<mega_service::LinkResult(const mega_service::DriveLinkBatch&)> change = {}) {
        account.linkReviewFixture_ = [id = account.identity_, files, folders](mega_service::LinkAction action) {
            return mega_service::DriveLinkReview{id, action, files, folders};
        };
        account.linkBatchFixture_ = std::move(change);
    }
    static void advanceRevision(AccountController& account) { ++account.revision_; }
    static void queuedLogin(AccountController& account, const QByteArray& ref, int& logins, bool timeoutFirst = false) {
        const QByteArray password("fixture");
        account.importId_ = ref;
        account.importedPassword_ = std::make_shared<platform::Secret>(
            std::as_bytes(std::span(password.constData(), static_cast<std::size_t>(password.size()))));
        account.signedIn_ = false;
        account.identity_ = 0;
        account.currentFolder_.reset();
        account.signInFixture_ = [&account, &logins, timeoutFirst] {
            ++logins;
            account.busy_ = true;
            QTimer::singleShot(5, &account, [&account, timeout = timeoutFirst && logins == 1] {
                account.busy_ = false;
                if (timeout) {
                    account.loginTimedOut_ = true;
                    emit account.stateChanged();
                    return;
                }
                setExample(account, true, 3);
                emit account.stateChanged();
            });
        };
    }
    static void setUploadFixture(AccountController& account, int number,
            std::function<bool(const QString&, core::StopToken)> run) {
        setExample(account, true, number);
        account.uploadFixture_ = std::move(run);
    }
    static void setFolderFixture(AccountController& account, auto operation) {
        setExample(account, true, 4);
        account.treeFixture_ = std::move(operation);
    }
    static void clearFolderFixture(AccountController& account, bool old) {
        account.treeFixture_ = {};
        account.needsShutdown_ = old;
    }
    static void detachUploads(AccountController& owner) { owner.queue_->detach(&owner); }
    static qint64 reservedSpace(AccountController& account) { return account.queue_->reserved(account.identity_); }
    static void freeSpace(AccountController& account, qint64 bytes) { account.available_ = bytes; }
    static void clearCheckedTree(AccountController& account) {
        account.cacheLocation_ = {};
        account.available_ = account.capacity_ = account.used_ = -1;
        account.snapshot_.reset();
    }
    static void staleSpace(AccountController& account) {
        account.snapshot_ = cache::Summary{0, 0, -1, -1, 0, 0, 0, 100};
    }
    static void demoInbox(MailInbox& box) {
        box.setupWorker_ = demoInbox;
        box.fixture_ = [&box](QString path) {
            using Request = MailInbox::Request;
            if (path == "/token") box.received(Request::login, 200, R"({"token":"demo-token"})");
            else if (path == "/messages?page=1")
                box.received(Request::listing, 200, R"([{"id":"test","subject":"Álbum de viaje","from":{"address":"sender@example.test"},"createdAt":"2026-12-10T10:00:00Z"}])");
            else if (path == "/messages/test")
                box.received(Request::message, 200, R"({"id":"test","text":"Mensaje de prueba"})");
        };
    }
    static bool inbox(MailInbox& box) {
        using Request = MailInbox::Request;
        auto& self = box;
        QStringList paths;
        box.fixture_ = [&](QString path) { paths.push_back(path); };
        self.beginSelection();
        if (paths != QStringList{"/domains?page=1"}) return false;
        box.received(Request::domains, 200,
            R"({"hydra:member":[{"domain":"example.test","isActive":true}],"hydra:view":{"hydra:next":"https://invalid.example/path"}})");
        if (paths.last() != "/domains?page=2") return false;
        box.received(Request::domains, 200,
            R"({"hydra:member":[{"domain":"hidden.test","isPrivate":true},{"domain":"old.test","isActive":false}]})");
        if (!self.domainsReady() || self.domainStatus("me@EXAMPLE.TEST") != 1 ||
            self.domainStatus("me@unlisted.test") || self.domainStatus("me@hidden.test") ||
            self.domainStatus("me@old.test") || self.domainStatus("me@sub.example.test")) return false;
        self.beginSelection();
        box.received(Request::domains, 503, {});
        if (!self.domainsReady() || self.domainStatus("a@example.test") != -1) return false;
        self.closeSelection();
        paths.clear();
        self.open("test@example.test", "demo");
        if (box.network_.proxied()) return false;
        if (!self.busy() || paths != QStringList{"/token"}) return false;
        box.received(Request::login, 200, R"({"token":"abc.def"})");
        if (!self.authenticated() || paths.last() != "/messages?page=1") return false;
        box.received(Request::listing, 200,
            R"({"hydra:member":[{"id":"abc","from":{"address":"test@example.test"},"subject":"<b>hello</b>"}],"hydra:view":{"hydra:next":"https://invalid.example/path"}})");
        if (self.messages().size() != 1 || !self.more()) return false;
        self.read(0);
        if (paths.last() != "/messages/abc") return false;
        box.received(Request::message, 200, R"({"id":"abc","text":"<i>text</i>"})");
        if (self.body() != "<i>text</i>") return false;
        self.back();
        self.read(0);
        box.received(Request::message, 200, R"({"id":"abc","html":["<b>plain</b>"]})");
        if (self.body() != "plain") return false;
        self.back();
        self.list(2);
        if (paths.last() != "/messages?page=2") return false;
        box.received(Request::listing, 200, R"([{"id":"../unsafe"}])");
        if (self.error().isEmpty() || self.page()!=1) return false;
        self.list(1);
        box.received(Request::listing, 429, {});
        if (self.error().isEmpty() || !self.authenticated()) return false;
        self.list(1);
        box.received(Request::listing, 401, {});
        if (box.network_.proxied()) return false;
        if (self.authenticated() || self.error().isEmpty() || !self.messages().isEmpty()) return false;
        self.clear();
        box.fixture_ = {};
        return !self.busy() && self.body().isEmpty() && self.error().isEmpty();
    }
    static void candidate(AccountController& account, QString name, qint64 cached, bool excluded,
                          int identity, qint64 actual, QList<int>& checked) {
        const QByteArray password("fixture");
        account.importedPassword_ = std::make_shared<platform::Secret>(
            std::as_bytes(std::span(password.constData(), static_cast<std::size_t>(password.size()))));
        account.accountName_ = std::move(name);
        account.snapshot_ = cache::Summary{0, 0, -1, -1, 0, 0, 0, cached};
        account.excluded_ = excluded;
        account.allocationFixture_ = [&account, identity, actual, &checked] {
            checked.append(identity);
            if (actual < 0) return;
            account.identity_ = identity;
            account.cloudRoot_ = account.currentFolder_ = 100 + identity;
            account.signedIn_ = true;
            account.available_ = actual;
            emit account.stateChanged();
        };
    }
    static void delayedQuota(AccountController& account, int& simultaneous, int& peak, int delay) {
        account.allocationFixture_ = [&, delay, probe = std::move(account.allocationFixture_)] {
            peak = std::max(peak, ++simultaneous);
            account.busy_ = true;
            QTimer::singleShot(delay, &account, [&, probe] {
                --simultaneous;
                account.busy_ = false;
                probe();
            });
        };
    }
    static void useAllocationLogin(AccountController& account) {
        account.signInFixture_ = std::exchange(account.allocationFixture_, {});
    }
    enum class Change { reserve, signedOut, excluded, rootChanged, identityChanged, quotaLost, unavailable, cancel };
    static void changeCandidate(AccountController& first, Change change) {
        switch (change) {
        case Change::reserve:
            first.uploadQueue()->enqueue({{std::filesystem::path{"concurrent.bin"}, {1, 0, 1}, 0}}, {&first});
            break;
        case Change::signedOut: first.signedIn_ = false; break;
        case Change::excluded: first.excluded_ = true; break;
        case Change::rootChanged: first.cloudRoot_ = 900; break;
        case Change::identityChanged: first.identity_ = 800; break;
        case Change::quotaLost: first.available_ = 0; break;
        case Change::unavailable: first.available_ = -1; break;
        case Change::cancel: first.uploadQueue()->cancelAllocation(); break;
        }
    }
    static void duringProbe(AccountController& account, std::function<void()> action) {
        account.allocationFixture_ = [probe = std::move(account.allocationFixture_), action = std::move(action)] {
            probe();
            action();
        };
    }
    static void setFolder(AccountController& account, std::uint64_t folder) { account.currentFolder_ = folder; }
    static cleanup::Progress previewParts(AccountController& account) {
        auto progress = account.uploadQueue()->splitProgress();
        constexpr qint64 size = 1024LL * 1024 * 20450;
        for (int i = 1; i <= 3; ++i) {
            mega_service::UploadItem item{std::filesystem::path{"Ejemplo.zip"},
                {size * 3, size * (i - 1), size, i, 3}, 0};
            progress(item, i == 1 ? cleanup::Phase::written :
                i == 2 ? cleanup::Phase::cutting : cleanup::Phase::waiting, i == 1 ? 1 : i == 2 ? 0.62 : -1);
        }
        return progress;
    }

    static void stage(AccountController& account, const QString& source = {}) {
        std::vector<mega_service::UploadItem> files;
        for (int i = 1; i < 5; ++i) {
            files.push_back({std::filesystem::path{QStringLiteral("Backup-%1.zip").arg(i).toStdU16String()},
                             {1048576LL * i, 0, 1048576LL * i}, 0});
        }
        if (!source.isEmpty()) {
            auto fixture = mega_service::prepareUploads(mega_service::inspectUploads({std::filesystem::path{source.toStdU16String()}}), false);
            if (fixture.items.size() == 1) {
                files.front() = std::move(fixture.items.front());
                files.front().video = video::snapshot({{"2160p", "HDR10"}, "fixture", {}});
            }
        }
        account.uploadQueue()->suspend(true);
        account.uploadQueue()->enqueue(std::move(files), {&account});
    }
    static void stageInterruptedFolder(AccountController& account, bool fileOnly = false) {
        auto* jobs = account.uploadQueue();
        jobs->suspend(true);
        auto record = std::make_shared<SavedUpload>();
        record->id = QUuid::createUuid().toRfc4122().toHex();
        record->identity = account.identity_;
        record->destination = 45;
        record->folder = "/Fotos";
        record->restored = record->started = true;
        record->file.source = std::filesystem::path{u8"Viaje a Granada"};
        record->file.tree = {{{}, true}, {"Alhambra", true}, {"Alhambra/Jardines.jpg", false, {4194304, 0, 4194304}},
                             {"Alhambra/Patio.jpg", false, {2097152, 0, 2097152}}};
        record->file.part.bytes = 6291456;
        record->receipts = {100, 101, 102};
        if (fileOnly) {
            record->file = {std::filesystem::path{"Panorama.jpg"}, {4194304, 0, 4194304}, 0};
            record->receipts = {102};
        }
        jobs->beginInsertRows({}, 0, 0);
        jobs->jobs_.push_front({{}, std::move(record), true});
        jobs->endInsertRows();
        emit jobs->changed();
    }
    static void exampleDrive(AccountController& account, bool enabled) {
        account.localDriveFixture_ = enabled;
        account.clearNodes();
        if (enabled)
            account.appendNodes({{0x123456789abcULL, QStringLiteral("Fotos"), AccountController::tr("Folder"), true},
                                 {0x23456789abcdULL, QStringLiteral("Manual.pdf"), QStringLiteral("2 MiB"), false}}, {});
    }
    static bool blockUntilStopped(AccountController& account) {
        const auto previousShutdown = account.needsShutdown_;
        account.uploadFixture_ = [](const QString&, core::StopToken stop) {
            QElapsedTimer clock;
            clock.start();
            while (!stop.stop_requested() && clock.elapsed() < 5000) QThread::msleep(1);
            return false;
        };
        return previousShutdown;
    }
    static bool expireDuringUpload(AccountController& account, bool previousShutdown) {
        auto* jobs = account.uploadQueue();
        account.uploadFixture_ = [](const QString&, core::StopToken) { return false; };
        jobs->suspend(false);
        if (!account.uploading()) return false;
        jobs->suspend(true);
        setExample(account, false);
        QElapsedTimer timer;
        timer.start();
        while (jobs->running() && timer.elapsed() < 3000) QCoreApplication::processEvents();
        account.uploadFixture_ = {};
        account.needsShutdown_ = previousShutdown; // The fixture never opened an SDK session.
        setExample(account, true, 1);
        return !jobs->running() && jobs->count() == 4 && !account.queuedUploads();
    }
    static bool matches(const AccountController& account, const QString& expected) {
        if (!account.imported() || account.signedIn() || account.busy() || account.needsShutdown()) return false;
        const auto bytes = account.importedPassword_->bytes();
        return QByteArrayView(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()))
            == expected.toUtf8();
    }
    static void setTemporaryDrive(AccountController& account, const cache::Location& memory) {
        account.cacheLocation_ = memory;
        account.snapshot_ = memory.read();
        account.identity_ = account.snapshot_->identity;
        emit account.stateChanged();
    }
    static void cachedLogin(AccountController& account, int number, const cache::Location& memory,
                            const cache::Location& fresh) {
        setExample(account, true, number);
        const QByteArray password("fixture");
        account.importedPassword_ = std::make_shared<platform::Secret>(
            std::as_bytes(std::span(password.constData(), static_cast<std::size_t>(password.size()))));
        account.signedIn_ = false;
        account.currentFolder_.reset();
        account.cloudRoot_.reset();
        account.cacheLocation_ = memory;
        account.snapshot_ = memory.read();
        account.identity_ = 0;
        account.signInFixture_ = [&account, fresh] {
            account.setProperty("fixtureSignIns", account.property("fixtureSignIns").toInt() + 1);
            ++account.revision_;
            account.busy_ = true;
            emit account.stateChanged();
            account.stop_ = core::StopSource{};
            QTimer::singleShot(account.property("fixtureLoginDelay").toInt(), &account, [&account, fresh] {
                if (account.stop_.stop_requested()) {
                    account.busy_ = false;
                    emit account.stateChanged();
                    return;
                }
                account.busy_ = false;
                account.signedIn_ = true;
                account.mfaRequired_ = false;
                account.cacheLocation_ = fresh;
                account.snapshot_ = fresh.read();
                account.identity_ = account.snapshot_->identity;
                emit account.contentsUpdated();
                account.currentFolder_ = account.cloudRoot_ = 1;
                emit account.stateChanged();
            });
        };
        emit account.stateChanged();
    }
    static void requireCodeOnce(AccountController& account) {
        account.signInFixture_ = [&account, retry = account.signInFixture_] {
            account.busy_ = true;
            emit account.stateChanged();
            QTimer::singleShot(0, &account, [&account, retry] {
                account.busy_ = false;
                account.mfaRequired_ = true;
                account.signInFixture_ = retry;
                emit account.stateChanged();
            });
        };
    }
    static void uploadLookup(AccountController& account, bool renamed = false, int delay = 0, bool folder = false) {
        account.uploadedTargetFixture_ = [renamed, delay, folder](quint64 identity, quint64 node) -> std::optional<mega_service::LinkTarget> {
            if (delay) QThread::msleep(delay);
            if (identity != 42 || (node != 111 && node != 112)) return {};
            mega_service::LinkTarget target{1, node, renamed ? "renamed.zip" : "test.zip", {}, folder};
            if (node == 111) target.publicHandle = 45;
            return target;
        };
    }
    static bool historyOwners() {
        AccountController owner;
        AccountBook book(owner, {});
        auto* offline = static_cast<AccountController*>(owner.createSession());
        auto* online = static_cast<AccountController*>(owner.createSession());
        auto* other = static_cast<AccountController*>(owner.createSession());
        using namespace mega_service;
        const MegaAccountSession::Storage quota{{AccountStatus::success}, 42, 700, 300, 1000};
        const DriveSnapshot snapshot{1, 42, {{{9, RemoteNodeKind::file, "test.pdf", 700}, 1, {}}}};
        const auto cache = cache::Location::temporary(quota, snapshot, {});
        if (!cache.valid()) return false;
        cachedLogin(owner, 41, cache, cache);
        cachedLogin(*offline, 41, cache, cache);
        setExample(*online, true, 41);
        setExample(*other, true, 42);

        const auto session = [](AccountController* a) { return QVariant::fromValue(static_cast<QObject*>(a)); };
        const QVariantList sessions{session(&owner), session(offline), session(other), session(online)};
        const auto destination = [](quint64 identity) {
            return QVariantMap{{"key", QString::fromLatin1(LinkAccount::key(identity))},
                               {"email", "user042@example.test"},
                               {"node", QString::fromStdString(mega_service::MegaAccountSession::encodeNodeHandle(111))}};
        };
        // Same node, misleading email, two offline matches before the live owner.
        if (book.uploadAccount(destination(42), sessions) != 3 ||
            book.uploadAccount(destination(43), sessions) != 2 ||
            book.uploadAccount(destination(44), sessions) != -1) return false;
        cachedLogin(*online, 41, cache, cache);
        return book.uploadAccount(destination(42), sessions) == -1;
    }
    static bool idleTreeSessions() {
        using namespace mega_service;
        AccountController owner;
        AccountBook book(owner, {});
        const MegaAccountSession::Storage quota{{AccountStatus::success}, 42, 700, 300, 1000};
        const DriveSnapshot snapshot{1, 42, {{{9, RemoteNodeKind::file, "test.pdf", 700}, 1, {}}}};
        const auto cache = cache::Location::temporary(quota, snapshot, {});
        if (!cache.valid()) return false;
        QList<AccountController*> drives;
        for (int i = 0; i < 7; ++i) {
            auto* a = static_cast<AccountController*>(owner.createSession());
            cachedLogin(*a, i, cache, cache);
            drives << a;
            if (i == 0) a->signInImported({}); // explicit sign-in
            else book.connectOnDemand(a);
        }
        QCoreApplication::processEvents();
        for (auto* a : drives) if (!a->signedIn()) return false;
        drives[1]->queuedUploads_ = 1;
        book.showContents(drives[2]);
        auto expired = [&](int index) {
            QElapsedTimer timeout;
            timeout.start();
            auto* a = drives[index];
            while (a->signedIn() && timeout.elapsed() < 3500) {
                QCoreApplication::processEvents();
                QThread::msleep(5);
            }
            return !a->signedIn() && !a->busy() && !a->needsShutdown() && a->cached() && !a->canUpload();
        };
        if (!expired(3) || !drives[1]->signedIn() || !drives[2]->signedIn()) return false;
        drives[1]->queuedUploads_ = 0;
        book.showContents(nullptr);
        if (!expired(1) || !expired(4)) return false;
        return drives[0]->signedIn() && drives[2]->signedIn() && drives[5]->signedIn() && drives[6]->signedIn();
    }
    static void discardTemporaryDrive(AccountController& account) { account.clearTemporaryDrive(); }
    static void offlineTree(AccountController& account, const QString& directory, const QString& folderLink = {}) {
        auto data = std::make_shared<cache::Imported>();
        data->nodes = {{"/Archivo de viaje",true,5912743,"H:mock1234",{}},
                       {"/Archivo de viaje/Fotografías",true,5678231,"H:mock2345",folderLink},
                       {"/Archivo de viaje/Fotografías/Panorama.jpg",false,5678231,"H:mock3456","mockABCD"},
                       {"/Archivo de viaje/Itinerario.pdf",false,234512,"H:mock4567",{}},
                       {"/Documentos",true,-1,"H:mock5678",{}}};
        account.cacheLocation_ = {directory, QByteArray(32,'a'), data};
        account.snapshot_ = cache::Summary{account.identity_, 1797242400000LL,
            20LL * 1024 * 1024 * 1024 - account.available_, 20LL * 1024 * 1024 * 1024, 2, 3, 1};
        emit account.stateChanged();
    }
    static void exampleSummary(AccountController& account) {
        account.snapshot_ = cache::Summary{account.identity_, 1797242400000LL,
            20LL * 1024 * 1024 * 1024 - account.available_, 20LL * 1024 * 1024 * 1024, 832, 54, 7};
        emit account.stateChanged();
    }
    static void enterSubfolder(AccountController& a) { a.currentFolder_ = 77; }
    static void setExample(AccountController& account, bool enabled, int number = 0) {
        account.snapshot_.reset();
        account.message_.clear();
        account.signedIn_ = enabled;
        account.identity_ = enabled ? static_cast<std::uint64_t>(number + 1) : 0;
        account.accountName_ = enabled ? QStringLiteral("user@example.test") : QString{};
        account.available_ = enabled ? 15LL * 1024 * 1024 * 1024 : -1;
        if (number) {
            account.accountName_ = QStringLiteral("user%1@example.test").arg(number, 3, 10, QLatin1Char('0'));
            account.available_ -= number * 12345678LL;
        }
        if (number == 1 && enabled)
            account.accountName_ = QStringLiteral("user001.a.very.long.synthetic.mailbox.with.different.width@example.test");
        if (enabled) {
            account.cloudRoot_ = account.currentFolder_ = 1;
        } else {
            account.currentFolder_.reset();
        }
        emit account.stateChanged();
    }
};

struct FolderTest {
    static void offlineWatch(WatchFolder& watch, const QString& change = {}) {
        useFixture(watch.resolver_, true);
        if (!change.isEmpty()) QObject::connect(&watch.resolver_, &PublicFolderController::queuedFiles, &watch, [change] {
            QFile file(change);
            if (file.open(QIODevice::WriteOnly)) file.write("changed during import");
        });
    }
    static bool build(PublicFolderController::Tree& tree) {
        using namespace mega_service;
        using Kind = PublicFolderNodeKind;
        const auto status = PublicFolderController::readTree(tree, {1, Kind::folder, "Archivo de viaje", 0},
            [](std::uint64_t id, std::size_t offset) -> PublicFolderPage {
                if (id == 1 && !offset)
                    return {{PublicFolderStatus::success}, {{2, Kind::folder, "Fotografías", 0}}, 1};
                if (id == 1)
                    return {{PublicFolderStatus::success}, {{3, Kind::folder, "Vídeos", 0},
                        {4, Kind::file, "Itinerario.pdf", 1024}, {5, Kind::file, "itinerario.pdf", 4096}}};
                if (id == 2)
                    return {{PublicFolderStatus::success}, {{6, Kind::file, "Atardecer.jpg", 9728096},
                        {7, Kind::file, "Panorámica.jpg", 2048000}}};
                return {{PublicFolderStatus::success}, {{8, Kind::file, "../ruta.mp4", 125829120},
                    {9, Kind::file, "CON.txt", 1048576}}};
            }, {});
        if (status != PublicFolderStatus::success || tree.size() != 9 || tree[5].name.contains('/') ||
            tree[6].name != QStringLiteral("_CON.txt") || tree[8].name != QStringLiteral("itinerario (2).pdf"))
            return false;
        return true;
    }
    static bool cacheRoundTrip() {
        QTemporaryDir directory;
        if (!directory.isValid()) return false;
        constexpr auto root = "https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA";
        constexpr auto equivalent = "https://mega.app/#F!AAAAAAAA!AAAAAAAAAAAAAAAAAAAAAA";
        constexpr auto branch = "https://mega.nz/#F!AAAAAAAA@CCCCCCCC!AAAAAAAAAAAAAAAAAAAAAA";
        constexpr auto different = "https://mega.nz/folder/AAAAAAAA#BBBBBBBBBBBBBBBBBBBBBA";
        constexpr auto file = "https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA/file/CCCCCCCC";
        PublicFolderController::Tree source, copy;
        if (!build(source)) return false;
        core::StopSource stopped;
        stopped.request_stop();
        {
            FolderCache writer(directory.path());
            writer.write(root, source, stopped.get_token());
            if (writer.available(root)) return false;
            writer.write(root, source, {});
        }
        QDir dir(directory.path());
        const auto files = dir.entryList({"*.tree"}, QDir::Files);
        if (files.size() != 1 || files.at(0).contains("AAAAAAAA")) return false;
        QFile saved(dir.filePath(files.at(0)));
        if (!saved.open(QIODevice::ReadOnly)) return false;
        auto raw = saved.readAll();
        saved.close();
        if (raw.size() < 100 || raw.contains("Archivo de viaje") || raw.contains("Atardecer.jpg") ||
            raw.contains("AAAAAAAA") || raw.contains("mega.nz")) return false;
        FolderCache reader(directory.path());
        if (!reader.available(equivalent) || reader.available(branch) || reader.available(different) ||
            reader.read(root, copy, stopped.get_token()) || reader.read(file, copy, {}) ||
            !reader.read(equivalent, copy, {}) || copy.size() != source.size()) return false;
        for (int i = 0; i < source.size(); ++i) {
            const auto& a = source.at(i);
            const auto& b = copy.at(i);
            if (a.name != b.name || a.handle != b.handle || a.folder != b.folder ||
                a.parent != b.parent || a.depth != b.depth || a.expanded != b.expanded ||
                a.files != b.files || a.end != b.end || a.size != b.size ||
                a.selected != b.selected || a.selectedBytes != b.selectedBytes) return false;
        }
        copy.clear();
        raw.back() = static_cast<char>(raw.back() ^ 1);
        if (!saved.open(QIODevice::WriteOnly) || saved.write(raw) != raw.size()) return false;
        saved.close();
        if (reader.read(root, copy, {}) || !copy.empty()) return false;
        reader.write(root, source, {});
        reader.write(branch, source, {});
        if (!reader.available("https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA/folder/CCCCCCCC") ||
            reader.available(file) || !reader.read(branch, copy, {})) return false;
        QFile other(dir.filePath("other.tree"));
        if (!other.open(QIODevice::WriteOnly)) return false;
        other.close();
        if (!saved.open(QIODevice::ReadWrite) ||
            !saved.setFileTime(QDateTime::currentDateTimeUtc().addDays(-2), QFileDevice::FileModificationTime))
            return false;
        saved.close();
        FolderCache later(directory.path());
        if (later.available(root) || saved.exists() || !other.exists() || !later.available(branch)) return false;
        // A syntactically valid envelope must still pass the SDK tree invariants.
        source[2].handle = source[1].handle;
        later.write(root, source, {});
        if (later.read(root, copy, {})) return false;
        source[2].handle = 6;
        source[1].end = 900;
        later.write(root, source, {});
        if (later.read(root, copy, {})) return false;
        source[1].end = 4;
        source[1].name = "../outside";
        later.write(root, source, {});
        return !later.read(root, copy, {});
    }
    static void useFixture(PublicFolderController& folder, bool enabled, int* calls = nullptr) {
        if (!enabled) { folder.fixture_ = {}; return; }
        folder.fixture_ = [calls](auto& tree, std::string_view link) {
            if (calls) ++*calls;
            using mega_service::PublicFolderStatus;
            return link.find("BBBBBBBB") == std::string_view::npos && build(tree) ?
                PublicFolderStatus::success : PublicFolderStatus::notFound;
        };
    }
    static bool populate(PublicFolderController& folder) {
        PublicFolderController::Tree tree;
        if (!build(tree)) return false;
        folder.replace(std::move(tree), {QByteArrayLiteral("https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA")}, {});
        return folder.fileCount() == 6 && folder.selectedCount() == 6 && folder.rowCount() == 5;
    }
    // Explicit, opt-in live test. Prefer a complete directory. If the share is
    // larger than the test budget, use a small subtree or a single file node.
    static QString boundedSelection(const PublicFolderController& folder, const QString& link,
                                    QList<qint64>& sizes, bool singleFile) {
        constexpr qint64 MiB = 1024 * 1024;
        const auto& nodes = folder.nodes_;
        int best = -1;
        for (int i = 0; i < nodes.size(); ++i) {
            const auto& node = nodes[i];
            if (node.size < 2 * MiB || node.size > 64 * MiB || !node.files || node.files > 32) continue;
            if (best < 0 || (node.folder && !nodes[best].folder) ||
                (node.folder == nodes[best].folder && node.size > nodes[best].size)) best = i;
        }
        if (best < 0) return {};
        if (singleFile && nodes[best].folder) {
            // Keep the sample within the subtree used by the control run so
            // that its digest can be checked against an independent download.
            const auto end = nodes[best].end;
            int file = -1;
            for (int i = best; i < end; ++i)
                if (!nodes[i].folder && (file < 0 || nodes[i].size > nodes[file].size)) file = i;
            if (file < 0 || nodes[file].size < 2 * MiB) return {};
            best = file;
        }
        const auto& selected = nodes[best];
        for (int i = best; i < selected.end; ++i)
            if (!nodes[i].folder) sizes.append(nodes[i].size);
        std::cout << "SDK test bytes " << selected.size << ", files " << selected.files
                  << ", directory " << selected.folder << std::endl;
        if (!best) return link;
        return link + (selected.folder ? QStringLiteral("/folder/") : QStringLiteral("/file/")) +
            QString::fromStdString(mega_service::MegaAccountSession::encodeNodeHandle(selected.handle));
    }

    static bool selectFirst(PublicFolderController& folder, int needed = 1, qint64 minimumBytes = 0) {
        folder.setSelected(0, false);
        for (int i = 0; i < folder.rowCount(); ++i) {
            const auto& node = folder.nodes_[folder.visible_[i]];
            if (node.folder) {
                if (!node.expanded) folder.toggleExpanded(i);
            } else if (node.size >= minimumBytes) {
                folder.setSelected(i, true);
                if (!--needed) return true;
            }
        }
        return false;
    }
};

} // namespace mb2::desktop

namespace {

template<typename Controller, typename Signal>
bool waitForIdle(Controller& controller, Signal changed, int timeoutMs = 19000)
{
    if (!controller.busy()) {
        return true;
    }
    QEventLoop loop;
    QObject::connect(&controller, changed, &loop, [&] {
        if (!controller.busy()) {
            loop.quit();
        }
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    return !controller.busy();
}

bool waitForIdle(mb2::desktop::TransferController& controller)
{
    return waitForIdle(controller, &mb2::desktop::TransferController::queueChanged);
}

bool waitForIdle(mb2::desktop::ProxyController& controller)
{
    return waitForIdle(controller, &mb2::desktop::ProxyController::busyChanged);
}

bool pasteShortcut(QObject* window)
{
    QKeyEvent press(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_V, Qt::ControlModifier);
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
    QCoreApplication::processEvents();
    return press.isAccepted();
}

bool verifyEditor(QObject* window, QQuickItem* field, bool paste)
{
    if (!field || !field->isVisible()) return false;
    auto* pasteItem = field->findChild<QObject*>(QStringLiteral("pasteAction"));
    if (!pasteItem || pasteItem->property("enabled").toBool()) return false;
    const auto position = field->mapToScene(QPointF(18, 15));
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent click{type, position, position, Qt::RightButton,
            type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton, Qt::NoModifier};
        QCoreApplication::sendEvent(window, &click);
    }
    QCoreApplication::processEvents();
    auto* menu = field->findChild<QObject*>(field->objectName() + QStringLiteral("EditMenu"));
    if (!menu || !menu->property("visible").toBool()) {
        std::cerr << "No editor menu: " << field->objectName().toStdString() << '\n';
        return false;
    }
    for (const auto* name : {"undoAction", "redoAction", "cutAction", "copyAction", "pasteAction", "selectAllAction"}) {
        auto* action = menu->findChild<QObject*>(QString::fromLatin1(name));
        if (!action) return false;
        if (paste && qstrcmp(name, "pasteAction") == 0 &&
            (!action->property("enabled").toBool() || !QMetaObject::invokeMethod(action, "triggered"))) return false;
    }
    QMetaObject::invokeMethod(menu, "close");
    QCoreApplication::processEvents();
    return true;
}

QString accountFixture()
{
    QString text = QStringLiteral("\ufeff  user000@example.test  #  p\u00e4ss#word  \r\n");
    for (int i = 1; i < 250; ++i)
        text += QStringLiteral("user%1@example.test#fixture\n").arg(i, 3, 10, QLatin1Char('0'));
    return text + QStringLiteral("USER001@example.test#other\n\nno-address\nbad @example.test#value\nx@example.test#");
}

bool verifyAccountCache(const mb2::desktop::cache::Location& location)
{
    using namespace mb2::mega_service;
    MegaAccountSession::Storage storage{{AccountStatus::success}, 42, 300, 700, 1000};
    DriveSnapshot tree{1, 42, {
        {{3, RemoteNodeKind::file, "canci\u00f3n.flac", 700}, 2, "abCdEF12"},
        {{2, RemoteNodeKind::folder, "Private directory", 0}, 1, {}}}};
    // Parent-first reads encounter folders before all files, including on a one-result search.
    {
        using namespace mb2::desktop;
        DriveSnapshot mixed{1, 42, {
            {{4, RemoteNodeKind::file, "file.bin", 700}, 3, {}},
            {{3, RemoteNodeKind::folder, "nested", -1}, 2, {}},
            {{5, RemoteNodeKind::file, "extra.bin", 50}, 2, {}},
            {{2, RemoteNodeKind::folder, "same", 123}, 1, "First123"},
            {{7, RemoteNodeKind::file, "file.bin", 42}, 6, {}},
            {{6, RemoteNodeKind::folder, "same", 0}, 1, "Other123"},
            {{8, RemoteNodeKind::folder, "empty", -1}, 1, {}}}};
        const auto snapshot = cache::Location::temporary(storage, mixed, {});
        const auto hits = snapshot.find("same", {}, 2, {});
        const auto first = snapshot.find({}, {"First123"}, 1, {});
        const auto nested = snapshot.find("nested", {}, 1, {});
        const auto empty = snapshot.find("empty", {}, 1, {});
        if (!hits || hits->size() != 2 || hits->at(0).bytes != 42 || hits->at(1).bytes != 750 ||
            !first || first->size() != 1 || first->front().bytes != 750 ||
            !nested || nested->size() != 1 || nested->front().bytes != 700 ||
            !empty || empty->size() != 1 || empty->front().bytes != 0) return false;
        AccountController owner;
        AccountBook book(owner, {});
        AccountTest::setExample(owner, true, 42);
        AccountTest::setTemporaryDrive(owner, snapshot);
        book.showContents(&owner);
        book.searchFiles(QStringLiteral("same"));
        QElapsedTimer timer;
        timer.start();
        while ((book.loadingDrive() || book.searching()) && timer.elapsed() < 3000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        auto* model = book.drive();
        const auto roles = model->roleNames();
        if (model->rowCount() != 3 || model->index(0,0).data(roles.key("sdkId")).toULongLong() != 2 ||
            model->index(1,0).data(roles.key("nodeBytes")).toLongLong() != 42 ||
            model->index(2,0).data(roles.key("sizeLabel")).toString() != QLocale{}.formattedDataSize(0) ||
            book.matches().size() != 2 || book.matches().at(1).toMap().value("size").toString() !=
                model->index(0,0).data(roles.key("sizeLabel")).toString()) return false;
        // A legacy folder must resolve uniquely in the refreshed drive. A
        // supplied private handle is never replaced by a same-name sibling.
        const auto checkFolder = [&](const QString& name, const QString& handle, bool expected) {
            AccountTest::offlineTree(owner, location.directory);
            book.showContents(&owner);
            timer.restart();
            while (book.loadingDrive() && timer.elapsed() < 2000) QCoreApplication::processEvents();
            const auto folder = model->index(0,0);
            if (!folder.isValid() || !model->setData(folder, "/" + name, roles.key("fullPath")) ||
                !model->setData(folder, handle, roles.key("handleId"))) return false;
            const auto preview = book.selectNodes({folder}, true);
            if (!preview.value("cached").toBool() || !preview.value("folder").toBool() ||
                !preview.value("token").toString().isEmpty()) return false;
            AccountTest::setTemporaryDrive(owner, snapshot);
            QVariantMap verified;
            bool finished = false;
            const auto observer = QObject::connect(&book, &AccountBook::selectionRefreshed, [&](const QVariantMap& request) {
                verified = request;
                finished = true;
            });
            book.showContents(&owner, {}, {}, true);
            timer.restart();
            while (!finished && timer.elapsed() < 2000) QCoreApplication::processEvents();
            QObject::disconnect(observer);
            return finished && !verified.value("token").toString().isEmpty() == expected;
        };
        const auto folderId = QStringLiteral("H:") + QString::fromStdString(MegaAccountSession::encodeNodeHandle(8));
        if (!checkFolder("empty", folderId, true) || !checkFolder("empty", {}, true) ||
            !checkFolder("same", {}, false) || !checkFolder("empty", "H:mock1234", false)) return false;
        std::cout << "Legacy folders: exact handle, implicit parent, ambiguous name and replaced ID passed\n";
        mixed.nodes.front().node.bytes = std::numeric_limits<qint64>::max();
        const auto huge = cache::Location::temporary(storage, mixed, {}).find({}, {"First123"}, 1, {});
        if (!huge || huge->size() != 1 || huge->front().bytes != -1) return false;
        std::cout << "Folder totals: nested, duplicate names, limited search, empty, overflow and root sort passed\n";
    }
    const auto memory = mb2::desktop::cache::Location::temporary(storage, tree, {});
    if (!memory.valid() || memory.persistent() || !memory.read() || memory.read()->identity != 42 ||
        memory.erase() || memory.replace(storage, tree, {})) return false;
    const auto live = memory.find({}, {"abCdEF12", "Other123"}, 10, {});
    if (!live || live->size() != 1 || live->front().sdkId != 3 || live->front().parentId != 2 ||
        live->front().path != QStringLiteral("/Private directory/canción.flac")) return false;
    {
        using namespace mb2::desktop;
        AccountController root;
        AccountBook book(root, {});
        auto* child = static_cast<AccountController*>(root.createSession());
        for (auto* session : {&root, child}) {
            AccountTest::setExample(*session, true, 42);
            AccountTest::setTemporaryDrive(*session, memory);
            book.showContents(session);
            book.searchFiles(QStringLiteral(".flac"));
            QEventLoop wait;
            QObject::connect(&book, &AccountBook::searchChanged, &wait, &QEventLoop::quit);
            QTimer::singleShot(3000, &wait, &QEventLoop::quit);
            if (book.searching()) wait.exec();
            if (book.searching() || book.matches().size() != 1 || book.drive()->rowCount() != 1 ||
                book.matchAccount(0) != session || book.matchAccount(1) || book.matchAccount(-1)) return false;
            QModelIndex found;
            const auto connection = QObject::connect(&book, &AccountBook::revealNode, &wait, [&](const QModelIndex& item) {
                found = item;
                wait.quit();
            });
            book.showContents(session, {0});
            book.cancelSearch();
            if (book.loadingDrive()) wait.exec();
            QObject::disconnect(connection);
            if (!found.isValid() || found.data().toString() != QStringLiteral("canción.flac")) return false;
            book.searchFiles(QStringLiteral(".flac"));
            if (book.searching()) wait.exec();
            if (book.matches().size() != 1) return false;
            AccountTest::discardTemporaryDrive(*session);
            if (session->cached() || !book.matches().isEmpty() || book.drive()->rowCount() != 0) return false;
        }
    }
    {
        using namespace mb2::desktop;
        AccountController root;
        AccountBook book(root, {});
        auto* child = static_cast<AccountController*>(root.createSession());
        AccountTest::setExample(root, true, 2);
        AccountTest::setExample(*child, true, 3);
        AccountTest::offlineTree(root, location.directory);
        AccountTest::offlineTree(*child, location.directory, "Other123");
        QEventLoop wait;
        QObject::connect(&book, &AccountBook::searchChanged, &wait, &QEventLoop::quit);
        QTimer::singleShot(3000, &wait, &QEventLoop::quit);
        book.searchFiles(".");
        if (book.searching()) wait.exec();
        if (book.matches().size() != 4) return false;
        book.showContents(&root, {0, 3});
        if (book.loadingDrive() || book.driveSelection()->hasSelection()) return false;
        book.copyMatches({0, 1, 2, 3}, true);
        if (QGuiApplication::clipboard()->text() != "user002@example.test\nuser003@example.test") return false;
        book.copyMatches({0, 2, 99}, false);
        if (QGuiApplication::clipboard()->text() != "user002@example.test\nuser003@example.test") return false;
        book.searchFiles("Links: https://mega.nz/file/mockABCD#not-a-real-key\n"
                         "https://mega.nz/#!mockABCD!same https://mega.co.nz/#F!Other123!dummy "
                         "https://mega.nz/folder/Other123#other https://mega.nz/file/mockabcd#different "
                         "https://wrongmega.nz/file/invalid0#ignore https://mega.nz/file/invalidXX#ignore");
        if (book.searching()) wait.exec();
        if (book.matches().size() != 3 || !book.searchStatus().endsWith("2 / 3") ||
            book.matches().at(0).toMap().value("publicId") != "mockABCD" ||
            book.matches().at(1).toMap().value("publicId") != "Other123" ||
            !book.matches().at(1).toMap().value("folder").toBool() ||
            book.matches().at(1).toMap().value("size").toString() != QLocale{}.formattedDataSize(5678231) ||
            QJsonDocument::fromVariant(book.matches()).toJson().contains("not-a-real-key")) return false;
        AccountTest::setExample(*child, true, 4);
        if (book.matchAccount(1)) return false;
        book.cancelSearch();
        std::cout << "Saved search: mixed accounts, email copy, link batches, case, duplicates and stale results passed\n";
    }
    auto info = location.replace(storage, tree, {});
    if (!info || info->files != 1 || info->folders != 1 || info->links != 1 || info->free() != 300) return false;
    QFile file(location.fileName());
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto bytes = file.readAll();
    file.close();
    if (bytes.contains("Private directory") || bytes.contains(".flac") || bytes.contains("abCdEF12")) return false;
    mb2::core::StopSource cancelled;
    cancelled.request_stop();
    if (location.replace(storage, tree, cancelled.get_token()) ||
        mb2::desktop::cache::Location::temporary(storage, tree, cancelled.get_token()).valid()) return false;
    tree.nodes.front().parent = 77;
    if (location.replace(storage, tree, {})) return false;
    tree.nodes.front().parent = 2;
    tree.identity = 9;
    if (location.replace(storage, tree, {})) return false;
    tree.identity = 42;
    const auto found = location.find(QStringLiteral("CANC"), {}, 10, {});
    if (!found || found->size() != 1 || found->front().path != QStringLiteral("/Private directory/canci\u00f3n.flac")) return false;
    const auto savedFolder = location.find("directory", {}, 1, {});
    if (!savedFolder || savedFolder->size() != 1 || savedFolder->front().bytes != 700 ||
        location.find("directory", {}, 1, cancelled.get_token())) return false;
    auto damage = [&](qsizetype offset) {
        if (!file.open(QIODevice::ReadWrite) || !file.seek(offset) || !file.putChar(bytes.at(offset) ^ 1)) return false;
        file.close();
        return true;
    };
    if (!damage(bytes.size() - 1) || location.find({}, {}, 10, {}) || !damage(1) || location.read()) return false;
    if (!location.replace(storage, DriveSnapshot{1, 42, {}}, {})) return false;
    const auto empty = location.find({}, {}, 10, {});
    if (!empty || !empty->isEmpty()) return false;
    return location.replace(storage, tree, {}).has_value();
}

// Synthetic Java ObjectOutputStream fixture. Two fictitious accounts, two nodes,
// two public handles differing in case, one known quota and one allocation exclusion.
bool stageDoctor(const QTemporaryDir& fixture, bool protect = false)
{
    const auto data = qUncompress(QByteArray::fromBase64(
        "AAASVHja7ZZLTBNBGMe/0kKQEi169UECMZbAblqQRAkpBULALBBpMARO0+30ud1ZZ2dpfcR48ZFgIkY8GDUST2pqvHhQ4+PKQb15"
        "FRNNPJiaeNWLM31QgQZq4o1t0t2Znf3/v/m+mfllAVzeXB7qTQqHk2geSRZLaJJKdNWiFOtMGlprjiIzPo6MyO1Pe+9d8fY7wTkG"
        "bhPH0nxsHJmpMWgu9ULxRJTNQWOpazLwzSnCXRbucsVd3uTeHipq+rIGAOzh//0WLcu3n9yafCoTCPrvHGN1AAUnD09Q+jePQ73K"
        "4sxNb38dOEagSSMoMoJURmiWwpGqThpRU6Y0hXmbIp0pvBudftjZuZL8zj0UcJlndJWBXL0UBbW8Tt0e4gJeCT73nlojtk8QPYoS"
        "VEjxVf+30Lm3blEECl01Wwjt84MPlh4Pz54vao9uoQ2GTS5V2UkLWzgitHFK9MRZTHn2Q1Zg6gvPfoxvMYYY5l69NXhNZnQU1vDf"
        "Zt2rT188SZNH5RWFwACAeRoucGdx3WU/2/oZA4+OMwM4i9KGhiWGTcagQdza/AxaLBPTDYPNhcH88uv8sxs+w8gCuH7asLBhYcNi"
        "B8CiafR4MKxGcNTn54dqX+lQaUiPSZPhJFZZ3+KHmfse06uVi+ziW2935S2F6LG+ha+L7663rfJFPQH180izxKJ6Ki9NWOkwppdz"
        "tw64lz4vrC0X/zVXZ1KLfCqBkljOL7/Kv8lJ6dQ8j9pSMRwkRMNIf99KL368++sHDzxbDmysy6rbEgl3iXmLhk9cOAcbiv6FavQ4"
        "itC7ZEPPhp4NvR0AvUbE4RAM14w8Z3VIeTYyioHL528d5AGCg0PDSAQo08dZ/btMHiGMcC40RIkWwbQIIsUGkQ0iG0Q7AESbqfI/"
        "P64cKwWewHSJJx3bHDcloadwpLBr6l7+7ogqxjWncKs2TyP7ByEQnBI="));
    QDataStream input(data);
    // JDK 25 reference for the synthetic objects below, password "Café-2026!".
    // PBEKeySpec + Cipher.getInstance("AES"), digest over all five ciphertexts.
    const auto testKey = QByteArray::fromHex("03bcfed6da75233ced0ae8194f659f363bd7b21bb86ea718d97bfba6ff9ac23c");
    QCryptographicHash ciphertext(QCryptographicHash::Sha256);
    for (auto file : {"accounts", "nodes", "public_links", "free_space_cache", "excluded_accounts"}) {
        QByteArray payload;
        input >> payload;
        if (protect) {
            std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
            QByteArray encrypted(payload.size() + EVP_MAX_BLOCK_LENGTH, Qt::Uninitialized);
            auto* p = reinterpret_cast<unsigned char*>(encrypted.data());
            int n = 0, tail = 0;
            if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_ecb(), nullptr,
                    reinterpret_cast<const unsigned char*>(testKey.constData()), nullptr) != 1 ||
                EVP_EncryptUpdate(ctx.get(), p, &n, reinterpret_cast<const unsigned char*>(payload.constData()),
                                  static_cast<int>(payload.size())) != 1 ||
                EVP_EncryptFinal_ex(ctx.get(), p + n, &tail) != 1) return false;
            payload = encrypted.first(n + tail);
            ciphertext.addData(payload);
        }
        QFile output(fixture.filePath("megadoctor_" + QString::fromLatin1(file)));
        if (payload.isEmpty() || !output.open(QIODevice::WriteOnly) || output.write(payload) != payload.size()) return false;
    }
    return input.atEnd() && (!protect ||
        ciphertext.result().toHex() == "7de6e9344ccc733bcdfa6ef136314b618af6f5ff778532ca2497757c7687cafe");
}

bool verifyPrivateQueue([[maybe_unused]] const QTemporaryDir& profile)
{
    const auto reject = [](int at) { std::cerr << "Private fixture failure at line " << at << "\n"; return false; };
    using namespace mb2;
    using namespace mb2::desktop;
    QTemporaryDir directory;
    if (!directory.isValid()) return reject(__LINE__);
    DesktopPreferences prefs(directory.filePath("local.ini"));
    if (!prefs.setDestination(QUrl::fromLocalFile(directory.path()))) return reject(__LINE__);
    const auto database = std::filesystem::path{directory.filePath("private.sqlite3").toStdU16String()};
    const auto role = [](TransferController& transfers, int row, const char* name) {
        return transfers.data(transfers.index(row), transfers.roleNames().key(name));
    };
    struct Cleanup {
        std::filesystem::path database;
        ~Cleanup() {
            try {
                persistence::TransferStore store(database);
                for (const auto& job : store.downloads())
                    (void)platform::eraseCredential({platform::CredentialKind::transferLink, job.transferId});
                for (const auto& job : store.recent(10))
                    (void)platform::eraseCredential({platform::CredentialKind::transferLink, job.transferId});
                for (const auto& id : store.dismissedLinks())
                    (void)platform::eraseCredential({platform::CredentialKind::transferLink, id});
            } catch (...) {}
        }
    } cleanup{database};
    {
        const auto db = database.parent_path() / "linked.sqlite3";
        Cleanup guard{db};
        AccountController owner;
        AccountTest::setExample(owner, true, 4);
        const auto selected = owner.downloadAccount();
        const QByteArray file = "https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        const QByteArray folder = "https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA";
        const auto fileJob = selected.wrap(file);
        auto link = fileJob.toStdString();
        std::string_view view{link};
        auto invalid = view.substr(0, view.size() - file.size());
        if (!selected.valid() || LinkAccount::peel(invalid) ||
            DownloadScope::from(view).storage != LinkAccount::key(selected.identity) ||
            !LinkAccount::peel(view) || view != file.toStdString()) return reject(__LINE__);
        {
            DesktopPreferences local(directory.filePath("choice.ini"));
            local.setDownloadAccount(owner.downloadKey());
            local.setDownloadAccount(owner.accountName());
            if (local.downloadAccount().size() != 32) return reject(__LINE__);
        }
        if (DesktopPreferences(directory.filePath("choice.ini")).downloadAccount() != owner.downloadKey())
            return reject(__LINE__);
        {
            TransferController queue(db);
            queue.suspendAll(true);
            queue.setPreferences(prefs);
            PublicFolderController picker;
            picker.setTransferController(queue);
            if (!waitForIdle(queue) || !picker.selectDownloadAccount(&owner) ||
                !FolderTest::populate(picker) || !FolderTest::selectFirst(picker) ||
                !picker.queue(prefs.destination(), true) || !waitForIdle(queue) ||
                queue.queuedCount() != 1 || !role(queue, 0, "transferDetail").toString().contains(selected.email))
                return reject(__LINE__);
            if (!queue.enqueueFolder(prefs.destination(), {{0, "sample.bin", 0, file}}, true, selected) ||
                !waitForIdle(queue) || queue.queuedCount() != 2) return reject(__LINE__);
            const auto saved = persistence::TransferStore{db}.downloads();
            if (saved.size() != 2 || std::ranges::any_of(saved, [](const auto& job) {
                return job.route != persistence::DownloadRoute::standard || job.directFirst;
            })) return reject(__LINE__);
            AccountTest::setExample(owner, false);
            if (picker.selectDownloadAccount(&owner) || !picker.selectDownloadAccount(nullptr)) return reject(__LINE__);
            queue.requestShutdown();
            if (!waitForIdle(queue)) return reject(__LINE__);
        }
        {
            TransferController queue(db);
            if (!waitForIdle(queue) || queue.queuedCount() != 2 || queue.rowCount() != 2) return reject(__LINE__);
            for (int i = 0; i != 2; ++i) {
                if (!role(queue, i, "canRetry").toBool() ||
                    !role(queue, i, "transferDetail").toString().contains(selected.email)) return reject(__LINE__);
                queue.copyOriginal(i);
                if (!waitForIdle(queue) || QGuiApplication::clipboard()->text().toUtf8() != (i ? file : folder))
                    return reject(__LINE__);
            }
            queue.suspendAll(true);
            queue.resumeAccount(4);
            if (!role(queue, 0, "canRetry").toBool()) return reject(__LINE__);
            queue.resumeAccount(selected.identity);
            if (role(queue, 0, "canRetry").toBool() || role(queue, 1, "canRetry").toBool()) return reject(__LINE__);
            queue.cancelDownloads();
            if (!waitForIdle(queue) || queue.queuedCount()) return reject(__LINE__);
            queue.retry(1);
            if (!waitForIdle(queue) || queue.queuedCount() != 1) return reject(__LINE__);
            queue.suspendAll(false);
            if (!waitForIdle(queue) || queue.queuedCount() != 1 || QFile::exists(directory.filePath("sample.bin")))
                return reject(__LINE__);
            queue.cancelDownloads();
            if (!waitForIdle(queue)) return reject(__LINE__);
        }
        std::cout << "Account downloads: protected links, restart, exact session, retry and clipboard passed\n";
    }
    QStringList ids;
    {
        TransferController queue(database);
        queue.suspendAll(true);
        queue.setPreferences(prefs);
        AccountController account;
        AccountBook book(account, directory.filePath("accounts.ids"));
        book.setTransferController(queue);
        AccountTest::setExample(account, true, 4);
        AccountTest::offlineTree(account, directory.path());
        book.showContents(&account);
        for (int i = 0; i < 250 && book.loadingDrive(); ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(3);
        }
        auto* model = book.drive();
        const auto top = model->index(0,0);
        const auto sub = model->index(0,0,top);
        const auto photo = model->index(0,0,sub);
        const auto itinerary = model->index(1,0,top);
        const auto empty = model->index(1,0);
        const auto mark = [model](QModelIndex item, quint64 id, quint64 parent) {
            const auto roles = model->roleNames();
            return model->setData(item, true, roles.key("remote")) &&
                   model->setData(item, id, roles.key("sdkId")) &&
                   model->setData(item, parent, roles.key("parentId"));
        };
        if (!waitForIdle(queue) || book.loadingDrive() || !top.isValid() || !photo.isValid() ||
            !book.selectNodes({photo}).isEmpty() || !mark(top, 101, 1) || !mark(sub, 102, 101) ||
            !mark(photo, 103, 102) || !mark(itinerary, 104, 101) || !mark(empty, 105, 1)) return reject(__LINE__);
        const auto token = book.selectNodes({photo,top,empty}).value("token").toString();
        if (token.isEmpty() || !book.actOnNodes(token, "download", {}, nullptr, -1) ||
            book.actOnNodes(token, "download", {}, nullptr, -1) || queue.rowCount() != 3 ||
            !waitForIdle(queue) || queue.queuedCount() != 3 || !queue.needsAccount(5) ||
            queue.needsAccount(6)) return reject(__LINE__);
        const auto entries = persistence::TransferStore(database).downloads();
        if (entries.size() != 3 || entries[0].destination != database.parent_path() / u8"Archivo de viaje" /
                u8"Fotografías" / "Panorama.jpg" || entries[2].destination.filename() != "Documentos") return reject(__LINE__);
        for (int row = 0; row < 3; ++row) {
            const auto& job = entries[row];
            ids.append(QString::fromStdString(job.transferId));
            if (!job.privateNode || job.route != persistence::DownloadRoute::standard ||
                role(queue, row, "canCopyOriginal").toBool()) return reject(__LINE__);
            const auto saved = platform::readCredential({platform::CredentialKind::transferLink, job.transferId});
            const auto bytes = saved.secret.bytes();
            if (saved.status != platform::CredentialStatus::success || bytes.empty()) return reject(__LINE__);
            const auto decoded = PrivateDownloadItem::decode({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            if (!decoded || decoded->node.handle != static_cast<std::uint64_t>(103 + row) || decoded->depth != 2 - row ||
                decoded->node.folder != (row == 2) || decoded->account != account.accountName() ||
                decoded->node.identity != 5 || (row == 0 && decoded->node.size != 5678231)) return reject(__LINE__);
        }
        queue.requestShutdown();
        if (!waitForIdle(queue)) return reject(__LINE__);
    }
    {
        TransferController queue(database);
        if (!waitForIdle(queue) || queue.rowCount() != 3 || queue.queuedCount() != 3) return reject(__LINE__);
        for (int i = 0; i < 3; ++i)
            if (!role(queue, i, "canRetry").toBool() || role(queue, i, "canCopyOriginal").toBool() ||
                !role(queue, i, "transferDetail").toString().contains("user004@example.test")) return reject(__LINE__);
        if (QFileInfo::exists(directory.filePath("Archivo de viaje")) ||
            QFileInfo::exists(directory.filePath("Documentos"))) return reject(__LINE__);
        queue.suspendAll(true);
        queue.resumeAccount(4);
        if (!role(queue, 0, "canRetry").toBool()) return reject(__LINE__);
        queue.resumeAccount(5);
        if (role(queue, 0, "canRetry").toBool()) return reject(__LINE__);
        queue.cancelDownloads();
        if (!waitForIdle(queue) || queue.queuedCount() != 0 || queue.history()->rowCount() != 3) return reject(__LINE__);
    }
    {
        TransferController queue(database);
        if (!waitForIdle(queue) || queue.rowCount() != 3 || !role(queue, 0, "canRetry").toBool() ||
            role(queue, 0, "canCopyOriginal").toBool()) return reject(__LINE__);
        // A failed replacement must keep its original result, with no second
        // job in memory or on disk. A second click cannot bypass the first.
        const auto original = persistence::TransferStore(database).visibleResults().front().transferId;
        auto rejected = [&] {
            queue.retry(0);
            queue.retry(0);
            if (!waitForIdle(queue) || queue.rowCount() != 3 || queue.queuedCount() ||
                !role(queue, 0, "canRetry").toBool() || queue.message().isEmpty()) return false;
            persistence::TransferStore store(database);
            return store.visibleResults().size() == 3 && store.visibleResults().front().transferId == original &&
                store.downloads().empty() && store.recent(10).size() == 3 &&
                platform::readCredential({platform::CredentialKind::transferLink, original}).status ==
                    platform::CredentialStatus::success;
        };
        {
            namespace sql = persistence::sqlite;
#ifdef Q_OS_WIN
            auto vault = sql::open(std::filesystem::path{profile.filePath("protected-items.sqlite3").toStdU16String()});
            sql::execute(vault.get(), "CREATE TRIGGER deny_new BEFORE INSERT ON protected_item "
                                      "BEGIN SELECT RAISE(ABORT,'test'); END");
            if (!rejected()) return reject(__LINE__);
            sql::execute(vault.get(), "DROP TRIGGER deny_new");
#endif
            auto db = sql::open(database);
            sql::execute(db.get(), "CREATE TRIGGER deny_ready BEFORE UPDATE OF state ON queued_download "
                                   "WHEN NEW.state=1 BEGIN SELECT RAISE(ABORT,'test'); END");
            if (!rejected()) return reject(__LINE__);
            sql::execute(db.get(), "DROP TRIGGER deny_ready");
        }
        queue.retry(0);
        if (!waitForIdle(queue) || queue.rowCount() != 3 || queue.queuedCount() != 1) return reject(__LINE__);
        queue.cancelDownloads();
        if (!waitForIdle(queue)) return reject(__LINE__);
        queue.dismissFinished();
        if (!waitForIdle(queue) || queue.rowCount()) return reject(__LINE__);
        if (!queue.message().isEmpty() || !queue.historyMessage().isEmpty()) return reject(__LINE__);
    }
    // Check both the three originals and the retried transfer after a full restart.
    persistence::TransferStore result(database);
    const auto history = result.recent(10);
    if (history.size() != 4 || !result.downloads().empty() || !result.visibleResults().empty() ||
        !result.dismissedLinks().empty()) return reject(__LINE__);
    for (const auto& entry : history) {
        ids.removeAll(QString::fromStdString(entry.transferId));
        const auto status = platform::readCredential({platform::CredentialKind::transferLink, entry.transferId}).status;
        if (entry.hasLink || status != platform::CredentialStatus::notFound) {
            std::cerr << "Retired private reference / linked " << entry.hasLink << " / vault " << static_cast<int>(status) << "\n";
            return reject(__LINE__);
        }
    }
    if (!ids.isEmpty()) return reject(__LINE__);
    std::cout << "Private downloads: nested selection, empty folders, restart, sign-in isolation, failed replacement, retry and cleanup passed\n";
    return true;
}

bool verifyDoctor()
{
    using namespace mb2::desktop;
    QTemporaryDir source, target;
    if (!source.isValid() || !target.isValid() || !stageDoctor(source)) return false;
    const auto folder = QUrl::fromLocalFile(source.path());
    const auto path = target.filePath("accounts.ids");
    const auto before = doctor::fingerprint(source.path());
    const auto wait = [](AccountBook& book) { return waitForIdle(book, &AccountBook::changed); };
    {
        AccountController root;
        AccountBook book(root, path);
        QTemporaryDir protectedSource;
        if (!protectedSource.isValid() || !stageDoctor(protectedSource, true)) return false;
        const auto locked = QUrl::fromLocalFile(protectedSource.path());
        const auto contents = doctor::fingerprint(protectedSource.path());
        const auto passphrase = QStringLiteral("Caf\u00e9-2026!");
        book.previewDoctor(locked, {});
        if (!wait(book) || !book.doctorPasswordRequired() || book.count()) return false;
        book.unlockDoctor("incorrect", {});
        if (!wait(book) || !book.doctorPasswordRequired() || book.message().isEmpty() || book.count()) return false;
        book.unlockDoctor(passphrase, {});
        if (!wait(book) || book.doctorPasswordRequired() || book.count() != 2 ||
            doctor::fingerprint(protectedSource.path()) != contents) return false;
        QFile last(protectedSource.filePath("megadoctor_excluded_accounts"));
        if (!last.open(QIODevice::ReadWrite) || !last.resize(last.size() - 1)) return false;
        last.close();
        book.apply(true);
        if (!wait(book) || book.count() || QFile::exists(path)) return false;
        book.previewDoctor(locked, {});
        if (!wait(book) || !book.doctorPasswordRequired()) return false;
        book.unlockDoctor(passphrase, {});
        if (!wait(book) || !book.doctorPasswordRequired() || book.count() || QFile::exists(path)) return false;
        if (!last.remove() || !QFile::copy(source.filePath("megadoctor_excluded_accounts"), last.fileName())) return false;
        book.unlockDoctor(passphrase, {});
        if (!wait(book) || !book.doctorPasswordRequired() || book.count()) return false;
        book.clear();
        book.unlockDoctor(passphrase, {});
        if (book.busy() || book.doctorPasswordRequired()) return false;
        book.previewDoctor(folder, {});
        if (!wait(book) || book.count() != 2 || QFile::exists(path)) return false;
        QFile damaged(source.filePath("megadoctor_nodes"));
        if (!damaged.open(QIODevice::WriteOnly) || damaged.write("bad") != 3) return false;
        damaged.close();
        book.apply(true);
        if (!wait(book) || book.count() || QFile::exists(path)) return false;
        book.previewDoctor(folder, {});
        if (!wait(book) || book.count() || book.message().isEmpty() || !stageDoctor(source)) return false;
        book.previewDoctor(folder, {});
        if (!wait(book) || book.count() != 2) return false;
        book.apply(true);
        if (!wait(book) || !book.message().isEmpty() || doctor::fingerprint(source.path()) != before) return false;
    }
    QFile index(path);
    if (!index.open(QIODevice::ReadOnly)) return false;
    auto encrypted = index.readAll();
    index.close();
    if (!encrypted.startsWith("MB2BOOK1") || encrypted.contains("test#") || encrypted.contains("example.test") ||
        encrypted.contains("abcdAb12") || encrypted.contains("Viaje")) return false;
    const auto key = encrypted.mid(8,32);
    struct Cleanup {
        QByteArray key;
        ~Cleanup() { (void)mb2::platform::eraseCredential({mb2::platform::CredentialKind::importedAccount, {key.constData(),32}}); }
    } cleanup{key};
    AccountController root;
    AccountBook book(root, path);
    book.load();
    if (!wait(book) || !book.canSave()) return false;
    QVariantList sessions;
    for (auto* a : root.findChildren<AccountController*>()) {
        sessions.append(QVariant::fromValue(a));
        const auto first = a->accountName() == "user@example.test";
        if (!AccountTest::matches(*a, first ? QStringLiteral("test#🔑1") : QStringLiteral("test#2")) ||
            a->displayedFree() != (first ? 456 : -1) || a->allocationExcluded() != first || !a->cached() || a->canUpload()) return false;
    }
    if (sessions.size()!=2) return false;
    const auto show = [&](QObject* session) {
        book.showContents(session);
        QElapsedTimer timer;
        timer.start();
        while (book.loadingDrive() && timer.elapsed() < 5000) QCoreApplication::processEvents();
        return !book.loadingDrive() && !book.driveError();
    };
    QObject* first = sessions[0].value<QObject*>();
    QObject* second = sessions[1].value<QObject*>();
    if (first->property("accountName").toString() != "user@example.test") std::swap(first, second);
    book.showContents(second);
    if (!show(first) || book.drive()->rowCount() != 1 || book.passwordFor(first) != QStringLiteral("test#🔑1")) return false;
    auto folderIndex = book.drive()->index(0,0);
    auto child = book.drive()->index(0,0,folderIndex);
    if (!child.isValid() || folderIndex.data().toString() != "Viaje" || child.data().toString() != QStringLiteral("🎬.mkv")
        || book.openParent(child,false)) return false;
    book.copyItems({child},"paths");
    if (QGuiApplication::clipboard()->text() != QStringLiteral("/Viaje/🎬.mkv") || !show(second) ||
        book.drive()->index(0,0).data().toString() != "Fotos") return false;
    book.showContents(nullptr);
    if (book.drive()->rowCount()) return false;
    book.previewDoctor(folder,sessions);
    if (!wait(book) || book.count()) return false;
    for (auto link : {"https://mega.nz/file/abcdAb12#dummy", "https://mega.nz/#F!ABCDab12!dummy", "🎬.mkv"}) {
        book.searchFiles(QString::fromUtf8(link));
        QElapsedTimer timer;
        timer.start();
        while (book.searching() && timer.elapsed() < 5000) QCoreApplication::processEvents();
        const auto expected = QByteArrayView(link).contains("ABCD") ? QStringLiteral("/Fotos") : QStringLiteral("/Viaje/🎬.mkv");
        if (book.searching() || book.matches().size() != 1 || book.matches().front().toMap().value("path") != expected) return false;
    }
    book.preview(QStringLiteral("USER@example.test#cambio#🔑  "), sessions);
    if (book.count() || book.updateCount() != 1) return false;
    book.apply(true);
    if (book.busy() || book.passwordFor(first) != QStringLiteral("test#🔑1")) return false;
    book.apply(false, true);
    if (!wait(book) || book.updateCount() || book.passwordFor(first) != QStringLiteral("cambio#🔑  ") ||
        book.passwordFor(second) != "test#2" || doctor::fingerprint(source.path()) != before) return false;
    {
        AccountController again;
        AccountBook changed(again, path);
        changed.load();
        if (!wait(changed) || !changed.canSave() || again.findChildren<AccountController*>().size() != 2) return false;
        int verified = 0;
        for (auto* a : again.findChildren<AccountController*>()) {
            if (a->accountName() != "user@example.test") continue;
            if (changed.passwordFor(a) != QStringLiteral("cambio#🔑  ") || a->displayedFree() != 456 ||
                !a->allocationExcluded() || !a->cached() || !a->remembered()) return false;
            ++verified;
        }
        if (verified != 1 || !index.open(QIODevice::ReadOnly)) return false;
        encrypted = index.readAll();
        index.close();
        if (encrypted.contains("cambio")) return false;
    }
    encrypted.back() ^= 1;
    const auto broken = target.filePath("corrupt.ids");
    QFile other(broken);
    if (!other.open(QIODevice::WriteOnly) || other.write(encrypted) != encrypted.size()) return false;
    other.close();
    AccountController scratch;
    AccountBook corrupt(scratch, broken);
    corrupt.load();
    if (!wait(corrupt) || corrupt.canSave() || !scratch.findChildren<AccountController*>().isEmpty()) return false;
    book.removeMany(sessions);
    if (!wait(book) || QFileInfo(path).size() != 0 || doctor::fingerprint(source.path()) != before ||
        mb2::platform::readCredential({mb2::platform::CredentialKind::importedAccount,
            {key.constData(),32}}).status != mb2::platform::CredentialStatus::notFound) return false;
    std::cout << "MegaDoctor: preview, changed and corrupt sources, encrypted round trip, offline link lookup, removal passed\n";
    return true;
}

bool verifyAccountLinks()
{
    using namespace mb2::desktop;
    using namespace mb2::mega_service;
    std::atomic_int calls = 0;
    AccountController root;
    auto* second = static_cast<AccountController*>(root.createSession());
    auto* third = static_cast<AccountController*>(root.createSession());
    AccountController outside;
    AccountLinks links(root);
    const auto wait = [&] { return waitForIdle(links, &AccountLinks::changed); };
    const auto bad = [](const char* reason) { std::cerr << "Account links: " << reason << '\n'; return false; };
    const QVariantList group{QVariant::fromValue(&root), QVariant::fromValue(second), QVariant::fromValue(third)};
    AccountTest::setExample(root, true, 1);
    AccountTest::setExample(*second, true, 2);
    AccountTest::setExample(outside, true, 6);
    if (links.review({QVariant::fromValue(&outside)}, false) || links.review({}, true)) return bad("foreign session");
    if (!links.review(group, true) || links.ready() || links.busy() || links.message().isEmpty())
        return bad("signed-out row");
    links.reset();
    AccountTest::setExample(*third, true, 3);
    const auto change = [&](const DriveLinkBatch& job) {
        ++calls;
        LinkResult outcome{{AccountStatus::success}};
        for (std::size_t n = 0; n < job.approved.size(); ++n) {
            if (job.cancel.stop_requested()) { outcome.result.status = AccountStatus::cancelled; break; }
            job.progress(++outcome.completed, 400 + n);
        }
        return outcome;
    };
    AccountTest::setLinkFixture(root, 2, 1, change);
    AccountTest::setLinkFixture(*second, 0, 0, change);
    AccountTest::setLinkFixture(*third, 1, 0, change);
    if (!links.review({group[1]}, true) || !wait() || links.ready() || calls || links.total()) return bad("empty");
    links.reset();
    if (!links.review(group, false)) return bad("starting review");
    links.cancel();
    if (!wait() || calls || links.ready() || root.busy()) return bad("cancel review");
    links.reset();
    if (!links.review(group, false) || links.review(group, true) || !wait() || !links.ready() ||
        links.total() != 4 || links.done() || calls) return bad("review before confirmation");
    AccountTest::advanceRevision(*third);
    links.apply();
    if (links.busy() || links.ready() || calls) return bad("stale revision of last account");
    links.reset();
    auto repeated = group;
    repeated.append(group[0]);
    if (!links.review(repeated, true) || !wait() || !links.ready() || links.rowCount() != 3 ||
        !links.revoke() || links.total() != 4) return bad("deduplication");
    QList<quint64> identities;
    QObject::connect(&root, &AccountController::linksInvalidated, &links,
        [&](quint64 id, QList<quint64> nodes) { if (nodes.contains(400)) identities.append(id); });
    QGuiApplication::clipboard()->setText("sentinel");
    links.apply();
    links.apply();
    if (!wait() || calls != 2 || links.done() != 4 || links.ready() ||
        identities != QList<quint64>{2,4} || QGuiApplication::clipboard()->text() != "sentinel")
        return bad("revocations or repeated submission");
    calls = 0;
    links.reset();
    AccountTest::setLinkFixture(*second, 3, 0, [&](const DriveLinkBatch& job) {
        ++calls;
        job.progress(1, 405);
        return LinkResult{{AccountStatus::sdkError}, 1};
    });
    if (!links.review(group, false) || !wait() || !links.ready()) return bad("review failure case");
    links.apply();
    if (!wait() || calls != 2 || links.total() != 7 || links.done() != 4 || links.current() != 1 ||
        links.message().isEmpty() || QGuiApplication::clipboard()->text() != "sentinel") return bad("partial results");
    calls = 0;
    links.reset();
    AccountTest::setLinkFixture(root, 2, 0, [&](const DriveLinkBatch& job) {
        ++calls;
        job.progress(1, 407);
        QElapsedTimer timer;
        timer.start();
        while (!job.cancel.stop_requested() && timer.elapsed() < 2500) QThread::msleep(1);
        return LinkResult{{AccountStatus::cancelled}, 1};
    });
    if (!links.review(group, true) || !wait() || !links.ready()) return bad("review cancellation case");
    QObject::connect(&links, &AccountLinks::changed, &links, [&] {
        if (links.applying() && links.done() == 1) links.cancel();
    });
    links.apply();
    if (!wait() || links.busy() || calls != 1 || links.done() != 1 || links.current() != 0 ||
        root.busy() || !root.signedIn()) return bad("cooperative cancellation");
    links.reset();
    if (links.rowCount() || links.done() || links.total() || !links.message().isEmpty()) return bad("discard");
    std::cout << "Account links: review, duplicate and offline sessions, stale selection, stop, partial completion and revocations passed\n";
    return true;
}

bool verifyAccountChecks()
{
    using namespace mb2::desktop;
    using mb2::core::StopToken;
    const auto bad = [](const char* reason) { std::cerr << "Account refresh: " << reason << '\n'; return false; };
    QTemporaryDir tmp;
    AccountController root, outside;
    AccountBook book(root, tmp.filePath("accounts.ids"));
    auto* checks = static_cast<AccountChecks*>(book.checks());
    const auto wait = [&] { return waitForIdle(*checks, &AccountChecks::changed); };
    int exits = 0;
    QObject::connect(checks, &AccountChecks::exitRequested, checks, [&] { ++exits; });
    checks->requestExit();
    if (exits) return bad("premature exit");
    if (checks->prepare({}) || checks->prepare({QVariant::fromValue(&outside)})) return bad("scope");
    QVariantList list;
    QObject::connect(&book, &AccountBook::added, [&](QVariantList entries) { list = entries; });
    QString text;
    for (int i = 0; i < 3087; ++i)
        text += QStringLiteral("row%1@example.test#never-send-this\n").arg(i, 4, 10, QLatin1Char('0'));
    book.preview(text, {});
    book.apply(false);
    if (list.size() != 3087) return bad("fixture");
    if (!AccountTest::idleTreeSessions()) return bad("idle SDK session retirement");
    auto* first = qobject_cast<AccountController*>(list[0].value<QObject*>());
    if (!first) return bad("missing sample");
    auto fixture = std::make_shared<AccountTest::CheckSession>();
    fixture->address = "row0000@example.test";
    fixture->password = "never-send-this";
    AccountTest::checkUsingSdkFixture(*checks, fixture);
    if (!checks->prepare({list.front()})) return bad("single temporary account");
    checks->start(false);
    if (!wait() || !checks->successful() || !AccountTest::checkedTree(*first) ||
        fixture->logins != 1 || fixture->closed != 1 || fixture->restores)
        return bad("missing session for a temporary account");
    checks->reset();
    fixture->loginResult = AccountTest::CheckSession::Status::sdkError;
    if (!checks->prepare({list.front()})) return bad("login error preview");
    checks->start(false);
    checks->start(false);
    if (!wait() || checks->successful() || !checks->report().contains("MEGA SDK -9") ||
        checks->report().contains("never-send-this") || fixture->logins != 2 || !AccountTest::checkedTree(*first))
        return bad("login diagnostics or duplicate check");
    checks->reset();
    fixture->loginResult = AccountTest::CheckSession::Status::success;
    if (!checks->prepare({list.front()})) return bad("retry after login error");
    checks->start(false);
    if (!wait() || !checks->successful() || !first->checkSucceeded() ||
        checks->report().contains("MEGA SDK -9") || fixture->logins != 3 || fixture->closed != 2 ||
        !AccountTest::checkedTree(*first)) return bad("successful retry retained a previous error");
    checks->reset();
    AccountTest::clearCheckedTree(*first);
    AccountTest::staleSpace(*first);
    std::atomic_int calls = 0;
    AccountTest::checkFixture(*checks, [&](const QString& email, bool active, StopToken) {
        ++calls;
        if (active) return -2;
        return email.mid(3, 4).toInt() + 1;
    });
    auto repeated = list;
    repeated.append(list.front());
    const auto clean = QGuiApplication::clipboard()->text();
    if (!checks->prepare(repeated) || checks->total() != 3087 || checks->pending() != 3086 || calls)
        return bad("duplicate or preview side effects");
    checks->start(true);
    checks->start(false);
    if (!wait() || !checks->successful() || !checks->finished() || checks->done() != 3086 ||
        checks->updated() != 3086 || calls != 3086 || checks->freeSpace().isEmpty() ||
        checks->accountAt(0) != list.back().value<QObject*>() || checks->report().contains("never-send-this") ||
        QGuiApplication::clipboard()->text() != clean || first->displayedFree() != 100 ||
        first->signedIn()) return bad("bulk refresh");
    checks->requestExit();
    if (exits != 1) return bad("exit after success");
    checks->reset();
    if (!first->checkSucceeded() || first->checkResult() != "Updated" || first->signedIn())
        return bad("check result lost on dialog close");
    if (!checks->prepare(list) || checks->pending() || checks->finished()) return bad("refreshed state");
    checks->start(true);
    if (checks->busy() || calls != 3086) return bad("empty selection");
    checks->reset();
    const auto sample = list.mid(0, 4);
    AccountTest::waitForRefresh(*first, true);
    if (!checks->prepare(sample) || checks->pending() != 1) return bad("changed password");
    checks->reset();
    AccountTest::setExample(root, true, 3);
    auto mixed = sample;
    mixed.append(QVariant::fromValue(&root));
    calls = 0;
    AccountTest::checkFixture(*checks, [&](const QString& email, bool active, StopToken) {
        ++calls;
        if (active) return 3000;
        if (email.startsWith("row0000")) return -1;
        if (email.startsWith("row0001")) return -2;
        return 600;
    });
    if (!checks->prepare(mixed)) return bad("mixed scope");
    AccountTest::advanceRevision(*qobject_cast<AccountController*>(sample[2].value<QObject*>()));
    checks->start(false);
    if (!wait() || checks->successful() || checks->done() != 5 || checks->updated() != 2 || calls != 4 ||
        first->displayedFree() != 100 || !root.signedIn() || checks->accountAt(0) != first ||
        checks->accountAt(3) != &root || first->checkSucceeded() || first->checkResult() != "Sign in required")
        return bad("failed rows changed cache or identity or retained a previous check");
    checks->requestExit();
    if (exits != 1) return bad("exit on partial refresh");
    checks->copyReport();
    if (QGuiApplication::clipboard()->text() != checks->report() || checks->report().contains('#'))
        return bad("report");
    const auto groups = checks->resultGroups();
    if (groups.size() != 4 || groups.at(0) != "All accounts (5)" || groups.at(1) != "Sign in required (1)" ||
        groups.at(2) != "Could not update (2)" || groups.at(3) != "Updated (2)")
        return bad("group counts");
    checks->setSelectedGroup(2);
    if (checks->rowCount() != 2 || checks->total() != 5 || checks->accountAt(0) != sample[1].value<QObject*>() ||
        checks->accountAt(1) != sample[2].value<QObject*>() || checks->accountAt(2) ||
        checks->report().contains(first->accountName()) || checks->report().count(u'@') != 2 ||
        !checks->report().startsWith(groups.at(2))) return bad("filtered accounts and report");
    checks->setSelectedGroup(99);
    if (checks->selectedGroup() != 2) return bad("invalid group");
    checks->setSelectedGroup(0);
    if (checks->rowCount() != 5 || checks->accountAt(0) != first) return bad("restore all groups");
    checks->reset();
    calls = 0;
    AccountTest::checkFixture(*checks, [&](const QString&, bool, StopToken) { ++calls; return 123; });
    const auto stop = QObject::connect(checks, &AccountChecks::changed, checks, [&] {
        if (checks->busy() && checks->done() == 1) checks->cancel();
    });
    if (!checks->prepare(mixed)) return false;
    checks->start(false);
    if (!wait() || calls != 1 || checks->successful() || checks->done() != 1 ||
        first->displayedFree() != 123 || first->busy()) return bad("cooperative stop");
    checks->requestExit();
    if (exits != 1) return bad("exit on cancellation");
    QObject::disconnect(stop);
    checks->reset();
    if (!checks->prepare(mixed)) return false;
    checks->start(false);
    checks->cancel();
    if (!wait() || calls != 1 || checks->done() || checks->successful()) return bad("early stop");
    checks->reset();
    // Session keys include the random test-process scope, even for known addresses.
    {
        using namespace mb2::platform;
        struct Cleanup {
            QList<QByteArray> keys;
            CredentialId at(int i) const { return {CredentialKind::megaSession, {keys.at(i).constData(), 32}}; }
            ~Cleanup() { for (int i = 0; i < keys.size(); ++i) (void)eraseCredential(at(i)); }
        } vault;
        const auto entries = list.mid(0, 6);
        for (const auto& entry : entries) {
            auto* account = qobject_cast<AccountController*>(entry.value<QObject*>());
            vault.keys.append(sessionKey(accountKey(account->accountName())));
        }
        const auto put = [&](int row, std::string_view text) {
            return writeCredential(vault.at(row), std::as_bytes(std::span(text))) == CredentialStatus::success;
        };
        for (int i = 0; i < 6; ++i) if (!put(i, "fixture-expired")) return bad("fixture session");
        AccountTest::checkFixture(*checks, [](const QString& name, bool, StopToken) {
            const int i = name.mid(3, 4).toInt();
            return i < 3 ? -3 : i == 3 ? -2 : i == 4 ? -1 : 700;
        });
        auto cut = QObject::connect(checks, &AccountChecks::changed, checks, [&] {
            if (checks->busy() && checks->done() == 1) checks->cancel();
        });
        if (!checks->prepare(entries)) return false;
        checks->start(false);
        if (!wait() || checks->done() != 1 || checks->expired()) return bad("cleanup after interrupted review");
        checks->clearExpired();
        if (checks->busy() || readCredential(vault.at(0)).status != CredentialStatus::success)
            return bad("early session cleanup");
        QObject::disconnect(cut);
        checks->reset();
        if (!checks->prepare(entries)) return false;
        checks->start(false);
        if (!wait() || checks->expired() != 3 || checks->updated() != 1 || !put(1, "fixture-new"))
            return bad("expired session classification");
        const int expiredGroup = checks->resultGroups().indexOf("Session expired (3)");
        if (expiredGroup <= 0) return bad("missing expired group");
        checks->setSelectedGroup(expiredGroup == 1 ? 2 : 1);
        checks->clearExpired();
        if (checks->expired() || checks->cleaning()) return bad("cleanup outside visible group");
        checks->setSelectedGroup(expiredGroup);
        if (checks->expired() != 3 || checks->rowCount() != 3) return bad("wrong expired group");
        AccountTest::advanceRevision(*qobject_cast<AccountController*>(entries.at(2).value<QObject*>()));
        checks->clearExpired();
        checks->clearExpired();
        checks->reset();
        if (!wait() || !checks->finished() || checks->expired() || first->busy() || first->displayedFree() != 123 ||
            readCredential(vault.at(0)).status != CredentialStatus::notFound ||
            !checks->report().contains("Session cleared") || checks->report().contains("fixture-expired") ||
            !checks->report().contains("Session changed (2)") || checks->selectedGroup() != 0 || !first->imported())
            return bad("selective cleanup or cache loss");
        for (int i = 1; i < 6; ++i) {
            auto read = readCredential(vault.at(i));
            const std::string_view expected = i == 1 ? "fixture-new" : "fixture-expired";
            if (read.status != CredentialStatus::success ||
                !std::ranges::equal(read.secret.bytes(), std::as_bytes(std::span(expected))))
                return bad("removed an unverified or replaced session");
        }
        checks->reset();
        std::cout << "Session cleanup: rejection, stopped review, replaced session, stale row, offline and preserved account passed\n";
    }
    std::cout << "Account refresh: 3087 rows, new or changed, duplicates, partial failures, preserved cache and stop passed\n";
    return true;
}

bool verifyAccountBackup()
{
    using namespace mb2::desktop;
    const auto bad = [](int line) { std::cerr << "Account backup failed at " << line << '\n'; return false; };
    const auto wait = [](AccountBook& book) { return waitForIdle(book, &AccountBook::changed); };
    QTemporaryDir tmp;
    if (!tmp.isValid()) return bad(__LINE__);
    const auto path = tmp.filePath("restored.ids");
    const auto file = QUrl::fromLocalFile(tmp.filePath(QStringLiteral("Copia 🔑.mb2accounts")));
    const auto other = QUrl::fromLocalFile(tmp.filePath("other.mb2accounts"));
    const auto pass = QStringLiteral("Sólo pruebas 🔒 #2026");
    auto read = [](const QUrl& from) {
        QFile input(from.toLocalFile());
        return input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray{};
    };
    const auto account = [](const QVariant& value) { return qobject_cast<AccountController*>(value.value<QObject*>()); };
    const auto secret = QStringLiteral("clave#uno🔑  ");
    QByteArray original;
    {
        AccountController root, outside;
        AccountBook book(root, tmp.filePath("source.ids"));
        QVariantList rows;
        int saved = 0;
        QObject::connect(&book, &AccountBook::added, [&](QVariantList batch) { rows = batch; });
        QObject::connect(&book, &AccountBook::backupSaved, [&] { ++saved; });
        QString text = QStringLiteral("omit@example.test#discard-me\nFirst@example.test#") + secret;
        for (int i = 1; i < 3087; ++i)
            text += QStringLiteral("\nrestored%1@example.test#fixture%1").arg(i);
        book.preview(text, {});
        book.apply(false);
        if (rows.size() != 3088) return bad(__LINE__);
        rows.removeFirst();
        const auto first = rows.front();
        book.exportBackup(file, pass, {first, QVariant::fromValue(&outside)});
        if (book.busy() || saved || QFile::exists(file.toLocalFile())) return bad(__LINE__);
        book.exportBackup(file, pass, {first, first});
        if (saved || QFile::exists(file.toLocalFile())) return bad(__LINE__);
        book.exportBackup(file, pass, rows);
        AppClipboard::cancelWork();
        if (!wait(book) || saved || QFile::exists(file.toLocalFile()) || !book.message().isEmpty()) return bad(__LINE__);
        book.exportBackup(file, pass, rows);
        book.exportBackup(other, pass, rows);
        if (!wait(book) || saved != 1 || !book.message().isEmpty() || QFile::exists(other.toLocalFile())) return bad(__LINE__);
        original = read(file);
        if (!original.startsWith("MB2ACCT1") || original.contains("@example.test") || original.contains("fixture") ||
            original.contains(pass.toUtf8()) || original.contains(secret.toUtf8())) return bad(__LINE__);
        book.exportBackup(file, pass, {first});
        if (!wait(book) || saved != 1 || book.message().isEmpty() || read(file) != original) return bad(__LINE__);
        book.exportBackup(other, pass, rows);
        if (!wait(book) || saved != 2 || read(other) == original || read(other).size() != original.size()) return bad(__LINE__);
    }
    {
        AccountController root;
        AccountBook book(root, path);
        QVariantList rows;
        QObject::connect(&book, &AccountBook::added, [&](QVariantList batch) { rows = batch; });
        book.previewBackup(file, pass, {});
        AppClipboard::cancelWork();
        if (!wait(book) || book.count() || !rows.isEmpty() || !book.message().isEmpty()) return bad(__LINE__);
        book.previewBackup(file, "incorrect", {});
        if (!wait(book) || book.message().isEmpty() || book.count() || !rows.isEmpty()) return bad(__LINE__);
        for (const int offset : {0, 12, 31, 120, -1}) {
            auto broken = original;
            if (offset >= 0) broken[offset] = static_cast<char>(broken.at(offset) ^ 1);
            else broken.chop(1);
            QFile out(other.toLocalFile());
            if (!out.open(QIODevice::WriteOnly) || out.write(broken) != broken.size()) return bad(__LINE__);
            out.close();
            book.previewBackup(other, pass, {});
            if (!wait(book) || book.message().isEmpty() || book.count() || QFile::exists(path)) return bad(__LINE__);
        }
        book.previewBackup(file, pass, {});
        if (!wait(book) || book.count() != 3087 || !rows.isEmpty() || QFile::exists(path)) return bad(__LINE__);
        book.clear();
        book.apply(true);
        if (book.count() || book.busy() || QFile::exists(path)) return bad(__LINE__);
        book.preview(QStringLiteral("RESTORED1@example.test#unchanged"), {});
        book.apply(false);
        if (rows.size() != 1) return bad(__LINE__);
        auto* existing = account(rows.front());
        book.previewBackup(file, pass, rows);
        if (!wait(book) || book.count() != 3086 || book.updateCount() || book.message().isEmpty()) return bad(__LINE__);
        book.apply(true);
        if (!wait(book) || !book.message().isEmpty() || rows.size() != 3086 ||
            book.passwordFor(existing) != "unchanged" || book.passwordFor(account(rows.front())) != secret ||
            book.passwordFor(account(rows.back())) != "fixture3086") return bad(__LINE__);
        const auto all = rows + QVariantList{QVariant::fromValue(existing)};
        book.previewBackup(file, pass, all);
        if (!wait(book) || book.count() || book.message().isEmpty()) return bad(__LINE__);
    }
    {
        AccountController root;
        AccountBook restored(root, path);
        QVariantList rows;
        QObject::connect(&restored, &AccountBook::added, [&](QVariantList batch) { rows = batch; });
        restored.load();
        if (!wait(restored) || !restored.canSave() || rows.size() != 3086 ||
            !account(rows.front()) || account(rows.front())->cached() || account(rows.front())->signedIn() ||
            restored.passwordFor(account(rows.front())) != secret || account(rows.back())->accountName() != "restored3086@example.test")
            return bad(__LINE__);
        restored.removeMany(rows);
        if (!wait(restored) || QFileInfo(path).size() || read(file) != original) return bad(__LINE__);
    }
    std::cout << "Account backup: 3087 selected, password, tampering, cancellation, no overwrite, duplicates and restart passed\n";
    return true;
}

bool verifyPasswordUpdates()
{
    using namespace mb2;
    using namespace desktop;
    using namespace platform;
    QTemporaryDir tmp;
    if (!tmp.isValid()) return false;
    const auto path = tmp.filePath("accounts.ids");
    const auto firstId = accountKey("first@example.test");
    if (!matchesSession(firstId, 0, "FIRST@example.test", 9) ||
        !matchesSession(firstId, 9, "first@example.test", 9) ||
        matchesSession(firstId, 9, "other@example.test", 9) ||
        matchesSession(firstId, 9, "first@example.test", 12) ||
        matchesSession(firstId, 0, "first@example.test", 0) || matchesSession(firstId, 9, {}, 9))
        return false;
    const auto session = sessionKey(firstId);
    const CredentialId sessionId{CredentialKind::megaSession, {session.constData(), 32}};
    {
        using namespace mega_service;
        struct FakeSession {
            int fetches = 0, grants = 0, writes = 0;
            quint64 handle = 9;
            std::string address = "first@example.test";
            AccountStatus outcome = AccountStatus::success;
            bool changed = false;
            quint64 identity() const { return handle; }
            std::string accountEmail() const { return address; }
            int lookups = 0;
            std::string remote;
            AccountStatus lookup = AccountStatus::success;
            AccountResult requestOwnEmail(quint64 id, std::string& email, core::StopToken) {
                ++lookups;
                if (id != handle) return {AccountStatus::invalidState};
                email = remote;
                return {lookup};
            }
            AccountResult fetchNodes(core::StopToken) {
                ++fetches;
                if (changed) ++handle;
                return {outcome};
            }
            bool allowPrivateDownloads(quint64 expected) { ++grants; return handle == expected; }
            std::string writtenKey;
            AccountResult saveSession(CredentialId id) {
                ++writes;
                writtenKey = id.opaqueId;
                return {AccountStatus::success};
            }
        } candidate;
        std::optional<AccountResult> saved;
        const auto tryLogin = [&](quint64 expected = 9, bool save = true, core::StopToken stop = {}) {
            saved.reset();
            return admitAccount(candidate, firstId, expected, stop, save, saved).status;
        };
        core::StopSource halt;
        halt.request_stop();
        if (tryLogin(12) != AccountStatus::identityMismatch || tryLogin(9, true, halt.get_token()) != AccountStatus::cancelled ||
            candidate.fetches) return false;
        candidate.address = "different@example.test";
        if (tryLogin() != AccountStatus::identityMismatch) return false;
        if (candidate.lookups) return false;
        candidate.address.clear();
        if (tryLogin() != AccountStatus::sdkError) return false;
        candidate.remote = "other@example.test";
        if (tryLogin() != AccountStatus::identityMismatch) return false;
        candidate.lookup = AccountStatus::timedOut;
        if (tryLogin() != AccountStatus::timedOut || candidate.writes || candidate.grants) return false;
        candidate.lookup = AccountStatus::success;
        candidate.remote = "FIRST@example.test";
        if (tryLogin(9, false) != AccountStatus::success || candidate.lookups != 4 ||
            candidate.grants != 1 || candidate.writes) return false;
        candidate.grants = 0;
        candidate.address = "FIRST@example.test";
        candidate.outcome = AccountStatus::timedOut;
        if (tryLogin() != AccountStatus::timedOut) return false;
        candidate.outcome = AccountStatus::success;
        candidate.changed = true;
        if (tryLogin() != AccountStatus::identityMismatch || saved || candidate.writes || candidate.grants) return false;
        candidate.changed = false;
        candidate.handle = 9;
        if (tryLogin(0, false) != AccountStatus::success || saved || candidate.writes || candidate.grants != 1 ||
            tryLogin() != AccountStatus::success || !saved || candidate.writes != 1 || candidate.grants != 2 ||
            candidate.writtenKey != sessionId.opaqueId) return false;
    }
    struct Cleanup {
        QString path;
        CredentialId session;
        ~Cleanup() {
            (void)eraseCredential(session);
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) return;
            while (!file.atEnd()) {
                const auto row = file.readLine().trimmed();
                if (row.size() == 32) {
                    (void)eraseCredential({CredentialKind::importedAccount, {row.constData(), 32}});
                    (void)eraseCredential({CredentialKind::accountCache, {row.constData(), 32}});
                }
            }
        }
    } cleanup{path, sessionId};
    auto wait = [](AccountBook& book) { return waitForIdle(book, &AccountBook::changed); };
    const auto original = QStringLiteral("first@example.test#one\nsecond@example.test#two");
    const auto edit = QStringLiteral("FIRST@example.test#new#1\nsecond@example.test#new#2");
    {
        AccountController root;
        AccountBook book(root, path);
        book.preview(original, {});
        book.apply(true);
        if (!wait(book) || !book.message().isEmpty()) return false;
        const auto rows = root.findChildren<AccountController*>();
        if (rows.size() != 2 || !AccountTest::seedCheck(*rows[0])) return false;
        const QVariantList sessions{QVariant::fromValue(rows[0]), QVariant::fromValue(rows[1])};
        book.preview(original, sessions);
        if (book.count() || book.updateCount()) return false;
        book.preview(edit, sessions);
        if (book.count() || book.updateCount() != 2) return false;
        book.clear();
        const std::string_view token = "local-test";
        if (writeCredential(sessionId, std::as_bytes(std::span(token))) != CredentialStatus::success) return false;
        // A system entry larger than the platform limit fails after the first write.
        book.preview(QStringLiteral("first@example.test#changed\nsecond@example.test#") + QString(1024, u'語'), sessions);
        book.apply(false, true);
        if (!wait(book) || book.message().isEmpty() || book.passwordFor(rows[0]) != "one" ||
            book.passwordFor(rows[1]) != "two" || rows[0]->busy() || rows[1]->busy() ||
            readCredential(sessionId).status != CredentialStatus::success) return false;
        {
            AccountController scratch;
            AccountBook restored(scratch, path);
            restored.load();
            if (!wait(restored) || !restored.canSave() ||
                restored.passwordFor(scratch.findChild<AccountController*>()) != "one") return false;
        }
        book.preview(edit, sessions);
        book.apply(false, true);
        if (!wait(book) || !book.message().isEmpty() || book.count() || book.updateCount() ||
            book.passwordFor(rows[0]) != "new#1" || book.passwordFor(rows[1]) != "new#2" ||
            readCredential(sessionId).status != CredentialStatus::notFound) return false;
    }
    AccountController root;
    AccountBook restored(root, path);
    restored.load();
    if (!wait(restored) || !restored.canSave()) return false;
    const auto rows = root.findChildren<AccountController*>();
    if (rows.size() != 2 || restored.passwordFor(rows[0]) != "new#1" ||
        restored.passwordFor(rows[1]) != "new#2" || rows[0]->signedIn() || rows[1]->signedIn()) return false;
    auto* checks = static_cast<AccountChecks*>(restored.checks());
    if (rows[0]->displayedFree() != 300 || !checks->prepare({QVariant::fromValue(rows[0])}) ||
        checks->pending() != 1) return false;
    using Status = mega_service::AccountStatus;
    auto fixture = std::make_shared<AccountTest::CheckSession>();
    fixture->address = "first@example.test";
    fixture->password = "new#1";
    AccountTest::checkUsingSdkFixture(*checks, fixture);
    const auto run = [&](bool success) {
        checks->start(false);
        if (!waitForIdle(*checks, &AccountChecks::changed) || !checks->finished() ||
            checks->successful() != success || checks->report().contains("new#1")) return false;
        checks->reset();
        return checks->prepare({QVariant::fromValue(rows[0])});
    };
    fixture->loginResult = Status::mfaRequired;
    if (!run(false) || !rows[0]->mfaRequired() || rows[0]->displayedFree() != 300) return false;
    fixture->loginResult = Status::success;
    fixture->wrongAccount = true;
    if (!run(false) || rows[0]->displayedFree() != 300 || !checks->pending()) return false;
    fixture->wrongAccount = false;
    fixture->omitOnFetch = true;
    if (!run(true) || checks->pending() || !AccountTest::checkedTree(*rows[0]) ||
        fixture->logins != 3 || fixture->restores || fixture->closed != 2 ||
        readCredential(sessionId).status != CredentialStatus::notFound) return false;
    constexpr std::string_view sample = "saved-test-session";
    if (writeCredential(sessionId, std::as_bytes(std::span(sample))) != CredentialStatus::success ||
        !run(true) || fixture->restores != 1 || fixture->logins != 3 || fixture->closed != 2) return false;
    fixture->restoreResult = Status::timedOut;
    if (!run(false) || fixture->restores != 2 || fixture->logins != 3 || !AccountTest::checkedTree(*rows[0])) return false;
    fixture->restoreResult = Status::expiredSession;
    if (!run(true) || fixture->restores != 3 || fixture->logins != 4 || fixture->closed != 3 ||
        !AccountTest::checkedTree(*rows[0])) return false;
    if (fixture->lookups != 3) return false;
    fixture->wrongAccount = true;
    fixture->restoreResult = Status::success;
    if (!run(false) || fixture->lookups != 4 || fixture->logins != 4 || fixture->closed != 3 ||
        !AccountTest::checkedTree(*rows[0])) return false;
    std::cout << "Account checks: saved, missing and expired sessions, empty tree email, MFA, timeout and wrong identity passed\n";
    std::cout << "Local passwords: explicit update, rollback, session invalidation and restart passed\n";
    return true;
}

bool verifyAccountReimport()
{
    using namespace mb2::desktop;
    QTemporaryDir profile;
    if (!profile.isValid()) return false;
    const auto path = profile.filePath("reimport.ids");
    QStringList pasted;
    for (int i = 0; i < 35; ++i) pasted << QStringLiteral("reimport%1@example.test# p#á%1 ").arg(i);
    const auto text = pasted.join(u'\n');
    const auto wait = [](AccountBook& book) {
        return waitForIdle(book, &AccountBook::changed) && book.message().isEmpty() && book.canSave();
    };
    for (int pass = 0; pass < 3; ++pass) {
        AccountController root;
        AccountBook book(root, path);
        QVariantList rows;
        QObject::connect(&book, &AccountBook::added, &root, [&](const QVariantList& batch) { rows.append(batch); });
        if (!pass) {
            book.preview(QStringLiteral("keep@example.test#untouched\n") + text, {});
            book.apply(true);
        } else book.load();
        if (!wait(book) || rows.size() != 36) return false;
        const auto row = [&](int i) { return qobject_cast<AccountController*>(rows.at(i).value<QObject*>()); };
        if (!row(0) || row(0)->accountName() != "keep@example.test" || !AccountTest::matches(*row(0), "untouched"))
            return false;
        for (int i = 1; i < 36; ++i) {
            const auto* a = row(i);
            if (!a || !a->remembered() || a->signedIn() || a->accountName() != pasted.at(i-1).section('#', 0, 0) ||
                book.passwordFor(row(i)) != pasted.at(i-1).section('#', 1)) return false;
        }
        if (pass == 1) {
            book.removeMany(rows.mid(1));
            if (!wait(book)) return false;
            rows = rows.mid(0, 1);
            book.preview(text + "\nkeep@example.test#untouched\n" + pasted.first(), rows);
            if (book.count() != 35 || book.updateCount()) return false;
            book.apply(true);
            if (!wait(book) || rows.size() != 36) return false;
        } else if (pass == 2) {
            book.removeMany(rows);
            if (!wait(book) || QFileInfo(path).size() != 0) return false;
        }
    }
    std::cout << "35 pasted accounts survived removal, reimport and cold reload alongside an untouched account\n";
    return true;
}

bool verifySavedAccounts(const QTemporaryDir& fixture)
{
    using namespace mb2::desktop;
    if (QGuiApplication::platformName() != QStringLiteral("offscreen")) return false;
    const auto path = fixture.filePath(QStringLiteral("accounts.ids"));
    auto* clipboard = QGuiApplication::clipboard();
    const auto secret = QStringLiteral("  p\u00e4ss#word  ");
    clipboard->setText(QStringLiteral("owner@example.test#") + secret);
    {
        AccountController root;
        AccountBook book(root, path);
        book.preview(clipboard->text(), {});
        book.apply(true);
        if (!waitForIdle(book, &AccountBook::changed) || !book.message().isEmpty()) return false;
    }
    QFile saved(path);
    if (!saved.open(QIODevice::ReadOnly)) return false;
    const cache::Location location{fixture.path(), saved.readAll().trimmed()};
    saved.close();
    struct Cleanup {
        cache::Location location;
        ~Cleanup() {
            location.erase();
            (void)mb2::platform::eraseCredential({mb2::platform::CredentialKind::importedAccount,
                {location.id.constData(), static_cast<std::size_t>(location.id.size())}});
        }
    } cleanup{location};
    if (!verifyAccountCache(location)) return false;
    AccountController root;
    AccountBook restored(root, path);
    restored.load();
    if (!waitForIdle(restored, &AccountBook::changed)) return false;
    auto* account = root.findChild<AccountController*>();
    if (!account || !account->cached() || account->cacheDate().isEmpty() || account->cacheDetails().isEmpty() ||
        account->displayedFree() != 300 || account->freeBytes() >= 0 || account->canUpload()) return false;
    for (const auto& query : {QStringLiteral(".FLAC"), QStringLiteral("https://mega.nz/file/abCdEF12#dummy"),
                             QStringLiteral("https://mega.app/file/abCdEF12#dummy"),
                             QStringLiteral("https://mega.nz/#!abCdEF12!dummy")}) {
        restored.searchFiles(QStringLiteral("cancelled"));
        restored.searchFiles(query);
        if (restored.searching()) {
            QEventLoop wait;
            QObject::connect(&restored, &AccountBook::searchChanged, &wait, &QEventLoop::quit);
            QTimer::singleShot(4000, &wait, &QEventLoop::quit);
            wait.exec();
        }
        if (restored.searching() || restored.matches().size() != 1 ||
            restored.matches().first().toMap().value(QStringLiteral("email")).toString() != account->accountName())
            return false;
    }
    QFile index(path);
    const bool valid = account->remembered() && account->accountName() == QStringLiteral("owner@example.test") &&
        AccountTest::matches(*account, secret) && index.open(QIODevice::ReadOnly);
    const auto manifest = valid ? index.readAll() : QByteArray{};
    index.close();
    AccountController foreign;
    restored.removeMany({QVariant::fromValue(account), QVariant::fromValue(&foreign)});
    if (restored.busy() || index.size() != 33) return false;
    restored.remove(account);
    if (!waitForIdle(restored, &AccountBook::changed) || !valid || manifest.size() != 33 ||
        QByteArray::fromHex(manifest).toHex() != manifest.trimmed() || index.size() != 0) return false;
    const auto id = manifest.left(32);
    if (QFile::exists(location.fileName()) || !restored.matches().isEmpty() ||
        mb2::platform::readCredential({mb2::platform::CredentialKind::accountCache,
          {id.constData(), 32}}).status != mb2::platform::CredentialStatus::notFound) return false;
    std::cout << "Encrypted drive snapshot: offline search, integrity, recovery, isolation and removal passed" << std::endl;
    if (mb2::platform::readCredential({mb2::platform::CredentialKind::importedAccount,
        {id.constData(), 32}}).status != mb2::platform::CredentialStatus::notFound) return false;
    if (!index.open(QIODevice::WriteOnly) || index.write("invalid\n") < 0) return false;
    index.close();
    AccountBook damaged(root, path);
    damaged.load();
    if (!waitForIdle(damaged, &AccountBook::changed) || damaged.canSave() || damaged.message().isEmpty()) return false;
    damaged.preview(QStringLiteral("retry@example.test#retry"), {});
    damaged.apply(true);
    if (damaged.busy() || index.size() != 8 || damaged.count() != 1 || damaged.message().isEmpty()) {
        std::cerr << "Unavailable account store: " << damaged.busy() << ' ' << index.size() << ' '
                  << damaged.count() << ' ' << damaged.message().isEmpty() << std::endl;
        return false;
    }
    return true;
}

QString writeVideo(const QTemporaryDir& directory)
{
    QFile movie(directory.filePath(QStringLiteral("Vídeo de prueba.y4m")));
    if (!movie.open(QIODevice::WriteOnly) || movie.write("YUV4MPEG2 W1280 H720 F25:1 Ip A1:1 C420jpeg\nFRAME\n") < 0 ||
        !movie.resize(movie.pos() + 1280 * 720 * 3 / 2)) return {};
    return movie.fileName();
}

QString writeContainer(const QTemporaryDir& directory)
{
    // Use the packaged OpenH264 encoder and signal PQ in the test bitstream.
    const auto bin = QFileInfo(mb2::desktop::video::probeExecutable()).absoluteDir();
#ifdef Q_OS_WIN
    const auto encoder = bin.filePath("ffmpeg.exe");
#else
    const auto encoder = bin.filePath("ffmpeg");
#endif
    const auto path = directory.filePath(QStringLiteral("Vídeo de prueba.mkv"));
    if (!QFileInfo(encoder).isExecutable()) return {};
    QProcess process;
#ifdef Q_OS_LINUX
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LD_LIBRARY_PATH"), bin.absolutePath());
    process.setProcessEnvironment(env);
#endif
    process.start(encoder, {"-v","error","-nostdin","-f","lavfi","-i","color=c=black:s=1920x800:r=24:d=1",
        "-f","lavfi","-i","anullsrc=r=48000:cl=stereo:d=1","-c:v","libopenh264","-threads","2",
        "-bsf:v","h264_metadata=colour_primaries=9:transfer_characteristics=16:matrix_coefficients=9","-c:a","aac",
        "-metadata","title=Prueba de vídeo","-metadata:s:a:0","language=spa","-n",path});
    if (!process.waitForFinished(6000)) {
        process.kill();
        process.waitForFinished(1000);
        return {};
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0 ? path : QString{};
}

bool verifyVideoMetadata(const QTemporaryDir& directory)
{
    using namespace mb2::desktop::video;
    if (!likelyVideo("CINE.MKV.part2-3") || likelyVideo("movie.mp4.txt") || likelyVideo("clip.avi.part2") ||
        reportName("show.mp4.part2-3") != "show.mp4.txt" || !parse("a.mkv", "{").text.isEmpty()) return false;
    const auto sample = parse("movie.mkv", R"({
        "format":{"filename":"C:/private/movie.mkv","tags":{"title":"Vídeo\nTitle"}},
        "streams":[
            {"codec_type":"video","width":1024,"height":768,"disposition":{"attached_pic":1}},
            {"codec_type":"video","width":100,"height":80,"disposition":{"timed_thumbnails":1}},
            {"codec_type":"video","width":1080,"height":1920,"color_transfer":"arib-std-b67"},
            {"codec_type":"video","width":3840,"height":1600,"color_transfer":"smpte2084"},
            {"codec_type":"video","width":1920,"height":800,"color_transfer":"smpte2084",
              "side_data_list":[{"side_data_type":"DOVI configuration record"}]},
            {"codec_type":"video","width":7680,"height":4320},
            {"codec_type":"audio","codec_name":"opus","tags":{"language":"spa"}},
            {"codec_type":"subtitle","codec_name":"ass","disposition":{"forced":1}}
        ],"chapters":[{"tags":{"title":"Capítulo 1"}}]})");
    if (sample.labels != QStringList{"1080p","HLG","2160p","HDR10","1080p","Dolby Vision","2160p+"} ||
        sample.text.contains("private") || !sample.text.contains(QStringLiteral("Vídeo Title")) ||
        !sample.text.contains("language = spa") || !sample.text.contains("[Subtitle #1]") ||
        !sample.text.contains("[Chapter #1]") || !sample.text.contains("forced") ||
        !parse("art.mp4", R"({"streams":[{"codec_type":"audio"},{"codec_type":"video",
                                    "width":1920,"disposition":{"still_image":1}}]})").text.isEmpty()) return false;
    if (probeExecutable().isEmpty()) return false;
    const auto path = writeVideo(directory);
    const auto real = read(path, {});
    if (real.labels != QStringList{"720p"} || !real.text.contains("width = 1280") ||
        !real.text.contains("height = 720") || real.text.contains(directory.path())) return false;
    mb2::core::StopSource stop;
    stop.request_stop();
    if (!read(path, stop.get_token()).text.isEmpty()) return false;
    QFile bad(directory.filePath("damaged.mkv"));
    if (!bad.open(QIODevice::WriteOnly) || bad.write("broken") < 0) return false;
    bad.close();
    if (!read(bad.fileName(), {}).text.isEmpty()) return false;
    std::cout << "Video metadata: FFprobe, Unicode, HDR, tracks, cropped frames, cover art and broken input passed\n";
    return true;
}

QString demoLinks()
{
    return QStringLiteral("https://mega.nz/file/AbcdEF12#") + QString(43, u'A') +
           QStringLiteral("\nhttps://mega.nz/#F!Other123!") + QString(22, u'B');
}

mb2::mega_service::ImportGrant demoImport(std::string_view link, mb2::core::StopToken stop, bool)
{
    if (stop.stop_requested()) return {};
    if (link.find("Other123") != std::string_view::npos) return {{"Fotografías", 2, true, 40, 4, 2, {123}}, {}};
    return {{"Viaje.pdf", 1, false, 90, 1, 0, {45}}, {}};
}

bool verifyUploadJournal(const QTemporaryDir& directory)
{
    using namespace mb2;
    using namespace desktop;
    using namespace mega_service;
    namespace sql = persistence::sqlite;
    namespace fs = std::filesystem;
    const auto path = directory.filePath(QStringLiteral("pending.sqlite"));
    const auto root = directory.filePath(QStringLiteral("Prueba Única"));
    const auto source = root + QStringLiteral("/private-name.bin");
    if (!QDir().mkpath(root + QStringLiteral("/vacía"))) return false;
    QFile local(source);
    if (!local.open(QIODevice::WriteOnly) || local.write("123456789") != 9) return false;
    local.close();
    const auto localPath = fs::path{source.toStdU16String()};
    const std::vector<mb2::mega_service::UploadTarget> targets{{"user@example.test", 9, 100, false}};
    auto folder = planUploads({fs::path{root.toStdU16String()}}, targets, 0);
    auto parts = planUploads({localPath}, targets, 4);
    if (folder.items.size() != 1 || parts.items.size() != 3) return false;
    std::vector<UploadRecord> batch;
    auto add = [&](UploadItem item) {
        batch.push_back(std::make_shared<SavedUpload>(SavedUpload{
            QUuid::createUuid().toRfc4122().toHex(), 0xf0123456789abcdeULL, 987654321,
            QStringLiteral("00000000000000000000000000000001"), QStringLiteral("Destination"), std::move(item), false, false, batch.empty()}));
    };
    folder.items[0].remoteDirectory = "Archivo/Imágenes";
    add(std::move(folder.items[0]));
    for (auto& item : parts.items) add(std::move(item));
    const auto filename = fs::path{path.toStdU16String()};
    auto db = sql::open(filename);
    UploadJournal journal(path);
    auto key = sql::prepare(db.get(), "SELECT key_id FROM vault");
    if (sqlite3_step(key.get()) != SQLITE_ROW) return false;
    const auto keyId = sql::readText(key.get(), 0);
    key.reset();
    struct Eraser {
        platform::CredentialKind kind;
        std::string key;
        platform::CredentialId id() const { return {kind, key}; }
        ~Eraser() { (void)platform::eraseCredential(id()); }
    } eraser{platform::CredentialKind::uploadQueue, keyId};
    if (!journal.restore().empty() || platform::readCredential(eraser.id()).status != platform::CredentialStatus::notFound)
        return false;
    journal.append(batch);
    {
        // Exercise the dialog and encrypted queue with one folder larger than
        // the job limit. An optional local source is inspected read-only.
        const auto input = qEnvironmentVariable("MB2_TEST_UPLOAD_MANIFEST");
        auto selection = inspectUploads({input.isEmpty() ? fs::path{root.toStdU16String()} : fs::path{input.toStdU16String()}});
        if (selection.error != PlanError::none || selection.sources.size() != 1) return false;
        const bool huge = input.isEmpty() && qEnvironmentVariableIsSet("MB2_TEST_HUGE_MANIFEST");
        const bool stress = huge || (input.isEmpty() && qEnvironmentVariableIsSet("MB2_TEST_LARGE_MANIFEST"));
        if (input.isEmpty()) {
            auto& synthetic = selection.sources.front();
            const auto prefix = std::string(huge ? 234 : stress ? 56 : 36, 'x');
            const auto amount = huge ? std::size_t{530001} : stress ? std::size_t{250001} : uploadEntryLimit;
            for (std::size_t i = 0; i < amount; ++i) {
                UploadBranch branch;
                branch.entries.push_back({fs::path{prefix + std::to_string(i)}, false});
                synthetic.branches.push_back(std::move(branch));
                ++selection.files;
            }
        }
        const auto nodes = selection.files + selection.folders;
        UploadReview review;
        if (nodes <= uploadEntryLimit || !review.load(selection, {}) || !review.all()) return false;
        review.toggleExpanded(0);
        if (review.rowCount() != 1) return false;
        review.toggleExpanded(0);
        if (review.rowCount() < 2) return false;
        review.setSelected(1, false);
        if (review.all()) return false;
        review.setSelected(1, true);
        if (!review.all()) return false;
        auto filtered = filterUploads(selection, review.mask());
        review.clear();
        if (input.isEmpty() && !huge) {
            UploadRequest request;
            request.id = QUuid::createUuid().toRfc4122().toHex();
            request.files = {QUrl::fromLocalFile(root)};
            request.selection = std::make_shared<const UploadSelection>(selection);
            journal.saveRequest(request);
            const auto pending = UploadJournal(path).cuts();
            if (pending.size() != 1 || !pending.front().request.selection ||
                pending.front().request.selection->sources.front().branches.size() != selection.sources.front().branches.size())
                return false;
            journal.forgetCut(request.id);
            auto count = sql::prepare(db.get(), "SELECT count(*) FROM draft_blocks");
            if (sqlite3_step(count.get()) != SQLITE_ROW || sqlite3_column_int(count.get(), 0)) return false;
        }
        auto whole = prepareUploads(std::move(filtered), false);
        if (whole.items.size() != 1 || whole.items.front().tree.size() != nodes) return false;
        auto entry = std::make_shared<SavedUpload>(*batch.front());
        entry->id = QUuid::createUuid().toRfc4122().toHex();
        entry->file = std::move(whole.items.front());
        const auto noBlocks = [&] {
            auto count = sql::prepare(db.get(), "SELECT count(*) FROM job_blocks");
            return sqlite3_step(count.get()) == SQLITE_ROW && !sqlite3_column_int(count.get(), 0);
        };
        if (input.isEmpty()) {
            sql::execute(db.get(), "CREATE TRIGGER reject_block BEFORE INSERT ON job_blocks WHEN new.ordinal=1 "
                                    "BEGIN SELECT RAISE(ABORT,'simulate full disk'); END;");
            bool refused = false;
            try { journal.append({entry}); } catch (const std::exception&) { refused = true; }
            sql::execute(db.get(), "DROP TRIGGER reject_block");
            if (!refused || !noBlocks() || journal.restore().size() != batch.size()) return false;
        }
        journal.append({entry});
        if (input.isEmpty() && !huge) {
            journal.setRemoval(entry->id, {});
            sql::execute(db.get(), "DELETE FROM job_blocks WHERE ordinal=1");
            bool refused = false;
            try { (void)journal.restore(); } catch (const std::exception&) { refused = true; }
            if (!refused) return false;
            journal.erase({entry->id});
            journal.append({entry});
        }
        {
            const auto restored = UploadJournal(path).restore();
            if (restored.size() != batch.size() + 1 || restored.back()->id != entry->id ||
                restored.back()->file.tree.size() != nodes || restored.back()->file.part.bytes != selection.bytes ||
                restored.back()->file.tree.back().relative != entry->file.tree.back().relative) return false;
        }
        journal.erase({entry->id});
        if (!noBlocks()) return false;
        if (input.isEmpty()) {
            persistence::TransferStore retries{fs::path{directory.filePath("large-retry.sqlite").toStdU16String()}};
            const auto id = entry->id.toStdString();
            if (!UploadRetries::save(retries, {id, std::chrono::sys_seconds{std::chrono::seconds{100}},
                    persistence::Direction::upload, persistence::Outcome::failed, 0, "folder"}, *entry).inserted) return false;
            Eraser cleanupKey{platform::CredentialKind::uploadRetry, retries.uploadVault().keyId};
            auto retryDb = sql::open(fs::path{directory.filePath("large-retry.sqlite").toStdU16String()});
            auto stats = sql::prepare(retryDb.get(), "SELECT sum(length(data)),max(length(data)) FROM retry_blocks");
            if (sqlite3_step(stats.get()) != SQLITE_ROW || sqlite3_column_int64(stats.get(), 0) <= (huge ? 256 : stress ? 32 : 1) * 1024 * 1024 ||
                sqlite3_column_int64(stats.get(), 1) > 1024 * 1024 + 17) return false;
            const auto stored = sqlite3_column_int64(stats.get(), 0);
            stats.reset();
            const auto recovered = UploadRetries::load(retries);
            if (!recovered.complete || !recovered.records.contains(id) ||
                recovered.records.at(id)->file.tree.size() != nodes) return false;
            sql::execute(retryDb.get(), "UPDATE retry_blocks SET data=zeroblob(length(data)) WHERE ordinal=0");
            const auto damaged = UploadRetries::load(retries);
            if (damaged.complete || !damaged.records.empty()) return false;
            std::cout << "Encrypted retry restored: " << stored << " bytes. Rollback, corruption and cascade checks passed" << std::endl;
        }
        std::cout << "Folder review and journal verified: " << selection.files << " files, "
                  << selection.folders << " folders, " << selection.bytes << " bytes in one job" << std::endl;
        if (input.isEmpty()) {
            if (prepareUploads(std::move(selection), true).error != PlanError::tooMany) return false;
        } else {
            AccountController owner;
            auto* queue = owner.uploadQueue();
            queue->suspend(true);
            QElapsedTimer timer;
            timer.start();
            queue->inspect({QUrl::fromLocalFile(input)});
            while (queue->inspecting() && timer.elapsed() < 120000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(10);
            }
            if (!queue->selectionReady() || !queue->canReview() || !queue->review()->all() ||
                queue->review()->mask().size() != nodes || queue->selectionBytes() != selection.bytes ||
                !queue->review()->rowCount() || queue->count()) return false;
            std::cout << "New upload preload: " << nodes << " nodes in " << timer.elapsed()
                      << " ms, no uploads enqueued" << std::endl;
            queue->clearSelection();
        }
    }
    {
        QTemporaryDir scratch;
        if (!scratch.isValid()) return false;
        {
            // Only these synthetic files may be retired. A hidden late arrival
            // or replacement invalidates the whole preflight before any removal.
            const auto treeDir = scratch.filePath(QStringLiteral("película"));
            const auto base = fs::path{treeDir.toStdU16String()};
            const auto leaf = treeDir + "/sub/a.dat";
            const auto other = treeDir + "/b.dat";
            auto create = [](const QString& name, const char* text) {
                QFile f(name);
                return f.open(QIODevice::NewOnly | QIODevice::WriteOnly) && f.write(text) == 4;
            };
            if (!QDir().mkpath(treeDir + "/sub/empty") || !create(leaf, "data") || !create(other, "keep")) return false;
            auto tree = prepareUploads(inspectUploads({base}));
            if (tree.items.size() != 1 || tree.items[0].tree.size() != 5) return false;
            auto& treeItem = tree.items.front();
            if (cleanup::removePublished(treeItem, true, {}) || !QFile::exists(leaf)) return false;
            (void)cleanup::prepare(tree, false, false, true, {});
            if (tree.error != PlanError::none || treeItem.removeVersion.size() != 32) return false;
            auto entry = std::make_shared<SavedUpload>(*batch.back());
            entry->id = QUuid::createUuid().toRfc4122().toHex();
            entry->file = treeItem;
            journal.append({entry});
            journal.setRemoval(entry->id, {});
            if (!UploadJournal(path).restore().back()->file.removeVersion.empty()) return false;
            journal.setRemoval(entry->id, treeItem.removeVersion);
            auto copy = UploadJournal(path).restore().back();
            journal.erase({entry->id});
            core::StopSource canceled;
            canceled.request_stop();
            const auto extra = treeDir + "/sub/.late";
            if (copy->file.removeVersion != treeItem.removeVersion ||
                cleanup::removePublished(copy->file, false, {}) ||
                cleanup::removePublished(copy->file, true, canceled.get_token()) ||
                !create(extra, "late") || cleanup::removePublished(copy->file, true, {}) ||
                !QFile::exists(other) || !QFile::exists(leaf) || !QFile::remove(extra)) return false;
            treeItem.removeVersion = cleanup::sourceVersion(treeItem);
            if (treeItem.removeVersion.empty()) return false;
            const auto stamp = fs::last_write_time(base / "sub/a.dat");
            if (!QFile::rename(leaf, scratch.filePath("unchanged.dat")) || !create(leaf, "swap")) return false;
            fs::last_write_time(base / "sub/a.dat", stamp);
            if (cleanup::removePublished(treeItem, true, {}) || !QFile::exists(other) || !QFile::exists(leaf)) return false;
            // Each first-level item of a split folder is confirmed independently.
            auto branches = prepareUploads(inspectUploads({base}), true);
            (void)cleanup::prepare(branches, false, false, true, {});
            if (branches.error != PlanError::none || branches.items.size() != 2) return false;
            for (const auto& branch : branches.items)
                if (cleanup::removePublished(branch, !branch.tree.empty(), {}) != !branch.tree.empty()) return false;
            if (QFile::exists(treeDir + "/sub") || !QFile::exists(other) ||
                !QFile::exists(scratch.filePath("unchanged.dat"))) return false;
            std::cout << "Folder cleanup: opt-in, revocation, journal, cancel, extra file, replacement and branch isolation passed\n";
        }
        const auto testSource = scratch.filePath("delete-test.dat");
        const auto testLocal = std::filesystem::path{testSource.toStdU16String()};
        const auto make = [&] {
            QFile file(testSource);
            return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write("123456789", 9) == 9;
        };
        if (!make()) return false;
        auto plain = prepareUploads(inspectUploads({testLocal}), false);
        (void)cleanup::prepare(plain, false, false, false, {});
        if (plain.items.size() != 1 || cleanup::removePublished(plain.items.front(), true, {})) return false;
        (void)cleanup::prepare(plain, false, false, true, {});
        auto job = std::make_shared<SavedUpload>(*batch.back());
        job->id = QUuid::createUuid().toRfc4122().toHex();
        job->file = plain.items.front();
        const video::Metadata media{{QStringLiteral("1080p")}, QStringLiteral("[General]\ntitle = Película\n"), {}};
        job->file.video = video::snapshot(media);
        if (job->file.removeVersion.empty()) return false;
        journal.append({job});
        journal.markStarted(job->id);
        journal.setRemoval(job->id, {});
        auto retained = UploadJournal(path).restore().back();
        if (!retained->started || !retained->file.removeVersion.empty() ||
            cleanup::removePublished(retained->file, true, {}) || !QFile::exists(testSource)) return false;
        journal.setRemoval(job->id, job->file.removeVersion);
        auto restored = UploadJournal(path).restore().back();
        journal.erase({job->id});
        core::StopSource canceled;
        canceled.request_stop();
        if (video::reportText(retained->file.video) != media.text || video::reportText(restored->file.video) != media.text ||
            restored->file.video->labels != "[1080p] ") {
            qWarning() << "Lost video metadata when reopening the upload journal";
            return false;
        }
        if (restored->file.removeVersion != job->file.removeVersion ||
            cleanup::removePublished(restored->file, false, {}) ||
            cleanup::removePublished(restored->file, true, canceled.get_token()) ||
            !QFile::rename(testSource, testSource + ".old") || !make()) return false;
        std::filesystem::last_write_time(testLocal, job->file.part.modified);
        if (cleanup::removePublished(restored->file, true, {}) || !QFile::exists(testSource)) return false;
        // A part-sized (or smaller) input cannot grant permission to remove the source.
        for (auto bytes : {9, 10}) {
            auto whole = prepareUploadParts(inspectUploads({testLocal}), bytes, 0, {}, {});
            (void)cleanup::prepare(whole, true, true, true, {});
            if (whole.error != PlanError::none || whole.items.size() != 1 || whole.items[0].retireOriginal ||
                cleanup::removePublished(whole.items[0], true, {}) || !QFile::exists(testSource)) return false;
        }
        // An interrupted partial write is reusable, including when neither deletion option is enabled.
        {
            QTemporaryDir splitFolder;
            const auto resumePath = splitFolder.filePath("resume.bin");
            QFile sourceFile(resumePath);
            const QByteArray contents(6 * 1048576 + 1, 'p');
            if (!sourceFile.open(QIODevice::WriteOnly) || sourceFile.write(contents) != contents.size()) return false;
            sourceFile.close();
            const auto pathToSplit = std::filesystem::path(resumePath.toStdU16String());
            const auto makeParts = [&] { return prepareUploadParts(inspectUploads({pathToSplit}), 4 * 1048576 + 1, 0, {}, {}); };
            for (const bool keep : {false, true}) {
                if (keep) {
                    QProcess child;
                    child.start(QCoreApplication::applicationFilePath(), {"--interrupt-cut", resumePath});
                    if (!child.waitForFinished(15000) || child.exitCode() != 42) return false;
                }
                auto splitPlan = makeParts();
                core::StopSource halt;
                auto keepPieces = std::make_shared<std::atomic_bool>(keep);
                double resumed = -1;
                auto resultCut = cleanup::prepare(splitPlan, true, false, false, halt.get_token(),
                    [&](const UploadItem&, cleanup::Phase phase, double fraction) {
                        if (phase == cleanup::Phase::cutting && resumed < 0) resumed = fraction;
                        if (phase == cleanup::Phase::cutting && fraction > 0 && fraction < 1) halt.request_stop();
                    }, keepPieces);
                if ((keep && resumed <= 0) || resultCut || splitPlan.error != PlanError::cancelled || !QFile::exists(resumePath)) return false;
                const auto dirs = QDir(splitFolder.path()).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
                if (dirs.size() != int(keep)) return false;
            }
            auto remaining = makeParts();
            double firstFraction = -1;
            auto completed = cleanup::prepare(remaining, true, false, false, {},
                [&](const UploadItem&, cleanup::Phase phase, double fraction) {
                    if (phase == cleanup::Phase::cutting && firstFraction < 0) firstFraction = fraction;
                });
            if (!completed || firstFraction <= 0 || firstFraction >= 1 || !QFile::exists(resumePath)) return false;
            cleanup::accept(completed);
            QByteArray joined;
            for (const auto& piece : remaining.items) {
                QFile partFile(QString::fromStdU16String(piece.source.u16string()));
                if (!partFile.open(QIODevice::ReadOnly)) return false;
                joined += partFile.readAll();
            }
            if (joined != contents) return false;
        }
        // The per-upload override skips only the second pass. Even in fast mode
        // a replaced part must revoke permission to retire the original.
        for (const int mode : {0, 1, 2}) {
            const auto inputName = testSource + QString::number(mode);
            if (!QFile::copy(testSource, inputName)) return false;
            const auto inputPath = std::filesystem::path(inputName.toStdU16String());
            auto plan = prepareUploadParts(inspectUploads({inputPath}), 4, 0, {}, {});
            int checks = 0;
            const cleanup::Progress countChecks = [&](const UploadItem&, cleanup::Phase phase, double fraction) {
                if (phase == cleanup::Phase::checking && fraction == 0) ++checks;
            };
            auto result = mode == 0 ? cleanup::prepare(plan, true, true, false, {}, countChecks)
                                    : cleanup::prepare(plan, true, true, false, {}, countChecks, {}, {}, {}, false);
            if (!result || plan.items.size() != 3 || checks != (mode == 0 ? 3 : 0)) return false;
            cleanup::accept(result);
            if (mode == 2 && !std::filesystem::remove(plan.items.back().source)) return false;
            if (!plan.items.front().retireOriginal || plan.items.front().retireOriginal() != (mode != 2) ||
                QFile::exists(inputName) != (mode == 2)) return false;
        }
        auto partial = prepareUploadParts(inspectUploads({testLocal}), 4, 2, {}, {});
        auto retainedPart = cleanup::prepare(partial, true, false, true, {});
        if (!retainedPart || partial.error != PlanError::none || partial.items.size() != 1 ||
            partial.items[0].retireOriginal || partial.items[0].source == testLocal) return false;
        cleanup::accept(retainedPart);
        if (cleanup::removePublished(partial.items[0], false, {}) || !std::filesystem::exists(partial.items[0].source) ||
            !cleanup::removePublished(partial.items[0], true, {}) || std::filesystem::exists(partial.items[0].source) ||
            !QFile::exists(testSource)) return false;
        auto selected = prepareUploadParts(inspectUploads({testLocal}), 4, 2, {}, {});
        (void)cleanup::prepare(selected, true, true, false, {});
        if (selected.error == PlanError::none || !QFile::exists(testSource)) return false;
        // Stop after the first piece. A subsequent plan must validate and reuse it.
        auto interruptedParts = prepareUploadParts(inspectUploads({testLocal}), 4, 0, {}, {});
        core::StopSource cutStop;
        auto keepCut = std::make_shared<std::atomic_bool>(true);
        auto interruptedCut = cleanup::prepare(interruptedParts, true, true, true, cutStop.get_token(),
            [&](const UploadItem&, cleanup::Phase phase, double) {
                if (phase == cleanup::Phase::written) cutStop.request_stop();
            }, keepCut);
        if (interruptedCut || interruptedParts.error != PlanError::cancelled || !QFile::exists(testSource)) return false;
        auto testParts = prepareUploadParts(inspectUploads({testLocal}), 4, 0, {}, {});
        bool rewrote = false, comparedExisting = false;
        auto prepared = cleanup::prepare(testParts, true, true, true, {},
            [&](const UploadItem& input, cleanup::Phase phase, double) {
                if (input.part.index == 1 && phase == cleanup::Phase::cutting) rewrote = true;
                if (input.part.index == 1 && phase == cleanup::Phase::checking) comparedExisting = true;
            }, {}, {}, {}, false);
        if (rewrote || !comparedExisting) return false;
        cleanup::accept(prepared);
        if (testParts.error != PlanError::none || testParts.items.size() != 3 ||
            !testParts.items[0].retireOriginal || !QFile::exists(testSource)) return false;
        QByteArray data;
        for (const auto& part : testParts.items) {
            QFile f(QString::fromStdU16String(part.source.u16string()));
            if (!f.open(QIODevice::ReadOnly)) return false;
            data.append(f.readAll());
        }
        auto collision = prepareUploadParts(inspectUploads({testLocal}), 4, 0, {}, {});
        (void)cleanup::prepare(collision, true, true, false, {});
        if (collision.error == PlanError::none || data != "123456789") return false;
        // A rejected second split must not hold the source open in a background cleanup.
        if (!testParts.items[0].retireOriginal() || QFile::exists(testSource)) {
            std::cerr << "Could not retire the verified split source after a name collision\n";
            return false;
        }
        if (cleanup::removePublished(testParts.items[0], false, {}) ||
            !cleanup::removePublished(testParts.items[1], true, {}) ||
            !std::filesystem::exists(testParts.items[0].source) || std::filesystem::exists(testParts.items[1].source) ||
            !std::filesystem::exists(testParts.items[2].source)) return false;
    }
    auto metadata = std::make_shared<SavedUpload>(*batch.back());
    metadata->id = QUuid::createUuid().toRfc4122().toHex();
    metadata->file.source = root.toStdU16String();
    metadata->file.source /= "video.mkv";
    metadata->file.generatedText = "[General]\nprivate-metadata-tag = Ficción\n";
    journal.append({metadata});
    auto report = UploadJournal(path).restore();
    if (report.size() != 5 || report.back()->file.generatedText != metadata->file.generatedText ||
        report.back()->file.uploadBytes() != static_cast<qint64>(metadata->file.generatedText.size()) ||
        video::uploadName(report.back()->file) != "video.mkv.txt") return false;
    auto remote = prepareUploads(imports::inspect(imports::links(demoLinks()), demoImport, {}), false, {}, "/Fotos");
    if (remote.items.size() != 2) return false;
    std::vector<UploadRecord> copies;
    for (auto& item : remote.items) {
        auto copy = std::make_shared<SavedUpload>(*batch.back());
        copy->id = QUuid::createUuid().toRfc4122().toHex();
        copy->file = std::move(item);
        copies.push_back(std::move(copy));
    }
    journal.append(copies);
    const auto restored = UploadJournal(path).restore();
    if (restored.size() != 7) return false;
    for (std::size_t i = 0; i < copies.size(); ++i) {
        const auto& file = restored[5 + i]->file;
        if (!file.remote || !file.source.empty() || !imports::valid(file) ||
            file.remoteDirectory != "Fotos" || file.remote->info != copies[i]->file.remote->info ||
            file.remote->url() != copies[i]->file.remote->url()) return false;
    }
    auto clear = sql::prepare(db.get(), "SELECT data FROM jobs");
    while (sqlite3_step(clear.get()) == SQLITE_ROW) {
        const auto blob = QByteArray::fromRawData(static_cast<const char*>(sqlite3_column_blob(clear.get(), 0)),
                                                   sqlite3_column_bytes(clear.get(), 0));
        if (blob.contains("private-metadata-tag") || blob.contains("video.mkv") || blob.contains("mega.nz") ||
            blob.contains("Viaje") || blob.contains(QByteArray(20, 'A')) || blob.contains(QByteArray(20, 'B'))) return false;
    }
    clear.reset();
    journal.erase({metadata->id, copies[0]->id, copies[1]->id});
    {
        auto tree = std::make_shared<SavedUpload>(*batch.front());
        tree->id = QUuid::createUuid().toRfc4122().toHex();
        auto& members = tree->file.tree;
        const auto file = *std::ranges::find(members, false, &UploadTreeEntry::directory);
        members = {members.front(), file, file};
        members[2].relative = "sibling.bin";
        tree->file.part.bytes = tree->file.part.sourceBytes = file.part.bytes * 2;
        journal.append({tree});
        journal.markStarted(tree->id);
        auto receipt = journal.receiptWriter(*tree, true);
        receipt(0, 100);
        auto states = journal.checkpoints(*tree);
        UploadCheckpointKey one{1, 100, file.part.bytes}, two{2, 100, file.part.bytes};
        states.save(one, "slow");
        states.save(two, "fast");
        if (states.load(one) != "slow" || states.load(two) != "fast") return false;
        receipt(2, 102);
        UploadJournal reopened(path);
        auto sparse = reopened.restore().back();
        if (sparse->receipts != UploadReceipts{100, pendingMember, 102} ||
            sparse->confirmedCount() != 2 || sparse->remainingBytes() != file.part.bytes ||
            reopened.checkpoints(*sparse).load(one) != "slow" || !states.load(two).empty()) return false;
        reopened.receiptWriter(*sparse, true)(1, 101);
        if (!states.load(one).empty() || reopened.restore().back()->remainingBytes()) return false;
        journal.erase({tree->id});
        std::cout << "Independent folder checkpoints and sparse receipts survived restart\n";
    }
    auto checkpoint = journal.receiptWriter(*batch[0]);
    if (!checkpoint || journal.receiptWriter(*metadata) || journal.receiptWriter(*copies.front())) return false;
    const auto refusal = [](auto&& operation) {
        try { operation(); }
        catch (const std::exception&) { return true; }
        return false;
    };
    // A companion survives restart with the source stamp, destination and
    // account of the first part. Never allow a later part to claim the hash.
    {
        auto checksum = std::make_shared<SavedUpload>(*batch[1]);
        checksum->id = QUuid::createUuid().toRfc4122().toHex();
        checksum->file.generatedText = QCryptographicHash::hash("123456789", QCryptographicHash::Sha1).toHex().toStdString();
        journal.append({checksum});
        const auto restoredHash = UploadJournal(path).restore().back();
        if (restoredHash->identity != batch[1]->identity || restoredHash->destination != batch[1]->destination ||
            restoredHash->file.remoteDirectory != batch[1]->file.remoteDirectory ||
            restoredHash->file.generatedText != checksum->file.generatedText ||
            restoredHash->file.uploadBytes() != 40 || video::uploadName(restoredHash->file) != "private-name.bin.sha1")
            return false;
        journal.erase({checksum->id});
        checksum->file.part = batch[2]->file.part;
        if (!refusal([&] { journal.append({checksum}); })) return false;
    }
    // Stop after a split file was published, before preview/link callbacks.
    // The restarted job must only verify that exact node, never reserve the
    // same space or reuse the receipt for a sibling.
    {
        auto part = std::make_shared<SavedUpload>(*batch[2]);
        part->id = QUuid::createUuid().toRfc4122().toHex();
        journal.append({part});
        auto published = journal.receiptWriter(*part);
        if (!published || !refusal([&] { published(0, 77); })) return false;
        journal.markStarted(part->id);
        if (!refusal([&] { published(0, part->destination); })) return false;
        // Keep only authenticated bytes for this exact part and destination.
        UploadCheckpointKey scope{0, part->destination, part->file.part.bytes};
        scope.digest.front() = 0x42;
        const std::string secret{"secret-url-and-key\0binary", 25};
        auto store = journal.checkpoints(*part);
        store.save(scope, secret);
        journal.markStarted(part->id, true);
        if (!store.load(scope).empty()) return false;
        store.save(scope, "older");
        store.save(scope, secret);
        {
            UploadJournal reopened(path);
            auto afterCrash = reopened.checkpoints(*reopened.restore().back());
            if (afterCrash.load(scope) != secret || !afterCrash.hasContentDigest()) return false;
            auto native = scope;
            native.nativeVersion = true;
            if (!afterCrash.load(native).empty()) return false;
            afterCrash.save(native, secret);
            if (afterCrash.hasContentDigest() || !afterCrash.load(scope).empty() ||
                afterCrash.load(native) != secret) return false;
            afterCrash.save(scope, secret);
            auto modified = scope;
            ++modified.digest.back();
            if (!afterCrash.load(modified).empty()) return false;
            modified = scope;
            ++modified.parent;
            if (!afterCrash.load(modified).empty()) return false;
            auto wrong = *part;
            ++wrong.identity;
            if (!reopened.checkpoints(wrong).load(scope).empty()) return false;
            auto encrypted = sql::prepare(db.get(), "SELECT data FROM upload_progress");
            if (sqlite3_step(encrypted.get()) != SQLITE_ROW) return false;
            const auto sealed = QByteArray::fromRawData(static_cast<const char*>(sqlite3_column_blob(encrypted.get(), 0)),
                                                         sqlite3_column_bytes(encrypted.get(), 0));
            if (sealed.contains("secret-url-and-key")) return false;
        }
        sql::execute(db.get(), "UPDATE upload_progress SET data=zeroblob(length(data))");
        if (!store.load(scope).empty()) return false;
        store.save(scope, secret);
        published(0, 77);
        if (!store.load(scope).empty() || !refusal([&] { store.save(scope, secret); })) return false;
        if (!refusal([&] { published(0, 88); })) return false;
        auto recovered = UploadJournal(path).restore().back();
        if (!recovered->publishedFile() || recovered->receipts != UploadReceipts{77} ||
            recovered->remainingBytes() || recovered->file.part.index != 2 || !recovered->started) return false;
        auto retry = std::make_shared<SavedUpload>(*recovered);
        retry->id = QUuid::createUuid().toRfc4122().toHex();
        retry->started = false;
        journal.append({retry});
        const auto sealed = UploadJournal(path).restore().back();
        if (!sealed->publishedFile() || sealed->started || sealed->receipts != recovered->receipts ||
            sealed->remainingBytes()) return false;
        sql::execute(db.get(), "UPDATE receipts SET data=zeroblob(length(data))");
        if (!refusal([&] { (void)UploadJournal(path).restore(); })) return false;
        journal.erase({part->id, retry->id});
        if (journal.restore().size() != batch.size()) return false;
    }
    if (!refusal([&] { checkpoint(0, 100); })) return false; // Not started.
    journal.markStarted(batch[0]->id);
    checkpoint(0, 100);
    if (!refusal([&] { checkpoint(2, 102); }) || !refusal([&] { checkpoint(0, 100); })) return false;
    const auto first = UploadJournal(path).restore();
    if (first.size() != batch.size() || first.front()->receipts != UploadReceipts{100}) return false;
    auto continued = journal.receiptWriter(*first.front());
    continued(1, 101);
    sql::execute(db.get(), "CREATE TEMP TABLE original AS SELECT * FROM receipts;"
                            "UPDATE receipts SET data=(SELECT data FROM original WHERE ordinal=0) WHERE ordinal=1;");
    if (!refusal([&] { (void)UploadJournal(path).restore(); })) return false;
    sql::execute(db.get(), "UPDATE receipts SET data=(SELECT data FROM original WHERE ordinal=1) WHERE ordinal=1;"
                            "DROP TABLE original;");
    const auto checked = UploadJournal(path).restore();
    if (checked.front()->receipts != UploadReceipts{100, 101}) return false;
    {
        const auto testDb = fs::path{directory.filePath("terminal-retries.sqlite").toStdU16String()};
        persistence::TransferStore store{testDb};
        QString cancelled, failed;
        {
            TransferController results{testDb};
            if (!waitForIdle(results)) return false;
            results.recordUpload(video::uploadName(copies[0]->file), 0, false, true, 1, {}, {}, copies[0]);
            results.recordUpload(video::uploadName(batch[0]->file), 0, false, false, 1, {}, {}, checked.front());
            results.recordUpload("done.bin", 1, true, false, 1);
            if (!waitForIdle(results)) return false;
            cancelled = results.retryUploadId(0);
            failed = results.retryUploadId(1);
        }
        const auto hasWarning = [](TransferController& model) {
            const auto names = model.roleNames();
            for (int i = 0; i < model.rowCount(); ++i) {
                if (model.index(i).data(names.key("transferDetail")).toString() ==
                    TransferController::tr("Could not restore the retry details.") &&
                    !model.index(i).data(names.key("canRetry")).toBool()) return true;
            }
            return false;
        };
        const auto retryKey = store.uploadVault().keyId;
        Eraser retryCleanup{platform::CredentialKind::uploadRetry, retryKey};
        if (retryKey.empty() || retryKey == keyId || cancelled.isEmpty() || failed.isEmpty()) return false;
        int blobs = 0;
        store.visitUploadData([&](auto, std::span<const std::byte> bytes) {
            const auto buffer = QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            if (!buffer.contains("mega.nz") && !buffer.contains("Destination") &&
                !buffer.contains("private-name") && !buffer.contains(QByteArray(20,'A'))) ++blobs;
        });
        if (blobs != 2) return false;
        {
            TransferController results{testDb};
            if (!waitForIdle(results) || results.rowCount() != 3 || results.history()->rowCount() != 3) return false;
            const auto cloud = results.retryUploadRecord(cancelled);
            const auto savedFolder = results.retryUploadRecord(failed);
            if (!cloud || !cloud->file.remote || cloud->file.remote->url() != copies[0]->file.remote->url() ||
                !savedFolder || savedFolder->receipts != UploadReceipts{100, 101} ||
                savedFolder->file.tree.size() != batch[0]->file.tree.size() ||
                savedFolder->file.remoteDirectory != "Archivo/Imágenes" || savedFolder->folder != "Destination") return false;
        }
        // Replace a ciphertext with another valid one. Only the matching authenticated UUID can be used.
        auto raw = sql::open(testDb);
        auto replace = sql::prepare(raw.get(), "UPDATE upload_retry SET data=(SELECT data FROM upload_retry "
                                              "WHERE transfer_id=?) WHERE transfer_id=?");
        sql::bindText(replace.get(), 1, cancelled.toStdString());
        sql::bindText(replace.get(), 2, failed.toStdString());
        if (sqlite3_step(replace.get()) != SQLITE_DONE) return false;
        replace.reset();
        {
            TransferController results{testDb};
            if (!waitForIdle(results) || results.rowCount() != 3 || results.retryUploadRecord(failed) ||
                !results.retryUploadRecord(cancelled) || !hasWarning(results)) return false;
            results.dismissFinished(2, 1);
            if (!waitForIdle(results) || results.rowCount() != 2 || store.uploadVault().empty) return false;
        }
        auto backup = platform::readCredential(retryCleanup.id());
        if (backup.status != platform::CredentialStatus::success ||
            platform::eraseCredential(retryCleanup.id()) != platform::CredentialStatus::success) return false;
        {
            TransferController results{testDb};
            if (!waitForIdle(results) || results.rowCount() != 2 || results.retryUploadRecord(cancelled) ||
                !hasWarning(results) || store.uploadVault().keyId != retryKey) return false;
        }
        if (platform::writeCredential(retryCleanup.id(), backup.secret.bytes()) != platform::CredentialStatus::success)
            return false;
        {
            TransferController results{testDb};
            if (!waitForIdle(results) || !results.retryUploadRecord(cancelled)) return false;
            results.dismissFinished(2, 2);
            if (!waitForIdle(results) || results.rowCount() != 1 || results.history()->rowCount() != 3 ||
                !store.uploadVault().keyId.empty() ||
                platform::readCredential(retryCleanup.id()).status != platform::CredentialStatus::notFound) return false;
        }
        std::cout << "Terminal retries: import, folder, swapped ciphertext, lost key, recovery and cleanup passed\n";
    }
    {
        const auto failBatch = [](int line) {
            qWarning() << "Batch clipboard regression at" << line;
            return false;
        };
        DesktopPreferences prefs(directory.filePath("batch-settings.ini"));
        const std::string_view publicUrl = "https://mega.nz/file/mockABCD#mock-link-key";
        if (QGuiApplication::platformName() == "offscreen") {
            TransferController model{fs::path{directory.filePath("batch-copy.sqlite").toStdU16String()}};
            model.setPreferences(prefs);
            if (!waitForIdle(model)) return failBatch(__LINE__);
            for (const auto* name : {"one.bin", "two.bin"})
                model.recordUpload(name, 123, true, false, 4, {},
                    {7, 103, std::make_shared<platform::Secret>(std::as_bytes(std::span(publicUrl)))}, {},
                    {QStringLiteral("D:/") + name, "/Destino", "local@example.test", "abcDEF02"});
            if (!waitForIdle(model)) return failBatch(__LINE__);
            const auto ids = model.selectableHistoryIds();
            if (ids.size() != 2) return failBatch(__LINE__);
            QStringList expected;
            for (const auto& id : ids) {
                if (!model.copyResultLink(id)) return failBatch(__LINE__);
                expected.append(QGuiApplication::clipboard()->text());
            }
            QString notice;
            const auto connection = QObject::connect(&prefs, &DesktopPreferences::copied, &model,
                [&](const QString& message) { notice = message; });
            model.copyHistorySelection(ids, nullptr, {});
            const bool idle = waitForIdle(model);
            QObject::disconnect(connection);
            if (!idle || !notice.endsWith(" / 2") ||
                QGuiApplication::clipboard()->text() != expected.join(QStringLiteral("\n\n")))
                return failBatch(__LINE__);
            // A selected result can disappear while another account is reconnecting.
            auto partial = ids;
            partial.append(QStringLiteral("absent"));
            model.copyHistorySelection(partial, nullptr, {});
            if (!waitForIdle(model) || model.historyMessage() != TransferController::tr("Some links could not be copied.") ||
                QGuiApplication::clipboard()->text() != expected.join(QStringLiteral("\n\n")))
                return failBatch(__LINE__);
            // The vault worker posts its result later. A newer single copy wins.
            model.copyHistorySelection(ids, nullptr, {});
            if (!model.copyResultLink(ids.last()) || !waitForIdle(model) ||
                QGuiApplication::clipboard()->text() != expected.last()) return failBatch(__LINE__);
            model.copyHistorySelection(ids, nullptr, {});
            QGuiApplication::clipboard()->setText("external");
            if (!waitForIdle(model) || QGuiApplication::clipboard()->text() != "external")
                return failBatch(__LINE__);
            model.copyHistorySelection(ids, nullptr, {});
            model.clearHistory();
            if (!waitForIdle(model) || model.history()->rowCount() ||
                QGuiApplication::clipboard()->text() != "external") return failBatch(__LINE__);
        }
    }
    auto unsafe = std::make_shared<SavedUpload>(*batch.back());
    unsafe->id = QUuid::createUuid().toRfc4122().toHex();
    unsafe->file.remoteDirectory = "Untrusted/../Folder";
    try {
        journal.append({unsafe});
        return false;
    } catch (const std::exception&) {}
    auto retryFolder = std::make_shared<SavedUpload>(*checked.front());
    retryFolder->id = QUuid::createUuid().toRfc4122().toHex();
    journal.append({retryFolder});
    journal.markStarted(retryFolder->id);
    auto retryWriter = journal.receiptWriter(*retryFolder);
    retryWriter(2, 102);
    if (UploadJournal(path).restore().back()->receipts != UploadReceipts{100, 101, 102}) return false;
    journal.erase({retryFolder->id});
    journal.reorder({batch[3]->id, batch[0]->id, batch[2]->id, batch[1]->id});
    journal.erase({batch[1]->id});
    try {
        journal.append({batch[1], batch[0]});
        return false;
    } catch (const std::exception&) {}
    const auto items = UploadJournal(path).restore();
    if (items.size() != 3 || !items[1]->shareAfterUpload || items[0]->shareAfterUpload ||
        items[2]->shareAfterUpload || items[0]->id != batch[3]->id || items[0]->started ||
        items[0]->file.remoteDirectory != "private-name.bin" || items[1]->file.remoteDirectory != "Archivo/Imágenes" ||
        items[0]->file.part.offset != 8 || items[0]->file.part.bytes != 1 ||
        items[0]->file.part.modified != batch[3]->file.part.modified ||
        items[0]->file.part.suffix() != ".part3-3" || items[1]->identity != batch[0]->identity ||
        items[1]->receipts != UploadReceipts{100, 101} ||
        items[1]->destination != 987654321 || items[1]->file.tree.size() != 3 || !items[1]->started ||
        items[1]->file.source != batch[0]->file.source || items[2]->id != batch[2]->id) return false;
    auto read = sql::prepare(db.get(), "SELECT data FROM jobs");
    while (sqlite3_step(read.get()) == SQLITE_ROW) {
        const auto blob = QByteArray::fromRawData(static_cast<const char*>(sqlite3_column_blob(read.get(), 0)),
                                                   sqlite3_column_bytes(read.get(), 0));
        if (blob.contains("Archivo") || blob.contains("private-name") || blob.contains("example.test") || blob.contains("Destination") ||
            blob.contains(QByteArray("p\0r\0i\0v\0a\0t\0e", 13))) return false;
    }
    read.reset();
    // Recreate all legacy envelopes with the fixture vault's key. Versions 1 and 2 targeted
    // the saved parent. Version 3 added a relative directory and version 4 added report text.
    const auto testKey = platform::readCredential(eraser.id());
    if (testKey.secret.bytes().size() != crypto_secretbox_KEYBYTES) return false;
    for (quint32 format : {0x4d425501u, 0x4d425502u, 0x4d425503u, 0x4d425504u, 0x4d425505u, 0x4d425506u}) {
        const auto& job = *items.front();
        const auto& part = job.file.part;
        QByteArray payload;
        QDataStream stream(&payload, QIODevice::WriteOnly);
        stream.setVersion(QDataStream::Qt_6_0);
        stream << format << job.id << job.identity << job.destination << job.importId << job.folder
               << QString::fromStdU16String(job.file.source.u16string()) << qint64(part.sourceBytes)
               << qint64(part.offset) << qint64(part.bytes) << qint32(part.index) << qint32(part.count)
               << qint64(part.modified.time_since_epoch().count());
        if (format >= 0x4d425502u) stream << true;
        if (format >= 0x4d425503u) stream << QByteArrayLiteral("Library");
        if (format >= 0x4d425504u) stream << QByteArray{};
        if (format >= 0x4d425505u) stream << false;
        stream << quint32(0);
        if (format >= 0x4d425506u) stream << quint32(0);
        QByteArray sealed(crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES + payload.size(), Qt::Uninitialized);
        auto* raw = reinterpret_cast<unsigned char*>(sealed.data());
        randombytes_buf(raw, crypto_secretbox_NONCEBYTES);
        if (crypto_secretbox_easy(raw + crypto_secretbox_NONCEBYTES,
                reinterpret_cast<const unsigned char*>(payload.constData()), payload.size(), raw,
                reinterpret_cast<const unsigned char*>(testKey.secret.bytes().data()))) return false;
        auto update = sql::prepare(db.get(), "UPDATE jobs SET data=? WHERE id=?");
        if (sqlite3_bind_blob(update.get(), 1, raw, static_cast<int>(sealed.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_bind_text(update.get(), 2, job.id.constData(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_step(update.get()) != SQLITE_DONE) return false;
        const auto old = UploadJournal(path).restore();
        if (old.size() != 3 || old.front()->file.remoteDirectory != (format >= 0x4d425503u ? "Library" : "") ||
            !old.front()->file.remoteRoot.empty() || !old.front()->file.generatedText.empty() || old.front()->shareAfterUpload != (format >= 0x4d425502u) ||
            old.front()->destination != job.destination || old.front()->file.part.index != 3) return false;
    }
    {
        sql::Transaction corrupt(db.get());
        sql::execute(db.get(), "UPDATE jobs SET data=zeroblob(length(data)) WHERE position=2");
        corrupt.commit();
        try {
            (void)UploadJournal(path).restore();
            return false;
        } catch (const std::exception&) {}
    }
    journal.erase({batch[0]->id, batch[2]->id, batch[3]->id});
    if (!journal.restore().empty() || platform::readCredential(eraser.id()).status != platform::CredentialStatus::notFound)
        return false;
    if (!refusal([&] { continued(2, 103); })) return false;
    auto remains = sql::prepare(db.get(), "SELECT count(*) FROM receipts");
    if (sqlite3_step(remains.get()) != SQLITE_ROW || sqlite3_column_int(remains.get(), 0) != 0 ||
        platform::readCredential(eraser.id()).status != platform::CredentialStatus::notFound) return false;
    std::cout << "Encrypted upload journal: folder checkpoints, retries, formats 1-6, rollback, tampering and key cleanup passed\n";
    return true;
}

bool verifyUploadRestart(const QTemporaryDir& dir)
{
    const auto reject = [](int at) { std::cerr << "Upload restart failure at " << at << "\n"; return false; };
    using namespace mb2;
    using namespace desktop;
    const auto path = dir.filePath(QStringLiteral("restart.sqlite"));
    const auto wait = [](auto predicate) {
        QElapsedTimer timeout;
        timeout.start();
        while (!predicate() && timeout.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return predicate();
    };
    const auto role = [](UploadQueue* model, int row, const QByteArray& name) {
        return model->data(model->index(row), model->roleNames().key(name, -1));
    };
    QList<QUrl> urls;
    for (int i = 0; i < 4; ++i) {
        QFile f(dir.filePath(QStringLiteral("resume-%1.bin").arg(i)));
        if (!f.open(QIODevice::WriteOnly) || f.write("data") != 4) return reject(__LINE__);
        urls.append(QUrl::fromLocalFile(f.fileName()));
    }
    const auto db = persistence::sqlite::open(std::filesystem::path{path.toStdU16String()});
    // Clean up this test's random vault key even if an assertion fails midway.
    struct Cleanup {
        sqlite3* db;
        ~Cleanup() {
            try {
                auto row = persistence::sqlite::prepare(db, "SELECT key_id FROM vault");
                if (sqlite3_step(row.get()) == SQLITE_ROW) {
                    const auto id = persistence::sqlite::readText(row.get(), 0);
                    (void)platform::eraseCredential({platform::CredentialKind::uploadQueue, id});
                }
            } catch (const std::exception&) {}
        }
    } cleanup{db.get()};
    const auto usageMatches = [&] {
        auto check = persistence::sqlite::prepare(db.get(),
            "SELECT items=(SELECT count(*) FROM jobs) AND bytes=(SELECT coalesce(sum(length(data)),0) FROM jobs) "
            "FROM blob_usage WHERE name='jobs'");
        return sqlite3_step(check.get()) == SQLITE_ROW && sqlite3_column_int(check.get(), 0) == 1;
    };
    {
        const auto root = dir.filePath("reviewed");
        if (!QDir().mkpath(root) || !QFile::copy(urls.front().toLocalFile(), root + "/a") ||
            !QFile::copy(urls.back().toLocalFile(), root + "/b")) return reject(__LINE__);
        auto selected = mega_service::filterUploads(mega_service::inspectUploads({
            std::filesystem::path(root.toStdU16String())}), {true, true, false});
        selected.remoteRoot = "Reviewed";
        UploadRequest request;
        request.id = QUuid::createUuid().toRfc4122().toHex();
        request.files = {QUrl::fromLocalFile(root)};
        request.folder = 77;
        request.verifyParts = false;
        request.destinationPath = "/test";
        request.identity = 4;
        request.selection = std::make_shared<const mega_service::UploadSelection>(selected);
        UploadJournal journal(path);
        journal.saveRequest(request);
        const auto pending = journal.cuts();
        if (pending.size() != 1) return reject(__LINE__);
        const auto& restored = pending.front().request;
        if (restored.verifyParts || !restored.selection || restored.folder != 77 || restored.destinationPath != "/test" ||
            restored.selection->files != 1 || restored.selection->remoteRoot != "Reviewed") return reject(__LINE__);
        const auto plan = mega_service::prepareUploads(*restored.selection, false, {}, {});
        if (plan.items.size() != 1 || plan.items.front().tree.size() != 2 ||
            plan.items.front().tree.back().relative != selected.sources.front().branches.front().entries.front().relative)
            return reject(__LINE__);
        journal.forgetCut(request.id);
    }
    // A close after submission, including the free-space search, keeps the request.
    for (int phase = 0; phase < 4; ++phase) {
        const QByteArray ref(32, 'b');
        int logins = 0;
        std::atomic_int calls{0};
        if (phase >= 2) {
            auto record = std::make_shared<SavedUpload>();
            record->id = QUuid::createUuid().toRfc4122().toHex();
            record->identity = 4;
            record->destination = 1;
            record->folder = "/";
            record->importId = QString::fromLatin1(ref);
            record->file = mega_service::prepareUploads(mega_service::inspectUploads({
                std::filesystem::path(urls.front().toLocalFile().toStdU16String())}), false, {}, {}).items.at(0);
            UploadJournal journal(path);
            journal.append({record});
            journal.markStarted(record->id, false);
        } else {
            AccountController original;
            AccountTest::setExample(original, true, 3);
            auto* queue = original.uploadQueue();
            queue->openJournal(path);
            if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
            if (phase == 0) AccountTest::enterSubfolder(original);
            original.uploadBatch({urls.front()}, {QVariant::fromValue(&original)}, phase == 1, 0);
            queue->stopScheduling();
            original.requestShutdown();
            if (!wait([&] { return !queue->draining(); }) || UploadJournal(path).cuts().size() != 1)
                return reject(__LINE__);
        }
        AccountController owner;
        AccountBook book(owner, {});
        AccountTest::setUploadFixture(owner, 3, [&](const QString&, core::StopToken) { ++calls; return true; });
        if (phase >= 2) AccountTest::queuedLogin(owner, ref, logins, phase == 3);
        auto* queue = owner.uploadQueue();
        queue->openJournal(path);
        if (!wait([&] { return calls == 1 && !queue->running() && !queue->draining(); }) ||
            logins != (phase >= 2 ? phase - 1 : 0) || !UploadJournal(path).restore().empty() || !UploadJournal(path).cuts().empty()) {
            std::cerr << "Auto recovery phase " << phase << " logins=" << logins << " uploads=" << calls << std::endl;
            return reject(__LINE__);
        }
    }
    for (bool merge : {false, true}) {
        const auto source = dir.filePath(merge ? "resume-local.bin.part1-1" : "cut");
        const auto destination = dir.filePath(merge ? "resume-local.bin" : "cut.part1-1");
        const auto plan = dir.filePath("file-work.dat");
        const QByteArray bytes(524288, 'p');
        QFile input(source);
        if (!input.open(QIODevice::NewOnly | QIODevice::WriteOnly) || input.write(bytes) != bytes.size()) return reject(__LINE__);
        input.close();
        {
            FileTools files;
            files.openRecovery(plan);
            files.beforeVerification = [&] { files.requestShutdown(); };
            files.start({QUrl::fromLocalFile(source)}, QUrl::fromLocalFile(dir.path()), 1, merge);
            if (!wait([&] { return !files.busy() && !files.draining(); }) || !QFile::exists(plan) ||
                QFile::exists(destination)) {
                std::cerr << "File close merge=" << merge << " plan=" << QFile::exists(plan) << " dest=" << QFile::exists(destination)
                          << " msg=" << files.message().toStdString() << std::endl;
                return reject(__LINE__);
            }
        }
        (void)FileTools::takeCopyTotals();
        FileTools files;
        files.openRecovery(plan);
        if (!wait([&] { return !files.busy() && !files.draining(); })) return reject(__LINE__);
        QFile result(destination);
        const auto [copied, cloned] = FileTools::takeCopyTotals();
        if (!result.open(QIODevice::ReadOnly) || result.readAll() != bytes || copied || cloned ||
            QFile::exists(plan)) return reject(__LINE__);
    }
    {
        const auto plan = dir.filePath("missing-work.dat");
        const auto source = dir.filePath("vanished.bin.part1-1");
        QFile input(source);
        if (!input.open(QIODevice::NewOnly | QIODevice::WriteOnly) || input.write("data") != 4) return reject(__LINE__);
        input.close();
        {
            FileTools files;
            files.openRecovery(plan);
            files.beforeVerification = [&] { files.requestShutdown(); };
            files.start({QUrl::fromLocalFile(source)}, QUrl::fromLocalFile(dir.path()), 0, true);
            if (!wait([&] { return !files.busy() && !files.draining(); })) return reject(__LINE__);
        }
        const auto stages = [&] { return QDir(dir.path()).entryList({".mb2-parts-*"}, QDir::Dirs | QDir::Hidden); };
        if (!input.remove() || stages().size() != 1) return reject(__LINE__);
        // A new automatic merge arrives while recovery reads the pending manual task.
        // Closing immediately a second time must retain both. The missing input may
        // not block the valid merge or authorize removal of unrelated files.
        const auto output = dir.filePath("arrived.bin");
        const auto incoming = output + ".part1-1";
        if (!QFile::copy(urls.front().toLocalFile(), incoming)) return reject(__LINE__);
        const QFileInfo part(incoming);
        const auto metadata = part.canonicalFilePath().toUtf8() + '\0' + QByteArray::number(part.size()) + '/' +
            QByteArray::number(part.lastModified().toMSecsSinceEpoch()) + '/' + QByteArray::number(part.birthTime().toMSecsSinceEpoch());
        const auto stamp = QString::fromLatin1(QCryptographicHash::hash(metadata, QCryptographicHash::Sha256).toHex());
        {
            FileTools loading;
            loading.openRecovery(plan);
            loading.queueMerge(incoming, {stamp}, false);
            loading.requestShutdown();
            if (!wait([&] { return !loading.busy() && !loading.draining(); }) || QFile::exists(output))
                return reject(__LINE__);
        }
        FileTools files;
        QString failed;
        QObject::connect(&files, &FileTools::recoveryFailed, &files, [&](QString id) { failed = id; });
        files.openRecovery(plan);
        if (!wait([&] { return !files.busy() && !files.draining(); }) || failed.isEmpty() || stages().empty()) {
            std::cerr << "Missing recovery " << files.message().toStdString() << " stages=" << stages().size()
                      << " warned=" << !failed.isEmpty() << std::endl;
            return reject(__LINE__);
        }
        QFile arrived(output);
        if (!arrived.open(QIODevice::ReadOnly) || arrived.readAll() != "data" || !QFile::exists(incoming))
            return reject(__LINE__);
        files.discardFailure(failed);
        if (!wait([&] { return !files.draining(); }) || QFile::exists(plan) || !stages().empty()) return reject(__LINE__);
    }
    // Fail on the second new row. The original, an older frozen job and
    // unrelated files must survive. No unsaved part may remain in the queue.
    for (const bool automatic : {false, true}) {
        DesktopPreferences prefs(dir.filePath("staged-upload.ini"));
        prefs.setFreezeUploads(true);
        std::atomic_int calls{0};
        AccountController owner;
        owner.setPreferences(prefs);
        AccountTest::setUploadFixture(owner, 3, [&](const QString&, core::StopToken) { ++calls; return true; });
        AccountTest::freeSpace(owner, 8 * 1024 * 1024);
        auto* queue = owner.uploadQueue();
        queue->openJournal(path);
        if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
        owner.uploadBatch({urls.front()}, {}, false, 0);
        if (!wait([&] { return queue->count() == 1 && UploadJournal(path).restore().size() == 1; }))
            return reject(__LINE__);
        const auto first = role(queue, 0, "uploadId").toString();
        const auto name = dir.filePath("failed-staging.bin");
        const auto a = name + ".part1-2", b = name + ".part2-2";
        const QByteArray expected(1048600, 'd');
        QFile source(name);
        if (!source.open(QIODevice::WriteOnly | QIODevice::NewOnly) || source.write(expected) != expected.size())
            return reject(__LINE__);
        source.close();
        persistence::sqlite::execute(db.get(), "CREATE TRIGGER reject_batch BEFORE INSERT ON jobs "
            "WHEN (SELECT count(*) FROM jobs)=2 BEGIN SELECT RAISE(ABORT,'test'); END;");
        const auto submit = [&] {
            owner.uploadBatch({QUrl::fromLocalFile(name)}, {QVariant::fromValue(&owner)}, automatic, 1,
                              false, false, false, 0, {}, false, false, true, true);
        };
        // Reorder one new part around the older job before the storage
        // acknowledgement reaches the event loop. They are no longer adjacent.
        bool moved = false;
        const auto reorder = QObject::connect(queue, &UploadQueue::batchAdded, &owner, [&] {
            if (automatic) moved = queue->move(1, 0);
        });
        submit();
        if (!wait([&] { return !queue->storageWarning().isEmpty(); }) || moved != automatic)
            return reject(__LINE__);
        QObject::disconnect(reorder);
        persistence::sqlite::execute(db.get(), "DROP TRIGGER reject_batch");
        if (queue->count() != 1 || !UploadJournal(path).cuts().empty() || QFile::exists(a) || QFile::exists(b)) {
            std::cerr << "Rejected batch left " << queue->count() - 1 << " unsaved rows and "
                      << int(QFile::exists(a)) + int(QFile::exists(b)) << " staged parts\n";
            return reject(__LINE__);
        }
        if (calls || queue->running() || !queue->hasFrozen() || owner.queuedUploads() != 1 ||
            role(queue, 0, "uploadId").toString() != first ||
            UploadJournal(path).restore().size() != 1 || !usageMatches() || !source.open(QIODevice::ReadOnly) ||
            source.readAll() != expected) return reject(__LINE__);
        source.close();
        submit();
        if (!wait([&] { return queue->count() == 3 && !QFile::exists(name); }) ||
            UploadJournal(path).restore().size() != 3 || !usageMatches() || owner.queuedUploads() != 3 ||
            calls || !QFile::exists(a) || !QFile::exists(b))
            return reject(__LINE__);
        queue->cancelAll();
        if (!wait([&] { return UploadJournal(path).restore().empty(); }) ||
            !usageMatches() || !QFile::remove(a) || !QFile::remove(b)) return reject(__LINE__);
        std::cout << "Staged uploads (" << (automatic ? "automatic" : "manual")
                  << "): rejected journal append rolled back parts, kept older job and accepted retry\n";
    }
    for (const bool automatic : {false, true}) {
        DesktopPreferences prefs(dir.filePath("progressive.ini"));
        prefs.setFreezeUploads(false);
        std::atomic_int calls{0};
        AccountController owner;
        owner.setPreferences(prefs);
        AccountTest::setUploadFixture(owner, 3, [&](const QString&, core::StopToken) { ++calls; return true; });
        AccountTest::freeSpace(owner, 8 * 1024 * 1024);
        auto* queue = owner.uploadQueue();
        queue->openJournal(path);
        if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
        const auto name = dir.filePath(automatic ? "auto.bin" : "manual.bin");
        QFile source(name);
        if (!source.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
            source.write(QByteArray(2097153, 'p')) != 2097153) return reject(__LINE__);
        source.close();
        int batches = 0;
        QObject::connect(queue, &UploadQueue::batchAdded, &owner, [&] { ++batches; });
        owner.uploadBatch({QUrl::fromLocalFile(name)}, {QVariant::fromValue(&owner)}, automatic, 1,
                          false, false, false, 0, {}, false, false, false, false, true);
        if (!wait([&] { return calls == 3 && !owner.busy() && UploadJournal(path).restore().empty(); }) ||
            batches != 3 || !UploadJournal(path).cuts().empty() || !source.exists()) {
            std::cerr << "Progressive uploads auto=" << automatic << " calls=" << calls << " batches=" << batches << std::endl;
            return reject(__LINE__);
        }
    }
    const int repetitions = std::clamp(qEnvironmentVariableIntValue("MB2_RECOVERY_REPEAT"), 1, 500);
    for (int iteration = 0; iteration <= repetitions + 2; ++iteration)
    // A terminated process leaves an encrypted plan and an unfinished local piece.
    // Reopen the real queue twice to rule out duplicate promotion on startup.
    {
        using namespace mega_service;
        std::cerr << "Recovery iteration " << iteration << std::endl;
        const UploadPlan emptyPlan;
        if (emptyPlan.error != PlanError::none || !emptyPlan.items.empty()) return reject(__LINE__);
        const auto input = dir.filePath(QStringLiteral("recover-cut-%1.bin").arg(iteration));
        QFile source(input);
        const QByteArray expected(6 * 1048576 + 1, 'r');
        if (!source.open(QIODevice::NewOnly | QIODevice::WriteOnly) || source.write(expected) != expected.size())
            return reject(__LINE__);
        source.close();
        auto plan = prepareUploadParts(inspectUploads({std::filesystem::path(input.toStdU16String())}),
                                       4 * 1048576 + 1, 0, {}, {});
        SplitDraft draft;
        for (auto& item : plan.items) {
            auto job = std::make_shared<SavedUpload>();
            job->id = QUuid::createUuid().toRfc4122().toHex();
            job->identity = 3;
            job->destination = 17;
            job->folder = "/fixture";
            job->file = std::move(item);
            draft.frozen.insert(job->id);
            draft.records.push_back(job);
        }
        if (draft.records.size() != 2) return reject(__LINE__);
        UploadJournal(path).saveCut(draft);
        if (iteration == repetitions) {
            // Commit one piece and stop before the second exists. Reopening must
            // finish the same draft without duplicating the first job.
            UploadPlan partial;
            for (const auto& job : draft.records) partial.items.push_back(job->file);
            core::StopSource halt;
            bool promoted = false;
            auto pending = cleanup::prepare(partial, true, false, false, halt.get_token(), {}, {},
                [&](size_t slot, const UploadItem& file) {
                    if (slot || QFile::exists(input + ".part2-2")) return;
                    auto job = std::make_shared<SavedUpload>(*draft.records.front());
                    job->file = file;
                    UploadJournal(path).append({job}, {job->id}, {}, {}, job->id);
                    promoted = true;
                    halt.request_stop();
                });
            if (pending || !promoted || UploadJournal(path).restore().size() != 1 ||
                !QFile::exists(input + ".part1-2")) return reject(__LINE__);
        } else {
            QProcess child;
            const auto mode = iteration == repetitions + 1 ? "--interrupt-publish" :
                              iteration == repetitions + 2 ? "--interrupt-handoff" : "--interrupt-cut";
            child.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(mode), input});
            if (!child.waitForFinished(15000) || child.exitCode() != 42) return reject(__LINE__);
        }
#ifdef Q_OS_WIN
        if (iteration == 0) {
            QFile locked(input);
            if (!locked.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) return reject(__LINE__);
            UploadQueue offline(nullptr);
            offline.openJournal(path);
            if (!wait([&] { return !offline.restoring(); }) || offline.count() ||
                offline.storageWarning().isEmpty() || UploadJournal(path).cuts().size() != 1)
                return reject(__LINE__);
        }
#endif
        for (int pass = 0; pass < 2; ++pass) {
            UploadQueue queue(nullptr);
#ifdef Q_OS_WIN
            // Simulate transient sharing contention as the crashed process releases its handles.
            QFile busy(input);
            if (!pass && iteration == 0) {
                if (!busy.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) return reject(__LINE__);
                QTimer::singleShot(125, &busy, [&busy] { busy.close(); });
            }
#endif
            queue.openJournal(path);
            if (!wait([&] { return !queue.restoring(); }) || queue.count() != 2 || !queue.hasFrozen() ||
                !queue.storageWarning().isEmpty() || !UploadJournal(path).cuts().empty()) {
                std::cerr << "Pass=" << pass << " jobs=" << queue.count() << " warning="
                          << queue.storageWarning().toStdString() << " drafts=" << UploadJournal(path).cuts().size() << std::endl;
                qWarning() << "Recovered split pass" << pass << "count" << queue.count() << "frozen" << queue.hasFrozen()
                           << "restoring" << queue.restoring() << "warning" << queue.storageWarning();
                return reject(__LINE__);
            }
            QByteArray joined;
            for (const auto& record : UploadJournal(path).restore()) {
                QFile part(QString::fromStdU16String(record->file.source.u16string()));
                if (record->destination != 17 || record->identity != 3 || record->folder != "/fixture" ||
                    !draft.frozen.contains(record->id) || !part.open(QIODevice::ReadOnly)) return reject(__LINE__);
                joined += part.readAll();
            }
            if (joined != expected || !QFile::exists(input)) return reject(__LINE__);
        }
        UploadJournal(path).erase(draft.frozen.values());
        for (const auto& job : draft.records) {
            if (!QFile::remove(input + QString::fromStdString(job->file.part.suffix()))) return reject(__LINE__);
        }
        draft.removeOriginal = true;
        draft.verifyParts = false;
        UploadJournal(path).saveCut(draft);
        const auto savedCuts = UploadJournal(path).cuts();
        if (savedCuts.size() != 1 || savedCuts.front().verifyParts) return reject(__LINE__);
        const auto local = std::filesystem::path(input.toStdU16String());
        const auto timestamp = std::filesystem::last_write_time(local);
        if (!QFile::rename(input, input + ".old") || !QFile::copy(input + ".old", input)) return reject(__LINE__);
        std::filesystem::last_write_time(local, timestamp);
        UploadQueue changed(nullptr);
        QObject::connect(&changed, &UploadQueue::recoveryFailed, &changed, &UploadQueue::discardFailure);
        changed.openJournal(path);
        if (!wait([&] { return !changed.restoring() && !changed.draining(); }) || changed.count() ||
            changed.storageWarning().isEmpty() || !QFile::exists(input) || !UploadJournal(path).cuts().empty())
            return reject(__LINE__);
        if (!QFile::remove(input) || !QFile::remove(input + ".old")) return reject(__LINE__);
    }
    // A resumed pending sibling must not start items frozen before an exit or session loss.
    {
        const auto frozenPath = dir.filePath("frozen-upload.ini");
        DesktopPreferences prefs(frozenPath);
        prefs.setFreezeUploads(true);
        std::atomic_int calls{0};
        const auto receive = [&](const QString&, core::StopToken) { ++calls; return true; };
        const auto id = [&](UploadQueue* model, int row) { return role(model, row, "uploadId").toString(); };
        const auto frozen = [&](UploadQueue* model, int row) { return role(model, row, "uploadFrozen").toBool(); };
        QString first, second, third, fourth;
        {
            AccountController owner;
            owner.setPreferences(prefs);
            AccountTest::setUploadFixture(owner, 3, receive);
            AccountTest::freeSpace(owner, 1000);
            auto* queue = owner.uploadQueue();
            queue->suspend(true);
            queue->openJournal(path);
            if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
            owner.uploadBatch(urls, {}, false, 0);
            if (!wait([&] { return queue->count() == 4; }) || !queue->hasFrozen()) return reject(__LINE__);
            first = id(queue, 0);
            second = id(queue, 1);
            third = id(queue, 2);
            fourth = id(queue, 3);
            if (!wait([&] { return UploadJournal(path).restore().size() == 4; })) return reject(__LINE__);
            // A failed commit must not release a single upload or part of a batch.
            persistence::sqlite::execute(db.get(), "CREATE TRIGGER reject_thaw BEFORE DELETE ON frozen_uploads "
                "WHEN (SELECT count(*) FROM frozen_uploads)=3 BEGIN SELECT RAISE(ABORT,'test'); END;");
            queue->suspend(false);
            queue->unfreeze();
            if (!wait([&] { return !queue->storageWarning().isEmpty(); }) || calls || queue->running())
                return reject(__LINE__);
            QSet<QByteArray> savedHolds;
            UploadJournal checkpoint(path);
            if (checkpoint.restore(&savedHolds).size() != 4 || savedHolds.size() != 4) return reject(__LINE__);
            try { checkpoint.markStarted(first.toLatin1()); return reject(__LINE__); }
            catch (const std::exception&) {}
            persistence::sqlite::execute(db.get(), "DROP TRIGGER reject_thaw");
            queue->suspend(true);
            queue->resumeAccount(1);
            // Change row positions before the storage thread acknowledges the release.
            if (!queue->move(3, 0)) return reject(__LINE__);
            AccountTest::detachUploads(owner);
            if (!wait([&] { return !frozen(queue, 2); }) || !frozen(queue, 1) || id(queue, 2) != second ||
                !role(queue, 2, "savedJob").toBool() || !queue->hasFrozen() || calls) return reject(__LINE__);
            queue->stopScheduling();
        }
        prefs.setFreezeUploads(false);
        {
            AccountController owner;
            owner.setPreferences(prefs);
            AccountTest::setUploadFixture(owner, 3, receive);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path);
            if (!wait([&] { return !queue->restoring(); }) || queue->count() != 4 ||
                !queue->hasFrozen() || id(queue, 0) != fourth || !frozen(queue, 0) || !frozen(queue, 1) ||
                id(queue, 2) != second || frozen(queue, 2) || !frozen(queue, 3)) return reject(__LINE__);
            if (!queue->resumeSaved(second, &owner) ||
                !wait([&] { return calls && !queue->running(); }) || calls != 1 || queue->count() != 3 ||
                !role(queue, 1, "savedJob").toBool() || !frozen(queue, 1)) return reject(__LINE__);
            if (!queue->resumeSaved(first, &owner) ||
                !wait([&] { return calls >= 2 && !queue->running(); }) || calls != 2 || queue->count() != 2 ||
                !frozen(queue, 0) || !frozen(queue, 1) || !queue->storageWarning().isEmpty()) return reject(__LINE__);
            queue->unfreeze();
            if (!wait([&] { return !queue->hasFrozen(); }) || calls != 2 || !role(queue, 0, "savedJob").toBool())
                return reject(__LINE__);
            queue->stopScheduling();
        }
        {
            AccountController owner;
            AccountTest::setUploadFixture(owner, 3, receive);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path);
            if (!wait([&] { return !queue->restoring(); }) || queue->count() != 2 ||
                queue->hasFrozen() || id(queue, 0) != fourth || id(queue, 1) != third ||
                !queue->resumeSaved(third, &owner) || !wait([&] { return calls == 4 && !queue->running(); }) ||
                queue->count() || !queue->storageWarning().isEmpty()) return reject(__LINE__);
        }
        if (!UploadJournal(path).restore().empty()) return reject(__LINE__);
        std::cout << "Frozen uploads: atomic rollback, reorder, detach, two restarts and selective release passed\n";
    }
    // The upload journal and transfer history use separate SQLite databases.
    // If the latter cannot commit, the only recovery copy must survive exit.
    {
        const auto history = std::filesystem::path{dir.filePath("result-failure.sqlite").toStdU16String()};
        std::atomic_int calls{0};
        const auto receive = [&](const QString&, core::StopToken) { ++calls; return false; };
        {
            TransferController results{history};
            AccountController owner;
            AccountTest::setUploadFixture(owner, 3, receive);
            QObject::connect(&owner, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path, history);
            if (!wait([&] { return !queue->restoring() && !results.busy(); })) return reject(__LINE__);
            const auto journal = persistence::sqlite::open(history);
            persistence::sqlite::execute(journal.get(), "CREATE TRIGGER reject_result BEFORE INSERT ON terminal_transfer "
                "BEGIN SELECT RAISE(ABORT,'test'); END;");
            owner.uploadBatch({urls[0]}, {}, false, 0);
            if (!wait([&] { return calls && !queue->running() && !results.busy(); }) ||
                results.rowCount() != 1 || results.history()->rowCount() || results.retryUploadId(0).isEmpty())
                return reject(__LINE__);
            persistence::sqlite::execute(journal.get(), "DROP TRIGGER reject_result");
        }
        const auto retained = UploadJournal(path).restore();
        if (retained.size() != 1 || !retained.front()->started || calls != 1) {
            std::cerr << "Terminal write failure: " << retained.size() << " recoverable uploads after exit, expected one\n";
            return reject(__LINE__);
        }
        // Retry after the history writer recovers. Now fail the other side:
        // the terminal row commits, but the job cannot yet be retired.
        const auto id = retained.front()->id;
        {
            TransferController results{history};
            AccountController owner;
            AccountTest::setUploadFixture(owner, 3, [&](const QString&, core::StopToken) { ++calls; return true; });
            QObject::connect(&owner, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path, history);
            if (!wait([&] { return !queue->restoring() && !results.busy(); }) || queue->count() != 1 ||
                results.rowCount() || !role(queue, 0, "interruptedJob").toBool()) return reject(__LINE__);
            persistence::sqlite::execute(db.get(), "CREATE TRIGGER reject_retire BEFORE DELETE ON jobs "
                "BEGIN SELECT RAISE(ABORT,'test'); END;");
            if (!queue->resumeSaved(QString::fromLatin1(id), &owner) ||
                !wait([&] { return !queue->running() && !results.busy() && !queue->storageWarning().isEmpty(); }) ||
                results.rowCount() != 1 || calls != 2) return reject(__LINE__);
        }
        persistence::sqlite::execute(db.get(), "DROP TRIGGER reject_retire");
        if (UploadJournal(path).restore().size() != 1 ||
            !persistence::TransferStore{history}.hasUploadResult(id.toStdString())) return reject(__LINE__);
        {
            TransferController results{history};
            AccountController owner;
            AccountTest::setUploadFixture(owner, 3, receive);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path, history);
            if (!wait([&] { return !queue->restoring() && !results.busy(); }) ||
                !queue->storageWarning().isEmpty() || queue->count() || calls != 2 ||
                results.rowCount() != 1 || !UploadJournal(path).restore().empty()) return reject(__LINE__);
        }
        std::cout << "Upload result: rejected insert, restart, retry, rejected erase and reconciliation passed\n";
    }
    // Retry in the same process after a history failure. Reject the first
    // replacement insert to check that rollback preserves the only copy.
    {
        const auto history = std::filesystem::path{dir.filePath("live-retry.sqlite").toStdU16String()};
        std::atomic_int calls{0};
        {
            DesktopPreferences prefs(dir.filePath("live-retry.ini"));
            TransferController results{history};
            results.setPreferences(prefs);
            AccountController owner;
            AccountTest::setUploadFixture(owner, 3, [&](const QString&, core::StopToken) { return ++calls > 1; });
            QObject::connect(&owner, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            auto* queue = owner.uploadQueue();
            queue->openJournal(path, history);
            if (!wait([&] { return !queue->restoring() && !results.busy(); })) return reject(__LINE__);
            const auto journal = persistence::sqlite::open(history);
            persistence::sqlite::execute(journal.get(), "CREATE TRIGGER reject_result BEFORE INSERT ON upload_retry "
                "BEGIN SELECT RAISE(ABORT,'test'); END;");
            owner.uploadBatch({urls[0]}, {}, false, 0);
            if (!wait([&] { return calls && !queue->running() && !results.busy(); }) ||
                results.history()->rowCount() || !wait([&] { return !queue->storageWarning().isEmpty(); }))
                return reject(__LINE__);
            persistence::sqlite::execute(journal.get(), "DROP TRIGGER reject_result");
            const auto id = results.retryUploadId(0);
            persistence::sqlite::execute(db.get(), "CREATE TRIGGER reject_retry BEFORE INSERT ON jobs "
                "BEGIN SELECT RAISE(ABORT,'test'); END;");
            if (id.isEmpty() || !queue->retryFinished(&results, id, &owner, false).isEmpty() ||
                !wait([&] { return queue->count() == 0; }) || calls != 1) return reject(__LINE__);
            persistence::sqlite::execute(db.get(), "DROP TRIGGER reject_retry");
            const auto retained = UploadJournal(path).restore();
            if (retained.size() != 1 || retained.front()->id != id.toLatin1() ||
                !queue->retryFinished(&results, id, &owner, false).isEmpty() ||
                !wait([&] { return calls == 2 && !queue->running() && !results.busy(); })) return reject(__LINE__);
        }
        TransferController reopened{history};
        if (!waitForIdle(reopened) || !UploadJournal(path).restore().empty() || reopened.rowCount() != 1 ||
            reopened.history()->rowCount() != 1) return reject(__LINE__);
        reopened.dismissFinished(2);
        if (!waitForIdle(reopened)) return reject(__LINE__);
        std::cout << "Live retry: rejected encrypted manifest, rollback and atomic job replacement passed\n";
    }
    // A server-side commit can win the race with a local shutdown. It must
    // leave the same durable result as an upload that finished a moment earlier.
    {
        const auto history = std::filesystem::path{dir.filePath("closing-upload.sqlite").toStdU16String()};
        DesktopPreferences prefs(dir.filePath("closing-upload.ini"));
        {
            TransferController results{history};
            results.setPreferences(prefs);
            std::atomic_bool entered = false;
            AccountController root;
            AccountTest::setUploadFixture(root, 3, [&](const QString&, core::StopToken stop) {
                entered = true;
                while (!stop.stop_requested()) QThread::msleep(1);
                return true; // publication confirmed, link creation interrupted
            });
            QObject::connect(&root, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            auto* jobs = root.uploadQueue();
            jobs->openJournal(path, history);
            if (!wait([&] { return !jobs->restoring() && !results.busy(); })) return reject(__LINE__);
            root.uploadBatch({urls[0]}, {}, false, 0, false, false, true, 0, QStringLiteral("/Closing"));
            if (!wait([&] { return entered.load(); })) return reject(__LINE__);
            jobs->stopScheduling();
            results.requestShutdown();
            root.requestShutdown();
            if (!wait([&] { return !root.needsShutdown() && !results.busy(); }) || jobs->running() ||
                results.rowCount() != 1) return reject(__LINE__);
        }
        TransferController restored{history};
        if (!waitForIdle(restored) || restored.rowCount() != 1 || !UploadJournal(path).restore().empty())
            return reject(__LINE__);
        const bool valid = restored.history()->rowCount() == 1;
        restored.dismissFinished(2);
        if (!waitForIdle(restored) || !valid) return reject(__LINE__);
        std::cout << "Upload confirmed during shutdown survived restart\n";
    }
    {
        std::atomic_int calls{0};
        int reported = 0;
        AccountController root;
        AccountTest::setUploadFixture(root, 3, [&](const QString&, core::StopToken stop) {
            ++calls;
            while (!stop.stop_requested()) QThread::msleep(1);
            return false;
        });
        AccountTest::freeSpace(root, 24); // Two queued files and a four-file batch, four bytes each.
        AccountTest::setFolder(root, 0x123456789abcULL);
        QObject::connect(&root, &AccountController::uploadEnded, &root, [&] { ++reported; });
        auto* queue = root.uploadQueue();
        queue->openJournal(path);
        queue->suspend(true);
        if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
        root.uploadBatch(urls, {}, false, 0, false, false, true, 0, QStringLiteral("A/../B"));
        if (queue->count() || !root.canAppend() || root.planningMessage().isEmpty()) return reject(__LINE__);
        root.uploadBatch({urls[0]}, {}, false, 0, false, false, false, 0, QStringLiteral("/Viajes/Álbum"));
        if (!wait([&] { return queue->count() == 1; })) return reject(__LINE__);
        root.uploadBatch({urls[0]}, {}, false, 0, false, false, false, 0, QStringLiteral("/Viajes/Álbum/"));
        if (!wait([&] { return root.canAppend(); }) || queue->count() != 1 || root.planningMessage().isEmpty())
            return false;
        root.uploadBatch({urls[0]}, {}, false, 0, false, false, false, 0, QStringLiteral("/Other"));
        if (!wait([&] { return queue->count() == 2; })) return reject(__LINE__);
        root.uploadBatch(urls, {}, false, 0, false, false, true, 0, QStringLiteral("Viajes/Álbum"));
        if (!wait([&] { return queue->count() == 6; }) || !queue->remove(0) || !queue->remove(0)) return reject(__LINE__);
        if (!wait([&] { return queue->count() == 4; }) || !queue->move(2, 0) || !queue->remove(3)) return reject(__LINE__);
        queue->setLimit(1); // Exercise one interrupted job and two pending jobs.
        queue->suspend(false);
        if (!wait([&] { return calls.load() == 1; }) || !queue->storageWarning().isEmpty()) return reject(__LINE__);
        const auto saved = UploadJournal(path).restore();
        if (saved.size() != 3 || !saved[0]->shareAfterUpload || !saved[1]->shareAfterUpload || !saved[0]->started || saved[1]->started || saved[0]->file.source.filename() != "resume-2.bin" ||
            saved[0]->file.remoteDirectory != "Viajes/Álbum" || saved[0]->destination != 0x123456789abcULL || !saved[0]->importId.isEmpty()) return reject(__LINE__);
        queue->stopScheduling();
        root.requestShutdown();
        if (!wait([&] { return !root.needsShutdown(); }) || reported || queue->running()) return reject(__LINE__);
    }
    {
        std::atomic_int calls{0};
        int failed = 0;
        int linkWarnings = 0;
        AccountController root;
        auto* queue = root.uploadQueue();
        queue->setLimit(1);
        AccountTest::setUploadFixture(root, 3, [&](const QString&, core::StopToken) { ++calls; return true; });
        QObject::connect(&root, &AccountController::uploadEnded, &root,
            [&](const QString&, qint64, bool success, bool, int, const QString& detail) {
                if (!success && detail == AccountController::tr("The source file or folder has changed.")) ++failed;
                if (success && detail == AccountController::tr("The upload completed but the link could not be created."))
                    ++linkWarnings;
            });
        auto* other = static_cast<AccountController*>(root.createSession());
        AccountTest::setExample(*other, true, 8);
        queue->openJournal(path);
        if (!wait([&] { return !queue->restoring(); }) || queue->count() != 3 || queue->running() ||
            !role(queue, 0, "interruptedJob").toBool() || !role(queue, 1, "savedJob").toBool()) return reject(__LINE__);
        const auto first = role(queue, 0, "uploadId").toString();
        const auto pending = role(queue, 1, "uploadId").toString();
        if (first.isEmpty() || first == pending || queue->resumeSaved(pending, other) ||
            queue->matchingSession(pending, {QVariant::fromValue(other), QVariant::fromValue(&root)}) != 1) return reject(__LINE__);
        QFile changed(urls[0].toLocalFile());
        if (!changed.open(QIODevice::Append) || changed.write("changed") != 7) return reject(__LINE__);
        changed.close();
        // Removed rows cannot be targeted by a stale confirmation and changed files cannot reach the SDK.
        if (!queue->resumeSaved(pending, &root) || !wait([&] { return !queue->running(); }) ||
            failed != 1 || calls != 1 || queue->count() != 1 || !queue->storageWarning().isEmpty()) return reject(__LINE__);
        // Missing local input must not hold valid siblings on the same account.
        if (
            queue->resumeSaved(pending, &root) || !queue->resumeSaved(first, &root) ||
            !wait([&] { return calls == 2 && !queue->running(); }) || queue->count() || linkWarnings != 2) return reject(__LINE__);
        // The worker returned no link. The files are still complete and the next private batch is independent.
        root.uploadBatch({urls[1]}, {}, false, 0);
        if (!wait([&] { return calls == 3 && !queue->running(); }) || linkWarnings != 2) return reject(__LINE__);
    }
    if (!UploadJournal(path).restore().empty()) return reject(__LINE__);
    {
        std::atomic_int calls{0};
        const std::filesystem::path attempts{dir.filePath("attempts.sqlite").toStdU16String()};
        auto firstAttempt = std::make_unique<TransferController>(attempts);
        AccountController root;
        auto* jobs = root.uploadQueue();
        auto* other = static_cast<AccountController*>(root.createSession());
        AccountTest::setExample(*other, true, 8);
        AccountTest::setUploadFixture(root, 3, [&](const QString&, core::StopToken) { return ++calls > 1; });
        AccountTest::setFolder(root, 0xabcd12345678ULL);
        QObject::connect(&root, &AccountController::uploadEnded, firstAttempt.get(), &TransferController::recordUpload);
        jobs->openJournal(path, attempts);
        if (!wait([&] { return !jobs->restoring() && !firstAttempt->busy(); })) return reject(__LINE__);
        QFile split(dir.filePath("retry-parts.bin"));
        if (!split.open(QIODevice::WriteOnly) || !split.resize(1048576 + 123)) return reject(__LINE__);
        split.close();
        jobs->setLimit(1); // Verify a held first part after a failure on the second.
        jobs->suspend(true);
        root.uploadBatch({QUrl::fromLocalFile(split.fileName())}, {}, false, 1, false, false, true, 0, QStringLiteral("Parts"));
        if (!wait([&] { return jobs->count() == 2; }) || !jobs->move(1, 0)) return reject(__LINE__);
        jobs->suspend(false);
        if (!wait([&] { return firstAttempt->rowCount() == 1 && !jobs->running() && !firstAttempt->busy(); }) ||
            jobs->count() != 1 || !role(jobs, 0, "held").toBool()) return reject(__LINE__);
        const auto id = firstAttempt->retryUploadId(0);
        firstAttempt.reset();
        TransferController results{attempts};
        QObject::connect(&root, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
        if (!waitForIdle(results) || results.rowCount() != 1 || results.retryUploadId(0) != id ||
            jobs->running() || calls != 1 || !role(jobs, 0, "held").toBool()) return reject(__LINE__);
        const auto original = results.retryUploadRecord(id);
        if (!original || !original->restored || original->started)
            return false;
        const auto info = jobs->retryInfo(&results, id, {QVariant::fromValue(other), QVariant::fromValue(&root)});
        if (!original || !original->shareAfterUpload || original->destination != 0xabcd12345678ULL ||
            original->file.part.index != 2 || original->file.part.offset != 1048576 || original->file.part.bytes != 123 ||
            info.value("owner").toInt() != 1 || jobs->retryFinished(&results, id, other, false).isEmpty()) return reject(__LINE__);
        // 1 MiB is reserved by the held first part. A retry must not consume
        // its reservation or discard the last restorable result on failure.
        AccountTest::freeSpace(root, 1048576 + 122);
        if (jobs->retryFinished(&results, id, &root, false) != AccountController::tr("No account has enough free space.") ||
            jobs->count() != 1 || results.retryUploadRecord(id) != original || calls != 1) {
            qWarning() << "A retry overbooked the account by one byte or lost its saved result";
            return false;
        }
        AccountTest::freeSpace(root, 1048576 + 123);
        // Switching folders must never retarget an earlier failed part. Preserve a manual global pause.
        jobs->suspend(true);
        AccountTest::setFolder(root, 0x456789abcdefULL);
        // Keep the terminal attempt until the replacement actually commits. Simulate an
        // unavailable jobs table using only the isolated upload journal, then restore it.
        if (!wait([&] { return UploadJournal(path).restore().size() == 1; })) return reject(__LINE__);
        jobs->suspend(false);
        persistence::sqlite::execute(db.get(), "ALTER TABLE jobs RENAME TO inaccessible_jobs");
        if (!jobs->retryFinished(&results, id, &root, false).isEmpty() || jobs->running()) return reject(__LINE__);
        const bool rejected = wait([&] { return !jobs->storageWarning().isEmpty(); });
        persistence::sqlite::execute(db.get(), "ALTER TABLE inaccessible_jobs RENAME TO jobs");
        jobs->suspend(true);
        if (!rejected || !waitForIdle(results) || results.retryUploadId(0) != id ||
            results.retryUploadRecord(id) != original || jobs->count() != 1 || calls != 1 ||
            jobs->running() || !role(jobs, 0, "held").toBool() ||
            UploadJournal(path).restore().size() != 1 ||
            persistence::TransferStore{attempts}.uploadVault().keyId.empty()) {
            qWarning() << "A rejected replacement lost the previous upload result or left a phantom job";
            return false;
        }
        {
            persistence::TransferStore reopened{attempts};
            const auto retry = UploadRetries::load(reopened);
            if (!retry.complete || !retry.records.contains(id.toStdString())) return reject(__LINE__);
        }
        // Reorder and withdraw one attempt before processing the storage acknowledgement.
        // Its callback must not dismiss the original result or touch the next attempt.
        if (!jobs->retryFinished(&results, id, &root, false).isEmpty() ||
            !jobs->move(1, 0) || !jobs->remove(0) || jobs->count() != 1 ||
            results.retryUploadId(0) != id || !role(jobs, 0, "held").toBool()) return reject(__LINE__);
        if (!jobs->retryFinished(&results, id, &root, false).isEmpty() ||
            jobs->retryFinished(&results, id, &root, false).isEmpty() || jobs->count() != 2 ||
            jobs->running() || results.retryUploadId(0) != id || !role(jobs, 0, "held").toBool() ||
            role(jobs, 1, "held").toBool() || role(jobs, 1, "shareAfterUpload").toBool()) return reject(__LINE__);
        const auto retriedId = role(jobs, 1, "uploadId").toByteArray();
        if (!wait([&] {
            auto current = UploadJournal(path).restore();
            return current.size() == 2 && current[1]->id == retriedId && !results.rowCount() && !results.busy();
        })) return reject(__LINE__);
        const auto saved = UploadJournal(path).restore();
        if (saved[1]->id == original->id || saved[1]->destination != original->destination ||
            saved[1]->identity != original->identity || saved[1]->file.source != original->file.source ||
            saved[1]->file.part.offset != original->file.part.offset || saved[1]->file.part.bytes != 123 ||
            saved[1]->file.remoteDirectory != "Parts/retry-parts.bin" ||
            saved[1]->file.part.index != 2 || saved[1]->shareAfterUpload) return reject(__LINE__);
        jobs->suspend(false);
        if (!wait([&] { return calls == 2 && !jobs->running() && !results.busy(); }) ||
            jobs->count() != 1 || !role(jobs, 0, "held").toBool() || results.rowCount() != 1 ||
            !results.retryUploadId(0).isEmpty() || results.history()->rowCount() != 2) return reject(__LINE__);
        if (!persistence::TransferStore{attempts}.uploadVault().keyId.empty()) return reject(__LINE__);
        jobs->cancelAll();
    }
    if (!UploadJournal(path).restore().empty()) return reject(__LINE__);
    {
        using namespace mega_service;
        const auto sourceDir = dir.filePath("Recovered folder");
        if (!QDir().mkpath(sourceDir)) return reject(__LINE__);
        for (const auto& name : {"one", "two", "three"}) {
            QFile chunk(QDir(sourceDir).filePath(name));
            if (!chunk.open(QIODevice::WriteOnly) || chunk.write("data") != 4) return reject(__LINE__);
        }
        const std::filesystem::path attempts{dir.filePath("tree-attempts.sqlite").toStdU16String()};
        std::map<std::uint64_t, tree::Member> cloud;
        std::atomic_int passes = 0;
        std::atomic_int writes = 0;
        const auto fixture = [&](const SavedUpload& original, UploadReceipts& receipts, const SaveUploadReceipt& save,
                                 core::StopToken stop) {
            const int pass = ++passes;
            const auto inspect = [&](std::uint64_t handle) -> std::optional<tree::Member> {
                if (!cloud.contains(handle)) return {};
                return cloud.at(handle);
            };
            const auto publish = [&](const UploadTreeEntry& entry, std::uint64_t parent, std::int64_t) {
                if (pass == 1 && writes == 2) return AccountUploadResult{{AccountStatus::expiredSession}};
                if (pass == 2 && writes == 3) return AccountUploadResult{{AccountStatus::cancelled}};
                AccountUploadResult reply{{AccountStatus::success}};
                const auto handle = std::uint64_t{400} + static_cast<std::uint64_t>(++writes);
                const auto name = entry.relative.empty() ? original.file.remoteRoot : uploadBaseName(entry.relative);
                const auto kind = entry.directory ? RemoteNodeKind::folder : RemoteNodeKind::file;
                reply.node = RemoteNode{handle, kind, name, entry.part.bytes};
                if (parent != original.destination) ++cloud.at(parent).children;
                cloud.emplace(handle, tree::Member{*reply.node, parent, true, 0});
                reply.disposition = UploadDisposition::published;
                return reply;
            };
            auto result = tree::upload(original.file.source, original.file.tree, original.file.part.bytes,
                                       original.destination, receipts, save, inspect, publish, stop, {}, original.file.remoteRoot);
            result.sessionOpen = result.result.status != AccountStatus::expiredSession;
            return result;
        };
        {
            AccountController root;
            auto* jobs = root.uploadQueue();
            AccountTest::setFolderFixture(root, fixture);
            jobs->openJournal(path);
            if (!wait([&] { return !jobs->restoring(); })) return reject(__LINE__);
            const QList<QUrl> folderUrls{QUrl::fromLocalFile(sourceDir)};
            jobs->inspect(folderUrls);
            if (!wait([&] { return jobs->selectionReady(); }) || !jobs->beginReview() ||
                jobs->applyReview("../data") || !jobs->applyReview(QStringLiteral("Fotos de París")) ||
                !wait([&] { return jobs->selectionReady(); })) return reject(__LINE__);
            root.uploadBatch(folderUrls, {}, false, 0, false, false, false, 0, {}, false, false, false, true);
            if (!wait([&] { return !jobs->running() && jobs->count() == 1 && passes == 1; }) ||
                !QFile::exists(sourceDir) || !role(jobs, 0, "uploadCleanup").toMap().value("enabled").toBool() ||
                writes != 2 || !role(jobs, 0, "interruptedJob").toBool() ||
                role(jobs, 0, "confirmedNodes").toInt() != 2) return reject(__LINE__);
        }
        {
            AccountController root;
            auto* jobs = root.uploadQueue();
            AccountTest::setFolderFixture(root, fixture);
            TransferController results{attempts};
            QObject::connect(&root, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            jobs->openJournal(path, attempts);
            if (!wait([&] { return !jobs->restoring() && !results.busy(); }) || jobs->count() != 1 ||
                role(jobs, 0, "confirmedNodes").toInt() != 2 || writes != 2 ||
                role(jobs, 0, "uploadFile").toString() != QStringLiteral("Fotos de París") ||
                !jobs->resumeSaved(role(jobs, 0, "uploadId").toString(), &root)) return reject(__LINE__);
            if (!wait([&] { return !jobs->running() && results.rowCount() == 1 && !results.busy(); }) ||
                writes != 3 || passes != 2 || jobs->count()) return reject(__LINE__);
        }
        {
            AccountController root;
            auto* jobs = root.uploadQueue();
            AccountTest::setFolderFixture(root, fixture);
            AccountTest::freeSpace(root, 10);
            TransferController results{attempts};
            QObject::connect(&root, &AccountController::uploadEnded, &results, &TransferController::recordUpload);
            jobs->openJournal(path, attempts);
            if (!wait([&] { return !jobs->restoring() && !results.busy(); }) ||
                jobs->count() || results.rowCount() != 1) return reject(__LINE__);
            const auto id = results.retryUploadId(0);
            const auto record = results.retryUploadRecord(id);
            if (!record || record->file.removeVersion.empty() || !QFile::exists(sourceDir) ||
                record->file.remoteRoot != "Fotos de París" || record->receipts.size() != 3 || record->remainingBytes() != 4 ||
                jobs->retryInfo(&results, id, {QVariant::fromValue(&root)}).value("confirmed").toInt() != 3)
                return reject(__LINE__);
            AccountTest::freeSpace(root, 3);
            if (jobs->retryFinished(&results, id, &root, false).isEmpty() || jobs->count() ||
                results.retryUploadRecord(id) != record || writes != 3) return reject(__LINE__);
            // Only the four bytes still unconfirmed count toward this retry.
            AccountTest::freeSpace(root, 4);
            if (!jobs->retryFinished(&results, id, &root, false).isEmpty()) return reject(__LINE__);
            if (!wait([&] { return !jobs->count() && !jobs->running() && !results.busy() && results.rowCount() == 1; }) ||
                !results.retryUploadId(0).isEmpty() || writes != 4 || passes != 3 ||
                root.freeBytes() != 0 || jobs->count() || results.history()->rowCount() != 2 ||
                QFile::exists(sourceDir)) return reject(__LINE__);
        }
        if (!UploadJournal(path).restore().empty()) return reject(__LINE__);
        std::cout << "Folder upload: expired session, restart, cancellation, terminal retry, exact remaining bytes and verified folder cleanup passed\n";
        // Return a published folder from a simulated worker. Missing receipts
        // and a late change of consent must independently prevent deletion.
        for (const bool revoke : {false, true}) {
            if (!QDir().mkpath(sourceDir + "/empty")) return reject(__LINE__);
            bool consentChanged = false;
            int ended = 0;
            AccountController owner;
            auto* queue = owner.uploadQueue();
            AccountTest::setFolderFixture(owner, [&](const SavedUpload& original, UploadReceipts& receipts,
                                                      const SaveUploadReceipt&, core::StopToken) {
                if (revoke) {
                    QMetaObject::invokeMethod(&owner, [&, id = QString::fromLatin1(original.id)] {
                        const auto policy = owner.uploadCleanup();
                        consentChanged = policy.value("folder").toBool() && policy.value("enabled").toBool() &&
                            queue->setUploadCleanup(id, false) && !queue->setUploadCleanup(id, true);
                    }, Qt::QueuedConnection);
                }
                receipts = revoke ? UploadReceipts{11, 12} : UploadReceipts{11};
                AccountUploadResult reply{{AccountStatus::success}};
                reply.disposition = UploadDisposition::published;
                reply.node = RemoteNode{11, RemoteNodeKind::folder, "Recovered folder", 0};
                reply.sessionOpen = true;
                return reply;
            });
            QObject::connect(&owner, &AccountController::uploadEnded, &owner, [&] { ++ended; });
            queue->openJournal(path);
            if (!wait([&] { return !queue->restoring(); })) return reject(__LINE__);
            owner.uploadBatch({QUrl::fromLocalFile(sourceDir)}, {}, false, 0, false, false, false, 0, {}, false, false, false, true);
            if (!wait([&] { return ended == 1 && !queue->running(); }) ||
                consentChanged != revoke || !QFile::exists(sourceDir + "/empty")) return reject(__LINE__);
        }
        std::cout << "Folder upload: incomplete receipts and active revocation retained the local tree\n";
    }
    {
        // A missing durable database must prevent the first remote operation.
        // No real account or saved session is available to this fixture.
        AccountController root;
        std::atomic_int writes = 0;
        AccountTest::setUploadFixture(root, 3, [&](const QString&, core::StopToken) { ++writes; return true; });
        auto* jobs = root.uploadQueue();
        jobs->openJournal(dir.filePath("missing-parent/upload-test.sqlite"));
        if (!wait([&] { return !jobs->restoring(); }) || jobs->storageWarning().isEmpty()) return reject(__LINE__);
        int ended = 0;
        QObject::connect(&root, &AccountController::uploadEnded, &root, [&] { ++ended; });
        root.uploadBatch({urls.front()}, {}, false, 0);
        if (!wait([&] { return !root.busy() && !jobs->draining(); }) || ended || jobs->count() || writes || !root.signedIn() ||
            jobs->storageWarning() != UploadQueue::tr("Changes to the upload list could not be saved.")) return reject(__LINE__);
        std::cout << "Upload journal unavailable: no remote operation started\n";
    }
    std::cout << "Upload retry after restart: failed journal write, recovery, exact second part, original session, exact destination, duplicate click, held siblings and private restart passed\n";
    std::cout << "Upload restart: durable dispatch, shutdown, wrong session, changed input and explicit retry passed\n";
    return true;
}

bool verifyReviewedUpload()
{
    using namespace mb2::desktop;
    const auto wait = [](auto done) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return done();
    };
    for (bool automatic : {false, true}) {
        QTemporaryDir directory;
        if (!directory.isValid() || !QDir().mkpath(directory.filePath("Album/Travel"))) return false;
        const auto write = [&](const QString& name, qint64 bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.resize(bytes);
        };
        if (!write("Album/Travel/a", 90) || !write("Album/Travel/b", 5) || !write("other", 80)) return false;
        const QList<QUrl> input{QUrl::fromLocalFile(directory.filePath("other")),
                                QUrl::fromLocalFile(directory.filePath("Album"))};
        QList<int> checked;
        AccountController root;
        auto* queue = root.uploadQueue();
        queue->suspend(true);
        if (automatic) AccountTest::candidate(root, "first@example.test", 5, false, 1, 5, checked);
        else AccountTest::setExample(root, true, 1);
        const QVariantList accounts{QVariant::fromValue(&root)};
        queue->inspect(input);
        auto* tree = queue->review();
        const auto ready = [&] { return queue->selectionReady() && !queue->inspecting(); };
        if (!wait(ready) || tree->rowCount() != 3 || !write("added", 3)) return false;
        tree->keepOnly(2);
        if (!queue->editDraft() || !wait(ready) || queue->selectionBytes() != 80) return false;
        const auto extra = QUrl::fromLocalFile(directory.filePath("added"));
        queue->appendDraft({extra, extra});
        if (!wait(ready) || queue->selectionBytes() != 83 || queue->selectedSources() != 2) return false;
        queue->inspect(input);
        if (!wait(ready) || !queue->beginReview() || tree->rowCount() != 3) return false;
        tree->toggleExpanded(1);
        if (tree->rowCount() != 5 || tree->index(3).data().toString() != "b") return false;
        tree->keepOnly(3);
        tree->toggleExpanded(1);
        if (tree->rowCount() != 3 || !queue->applyReview() || !wait(ready) ||
            queue->selectedSources() != 1 || queue->selectedName() != "Album" ||
            !write("Album/Travel/late", 30)) return false;
        root.uploadBatch({input.front()}, accounts, automatic, 0, true);
        if (queue->allocating() || (!automatic && !root.canAppend()) || !queue->selectionReady()) return false;
        root.uploadBatch(input, accounts, automatic, 0, true);
        if (!wait([&] { return queue->count() == 1; }) || queue->selectionReady() ||
            queue->index(0).data().toString() != "Travel" ||
            queue->index(0).data(queue->roleNames().key("sizeText")).toString() != QLocale{}.formattedDataSize(5) ||
            (automatic && checked != QList<int>{1})) return false;
    }
    std::cout << "Upload review: nested subset, changed inputs, split folder and exact manual and automatic queue sizes passed\n";
    return true;
}

bool verifyAllocationChanges()
{
    using namespace mb2::desktop;
    using Change = AccountTest::Change;
    QTemporaryDir directory;
    constexpr qint64 unit = 1024 * 1024;
    QFile file(directory.filePath("split.bin"));
    if (!directory.isValid() || !file.open(QIODevice::NewOnly | QIODevice::WriteOnly) || !file.resize(3 * unit - 1))
        return false;
    file.close();
    for (auto change : {Change::reserve, Change::signedOut, Change::excluded, Change::rootChanged,
                        Change::identityChanged, Change::quotaLost, Change::unavailable, Change::cancel}) {
        AccountController root;
        auto* queue = root.uploadQueue();
        queue->suspend(true);
        QList<int> checked;
        QVariantList accounts;
        const auto make = [&](int id, qint64 space) {
            auto* account = static_cast<AccountController*>(root.createSession());
            AccountTest::candidate(*account, QString::number(id) + "@example.test", space, false, id, space, checked);
            accounts.append(QVariant::fromValue(account));
            return account;
        };
        auto* first = make(1, unit);
        auto* second = make(2, 2 * unit);
        auto* spare = make(3, unit);
        AccountTest::duringProbe(*second, [=] { AccountTest::changeCandidate(*first, change); });
        root.uploadBatch({QUrl::fromLocalFile(file.fileName())}, accounts, true, 1, false, false, true, 0,
                         change == Change::reserve ? "/Backup/" : "/Backup", false, false,
                         change == Change::cancel, change == Change::cancel);
        QElapsedTimer timer;
        timer.start();
        while (queue->allocating() && timer.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        if (queue->allocating()) return false;
        if (change == Change::cancel) {
            if (queue->count() || checked != QList<int>{1,2} || !QFileInfo::exists(file.fileName()) ||
                !QDir(directory.path()).entryList({"*.part*"}, QDir::Files).isEmpty()) return false;
            continue;
        }
        // A concurrent one-byte job leaves exactly enough for the final part.
        // On any other change, the last part goes to the untouched third account.
        const bool reserved = change == Change::reserve;
        if (queue->count() != 3 + int(reserved) || !queue->allocationMessage().isEmpty() ||
            checked != (reserved ? QList<int>{1,2} : QList<int>{1,2,3})) {
            std::cerr << "Allocation candidate change " << int(change) << " left " << queue->count()
                      << " jobs and " << checked.size() << " probes\n";
            return false;
        }
        const auto roles = queue->roleNames();
        if (reserved && queue->index(0).data().toString() != "concurrent.bin") return false;
        for (int i = 0; i < 3; ++i) {
            const auto part = queue->index(i + int(reserved));
            auto* expected = i < 2 ? second : reserved ? first : spare;
            if (part.data().toString() != QStringLiteral("split.bin.part%1-3").arg(i + 1) ||
                part.data(roles.key("uploadOwner")).value<QObject*>() != expected ||
                !part.data(roles.key("destination")).toString().endsWith(reserved ? "/Backup" : "/Backup/split.bin") ||
                !part.data(roles.key("shareAfterUpload")).toBool()) {
                std::cerr << "Allocation candidate change " << int(change) << " misrouted part " << i + 1 << '\n';
                return false;
            }
        }
    }
    std::cout << "Allocation changes: reservations, session, exclusion, root, identity, quota, cancellation and exact parts passed\n";
    return true;
}

bool verifyAutoAllocation()
{
    using namespace mb2::desktop;
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const auto write = [&](const QString& name, qint64 bytes) {
        QFile file(directory.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.resize(bytes);
    };
    if (!write("one", 7) || !write("two", 5)) return false;
    const auto wait = [](UploadQueue* queue) {
        QElapsedTimer timer;
        timer.start();
        while (queue->allocating() && timer.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return !queue->allocating();
    };
    {
        // Synthetic 33 GiB manifest. The test never allocates a large file.
        using namespace mb2::mega_service;
        constexpr qint64 gib = 1LL << 30;
        UploadItem album{"Series", {33*gib, 0, 33*gib}, 0, {{{}, true}, {"Season", true},
            {"Season/Disc", true}, {"Season/Disc/a", false, {12*gib, 0, 12*gib}},
            {"Season/Disc/b", false, {11*gib, 0, 11*gib}}, {"Season/c", false, {10*gib, 0, 10*gib}}}, "TV"};
        auto plan = splitUploadFolders({PlanError::none, {album}},
                                       DesktopPreferences::defaultSplitFolderMiB * 1048576LL);
        if (plan.error != PlanError::none || plan.items.size() != 3 ||
            plan.items[0].remoteDirectory != "TV/Series/Season/Disc" ||
            plan.items[1].source != std::filesystem::path("Series/Season/Disc/b") ||
            plan.items[2].remoteDirectory != "TV/Series/Season" ||
            plan.items[0].uploadBytes() + plan.items[1].uploadBytes() + plan.items[2].uploadBytes() != 33*gib)
            return false;
        if (splitUploadFolders({PlanError::none, {album}}, 33*gib).items.size() != 1) return false;
    }
    {
        QTemporaryDir nested;
        if (!nested.isValid() || !QDir(nested.path()).mkpath("Series/Season")) return false;
        for (int i = 0; i < 12; ++i) {
            QFile file(nested.filePath(QStringLiteral("Series/Season/episode%1.bin").arg(i)));
            if (!file.open(QIODevice::WriteOnly) || !file.resize(1024)) return false;
        }
        for (const int space : {4096, 4097, 65536}) {
            int concurrent = 0, peak = 0;
            AccountController root;
            auto* queue = root.uploadQueue();
            queue->suspend(true);
            QList<int> checked;
            QVariantList accounts;
            QList<AccountController*> owners;
            for (int id = 1; id <= 3; ++id) {
                auto* account = static_cast<AccountController*>(root.createSession());
                AccountTest::candidate(*account, QStringLiteral("user%1@example.test").arg(id),
                                       space, false, id, space, checked);
                accounts.append(QVariant::fromValue(account));
                owners.append(account);
            }
            queue->setLimit(1); // Account lookup is independent of the upload limit.
            for (int i = 0; i < 3; ++i) AccountTest::delayedQuota(*owners[i], concurrent, peak, 30 - i * 10);
            const auto directoryUrl = QUrl::fromLocalFile(space == 4096 ? nested.path() : nested.filePath("Series/Season"));
            root.uploadBatch({directoryUrl}, accounts, true, 0, true, false, false, 0, "/Backup");
            if (!wait(queue) || queue->count() != 12 || !queue->allocationMessage().isEmpty() ||
                checked.size() != (space < 65536 ? 3 : 1) || peak != (space == 4097 ? 3 : 1) || concurrent ||
                (space == 4097 && checked != QList<int>{3, 2, 1}) ||
                (space < 65536 && !std::ranges::all_of(owners, [](auto* a) { return a->queuedUploads() == 4; })) ||
                (space == 65536 && owners.first()->queuedUploads() != 12))
                return false;
            for (int i = 0; i < queue->count(); ++i)
                if (!queue->index(i).data(queue->roleNames().key("destination")).toString()
                        .endsWith(space == 4096 ? "/Backup/Series/Season" : "/Backup")) return false;
        }
        std::cout << "Nested split: 33 GiB manifest, 12 files, 3 accounts, 3 probes and preserved paths passed\n";
    }
    for (int pass = 0; pass < 6; ++pass) {
        AccountController root;
        auto* queue = root.uploadQueue();
        queue->suspend(true);
        QList<int> checked;
        QVariantList accounts;
        const auto make = [&](int id, const QString& name, qint64 cached, qint64 actual, bool exclude = false) {
            auto* a = static_cast<AccountController*>(root.createSession());
            AccountTest::candidate(*a, name, cached, exclude, id, actual, checked);
            accounts.append(QVariant::fromValue(a));
            return a;
        };
        auto* last = make(4,"z@example.test", 20, pass == 1 ? 12 : 7);
        auto* stale = make(2,"B@example.test", 100, 5);
        auto* excluded = make(1,"a@example.test", 500, 500, true);
        auto* unknown = make(3,"c@example.test", -1, pass == 0 ? 7 : -1);
        auto* underestimated = make(5,"u@example.test", 1, pass == 5 ? 2 : 13);
        if (pass == 5) {
            // Reserve space in an already checked account while another one is being queried.
            AccountTest::duringProbe(*last, [queue, stale] {
                queue->enqueue({{std::filesystem::path{"concurrent.bin"}, {3, 0, 3}, 0}}, {stale});
            });
        }
        const QList<QUrl> folder{QUrl::fromLocalFile(directory.path())};
        root.uploadBatch(folder, accounts, true, 0, true, pass == 1 || pass == 2, false, 0,
                         pass == 1 ? QStringLiteral("/Library/2026/") : QString{});
        if (pass == 3) queue->cancelAllocation();
        if (!wait(queue) || excluded->queuedUploads()) return false;
        if (pass == 3) {
            if (queue->count() || !checked.isEmpty()) return false;
            continue;
        }
        if (pass == 5) {
            if (queue->count() != 1 || queue->allocationMessage().isEmpty() ||
                stale->queuedUploads() != 1 || last->queuedUploads()) return false;
            continue;
        }
        if (queue->count() != 2 || !queue->allocationMessage().isEmpty()) return false;
        const auto suffix = pass == 1 ? QStringLiteral("/Library/2026") : u'/' + QDir(directory.path()).dirName();
        for (int i = 0; i < 2; ++i)
            if (!queue->data(queue->index(i), queue->roleNames().key("destination")).toString().endsWith(suffix))
                return false;
        if (pass == 0 && (checked != QList<int>{2,3} || stale->queuedUploads() != 1 || unknown->queuedUploads() != 1))
            return false;
        if (pass == 1 && (checked != QList<int>{2,3,4} || last->queuedUploads() != 2)) return false;
        if (pass == 2 && (checked != QList<int>{2,3,4,5} || underestimated->queuedUploads() != 2)) return false;
        if (pass == 4) {
            if (last->queuedUploads() != 1 || stale->queuedUploads() != 1 || !write("new", 3)) return false;
            root.uploadBatch({QUrl::fromLocalFile(directory.filePath("new"))}, accounts, true, 0);
            if (!wait(queue) || queue->count() != 3 || underestimated->queuedUploads() != 1 ||
                !QFile::remove(directory.filePath("new"))) return false;
        }
    }
    // Exercise the same temporary login path as a real import. The normal
    // planner fixture substitutes an already running account probe.
    for (const bool insufficient : {false, true}) {
        AccountController root;
        AccountBook book(root, {});
        auto* queue = root.uploadQueue();
        queue->suspend(true);
        QList<int> checked;
        QList<QUrl> files;
        QList<AccountController*> owners;
        QVariantList accounts;
        for (int i = 0; i < 4; ++i) {
            auto* a = static_cast<AccountController*>(root.createSession());
            AccountTest::candidate(*a, QStringLiteral("temporary%1@example.test").arg(i), 7, false, i + 1, 7, checked);
            AccountTest::useAllocationLogin(*a);
            owners << a;
            accounts.append(QVariant::fromValue(a));
            const auto leaf = QStringLiteral("part%1").arg(i);
            if (!write(leaf, 7)) return false;
            files.append(QUrl::fromLocalFile(directory.filePath(leaf)));
        }
        if (insufficient) files.append(QUrl::fromLocalFile(directory.filePath("two")));
        root.uploadBatch(files, accounts, true, 0);
        if (!wait(queue) || checked.size() != 4 || queue->count() != (insufficient ? 0 : 4) ||
            queue->allocationMessage().isEmpty() == insufficient) return false;
        if (!insufficient) {
            // Let the idle timer tick while the oldest login still owns a job.
            QEventLoop tick;
            QTimer::singleShot(1250, &tick, &QEventLoop::quit);
            tick.exec();
            if (!owners[0]->signedIn() || !queue->remove(0)) return false;
        }
        QElapsedTimer timer;
        timer.start();
        while (owners[0]->signedIn() && timer.elapsed() < 3500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(5);
        }
        if (owners[0]->signedIn() || owners[0]->busy() || owners[0]->needsShutdown() || !owners[0]->cached()) {
            std::cerr << "Idle allocation session retained or cache lost, insufficient=" << insufficient << "\n";
            return false;
        }
        for (int i = 1; i < 4; ++i) if (!owners[i]->signedIn()) return false;
        queue->cancelAll();
    }
    std::cout << "Automatic allocation: idle login retirement after removal and insufficient space passed\n";
    std::cout << "Automatic allocation: signed-out imports, exclusions, stale, unknown, second pass, reservations and folder split passed\n";
    return true;
}

bool verifyUploadPreviews()
{
    using namespace mb2;
    using desktop::writeUploadPreviews;
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const auto path = [&](const QString& name) { return std::filesystem::path{directory.filePath(name).toStdU16String()}; };
    const auto source = path("file"), thumb = path("thumbnail.jpg"), preview = path("preview.jpg");
    const auto file = directory.filePath("file");
    const auto show = [&](const QString& name, const QSize& expected) {
        const QImage image(directory.filePath(name));
        return image.size() == expected && image.textKeys().isEmpty();
    };
    const auto bytes = [&] {
        QFile image(file);
        return image.open(QIODevice::ReadOnly) ? image.readAll() : QByteArray{};
    };
    const auto clear = [&] {
        return QFile::remove(directory.filePath("thumbnail.jpg")) && QFile::remove(directory.filePath("preview.jpg"));
    };
    QImage input(60, 40, QImage::Format_RGB32);
    input.fill(Qt::green);
    input.setText("Comment", "private-camera-tag");
    if (!input.save(file, "PNG")) return false;
    const auto original = bytes();
    core::StopSource cancelled;
    cancelled.request_stop();
    if (original.isEmpty() || writeUploadPreviews(source, "image.png", thumb, preview, cancelled.get_token()) ||
        writeUploadPreviews(source, "document.txt", thumb, preview, {}) ||
        !writeUploadPreviews(source, "image.PNG", thumb, preview, {}) ||
        !show("thumbnail.jpg", {200, 200}) || !show("preview.jpg", {60, 40}) ||
        writeUploadPreviews(source, "image.png", thumb, preview, {}) ||
        !clear() || bytes() != original) return false;
    QImage portrait(700, 1400, QImage::Format_RGB32);
    portrait.fill(Qt::blue);
    if (!portrait.save(file, "JPEG") || !writeUploadPreviews(source, "portrait.jpg", thumb, preview, {}) ||
        !show("thumbnail.jpg", {200, 200}) || !show("preview.jpg", {500, 1000}) || !clear()) return false;
    QFile bad(file);
    if (!bad.open(QIODevice::WriteOnly) || bad.write("broken") < 0) return false;
    bad.close();
    if (writeUploadPreviews(source, "bad.png", thumb, preview, {}) || !QFile::remove(file)) return false;
    const auto clip = writeContainer(directory);
    if (clip.isEmpty() || !QFile::rename(clip, file) ||
        !writeUploadPreviews(source, "movie.mkv", thumb, preview, {}) ||
        !show("thumbnail.jpg", {200, 200}) || !show("preview.jpg", {1000, 417}) || !clear()) return false;
    std::cout << "FFmpeg: local H.264 frame from an extensionless snapshot passed\n";
    std::cout << "Upload previews: original bytes, JPEG pixels, portrait geometry, private tags, cancellation and conflicts passed\n";
    return true;
}

bool verifySplitRollback()
{
    using namespace mb2::desktop;
    using namespace mb2::mega_service;
    // Run on a planner thread so rollback has finished before inspecting the volume.
    return std::async(std::launch::async, [] {
        QTemporaryDir directory;
        if (!directory.isValid()) return false;
        const auto first = directory.filePath("first.bin");
        const auto last = directory.filePath("last.bin");
        const auto collision = last + ".part2-3";
        const auto save = [](const QString& name, const QByteArray& data) {
            QFile file(name);
            return file.open(QIODevice::NewOnly | QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        const auto read = [](const QString& name) {
            QFile file(name);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
        };
        if (!save(first, "123456789") || !save(last, "abcdefghi") || !save(collision, "keep")) return false;
        const std::filesystem::path a(first.toStdU16String()), z(last.toStdU16String());
        auto conflict = prepareUploadParts(inspectUploads({a, z}), 4, 0, {}, {});
        if (conflict.items.size() != 6 || cleanup::prepare(conflict, true, true, true, {}) ||
            conflict.error == PlanError::none || read(first) != "123456789" || read(last) != "abcdefghi" ||
            read(collision) != "keep" || QDir(directory.path()).entryList(QDir::Files).size() != 3) return false;

        auto plan = prepareUploadParts(inspectUploads({a}), 4, 0, {}, {});
        auto pending = cleanup::prepare(plan, true, true, true, {});
        const auto changed = first + ".part2-3";
        if (!pending || !QFile::remove(changed) || !save(changed, "edit") ||
            !plan.items.front().retireOriginal || plan.items.front().retireOriginal() ||
            read(first) != "123456789") return false;
        pending.reset();
        if (read(changed) != "edit" || read(first) != "123456789" ||
            QFile::exists(first + ".part1-3") || QFile::exists(first + ".part3-3")) return false;

        if (!QFile::remove(collision)) return false;
        plan = prepareUploadParts(inspectUploads({z}), 4, 0, {}, {});
        pending = cleanup::prepare(plan, true, true, false, {});
        if (!pending || !QFile::rename(last, last + ".moved")) return false;
        pending.reset();
        return read(last + ".part1-3") + read(collision) + read(last + ".part3-3") == "abcdefghi";
    }).get();
}

bool verifySplitChecksums()
{
    using namespace mb2;
    using namespace desktop;
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("Vídeo de prueba.bin"));
    const auto checksumPath = path + ".sha1";
    const auto url = QUrl::fromLocalFile(path);
    const auto name = QFileInfo(path).fileName();
    constexpr int unit = 1024 * 1024;
    const auto content = QByteArray(unit, 'x') + QByteArray(unit, 'z') + "tail";
    const auto expected = QCryptographicHash::hash(content, QCryptographicHash::Sha1).toHex();
    QFile source(path), original(checksumPath);
    if (!source.open(QIODevice::NewOnly | QIODevice::WriteOnly) || source.write(content) != content.size() ||
        !original.open(QIODevice::NewOnly | QIODevice::WriteOnly) || original.write("keep") != 4) return false;
    source.close();
    original.close();
    const auto wait = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return condition();
    };
    // A mixed batch has two independent permissions. Include the exact
    // boundary, a smaller input and a generated companion in both modes.
    for (const bool automatic : {true, false}) for (int mask = 0; mask < 4; ++mask) {
        QTemporaryDir scratch;
        const auto big = scratch.filePath("large.bin");
        const auto exact = scratch.filePath("exact.bin");
        const auto tiny = scratch.filePath("tiny.bin");
        if (!scratch.isValid() || !QFile::copy(path, big) || !QFile::copy(path, exact) ||
            !QFile::resize(exact, unit) || !QFile::copy(path, tiny) || !QFile::resize(tiny, 7)) return false;
        AccountController first;
        auto* queue = first.uploadQueue();
        queue->suspend(true);
        AccountTest::setUploadFixture(first, 1, [](const QString&, core::StopToken) { return true; });
        AccountTest::freeSpace(first, 5 * unit);
        const auto journalPath = scratch.filePath("mixed.sqlite");
        queue->openJournal(journalPath);
        if (!wait([&] { return !queue->restoring(); })) return false;
        const bool originals = mask & 1, parts = mask & 2;
        first.uploadBatch({QUrl::fromLocalFile(tiny), QUrl::fromLocalFile(big), QUrl::fromLocalFile(exact)},
                          {QVariant::fromValue(&first)}, automatic, 1, false, false, false, 0,
                          "/Files/", false, true, originals, parts, true);
        if (!wait([&] { return queue->count() == 6 && !queue->allocating() && !queue->draining() &&
                              !first.property("preparing").toBool() &&
                              [&] {
                                  // The last journal callback can still be queued after the worker exits.
                                  for (int i = 0; i < queue->count(); ++i) {
                                      const auto row = queue->index(i);
                                      if (!row.data().toString().endsWith(".sha1") &&
                                          row.data(queue->roleNames().key("uploadCleanup")).toMap().isEmpty()) return false;
                                  }
                                  return true;
                              }(); }) ||
            QFile::exists(big) == originals || !QFile::exists(tiny) || !QFile::exists(exact)) return false;
        for (int i = 0; i < 6; ++i) {
            const auto row = queue->index(i);
            const auto leaf = row.data().toString();
            const auto cleanup = row.data(queue->roleNames().key("uploadCleanup")).toMap();
            if (leaf.endsWith(".sha1") ? !cleanup.isEmpty() :
                (cleanup.isEmpty() || cleanup.value("enabled").toBool() != (leaf.contains(".part") ? parts : originals)))
                return false;
        }
        const auto savedJobs = UploadJournal(journalPath).restore();
        if (savedJobs.size() != 6) return false;
        for (const auto& job : savedJobs) {
            const auto& file = job->file;
            if (file.generatedText.empty()) {
                const auto savedPath = QDir::fromNativeSeparators(QString::fromStdU16String(file.source.u16string()));
                const bool remove = savedPath == tiny || savedPath == exact ? originals : parts;
                if (cleanup::removePublished(file, false, {}) || !QFile::exists(savedPath) ||
                    cleanup::removePublished(file, true, {}) != remove || QFile::exists(savedPath) == remove)
                    return false;
            }
        }
    }
    // A one-byte shortage, including the companion, must not leave .part
    // files beside the source or a runnable job in either destination mode.
    for (const bool automatic : {true, false}) {
        AccountController first;
        auto* queue = first.uploadQueue();
        queue->suspend(true);
        AccountTest::setUploadFixture(first, 1, [](const QString&, core::StopToken) { return false; });
        AccountTest::freeSpace(first, content.size() + expected.size() - 1);
        first.uploadBatch({url}, {QVariant::fromValue(&first)}, automatic, 1, false, false, false, 0,
                          "/Files/", false, true, true, true);
        if (!wait([&] { return !queue->allocating() && !first.property("preparing").toBool(); }) ||
            queue->count() || !QFileInfo::exists(path) || !QDir(directory.path()).entryList({"*.part*"}, QDir::Files).isEmpty()) {
            std::cerr << "Rejected split left files or jobs, automatic=" << automatic << '\n';
            return false;
        }
    }
    for (const bool automatic : {true, false}) {
        QTemporaryDir scratch;
        const auto local = scratch.filePath("exact.bin");
        if (!scratch.isValid() || !QFile::copy(path, local)) return false;
        AccountController first;
        auto* queue = first.uploadQueue();
        queue->suspend(true);
        AccountTest::setUploadFixture(first, 1, [](const QString&, core::StopToken) { return false; });
        AccountTest::freeSpace(first, content.size() + expected.size());
        first.uploadBatch({QUrl::fromLocalFile(local)}, {QVariant::fromValue(&first)}, automatic,
                          1, false, false, false, 0, "/Files/", false, true, false, true);
        if (!wait([&] { return !queue->allocating() && !first.property("preparing").toBool(); }) ||
            queue->count() != 4 || !QFileInfo::exists(local) ||
            QDir(scratch.path()).entryList({"*.part*"}, QDir::Files).size() != 3) {
            std::cerr << "Exact split capacity rejected, automatic=" << automatic << '\n';
            return false;
        }
    }
    for (int pass = 0; pass < 4; ++pass) {
        const bool automatic = pass != 1 && pass != 2;
        const int only = pass == 2 ? 2 : 0;
        QString staged;
        std::atomic_int received = 0;
        AccountController first;
        auto* second = static_cast<AccountController*>(first.createSession());
        auto* third = static_cast<AccountController*>(first.createSession());
        auto* queue = first.uploadQueue();
        queue->suspend(true);
        queue->setLimit(1);
        auto receive = [&](const QString& file, core::StopToken) {
            if (QDir::fromNativeSeparators(file) == path) return true;
            QFile digest(file);
            if (QFileInfo(file).fileName() != name + ".sha1" || QDir::fromNativeSeparators(file) == checksumPath ||
                !digest.open(QIODevice::ReadOnly) || digest.readAll() != expected) return false;
            staged = file;
            ++received;
            return true;
        };
        AccountTest::setUploadFixture(first, 1, receive);
        AccountTest::setUploadFixture(*second, 2, receive);
        AccountTest::setUploadFixture(*third, 3, receive);
        AccountTest::freeSpace(first, automatic ? unit : 3 * unit);
        AccountTest::freeSpace(*second, unit + (pass == 3 ? 39 : 40));
        AccountTest::freeSpace(*third, 4);
        const QVariantList accounts{QVariant::fromValue(&first), QVariant::fromValue(second), QVariant::fromValue(third)};
        first.uploadBatch({url}, accounts, automatic, 1, false, false, false, only, "/Files/", false, true);
        if (!wait([&] { return !queue->allocating() && !first.property("preparing").toBool(); })) return false;
        if (pass == 3) {
            if (queue->count() || queue->allocationMessage().isEmpty()) return false;
            continue;
        }
        if (queue->count() != (only ? 1 : 4)) return false;
        const auto owner = [&](int row) { return queue->data(queue->index(row),
            queue->roleNames().key("uploadOwner")).value<QObject*>(); };
        if (only) {
            if (queue->index(0).data().toString() != name + ".part2-3") return false;
        } else if (owner(0) != (automatic ? second : &first) || owner(0) != owner(1) ||
                   queue->index(1).data().toString() != name + ".sha1" ||
                   queue->index(0).data().toString() != name + ".part1-3" ||
                   (automatic && (owner(2) != &first || owner(3) != third))) return false;
        queue->suspend(false);
        if (!wait([&] { return !queue->running() && !queue->count(); }) ||
            received != (only ? 0 : 1) || (!only && !wait([&] { return !QFileInfo::exists(staged); }))) return false;
    }
    std::cout << "SHA-1 upload: manual, exact fit with part 1, one byte short, standalone later part and cleanup passed\n";
    return original.open(QIODevice::ReadOnly) && original.readAll() == "keep";
}

bool verifyVideoUploads()
{
    using namespace mb2;
    using namespace desktop;
    using namespace mega_service;
    if (video::probeExecutable().isEmpty()) return false;
    const auto bad = [](const char* reason) {
        std::cerr << "Metadata TXT regression: " << reason << '\n';
        return false;
    };
    QTemporaryDir directory;
    const auto path = writeVideo(directory);
    if (path.isEmpty()) return bad("create Y4M");
    const auto info = video::read(path, {});
    if (info.text.isEmpty()) return bad("read Y4M");
    const auto expected = info.text.toUtf8();
    const auto local = std::filesystem::path{path.toStdU16String()};
    const auto dir = std::filesystem::path{directory.path().toStdU16String()};
    {
        QTemporaryDir unicode;
        const auto nfd = unicode.filePath(QStringLiteral("Cafe\u0301.y4m"));
        const auto nfc = QStringLiteral("Caf\u00e9.y4m");
        QFile txt(unicode.filePath(nfc + ".txt"));
        if (!QFile::copy(path, nfd) || !txt.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
            txt.write("saved") != 5) return bad("Unicode fixtures");
        txt.close();
        const auto source = std::filesystem::path{nfd.toStdU16String()};
        auto plan = prepareUploads(inspectUploads({source, std::filesystem::path{txt.fileName().toStdU16String()}}));
        video::addReports(plan, info, {});
        if (plan.error != PlanError::none || plan.items.size() != 2 || plan.items[0].source != source ||
            video::uploadName(plan.items[0]) != nfc || !plan.items[1].generatedText.empty())
            return bad("canonical TXT must take precedence");
        auto generated = prepareUploads(inspectUploads({source}));
        video::addReports(generated, info, {});
        if (generated.items.size() != 2 || video::uploadName(generated.items.back()) != nfc + ".txt" ||
            generated.items.back().source != source) return bad("canonical TXT lost source");
    }
    auto children = prepareUploads(inspectUploads({dir}), true);
    video::addReports(children, {}, {});
    if (children.items.size() != 2 || children.items[1].generatedText != expected.toStdString() ||
        children.items[1].remoteDirectory != children.items.front().remoteDirectory) return bad("split folder report");
    QFile adjacent(path + ".txt");
    if (!adjacent.open(QIODevice::NewOnly | QIODevice::WriteOnly) || adjacent.write("original") != 8) return bad("write sibling");
    adjacent.close();
    auto withExisting = prepareUploads(inspectUploads({dir}), true);
    video::addReports(withExisting, {}, {});
    if (withExisting.items.size() != 2 || std::ranges::any_of(withExisting.items, [](const auto& item) {
            return !item.generatedText.empty();
        })) return bad("conflict with selected TXT");
    const auto txt = std::filesystem::path{adjacent.fileName().toStdU16String()};
    auto splitWithTxt = prepareUploadParts(inspectUploads({local, txt}), 1048576, 0, {}, "/Files/");
    if (splitWithTxt.items.size() < 3 || splitWithTxt.items.back().source != txt) return bad("split with selected TXT");
    const auto parts = splitWithTxt.items.size() - 1;
    video::addReports(splitWithTxt, {}, {});
    if (splitWithTxt.items.size() != parts + 1 || video::reportText(splitWithTxt.items.front().video) != info.text)
        return bad("selected TXT lost split metadata");
    for (std::size_t i = 1; i < parts; ++i)
        if (splitWithTxt.items[i].video != splitWithTxt.items.front().video) return bad("split report not shared");
    auto selected = prepareUploadParts(inspectUploads({local}), 1048576, 2, {}, "/Files/");
    video::addReports(selected, info, {});
    if (selected.items.empty() || !selected.items.front().video ||
        selected.items.front().video->labels != video::labelPrefix(info).toStdString() ||
        video::reportText(selected.items.front().video) != info.text ||
        video::labelPrefix({{"2160p", "HDR10", "1080p"}, {}, {}}) != "[2160p] [HDR10] [1080p] ") return bad("video labels");
    if (selected.items.size() != 2 || selected.items[0].part.index != 2 ||
        selected.items[1].remoteDirectory != "Files" || selected.items[1].generatedText.empty()) return bad("part 2 only");

    const auto wait = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return condition();
    };
    {
        const auto movie = writeContainer(directory);
        const auto bytes = QFileInfo(movie).size();
        if (movie.isEmpty() || bytes <= 0) return bad("HDR fixture");
        {
            QTemporaryDir pieces;
            const auto head = pieces.filePath("film.mkv.part1-2");
            const auto tail = pieces.filePath("film.mkv.part2-2");
            QFile fragment(tail);
            if (!pieces.isValid() || !QFile::copy(movie, head) || !fragment.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
                fragment.write("no media header") != 15) return bad("physical video parts");
            fragment.close();
            const QStringList expectedTags{"1080p", "HDR10"};
            const auto later = std::filesystem::path(tail.toStdU16String());
            const auto earlier = std::filesystem::path(head.toStdU16String());
            for (const bool txtEnabled : {false, true}) {
                auto set = prepareUploads(inspectUploads({later, earlier}));
                video::addReports(set, {}, {}, txtEnabled);
                if (set.items.size() != (txtEnabled ? 3u : 2u)) return bad("duplicate part TXT");
                for (const auto& member : set.items) {
                    if (member.generatedText.empty() &&
                        (!member.video || video::labelsFromPrefix(member.video->labels) != expectedTags))
                        return bad("headerless part lost its sibling labels");
                }
            }
            if (video::read(tail, {}).labels != expectedTags || !QFile::rename(head, head + ".other") ||
                !video::read(tail, {}).labels.empty()) return bad("physical part header isolation");
        }
        AccountController active;
        auto* jobs = active.uploadQueue();
        AccountTest::setUploadFixture(active, 3, [](const QString&, core::StopToken stop) {
            while (!stop.stop_requested()) QThread::msleep(5);
            return false;
        });
        AccountTest::freeSpace(active, bytes);
        const auto source = QUrl::fromLocalFile(movie);
        active.upload(source);
        const QStringList tags{"1080p", "HDR10"};
        if (!wait([&] { return active.uploadVideoLabels() == tags; }) ||
            AccountTest::reservedSpace(active) != bytes) return bad("active HDR and reservation");
        active.pauseUpload(true);
        if (active.uploadVideoLabels() != tags || AccountTest::reservedSpace(active) != bytes)
            return bad("paused HDR and reservation");
        active.cancel();
        if (!wait([&] { return !jobs->running() && !active.busy(); }) ||
            !active.uploadVideoLabels().empty() || AccountTest::reservedSpace(active))
            return bad("cancel retained labels or quota");
        jobs->suspend(true);
        active.uploadBatch({source}, {QVariant::fromValue(&active)}, true, 0);
        if (!wait([&] { return !jobs->allocating() && jobs->count() == 1; }) ||
            AccountTest::reservedSpace(active) != bytes) return bad("automatic exact fit after cancel");
        jobs->cancelAll();
        if (AccountTest::reservedSpace(active)) return bad("pending quota after cancel all");
    }
    QString staged;
    std::atomic_int received = 0;
    AccountController first;
    auto* second = static_cast<AccountController*>(first.createSession());
    auto* queue = first.uploadQueue();
    queue->suspend(true);
    queue->setLimit(1);
    auto receive = [&](const QString& name, core::StopToken) {
        if (QDir::fromNativeSeparators(name) == path) return true;
        QFile file(name);
        if (!name.endsWith(QStringLiteral("Vídeo de prueba.y4m.txt")) || QDir::fromNativeSeparators(name) == adjacent.fileName() ||
            !file.open(QIODevice::ReadOnly) || file.readAll() != expected) return bad("temporary name or contents");
        staged = name;
        ++received;
        return true;
    };
    AccountTest::setUploadFixture(first, 1, receive);
    AccountTest::setUploadFixture(*second, 2, receive);
    AccountTest::freeSpace(first, 1048576);
    AccountTest::freeSpace(*second, 1048576 + expected.size());
    const QVariantList accounts{QVariant::fromValue(&first), QVariant::fromValue(second)};
    first.uploadBatch({QUrl::fromLocalFile(path)}, accounts, true, 1, false, false, false, 0, "/Files/", true);
    if (!wait([&] { return !queue->allocating(); }) || queue->count() != 3 ||
        first.queuedUploads() != 1 || second->queuedUploads() != 2) return bad("allocation or reservation");
    auto owner = [&](int row) { return queue->data(queue->index(row), queue->roleNames().key("uploadOwner")).value<QObject*>(); };
    const int badges = queue->roleNames().key("uploadVideoLabels");
    if (info.labels.empty() || queue->index(0).data(badges).toStringList() != info.labels ||
        !queue->index(1).data(badges).toStringList().empty() ||
        queue->index(2).data(badges).toStringList() != info.labels) return bad("queued video parts and TXT labels");
    if (owner(0) != second || owner(1) != second || owner(2) != &first ||
        queue->data(queue->index(1), Qt::DisplayRole).toString() != QFileInfo(adjacent).fileName()) return bad("report owner or name");
    queue->suspend(false);
    if (!wait([&] { return !queue->running() && !queue->count(); }) || received != 1 ||
        !wait([&] { return !QFileInfo::exists(staged); }) ||
        !adjacent.open(QIODevice::ReadOnly) || adjacent.readAll() != "original") {
        std::cerr << "running " << queue->running() << " pending " << queue->count() << " staged " << received.load()
                  << " / " << first.message().toStdString() << " / " << second->message().toStdString() << '\n';
        return bad("worker completion or cleanup");
    }
    // Both companions must travel with part 1, even when the first account
    // would fit the part and its TXT but would split off the checksum.
    AccountTest::freeSpace(first, 1048576 + expected.size());
    AccountTest::freeSpace(*second, 1048576 + expected.size() + 40);
    queue->suspend(true);
    first.uploadBatch({QUrl::fromLocalFile(path)}, accounts, true, 1, false, false, false, 0, "/Files/", true, true);
    if (!wait([&] { return !queue->allocating(); }) || queue->count() != 4 ||
        owner(0) != second || owner(1) != second || owner(2) != second || owner(3) != &first ||
        queue->index(1).data().toString() != QFileInfo(adjacent).fileName() ||
        queue->index(2).data().toString() != QFileInfo(path).fileName() + ".sha1")
        return bad("part 1 plus TXT and SHA-1");
    std::cout << "Metadata TXT: first-part reservation, exact fit, sibling protection, split folder and temporary cleanup passed\n";
    return true;
}

bool verifyImportUploads()
{
    using namespace mb2;
    using namespace desktop;
    using namespace mega_service;
    const auto bad = [](const char* reason) { std::cerr << "Cloud import: " << reason << '\n'; return false; };
    const auto urls = imports::links(demoLinks() + "\n" + demoLinks());
    if (urls.size() != 2 || !imports::links(demoLinks() + "\nfile:///D:/a").empty() ||
        !imports::links(demoLinks().replace("mega.nz", "mega.nz.test")).empty() ||
        !imports::links(demoLinks().chopped(1)).empty()) return bad("link validation");
    core::StopSource stopped;
    stopped.request_stop();
    if (imports::inspect(urls, demoImport, stopped.get_token()).error != PlanError::cancelled ||
        imports::inspect({urls[0], urls[0]}, demoImport, {}).error != PlanError::conflict) return bad("cancel or conflict");
    const auto wait = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return condition();
    };
    std::atomic_int received = 0, checks = 0;
    AccountController first;
    auto* second = static_cast<AccountController*>(first.createSession());
    auto* queue = first.uploadQueue();
    queue->suspend(true);
    queue->setLimit(1);
    auto receive = [&](const QString& path, core::StopToken) {
        if (!path.isEmpty()) return false;
        ++received;
        return true;
    };
    AccountTest::setUploadFixture(first, 1, receive);
    AccountTest::setUploadFixture(*second, 2, receive);
    AccountTest::freeSpace(first, 90);
    AccountTest::freeSpace(*second, 40);
    AccountTest::setImportFixture(*queue, [&](std::string_view link, core::StopToken stop, bool authorize) {
        auto grant = demoImport(link, stop, authorize);
        if (authorize) {
            ++checks;
            if (grant.info.folder) ++grant.info.digest[0];
        }
        return grant;
    });
    const QVariantList accounts{QVariant::fromValue(&first), QVariant::fromValue(second)};
    queue->inspect(urls);
    if (!wait([&] { return !queue->inspecting(); }) || !queue->selectionReady() || !queue->importingLinks() ||
        !queue->foldersSelected() || queue->largestFile() || checks || queue->selectionFits(&first, queue->selectionBytes())) return bad("preview");
    first.uploadBatch(urls, accounts, true, 0, false, false, false, 0, "/Fotos");
    if (!wait([&] { return !queue->allocating(); }) || queue->count() != 2 ||
        first.queuedUploads() != 1 || second->queuedUploads() != 1 ||
        queue->data(queue->index(0), Qt::DisplayRole).toString() != "Viaje.pdf" ||
        queue->data(queue->index(1), Qt::DisplayRole).toString() != QStringLiteral("Fotografías"))
        return bad("allocation");
    queue->suspend(false);
    if (!wait([&] { return !queue->running() && !queue->count(); }) || received != 1 ||
        checks != 2 || first.uploadSlots() || second->uploadSlots()) return bad("recheck before dispatch");
    std::cout << "Cloud import: strict links, deduplication, two exact fits and changed tree rejected\n";
    return true;
}

bool verifyActiveReset()
{
    using namespace mb2::desktop;
    QTemporaryDir dir;
    QFile file(dir.filePath("restart.bin"));
    if (!file.open(QIODevice::WriteOnly) || !file.resize(5)) return false;
    file.close();
    const auto wait = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 3500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return condition();
    };
    enum class Scenario { normal, cancelAll, published, sourceChanged };
    for (const auto scenario : {Scenario::normal, Scenario::cancelAll, Scenario::published, Scenario::sourceChanged}) {
        int ended = 0, successes = 0;
        std::atomic_int calls = 0;
        QSemaphore release;
        AccountController root;
        auto* queue = root.uploadQueue();
        AccountTest::setUploadFixture(root, 3, [&](const QString&, mb2::core::StopToken stop) {
            const auto first = ++calls == 1;
            QElapsedTimer limit;
            limit.start();
            while (!stop.stop_requested() && limit.elapsed() < 4500 && !release.tryAcquire(1, 10)) {}
            return first ? scenario == Scenario::published : !stop.stop_requested() && limit.elapsed() < 4500;
        });
        QObject::connect(&root, &AccountController::uploadEnded, [&](QString, qint64, bool success) {
            ++ended;
            if (success) ++successes;
        });
        root.uploadBatch({QUrl::fromLocalFile(file.fileName())}, {}, false, 0, false, false, true, 0, "My files");
        if (!wait([&] { return calls == 1; })) return false;
        const auto info = root.activeRestart();
        const auto id = info.value("token").toString();
        if (id.isEmpty() || !info.value("share").toBool() || !info.value("folder").toString().contains("My files") ||
            root.restartUpload("stale") || !root.restartUpload(id) || root.restartUpload(id)) return false;
        if (scenario == Scenario::cancelAll) queue->cancelAll();
        if (scenario == Scenario::sourceChanged) {
            if (!file.open(QIODevice::Append) || file.write("changed") != 7) return false;
            file.close();
        }
        if (scenario == Scenario::normal) {
            if (!wait([&] { return calls == 2; }) || ended || root.restartUpload(id) ||
                !root.activeRestart().value("share").toBool()) return false;
            release.release();
        }
        if (!wait([&] { return ended == 1 && !queue->running(); }) || queue->count() ||
            calls != (scenario == Scenario::normal ? 2 : 1) ||
            successes != (scenario == Scenario::normal || scenario == Scenario::published ? 1 : 0)) return false;
    }
    std::cout << "Active reset: single retry, stale confirmation, cancel all, publication race and source change passed\n";
    return true;
}

bool verifyActiveUploadSpace()
{
    using namespace mb2::desktop;
    QTemporaryDir dir;
    QList<QUrl> files;
    for (const auto* name : {"first", "second", "third", "last"}) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || !file.resize(5)) return false;
        files.append(QUrl::fromLocalFile(file.fileName()));
    }
    const auto wait = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 3500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return condition();
    };
    QSemaphore release;
    std::atomic_int started = 0;
    QList<int> checked;
    AccountController root;
    auto* queue = root.uploadQueue();
    queue->setLimit(1);
    auto* spare = static_cast<AccountController*>(root.createSession());
    AccountTest::candidate(*spare, "z@example.test", 10, false, 40, 10, checked);
    AccountTest::setUploadFixture(root, 3, [&](const QString&, mb2::core::StopToken stop) {
        ++started;
        while (!stop.stop_requested() && !release.tryAcquire(1, 10)) {}
        return !stop.stop_requested();
    });
    AccountTest::freeSpace(root, 10); // One active and one queued reservation, five bytes each.
    AccountTest::staleSpace(root);
    const QVariantList accounts{QVariant::fromValue(&root), QVariant::fromValue(spare)};
    root.uploadToFolder({files[0], files[1]}, false, {});
    if (!wait([&] { return started == 1 && queue->count() == 1; })) return false;
    root.uploadBatch({files[2]}, accounts, true, 0);
    if (!wait([&] { return !queue->allocating(); }) || spare->queuedUploads() != 1 || root.queuedUploads() != 1)
        return false;
    release.release();
    if (!wait([&] { return started == 2; })) return false;
    // The completed file is no longer reserved, but its storage is still consumed.
    root.uploadBatch({files[3]}, accounts, true, 0);
    if (!wait([&] { return !queue->allocating(); }) || spare->queuedUploads() != 2 || root.queuedUploads() ||
        checked != QList<int>{40}) return false;
    queue->cancelAll();
    return wait([&] { return queue->running() == 0; });
}

bool verifyConcurrentUploads(const QTemporaryDir& directory)
{
    using namespace mb2::desktop;
    struct Barrier {
        QSemaphore release[3];
        std::atomic_int starts[3]{};
        std::atomic_int active{0};
        std::atomic_bool mismatched{false};
    };
    auto barrier = std::make_shared<Barrier>();
    DesktopPreferences preferences{directory.filePath(QStringLiteral("concurrency.ini"))};
    preferences.setParallelUploads(2);
    AccountController root;
    root.setPreferences(preferences);
    auto* queue = root.uploadQueue();
    AccountController* owners[3]{};
    QVariantList accounts;
    for (int i = 0; i < 3; ++i) {
        owners[i] = static_cast<AccountController*>(root.createSession());
        AccountTest::setUploadFixture(*owners[i], i + 1, [barrier, i](const QString& file, mb2::core::StopToken stop) {
            const auto part = QFileInfo(file).baseName().toInt();
            if (part / 2 != i) barrier->mismatched = true;
            ++barrier->active;
            ++barrier->starts[i];
            QElapsedTimer timeout;
            timeout.start();
            while (!stop.stop_requested() && timeout.elapsed() < 5000 && !barrier->release[i].tryAcquire(1, 10)) {}
            --barrier->active;
            return !stop.stop_requested() && timeout.elapsed() < 5000 && part != 0;
        });
        AccountTest::freeSpace(*owners[i], 10); // Two files per concurrent destination.
        accounts.append(QVariant::fromValue(owners[i]));
    }
    const auto wait = [](auto predicate) {
        QElapsedTimer timeout;
        timeout.start();
        while (!predicate() && timeout.elapsed() < 3500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return predicate();
    };
    QList<QUrl> input;
    for (int i = 0; i < 6; ++i) {
        QFile file(directory.filePath(QString::number(i) + QStringLiteral(".bin")));
        if (!file.open(QIODevice::WriteOnly) || file.write("12345") != 5) return false;
        input.append(QUrl::fromLocalFile(file.fileName()));
    }
    owners[0]->uploadBatch(input, accounts, true, 0);
    if (!wait([&] { return barrier->active == 2 && queue->count() == 4; }) ||
        queue->running() != 2 || !owners[0]->uploading() || !owners[1]->uploading() ||
        owners[2]->uploading() || owners[2]->canUpload() || !owners[2]->busy()) return false;
    AccountTest::setUploadRate(*owners[0], 1048576);
    AccountTest::setUploadRate(*owners[1], 524288);
    if (queue->uploadRate() != 1572864) return false;
    owners[1]->pauseUpload(true);
    if (queue->uploadRate() != 1048576) return false;
    queue->suspend(true);
    if (queue->uploadRate() != 0) return false;
    if (!owners[0]->uploadPaused() || !owners[1]->uploadPaused()) return false;
    queue->suspend(false);
    if (owners[0]->uploadPaused() || !owners[1]->uploadPaused()) return false;
    owners[1]->pauseUpload(false);
    // Decrease the cap without disturbing existing uploads. Fail account 0, keep its sibling pending.
    preferences.setParallelUploads(1);
    barrier->release[0].release();
    if (!wait([&] { return queue->running() == 1; }) || !owners[1]->uploading() ||
        owners[2]->uploading() || !owners[0]->queuedUploads()) return false;
    preferences.setParallelUploads(2);
    if (!wait([&] { return barrier->active == 2 && owners[2]->uploading(); }) ||
        barrier->starts[0] != 1 || queue->count() != 3) return false;
    queue->suspend(true);
    barrier->release[1].release();
    barrier->release[2].release();
    if (!wait([&] { return queue->running() == 0; }) || queue->count() != 3 ||
        !queue->move(2, 0) || queue->data(queue->index(0), Qt::DisplayRole).toString() != QStringLiteral("5.bin") ||
        !queue->remove(2) || owners[1]->busy()) return false;
    queue->suspend(false);
    if (!wait([&] { return barrier->starts[2] == 2; }) || queue->running() != 1 || queue->count() != 1) return false;
    queue->resumeAccount(0);
    if (!wait([&] { return barrier->starts[0] == 2; }) || barrier->active != 2 || queue->count()) return false;
    queue->cancelAll();
    if (!wait([&] { return queue->running() == 0; }) || barrier->mismatched || owners[2]->busy() ||
        owners[0]->busy() || !owners[0]->canUpload() || queue->count()) return false;
    // With a one-file limit an append must stay queued behind the paused file.
    preferences.setParallelUploads(1);
    auto* active = owners[1];
    const int first = barrier->starts[1];
    active->upload(input[2]);
    if (!wait([&] { return barrier->starts[1] == first + 1; }) || !active->canAppend()) return false;
    active->pauseUpload(true);
    active->upload(input[2]);
    if (!wait([&] { return active->canAppend(); }) || active->planningMessage().isEmpty() ||
        queue->count() || !active->uploadPaused()) return false;
    // Of ten bytes, five are consumed and five reserved by the paused upload.
    active->upload(input[3]);
    if (!wait([&] { return active->canAppend(); }) || queue->count() || !active->uploadPaused() ||
        active->planningMessage() != AccountController::tr("No account has enough free space.")) return false;
    AccountTest::freeSpace(*active, 10); // Simulate a refreshed quota with room for both files.
    active->upload(input[3]);
    active->cancelPreparation();
    if (!wait([&] { return active->canAppend(); }) || queue->count() || !active->uploadPaused()) return false;
    active->upload(input[3]);
    if (!wait([&] { return queue->count() == 1; }) || !active->planningMessage().isEmpty() ||
        barrier->starts[1] != first + 1 || !active->uploadPaused()) return false;
    active->upload(input[3]);
    if (!wait([&] { return active->canAppend(); }) || active->planningMessage().isEmpty() || queue->count() != 1)
        return false;
    active->pauseUpload(false);
    barrier->release[1].release();
    if (!wait([&] { return barrier->starts[1] == first + 2; }) || queue->running() != 1 || queue->count()) return false;
    barrier->release[1].release();
    if (!wait([&] { return !active->busy(); }) || barrier->mismatched || queue->running()) return false;
    std::cout << "Appending to an active account, duplicate protection and isolated preparation cancellation passed\n";
    std::cout << "Three local sessions, two concurrent workers, cap adjustment, failure isolation and queue recovery passed\n";
    return true;
}

bool verifySameAccountUploads(const QTemporaryDir& directory)
{
    using namespace mb2::desktop;
    const auto wait = [](auto predicate) {
        QElapsedTimer timer;
        timer.start();
        while (!predicate() && timer.elapsed() < 4500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        return predicate();
    };
    const auto path = directory.filePath("one-owner.sqlite");
    QList<QUrl> input;
    for (int i = 0; i < 12; ++i) {
        QFile file(directory.filePath(QStringLiteral("parallel-%1.bin").arg(i)));
        if (!file.open(QIODevice::NewOnly | QIODevice::WriteOnly) || !file.resize(37)) return false;
        input.append(QUrl::fromLocalFile(file.fileName()));
    }
    DesktopPreferences preferences{directory.filePath("parallel.ini")};
    preferences.setParallelUploads(6);
    std::atomic_int started{0}, live{0};
    QSemaphore releases;
    int complete = 0, cancelled = 0;
    {
        AccountController owner;
        owner.setPreferences(preferences);
        AccountTest::setUploadFixture(owner, 5, [&](const QString&, mb2::core::StopToken stop) {
            ++started;
            ++live;
            while (!stop.stop_requested() && !releases.tryAcquire(1, 10)) {}
            --live;
            return !stop.stop_requested();
        });
        AccountTest::freeSpace(owner, 12 * 37);
        QObject::connect(&owner, &AccountController::uploadEnded, &owner,
            [&](const QString&, qint64, bool ok, bool stopped) { complete += ok; cancelled += stopped; });
        auto* jobs = owner.uploadQueue();
        jobs->openJournal(path);
        if (!wait([&] { return !jobs->restoring(); })) return false;
        owner.uploadBatch(input, {}, false, 0);
        if (!wait([&] { return live == 6; }) || jobs->count() != 6 || jobs->running() != 6 ||
            started != 6 || !owner.busy() || jobs->activeWorkers().size() != 6) return false;
        const auto workers = jobs->activeWorkers();
        QSet<QString> names;
        for (const auto& entry : workers) {
            auto* worker = entry.value<AccountController*>();
            if (!worker || worker->uploadAccount() != &owner || worker->uploadSlots() != 0) return false;
            names.insert(worker->uploadName());
        }
        if (names.size() != 6) return false;
        auto* extra = workers.at(3).value<AccountController*>();
        extra->pauseUpload(true);
        if (owner.uploadPaused() || !extra->uploadPaused() || jobs->activeCount() != 5) return false;
        jobs->suspend(true);
        jobs->suspend(false);
        if (!extra->uploadPaused() || owner.uploadPaused()) return false;
        extra->pauseUpload(false);
        if (jobs->activeCount() != 6) return false;
        releases.release(1);
        if (!wait([&] { return live == 6 && started == 7 && complete == 1; })) return false;
        preferences.setParallelUploads(2);
        jobs->activeWorkers().last().value<AccountController*>()->cancel();
        if (!wait([&] { return cancelled == 1 && live == 5 && jobs->running() == 5; }) ||
            !owner.busy() || jobs->count() != 5) return false;
        jobs->stopScheduling();
        owner.requestShutdown();
        if (!wait([&] { return !owner.needsShutdown() && !jobs->running() && !live; })) return false;
    }
    const auto remaining = UploadJournal(path).restore();
    if (remaining.size() != 10 || std::ranges::count_if(remaining, [](const auto& job) { return job->started; }) != 5)
        return false;
    std::cout << "One account: 12 files, 6 simultaneous tasks, isolated pause and cancel, 5 interrupted and 5 pending after restart passed\n";
    return true;
}

bool verifyCancelledHistoryFailure()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    QTemporaryDir dir;
    if (!dir.isValid()) return false;
    const auto path = std::filesystem::path{dir.filePath("terminal-write.sqlite").toStdU16String()};
    const auto link = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    store::TransferStore db{path};
    const auto sql = store::sqlite::open(path);
    {
        TransferController queue(path);
        queue.suspendAll(true);
        if (!waitForIdle(queue)) return false;
        for (const auto* name : {"first.bin", "blocked.bin", "last.bin"})
            if (!queue.enqueue(link, QUrl::fromLocalFile(dir.filePath(name)))) return false;
        if (!waitForIdle(queue) || db.downloads().size() != 3) return false;
        store::sqlite::execute(sql.get(), "CREATE TRIGGER reject_one BEFORE INSERT ON terminal_transfer "
            "WHEN NEW.file_name='blocked.bin' BEGIN SELECT RAISE(ABORT,'simulated write error'); END;");
        queue.cancelDownloads();
        if (!waitForIdle(queue)) return false;
        const auto jobs = db.downloads();
        const auto saved = db.recent(4);
        const auto runnable = std::ranges::count_if(jobs, [](const auto& job) { return !job.schedule.held; });
        qInfo() << "Cancelled batch: persisted" << saved.size() << "in History" << queue.history()->rowCount()
                << "runnable after restart" << runnable;
        if (queue.historyMessage().isEmpty() || saved.size() != 2 || queue.history()->rowCount() != 3 ||
            queue.queuedCount() || runnable || !queue.hasHistoryDownloadLinks()) return false;
    }
    // Keep the storage fault across a full restart. An attempted retry must
    // neither bypass the history commit nor consume the previous link.
    {
        TransferController blocked(path);
        blocked.suspendAll(true);
        if (!waitForIdle(blocked) || blocked.queuedCount() || blocked.downloads()->rowCount() ||
            blocked.history()->rowCount() != 3 || blocked.historyMessage().isEmpty()) return false;
        const auto jobs = db.downloads();
        if (jobs.size() != 1 || !jobs.front().schedule.held) return false;
        blocked.retryHistory(QString::fromStdString(jobs.front().transferId));
        if (!waitForIdle(blocked) || blocked.queuedCount() || db.downloads().size() != 1 ||
            blocked.history()->rowCount() != 3 || blocked.message().isEmpty()) return false;
        blocked.copyHistoryDownloadLinks();
        if (!waitForIdle(blocked) || QGuiApplication::clipboard()->text() != link) return false;
    }
    store::sqlite::execute(sql.get(), "DROP TRIGGER reject_one");
    {
        TransferController restored(path);
        restored.suspendAll(true);
        if (!waitForIdle(restored) || restored.queuedCount() || restored.downloads()->rowCount() ||
            restored.history()->rowCount() != 3 || !db.downloads().empty() || !restored.historyMessage().isEmpty()) return false;
        const auto jobs = db.recent(4);
        if (jobs.size() != 3 || std::ranges::any_of(jobs, [](const auto& job) {
            return job.outcome != store::Outcome::cancelled || !job.hasLink || !job.visibleTarget;
        })) return false;
        const auto it = std::ranges::find(jobs, std::string("blocked.bin"), &store::HistoryEntry::fileName);
        if (it == jobs.end()) return false;
        restored.retryHistory(QString::fromStdString(it->transferId));
        if (!waitForIdle(restored) || restored.queuedCount() != 1 || db.downloads().size() != 1) return false;
        restored.cancelDownloads();
        if (!waitForIdle(restored) || restored.history()->rowCount() != 4) return false;
        // A failed clear must roll back both visibility flags and restore the retry actions.
        store::sqlite::execute(sql.get(), "CREATE TRIGGER reject_clear BEFORE INSERT ON result_hidden "
            "BEGIN SELECT RAISE(ABORT,'simulated removal failure'); END;");
        restored.clearHistory();
        if (!waitForIdle(restored) || !restored.canClearHistory() ||
            restored.historyMessage() != mb2::desktop::TransferController::tr("Could not remove entries from the transfer history.") ||
            restored.history()->rowCount() != 4 || db.visibleResults().size() != 3 || !db.dismissedLinks().empty() ||
            !restored.history()->index(0, 0).data(restored.history()->roleNames().key("canRetry")).toBool()) return false;
        store::sqlite::execute(sql.get(), "DROP TRIGGER reject_clear;");
        // The user can only clear finished downloads from History.
        restored.clearHistory();
        if (!waitForIdle(restored) || !db.recent(1).empty() || !db.dismissedLinks().empty() ||
            restored.rowCount() || !db.visibleResults().empty()) {
            qWarning() << "Clear History left hidden download results" << db.visibleResults().size();
            return false;
        }
    }
    qInfo() << "History write failure: recovered all three cancellations, manual retry and cleanup passed";
    return true;
}

bool measureHistory()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    HistoryModel model;
    store::HistoryPage page;
    const auto entry = [](int id, int t) {
        return store::HistoryEntry{QString("%1").arg(id, 32, 16, QChar('0')).toStdString(),
            std::chrono::sys_seconds{std::chrono::seconds{t}}, store::Direction::download,
            store::Outcome::completed, 5, "same.bin"};
    };
    for (int i = 50000; i > 0; --i) page.entries.push_back(entry(i, i));
    model.restore(std::move(page));
    const QPersistentModelIndex anchor{model.index(25000)};
    const auto key = model.idAt(25000);
    for (int t : {50001, 25000}) {
        std::vector<store::HistoryEntry> live;
        for (int i = 1; i <= 250; ++i) live.push_back(entry(50000 + model.rowCount() + i, t));
        QElapsedTimer timer;
        timer.start();
        model.add(std::move(live));
        qInfo() << "History insertion 250 at" << t << timer.nsecsElapsed() / 1000 << "us";
        if (!anchor.isValid() || model.idAt(anchor.row()) != key) return false;
        timer.restart();
        for (int i = 0; i < model.rowCount(); ++i)
            if (model.rowForId(model.idAt(i)) != i) return false;
        qInfo() << "History round trips" << model.rowCount() << timer.nsecsElapsed() / 1000 << "us";
    }
    if (anchor.row() != 25500) return false;
    // Unsorted batches span several insertion runs. Later writes win ties.
    model.add({entry(200001, 2), entry(200002, 50002), entry(200003, 2),
               entry(200004, 0), entry(200005, 24999)});
    const int two = model.rowForId(entry(2, 2).transferId);
    if (model.idAt(0) != entry(200002, 0).transferId ||
        model.idAt(two - 2) != entry(200003, 0).transferId ||
        model.idAt(two - 1) != entry(200001, 0).transferId ||
        model.idAt(model.rowCount() - 1) != entry(200004, 0).transferId ||
        model.idAt(anchor.row()) != key) return false;
    for (int i = 0; i < model.rowCount(); ++i)
        if (model.rowForId(model.idAt(i)) != i) return false;
    return true;
}

bool verifyLargeDownloadHistory()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    QTemporaryDir temp;
    if (!temp.isValid()) return false;
    const auto path = std::filesystem::path{temp.filePath("large.sqlite").toStdU16String()};
    {
        store::TransferStore initialize{path};
        auto db = store::sqlite::open(path);
        store::sqlite::Transaction tx(db.get());
        // Every tenth download was cancelled. One was already dismissed from
        // the queue. No credentials or real download files are needed.
        store::sqlite::execute(db.get(), R"(
            WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<50000)
            INSERT INTO terminal_transfer(transfer_id,finished_at,direction,outcome,bytes,file_name)
            SELECT lower(hex(randomblob(16))),100,0,CASE WHEN i%10=0 THEN 2 ELSE 0 END,i,'same.bin' FROM n;
            INSERT INTO result_link SELECT transfer_id FROM terminal_transfer;
            INSERT INTO result_origin SELECT transfer_id,1 FROM terminal_transfer;
            INSERT INTO result_hidden(transfer_id,in_queue) SELECT transfer_id,1 FROM terminal_transfer WHERE sequence=50000;
        )");
        auto target = store::sqlite::prepare(db.get(),
            "INSERT INTO download_target SELECT transfer_id,?,0 FROM terminal_transfer");
        store::sqlite::bindText(target.get(), 1, temp.filePath("same.bin").toStdString());
        if (sqlite3_step(target.get()) != SQLITE_DONE) return false;
        tx.commit();
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        QElapsedTimer timer;
        timer.start();
        TransferController queue(path);
        if (!waitForIdle(queue)) return false;
        auto* list = queue.history();
        std::cout << "History startup: 50000 downloads, " << queue.rowCount() << " internal rows, "
                  << list->rowCount() << " displayed, " << timer.nsecsElapsed() / 1000 << " us" << std::endl;
        if (attempt < 2) continue;
        const auto retryRole = list->roleNames().key("canRetry");
        const auto copyRole = list->roleNames().key("canCopy");
        const auto dirRole = list->roleNames().key("downloadDirectory");
        if (list->rowCount() != 250 || queue.rowCount() != 24 || queue.downloads()->rowCount() ||
            list->index(0, 0).data(retryRole).toBool() || !list->index(0, 0).data(copyRole).toBool() ||
            !list->index(10, 0).data(retryRole).toBool() || list->index(1, 0).data(retryRole).toBool() ||
            !list->index(1, 0).data(copyRole).toBool() || list->index(1, 0).data(dirRole).toString().isEmpty())
            return false;
        timer.restart();
        list->fetchMore({});
        if (!waitForIdle(queue) || list->rowCount() != 500 || queue.rowCount() != 49 ||
            !list->index(250, 0).data(retryRole).toBool() || queue.downloads()->rowCount()) return false;
        qInfo() << "History page 2" << timer.nsecsElapsed() / 1000 << "us";
    }
    return true;
}

bool verifyPagedHistory()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    QTemporaryDir temp;
    if (!temp.isValid()) return false;
    const auto path = std::filesystem::path{temp.filePath("paged.sqlite").toStdU16String()};
    const auto oldest = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    {
        TransferController queue(path);
        if (!waitForIdle(queue)) return false;
        queue.suspendAll(true);
        if (!queue.enqueue(oldest, QUrl::fromLocalFile(temp.filePath("retry.bin"))) || !waitForIdle(queue)) return false;
        queue.cancelDownloads();
        if (!waitForIdle(queue)) return false;
    }
    store::TransferStore db{path};
    const auto source = db.recent(1);
    if (source.size() != 1 || !source.front().hasLink) return false;
    // A folder batch may finish within the same second. Never use time alone as a cursor.
    std::vector<store::HistoryEntry> batch;
    for (int i = 1; i <= 1223; ++i) {
        const auto id = QString("%1").arg(i, 32, 16, QChar('0')).toStdString();
        store::HistoryEntry entry{id, source.front().finishedAt + std::chrono::hours{1}, store::Direction::download,
            store::Outcome::completed, 5, "local-" + std::to_string(i)};
        entry.fileAction = store::FileAction::merge;
        batch.push_back(std::move(entry));
    }
    db.recordFileOperations(batch);
    TransferController queue(path);
    if (!waitForIdle(queue)) return false;
    queue.suspendAll(true);
    auto* history = queue.history();
    const auto more = [&] { return history->canFetchMore({}); };
    const auto name = [&](int row) { return history->index(row, 0).data().toString(); };
    if (history->rowCount() != 250 || !more() || name(0) != "local-1223" || !queue.hasHistoryDownloadLinks()) {
        qWarning() << "History cutoff at" << history->rowCount() << "of 1224. More:" << more()
                   << "Older links accessible:" << queue.hasHistoryDownloadLinks();
        return false;
    }
    queue.copyHistoryDownloadLinks();
    if (!waitForIdle(queue) || QGuiApplication::clipboard()->text() != oldest) return false;
    // A live completion older than an unloaded link must not jump ahead
    // of it or be read twice when copying before scrolling.
    const auto delayedId = QUuid::createUuid().toRfc4122().toHex().toStdString();
    const auto delayedUrl = QStringLiteral("https://mega.nz/file/QbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    const auto bytes = delayedUrl.toStdString();
    struct Cleanup {
        mb2::platform::CredentialId id;
        ~Cleanup() { static_cast<void>(mb2::platform::eraseCredential(id)); }
    } cleanup{{mb2::platform::CredentialKind::transferLink, delayedId}};
    store::HistoryEntry delayed{delayedId, source.front().finishedAt - std::chrono::hours{1},
        store::Direction::download, store::Outcome::completed, 5, "older.bin", true};
    if (!db.prepareDownload(delayedId, std::filesystem::path{temp.filePath("older.bin").toStdU16String()}) ||
        mb2::platform::writeCredential(cleanup.id, std::as_bytes(std::span(bytes))) != mb2::platform::CredentialStatus::success ||
        !db.setDownloadReady(delayedId) || !db.record(delayed, true).inserted) return false;
    auto* model = static_cast<HistoryModel*>(history);
    model->add({delayed});
    queue.copyHistoryDownloadLinks();
    if (!waitForIdle(queue) || QGuiApplication::clipboard()->text() != oldest + "\n\n" + delayedUrl) {
        qWarning() << "Unloaded original did not precede the backdated live result";
        return false;
    }
    queue.removeHistoryById(QString::fromStdString(delayedId));
    if (!waitForIdle(queue) || history->rowCount() != 250) return false;
    // Removing the cursor itself and inserting a new result must not shift older pages.
    queue.removeHistory(249);
    if (!waitForIdle(queue)) return false;
    queue.recordUpload("new.bin", 8, true, false, 1);
    if (!waitForIdle(queue) || history->rowCount() != 250) return false;
    // Exercise the product ListView as well as the model API. Scroll once to
    // the end of the first page without calling fetchMore from the test.
    if (QGuiApplication::platformName() == "offscreen") {
        QQmlEngine engine;
        QQmlComponent view{&engine};
        const auto dir = QFileInfo(QCoreApplication::arguments().at(1)).absoluteDir();
        view.setData(R"(
            import QtQuick
            TransferList {
                colors: AppTheme { dark: false }
                width: 900; height: 420; listTitle: "History"; emptyText: "Empty"
                uploadNames: ({})
            }
        )", QUrl::fromLocalFile(dir.filePath("HistoryTest.qml")));
        QQuickWindow window;
        window.resize(900, 420);
        std::unique_ptr<QObject> object{view.createWithInitialProperties({{"transferModel", QVariant::fromValue(history)}})};
        auto* panel = qobject_cast<QQuickItem*>(object.get());
        if (!panel) { qWarning() << view.errorString(); return false; }
        panel->setParentItem(window.contentItem());
        window.show();
        auto* list = panel->findChild<QQuickItem*>("historyViewport");
        if (!list || !QMetaObject::invokeMethod(list, "forceLayout") ||
            !QMetaObject::invokeMethod(list, "positionViewAtEnd")) return false;
        QElapsedTimer timer;
        timer.start();
        while (history->rowCount() == 250 && timer.elapsed() < 2500) {
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }
        if (!waitForIdle(queue) || history->rowCount() != 500) {
            qWarning() << "History ListView did not load exactly one page:" << history->rowCount();
            return false;
        }
    }
    while (more()) {
        const int before = history->rowCount();
        history->fetchMore({});
        if (more() || !waitForIdle(queue) || history->rowCount() <= before ||
            history->rowCount() > before + 250 || history->rowCount() > 1224) return false;
    }
    if (history->rowCount() != 1224) return false;
    int row = 0;
    for (int i = 1223; i >= 1; --i) {
        if (i == 974) continue; // Removed cursor.
        if (name(row++) != "local-" + QString::number(i)) return false;
    }
    const auto retry = history->index(model->rowForId(source.front().transferId), 0);
    if (retry.row() < 1222 || name(retry.row()) != "retry.bin" ||
        name(retry.row() == 1222 ? 1223 : 1222) != "new.bin") return false;
    if (!retry.data(history->roleNames().key("canRetry")).toBool()) return false;
    queue.retryHistory(retry.data(history->roleNames().key("resultId")).toString());
    if (!waitForIdle(queue) || queue.queuedCount() != 1 || queue.downloads()->rowCount() != 1) return false;
    queue.cancelDownloads();
    if (!waitForIdle(queue)) return false;
    queue.dismissFinished();
    if (!waitForIdle(queue)) return false;
    queue.clearHistory();
    if (!waitForIdle(queue) || history->rowCount() || more() || queue.hasHistoryDownloadLinks() ||
        !db.recent(1).empty() || !db.downloads().empty() || !db.dismissedLinks().empty()) return false;
    const auto race = std::filesystem::path{temp.filePath("race.sqlite").toStdU16String()};
    store::TransferStore{race}.recordFileOperations(batch);
    TransferController concurrent(race);
    if (!waitForIdle(concurrent)) return false;
    auto* list = concurrent.history();
    list->fetchMore({});
    concurrent.removeHistory(249);
    if (!waitForIdle(concurrent) || list->rowCount() != 499 ||
        list->index(249, 0).data().toString() != "local-973") return false;
    concurrent.clearHistory();
    list->fetchMore({});
    if (!waitForIdle(concurrent) || list->rowCount() || list->canFetchMore({}) ||
        !store::TransferStore{race}.recent(1).empty()) return false;
    qInfo() << "History: 1224 results across five pages, link copy, removal, insertion and retry passed";
    return true;
}

bool verifyWorkCancellation()
{
    using mb2::desktop::AppClipboard;
    auto first = AppClipboard::beginRequest("first");
    first->ownedJob.emplace();
    auto second = AppClipboard::beginWork("second");
    AppClipboard::cancelWork();
    if (!second->stop.stop_requested() || first->stop.stop_requested() ||
        !AppClipboard::current(first)) return false;
    // Finish a different task without delivering the queued cleanup yet.
    auto stale = AppClipboard::beginWork("stale");
    if (AppClipboard::workLabel() != "stale") return false;
    stale.reset();
    AppClipboard::cancelWork();
    if (first->stop.stop_requested()) return false;
    auto finished = AppClipboard::beginWork("finished");
    finished.reset();
    const auto label = AppClipboard::workLabel();
    AppClipboard::cancelWork();
    if (label != "first" || !first->stop.stop_requested() ||
        !first->ownedJob->stop_requested() || AppClipboard::pending()) {
        qWarning() << "Pending work label" << label << "cancelled" << first->stop.stop_requested();
        return false;
    }
    return AppClipboard::workLabel().isEmpty();
}

bool verifyMixedHistory()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    QTemporaryDir temp;
    if (!temp.isValid()) return false;
    const auto path = std::filesystem::path{temp.filePath("mixed.sqlite").toStdU16String()};
    store::TransferStore db{path};
    int sequence = 0;
    const auto batch = [&](int count, int seconds) {
        std::vector<store::HistoryEntry> rows;
        for (int i = 0; i < count; ++i) {
            const auto id = QString("%1").arg(++sequence, 32, 16, QChar('0')).toStdString();
            store::HistoryEntry entry{id, std::chrono::sys_seconds{std::chrono::seconds{1700000000 + seconds}},
                store::Direction::download, store::Outcome::completed, 5, "same.bin"};
            entry.fileAction = store::FileAction::split;
            rows.push_back(std::move(entry));
        }
        db.recordFileOperations(rows);
        return rows;
    };
    batch(310, 0);
    batch(250, 20);
    const auto matches = [&](HistoryModel* model) {
        const auto all = db.recent(1000);
        int row = 0;
        for (const auto& entry : all) {
            const int pos = model->rowForId(entry.transferId);
            if (pos < 0 && model->canFetchMore({})) continue;
            if (pos != row || model->idAt(row) != entry.transferId) return false;
            ++row;
        }
        return row == model->rowCount();
    };
    {
        TransferController queue(path);
        auto* model = static_cast<HistoryModel*>(queue.history());
        if (!waitForIdle(queue) || model->rowCount() != 250) return false;
        const QPersistentModelIndex anchor{model->index(123)};
        const auto id = model->idAt(123);
        // An entire page arrives live below the cursor. A single fetch must
        // skip the overlap and continue to the first unseen records.
        model->add(batch(250, 10));
        if (model->rowCount() != 500 || !matches(model)) return false;
        model->fetchMore({});
        if (!waitForIdle(queue) || model->rowCount() != 750 || !matches(model)) return false;
        for (int t : {20, -1, 21, 10, 0, 25, -5, 0}) {
            model->add(batch(3, t));
            if (!matches(model) || !anchor.isValid() || model->idAt(anchor.row()) != id) return false;
        }
        model->fetchMore({});
        if (!waitForIdle(queue) || model->canFetchMore({}) || model->rowCount() != 834 || !matches(model))
            return false;
        for (int row : {0, 416, 831, -1}) {
            const auto key = QString::fromStdString(model->idAt(row < 0 ? anchor.row() : row));
            queue.removeHistoryById(key);
            if (queue.canClearHistory()) return false;
            queue.removeHistoryById(key);
            if (!waitForIdle(queue) || !queue.historyMessage().isEmpty() || !matches(model)) return false;
        }
        if (anchor.isValid()) return false;
    }
    TransferController reopened(path);
    auto* model = static_cast<HistoryModel*>(reopened.history());
    if (!waitForIdle(reopened) || model->rowCount() != 250 || !matches(model)) return false;
    model->fetchMore({});
    const auto unrelated = AppClipboard::beginRequest("unrelated");
    reopened.clearHistory();
    if (!AppClipboard::current(unrelated)) return false;
    AppClipboard::discard();
    reopened.recordUpload("survives.bin", 1, true, false, 1);
    if (!waitForIdle(reopened) || model->canFetchMore({}) || model->rowCount() != 1 ||
        model->index(0).data().toString() != "survives.bin" || !matches(model)) return false;
    const auto key = QString::fromStdString(model->idAt(0));
    reopened.removeHistoryById(key);
    const bool enabled = model->index(0).data(model->roleNames().key("canDismiss")).toBool();
    reopened.removeHistoryById(key);
    if (!waitForIdle(reopened) || enabled || !reopened.historyMessage().isEmpty() || model->rowCount()) {
        qWarning() << "Repeated history removal" << enabled << reopened.historyMessage();
        return false;
    }
    return true;
}

bool verifyBackdatedHistory()
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    QTemporaryDir temp;
    if (!temp.isValid()) return false;
    const auto path = std::filesystem::path{temp.filePath("pages.sqlite").toStdU16String()};
    store::TransferStore db{path};
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    std::vector<store::HistoryEntry> batch;
    for (int i = 1; i <= 500; ++i) {
        const auto id = QString("%1").arg(i, 32, 16, QChar('0')).toStdString();
        store::HistoryEntry row{id, now - std::chrono::hours{i <= 250 ? 2 : 0},
            store::Direction::download, store::Outcome::completed, 5, "old.bin"};
        row.fileAction = store::FileAction::split;
        batch.push_back(std::move(row));
    }
    db.recordFileOperations(batch);
    TransferController queue(path);
    auto* model = static_cast<HistoryModel*>(queue.history());
    if (!waitForIdle(queue) || model->rowCount() != 250) return false;
    // Both results arrive live below the current cursor. One sorts before
    // the next page, the other after it. Both will also be read from SQLite.
    const auto later = AccountTest::publishPart(queue, temp.filePath("a.bin"), 501, -std::chrono::hours{1});
    const auto earlier = AccountTest::publishPart(queue, temp.filePath("b.bin"), 502, -std::chrono::hours{3});
    if (!waitForIdle(queue) || model->rowCount() != 252) return false;
    const auto matches = [&] {
        const auto rows = db.recent(600);
        if (static_cast<int>(rows.size()) != model->rowCount()) {
            qWarning() << "Paged history rows: UI" << model->rowCount() << "SQLite" << rows.size();
            return false;
        }
        for (int i = 0; i < model->rowCount(); ++i)
            if (model->idAt(i) != rows[i].transferId || model->rowForId(rows[i].transferId) != i) return false;
        return true;
    };
    for (int page = 0; page < 2; ++page) {
        if (!model->canFetchMore({})) return false;
        model->fetchMore({});
        if (!waitForIdle(queue)) return false;
    }
    if (model->canFetchMore({}) || !matches() || model->rowCount() != 502) return false;
    queue.removeHistoryById(QString::fromStdString(later.transferId));
    return waitForIdle(queue) && matches() && model->rowCount() == 501 &&
        model->rowForId(later.transferId) == -1 && model->rowForId(earlier.transferId) == 500;
}

bool verifyFileHistory(std::chrono::seconds offset = {})
{
    using namespace mb2::desktop;
    namespace store = mb2::persistence;
    std::vector<store::HistoryEntry> events;
    QStringList live;
    const auto reject = [&](int line) {
        // Never echo paths, record IDs or diagnostic text on failure.
        qWarning() << "File history check failed at line" << line << "offset" << offset.count()
                   << "events" << events.size() << "live rows" << live.size();
        for (const auto& event : events)
            qWarning() << "action/status/time" << int(event.fileAction) << int(event.fileStatus)
                       << event.finishedAt.time_since_epoch().count();
        return false;
    };
    QTemporaryDir temp;
    if (!temp.isValid()) return reject(__LINE__);
    const auto path = std::filesystem::path{temp.filePath("local.sqlite").toStdU16String()};
    const auto input = temp.filePath("private-example.bin");
    const auto other = temp.filePath("second.bin");
    const auto out = temp.filePath("parts");
    const auto result = out + "/private-example.bin";
    const auto part = result + ".part1-1";
    const auto write = [](const QString& name, const QByteArray& data) {
        QFile f(name);
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
    };
    if (!QDir().mkdir(out) || !write(input, "data") || !write(other, "1234")) return reject(__LINE__);
    const auto target = QUrl::fromLocalFile(out);
    DesktopPreferences prefs(temp.filePath("preferences.ini"));
    auto* log = prefs.diagnostics();
    {
        TransferController queue(path);
        queue.setPreferences(prefs);
        FileTools tools;
        queue.observeFileTools(tools);
        QObject::connect(&tools, &FileTools::resultsReady, &queue, [&](const auto& batch) {
            events.insert(events.end(), batch.begin(), batch.end());
        });
        if (!waitForIdle(queue) || log->recording()) return reject(__LINE__);
        const auto done = [&] { return waitForIdle(tools, &FileTools::changed) && waitForIdle(queue) &&
            queue.historyMessage().isEmpty(); };
        tools.start({QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)}, target, 1, false);
        if (!done() || queue.history()->rowCount() != 2 || !QFileInfo::exists(part)) return reject(__LINE__);
        tools.start({QUrl::fromLocalFile(input)}, target, 1, false);
        if (!done() || queue.history()->rowCount() != 3 || log->rowCount()) return reject(__LINE__);
        log->setRecording(true);
        tools.start({QUrl::fromLocalFile(input)}, target, 1, false);
        if (!done()) return reject(__LINE__);
        tools.start({QUrl::fromLocalFile(other)}, target, 1, true, true);
        if (!done() || !write(result + ".sha1", QByteArray(40, '1'))) return reject(__LINE__);
        QObject::connect(&queue, &TransferController::partsReady, &tools, [&](const QString& name, const QStringList& stamps) {
            tools.queueMerge(name, stamps, true);
        });
        events.push_back(AccountTest::publishPart(queue, part, 471, offset));
        if (!waitForIdle(queue) || !done() || !tools.checksumFailed() || !QFileInfo::exists(result) ||
            !QFileInfo::exists(part) || !QFileInfo::exists(result + ".sha1")) return reject(__LINE__);
        const int idRole = queue.history()->roleNames().key("resultId");
        for (int i = 0; i < queue.history()->rowCount(); ++i)
            live.append(queue.history()->index(i, 0).data(idRole).toString());
        log->setRecording(false);
        QStringList lines;
        for (int i = 0; i < log->rowCount(); ++i) lines.append(log->index(i, 0).data().toString());
        const auto text = lines.join(' ');
        if (text.count("destination_exists") != 1) return reject(__LINE__);
        if (text.count("missing_or_changed_parts") != 1) return reject(__LINE__);
        if (text.count("auto_merge failed reason=sha1_failed_all_kept") != 1) return reject(__LINE__);
        if (text.contains("private-example") || text.contains("second.bin") || text.contains(temp.path())) return reject(__LINE__);
    }
    {
        store::TransferStore reopened{path};
        const auto history = reopened.recent(20);
        using enum store::FileAction;
        using enum store::FileStatus;
        // Check the operations in submission order, even when the wall clock
        // moves backwards between the part download and its automatic merge.
        if (events.size() != 7 || history.size() != events.size() || live.size() != 7) return reject(__LINE__);
        constexpr std::array actions{split, split, split, split, merge, none, automaticMerge};
        constexpr std::array statuses{success, success, exists, exists, missing, success, mismatch};
        for (size_t i = 0; i < events.size(); ++i) {
            const auto outcome = statuses[i] == success ? store::Outcome::completed : store::Outcome::failed;
            if (events[i].fileAction != actions[i] || events[i].fileStatus != statuses[i] ||
                events[i].outcome != outcome) return reject(__LINE__);
        }
        const auto mergedId = events.back().transferId;
        // SQLite orders by finished_at DESC, then insertion sequence DESC.
        std::reverse(events.begin(), events.end());
        std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
            return a.finishedAt > b.finishedAt;
        });
        for (size_t i = 0; i < history.size(); ++i) {
            const auto& row = history[i];
            const auto& expected = events[i];
            if (row.transferId != expected.transferId || live.at(static_cast<int>(i)).toStdString() != row.transferId ||
                row.finishedAt != expected.finishedAt || row.fileAction != expected.fileAction ||
                row.fileStatus != expected.fileStatus || row.outcome != expected.outcome ||
                row.fileName != expected.fileName || row.bytes != expected.bytes) return reject(__LINE__);
            if (row.transferId == mergedId && (!row.visibleTarget || row.fileName != "private-example.bin" ||
                row.bytes != 4)) return reject(__LINE__);
        }
        if (reopened.visibleResults().size() != 1) return reject(__LINE__);
        if (!reopened.removeHistory(mergedId)) return reject(__LINE__);
        const auto remaining = reopened.recent(20);
        if (remaining.size() != 6 || std::ranges::any_of(remaining, [&](const auto& row) {
                return row.transferId == mergedId;
            })) return reject(__LINE__);
        reopened.clearHistory();
        if (!reopened.recent(20).empty() || reopened.visibleResults().size() != 1 || !QFileInfo::exists(part) ||
            !QFileInfo::exists(result) || !QFileInfo::exists(result + ".sha1")) return reject(__LINE__);
    }
    std::cout << "Local history: restart, split batch, failures, retained output, queue isolation and opt-in diagnostics passed\n";
    return true;
}

bool verifyFileTools(const QTemporaryDir& fixture, bool large = false)
{
    using mb2::desktop::FileTools;
    FileTools tools;
    QDir base(fixture.path());
    if (!base.mkdir("parts") || !base.mkdir("joined")) return false;
    const auto parts = QUrl::fromLocalFile(base.filePath("parts"));
    const auto joined = QUrl::fromLocalFile(base.filePath("joined"));
    const auto source = base.filePath(QStringLiteral("Vídeo.bin"));
    const auto piece = base.filePath(QStringLiteral("parts/Vídeo.bin.part2-3"));
    const auto digest = base.filePath(QStringLiteral("parts/Vídeo.bin.sha1"));
    const auto output = base.filePath(QStringLiteral("joined/Vídeo.bin"));
    const QByteArray content = QByteArray(1024 * 1024, 'a') + QByteArray(1024 * 1024, 'b') + "xyz";
    const auto write = [](const QString& name, const QByteArray& data) {
        QFile f(name);
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.flush();
    };
    const auto read = [](const QString& name) {
        QFile f(name);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    };
    auto wait = [&] { return waitForIdle(tools, &FileTools::changed); };
    QStringList warnings;
    QObject::connect(&tools, &FileTools::checksumMismatch, &tools, [&](const QString& name) { warnings.append(name); });
    if (!write(source, content)) return false;
    tools.start({QUrl::fromLocalFile(source)}, parts, 1, false);
    tools.cancel();
    if (!wait() || tools.progress() == 100 || QFileInfo::exists(piece)) return false;
    tools.start({QUrl::fromLocalFile(source)}, parts, 1, false);
    if (!wait() || tools.progress() != 100 || QFileInfo::exists(digest) ||
        read(piece) != QByteArray(1024 * 1024, 'b')) return false;
    const auto merge = [&](bool cleanup = false) {
        tools.start({QUrl::fromLocalFile(piece)}, joined, 0, true, cleanup);
        return wait() && tools.progress() == 100 && !tools.checksumFailed();
    };
    const auto missing = piece + ".hidden";
    const auto firstPart = base.filePath(QStringLiteral("parts/Vídeo.bin.part1-3"));
    const auto lastPart = base.filePath(QStringLiteral("parts/Vídeo.bin.part3-3"));
    const auto unrelated = base.filePath(QStringLiteral("parts/Vídeo.bin.part1-4"));
    if (!write(unrelated, "untouched") || !QFile::rename(piece, missing) || merge(true) ||
        QFileInfo::exists(output) || !QFileInfo::exists(firstPart) || !QFile::rename(missing, piece)) return false;
    for (const auto& bad : {QByteArray(40, '1'), QByteArray("malformed"), QByteArray(132, 'a')}) {
        if (!write(digest, bad) || merge(true) || !tools.checksumFailed() ||
            read(output) != content || read(source) != content || read(digest) != bad ||
            read(firstPart) + read(piece) + read(lastPart) != content || read(unrelated) != "untouched" ||
            warnings != QStringList{QStringLiteral("Vídeo.bin")} || !QFile::remove(output)) return false;
        warnings.clear();
    }
    if (!write(digest, QCryptographicHash::hash(content, QCryptographicHash::Sha1).toHex().toUpper() + "\n") ||
        !merge() || read(output) != content || read(source) != content || merge(true) ||
        !QFileInfo::exists(digest) || read(lastPart) != "xyz") return false;
    tools.start({QUrl::fromLocalFile(source)}, parts, 1, false);
    if (!wait() || tools.progress() == 100 || read(output) != content || !QFile::remove(output)) return false;
    tools.start({QUrl::fromLocalFile(piece)}, joined, 0, true, true);
    tools.cancel();
    if (!wait() || tools.progress() == 100 || QFileInfo::exists(output) || !QFileInfo::exists(digest) ||
        read(lastPart) != "xyz") return false;
    const auto warning = FileTools::tr("File merged. Some source files could not be deleted.");
    // A changed file may have the original size, path and last-write date.
    // Test both sides of the destructive boundary after byte verification.
    const auto overwriteKeepingDate = [](const QString& name, const QByteArray& data) {
        const auto modified = QFileInfo(name).lastModified();
        QFile f(name);
        if (!f.open(QIODevice::ReadWrite) || f.write(data) != data.size() || !f.flush() ||
            !f.setFileTime(modified, QFileDevice::FileModificationTime)) return false;
        f.close();
        return QFileInfo(name).lastModified() == modified;
    };
    bool touched = false;
    tools.beforeRemoval = [&] { touched = overwriteKeepingDate(lastPart, "XYZ"); };
    if (!merge(true) || !touched || tools.message() != warning || read(output) != content ||
        read(lastPart) != "XYZ" || !QFileInfo::exists(firstPart) || !QFileInfo::exists(piece) ||
        !QFileInfo::exists(digest) || !QFile::remove(output) || !write(lastPart, "xyz")) {
        std::cerr << "Merge part changed after verification, timestamp restored " << touched
                  << ", part retained " << QFileInfo::exists(lastPart) << '\n';
        return false;
    }
    tools.beforeRemoval = [&] { touched = overwriteKeepingDate(output, "BAD"); };
    if (!merge(true) || !touched || tools.message() != warning || !read(output).startsWith("BAD") ||
        read(firstPart) + read(piece) + read(lastPart) != content || !QFileInfo::exists(digest) ||
        !QFile::remove(output)) return false;
    tools.beforeRemoval = [&] { write(lastPart, "changed"); };
    if (!merge(true) || tools.message() != warning || read(output) != content || !QFileInfo::exists(firstPart) ||
        read(lastPart) != "changed" || !QFileInfo::exists(digest) || !QFile::remove(output) ||
        !write(lastPart, "xyz")) return false;
    tools.beforeRemoval = [&] { write(digest, QByteArray(40, '1')); };
    if (merge(true) || !tools.checksumFailed() || read(output) != content || !QFileInfo::exists(piece) ||
        read(digest) != QByteArray(40, '1') || !QFile::remove(output) ||
        !write(digest, QCryptographicHash::hash(content, QCryptographicHash::Sha1).toHex())) return false;
    tools.beforeRemoval = [&] { tools.cancel(); };
    if (!merge(true) || tools.message() != warning || read(output) != content || !QFileInfo::exists(firstPart) ||
        !QFileInfo::exists(digest) || !QFile::remove(output)) return false;
    tools.beforeRemoval = {};
    if (!merge(true) || read(output) != content || read(source) != content ||
        QFileInfo::exists(firstPart) || QFileInfo::exists(piece) || QFileInfo::exists(lastPart) ||
        QFileInfo::exists(digest) || read(unrelated) != "untouched") return false;
    // Without a sidecar the merger still reads the full result back. A
    // stray cleanup argument must never remove the input in split mode.
    tools.start({QUrl::fromLocalFile(source)}, parts, 1, false, true);
    if (!wait() || tools.progress() != 100 || !QFile::remove(output) || !merge(true) ||
        read(source) != content || read(output) != content || QFileInfo::exists(firstPart) ||
        QFileInfo::exists(lastPart) || QFileInfo::exists(piece) || read(unrelated) != "untouched") return false;
    // SHA-1 is opt-in. Calculate one digest per original, including empty
    // files and inputs longer than one read or one part. Never overwrite.
    const auto another = base.filePath("zero.dat");
    const auto secondDigest = base.filePath("parts/zero.dat.sha1");
    if (!write(another, {}) || !write(secondDigest, "keep")) return false;
    const auto splitChecked = [&] {
        tools.start({QUrl::fromLocalFile(source), QUrl::fromLocalFile(another)}, parts, 1, false, false, true);
        return wait() && tools.progress() == 100;
    };
    if (splitChecked() || read(secondDigest) != "keep" || QFileInfo::exists(firstPart) ||
        QFileInfo::exists(digest) || !QFile::remove(secondDigest) || !splitChecked() ||
        read(secondDigest) != QCryptographicHash::hash("", QCryptographicHash::Sha1).toHex() ||
        read(digest) != QCryptographicHash::hash(content, QCryptographicHash::Sha1).toHex() ||
        !QFile::remove(output) || !merge(true) || read(output) != content ||
        QFileInfo::exists(digest) || warnings.size() != 1) return false;
    // Reopen the store between each part. Only events from successful
    // downloads of this exact set can trigger unattended cleanup.
    namespace db = mb2::persistence;
    const auto journal = std::filesystem::path{fixture.filePath("parts.sqlite3").toStdU16String()};
    unsigned seq = 0;
    const auto arrive = [&](const QString& name, bool remove = true, db::Outcome status = db::Outcome::completed) {
        db::TransferStore store{journal};
        const auto id = QString("%1").arg(++seq, 32, 16, QLatin1Char('0')).toStdString();
        db::HistoryEntry entry{id, std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),
            db::Direction::download, status, QFileInfo(name).size(), QFileInfo(name).fileName().toStdString()};
        entry.visibleTarget = db::DownloadTarget{std::filesystem::path{name.toStdU16String()}, db::DownloadRoute::standard};
        if (!store.record(entry).inserted) return false;
        const auto group = mb2::desktop::collectPart(store, entry);
        if (group.receipts.isEmpty()) return false;
        tools.queueMerge(group.path, group.receipts, remove);
        return true;
    };
    // Previous releases stamped only metadata. They can still be merged,
    // but do not grant deletion rights over a replacement with matching dates.
    const auto legacy = base.filePath("parts/legacy.bin");
    const auto oldPart = legacy + ".part1-1";
    if (!write(oldPart, "abc")) return false;
    const QFileInfo old(oldPart);
    const auto metadata = old.canonicalFilePath().toUtf8() + '\0' + QByteArray::number(old.size()) + '/' +
        QByteArray::number(old.lastModified().toMSecsSinceEpoch()) + '/' + QByteArray::number(old.birthTime().toMSecsSinceEpoch());
    const auto stamp = QString::fromLatin1(QCryptographicHash::hash(metadata, QCryptographicHash::Sha256).toHex());
    tools.queueMerge(oldPart, {stamp}, true);
    if (!wait() || tools.message() != warning || read(legacy) != "abc" || read(oldPart) != "abc") return false;
    const auto assembled = base.filePath("parts/Vídeo.bin");
    if (!write(firstPart, "abc") || !write(piece, "def") || !write(lastPart, "g") ||
        arrive(lastPart) || arrive(firstPart) || arrive(piece, true, db::Outcome::failed) ||
        QFileInfo::exists(assembled) || !arrive(piece, false) || !wait() || tools.progress() != 100 ||
        read(assembled) != "abcdefg" || !QFileInfo::exists(firstPart) || read(piece) != "def" ||
        read(lastPart) != "g" || !QFile::remove(assembled)) return false;
    // A previous download receipt does not authorize removal of a new version.
    if (arrive(firstPart) || arrive(lastPart) || !overwriteKeepingDate(firstPart, "XYZ") ||
        !arrive(piece) || !wait() || tools.progress() == 100 || QFileInfo::exists(assembled) ||
        read(firstPart) != "XYZ" || !write(firstPart, "abc")) return false;
    if (arrive(firstPart) || arrive(lastPart) || !write(firstPart, "abcd") ||
        !arrive(piece) || !wait() || tools.progress() == 100 || QFileInfo::exists(assembled) ||
        read(firstPart) != "abcd" || !write(firstPart, "abc")) return false;
    if (!write(assembled, "keep") || arrive(firstPart) || arrive(piece) || !arrive(lastPart) ||
        !wait() || tools.progress() == 100 || read(assembled) != "keep" || read(piece) != "def" ||
        !QFile::remove(assembled)) return false;
    if (!write(digest, QByteArray(40, '1')) || arrive(firstPart) || arrive(piece) || !arrive(lastPart) ||
        !wait() || !tools.checksumFailed() || read(assembled) != "abcdefg" || read(digest) != QByteArray(40, '1') ||
        read(firstPart) != "abc" || read(piece) != "def" || read(lastPart) != "g" ||
        !QFile::remove(assembled)) return false;
    if (warnings.size() != 2 || tools.automaticFile() != QStringLiteral("Vídeo.bin")) return false;
    const auto sha = QCryptographicHash::hash("abcdefg", QCryptographicHash::Sha1).toHex();
    if (!write(digest, sha) || arrive(piece) || arrive(piece) || arrive(lastPart) || !arrive(firstPart))
        return false;
    const auto tiny = base.filePath("parts/another.bin");
    if (!write(tiny + ".part1-1", "tiny") || !arrive(tiny + ".part1-1") ||
        !wait() || tools.progress() != 100 || read(tiny) != "tiny" || read(assembled) != "abcdefg" ||
        QFileInfo::exists(firstPart) || QFileInfo::exists(piece) || QFileInfo::exists(lastPart) ||
        read(digest) != sha || read(unrelated) != "untouched") return false;
    // A late checksum is checked only if it exists. Neither a missing
    // checksum nor an unrelated pending download can stall a complete set.
    const auto late = base.filePath("parts/late.dat");
    const auto latePart = late + ".part1-1";
    const auto lateSha = late + ".sha1";
    tools.beforeVerification = [&] { write(lateSha, QByteArray(40, '0')); };
    if (!write(latePart, "abc") || !arrive(latePart) || !wait() || warnings.size() != 3 ||
        warnings.last() != "late.dat" || !tools.checksumFailed() || read(late) != "abc" || read(latePart) != "abc" ||
        read(lateSha) != QByteArray(40, '0') || !QFile::remove(late) || !QFile::remove(lateSha)) return false;
    tools.beforeVerification = [&] { write(lateSha, QCryptographicHash::hash("abc", QCryptographicHash::Sha1).toHex()); };
    if (!arrive(latePart) || !wait() || warnings.size() != 3 || read(late) != "abc" ||
        QFileInfo::exists(latePart) || !QFileInfo::exists(lateSha)) return false;
    tools.beforeVerification = {};
    // The companion can finish while the output is being published.
    // Validate it before cleanup even if it missed the staging check.
    if (!QFile::remove(late) || !QFile::remove(lateSha) || !write(latePart, "abc")) return false;
    tools.beforeRemoval = [&] { write(lateSha, QByteArray(40, '1')); };
    if (!arrive(latePart) || !wait() || !tools.checksumFailed() || warnings.size() != 4 ||
        read(late) != "abc" || read(latePart) != "abc" || read(lateSha) != QByteArray(40, '1') ||
        !QFile::remove(late) || !QFile::remove(lateSha)) return false;
    tools.beforeRemoval = [&] { write(lateSha, QCryptographicHash::hash("abc", QCryptographicHash::Sha1).toHex()); };
    if (!arrive(latePart) || !wait() || tools.checksumFailed() || warnings.size() != 4 ||
        read(late) != "abc" || QFileInfo::exists(latePart) || !QFileInfo::exists(lateSha)) {
        std::cerr << "A valid SHA-1 arrived at publication but was rejected\n";
        return false;
    }
    tools.beforeRemoval = {};
    const auto keep = base.filePath("parts/keep.dat");
    const auto keepPart = keep + ".part1-1";
    const auto optOut = QObject::connect(&tools, &FileTools::changed, &tools, [&] {
        if (tools.busy() && tools.automaticFile() == "keep.dat") tools.keepAutomaticParts();
    });
    if (!write(keepPart, "xyz") || !arrive(keepPart) || !wait() || read(keepPart) != "xyz" || read(keep) != "xyz")
        return false;
    QObject::disconnect(optOut);
    std::cout << "Automatic merge: out of order, restart, duplicate, optional cleanup, stale input, conflict, checksum and queue passed\n";
    // Each part crosses multiple native copy blocks. The last part is
    // deliberately short and the downloads complete in reverse order.
    {
        using namespace mb2::desktop;
        constexpr int MiB = 1024 * 1024;
        // The large, opt-in case starts its final four bytes above 2^32.
        const int partMiB = large ? 821 : 7;
        const int blocks = 5 * partMiB;
        const auto block = [=](int index) {
            QByteArray contents(MiB, static_cast<char>(index % 127));
            const auto marker = QByteArray::number(index);
            contents.replace(0, marker.size(), marker);
            return contents;
        };
        auto waitCopy = [&] { return waitForIdle(tools, &FileTools::changed, large ? 300000 : 19000); };
        const auto src = base.filePath("movie.bin");
        const auto dest = base.filePath("parts/movie.bin");
        QFile original(src);
        if (!original.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
        for (int i = 0; i < blocks; ++i) if (original.write(block(i)) != MiB) return false;
        if (original.write("tail") != 4) return false;
        original.close();
        FileTools::takeCopyTotals();
        QElapsedTimer clock;
        clock.start();
        tools.start({QUrl::fromLocalFile(src)}, parts, partMiB, false);
        if (!waitCopy() || tools.progress() != 100 || read(dest + ".part6-6") != "tail") return false;
        const auto splitMs = clock.elapsed();
        DesktopPreferences prefs(fixture.filePath("parts-check.ini"));
        TransferController downloads(std::filesystem::path{fixture.filePath("enqueue.sqlite").toStdU16String()});
        downloads.setPreferences(prefs);
        if (!waitForIdle(downloads)) return false;
        int merges = 0;
        QObject::connect(&downloads, &TransferController::partsReady, &tools,
            [&](const QString& name, const QStringList& stamps) {
                ++merges;
                tools.queueMerge(name, stamps, prefs.deleteJoinedParts());
            });
        prefs.setAutoMerge(false);
        AccountTest::publishPart(downloads, dest + ".part1-6", 100);
        if (!waitForIdle(downloads)) return false;
        prefs.setAutoMerge(true);
        for (int i = 6; i > 1; --i) AccountTest::publishPart(downloads, dest + QString(".part%1-6").arg(i), i);
        if (!waitForIdle(downloads) || merges || tools.busy()) return false;
        clock.restart();
        AccountTest::publishPart(downloads, dest + ".part1-6", 1);
        if (!waitForIdle(downloads) || !waitCopy() || merges != 1 || tools.progress() != 100) return false;
        const auto mergeMs = clock.elapsed();
        QFile result(dest);
        if (!result.open(QIODevice::ReadOnly)) return false;
        for (int i = 0; i < blocks; ++i) if (result.read(MiB) != block(i)) return false;
        const qint64 length = qint64{blocks} * MiB + 4;
        if (result.readAll() != "tail" || QFileInfo(src).size() != length) return false;
        std::cout << "Verified " << length << " bytes, split ms " << splitMs
                  << ", automatic merge with verification and cleanup ms " << mergeMs << '\n';
        for (int i = 1; i <= 6; ++i) if (QFileInfo::exists(dest + QString(".part%1-6").arg(i))) return false;
#ifdef Q_OS_WIN
        const auto [bytes, cloned] = FileTools::takeCopyTotals();
        std::cout << "Native Windows round trip: " << bytes << " sequential bytes, " << cloned << " cloned bytes\n";
        if (bytes + cloned != 2 * length) return false;
#endif
    }
    const auto empty = base.filePath("parts/empty.part1-1");
    if (!write(empty, {})) return false;
    tools.start({QUrl::fromLocalFile(empty)}, parts, 0, true, true);
    return wait() && tools.progress() == 100 && !QFileInfo::exists(empty) &&
        QFileInfo::exists(base.filePath("parts/empty")) && QFileInfo(base.filePath("parts/empty")).size() == 0;
}

int fail(const char* message)
{
    qCritical("%s", message);
    return EXIT_FAILURE;
}

QString displayStatus(const QAbstractItemModel& model, int row)
{
    const auto role = model.roleNames().key("transferStatus", -1);
    return model.data(model.index(row, 0), role).toString();
}

bool verifyWatchedQueue()
{
    using namespace mb2;
    using namespace mb2::desktop;
    const auto failAt = [](int at) { std::cerr << "Watch folder test line " << at << "\n"; return false; };
    QTemporaryDir sandbox;
    const QDir root(sandbox.path());
    if (!sandbox.isValid() || !root.mkdir("inbox") || !root.mkdir("downloads")) return failAt(__LINE__);
    const auto db = std::filesystem::path{root.filePath("watch.sqlite3").toStdU16String()};
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            try {
                for (const auto& job : persistence::TransferStore(path).downloads())
                    (void)platform::eraseCredential({platform::CredentialKind::transferLink, job.transferId});
            } catch (...) {}
        }
    } cleanup{db};
    const auto config = root.filePath("watch.ini");
    const auto inbox = QUrl::fromLocalFile(root.filePath("inbox"));
    const auto downloads = QUrl::fromLocalFile(root.filePath("downloads"));
    const auto original = root.filePath("inbox/links.TXT");
    const auto processed = root.filePath("inbox/processed");
    const auto writeFile = [](const QString& name, const QByteArray& data) {
        QFile file(name);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    };
    const auto link = QByteArrayLiteral("https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA");
    if (!writeFile(original, "Test\n" + link + "\n" + link) ||
        !writeFile(root.filePath("inbox/invalid.txt"), "not a link") ||
        !writeFile(root.filePath("inbox/partial.txt"), link + "\nhttps://mega.nz/folder/BBBBBBBB#AAAAAAAAAAAAAAAAAAAAAA") ||
        !writeFile(root.filePath("inbox/ignored.csv"), link) || !writeFile(processed, "occupied")) return failAt(__LINE__);
    const auto until = [](const auto& condition) {
        QElapsedTimer clock;
        clock.start();
        while (!condition() && clock.elapsed() < 12000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
            QThread::msleep(5);
        }
        return condition();
    };
    ProxyController proxies{db.parent_path() / "proxy.sqlite3"};
    if (!waitForIdle(proxies)) return failAt(__LINE__);
    {
        DesktopPreferences prefs(config);
        if (!root.mkdir("downloads/inbox") ||
            prefs.watchEnabled() || prefs.watchInterval() != 30 || !prefs.setDestination(downloads) ||
            prefs.setWatchFolder(QUrl::fromLocalFile(root.filePath("downloads/inbox"))) ||
            prefs.setWatchFolder(downloads) || !prefs.setWatchFolder(inbox)) return failAt(__LINE__);
        prefs.setFreezeDownloads(true);
        prefs.setWatchInterval(1);
        TransferController queue(db);
        queue.setPreferences(prefs);
        queue.suspendAll(true);
        WatchFolder watch(prefs, queue, proxies, [](const auto&) { return nullptr; });
        FolderTest::offlineWatch(watch);
        prefs.setWatchEnabled(true);
        if (!until([&] { return !prefs.watchError().isEmpty(); }) || !waitForIdle(queue) || !queue.hasFrozen() ||
            queue.queuedCount() != 6 || !QFileInfo::exists(original) ||
            persistence::TransferStore(db).downloads().size() != 6) return failAt(__LINE__);
        queue.requestShutdown();
        if (!waitForIdle(queue)) return failAt(__LINE__);
    }
    // A restart after a successful admission and a failed archive must only
    // finish the move. Never replace a previously processed input.
    if (!QFile::remove(processed) || !root.mkdir("inbox/processed") ||
        !writeFile(processed + "/links.TXT", "previous")) return failAt(__LINE__);
    {
        DesktopPreferences prefs(config);
        if (!prefs.watchEnabled() || prefs.watchInterval() != 5 || prefs.watchUrl() != inbox) return failAt(__LINE__);
        TransferController queue(db);
        queue.setPreferences(prefs);
        queue.suspendAll(true);
        WatchFolder watch(prefs, queue, proxies, [](const auto&) { return nullptr; });
        FolderTest::offlineWatch(watch);
        if (!until([&] { return !prefs.watchError().isEmpty(); }) || !waitForIdle(queue) || queue.activeCount() ||
            queue.queuedCount() != 6 || QFileInfo::exists(original) ||
            !root.exists("inbox/invalid.txt") || !root.exists("inbox/partial.txt") || !root.exists("inbox/ignored.csv") ||
            QDir(processed).entryList(QDir::Files).size() != 2 || QFileInfo(processed + "/links.TXT").size() != 8)
            return failAt(__LINE__);
        // Recreate an identical input, preserving the timestamp as a sync
        // client can do. Both the original and the token suffix are occupied.
        prefs.setWatchEnabled(false);
        const auto archives = QDir(processed).entryInfoList({"links-*.TXT"}, QDir::Files);
        if (archives.size() != 1 || !QFile::copy(archives.first().filePath(), original)) return failAt(__LINE__);
        QFile duplicate(original);
        if (!duplicate.open(QIODevice::ReadWrite) ||
            !duplicate.setFileTime(archives.first().lastModified(), QFileDevice::FileModificationTime)) return failAt(__LINE__);
        duplicate.close();
        prefs.setWatchEnabled(true);
        if (!until([&] { return !prefs.watchError().isEmpty(); }) || !waitForIdle(queue) ||
            queue.queuedCount() != 6 || QFileInfo::exists(original) ||
            QDir(processed).entryList(QDir::Files).size() != 3 || !archives.first().exists())
            return failAt(__LINE__);
        const auto changing = root.filePath("inbox/changing.txt");
        prefs.setWatchEnabled(false);
        if (!writeFile(changing, link)) return failAt(__LINE__);
        FolderTest::offlineWatch(watch, changing);
        prefs.setWatchEnabled(true);
        if (!until([&] { return !prefs.watchError().isEmpty(); }) || !waitForIdle(queue) ||
            queue.queuedCount() != 12 || QFileInfo(changing).size() != 21 || root.exists("inbox/processed/changing.txt"))
            return failAt(__LINE__);
        const auto taken = root.filePath("downloads/repeat (2).bin");
        if (!writeFile(taken, "keep")) return failAt(__LINE__);
        const auto first = queue.rowCount();
        const auto source = QByteArrayLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        if (!queue.enqueueFolder(downloads, {{0, "repeat.bin", 0, source}, {0, "repeat.bin", 0, source},
                {0, "repeat.bin", 0, source}}, false) || !waitForIdle(queue) ||
            queue.index(first).data().toString() != "repeat.bin" ||
            queue.index(first + 1).data().toString() != "repeat (3).bin" ||
            queue.index(first + 2).data().toString() != "repeat (4).bin" ||
            QFileInfo(taken).size() != 4) return failAt(__LINE__);
        prefs.restoreGeneralDefaults();
        if (prefs.watchEnabled() || prefs.watchInterval() != 30 || !prefs.watchPath().isEmpty()) return failAt(__LINE__);
        queue.requestShutdown();
        if (!waitForIdle(queue)) return failAt(__LINE__);
    }
    return true;
}

int verifyDurableQueue(const QTemporaryDir& directory, const std::filesystem::path& existing)
{
    namespace platform = mb2::platform;
    namespace persistence = mb2::persistence;
    const auto id = QUuid::createUuid().toRfc4122().toHex().toStdString();
    const platform::CredentialId credential{platform::CredentialKind::transferLink, id};
    constexpr std::string_view link = "https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    const auto result = platform::writeCredential(credential, std::as_bytes(std::span(link)));
    if (result != platform::CredentialStatus::success) {
        return result == platform::CredentialStatus::invalidInput ? EXIT_FAILURE : 77;
    }
    struct Cleanup {
        platform::CredentialId id;
        ~Cleanup() { static_cast<void>(platform::eraseCredential(id)); }
    } cleanup{credential};

    const auto database = std::filesystem::path{directory.filePath(QStringLiteral("durable.sqlite3")).toStdU16String()};
    try {
        persistence::TransferStore store{database};
        // Simulate interruption after the vault accepted the link but before SQLite marked it ready.
        if (!store.prepareDownload(id, existing)) {
            return fail("Could not stage a durable fixture");
        }
        {
            mb2::desktop::TransferController recovered{database};
            if (!waitForIdle(recovered) || recovered.rowCount() != 1 ||
                displayStatus(recovered, 0) != QStringLiteral("Failed") || recovered.history()->rowCount() != 1 ||
                !store.downloads().empty() || platform::readCredential(credential).status != platform::CredentialStatus::success) {
                return fail("A restored queue did not preserve the local collision and original link");
            }
        }
        const auto routedId = QUuid::createUuid().toRfc4122().toHex().toStdString();
        const auto routedCredential = platform::CredentialId{platform::CredentialKind::transferLink, routedId};
        const Cleanup routedCleanup{routedCredential};
        const auto routedTarget = existing.parent_path() / "routed-retry.bin";
        if (!store.prepareDownload(routedId, routedTarget, persistence::DownloadRoute::authorizedProxies) ||
            platform::writeCredential(routedCredential, std::as_bytes(std::span(link))) != platform::CredentialStatus::success ||
            !store.setDownloadReady(routedId)) {
            return fail("Could not stage a durable SmartProxy fixture");
        }
        mb2::desktop::TransferController restoredRoute{database};
        if (!waitForIdle(restoredRoute) || restoredRoute.rowCount() != 2 || displayStatus(restoredRoute, 1) != QStringLiteral("Failed") ||
            displayStatus(restoredRoute, 0) != QStringLiteral("Waiting for retry") || store.downloads().size() != 1) {
            return fail("The restored SmartProxy requirement was not preserved without an authorized route");
        }
        restoredRoute.cancel(0);
        if (!waitForIdle(restoredRoute) || !store.downloads().empty() ||
            displayStatus(restoredRoute, 0) != QStringLiteral("Cancelled")) {
            return fail("A restored download blocked on a proxy could not be cancelled");
        }
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            restoredRoute.copyOriginal(1);
            if (!waitForIdle(restoredRoute) || QGuiApplication::clipboard()->text().toStdString() != link)
                return fail("Could not copy the failed download source after restart");
        }
        restoredRoute.suspendAll(true);
        restoredRoute.retry(0);
        restoredRoute.retry(0);
        if (!restoredRoute.moveTransfer(0, 1) || !waitForIdle(restoredRoute) ||
            restoredRoute.queuedCount() != 1 || restoredRoute.rowCount() != 2 ||
            restoredRoute.history()->rowCount() != 2 || store.downloads().size() != 1)
            return fail("Retry lost the previous attempt, duplicated a click or followed a stale index");
        const auto retried = store.downloads().front();
        const auto newCredential = platform::CredentialId{platform::CredentialKind::transferLink, retried.transferId};
        const Cleanup retryCleanup{newCredential};
        if (retried.route != persistence::DownloadRoute::authorizedProxies || retried.destination != routedTarget ||
            retried.transferId == routedId || platform::readCredential(newCredential).status != platform::CredentialStatus::success ||
            platform::readCredential(routedCredential).status != platform::CredentialStatus::success)
            return fail("Retry lost the destination, proxy requirement or vault credential");
        restoredRoute.suspendAll(false);
        if (!waitForIdle(restoredRoute) || displayStatus(restoredRoute, 1) != QStringLiteral("Waiting for retry"))
            return fail("Retry bypassed the original SmartProxy requirement");
        restoredRoute.cancel(1);
        if (!waitForIdle(restoredRoute)) return fail("Could not cancel the retried job");
        restoredRoute.retry(1);
        restoredRoute.dismissResult(1);
        if (!waitForIdle(restoredRoute) || restoredRoute.rowCount() != 1 || restoredRoute.history()->rowCount() != 3 ||
            !store.downloads().empty() || platform::readCredential(newCredential).status != platform::CredentialStatus::success ||
            platform::readCredential(credential).status != platform::CredentialStatus::success ||
            platform::readCredential(routedCredential).status != platform::CredentialStatus::success)
            return fail("Dismissing one result removed a retained history link");
        restoredRoute.dismissFinished();
        if (!waitForIdle(restoredRoute) || !store.visibleResults().empty() ||
            restoredRoute.history()->rowCount() != 3) return fail("History changed after clearing transfers");
        QString historyLink;
        QObject::connect(&restoredRoute, &mb2::desktop::TransferController::originalLinkReady, &restoredRoute,
                         [&](const QString&, const QString& value) { historyLink = value; });
        restoredRoute.viewHistoryLink(0);
        if (!waitForIdle(restoredRoute) || historyLink.toStdString() != link ||
            !store.recent(1).front().visibleTarget) return fail("Original link or path unavailable from history");
        restoredRoute.clearHistory();
        if (!waitForIdle(restoredRoute) || !store.dismissedLinks().empty() ||
            platform::readCredential(credential).status != platform::CredentialStatus::notFound ||
            platform::readCredential(routedCredential).status != platform::CredentialStatus::notFound)
            return fail("Cleared links remained in the native credential store");

        // A pre-beta-13 visible cancellation has a vault key, but no download_target.
        const auto legacyDb = database.parent_path() / "legacy.sqlite";
        persistence::TransferStore legacy{legacyDb};
        constexpr std::string_view sealed = "mb2-folder:123:2:https://mega.nz/folder/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAA";
        if (!legacy.prepareDownload(id, existing) || !legacy.setDownloadReady(id) ||
            platform::writeCredential(credential, std::as_bytes(std::span(sealed))) != platform::CredentialStatus::success ||
            !legacy.record({id, {}, persistence::Direction::download, persistence::Outcome::cancelled, 0, "old.bin"}, true).inserted)
            return fail("Could not stage legacy result");
        {
            const auto db = persistence::sqlite::open(legacyDb);
            if (sqlite3_exec(db.get(), "DROP TABLE download_target", nullptr, nullptr, nullptr) != SQLITE_OK)
                return fail("Could not simulate an earlier version");
        }
        mb2::desktop::DesktopPreferences prefs{directory.filePath("legacy.ini")};
        if (!prefs.setDestination(QUrl::fromLocalFile(directory.path()))) return fail("Invalid test folder");
        mb2::desktop::TransferController old{legacyDb};
        old.suspendAll(true);
        old.setPreferences(prefs);
        if (!waitForIdle(old) || old.rowCount() != 1) return fail("Legacy result missing");
        QString target;
        QObject::connect(&old, &mb2::desktop::TransferController::confirmLegacyRetry, &old,
                         [&](const QString& key, const QString& path, bool) {
            if (key.toStdString() == id) target = path;
        });
        old.retry(0);
        const auto key = QString::fromStdString(id);
        if (QDir::fromNativeSeparators(target) != directory.filePath("old.bin"))
            return fail("Legacy retry did not prompt for the new destination");
        old.retryLegacy(key, target + ".changed", true);
        if (!waitForIdle(old) || !legacy.downloads().empty()) return fail("Unconfirmed legacy destination accepted");
        old.retryLegacy(key, target, true);
        if (!waitForIdle(old) || old.queuedCount() != 1 || legacy.downloads().size() != 1)
            return fail("Could not restart a legacy result");
        const auto recovered = legacy.downloads().front();
        const Cleanup legacyCleanup{{platform::CredentialKind::transferLink, recovered.transferId}};
        const auto saved = platform::readCredential(legacyCleanup.id);
        const auto bytes = saved.secret.bytes();
        if (recovered.destination != existing.parent_path() / "old.bin" ||
            recovered.route != persistence::DownloadRoute::authorizedProxies || recovered.transferId == id ||
            saved.status != platform::CredentialStatus::success || bytes.empty() ||
            !std::string_view{reinterpret_cast<const char*>(bytes.data()), bytes.size()}.starts_with("mb2-folder:123:0:"))
            return fail("Legacy folder retry changed the node, route or directory");
        old.cancelDownloads();
        if (!waitForIdle(old)) return fail("Legacy retry did not stop");
    } catch (const std::exception&) {
        return fail("Could not verify the durable transfer queue");
    }
    return EXIT_SUCCESS;
}

int verifyTransferSchedule(const QTemporaryDir& directory)
{
    namespace platform = mb2::platform;
    namespace persistence = mb2::persistence;
    constexpr std::string_view link = "https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    const auto database = std::filesystem::path{directory.filePath(QStringLiteral("schedule.sqlite3")).toStdU16String()};
    struct Links {
        std::array<std::string, 4> ids;
        ~Links()
        {
            for (const auto& id : ids) {
                if (!id.empty()) {
                    static_cast<void>(platform::eraseCredential({platform::CredentialKind::transferLink, id}));
                }
            }
        }
    } links;

    persistence::TransferStore store{database};
    for (std::size_t row = 0; row < links.ids.size(); ++row) {
        auto& id = links.ids[row];
        id = QUuid::createUuid().toRfc4122().toHex().toStdString();
        const auto location = directory.filePath(QStringLiteral("collision-%1.bin").arg(row));
        QFile collision{location};
        if (!collision.open(QIODevice::WriteOnly)) {
            return fail("Could not create a queue scheduling collision fixture");
        }
        collision.close();
        if (!store.prepareDownload(id, std::filesystem::path{location.toStdU16String()}) ||
            platform::writeCredential({platform::CredentialKind::transferLink, id}, std::as_bytes(std::span(link))) !=
                platform::CredentialStatus::success || !store.setDownloadReady(id) ||
            !store.updateDownloadSchedule(id, {row == 0, row >= 2})) {
            return fail("Could not stage a scheduled download");
        }
    }

    {
        mb2::desktop::TransferController paused{database};
        paused.suspendAll(true);
        if (!waitForIdle(paused) || paused.activeCount() || paused.queuedCount() != 4 ||
            !paused.moveTransfer(3, 2) || !waitForIdle(paused) ||
            paused.data(paused.index(2), Qt::DisplayRole).toString() != QStringLiteral("collision-3.bin")) {
            return fail("A paused queue could not be reordered");
        }
    }
    {
        mb2::desktop::TransferController controller{database};
        QStringList started;
        QObject::connect(&controller, &QAbstractItemModel::dataChanged, &controller,
                         [&](const QModelIndex& index, const QModelIndex&, const QList<int>& roles) {
            if (!roles.empty() && !roles.contains(controller.roleNames().key("transferStatus"))) return;
            if (displayStatus(controller, index.row()) == QStringLiteral("Running")) {
                started.append(controller.data(index, Qt::DisplayRole).toString());
            }
        });
        if (!waitForIdle(controller) || displayStatus(controller, 0) != QStringLiteral("Held") ||
            controller.history()->rowCount() != 3 || started != QStringList{QStringLiteral("collision-3.bin"),
                                                                           QStringLiteral("collision-2.bin"),
                                                                           QStringLiteral("collision-1.bin")}) {
            return fail("A held download started or queue priority changed FIFO dispatch");
        }
        controller.setSchedule(0, true, true);
        if (!waitForIdle(controller) || displayStatus(controller, 0) != QStringLiteral("Held")) {
            return fail("Updating priority released the held download");
        }
    }

    mb2::desktop::TransferController reopened{database};
    const auto queued = store.downloads();
    if (!waitForIdle(reopened) || displayStatus(reopened, 0) != QStringLiteral("Held") ||
        queued.size() != 1 || queued.front().schedule != persistence::DownloadSchedule{true, true}) {
        return fail("A hold or priority setting did not survive reopening the queue");
    }
    reopened.setSchedule(0, false, true);
    if (!waitForIdle(reopened) || displayStatus(reopened, 0) != QStringLiteral("Failed") ||
        !store.downloads().empty() || reopened.history()->rowCount() != 4) {
        return fail("Resuming the queued download did not dispatch it");
    }
    reopened.dismissFinished();
    if (!waitForIdle(reopened)) return fail("Could not clear scheduling fixtures");
    // A real vault, two controller lifetimes and synthetic local files. Never dispatch the link.
    for (const bool keep : {true, false}) {
        const auto db = std::filesystem::path{directory.filePath(keep ? "keep.sqlite3" : "discard.sqlite3").toStdU16String()};
        mb2::desktop::DesktopPreferences prefs{directory.filePath("parts.ini")};
        prefs.setKeepCrypterParts(keep);
        QTemporaryDir scratch;
        if (!scratch.isValid() || !prefs.setTemporaryFolder(QUrl::fromLocalFile(scratch.path())))
            return fail("Cannot choose a temporary folder");
        const auto workspaceRoot = std::filesystem::path{prefs.temporaryFolder().toStdU16String()};
        const auto target = directory.filePath("fixture-mc.bin");
        persistence::TransferStore journal{db};
        std::string resumeId;
        Links testLinks{};
        std::filesystem::path stage;
        {
            mb2::desktop::TransferController owner{db};
            owner.suspendAll(true);
            owner.setPreferences(prefs);
            if (!waitForIdle(owner) || !owner.enqueue(QStringLiteral("https://example.test/!abcdefghijklmnop!abcd1234"),
                    QUrl::fromLocalFile(target)) || !waitForIdle(owner) || journal.downloads().size() != 1)
                return fail("Cannot queue a suspended MegaCrypter link");
            testLinks.ids.front() = journal.downloads().front().transferId;
            resumeId = journal.downloads().front().resumeId;
            if (resumeId.empty()) return fail("No workspace ID assigned to the new MegaCrypter link");
            mb2::megacrypter::Checkpoint checkpoint;
            if (journal.downloads().front().temporaryFolder != workspaceRoot)
                return fail("Queued workspace did not use the selected folder");
            prefs.resetTemporaryFolder();
            stage = checkpoint.open(workspaceRoot, resumeId);
            if (stage.empty()) return fail("Missing MegaCrypter workspace");
            checkpoint.close();
            QFile fragment{stage / "download"};
            if (!fragment.open(QIODevice::NewOnly | QIODevice::WriteOnly) || fragment.write("data") != 4)
                return fail("Cannot write the fixture fragment");
            fragment.close();
            owner.cancel(0);
            if (!waitForIdle(owner) || std::filesystem::exists(stage) != keep || !journal.downloads().empty())
                return fail("Cancellation ignored the partial file preference");
        }
        mb2::desktop::TransferController retry{db};
        retry.suspendAll(true);
        retry.setPreferences(prefs);
        if (!waitForIdle(retry) || retry.rowCount() != 1) return fail("Cancelled link was lost");
        retry.retry(0);
        // An in-flight retry must claim the old workspace before it can be retired.
        retry.removeHistory(0);
        retry.clearHistory();
        if (!waitForIdle(retry) || retry.history()->rowCount() != 1 ||
            retry.rowCount() != 1 || journal.downloads().size() != 1)
            return fail("Could not retry the cancelled MegaCrypter link");
        testLinks.ids.back() = journal.downloads().front().transferId;
        if (journal.downloads().front().resumeId.empty() || (journal.downloads().front().resumeId == resumeId) != keep ||
            journal.downloads().front().temporaryFolder != (keep ? workspaceRoot : std::filesystem::path{}) ||
            std::filesystem::exists(stage / "download") != keep)
            return fail("Reopening or retrying lost the workspace policy");
        const auto credential = [&](const std::string& id) {
            return platform::readCredential({platform::CredentialKind::transferLink, id}).status;
        };
        retry.clearHistory();
        if (!waitForIdle(retry) || retry.history()->rowCount() || retry.rowCount() != 1 ||
            credential(testLinks.ids.front()) != platform::CredentialStatus::notFound ||
            credential(testLinks.ids.back()) != platform::CredentialStatus::success ||
            std::filesystem::exists(stage / "download") != keep)
            return fail("Clearing the previous attempt disturbed a claimed retry");
        retry.cancelDownloads();
        if (!waitForIdle(retry) || std::filesystem::exists(stage) != keep) return fail("Batch cancellation lost workspace");
        QFile original{target};
        if (!original.open(QIODevice::NewOnly | QIODevice::WriteOnly) || original.write("user") != 4)
            return fail("Could not stage an unrelated file at the cancelled destination");
        original.close();
        if (keep) retry.removeHistory(0);
        else retry.clearHistory();
        retry.retry(0);
        if (!waitForIdle(retry) || retry.rowCount() || retry.history()->rowCount() ||
            !journal.visibleResults().empty() || std::filesystem::exists(stage) ||
            !journal.discardedPartials().empty() || !journal.dismissedLinks().empty() ||
            credential(testLinks.ids.back()) != platform::CredentialStatus::notFound)
            return fail("History removal left a hidden result, workspace or credential");
        if (!original.open(QIODevice::ReadOnly) || original.readAll() != "user")
            return fail("History removal changed the actual destination");
        original.close();
        if (!original.remove()) return fail("Could not remove the synthetic destination");
    }
    // A disconnected temporary volume must not keep a vault secret alive.
    // Reconnect it with an unrelated child beside the owned fragment.
    {
        QTemporaryDir root;
        if (!root.isValid() || !QDir(root.path()).mkdir("online")) return fail("No workspace for offline cleanup");
        const auto db = std::filesystem::path{root.filePath("offline.sqlite3").toStdU16String()};
        persistence::TransferStore journal{db};
        mb2::desktop::DesktopPreferences prefs{root.filePath("offline.ini")};
        if (!prefs.setTemporaryFolder(QUrl::fromLocalFile(root.filePath("online"))))
            return fail("Cannot stage removable drive");
        auto base = std::filesystem::path{prefs.temporaryFolder().toStdU16String()};
        Links testLinks{};
        std::filesystem::path stage;
        {
            mb2::desktop::TransferController owner{db};
            owner.suspendAll(true);
            owner.setPreferences(prefs);
            const auto url = QString::fromUtf8(link.data(), link.size());
            if (!waitForIdle(owner) || !owner.enqueue(url, QUrl::fromLocalFile(root.filePath("a.bin"))) ||
                !waitForIdle(owner) || journal.downloads().size() != 1) return fail("No removable fixture");
            const auto job = journal.downloads().front();
            testLinks.ids.front() = job.transferId;
            mb2::megacrypter::Checkpoint checkpoint;
            stage = checkpoint.open(base, job.resumeId);
            if (stage.empty()) return fail("No removable workspace");
            checkpoint.close();
            for (const auto* name : {"download", "unrelated.bin"}) {
                QFile fragment{stage / name};
                if (!fragment.open(QIODevice::NewOnly | QIODevice::WriteOnly) || fragment.write("data") != 4)
                    return fail("Cannot write an offline fixture");
            }
            owner.cancel(0);
            if (!waitForIdle(owner) || !QDir(root.path()).rename("online", "offline"))
                return fail("Could not disconnect synthetic workspace");
            if (!owner.enqueue(url, QUrl::fromLocalFile(root.filePath("b.bin"))) || !waitForIdle(owner))
                return fail("Cannot stage an unrelated queued job");
            testLinks.ids.back() = journal.downloads().front().transferId;
            const QPersistentModelIndex waiting{owner.index(1)};
            owner.clearHistory();
            if (!waitForIdle(owner) || owner.historyMessage().isEmpty() || waiting.row() != 0 ||
                owner.rowCount() != 1 || owner.queuedCount() != 1 || owner.history()->rowCount() ||
                journal.discardedPartials().size() != 1 || journal.dismissedLinks().size() != 1 ||
                platform::readCredential({platform::CredentialKind::transferLink, job.transferId}).status !=
                    platform::CredentialStatus::notFound)
                return fail("Offline cleanup lost its request, retained a secret or disturbed the queue");
            if (!QDir(root.path()).rename("offline", "online")) return fail("Cannot reconnect synthetic drive");
        }
        mb2::desktop::TransferController reopenedOffline{db};
        reopenedOffline.suspendAll(true);
        if (!waitForIdle(reopenedOffline) || reopenedOffline.rowCount() != 1 || reopenedOffline.queuedCount() != 1 ||
            !journal.discardedPartials().empty() || !journal.dismissedLinks().empty() ||
            std::filesystem::exists(stage / "download") || !std::filesystem::exists(stage / "unrelated.bin"))
            return fail("Reconnected workspace cleanup removed the wrong files or missed a fragment");
        reopenedOffline.cancel(0);
        if (!waitForIdle(reopenedOffline)) return fail("Remapped queue index was invalid");
        reopenedOffline.clearHistory();
        if (!waitForIdle(reopenedOffline) || reopenedOffline.rowCount() || !journal.downloads().empty())
            return fail("Remapped queue job leaked");
        qInfo() << "History cleanup: offline workspace recovered, unrelated file and queue preserved";
    }
    // All destinations already exist, keeping even a regressed scheduler offline.
    {
        const auto db = std::filesystem::path{directory.filePath("frozen.sqlite3").toStdU16String()};
        mb2::desktop::DesktopPreferences prefs{directory.filePath("frozen.ini")};
        prefs.setFreezeDownloads(true);
        const auto add = [&](auto& owner, int n) {
            return owner.enqueue(QString::fromUtf8(link.data(), link.size()),
                QUrl::fromLocalFile(directory.filePath(QStringLiteral("collision-%1.bin").arg(n))));
        };
        {
            mb2::desktop::TransferController frozen{db};
            frozen.setPreferences(prefs);
            if (!waitForIdle(frozen) || !add(frozen, 1) || !waitForIdle(frozen) ||
                !frozen.hasFrozen() || frozen.activeCount() || frozen.queuedCount() != 1)
                return fail("New download started before release");
            frozen.setSchedule(0, true, true);
            if (!waitForIdle(frozen) || !frozen.hasFrozen()) return fail("Priority removed initial hold");
        }
        mb2::desktop::TransferController queue{db};
        queue.setPreferences(prefs);
        if (!waitForIdle(queue) || !queue.hasFrozen() || displayStatus(queue, 0) != "Frozen" ||
            !add(queue, 2)) return fail("Initial hold did not survive a restart");
        queue.unfreeze();
        if (!add(queue, 3) || !waitForIdle(queue) || !queue.hasFrozen() || queue.queuedCount() != 1 ||
            queue.history()->rowCount() != 2 || displayStatus(queue, 2) != "Frozen")
            return fail("Batch unfreeze included a later job or missed a pending vault write");
        queue.cancelDownloads();
        if (!waitForIdle(queue) || queue.hasFrozen()) return fail("Cannot cancel a frozen download");
    }
    reopened.suspendAll(true);
    const auto first = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    const auto second = QStringLiteral("https://mega.nz/file/XbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    for (int i = 0; i < 3; ++i) {
        const auto dest = QUrl::fromLocalFile(directory.filePath(QStringLiteral("collision-%1.bin").arg(i)));
        if (!reopened.enqueue(i == 1 ? second : first, dest)) return fail("Could not stage bulk cancellation");
    }
    if (!waitForIdle(reopened) || !reopened.hasDownloadLinks()) return fail("Missing queue links");
    reopened.copyDownloadLinks();
    if (!waitForIdle(reopened) || QGuiApplication::clipboard()->text() != first + QStringLiteral("\n\n") + second)
        return fail("Queue copy included a past attempt or changed the first-seen URL order");
    reopened.cancelDownloads();
    if (!waitForIdle(reopened) || reopened.activeCount() || reopened.queuedCount() || !store.downloads().empty() ||
        reopened.history()->rowCount() != 7) return fail("Bulk cancellation lost pending history or dispatched a download");
    if (reopened.hasDownloadLinks() || !reopened.hasHistoryDownloadLinks())
        return fail("Completed downloads leaked into the queue copy action");
    reopened.dismissFinished();
    if (!waitForIdle(reopened)) return fail("Could not clear bulk cancellation fixtures");
    return EXIT_SUCCESS;
}

} // namespace

namespace mb2::desktop {
int checkDesktopTray(int argc, char** argv);
}

#include "../../tests/desktop/split_stress.hpp"

#include "../../tests/desktop/layout.hpp"

int main(int argc, char* argv[])
{
    if (argc == 4 && std::string_view(argv[1]) == "--translation-profile") {
        QGuiApplication app(argc, argv);
        QStandardPaths::setTestModeEnabled(true);
        const auto args = app.arguments();
        mb2::desktop::DesktopPreferences preferences{args[2]};
        auto* current = preferences.previewTranslator();
        const auto action = args[3];
        const auto source = QUrl::fromLocalFile(args[2] + ".source.qm");
        if (action == "empty")
            return !current && !preferences.translationError() && !preferences.translationKept() ? 0 : 1;
        if (action == "recover")
            return !current && preferences.translationError() && !preferences.translationKept() ? 0 : 2;
        if (action == "preview" || action == "save") {
            if (!preferences.loadTranslation(source) || preferences.translationKept()) return 3;
            if (action == "save" && !preferences.keepTranslation(true)) return 4;
            return 0;
        }
        if (!current || !preferences.translationKept() || preferences.translationFile() != source.fileName()) return 5;
        if (action == "reject")
            return !preferences.loadTranslation(source) && current == preferences.previewTranslator() &&
                   preferences.translationKept() ? 0 : 6;
        if (action == "reset") {
            preferences.clearTranslation();
            return !preferences.previewTranslator() && !preferences.translationKept() ? 0 : 7;
        }
        if (action == "forget")
            return preferences.keepTranslation(false) && preferences.previewTranslator() == current ? 0 : 8;
        if (action == "language") {
            preferences.setLanguageIndex(1);
            return !preferences.previewTranslator() && preferences.languageIndex() == 1 ? 0 : 9;
        }
        if (action == "override") {
            auto next = mb2::desktop::TranslationPreview::read(source.toLocalFile());
            if (!next) return 10;
            preferences.setPreview(std::move(next));
            return !preferences.translationKept() && !preferences.savedTranslation().isEmpty() ? 0 : 11;
        }
        QTranslator fallback;
        if (!fallback.load(args[2] + ".fallback.qm") || !app.installTranslator(&fallback) ||
            !app.installTranslator(current)) return 12;
        return QCoreApplication::translate("Main", "New download") == action &&
               QCoreApplication::translate("Main", "Transfers") == "fallback" ? 0 : 13;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--profile-backup") {
        QGuiApplication app(argc, argv);
        QStandardPaths::setTestModeEnabled(true);
        const QDir fixtures(app.arguments().at(2));
        if (!mb2::desktop::profile::selfTest(fixtures.path())) return fail("Profile compatibility or integrity failed");
        QTemporaryDir directory;
        if (!directory.isValid()) return EXIT_FAILURE;
        mb2::desktop::DesktopPreferences prefs(directory.filePath("legacy.ini"));
        mb2::desktop::ProxyController proxy(QFileInfo(directory.filePath("legacy.sqlite3")).filesystemFilePath());
        mb2::desktop::ProxySources subscriptions;
        subscriptions.refreshMinutes = 0;
        subscriptions.feeds.insert("https://lists.example.test/local", {"http://localhost:8888"});
        if (!waitForIdle(proxy) || !proxy.restoreSettings(subscriptions) || !waitForIdle(proxy) ||
            !prefs.importSettings(QUrl::fromLocalFile(fixtures.filePath("settings-v1.json")), &proxy)
            || !waitForIdle(proxy) || prefs.parallelDownloads() != 4 || !prefs.freezeDownloads() ||
            !prefs.freezeUploads() || proxy.timeout() != 7) return fail("Legacy JSON fixture failed");
        QFile encoded(fixtures.filePath("settings-v1.zip.b64"));
        QFile zip(directory.filePath("settings.zip"));
        if (!encoded.open(QIODevice::ReadOnly) || !zip.open(QIODevice::WriteOnly) ||
            zip.write(QByteArray::fromBase64(encoded.readAll())) <= 0) return EXIT_FAILURE;
        zip.close();
        if (!prefs.importSettings(QUrl::fromLocalFile(zip.fileName()), &proxy) || !waitForIdle(proxy) ||
            !prefs.keepFinishedUploads() || !proxy.testBlocked() || proxy.testConcurrency() != 9)
            return fail("Legacy ZIP fixture failed");
        if (!proxy.sources().contains("https://lists.example.test/local") || proxy.rowCount() != 1)
            return fail("Legacy import lost an existing subscription or its cached proxies");
        return EXIT_SUCCESS;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--tray")
        return mb2::desktop::checkDesktopTray(argc, argv);
    if (argc == 4 && std::string_view(argv[1]) == "--automation-probe") {
        QCoreApplication app(argc, argv);
        return action_test::probe(app.arguments().at(2).toInt(), app.arguments().at(3)) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--automation") {
        QCoreApplication app(argc, argv);
        return action_test::verify() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--dlc") {
        QCoreApplication app(argc, argv);
        return dlc_test::verify() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    const QGuiApplication application{argc, argv};
    if (argc == 5 && application.arguments().at(1) == "--layout") {
        const auto args = application.arguments();
        return mb2::desktop::layout::capture(args[2], args[3], args[4]) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 7 && application.arguments().at(1) == "--general-proxy") {
        using namespace mb2::desktop;
        namespace service = mb2::mega_service;
        QTemporaryDir directory;
        if (!directory.isValid()) return EXIT_FAILURE;
        ProxyController proxies{std::filesystem::path{directory.path().toStdU16String()} / "general.sqlite"};
        if (!waitForIdle(proxies)) return EXIT_FAILURE;
        DiagnosticLog log;
        Streaming settings(proxies, log, true);
        MiscNetwork network;
        const auto args = application.arguments();
        const auto local = QStringLiteral("127.0.0.1");
        QSettings legacy(directory.filePath("legacy.ini"), QSettings::IniFormat);
        legacy.setValue("selected", "fixture");
        legacy.setValue("all", true);
        for (const bool socks : {false, true}) {
            legacy.setValue("fixture", QVariantMap{{"host", local}, {"port", 1234}, {"socks", socks}});
            if (!Streaming::configure(legacy) || !network.proxied()) return fail("Legacy proxy disabled");
            const auto prior = service::detail::proxyFor(service::detail::Traffic::misc);
            if (!prior || prior->endpoint.uri() != (socks ? "socks5h://127.0.0.1:1234" : "http://127.0.0.1:1234"))
                return fail("Legacy proxy changed protocol");
        }
        legacy.setValue("fixture", QVariantMap{{"host", local}, {"port", 1234}, {"protocol", "unknown"}});
        if (Streaming::configure(legacy) || !network.proxied()) return fail("Invalid profile silently went direct");
        if (!settings.choose(-1, false, 0) || network.proxied()) return fail("Direct profile not restored");
        const auto base = QStringLiteral("https://127.0.0.1:") + args.at(2);
        const auto request = [&](const QString& address, bool post, bool follow) {
            QNetworkRequest req{QUrl(address)};
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
            req.setMaximumRedirectsAllowed(2);
            auto* reply = post ? network.post(req, "demo") : network.get(req);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::redirected, reply, [=](const QUrl& target) {
                if (follow && target.toString() == base + "/ok") reply->redirectAllowed();
                else reply->abort();
            });
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer::singleShot(5000, reply, &QNetworkReply::abort);
            loop.exec();
            const auto ok = reply->error() == QNetworkReply::NoError && reply->readAll() == "ok";
            reply->deleteLater();
            return ok;
        };
        if (request(QStringLiteral("https://localhost:") + args.at(2) + "/ok", false, false))
            return fail("Wrong TLS hostname accepted");
        if (network.proxied() || !request(base + "/redirect", false, true) ||
            request(base + "/redirect", false, false)) return fail("Direct HTTPS redirect policy failed");
        const auto test = [&](QString protocol, int port, QString pass, bool cancel) {
            QEventLoop loop;
            QString result;
            QObject::connect(&settings, &Streaming::proxyTestFinished, &loop, [&](QString message) {
                result = message;
                loop.quit();
            });
            if (!settings.testProxy(-1, local, port, protocol, "user", pass)) return QString{};
            if (cancel) settings.cancelProxyTest();
            QTimer::singleShot(5000, &loop, &QEventLoop::quit);
            loop.exec();
            return result;
        };
        int n = 3;
        for (const auto& protocol : QStringList{"http","socks5h","https","socks4a"}) {
            const auto port = args.at(n++).toInt();
            const QString pass = protocol == "socks4a" ? "" : "pass";
            if (!settings.save(-1, protocol, local, port, protocol, "", "") ||
                settings.profile(n - 4).value("protocol") != protocol) return fail("Profile transport not saved");
            if (!settings.choose(n - 4, false, 1) || network.proxied() ||
                !service::detail::dataProxy() || !service::detail::dataProxy()->endpoint.uri().starts_with(protocol.toStdString() + "://") ||
                !settings.choose(n - 4, true, 0) || !network.proxied() || !settings.choose(-1, false, 0))
                return fail("General proxy scope or protocol lost");
            const auto result = test(protocol, port, pass, false);
            if (!result.startsWith("✓") || settings.selected() != -1 || network.proxied()) {
                std::cerr << protocol.toStdString() << " probe: " << result.toStdString() << '\n';
                return EXIT_FAILURE;
            }
            const auto endpoint = mb2::smartproxy::ProxyEndpoint::parse(
                (protocol + "://" + local + ":" + QString::number(port)).toStdString());
            const auto secret = pass.toUtf8();
            auto route = std::make_shared<service::AccountProxy>(service::AccountProxy{
                *endpoint, "user", mb2::platform::Secret(std::as_bytes(std::span(secret.constData(), static_cast<size_t>(secret.size()))))});
            service::detail::publishProxy(route, 16);
            if (!network.proxied() || !request("https://mega.nz/", true, false))
                return fail("Misc HTTPS did not use the authenticated proxy");
            service::detail::publishProxy({}, 0);
        }
        if (!test("http", args.at(3).toInt(), "wrong", false).contains("407"))
            return fail("General proxy authentication rejection lost");
        QTcpServer stalled;
        if (!stalled.listen(QHostAddress::LocalHost)) return EXIT_FAILURE;
        if (!test("http", stalled.serverPort(), "pass", true).isEmpty()) return fail("Cancelled test returned a result");
        const auto unavailable = mb2::smartproxy::ProxyEndpoint::parse("http://127.0.0.1:" + std::to_string(stalled.serverPort()));
        stalled.close();
        auto failed = std::make_shared<service::AccountProxy>(service::AccountProxy{*unavailable, {}, {}});
        service::detail::publishProxy(failed, 16);
        if (request(base + "/ok", false, false)) return fail("Unavailable proxy fell back to direct");
        service::detail::publishProxy({}, 0);
        return EXIT_SUCCESS;
    }
    if (argc == 4 && application.arguments().at(1) == "--proxy-list-test") {
        QTemporaryDir directory;
        if (!directory.isValid()) return EXIT_FAILURE;
        using Controller = mb2::desktop::ProxyController;
        const auto catalogPath = QFileInfo(directory.filePath("test.sqlite3")).filesystemFilePath();
        {
            Controller mixed(QFileInfo(directory.filePath("mixed.sqlite3")).filesystemFilePath());
            if (!waitForIdle(mixed) || !mixed.addAddresses("https://localhost:443\nsocks://localhost:1080\nsocks5://localhost:1080\nsocks5h://localhost:1080\nlocalhost:80\nsocks4://localhost:1081\nsocks4a://localhost:1081", "auto", {}, {}, 0)
                || !waitForIdle(mixed) || mixed.rowCount() != 4) return fail("AUTO rejected mixed protocols");
            QFile output(directory.filePath("mixed.txt"));
            mixed.exportAll(QUrl::fromLocalFile(output.fileName()));
            if (!waitForIdle(mixed) || !output.open(QIODevice::ReadOnly)) return EXIT_FAILURE;
            const auto lines = output.readAll().split('\n');
            for (const auto* expected : {"https://localhost:443", "socks5h://localhost:1080", "http://localhost:80", "socks4a://localhost:1081"})
                if (!lines.contains(QByteArray(expected))) return fail("AUTO changed a protocol");
        }
        {
            const auto legacy = QFileInfo(directory.filePath("legacy-socks.sqlite3")).filesystemFilePath();
            { mb2::smartproxy::ProxyCatalog empty(legacy); }
            {
                auto db = mb2::persistence::sqlite::open(legacy);
                mb2::persistence::sqlite::execute(db.get(),
                    "INSERT INTO proxies(uri,state) VALUES ('socks5://localhost:1080',1),"
                    "('socks5h://localhost:1080',1),('socks5://localhost:1081',1)");
            }
            const auto rows = mb2::smartproxy::ProxyCatalog(legacy).entries();
            if (rows.size() != 2 || rows[0].endpoint.uri() != "socks5h://localhost:1080" ||
                rows[1].endpoint.uri() != "socks5h://localhost:1081")
                return fail("Saved SOCKS5 migration or deduplication failed");
        }
        {
        using namespace mb2::desktop;
        int logins = 0, uploads = 0, removed = 0;
        AccountController account;
        AccountBook book(account, directory.filePath("accounts.ids"));
        AccountTest::queuedLogin(account, "fixture", logins);
        AccountTest::proxyFixture(account, uploads, removed);
        const QVariantList sessions{QVariant::fromValue(static_cast<QObject*>(&account))};
        Controller probes(catalogPath);
        DiagnosticLog probeLog;
        probeLog.observeProxyTests(probes);
        if (probeLog.recording()) return fail("Recording began before a test");
        if (!waitForIdle(probes) || !probes.canEdit()) return EXIT_FAILURE;
        if (!probes.refreshOnStartup() || !probes.blockFailedTests() || !probes.setBlockFailedTests(false))
            return fail("SmartProxy defaults or test policy switch");
        for (const int seconds : {1, 120, 15}) {
            if (!probes.saveAdvanced(60, seconds, 300, true, false) || !waitForIdle(probes) ||
                probes.timeout() != seconds || ProxySources::load(directory.filePath("test.sqlite3.sources.json")).connectSeconds != seconds)
                return fail("SmartProxy advanced timeout did not persist");
        }
        if (probes.saveSources("https://example.org/list.txt\ninvalid", true, false) || probes.busy())
            return fail("Malformed source edit accepted");
        const auto first = "http://127.0.0.1:" + application.arguments().at(2);
        const auto second = "http://127.0.0.1:" + application.arguments().at(3);
        if (probes.addAddresses("bad/path", "http", {}, {}, 8080) ||
            probes.addAddresses("localhost", "socks4a", "name", "password", 1080) ||
            !probes.addAddresses("127.0.0.1", "http", {}, {}, application.arguments().at(2).toInt()) ||
            !waitForIdle(probes) || probes.rowCount() != 1 ||
            !probes.addAddresses(second, "http", {}, {}, 0)) return fail("Proxy form validation or append failed");
        if (!waitForIdle(probes) || probes.rowCount() != 2) return EXIT_FAILURE;
        const auto checkAll = [&] {
            QFile list(directory.filePath("all.txt"));
            probes.exportAll(QUrl::fromLocalFile(list.fileName()));
            if (!waitForIdle(probes) || !list.open(QIODevice::ReadOnly)) return false;
            const auto data = list.readAll();
            return data == (first + "\n" + second + "\n").toUtf8() ||
                   data == (second + "\n" + first + "\n").toUtf8();
        };
        if (probes.verifiedCount() || !checkAll()) return fail("Cannot export untested proxies");
        probes.testList(2, &book, {});
        if (probeLog.recording() || probes.testing()) return fail("Warning started recording");
        probes.testList(2, &book, sessions);
        if (!probeLog.recording()) return fail("SmartProxy did not enable debug recording");
        probes.cancelTest();
        if (!waitForIdle(probes) || uploads || logins != 1 || probes.blockedCount() || probes.testPassed())
            return fail("Cancelled setup published a file or changed proxy health");
        probes.testList(2, &book, sessions);
        probes.testList(2, &book, sessions);
        if (!waitForIdle(probes) || logins != 1 || uploads != 1 || removed != 1 || !probes.testSummary().contains("SHA-256"))
            return fail("Expected one on-demand account and one verified SmartProxy fixture");
        if (probes.testPassed() != 1 || probes.verifiedCount() != 1) {
            for (int i = 0; i < probes.rowCount(); ++i)
                std::cerr << probes.data(probes.index(i), probes.roleNames().key("testResult")).toString().toStdString() << '\n';
            return EXIT_FAILURE;
        }
        probeLog.setRecording(false);
        QString messages;
        for (int i = 0; i < probeLog.rowCount(); ++i) messages += probeLog.index(i, 0).data().toString();
        if (!messages.contains("SmartProxy test #1 HTTP") || !messages.contains("SmartProxy test #2 HTTP") ||
            !messages.contains("passed SHA-256 OK") || !messages.contains("API CONNECT=200 HTTP=200") ||
            !messages.contains("GET CONNECT=200 HTTP=509") || !messages.contains("bytes=256") ||
            !messages.contains("timeout=15s") || messages.contains("127.0.0.1") || messages.contains("ABCDEFGH") ||
            messages.contains("ticket") || messages.contains("https://"))
            return fail("SmartProxy diagnostics missing or contain private data");
        auto* display = probes.displayList();
        const auto role = [&](const char* name) { return probes.roleNames().key(name); };
        if (display->index(0, 0).data(role("proxyAddress")).toString() != first ||
            display->index(0, 0).data(role("routeScore")).toInt() != 61 ||
            display->index(0, 0).data(role("routeRank")).toInt() != 0 ||
            !display->index(1, 0).data(role("quotaBlocked")).toBool() || probes.blockedCount())
            return fail("HTTPS test did not update route score, sort and quota wait");
        if (probes.totalBlocked() != 1 || probes.blockedCount()) return fail("Missing timed quota block");
        if (!checkAll()) return fail("Full export omitted a quota-blocked proxy");
        QFile file(directory.filePath("working.txt"));
        probes.exportWorking(QUrl::fromLocalFile(file.fileName()));
        if (!waitForIdle(probes) || !file.open(QIODevice::ReadOnly) || file.readAll().trimmed() != first.toUtf8())
            return EXIT_FAILURE;
        file.close();
        const auto lastCheck = role("lastCheckedMs");
        const auto failedAt = display->index(1, 0).data(lastCheck).toLongLong();
        const auto persisted = [](const auto& path, const auto& controller) {
            const auto expected = controller.testSnapshot();
            QElapsedTimer clock;
            clock.start();
            do {
                QFile snapshot(QString::fromStdU16String(path.u16string()) + ".results.json");
                if (snapshot.open(QIODevice::ReadOnly) && snapshot.readAll() == expected) return true;
                QCoreApplication::processEvents();
                QThread::msleep(8);
            } while (clock.elapsed() < 3000);
            return false;
        };
        if (!persisted(catalogPath, probes)) return fail("Proxy results were not saved before exit");
        if (failedAt <= 0 || failedAt > QDateTime::currentMSecsSinceEpoch() ||
            display->index(0, 0).data(lastCheck).toLongLong() <= 0)
            return fail("Missing successful or failed check timestamp");
        if (probes.testBlocked() || !probes.setTestBlocked(true)) return EXIT_FAILURE;
        probes.refresh();
        if (!waitForIdle(probes) || probes.blockFailedTests() || !probes.testBlocked() || probes.testPassed() != 1 ||
            !probes.testSummary().contains("2/2") || probes.testConcurrency() != 2)
            return fail("Refreshing unchanged proxies lost their test results");
        probes.testList(2, &book, sessions);
        if (!waitForIdle(probes) || uploads != 2 || removed != 2 || !probes.testSummary().contains("SHA-256") || probes.testPassed() != 1 ||
            !display->index(1, 0).data(role("testResult")).toString().startsWith("✗"))
            return fail("Opt-in test failed to respect the quota wait");
        probes.unblockAll();
        if (display->index(1, 0).data(lastCheck).toLongLong() != failedAt)
            return fail("Refresh, skip or unblock changed last check timestamp");
        if (probes.totalBlocked() || probes.verifiedCount() != 1 ||
            display->index(1, 0).data(role("quotaBlocked")).toBool()) return fail("Quota block not cleared");
        probes.removeDisplayed(1);
        if (!waitForIdle(probes) || probes.rowCount() != 1) return EXIT_FAILURE;
        QTcpServer stalled;
        if (!stalled.listen(QHostAddress::LocalHost)) return EXIT_FAILURE;
        probes.configure(QStringLiteral("http://127.0.0.1:%1").arg(stalled.serverPort()), 0, 5, 30, false, false);
        if (!waitForIdle(probes) || probes.rowCount() != 2) return EXIT_FAILURE;
        const auto stopAfterPass = QObject::connect(&probes, &mb2::desktop::ProxyController::testProgress, &probes, [&] {
            if (probes.testPassed()) probes.cancelTest();
        });
        probes.testList(2, &book, sessions);
        if (!probes.testing() || !probes.canExport()) return fail("Full export disabled during a test");
        probes.exportAll(QUrl::fromLocalFile(directory.filePath("running.txt")));
        if (!waitForIdle(probes) || !QFileInfo::exists(directory.filePath("running.txt")) ||
            probes.testPassed() != 1 || probes.blockedCount() || probes.verifiedCount() != 1 ||
            !probes.testSummary().contains("1/2") || uploads != 3 || removed != 3) return fail("Cancellation lost completed probes or penalized a pending route");
        QObject::disconnect(stopAfterPass);
        file.setFileName(directory.filePath("partial.txt"));
        probes.exportWorking(QUrl::fromLocalFile(file.fileName()));
        if (!waitForIdle(probes) || !file.open(QIODevice::ReadOnly) || file.readAll().trimmed() != first.toUtf8())
            return fail("Could not export partial results");
        const auto interrupted = catalogPath.parent_path() / "interrupted.sqlite";
        {
            Controller run(interrupted);
            TransferController queue{catalogPath.parent_path() / "parallel.sqlite"};
            if (!waitForIdle(run) || !waitForIdle(queue)) return EXIT_FAILURE;
            run.configure(first + QStringLiteral("\nhttp://127.0.0.1:%1").arg(stalled.serverPort()), 0, 15, 300, true, false);
            if (!waitForIdle(run)) return EXIT_FAILURE;
            bool dispatched = false;
            QObject::connect(&run, &Controller::testProgress, &run, [&] {
                if (!dispatched && run.testPassed() && run.testing()) {
                    dispatched = AccountTest::dispatchDuringProbe(queue, run);
                    run.requestShutdown();
                }
            });
            run.testList(2, &book, sessions);
            if (!waitForIdle(run) || !waitForIdle(queue) || !dispatched || run.testPassed() != 1 ||
                run.blockedCount() || removed != 4) return fail("Parallel routing or test shutdown failed");
        }
        {
            Controller savedRun(interrupted);
            if (!waitForIdle(savedRun) || savedRun.testing() || savedRun.testPassed() != 1 ||
                !savedRun.testSummary().contains("1/2") || savedRun.blockedCount() || uploads != 4)
                return fail("Shutdown lost partial test results or resumed probes");
            if (!persisted(interrupted, savedRun)) return fail("Opening the proxy list consumed its saved results");
            auto* previous = savedRun.displayList();
            if (previous->index(0, 0).data(lastCheck).toLongLong() <= 0 ||
                previous->index(1, 0).data(lastCheck).toLongLong() != 0)
                return fail("Last check timestamp lost on restart or assigned to cancelled probe");
        }
        stalled.close();
        if (!probes.setBlockFailedTests(true)) return EXIT_FAILURE;
        probes.testList(2, &book, sessions);
        if (!waitForIdle(probes) || probes.testPassed() != 1 || probes.blockedCount() != 1 || uploads != 5 || removed != 5) return EXIT_FAILURE;
        if (!probes.setTestBlocked(false)) return fail("Cannot disable bulk retests");
        const auto untouched = probes.index(1).data(lastCheck);
        const auto routes = probes.beginRoutedDownload();
        if (!routes) return fail("Missing route for individual retest");
        const auto good = routes->front().statistics;
        if (!good->probe(mb2::smartproxy::RouteOutcome::proxyUnavailable, {}, mb2::smartproxy::RoutePolicy::Clock::now(),
                         std::chrono::seconds{60}, good->sample().blockedUntil, true)) return fail("Cannot suspend fixture");
        probes.endRoutedDownload();
        if (probes.totalBlocked() != 2) return fail("Missing suspended fixtures");
        int dispatched = 0;
        QObject::connect(&probes, &Controller::testEvent, &probes, [&](const ProxyTestTrace& trace) {
            if (trace.state == ProxyTestTrace::State::started) ++dispatched;
        });
        probes.testProxy(first, &book, sessions);
        if (!waitForIdle(probes) || dispatched != 1 || uploads != 6 || removed != 6 ||
            probes.totalBlocked() != 1 || probes.verifiedCount() != 1 || probes.testPassed() != 1 ||
            probes.index(1).data(lastCheck) != untouched || !good->sample().verified ||
            probes.testBlocked() || probes.testConcurrency() != 2)
            return fail("Individual test did not recover just the chosen blocked route");
        }
        using namespace mb2::desktop;
        if (QFileInfo::exists(QString::fromStdU16String(catalogPath.u16string()) + ".probe"))
            return fail("Temporary test link persisted");
        const auto saved = ProxyTestFile::parse("https://mega.nz/file/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        const auto legacyLink = ProxyTestFile::parse("https://mega.app/#!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
        if (!saved || saved->handle != "ABCDEFGH" || !legacyLink || saved->digest != legacyLink->digest ||
            ProxyTestFile::parse("https://fake.example/file/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))
            return fail("SmartProxy file link validation failed");
        const auto ports = qgetenv("MB2_NEGATIVE_PROBES").split(',');
        using Outcome = mb2::smartproxy::RouteOutcome;
        const Outcome expected[] = {Outcome::originIntegrityFailed, Outcome::originIntegrityFailed,
            Outcome::originRequestFailed, Outcome::originRequestFailed, Outcome::proxyUnavailable,
            Outcome::originRateLimited, Outcome::originQuotaExceeded, Outcome::originRequestFailed};
        if (ports.size() != std::ssize(expected)) return EXIT_FAILURE;
        for (int i = 0; i < ports.size(); ++i) {
            const auto proxy = mb2::smartproxy::ProxyEndpoint::parse("http://127.0.0.1:" + ports[i].toStdString());
            QString reason;
            if (!proxy || probeMega(*proxy, {}, {}, 5, {}, reason, &*saved) != expected[i] || reason.isEmpty()) {
                std::cerr << "SmartProxy case " << i << " " << reason.toStdString() << std::endl;
                return EXIT_FAILURE;
            }
        }
        {
            int uploads = 0, removed = 0;
            AccountController account;
            AccountTest::setExample(account, true, 3);
            AccountTest::proxyFixture(account, uploads, removed);
            Controller errors(QFileInfo(directory.filePath("rejected.sqlite3")).filesystemFilePath());
            DiagnosticLog log;
            log.observeProxyTests(errors);
            QStringList list;
            for (const auto& port : qgetenv("MB2_REJECTED_PROBES").split(','))
                list.append("http://127.0.0.1:" + QString::fromLatin1(port));
            if (!waitForIdle(errors)) return EXIT_FAILURE;
            errors.configure(list.join('\n'), 0, 15, 300, true, false);
            if (!waitForIdle(errors) || errors.rowCount() != list.size()) return fail("Rejected routes not loaded");
            errors.testList(4, nullptr, {QVariant::fromValue(static_cast<QObject*>(&account))});
            if (!waitForIdle(errors) || !log.recording() || errors.testPassed() || uploads != 1 || removed != 1)
                return fail("Rejected route passed or diagnostics disabled");
            if (errors.blockedCount() != list.size() || errors.verifiedCount())
                return fail("Failed test did not block every rejected proxy");
            errors.resetRanking();
            if (errors.blockedCount() != list.size()) return fail("Ranking reset cleared permanent blocks");
            if (errors.totalBlocked() != list.size() ||
                !errors.index(0).data(errors.roleNames().key("permanentBlock")).toBool())
                return fail("Permanent block counter or badge missing");
            auto* rankedErrors = errors.displayList();
            const auto oneAddress = rankedErrors->index(0, 0).data(errors.roleNames().key("proxyAddress")).toString();
            errors.unblockDisplayed(1, oneAddress);
            if (errors.totalBlocked() != list.size()) return fail("Stale row unblocked another proxy");
            errors.unblockDisplayed(0, oneAddress);
            if (errors.totalBlocked() != list.size() - 1 || errors.verifiedCount())
                return fail("Individual unblock changed other proxies or verified the route");
            errors.unblockAll();
            if (errors.totalBlocked() || errors.verifiedCount() || errors.blockedCount() ||
                errors.index(0).data(errors.roleNames().key("permanentBlock")).toBool())
                return fail("Unblocking proxies incorrectly verified them or retained a block");
            log.setRecording(false);
            QString lines;
            for (int i = 0; i < log.rowCount(); ++i) lines += log.index(i, 0).data().toString() + "\n";
            for (int status : {400, 403, 407, 418, 429, 502, 503, 504, 509}) {
                if (!lines.contains(QStringLiteral("API CONNECT=%1 HTTP=0 curl=").arg(status)))
                    return fail("Missing CONNECT code or incorrectly reported as an origin response");
            }
            if (!lines.contains("GET CONNECT=400 HTTP=0 curl=") || lines.contains("127.0.0.1") ||
                lines.contains("ABCDEFGH") || lines.contains("ticket")) return fail("Storage refusal or log privacy");
            std::cout << lines.toStdString();
        }
        Controller reopened(catalogPath);
        if (!waitForIdle(reopened) || reopened.blockedCount() != 1 || reopened.verifiedCount() != 1 || !reopened.canExport())
            return fail("Previous session lost its verified proxy");
        QFile prior(directory.filePath("previous.txt"));
        reopened.exportWorking(QUrl::fromLocalFile(prior.fileName()));
        if (!waitForIdle(reopened) || !prior.open(QIODevice::ReadOnly) ||
            prior.readAll().trimmed() != ("http://127.0.0.1:" + application.arguments().at(2)).toUtf8())
            return fail("Could not export a previous session's verified proxy");
        auto* ranked = reopened.displayList();
        const auto failedRow = ranked->index(1, 0);
        const auto endpoint = failedRow.data(reopened.roleNames().key("proxyAddress")).toString();
        if (failedRow.data(reopened.roleNames().key("routeRank")).toInt() != 2 ||
            !failedRow.data(reopened.roleNames().key("testResult")).toString().startsWith("✗"))
            return fail("Reopened test failure lost its red thumb or failure label");
        reopened.removeDisplayed(1);
        if (!waitForIdle(reopened) || reopened.blockedCount() || reopened.rowCount() != 1)
            return fail("Removing proxy kept permanent block");
        reopened.configure(endpoint, 0, 15, 300, true, false);
        if (!waitForIdle(reopened) || reopened.blockedCount() || reopened.rowCount() != 2)
            return fail("Re-added route inherited old test block");
        return EXIT_SUCCESS;
    }
    if (argc == 2 && application.arguments().at(1) == "--stress-cuts") {
        QTemporaryDir profile;
        if (!profile.isValid()) return EXIT_FAILURE;
        for (unsigned seed = 1; seed <= 64; ++seed) {
            if (!verifyCutSchedule(seed)) {
                std::cerr << "Cut schedule failed at seed " << seed << std::endl;
                return EXIT_FAILURE;
            }
        }
        return EXIT_SUCCESS;
    }
    if (argc == 3 && (application.arguments().at(1) == "--interrupt-publish" ||
                      application.arguments().at(1) == "--interrupt-handoff")) {
        using namespace mb2::mega_service;
        namespace cleanup = mb2::desktop::cleanup;
        const auto input = std::filesystem::path(application.arguments().at(2).toStdU16String());
        auto plan = prepareUploadParts(inspectUploads({input}), 4 * 1048576 + 1, 0, {}, {});
        cleanup::Ready callback;
        if (application.arguments().at(1) == "--interrupt-publish")
            callback = [](size_t, const UploadItem&) { std::_Exit(42); };
        auto pending = cleanup::prepare(plan, true, false, false, {}, {}, {}, callback);
        if (pending) std::_Exit(42);
        return EXIT_FAILURE;
    }
    if (argc == 3 && application.arguments().at(1) == "--interrupt-cut") {
        using namespace mb2::mega_service;
        namespace cleanup = mb2::desktop::cleanup;
        const auto input = std::filesystem::path(application.arguments().at(2).toStdU16String());
        auto plan = prepareUploadParts(inspectUploads({input}), 4 * 1048576 + 1, 0, {}, {});
        (void)cleanup::prepare(plan, true, false, false, {},
            [](const UploadItem&, cleanup::Phase phase, double fraction) {
                if (phase == cleanup::Phase::cutting && fraction > 0 && fraction < 1)
                    std::_Exit(42); // Skip all guards, including the normal checkpoint.
            });
        return EXIT_FAILURE;
    }
    if (argc == 7 && application.arguments().at(1) == "--stream") {
        using namespace mb2::desktop;
        auto args = application.arguments();
        if (QUrl(args[2]).host() != "127.0.0.1") return EXIT_FAILURE;
        QTemporaryDir tmp;
        if (!tmp.isValid()) return EXIT_FAILURE;
        ProxyController proxies{std::filesystem::path{tmp.path().toStdU16String()} / "routes.sqlite"};
        DiagnosticLog log;
        log.setRecording(true);
        Streaming player(proxies,log,true);
        const auto lifetime = std::make_shared<int>(0);
        auto fake = std::make_shared<std::string>("synthetic_test-SID");
        mb2::mega_service::PublicLinkGrant auth{1,true,{},std::shared_ptr<char>(fake,fake->data()),lifetime};
        const auto body = [&](bool dl) {
            return mb2::megacrypter::detail::requestBody("https://mc.example.org/!abcdefghijklmnop!12345678",dl,"expiry",&auth);
        };
        if (!body(true).isEmpty()) return fail("SID sent without consent");
        const auto permitted = [] (const char* host) {
            return mb2::megacrypter::sidAllowed(std::string(host) + "/!abcdefghijklmnop!12345678");
        };
        if (permitted("https://mc.example.org") || player.validDomain("*.example.org") ||
            player.validDomain("mc.example.org:443") || player.validDomain("mega.nz") ||
            player.validDomain("user@mc.example.org") || player.validDomain("127.0.0.1") ||
            !player.permit("mc.example.org", true) || !player.permit("another.example.org", true) ||
            QJsonDocument::fromJson(body(true)).object().value("sid").toString() != "synthetic_test-SID" ||
            body(false).contains("synthetic_test-SID") ||
            !permitted("https://MC.example.org") || permitted("http://mc.example.org") ||
            permitted("https://mc.example.org:8443") || permitted("https://mc.example.org.evil.net") ||
            permitted("https://sub.mc.example.org") || permitted("https://mc.example.org@evil.net") ||
            !player.permit("mc.example.org", false) || permitted("https://mc.example.org") ||
            !permitted("https://another.example.org") || !player.permit("another.example.org", false))
            return fail("MegaCrypter session permissions did not isolate exact HTTPS origins");
        if (!body(true).isEmpty()) return fail("Revoked domain retained SID access");
        auth.folder = false;
        if (!player.permit("mc.example.org", true) || !body(true).isEmpty() || !player.permit("mc.example.org", false))
            return fail("A file login was accepted as an SID");
        player.start("https://mega.nz/file/abcdefgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",8181,false,64,"missing",nullptr);
        if (player.active() || player.message().isEmpty()) return fail("Missing streaming account fell back to anonymous");
        player.stop();
        const auto until = [](auto condition) {
            QElapsedTimer clock;
            clock.start();
            while (!condition() && clock.elapsed() < 8000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                QThread::msleep(3);
            }
            return condition();
        };
        if (args[6].toInt()) {
            using namespace mb2;
            auto ep = smartproxy::ProxyEndpoint::parse("http://127.0.0.1:" + args[6].toStdString());
            if (!ep) return 8;
            const std::string secret = "local-test";
            const auto testProxy = std::make_shared<mega_service::AccountProxy>(
                mega_service::AccountProxy{*ep, "demo", platform::Secret(std::as_bytes(std::span(secret)))});
            using namespace mb2::mega_service::detail;
            for (unsigned mask = 0; mask <= 31; ++mask) {
                publishProxy(testProxy,mask);
                for (auto category : {Traffic::download,Traffic::upload,Traffic::doctor,Traffic::streaming,Traffic::misc}) {
                    TrafficScope scope(category);
                    if (bool(dataProxy()) != bool(mask & static_cast<unsigned>(category))) return 10;
                }
                if (dataTraffic != Traffic::download) return 11;
            }
            publishProxy(testProxy,4);
            {
                TrafficScope oldRequest(Traffic::streaming);
                publishProxy({},0);
                if (dataProxy() != testProxy) return 12;
            }
            if (proxyFor(Traffic::streaming)) return 13;
            publishProxy(testProxy,4);
        }
        const auto ports = args[4].split(',');
        bool routed = ports.front().toInt() > 0;
        if (routed) {
            if (!until([&] { return !proxies.busy(); }) || !proxies.setDirectFirst(false)) return 2;
            QStringList local;
            for (const auto& port : ports) {
                if (port.toInt() < 1024 || port.toInt() > 65535) return 2;
                local.append(QStringLiteral("127.0.0.1:%1").arg(port.toInt()));
            }
            proxies.configure(local.join('\n'),0,3,60,false,true);
            if (!until([&] { return !proxies.busy(); }) || !proxies.routingAvailable()) return 3;
        }
        player.start("Title 1 x 01.mkv [857.19 MB] " + args[2] + "/!plainabcdefghijklmnop!abcd1234, "
                     "https://example.org/about " + args[2] + "/!otherabcdefghijklmnop!abcd1234\nSecond part: (" + args[2] + "/!secondabcdefghijklmnop!abcd1234).",
                     args[3].toInt(),routed,64);
        if (!until([&] { return !player.url().isEmpty(); })) return 4;
        auto videos = player.videos();
        if (videos.size() != 2 || videos[0].toMap().value("name").toString() != "film.mkv" ||
            videos[1].toMap().value("name").toString() != "other.mp4") return 14;
        int notices = 0;
        QObject::connect(&AppClipboard::instance(),&AppClipboard::copied,&player,[&] { ++notices; });
        player.copy(1);
        auto other = videos[1].toMap().value("url").toString();
        if (notices != 1 || QGuiApplication::clipboard()->text() != other) return 15;
        QFile file(args[5]);
        if (!file.open(QIODevice::WriteOnly)) return 5;
        file.write(player.url().toUtf8() + "\n" + other.toUtf8());
        file.close();
        if (!until([&] { return !file.exists(); })) return 6;
        player.stop();
        if (ports.size() > 1) {
            log.search("SmartProxy exit quota");
            // DiagnosticLog publishes pending lines on a 160 ms timer.
            if (!until([&] { return log.rowCount() > 0; }))
                return fail("Streaming quota switch missing from diagnostics");
        }
        return player.url().isEmpty() && !player.active() ? 0 : 7;
    }
    if (argc == 5 && application.arguments().at(1) == "--local-recovery")
        return mb2::desktop::AccountTest::localRecovery(application.arguments().at(2), application.arguments().at(3),
                                                        application.arguments().at(4)) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 6 && application.arguments().at(1) == "--wait-links")
        return mb2::desktop::AccountTest::waitLoopback(application.arguments().at(2), application.arguments().at(3),
                                                       application.arguments().at(4).toInt(), application.arguments().at(5).toInt())
            ? EXIT_SUCCESS : fail("Deferred MegaCrypter batch did not recover");
#ifdef Q_OS_WIN
    // The offscreen Qt platform does not discover Windows fallback fonts.
    if (QGuiApplication::platformName() == "offscreen") {
        const auto tamil = QFileInfo(application.arguments().at(1)).absoluteDir().filePath("assets/CoronaPokerSans-Tamil.ttf");
        if (QFontDatabase::addApplicationFont(tamil) < 0) return fail("Cannot load Tamil typeface");
        const QDir fonts(qEnvironmentVariable("SystemRoot") + "/Fonts");
        for (const auto* name : {"segoeui.ttf", "msyh.ttc", "msgothic.ttc", "Nirmala.ttc"})
            QFontDatabase::addApplicationFont(fonts.filePath(QString::fromLatin1(name)));
    }
#endif
    QCoreApplication::setApplicationVersion(QStringLiteral(MB2_APPLICATION_VERSION));
    const auto nativeQueue = application.arguments().size() == 3 &&
                             application.arguments().at(2) == QStringLiteral("--native-queue");
    const auto spanish = application.arguments().size() == 4 &&
                         application.arguments().at(2) == QStringLiteral("--spanish");
    const bool testLargeFile = argc == 3 && application.arguments().at(2) == QStringLiteral("--large-file");
    if (application.arguments().size() != 2 && !nativeQueue && !spanish && !testLargeFile) {
        return fail("Pass Main.qml from the desktop sources");
    }
    QTranslator translator;
    if (spanish) {
        QLocale::setDefault(QLocale{QStringLiteral("es_ES")});
        if (!translator.load(application.arguments().at(3)) || !application.installTranslator(&translator)) {
            return fail("Could not load the Spanish translation");
        }
    }
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    const QTemporaryDir directory;
    if (!directory.isValid()) {
        return fail("Could not create the desktop fixture directory");
    }
#ifdef Q_OS_WIN
    mb2::platform::useWindowsProfile(std::filesystem::path{directory.path().toStdU16String()});
    if (!nativeQueue && !spanish) {
        const auto fixture = QFileInfo(application.arguments().at(1)).absoluteDir().filePath("../../tests/desktop/beta27.json");
        if (!mb2::desktop::compatibility::loadBeta27(fixture)) return EXIT_FAILURE;
    }
#endif
    {
        using Instance = mb2::desktop::DesktopInstance;
        Instance primary{directory.path()}, duplicate{directory.path()};
        QEventLoop loop;
        bool activated = false;
        QObject::connect(&primary, &Instance::activate, &loop, [&] { activated = true; loop.quit(); });
        if (primary.start() != Instance::Result::primary || duplicate.start() != Instance::Result::activated)
            return fail("The profile did not enforce a single instance");
        QTimer::singleShot(2000, &loop, &QEventLoop::quit);
        if (!activated) loop.exec();
        if (!activated) return fail("The duplicate did not notify the first instance");
        const auto version = QCoreApplication::applicationVersion();
        QCoreApplication::setApplicationVersion("incompatible-preview");
        Instance newer{directory.path()};
        const auto mismatch = newer.start();
        QCoreApplication::setApplicationVersion(version);
        if (mismatch != Instance::Result::differentVersion || !QFile::remove(directory.filePath("desktop.version")))
            return fail("A different version silently activated the previous one");
        Instance legacy{directory.path()};
        if (legacy.start() != Instance::Result::differentVersion)
            return fail("A legacy instance without a version was not identified");
    }
    if (!mb2::desktop::AccountTest::historyOwners()) return fail("History owner depends on session order");
    if (!verifyWorkCancellation()) return fail("Pending cancellation lost after overlapping work");
    if (!measureHistory()) return fail("History insertion order");
    if (!verifyMixedHistory()) return fail("Mixed history invariants failed");
    if (!verifyBackdatedHistory()) return fail("Backdated history changed during paging");
    if (!verifyFileHistory() || !verifyFileHistory(std::chrono::hours{1}))
        return fail("File history or diagnostic privacy failed");
    if (testLargeFile && QStorageInfo(directory.path()).bytesAvailable() < 14LL * 1024 * 1024 * 1024)
        return fail("The large file test requires 14 GiB of free temporary space");
    if (!verifyFileTools(directory, testLargeFile)) return fail("Local split/merge, conflict or integrity check failed");
    if (testLargeFile) return EXIT_SUCCESS;
    const auto database = std::filesystem::path{directory.filePath(QStringLiteral("history.sqlite3")).toStdU16String()};
    const auto proxyDatabase = std::filesystem::path{directory.filePath(QStringLiteral("proxies.sqlite3")).toStdU16String()};
    const auto settingsFile = directory.filePath(QStringLiteral("preferences.ini"));
    const auto existing = directory.filePath(QStringLiteral("fixture.bin"));
    QFile file{existing};
    if (!file.open(QIODevice::WriteOnly) || file.write("fixture") != 7) {
        return fail("Could not create the collision fixture");
    }
    file.close();
    if (qEnvironmentVariableIsSet("MB2_TEST_PUBLIC_FOLDER")) {
        using namespace mb2::desktop;
        DesktopPreferences runtime{settingsFile};
        const bool pair = qEnvironmentVariable("MB2_TEST_FOLDER_RECONNECT") == QStringLiteral("1");
        if (pair) {
            runtime.setParallelDownloads(1);
            runtime.setDownloadLimit(2048);
            runtime.setKeepCrypterParts(false);
        }
        std::unique_ptr<ProxyController> relay;
        TransferController transfers{database};
        transfers.setPreferences(runtime);
        PublicFolderController browser;
        browser.setTransferController(transfers);
        browser.open(qEnvironmentVariable("MB2_TEST_PUBLIC_FOLDER"));
        if (!waitForIdle(transfers) || !waitForIdle(browser, &PublicFolderController::stateChanged)
            || browser.fileCount() == 0) return fail("Live folder listing failed");
        std::cout << "SDK share files: " << browser.fileCount() << '\n';
        transfers.suspendAll(true);
        const auto complete = qEnvironmentVariable("MB2_TEST_FOLDER_COMPLETE");
        if (!complete.isEmpty()) {
            const bool stall = complete == "stall";
            const bool failover = complete == "failover";
            const bool routes = complete == "routes" || failover;
            if (pair || (!stall && !routes && complete != "1" && complete != "idle")) return fail("Choose one live folder test");
            if (stall || routes) {
                const auto port = qEnvironmentVariableIntValue("MB2_TEST_STALL_PORT");
                if (port < 1024 || port > 65535) return fail("Missing loopback stall fixture");
                relay = std::make_unique<ProxyController>(database.parent_path() / "stall.sqlite3");
                if (!waitForIdle(*relay) || !relay->setDirectFirst(false)) return fail("Cannot enable loopback route");
                auto sources = QStringLiteral("127.0.0.1:%1").arg(port);
                if (routes) {
                    const auto other = qEnvironmentVariableIntValue("MB2_TEST_SECOND_PORT");
                    if (other < 1024 || other > 65535 || other == port) return fail("Missing second loopback route");
                    sources += QStringLiteral("\n127.0.0.1:%1").arg(other);
                }
                runtime.diagnostics()->setRecording(true);
                relay->configure(sources, 0, 5, 30, false, true);
                if (!waitForIdle(*relay) || relay->directFirst() || relay->rowCount() != (routes ? 2 : 1) ||
                    !relay->routingAvailable()) return fail("Missing loopback data route");
                transfers.setProxyController(*relay);
                runtime.setRecoverDownloads(true);
                runtime.setDownloadIdleMinutes(1);
            }
            QList<qint64> expected;
            const auto selection = FolderTest::boundedSelection(
                browser, qEnvironmentVariable("MB2_TEST_PUBLIC_FOLDER"), expected, stall || routes);
            browser.close();
            const auto destination = directory.filePath(QStringLiteral("sdk-auto"));
            if (selection.isEmpty() || !QDir().mkpath(destination)) return fail("No bounded test folder");
            runtime.setParallelDownloads(2);
            runtime.setDownloadLimit(failover ? 0 : 2048);
            runtime.setKeepCrypterParts(false);
            browser.addFiles({selection}, QUrl::fromLocalFile(destination), stall || routes);
            if (!waitForIdle(browser, &PublicFolderController::stateChanged) || !waitForIdle(transfers) ||
                !AccountTest::verifyLiveCompletion(transfers, runtime, destination, expected, complete))
                return fail("Automatic folder or reconnected download did not complete");
            if (routes) {
                if (!waitForIdle(*relay)) return fail("Loopback catalog still busy");
                auto* log = runtime.diagnostics();
                log->setRecording(false);
                bool blocked = false;
                for (int i = 0; i < log->rowCount(); ++i) {
                    const auto line = log->data(log->index(i, 0)).toString();
                    if (!line.contains(" proxy=")) continue;
                    if (line.contains("proxy blocked=") && line.contains(" offset=")) blocked = true;
                    std::cout << "SDK route " << line.mid(line.indexOf("slot=")).toStdString() << std::endl;
                }
                if (relay->verifiedCount() != (failover ? 1 : 2) || blocked != failover)
                    return fail("Unexpected route health after download");
            }
            if (complete == "idle") {
                // Let the pool expire its workers before the controller is destroyed.
                // Windows must still be able to start and join a new native thread.
                QEventLoop idle;
                QTimer::singleShot(3500, &idle, &QEventLoop::quit);
                idle.exec();
                std::thread([] {}).join();
                std::cout << "SDK idle teardown completed" << std::endl;
            }
            transfers.dismissFinished();
            return waitForIdle(transfers) ? EXIT_SUCCESS : EXIT_FAILURE;
        }
        const int files = pair ? 2 : 1;
        if (!FolderTest::selectFirst(browser, files, pair ? 96 * 1024 * 1024 : 0) ||
            !browser.queue(QUrl::fromLocalFile(directory.path()), false) ||
            !waitForIdle(transfers) || transfers.queuedCount() != files)
            return fail("Live selection failed");
        if (pair) {
            const bool recovered = AccountTest::liveFolderReconnect(transfers, runtime);
            if (!waitForIdle(transfers) || transfers.history()->rowCount() != 2 ||
                displayStatus(transfers, 0) != QStringLiteral("Cancelled") ||
                displayStatus(transfers, 1) != QStringLiteral("Cancelled"))
                return fail("Live cancellation failed");
            transfers.dismissFinished();
            if (!waitForIdle(transfers) || !recovered) return fail("Live reconnect failed");
            return EXIT_SUCCESS;
        }
        bool received = false;
        const auto progress = transfers.roleNames().key("transferProgress");
        QObject::connect(&transfers, &QAbstractItemModel::dataChanged, &transfers, [&](const QModelIndex& idx) {
            if (!received && transfers.data(idx, progress).toDouble() > 0) {
                received = true;
                transfers.cancel(0);
            }
        });
        QTimer::singleShot(15000, &transfers, [&] { transfers.cancel(0); });
        transfers.suspendAll(false);
        if (!waitForIdle(transfers) || !received || transfers.history()->rowCount() != 1 ||
            (displayStatus(transfers, 0) != QStringLiteral("Cancelled") && displayStatus(transfers, 0) != QStringLiteral("Complete")))
            return fail("Live SDK transfer did not receive data or finish cleanly");
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            transfers.copyOriginal(0);
            if (!waitForIdle(transfers) || QGuiApplication::clipboard()->text() != qEnvironmentVariable("MB2_TEST_PUBLIC_FOLDER"))
                return fail("Live original link mismatch");
        }
        std::cout << "Queue received data and retained the outcome: " << displayStatus(transfers, 0).toStdString() << '\n';
        transfers.dismissFinished();
        return waitForIdle(transfers) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (nativeQueue) {
        {
            mb2::desktop::TransferController model{std::filesystem::path{directory.filePath("lookup.sqlite").toStdU16String()}};
            if (!waitForIdle(model) || !mb2::desktop::AccountTest::historyLookup(model))
                return fail("History resolved a different upload after a queue change");
        }
        if (!verifyWatchedQueue()) return fail("Watched TXT import or restart failed");
        if (!verifyVideoMetadata(directory)) return fail("Local video metadata failed");
        if (!verifyUploadJournal(directory)) return fail("Upload journal round trip or protection failed");
        if (!verifyUploadRestart(directory)) return fail("Interrupted upload restoration failed");
        if (!verifyUploadPreviews()) return fail("Upload preview generation failed");
        if (!verifyImportUploads()) return fail("Cloud import validation or allocation failed");
        if (!verifySplitRollback()) return fail("Rejected split changed the wrong files");
        if (!verifySplitChecksums()) return fail("SHA-1 generation or upload assignment failed");
        if (!verifyVideoUploads()) return fail("Video TXT preparation or allocation failed");
        if (!verifyActiveReset()) return fail("Active upload reset or cancellation race failed");
        if (!verifyActiveUploadSpace()) return fail("Active uploads reused the stale cached quota");
        if (!verifyReviewedUpload()) return fail("Reviewed files did not reach the manual and automatic queues");
        if (!verifyAutoAllocation()) return fail("Automatic allocation with cached accounts failed");
        if (!verifyAllocationChanges()) return fail("Automatic allocation lost a batch after a candidate changed");
        if (!verifySameAccountUploads(directory)) return fail("Same-account upload isolation failed");
        if (!verifyConcurrentUploads(directory)) return fail("Concurrent upload scheduling or recovery failed");
        mb2::desktop::MailInbox box;
        if (!mb2::desktop::AccountTest::inbox(box)) return fail("Mailbox paging, session isolation or plain text failed");
        std::cout << "Mailbox: offline messages, paging, HTML fallback, invalid ID, throttling and expired token passed\n";
        if (!verifyPrivateQueue(directory)) return fail("Private download queue failed");
        if (!verifyDoctor()) return fail("MegaDoctor offline import or lookup failed");
        if (!verifyAccountChecks()) return fail("Account refresh and reporting failed");
        if (!verifyAccountLinks()) return fail("Account link batches failed");
        if (!verifyAccountBackup()) return fail("Encrypted account export and recovery failed");
        if (!verifyPasswordUpdates()) return fail("Local password update did not preserve the account book");
        if (!verifyAccountReimport()) return fail("Removed accounts did not survive reimport and restart");
        if (!verifySavedAccounts(directory)) return fail("Account credential round trip or removal failed");
        const auto result = verifyDurableQueue(directory, std::filesystem::path{existing.toStdU16String()});
        if (result != EXIT_SUCCESS) {
            return result;
        }
        if (!verifyCancelledHistoryFailure()) return fail("Cancelled download survived a history write error");
        if (!verifyLargeDownloadHistory()) return fail("Download history startup exceeded its page or lost a retry");
        if (!verifyPagedHistory()) return fail("Paged history lost results, links or retries");
        try {
            return verifyTransferSchedule(directory);
        } catch (const std::exception&) {
            return fail("Could not verify the durable queue schedule");
        }
    }

    {
        mb2::desktop::TransferController controller{database};
        mb2::desktop::AccountController account;
        mb2::desktop::ProxyController proxies{proxyDatabase};
        mb2::desktop::FileTools fileTools;
        controller.observeFileTools(fileTools);
        mb2::desktop::AccountBook accountBook{account,
            directory.filePath(QStringLiteral("accounts.ids"))};
        mb2::desktop::PublicFolderController publicFolder;
        publicFolder.setTransferController(controller);
        accountBook.setTransferController(controller);
        mb2::desktop::DesktopPreferences preferences{settingsFile};
        controller.setPreferences(preferences);
        account.setPreferences(preferences);
        QObject::connect(&account, &mb2::desktop::AccountController::linksInvalidated,
                         &controller, &mb2::desktop::TransferController::invalidateUploadLinks);
        QObject::connect(&account, &mb2::desktop::AccountController::uploadEnded,
                         &controller, &mb2::desktop::TransferController::recordUpload);
        QList<QQmlError> warnings;
        QQmlApplicationEngine engine;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                         [&warnings](const QList<QQmlError>& entries) { warnings.append(entries); });
        engine.setInitialProperties({{QStringLiteral("streaming"),spanish ? QVariant(QVariantMap{
                        {"effectiveMask",1},{"profiles",QStringList{"test"}},{"selected",0},{"mask",0},{"all",false},
                        {"port",8181},{"capacity",64},{"buffered",0},{"active",false},{"url",""},{"message",""}}) : QVariant::fromValue(static_cast<QObject*>(nullptr))},
                                     {QStringLiteral("transferController"), QVariant::fromValue(&controller)},
                                     {QStringLiteral("accountController"), QVariant::fromValue(&account)},
                                     {QStringLiteral("accountBook"), QVariant::fromValue(&accountBook)},
                                     {QStringLiteral("fileTools"), QVariant::fromValue(&fileTools)},
                                     {QStringLiteral("proxyController"), QVariant::fromValue(&proxies)},
                                     {QStringLiteral("publicFolderController"), QVariant::fromValue(&publicFolder)},
                                     {QStringLiteral("preferences"), QVariant::fromValue(&preferences)}});
        engine.load(QUrl::fromLocalFile(application.arguments().at(1)));
        if (engine.rootObjects().size() != 1) {
            return fail("The desktop did not load the Qt Quick main window");
        }
        auto* const window = engine.rootObjects().constFirst();
        auto* const linkField = window->findChild<QObject*>(QStringLiteral("publicFileLink"));
        if (!spanish && linkField) {
            if (preferences.exitAfterTransfers() || !waitForIdle(controller)) return fail("Automatic exit must be opt-in");
            auto* notice = window->findChild<QQuickItem*>("copyNotice");
            if (!notice || !preferences.copyNotifications() || !preferences.transferNotifications())
                return fail("Missing notification defaults");
            {
                using namespace mb2::desktop;
                using namespace mb2::mega_service;
                const MegaAccountSession::Storage quota{{AccountStatus::success}, 42, 700, 300, 1000};
                const DriveSnapshot drive{1, 42, {{{111, RemoteNodeKind::file, "test.zip", 700}, 1, {}}}};
                const auto cached = cache::Location::temporary(quota, drive, {});
                auto* child = static_cast<AccountController*>(account.createSession());
                AccountTest::cachedLogin(*child, 2, cached, cached);
                AccountTest::uploadLookup(*child);
                const auto menu = window->findChild<QObject*>("uploadResultActions");
                const auto copy = window->findChild<QObject*>("copyUploadedItem");
                const auto publish = window->findChild<QObject*>("publishUpload");
                const auto missing = window->findChild<QObject*>("uploadUnavailable");
                if (!cached.valid() || !menu || !copy || !publish || !missing) return fail("Missing upload link actions");
                window->setProperty("sessions", QVariantList{QVariant::fromValue(&account), QVariant::fromValue(child)});
                const auto retrieve = [&](quint64 node) {
                    const QVariantMap target{{"key", QString::fromLatin1(LinkAccount::key(42))},
                        {"id", "previous-session"}, {"node", QString::fromStdString(MegaAccountSession::encodeNodeHandle(node))}};
                    menu->setProperty("target", target);
                    if (!QMetaObject::invokeMethod(copy, "triggered")) return false;
                    QElapsedTimer elapsed;
                    elapsed.start();
                    while (elapsed.elapsed() < 2000 && !publish->property("visible").toBool() &&
                           QGuiApplication::clipboard()->text() == "unchanged") {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    return !missing->property("visible").toBool() && window->property("page").toInt() == 0 &&
                        window->property("selectedAccount").toInt() == 0;
                };
                QGuiApplication::clipboard()->setText("unchanged");
                if (!retrieve(111) || !child->signedIn() || notice->property("text").toString() != "Public link copied." ||
                    QGuiApplication::clipboard()->text() != "https://example.test/fixture-only")
                    return fail("Copying a saved upload did not log in and copy in place");
                auto* activity = window->findChild<QObject*>("foregroundWork");
                auto* bar = window->findChild<QQuickItem*>("foregroundProgress");
                auto* cancel = window->findChild<QObject*>("cancelForegroundWork");
                if (!activity || !bar || !cancel || activity->property("visible").toBool())
                    return fail("Fast history copy flashed progress");
                const auto pump = [](int ms) {
                    QEventLoop loop;
                    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
                    loop.exec();
                };
                QGuiApplication::clipboard()->setText("unchanged");
                // Stop only a login that this copy initiated. A login already in
                // progress belongs to its original caller and must survive.
                for (bool shared : {false, true}) {
                    AccountTest::cachedLogin(*child, 2, cached, cached);
                    child->setProperty("fixtureLoginDelay", 650);
                    if (shared) child->signInImported({});
                    if (!QMetaObject::invokeMethod(copy, "triggered")) return fail("Cannot start login copy");
                    pump(420);
                    if (!bar->isVisible() || preferences.workLabel() != AccountController::tr("Working with MEGA…") ||
                        !QMetaObject::invokeMethod(cancel, "clicked")) return fail("Login has no cancellable progress");
                    pump(350);
                    if (child->busy() || child->signedIn() != shared || bar->isVisible() ||
                        QGuiApplication::clipboard()->text() != "unchanged") return fail("Wrong login cancelled");
                }
                child->setProperty("fixtureLoginDelay", 0);
                AccountTest::uploadLookup(*child, false, 700);
                if (!QMetaObject::invokeMethod(copy, "triggered")) return fail("Cannot start slow history copy");
                pump(450);
                if (!activity->property("visible").toBool() || !bar->property("indeterminate").toBool() ||
                    !QMetaObject::invokeMethod(cancel, "clicked")) return fail("Slow history copy has no cancelable progress");
                pump(450);
                if (activity->property("visible").toBool() || QGuiApplication::clipboard()->text() != "unchanged" ||
                    !child->signedIn() || missing->property("visible").toBool())
                    return fail("Cancelled history copy delivered a stale result");
                {
                    TransferController batchModel(std::filesystem::path(directory.filePath("progress.sqlite").toStdU16String()));
                    if (!waitForIdle(batchModel)) return fail("Cannot open history for progress test");
                    const auto handle = QString::fromStdString(MegaAccountSession::encodeNodeHandle(111));
                    for (int i = 0; i < 12; ++i)
                        batchModel.recordUpload("test.zip", 700, true, false, 1, {}, {}, {},
                            {"Source/test.zip", "/test.zip", "user002@example.test", handle, 700, 42});
                    if (!waitForIdle(batchModel)) return fail("Cannot seed progress test");
                    const auto ids = batchModel.selectableHistoryIds();
                    if (ids.size() != 12) return fail("Missing progress rows");
                    int openings = 0;
                    QObject::connect(bar, &QQuickItem::visibleChanged, &batchModel, [&] {
                        if (bar->isVisible()) ++openings;
                    });
                    AccountTest::uploadLookup(*child, false, 65);
                    const auto sessions = window->property("sessions").toList();
                    batchModel.copyHistorySelection(ids, &accountBook, sessions);
                    pump(450);
                    if (openings != 1 || !bar->isVisible() || !QMetaObject::invokeMethod(cancel, "clicked"))
                        return fail("History batch did not expose a single Cancel action");
                    pump(450);
                    if (bar->isVisible() || openings != 1 || QGuiApplication::clipboard()->text() != "unchanged")
                        return fail("Cancelled batch resumed or copied partial results");
                    batchModel.copyHistorySelection(ids, &accountBook, sessions);
                    QElapsedTimer clock;
                    clock.start();
                    while (clock.elapsed() < 4000 && QGuiApplication::clipboard()->text() == "unchanged") pump(15);
                    pump(100);
                    if (openings != 2 || bar->isVisible() || QGuiApplication::clipboard()->text().count("fixture-only") != 12)
                        return fail("Batch retry lost rows or reopened progress per row");
                    QGuiApplication::clipboard()->setText("unchanged");
                }
                AccountTest::uploadLookup(*child);
                if (!retrieve(112) || !publish->property("visible").toBool() || !QMetaObject::invokeMethod(publish, "reject") ||
                    QGuiApplication::clipboard()->text() != "unchanged") return fail("Copy silently published a private upload");
                {
                    QList<QVariantMap> targets;
                    for (quint64 node : {111,112}) {
                        targets.append(QVariantMap{{"key",QString::fromLatin1(LinkAccount::key(42))},
                            {"id",QString::number(node)},{"node",QString::fromStdString(MegaAccountSession::encodeNodeHandle(node))}});
                    }
                    QEventLoop lookup;
                    QHash<QString,QString> publicResults;
                    accountBook.resolvePublicBatch(targets,window->property("sessions").toList(),[&](auto foundLinks) {
                        publicResults = std::move(foundLinks);
                        lookup.quit();
                    });
                    QTimer::singleShot(3000,&lookup,&QEventLoop::quit);
                    lookup.exec();
                    if (publicResults.size()!=1 || !publicResults.contains("111") ||
                        publish->property("visible").toBool() || QGuiApplication::clipboard()->text() != "unchanged")
                        return fail("History batch exposed a private node or changed the clipboard during lookup");
                }
                // Manual destination, initially signed out. Keep dispatch suspended and use a fake SDK login.
                auto* uploads = account.uploadQueue();
                auto* dialog = window->findChild<QObject*>("uploadBatchDialog");
                auto* automatic = window->findChild<QObject*>("autoAllocation");
                auto* picker = window->findChild<QObject*>("chooseDestinationAccount");
                auto* choices = window->findChild<QObject*>("uploadDestinationChoices");
                auto* start = window->findChild<QObject*>("startUpload");
                auto* access = window->findChild<QObject*>("uploadAccess");
                auto* code = access ? access->findChild<QQuickItem*>("destinationPin") : nullptr;
                auto* progress = access ? access->findChild<QQuickItem*>("destinationProgress") : nullptr;
                auto* tab = window->findChild<QObject*>("transferTabs");
                auto* spaceProgress = window->findChild<QObject*>("uploadSpaceProgress");
                if (!uploads || !dialog || !automatic || !picker || !choices || !start || !access || !code || !progress || !tab || !spaceProgress)
                    return fail("Missing manual upload controls");
                const auto until = [](auto predicate) {
                    QElapsedTimer timer;
                    timer.start();
                    while (!predicate() && timer.elapsed() < 3000) {
                        QCoreApplication::processEvents();
                        QThread::msleep(1);
                    }
                    return predicate();
                };
                uploads->suspend(true);
                tab->setProperty("currentIndex", 1);
                const auto manual = [&](bool challenge = false) {
                    AccountTest::cachedLogin(*child, 2, cached, cached);
                    if (challenge) AccountTest::requireCodeOnce(*child);
                    QVariant urls = QVariantList{QUrl::fromLocalFile(existing)};
                    if (!QMetaObject::invokeMethod(dialog, "showFiles", Q_ARG(QVariant, urls)) ||
                        !until([&] { return uploads->selectionReady(); })) return false;
                    automatic->setProperty("checked", false);
                    if (!QMetaObject::invokeMethod(picker, "clicked") || !until([&] { return choices->property("count").toInt() == 1; }) ||
                        !QMetaObject::invokeMethod(choices, "choose", Q_ARG(QVariant, QVariant(0)))) return false;
                    return dialog->property("destination").value<QObject*>() == child && !start->property("enabled").toBool() &&
                        spaceProgress->property("visible").toBool();
                };
                const auto beforeLogin = child->property("fixtureSignIns").toInt();
                if (!manual() || !progress->isVisible() ||
                    !QMetaObject::invokeMethod(start, "clicked") || child->property("fixtureSignIns").toInt() != beforeLogin + 1 ||
                    start->property("enabled").toBool() || !QMetaObject::invokeMethod(dialog, "close") ||
                    !until([&] { return !child->busy(); }) || uploads->count())
                    return fail("Cancelling a pending destination login must not enqueue the upload");
                if (!manual() || !until([&] { return !child->busy() && start->property("enabled").toBool(); }) ||
                    uploads->count() || !dialog->property("visible").toBool())
                    return fail("Automatic destination login must only preview available space");
                QList<int> queried;
                AccountTest::candidate(*child, child->accountName(), 1000000, false, 3, 0, queried);
                if (!QMetaObject::invokeMethod(picker, "clicked") || !until([&] { return choices->property("count").toInt() == 1; }) ||
                    !QMetaObject::invokeMethod(choices, "choose", Q_ARG(QVariant, QVariant(0))) ||
                    queried.size() != 1 || !dialog->property("insufficientSpace").toBool() ||
                    start->property("enabled").toBool() || uploads->count())
                    return fail("Selecting a signed-in account must refresh and reject insufficient space");
                QMetaObject::invokeMethod(dialog, "close");
                if (!manual(true) || !until([&] { return code->isVisible(); }) ||
                    uploads->count() || start->property("enabled").toBool())
                    return fail("A verification challenge lost the upload draft");
                code->setProperty("text", QStringLiteral("123456"));
                if (!start->property("enabled").toBool() || !QMetaObject::invokeMethod(start, "click") ||
                    !until([&] { return uploads->count() == 1; }) || !uploads->suspended() ||
                    dialog->property("visible").toBool() || !code->property("text").toString().isEmpty() ||
                    uploads->data(uploads->index(0), uploads->roleNames().key("uploadOwner")).value<QObject*>() != child ||
                    !uploads->remove(0)) return fail("Manual upload did not resume once on the selected account");
                uploads->suspend(false);
                tab->setProperty("currentIndex", 0);
                window->setProperty("selectedAccount", 0);
                std::cout << "Manual upload: selected account, pending login, cancellation and verification passed" << std::endl;
                window->setProperty("sessions", QVariantList{QVariant::fromValue(&account)});
                delete child; // The following account-picker fixture expects a single initial session.
                // Keep the session list fixed while an identity becomes known and goes away.
                const auto names = [&] { return window->property("uploadNames").toMap(); };
                const auto firstKey = QString::fromLatin1(LinkAccount::key(1));
                AccountTest::setExample(account, true);
                QCoreApplication::processEvents();
                const bool labelAdded = names().value(firstKey).toString() == "user@example.test";
                AccountTest::setExample(account, false);
                QCoreApplication::processEvents();
                const bool labelRemoved = !names().contains(firstKey);
                if (!labelAdded || !labelRemoved) qWarning() << "Stale upload owner after sign-in or sign-out";

                // A plain history row has no email, source path or public URL on disk.
                // Resolve the link by its exact account and node, even after clearing history.
                using namespace mb2::persistence;
                {
                    const auto db = std::filesystem::path(directory.filePath("unfinished-video.sqlite").toStdU16String());
                    const QStringList tags{"2160p", "HDR10"};
                    const auto check = [&](TransferController& transfers) {
                        auto* model = transfers.history();
                        if (!waitForIdle(transfers) || model->rowCount() != 2) return false;
                        for (int i = 0; i != 2; ++i) {
                            const auto target = model->index(i, 0).data(model->roleNames().key("uploadDestination")).toMap();
                            if (target.value("videoLabels").toStringList() != tags ||
                                !target.value("node").toString().isEmpty()) return false;
                        }
                        return true;
                    };
                    {
                        TransferController live(db);
                        if (!waitForIdle(live)) return fail("Cannot open unfinished result history");
                        for (bool cancelled : {true, false})
                            live.recordUpload(cancelled ? "cancel.mkv" : "fail.mkv", 0, false, cancelled, 1, {}, {}, {},
                                {"", "", "user@example.test", "", 700, 42,
                                 mb2::desktop::video::snapshot({tags, "test", {}})});
                        if (!check(live)) return fail("Lost live cancelled or failed video badges");
                        live.dismissFinished(2, 2);
                        if (!waitForIdle(live)) return fail("Cannot dismiss cancelled upload");
                    }
                    TransferController restored(db);
                    if (!check(restored)) return fail("Lost cancelled or failed video badges after restart");
                }
                const auto path = std::filesystem::path(directory.filePath("link-after-restart.sqlite").toStdU16String());
                const auto savedNode = MegaAccountSession::encodeNodeHandle(111);
                const auto ownerKey = LinkAccount::key(42).toStdString();
                HistoryEntry entry{"013456789abcdef0013456789abcdef0", std::chrono::sys_seconds{std::chrono::seconds{99}},
                                   Direction::upload, Outcome::completed, 700, "test.zip"};
                entry.uploadTarget = mb2::persistence::UploadTarget{ownerKey, savedNode, {}};
                if (!TransferStore(path).record(entry).inserted) return fail("Cannot seed upload result");
                TransferController reopened(path);
                AccountController owner;
                AccountBook book(owner, {});
                book.setTransferController(reopened);
                AccountTest::cachedLogin(owner, 2, cached, cached);
                AccountTest::uploadLookup(owner);
                if (!waitForIdle(reopened) || reopened.rowCount() != 1) return fail("Cannot restore upload result");
                const auto restored = reopened.data(reopened.index(0), reopened.roleNames().key("uploadDestination")).toMap();
                const auto fromAccount = [&](QVariantMap target) {
                    QGuiApplication::clipboard()->setText("unchanged");
                    book.copyUploadLink(target, {QVariant::fromValue(&owner)});
                    QElapsedTimer timer;
                    timer.start();
                    while (timer.elapsed() < 2000 && QGuiApplication::clipboard()->text() == "unchanged") {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    return QGuiApplication::clipboard()->text();
                };
                const auto detailed = QStringLiteral("test.zip  <H:") + QString::fromStdString(savedNode) +
                    QStringLiteral("> (700 B)   [user002@example.test]   https://example.test/fixture-only");
                const bool copied = fromAccount(restored) == detailed;
                {
                    const auto videoPath = path.parent_path() / "video-history.sqlite";
                    const auto prefix = QStringLiteral("[2160p] [Dolby Vision] [1080p] [HDR10] ");
                    {
                        TransferController live(videoPath);
                        if (!waitForIdle(live)) return fail("Cannot open video history");
                        for (const auto& name : {QStringLiteral("first.mkv"), QStringLiteral("second.mkv")}) {
                            auto info = std::make_shared<const mb2::mega_service::UploadVideo>(prefix.toStdString(), "private report");
                            live.recordUpload(name, 700, true, false, 1, {}, {}, {},
                                {prefix + "Private/" + name, "/" + name, "user002@example.test",
                                 QString::fromStdString(savedNode), 700, 42, info});
                            if (!waitForIdle(live)) return fail("Cannot store video result");
                            live.dismissResult(0);
                            if (!waitForIdle(live) || live.rowCount()) return fail("Cannot dismiss video result");
                        }
                    }
                    TransferController historyOnly(videoPath);
                    if (!waitForIdle(historyOnly) || historyOnly.rowCount() || historyOnly.history()->rowCount() != 2)
                        return fail("Cannot restore history without the upload queue");
                    book.setTransferController(historyOnly);
                    auto* model = historyOnly.history();
                    QStringList ids, lines;
                    for (int i = 0; i < 2; ++i) {
                        auto target = model->index(i, 0).data(model->roleNames().key("uploadDestination")).toMap();
                        const auto name = model->index(i, 0).data(Qt::DisplayRole).toString();
                        ids << target.value("id").toString();
                        lines << prefix + QString(detailed).replace("test.zip", name);
                        if (target.value("videoLabels").toStringList() != QStringList{"2160p","Dolby Vision","1080p","HDR10"} ||
                            fromAccount(target) != lines.last()) return fail("Restored video badges or public link mismatch");
                    }
                    QGuiApplication::clipboard()->setText("unchanged");
                    historyOnly.copyHistorySelection(ids, &book, {QVariant::fromValue(&owner)});
                    QElapsedTimer timer;
                    timer.start();
                    while (timer.elapsed() < 5000 && QGuiApplication::clipboard()->text() == "unchanged") {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    if (QGuiApplication::clipboard()->text().simplified() != lines.join(" ").simplified())
                        return fail("Batch copy lost video badges after restart");
                    book.setTransferController(reopened);
                }
                const auto ref = restored.value("id").toString();
                if (reopened.resolvedUploadText(ref, "url", {43, "other@example.test"}, 111) != "url" ||
                    reopened.resolvedUploadText(ref, "url", {42, "user002@example.test"}, 112) != "url")
                    return fail("Unrelated account or node disclosed upload information");
                reopened.clearHistory();
                if (!waitForIdle(reopened) || reopened.history()->rowCount() || reopened.rowCount() != 1)
                    return fail("Clearing history unexpectedly removed a visible result");
                const bool copiedAfterClear = fromAccount(restored) == detailed;
                if (!copied || !copiedAfterClear) return fail("Restored link lost verified owner, node, size or name");
                if (!labelAdded || !labelRemoved) return fail("Upload owners were not refreshed in place");
                reopened.recordUpload("test.zip", 700, true, false, 1, {}, {}, {},
                                      {"Private/test.zip", "/test.zip", "user002@example.test",
                                       QString::fromStdString(savedNode), 700, 42});
                if (!waitForIdle(reopened) || reopened.history()->rowCount() != 1)
                    return fail("Missing new history result");
                const auto saved = reopened.data(reopened.index(1), reopened.roleNames().key("uploadDestination")).toMap();
                reopened.dismissResult(1);
                if (!waitForIdle(reopened) || reopened.rowCount() != 1 || fromAccount(saved) != detailed)
                    return fail("History-only copy did not use the verified upload owner");
                const auto privateNode = QString::fromStdString(MegaAccountSession::encodeNodeHandle(112));
                reopened.recordUpload("test.zip", 700, true, false, 1, {}, {}, {},
                                      {"Source/test.zip", "/test.zip", "user002@example.test", privateNode, 700, 42});
                if (!waitForIdle(reopened) || !owner.canUpload()) return fail("Missing private result");
                const auto privateResult = reopened.data(reopened.index(1), reopened.roleNames().key("uploadDestination")).toMap();
                bool asked = false;
                QObject::connect(&book, &AccountBook::uploadLinkPrivate, &book, [&](QString name) { asked = name == "test.zip"; });
                const auto confirm = [&](bool renamed = false) {
                    QGuiApplication::clipboard()->setText("unchanged");
                    asked = false;
                    book.copyUploadLink(privateResult, {QVariant::fromValue(&owner)});
                    QElapsedTimer timer;
                    timer.start();
                    while (!asked && timer.elapsed() < 2000) {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    if (!asked || QGuiApplication::clipboard()->text() != "unchanged") return false;
                    if (renamed) AccountTest::uploadLookup(owner, true);
                    book.confirmUploadLink(true);
                    return owner.busy();
                };
                const auto finish = [&] {
                    QElapsedTimer timer;
                    timer.start();
                    while (owner.busy() && timer.elapsed() < 2000) {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    return !owner.busy();
                };
                if (!confirm() || !finish() || QGuiApplication::clipboard()->text() !=
                    "Source/test.zip -> /test.zip  <H:" + privateNode +
                    "> (700 B)   [user002@example.test]   https://example.test/created-only")
                    return fail("Confirmation lost the original upload description");
                if (!confirm()) return fail("Cannot stage concurrent clipboard test");
                preferences.copySelection("later choice");
                if (!finish() || QGuiApplication::clipboard()->text() != "later choice")
                    return fail("A late link publication replaced a newer copy");
                if (!confirm()) return fail("Cannot stage external clipboard test");
                QGuiApplication::clipboard()->setText("other program");
                if (!finish() || QGuiApplication::clipboard()->text() != "other program")
                    return fail("A late link publication replaced the external clipboard");
                QString problem;
                QObject::connect(&book, &AccountBook::uploadLinkProblem, &book, [&](QString message) { problem = message; });
                if (!confirm(true) || !finish() || problem != owner.message() ||
                    problem != AccountController::tr("The selected item has changed. Refresh and try again.") ||
                    QGuiApplication::clipboard()->text() != "unchanged")
                    return fail("Stale private upload did not report failure to the original page");
                bool offered = false, offeredFolder = false;
                QObject::connect(&book, &AccountBook::uploadDeletionReady, &book,
                    [&](QString, QString name, bool folder) { offered = name == "test.zip"; offeredFolder = folder; });
                const auto offer = [&](const QVariantMap& dest, bool folder) {
                    AccountTest::uploadLookup(owner, false, 0, folder);
                    offered = false;
                    problem.clear();
                    book.requestUploadDeletion(dest, {QVariant::fromValue(&owner)});
                    QElapsedTimer timer;
                    timer.start();
                    while (!offered && problem.isEmpty() && timer.elapsed() < 3000) {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    return offered && offeredFolder == folder;
                };
                const auto marked = [&](const QVariantMap& dest) {
                    const auto id = dest.value("id").toString().toStdString();
                    auto* history = reopened.history();
                    const auto role = history->roleNames().key("uploadDestination");
                    for (int i = 0; i < history->rowCount(); ++i) {
                        const auto value = history->index(i, 0).data(role).toMap();
                        if (value.value("id").toString().toStdString() == id) return value.value("deletedFromMega").toBool();
                    }
                    return false;
                };
                auto mismatched = privateResult;
                mismatched.insert("node", saved.value("node"));
                if (offer(mismatched, false) || problem.isEmpty()) return fail("Mismatched history node accepted");
                if (!offer(privateResult, false)) return fail("File deletion not offered");
                book.confirmUploadDeletion(false);
                if (owner.busy() || marked(privateResult)) return fail("Cancelled deletion changed history");
                if (!offer(privateResult, false)) return fail("Cannot recheck deletion");
                AccountTest::uploadLookup(owner, true);
                book.confirmUploadDeletion(true);
                if (!finish() || problem.isEmpty() || marked(privateResult)) return fail("Stale deletion marked successful");
                if (!offer(privateResult, false)) return fail("Cannot offer verified file deletion");
                book.confirmUploadDeletion(true);
                if (!finish() || !waitForIdle(reopened) || !marked(privateResult) || marked(saved))
                    return fail("Wrong deletion badge for file");
                if (!offer(saved, true)) return fail("Missing history-only folder confirmation");
                book.confirmUploadDeletion(true);
                if (!finish() || !waitForIdle(reopened) || !marked(saved) || offer(saved, true) || !reopened.selectableHistoryIds().isEmpty())
                    return fail("Deleted folder can be deleted again");
                const auto stored = TransferStore(path).recent(10);
                if (stored.size() != 2 || !std::ranges::all_of(stored, [](const auto& item) {
                    return item.uploadTarget && item.uploadTarget->deletedFromMega;
                })) return fail("Deleted status lost after restart");
                std::cout << "History deletion: ownership, cancellation, stale name, file, folder and restart passed" << std::endl;
                preferences.setCopyNotifications(false);
                preferences.setCopyNotifications(true);
            }
            QGuiApplication::clipboard()->setText("external");
            if (notice->isVisible()) return fail("External clipboard generated a notice");
            preferences.copySelection("test");
            if (!notice->isVisible() || notice->property("text").toString() != "Copied to clipboard")
                return fail("Missing copy notice");
            preferences.setCopyNotifications(false);
            preferences.copySelection("silent");
            if (notice->isVisible() || QGuiApplication::clipboard()->text() != "silent")
                return fail("Copy preference affected the clipboard");
            preferences.setCopyNotifications(true);
            QList<bool> batch;
            QStringList notifications;
            QStringList failures;
            QEventLoop loop;
            QObject::connect(&controller, &mb2::desktop::TransferController::transfersFinished, &loop,
                [&](bool quit, bool downloads, bool uploads, bool downFailed, bool upFailed) {
                    if (downFailed) failures.append("down");
                    if (upFailed) failures.append("up");
                    batch.append(quit);
                    if (downloads || uploads) notifications.append(downloads && uploads ? "both" : downloads ? "down" : "up");
                });
            const auto settleBatch = [&] { QTimer::singleShot(650, &loop, &QEventLoop::quit); loop.exec(); };
            const auto uploaded = [&] { controller.recordUpload("finished.bin", 1024, true, false, 1); };
            preferences.copySelection("timed");
            uploaded();
            uploaded();
            settleBatch();
            if (!notice->isVisible()) return fail("Copy notice closed too early");
            preferences.setExitAfterTransfers(true);
            uploaded();
            controller.recordUpload("failed.bin", 0, false, false, 1);
            settleBatch();
            controller.suspendAll(true);
            if (!controller.enqueue(QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"),
                                    QUrl::fromLocalFile(existing)))
                return fail("Could not stage held work for the completion test");
            uploaded();
            settleBatch();
            if (batch.size() != 3 || batch.back() || notifications != QStringList{"up", "up", "up"})
                return fail("Finished uploads must notify without exiting while downloads are held");
            controller.cancelDownloads();
            controller.suspendAll(false);
            settleBatch();
            if (notice->isVisible() || notifications.size() != 3)
                return fail("Copy notice did not expire or cancellation generated a notice");
            linkField->setProperty("text", QStringLiteral("draft"));
            uploaded();
            settleBatch();
            linkField->setProperty("text", QString{});
            preferences.setTransferNotifications(false);
            uploaded();
            settleBatch();
            settleBatch();
            if (!waitForIdle(controller) || batch != QList<bool>{false, false, false, false, false, true} ||
                notifications.size() != 4) {
                qCritical() << "Unexpected completion or exit decisions" << batch;
                return fail("Completion notification or automatic exit was lost or repeated");
            }
            preferences.setExitAfterTransfers(false);
            preferences.setTransferNotifications(true);
            controller.transfersRecorded(true, true, false, false, false);
            settleBatch();
            controller.transfersRecorded(true, true, false, false, false);
            controller.transfersRecorded(true, false, true, false, false);
            settleBatch();
            controller.transfersRecorded(false, true, false, true, false);
            controller.transfersRecorded(true, true, false, false, false);
            settleBatch();
            controller.transfersRecorded(true, true, false, false, false);
            settleBatch();
            if (failures != QStringList{"up", "down"}) return fail("Queue failure notices were lost or repeated");
            if (notifications.mid(4, 2) != QStringList{"down", "both"}) return fail("Queue notices were not coalesced");
            controller.dismissFinished();
            if (!waitForIdle(controller)) return fail("Could not dismiss completion fixtures");
            for (int i = controller.history()->rowCount() - 1; i >= 0; --i) controller.removeHistory(i);
            if (!waitForIdle(controller) || controller.rowCount() || controller.history()->rowCount())
                return fail("Could not clear completion fixtures");
        }
        auto* const destinationButton = window->findChild<QObject*>(QStringLiteral("chooseDestination"));
        auto* const downloadEditor = window->findChild<QObject*>("downloadEditor");
        auto* const newDownload = window->findChild<QQuickItem*>("newDownload");
        auto* const cancelDraft = window->findChild<QQuickItem*>("cancelDownloadDraft");
        const auto openDownload = [&] {
            if (!downloadEditor->property("visible").toBool() &&
                !QMetaObject::invokeMethod(newDownload, "clicked")) return false;
            QCoreApplication::processEvents();
            return downloadEditor->property("visible").toBool() && linkField->property("activeFocus").toBool();
        };
        if (!linkField || !destinationButton || !newDownload || !cancelDraft || !downloadEditor ||
            downloadEditor->property("visible").toBool() || !newDownload->isVisible() ||
            destinationButton->property("enabled").toBool() || !openDownload()) {
            return fail("New download should start closed and focus the empty editor on request");
        }
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            QCoreApplication::processEvents();
            const auto single = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
            const auto folder = QStringLiteral("https://mega.nz/#F!AAAAAAAA!AAAAAAAAAAAAAAAAAAAAAA");
            const auto mc = QStringLiteral("https://example.test/!abcdefghijklmnop!abcd1234");
            const auto payload = single + "\n" + folder + "\n" + mc;
            auto* standard = window->findChild<QObject*>("defaultDownloadAccount");
            auto* batch = window->findChild<QQuickItem*>("batchDownloadAccount");
            const auto choose = [](QObject* picker, int index) {
                return picker && QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, index));
            };
            mb2::desktop::AccountTest::setExample(account, true, 1);
            linkField->setProperty("text", payload);
            QCoreApplication::processEvents();
            if (!batch || !batch->isVisible() || batch->property("count").toInt() != 2 ||
                !choose(standard, 1) || preferences.downloadAccount().isEmpty() ||
                batch->property("currentIndex").toInt() != 1)
                return fail("New downloads did not inherit the selected SDK account");
            auto* smart = window->findChild<QQuickItem*>("downloadSmartProxy");
            if (!smart || smart->isVisible() != proxies.routingSupported() ||
                smart->property("text").toString() != "SmartProxy / MegaCrypter")
                return fail("Mixed batch did not identify anonymous MegaCrypter routing");
            linkField->setProperty("text", single);
            if (smart->isVisible() || smart->property("checked").toBool())
                return fail("SmartProxy offered for a signed-in file");
            linkField->setProperty("text", folder);
            if (smart->isVisible() || !choose(batch, 0) || smart->isVisible() != proxies.routingSupported() ||
                !choose(batch, 1) || smart->isVisible()) return fail("Account changed the wrong folder route");
            mb2::desktop::AccountTest::setExample(account, false);
            if (destinationButton->property("enabled").toBool()) return fail("Offline account fell back to anonymous");
            linkField->setProperty("text", mc);
            if (batch->isVisible() || !destinationButton->property("enabled").toBool())
                return fail("MegaCrypter inherited the MEGA account requirement");
            linkField->setProperty("text", folder);
            if (!choose(batch, 0) || !destinationButton->property("enabled").toBool() ||
                preferences.downloadAccount().isEmpty()) return fail("Batch changed the default account");
            if (!QMetaObject::invokeMethod(downloadEditor, "reject") || !openDownload() ||
                batch->property("currentIndex").toInt() != 1 || !choose(standard, 0) ||
                !preferences.downloadAccount().isEmpty()) return fail("Download draft retained an override");
            const auto alternate = QString(single).replace("mega.nz", "mega.app");
            const auto legacy = QString(folder).replace("mega.nz", "mega.app");
            const auto sub = QStringLiteral("https://mega.nz/#F!AAAAAAAA@CCCCCCCC!AAAAAAAAAAAAAAAAAAAAAA");
            const auto savedNode = QStringLiteral("https://mega.nz/#N!AbCdEf12!") + QString(43, 'A') +
                                   QStringLiteral("###n=ZyXwVu98");
            const auto aliasNode = QString(savedNode).replace("mega.nz", "mega.co.nz").replace("###", "=###");
            if (preferences.linksIn(savedNode + " " + aliasNode) != QStringList{savedNode} ||
                !controller.validateLink(savedNode) || publicFolder.acceptsLink(savedNode) ||
                !preferences.linksIn(savedNode.chopped(1) + " " + savedNode + "&x=1 " +
                    QString(savedNode).replace("mega.nz", "mega.nz.example.org") + " " +
                    QString(savedNode).replace("###n=", "##n=")).isEmpty())
                return fail("Java folder file scope or validation failed");
            if (preferences.linksIn("Test " + sub) != QStringList{sub} || !publicFolder.acceptsLink(sub))
                return fail("Legacy selected folder lost its scope in the link box");
            if (preferences.linksIn(alternate + " " + legacy) != QStringList{alternate, legacy} ||
                !controller.validateLink(alternate) || controller.validateLink(alternate.chopped(1)) ||
                controller.validateLink(QString(alternate).replace("mega.app", "mega.app.example.test")) ||
                controller.isMegaCrypter(QStringLiteral("https://mega.app/!abcdefghijklmnop!abcd1234")))
                return fail("SDK alternate domain or malformed file-link routing failed");
            if (preferences.clipboardEnabled() || preferences.detectedCount() ||
                preferences.linksIn("Test <" + single + "> " + folder + ", " + single + "\r\n" + mc + ".") !=
                    QStringList{single, folder, mc}) return fail("Clipboard default or deduplication failed");
            QGuiApplication::clipboard()->setText(payload);
            auto* field = qobject_cast<QQuickItem*>(linkField);
            auto* viewport = window->findChild<QQuickItem*>(QStringLiteral("linkViewport"));
            if (!viewport || viewport->height() < 130)
                return fail("The default link area no longer fits a multiline list");
            const auto initialHeight = viewport->height();
            if (controller.message().isEmpty()) return fail("Malformed link feedback disappeared before editing");
            field->setProperty("text", payload.repeated(100));
            if (field->property("detected").toInt() != 0) return fail("Stale count during large paste");
            if (!controller.message().isEmpty()) return fail("A stale invalid-link warning survived editing");
            QCoreApplication::processEvents();
            if (viewport->height() < initialHeight || viewport->height() > 320 ||
                field->property("contentHeight").toDouble() < viewport->height())
                return fail("Long link lists must scroll inside a bounded viewport");
            field->setProperty("text", payload);
            if (field->property("detected").toInt() != 3) return fail("Short links waited for the large paste timer");
            field->setProperty("text", QString{});
            QCoreApplication::processEvents();
            const auto pos = field->mapToScene(field->boundingRect().center());
            for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent click{type, pos, pos, Qt::RightButton,
                    type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton, Qt::NoModifier};
                QCoreApplication::sendEvent(window, &click);
            }
            QCoreApplication::processEvents();
            auto* menu = linkField->findChild<QObject*>(QStringLiteral("publicFileLinkEditMenu"));
            auto* paste = menu ? menu->findChild<QObject*>(QStringLiteral("pasteAction")) : nullptr;
            if (!menu || !menu->property("visible").toBool() || !paste || !paste->property("enabled").toBool() ||
                !QMetaObject::invokeMethod(paste, "triggered") || field->property("text").toString() != payload)
                return fail("Right-click Paste did not populate the public link field");
            QMetaObject::invokeMethod(menu, "close");
            if (preferences.detectedCount() != 0) return fail("A disabled clipboard monitor consumed links");
            preferences.setClipboardEnabled(true);
            auto* clipboard = QGuiApplication::clipboard();
            clipboard->setText(QStringLiteral("private non-link"));
            if (preferences.detectedCount()) return fail("An unrelated clipboard value was retained");
            field->setProperty("text", single);
            clipboard->setText(payload);
            clipboard->setText(mc);
            QCoreApplication::processEvents();
            auto* insert = window->findChild<QObject*>(QStringLiteral("takeClipboard"));
            if (preferences.detectedCount() != 3 || !insert || field->property("text").toString() != single ||
                !QMetaObject::invokeMethod(insert, "clicked") || preferences.detectedCount() != 0 ||
                field->property("text").toString() != payload || controller.rowCount())
                return fail("Detected links were lost, duplicated, or downloaded without consent");
            clipboard->setText(QStringLiteral("someone@example.test#prefix ") + single);
            if (preferences.detectedCount()) return fail("The account list reached link detection");
            clipboard->setText(single);
            preferences.setClipboardEnabled(false);
            clipboard->setText(mc);
            if (preferences.detectedCount() != 0) return fail("Disabling monitoring did not clear the inbox");
            field->setProperty("text", QString{});
            if (!QMetaObject::invokeMethod(cancelDraft, "clicked")) return fail("Cannot close draft");
            preferences.setClipboardEnabled(true);
            clipboard->setText(payload);
            QCoreApplication::processEvents();
            auto* incoming = window->findChild<QQuickItem*>("openClipboardLinks");
            if (!incoming || !incoming->isVisible() || downloadEditor->property("visible").toBool() ||
                !QMetaObject::invokeMethod(incoming, "clicked") || !downloadEditor->property("visible").toBool() ||
                field->property("detected").toInt() != 3 || preferences.detectedCount() || controller.rowCount())
                return fail("The optional clipboard action must open a draft and wait for confirmation");
            preferences.setClipboardEnabled(false);
        }
        if (!QMetaObject::invokeMethod(cancelDraft, "clicked") || downloadEditor->property("visible").toBool())
            return fail("Cancel did not close the download editor");
        const auto linkFont = linkField->property("font").value<QFont>();
        if (QFontInfo{linkFont}.family() != QStringLiteral("Atkinson Hyperlegible Next") ||
            linkFont.pixelSize() != 16) {
            return fail("The transfer form did not use the bundled readable font");
        }
        auto* const aboutButton = window->findChild<QObject*>(QStringLiteral("aboutButton"));
        auto* const about = window->findChild<QObject*>(QStringLiteral("aboutDialog"));
        auto* const credit = window->findChild<QObject*>(QStringLiteral("authorCredit"));
        if (!aboutButton || !about || !credit ||
            !QMetaObject::invokeMethod(aboutButton, "clicked") || !about->property("visible").toBool() ||
            !credit->property("text").toString().contains(QStringLiteral("BASTERD")) ||
            !QMetaObject::invokeMethod(about, "close")) {
            return fail("The About dialog did not display the author credit");
        }
        if (spanish) {
            auto* queueTabs = window->findChild<QObject*>("transferTabs");
            auto* retained = window->findChild<QObject*>("finishedTransferList");
            auto* clearRows = window->findChild<QObject*>("clearFinishedTransfers");
            if (!queueTabs || !retained || !clearRows || preferences.keepFinishedDownloads() || preferences.keepFinishedUploads())
                return fail("Finished lists must start disabled");
            const auto priorHistory = controller.history()->rowCount();
            const auto retainedCount = [&] { return retained->property("count").toInt(); };
            preferences.setKeepFinishedDownloads(true);
            for (int result = 0; result < 3; ++result) {
                controller.finishedForList(false, "file.bin", "1 MB", result);
                controller.finishedForList(true, "file.bin", "1 MB", result);
            }
            if (retainedCount() != 3) return fail("Missing successful, failed or cancelled entries");
            queueTabs->setProperty("currentIndex", 1);
            if (retainedCount()) return fail("Retention leaked across tabs");
            preferences.setKeepFinishedUploads(true);
            controller.finishedForList(true, "upload.bin", "1 MB", 1);
            if (retainedCount() != 1 || !QMetaObject::invokeMethod(clearRows, "clicked") || retainedCount())
                return fail("Failed uploads did not clear");
            queueTabs->setProperty("currentIndex", 0);
            if (retainedCount() != 3 || !QMetaObject::invokeMethod(clearRows, "clicked") || retainedCount() ||
                controller.history()->rowCount() != priorHistory) return fail("Clear finished affected history or the other tab");
            controller.finishedForList(false, "later.bin", "2 MB", 0);
            preferences.setKeepFinishedDownloads(false);
            preferences.setKeepFinishedUploads(false);
            if (retainedCount()) return fail("Disabling retention left stale rows");
            auto* archiveAction = window->findChild<QObject*>("confirmProfileArchive");
            QTcpServer delayedUpdateHook;
            if (!archiveAction || !delayedUpdateHook.listen(QHostAddress::LocalHost))
                return fail("Cannot stage pending update webhook");
            preferences.automation()->test(mb2::desktop::Automation::Search,
                QStringLiteral("http://127.0.0.1:%1/search").arg(delayedUpdateHook.serverPort()));
            if (!window->property("automationPending").toBool() || about->property("canRestart").toBool() ||
                archiveAction->property("safe").toBool() || preferences.requestProfileReset(true, "MegaBasterd2"))
                return fail("Pending automation allowed profile replacement or update");
            QElapsedTimer hookWait;
            hookWait.start();
            while (!delayedUpdateHook.hasPendingConnections() && hookWait.elapsed() < 3000) {
                QCoreApplication::processEvents();
                QThread::msleep(3);
            }
            auto* hookClient = delayedUpdateHook.nextPendingConnection();
            if (!hookClient) return fail("Update webhook did not reach local server");
            hookClient->readAll();
            hookClient->write("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
            hookClient->disconnectFromHost();
            while (window->property("automationPending").toBool() && hookWait.elapsed() < 5000) {
                QCoreApplication::processEvents();
                QThread::msleep(3);
            }
            if (window->property("automationPending").toBool() || !about->property("canRestart").toBool() ||
                !archiveAction->property("safe").toBool()) return fail("Automation left update or archive blocked");
            QQmlComponent updateFixture(&engine);
            updateFixture.setData(R"(
                import QtQuick
                QtObject {
                    property string state: "available"
                    property string version: "2.0.0"
                    property bool automatic: true
                    property int progress: 0
                    property int installs: 0
                    signal restartRequested()
                    function download() { state = "downloading" }
                    function install() { ++installs; state = "installing" }
                }
            )", QUrl());
            std::unique_ptr<QObject> simulated(updateFixture.create());
            auto* action = window->findChild<QObject*>("updateAction");
            if (!simulated || !action || !about->setProperty("canRestart", false))
                return fail("Missing update action");
            window->setProperty("releaseUpdate", QVariant::fromValue(simulated.get()));
            const auto click = [&] { return QMetaObject::invokeMethod(action, "clicked"); };
            const auto settle = [] {
                QEventLoop loop;
                QTimer::singleShot(450, &loop, &QEventLoop::quit);
                loop.exec();
            };
            if (aboutButton->property("symbol").toString() != "bell" ||
                !QMetaObject::invokeMethod(aboutButton, "clicked") || !click() ||
                simulated->property("state").toString() != "downloading" ||
                !QMetaObject::invokeMethod(about, "close")) return fail("One-click update did not start");
            simulated->setProperty("state", "ready");
            settle();
            if (simulated->property("installs").toInt() || !about->property("restartPending").toBool())
                return fail("Closing About lost the pending update or restarted while busy");
            if (!click()) return fail("Could not cancel pending restart");
            about->setProperty("canRestart", true);
            settle();
            if (simulated->property("installs").toInt()) return fail("Cancelled update restarted");
            simulated->setProperty("state", "available");
            about->setProperty("canRestart", false);
            if (!click()) return fail("Second update attempt failed");
            simulated->setProperty("state", "ready");
            about->setProperty("canRestart", true);
            settle();
            if (simulated->property("installs").toInt() != 1) return fail("Expected one automatic installation");
            window->setProperty("releaseUpdate", QVariant::fromValue(static_cast<QObject*>(nullptr)));
            if (aboutButton->property("symbol").toString() != "info") return fail("Update bell did not clear");
        }
        if (spanish) {
            const auto selectedCount = QCoreApplication::translate("AccountList", "Selected: %1");
            auto* routeLabel = window->findChild<QQuickItem*>("transfersTitleProxyBadge");
            auto* directions = window->findChild<QObject*>("transferTabs");
            if (!routeLabel || !directions || !routeLabel->isVisible()) return fail("Missing download proxy routeLabel");
            directions->setProperty("currentIndex",1);
            if (routeLabel->isVisible()) return fail("Download proxy routeLabel leaked to uploads");
            directions->setProperty("currentIndex",0);
            auto* const title = window->findChild<QObject*>(QStringLiteral("transfersTitle"));
            if (!title || title->property("text").toString() != QStringLiteral("Transferencias") ||
                aboutButton->property("text").toString() != QStringLiteral("Acerca de") ||
                credit->property("text").toString() != QStringLiteral("¡Más MEGA, pero sobre todo más BASTERD que nunca!")) {
                return fail("The Spanish desktop did not translate transfers and credits");
            }
            auto* const quickWindow = qobject_cast<QQuickWindow*>(window);
            if (!quickWindow) {
                return fail("The translated desktop did not open a Quick window");
            }
            const auto clickItem = [&](QQuickItem* item, Qt::MouseButton button = Qt::LeftButton) {
                if (!item || !item->isVisible()) return false;
                const auto where = item->mapToScene(item->boundingRect().center());
                for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent click{type, where, where, button,
                        type == QEvent::MouseButtonPress ? button : Qt::NoButton, Qt::NoModifier};
                    QCoreApplication::sendEvent(quickWindow, &click);
                }
                QCoreApplication::processEvents();
                return true;
            };
            const auto capturePath = qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR");
            const QDir output{capturePath};
            {
                auto* chooser = window->findChild<QObject*>("settingsFileDialog");
                auto* prompt = window->findChild<QObject*>("profileBackupPrompt");
                auto* password = window->findChild<QQuickItem*>("profilePassword");
                auto* confirmation = window->findChild<QQuickItem*>("profilePasswordConfirmation");
                if (!chooser || !prompt || !password || !confirmation || !chooser->setProperty("saving", true) ||
                    !QMetaObject::invokeMethod(chooser, "accepted")) return fail("Missing settings backup dialog");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!prompt->property("visible").toBool() || !password->isVisible() || !confirmation->isVisible() ||
                    !password->property("text").toString().isEmpty() || !confirmation->property("text").toString().isEmpty())
                    return fail("Export settings must request and confirm a password after file selection");
                if (!capturePath.isEmpty()) quickWindow->grabWindow().save(output.filePath("backup-password.png"));
                auto* eye = window->findChild<QQuickItem*>("profilePasswordEye");
                if (!eye || !eye->isVisible()) return fail("Missing profile password toggle");
                const auto masked = password->property("echoMode").toInt();
                if (!masked || eye->property("checked").toBool()) return fail("Profile password visible by default");
                for (const bool reveal : {true, false, true}) {
                    if (!QMetaObject::invokeMethod(eye, "click")) return EXIT_FAILURE;
                    QCoreApplication::processEvents();
                    if (eye->property("checked").toBool() != reveal ||
                        password->property("echoMode").toInt() != (reveal ? 0 : masked) ||
                        confirmation->property("echoMode").toInt() != (reveal ? 0 : masked))
                        return fail("Profile password toggle failed");
                }
                QMetaObject::invokeMethod(prompt, "close");
                if (eye->property("checked").toBool()) return fail("Profile password visibility persisted");
                chooser->setProperty("saving", false);
                QCoreApplication::processEvents();
            }
            {
                const auto previousSize = quickWindow->size();
                quickWindow->resize(1920, 1080);
                window->setProperty("page", 4);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                {
                    QCoreApplication::processEvents();
                    auto* master = window->findChild<QQuickItem*>("generalProxyAll");
                    auto* fold = window->findChild<QQuickItem*>("generalProxyTitle");
                    if (!fold || !master || master->isVisible() || fold->property("checked").toBool() ||
                        !QMetaObject::invokeMethod(fold, "click")) return fail("General proxy must start collapsed");
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    if (!master->isVisible() || !master->isEnabled() || master->property("checked").toBool())
                        return fail("General proxy must start disabled");
                    const auto controls = master->parentItem()->childItems();
                    QList<QQuickItem*> switches;
                    for (auto* child : controls)
                        if (child->objectName().startsWith("generalProxyScope")) switches.append(child);
                    if (switches.size() != 5) return fail("Missing individual proxy controls");
                    if (master->parentItem()->width() >= 330) {
                        auto grid = switches;
                        grid.prepend(master);
                        for (int i = 0; i < 6; ++i)
                            if (qAbs(grid[i]->x() - grid[i % 2]->x()) > 1 ||
                                qAbs(grid[i]->y() - grid[i - i % 2]->y()) > 1 ||
                                (i >= 2 && grid[i]->y() <= grid[i - 2]->y()))
                                return fail("Proxy scopes are not in two aligned columns of three");
                    }
                    for (auto* item : switches)
                        if (!item->isEnabled() || item->property("checked").toBool()) return fail("Unexpected proxy default");
                    QMetaObject::invokeMethod(switches[3],"click");
                    QMetaObject::invokeMethod(master,"click");
                    for (auto* item : switches)
                        if (item->isEnabled() || !item->property("checked").toBool()) return fail("All did not lock proxy controls");
                    QMetaObject::invokeMethod(master,"click");
                    for (auto* item : switches)
                        if (!item->isEnabled() || item->property("checked").toBool() != (item == switches[3]))
                            return fail("All lost the individual proxy choice");
                    if (!QMetaObject::invokeMethod(fold, "click") || master->isVisible() ||
                        !QMetaObject::invokeMethod(fold, "click") || !master->isVisible() ||
                        !switches[3]->property("checked").toBool())
                        return fail("Collapsing general proxy changed the selection");
                    const auto profileData = window->property("streaming");
                    window->setProperty("streaming",QVariant::fromValue(static_cast<QObject*>(nullptr)));
                    QCoreApplication::processEvents();
                    window->setProperty("streaming",profileData);
                    QCoreApplication::processEvents();
                    if (!master->isEnabled()) return fail("Profile refresh lost the selected proxy");
                    mb2::desktop::DiagnosticLog testLog;
                    mb2::desktop::Streaming testProfiles(proxies, testLog, true);
                    window->setProperty("streaming", QVariant::fromValue(&testProfiles));
                    QTcpServer silentProxy;
                    if (!silentProxy.listen(QHostAddress::LocalHost)) return fail("Cannot start silent proxy");
                    auto* protocolBox = window->findChild<QObject*>("generalProxyType");
                    auto* hostField = window->findChild<QObject*>("generalProxyHost");
                    auto* portField = window->findChild<QObject*>("generalProxyPort");
                    auto* probeButton = window->findChild<QObject*>("testGeneralProxy");
                    auto* probeDialog = window->findChild<QObject*>("generalProxyTestDialog");
                    if (!protocolBox || protocolBox->property("count").toInt() != 4 ||
                        !hostField || !portField || !probeButton || !probeDialog)
                        return fail("Incomplete general proxy form");
                    hostField->setProperty("text", "127.0.0.1");
                    portField->setProperty("text", QString::number(silentProxy.serverPort()));
                    QCoreApplication::processEvents();
                    if (!QMetaObject::invokeMethod(probeButton, "click") || !probeDialog->property("pending").toBool())
                        return fail("General proxy test did not start");
                    QCoreApplication::processEvents();
                    auto* probeTitle = probeDialog->findChild<QObject*>("generalProxyTestTitle");
                    auto* probeBar = probeDialog->findChild<QObject*>("generalProxyBar");
                    if (!probeTitle || probeTitle->property("text").toString() != QCoreApplication::translate("Main", "Testing proxy…") ||
                        !probeBar || !probeBar->property("indeterminate").toBool() ||
                        !QMetaObject::invokeMethod(probeDialog, "reject"))
                        return fail("Missing translated general proxy test progress or cancel");
                    QElapsedTimer probeTimer;
                    probeTimer.start();
                    while (probeDialog->property("pending").toBool() && probeTimer.elapsed() < 4000)
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
                    if (probeDialog->property("pending").toBool() || !testProfiles.profiles().isEmpty())
                        return fail("Cancelling a draft proxy test did not release its form");
                    window->setProperty("streaming",QVariant::fromValue(static_cast<QObject*>(nullptr)));
                }
                {
                    auto* reset = window->findChild<QObject*>("resetLocalDialog");
                    auto* field = window->findChild<QObject*>("resetLocalText");
                    auto* confirm = window->findChild<QObject*>("resetLocalConfirm");
                    if (!reset || !field || !confirm || !QMetaObject::invokeMethod(reset, "ask", Q_ARG(QVariant, true)))
                        return fail("Missing local profile confirmation");
                    QCoreApplication::processEvents();
                    field->setProperty("text", "MegaBasterd");
                    if (confirm->property("enabled").toBool()) return fail("Partial reset confirmation accepted");
                    QMetaObject::invokeMethod(reset, "close");
                    QCoreApplication::processEvents();
                    if (preferences.resetScope()) return fail("Reset was not cancelled");
                }
                if (!clickItem(window->findChild<QQuickItem*>("automationTab")) ||
                    window->property("page").toInt() != 7)
                    return fail("Automation tab unavailable");
                quickWindow->grabWindow();
                const auto find = [](auto& self, QQuickItem* parent, const QString& name) -> QQuickItem* {
                    if (parent->objectName() == name) return parent;
                    for (auto* child : parent->childItems())
                        if (auto* item = self(self, child, name)) return item;
                    return nullptr;
                };
                for (int i = 0; i < mb2::desktop::Automation::Count; ++i) {
                    const auto field = [&](const char* name) {
                        return find(find, quickWindow->contentItem(), QString::fromLatin1(name) + QString::number(i));
                    };
                    auto* toggle = field("automationEnabled");
                    auto* value = field("automationValue");
                    auto* test = field("automationTest");
                    auto* save = field("automationSave");
                    if (!toggle || !value || !test || !save || !value->isVisible() || value->width() < 140 ||
                        toggle->property("checked").toBool() || test->isEnabled() || save->isEnabled())
                        return fail("Wrong initial automation state");
                    value->setProperty("text", mb2::desktop::Automation::command(i) ? "\"program with spaces\" argument" : "https://example.test/fixture");
                    if (!test->isEnabled() || !save->isEnabled()) return fail("Valid automation rejected");
                    value->setProperty("text", "");
                }
                if (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath("automation-spanish.png")))
                    return fail("Could not save automation settings");
                window->setProperty("page", 0);
                quickWindow->resize(previousSize);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
            }
            {
                auto* reader = preferences.dlc();
                auto* consent = window->findChild<QObject*>("consentDlc");
                auto* pick = window->findChild<QQuickItem*>("pickDlc");
                auto* cancel = window->findChild<QQuickItem*>("cancelDlc");
                auto* confirm = window->findChild<QQuickItem*>("openDlc");
                auto* addButton = qobject_cast<QQuickItem*>(destinationButton);
                const auto input = "draft\ndlc://" + QString::fromLatin1(dlc_test::container);
                const auto expected = "draft\n" + dlc_test::fileLink + "\n" + dlc_test::folderLink;
                reader->setLookup(dlc_test::service);
                if (!consent || !pick || !openDownload() || !pick->isVisible())
                    return fail("DLC picker missing in the download editor");
                linkField->setProperty("text", input);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!clickItem(addButton) || !consent->property("visible").toBool() || reader->busy())
                    return fail("DLC opened without waiting for consent");
                if (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath("dlc-spanish.png")))
                    return fail("Could not save the DLC dialog");
                quickWindow->grabWindow();
                if (!clickItem(cancel) || reader->busy() || linkField->property("text") != input ||
                    !clickItem(addButton)) return fail("Declining DLC lookup discarded the draft");
                quickWindow->grabWindow();
                if (!clickItem(confirm) || !waitForIdle(*reader, &mb2::desktop::DlcImporter::busyChanged) ||
                    linkField->property("text") != expected || controller.rowCount())
                    return fail("Opening a DLC did not leave the links for review");
                if (!clickItem(cancelDraft)) return fail("Cannot close a DLC draft");
                QFile local(directory.filePath("drop.dlc"));
                if (!local.open(QIODevice::WriteOnly) || local.write(dlc_test::container) != dlc_test::container.size())
                    return fail("Cannot prepare the DLC drop test");
                local.close();
                QMimeData data;
                data.setUrls({QUrl::fromLocalFile(local.fileName())});
                QDragEnterEvent enter(QPoint{400, 200}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &enter);
                QDropEvent drop(QPointF{400, 200}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &drop);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!drop.isAccepted() || !consent->property("visible").toBool() || !clickItem(confirm) ||
                    !waitForIdle(*reader, &mb2::desktop::DlcImporter::busyChanged) ||
                    linkField->property("text") != dlc_test::fileLink + "\n" + dlc_test::folderLink ||
                    controller.rowCount() || !clickItem(cancelDraft))
                    return fail("A dropped DLC did not populate the download editor");
            }
            preferences.setAppearance(1);
            QCoreApplication::processEvents();
            if (!capturePath.isEmpty() &&
                !quickWindow->grabWindow().save(output.filePath(QStringLiteral("transfers-spanish-dark.png")))) {
                return fail("Could not capture the Spanish transfer screen");
            }
            if (!capturePath.isEmpty()) {
                const auto initialSize = quickWindow->size();
                const auto ratesFit = [&] {
                    quickWindow->grabWindow();
                    const auto* tabs = window->findChild<QQuickItem*>("transferTabs");
                    if (!tabs) return false;
                    for (const auto& direction : {QByteArray("download"), QByteArray("upload")}) {
                        const auto* title = window->findChild<QQuickItem*>(direction + "TabTitle");
                        const auto* rate = window->findChild<QQuickItem*>(direction == "download" ?
                            "globalDownloadSpeed" : "globalUploadSpeed");
                        const auto* tab = window->findChild<QQuickItem*>(direction + "sTab");
                        if (!title || !rate || !tab || !tab->isAncestorOf(rate) || !rate->isVisible() ||
                            rate->property("text").toString() != controller.speedText(0) ||
                            rate->property("truncated").toBool() || title->property("truncated").toBool()) return false;
                        const auto rect = [tabs](const QQuickItem* item) {
                            return item->mapRectToItem(tabs, item->boundingRect());
                        };
                        const auto bounds = tabs->boundingRect().adjusted(-1, -1, 1, 1);
                        if (!bounds.contains(rect(tab)) || !rect(tab).contains(rect(rate)) ||
                            !rect(tab).contains(rect(title)) || rect(title).intersects(rect(rate))) return false;
                    }
                    return true;
                };
                if (!ratesFit()) return fail("Transfer rates are outside the corresponding tabs");
                preferences.setZoomPercent(150);
                quickWindow->resize(1000, 660);
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath("rates-dark-150.png")) || !ratesFit())
                    return fail("Transfer rates are clipped at maximum zoom");
                if (!clickItem(newDownload) || !downloadEditor->property("visible").toBool() ||
                    !linkField->property("activeFocus").toBool())
                    return fail("New download did not focus the editor at maximum zoom");
                auto* submit = qobject_cast<QQuickItem*>(destinationButton);
                auto* field = qobject_cast<QQuickItem*>(linkField);
                const auto fits = [quickWindow](const QQuickItem* control) {
                    return control && control->isVisible() &&
                        QRectF(QPointF{}, quickWindow->size()).contains(
                            control->mapRectToScene(QRectF(QPointF{}, control->size())));
                };
                if (!quickWindow->grabWindow().save(output.filePath("new-download-dark-150.png")) ||
                    !fits(submit) || !fits(field) || !fits(cancelDraft))
                    return fail("The new download editor overflowed at maximum zoom");
                if (!clickItem(cancelDraft) || downloadEditor->property("visible").toBool())
                    return fail("The cancel action did not dismiss the download editor");
                preferences.setZoomPercent(100);
                quickWindow->resize(initialSize);
                QCoreApplication::processEvents();
            }
            preferences.setAppearance(2);
            if (!capturePath.isEmpty()) {
                QKeyEvent shortcut(QEvent::KeyPress, Qt::Key_L, Qt::ControlModifier);
                QCoreApplication::sendEvent(quickWindow, &shortcut);
                QKeyEvent release(QEvent::KeyRelease, Qt::Key_L, Qt::ControlModifier);
                QCoreApplication::sendEvent(quickWindow, &release);
                QCoreApplication::processEvents();
                if (!downloadEditor->property("visible").toBool() || !linkField->property("activeFocus").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("new-download-spanish.png")))
                    return fail("Ctrl+L did not open the new download dialog");
                const auto initialSizeForDownload = quickWindow->size();
                auto* viewport = window->findChild<QQuickItem*>("linkViewport");
                const auto dragFrom = [&](QPointF from, QPointF delta) {
                    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseMove, QEvent::MouseButtonRelease}) {
                        const auto point = type == QEvent::MouseButtonPress ? from : from + delta;
                        QMouseEvent mouse{type, point, point, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier};
                        QCoreApplication::sendEvent(quickWindow, &mouse);
                        QCoreApplication::processEvents();
                    }
                    quickWindow->grabWindow();
                    return true;
                };
                const auto dragCorner = [&](QObject* editor, QPointF delta, bool topLeft = false) {
                    auto* bg = editor->property("background").value<QQuickItem*>();
                    if (!bg) return false;
                    const auto from = bg->mapToScene(topLeft ? QPointF{9, 9} : QPointF{bg->width() - 9, bg->height() - 9});
                    return dragFrom(from, delta);
                };
                const auto moveDialog = [&](QObject* editor, const char* name, QPointF margin) {
                    auto* title = editor->findChild<QQuickItem*>(QString::fromLatin1(name));
                    auto* bg = editor->property("background").value<QQuickItem*>();
                    if (!title || !bg || !title->isVisible()) return false;
                    const auto rect = [&] { return bg->mapRectToScene(QRectF({}, bg->size())); };
                    const auto original = rect();
                    const auto move = [&](QPointF delta, QPointF expected) {
                        dragFrom(title->mapToScene(title->boundingRect().center()), delta);
                        return rect().size() == original.size() && (rect().topLeft() - expected).manhattanLength() < 1.5;
                    };
                    const QPointF limit{quickWindow->width() - original.width() - margin.x(),
                                        quickWindow->height() - original.height() - margin.y()};
                    return move({-3000, -3000}, margin) && move({3000, 3000}, limit) &&
                           move(original.topLeft() - limit, original.topLeft());
                };
                if (!moveDialog(downloadEditor, "downloadMoveArea", {12, 12}))
                    return fail("Dragging the download title changed its size or escaped the window");
                if (!viewport) return fail("Missing download editor viewport");
                const auto initial = viewport->size();
                if (!dragCorner(downloadEditor, {100, 110}) || viewport->width() < initial.width() + 95 ||
                    viewport->height() < initial.height() + 105) {
                    qWarning() << "Resize failed" << initial << viewport->size() << downloadEditor->property("requested");
                    return fail("Growing the download editor did not enlarge the text area");
                }
                const auto expanded = viewport->size();
                QStringList samples;
                for (int i = 1; i <= 45; ++i)
                    samples << QStringLiteral("https://mega.nz/file/Demo%1#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")
                        .arg(i, 4, 10, QLatin1Char('0'));
                const auto draft = samples.join(u'\n');
                linkField->setProperty("text", draft);
                linkField->setProperty("cursorPosition", 0);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (linkField->property("detected").toInt() != samples.size() ||
                    viewport->property("contentHeight").toReal() <= viewport->height() ||
                    viewport->size() != expanded ||
                    !quickWindow->grabWindow().save(output.filePath("new-download-expanded.png")))
                    return fail("Long input should scroll within the resized editor");
                auto* flick = viewport->property("contentItem").value<QQuickItem*>();
                if (!flick) return fail("Missing download editor scroll area");
                const auto beforeWheel = flick->property("contentY").toReal();
                const auto center = viewport->mapToScene(viewport->boundingRect().center());
                QWheelEvent wheel{center, center, {}, QPoint{0, -120}, Qt::NoButton, Qt::NoModifier,
                                  Qt::NoScrollPhase, false};
                QCoreApplication::sendEvent(quickWindow, &wheel);
                QElapsedTimer scrollWait;
                scrollWait.start();
                while (flick->property("contentY").toReal() <= beforeWheel && scrollWait.elapsed() < 500) {
                    QCoreApplication::processEvents();
                    QThread::msleep(5);
                }
                if (flick->property("contentY").toReal() <= beforeWheel)
                    return fail("Mouse wheel did not scroll the resized link list");
                if (!dragCorner(downloadEditor, {-450, -370}) || viewport->height() >= initial.height() ||
                    viewport->height() < 77 || linkField->property("text").toString() != draft)
                    return fail("Shrinking the download editor lost the text or hid the field");
                preferences.setZoomPercent(150);
                quickWindow->resize(1000, 660);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                const auto small = viewport->size();
                if (!dragCorner(downloadEditor, {-90, -90}, true) || viewport->width() < small.width() + 57 ||
                    viewport->height() < small.height() + 57 || linkField->property("text").toString() != draft ||
                    !quickWindow->grabWindow().save(output.filePath("new-download-resize-150.png")))
                    return fail("Dragging at 150 percent lost text or applied an incorrect scale");
                if (!moveDialog(downloadEditor, "downloadMoveArea", {18, 18}) ||
                    linkField->property("text").toString() != draft)
                    return fail("Moving the download dialog at 150 percent lost text or escaped the window");
                preferences.setZoomPercent(100);
                quickWindow->resize(initialSizeForDownload);
                QCoreApplication::processEvents();
                QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWindow, &escape);
                QKeyEvent escaped(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWindow, &escaped);
                QCoreApplication::processEvents();
                if (downloadEditor->property("visible").toBool())
                    return fail("Escape did not dismiss the download editor");
                if (!clickItem(window->findChild<QQuickItem*>("megaDoctorNav")))
                    return fail("Cannot open MegaDoctor");
                quickWindow->grabWindow();
                auto* renewChoice = window->findChild<QQuickItem*>("saveOnLogin");
                if (window->findChild<QQuickItem*>("addAccount") ||
                    !QMetaObject::invokeMethod(window, "openUploadLogin"))
                    return fail("Duplicate Add account action or unavailable upload login");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!renewChoice || renewChoice->property("checked").toBool() || !clickItem(renewChoice) ||
                    !renewChoice->property("checked").toBool()) return fail("Cannot opt in to a saved login");
                mb2::desktop::AccountTest::needPin(account, true);
                const auto visibleLogin = [&] {
                    const QRectF screen{QPointF{}, quickWindow->size()};
                    for (auto name : {"accountPicker", "accountEmail", "accountPassword", "accountPin",
                                      "saveOnLogin", "accountSignIn", "accountRestore"}) {
                        auto* item = window->findChild<QQuickItem*>(name);
                        if (!item || !item->isVisible()) return false;
                        const auto bounds = item->mapRectToScene(item->boundingRect());
                        if (bounds.isEmpty() || !screen.contains(bounds)) {
                            qWarning() << "Login outside screen" << name << bounds << screen;
                            return false;
                        }
                        for (auto* view = item->parentItem(); view; view = view->parentItem()) {
                            if (view->clip() && !view->mapRectToScene(view->boundingRect()).contains(bounds)) {
                                qWarning() << "Login clipped" << name << bounds << view;
                                return false;
                            }
                        }
                    }
                    return !window->findChild<QQuickItem*>("importAccountsButton")->isVisible();
                };
                const QSize normalSize{1920, 1080};
                preferences.setZoomPercent(150);
                quickWindow->resize(quickWindow->minimumSize());
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                QEventLoop animateSwitch;
                QTimer::singleShot(230, &animateSwitch, &QEventLoop::quit);
                animateSwitch.exec();
                if (!renewChoice->property("checked").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("session-zoom-spanish.png")) || !visibleLogin())
                    return fail("MFA clipped a login control or lost the session choice at 150%");
                preferences.setZoomPercent(100);
                quickWindow->resize(normalSize);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!quickWindow->grabWindow().save(output.filePath("session-spanish.png")) || !visibleLogin() ||
                    !clickItem(window->findChild<QQuickItem*>("accountPicker")) || renewChoice->property("checked").toBool())
                    return fail("Leaving the login page leaked the session choice");
                mb2::desktop::AccountTest::needPin(account, false);
                window->setProperty("page", 0);
                mb2::desktop::AccountTest::setExample(account, true, 1);
                preferences.setFreezeUploads(true);
                QFile cleanupSource(directory.filePath("Movie.mkv"));
                if (!cleanupSource.open(QIODevice::NewOnly | QIODevice::WriteOnly) || !cleanupSource.resize(1048576))
                    return fail("Could not create disposable upload");
                cleanupSource.close();
                account.uploadQueue()->setLimit(1); // Pause and restart one active row with three siblings still queued.
                mb2::desktop::AccountTest::stage(account, cleanupSource.fileName());
                preferences.setFreezeUploads(false);
                auto* tabs = window->findChild<QObject*>(QStringLiteral("transferTabs"));
                auto* pending = window->findChild<QObject*>(QStringLiteral("pendingUploads"));
                QCoreApplication::processEvents();
                auto* appendFiles = window->findChild<QObject*>(QStringLiteral("chooseUploadFiles"));
                if (!appendFiles || !appendFiles->property("enabled").toBool() ||
                    !tabs || !pending || tabs->property("currentIndex").toInt() != 1 ||
                    tabs->property("count").toInt() != 2 || !pending->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("pending-spanish.png"))))
                    return fail("Could not capture inline pending uploads");
                {
                    auto progress = mb2::desktop::AccountTest::previewParts(account);
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    const auto* rows = window->findChild<QQuickItem*>("preparingUploadParts");
                    if (!quickWindow->grabWindow().save(output.filePath("split-progress-spanish.png")) ||
                        !rows || !rows->isVisible() || rows->property("count").toInt() != 3) {
                        qWarning() << "Split model" << account.uploadQueue()->splitRows()->rowCount() << rows
                                   << (rows ? rows->property("count") : QVariant{});
                        return fail("Missing split progress rows");
                    }
                }
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                if (account.uploadQueue()->splitRows()->rowCount()) return fail("Stale split progress rows");
                const auto beforeReset = mb2::desktop::AccountTest::blockUntilStopped(account);
                account.uploadQueue()->suspend(false);
                QCoreApplication::processEvents();
                const auto visibleChild = [](auto& self, QQuickItem* parent, const QString& name) -> QQuickItem* {
                    if (parent->objectName() == name && parent->isVisible()) return parent;
                    for (auto* child : parent->childItems())
                        if (auto* item = self(self, child, name)) return item;
                    return nullptr;
                };
                auto* uploadJobs = account.uploadQueue();
                if (account.uploading() || !uploadJobs->hasFrozen() || uploadJobs->count() != 4 ||
                    !visibleChild(visibleChild, quickWindow->contentItem(), "pendingVideoBadges0") ||
                    !quickWindow->grabWindow().save(output.filePath("frozen-uploads-spanish.png")))
                    return fail("New uploads escaped the initial hold");
                {
                    mb2::desktop::DesktopTray tray{quickWindow};
                    tray.requestExit();
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    const auto* count = window->findChild<QObject*>("exitUploads");
                    const auto* exitTitle = window->findChild<QObject*>("exitQuestion");
                    if (!exitTitle || exitTitle->property("text").toString() != QStringLiteral("¿Salir de MegaBasterd2?"))
                        return fail("The exit prompt was not translated");
                    if (!window->property("confirmingExit").toBool() || !count || count->property("amount").toInt() != 4 ||
                        !quickWindow->grabWindow().save(output.filePath("exit-uploads-spanish.png")) ||
                        !clickItem(window->findChild<QQuickItem*>("cancelExit")) ||
                        window->property("closingAfterWork").toBool() || window->property("confirmingExit").toBool() ||
                        uploadJobs->count() != 4 || !uploadJobs->hasFrozen())
                        return fail("Cancelling Exit changed the frozen uploads");
                    tray.requestExit();
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    if (!window->property("confirmingExit").toBool() ||
                        !clickItem(window->findChild<QQuickItem*>("cancelExit")) || !quickWindow->isVisible())
                        return fail("A cancelled exit blocked subsequent tray commands");
                }
                uploadJobs->suspend(true);
                if (!clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "resumePending1")) ||
                    uploadJobs->data(uploadJobs->index(1), uploadJobs->roleNames().key("held")).toBool() ||
                    !uploadJobs->hasFrozen() || !clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "unfreezeAll")) ||
                    uploadJobs->hasFrozen() || !uploadJobs->suspended() || account.uploading())
                    return fail("Unfreezing uploads changed other holds or the global pause");
                uploadJobs->suspend(false);
                QCoreApplication::processEvents();
                auto* summaryLabel = visibleChild(visibleChild, quickWindow->contentItem(), "queueSummary");
                auto* policy = window->findChild<QObject*>("toggleUploadCleanup");
                auto* uploadActions = window->findChild<QObject*>("uploadActions");
                const auto changeDeletion = [&] {
                    // Unfreezing replaces a pending delegate with an active one.
                    // Hit-test only after Qt Quick has actually laid out the row.
                    const auto center = [](QQuickItem* item) {
                        return item ? item->mapToScene(item->boundingRect().center()) : QPointF{-1, -1};
                    };
                    const auto before = center(visibleChild(visibleChild, quickWindow->contentItem(), "activeUploadMenu0"));
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    auto* button = visibleChild(visibleChild, quickWindow->contentItem(), "activeUploadMenu0");
                    const auto after = center(button);
                    if (before != after) qInfo() << "Upload menu layout" << before << after;
                    if (!policy || !uploadActions || !button || !button->isEnabled() ||
                        !quickWindow->contentItem()->boundingRect().contains(after) || !clickItem(button) ||
                        !uploadActions->property("visible").toBool() || !policy->property("enabled").toBool() ||
                        !QMetaObject::invokeMethod(policy, "triggered")) {
                        qWarning() << "Upload menu" << after << (button && button->isEnabled())
                                   << (uploadActions && uploadActions->property("visible").toBool())
                                   << (policy && policy->property("enabled").toBool())
                                   << account.uploadCleanup().contains("id");
                        return false;
                    }
                    QMetaObject::invokeMethod(uploadActions, "close");
                    QCoreApplication::processEvents();
                    return true;
                };
                if (account.uploadCleanup().value("enabled").toBool() || !changeDeletion())
                    return fail("No per-upload deletion menu or unsafe default");
                QElapsedTimer badgeTimer;
                badgeTimer.start();
                while (!account.uploadCleanup().value("enabled").toBool() && badgeTimer.elapsed() < 2000)
                    QCoreApplication::processEvents();
                mb2::desktop::AccountTest::setUploadRate(account, 1048576);
                QCoreApplication::processEvents();
                const auto capacity = visibleChild(visibleChild, quickWindow->contentItem(), "transferCapacity");
                if (!capacity || capacity->property("text").toString() != "3 conexiones")
                    return fail("Expected observed connection count only");
                const auto badge = visibleChild(visibleChild, quickWindow->contentItem(), "uploadDeletionTag");
                const auto speed = visibleChild(visibleChild, quickWindow->contentItem(), "transferSpeed");
                if (!visibleChild(visibleChild, quickWindow->contentItem(), "activeVideoBadges") ||
                    !badge || badge->property("text").toString() != "Se borrará al terminar" ||
                    !speed || speed->property("text").toString() != controller.speedText(1048576) ||
                    !quickWindow->grabWindow().save(output.filePath("upload-cleanup-spanish.png")))
                    return fail("Deletion badge or per-upload speed missing");
                if (!changeDeletion() || account.uploadCleanup().value("enabled").toBool() ||
                    !cleanupSource.exists() || visibleChild(visibleChild, quickWindow->contentItem(), "uploadDeletionTag"))
                    return fail("Revoking deletion did not protect the local file");
                account.pauseUpload(true);
                QCoreApplication::processEvents();
                if (!summaryLabel || !summaryLabel->property("text").toString().startsWith("0 en curso  /  1 en pausa"))
                    return fail("Paused upload counted as running");
                account.pauseUpload(false);
                QCoreApplication::processEvents();
                if (!summaryLabel->property("text").toString().startsWith("1 en curso  /  "))
                    return fail("Resumed upload counted as paused");
                // Let Qt lay out the newly added header row before hit-testing the button.
                quickWindow->grabWindow();
                if (!clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "restartActiveUpload0")))
                    return fail("Missing active restart button");
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath("reset-active-upload-spanish.png")))
                    return fail("Missing active restart preview");
                account.uploadQueue()->suspend(true);
                if (!clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "confirmRestartUpload")))
                    return fail("Missing active restart confirmation");
                QElapsedTimer resetTime;
                resetTime.start();
                while (account.uploading() && resetTime.elapsed() < 3000) QCoreApplication::processEvents();
                if (account.uploading() || account.queuedUploads() != 4 ||
                    !mb2::desktop::AccountTest::expireDuringUpload(account, beforeReset)) return fail("Lost expired session");
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("recovered-spanish.png"))))
                    return fail("Could not capture interrupted uploads");
                account.uploadQueue()->cancelAll();
                mb2::desktop::AccountTest::stageInterruptedFolder(account);
                QCoreApplication::processEvents();
                if (!clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "resumePending0")))
                    return fail("Cannot open a partially uploaded folder");
                QCoreApplication::processEvents();
                auto* hint = window->findChild<QObject*>("uploadRecoveryHint");
                auto* resumeFolder = visibleChild(visibleChild, quickWindow->contentItem(), "confirmRestartUpload");
                if (!hint || hint->property("text").toString() != QCoreApplication::translate(
                        "QueueView", "Saved items to check in MEGA: %1. If they match, only the remaining files will be uploaded.").arg(3) ||
                    !resumeFolder || resumeFolder->property("text").toString() !=
                        QCoreApplication::translate("QueueView", "Resume") ||
                    !quickWindow->grabWindow().save(output.filePath("recover-folder-spanish.png")) ||
                    !clickItem(resumeFolder) || account.queuedUploads() != 1 || account.uploading())
                    return fail("Cannot review confirmed folder members or resume while paused");
                account.uploadQueue()->cancelAll();
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                mb2::desktop::AccountTest::stageInterruptedFolder(account, true);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "resumePending0")))
                    return fail("Missing resume action for a published file");
                QCoreApplication::processEvents();
                if (!hint->property("text").toString().contains("sin volver a enviarlo")) {
                    qWarning() << "Recovery hint:" << hint->property("text");
                    return fail("Expected a verification-only action for the published file");
                }
                if (!quickWindow->grabWindow().save(output.filePath("recover-file-spanish.png")) ||
                    !clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "confirmRestartUpload")) ||
                    account.queuedUploads() != 1 || account.uploading())
                    return fail("Cannot verify a published file after an interruption");
                account.uploadQueue()->cancelAll();
                {
                    using namespace mb2::desktop;
                    using namespace mb2::mega_service;
                    QList<QUrl> folders;
                    for (int i = 0; i < 4; ++i) {
                        QDir group(directory.filePath(QStringLiteral("Travel-%1").arg(i + 1)));
                        if (!group.mkpath("Photos")) return fail("Cannot stage folder preview");
                        for (const auto& member : {"Photos/Sea.jpg", "Notes.txt"}) {
                            QFile f(group.filePath(member));
                            if (!f.open(QIODevice::NewOnly | QIODevice::WriteOnly) || !f.resize(1048576))
                                return fail("Cannot stage member preview");
                        }
                        for (int n = 0; n < 8; ++n) {
                            QFile extra(group.filePath(QStringLiteral("waiting%1.txt").arg(n)));
                            if (!extra.open(QIODevice::NewOnly | QIODevice::WriteOnly) || extra.write("file") != 4)
                                return fail("Cannot stage waiting folder member");
                        }
                        folders.push_back(QUrl::fromLocalFile(group.path()));
                    }
                    const auto previous = account.needsShutdown();
                    AccountTest::setFolderFixture(account, [](const auto&, auto&, const auto&, mb2::core::StopToken stop) {
                        QElapsedTimer clock;
                        clock.start();
                        while (!stop.stop_requested() && clock.elapsed() < 6000) QThread::msleep(5);
                        AccountUploadResult reply{{AccountStatus::cancelled}};
                        reply.sessionOpen = true;
                        return reply;
                    });
                    uploadJobs->setLimit(3, 32);
                    uploadJobs->suspend(false);
                    account.uploadBatch(folders, {}, false, 0);
                    QElapsedTimer clock;
                    clock.start();
                    auto ready = [&] {
                        if (uploadJobs->running() != 3 || uploadJobs->count() != 1) return false;
                        for (const auto& value : uploadJobs->activeWorkers()) {
                            const auto* job = value.value<AccountController*>();
                            if (!job || job->uploadMembers().size() != 2 || job->memberCount() != 10 ||
                                job->uploadMembers().front().toMap().value("grantedSlots").toInt() < 1 ||
                                job->folderMember(9).value("active").toBool() || job->uploadProgress() <= 0) return false;
                        }
                        return true;
                    };
                    while (!ready() && clock.elapsed() < 3500) {
                        QCoreApplication::processEvents();
                        QThread::msleep(2);
                    }
                    quickWindow->grabWindow();
                    const auto* children = visibleChild(visibleChild, quickWindow->contentItem(), "folderUploadMembers0");
                    const auto* folderBadge = visibleChild(visibleChild, quickWindow->contentItem(), "uploadType0");
                    const auto* waitingBadge = visibleChild(visibleChild, quickWindow->contentItem(), "pendingUploadType0");
                    if (!folderBadge || !folderBadge->property("folder").toBool() ||
                        !waitingBadge || waitingBadge->property("symbol").toString() != "folder")
                        return fail("Active or queued folder appears as an ordinary file");
                    if (!ready() || !children || children->height() < 108 || children->property("count").toInt() != 10 ||
                        children->property("contentHeight").toDouble() <= children->height() ||
                        !quickWindow->grabWindow().save(output.filePath("parallel-folders-spanish.png")))
                        return fail("Expected three folder rows with two live children each and one folder pending");
                    auto* middle = uploadJobs->activeWorkers()[1].value<AccountController*>();
                    middle->pauseUpload(true);
                    QCoreApplication::processEvents();
                    // Retranslate the existing delegates with one paused parallel worker.
                    const auto refreshLanguage = [&] {
                        engine.retranslate();
                        emit account.localizedDetailsChanged();
                        for (auto* session : account.findChildren<AccountController*>())
                            emit session->localizedDetailsChanged();
                        QCoreApplication::processEvents();
                    };
                    auto* activity = window->findChild<QObject*>(QStringLiteral("queueActivity"));
                    if (!activity || !application.removeTranslator(&translator)) return fail("Missing queue translator");
                    refreshLanguage();
                    if (middle->message() != QStringLiteral("Paused") ||
                        activity->property("text").toString() != QStringLiteral("Uploading folder…"))
                        return fail("Active upload retained Spanish status after switching to English");
                    if (!application.installTranslator(&translator)) return fail("Could not restore Spanish");
                    refreshLanguage();
                    if (middle->message() != QStringLiteral("En pausa") ||
                        activity->property("text").toString() != QStringLiteral("Subiendo carpeta…") || !ready())
                        return fail("Active upload did not return to Spanish in place");
                    if (uploadJobs->activeCount() != 2 || account.uploadPaused() ||
                        !summaryLabel->property("text").toString().startsWith("2 en curso  /  1 en pausa  /  1 en cola"))
                        return fail("Folder pause propagated to siblings or miscounted a nested row");
                    uploadJobs->suspend(true);
                    uploadJobs->suspend(false);
                    if (uploadJobs->activeCount() != 2 || !middle->uploadPaused()) return fail("Individual folder hold lost");
                    uploadJobs->suspend(true);
                    const auto findVisible = [&](const QString& name) {
                        return visibleChild(visibleChild, quickWindow->contentItem(), name);
                    };
                    if (!clickItem(findVisible("cancelAllUploads")) || !findVisible("cancelAllQuestion") ||
                        !findVisible("cancelAllQuestion")->property("text").toString().contains("(4)") ||
                        !quickWindow->grabWindow().save(output.filePath("cancel-folders-spanish.png")) ||
                        !clickItem(findVisible("keepTransfers")) || uploadJobs->running() != 3 || uploadJobs->count() != 1 ||
                        !clickItem(findVisible("cancelAllUploads")) || !clickItem(findVisible("confirmCancelUploads")))
                        return fail("Upload cancellation needs an explicit confirmation for all four folders");
                    clock.restart();
                    while (uploadJobs->running() && clock.elapsed() < 2500) QCoreApplication::processEvents();
                    if (uploadJobs->running() || uploadJobs->count() || !account.uploadMembers().empty())
                        return fail("Folder cancellation left children running");
                    AccountTest::clearFolderFixture(account, previous);
                    if (!waitForIdle(controller) || controller.history()->rowCount() != 3)
                        return fail("Cancelled folders must keep a separate result for each started upload");
                    auto* history = controller.history();
                    const auto origin = history->roleNames().key("downloadOrigin");
                    for (int i = 0; i < history->rowCount(); ++i)
                        if (history->index(i, 0).data(origin).toInt() != static_cast<int>(mb2::persistence::DownloadOrigin::folder))
                            return fail("A cancelled folder lost its type in History");
                    controller.dismissFinished(2);
                    if (!waitForIdle(controller) || controller.rowCount() || controller.history()->rowCount() != 3)
                        return fail("Dismissing uploads also removed the folder history");
                    controller.clearHistory();
                    if (!waitForIdle(controller) || controller.history()->rowCount())
                        return fail("Could not clear the folder fixtures");
                    std::cout << "Three folder rows with two nested files each, fourth queued, isolated pause and cancellation passed\n";
                }
                tabs->setProperty("currentIndex", 0);
                mb2::desktop::AccountTest::setExample(account, false);
                window->setProperty("page", 2);
                auto* importDialog = window->findChild<QObject*>(QStringLiteral("importAccountsDialog"));
                auto* importButton = window->findChild<QObject*>(QStringLiteral("importAccountsButton"));
                auto* accountLines = window->findChild<QObject*>(QStringLiteral("accountLines"));
                if (QGuiApplication::platformName() != QStringLiteral("offscreen")) return fail("Offscreen capture required");
                QString demoRows;
                for (int i = 0; i < 250; ++i)
                    demoRows += QStringLiteral("user%1@example.test#demo%1\n").arg(i, 3, 10, QLatin1Char('0'));
                QGuiApplication::clipboard()->setText(demoRows);
                if (!importDialog || !importButton || !accountLines || !QMetaObject::invokeMethod(importButton, "clicked") ||
                    !QMetaObject::invokeMethod(accountLines, "paste")) return fail("Could not display the account preview");
                QCoreApplication::processEvents();
                if (accountBook.count() != 250 ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("import-spanish.png"))))
                    return fail("Could not capture account preview");
                QMetaObject::invokeMethod(importDialog, "close");
                QCoreApplication::processEvents();
                if (accountBook.count()) return fail("Discarded accounts remained in the preview");
                mb2::desktop::AccountTest::setExample(account, true);
                mb2::desktop::AccountTest::exampleDrive(account, true);
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("drive-spanish.png"))))
                    return fail("Could not capture Cloud Drive");
                auto* share = window->findChild<QObject*>(QStringLiteral("linkConfirmation"));
                if (!share || !QMetaObject::invokeMethod(share, "show", Q_ARG(QVariant, account.folderRevision()),
                    Q_ARG(QVariant, QVariantList({0, 1})), Q_ARG(QVariant, QStringList({"Fotos", "Manual.pdf"})),
                    Q_ARG(QVariant, false))) return fail("Could not open sharing preview");
                QCoreApplication::processEvents();
                if (!share->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("share-spanish.png"))))
                    return fail("Could not capture sharing preview");
                QMetaObject::invokeMethod(share, "close");
                QCoreApplication::processEvents();
                mb2::desktop::AccountTest::exampleDrive(account, false);
                auto* batch = window->findChild<QObject*>(QStringLiteral("uploadBatchDialog"));
                auto settle = [] {
                    QElapsedTimer timer;
                    timer.start();
                    while (timer.elapsed() < 280) {
                        QCoreApplication::processEvents();
                        QThread::msleep(8);
                    }
                };
                auto* allocation = window->findChild<QObject*>(QStringLiteral("autoAllocation"));
                auto* split = window->findChild<QObject*>(QStringLiteral("splitFiles"));
                auto* queue = account.uploadQueue();
                const auto inspected = [queue] {
                    QElapsedTimer timeout;
                    timeout.start();
                    while (queue->inspecting() && timeout.elapsed() < 4000) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                        QThread::msleep(1);
                    }
                    QCoreApplication::processEvents();
                    return queue->selectionReady() && !queue->selectionText().isEmpty();
                };
                const auto album = directory.filePath(QStringLiteral("Fotos"));
                if (!QDir().mkpath(album + QStringLiteral("/Vacía"))) return fail("Could not create an empty directory");
                const auto more = album + QStringLiteral("/Viaje.jpg");
                const auto photo = album + QStringLiteral("/Costa.jpg");
                if (!QFile::copy(existing, more) || !QFile::copy(existing, photo)) return fail("Could not prepare upload preview");
                queue->inspect({QUrl::fromLocalFile(more + ".absent")});
                if (inspected() || queue->selectionText().isEmpty()) return fail("Missing file passed upload preview");
                queue->inspect({QUrl::fromLocalFile(album)});
                queue->clearSelection();
                QVariant urls = QVariantList{QUrl::fromLocalFile(photo), QUrl::fromLocalFile(more)};
                if (!batch || !allocation || !split ||
                    !QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, urls)))
                    return fail("Could not display the batch upload dialog");
                if (!inspected() || queue->foldersSelected() || !queue->selectionText().contains("14"))
                    return fail("File selection did not report size before confirmation");
                auto* shareUploads = window->findChild<QObject*>(QStringLiteral("shareAfterUpload"));
                if (!shareUploads || !shareUploads->property("checked").toBool()) return fail("New upload did not use publication default");
                shareUploads->setProperty("checked", true);
                allocation->setProperty("checked", true);
                split->setProperty("checked", true);
                settle();
                if (!batch->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("batch-spanish.png"))))
                    return fail("Could not capture batch upload options");
                const auto batchWidth = batch->property("width").toReal();
                if (!dragCorner(batch, {-70, -40}) || batch->property("width").toReal() > batchWidth - 60 ||
                    batch->property("userHeight").toReal() <= 0)
                    return fail("Upload resize grip did not resize the batch dialog");
                const auto resizedWidth = batch->property("width").toReal();
                if (!moveDialog(batch, "uploadMoveArea", {22, 18}) ||
                    !dragCorner(batch, {-30, 0}) || qAbs(batch->property("width").toReal() - resizedWidth + 30) > 1)
                    return fail("Moving or resizing the upload dialog after a move failed");
                batch->setProperty("userPosition", QPointF{-1, -1});
                batch->setProperty("userWidth", 0);
                batch->setProperty("userHeight", 0);
                QMetaObject::invokeMethod(batch, "close");
                preferences.setUploadPublicLinks(false);
                auto* distribute = window->findChild<QObject*>(QStringLiteral("distributeFolders"));
                if (queue->selectionReady() || !queue->selectionText().isEmpty()) return fail("Closed dialog retained upload selection");
                window->setProperty("page", 0);
                tabs->setProperty("currentIndex", 1);
                QCoreApplication::processEvents();
                QMimeData folderDrag;
                folderDrag.setUrls({QUrl::fromLocalFile(album + "/")});
                const auto actions = Qt::CopyAction | Qt::MoveAction;
                QDragEnterEvent folderEnter(QPoint{400, 200}, actions, &folderDrag, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &folderEnter);
                settle();
                auto* frame = window->findChild<QQuickItem*>("localDropFrame");
                if (!frame || !frame->isVisible() || frame->boundingRect() != frame->parentItem()->boundingRect() ||
                    frame->position() != QPointF() || !quickWindow->grabWindow().save(output.filePath("drop-spanish.png")))
                    return fail("File drop indicator is not aligned with the transfer area");
                QDropEvent folderDrop(QPointF{400, 200}, actions, &folderDrag, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &folderDrop);
                if (shareUploads->property("checked").toBool()) return fail("New upload inherited sharing permission");
                if (!distribute || !folderDrop.isAccepted() || folderDrop.dropAction() != Qt::CopyAction)
                    return fail("Dropping a folder in Uploads did not open a copy-only preview");
                if (!inspected() || !queue->foldersSelected() || !batch->property("visible").toBool() ||
                    !queue->selectionText().contains("14")) return fail("Folder summary missing in Uploads");
                allocation->setProperty("checked", true);
                distribute->setProperty("checked", true);
                settle();
                auto* folderRemoval = window->findChild<QObject*>("deleteAfterUpload");
                if (!folderRemoval || !folderRemoval->property("visible").toBool() ||
                    folderRemoval->property("checked").toBool() ||
                    !folderRemoval->property("text").toString().contains("carpetas") ||
                    !folderRemoval->setProperty("checked", true))
                    return fail("Folder cleanup must be translated and opt-in");
                auto* keep = window->findChild<QObject*>("keepTogether");
                if (!keep || !keep->property("visible").toBool() || !allocation->property("checked").toBool() ||
                    split->property("visible").toBool() || !distribute->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("folder-upload-spanish.png"))))
                    return fail("Folder allocation displayed file splitting controls");
                {
                    const auto control = [&](const QString& name) {
                        return visibleChild(visibleChild, quickWindow->contentItem(), name);
                    };
                    const auto mouse = [&](const QString& name, Qt::MouseButton button = Qt::LeftButton) {
                        const auto clicked = clickItem(control(name), button);
                        quickWindow->grabWindow();
                        return clicked;
                    };
                    auto* review = queue->review();
                    auto* name = control("uploadRootName");
                    auto* tree = control("draftUploadTree");
                    auto* start = control("startUpload");
                    if (!name || !tree || !start || name->property("placeholderText").toString() != "Fotos")
                        return fail("Missing inline folder name, tree or submit button");
                    if (!name->setProperty("text", "invalid/name") || start->isEnabled())
                        return fail("Invalid folder name was accepted");
                    if (!name->setProperty("text", QStringLiteral("Madrid")) || queue->remoteRoot() != "Madrid")
                        return fail("Cannot name the folder on MEGA");
                    if (review->rowCount() != 4 || !review->all() ||
                        review->index(2).data().toString() != "Costa.jpg" || !mouse("draftnodeCheck2") || !inspected() ||
                        review->all() || !review->summary().contains("7") || !control("draftnodeCheck0") ||
                        control("draftnodeCheck0")->property("checkState").toInt() != Qt::PartiallyChecked ||
                        !quickWindow->grabWindow().save(output.filePath("upload-review-spanish.png")))
                        return fail("Inline review did not show a partial folder after excluding a file");
                    if (!mouse("draftexpandBranch0") || review->rowCount() != 1 || !review->summary().contains("7") ||
                        !mouse("draftexpandBranch0") || review->rowCount() != 4 ||
                        !mouse("allUploadEntries") || !inspected() || !review->all() ||
                        !mouse("allUploadEntries") || review->any() || start->isEnabled() ||
                        !mouse("draftnodeCheck3", Qt::RightButton) || !mouse("draftkeepBranch") || !inspected() ||
                        !review->summary().contains("7") || !mouse("allUploadEntries") || !inspected() || !review->all())
                        return fail("Inline select all or keep branch failed");
                    if (!mouse("draftnodeCheck2") || !inspected() || !queue->selectionText().contains("7") ||
                        !distribute->property("checked").toBool() || !allocation->property("checked").toBool() ||
                        folderRemoval->property("visible").toBool() || folderRemoval->property("checked").toBool() ||
                        !queue->parkReview())
                        return fail("Applying a subset changed the selected upload options or size");
                    QMetaObject::invokeMethod(batch, "close");
                    const auto late = album + "/late.bin";
                    if (!QFile::copy(existing, late)) return fail("Cannot stage a new file in the reviewed folder");
                    queue->inspect(folderDrag.urls(), true);
                    if (!inspected() || !queue->selectionText().contains("7") || queue->remoteRoot() != "Madrid" ||
                        queue->selectedName() != "Fotos" || !queue->beginReview() ||
                        review->rowCount() != 4 || review->all() || !queue->parkReview() || !QFile::remove(late))
                        return fail("Changing the destination rescanned a reviewed folder");
                    queue->inspect({QUrl::fromLocalFile(photo)}, true);
                    if (inspected()) return fail("Reused an upload review with different source URLs");
                    queue->clearSelection();
                }
                mb2::desktop::AccountTest::setExample(account, false);
                auto* startBatch = window->findChild<QObject*>("startUpload");
                if (!startBatch || !QMetaObject::invokeMethod(appendFiles, "clicked") ||
                    !batch->property("visible").toBool() || startBatch->property("enabled").toBool())
                    return fail("New upload was not reachable before signing in");
                settle();
                auto* dropZone = window->findChild<QQuickItem*>("uploadSourceDrop");
                auto* dropCaption = window->findChild<QQuickItem*>("uploadSourceCaption");
                const auto maxUploadHeight = batch->property("panelHeight").toReal() - 36;
                const auto uploadHeight = batch->property("height").toReal();
                if (std::abs(uploadHeight - std::min(batch->property("preferredHeight").toReal(), maxUploadHeight)) > 1)
                    return fail("New upload should use available height within the main window");
                if (!dropZone || !dropCaption || !dropCaption->isVisible() ||
                    dropCaption->property("horizontalAlignment").toInt() != Qt::AlignHCenter ||
                    dropZone->height() < std::clamp(batch->property("panelHeight").toReal() - 500., 72., 144.) ||
                    !quickWindow->grabWindow().save(output.filePath("empty-upload-spanish.png")))
                    return fail("New upload needs a tall drop target with a centered prompt");
                const auto dropPoint = dropZone->mapToScene(dropZone->boundingRect().center()).toPoint();
                QDragEnterEvent overTarget(dropPoint, actions, &folderDrag, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &overTarget);
                settle();
                if (!overTarget.isAccepted() || !dropZone->property("containsDrag").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("active-upload-drop-spanish.png")))
                    return fail("The upload drop target did not accept a folder");
                QDragLeaveEvent leaveTarget;
                QCoreApplication::sendEvent(window, &leaveTarget);
                settle();
                if (dropZone->property("containsDrag").toBool())
                    return fail("The upload drop target remained active after drag exit");
                QMetaObject::invokeMethod(batch, "close");
                tabs->setProperty("currentIndex", 0);
                QCoreApplication::processEvents();
                QMimeData mixed;
                mixed.setUrls({QUrl::fromLocalFile(album + "/"), QUrl::fromLocalFile(existing)});
                QDragEnterEvent mixedEnter({400, 200}, actions, &mixed, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &mixedEnter);
                QDropEvent mixedDrop(QPointF{400, 200}, actions, &mixed, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &mixedDrop);
                if (!mixedDrop.isAccepted() || mixedDrop.dropAction() != Qt::CopyAction || !inspected() ||
                    !queue->foldersSelected() || tabs->property("currentIndex").toInt() != 1 ||
                    !batch->property("visible").toBool() || startBatch->property("enabled").toBool() ||
                    !queue->selectionText().contains("21"))
                    return fail("Mixed drop before login did not retain both inputs and switch to Uploads");
                QMetaObject::invokeMethod(batch, "close");
                auto* size = window->findChild<QObject*>("uploadPartSize");
                auto* onePart = window->findChild<QObject*>("uploadSinglePart");
                QFile large(directory.filePath("Ejemplo.zip"));
                if (!large.open(QIODevice::WriteOnly) || !large.resize(1048576 * 2 + 11) || !size || !onePart)
                    return fail("Cannot stage split preview");
                large.close();
                mb2::desktop::AccountTest::setExample(account, true);
                {
                    const auto movie = writeContainer(directory);
                    const QStringList expectedLabels{"1080p", "HDR10"};
                    const auto plain = writeVideo(directory);
                    const auto plainTags = mb2::desktop::video::read(plain, {}).labels;
                    QVariant batchInput = QVariantList{QUrl::fromLocalFile(movie), QUrl::fromLocalFile(plain)};
                    if (plainTags.isEmpty() || plainTags == expectedLabels ||
                        !QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, batchInput)) || !inspected())
                        return fail("Cannot prepare two different videos");
                    auto* model = queue->review();
                    const auto correctBadges = [&] {
                        if (model->rowCount() != 2) return false;
                        for (int i = 0; i != 2; ++i) {
                            const auto expected = model->index(i).data().toString() == QFileInfo(movie).fileName() ? expectedLabels : plainTags;
                            auto* badge = visibleChild(visibleChild, quickWindow->contentItem(), "draftVideoLabels" + QString::number(i));
                            if (!badge || badge->property("labels").toStringList() != expected) return false;
                        }
                        return true;
                    };
                    QElapsedTimer multi;
                    multi.start();
                    while (!correctBadges() && multi.elapsed() < 6000) settle();
                    if (!correctBadges()) return fail("Multi-video labels are missing or attached to the wrong file");
                    auto* tree = window->findChild<QQuickItem*>("draftUploadTree");
                    if (!tree) return fail("Missing inline upload tree");
                    if (!quickWindow->grabWindow().save(output.filePath("two-video-badges.png")))
                        return fail("Cannot capture two videos");
                    QVariantList scrollInputs;
                    for (int i = 0; i < 5; ++i) {
                        QFile extraInput(directory.filePath(QStringLiteral("Extra%1.txt").arg(i)));
                        if (!extraInput.open(QIODevice::NewOnly | QIODevice::WriteOnly) || extraInput.write("sample") != 6) return fail("Scroll fixture");
                        scrollInputs.push_back(QUrl::fromLocalFile(extraInput.fileName()));
                    }
                    QVariant moreFiles = scrollInputs;
                    if (!QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, moreFiles)) || !inspected() ||
                        model->rowCount() != 7) return fail("Appending to a video selection failed");
                    batch->setProperty("userHeight", 540);
                    settle();
                    const auto smallHeight = tree->height();
                    auto* scroll = tree->findChild<QQuickItem*>("draftTreeScroll");
                    if (!scroll || !scroll->isVisible() || tree->property("contentHeight").toReal() <= smallHeight ||
                        !QMetaObject::invokeMethod(tree, "positionViewAtEnd")) return fail("No upload tree scrolling");
                    settle();
                    if (tree->property("contentY").toReal() <= tree->property("originY").toReal())
                        return fail("Cannot reach bottom of upload tree");
                    batch->setProperty("userHeight", 1200);
                    settle();
                    if (tree->height() <= smallHeight || scroll->isVisible() ||
                        !quickWindow->grabWindow().save(output.filePath("upload-multi-video.png")))
                        return fail("Upload tree did not grow with the dialog");
                    batch->setProperty("userHeight", 0);
                    allocation->setProperty("checked", false);
                    queue->suspend(true);
                    settle();
                    if (!startBatch->property("enabled").toBool() || !QMetaObject::invokeMethod(startBatch, "clicked"))
                        return fail("Cannot submit mixed video selection");
                    multi.restart();
                    while (queue->count() < 7 && multi.elapsed() < 5000) settle();
                    if (queue->count() != 7) return fail("Mixed video selection lost queue items");
                    for (int i = 6; i >= 0; --i) {
                        const auto filename = queue->index(i).data().toString();
                        const auto expected = filename.endsWith(".mkv") ? expectedLabels :
                                              filename.endsWith(".y4m") ? plainTags : QStringList{};
                        if (queue->index(i).data(queue->roleNames().key("uploadVideoLabels")).toStringList() != expected ||
                            !queue->remove(i)) return fail("Preview labels did not reach the correct queue item");
                    }
                    queue->suspend(false);
                    settle();
                    QVariant videoInput = QVariantList{QUrl::fromLocalFile(movie)};
                    auto* details = window->findChild<QObject*>("videoDetails");
                    auto* viewer = window->findChild<QObject*>("videoDialog");
                    auto* copyVideo = window->findChild<QObject*>("copyVideoMetadata");
                    if (!details || !viewer || !copyVideo || movie.isEmpty() ||
                        !QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, videoInput)) || !inspected())
                        return fail("Cannot open local video selection");
                    QElapsedTimer probe;
                    probe.start();
                    while (queue->videoReport().isEmpty() && probe.elapsed() < 5000) settle();
                    settle();
                    auto* reportSwitch = window->findChild<QObject*>("uploadMetadata");
                    if (!reportSwitch || !reportSwitch->property("visible").toBool() ||
                        reportSwitch->property("checked").toBool() || !QMetaObject::invokeMethod(reportSwitch, "click"))
                        return fail("Metadata TXT is not optional");
                    settle();
                    if (queue->videoLabels() != expectedLabels || !details->property("visible").toBool() ||
                        !queue->videoReport().contains("language = spa") ||
                        !queue->videoSummary().contains("1920 × 800") ||
                        !startBatch->property("enabled").toBool() ||
                        !quickWindow->grabWindow().save(output.filePath("video-upload-spanish.png")) ||
                        !QMetaObject::invokeMethod(details, "clicked")) return fail("Video preview unavailable");
                    settle();
                    if (!viewer->property("visible").toBool() || !QMetaObject::invokeMethod(copyVideo, "clicked") ||
                        QGuiApplication::clipboard()->text() != queue->videoReport() ||
                        !quickWindow->grabWindow().save(output.filePath("video-details-spanish.png")))
                        return fail("Video metadata preview or copy failed");
                    QMetaObject::invokeMethod(viewer, "close");
                    allocation->setProperty("checked", false);
                    queue->suspend(true);
                    if (!QMetaObject::invokeMethod(startBatch, "clicked")) return fail("Cannot submit a metadata upload");
                    probe.restart();
                    while (queue->count() < 2 && probe.elapsed() < 4000) settle();
                    if (queue->count() != 2 || queue->data(queue->index(1), Qt::DisplayRole).toString() !=
                        QFileInfo(movie).fileName() + ".txt" || !queue->remove(1) || !queue->remove(0))
                        return fail("Metadata TXT did not reach the manual queue");
                    queue->suspend(false);
                    if (!queue->videoReport().isEmpty() || !queue->videoLabels().isEmpty())
                        return fail("Metadata survived selection reset");
                    queue->inspect({QUrl::fromLocalFile(movie)});
                    if (!inspected()) return fail("Video reinspection failed");
                    queue->inspect({QUrl::fromLocalFile(photo)});
                    if (!inspected() || !queue->videoReport().isEmpty()) return fail("Selection retained a previous video");
                    queue->clearSelection();
                }
                {
                    mb2::desktop::AccountTest::setImportFixture(*queue, demoImport);
                    auto* choose = window->findChild<QObject*>("chooseUploadLinks");
                    auto* text = window->findChild<QObject*>("importLinkText");
                    auto* check = window->findChild<QObject*>("checkImportLinks");
                    auto* folderSplit = window->findChild<QObject*>("distributeFolders");
                    QVariant emptyInput = QVariantList{};
                    if (!choose || !text || !check || !folderSplit ||
                        !QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, emptyInput)) ||
                        !QMetaObject::invokeMethod(choose, "clicked")) return fail("Cannot open cloud import");
                    settle();
                    text->setProperty("text", "https://example.test/not-a-link");
                    if (check->property("enabled").toBool()) return fail("Accepted a non-MEGA import");
                    text->setProperty("text", demoLinks());
                    settle();
                    if (!check->property("enabled").toBool() || queue->inspecting() || queue->selectionReady() ||
                        !quickWindow->grabWindow().save(output.filePath("import-links-spanish.png")) ||
                        !QMetaObject::invokeMethod(check, "clicked") || !inspected()) return fail("Cloud preview failed");
                    settle();
                    if (!text->property("text").toString().isEmpty() || !queue->importingLinks() ||
                        !queue->selectionText().contains("130") || split->property("visible").toBool() ||
                        folderSplit->property("visible").toBool() || shareUploads->property("visible").toBool() ||
                        !startBatch->property("enabled").toBool() ||
                        !quickWindow->grabWindow().save(output.filePath("import-ready-spanish.png")))
                        return fail("Local options leaked into cloud import or size missing");
                    if (!QMetaObject::invokeMethod(choose, "clicked")) return fail("Cannot edit links");
                    settle();
                    if (text->property("text").toString() != demoLinks() || !QMetaObject::invokeMethod(check, "clicked") ||
                        !inspected()) return fail("Edited sources did not round trip");
                    mb2::desktop::AccountTest::freeSpace(account, 129);
                    allocation->setProperty("checked", false);
                    if (startBatch->property("enabled").toBool()) return fail("Allowed an oversized import");
                    mb2::desktop::AccountTest::setExample(account, true);
                    if (!startBatch->property("enabled").toBool()) return fail("Did not recover import after space update");
                    queue->suspend(true);
                    if (!QMetaObject::invokeMethod(startBatch, "clicked")) return fail("Cannot submit cloud import");
                    QElapsedTimer timer;
                    timer.start();
                    while (queue->count() < 2 && timer.elapsed() < 4000) settle();
                    if (queue->count() != 2 || queue->data(queue->index(0), Qt::DisplayRole).toString() != "Viaje.pdf" ||
                        !queue->remove(1) || !queue->remove(0)) return fail("Import did not reach manual queue");
                    queue->suspend(false);
                    mb2::desktop::AccountTest::setImportFixture(*queue, {});
                }
                size->setProperty("text", QStringLiteral("1"));
                QVariant singleInput = QVariantList{QUrl::fromLocalFile(large.fileName())};
                if (!QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, singleInput)) || !inspected() ||
                    batch->property("parts").toInt()!=3 || !split->property("checked").toBool() ||
                    !onePart->property("visible").toBool())
                    return fail("Automatic split threshold did not expose a single part choice");
                auto* verifyParts = window->findChild<QObject*>("verifySplitParts");
                if (!verifyParts || verifyParts->property("visible").toBool()) return fail("Unexpected split verification control");
                auto* deleteInput = window->findChild<QObject*>("deleteOriginalAfterSplit");
                auto* deletePart = window->findChild<QObject*>("deleteAfterUpload");
                if (!deleteInput || !deletePart || !deleteInput->property("visible").toBool() ||
                    !deletePart->property("visible").toBool() || deleteInput->property("checked").toBool() ||
                    deletePart->property("checked").toBool()) return fail("Opt-in upload cleanup controls unavailable");
                auto* noParts = window->findChild<QObject*>("noUploadParts");
                const auto usable = [](QObject* control) {
                    return control && control->property("visible").toBool() && control->property("enabled").toBool();
                };
                if (!noParts || !usable(deleteInput) || !usable(deletePart) || noParts->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(deleteInput, "click") || !QMetaObject::invokeMethod(deletePart, "click") ||
                    !usable(verifyParts) || !verifyParts->property("checked").toBool() ||
                    !QMetaObject::invokeMethod(verifyParts, "click") || verifyParts->property("checked").toBool() ||
                    !preferences.verifySplitParts() ||
                    !deleteInput->property("checked").toBool() || !deletePart->property("checked").toBool() ||
                    !size->setProperty("text", QStringLiteral("20450")) || !noParts->property("visible").toBool() ||
                    !deleteInput->property("visible").toBool() || !deletePart->property("visible").toBool() ||
                    verifyParts->property("visible").toBool() || usable(deleteInput) || usable(deletePart) || deleteInput->property("checked").toBool() ||
                    deletePart->property("checked").toBool())
                    return fail("A file below the split threshold hid or retained cleanup permissions");
                if (!QMetaObject::invokeMethod(split, "click") || deleteInput->property("visible").toBool() ||
                    !usable(deletePart) || !QMetaObject::invokeMethod(deletePart, "click") ||
                    !QMetaObject::invokeMethod(split, "click") || deletePart->property("checked").toBool() ||
                    !noParts->property("visible").toBool() || !size->setProperty("text", QStringLiteral("1")) ||
                    !usable(deleteInput) || !usable(deletePart) || noParts->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(deletePart, "click") || !QMetaObject::invokeMethod(split, "click") ||
                    deletePart->property("checked").toBool() || !QMetaObject::invokeMethod(split, "click"))
                    return fail("Split and whole-file cleanup permissions crossed modes");
                if (!QMetaObject::invokeMethod(deleteInput, "click") || !QMetaObject::invokeMethod(onePart,"click") ||
                    usable(deleteInput) || deleteInput->property("checked").toBool() || !usable(deletePart))
                    return fail("Single parts must keep the original file");
                auto* shaSwitch = window->findChild<QObject*>("uploadChecksum");
                if (!shaSwitch || !shaSwitch->property("visible").toBool() || shaSwitch->property("checked").toBool())
                    return fail("SHA-1 must be an opt-in for split uploads");
                auto* remote = window->findChild<QObject*>("uploadRemotePath");
                if (!remote || !remote->setProperty("text", QStringLiteral("/Fotos/../2026")) ||
                    startBatch->property("enabled").toBool()) return fail("Unsafe remote directory was accepted");
                remote->setProperty("text", QStringLiteral("/Fotos/2026/"));
                settle();
                if (!startBatch->property("enabled").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("new-upload-spanish.png"))))
                    return fail("Could not capture new upload");
                QMetaObject::invokeMethod(batch, "close");
                settle();
                if (!QMetaObject::invokeMethod(batch, "showSelection", Q_ARG(QVariant, singleInput), Q_ARG(QVariant, true)) ||
                    !inspected() || allocation->property("checked").toBool() || !remote->property("text").toString().isEmpty() ||
                    !QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, urls)) || !inspected() ||
                    allocation->property("checked").toBool()) return fail("Explicit upload destination was replaced by auto allocation");
                if (queue->selectedSources() != 3 || queue->review()->rowCount() != 3)
                    return fail("Adding files replaced the existing upload draft");
                settle();
                const auto scissors = [&] {
                    int count = 0;
                    for (int i = 0; i < 3; ++i) {
                        auto* icon = visibleChild(visibleChild, quickWindow->contentItem(), "draftFileIcon" + QString::number(i));
                        if (!icon) return -1;
                        if (icon->property("symbol").toString() == "scissors") ++count;
                    }
                    return count;
                };
                if (scissors() != 1 || !deleteInput->property("text").toString().contains("demás") ||
                    !size->setProperty("text", QStringLiteral("4")) || scissors() != 0 ||
                    !size->setProperty("text", QStringLiteral("1")) || scissors() != 1)
                    return fail("Mixed upload indicators did not follow the part threshold");
                // Start a fresh selection for the single-part checks.
                QMetaObject::invokeMethod(batch, "close");
                settle();
                auto* partNumber = window->findChild<QObject*>("selectedUploadPart");
                if (!partNumber || !QMetaObject::invokeMethod(batch, "showSelection", Q_ARG(QVariant, singleInput), Q_ARG(QVariant, true)) ||
                    !inspected() || !QMetaObject::invokeMethod(onePart,"click") ||
                    !partNumber->setProperty("text", QStringLiteral("3")) || shaSwitch->property("visible").toBool() ||
                    usable(deleteInput) || !usable(deletePart))
                    return fail("A single later part cannot carry the original checksum");
                remote->setProperty("text", QStringLiteral("Fotos/2026"));
                auto* resumeUpload = window->findChild<QObject*>("continuePendingUpload");
                if (!resumeUpload || !QMetaObject::invokeMethod(batch, "manageDestination"))
                    return fail("Cannot open MegaDoctor to choose a destination");
                settle();
                if (!resumeUpload->property("visible").toBool() || !resumeUpload->property("enabled").toBool() ||
                    !QMetaObject::invokeMethod(resumeUpload, "clicked") || !inspected() ||
                    !batch->property("visible").toBool() || allocation->property("checked").toBool() ||
                    remote->property("text").toString() != QStringLiteral("Fotos/2026") ||
                    !split->property("checked").toBool() || !onePart->property("checked").toBool() ||
                    partNumber->property("text").toString() != QStringLiteral("3") || !startBatch->property("enabled").toBool())
                    return fail("Switching to MegaDoctor discarded the pending upload folder or selected part");
                size->setProperty("text", QStringLiteral("4"));
                if (startBatch->property("enabled").toBool() || !onePart->property("visible").toBool())
                    return fail("An unavailable single part silently became a whole file");
                size->setProperty("text", QStringLiteral("1"));
                QMetaObject::invokeMethod(batch, "close");
                tabs->setProperty("currentIndex", 0);
                window->setProperty("page", 2);
                settle();
                {
                    auto* data = window->findChild<QObject*>("doctorDataExport");
                    if (!data || !QMetaObject::invokeMethod(data, "open") ||
                        !data->property("visible").toBool() || !QMetaObject::invokeMethod(data, "close"))
                        return fail("Missing personal data dialog");
                    settle();
                    auto* dialog = window->findChild<QObject*>("recoveryKeyDialog");
                    auto* password = window->findChild<QObject*>("keyPassword");
                    auto* value = window->findChild<QObject*>("keyValue");
                    if (!dialog || !password || !value || !QMetaObject::invokeMethod(dialog, "show"))
                        return fail("Missing master key dialog");
                    settle();
                    const auto verify = [&](const char* phrase) {
                        password->setProperty("text", QString::fromLatin1(phrase));
                        if (!QMetaObject::invokeMethod(dialog, "submit")) return false;
                        QElapsedTimer time;
                        time.start();
                        while (dialog->property("waiting").toBool() && time.elapsed() < 2000) settle();
                        return dialog->property("visible").toBool() && !dialog->property("waiting").toBool() &&
                               password->property("text").toString().isEmpty();
                    };
                    if (!verify("invalid") || !dialog->property("failed").toBool() || !value->property("text").toString().isEmpty())
                        return fail("Invalid password revealed a key");
                    if (!verify("fixture-only") || value->property("text").toString() != "TEST-ONLY-TEST-ONLY-00")
                        return fail("Verified key missing");
                    if (!QMetaObject::invokeMethod(dialog, "dismiss") || !value->property("text").toString().isEmpty())
                        return fail("Dismissed master key still visible");
                    settle();
                }
                QVariantList simulated{QVariant::fromValue(&account)};
                for (int number = 1; number < 100; ++number) {
                    auto* sample = static_cast<mb2::desktop::AccountController*>(account.createSession());
                    mb2::desktop::AccountTest::setExample(*sample, true, number);
                    mb2::desktop::AccountTest::exampleSummary(*sample);
                    mb2::desktop::AccountTest::setLinkFixture(*sample, number, 2,
                        [](const mb2::mega_service::DriveLinkBatch& job) {
                            mb2::mega_service::LinkResult result{{mb2::mega_service::AccountStatus::success}};
                            for (std::size_t n = 0; n < job.approved.size(); ++n)
                                job.progress(++result.completed, n + 1);
                            return result;
                        });
                    simulated.append(QVariant::fromValue(sample));
                }
                window->setProperty("sessions", simulated);
                auto* openSearch = window->findChild<QObject*>(QStringLiteral("searchSavedFiles"));
                auto* savedFiles = window->findChild<QObject*>(QStringLiteral("savedFilesDialog"));
                auto* savedQuery = window->findChild<QObject*>(QStringLiteral("savedFileQuery"));
                if (!openSearch || !savedFiles || !savedQuery || !openSearch->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(openSearch, "clicked")) return fail("Could not open offline search");
                QCoreApplication::processEvents();
                savedQuery->setProperty("text", QStringLiteral("Example"));
                if (!QMetaObject::invokeMethod(savedQuery, "accepted") || accountBook.searchStatus().isEmpty())
                    return fail("Empty offline search did not report no saved data");
                QMetaObject::invokeMethod(savedFiles, "close");
                QCoreApplication::processEvents();
                if (!savedQuery->property("text").toString().isEmpty()) return fail("Search retained the last query");
                mb2::desktop::AccountTest::offlineTree(account, directory.path());
                auto* chooser = window->findChild<QObject*>(QStringLiteral("accountPicker"));
                auto* choices = window->findChild<QObject*>(QStringLiteral("accountList"));
                if (!chooser || !choices || !QMetaObject::invokeMethod(chooser, "clicked"))
                    return fail("Could not open account switcher");
                QCoreApplication::processEvents();
                QElapsedTimer loadTree;
                loadTree.start();
                auto* doctorTree = window->findChild<QObject*>(QStringLiteral("doctorTree"));
                auto* expandTree = window->findChild<QObject*>(QStringLiteral("expandDoctorTree"));
                if (!doctorTree || !expandTree) return fail("No MegaDoctor tree");
                while (doctorTree->property("rows").toInt() != 2 && loadTree.elapsed() < 1500) QCoreApplication::processEvents();
                if (doctorTree->property("rows").toInt() != 2 || !QMetaObject::invokeMethod(expandTree, "clicked"))
                    return fail("Could not load the saved tree when opening the account list");
                QCoreApplication::processEvents();
                if (doctorTree->property("rows").toInt() != 5) return fail("Tree did not expand nested nodes");
                settle();
                auto* scene = quickWindow->contentItem();
                window->setProperty("selectedAccount", 9);
                settle();
                if (!QMetaObject::invokeMethod(openSearch, "clicked")) return fail("Cannot open saved search");
                QGuiApplication::clipboard()->setText(QStringLiteral("https://mega.nz/file/mockABCD#dummy\n"
                    "https://mega.nz/#F!other123!dummy\nhttps://mega.app/#!mockABCD!duplicate"));
                if (!QMetaObject::invokeMethod(savedQuery, "paste") || !QMetaObject::invokeMethod(savedQuery, "accepted"))
                    return fail("Cannot paste a set of public links into the account search");
                settle();
                if (accountBook.matches().size() != 1 || !accountBook.searchStatus().endsWith("1 / 2"))
                    return fail("Pasted links did not match unique public identifiers");
                auto* match = visibleChild(visibleChild, scene, "savedMatch0");
                if (!match || !clickItem(match)) return fail("Cannot click the saved search result");
                settle();
                auto* panorama = visibleChild(visibleChild, scene, "doctorRow2");
                if (window->property("selectedAccount").toInt() != 0 || savedFiles->property("visible").toBool() ||
                    !panorama || !panorama->property("selected").toBool() || doctorTree->property("rows").toInt() != 5 ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-located-spanish.png")))
                    return fail("Search did not reveal the exact nested node in its account");
                if (!QMetaObject::invokeMethod(openSearch, "clicked")) return fail("Cannot reopen saved search");
                savedQuery->setProperty("text", QStringLiteral("."));
                if (!QMetaObject::invokeMethod(savedQuery, "accepted")) return fail("Cannot search for two files");
                settle();
                auto* firstMatch = visibleChild(visibleChild, scene, "markMatch0");
                auto* secondMatch = visibleChild(visibleChild, scene, "markMatch1");
                auto* allMatches = visibleChild(visibleChild, scene, "markAllMatches");
                if (!firstMatch || !secondMatch || !allMatches || !clickItem(allMatches) ||
                    !firstMatch->property("checked").toBool() || !secondMatch->property("checked").toBool() ||
                    !clickItem(firstMatch) || allMatches->property("checked").toBool() || !clickItem(firstMatch))
                    return fail("Marking individual search results or selecting all failed");
                settle();
                auto* copyMatches = visibleChild(visibleChild, scene, "copyMatchPaths");
                auto* reveal = visibleChild(visibleChild, scene, "revealMatches");
                if (!copyMatches || !reveal || !clickItem(copyMatches) ||
                    QGuiApplication::clipboard()->text() != QStringLiteral("/Archivo de viaje/Fotografías/Panorama.jpg\n/Archivo de viaje/Itinerario.pdf") ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-matches-spanish.png")) || !clickItem(reveal))
                    return fail("Copying the selected paths or opening the selected files failed");
                settle();
                auto* selectedNode = visibleChild(visibleChild, scene, "doctorRow3");
                panorama = visibleChild(visibleChild, scene, "doctorRow2");
                if (!panorama || !selectedNode || !panorama->property("selected").toBool() ||
                    !selectedNode->property("selected").toBool() || accountBook.driveSelection()->selectedIndexes().size() != 2 ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-multi-spanish.png")))
                    return fail("Selected search results were lost when expanding the account tree");
                auto* doctorSummary = visibleChild(visibleChild, scene, "doctorSummary");
                if (!doctorSummary || doctorSummary->property("truncated").toBool())
                    return fail("Account summary clips the update time at normal zoom");
                const auto alignedDoctor = [&](bool equalButtons) {
                    auto rect = [&](const char* name) {
                        auto* item = visibleChild(visibleChild, scene, QString::fromLatin1(name));
                        // TextInput's boundingRect follows the text/cursor. Measure
                        // the allocated control box, including an empty field.
                        return item ? item->mapRectToScene(QRectF{QPointF{}, item->size()}) : QRectF{};
                    };
                    const auto search = rect("searchSavedFiles"), check = rect("checkAccounts");
                    const auto primary = rect("importAccountsButton");
                    const auto import = rect("exportAccountsButton");
                    auto same = [](qreal a, qreal b) { return std::abs(a - b) <= 1; };
                    if (search.isEmpty() || import.isEmpty() || check.isEmpty() || primary.isEmpty() ||
                        !same(search.left(), check.left()) || !same(search.right(), check.right()) ||
                        !same(primary.left(), import.left()) || !same(primary.right(), import.right()) ||
                        !same(primary.left() - search.right(), import.left() - check.right()) ||
                        !same(primary.height(), search.height()) || !same(search.height(), check.height()) ||
                        !same(import.height(), primary.height()) ||
                        (equalButtons && !same(search.width(), primary.width()))) {
                        qWarning() << "Header geometry" << search << check << primary << import;
                        return false;
                    }
                    const auto field = rect("searchAccounts");
                    const auto actions = rect("doctorAccountActions");
                    const auto next = rect("nextAccountMatch");
                    const auto prev = rect("previousAccountMatch");
                    const auto table = rect("accountMatches"), tree = rect("doctorTree");
                    const auto all = rect("selectVisibleAccounts");
                    auto* first = visibleChild(visibleChild, scene, "accountTableRow0");
                    auto* cell = first ? visibleChild(visibleChild, first, "accountRowCheck") : nullptr;
                    if (field.isEmpty() || actions.isEmpty() || next.isEmpty() || prev.isEmpty() ||
                        table.isEmpty() || tree.isEmpty() || all.isEmpty() || !cell ||
                        !same(field.left(), table.left()) || !same(table.left(), tree.left()) ||
                        !same(table.right(), tree.right()) || !same(actions.right(), next.right()) ||
                        !same(actions.width(), next.width()) || !same(next.width(), prev.width()) ||
                        !same(next.height(), field.height()) || !same(actions.height(), next.height()) ||
                        !same(next.width(), next.height()) || !same(cell->mapToScene({0,0}).x(), all.x())) {
                        qWarning() << "Account and tree geometry" << field << table << tree << all << actions << next << prev;
                        return false;
                    }
                    return true;
                };
                if (!alignedDoctor(true)) return fail("MegaDoctor actions do not share columns at normal zoom");
                {
                    const auto previousAppearance = preferences.appearance();
                    auto* navItem = visibleChild(visibleChild, scene, "megaDoctorNav");
                    auto* navText = navItem ? navItem->property("contentItem").value<QObject*>() : nullptr;
                    auto* navIcon = visibleChild(visibleChild, scene, "megaDoctorIcon");
                    auto* heading = visibleChild(visibleChild, scene, "doctorTitle");
                    auto* headingIcon = visibleChild(visibleChild, scene, "doctorTitleIcon");
                    if (!navText || !navIcon || !heading || !headingIcon)
                        return fail("Missing MegaDoctor navigation or heading artwork");
                    for (int appearance : {1, 2}) {
                        preferences.setAppearance(appearance);
                        settle();
                        if (navIcon->property("color") != navText->property("color") ||
                            headingIcon->property("color") != heading->property("color") ||
                            !quickWindow->grabWindow().save(output.filePath(appearance == 1
                                ? "doctor-dark.png" : "doctor-light.png")))
                            return fail("MegaDoctor artwork did not follow the current theme");
                    }
                    preferences.setAppearance(previousAppearance);
                    settle();
                }
                {
                    for (auto name : {"searchSavedFiles", "importAccountsButton", "checkAccounts", "exportAccountsButton"}) {
                        auto* action = visibleChild(visibleChild, scene, QString::fromLatin1(name));
                        if (!action || action->property("helpText").toString().isEmpty())
                            return fail("A MegaDoctor header action is missing contextual help");
                    }
                    const auto hover = [&](QPointF where) {
                        QMouseEvent move{QEvent::MouseMove, where, where, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
                        QCoreApplication::sendEvent(quickWindow, &move);
                        settle();
                    };
                    const auto visibleTip = [&](auto&& self, QQuickItem* parent, const QString& tip) -> bool {
                        if (!parent || !parent->isVisible() || parent->opacity() == 0) return false;
                        if (parent->property("text").toString() == tip) return true;
                        for (auto* child : parent->childItems()) {
                            if (self(self, child, tip)) return true;
                        }
                        return false;
                    };
                    auto* check = visibleChild(visibleChild, scene, "checkAccounts");
                    auto* importAccounts = visibleChild(visibleChild, scene, "importAccountsButton");
                    const auto checkHelp = check->property("helpText").toString();
                    if (!checkHelp.contains(QStringLiteral("filtro")))
                        return fail("The account check tooltip did not explain the filter in Spanish");
                    auto* overlayRoot = quickWindow->contentItem();
                    hover(check->mapToScene(check->boundingRect().center()));
                    settle();
                    settle();
                    if (!visibleTip(visibleTip, overlayRoot, checkHelp) ||
                        !quickWindow->grabWindow().save(output.filePath("doctor-help-spanish.png")))
                        return fail("Hover did not show the account check tooltip");
                    hover({1, 1});
                    if (visibleTip(visibleTip, overlayRoot, checkHelp))
                        return fail("The account check tooltip stayed after leaving the action");
                    auto* first = visibleChild(visibleChild, scene, "accountTableRow0");
                    auto* box = first ? visibleChild(visibleChild, first, "accountRowCheck") : nullptr;
                    auto* header = visibleChild(visibleChild, scene, "selectVisibleAccounts");
                    auto* label = header ? header->property("contentItem").value<QObject*>() : nullptr;
                    if (!label || label->property("truncated").toBool() || !box ||
                        header->property("text").toString() != QStringLiteral("Seleccionar todo (100)") ||
                        !box->property("helpText").toString().contains(QStringLiteral("grupo")))
                        return fail("Account selection count or help missing");
                    hover(header->mapToScene(header->boundingRect().center()));
                    settle();
                    settle();
                    if (!visibleTip(visibleTip, overlayRoot, header->property("helpText").toString()) ||
                        !quickWindow->grabWindow().save(output.filePath("doctor-select-all-spanish.png")))
                        return fail("Account selection tooltip did not appear");
                    hover({1, 1});
                    const int selected = window->property("selectedAccount").toInt();
                    if (!clickItem(box)) return fail("Cannot check one account");
                    settle();
                    const auto* marked = visibleChild(visibleChild, scene, "markedAccountCount");
                    const auto* space = visibleChild(visibleChild, scene, "accountSpaceSummary");
                    if (!marked || marked->property("text").toString() != selectedCount.arg(1) + " / 100" ||
                        !space || !space->property("text").toString().startsWith(QCoreApplication::translate("AccountList", "Free space in selection")) ||
                        space->property("truncated").toBool() ||
                        header->property("checkState").toInt() != Qt::PartiallyChecked ||
                        window->property("selectedAccount").toInt() != selected ||
                        !quickWindow->grabWindow().save(output.filePath("doctor-partial-spanish.png")) ||
                        !clickItem(header)) return fail("One marked account should show partial selection");
                    settle();
                    if (!header->property("checked").toBool() ||
                        marked->property("text").toString() != selectedCount.arg(100) + " / 100" ||
                        !header->property("helpText").toString().contains(QStringLiteral("Quitar selección")) ||
                        !clickItem(header))
                        return fail("Cannot extend partial selection to all visible accounts");
                    settle();
                    if (header->property("checkState").toInt() != Qt::Unchecked || header->property("text").toString() != "Seleccionar todo (100)" ||
                        !space->property("text").toString().startsWith("Espacio libre total"))
                        return fail("Clearing a group selection did not restore account filters");
                    importAccounts->forceActiveFocus(Qt::TabFocusReason);
                    settle();
                    settle();
                    settle();
                    if (!visibleTip(visibleTip, overlayRoot, importAccounts->property("helpText").toString()))
                        return fail("Keyboard focus did not show the import accounts tooltip");
                    scene->forceActiveFocus(Qt::OtherFocusReason);
                    settle();
                }
                preferences.setZoomPercent(130);
                settle();
                if (!alignedDoctor(false)) return fail("MegaDoctor actions do not share columns at 130%");
                auto* zoomTree = qobject_cast<QQuickItem*>(doctorTree);
                const auto wholeTreeRows = [&] {
                    if (!zoomTree) return false;
                    int complete = 0;
                    for (int i = 0; i < 5; ++i) {
                        auto* node = visibleChild(visibleChild, scene, "doctorRow" + QString::number(i));
                        if (!node) continue;
                        const auto top = node->mapToItem(zoomTree, QPointF()).y();
                        const auto bottom = top + node->height();
                        if (bottom <= 1 || top >= zoomTree->height() - 1) continue;
                        if (top < -1 || bottom > zoomTree->height() + 1) {
                            std::cerr << "Partial tree row " << i << " at " << top << " to " << bottom
                                      << " in viewport " << zoomTree->height() << '\n';
                            return false;
                        }
                        ++complete;
                    }
                    return complete >= 2;
                };
                auto* zoomRow = visibleChild(visibleChild, scene, "doctorRow2");
                auto* accountRows = visibleChild(visibleChild, scene, "accountMatches");
                auto* accountRow = visibleChild(visibleChild, scene, "accountTableRow0");
                const auto alignedRows = accountRows && accountRow && accountRow->height() > 0
                    ? accountRows->height() / accountRow->height() : 0.;
                if (alignedRows < 1 || std::abs(alignedRows - std::round(alignedRows)) > 0.02)
                    return fail("Partial account row after zooming");
                if (!wholeTreeRows() || !zoomRow || zoomRow->mapToItem(zoomTree, QPointF()).y() < -1 ||
                    zoomRow->mapToItem(zoomTree, QPointF(0, zoomRow->height())).y() > zoomTree->height() + 1)
                    return fail("The selected search result disappeared after zooming");
                if (doctorSummary->property("truncated").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-zoom-spanish.png")))
                    return fail("Account summary clips the update time at 130% zoom");
                preferences.setZoomPercent(150);
                quickWindow->resize(quickWindow->minimumSize());
                settle();
                if (!alignedDoctor(false)) return fail("MegaDoctor actions do not share columns at 150%");
                if (!quickWindow->grabWindow().save(output.filePath("doctor-min-spanish.png")))
                    return fail("Cannot capture the compact account list");
                const QRectF screen{QPointF{}, quickWindow->size()};
                auto* panel = visibleChild(visibleChild, scene, "doctorTreePanel");
                for (auto* control : {accountRows, zoomTree, panel}) {
                    if (!control || !control->isVisible() || control->height() < 30 ||
                        !screen.contains(control->mapRectToScene(control->boundingRect())))
                        return fail("Account list or drive tree outside minimum window at 150%");
                }
                const auto compactRowHeight = accountRows->property("rowHeight").toDouble();
                if (compactRowHeight < 32 || accountRows->height() / compactRowHeight < 1.99 || !wholeTreeRows()) {
                    qWarning() << "Compact row heights" << compactRowHeight << accountRows->height() << zoomTree->height();
                    return fail("Cannot see two complete rows per panel in the minimum window");
                }
                for (const auto* name : {"doctorTitle", "accountSpaceSummary"}) {
                    auto* label = visibleChild(visibleChild, scene, name);
                    if (!label || label->property("truncated").toBool()) return fail("Compact account heading clipped");
                }
                auto* markCompact = window->findChild<QQuickItem*>("selectVisibleAccounts");
                if (!clickItem(markCompact)) return fail("Cannot select accounts at 150%");
                settle();
                auto* copyCompact = visibleChild(visibleChild, scene, "copyAccountEmails");
                auto* countCompact = visibleChild(visibleChild, scene, "markedAccountCount");
                if (!countCompact || !countCompact->property("text").toString().contains(selectedCount.arg(100)) ||
                    !copyCompact || copyCompact->property("symbol").toString() != "copy" ||
                    !screen.contains(copyCompact->mapRectToScene(copyCompact->boundingRect())) ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-min-selected-spanish.png")) ||
                    !clickItem(markCompact))
                    return fail("Compact account selection actions are unreachable");
                quickWindow->resize(normalSize);
                preferences.setZoomPercent(100);
                settle();
                selectedNode = visibleChild(visibleChild, scene, "doctorRow3");
                auto* actionsButton = selectedNode ? visibleChild(visibleChild, selectedNode, "doctorRowActions") : nullptr;
                if (!actionsButton || !QMetaObject::invokeMethod(selectedNode, "clicked")) return fail("No selectable tree row");
                settle();
                const auto pos = actionsButton->mapToItem(selectedNode, actionsButton->boundingRect().center());
                if (std::abs(pos.y() - selectedNode->height() / 2) > 1 || !selectedNode->property("selected").toBool())
                    return fail("Tree selection background and actions do not match");
                for (int i = 0; i < 2; ++i) {
                    auto* row = visibleChild(visibleChild, scene, "accountTableRow" + QString::number(i));
                    if (!row) return fail("No account table row");
                    for (const QString& col : {QStringLiteral("Password"), QStringLiteral("Status"), QStringLiteral("Space")}) {
                        auto* head = visibleChild(visibleChild, scene, "head" + col);
                        auto* cell = visibleChild(visibleChild, row, "cell" + col);
                        if (!head || !cell || std::abs(head->mapToScene({0,0}).x() - cell->mapToScene({0,0}).x()) > 1 ||
                            std::abs(head->width() - cell->width()) > 1)
                            return fail("Account header misaligned with table cells");
                    }
                }
                if (!wholeTreeRows()) return fail("Partial file tree rows after restoring normal zoom");
                // The HD viewport fits the entire fixture. Force a smaller viewport for snapping.
                quickWindow->resize(1100, 720);
                settle();
                // Stop mid-row after scrolling down and back up. Both the first and
                // the last item must be fully reachable at the viewport boundaries.
                const auto origin = zoomTree->property("originY").toReal();
                for (const int offset : {27, 11}) {
                    zoomTree->setProperty("contentY", origin + offset);
                    if (!QMetaObject::invokeMethod(zoomTree, "movementEnded")) return fail("No tree scroll handler");
                    settle();
                    if (!wholeTreeRows() || zoomTree->property("topRow").toInt() != (offset > 20 ? 1 : 0))
                        return fail("Tree scroll did not settle on a complete row");
                }
                quickWindow->resize(normalSize);
                settle();
                const auto treeCapture = quickWindow->grabWindow();
                if (!treeCapture.save(output.filePath(QStringLiteral("accounts-spanish.png"))))
                    return fail("Could not capture account list");
                // Pooled folder and link icons can leak through the viewport on
                // the software backend even when the delegate rectangles fit.
                const auto treeBounds = zoomTree->mapRectToScene(QRectF{QPointF{}, zoomTree->size()});
                const auto shotDpr = treeCapture.devicePixelRatio();
                for (int y = qCeil((treeBounds.bottom() + 1) * shotDpr); y < treeCapture.height(); ++y) {
                    for (int x = qCeil(treeBounds.left() * shotDpr); x < qFloor(treeBounds.right() * shotDpr); ++x) {
                        const auto ink = treeCapture.pixelColor(x, y);
                        if (ink.green() - ink.red() > 45 && ink.blue() - ink.red() > 30)
                            return fail("Folder icon outside the visible tree");
                    }
                }
                // The software renderer used to leave a copy of the overflow
                // icon in the clear gap above or below the viewport after scrolling.
                auto* firstTreeRow = visibleChild(visibleChild, scene, "doctorRow0");
                auto* firstMenu = firstTreeRow ? visibleChild(visibleChild, firstTreeRow, "doctorRowActions") : nullptr;
                if (!firstMenu) return fail("First row actions missing after scrolling");
                const auto xCenter = firstMenu->mapToItem(zoomTree, firstMenu->boundingRect().center()).x();
                for (const qreal edge : {-4., zoomTree->height() + 1.}) {
                    for (int dy = 0; dy < 3; ++dy) {
                        auto colorAt = [&](int dx) {
                            const QPointF point = zoomTree->mapToScene({xCenter + dx, edge + dy});
                            return treeCapture.pixelColor((point * treeCapture.devicePixelRatio()).toPoint());
                        };
                        const auto blank = colorAt(-14);
                        for (int dx = -8; dx <= 8; ++dx)
                            if (colorAt(dx) != blank) return fail("Stale overflow icon outside the tree");
                    }
                }
                auto* bulkDialog = window->findChild<QObject*>("accountLinksDialog");
                auto* bulkClose = window->findChild<QQuickItem*>("closeAccountLinks");
                auto* bulkApply = window->findChild<QQuickItem*>("applyAccountLinks");
                auto* singleLinks = window->findChild<QObject*>("panelRevokeDriveLinks");
                auto* linkBatch = static_cast<mb2::desktop::AccountLinks*>(accountBook.accountLinks());
                mb2::desktop::AccountTest::setLinkFixture(account, 2, 1);
                if (!bulkDialog || !bulkClose || !bulkApply || !singleLinks ||
                    !QMetaObject::invokeMethod(singleLinks, "triggered") ||
                    !waitForIdle(*linkBatch, &mb2::desktop::AccountLinks::changed)) return fail("No account link review");
                settle();
                if (!bulkDialog->property("visible").toBool() || !bulkApply->isEnabled() ||
                    !linkBatch->revoke() || linkBatch->total() != 3 || !clickItem(bulkClose))
                    return fail("Cannot close account link review");
                settle();
                if (linkBatch->ready() || linkBatch->rowCount()) return fail("Reusable link approval after dismissal");
                auto* emptyAccount = window->findChild<QObject*>("emptyDoctorAccount");
                auto* emptyDialog = window->findChild<QObject*>("doctorEmptyDialog");
                auto* emptyFirst = window->findChild<QObject*>("emptyDriveFirst");
                if (!emptyAccount || !emptyDialog || !emptyFirst || account.confirmEmpty(2) ||
                    !QMetaObject::invokeMethod(emptyAccount, "triggered")) return fail("Cannot review account contents");
                settle();
                if (account.emptyStep() != 1 || account.confirmEmpty(2) || !emptyDialog->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(emptyFirst, "clicked") || account.emptyStep()!=2 ||
                    account.confirmEmpty(1)) return fail("Account clearing skipped a confirmation");
                QMetaObject::invokeMethod(emptyDialog, "close");
                settle();
                if (account.emptyStep() || account.confirmEmpty(2) || account.busy())
                    return fail("Cancelled account review remained usable");
                auto* drive = accountBook.drive();
                const auto roles = drive->roleNames();
                const auto rootFolder = drive->index(0,0);
                const auto photos = drive->index(0,0,rootFolder);
                const auto photoIndex = drive->index(0,0,photos);
                const auto itinerary = drive->index(1,0,rootFolder);
                if (!accountBook.selectNodes({photoIndex}).isEmpty()) return fail("Legacy IDs enabled remote actions");
                const auto sdkNode = [&](QModelIndex i, quint64 id, quint64 parent) {
                    return drive->setData(i, true, roles.key("remote")) &&
                           drive->setData(i, id, roles.key("sdkId")) &&
                           drive->setData(i, parent, roles.key("parentId"));
                };
                if (!sdkNode(rootFolder, 101, 1) || !sdkNode(photos, 102, 101) ||
                    !sdkNode(photoIndex, 103, 102) || !sdkNode(itinerary, 104, 101)) return fail("Cannot stage tree roles");
                const auto combined = accountBook.selectNodes({itinerary,photoIndex});
                const auto oldToken = combined.value("token").toString();
                if (oldToken.isEmpty() || combined.value("privateItems").toStringList().size() != 1 ||
                    combined.value("shared").toStringList().size() != 1 || combined.value("siblings").toBool() ||
                    accountBook.actOnNodes(oldToken, "permanentDelete", {}, nullptr, -1)) return fail("Invalid multi-folder selection");
                const auto fresh = accountBook.selectNodes({itinerary}).value("token").toString();
                if (fresh.isEmpty() || fresh == oldToken || accountBook.actOnNodes(oldToken, "permanentDelete", {}, nullptr, -1) || accountBook.actOnNodes(oldToken, "rename", "stale", nullptr, -1) ||
                    accountBook.actOnNodes(fresh, "rename", "../invalid", nullptr, -1) ||
                    accountBook.actOnNodes(fresh, "links", {}, nullptr, -1) ||
                    accountBook.actOnNodes(fresh, "copy", {}, &account, 0)) return fail("Unsafe remote action accepted");
                auto* nodeMenu = window->findChild<QObject*>("doctorNodeMenu");
                auto* nodeDialog = window->findChild<QObject*>("doctorNodeDialog");
                auto* ok = window->findChild<QObject*>("acceptDoctorNode");
                if (!nodeMenu || !nodeDialog || !ok) return fail("No tree actions");
                const auto showActions = [&](const char* command, bool confirmable) {
                    if (!QMetaObject::invokeMethod(actionsButton, "clicked")) return false;
                    settle();
                    auto* option = window->findChild<QObject*>(command);
                    if (!option || !nodeMenu->property("visible").toBool() || !option->property("visible").toBool())
                        return false;
                    auto* download = window->findChild<QObject*>("doctorDownload");
                    if (!download || !download->property("visible").toBool() ||
                        download->property("text").toString() != QStringLiteral("Descargar")) return false;
                    if (QString(command) == "doctorRename" &&
                        !quickWindow->grabWindow().save(output.filePath("doctor-menu-spanish.png"))) return false;
                    QMetaObject::invokeMethod(nodeMenu, "close");
                    QMetaObject::invokeMethod(option, "triggered");
                    settle();
                    return nodeDialog->property("visible").toBool() && ok->property("enabled").toBool() == confirmable;
                };
                if (!showActions("doctorRename", false)) return fail("Tree rename must require a new name");
                QMetaObject::invokeMethod(nodeDialog, "close");
                settle();
                if (!showActions("doctorDelete", true)) return fail("No permanent deletion confirmation on a tree item");
                QMetaObject::invokeMethod(nodeDialog, "close");
                settle();
                if (!showActions("doctorCreateLinks", true)) return fail("Missing sharing confirmation on a private file");
                QMetaObject::invokeMethod(nodeDialog, "close");
                settle();
                if (!showActions("doctorCopy", false)) return fail("Copy requires an explicit destination");
                auto* dest = simulated[1].value<mb2::desktop::AccountController*>();
                if (!dest || !QMetaObject::invokeMethod(nodeDialog, "choose", Q_ARG(QVariant, simulated[1])))
                    return fail("Cannot choose another account");
                settle();
                if (!ok->property("enabled").toBool() || accountBook.folderChoices().isEmpty() ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-copy-spanish.png")))
                    return fail("Missing destination root after selecting another account");
                QMetaObject::invokeMethod(nodeDialog, "close");
                settle();
                if (account.busy() || dest->busy() || !accountBook.folderChoices().isEmpty())
                    return fail("Cancelling the destination launched an operation");
                controller.suspendAll(true);
                if (!preferences.setDestination(QUrl::fromLocalFile(directory.path())) ||
                    !QMetaObject::invokeMethod(actionsButton, "clicked")) return fail("Cannot stage private folder action");
                settle();
                auto* downloadAction = window->findChild<QQuickItem*>("doctorDownload");
                auto* transferTabs = window->findChild<QObject*>("transferTabs");
                if (!downloadAction || !transferTabs) return fail("Missing MegaDoctor download action");
                const auto movePointer = [&](QPointF where) {
                    QMouseEvent move{QEvent::MouseMove, where, where, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
                    QCoreApplication::sendEvent(quickWindow, &move);
                    settle();
                };
                movePointer(downloadAction->mapToScene(downloadAction->boundingRect().center()));
                if (!downloadAction->property("hovered").toBool()) return fail("Menu hover not established");
                movePointer({1, 1});
                if (downloadAction->property("hovered").toBool() || downloadAction->property("highlighted").toBool())
                    return fail("MegaDoctor menu retained its highlight after pointer exit");
                auto* menuCursor = downloadAction->property("menu").value<QObject*>();
                if (!menuCursor || menuCursor->property("currentIndex").toInt() != -1)
                    return fail("Pointer exit left a menu action selected");
                QKeyEvent downKey(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWindow, &downKey);
                settle();
                if (menuCursor->property("currentIndex").toInt() < 0)
                    return fail("Keyboard navigation failed after pointer exit");
                if (!clickItem(downloadAction))
                    return fail("Could not click Download in MegaDoctor");
                settle();
                if (!waitForIdle(controller) || controller.queuedCount() != 1 || controller.rowCount() != 1 ||
                    window->property("page").toInt() != 0 || transferTabs->property("currentIndex").toInt() != 0 ||
                    controller.hasDownloadLinks() || visibleChild(visibleChild, scene, "copyDownloadLinks") ||
                    controller.data(controller.index(0), controller.roleNames().key("canCopyOriginal")).toBool() ||
                    controller.data(controller.index(0), Qt::DisplayRole).toString() != "Itinerario.pdf" ||
                    !quickWindow->grabWindow().save(output.filePath("doctor-download-spanish.png")))
                    return fail("Private node did not appear on Downloads");
                if (controller.unsavedWork() || !controller.suspended())
                    return fail("A saved private download should resume without a confirmation prompt");
                if (!clickItem(visibleChild(visibleChild, scene, "cancelAllDownloads")) ||
                    !clickItem(visibleChild(visibleChild, scene, "keepTransfers")) ||
                    controller.queuedCount() != 1 || !controller.suspended() ||
                    !clickItem(visibleChild(visibleChild, scene, "cancelAllDownloads")) ||
                    !clickItem(visibleChild(visibleChild, scene, "confirmCancelDownloads")) ||
                    !waitForIdle(controller)) return fail("Could not confirm cancellation of the private download");
                controller.dismissResult(0);
                controller.removeHistory(0);
                controller.suspendAll(false);
                if (!waitForIdle(controller) || controller.rowCount()) return fail("Could not clear private fixture");
                transferTabs->setProperty("currentIndex", 1);
                const std::string_view publicExample = "https://mega.nz/file/mockABCD#example";
                controller.recordUpload("Panorama.jpg", 5678231, true, false, 4, {},
                    {7, 103, std::make_shared<mb2::platform::Secret>(std::as_bytes(std::span(publicExample)))}, {},
                    {"D:/Viaje/Panorama.jpg", "/Fotografías/Panorama.jpg", "user@example.test", "abcDEF12", 5678231, 1,
                     mb2::desktop::video::snapshot({{}, QStringLiteral("[General]\nVídeo de prueba"), {}})});
                controller.recordUpload("Película.mkv", 0, false, true, 4, {}, {}, {},
                    {"D:/Viaje/Película.mkv", "/Película.mkv", "user001@example.test", {}, 3456142, 1,
                     mb2::desktop::video::snapshot({{"2160p", "Dolby Vision"}, "fixture", {}})});
                const auto uploadFailure = mb2::desktop::AccountController::tr("The source file or folder has changed.");
                controller.recordUpload("Archivo.zip", 0, false, false, 4, uploadFailure, {}, {},
                    {"D:/Viaje/Archivo.zip", "/Viajes/Archivo.zip", "user002@example.test", {}, 723514159});
                if (!waitForIdle(controller)) return fail("Upload fixtures did not finish");
                settle();
                if (visibleChild(visibleChild, scene, "pendingUploads") || visibleChild(visibleChild, scene, "queueView"))
                    return fail("Finished uploads are still in the live queue");
                window->setProperty("page", 1);
                settle();
                if (!quickWindow->grabWindow().save(output.filePath("upload-rows-spanish.png")))
                    return fail("No visible upload results");
                QString completedSuffix, failedSuffix;
                for (int i = 0; i < 3; ++i) {
                    const auto suffix = QString::number(i);
                    auto* row = visibleChild(visibleChild, scene, "removeHistory" + suffix);
                    while (row && !row->property("directionName").isValid()) row = row->parentItem();
                    if (!row || row->property("directionName").toString() != "up") return fail("Missing upload history row");
                    auto* tag = visibleChild(visibleChild, row, "completionTag");
                    const auto historyName = row->property("fileName").toString();
                    const auto label = historyName == "Panorama.jpg" ? QStringLiteral("Subida completada") :
                        historyName == "Película.mkv" ? QStringLiteral("Subida cancelada") : QStringLiteral("Error de subida");
                    if (historyName == "Película.mkv") {
                        auto* badges = visibleChild(visibleChild, row, "historyVideoBadges" + suffix);
                        if (!badges || badges->property("labels").toStringList() != QStringList{"2160p", "Dolby Vision"})
                            return fail("Cancelled video row did not display its badges");
                        const auto originalWidth = quickWindow->width();
                        for (const int width : {960, 1440, originalWidth}) {
                            quickWindow->setWidth(width);
                            settle();
                            auto* group = visibleChild(visibleChild, scene, "historyVideoBadges" + suffix);
                            if (!group) return fail("History badges vanished on resize");
                            int seen = 0;
                            qreal right = 0;
                            for (auto* chipItem : group->childItems()) {
                                if (!chipItem->property("modelData").isValid()) continue;
                                if (chipItem->y() != 0 || chipItem->x() < right) return fail("History chipItems wrapped or overlapped");
                                right = chipItem->x() + chipItem->width();
                                ++seen;
                            }
                            if (seen != 2 || right > group->width() + 0.5) return fail("History badge width clipped");
                        }
                    }
                    if (historyName == "Panorama.jpg") completedSuffix = suffix;
                    if (historyName == "Archivo.zip") failedSuffix = suffix;
                    if (!tag || tag->property("text").toString() != label || tag->property("truncated").toBool() ||
                        tag->property("succeeded").toBool() != (historyName == "Panorama.jpg") ||
                        visibleChild(visibleChild, row, "historyRetry" + suffix))
                        return fail("Missing or incorrect upload status badge or retry without a source");
                }
                {
                    using namespace mb2::mega_service;
                    const auto id = MegaAccountSession::decodePublicHandle("abcDEF12");
                    if (!id) return fail("Invalid upload handle in the test");
                    const MegaAccountSession::Storage storage{{AccountStatus::success}, 1, 5678231, 10000000, 15678231};
                    const DriveSnapshot snapshot{1, 1, {
                        {{*id, RemoteNodeKind::file, "Panorama.jpg", 5678231}, 2, {}},
                        {{2, RemoteNodeKind::folder, "Fotografías", 0}, 1, {}},
                        {{3, RemoteNodeKind::file, "Panorama.jpg", 8}, 1, {}}}};
                    const auto memory = mb2::desktop::cache::Location::temporary(storage, snapshot, {});
                    if (!memory.valid()) return fail("Missing test upload snapshot");
                    mb2::desktop::AccountTest::setTemporaryDrive(account, memory);
                    auto* menuButton = visibleChild(visibleChild, scene, "historyResultMenu" + completedSuffix);
                    auto* menu = window->findChild<QObject*>("uploadResultActions");
                    auto* show = window->findChild<QObject*>("showUploadedItem");
                    auto* copy = window->findChild<QObject*>("copyUploadedItem");
                    auto* check = visibleChild(visibleChild, scene, "historyBadge" + completedSuffix);
                    auto* failed = visibleChild(visibleChild, scene, "historyBadge" + failedSuffix);
                    if (!menuButton || !menu || !show || !copy || !check || !failed ||
                        !check->property("done").toBool() || failed->property("done").toBool() ||
                        !clickItem(menuButton)) return fail("Missing upload check or menu button");
                    settle();
                    auto* metadataAction = window->findChild<QObject*>("copyUploadVideo");
                    if (!metadataAction || !metadataAction->property("visible").toBool() ||
                        !QMetaObject::invokeMethod(metadataAction, "triggered") ||
                        QGuiApplication::clipboard()->text() != QStringLiteral("[General]\nVídeo de prueba"))
                        return fail("Cannot copy metadata from an upload result");
                    QMetaObject::invokeMethod(menu, "close");
                    settle();
                    // A non-video upload keeps its link and email actions adjacent.
                    auto* failedButton = visibleChild(visibleChild, scene, "historyResultMenu" + failedSuffix);
                    auto* failedRow = failedButton;
                    while (failedRow && !failedRow->property("directionName").isValid()) failedRow = failedRow->parentItem();
                    auto* address = failedRow ? visibleChild(visibleChild, failedRow, "uploadAccountLabel") : nullptr;
                    if (!address) return fail("Missing history email label");
                    const auto point = address->mapToScene(address->boundingRect().center());
                    QMouseEvent moveOverEmail{QEvent::MouseMove, point, point, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
                    QCoreApplication::sendEvent(quickWindow, &moveOverEmail);
                    settle();
                    if (!clickItem(address, Qt::RightButton)) return fail("Could not open upload menu over the account");
                    settle();
                    const auto collapsed = [](QObject* action) {
                        auto* item = qobject_cast<QQuickItem*>(action);
                        return item && !item->isVisible() && item->height() == 0;
                    };
                    if (!menu->property("visible").toBool() || !collapsed(copy) || !collapsed(metadataAction))
                        return fail("Hidden link or video action reserved an empty menu row");
                    auto zip = QVariantMap{{"node", "abcDEF12"}, {"email", "user002@example.test"}};
                    menu->setProperty("target", zip);
                    settle();
                    auto* email = window->findChild<QQuickItem*>("historyCopyUploadEmail");
                    auto* publicLink = qobject_cast<QQuickItem*>(copy);
                    if (!publicLink->isVisible() || !collapsed(metadataAction) || !email || !email->isVisible() ||
                        std::abs(publicLink->mapToScene({0, publicLink->height()}).y() - email->mapToScene({}).y()) > 1 ||
                        !quickWindow->grabWindow().save(output.filePath("history-zip-menu-spanish.png")))
                        return fail("Gap between public link and email in a non-video upload menu");
                    QMetaObject::invokeMethod(menu, "close");
                    settle();
                    if (!clickItem(menuButton)) return fail("Could not reopen the upload menu after copying metadata");
                    settle();
                    if (!menu->property("visible").toBool() ||
                        !quickWindow->grabWindow().save(output.filePath("result-menu-spanish.png")) ||
                        !QMetaObject::invokeMethod(copy, "triggered") ||
                        QGuiApplication::clipboard()->text() !=
                            QStringLiteral("D:/Viaje/Panorama.jpg -> /Fotografías/Panorama.jpg  <H:abcDEF12> (5,42 MB)   [user@example.test]   https://mega.nz/file/mockABCD#example"))
                        return fail("Could not copy an existing upload link from its menu");
                    QMetaObject::invokeMethod(menu, "close");
                    settle();
                    auto* feedback = window->findChild<QQuickItem*>("copyNotice");
                    auto* historyStatus = window->findChild<QQuickItem*>("historyStatus");
                    if (!feedback || !feedback->isVisible() || feedback->property("text").toString() != "Enlace público copiado." ||
                        !historyStatus || historyStatus->isVisible()) return fail("Expected only one singular public link confirmation");
                    if (!clickItem(menuButton) || !QMetaObject::invokeMethod(show, "triggered"))
                        return fail("Could not request an upload in the drive");
                    QMetaObject::invokeMethod(menu, "close");
                    settle();
                    const auto selected = accountBook.driveSelection()->currentIndex();
                    if (window->property("page").toInt() != 2 || window->property("selectedAccount").toInt() != 0 ||
                        selected.data().toString() != "Panorama.jpg" || selected.parent().data().toString() != "Fotografías" ||
                        !quickWindow->grabWindow().save(output.filePath("result-reveal-spanish.png")))
                        return fail("Upload did not select the exact nested node among duplicate names");
                    // Check three cached accounts and immediately operate on a file without changing tabs.
                    const MegaAccountSession::Storage quota{{AccountStatus::success}, 42, 700, 300, 1000};
                    const auto demo = [&](quint64 handle) {
                        const DriveSnapshot files{1, 42, {{{handle, RemoteNodeKind::file, "Informe.pdf", 700}, 1, {}}}};
                        return mb2::desktop::cache::Location::temporary(quota, files, {});
                    };
                    const auto cached = demo(111), replaced = demo(112);
                    if (!cached.valid() || !replaced.valid()) return fail("No cached account fixture");
                    QVariantList examples;
                    for (int i = 0; i < 3; ++i) {
                        auto* child = static_cast<mb2::desktop::AccountController*>(account.createSession());
                        mb2::desktop::AccountTest::cachedLogin(*child, i, cached, i == 1 ? replaced : cached);
                        examples.append(QVariant::fromValue(child));
                    }
                    quickWindow->resize(normalSize);
                    window->setProperty("sessions", examples);
                    QMetaObject::invokeMethod(choices, "reveal");
                    QMetaObject::invokeMethod(choices, "resetSelection");
                    settle();
                    auto* trio = accountBook.checks();
                    mb2::desktop::AccountTest::checkFixture(*trio, [](const QString&, bool, mb2::core::StopToken) {
                        return 12345678;
                    });
                    if (!clickItem(window->findChild<QQuickItem*>("checkAccounts"))) return fail("No three-account check");
                    settle();
                    if (trio->total() != 3 || !clickItem(window->findChild<QQuickItem*>("startAccountChecks")) ||
                        !waitForIdle(*trio, &mb2::desktop::AccountChecks::changed) || trio->updated() != 3)
                        return fail("Failed to check three cached accounts");
                    settle();
                    if (!clickItem(window->findChild<QQuickItem*>("closeAccountChecks"))) return fail("Cannot close three-account check");
                    settle();
                    for (int i = 0; i < 3; ++i) {
                        auto* row = visibleChild(visibleChild, scene, "accountTableRow" + QString::number(i));
                        auto* eye = row ? visibleChild(visibleChild, row, "showAccountPassword") : nullptr;
                        auto* status = row ? visibleChild(visibleChild, row, "cellStatus") : nullptr;
                        auto* text = row ? visibleChild(visibleChild, row, "connectionStatus") : nullptr;
                        if (!eye || !status || !text || status->mapToScene({}).x() - eye->mapToScene({}).x() - eye->width() < 20)
                            return fail("Password control or status too close on a wide account table");
                        if (text->property("text").toString() != QStringLiteral("Comprobada"))
                            return fail("Account check result disappeared on dialog close");
                    }
                    if (!quickWindow->grabWindow().save(output.filePath("doctor-accounts-wide.png")))
                        return fail("Missing three-account check screenshot");
                    for (int i = 0; i < 2; ++i) {
                        if (i && !clickItem(visibleChild(visibleChild, scene, "accountTableRow1")))
                            return fail("Cannot switch to the next cached account");
                        settle();
                        loadTree.restart();
                        while (!visibleChild(visibleChild, scene, "doctorRow0") && loadTree.elapsed() < 1500)
                            QCoreApplication::processEvents();
                        auto* row = visibleChild(visibleChild, scene, "doctorRow0");
                        auto* button = row ? visibleChild(visibleChild, row, "doctorRowActions") : nullptr;
                        if (!button || !clickItem(button)) {
                            quickWindow->grabWindow().save(output.filePath("tree-action-unavailable.png"));
                            qWarning() << "Rows in tree and model" << doctorTree->property("rows") << accountBook.drive()->rowCount() << i;
                            return fail("No cached file menu button");
                        }
                        settle();
                        auto* create = window->findChild<QQuickItem*>("doctorCreateLinks");
                        if (!create || create->property("text").toString() != QStringLiteral("Crear enlace público") ||
                            !create->isVisible() || examples[i].value<mb2::desktop::AccountController*>()->signedIn())
                            return fail("Cached menu required an active session");
                        if (!i && !quickWindow->grabWindow().save(output.filePath("doctor-cached-menu.png")))
                            return fail("Missing cached file menu screenshot");
                        auto* selectedSession = examples[i].value<mb2::desktop::AccountController*>();
                        auto* accessDialog = window->findChild<QObject*>("doctorConnecting");
                        const auto choicesVisible = [&] {
                            for (const auto* name : {"doctorRename", "doctorDownload", "doctorCopy", "doctorMove",
                                                    "doctorDelete", "doctorCreateLinks", "copyTreeNodeId"}) {
                                auto* item = window->findChild<QQuickItem*>(name);
                                if (!item || !item->isVisible() || !item->isEnabled()) return false;
                            }
                            return true;
                        };
                        if (!choicesVisible() || !accessDialog) return fail("Offline file actions differ from live actions");
                        QMetaObject::invokeMethod(nodeMenu, "close");
                        const auto logins = selectedSession->property("fixtureSignIns").toInt();
                        if (!QMetaObject::invokeMethod(create, "triggered") || !accessDialog->property("visible").toBool() ||
                            !QMetaObject::invokeMethod(create, "triggered") || selectedSession->property("fixtureSignIns").toInt() != logins + 1)
                            return fail("Duplicate clicks launched more than one tree login or hid progress");
                        settle();
                        if (!examples[i].value<mb2::desktop::AccountController*>()->signedIn() ||
                            nodeDialog->property("visible").toBool() != (i == 0))
                            return fail("Cached action did not revalidate the exact file identity");
                        if (!i && (!ok->property("enabled").toBool() ||
                            accountBook.driveSelection()->currentIndex().data().toString() != QStringLiteral("Informe.pdf")))
                            return fail("Cached action lost its selection or confirmation");
                        QMetaObject::invokeMethod(nodeDialog, "close");
                        settle();
                        auto* online = visibleChild(visibleChild, scene, "doctorRow0");
                        if (!online || !clickItem(visibleChild(visibleChild, online, "doctorRowActions")))
                            return fail("No menu after connecting a cached account");
                        settle();
                        if (!choicesVisible()) return fail("Online file actions differ from cached actions");
                        QMetaObject::invokeMethod(nodeMenu, "close");
                        settle();
                    }
                    window->setProperty("selectedAccount", 0);
                    window->setProperty("sessions", simulated);
                    mb2::desktop::AccountTest::offlineTree(account, directory.path());
                    window->setProperty("page", 1);
                    settle();
                    auto* clear = window->findChild<QQuickItem*>("clearHistory");
                    auto* confirm = window->findChild<QObject*>("confirmClearHistory");
                    const auto count = controller.history()->rowCount();
                    if (!clear || !confirm || !visibleChild(visibleChild, scene, "uploadAccountLabel") ||
                        !quickWindow->grabWindow().save(output.filePath("history-rows-spanish.png")) ||
                        !clickItem(clear) || !confirm->property("visible").toBool() ||
                        !QMetaObject::invokeMethod(confirm, "reject")) return fail("No history confirmation");
                    settle();
                    if (count < 3 || controller.history()->rowCount() != count || !clickItem(clear) ||
                        !QMetaObject::invokeMethod(confirm, "accept") || !waitForIdle(controller) ||
                        controller.history()->rowCount() || controller.rowCount() != 3)
                        return fail("Cancelling or accepting history cleanup changed the wrong view");
                    window->setProperty("page", 0);
                    settle();
                }
                // A download must stay visible while paused, then move to history without disturbing uploads.
                controller.suspendAll(true);
                if (!controller.enqueue(QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"),
                        QUrl::fromLocalFile(directory.filePath("local-queue.zip"))) ||
                    !waitForIdle(controller) || controller.activeCount()) return fail("Could not stage a paused test download");
                for (int i = 0; i < 4; ++i) {
                    transferTabs->setProperty("currentIndex", i % 2);
                    settle();
                    if (bool(visibleChild(visibleChild, scene, "queueView")) != (i % 2 == 0) ||
                        controller.downloads()->rowCount() != 1 || controller.downloads()->index(0,0).data() != "local-queue.zip")
                        return fail("Changing transfer tabs recycled a stale row");
                }
                controller.cancelDownloads();
                if (!waitForIdle(controller) || controller.queuedCount() || controller.downloads()->rowCount())
                    return fail("Cancelled download remained in the queue");
                controller.dismissResult(controller.sourceRow(1, 2));
                if (!waitForIdle(controller) || controller.uploads()->rowCount() != 2)
                    return fail("Upload removal affected the wrong result");
                transferTabs->setProperty("currentIndex", 0);
                settle();
                if (visibleChild(visibleChild, scene, "queueView")) return fail("A cancelled download reappeared");
                controller.dismissResult(controller.rowCount() - 1);
                if (!waitForIdle(controller) || controller.downloads()->rowCount() || controller.uploads()->rowCount() != 2)
                    return fail("Download removal affected a hidden upload");
                controller.suspendAll(false);
                transferTabs->setProperty("currentIndex", 1);
                settle();
                controller.dismissFinished(2);
                if (!waitForIdle(controller) || controller.rowCount())
                    return fail("Removed results remained in the queue");
                transferTabs->setProperty("currentIndex", 0);
                window->setProperty("page", 2);
                settle();
                auto* count = window->findChild<QObject*>(QStringLiteral("accountMatches"));
                auto* search = window->findChild<QObject*>(QStringLiteral("searchAccounts"));
                auto* summary = window->findChild<QObject*>(QStringLiteral("accountSpaceSummary"));
                if (!summary || !summary->property("text").toString().contains(QStringLiteral("(100)")) ||
                    !accountBook.freeSpace({simulated[1], simulated[1]}).contains(QStringLiteral("(1)")))
                    return fail("The account summary double counted space");
                if (!count || !search || count->property("count").toInt() != 100)
                    return fail("The account list did not show all 100 synthetic sessions");
                search->setProperty("text", QStringLiteral("USER08"));
                settle();
                auto* markAccounts = window->findChild<QQuickItem*>("selectVisibleAccounts");
                auto* topAccount = visibleChild(visibleChild, scene, "accountTableRow0");
                if (!markAccounts || !topAccount || !clickItem(markAccounts) || !clickItem(topAccount, Qt::RightButton))
                    return fail("Cannot open the selected account actions");
                settle();
                auto* createBatch = window->findChild<QQuickItem*>("accountListCreateDriveLinks");
                if (!createBatch || !createBatch->isVisible() || !clickItem(createBatch) ||
                    !waitForIdle(*linkBatch, &mb2::desktop::AccountLinks::changed)) return fail("No group link action");
                settle();
                auto* linkRows = window->findChild<QObject*>("linkReviewAccounts");
                if (!linkRows || !linkRows->property("atYBeginning").toBool())
                    return fail("The account preview did not start at the first selection");
                const auto beforeBatch = QGuiApplication::clipboard()->text();
                if (linkBatch->rowCount() != 10 || linkBatch->total() != 865 || linkBatch->revoke() ||
                    !linkBatch->ready() || !bulkApply->isVisible() || !bulkApply->isEnabled() ||
                    !quickWindow->grabWindow().save(output.filePath("account-links-spanish.png")) ||
                    !clickItem(bulkApply)) return fail("Incorrect scope of selected account review");
                if (!waitForIdle(*linkBatch, &mb2::desktop::AccountLinks::changed) ||
                    linkBatch->done() != 865 || linkBatch->ready() || QGuiApplication::clipboard()->text() != beforeBatch ||
                    !clickItem(bulkClose)) return fail("Could not confirm and finish the selected account changes");
                settle();
                {
                    auto* checks = accountBook.checks();
                    mb2::desktop::AccountTest::checkFixture(*checks, [](const QString& name, bool, mb2::core::StopToken) {
                        if (name.startsWith("user082")) return -1;
                        if (name.startsWith("user084")) return -3;
                        return 1000000000 + name.mid(4, 3).toInt() * 7000000;
                    });
                    auto* pendingAccount = simulated[82].value<mb2::desktop::AccountController*>();
                    if (!pendingAccount) return fail("Missing new account fixture");
                    mb2::desktop::AccountTest::waitForRefresh(*pendingAccount, true);
                    auto* check = window->findChild<QQuickItem*>("checkAccounts");
                    auto* exitChoice = window->findChild<QQuickItem*>("exitAfterChecks");
                    auto* dismiss = window->findChild<QQuickItem*>("closeAccountChecks");
                    if (!clickItem(check)) return fail("Cannot open account checks");
                    settle();
                    auto* placeholder = window->findChild<QQuickItem*>("doctorTreePlaceholder");
                    if (!placeholder || !placeholder->isVisible() || std::abs(
                        placeholder->mapToItem(zoomTree, placeholder->boundingRect().center()).y() -
                        zoomTree->height() / 2) > 1)
                        return fail("Empty tree message scrolled out of view");
                    if (checks->total() != 10 || !exitChoice || !exitChoice->isVisible() ||
                        exitChoice->property("checked").toBool() ||
                        !quickWindow->grabWindow().save(output.filePath("check-accounts-spanish.png")))
                        return fail("Account checks scope or defaults");
                    if (!clickItem(window->findChild<QQuickItem*>("startAccountChecks")) ||
                        !waitForIdle(*checks, &mb2::desktop::AccountChecks::changed))
                        return fail("Cannot run account checks");
                    settle();
                    if (checks->updated() != 8 || checks->done() != 10 || checks->successful() ||
                        QGuiApplication::clipboard()->text() != beforeBatch ||
                        !quickWindow->grabWindow().save(output.filePath("checked-accounts-spanish.png")))
                        return fail("Account checks results changed");
                    auto* groups = window->findChild<QQuickItem*>("accountResultGroups");
                    if (!groups || groups->property("count").toInt() != 4 || !clickItem(groups))
                        return fail("Missing account check groups");
                    settle();
                    if (!quickWindow->grabWindow().save(output.filePath("check-groups-spanish.png")))
                        return fail("Cannot capture grouped results");
                    const auto option = [&](auto&& self, QQuickItem* parent) -> QQuickItem* {
                        if (!parent || !parent->isVisible()) return nullptr;
                        if (parent->property("modelData").toString() == checks->resultGroups().at(2)) return parent;
                        for (auto* child : parent->childItems())
                            if (auto* item = self(self, child)) return item;
                        return nullptr;
                    };
                    if (!clickItem(option(option, quickWindow->contentItem()))) return fail("Cannot choose expired accounts");
                    settle();
                    if (checks->selectedGroup() != 2 || checks->rowCount() != 1 || checks->total() != 10 ||
                        groups->property("currentIndex").toInt() != 2 ||
                        !clickItem(window->findChild<QQuickItem*>("copyAccountReport")) ||
                        QGuiApplication::clipboard()->text().count(u'@') != 1 ||
                        !quickWindow->grabWindow().save(output.filePath("check-filter-spanish.png")) ||
                        checks->expired() != 1 || !clickItem(window->findChild<QQuickItem*>("clearExpiredSessions")))
                        return fail("Missing expired session review");
                    settle();
                    if (!quickWindow->grabWindow().save(output.filePath("expired-sessions-spanish.png")) ||
                        !clickItem(window->findChild<QQuickItem*>("keepExpiredSessions")) ||
                        checks->expired() != 1 || checks->cleaning() ||
                        !clickItem(window->findChild<QQuickItem*>("copyAccountReport")) ||
                        QGuiApplication::clipboard()->text() != checks->report() || checks->report().contains('#') ||
                        !clickItem(dismiss)) return fail("Account checks results or report");
                    settle();
                    if (checks->total() || !clickItem(check)) return fail("Cannot reopen checks");
                    settle();
                    int exits = 0;
                    const auto connection = QObject::connect(checks, &mb2::desktop::AccountChecks::exitRequested,
                        checks, [&] { ++exits; });
                    mb2::desktop::AccountTest::checkFixture(*checks, [](const QString&, bool, mb2::core::StopToken) {
                        return 123456789;
                    });
                    if (checks->total() != 10 || checks->pending() != 1 ||
                        !clickItem(window->findChild<QQuickItem*>("checkNewOnly")) ||
                        !exitChoice->isEnabled() || !clickItem(exitChoice) ||
                        !exitChoice->property("checked").toBool())
                        return fail("Cannot select only changed accounts and request a clean exit");
                    QTcpServer delayedHook;
                    if (!delayedHook.listen(QHostAddress::LocalHost)) return fail("Cannot start check webhook");
                    preferences.automation()->test(mb2::desktop::Automation::Checks,
                        QStringLiteral("http://127.0.0.1:%1/check").arg(delayedHook.serverPort()));
                    if (!clickItem(window->findChild<QQuickItem*>("startAccountChecks")) ||
                        !waitForIdle(*checks, &mb2::desktop::AccountChecks::changed))
                        return fail("Cannot check pending accounts");
                    settle();
                    auto* client = delayedHook.nextPendingConnection();
                    if (!client || exits || !preferences.automation()->pending())
                        return fail("Account check exit did not wait for automation");
                    client->readAll();
                    client->write("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
                    client->disconnectFromHost();
                    settle();
                    QObject::disconnect(connection);
                    if (checks->total() != 1 || checks->accountAt(0) != pendingAccount || !checks->successful() ||
                        exits != 1 || !clickItem(dismiss)) return fail("Clean exit or new account scope failed");
                    settle();
                    if (!clickItem(check)) return fail("Cannot review accounts again");
                    settle();
                    if (exitChoice->property("checked").toBool() || !clickItem(dismiss))
                        return fail("Opt-in exit persisted");
                    settle();
                }
                search->setProperty("text", QStringLiteral("USER088"));
                QCoreApplication::processEvents();
                if (count->property("count").toInt() != 1)
                    return fail("Searching 100 sessions did not find the requested account");
                QMetaObject::invokeMethod(choices, "close");
                window->setProperty("sessions", QVariantList{QVariant::fromValue(&account)});
                mb2::desktop::AccountTest::setExample(account, false);
                QTemporaryDir doctorFixture;
                if (!doctorFixture.isValid() || !stageDoctor(doctorFixture, true)) return fail("Cannot stage desktop import");
                auto* doctorNav = window->findChild<QObject*>("megaDoctorNav");
                auto* doctorButton = window->findChild<QObject*>("doctorMode");
                auto* applyDoctor = window->findChild<QObject*>("applyAccounts");
                if (!doctorNav || !doctorButton || !applyDoctor || !QMetaObject::invokeMethod(doctorNav, "clicked") ||
                    !QMetaObject::invokeMethod(window->findChild<QObject*>("importAccountsButton"), "clicked") ||
                    !doctorButton->property("visible").toBool() || !QMetaObject::invokeMethod(doctorButton, "clicked") ||
                    !importDialog->property("fromDoctor").toBool()) return fail("MegaDoctor import missing from Import accounts");
                accountBook.previewDoctor(QUrl::fromLocalFile(doctorFixture.path()), {});
                auto* pass = importDialog->findChild<QObject*>("doctorPassword");
                if (!waitForIdle(accountBook, &mb2::desktop::AccountBook::changed) || !pass ||
                    !pass->property("visible").toBool() || applyDoctor->property("enabled").toBool() ||
                    !pass->setProperty("text", QStringLiteral("Caf\u00e9-2026!")) ||
                    !QMetaObject::invokeMethod(pass, "accepted") || !pass->property("text").toString().isEmpty())
                    return fail("Protected MegaDoctor preview did not prompt or clear the password");
                if (!waitForIdle(accountBook, &mb2::desktop::AccountBook::changed) || accountBook.count() != 2 ||
                    pass->property("visible").toBool())
                    return fail("Could not preview both saved MegaDoctor accounts");
                settle();
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("doctor-import-spanish.png"))) ||
                    !applyDoctor->property("enabled").toBool() || !QMetaObject::invokeMethod(applyDoctor, "clicked") ||
                    !waitForIdle(accountBook, &mb2::desktop::AccountBook::changed))
                    return fail("Could not apply the desktop import");
                settle();
                const bool displayed = count->property("count").toInt() == 2 && !importDialog->property("visible").toBool()
                    && doctorTree->property("rows").toInt() == 1;
                QVariantList savedSessions;
                for (auto* saved : account.findChildren<mb2::desktop::AccountController*>())
                    if (saved->remembered()) savedSessions.append(QVariant::fromValue(saved));
                auto* backupWindow = window->findChild<QObject*>("accountBackupDialog");
                if (!backupWindow || !clickItem(markCompact)) return fail("Cannot select saved accounts for export");
                settle();
                preferences.setZoomPercent(150);
                quickWindow->resize(quickWindow->minimumSize());
                settle();
                for (auto* objectName : {"changeAllocationExclusion", "copyAccountEmails", "exportAccountsButton", "removeSelectedAccounts"}) {
                    auto* control = visibleChild(visibleChild, scene, objectName);
                    auto* label = control ? control->property("contentItem").value<QObject*>() : nullptr;
                    // An icon-only button has no caption. Qt can retain the previous
                    // wide layout's truncation flag when the text becomes empty.
                    if (!control || !label || (!label->property("text").toString().isEmpty() &&
                                               label->property("truncated").toBool()) ||
                        !screen.contains(control->mapRectToScene(control->boundingRect()))) {
                        qWarning() << objectName << screen << quickWindow->size()
                                   << (control ? control->mapRectToScene(control->boundingRect()) : QRectF())
                                   << (label && label->property("truncated").toBool());
                        quickWindow->grabWindow().save(output.filePath("selection-overflow.png"));
                        return fail("Account selection actions clipped at maximum zoom");
                    }
                }
                if (!quickWindow->grabWindow().save(output.filePath("account-selection-compact-spanish.png")))
                    return fail("Cannot capture the compact selection");
                quickWindow->resize(normalSize);
                preferences.setZoomPercent(100);
                settle();
                if (!clickItem(visibleChild(visibleChild, scene, "exportAccountsButton")))
                    return fail("Cannot open the encrypted account backup");
                settle();
                if (!backupWindow->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("account-backup-spanish.png")) ||
                    !QMetaObject::invokeMethod(backupWindow, "close") || !clickItem(markCompact))
                    return fail("Cannot review the account selection");
                settle();
                auto* updateLocal = window->findChild<QObject*>("updateLocalPasswords");
                if (!updateLocal || !QMetaObject::invokeMethod(importButton, "clicked")) return fail("No update dialog");
                settle();
                accountLines->setProperty("text", QStringLiteral("user@example.test#demo-1\nviaje@example.test#demo-2"));
                if (accountBook.updateCount() != 1 || !updateLocal->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(updateLocal, "click")) return fail("Missing update option");
                settle();
                if (!quickWindow->grabWindow().save(output.filePath("account-updates-spanish.png")))
                    return fail("Cannot capture local changes");
                QMetaObject::invokeMethod(importDialog, "close");
                settle();
                if (accountBook.updateCount() || updateLocal->property("checked").toBool() ||
                    !accountLines->property("text").toString().isEmpty()) return fail("Password draft survived dismissal");
                auto* mailAction = window->findChild<QObject*>("readMailTm");
                auto* inbox = window->findChild<QObject*>("doctorInbox");
                auto* savedPassword = window->findChild<QObject*>("useSavedMailboxPassword");
                auto* login = window->findChild<QObject*>("openInbox");
                if (!mailAction || !inbox || !login || !savedPassword || !QMetaObject::invokeMethod(mailAction, "triggered"))
                    return fail("No Mail.tm action in MegaDoctor");
                settle();
                if (!inbox->property("visible").toBool() || savedPassword->property("checked").toBool() ||
                    login->property("enabled").toBool() || accountBook.mailbox()->property("busy").toBool())
                    return fail("Opening a mailbox must never send credentials");
                savedPassword->setProperty("checked", true);
                settle();
                if (!login->property("enabled").toBool() || !quickWindow->grabWindow().save(output.filePath("inbox-spanish.png")))
                    return fail("Could not display the mailbox for an imported account");
                QMetaObject::invokeMethod(inbox, "close");
                settle();
                if (savedPassword->property("checked").toBool()) return fail("Mailbox consent leaked to another account");
                auto* allMail = window->findChild<QObject*>("selectVisibleAccounts");
                auto* firstAddress = visibleChild(visibleChild, scene, "accountTableRow0");
                auto* nextMailbox = window->findChild<QQuickItem*>("nextMailbox");
                auto* previousMailbox = window->findChild<QQuickItem*>("previousMailbox");
                auto* mailboxField = window->findChild<QObject*>("mailboxPassword");
                auto* address = window->findChild<QObject*>("inboxAddress");
                if (!allMail || !nextMailbox || !previousMailbox || !mailboxField || !address ||
                    !QMetaObject::invokeMethod(allMail, "click") || !clickItem(firstAddress, Qt::RightButton))
                    return fail("Cannot open the selected accounts menu");
                settle();
                auto* selectedMail = window->findChild<QQuickItem*>("readSelectedMailTm");
                if (!selectedMail || !selectedMail->property("text").toString().contains("(2)") ||
                    !quickWindow->grabWindow().save(output.filePath("inbox-menu-spanish.png")) ||
                    !clickItem(selectedMail)) return fail("No mail action for both checked rows");
                settle();
                auto& box = *static_cast<mb2::desktop::MailInbox*>(accountBook.mailbox());
                const auto firstEmail = address->property("text").toString();
                if (firstEmail.isEmpty() || !nextMailbox->isEnabled() || previousMailbox->isEnabled() ||
                    !nextMailbox->isVisible() || box.authenticated() || box.busy() ||
                    !quickWindow->grabWindow().save(output.filePath("inbox-selection-spanish.png")))
                    return fail("Selection opened the wrong mailbox or sent credentials");
                mb2::desktop::AccountTest::demoInbox(box);
                savedPassword->setProperty("checked", true);
                if (!QMetaObject::invokeMethod(login, "clicked")) return fail("Cannot open simulated mailbox");
                settle();
                if (!box.authenticated() || box.messages().size() != 1) return fail("Fixture mailbox did not open");
                box.read(0);
                settle();
                if (box.body().isEmpty() || !quickWindow->grabWindow().save(output.filePath("inbox-body-spanish.png")) ||
                    !clickItem(nextMailbox)) return fail("Could not read the simulated message or switch accounts");
                settle();
                if (address->property("text").toString() == firstEmail || nextMailbox->isEnabled() ||
                    !previousMailbox->isEnabled() || savedPassword->property("checked").toBool() ||
                    login->property("enabled").toBool() || box.busy() || box.authenticated() ||
                    !box.messages().isEmpty() || !box.body().isEmpty() || box.selected() != -1)
                    return fail("The previous mailbox was not cleared before switching");
                mailboxField->setProperty("text", QStringLiteral("temporary fixture"));
                if (!clickItem(previousMailbox) || !mailboxField->property("text").toString().isEmpty() ||
                    address->property("text").toString() != firstEmail || login->property("enabled").toBool())
                    return fail("Another mailbox inherited the typed password");
                if (box.authorizedCount() != 1 || !clickItem(nextMailbox)) return fail("Missing authorized inbox");
                const auto secondEmail = address->property("text").toString();
                savedPassword->setProperty("checked", true);
                if (!QMetaObject::invokeMethod(login, "clicked")) return fail("Second simulated mailbox");
                settle();
                auto* combine = window->findChild<QQuickItem*>("combineInbox");
                auto* copyMail = window->findChild<QQuickItem*>("copyCombinedInbox");
                auto* mailBody = window->findChild<QQuickItem*>("mailboxBody");
                if (!combine || !copyMail || !mailBody || box.authorizedCount() != 2 || !clickItem(combine))
                    return fail("Missing combined mail reader");
                settle();
                const auto content = box.combined();
                if (box.gathering() || !copyMail->isEnabled() || !copyMail->isVisible() ||
                    !content.contains(firstEmail) || content.indexOf(secondEmail) <= content.indexOf(firstEmail) ||
                    content.count("Mensaje de prueba") != 2 || content.contains("demo-token") ||
                    mailBody->property("text").toString() != content ||
                    !quickWindow->grabWindow().save(output.filePath("inbox-combined-spanish.png")))
                    return fail("Simulated inboxes not combined in order");
                QMetaObject::invokeMethod(inbox, "close");
                settle();
                if (box.authorizedCount() || !box.combined().isEmpty() || box.authenticated())
                    return fail("Mail session remained after closing");
                if (!QMetaObject::invokeMethod(allMail, "click")) return fail("Could not unmark mail list");
                // No session has been opened. A single eligible imported account is enough.
                if (!QMetaObject::invokeMethod(batch, "showFiles", Q_ARG(QVariant, singleInput)) || !inspected() ||
                    !allocation->property("checked").toBool() || !startBatch->property("enabled").toBool())
                    return fail("Automatic upload required a manual login or account selection after import");
                QMetaObject::invokeMethod(batch, "close");
                if (!QMetaObject::invokeMethod(openSearch, "clicked")) return fail("Search action unavailable after import");
                savedQuery->setProperty("text", QStringLiteral("https://mega.nz/file/abcdAb12#dummy"));
                if (!QMetaObject::invokeMethod(savedQuery, "accepted")) return fail("Cannot start search");
                settle();
                const bool located = accountBook.matches().size() == 1 &&
                    accountBook.matches().first().toMap().value("email") == "user@example.test";
                QMetaObject::invokeMethod(savedFiles, "close");
                settle();
                {
                    auto* checks = accountBook.checks();
                    auto sdk = std::make_shared<mb2::desktop::AccountTest::CheckSession>();
                    sdk->address = "user@example.test";
                    sdk->password = QStringLiteral("test#🔑1").toStdString();
                    mb2::desktop::AccountTest::checkUsingSdkFixture(*checks, sdk);
                    search->setProperty("text", QStringLiteral("user@example.test"));
                    settle();
                    if (count->property("count").toInt() != 1 || !clickItem(markCompact) ||
                        !clickItem(window->findChild<QQuickItem*>("checkAccounts")) ||
                        !waitForIdle(*checks, &mb2::desktop::AccountChecks::changed))
                        return fail("Cannot run one-click imported account check");
                    settle();
                    auto* checked = qobject_cast<mb2::desktop::AccountController*>(checks->accountAt(0));
                    if (!checked || checks->updated() != 1 || checks->total() != 1 || sdk->logins != 1 ||
                        sdk->closed != 1 || !mb2::desktop::AccountTest::checkedTree(*checked) ||
                        !quickWindow->grabWindow().save(output.filePath("doctor-one-check-spanish.png")) ||
                        !clickItem(window->findChild<QQuickItem*>("closeAccountChecks")))
                        return fail("Single imported account check did not refresh the cached tree");
                    settle();
                    if (!clickItem(markCompact)) return fail("Cannot clear single selection");
                    search->setProperty("text", QString{});
                }
                accountBook.removeMany(savedSessions);
                if (!waitForIdle(accountBook, &mb2::desktop::AccountBook::changed) || savedSessions.size() != 2 ||
                    !displayed || !located) return fail("Could not display, locate or remove synthetic MegaDoctor accounts");
                QMetaObject::invokeMethod(choices, "close");
                settle();
                if (!clickItem(window->findChild<QQuickItem*>(QStringLiteral("streamingButton"))))
                    return fail("Streaming navigation missing");
                settle();
                const auto checkOverflow = [&](QQuickItem* field, const QString& name) {
                    auto* bar = window->findChild<QQuickItem*>(name + "Bar");
                    if (!field || !bar || !field->isVisible()) return false;
                    auto* thumb = bar->property("contentItem").value<QQuickItem*>();
                    if (!thumb) return false;
                    const auto previous = field->property("text").toString();
                    field->setProperty("text", QStringLiteral("192.0.2.1:8080\n").repeated(80));
                    // Basic fades transient scrollbars after 450 + 200 ms.
                    QEventLoop idle;
                    QTimer::singleShot(900, &idle, &QEventLoop::quit);
                    idle.exec();
                    const bool shown = bar->isVisible() && bar->width() > 0 && bar->height() > 0 &&
                        bar->property("size").toReal() < 1 && thumb->opacity() > 0;
                    if (shown && name == "proxyPasteScroll")
                        quickWindow->grabWindow().save(output.filePath("proxy-overflow.png"));
                    field->setProperty("text", QString{});
                    settle();
                    const bool hidden = !bar->isVisible() && bar->property("size").toReal() >= 1;
                    field->setProperty("text", previous);
                    if (!shown || !hidden) std::cerr << name.toStdString() << " overflow " << shown << " cleared " << hidden << '\n';
                    return shown && hidden;
                };
                auto* streamField = window->findChild<QQuickItem*>(QStringLiteral("streamingLinks"));
                if (!checkOverflow(streamField, "streamingLinkScroll"))
                    return fail("Streaming text overflow did not control its scrollbar");
                auto* streamBox = window->findChild<QQuickItem*>("streamingLinkScroll");
                auto* streamAction = window->findChild<QQuickItem*>("streamToggle");
                auto* streamPort = window->findChild<QQuickItem*>("streamPort");
                settle();
                if (!streamBox || !streamAction || !streamPort ||
                    std::abs(streamAction->mapToItem(streamBox, QPointF(streamAction->width(), 0)).x() -
                             streamBox->width()) > 2 ||
                    std::abs(streamAction->mapToItem(streamPort, streamAction->boundingRect().center()).y() -
                             streamPort->height() / 2) > 2 ||
                    std::abs(streamAction->height() - streamPort->height()) > 2 ||
                    !quickWindow->grabWindow().save(output.filePath("streaming-spanish.png")))
                    return fail("Streaming action must align with the port field and right edge of the editor");
                const auto streamPasteText = QStringLiteral("Title 1 x 01.mkv [857.19 MB] https://megacrypter.example.org/!abcdefghijklmnop!93abf3d4");
                QGuiApplication::clipboard()->setText(streamPasteText);
                if (!verifyEditor(window, streamField, true) || streamField->property("text").toString() != streamPasteText ||
                    mb2::desktop::DesktopPreferences::extractLinks(streamPasteText).size() != 1)
                    return fail("Streaming context paste or mixed link extraction failed");
                streamField->setProperty("text", QString{});
                window->setProperty("page", 3);
                auto* toggle = window->findChild<QObject*>(QStringLiteral("requireSmartProxy"));
                if (!waitForIdle(proxies) || !toggle || !QMetaObject::invokeMethod(toggle, "click") || !proxies.requiredByDefault())
                    return fail("Spanish settings switch missing");
                QElapsedTimer motion;
                motion.start();
                while (motion.elapsed() < 260) {
                    QCoreApplication::processEvents();
                    QThread::msleep(8);
                }
                const auto proxySize = quickWindow->size();
                quickWindow->resize(1325, 808);
                settle();
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("smartproxy-on-spanish.png"))) ||
                    !QMetaObject::invokeMethod(toggle, "click") || proxies.requiredByDefault())
                    return fail("Could not capture or reset SmartProxy");
                auto* smartPage = window->findChild<QObject*>("smartProxyPage");
                const auto ratingMatches = [&](int rank, int score, const QString& expected) {
                    QString actual;
                    return smartPage && QMetaObject::invokeMethod(smartPage, "rating", Q_RETURN_ARG(QString, actual),
                        Q_ARG(int, rank), Q_ARG(int, score)) && actual == expected;
                };
                if (!ratingMatches(1, 0, QStringLiteral("—")) || !ratingMatches(2, 85, QString{}))
                    return fail("Untried or blocked proxy displayed stars");
                for (int points = 1; points <= 100; ++points)
                    if (!ratingMatches(0, points, QString((points + 19) / 20, QChar(0x2605))))
                        return fail("Incorrect SmartProxy star rating");
                auto* testPanel = window->findChild<QQuickItem*>("proxyTestPanel");
                auto* test = window->findChild<QQuickItem*>("testProxyList");
                auto* blocked = window->findChild<QQuickItem*>("testBlockedProxies");
                if (!testPanel || !test || !blocked || !testPanel->isAncestorOf(test) || !testPanel->isAncestorOf(blocked) ||
                    test->property("text").toString() != QCoreApplication::translate("AutomationPage", "Test")) return fail("Proxy test controls are not grouped");
                auto* feedEditor = window->findChild<QQuickItem*>("editProxySources");
                if (!feedEditor || testPanel->mapToScene({}).x() <= feedEditor->mapToScene({}).x() + feedEditor->width())
                    return fail("Proxy test panel is not to the right of the list controls");
                auto* lastButton = window->findChild<QQuickItem*>("removeAllProxies");
                if (!lastButton || lastButton->height() > lastButton->implicitHeight() + 6 || qAbs(testPanel->mapToScene({0, testPanel->height()}).y() -
                                       lastButton->mapToScene({0, lastButton->height()}).y()) > 1)
                    return fail("Test panel bottom does not align with actions");
                quickWindow->resize(proxySize);
                for (int zoom : {100, 125, 150}) {
                    preferences.setZoomPercent(zoom);
                    if (zoom != 100) quickWindow->resize(quickWindow->minimumSize());
                    settle();
                    for (auto name : {"editProxyLists", "exportAllProxies", "exportWorking", "testProxyList", "editProxySources", "resetProxyRanking",
                                      "removeAllProxies", "restoreProxyDefaults", "advancedProxySettings", "refreshProxySources"}) {
                        auto* action = window->findChild<QQuickItem*>(QString::fromLatin1(name));
                        auto* label = action ? action->property("contentItem").value<QQuickItem*>() : nullptr;
                        if (!label || !action->isVisible() || label->property("truncated").toBool() ||
                            label->width() < label->implicitWidth())
                            return fail("Clipped Spanish SmartProxy action");
                    }
                }
                preferences.setZoomPercent(100);
                quickWindow->resize(proxySize);
                settle();
                auto* edit = window->findChild<QObject*>(QStringLiteral("editProxyLists"));
                auto* settings = window->findChild<QObject*>(QStringLiteral("proxyOptions"));
                if (!waitForIdle(proxies) || !edit || !settings || !QMetaObject::invokeMethod(edit, "clicked")) {
                    return fail("Could not open Spanish proxy settings");
                }
                QCoreApplication::processEvents();
                auto* inputMode = window->findChild<QQuickItem*>("proxyInputMode");
                auto* proxyHost = window->findChild<QQuickItem*>("proxyHost");
                auto* urlsField = window->findChild<QQuickItem*>("smartProxyFeedUrls");
                if (!inputMode || !proxyHost || !proxyHost->isVisible() || !proxyHost->property("text").toString().isEmpty() ||
                    !urlsField || !inputMode->setProperty("currentIndex", 2)) return fail("Proxy form did not open empty");
                settle();
                auto* atStartup = window->findChild<QQuickItem*>("refreshProxiesOnStartup");
                auto* permanent = window->findChild<QQuickItem*>("blockFailedTests");
                if (!atStartup || !atStartup->isVisible() || !atStartup->property("checked").toBool() ||
                    !permanent || !permanent->property("checked").toBool())
                    return fail("Missing SmartProxy default switches");
                auto* automatic = window->findChild<QQuickItem*>("proxyAutoProtocol");
                auto* protocol = window->findChild<QQuickItem*>("proxyProtocol");
                if (!automatic || automatic->isVisible() || !protocol || protocol->isVisible() ||
                    !urlsField->isVisible() || urlsField->property("count").toInt() != 1)
                    return fail("Remote lists must start with one independent protocol selector");
                const auto feedItem = [&](const QString& name) {
                    return visibleChild(visibleChild, quickWindow->contentItem(), name);
                };
                auto* firstUrl = feedItem("proxyFeedUrl0");
                if (!firstUrl || !firstUrl->property("text").toString().isEmpty() ||
                    !clickItem(feedItem("proxyFeedAdd0"))) return fail("Cannot add a remote URL field");
                settle();
                if (urlsField->property("count").toInt() != 2 || !clickItem(feedItem("proxyFeedRemove1")))
                    return fail("Cannot remove one remote URL field");
                settle();
                firstUrl = feedItem("proxyFeedUrl0");
                QGuiApplication::clipboard()->setText("socks5h https://example.org/a.txt\nsocks4a https://example.org/b.txt\nhttps://example.org/c.txt");
                if (!firstUrl || !QMetaObject::invokeMethod(firstUrl, "paste")) return fail("Cannot paste remote URLs");
                settle();
                const auto validFeed = [&](int row, const QString& value, int type) {
                    auto* field = feedItem("proxyFeedUrl" + QString::number(row));
                    auto* combo = feedItem("proxyFeedType" + QString::number(row));
                    return field && combo && field->property("text").toString() == value &&
                        combo->property("currentIndex").toInt() == type && combo->mapToScene({}).x() < field->mapToScene({}).x();
                };
                if (urlsField->property("count").toInt() != 3 || !validFeed(0, "https://example.org/a.txt", 3) ||
                    !validFeed(1, "https://example.org/b.txt", 4) || !validFeed(2, "https://example.org/c.txt", 0) ||
                    !quickWindow->grabWindow().save(output.filePath("proxy-feeds.png")) ||
                    !clickItem(feedItem("proxyFeedRemove1"))) return fail("Mixed remote URLs did not retain individual types");
                settle();
                if (!validFeed(1, "https://example.org/c.txt", 0)) return fail("Removal shifted the proxy type");
                auto* last = feedItem("proxyFeedUrl1");
                if (!last) return fail("Missing remote URL field");
                QMetaObject::invokeMethod(last, "selectAll");
                QGuiApplication::clipboard()->setText(QStringLiteral("https://example.org/list.txt\n").repeated(80));
                if (!QMetaObject::invokeMethod(last, "paste")) return fail("Cannot paste long URL list");
                settle();
                auto* feedBar = window->findChild<QQuickItem*>("proxyFeedScrollBar");
                if (!feedBar || !feedBar->isVisible() || feedBar->property("size").toReal() >= 1 ||
                    urlsField->property("count").toInt() != 81 || !inputMode->setProperty("currentIndex", 1))
                    return fail("Remote URL rows did not scroll");
                settle();
                if (!automatic->isVisible() || !automatic->setProperty("checked", false) ||
                    !protocol->isVisible() || !automatic->setProperty("checked", true))
                    return fail("Pasted proxies lost the shared protocol selector");
                auto* pasteField = window->findChild<QQuickItem*>(QStringLiteral("smartProxySources"));
                if (!checkOverflow(pasteField, "proxyPasteScroll"))
                    return fail("Pasted proxies overflow did not control its scrollbar");
                if (!verifyEditor(window, pasteField, false))
                    return fail("No SmartProxy list edit menu");
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("proxy-spanish.png"))))
                    return fail("Could not capture Spanish proxy settings");
                QMetaObject::invokeMethod(settings, "close");
                auto* advancedAction = window->findChild<QQuickItem*>("advancedProxySettings");
                auto* advancedOptions = window->findChild<QObject*>("advancedProxyOptions");
                if (!advancedAction || !advancedOptions || !clickItem(advancedAction))
                    return fail("Cannot open advanced settings with the SmartProxy button");
                settle();
                for (auto name : {"proxyRefresh", "proxyTimeout", "proxyBlock", "proxyShuffle",
                                  "rotateProxyAfterSuccess"}) {
                    auto* field = window->findChild<QQuickItem*>(QString::fromLatin1(name));
                    if (!field || !field->isVisible() || field->width() <= 0 ||
                        settings->property("visible").toBool() || !advancedOptions->property("visible").toBool())
                        return fail("Missing field in advanced SmartProxy settings");
                }
                for (auto name : {"proxyRefresh", "proxyTimeout", "proxyBlock", "directRecheckMinutes"}) {
                    auto* field = window->findChild<QQuickItem*>(QString::fromLatin1(name));
                    if (!field || !field->parentItem() || !field->parentItem()->parentItem())
                        return fail("Missing advanced SmartProxy numeric field");
                    if (!field->isVisible() && field->objectName() == "directRecheckMinutes") continue;
                    auto* column = field->parentItem()->parentItem();
                    const auto right = field->mapToItem(column, {field->width(), 0}).x();
                    if (qAbs(right - column->width()) > 1)
                        return fail("Advanced SmartProxy values must align with the right edge of the form");
                }
                if (!quickWindow->grabWindow().save(output.filePath("proxy-advanced-spanish.png")))
                    return fail("Cannot capture advanced settings");
                QMetaObject::invokeMethod(advancedOptions, "close");
                window->setProperty("page", 0);
                QCoreApplication::processEvents();
                controller.suspendAll(true);
                preferences.setFreezeDownloads(true);
                if (!controller.enqueue(QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"),
                        QUrl::fromLocalFile(directory.filePath(QStringLiteral("Fotografías de verano.zip")))))
                    return fail("Could not stage a cancelled transfer for the Spanish screen");
                preferences.setFreezeDownloads(false);
                if (!waitForIdle(controller) || !controller.hasFrozen() || displayStatus(controller, 0) != "Congelada" ||
                    !clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "unfreezeAll")) ||
                    !waitForIdle(controller) || controller.hasFrozen() || !controller.suspended() || controller.activeCount())
                    return fail("Unfreezing downloads changed global pause");
                controller.cancelDownloads();
                if (!waitForIdle(controller) || controller.queuedCount() || controller.activeCount()) return fail("Cancellation failed");
                controller.suspendAll(false);
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("queue-spanish.png"))))
                    return fail("Could not capture the Spanish queue");
                window->setProperty("page", 1);
                settle();
                auto* removal = window->findChild<QObject*>("confirmClearHistory");
                auto* history = controller.history();
                const auto existingCount = history->rowCount();
                const auto resultId = history->roleNames().key("resultId");
                const auto selectedId = history->index(0, 0).data(resultId).toString();
                if (existingCount < 1 || selectedId.isEmpty()) return fail("Missing history selection");
                const auto openRemoval = [&] {
                    return clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "removeHistory0"))
                        && removal && removal->property("visible").toBool()
                        && removal->property("downloadName").toString() == QStringLiteral("Fotografías de verano.zip");
                };
                if (!openRemoval() || !QMetaObject::invokeMethod(removal, "reject"))
                    return fail("Missing confirmation for a resumable download");
                settle();
                if (controller.rowCount() != 1 || history->rowCount() != existingCount ||
                    history->index(0, 0).data(resultId).toString() != selectedId || !openRemoval() ||
                    !quickWindow->grabWindow().save(output.filePath("history-remove-spanish.png")))
                    return fail("Cancelling history removal affected the download");
                // A new completion can move the selected row while the dialog is open.
                controller.recordUpload("later.bin", 1, true, false, 1);
                if (!waitForIdle(controller) || history->rowCount() != existingCount + 1 ||
                    history->index(1, 0).data(resultId).toString() != selectedId ||
                    !QMetaObject::invokeMethod(removal, "accept") || !waitForIdle(controller) ||
                    controller.rowCount() != 1 || controller.index(0).data().toString() != "later.bin" ||
                    history->index(0, 0).data().toString() != "later.bin" || history->rowCount() != existingCount)
                    return fail("Confirmation removed a different transfer after an insertion");
                for (int i = 0; i < existingCount; ++i)
                    if (history->index(i, 0).data(resultId).toString() == selectedId)
                        return fail("The selected download survived confirmation");
                qInfo() << "History confirmation: preserved a completion arriving with the dialog open";
                controller.dismissResult(0);
                window->setProperty("page", 0);
                if (!waitForIdle(controller)) return fail("Could not clear the Spanish transfer fixture");
                controller.clearHistory();
                if (!waitForIdle(controller) || controller.history()->rowCount() || controller.rowCount())
                    return fail("Previous samples still visible before provider test");
                controller.suspendAll(true);
                if (!controller.enqueueFolder(QUrl::fromLocalFile(directory.path()), {
                        {0, "Manual.pdf", 0, "https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"},
                        {0, "Datos.zip", 0, "https://example.test/!abcdefghijklmnop!abcd1234"},
                        {1, "Fotos/Paisaje.jpg", 1, "https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA", true}},
                        false) || !waitForIdle(controller)) return fail("Provider icon setup failed");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                const auto checkProviderPlacement = [&] {
                    QSet<QString> marked;
                    const auto visit = [&](auto& self, QQuickItem* item) -> bool {
                        if (!item->isVisible()) return true;
                        if (item->objectName() == "transferProvider") {
                            auto* title = item->parentItem();
                            auto* label = visibleChild(visibleChild, title, "transferFileName");
                            if (!label || label->width() < 40 || item->x() < label->x() + label->width() + 8 ||
                                item->height() < 34 || item->x() + item->width() > title->width() + 0.5 ||
                                item->width() < (title->property("crypter").toBool() ? 112 : 34)) return false;
                            marked.insert(label->property("text").toString());
                        }
                        for (auto* child : item->childItems())
                            if (!self(self, child)) return false;
                        return true;
                    };
                    return visit(visit, quickWindow->contentItem()) &&
                           marked == QSet<QString>{"Manual.pdf", "Datos.zip", "Paisaje.jpg"};
                };
                if (!checkProviderPlacement()) return fail("Provider marks missing or misplaced in downloads");
                const auto* group = visibleChild(visibleChild, quickWindow->contentItem(), "downloadFolderHeader");
                if (!group || group->property("members").toInt() != 1 ||
                    !group->property("section").toString().endsWith("/Fotos"))
                    return fail("Missing full-folder download header");
                if (!quickWindow->grabWindow().save(output.filePath("providers-spanish.png"))) return fail("No provider image");
                controller.cancelDownloads();
                if (!waitForIdle(controller) || controller.history()->rowCount() != 3) {
                    qWarning() << "Provider fixture" << controller.history()->rowCount() << controller.rowCount()
                               << controller.queuedCount() << controller.historyMessage();
                    return fail("Incomplete history for three providers");
                }
                for (auto* model : {static_cast<QAbstractItemModel*>(&controller), controller.history()}) {
                    QSet<int> origins;
                    for (int i = 0; i < 3; ++i)
                        origins.insert(model->index(i, 0).data(model->roleNames().key("downloadOrigin")).toInt());
                    if (origins != QSet<int>{1,2,3}) return fail("Lost download origin in list or history");
                }
                if (controller.downloads()->rowCount()) return fail("Cancelled providers remained in Transfers");
                window->setProperty("page", 1);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!checkProviderPlacement()) return fail("Provider marks missing or misplaced in history");
                if (!quickWindow->grabWindow().save(output.filePath("history-providers-spanish.png"))) return fail("No history image");
                auto* historyOpen = visibleChild(visibleChild, quickWindow->contentItem(), "historyFolder1");
                if (!historyOpen || !clickItem(visibleChild(visibleChild, quickWindow->contentItem(), "historyLink1")) ||
                    !waitForIdle(controller)) return fail("History folder or original link action missing");
                settle();
                auto* linkPreview = window->findChild<QObject*>("historyOriginalLink");
                auto* copyHistory = window->findChild<QObject*>("historyCopyLink");
                const QString originalSource = "https://example.test/!abcdefghijklmnop!abcd1234";
                if (!linkPreview || !copyHistory || linkPreview->property("text").toString() != originalSource ||
                    !quickWindow->grabWindow().save(output.filePath("history-link-spanish.png")) ||
                    !QMetaObject::invokeMethod(copyHistory, "clicked") ||
                    QGuiApplication::clipboard()->text() != originalSource) return fail("Could not inspect and copy a history URL");
                settle();
                window->setProperty("page", 0);
                controller.dismissFinished(1);
                controller.clearHistory();
                if (!waitForIdle(controller)) return fail("Could not clear the provider fixture");
                const QByteArray folderSource("https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA");
                if (!controller.enqueueFolder(QUrl::fromLocalFile(directory.path()), {
                        {1, "Trip/a.jpg", 1, folderSource, true},
                        {2, "Trip/Photos/b.jpg", 2, folderSource, true},
                        {3, "Partial/one.txt", 1, folderSource, false}}, false) || !waitForIdle(controller))
                    return fail("Could not prepare nested download fixture");
                settle();
                auto* grouped = controller.downloads();
                const auto folderRole = grouped->roleNames().key("folderRoot");
                const auto memberRole = grouped->roleNames().key("folderMember");
                const auto rootName = grouped->index(0, 0).data(folderRole).toString();
                int visibleHeaders = 0;
                const auto checkHeaders = [&](auto& visit, QQuickItem* item) -> void {
                    if (!item->isVisible()) return;
                    if (item->objectName() == "downloadFolderName") ++visibleHeaders;
                    for (auto* child : item->childItems()) visit(visit, child);
                };
                checkHeaders(checkHeaders, quickWindow->contentItem());
                if (visibleHeaders != 1 || !rootName.endsWith("/Trip") || grouped->index(1, 0).data(folderRole).toString() != rootName ||
                    !grouped->index(2, 0).data(folderRole).toString().isEmpty() ||
                    grouped->index(1, 0).data(memberRole).toString() != "Photos/b.jpg" ||
                    controller.folderFiles(rootName) != 2 ||
                    !quickWindow->grabWindow().save(output.filePath("nested-downloads.png")))
                    return fail("Nested downloads lost their folder or absorbed a partial selection");
                controller.cancelDownloads();
                if (!waitForIdle(controller)) return fail("Download group cancellation did not settle");
                controller.dismissFinished(1);
                controller.clearHistory();
                controller.suspendAll(false);
                if (!waitForIdle(controller)) return fail("Could not clear the nested folder fixture");
                auto* progressTabs = window->findChild<QObject*>("transferTabs");
                if (!progressTabs) return fail("No progress tabs");
                const auto verifyBars = [&](bool upload) {
                    progressTabs->setProperty("currentIndex", upload ? 1 : 0);
                    settle();
                    QList<QQuickItem*> tracks;
                    QQuickItem* buttons = nullptr;
                    const auto visit = [&](auto& self, QQuickItem* item) -> void {
                        if (!item->isVisible()) return;
                        if (item->objectName() == "progressTrack") tracks.append(item);
                        if (item->objectName() == (upload ? "activeUploadMenu1" : "rowActions1")) buttons = item;
                        for (auto* child : item->childItems()) self(self, child);
                    };
                    visit(visit, quickWindow->contentItem());
                    return buttons && tracks.size() == 2 && tracks[0]->width() > 150 &&
                        std::abs(buttons->mapToScene({}).x() -
                                 tracks[0]->mapToScene({tracks[0]->width() + (upload ? 12 : 10), 0}).x()) < 2 &&
                        tracks[0]->width() == tracks[1]->width() &&
                        tracks[0]->mapToScene({}).x() == tracks[1]->mapToScene({}).x() &&
                        quickWindow->grabWindow().save(output.filePath(upload ? "aligned-uploads-spanish.png" :
                                                                                "aligned-progress-spanish.png"));
                };
                if (!mb2::desktop::AccountTest::progressFixture(controller, [&] { return verifyBars(false); }) ||
                    !mb2::desktop::AccountTest::uploadProgressFixture(window, account, [&] { return verifyBars(true); }))
                    return fail("Progress columns moved or left a gap before the action buttons");
                progressTabs->setProperty("currentIndex", 0);
                settle();
                auto* copyNotice = window->findChild<QQuickItem*>("copyNotice");
                if (copyNotice && copyNotice->isVisible()) {
                    QEventLoop dismiss;
                    QObject::connect(copyNotice, &QQuickItem::visibleChanged, &dismiss, &QEventLoop::quit);
                    QTimer::singleShot(3000, &dismiss, &QEventLoop::quit);
                    dismiss.exec();
                    if (copyNotice->isVisible()) return fail("Copy confirmation did not disappear");
                }
                if (!mb2::desktop::AccountTest::waitFixture(controller, [&] {
                        quickWindow->grabWindow();
                        QCoreApplication::processEvents();
                        auto* banner = window->findChild<QQuickItem*>("downloadQuotaBanner");
                        if (!banner || !banner->isVisible() || banner->property("secondsLeft").toInt() <= 0 ||
                            banner->property("retryAt").toString() != controller.publicQuotaTime() ||
                            !quickWindow->grabWindow().save(output.filePath(QStringLiteral("wait-spanish.png"))))
                            return false;
                        window->setProperty("page", 3);
                        settle();
                        auto* quota = window->findChild<QQuickItem*>("proxyQuotaNotice");
                        const bool ok = quota && quota->isVisible() &&
                            quota->property("text").toString().startsWith(mb2::desktop::TransferController::tr("Direct MEGA download quota reached. Retry at %1.").section("%1", 0, 0)) &&
                            quota->property("text").toString().contains(controller.publicQuotaTime()) &&
                            quickWindow->grabWindow().save(output.filePath(QStringLiteral("quota-spanish.png")));
                        window->setProperty("page", 0);
                        settle();
                        return ok;
                    })) return fail("Service delay escaped its scope, lost the retry time or ignored a pause");
                if (!mb2::desktop::AccountTest::reconnectFixture(controller, [&](const QString& name) {
                        return clickItem(visibleChild(visibleChild, quickWindow->contentItem(), name));
                    }, [&] {
                        auto* label = visibleChild(visibleChild, quickWindow->contentItem(), "queueSummary");
                        const auto* rate = window->findChild<QQuickItem*>("globalDownloadSpeed");
                        return rate && rate->property("text").toString() == controller.speedText(13107200) &&
                            label && label->property("text").toString() == "2 en curso  /  1 en pausa  /  0 en cola" &&
                            quickWindow->grabWindow().save(output.filePath(QStringLiteral("reconnect-spanish.png")));
                    })) return fail("Slot reconnect missed an active row or changed a paused download");
                auto* fileButton = window->findChild<QObject*>(QStringLiteral("fileToolsButton"));
                auto* dialog = window->findChild<QObject*>(QStringLiteral("fileToolsPage"));
                auto* merge = window->findChild<QObject*>(QStringLiteral("mergeMode"));
                if (!fileButton || !dialog || !merge || !QMetaObject::invokeMethod(fileButton, "clicked") ||
                    window->property("page").toInt() != 6 || !dialog->property("visible").toBool() ||
                    !fileButton->property("visible").toBool()) return fail("Cannot open local file tools");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                const auto animated = [&] {
                    auto* art = window->findChild<QQuickItem*>("fileActionArt");
                    if (!art || !art->isVisible()) return false;
                    auto before = art->property("phase").toDouble();
                    QEventLoop cycle;
                    QTimer::singleShot(800, &cycle, &QEventLoop::quit);
                    cycle.exec();
                    return std::abs(art->property("phase").toDouble() - before) > 0.05;
                };
                if (!animated()) return fail("Scissors animation did not advance");
                auto* form = window->findChild<QQuickItem*>("fileToolsForm");
                auto* toolsPage = qobject_cast<QQuickItem*>(dialog);
                if (!form || !toolsPage || std::abs(form->mapToItem(toolsPage, form->boundingRect().center()).x() -
                    toolsPage->width() * 0.5) > 2 || !quickWindow->grabWindow().save(output.filePath("cut-spanish.png")))
                    return fail("Local tools page is not centered");
                auto* dropTarget = window->findChild<QQuickItem*>("fileToolsDrop");
                auto* runTool = window->findChild<QQuickItem*>("startFileTools");
                if (!dropTarget || !runTool || runTool->isEnabled()) return fail("Missing file drop target");
                if (std::abs(runTool->mapToItem(form, runTool->boundingRect().center()).x() - form->width() / 2) > 2)
                    return fail("File tools action is not centered");
                const auto point = dropTarget->mapToScene(QPointF(15, 15)).toPoint();
                QMimeData localFiles;
                const auto sample = directory.filePath("Ejemplo.bin");
                QFile local(sample);
                if (!local.open(QIODevice::WriteOnly | QIODevice::NewOnly) || local.write("abc") != 3)
                    return fail("Local drop fixture");
                local.close();
                localFiles.setUrls({QUrl::fromLocalFile(sample)});
                QDragEnterEvent drag(point, Qt::CopyAction, &localFiles, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &drag);
                QDropEvent dropLocal(point, Qt::CopyAction, &localFiles, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &dropLocal);
                QCoreApplication::processEvents();
                auto* createChecksum = window->findChild<QQuickItem*>("createLocalChecksum");
                if (!dropLocal.isAccepted() || !runTool->isEnabled() || !createChecksum ||
                    createChecksum->property("checked").toBool() || !clickItem(createChecksum) ||
                    !createChecksum->property("checked").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("split-spanish.png"))) ||
                    !clickItem(runTool) || !waitForIdle(fileTools, &mb2::desktop::FileTools::changed) ||
                    !QFileInfo::exists(sample + ".part1-1") || !QFileInfo::exists(sample + ".sha1"))
                    return fail("Cannot split a dropped file with SHA-1 from the sidebar");
                if (!QMetaObject::invokeMethod(merge, "clicked") || !dialog->property("merging").toBool())
                    return fail("The local file tools were not reachable from the sidebar");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!animated() || createChecksum->isVisible()) return fail("Glue animation or split option visibility");
                QFile wrong(sample + ".sha1");
                if (!wrong.open(QIODevice::WriteOnly | QIODevice::Truncate) || wrong.write(QByteArray(40, '0')) != 40)
                    return fail("Cannot stage a mismatched SHA-1");
                wrong.close();
                QTemporaryDir mergeDirectory;
                fileTools.start({QUrl::fromLocalFile(sample + ".part1-1")}, QUrl::fromLocalFile(mergeDirectory.path()), 0, true, true);
                if (!waitForIdle(fileTools, &mb2::desktop::FileTools::changed) || !waitForIdle(controller) ||
                    !fileTools.checksumFailed() || !QFileInfo::exists(mergeDirectory.filePath("Ejemplo.bin")) ||
                    !QFileInfo::exists(sample + ".part1-1") || !QFileInfo::exists(sample + ".sha1"))
                    return fail("Failed verification must keep all files");
                QCoreApplication::processEvents();
                auto* warning = window->findChild<QObject*>("checksumWarning");
                auto* warningText = window->findChild<QObject*>("checksumWarningText");
                if (!warningText || !warningText->property("text").toString().contains("SHA-1") ||
                    warningText->property("color").value<QColor>().red() < 200 ||
                    !warning || !warning->property("visible").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath("checksum-warning.png")) ||
                    !QMetaObject::invokeMethod(warning, "close")) return fail("Missing SHA-1 warning");
                fileTools.reset();
                QCoreApplication::processEvents();
                auto* cleanup = window->findChild<QQuickItem*>("deleteMergedParts");
                if (!cleanup || cleanup->property("checked").toBool() ||
                    !quickWindow->grabWindow().save(output.filePath(QStringLiteral("tools-spanish.png"))) ||
                    !clickItem(cleanup) || !cleanup->property("checked").toBool())
                    return fail("Could not opt in to verified part cleanup");
                window->setProperty("page", 0);
                QCoreApplication::processEvents();
                if (dialog->property("visible").toBool() || cleanup->property("checked").toBool())
                    return fail("Local tools remained open or remembered a destructive option");
                window->setProperty("page", 1);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!quickWindow->grabWindow().save(output.filePath("file-history-spanish.png")))
                    return fail("Could not capture local history");
                window->setProperty("page", 0);
            }
            window->setProperty("page", 5);
            if (!mb2::desktop::FolderTest::populate(publicFolder)) return fail("Folder fixture failed");
            publicFolder.toggleExpanded(1);
            QCoreApplication::processEvents();
            const auto findItem = [](auto& self, QQuickItem* parent, const QString& name) -> QQuickItem* {
                if (parent->objectName() == name) return parent;
                for (auto* child : parent->childItems()) {
                    if (auto* hit = self(self, child, name)) return hit;
                }
                return nullptr;
            };
            quickWindow->grabWindow();
            const auto clickCheck = [&](int row) {
                return clickItem(findItem(findItem, quickWindow->contentItem(), QStringLiteral("nodeCheck%1").arg(row)));
            };
            if (!clickCheck(3) || publicFolder.selectedCount() != 5 || !clickCheck(0) ||
                publicFolder.selectedCount() != 6 || !clickCheck(3) || !clickCheck(6) ||
                publicFolder.selectedCount() != 4) return fail("Mouse selection did not update the tree");
            auto* titleFolder = window->findChild<QObject*>(QStringLiteral("folderTitle"));
            if (!titleFolder || titleFolder->property("text").toString() != QStringLiteral("Carpeta"))
                return fail("Unexpected Spanish folder title");
            QCoreApplication::processEvents();
            if (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath(QStringLiteral("tree-spanish.png"))))
                return fail("Could not capture folder tree");
            if (!clickItem(window->findChild<QQuickItem*>("keepSelection")) || !publicFolder.pruned() ||
                publicFolder.fileCount() != 4 || publicFolder.rowCount() != 5)
                return fail("Keeping marked items changed a collapsed branch");
            quickWindow->grabWindow();
            if (!clickItem(window->findChild<QQuickItem*>("restoreTree")) || publicFolder.pruned() ||
                publicFolder.fileCount() != 6 || publicFolder.selectedCount() != 6 || publicFolder.rowCount() != 7)
                return fail("Restoring a pruned tree lost the expansion state");
            quickWindow->grabWindow();
            auto* checkFile = findItem(findItem, quickWindow->contentItem(), "nodeCheck2");
            if (!clickItem(checkFile, Qt::RightButton)) return fail("Cannot open folder tree menu");
            auto* menu = window->findChild<QObject*>("folderActions");
            if (!menu || menu->property("row").toInt() != 2) return fail("Folder menu lacks a row");
            publicFolder.toggleExpanded(1);
            if (menu->property("row").toInt() != -1) return fail("Stale tree menu survived collapse");
            publicFolder.toggleExpanded(1);
            QCoreApplication::processEvents();
            quickWindow->grabWindow();
            if (!clickItem(findItem(findItem, quickWindow->contentItem(), "nodeCheck2"), Qt::RightButton))
                return fail("Cannot reopen folder tree menu");
            quickWindow->grabWindow();
            if (!clickItem(findItem(findItem, quickWindow->contentItem(), "keepBranch")) ||
                publicFolder.fileCount() != 1 || publicFolder.rowCount() != 3)
                return fail("Keep only this lost the ancestors of a nested file");
            publicFolder.close();
            {
                using namespace mb2::desktop;
                TransferController target{std::filesystem::path{directory.filePath("autofolder.sqlite").toStdU16String()}};
                target.suspendAll(true);
                if (!waitForIdle(target) || preferences.autoFolders() ||
                    !preferences.setDestination(QUrl::fromLocalFile(directory.path())))
                    return fail("Folder downloads must be opt-in");
                publicFolder.setTransferController(target);
                QTemporaryDir cache;
                if (!cache.isValid() || preferences.reloadFolders()) return fail("Folder cache setup failed");
                publicFolder.setCacheDirectory(cache.path());
                int requests = 0;
                FolderTest::useFixture(publicFolder, true, &requests);
                const auto add = [&](const QString& text) {
                    window->setProperty("page", 0);
                    if (!downloadEditor->property("visible").toBool() && !openDownload()) return false;
                    linkField->setProperty("text", text);
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    return clickItem(qobject_cast<QQuickItem*>(destinationButton)) &&
                        waitForIdle(publicFolder, &PublicFolderController::stateChanged) && waitForIdle(target);
                };
                const auto sample = QStringLiteral("https://mega.nz/#F!AAAAAAAA!AAAAAAAAAAAAAAAAAAAAAA");
                if (!add(sample) || window->property("page").toInt() != 5 || !publicFolder.opened() ||
                    target.queuedCount()) return fail("Folder review was skipped by default");
                publicFolder.setSelected(1, false);
                publicFolder.keepSelected();
                if (downloadEditor->property("visible").toBool() ||
                    !clickItem(window->findChild<QQuickItem*>("closeSelection")) ||
                    !downloadEditor->property("visible").toBool() || linkField->property("text") != sample ||
                    !clickItem(cancelDraft) || downloadEditor->property("visible").toBool() ||
                    !linkField->property("text").toString().isEmpty() || target.queuedCount())
                    return fail("Closing folder selection should return to a cancellable download draft");
                if (requests != 1 || !add(sample) || requests != 1 || !publicFolder.cacheChoice() ||
                    publicFolder.opened()) return fail("Reopening a saved folder unexpectedly read the network");
                QCoreApplication::processEvents();
                const auto frame = quickWindow->grabWindow();
                if (!capturePath.isEmpty() && !frame.save(output.filePath("cached-folder-spanish.png")))
                    return fail("Cannot capture folder cache options");
                const auto choose = [&](const char* button) {
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    return clickItem(window->findChild<QQuickItem*>(button)) &&
                        waitForIdle(publicFolder, &PublicFolderController::stateChanged) &&
                        !publicFolder.cacheChoice() && publicFolder.opened() &&
                        publicFolder.selectedCount() == 6 && !publicFolder.pruned();
                };
                if (!choose("useSavedTree") || requests != 1 || target.queuedCount())
                    return fail("Saved folder choice lost the unedited tree");
                publicFolder.close();
                if (!add(sample) || !publicFolder.cacheChoice() || !choose("reloadTree") || requests != 2)
                    return fail("Folder reload did not resolve from the source");
                publicFolder.close();
                if (!add(sample) || !publicFolder.cacheChoice()) return fail("Saved listing missing");
                publicFolder.close();
                publicFolder.chooseCache(false);
                if (publicFolder.cacheChoice() || publicFolder.busy() || publicFolder.opened() || requests != 2)
                    return fail("The closed cache prompt retained its batch");
                preferences.setReloadFolders(true);
                if (!add(sample) || !publicFolder.opened() || publicFolder.cacheChoice() || requests != 3)
                    return fail("Always reload did not bypass the cache");
                preferences.setReloadFolders(false);
                publicFolder.close();
                const auto cachedFiles = QDir(cache.path()).entryList({"*.tree"}, QDir::Files);
                if (cachedFiles.size() != 1) return fail("Expected one cached tree");
                QFile damaged(cache.filePath(cachedFiles.at(0)));
                if (!damaged.open(QIODevice::ReadWrite) || !damaged.resize(damaged.size() - 1))
                    return fail("Cannot simulate corrupted folder listing");
                damaged.close();
                if (!add(sample) || !choose("useSavedTree") || requests != 4)
                    return fail("A corrupt cache did not fall back to the SDK");
                publicFolder.close();
                preferences.setAutoFolders(true);
                const auto mixed = sample + "\n" + QString(sample).replace("AAAAAAAA!", "BBBBBBBB!");
                if (!add(mixed) || window->property("page").toInt() != 5 || !publicFolder.opened() ||
                    publicFolder.message().isEmpty() || target.queuedCount() || linkField->property("text") != mixed)
                    return fail("Automatic folder intake queued a partial batch");
                if (requests != 6) return fail("Automatic download reused a stale manifest");
                publicFolder.close();
                const auto normal = preferences.destination();
                const auto special = QUrl::fromLocalFile(directory.filePath(QStringLiteral("Viaje a Japón")));
                auto* chooser = window->findChild<QObject*>("batchDirectory");
                const auto setFolder = [&] {
                    // A closed native dialog does not expose a selectedFolder.
                    // Pass the same URL to the accepted handler without opening Explorer.
                    return chooser && QMetaObject::invokeMethod(chooser, "applySelection", Q_ARG(QVariant, special)) &&
                        chooser->property("custom").toBool() && chooser->property("targetFolder").toUrl() == special &&
                        preferences.destination() == normal;
                };
                if (!QDir().mkpath(special.toLocalFile()) || !setFolder()) return fail("Cannot choose a one-time destination");
                window->setProperty("page", 0);
                if (!openDownload()) return fail("Cannot open the new download dialog for a folder");
                linkField->setProperty("text", sample);
                QCoreApplication::processEvents();
                const auto batchFrame = quickWindow->grabWindow();
                auto* counter = window->findChild<QQuickItem*>("downloadLinkCount");
                auto* emptyQueue = findItem(findItem, quickWindow->contentItem(), "queueSummary");
                if (!counter || counter->property("text").toString() != "1 enlace" || !emptyQueue ||
                    emptyQueue->property("text").toString() != "0 en curso  /  0 en cola")
                    return fail("The download editor showed a stale link count or reconnect notice");
                if (!capturePath.isEmpty() && !batchFrame.save(output.filePath("batch-folder-spanish.png")))
                    return fail("Cannot capture batch folder");
                if (!clickItem(window->findChild<QQuickItem*>("downloadResetDirectory")) ||
                    chooser->property("custom").toBool() || chooser->property("targetFolder").toUrl() != normal ||
                    !setFolder()) return fail("Cannot restore the default download folder");
                if (!add(sample) || window->property("page").toInt() != 0 || publicFolder.opened() ||
                    target.queuedCount() != 6 || downloadEditor->property("visible").toBool() ||
                    !linkField->property("text").toString().isEmpty())
                    return fail("Automatic folder intake did not queue the full tree");
                if (requests != 7) return fail("Automatic folder intake used the cache");
                const auto queuedIn = [&](const QUrl& location, int first, int end) {
                    const auto role = target.roleNames().key("downloadDirectory", -1);
                    const auto expected = location.toLocalFile() + QStringLiteral("/Archivo de viaje");
                    if (target.rowCount() < end || role < 0 || chooser->property("custom").toBool() ||
                        chooser->property("targetFolder").toUrl() != normal || preferences.destination() != normal)
                        return false;
                    for (int i = first; i < end; ++i) {
                        auto selected = QDir::fromNativeSeparators(target.data(target.index(i), role).toString());
                        if (selected != expected && !selected.startsWith(expected + '/')) return false;
                    }
                    return true;
                };
                if (!queuedIn(special, 0, 6)) return fail("The batch folder was lost or changed the default");
                preferences.setAutoFolders(false);
                if (!add(mixed) || !publicFolder.cacheChoice() || requests != 7 || !choose("useSavedTree") ||
                    requests != 8 || publicFolder.message().isEmpty() || target.queuedCount() != 6)
                    return fail("A mixed cache hit skipped a missing link or queued a partial batch");
                publicFolder.close();
                if (!add(sample) || !choose("useSavedTree") || !setFolder())
                    return fail("Manual batch destination setup failed");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!clickItem(window->findChild<QQuickItem*>("folderResetDirectory")) ||
                    chooser->property("custom").toBool() || !setFolder())
                    return fail("Cannot reset the destination while reviewing a tree");
                publicFolder.setSelected(0, false);
                publicFolder.setSelected(1, true);
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (!clickItem(window->findChild<QQuickItem*>("downloadSelection")) || !waitForIdle(target) ||
                    target.queuedCount() != 8 || !queuedIn(special, 6, 8))
                    return fail("Manual batch destination lost the selected branch");
                preferences.setAutoFolders(true);
                if (!add(sample) || target.queuedCount() != 14 || !queuedIn(normal, 8, 14))
                    return fail("The next batch reused a one-time folder");
                preferences.setAutoFolders(false);
                target.cancelDownloads();
                if (!waitForIdle(target)) return fail("Folder batch cleanup failed");
                publicFolder.setCacheDirectory({});
                publicFolder.setTransferController(controller);
                FolderTest::useFixture(publicFolder, false);
            }
            preferences.setTrayAvailable(true);
            {
                const auto before = quickWindow->size();
                const int appearance = preferences.appearance(), zoom = preferences.zoomPercent();
                auto* general = window->findChild<QQuickItem*>("settingsView");
                auto* form = window->findChild<QQuickItem*>("preferencesForm");
                auto* header = window->findChild<QQuickItem*>("showDiagnostics");
                auto* proxy = window->findChild<QQuickItem*>("proxyView");
                auto* frame = window->findChild<QQuickItem*>("proxyTableFrame");
                if (!general || !form || !header || !proxy || !frame) return fail("Missing settings panels");
                const auto bounds = [](QQuickItem* item) { return item->mapRectToScene(item->boundingRect()); };
                const auto settle = [&] {
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    QCoreApplication::processEvents();
                };
                preferences.setAppearance(1);
                for (const int percent : {100, 125, 150}) {
                    preferences.setZoomPercent(percent);
                    for (const QSize size : {quickWindow->minimumSize(), QSize(1920, 1080), QSize(2560, 1440)}) {
                        if (size.width() == 2560 && percent != 125) continue;
                        const bool showcase = !capturePath.isEmpty() && size.width() == 2560;
                        window->setProperty("page", 4);
                        quickWindow->resize(size);
                        settle();
                        const qreal factor = percent / 100.;
                        const auto right = quickWindow->width() - window->property("gutter").toDouble() * factor;
                        const auto bottom = quickWindow->height() - 26 * factor;
                        const auto box = bounds(general);
                        if (std::abs(box.right() - right) > 2 || std::abs(box.bottom() - bottom) > 2 ||
                            std::abs(bounds(header).right() - box.right()) > 2 ||
                            std::abs(form->width() - general->property("availableWidth").toDouble()) > 1)
                            return fail("General settings failed to track the resized viewport");
                        auto* viewport = general->property("contentItem").value<QQuickItem*>();
                        if (!viewport) return fail("Missing general scroll area");
                        const auto end = viewport->property("contentHeight").toDouble() - viewport->height();
                        if (end > 1) {
                            const auto top = bounds(header);
                            viewport->setProperty("contentY", end);
                            settle();
                            auto* last = window->findChild<QQuickItem*>("restoreGeneralDefaults");
                            if (!last || !box.contains(bounds(last).center()) || bounds(header) != top ||
                                bounds(general) != box) return fail("Settings do not scroll inside a stationary panel");
                            viewport->setProperty("contentY", 0);
                            settle();
                        }
                        if (showcase &&
                            !quickWindow->grabWindow().save(output.filePath("general-wide-dark.png")))
                            return fail("Cannot capture wide general settings");
                        const auto control = [&](const char* name) {
                            auto* item = window->findChild<QQuickItem*>(QString::fromLatin1(name));
                            if (!item || !item->isVisible()) return QRectF{};
                            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
                        };
                        const auto aligned = [&](const char* a, const char* b) {
                            const auto x = control(a), y = control(b);
                            return !x.isEmpty() && !y.isEmpty() && std::abs(x.left() - y.left()) <= 2 &&
                                   std::abs(x.right() - y.right()) <= 2;
                        };
                        const auto centeredGroup = [&](const char* name) {
                            const auto group = control(name);
                            return !group.isEmpty() && std::abs(group.center().x() - box.center().x()) <= 2 &&
                                   group.width() <= 1180 * factor && group.width() <= box.width() + 2;
                        };
                        if (!centeredGroup("generalSettings") ||
                            !aligned("appearancePicker", "interfaceLanguage"))
                            return fail("General settings selectors lost their common column");
                        for (const int section : {1, 2}) {
                            window->setProperty("settingsSection", section);
                            settle();
                            const bool up = section == 2;
                            const auto* less = up ? "parallelUploadsLess" : "parallelDownloadsLess";
                            const auto row = control(up ? "parallelUploadsControl" : "parallelDownloadsControl");
                            if (!centeredGroup(up ? "uploadSettings" : "downloadSettings") ||
                                row.isEmpty() || row.width() > 320 * factor ||
                                std::abs(control(less).left() - control(up ? "uploadLimit" : "downloadLimit").left()) > 2)
                                return fail("Transfer controls are too spread out or no longer aligned");
                            if (!up && (!aligned("chooseTemporaryFolder", "chooseDownloadFolder") ||
                                std::abs(control("chooseDownloadFolder").right() - control("defaultDownloadAccount").right()) > 2))
                                return fail("Download directory and account fields lost their common edge");
                            if (showcase &&
                                !quickWindow->grabWindow().save(output.filePath(up ? "uploads-wide.png" : "downloads-wide.png")))
                                return fail("Cannot capture wide transfer preferences");
                        }
                        window->setProperty("settingsSection", 0);
                        window->setProperty("page", 7);
                        settle();
                        if (!centeredGroup("automationColumns")) return fail("Automation columns lost centering");
                        if (showcase &&
                            !quickWindow->grabWindow().save(output.filePath("automation-wide.png")))
                            return fail("Cannot capture wide automation settings");
                        window->setProperty("page", 3);
                        settle();
                        if (!centeredGroup("proxyColumns")) return fail("Proxy columns lost centering");
                        const auto outer = bounds(proxy);
                        const auto table = bounds(frame);
                        if (std::abs(outer.right() - right) > 2 || std::abs(outer.bottom() - bottom) > 2 ||
                            std::abs(table.right() - right) > 2 ||
                            table.bottom() < bottom - 2)
                            return fail("SmartProxy table failed to fill the available space");
                        if (showcase &&
                            !quickWindow->grabWindow().save(output.filePath("proxy-wide-dark.png")))
                            return fail("Cannot capture wide SmartProxy settings");
                    }
                }
                preferences.setZoomPercent(zoom);
                preferences.setAppearance(appearance);
                quickWindow->resize(before);
                settle();
            }
            window->setProperty("page", 4);
            QCoreApplication::processEvents();
            const auto selectSettings = [&](const char* button, int section) {
                auto* tab = window->findChild<QQuickItem*>(QString::fromLatin1(button));
                if (!tab || !clickItem(tab)) return false;
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                const char* panels[]{"generalSettings", "downloadSettings", "uploadSettings"};
                for (int i = 0; i < 3; ++i) {
                    auto* panel = window->findChild<QQuickItem*>(QString::fromLatin1(panels[i]));
                    if (!panel || panel->isVisible() != (section == i)) return false;
                }
                return tab->property("selected").toBool();
            };
            if (!selectSettings("downloadsSettingsTab", 1) ||
                (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath(QStringLiteral("settings-slots.png")))))
                return fail("Could not capture slot settings");
            {
                auto* journal = preferences.diagnostics();
                auto* show = window->findChild<QObject*>("showDiagnostics");
                auto* panel = window->findChild<QObject*>("diagnosticsPage");
                auto* record = window->findChild<QQuickItem*>("recordDiagnostics");
                auto* search = window->findChild<QObject*>("searchDiagnostics");
                if (!panel || !show || !search || journal->recording() || journal->rowCount() ||
                    !QMetaObject::invokeMethod(show, "clicked")) return fail("Missing opt-in debug log");
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
                if (window->property("page").toInt() != 8 || !panel->property("visible").toBool())
                    return fail("Debug log did not open in Settings");
                if (!clickItem(record) || !journal->recording()) return fail("Cannot enable diagnostics");
                journal->download(2, 2, 6, true);
                using Phase = mb2::mega_service::DownloadEvent::Phase;
                journal->network(1, {.phase = Phase::route, .worker = 1, .ordinal = 1, .tunnel = 502,
                                     .curl = 56, .elapsedMs = 32, .start = 1048576, .size = 262144,
                                     .request = 7, .blockedMs = 30000});
                journal->network(1, {Phase::route, 1, 2, 206, 200, 0, 420});
                journal->limits(429, 120);
                journal->upload(true, false, 6, true);
                journal->account(3, 0, 0);
                if (!clickItem(record) || journal->recording() || journal->rowCount() != 8)
                    return fail("Activity log did not flush on stop");
                journal->search(QStringLiteral("proxy blocked="));
                if (journal->rowCount() != 1 || !journal->data(journal->index(0, 0)).toString().contains(
                        "tunnel rejected request=7 offset=1048576 bytes=262144 proxy blocked=30000ms"))
                    return fail("Missing proxy cooldown details");
                journal->search({});
                QCoreApplication::processEvents();
                if (!quickWindow->grabWindow().save(output.filePath("diagnostics-spanish.png")))
                    return fail("Missing debug log screenshot");
                search->setProperty("text", QStringLiteral("megacrypter"));
                if (journal->rowCount() != 1) return fail("Log filter not applied");
                journal->copyRows();
                if (!QGuiApplication::clipboard()->text().contains("SmartProxy=on")) return fail("Filtered copy failed");
                search->setProperty("text", QString{});
                const auto savedLog = QUrl::fromLocalFile(directory.filePath("debug-log.txt"));
                journal->file(savedLog, true);
                if (!waitForIdle(*journal, &mb2::desktop::DiagnosticLog::busyChanged)) return fail("Log save timeout");
                journal->clearLog();
                journal->file(savedLog, false);
                if (!waitForIdle(*journal, &mb2::desktop::DiagnosticLog::busyChanged) || !journal->reading() ||
                    journal->rowCount() != 8) return fail("Could not reload debug log");
                journal->live();
                if (journal->rowCount()) return fail("Loaded log was mixed into the live session");
                QFile mixedLog(savedLog.toLocalFile());
                const QByteArray mixedRows("2026-12-19T07:14:10.362Z legacy\n2026-12-19T12:44:10.362+05:30 local");
                if (!mixedLog.open(QIODevice::WriteOnly) || mixedLog.write(mixedRows) != mixedRows.size())
                    return fail("Could not write timestamp fixture");
                mixedLog.close();
                journal->file(savedLog, false);
                if (!waitForIdle(*journal, &mb2::desktop::DiagnosticLog::busyChanged) || !journal->reading() ||
                    journal->rowCount() != 2) return fail("Mixed UTC and local timestamps rejected");
                journal->live();
                journal->setRecording(true);
                for (int i = 0; i < 10100; ++i) journal->result(i, -1);
                journal->setRecording(false);
                auto* logRows = window->findChild<QQuickItem*>("diagnosticRows");
                const auto atEnd = [&] {
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                    return logRows && logRows->property("atYEnd").toBool();
                };
                if (journal->rowCount() != 10000 || !atEnd()) return fail("Debug log capacity or follow failed");
                const auto wheelLog = [&](int delta) {
                    const auto center = logRows->mapToScene(logRows->boundingRect().center());
                    QWheelEvent wheel{center, center, {}, QPoint{0, delta}, Qt::NoButton, Qt::NoModifier,
                                      Qt::NoScrollPhase, false};
                    wheel.setTimestamp(static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()));
                    QCoreApplication::sendEvent(quickWindow, &wheel);
                    QEventLoop scroll;
                    QTimer::singleShot(450, &scroll, &QEventLoop::quit);
                    scroll.exec();
                    qInfo() << "Wheel sample" << delta << wheel.isAccepted() << logRows->property("contentY")
                            << logRows->property("atYEnd") << logRows->property("following");
                };
                wheelLog(240);
                if (atEnd() || logRows->property("following").toBool()) return fail("Wheel did not pause log following");
                const auto selectedLine = journal->index(0, 0).data().toString();
                journal->setRecording(true);
                if (atEnd()) return fail("Debug log lost manual position");
                journal->copyLine(selectedLine);
                if (journal->index(0, 0).data().toString() == selectedLine ||
                    QGuiApplication::clipboard()->text() != selectedLine) return fail("Log copy changed after eviction");
                for (int step = 0; step < 5 && !atEnd(); ++step) wheelLog(-240);
                if (!atEnd() || !logRows->property("following").toBool()) {
                    qWarning() << "Log wheel" << logRows->property("contentY") << logRows->property("originY")
                               << logRows->property("contentHeight") << logRows->height() << logRows->property("following");
                    return fail("Wheel did not resume log following");
                }
                journal->setRecording(false);
                if (!atEnd()) return fail("Debug log stopped following at capacity");
                journal->file(savedLog, true);
                if (!waitForIdle(*journal, &mb2::desktop::DiagnosticLog::busyChanged)) return fail("Full log save timeout");
                journal->file(savedLog, false);
                if (!waitForIdle(*journal, &mb2::desktop::DiagnosticLog::busyChanged) || !journal->reading() ||
                    journal->rowCount() != 10000) return fail("Full debug log reload failed");
                journal->live();
                journal->clearLog();
                window->setProperty("page", 4);
                QCoreApplication::processEvents();
            }
            auto* settingsView = window->findChild<QQuickItem*>("settingsView");
            auto* scroll = settingsView ? settingsView->property("contentItem").value<QQuickItem*>() : nullptr;
            const auto revealSetting = [&](QQuickItem* field) {
                if (!field || !scroll || !scroll->isAncestorOf(field)) return;
                const auto bounds = field->mapRectToItem(scroll, field->boundingRect());
                if (bounds.top() >= 0 && bounds.bottom() <= scroll->height()) return;
                const auto offset = scroll->property("contentY").toDouble() + bounds.center().y() - scroll->height() / 2;
                scroll->setProperty("contentY", std::clamp(offset, 0.,
                    std::max(0., scroll->property("contentHeight").toDouble() - scroll->height())));
                QCoreApplication::processEvents();
                quickWindow->grabWindow();
            };
            auto* temporaryPath = window->findChild<QQuickItem*>("temporaryFolderPath");
            auto* resetFolder = window->findChild<QQuickItem*>("resetTemporaryFolder");
            auto* selectFolder = window->findChild<QQuickItem*>("chooseTemporaryFolder");
            if (!temporaryPath || !selectFolder || !selectFolder->isVisible() || !resetFolder || resetFolder->isVisible() ||
                !preferences.temporaryFolder().isEmpty() ||
                !preferences.setTemporaryFolder(QUrl::fromLocalFile(directory.path())))
                return fail("Wrong initial temporary folder controls");
            QCoreApplication::processEvents();
            quickWindow->grabWindow();
            if (temporaryPath->property("text").toString() != preferences.temporaryFolderText() ||
                preferences.temporaryFolderUrl().toLocalFile() != preferences.temporaryFolder() ||
                !resetFolder->isVisible() || !clickItem(resetFolder) || !preferences.temporaryFolder().isEmpty() ||
                resetFolder->isVisible()) return fail("Could not return to same-folder downloads");
            auto* groupNote = window->findChild<QQuickItem*>("groupPrivacyNote");
            if (!groupNote || groupNote->isVisible()) return fail("Unexpected partial file disclosure");
            auto* groupAccess = window->findChild<QQuickItem*>("trustRecoveryGroup");
            if (!groupAccess || preferences.trustRecoveryGroup() || groupAccess->property("checked").toBool())
                return fail("Group access must be off by default");
#ifdef _WIN32
            if (groupAccess->isVisible()) return fail("POSIX permissions shown on Windows");
#else
            revealSetting(groupAccess);
            if (!clickItem(groupAccess) || !preferences.trustRecoveryGroup() || !groupNote->isVisible() ||
                !clickItem(groupAccess) || preferences.trustRecoveryGroup() || groupNote->isVisible())
                return fail("Cannot toggle group access to partial downloads");
#endif
            auto* recovery = window->findChild<QQuickItem*>("recoverDownloads");
            auto* timeout = window->findChild<QQuickItem*>("downloadIdleMinutesControl");
            revealSetting(recovery);
            if (!recovery || !timeout || !recovery->property("checked").toBool() ||
                !clickItem(recovery) || preferences.recoverDownloads() || timeout->isEnabled() ||
                !clickItem(recovery) || !timeout->isEnabled() || !preferences.recoverDownloads())
                return fail("Cannot toggle stalled download recovery");
            auto* autoFolders = window->findChild<QQuickItem*>("autoFolders");
            revealSetting(autoFolders);
            if (!clickItem(autoFolders) || !preferences.autoFolders() || !clickItem(autoFolders) ||
                preferences.autoFolders()) return fail("Cannot toggle automatic folder downloads");
            auto* reloadFolders = window->findChild<QQuickItem*>("reloadFolders");
            if (!clickItem(reloadFolders) || !preferences.reloadFolders() || !clickItem(reloadFolders) ||
                preferences.reloadFolders()) return fail("Cannot toggle forced folder refresh");
            auto* watchToggle = window->findChild<QQuickItem*>("watchEnabled");
            auto* watchInterval = window->findChild<QQuickItem*>("watchInterval");
            QTemporaryDir watched;
            if (!watched.isValid() || !watchToggle || !watchInterval || watchInterval->isVisible() ||
                !preferences.setWatchFolder(QUrl::fromLocalFile(watched.path())))
                return fail("Invalid initial watch folder settings");
            revealSetting(watchToggle);
            if (!clickItem(watchToggle) || !preferences.watchEnabled() || !watchInterval->isVisible())
                return fail("Cannot enable the TXT inbox");
            watchInterval->setProperty("text", QStringLiteral("120"));
            if (!QMetaObject::invokeMethod(watchInterval, "editingFinished") || preferences.watchInterval() != 120 ||
                !clickItem(watchToggle) || preferences.watchEnabled() || watchInterval->isVisible())
                return fail("Cannot configure the TXT inbox");
            preferences.setWatchInterval(30);
            if (!selectSettings("uploadsSettingsTab", 2)) return fail("Cannot open uploadsSettingsTab");
            auto* recoverSlow = window->findChild<QQuickItem*>("recoverUploads");
            auto* threshold = window->findChild<QQuickItem*>("slowUploadKiB");
            revealSetting(recoverSlow);
            if (!recoverSlow || !threshold || threshold->isVisible() || !clickItem(recoverSlow) ||
                !preferences.recoverUploads() || !threshold->isVisible()) return fail("No recovery control");
            threshold->setProperty("text", QStringLiteral("128"));
            if (!QMetaObject::invokeMethod(threshold, "editingFinished") || *preferences.recoveryThreshold() != 131072)
                return fail("The recovery field did not update the live threshold");
            QEventLoop animation;
            QTimer::singleShot(260, &animation, &QEventLoop::quit);
            animation.exec();
            if (!quickWindow->grabWindow().save(output.filePath("slow-upload-spanish.png")) ||
                !clickItem(recoverSlow) || preferences.recoverUploads() || *preferences.recoveryThreshold())
                return fail("Could not disable slow upload recovery");
            preferences.setSlowUploadKiB(0);
            const auto choose = [&](const QString& name, int count, int selected, int minRows) {
                auto* field = window->findChild<QQuickItem*>(name);
                revealSetting(field);
                if (!field || field->property("count").toInt() != count || !clickItem(field)) return false;
                quickWindow->grabWindow();
                auto* popup = field->property("popup").value<QObject*>();
                if (!popup || !popup->property("visible").toBool()) return false;
                auto* items = popup->property("contentItem").value<QQuickItem*>();
                if (!items) return false;
                const auto bounds = items->mapRectToScene(items->boundingRect());
                if (bounds.height() < minRows * 40 || bounds.top() < 0 ||
                    bounds.bottom() > quickWindow->height()) {
                    qWarning() << name << "popup bounds" << bounds;
                    return false;
                }
                if (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath(name + "-open.png")))
                    return false;
                if (selected == count - 1) {
                    if (!QMetaObject::invokeMethod(items, "positionViewAtEnd")) return false;
                    QCoreApplication::processEvents();
                    quickWindow->grabWindow();
                }
                for (auto* content : items->childItems()) for (auto* option : content->childItems()) {
                    if (option->property("index").isValid() && option->property("index").toInt() == selected) {
                        if (!bounds.contains(option->mapToScene(option->boundingRect().center()))) return false;
                        if (!clickItem(option)) return false;
                        return field->property("currentIndex").toInt() == selected;
                    }
                }
                return false;
            };
            if (!selectSettings("generalTab", 0)) return fail("Cannot open generalTab");
            if (!scroll || window->findChild<QObject*>("doctorProxySettings") ||
                window->findChild<QObject*>("mailProvider") || preferences.mailProviderId() != "mail.tm")
                return fail("Unexpected provider selector or missing Mail.tm support");
            auto* reset = window->findChild<QObject*>("resetEverything");
            if (!reset || !reset->property("primary").toBool()) return fail("Reset must be highlighted");
            scroll->setProperty("contentY", std::max(0., scroll->property("contentHeight").toDouble() -
                                                         scroll->property("height").toDouble()));
            QCoreApplication::processEvents();
            quickWindow->grabWindow();
            if (!selectSettings("downloadsSettingsTab", 1)) return fail("Cannot open downloadsSettingsTab");
            auto* freezeSwitch = window->findChild<QQuickItem*>("freezeDownloads");
            revealSetting(freezeSwitch);
            if (preferences.freezeUploads() || preferences.freezeDownloads() || !clickItem(freezeSwitch) || preferences.freezeUploads() || !preferences.freezeDownloads() ||
                !clickItem(freezeSwitch) || preferences.freezeDownloads()) return fail("Missing new transfer hold switch");
            if (!selectSettings("uploadsSettingsTab", 2)) return fail("Cannot open uploadsSettingsTab");
            auto* freezeUp = window->findChild<QQuickItem*>("freezeUploads");
            revealSetting(freezeUp);
            if (!clickItem(freezeUp) || !preferences.freezeUploads() || preferences.freezeDownloads() ||
                !clickItem(freezeUp) || preferences.freezeUploads()) return fail("Upload freeze switch changed downloads");
            if (!selectSettings("generalTab", 0)) return fail("Cannot open generalTab");
            auto* autoQuit = window->findChild<QQuickItem*>("exitAfterTransfers");
            revealSetting(autoQuit);
            if (preferences.exitAfterTransfers() || !clickItem(autoQuit) || !preferences.exitAfterTransfers() ||
                !clickItem(autoQuit) || preferences.exitAfterTransfers()) return fail("Missing automatic exit switch");
            if (!selectSettings("downloadsSettingsTab", 1)) return fail("Cannot open downloadsSettingsTab");
            auto* parts = window->findChild<QQuickItem*>("keepCrypterParts");
            revealSetting(parts);
            if (!preferences.keepCrypterParts() || !clickItem(parts) || preferences.keepCrypterParts() ||
                !clickItem(parts) || !preferences.keepCrypterParts()) return fail("Missing partial file switch");
            if (!selectSettings("uploadsSettingsTab", 2)) return fail("Cannot open uploadsSettingsTab");
            auto* createPreviews = window->findChild<QQuickItem*>("uploadPreviews");
            auto* sendMetadata = window->findChild<QQuickItem*>("uploadMetadataDefault");
            revealSetting(sendMetadata);
            revealSetting(createPreviews);
            if (!createPreviews || !sendMetadata || !preferences.uploadPreviews() || preferences.uploadMetadata() ||
                !clickItem(createPreviews) || preferences.uploadPreviews() || !clickItem(sendMetadata) ||
                !preferences.uploadMetadata() || !clickItem(createPreviews) || !clickItem(sendMetadata) ||
                !preferences.uploadPreviews() || preferences.uploadMetadata())
                return fail("Preview and TXT switches are not independent");
            if (!selectSettings("generalTab", 0)) return fail("Cannot restore General settings");
            scroll->setProperty("contentY", 0.);
            QCoreApplication::processEvents();
            preferences.setLanguageIndex(0);
#ifdef Q_OS_WIN
            for (const auto& language : preferences.languageNames()) {
                auto font = quickWindow->property("font").value<QFont>();
                if (language.contains(QChar(0x0ba4))) font.setFamily("CoronaPoker Sans Tamil");
                QTextLayout layout(language, font);
                layout.beginLayout();
                auto line = layout.createLine();
                if (line.isValid()) line.setLineWidth(600);
                layout.endLayout();
                const auto runs = layout.glyphRuns();
                if (runs.empty()) return fail("Language selector text could not be shaped");
                for (const auto& run : runs) {
                    if (run.glyphIndexes().contains(0)) {
                        qWarning() << "Missing glyph for language" << language;
                        return fail("A language name has a missing glyph");
                    }
                }
            }
#endif
            if (!choose("appearancePicker", 3, 1, 3) || preferences.appearance() != 1 ||
                !window->property("dark").toBool()) return fail("Three visible theme choices and dark mode required");
            if (!choose("interfaceLanguage", 32, 3, 6) || preferences.languageIndex() != 3)
                return fail("The language list could not show and select multiple choices");
            quickWindow->grabWindow();
            if (!choose("interfaceLanguage", 32, 31, 6) || preferences.languageIndex() != 31)
                return fail("Last language could not be reached in the dropdown");
            {
                const auto checkPath = directory.filePath(QStringLiteral("appearance.ini"));
                {
                    mb2::desktop::DesktopPreferences store{checkPath};
                    store.setLanguageIndex(preferences.languageIndex());
                    store.setAppearance(preferences.appearance());
                }
                mb2::desktop::DesktopPreferences restored{checkPath};
                if (restored.languageIndex() != 31 || restored.appearance() != 1)
                    return fail("Appearance and language did not survive reopening preferences");
            }
            preferences.setAppearance(2);
            preferences.setLanguageIndex(0);
            preferences.setZoomPercent(150);
            window->setProperty("page", 4);
            quickWindow->resize(quickWindow->minimumSize());
            QCoreApplication::processEvents();
            revealSetting(window->findChild<QQuickItem*>("appearancePicker"));
            for (const auto* name : {"generalTab", "downloadsSettingsTab", "uploadsSettingsTab",
                                     "smartProxyTab", "automationTab"}) {
                const auto* tab = window->findChild<QQuickItem*>(QString::fromLatin1(name));
                const auto* label = tab ? tab->property("contentItem").value<QQuickItem*>() : nullptr;
                if (!label || !tab->isVisible() || label->property("truncated").toBool()) {
                    return fail("A Spanish settings tab is missing or clipped at maximum zoom");
                }
            }
            auto* loadTranslationButton = window->findChild<QQuickItem*>("loadTranslation");
            auto* languagePicker = window->findChild<QQuickItem*>("interfaceLanguage");
            if (!loadTranslationButton || !languagePicker ||
                std::abs(loadTranslationButton->mapToScene({}).x() - languagePicker->mapToScene({}).x()) > 1 ||
                std::abs(loadTranslationButton->width() - languagePicker->width()) > 1)
                return fail("Load translation button is not aligned with the language picker");
            for (const auto& name : {QStringLiteral("appearancePicker"), QStringLiteral("resetZoom")}) {
                auto* const item = window->findChild<QQuickItem*>(name);
                if (!item || item->mapRectToScene(item->boundingRect()).right() > quickWindow->width()) {
                    return fail("A Spanish settings control overflows the minimum window at maximum zoom");
                }
            }
            if (!capturePath.isEmpty() &&
                !quickWindow->grabWindow().save(output.filePath(QStringLiteral("settings-spanish-light-150.png")))) {
                return fail("Could not capture Spanish settings at maximum zoom");
            }
            auto* const appearance = window->findChild<QObject*>(QStringLiteral("appearancePicker"));
            auto* const choices = appearance ? appearance->property("popup").value<QObject*>() : nullptr;
            if (!choices || !QMetaObject::invokeMethod(choices, "open") ||
                choices->property("font").value<QFont>().pixelSize() != 24 ||
                std::abs(choices->property("width").toDouble() -
                         appearance->property("width").toDouble() * 1.5) > 1.0 ||
                !QMetaObject::invokeMethod(choices, "close")) {
                return fail("The appearance menu did not follow the maximum zoom");
            }
            if (!QMetaObject::invokeMethod(aboutButton, "clicked")) {
                return fail("Could not open translated credits");
            }
            QCoreApplication::processEvents();
            // The Repeater's delegates receive their size during the first
            // layout pass. Measure the same rendered frame that we save.
            const auto aboutFrame = quickWindow->grabWindow();
            const auto x = about->property("x").toDouble();
            const auto y = about->property("y").toDouble();
            const auto width = about->property("width").toDouble();
            const auto height = about->property("height").toDouble();
            if (x < 0 || y < 0 || x + width > quickWindow->width() || y + height > quickWindow->height()) {
                return fail("The Spanish credits overflow the minimum window at maximum zoom");
            }
            auto* copyright = about->findChild<QQuickItem*>("aboutCopyright");
            auto* motto = about->findChild<QQuickItem*>("aboutMotto");
            auto* icons = about->findChild<QQuickItem*>("aboutIcons");
            if (!copyright || !motto || !icons || icons->property("color").isValid() ||
                copyright->property("text").toString() != QStringLiteral("© tonikelope Solutions S.L.") ||
                motto->property("text").toString() != QStringLiteral("Un gran poder conlleva una gran responsabilidad.") ||
                !motto->property("font").value<QFont>().italic() ||
                copyright->y() + copyright->height() > motto->y() || motto->y() + motto->height() > icons->y() ||
                std::abs(copyright->x() + copyright->width() / 2 - (icons->x() + icons->width() / 2)) > 1)
                return fail("About credits are missing, misaligned or overlap the artwork");
            // Repeater delegates have visual parents, which can differ from their QObject parent.
            QList<QQuickItem*> artwork;
            const auto collect = [&](auto&& visit, QQuickItem* parent) -> void {
                for (auto* child : parent->childItems()) {
                    if (child->objectName() == QStringLiteral("aboutArtwork")) {
                        artwork.append(child);
                    }
                    visit(visit, child);
                }
            };
            collect(collect, quickWindow->contentItem());
            auto* sdkLink = window->findChild<QQuickItem*>("megaSdk");
            if (!sdkLink || !sdkLink->isVisible() || sdkLink->property("link").toUrl() != QUrl("https://github.com/meganz/sdk") ||
                !sdkLink->property("text").toString().endsWith("<a href=\"notice\">SDK oficial de MEGA</a>."))
                return fail("About SDK notice missing or linked to an unexpected domain");
            auto* terms = window->findChild<QQuickItem*>("megaTerms");
            if (!terms || !terms->isVisible() || terms->property("link").toUrl() != QUrl("https://mega.io/terms") ||
                !terms->property("text").toString().endsWith("<a href=\"notice\">Términos de Servicio de MEGA</a>.") ||
                sdkLink->mapToScene({0, sdkLink->height()}).y() > terms->mapToScene({0, 0}).y() ||
                terms->mapToScene({0, terms->height()}).y() > quickWindow->height())
                return fail("About notice missing, clipped or linked to an unexpected domain");
            if (artwork.size() != 4) {
                return fail("The desktop did not display all four original credit illustrations");
            }
            for (const auto* icon : artwork) {
                const auto* background = icon->property("background").value<QQuickItem*>();
                const auto* image = icon->property("contentItem").value<QQuickItem*>();
                if (!background || !image) return fail("Missing About image or background");
                const bool crypter = image->property("source").toUrl().fileName() == "mega_crypter.png";
                const auto ink = background->property("color").value<QColor>();
                if (crypter ? ink != QColor("#182026") : ink.alpha() != 0)
                    return fail("Only MegaCrypter should have a dark background");
                if (icon->width() < 24 || icon->height() < 24 || !icon->property("text").toString().isEmpty()) {
                    return fail("The About dialog should display four icons without captions");
                }
            }
            if (!capturePath.isEmpty() &&
                !aboutFrame.save(output.filePath(QStringLiteral("about-spanish-light-150.png")))) {
                return fail("Could not capture Spanish credits at maximum zoom");
            }
            preferences.setZoomPercent(100);
            quickWindow->resize(1920, 1080);
            QCoreApplication::processEvents();
            quickWindow->grabWindow();
            QCoreApplication::processEvents();
            auto* closeAbout = about->findChild<QQuickItem*>("aboutCloseButton");
            if (!closeAbout) return fail("Missing About close button");
            const auto hoverPoint = closeAbout->mapToScene(closeAbout->boundingRect().center());
            QMouseEvent hoverClose{QEvent::MouseMove, hoverPoint, hoverPoint, Qt::NoButton, Qt::NoButton, Qt::NoModifier};
            QCoreApplication::sendEvent(quickWindow, &hoverClose);
            QCoreApplication::processEvents();
            if (!closeAbout->property("hovered").toBool()) return fail("About close hover is missing");
            if (!capturePath.isEmpty() && !quickWindow->grabWindow().save(output.filePath("about-spanish-hd.png")))
                return fail("Could not capture full-size credits");
            return warnings.isEmpty() ? EXIT_SUCCESS : fail("The Spanish desktop reported Qt Quick warnings");
        }
        {
            // Fixed AES-CBC fixtures generated independently of the application
            // from synthetic payloads and the two MegaDownloader format versions.
            const auto one = QStringLiteral("https://mega.nz/#!AbCdEfgh!AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
            const auto two = QStringLiteral("https://mega.nz/#!12345678!BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBA");
            const auto root = QStringLiteral("https://mega.nz/#F!AbCdEfgh!AAAAAAAAAAAAAAAAAAAAAA");
            const auto other = QStringLiteral("https://mega.nz/#F!12345678!BBBBBBBBBBBBBBBBBBBBBA");
            const auto fileUrlFixture = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
            const auto child = QStringLiteral("https://mega.nz/folder/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAA/folder/bCdEfghi");
            const auto enc = QStringLiteral("mega://enc?8cLUgT4DDjKwURYf_yfCVuouhx7pIm8yw3u-9jOB-3whkguSr-0e3rtrcl1-cf2u6nNqFFJ3N1wEOJFRTlqvrQ");
            const auto enc2 = QStringLiteral("mega://enc2?OmOabuzRoZMihYYPiJt6W8AVpcSQC0bUzLc8gPyCZon2aWkF5vx7W-A8u2x7-9Hu_YfOxxWpvebvv0MqG2EJ5w");
            const auto fenc = QStringLiteral("mega://fenc?8cLUgT4DDjKwURYf_yfCVuouhx7pIm8yw3u-9jOB-3w");
            const auto fenc2 = QStringLiteral("mega://fenc2?OmOabuzRoZMihYYPiJt6Ww5bRsH5w1iMN4nSYm1BIhg");
            if (preferences.linksIn(enc + " " + enc2 + "\n" + fenc + " " + fenc2 + " " + enc) !=
                QStringList{one, two, root, other}) return fail("MegaDownloader version or node kind failed");
            const auto junk = QStringLiteral("mega://enc?K-OiE4__xQ45oEWokEBqxsyJUy1LkVEVPxdZCCll9tkUlbmur6i-YPxSVwxiIAZ1KaDLaFyw68nVq3oFpUPuLQ mega://enc2?efNYPsX6Gn1hDPgyxINvi3RMbveQr8pe_GVlKhNj7t0-U2haIomAYjf9eeVzpCxfY-lnxfabmFS3ZC5o6jkOZQkmZuYm-N_OeFS0gMMW69E mega://enc?broken mega://enc3?invalid mega://enc?%%%");
            if (!preferences.linksIn(junk).empty() ||
                preferences.linksIn(enc.chopped(3) + " " + fenc2) != QStringList{other} ||
                !preferences.linksIn(QString(enc).replace("enc?", "fenc?")).isEmpty())
                return fail("Damaged MegaDownloader input changed a subsequent link or escaped validation");
            const auto escaped = QString::fromLatin1(QUrl::toPercentEncoding(child));
            const auto file64 = QString::fromLatin1(fileUrlFixture.toUtf8().toBase64());
            const QStringList sources{
                "moz-extension://abc-123/mega/secure.html#" + child.mid(15),
                "chrome-extension://abc/index.html#" + child.mid(16),
                "mega://" + child.mid(16), child.mid(8), "http://" + child.mid(8),
                QString(child).replace("https://", "https://www."), escaped,
                "https://example.test/away?url=" + escaped + "&other=abc",
                "https://example.test/away?target=" + child,
                QString::fromLatin1(child.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals))
            };
            for (int i = 0; i < sources.size(); ++i) {
                if (preferences.linksIn(sources.at(i)) != QStringList{child}) {
                    qWarning("Unrecognized local link fixture #%d", i);
                    return fail("Link normalization lost the selected folder");
                }
            }
            if (preferences.linksIn("mega://" + root.mid(16) + " / " + file64 + " " + root +
                "\n" + enc + "\n" + child) != QStringList{root, fileUrlFixture, one, child})
                return fail("Link normalization changed order or repeated entries");
            const auto wrap64 = [](QString value, int levels) {
                for (int i = 0; i < levels; ++i) {
                    const auto flags = i % 2 ? QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals
                                             : QByteArray::Base64Options{};
                    value = QString::fromLatin1(value.toUtf8().toBase64(flags));
                }
                return value;
            };
            const auto bundle = (QStringLiteral("??? >>> é ") + fileUrlFixture + "\n" + root + "\n").repeated(80);
            if (preferences.linksIn(wrap64(bundle, 4) + "\n" + fileUrlFixture) != QStringList{fileUrlFixture, root} ||
                preferences.linksIn(wrap64(fileUrlFixture, 2)) != QStringList{fileUrlFixture} ||
                preferences.linksIn(wrap64(fileUrlFixture, 5) + " " + child) != QStringList{child} ||
                !preferences.linksIn(wrap64("https://else.test/!abcdefghijklmnop!abcd1234", 3)).isEmpty())
                return fail("Nested Base64 depth, validation, ordering or duplicate handling failed");
            const auto bad = "fake." + fileUrlFixture.mid(8) + " http://user@" + fileUrlFixture.mid(8) + " " +
                QString(fileUrlFixture).replace("mega.nz/", "mega.nz.test/") + " " +
                "https://else.test/?url=https%3A%2F%2Fother.test%2F!abcdefghijklmnop!abcd1234 " +
                "https://user@wrapper.test/?url=" + escaped +
                " https://else.test/?ignored=" + escaped + " " +
                QString::fromLatin1(file64.toUtf8().toBase64()) + "a " +
                "https://mega.nz/%zz" + fileUrlFixture + " mega://elc?bad ";
            if (preferences.linksIn(bad + child) != QStringList{child} || !preferences.linksIn(bad).isEmpty())
                return fail("Unsupported wrapper or malformed input affected other links");
            if (!preferences.linksIn(QString(2 * 1024 * 1024, 'A')).isEmpty() ||
                !preferences.linksIn(QString(2 * 1024 * 1024, ' ') + child).isEmpty() ||
                preferences.linksIn((one + "\n" + enc + "\n").repeated(5000)) != QStringList{one})
                return fail("Link parser limits or large-batch deduplication failed");
        }
        if (!openDownload()) return fail("Cannot start a new download");
        linkField->setProperty("text", QStringLiteral("test link"));
        preferences.setAppearance(2);
        if (!waitForIdle(controller) || controller.history()->rowCount() != 0 || !controller.historyMessage().isEmpty()) {
            return fail("Could not load a fresh transfer history");
        }
        {
            mb2::desktop::TransferController duplicate{database};
            if (!waitForIdle(duplicate) || duplicate.canQueue()) {
                return fail("Two controllers acquired the same transfer queue");
            }
        }
        if (!destinationButton->property("enabled").toBool() || window->property("dark").toBool()) {
            return fail("The desktop did not update link actions or the theme");
        }
        if (!QMetaObject::invokeMethod(cancelDraft, "clicked") ||
            downloadEditor->property("visible").toBool() || !linkField->property("text").toString().isEmpty())
            return fail("Cancelling left a link in the next download draft");
        window->setProperty("page", 4);
        auto* const zoomIn = window->findChild<QObject*>(QStringLiteral("zoomIn"));
        auto* const zoomValue = window->findChild<QObject*>(QStringLiteral("zoomValue"));
        auto* const surface = window->findChild<QObject*>(QStringLiteral("scaledSurface"));
        if (!zoomIn || !zoomValue || !surface || !QMetaObject::invokeMethod(zoomIn, "clicked") ||
            preferences.zoomPercent() != 110 || zoomValue->property("text").toString() != QStringLiteral("110%") ||
            std::abs(surface->property("width").toDouble() * 1.1 - window->property("width").toDouble()) > 1.0) {
            return fail("Zoom did not update the preference or the displayed scale");
        }
        preferences.setZoomPercent(1000);
        if (preferences.zoomPercent() != preferences.maximumZoom() || zoomIn->property("enabled").toBool()) {
            return fail("Zoom did not stop at its upper limit");
        }
        preferences.setZoomPercent(100);
        preferences.setTrayEnabled(false);
        window->setProperty("page", 0);
        if (controller.validateLink(QStringLiteral("https://example.com/file/fixture#key"))) {
            return fail("The desktop accepted a non-MEGA link");
        }
        const auto link = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        QMimeData dragData;
        dragData.setUrls({QUrl{link}});
        QDragEnterEvent enter(QPoint{400, 200}, Qt::CopyAction, &dragData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &enter);
        QDropEvent drop(QPointF{400, 200}, Qt::CopyAction, &dragData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &drop);
        if (!drop.isAccepted() || !downloadEditor->property("visible").toBool() ||
            linkField->property("text").toString() != link || controller.rowCount() != 0) {
            return fail("Dropping a public file link did not populate the form without starting a download");
        }
        QCoreApplication::processEvents();
        QMimeData secondDrop;
        const QString extraLink = QStringLiteral("https://example.test/!abcdefghijklmnop!abcd1234");
        secondDrop.setText("text " + extraLink);
        QDragEnterEvent dragIntoEditor(QPoint{400, 290}, Qt::CopyAction, &secondDrop, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &dragIntoEditor);
        QDropEvent appendDrop(QPointF{400, 290}, Qt::CopyAction, &secondDrop, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &appendDrop);
        if (!appendDrop.isAccepted() || linkField->property("text").toString() != link + "\n" + extraLink ||
            controller.rowCount()) return fail("A second drop in New download must append to the draft");
        if (!QMetaObject::invokeMethod(cancelDraft, "clicked")) return fail("Cannot dismiss a dropped link");
        const auto first = QUrl::fromLocalFile(existing);
        const auto second = QUrl::fromLocalFile(directory.filePath(QStringLiteral("queued.bin")));
        controller.suspendAll(true);
        if (!controller.enqueue(link, first) || controller.enqueue(link, first) || !controller.enqueue(link, second)) {
            return fail("The desktop did not enforce unique queued destinations");
        }
        if (!waitForIdle(controller)) return fail("Could not stage queued downloads");
        auto* gestureWindow = qobject_cast<QQuickWindow*>(window);
        const auto locate = [](auto& self, QQuickItem* parent, const QString& name) -> QQuickItem* {
            if (parent->objectName() == name && parent->isVisible()) return parent;
            for (auto* child : parent->childItems())
                if (auto* item = self(self, child, name)) return item;
            return nullptr;
        };
        const auto gesture = [&](const char* start, const char* end, Qt::MouseButton button = Qt::LeftButton) {
            QCoreApplication::processEvents();
            gestureWindow->grabWindow();
            auto* a = locate(locate, gestureWindow->contentItem(), QString::fromLatin1(start));
            auto* b = locate(locate, gestureWindow->contentItem(), QString::fromLatin1(end));
            if (!a || !b) return false;
            const auto from = a->mapToScene(a->boundingRect().center());
            const auto to = b->mapToScene(b->boundingRect().center());
            for (auto type : {QEvent::MouseButtonPress, QEvent::MouseMove, QEvent::MouseButtonRelease}) {
                const auto point = type == QEvent::MouseButtonPress ? from : to;
                QMouseEvent mouse{type, point, point, type == QEvent::MouseMove ? Qt::NoButton : button,
                    type == QEvent::MouseButtonRelease ? Qt::NoButton : button, Qt::NoModifier};
                QCoreApplication::sendEvent(gestureWindow, &mouse);
                if (type == QEvent::MouseMove && a != b) {
                    QEventLoop animation;
                    QTimer::singleShot(180, &animation, &QEventLoop::quit);
                    animation.exec();
                    const auto sourceNow = a->mapToScene(a->boundingRect().center());
                    const auto displaced = b->mapToScene(b->boundingRect().center());
                    if (std::abs(sourceNow.y() - to.y()) > 1 || std::abs(displaced.y() - from.y()) > 1)
                        return false;
                }
            }
            QCoreApplication::processEvents();
            return true;
        };
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            if (!gesture("dragTransfer0", "dragTransfer1") || controller.downloads()->index(0,0).data() != "queued.bin" ||
                !gesture("dragTransfer1", "dragTransfer0") || controller.downloads()->index(1,0).data() != "queued.bin")
                return fail("Dragging a paused download did not change its position");
        }
        controller.suspendAll(false);
        controller.cancel(1);
        if (!waitForIdle(controller) || displayStatus(controller, 0) != QStringLiteral("Failed") ||
            displayStatus(controller, 1) != QStringLiteral("Cancelled") || controller.history()->rowCount() != 2 ||
            !controller.historyMessage().isEmpty()) {
            return fail("Collision, queued cancellation or terminal history did not finish as expected");
        }
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            if (locate(locate, gestureWindow->contentItem(), "copyDownloadLinks"))
                return fail("The empty queue still offers to copy finished links");
            window->setProperty("page", 1);
            if (!gesture("copyHistoryDownloadLinks", "copyHistoryDownloadLinks") || !waitForIdle(controller) ||
                QGuiApplication::clipboard()->text() != link ||
                !QGuiApplication::clipboard()->mimeData()->hasFormat(QStringLiteral("application/x-megabasterd2-original")))
                return fail("Copying all links did not preserve the source, deduplicate it or suppress clipboard detection");
            FolderOpenProbe probe;
            QDesktopServices::setUrlHandler("file", &probe, "receive");
            if (controller.downloads()->rowCount()) return fail("Terminal downloads still visible");
            const auto failedRow = controller.history()->index(0, 0).data().toString() == QFileInfo(existing).fileName() ? 0 : 1;
            const auto historyClick = [&](QByteArray action, int row) {
                action += QByteArray::number(row);
                return gesture(action.constData(), action.constData());
            };
            const bool clickedFolder = historyClick("historyFolder", failedRow) && waitForIdle(controller);
            QDesktopServices::unsetUrlHandler("file");
            if (!clickedFolder || !probe.opened.isLocalFile() ||
                QDir(probe.opened.toLocalFile()) != QFileInfo(existing).dir())
                return fail("The download folder button did not open the original directory");
            const bool clickedRetry = historyClick("historyRetry", failedRow);
            if (!clickedRetry || !waitForIdle(controller) ||
                !controller.message().contains(QStringLiteral("already exists")) ||
                !locate(locate, gestureWindow->contentItem(), "historyStatus") ||
                controller.rowCount() != 2 || controller.queuedCount() || controller.history()->rowCount() != 2) {
                qWarning() << "retry click/status:" << clickedRetry << displayStatus(controller,0)
                           << controller.message() << controller.rowCount() << controller.history()->rowCount();
                return fail("Retry button did not reject an existing file without replacing the result");
            }
            linkField->setProperty("text", link);
            linkField->setProperty("text", QString{});
            if (controller.message().isEmpty()) return fail("Editing a link hid an unrelated destination warning");
            controller.suspendAll(true);
            if (!historyClick("historyRetry", 1 - failedRow) || !waitForIdle(controller) ||
                controller.downloads()->rowCount() != 1 ||
                controller.rowCount() != 2 || controller.queuedCount() != 1 ||
                displayStatus(controller, 0) != QStringLiteral("Failed"))
                return fail("Clicking Retry did not restart exactly one cancelled row");
            window->setProperty("page", 0);
            controller.cancel(1);
            if (!waitForIdle(controller) || controller.history()->rowCount() != 3)
                return fail("Cancelled retry lost its previous attempt");
            // Remove the superseded attempt. The most recent cancellation still
            // owns the retry and original link used below.
            controller.removeHistory(2 - failedRow);
            if (!waitForIdle(controller) || controller.rowCount() != 2 || controller.history()->rowCount() != 2)
                return fail("Removing the superseded attempt affected its replacement");
            controller.suspendAll(false);
            mb2::desktop::AccountTest::setExample(account, true, 1);
            account.uploadQueue()->setLimit(1); // Leave three pending rows for reorder and restart.
            mb2::desktop::AccountTest::stage(account);
            QCoreApplication::processEvents();
            auto* editor = window->findChild<QObject*>(QStringLiteral("downloadEditor"));
            auto* pending = window->findChild<QObject*>(QStringLiteral("pendingUploads"));
            if (!editor || !pending || editor->property("visible").toBool() || !pending->property("visible").toBool() ||
                !gesture("downloadsTab", "downloadsTab") || editor->property("visible").toBool() ||
                pending->property("visible").toBool() || !gesture("newDownload", "newDownload") ||
                !editor->property("visible").toBool() || !gesture("cancelDownloadDraft", "cancelDownloadDraft") ||
                editor->property("visible").toBool() || !gesture("uploadsTab", "uploadsTab") ||
                !gesture("dragUpload0", "dragUpload1") ||
                account.uploadQueue()->data(account.uploadQueue()->index(0), Qt::DisplayRole).toString() != QStringLiteral("Backup-2.zip"))
                return fail("Switching tabs or reordering inline uploads with the mouse failed");
            pending->setProperty("dragIndex", 0);
            pending->setProperty("dropIndex", 1);
            if (!account.uploadQueue()->move(0, 1) || pending->property("dragIndex").toInt() != -1 ||
                !account.uploadQueue()->move(1, 0)) return fail("A queue move left a stale drag target");
            if (!gesture("dragUpload0", "dragUpload0", Qt::RightButton)) return fail("No pending row to right-click");
            auto* ownerMenu = window->findChild<QObject*>(QStringLiteral("uploadActions"));
            if (!ownerMenu || !ownerMenu->property("visible").toBool()) return fail("Upload menu did not open");
            if (ownerMenu->property("owner").value<QObject*>() != &account) return fail("Upload menu bound to wrong account");
            const auto contextCapture = qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR");
            if (!contextCapture.isEmpty()) gestureWindow->grabWindow().save(QDir(contextCapture).filePath("upload-context.png"));
            if (!gesture("copyUploadEmail", "copyUploadEmail")) return fail("Copy email action not visible");
            if (QGuiApplication::clipboard()->text() != account.accountName())
                return fail("Right-click on an upload did not copy its account address");
            auto* dialog = window->findChild<QObject*>(QStringLiteral("restartUploadDialog"));
            const bool beforeReset = mb2::desktop::AccountTest::blockUntilStopped(account);
            account.uploadQueue()->suspend(false);
            QCoreApplication::processEvents();
            const auto prior = account.activeRestart().value("token").toString();
            if (!dialog || prior.isEmpty() || !gesture("restartActiveUpload0", "restartActiveUpload0") ||
                !dialog->property("visible").toBool() ||
                !dialog->property("summary").toString().contains("Backup-2.zip") ||
                !dialog->property("summary").toString().contains(account.accountName()))
                return fail("Cannot review the active upload before resetting it");
            if (!contextCapture.isEmpty()) gestureWindow->grabWindow().save(QDir(contextCapture).filePath("reset-active-upload.png"));
            account.uploadQueue()->suspend(true);
            if (!gesture("confirmRestartUpload", "confirmRestartUpload"))
                return fail("Cannot confirm reset of the active upload");
            QElapsedTimer resetTime;
            resetTime.start();
            while (account.uploading() && resetTime.elapsed() < 3000) QCoreApplication::processEvents();
            if (account.uploading() || account.queuedUploads() != 4 || account.restartUpload(prior) ||
                account.uploadQueue()->index(0).data().toString() != "Backup-2.zip")
                return fail("Active reset bypassed pause, reordered siblings or accepted a duplicate click");
            if (!mb2::desktop::AccountTest::expireDuringUpload(account, beforeReset)) return fail("Expired upload disappeared");
            if (!dialog || !gesture("resumePending0", "resumePending0") || !dialog->property("visible").toBool() ||
                account.queuedUploads()) return fail("Interrupted upload did not ask before restarting");
            if (!gesture("confirmRestartUpload", "confirmRestartUpload") || account.queuedUploads() != 1)
                return fail("Restart confirmation did not isolate the interrupted job");
            if (!gesture("resumePending1", "resumePending1") || account.queuedUploads() != 4 || account.uploading())
                return fail("Resume pending uploads did not respect pause or account");
            account.uploadQueue()->cancelAll();
            account.uploadQueue()->suspend(true);
            auto retry = std::make_shared<mb2::desktop::SavedUpload>();
            retry->identity = 2;
            retry->folder = QStringLiteral("/Photos");
            if (mb2::desktop::uploadPath("/", "photo.jpg") != "/photo.jpg" ||
                mb2::desktop::uploadPath(retry->folder, "photo.jpg") != "/Photos/photo.jpg")
                return fail("Remote upload paths must have one leading slash");
            retry->destination = 45;
            retry->file.source = std::filesystem::path{existing.toStdU16String()};
            retry->shareAfterUpload = true;
            controller.recordUpload("fixture.bin", 0, false, true, 1, {}, {}, retry);
            window->setProperty("page", 1);
            if (!waitForIdle(controller) || !historyClick("historyRetry", 0) ||
                !dialog->property("visible").toBool() || !dialog->property("summary").toString().contains("Photos") ||
                !dialog->property("summary").toString().contains(account.accountName()))
                return fail("Cancelled upload retry did not confirm the remote folder and identity");
            auto* share = window->findChild<QObject*>(QStringLiteral("retryShare"));
            if (!share || share->property("checked").toBool() ||
                !gesture("confirmRestartUpload", "confirmRestartUpload") || account.uploadQueue()->count() != 1 ||
                !waitForIdle(controller) || controller.rowCount() != 2 || controller.history()->rowCount() != 3)
                return fail("Cancelled upload did not restart privately with separate history");
            account.uploadQueue()->cancelAll();
            controller.removeHistory(0);
            if (!waitForIdle(controller)) return fail("Could not remove the test attempt from history");
            auto* recoveryError = window->findChild<QObject*>("recoveryError");
            if (!recoveryError || !recoveryError->property("visible").toBool() ||
                !gesture("acceptRecoveryError", "acceptRecoveryError") || recoveryError->property("visible").toBool())
                return fail("Missing local source must raise a dismissible recovery notice");
            window->setProperty("page", 2);
            mb2::desktop::AccountTest::exampleDrive(account, true);
            const auto beforeCreation = account.folderRevision();
            auto* field = window->findChild<QObject*>(QStringLiteral("nodeNameField"));
            auto* saveName = window->findChild<QObject*>(QStringLiteral("saveNodeName"));
            if (!field || !saveName || !gesture("createDriveFolder", "createDriveFolder") ||
                !field->property("visible").toBool()) return fail("Create-folder editor was not reachable");
            for (const auto& invalid : {"bad/name", "Fotos", "Manual.pdf", ".."}) {
                field->setProperty("text", QString::fromLatin1(invalid));
                if (saveName->property("enabled").toBool()) return fail("Accepted a conflicting or unsafe folder name");
            }
            field->setProperty("text", QStringLiteral("Viajes"));
            if (!gesture("saveNodeName", "saveNodeName") || account.rowCount() != 3 ||
                account.data(account.index(2), Qt::DisplayRole).toString() != QStringLiteral("Viajes") ||
                account.changeNodeName(0, beforeCreation, QStringLiteral("Stale")))
                return fail("Folder was not created or a stale rename was accepted");
            if (!gesture("driveNode1", "driveNode1", Qt::RightButton) ||
                !gesture("renameNode", "renameNode") || field->property("text").toString() != QStringLiteral("Manual.pdf"))
                return fail("Right-click rename did not target the selected file");
            field->setProperty("text", QStringLiteral("Guia.pdf"));
            if (!QMetaObject::invokeMethod(field, "accepted") ||
                account.data(account.index(1), Qt::DisplayRole).toString() != QStringLiteral("Guia.pdf") ||
                !gesture("nodeOptions1", "nodeOptions1") || !gesture("copyNodePath", "copyNodePath") ||
                QGuiApplication::clipboard()->text() != QStringLiteral("/Guia.pdf"))
                return fail("Enter to rename or copy path failed");
            if (!gesture("driveNode0", "driveNode0", Qt::RightButton) || !gesture("copyNodeName", "copyNodeName") ||
                QGuiApplication::clipboard()->text() != QStringLiteral("Fotos"))
                return fail("Right-click did not copy the folder name");

            const auto clickDrive = [&](const char* id) { return gesture(id, id); };
            auto* linkDialog = window->findChild<QObject*>(QStringLiteral("linkConfirmation"));
            const auto folderUrl = QStringLiteral("https://mega.app/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA");
            const auto fileUrl = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
            const auto linksText = folderUrl + QStringLiteral("\n\n") + fileUrl;
            auto* clip = QGuiApplication::clipboard();
            const auto beforeSharing = account.folderRevision();
            preferences.setClipboardEnabled(true);
            clip->setText(QStringLiteral("before"));
            if (account.changeLinks({}, beforeSharing, false) || account.changeLinks({0, 0}, beforeSharing, false) ||
                account.copyLinks({1}, beforeSharing) || account.changeLinks({0}, beforeSharing, true) ||
                !clickDrive("copyAccountLinks") || clip->text() != "before")
                return fail("Copy changed unshared nodes or an empty/duplicate selection was accepted");
            if (!linkDialog || !clickDrive("markDriveNode1") || !clickDrive("markDriveNode0") ||
                !clickDrive("driveSelection") || !clickDrive("createDriveLinks") ||
                !linkDialog->property("visible").toBool() ||
                linkDialog->property("labels").toStringList() != QStringList{"Fotos", "Guia.pdf"} ||
                !clickDrive("cancelLinkAction") || clip->text() != "before")
                return fail("Link selection, explicit confirmation or cancellation failed");
            const auto version = account.folderRevision();
            if (!gesture("driveNode0", "driveNode0", Qt::RightButton) || !clickDrive("createDriveLinks") ||
                !clickDrive("confirmLinkAction") || clip->text() != linksText || preferences.detectedCount() ||
                account.changeLinks({0}, version, true) || account.changeLinks({1}, account.folderRevision(), false))
                return fail("Confirmed creation, clipboard suppression, stale or already public selection failed");
            if (!clickDrive("copyDriveLink1") || clip->text() != fileUrl || !clickDrive("copyAccountLinks") ||
                clip->text() != linksText || preferences.detectedCount())
                return fail("Copy one or all public links failed");
            if (!clickDrive("nodeOptions1") || !clickDrive("selectListedNodes") || !clickDrive("driveSelection") ||
                !clickDrive("revokeDriveLinks") || linkDialog->property("labels").toStringList() != QStringList{"Fotos", "Guia.pdf"} ||
                !clickDrive("cancelLinkAction") || !clickDrive("copyDriveLink0") || clip->text() != folderUrl)
                return fail("Mixed selection or revocation cancellation failed");
            if (!clickDrive("driveSelection") || !clickDrive("revokeDriveLinks") || !clickDrive("confirmLinkAction") ||
                account.copyLinks({0}, account.folderRevision()) || clip->text() != folderUrl || preferences.detectedCount())
                return fail("Revocation did not invalidate the selected links");
            preferences.setClipboardEnabled(false);
            mb2::desktop::AccountTest::exampleDrive(account, false);
            window->setProperty("page", 0);
            mb2::desktop::AccountTest::setExample(account, false);
            controller.recordUpload(QStringLiteral("queued.bin"), 0, false, true, 2);
            if (!waitForIdle(controller) || !controller.moveTransfer(2, 0)) return fail("Could not stage report removal");
            controller.dismissResult(0);
            if (!waitForIdle(controller) || controller.rowCount() != 2 || controller.history()->rowCount() != 3)
                return fail("Removing an item from the queue did not preserve history");
            if (!gesture("downloadsTab", "downloadsTab") || editor->property("visible").toBool() ||
                !newDownload->isVisible())
                return fail("Returning to Downloads should show the queue, not the editor");
            window->setProperty("page", 1);
            if (!gesture("removeHistory0", "removeHistory0") || !waitForIdle(controller) ||
                controller.history()->rowCount() != 2 || controller.rowCount() != 2)
                return fail("The individual history button changed the queue");
            window->setProperty("page", 0);
            controller.copyOriginal(1);
            if (!waitForIdle(controller) || QGuiApplication::clipboard()->text() != link)
                return fail("Failed to copy the cancelled link");
        }
        window->setProperty("page", 1);
        QCoreApplication::processEvents();
        window->setProperty("page", 2);
        auto* const email = window->findChild<QObject*>(QStringLiteral("accountEmail"));
        auto* const password = window->findChild<QObject*>(QStringLiteral("accountPassword"));
        auto* const signIn = window->findChild<QObject*>(QStringLiteral("accountSignIn"));
        auto* const saveOnLogin = window->findChild<QObject*>("saveOnLogin");
        if (!saveOnLogin || saveOnLogin->property("checked").toBool() ||
            !email || !password || !signIn || signIn->property("enabled").toBool()) {
            return fail("The desktop account form did not start with empty credentials");
        }
        QCoreApplication::processEvents();
        if (!verifyEditor(window, qobject_cast<QQuickItem*>(email), false) ||
            !verifyEditor(window, qobject_cast<QQuickItem*>(password), false))
            return fail("No email or password edit menu");
        email->setProperty("text", QStringLiteral("invalid-email-fixture"));
        password->setProperty("text", QStringLiteral("test-only"));
        if (!signIn->property("enabled").toBool() || !QMetaObject::invokeMethod(signIn, "clicked") ||
            !email->property("text").toString().isEmpty() || !password->property("text").toString().isEmpty() ||
            account.busy() || account.signedIn() || account.message().isEmpty()) {
            return fail("The account form did not clear invalid credentials without contacting MEGA");
        }
        auto* nav = window->findChild<QObject*>(QStringLiteral("megaDoctorNav"));
        auto* doctor = window->findChild<QObject*>(QStringLiteral("doctorMode"));
        auto* importPopup = window->findChild<QObject*>(QStringLiteral("importAccountsDialog"));
        if (!nav || nav->property("text").toString() != "MegaDoctor" || !QMetaObject::invokeMethod(nav, "clicked") ||
            !QMetaObject::invokeMethod(window->findChild<QObject*>("importAccountsButton"), "clicked") ||
            !doctor || !doctor->property("visible").toBool() || !QMetaObject::invokeMethod(doctor, "clicked") ||
            !importPopup || !importPopup->property("fromDoctor").toBool())
            return fail("MegaDoctor import not reachable from the account table");
        QMetaObject::invokeMethod(importPopup, "close");
        QCoreApplication::processEvents();
        mb2::desktop::AccountTest::setExample(account, true, 1);
        auto* const picker = window->findChild<QObject*>(QStringLiteral("accountPicker"));
        if (!picker || !QMetaObject::invokeMethod(window, "openUploadLogin")) {
            return fail("Could not add an independent account");
        }
        QCoreApplication::processEvents();
        if (window->property("selectedAccount").toInt() != 1 ||
            account.findChildren<mb2::desktop::AccountController*>().size() != 1)
            return fail("The account picker did not select a new SDK session");
        auto* popup = window->findChild<QObject*>(QStringLiteral("accountList"));
        auto* search = window->findChild<QObject*>(QStringLiteral("searchAccounts"));
        auto* matches = window->findChild<QObject*>(QStringLiteral("accountMatches"));
        if (!popup || !search || !matches || !QMetaObject::invokeMethod(picker, "clicked") ||
            !popup->property("visible").toBool()) return fail("Could not open the account list");
        QCoreApplication::processEvents();
        if (matches->property("count").toInt() != 1) return fail("An empty login form appeared in the account table");
        search->setProperty("text", QStringLiteral("user001"));
        QCoreApplication::processEvents();
        if (matches->property("count").toInt() != 1 || !QMetaObject::invokeMethod(search, "accepted") ||
            window->property("selectedAccount").toInt() != 0) return fail("Account filtering selected the wrong session");
        mb2::desktop::AccountTest::setExample(account, false);
        auto* child = account.findChild<mb2::desktop::AccountController*>();
        const std::string_view uploadUrl = "https://mega.app/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA";
        child->uploadEnded(QStringLiteral("upload.bin"), 2048, true, false, 6, {},
            {99, 123, std::make_shared<mb2::platform::Secret>(std::as_bytes(std::span(uploadUrl)))});
        controller.copyUploadLinks();
        if (!controller.hasUploadLinks() || QGuiApplication::clipboard()->text().toStdString() != uploadUrl)
            return fail("Copy upload links included a download or skipped a session");
        child->linksInvalidated(17, {123});
        child->linksInvalidated(99, {124});
        QGuiApplication::clipboard()->setText(QStringLiteral("check"));
        controller.copyOriginal(2);
        if (QGuiApplication::clipboard()->text().toStdString() != uploadUrl)
            return fail("Unrelated revocation cleared the upload link");
        child->linksInvalidated(99, {123});
        QGuiApplication::clipboard()->setText(QStringLiteral("clear"));
        controller.copyUploadLinks();
        if (controller.hasUploadLinks() || QGuiApplication::clipboard()->text() != "clear") return fail("Revoked upload link remained available");
        if (!waitForIdle(controller) || controller.uploads()->rowCount() != 1 ||
            controller.downloads()->rowCount() != 0 || controller.sourceRow(0, 2) != 2)
            return fail("An upload from the second account did not appear in the transfer filters");
        window->setProperty("selectedAccount", 0);
        account.enterFolder(0);
        account.up();
        account.upload(QUrl::fromLocalFile(existing));
        if (account.canUpload() || account.canGoUp() || account.busy() || account.rowCount() != 0) {
            return fail("The signed-out account started a folder operation or upload");
        }
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            using namespace mb2::desktop;
            window->setProperty("sessions", QVariantList{QVariant::fromValue(&account)});
            auto click = [&](const char* name) {
                auto* button = window->findChild<QObject*>(QString::fromLatin1(name));
                if (!button || !button->property("enabled").toBool() || !button->property("visible").toBool() ||
                    !QMetaObject::invokeMethod(button, "clicked")) return false;
                QCoreApplication::processEvents();
                return true;
            };
            auto* remember = window->findChild<QObject*>(QStringLiteral("rememberAccounts"));
            auto* lines = window->findChild<QQuickItem*>(QStringLiteral("accountLines"));
            if (!click("accountPicker")) return fail("Cannot return to MegaDoctor before importing accounts");
            QGuiApplication::clipboard()->setText(accountFixture());
            if (!click("importAccountsButton") || !lines || !verifyEditor(window, lines, true) || !remember ||
                !remember->property("checked").toBool() || accountBook.count() != 250 ||
                !QMetaObject::invokeMethod(remember, "click") || remember->property("checked").toBool())
                return fail("Import did not ignore blank, invalid and duplicate accounts");
            if (!click("applyAccounts") || accountBook.count() ||
                matches->property("count").toInt() != 250 || window->property("selectedAccount").toInt() != 0 ||
                password->property("visible").toBool() || !password->property("text").toString().isEmpty() ||
                !signIn->property("enabled").toBool() || QFile::exists(directory.filePath(QStringLiteral("accounts.ids"))))
                return fail("Import did not select the first account or exposed credentials");
            const auto children = account.findChildren<AccountController*>();
            if (children.size() != 251 || !AccountTest::matches(*children.at(1), QStringLiteral("  p\u00e4ss#word  ")))
                return fail("Import changed a password or initialized a network session");
            {
                auto* addresses = window->findChild<QObject*>("addressListDialog");
                auto* field = window->findChild<QObject*>("addressListEditor");
                if (!addresses || !field || !window->findChild<QObject*>("viewInBrowser") ||
                    window->findChild<QObject*>("unlockAccounts") || window->findChild<QObject*>("doctorRecoverAccount"))
                    return fail("Unexpected MegaDoctor account actions");
                window->setProperty("settingsSection", 2);
                window->setProperty("page", 4);
                QCoreApplication::processEvents();
                if (!click("allocationExclusions")) return fail("Missing upload exclusions editor");
                field->setProperty("text", QStringLiteral("USER000@example.test\nmissing@example.test"));
                if (!click("applyAddressList") || addresses->property("invalidLine").toInt() != 2 ||
                    children.at(1)->allocationExcluded()) return fail("Partially applied an invalid exclusion list");
                field->setProperty("text", QStringLiteral("USER000@example.test\nuser000@example.test\n"));
                if (!click("applyAddressList") || !children.at(1)->allocationExcluded() ||
                    children.at(2)->allocationExcluded() || !click("allocationExclusions") ||
                    field->property("text").toString().compare(QStringLiteral("user000@example.test"), Qt::CaseInsensitive))
                    return fail("Cannot edit exclusions by address");
                field->setProperty("text", QString());
                if (!QMetaObject::invokeMethod(addresses, "reject") || !children.at(1)->allocationExcluded() ||
                    !click("allocationExclusions")) return fail("Cancelling cleared exclusions");
                field->setProperty("text", QString());
                if (!click("applyAddressList") || children.at(1)->allocationExcluded())
                    return fail("Cannot clear upload exclusions");
                window->setProperty("page", 2);
                QCoreApplication::processEvents();
            }
            auto* update = window->findChild<QObject*>("updateLocalPasswords");
            auto* apply = window->findChild<QObject*>("applyAccounts");
            if (!update || !apply || !click("importAccountsButton")) return fail("Cannot paste account changes");
            lines->setProperty("text", QStringLiteral("USER001@example.test#new1\nuser002@example.test#new2"));
            if (accountBook.count() || accountBook.updateCount() != 2 || update->property("checked").toBool() ||
                apply->property("enabled").toBool() || !QMetaObject::invokeMethod(update, "click"))
                return fail("Local updates were not opt-in");
            lines->setProperty("text", QStringLiteral("USER001@example.test#new1"));
            if (update->property("checked").toBool() || accountBook.updateCount() != 1 || !QMetaObject::invokeMethod(update, "click") ||
                !click("applyAccounts") || !waitForIdle(accountBook, &AccountBook::changed) ||
                !AccountTest::matches(*children.at(2), QStringLiteral("new1")) ||
                !AccountTest::matches(*children.at(3), QStringLiteral("fixture")) || importPopup->property("visible").toBool() ||
                matches->property("count").toInt() != 250 || QFile::exists(directory.filePath(QStringLiteral("accounts.ids"))))
                return fail("Changing a temporary account affected other rows or saved it");
            QKeyEvent find(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier);
            QCoreApplication::sendEvent(window, &find);
            QCoreApplication::processEvents();
            if (!popup->property("visible").toBool() || matches->property("count").toInt() != 250 ||
                !verifyEditor(window, qobject_cast<QQuickItem*>(search), false))
                return fail("Ctrl+F did not open the searchable list of 250 accounts");
            search->setProperty("text", QStringLiteral("USER24"));
            QCoreApplication::processEvents();
            auto* position = window->findChild<QObject*>(QStringLiteral("matchPosition"));
            if (!position || position->property("text").toString() != QStringLiteral("1 / 10") ||
                !click("previousAccountMatch") || matches->property("currentIndex").toInt() != 9 ||
                !click("nextAccountMatch") || matches->property("currentIndex").toInt() != 0 ||
                !QMetaObject::invokeMethod(search, "accepted") || matches->property("currentIndex").toInt() != 1)
                return fail("Account search did not wrap or respond to Enter");
            search->setProperty("text", QStringLiteral("absent"));
            QCoreApplication::processEvents();
            if (matches->property("count").toInt() || !QMetaObject::invokeMethod(search, "accepted") ||
                !popup->property("visible").toBool()) return fail("Empty search selected an account");
            search->setProperty("text", QStringLiteral("USER249"));
            QCoreApplication::processEvents();
            if (matches->property("count").toInt() != 1 || !QMetaObject::invokeMethod(search, "accepted") ||
                window->property("selectedAccount").toInt() != 249) return fail("Imported account search lost the selection");
            if (!click("forgetAccount") || !click("confirmForgetAccount") ||
                window->property("selectedAccount").toInt() != 248) return fail("The last account could not be removed");
            if (!click("importAccountsButton") || !lines->property("text").toString().isEmpty())
                return fail("A previous draft was not cleared");
            if (lines->property("canUndo").toBool()) return fail("Old credentials were left in undo history");
            if (!lines->hasActiveFocus()) return fail("The account editor did not get focus");
            if (!pasteShortcut(window) || lines->property("text").toString().isEmpty())
                return fail("The editor did not accept Ctrl+V");
            if (accountBook.count() != 1)
                return fail("A second paste did not skip existing accounts");
            if (!remember->property("checked").toBool() || !QMetaObject::invokeMethod(remember, "click") ||
                !click("applyAccounts") || window->property("selectedAccount").toInt() != 249)
                return fail("Could not import the new account");
            if (!popup->property("visible").toBool()) return fail("Did not show imported account list");
            auto* all = window->findChild<QObject*>(QStringLiteral("selectVisibleAccounts"));
            auto* resetAccounts = window->findChild<QObject*>("resetAccounts");
            auto* resetDialog = window->findChild<QObject*>("resetLocalDialog");
            auto* backup = window->findChild<QObject*>("accountBackupDialog");
            auto* importAction = window->findChild<QObject*>("importAccountsButton");
            if (!resetAccounts || !resetDialog || !backup || !importAction || importAction->property("primary").toBool() ||
                !click("resetAccounts") || !resetDialog->property("visible").toBool() || resetDialog->property("all").toBool() ||
                !QMetaObject::invokeMethod(resetDialog, "close") || preferences.resetScope() ||
                !click("exportAccountsButton") || backup->property("exportCount").toInt() != 250 ||
                !QMetaObject::invokeMethod(backup, "close"))
                return fail("Account reset confirmation or unfiltered export failed");
            search->setProperty("text", QStringLiteral("user24"));
            QCoreApplication::processEvents();
            if (resetAccounts->property("visible").toBool() || !click("exportAccountsButton") ||
                backup->property("exportCount").toInt() != 10 ||
                !QMetaObject::invokeMethod(backup, "close"))
                return fail("A filtered export must not include hidden accounts");
            if (!all || !QMetaObject::invokeMethod(all, "click") || !click("copyAccountEmails"))
                return fail("Could not copy visible account emails");
            const auto copied = QGuiApplication::clipboard()->text();
            if (copied.contains('#') || copied.split(u'\n').size() != 10 ||
                !copied.contains(QStringLiteral("user249@example.test")))
                return fail("Account copy leaked a password or included hidden rows");
            search->setProperty("text", QStringLiteral("user23"));
            QCoreApplication::processEvents();
            if (all->property("checked").toBool() || !QMetaObject::invokeMethod(all, "click") ||
                !click("exportAccountsButton")) return fail("Cannot start a filtered backup");
            const auto archiveFile = QUrl::fromLocalFile(directory.filePath(QStringLiteral("table.mb2accounts")));
            auto* archive = window->findChild<QObject*>("accountBackupDialog");
            auto* pass = window->findChild<QObject*>("backupPassword");
            auto* confirm = window->findChild<QObject*>("repeatBackupPassword");
            auto* proceed = window->findChild<QObject*>("applyAccountBackup");
            if (!archive || !archive->property("visible").toBool() || !pass || !confirm || !proceed ||
                proceed->property("enabled").toBool() || !pass->setProperty("text", QStringLiteral("temporary fixture")) ||
                !confirm->setProperty("text", QStringLiteral("different")) || proceed->property("enabled").toBool() ||
                !confirm->setProperty("text", QStringLiteral("temporary fixture")) || !proceed->property("enabled").toBool() ||
                !QMetaObject::invokeMethod(archive, "save", Q_ARG(QVariant, archiveFile)) ||
                !waitForIdle(accountBook, &AccountBook::changed) || !QFile::exists(archiveFile.toLocalFile()) ||
                archive->property("visible").toBool() || !pass->property("text").toString().isEmpty() ||
                !confirm->property("text").toString().isEmpty() || QGuiApplication::clipboard()->text() != copied)
                return fail("Backup confirmation, scope, field clearing or clipboard isolation failed");
            if (!click("removeSelectedAccounts") || !click("applyAccountRemoval"))
                return fail("Filtered account removal did not require a separate confirmation");
            search->setProperty("text", QString{});
            QCoreApplication::processEvents();
            auto* details = window->findChild<QObject*>(QStringLiteral("doctorDetails"));
            auto* current = details ? details->property("account").value<QObject*>() : nullptr;
            if (matches->property("count").toInt() != 240 || !current ||
                current->property("accountName").toString() != QStringLiteral("user249@example.test"))
                return fail("Removal discarded other accounts or changed the current session");
            auto* pickBackup = window->findChild<QObject*>("openAccountBackup");
            if (!click("importAccountsButton") || !pickBackup || !pickBackup->property("visible").toBool() ||
                !importPopup->setProperty("backupFile", archiveFile) || !QMetaObject::invokeMethod(importPopup, "close"))
                return fail("No backup option in Import accounts");
            QCoreApplication::processEvents();
            auto* rememberBackup = window->findChild<QObject*>("rememberBackup");
            if (!archive->property("visible").toBool() || confirm->property("visible").toBool() ||
                !pass->setProperty("text", QStringLiteral("temporary fixture")) || !click("applyAccountBackup") ||
                !waitForIdle(accountBook, &AccountBook::changed) || accountBook.count() != 10 ||
                matches->property("count").toInt() != 240 || !archive->property("review").toBool() ||
                !rememberBackup || !rememberBackup->property("checked").toBool() ||
                !QMetaObject::invokeMethod(rememberBackup, "click") ||
                !click("applyAccountBackup") || matches->property("count").toInt() != 250 ||
                archive->property("visible").toBool() || !pass->property("text").toString().isEmpty())
                return fail("Filtered account backup did not restore exactly the marked rows after review");
            QMetaObject::invokeMethod(popup, "close");
            window->setProperty("selectedAccount", 0);
            window->setProperty("sessions", QVariantList{QVariant::fromValue(&account)});
        }
        window->setProperty("page", 4);
        {
            auto* directions = window->findChild<QObject*>("transferTabs");
            const auto navigate = [window](const char* name) {
                auto* item = window->findChild<QObject*>(QString::fromLatin1(name));
                return item && QMetaObject::invokeMethod(item, "clicked");
            };
            if (!directions || !navigate("transfersNav") || !directions->setProperty("currentIndex", 1))
                return fail("Cannot select uploads before navigating");
            for (const char* name : {"uploadsSettingsTab", "smartProxyTab", "showDiagnostics",
                                     "automationTab", "downloadsSettingsTab", "generalTab"}) {
                if (!navigate("settingsNav") || !navigate(name)) return fail("Cannot open settings tab");
                const auto savedPage = window->property("page");
                const auto section = window->property("settingsSection");
                if (!navigate("transfersNav") || window->property("page").toInt() != 0 ||
                    directions->property("currentIndex").toInt() != 1 || !navigate("settingsNav") ||
                    window->property("page") != savedPage || window->property("settingsSection") != section)
                    return fail("Lost uploads or last settings tab during navigation");
            }
            directions->setProperty("currentIndex", 0);
        }
        auto* tab = window->findChild<QObject*>(QStringLiteral("smartProxyTab"));
        if (!tab || !QMetaObject::invokeMethod(tab, "clicked") || window->property("page").toInt() != 3)
            return fail("SmartProxy is not reachable from Settings");
        auto* const importButton = window->findChild<QObject*>(QStringLiteral("importProxyList"));
        if (!waitForIdle(proxies) || !importButton || !importButton->property("enabled").toBool() ||
            proxies.rowCount() != 0) {
            return fail("The desktop did not open a fresh proxy catalog");
        }
        {
            mb2::desktop::ProxyController duplicate{proxyDatabase};
            if (!waitForIdle(duplicate) || duplicate.canEdit()) {
                return fail("Two controllers acquired the same proxy catalog");
            }
        }
        auto* direct = window->findChild<QObject*>(QStringLiteral("directFirst"));
        if (!direct || !direct->property("checked").toBool() || !proxies.directFirst() ||
            !QMetaObject::invokeMethod(direct, "click") || proxies.directFirst() ||
            !QMetaObject::invokeMethod(direct, "click") || !proxies.directFirst())
            return fail("Direct-first setting not independent or not enabled by default");
        auto* advancedButton = window->findChild<QObject*>("advancedProxySettings");
        auto* advancedPanel = window->findChild<QObject*>("advancedProxyOptions");
        auto* adjust = window->findChild<QObject*>("autoProxySlots");
        if (!advancedButton || !advancedPanel || !QMetaObject::invokeMethod(advancedButton, "clicked"))
            return fail("Cannot open advanced SmartProxy settings");
        auto* interval = window->findChild<QObject*>("directRecheckMinutes");
        const auto setInterval = [&](const char* value, int expected) {
            return interval && interval->setProperty("text", QString::fromLatin1(value)) &&
                   QMetaObject::invokeMethod(interval, "editingFinished") &&
                   preferences.directRecheckMinutes() == 60 && interval->property("text").toInt() == expected;
        };
        if (!interval || preferences.directRecheckMinutes() != 60 || !setInterval("1", 1) ||
            !setInterval("0", 1) || !setInterval("1440", 1440) || !setInterval("1441", 1440) ||
            !setInterval("87", 87)) return fail("Direct recheck field limits or default incorrect");
        if (adjust || window->findChild<QObject*>("proxySlotLimitControl") ||
            !QMetaObject::invokeMethod(advancedPanel, "close"))
            return fail("Obsolete SmartProxy slot controls remain");
        auto* forceProxy = window->findChild<QObject*>(QStringLiteral("requireSmartProxy"));
        auto* batchProxy = window->findChild<QObject*>(QStringLiteral("downloadSmartProxy"));
        auto* folderProxy = window->findChild<QObject*>(QStringLiteral("folderSmartProxy"));
        if (!forceProxy || !batchProxy || !folderProxy || batchProxy->property("checked").toBool() ||
            folderProxy->property("checked").toBool() || !forceProxy->property("visible").toBool() ||
            !QMetaObject::invokeMethod(forceProxy, "click") || !proxies.requiredByDefault() ||
            !batchProxy->property("checked").toBool() || !folderProxy->property("checked").toBool())
            return fail("New batches did not start with the configured proxy choice");
        proxies.reload();
        if (!waitForIdle(proxies) || !forceProxy->property("checked").toBool() || !proxies.requiredByDefault() ||
            !QMetaObject::invokeMethod(forceProxy, "click") || proxies.requiredByDefault() ||
            batchProxy->property("checked").toBool() || folderProxy->property("checked").toBool() ||
            !QMetaObject::invokeMethod(forceProxy, "click") || !proxies.requiredByDefault())
            return fail("SmartProxy switch did not persist, disable and re-enable on both views");
        auto* const editLists = window->findChild<QObject*>(QStringLiteral("editProxyLists"));
        auto* const options = window->findChild<QObject*>(QStringLiteral("proxyOptions"));
        if (!editLists || !options || !QMetaObject::invokeMethod(editLists, "clicked")) {
            return fail("Could not display the proxy source editor");
        }
        QCoreApplication::processEvents();
        if (!qEnvironmentVariableIsEmpty("MB2_DESKTOP_CAPTURE_DIR")) {
            auto* quickWindow = qobject_cast<QQuickWindow*>(window);
            const QDir output{qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR")};
            if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("proxy-settings.png")))) {
                return fail("Could not capture SmartProxy settings");
            }
        }
        if (!QMetaObject::invokeMethod(options, "close") ||
            !QMetaObject::invokeMethod(advancedButton, "clicked") ||
            interval->property("text").toInt() != 60)
            return fail("List editor exposed advanced options or cancel retained unsaved changes");
        auto* rotation = window->findChild<QObject*>(QStringLiteral("rotateProxyAfterSuccess"));
        auto* saveProxies = window->findChild<QObject*>(QStringLiteral("saveProxyOptions"));
        if (!rotation || !saveProxies || rotation->property("checked").toBool() ||
            !rotation->setProperty("checked", true) || !QMetaObject::invokeMethod(saveProxies, "clicked") ||
            !waitForIdle(proxies) || !proxies.routeOptions().rotateAfterSuccess ||
            !batchProxy->property("checked").toBool() || !folderProxy->property("checked").toBool() ||
            !batchProxy->property("enabled").toBool() || !folderProxy->property("enabled").toBool() ||
            !QMetaObject::invokeMethod(advancedButton, "clicked") || !rotation->property("checked").toBool())
            return fail("SmartProxy rotation default, save or reopen failed");
        QMetaObject::invokeMethod(advancedPanel, "close");
        const auto sources = mb2::desktop::ProxySources::urls(
            "# https://example.test/one.txt\n#https://example.test/one.txt\n# comment\n"
            "#ftp://example.test/unsafe\n#https://user:pass@example.test/private\n#https://example.test/two.txt");
        if (sources.size() != 2) return fail("Legacy source selection or URL filtering failed");
        const auto mixed = mb2::desktop::ProxySources::urls(
            "\xef\xbb\xbf# https://example.test/one.txt\r\nHTTPS://example.test/two.txt\n"
            "#https://proxy.example.test:8443/@VGhpcw==:YWI/\n"
            "https://example.test/prefix/%40VGhpcw%3D%3D%3AYWI/\n"
            "https://proxy.example.test:8443/@VGhpcw==:YWI/\n");
        const auto plain = mb2::desktop::ProxySources::urls(
            "#http://example.test:8080/list.txt\nHTTP://example.test/list.txt\nhttp://localhost:3128\n"
            "#http://user:pass@example.test/private\n#file:///tmp/list.txt");
        if (plain != QStringList{"http://example.test:8080/list.txt", "http://example.test/list.txt"})
            return fail("Invalid HTTP feed selection");
        if (mixed != sources) return fail("BOM or credential-like proxy list source was handled incorrectly");
        struct ListResponse final : QNetworkReply {
            QByteArray content{"http://proxy.test:8080\n"};
            ListResponse(QObject* parent, int& count, bool fail) : QNetworkReply(parent) {
                setAttribute(QNetworkRequest::HttpStatusCodeAttribute, fail ? 503 : 200);
                open(QIODevice::ReadOnly | QIODevice::Unbuffered);
                QTimer::singleShot(0, this, [this, &count] {
                    --count;
                    Q_EMIT readyRead();
                    setFinished(true);
                    Q_EMIT finished();
                });
            }
            void abort() override { setFinished(true); }
            qint64 readData(char* data, qint64 size) override {
                if (content.isEmpty()) return -1;
                const auto n = std::min<qint64>(size, content.size());
                std::copy_n(content.data(), n, data);
                content.remove(0, n);
                return n;
            }
        };
        struct Lists final : mb2::desktop::MiscNetwork {
            int active = 0, peak = 0, requests = 0;
            QNetworkReply* get(const QNetworkRequest&) override {
                peak = std::max(peak, ++active);
                return new ListResponse(this, active, ++requests == 9);
            }
        } simulated;
        if (!qEnvironmentVariableIsEmpty("MB2_DESKTOP_CAPTURE_DIR")) {
            using namespace mb2;
            struct PrivateList final : desktop::MiscNetwork {
                QByteArray body;
                bool offline = false;
                int active = 0;
                QNetworkReply* get(const QNetworkRequest&) override {
                    ++active;
                    auto* reply = new ListResponse(this, active, offline);
                    reply->content = body;
                    return reply;
                }
            } remote;
            desktop::ProxySources lists;
            const QString url = "https://feed.example.test/list";
            lists.feeds.insert(url, {});
            lists.schemes.insert(url, "socks5h");
            remote.body = "one.test:1080:feed-user:p@ss:word\nhttp://other:secret@two.test:8080\n"
                          "https://three.test:8443@dXNlcg==:cGFzcw==\nfour.test:80\n"
                          "socks4a://bad.test:88:name:password\n";
            if (lists.refresh({}, remote) != 0) return fail("Authenticated list refresh failed");
            const auto key = lists.keyId.toStdString();
            struct Cleanup {
                std::string id;
                ~Cleanup() { (void)platform::eraseCredential({platform::CredentialKind::proxyCredential, id}); }
            } cleanup{key};
            const auto cache = directory.filePath("auth-feed.json");
            lists.save(cache);
            QFile cacheFile(cache);
            if (!cacheFile.open(QIODevice::ReadOnly)) return fail("Cannot inspect authenticated cache");
            const auto bytes = cacheFile.readAll();
            cacheFile.close();
            for (const auto* marker : {"feed-user", "p@ss:word", "other:secret", "dXNlcg==", "cGFzcw=="})
                if (bytes.contains(marker)) return fail("Proxy cache disclosed credentials");
            auto restored = desktop::ProxySources::load(cache);
            std::vector<smartproxy::CatalogEntry> rows;
            restored.appendTo(rows);
            if (rows.size() != 4 || rows.front().endpoint.uri() != "socks5h://one.test:1080" ||
                rows.back().feedCredential) return fail("Mixed private list lost its type or anonymous row");
            const auto matchesFeedAuth = [](const auto& row, std::string_view user, std::string_view password) {
                const auto loaded = smartproxy::loadProxyCredentials(row);
                return loaded.credentials && loaded.credentials->username() == user &&
                       loaded.credentials->password() == password;
            };
            if (!matchesFeedAuth(rows[0], "feed-user", "p@ss:word") || !matchesFeedAuth(rows[1], "other", "secret") ||
                !matchesFeedAuth(rows[2], "user", "pass")) return fail("Mixed list credentials not restored");
            const auto identity = rows[0].vaultId;
            remote.offline = true;
            if (restored.refresh({}, remote) != 1) return fail("Offline feed accepted");
            remote.offline = false;
            if (restored.refresh({}, remote)) return fail("Private feed refresh failed");
            rows.clear();
            restored.appendTo(rows);
            if (rows.size() != 4 || rows[0].vaultId != identity) return fail("Stable feed lost its ranking identity");
            remote.body = "one.test:1080:feed-user:rotated\n";
            if (restored.refresh({}, remote)) return fail("Password rotation failed");
            rows.clear();
            restored.appendTo(rows);
            if (rows.size() != 1 || rows[0].vaultId == identity || !matchesFeedAuth(rows[0], "feed-user", "rotated"))
                return fail("Stale credential or removed row survived rotation");
            remote.body = "one.test:1080\n";
            if (restored.refresh({}, remote)) return fail("Anonymous replacement failed");
            rows.clear();
            restored.appendTo(rows);
            if (rows.size() != 1 || rows.front().feedCredential || rows.front().endpoint.credential())
                return fail("Anonymous replacement inherited authentication");
            std::cout << "Verified private feeds, cache, failure recovery and credential rotation\n";
        }
        mb2::desktop::ProxySources many;
        std::string inputs;
        for (int i = 0; i < 21; ++i) inputs += std::string(i % 2 ? "#http://lists.example.test/" : "#https://lists.example.test/") + std::to_string(i) + "\n";
        for (const auto& url : mb2::desktop::ProxySources::urls(inputs))
            many.feeds.insert(url, {QStringLiteral("http://old.test:8080")});
        if (many.feeds.size() != 21 || many.refresh({}, simulated) != 1 || simulated.peak != 8 ||
            simulated.active || simulated.requests != 21 ||
            std::ranges::count_if(many.feeds, [](const auto& urls) { return urls.contains("http://old.test:8080"); }) != 1)
            return fail("Proxy source pool truncated, overcommitted or lost a failed source");
        const auto savedMany = directory.filePath(QStringLiteral("many-sources.json"));
        many.save(savedMany);
        if (mb2::desktop::ProxySources::load(savedMany).feeds != many.feeds)
            return fail("Extra SmartProxy sources disappeared on reload");
        std::cout << "Verified 21 synthetic feeds, 8 simultaneous requests, one stale cache retained\n";
        mb2::desktop::ProxySources cached;
        cached.feeds.insert(sources.first(), {QStringLiteral("http://proxy.test:8080")});
        cached.feeds.insert(sources.last(), {QStringLiteral("http://proxy.test:8080"), QStringLiteral("http://spare.test:8000")});
        cached.excluded.insert(QStringLiteral("http://spare.test:8000"));
        const auto cache = directory.filePath(QStringLiteral("sources.json"));
        cached.save(cache);
        std::vector<mb2::smartproxy::CatalogEntry> merged;
        mb2::desktop::ProxySources::load(cache).appendTo(merged);
        if (merged.size() != 1 || merged.front().endpoint.host() != "proxy.test")
            return fail("Remote cache duplicated a proxy or ignored a removal");
        {
            using namespace mb2::desktop;
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost)) return fail("Cannot start local feed");
            int requests = 0;
            QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
                auto* socket = server.nextPendingConnection();
                QObject::connect(socket, &QTcpSocket::readyRead, &server, [&, socket] {
                    if (!socket->canReadLine()) return;
                    socket->readAll();
                    ++requests;
                    const auto body = QByteArray("127.0.0.1:8001\n127.0.0.1:800") + QByteArray::number(requests) +
                                      (requests == 4 ? "\n127.0.0.1:8002\n" : "\n");
                    socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                                  QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            });
            const auto path = directory.filePath("startup.sqlite3");
            const auto url = QStringLiteral("http://127.0.0.1:%1/list").arg(server.serverPort());
            ProxySources startupOptions;
            startupOptions.refreshMinutes = 0;
            startupOptions.feeds.insert(url, {});
            startupOptions.save(path + ".sources.json");
            {
                ProxyController reader{std::filesystem::path(path.toStdU16String())};
                if (!waitForIdle(reader) || requests != 1 || reader.rowCount() != 1) return fail("Startup refresh missing");
                reader.refresh();
                if (!waitForIdle(reader) || requests != 2 || reader.rowCount() != 2) return fail("Manual refresh missing");
                const auto snapshot = reader.beginRoutedDownload();
                if (!snapshot) return fail("Feed snapshot unavailable");
                const auto route = snapshot->at(1).statistics;
                route->probe(mb2::smartproxy::RouteOutcome::proxyUnavailable, {}, mb2::smartproxy::RoutePolicy::Clock::now(),
                             std::chrono::seconds{60}, mb2::smartproxy::RoutePolicy::TimePoint::min(), true);
                reader.endRoutedDownload();
                mb2::smartproxy::ProxyCatalog(std::filesystem::path(path.toStdU16String())).saveRanking(*snapshot);
                if (!reader.saveSources(url, true, false) || !waitForIdle(reader) || requests != 3 || reader.refreshOnStartup() ||
                    reader.rowCount() != 3 || reader.totalBlocked() != 1)
                    return fail("Saving startup preference failed");
            }
            ProxyController cachedReader{std::filesystem::path(path.toStdU16String())};
            if (!waitForIdle(cachedReader) || requests != 3 || cachedReader.rowCount() != 3 || cachedReader.totalBlocked() != 1)
                return fail("Disabled startup refresh lost a suspended proxy");
            cachedReader.refresh();
            if (!waitForIdle(cachedReader) || cachedReader.rowCount() != 3 || cachedReader.totalBlocked() != 1)
                return fail("A rotating list dropped a permanent block");
            cachedReader.unblockAll();
            cachedReader.refresh();
            if (!waitForIdle(cachedReader) || cachedReader.totalBlocked() || cachedReader.rowCount() != 2)
                return fail("Explicit unblock did not release a suspended feed entry");
            {
                const auto typedPath = directory.filePath("typed.sqlite3");
                ProxyController typed{std::filesystem::path(typedPath.toStdU16String())};
                if (!waitForIdle(typed) || !typed.saveSources(url, true, false, "socks5h") || !waitForIdle(typed) ||
                    typed.sources() != "#socks5h " + url) return fail("Typed remote list was not saved");
                typed.refresh();
                if (!waitForIdle(typed)) return fail("Typed remote list refresh stalled");
                const auto loaded = ProxySources::load(typedPath + ".sources.json");
                if (loaded.schemes.value(url) != "socks5h" ||
                    !loaded.feeds.value(url).contains("socks5h://127.0.0.1:8001"))
                    return fail("Refresh lost the remote list protocol");
                const auto other = url + "2";
                if (typed.saveSources(url + "\nsocks4a " + url, true, false) ||
                    !typed.saveSources("socks4a " + other + "\nsocks5h " + url, true, false) || !waitForIdle(typed))
                    return fail("Invalid or duplicate remote lists were accepted or mixed types rejected");
                const auto mixedFeeds = ProxySources::load(typedPath + ".sources.json");
                if (mixedFeeds.schemes.value(url) != "socks5h" || mixedFeeds.schemes.value(other) != "socks4a" ||
                    !typed.saveSources("socks4a " + other, true, false) || !waitForIdle(typed) ||
                    typed.sources() != "#socks4a " + other || !typed.saveSources({}, true, false) ||
                    !waitForIdle(typed) || !typed.sources().isEmpty())
                    return fail("Editing or removing a remote list corrupted another row");
            }
            server.close();
            cachedReader.refresh();
            if (!waitForIdle(cachedReader) || cachedReader.rowCount() != 2)
                return fail("Unavailable feed discarded cached proxies");
            if (!cachedReader.addAddresses("127.0.0.1", "http", {}, {}, 8001) ||
                !waitForIdle(cachedReader) || cachedReader.rowCount() != 2)
                return fail("Manual proxy duplicated a feed entry");
            cachedReader.remove(0);
            if (!waitForIdle(cachedReader) || cachedReader.rowCount() != 1)
                return fail("Removed manual proxy resurfaced from its feed");
            cachedReader.refresh();
            if (!waitForIdle(cachedReader) || cachedReader.rowCount() != 1)
                return fail("Refreshing a feed resurrected a removed duplicate");
        }
        const auto feed = qEnvironmentVariable("MB2_TEST_PUBLIC_PROXY_LIST");
        if (!feed.isEmpty()) {
            proxies.configure(QStringLiteral("#") + feed, 0, 15, 300, true, true);
            if (!waitForIdle(proxies) || !proxies.routingAvailable() || !proxies.requiredByDefault()
                || proxies.rowCount() < 1) return fail("The opt-in HTTPS list import failed");
            std::cout << "Remote endpoints imported: " << proxies.rowCount() << '\n';
        }
        proxies.configure(QString{}, 0, 7, 45, false, false, true);
        if (!waitForIdle(proxies) || batchProxy->property("checked").toBool() ||
            folderProxy->property("checked").toBool() || proxies.interval() != 0 || proxies.timeout() != 7
            || proxies.cooldown() != 45 || proxies.randomOrder() || !proxies.rotateAfterSuccess()) return fail("Proxy settings were lost");
        const auto backup = QUrl::fromLocalFile(directory.filePath(QStringLiteral("backup.json")));
        for (auto name : {"downloadSlotsMore", "uploadSlotsMore", "globalDownloadSlotsMore",
                          "globalUploadSlotsLess", "proxySlotsMore", "crypterSlotsMore"})
            if (window->findChild<QObject*>(QString::fromLatin1(name))) return fail("Obsolete slot control");
        if (!preferences.recoverDownloads() || preferences.downloadIdleMinutes() != 10)
            return fail("Unexpected download recovery default");
        preferences.setRecoverDownloads(false);
        preferences.setDownloadIdleMinutes(7);
        preferences.setParallelDownloads(2);
        auto* uploadMore = window->findChild<QObject*>(QStringLiteral("parallelUploadsMore"));
        if (!uploadMore || !QMetaObject::invokeMethod(uploadMore, "clicked") || preferences.parallelUploads() != 4)
            return fail("Could not change the simultaneous upload count");
        auto* downLimit = window->findChild<QObject*>(QStringLiteral("downloadLimit"));
        if (!downLimit || !downLimit->setProperty("text", QStringLiteral("3072")) ||
            !QMetaObject::invokeMethod(downLimit, "editingFinished") || preferences.downloadLimit() != 3072)
            return fail("The download limit editor did not update its pool");
        preferences.setUploadLimit(512);
        if (preferences.recoverUploads() || *preferences.recoveryThreshold()) return fail("Recovery default changed");
        preferences.setSlowUploadKiB(256);
        if (*preferences.recoveryThreshold()) return fail("A speed value enabled recovery");
        preferences.setRecoverUploads(true);
        if (*preferences.recoveryThreshold() != 256 * 1024) return fail("Wrong recovery threshold");
        {
            mb2::core::BandwidthShare a{preferences.downloadPool()}, b{preferences.downloadPool()};
            mb2::core::BandwidthShare upload{preferences.uploadPool()};
            if (a.rate() != 1536 * 1024 || b.rate() != a.rate() || upload.rate() != 512 * 1024)
                return fail("Limits were multiplied across files or shared across directions");
            a.include(false);
            if (b.rate() != 3072 * 1024) return fail("A paused transfer retained its bandwidth");
            preferences.setDownloadLimit(0);
            if (b.rate() != 0 || upload.rate() != 512 * 1024) return fail("Live cap reset failed");
            preferences.setDownloadLimit(3072);
        }
        if (!preferences.uploadPreviews()) return fail("Upload previews should be enabled by default");
        preferences.setUploadPreviews(false);
        if (preferences.uploadMetadata()) return fail("Uploading video reports must be opt-in");
        if (!preferences.uploadPublicLinks() || preferences.freezeDownloads() || preferences.freezeUploads())
            return fail("Invalid new transfer defaults");
        preferences.setUploadPublicLinks(false);
        preferences.setAutoFolders(true);
        preferences.setReloadFolders(true);
        preferences.setFreezeDownloads(true);
        preferences.setKeepCrypterParts(false);
        preferences.setExitAfterTransfers(true);
        preferences.setUploadMetadata(true);
        if (preferences.languageNames().size() != 32 ||
            preferences.languageCode(30) != "zh_CN" || preferences.languageCode(31) != "zh_TW" ||
            preferences.matchLanguage({"zh-TW"}) != "zh_TW" || preferences.matchLanguage({"zh-HK"}) != "zh_TW" ||
            preferences.matchLanguage({"zh-MO"}) != "zh_TW" || preferences.matchLanguage({"zh-Hant"}) != "zh_TW" ||
            preferences.matchLanguage({"zh-SG"}) != "zh_CN" || preferences.matchLanguage({"zh-Hans-HK"}) != "zh_CN" ||
            preferences.matchLanguage({"pt-BR"}) != "pt_BR" || preferences.matchLanguage({"pt-PT"}) != "pt_PT" ||
            preferences.matchLanguage({"es-MX"}) != "es" || preferences.matchLanguage({"zh-Hans-CN"}) != "zh_CN" ||
            preferences.matchLanguage({"ja-JP"}) != "ja_JP" || preferences.matchLanguage({"en-US"}) != "en")
            return fail("Regional language matching failed");
        preferences.setLanguageIndex(13);
        if (!preferences.setDestination(QUrl::fromLocalFile(directory.path())))
            return fail("Download directory was incorrect");
        const auto priorZoom = preferences.zoomPercent();
        if (!preferences.setTemporaryFolder(QUrl::fromLocalFile(directory.path())) ||
            preferences.setTemporaryFolder(QUrl::fromLocalFile(directory.filePath("missing-scratch"))) ||
            preferences.setTemporaryFolder(QUrl("file://invalid.example/temp")))
            return fail("Temporary folder did not require a writable local folder");
        const auto configuredFolder = preferences.temporaryFolder();
        if (!preferences.autoMerge() || !preferences.deleteJoinedParts()) return fail("Automatic merge defaults");
        preferences.setAutoMerge(false);
        preferences.setDeleteJoinedParts(false);
        preferences.setCopyNotifications(false);
        preferences.setTransferNotifications(false);
        if (!preferences.exportSettings(backup, &proxies)) return fail("Settings backup failed");
        const auto zip = QUrl::fromLocalFile(directory.filePath(QStringLiteral("preferences.zip")));
        preferences.setDirectRecheckMinutes(87);
        if (!proxies.setDirectFirst(false) || !preferences.exportSettings(zip, &proxies)) return fail("Could not export settings ZIP");
        QFile packed(zip.toLocalFile());
        if (!packed.open(QIODevice::ReadOnly)) return fail("Missing settings ZIP");
        auto zipBytes = packed.readAll();
        packed.close();
        if (!zipBytes.startsWith("PK") || !zipBytes.contains("settings.json") || !zipBytes.contains("smartProxy"))
            return fail("Settings archive missing expected metadata");
        const auto captureZip = qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR");
        if (!captureZip.isEmpty()) {
            QSaveFile fixture(QDir(captureZip).filePath("settings-test.zip"));
            if (!fixture.open(QIODevice::WriteOnly) || fixture.write(zipBytes) != zipBytes.size() || !fixture.commit())
                return fail("Could not save ZIP validation fixture");
        }
        preferences.setDirectRecheckMinutes(12);
        preferences.setAutoMerge(true);
        preferences.setDeleteJoinedParts(true);
        preferences.setCopyNotifications(true);
        preferences.setTransferNotifications(true);
        if (!proxies.setDirectFirst(true) || !preferences.importSettings(zip, &proxies) ||
            preferences.copyNotifications() || preferences.transferNotifications() ||
            preferences.autoMerge() || preferences.deleteJoinedParts() ||
            !waitForIdle(proxies) || proxies.directFirst() ||
            preferences.directRecheckMinutes() != 87)
            return fail("ZIP did not restore SmartProxy preferences");
        zipBytes[zipBytes.indexOf("smartProxy")] = 'S';
        if (!packed.open(QIODevice::WriteOnly) || packed.write(zipBytes) != zipBytes.size()) return fail("Cannot stage corrupt ZIP");
        packed.close();
        if (preferences.importSettings(zip, &proxies) || preferences.directRecheckMinutes() != 87)
            return fail("Corrupt archive changed live settings");
        std::cout << "Verified settings ZIP round trip and rejection of altered data\n";
        preferences.resetTemporaryFolder();
        preferences.setLanguageIndex(0);
        preferences.setUploadPreviews(true);
        preferences.setAutoFolders(false);
        preferences.setReloadFolders(false);
        preferences.setFreezeDownloads(false);
        preferences.setKeepCrypterParts(true);
        preferences.setExitAfterTransfers(false);
        preferences.setUploadPublicLinks(true);
        preferences.setUploadMetadata(false);
        preferences.setZoomPercent(90);
        preferences.setDownloadLimit(0);
        preferences.setUploadLimit(0);
        preferences.setRecoverUploads(false);
        preferences.setSlowUploadKiB(0);
        preferences.setRecoverDownloads(true);
        preferences.setDownloadIdleMinutes(59);
        preferences.setParallelDownloads(3);
        preferences.setParallelUploads(1);
        proxies.configure(QString{}, 0, 15, 300, true, true);
        if (!waitForIdle(proxies) || !preferences.importSettings(backup, &proxies) || !waitForIdle(proxies) ||
            preferences.temporaryFolder() != configuredFolder ||
            preferences.languageIndex() != 13 || preferences.zoomPercent() != priorZoom || preferences.parallelDownloads() != 2 || preferences.parallelUploads() != 4 ||
            preferences.uploadPublicLinks() || preferences.freezeUploads() || preferences.uploadPreviews() || !preferences.uploadMetadata() || !preferences.freezeDownloads() || preferences.keepCrypterParts() || !preferences.exitAfterTransfers() || !preferences.autoFolders() || !preferences.reloadFolders() || preferences.downloadLimit() != 3072 ||
            preferences.recoverDownloads() || preferences.downloadIdleMinutes() != 7 ||
            !preferences.recoverUploads() || preferences.slowUploadKiB() != 256 || *preferences.recoveryThreshold() != 256 * 1024 ||
            preferences.uploadLimit() != 512 || proxies.timeout() != 7 || proxies.cooldown() != 45 ||
            proxies.randomOrder() || !proxies.routeOptions().rotateAfterSuccess || proxies.requiredByDefault() || preferences.clipboardEnabled())
            return fail("Settings backup did not round-trip");
        QFile jsonBackup{backup.toLocalFile()};
        if (!jsonBackup.open(QIODevice::ReadOnly)) return fail("Cannot open proxy rotation backup");
        auto data = QJsonDocument::fromJson(jsonBackup.readAll()).object();
        jsonBackup.close();
        auto net = data.value("smartProxy").toObject();
        auto replaceSettings = [&]() {
            data["smartProxy"] = net;
            const auto buffer = QJsonDocument(data).toJson();
            if (!jsonBackup.open(QIODevice::WriteOnly) || jsonBackup.write(buffer) != buffer.size()) return false;
            jsonBackup.close();
            return true;
        };
        if (!net.value("testBlocked").isBool() || net.value("testBlocked").toBool() || proxies.testBlocked())
            return fail("Blocked proxies must be excluded by default");
        for (const int seconds : {0, 1, 15, 120, 121}) {
            net["timeout"] = seconds;
            const bool valid = seconds >= 1 && seconds <= 120;
            if (!replaceSettings() || preferences.importSettings(backup, &proxies) != valid ||
                !waitForIdle(proxies) || (valid && proxies.timeout() != seconds))
                return fail("SmartProxy timeout import range");
        }
        net["timeout"] = 7;
        net["testBlocked"] = "yes";
        if (!replaceSettings() || preferences.importSettings(backup, &proxies))
            return fail("Invalid blocked proxy setting accepted");
        net["testBlocked"] = true;
        if (net.value("testConcurrency").toInt() != proxies.testConcurrency())
            return fail("Proxy test concurrency missing from settings export");
        net["testConcurrency"] = 101;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies))
            return fail("Invalid proxy test concurrency accepted");
        net["testConcurrency"] = 7;
        if (!replaceSettings() || !preferences.importSettings(backup, &proxies) || !waitForIdle(proxies) ||
            proxies.testConcurrency() != 7) return fail("Proxy test concurrency did not import");
        if (!proxies.testBlocked()) return fail("Blocked proxy setting lost on import");
        net.remove("testBlocked");
        net.remove("testConcurrency");
        if (!replaceSettings() || !preferences.importSettings(backup, &proxies) || !waitForIdle(proxies) ||
            proxies.testConcurrency() != 7) return fail("Legacy settings reset proxy test concurrency");
        if (!proxies.testBlocked() || !proxies.setTestBlocked(false)) return fail("Legacy backup changed test filter");
        auto desktop = data.value("desktop").toObject();
        desktop["autoMerge"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.autoMerge())
            return fail("Invalid automatic merge setting changed the profile");
        desktop.remove("autoMerge");
        desktop["deleteJoinedParts"] = 1;
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.deleteJoinedParts())
            return fail("Invalid cleanup option changed the profile");
        desktop.remove("deleteJoinedParts");
        desktop["recoverDownloads"] = true;
        for (const int minutes : {0, 61}) {
            desktop["downloadIdleMinutes"] = minutes;
            data["desktop"] = desktop;
            if (!replaceSettings() || preferences.importSettings(backup, &proxies) ||
                preferences.recoverDownloads() || preferences.downloadIdleMinutes() != 7)
                return fail("Invalid idle timeout changed live settings");
        }
        desktop.remove("downloadIdleMinutes");
        desktop["recoverDownloads"] = "true";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies))
            return fail("Invalid recovery toggle was accepted");
        desktop.remove("recoverDownloads");
        for (auto key : {"globalDownloadSlots", "globalUploadSlots", "uploadSlots", "downloadSlots",
                         "proxySlotLimit", "autoProxySlots"})
            if (desktop.contains(QString::fromLatin1(key))) return fail("Obsolete slot setting exported");
        if (desktop.value("mailProvider").toString() != "mail.tm" ||
            preferences.mailProviderNames() != QStringList{"Mail.tm"}) return fail("Wrong email provider in backup");
        preferences.setMailProviderIndex(-1);
        preferences.setMailProviderIndex(1);
        desktop["mailProvider"] = "https://invalid.example/";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.mailProviderId() != "mail.tm")
            return fail("Unrecognized mail provider accepted from backup");
        desktop.remove("mailProvider");
        desktop["recoverUploads"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.recoverUploads())
            return fail("Invalid recovery toggle changed live preferences");
        desktop.remove("recoverUploads");
        desktop["slowUploadKiB"] = -1;
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.slowUploadKiB() != 256)
            return fail("Negative recovery threshold changed live preferences");
        desktop.remove("slowUploadKiB");
        desktop["autoFolders"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.autoFolders())
            return fail("Invalid automatic folder setting changed live preferences");
        desktop.remove("autoFolders");
        desktop["reloadFolders"] = 1;
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.reloadFolders())
            return fail("Invalid folder refresh setting changed live preferences");
        desktop.remove("reloadFolders");
        desktop["freezeDownloads"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.freezeDownloads())
            return fail("Invalid freeze setting changed live preferences");
        desktop.remove("freezeDownloads");
        desktop["keepCrypterParts"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.keepCrypterParts())
            return fail("Invalid partial file setting changed live preferences");
        desktop.remove("keepCrypterParts");
        desktop["exitAfterTransfers"] = "true";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.exitAfterTransfers())
            return fail("Invalid automatic exit preference changed the settings");
        desktop.remove("exitAfterTransfers");
        desktop["copyNotifications"] = "true";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.copyNotifications())
            return fail("Invalid notification setting changed live preferences");
        desktop.remove("copyNotifications");
        desktop.remove("transferNotifications");
        desktop["uploadMetadata"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !preferences.uploadMetadata())
            return fail("Invalid metadata setting changed live preferences");
        desktop.remove("uploadMetadata");
        desktop["uploadPreviews"] = "yes";
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.uploadPreviews())
            return fail("Invalid preview setting changed live preferences");
        desktop["temporaryFolder"] = "../relative";
        desktop.remove("uploadPreviews");
        data["desktop"] = desktop;
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || preferences.temporaryFolder() != configuredFolder)
            return fail("Invalid temporary folder changed live preferences");
        desktop.remove("temporaryFolder");
        desktop.remove("watchPath");
        QTemporaryDir legacyInbox;
        if (!legacyInbox.isValid() || !preferences.setWatchFolder(QUrl::fromLocalFile(legacyInbox.path())))
            return fail("Cannot configure the legacy import watcher");
        preferences.setWatchEnabled(true);
        data["desktop"] = desktop;
        net["rotateAfterSuccess"] = "yes";
        if (!replaceSettings() || preferences.importSettings(backup, &proxies) || !proxies.rotateAfterSuccess() || !preferences.watchEnabled())
            return fail("Invalid proxy rotation settings replaced a valid profile");
        net.remove("rotateAfterSuccess");
        if (!replaceSettings() || !preferences.importSettings(backup, &proxies) || !waitForIdle(proxies) ||
            preferences.watchEnabled() || preferences.watchUrl() != QUrl::fromLocalFile(legacyInbox.path()) ||
            !preferences.copyNotifications() || !preferences.transferNotifications() ||
            !preferences.temporaryFolder().isEmpty() || proxies.rotateAfterSuccess() || preferences.uploadMetadata() || !preferences.uploadPreviews() || preferences.freezeDownloads() || !preferences.keepCrypterParts() || preferences.exitAfterTransfers() || preferences.autoFolders() || preferences.reloadFolders() ||
            preferences.recoverDownloads() || preferences.downloadIdleMinutes() != 7 ||
            preferences.recoverUploads() || preferences.slowUploadKiB() || *preferences.recoveryThreshold())
            return fail("Incorrect legacy settings defaults for rotation, metadata or thumbnails");
        QFile broken{backup.toLocalFile()};
        if (!broken.open(QIODevice::WriteOnly) || broken.write("{\"format\":\"MegaBasterd2\",\"version\":2}") < 0)
            return fail("Could not write an unsupported settings fixture");
        broken.close();
        if (preferences.importSettings(backup, &proxies) || preferences.zoomPercent() != priorZoom ||
            proxies.cooldown() != 45 || proxies.busy()) return fail("Unsupported settings changed live preferences");
        auto* generalDefaults = window->findChild<QObject*>("restoreGeneralDefaults");
        auto* smartDefaults = window->findChild<QObject*>("restoreProxyDefaults");
        auto* resetPrompt = window->findChild<QObject*>("restoreDialog");
        auto* confirmDefaults = window->findChild<QObject*>("confirmRestoreDefaults");
        auto* advanced = window->findChild<QObject*>("advancedProxyOptions");
        auto* resetAdvanced = window->findChild<QObject*>("resetAdvancedProxyOptions");
        auto* timeoutField = window->findChild<QObject*>("proxyTimeout");
        const auto oldTimeout = proxies.timeout();
        if (!advanced || !resetAdvanced || !timeoutField || !QMetaObject::invokeMethod(advanced, "open"))
            return fail("Advanced SmartProxy reset unavailable");
        QEventLoop layoutLoop;
        QTimer::singleShot(300, &layoutLoop, &QEventLoop::quit);
        layoutLoop.exec();
        auto* cancelButton = window->findChild<QQuickItem*>("cancelAdvancedProxyOptions");
        auto* saveButton = window->findChild<QQuickItem*>("saveProxyOptions");
        auto* resetButton = qobject_cast<QQuickItem*>(resetAdvanced);
        if (!resetButton || !cancelButton || !saveButton || window->findChild<QObject*>("exportPassedProxies") ||
            !window->findChild<QObject*>("exportWorking"))
            return fail("Missing advanced controls or redundant passing-proxy export");
        const auto resetPos = resetButton->mapToScene({});
        const auto cancelPos = cancelButton->mapToScene({});
        const auto savePos = saveButton->mapToScene({});
        const auto* panel = advanced->property("contentItem").value<QQuickItem*>();
        if (!panel) return fail("Missing SmartProxy dialog content");
        const auto center = panel->mapToScene({panel->width() / 2, 0}).x();
        const bool stacked = cancelPos.y() > resetPos.y() + resetButton->height() / 2;
        if (qAbs(cancelButton->width() - saveButton->width()) > 1 ||
            (!stacked && qAbs(cancelPos.x() - resetPos.x() - resetButton->width() -
                              (savePos.x() - cancelPos.x() - cancelButton->width())) > 2) ||
            qAbs((savePos.x() + saveButton->width() + (stacked ? cancelPos.x() : resetPos.x())) / 2 - center) > 2 ||
            (stacked && qAbs(resetPos.x() + resetButton->width() / 2 - center) > 2)) {
            qWarning() << "Dialog center" << center << "actions" << resetPos << resetButton->width()
                       << cancelPos << cancelButton->width() << savePos << saveButton->width();
            return fail("Advanced SmartProxy actions are not centered");
        }
        for (const int seconds : {0, 1, 15, 120, 121}) {
            timeoutField->setProperty("text", QString::number(seconds));
            if (timeoutField->property("acceptableInput").toBool() != (seconds >= 1 && seconds <= 120))
                return fail("Advanced SmartProxy timeout validator mismatch");
        }
        if (!QMetaObject::invokeMethod(resetAdvanced, "clicked") || timeoutField->property("text").toString() != "15" ||
            advanced->property("retryMinutes").toInt() != 60 ||
            !QMetaObject::invokeMethod(advanced, "close") || proxies.timeout() != oldTimeout)
            return fail("Advanced SmartProxy defaults must stay pending until Save");
        const auto beforeReset = proxies.sources();
        preferences.setDirectRecheckMinutes(123);
        preferences.setUploadPublicLinks(false);
        if (!generalDefaults || !smartDefaults || !resetPrompt || !confirmDefaults ||
            !QMetaObject::invokeMethod(generalDefaults, "clicked") ||
            !QMetaObject::invokeMethod(resetPrompt, "reject") || preferences.directRecheckMinutes() != 123 ||
            !QMetaObject::invokeMethod(smartDefaults, "clicked") || !resetPrompt->property("proxyOnly").toBool() ||
            !QMetaObject::invokeMethod(confirmDefaults, "clicked") || !waitForIdle(proxies) ||
            preferences.uploadPublicLinks() ||
            preferences.directRecheckMinutes() != 60 ||
            !proxies.directFirst() || proxies.timeout() != 15 || proxies.cooldown() != 300 || proxies.requiredByDefault() ||
            !proxies.randomOrder() || proxies.sources() != beforeReset)
            return fail("SmartProxy reset changed unrelated preferences or cancellation failed");
        if (!QMetaObject::invokeMethod(generalDefaults, "clicked") || resetPrompt->property("proxyOnly").toBool() ||
            !QMetaObject::invokeMethod(confirmDefaults, "clicked") ||
            !preferences.recoverDownloads() || preferences.downloadIdleMinutes() != 10 ||
            !preferences.autoMerge() || !preferences.deleteJoinedParts() ||
            preferences.downloadLimit() || preferences.uploadLimit() || !preferences.uploadPublicLinks() ||
            preferences.parallelDownloads() != 3 || preferences.parallelUploads() != 3 ||
            preferences.freezeDownloads() || preferences.freezeUploads() || preferences.zoomPercent() != 100 ||
            proxies.sources() != beforeReset)
            return fail("General defaults changed SmartProxy or failed to restore values");
        std::cout << "Verified separate General and SmartProxy reset actions and cancellation\n";
        QFile list{directory.filePath(QStringLiteral("authorized-proxies.txt"))};
        proxies.configure(QStringLiteral("socks5://proxy.example.test:1080"), 0, 7, 45, false, false, true);
        if (!waitForIdle(proxies) || proxies.rowCount() != 1 ||
            proxies.routingAvailable() != proxies.routingSupported() ||
            proxies.data(proxies.index(0), proxies.roleNames().key("proxyAddress")).toString()
                != QStringLiteral("socks5h://proxy.example.test:1080"))
            return fail("SOCKS5 was not converted to a routable remote DNS proxy");
        proxies.remove(0);
        if (!waitForIdle(proxies) || proxies.rowCount()) return fail("Could not remove normalized SOCKS5 proxy");
        {
            QTcpServer local;
            if (!local.listen(QHostAddress::LocalHost)) return fail("Cannot start local test proxy");
            bool connected = false;
            QObject::connect(&local, &QTcpServer::newConnection, &local, [&] {
                auto* socket = local.nextPendingConnection();
                QObject::connect(socket, &QTcpSocket::readyRead, &local, [&, socket] {
                    if (!socket->canReadLine()) return;
                    connected = socket->readLine().startsWith("CONNECT mega.nz:443 ");
                    socket->write("HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n");
                    socket->disconnectFromHost();
                });
            });
            proxies.configure(QStringLiteral("http://127.0.0.1:%1").arg(local.serverPort()), 0, 3, 45, false, false);
            if (!waitForIdle(proxies) || proxies.rowCount() != 1) return fail("Local test proxy missing");
            auto* warning = window->findChild<QObject*>("proxyAccountWarning");
            auto* proceed = window->findChild<QObject*>("proxyHttpsOnly");
            if (!proxies.setBlockFailedTests(false)) return fail("Cannot select temporary test blocks");
            proxies.testList(2, &accountBook, {});
            if (!warning || !proceed || proxies.testing() || !warning->property("visible").toBool() ||
                !QMetaObject::invokeMethod(proceed, "clicked")) return fail("Missing no-account SmartProxy warning");
            if (!proxies.testing() || proxies.canEdit() || !proxies.testSummary().contains("HTTPS") ||
                !proxies.testSummary().contains("MegaDoctor")) return fail("Missing HTTPS-only fallback or catalog lock");
            auto* title = tab->property("contentItem").value<QQuickItem*>();
            if (!title || title->property("color").value<QColor>() != QColor("#ffda52"))
                return fail("SmartProxy tab did not highlight during test");
            proxies.cancelTest();
            auto* runTest = window->findChild<QObject*>("testProxyList");
            auto* progress = window->findChild<QQuickItem*>("proxyTestInProgress");
            if (!progress || progress->property("color").value<QColor>() != QColor("#ffda52") ||
                progress->property("horizontalAlignment").toInt() != Qt::AlignHCenter)
                return fail("Missing centered yellow SmartProxy progress label");
            if (!runTest || !proxies.cancellingTest() || runTest->property("enabled").toBool() ||
                runTest->property("text").toString() != QCoreApplication::translate("ProxyPage", "Cancelling…"))
                return fail("SmartProxy cancellation status or button lock missing");
            if (!waitForIdle(proxies) || title->property("color").value<QColor>() == QColor("#ffda52") || proxies.cancellingTest() || runTest->property("text") != QCoreApplication::translate("AutomationPage", "Test") ||
                !proxies.canEdit() || proxies.blockedCount())
                return fail("Cancelled probe affected ranking");
            proxies.testList(2);
            if (!waitForIdle(proxies) || !connected || proxies.testPassed() || proxies.verifiedCount() ||
                !proxies.data(proxies.index(0), proxies.roleNames().key("testResult")).toString().contains("407"))
                return fail("A TCP connection alone passed the MEGA proxy test");
            const auto idx = proxies.index(0);
            const auto role = [&](const char* name) { return proxies.roleNames().key(name); };
            auto* unlock = window->findChild<QObject*>("unblockAllProxies");
            if (!unlock || !unlock->property("enabled").toBool() || !unlock->property("text").toString().endsWith("(1)") ||
                idx.data(role("permanentBlock")).toBool()) return fail("Timed block counter incorrect");
            if (proxies.blockedCount() != 1 || idx.data(role("routeRank")).toInt() != 2 ||
                idx.data(role("blockedUntil")).toLongLong() <= QDateTime::currentMSecsSinceEpoch())
                return fail("HTTP 407 did not enter the failed route group");
            connected = false;
            proxies.testList(2);
            if (proxies.testing() || connected || !idx.data(role("testResult")).toString().startsWith("✗"))
                return fail("Blocked proxy occupied a normal test worker");
            if (!proxies.setTestBlocked(true)) return fail("Cannot enable blocked proxy tests");
            proxies.testList(2);
            if (!waitForIdle(proxies) || !connected || !idx.data(role("routeHealth")).toString().contains("∞") ||
                proxies.coolingUntil() != mb2::smartproxy::RoutePolicy::TimePoint::max())
                return fail("Repeated independent HTTP 407 did not suspend the proxy");
            if (!proxies.setTestBlocked(false)) return fail("Cannot disable blocked proxy tests");
            proxies.testList(2);
            if (proxies.testing()) return fail("Suspended proxy entered automatic testing");
            {
                const auto snapshot = proxies.beginRoutedDownload();
                if (!snapshot) return fail("Suspended catalog missing");
                auto copy = *snapshot;
                proxies.endRoutedDownload();
                mb2::smartproxy::ProxyCatalog store(database.parent_path() / "suspension.sqlite");
                store.saveRanking(copy);
                copy.front().statistics = std::make_shared<mb2::smartproxy::RouteStatistics>();
                store.restoreRanking(copy);
                const auto restoredRoute = copy.front().statistics->sample();
                if (!restoredRoute.suspended() || restoredRoute.quotaBlocked)
                    return fail("Authentication suspension lost or mistaken for quota after restart");
            }
            proxies.resetRanking();
            if (proxies.blockedCount() || !proxies.testSummary().isEmpty())
                return fail("Ranking reset left the authentication hold active");
            local.close();
            proxies.testList(2);
            if (!waitForIdle(proxies) || proxies.blockedCount() != 1 ||
                !idx.data(role("testResult")).toString().contains("TCP") ||
                idx.data(role("blockedUntil")).toLongLong() < QDateTime::currentMSecsSinceEpoch() + 40000)
                return fail("Refused connection did not trigger the full proxy cooldown");
            auto* confirmation = window->findChild<QObject*>("confirmClearProxies");
            if (!confirmation || !QMetaObject::invokeMethod(unlock, "clicked") ||
                !confirmation->property("visible").toBool() || !confirmation->property("unlocking").toBool() ||
                proxies.totalBlocked() != 1 || !QMetaObject::invokeMethod(confirmation, "reject") ||
                proxies.totalBlocked() != 1 || !QMetaObject::invokeMethod(unlock, "clicked") ||
                !QMetaObject::invokeMethod(confirmation, "accept") || proxies.blockedCount() || proxies.totalBlocked() ||
                unlock->property("enabled").toBool() || !unlock->property("text").toString().endsWith("(0)") ||
                proxies.verifiedCount() || !idx.data(role("testResult")).toString().startsWith("✗"))
                return fail("Unblock all did not clear the deadline and preserve the failed test");
            if (!proxies.setBlockFailedTests(true)) return fail("Cannot enable permanent block");
            proxies.testList(2);
            if (!waitForIdle(proxies) || !idx.data(role("permanentBlock")).toBool())
                return fail("Missing permanent block for row action");
            window->setProperty("page", 3);
            QCoreApplication::processEvents();
            gestureWindow->grabWindow();
            auto* rowTest = locate(locate, gestureWindow->contentItem(), "testOneProxy");
            auto* rowRemove = locate(locate, gestureWindow->contentItem(), "removeOneProxy");
            auto* rowUnlock = locate(locate, gestureWindow->contentItem(), "unblockProxy");
            if (!rowTest || !rowRemove || !rowUnlock) return fail("Missing SmartProxy row actions");
            for (auto* action : {rowTest, rowRemove, rowUnlock}) {
                auto* caption = action->property("contentItem").value<QQuickItem*>();
                if (!caption || caption->property("truncated").toBool() ||
                    action->property("symbol").toString().isEmpty() || action->width() != rowTest->width() ||
                    action->height() != rowTest->height() || action->y() != rowTest->y())
                    return fail("Misaligned or clipped SmartProxy row action");
            }
            if (qEnvironmentVariableIsSet("MB2_ROW_CAPTURE") || qEnvironmentVariableIsSet("MB2_ROW_TRANSLATION")) {
                const auto oldSize = gestureWindow->size();
                QTranslator rowLanguage;
                const auto rowLocale = qEnvironmentVariable("MB2_ROW_TRANSLATION");
                if (!rowLocale.isEmpty()) {
                    if (!rowLanguage.load(rowLocale) || !application.installTranslator(&rowLanguage))
                        return fail("Cannot load proxy row translation");
                    engine.retranslate();
                    proxies.retranslate();
                    if (!idx.data(role("testResult")).toString().contains(rowLanguage.translate("mb2::desktop::ProxyController", "Test failed")) ||
                        !idx.data(role("routeHealth")).toString().contains("Errores de proxy") ||
                        idx.data(role("credentialState")).toString() != "Sin autenticación")
                        return fail("SmartProxy model did not switch to Spanish");
                }
                if (qEnvironmentVariableIsSet("MB2_ROW_CAPTURE")) for (const int width : {1540, 1000}) {
                    gestureWindow->resize(width, 1080);
                    QCoreApplication::processEvents();
                    gestureWindow->grabWindow();
                    QCoreApplication::processEvents();
                    const auto image = gestureWindow->grabWindow();
                    const int y = qRound(rowTest->mapToScene(rowTest->boundingRect().center()).y());
                    if (!image.copy(0, y - 148, image.width(), 215).save(
                            qEnvironmentVariable("MB2_ROW_CAPTURE") + QString::number(width) + ".png"))
                        return fail("Could not save proxy action capture");
                    for (auto* action : {rowTest, rowRemove, rowUnlock}) {
                        auto* caption = action->property("contentItem").value<QQuickItem*>();
                        if (!caption || caption->property("truncated").toBool() ||
                            action->width() != rowTest->width() || action->height() != rowTest->height() ||
                            action->y() != rowTest->y())
                            return fail("Translated proxy actions are clipped or uneven");
                    }
                }
                if (!rowLocale.isEmpty()) {
                    application.removeTranslator(&rowLanguage);
                    engine.retranslate();
                    proxies.retranslate();
                }
                gestureWindow->resize(oldSize);
                QCoreApplication::processEvents();
                gestureWindow->grabWindow();
            }
            if (!QMetaObject::invokeMethod(rowTest, "click") || !warning->property("visible").toBool() ||
                warning->property("address") != idx.data(role("proxyAddress")) ||
                !QMetaObject::invokeMethod(proceed, "clicked") || !waitForIdle(proxies) ||
                !idx.data(role("permanentBlock")).toBool() || proxies.testConcurrency() != 2)
                return fail("Single proxy HTTPS fallback changed target, settings or failed block");
            auto* timeLabel = locate(locate, gestureWindow->contentItem(), "proxyLastChecked");
            const auto checkedAt = idx.data(role("lastCheckedMs")).toLongLong();
            const auto localTime = QDateTime::fromMSecsSinceEpoch(checkedAt).toString("dd/MM/yyyy HH:mm:ss");
            if (!timeLabel || !checkedAt || !timeLabel->property("text").toString().contains(localTime))
                return fail("Missing local check date and time in proxy row");
            if (!rowUnlock || rowUnlock->property("helpText").toString().isEmpty() ||
                !QMetaObject::invokeMethod(rowUnlock, "click") || proxies.totalBlocked() ||
                idx.data(role("lastCheckedMs")).toLongLong() != checkedAt || proxies.verifiedCount())
                return fail("Individual proxy unblock or timestamp preservation failed");
            proxies.remove(0);
            if (!waitForIdle(proxies) || proxies.rowCount() || proxies.testConcurrency() != 2)
                return fail("Proxy test settings lost");
        }
        const QByteArray proxyFixture{"HTTPS://Example.TEST:8080\nhttps://example.test:8080\n"};
        if (!list.open(QIODevice::WriteOnly) || list.write(proxyFixture) != proxyFixture.size()) {
            return fail("Could not write the synthetic proxy list");
        }
        list.close();
        proxies.importFile(QUrl::fromLocalFile(list.fileName()));
        const auto address = proxies.roleNames().key("proxyAddress", -1);
        if (!waitForIdle(proxies) || proxies.rowCount() != 1 ||
            proxies.data(proxies.index(0, 0), address).toString() != QStringLiteral("https://example.test:8080")) {
            return fail("The desktop did not import the canonical proxy endpoint");
        }
        if (proxies.routingSupported()) {
            if (!window->setProperty("batchProxyOverride", true) || !batchProxy->property("checked").toBool() ||
                !folderProxy->property("checked").toBool() || !window->setProperty("batchProxyOverride", false) ||
                batchProxy->property("checked").toBool() || folderProxy->property("checked").toBool())
                return fail("The folder and file proxy selections diverged");
            // Exercise the real editor, both directions, a catalog refresh and
            // the persisted route. A disabled switch is never a successful test.
            window->setProperty("page", 0);
            auto* dialog = window->findChild<QObject*>("downloadEditor");
            if (!dialog || !QMetaObject::invokeMethod(window, "openDownload") ||
                !QMetaObject::invokeMethod(dialog, "reject") ||
                !proxies.setRequiredByDefault(true) || !waitForIdle(proxies) ||
                !QMetaObject::invokeMethod(window, "openDownload") || !batchProxy->property("checked").toBool() ||
                !batchProxy->property("enabled").toBool() || !QMetaObject::invokeMethod(batchProxy, "click") ||
                batchProxy->property("checked").toBool() || folderProxy->property("checked").toBool() ||
                !proxies.requiredByDefault()) return fail("Cannot opt out of SmartProxy in a download draft");
            proxies.reload();
            if (!waitForIdle(proxies) || batchProxy->property("checked").toBool())
                return fail("Proxy reload overrode the active batch");
            {
                const auto db = database.parent_path() / "batch-proxy.sqlite3";
                mb2::desktop::TransferController batch{db};
                batch.setProxyController(proxies);
                batch.suspendAll(true);
                const auto linkText = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
                const auto batchTarget = [&](const QString& name) { return QUrl::fromLocalFile(directory.filePath(name)); };
                using FolderItem = mb2::desktop::TransferController::FolderItem;
                const mb2::desktop::LinkAccount accountRoute{31, QStringLiteral("signed@example.test")};
                QVector<FolderItem> folder;
                folder.emplaceBack(1, QStringLiteral("testFolder/a.bin"), 1, linkText.toUtf8());
                QVector<FolderItem> mixedRoutes;
                mixedRoutes.emplaceBack(0, QStringLiteral("signed.bin"), 0, linkText.toUtf8());
                mixedRoutes.emplaceBack(0, QStringLiteral("proxied.bin"), 0, QByteArrayLiteral("https://example.test/!abcdefghijklmnop!abcd1234"));
                if (!waitForIdle(batch) || !batch.enqueue(linkText, batchTarget("direct.bin"), batchProxy->property("checked").toBool()) ||
                    !batch.enqueueFolder(QUrl::fromLocalFile(directory.path()), folder, folderProxy->property("checked").toBool()) ||
                    !batch.enqueueFolder(QUrl::fromLocalFile(directory.path()), mixedRoutes,
                        proxies.requiredByDefault(), accountRoute) || !waitForIdle(batch) ||
                    batch.activeCount() || batch.queuedCount() != 4) return fail("Could not stage mixed route choices");
                const auto jobs = mb2::persistence::TransferStore{db}.downloads();
                for (const auto& job : jobs) {
                    if (job.state == mb2::persistence::QueueState::retiring) continue;
                    if (job.state != mb2::persistence::QueueState::ready ||
                        (job.destination.filename() == "proxied.bin") !=
                        (job.route == mb2::persistence::DownloadRoute::authorizedProxies))
                        return fail("An explicit batch override was lost before reaching the queue");
                }
                if (!mb2::desktop::AccountTest::directCheckpoint(batch, db))
                    return fail("Direct quota transition changed an unrelated route, wait or checkpoint");
                batch.cancelDownloads();
                if (!waitForIdle(batch)) return fail("Mixed route test cleanup failed");
            }
            if (!QMetaObject::invokeMethod(folderProxy, "click") || !batchProxy->property("checked").toBool() ||
                !QMetaObject::invokeMethod(batchProxy, "click") || !QMetaObject::invokeMethod(dialog, "reject") ||
                !batchProxy->property("checked").toBool() || !folderProxy->property("checked").toBool() ||
                !proxies.setRequiredByDefault(false) || !waitForIdle(proxies) || batchProxy->property("checked").toBool())
                return fail("Folder opt-in or reset to the next batch default failed");
            window->setProperty("page", 3);
            const auto used = proxies.beginRoutedDownload();
            if (!used || used->size() != 1 || !proxies.canEdit() || !proxies.canReload() ||
                !editLists->property("enabled").toBool() || !forceProxy->property("enabled").toBool() ||
                !direct->property("enabled").toBool() || !interval->property("enabled").toBool())
                return fail("An active download locked SmartProxy settings");
            const auto secondCatalog = proxies.beginRoutedDownload();
            if (proxies.busy() || proxies.rowCount() != 1 || used != secondCatalog || proxies.routedCount() != 2)
                return fail("Concurrent downloads did not share the immutable proxy catalog");
            const auto metrics = used->at(0).statistics;
            const auto oldOptions = proxies.routeOptions();
            if (!QMetaObject::invokeMethod(forceProxy, "click") || !proxies.requiredByDefault() ||
                !QMetaObject::invokeMethod(advancedButton, "clicked") || !saveProxies->property("enabled").toBool() ||
                !rotation->setProperty("checked", !oldOptions.rotateAfterSuccess) ||
                !QMetaObject::invokeMethod(saveProxies, "clicked") || proxies.canEdit() || proxies.canReload())
                return fail("SmartProxy settings did not serialize edits during downloads");
            proxies.removeAll(); // A second click during the save must not race the writer.
            if (!waitForIdle(proxies) || !proxies.requiredByDefault() ||
                proxies.routeOptions().rotateAfterSuccess == oldOptions.rotateAfterSuccess ||
                !proxies.setRequiredByDefault(false))
                return fail("SmartProxy edits were lost during concurrent downloads");
            proxies.refresh();
            if (!waitForIdle(proxies)) return fail("Refresh blocked by a running transfer");
            const auto refreshed = proxies.beginRoutedDownload();
            if (!refreshed || refreshed == used || refreshed->size() != 1 ||
                refreshed->front().statistics != metrics || proxies.routedCount() != 3)
                return fail("Replacement catalog lost shared health or changed an active download");
            proxies.endRoutedDownload();
            using Outcome = mb2::smartproxy::RouteOutcome;
            const auto report = [&](auto outcome) {
                metrics->begin();
                metrics->end(outcome, std::chrono::milliseconds{123}, mb2::smartproxy::RoutePolicy::Clock::now(),
                             std::chrono::seconds{proxies.cooldown()});
            };
            report(Outcome::completed);
            report(Outcome::originQuotaExceeded);
            report(Outcome::originRateLimited);
            proxies.endRoutedDownload();
            if (!proxies.canEdit() || proxies.verifiedCount() != 1 || metrics->sample().serviceErrors != 2 ||
                metrics->sample().proxyErrors) return fail("Service limits corrupted route health");
            const auto health = [&] {
                return proxies.data(proxies.index(0), proxies.roleNames().key("routeHealth")).toString();
            };
            if (!health().contains("HTTP 429") || !health().contains("HTTP 509") || health().contains("HTTP 407"))
                return fail("Proxy details lost the individual service results");
            const auto exported = QUrl::fromLocalFile(directory.filePath(QStringLiteral("working.txt")));
            proxies.exportWorking(exported);
            if (!waitForIdle(proxies)) return fail("Proxy export did not finish");
            QFile savedList(exported.toLocalFile());
            if (!savedList.open(QIODevice::ReadOnly) || savedList.readAll() != "https://example.test:8080\n")
                return fail("Proxy export did not contain exactly the working endpoint");
            savedList.close();
            proxies.endRoutedDownload();
            mb2::desktop::TransferController waiting{database.parent_path() / "relay-delay.sqlite3"};
            if (!waitForIdle(waiting) || !mb2::desktop::AccountTest::proxyCooldown(waiting, proxies) ||
                !waitForIdle(waiting)) return fail("Proxy cooldown lost the queued download or blocked a direct job");
            if (!proxies.beginRoutedDownload()) return fail("No route after cooldown");
            report(Outcome::proxyAuthenticationRejected);
            proxies.endRoutedDownload();
            if (!proxies.canEdit() || proxies.verifiedCount() || metrics->sample().proxyErrors != 2 || !health().contains("HTTP 407"))
                return fail("The final reservation or failed proxy remained active");
            const auto rejectedFile = directory.filePath(QStringLiteral("empty-list.txt"));
            proxies.exportWorking(QUrl::fromLocalFile(rejectedFile));
            if (QFileInfo::exists(rejectedFile) || proxies.busy())
                return fail("Unverified proxies were exported");
            if (proxies.displayList()->index(0, 0).data(proxies.roleNames().key("routeRank")).toInt() != 2)
                return fail("Unavailable proxy did not show an error");
            auto* clear = window->findChild<QObject*>("removeAllProxies");
            auto* prompt = window->findChild<QObject*>("confirmClearProxies");
            if (!clear || !prompt || !QMetaObject::invokeMethod(clear, "clicked") ||
                !QMetaObject::invokeMethod(prompt, "reject") || proxies.rowCount() != 1 ||
                !QMetaObject::invokeMethod(clear, "clicked") || !QMetaObject::invokeMethod(prompt, "accept") ||
                !waitForIdle(proxies) || proxies.rowCount() || proxies.routingAvailable())
                return fail("Clear proxy list did not honor cancellation and confirmation");
            proxies.reload();
            if (!waitForIdle(proxies) || proxies.rowCount()) return fail("Cleared proxy returned after reload");
            proxies.configure(QStringLiteral("http://a.example.test:8080\nhttp://b.example.test:8080\nhttp://c.example.test:8080"), 0, 7, 45, false, false, true);
            if (!waitForIdle(proxies) || proxies.rowCount() != 3) return fail("Mixed route catalog missing");
            const auto group = proxies.beginRoutedDownload();
            if (!group || group->size() != 3) return fail("Could not test mixed routes");
            for (const int which : {0, 2}) {
                const auto stats = group->at(which).statistics;
                stats->begin();
                stats->end(which == 0 ? Outcome::proxyConnectionFailed : Outcome::completed,
                           std::chrono::milliseconds{45}, mb2::smartproxy::RoutePolicy::Clock::now(), std::chrono::seconds{45});
            }
            proxies.endRoutedDownload();
            auto* display = proxies.displayList();
            const auto rank = proxies.roleNames().key("routeRank");
            const auto deadline = proxies.roleNames().key("blockedUntil");
            auto best = display->index(0, 0).data(address);
            if (best != proxies.index(2).data(address) || display->index(0, 0).data(rank).toInt() != 0 ||
                display->index(1, 0).data(rank).toInt() != 1 || display->index(2, 0).data(rank).toInt() != 2 ||
                display->index(2, 0).data(deadline).toLongLong() <= QDateTime::currentMSecsSinceEpoch())
                return fail("Working proxies, untried routes and cooldowns not shown in order");
            const auto score = proxies.roleNames().key("routeScore");
            if (display->index(0, 0).data(score).toInt() != 61 || display->index(1, 0).data(score).toInt())
                return fail("Proxy score did not match a first successful request");
            const auto refresh = proxies.beginRoutedDownload();
            const auto quick = refresh->at(1).statistics;
            quick->begin();
            quick->end(Outcome::completed, std::chrono::milliseconds{100}, mb2::smartproxy::RoutePolicy::Clock::now(),
                       std::chrono::seconds{45}, 1024 * 1024);
            proxies.endRoutedDownload();
            best = display->index(0, 0).data(address);
            if (best != proxies.index(1).data(address) || display->index(0, 0).data(score).toInt() <= 61)
                return fail("Proxy list did not reorder after a faster range");
            const auto beforeRemoval = proxies.beginRoutedDownload();
            auto* reset = window->findChild<QObject*>("resetProxyRanking");
            quick->begin();
            if (!reset || !QMetaObject::invokeMethod(reset, "clicked") || !prompt->property("rankingOnly").toBool() ||
                !QMetaObject::invokeMethod(prompt, "reject") || proxies.verifiedCount() != 2 ||
                !QMetaObject::invokeMethod(reset, "clicked") || !QMetaObject::invokeMethod(prompt, "accept") ||
                proxies.rowCount() != 3 || proxies.verifiedCount() || quick->sample().active != 1 ||
                quick->sample().success || quick->sample().bytesPerSecond || proxies.routedCount() != 1 ||
                display->index(2, 0).data(deadline).toLongLong() <= QDateTime::currentMSecsSinceEpoch())
                return fail("Ranking reset ignored confirmation or changed a live route or cooldown");
            quick->end(Outcome::completed, std::chrono::milliseconds{100}, mb2::smartproxy::RoutePolicy::Clock::now(),
                       std::chrono::seconds{45}, 1024 * 1024);
            proxies.endRoutedDownload();
            if (proxies.verifiedCount() != 1 || display->index(0, 0).data(address) != best ||
                !proxies.beginRoutedDownload()) return fail("Ranking could not learn after reset");
            proxies.removeDisplayed(0);
            if (!waitForIdle(proxies) || proxies.rowCount() != 2 || proxies.index(0).data(address) == best ||
                proxies.index(1).data(address) == best) return fail("Sorted removal deleted a different route");
            proxies.removeAll();
            if (!waitForIdle(proxies) || proxies.rowCount() || !beforeRemoval || beforeRemoval->size() != 3 ||
                proxies.beginRoutedDownload() || proxies.routedCount() != 1)
                return fail("Clearing the list changed an active catalog or allowed a new route");
            proxies.endRoutedDownload();
            proxies.importFile(QUrl::fromLocalFile(list.fileName()));
            if (!waitForIdle(proxies) || proxies.rowCount() != 1) return fail("Reimport after clear failed");
            const auto finalCatalog = proxies.beginRoutedDownload();
            if (!finalCatalog || proxies.verifiedCount()) return fail("Reimport inherited deleted history");
            const auto firstMetric = finalCatalog->front().statistics;
            firstMetric->begin();
            firstMetric->end(Outcome::completed, std::chrono::milliseconds{500}, mb2::smartproxy::RoutePolicy::Clock::now(),
                             std::chrono::seconds{45}, 1024 * 1024);
            proxies.endRoutedDownload();
        }
        QCoreApplication::processEvents();
        window->setProperty("page", 5);
        if (!mb2::desktop::FolderTest::cacheRoundTrip()) return fail("Folder cache validation failed");
        publicFolder.open(QStringLiteral("https://example.test/folder/synthetic"));
        if (publicFolder.busy() || publicFolder.opened() || publicFolder.message().isEmpty())
            return fail("The folder selector did not reject an invalid link");
        auto* closeSelection = window->findChild<QObject*>(QStringLiteral("closeSelection"));
        if (!closeSelection || !QMetaObject::invokeMethod(closeSelection, "clicked") ||
            window->property("page").toInt() != 0) return fail("The folder selector did not return to transfers");
        window->setProperty("page", 5);
        if (!mb2::desktop::FolderTest::populate(publicFolder)) return fail("Tree naming or paging failed");
        publicFolder.toggleExpanded(1);
        publicFolder.setSelected(2, false);
        const auto check = publicFolder.roleNames().key("selection");
        if (publicFolder.rowCount() != 7 || publicFolder.selectedCount() != 5 ||
            publicFolder.data(publicFolder.index(0), check).toInt() != Qt::PartiallyChecked ||
            publicFolder.data(publicFolder.index(1), check).toInt() != Qt::PartiallyChecked)
            return fail("Child selection did not propagate");
        publicFolder.keepSelected();
        publicFolder.toggleExpanded(1);
        publicFolder.setSelected(0, false);
        publicFolder.setSelected(0, true);
        publicFolder.toggleExpanded(1);
        if (publicFolder.fileCount() != 5 || publicFolder.selectedCount() != 5 || publicFolder.rowCount() != 6)
            return fail("A parent checkbox restored a trimmed item");
        publicFolder.keepOnly(1);
        if (publicFolder.selectedCount() != 1 || publicFolder.rowCount() != 3)
            return fail("Repeated tree pruning lost the remaining file");
        publicFolder.restoreTree();
        publicFolder.toggleExpanded(1);
        publicFolder.setSelected(0, false);
        publicFolder.setSelected(1, true);
        if (publicFolder.selectedCount() != 2 || publicFolder.rowCount() != 5)
            return fail("Selection of a collapsed branch failed");
        QCoreApplication::processEvents();
        const auto folderDb = database.parent_path() / "batch.sqlite3";
        bool storedFolderLinks = false;
        {
            mb2::desktop::TransferController batch{folderDb};
            batch.suspendAll(true);
            publicFolder.setTransferController(batch);
            if (!waitForIdle(batch) || !publicFolder.queue(QUrl::fromLocalFile(directory.path()), false) ||
                batch.queuedCount() != 2 || publicFolder.opened() || !waitForIdle(batch))
                return fail("A selected branch did not produce two independent queued downloads");
            // Session-only downloads have a live target but no durable destination.
            // Retiring rows are cleanup markers and must not be replayed as jobs.
            const auto directoryRole = batch.roleNames().key("downloadDirectory");
            for (int row = 0; row < 2; ++row) {
                const auto folder = batch.data(batch.index(row), directoryRole).toString();
                if (QDir(folder).dirName() != QStringLiteral("Fotografías"))
                    return fail("The folder path in the live queue is wrong");
            }
            auto jobs = mb2::persistence::TransferStore{folderDb}.downloads();
            std::erase_if(jobs, [](const auto& job) { return job.state == mb2::persistence::QueueState::retiring; });
            if (!jobs.empty()) {
                if (jobs.size() != 2) return fail("Only part of the batch reached the vault");
                storedFolderLinks = true;
                for (const auto& job : jobs) {
                    if (job.destination.parent_path().filename() != std::filesystem::path{u"Fotografías"})
                        return fail("Folder hierarchy was not preserved");
                    std::filesystem::create_directories(job.destination.parent_path());
                    QFile collision{QString::fromStdU16String(job.destination.u16string())};
                    if (!collision.open(QIODevice::WriteOnly) || collision.write("fixture") != 7)
                        return fail("Could not create nested collision");
                }
            } else {
                batch.cancel(0);
                batch.cancel(1);
                if (!waitForIdle(batch)) return fail("Batch cancellation failed");
            }
        }
        {
            mb2::desktop::TransferController restored{folderDb};
            // Session-only downloads keep their history but have no saved link to retry.
            if (!waitForIdle(restored) || restored.history()->rowCount() != 2 || restored.queuedCount() != 0)
                return fail("Batch results missing after reopening");
            if (restored.rowCount() != (storedFolderLinks ? 2 : 0))
                return fail("Restored retry rows did not match persisted folder links");
            for (int i = 0; i < restored.rowCount(); ++i)
                if (!restored.data(restored.index(i), restored.roleNames().key("canCopyOriginal")).toBool() ||
                    !restored.data(restored.index(i), restored.roleNames().key("canRetry")).toBool())
                    return fail("Stored folder selection lost its retry target on restart");
            if (storedFolderLinks && QGuiApplication::platformName() == QStringLiteral("offscreen")) {
                restored.copyOriginal(0);
                if (!waitForIdle(restored) || QGuiApplication::clipboard()->text() !=
                    QStringLiteral("https://mega.nz/folder/AAAAAAAA#AAAAAAAAAAAAAAAAAAAAAA"))
                    return fail("Copied internal token instead of original folder link");
            }
            restored.suspendAll(true);
            restored.dismissFinished();
            if (!waitForIdle(restored) || restored.rowCount() || restored.history()->rowCount() != 2)
                return fail("Clearing results unexpectedly removed history");
        }
        {
            mb2::desktop::TransferController cleared{folderDb};
            if (!waitForIdle(cleared) || cleared.rowCount() || cleared.history()->rowCount() != 2)
                return fail("Cleared results came back");
        }
        publicFolder.setTransferController(controller);
        if (!warnings.isEmpty()) {
            for (const auto& warning : warnings) std::cerr << warning.toString().toStdString() << '\n';
            return fail("The desktop reported Qt Quick runtime warnings");
        }
        const auto capturePath = qEnvironmentVariable("MB2_DESKTOP_CAPTURE_DIR");
        if (!capturePath.isEmpty()) {
            auto* const quickWindow = qobject_cast<QQuickWindow*>(window);
            if (!quickWindow) {
                return fail("The desktop window could not be captured");
            }
            const QDir output{capturePath};
            linkField->setProperty("text", QString{});
            window->setProperty("page", 0);
            preferences.setAppearance(1);
            QCoreApplication::processEvents();
            if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("transfers-dark.png")))) {
                return fail("Could not capture the dark transfer screen");
            }
            preferences.setAppearance(2);
            preferences.setZoomPercent(130);
            window->setProperty("page", 4);
            QCoreApplication::processEvents();
            if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("settings-light-130.png")))) {
                return fail("Could not capture the settings screen at 130% zoom");
            }
            if (!QMetaObject::invokeMethod(aboutButton, "clicked")) {
                return fail("Could not open the About dialog for capture");
            }
            QCoreApplication::processEvents();
            if (!quickWindow->grabWindow().save(output.filePath(QStringLiteral("about-light-130.png")))) {
                return fail("Could not capture the About dialog at 130% zoom");
            }
        }
        // Change these again after the reset so reopening also exercises persistence.
        preferences.setDownloadLimit(3072);
        preferences.setUploadLimit(512);
        preferences.setWindowMaximized(true);
        preferences.setTrayEnabled(false);
        preferences.setAppearance(2);
        preferences.setZoomPercent(120);
        {
            auto* host = qobject_cast<QQuickWindow*>(window);
            if (!host) return fail("Missing window for the close check");
            mb2::desktop::DesktopTray tray{host};
            mb2::desktop::AccountTest::setExample(account, true, 1);
            mb2::desktop::AccountTest::stage(account);
            QCoreApplication::processEvents();
            if (host->close() || !window->property("confirmingExit").toBool() ||
                window->property("closingAfterWork").toBool()) return fail("Closing with uploads bypassed confirmation");
            if (host->close() || !window->property("confirmingExit").toBool())
                return fail("A second close bypassed confirmation");
            auto* confirm = window->findChild<QObject*>("confirmExit");
            if (!confirm || !QMetaObject::invokeMethod(confirm, "clicked")) return fail("Cannot confirm exit");
            QElapsedTimer timer;
            timer.start();
            while (host->isVisible() && timer.elapsed() < 2000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
            if (host->isVisible() || !window->property("closingAfterWork").toBool() ||
                !waitForIdle(controller) || !warnings.isEmpty()) {
                for (const auto& warning : warnings) std::cerr << warning.toString().toStdString() << '\n';
                return fail("Confirmed shutdown did not finish cleanly");
            }
        }
    }
    const mb2::desktop::DesktopPreferences reopenedPreferences{settingsFile};
    if (reopenedPreferences.downloadLimit() != 3072 || reopenedPreferences.uploadLimit() != 512 ||
        !reopenedPreferences.windowMaximized() || reopenedPreferences.zoomPercent() != 120 || reopenedPreferences.appearance() != 2 || reopenedPreferences.trayEnabled()) {
        return fail("Zoom, appearance, or tray settings did not survive reopening");
    }
    if (!file.open(QIODevice::ReadOnly) || file.readAll() != "fixture") {
        return fail("The existing destination changed");
    }
    mb2::desktop::TransferController reopened{database};
    if (!waitForIdle(reopened)) return fail("Terminal history restoration did not settle");
    const auto savedHistory = mb2::persistence::TransferStore{database}.recent(3);
    const auto retryRows = static_cast<int>(std::ranges::count(savedHistory, true, &mb2::persistence::HistoryEntry::retryableDownload));
    if (reopened.rowCount() != retryRows + 1 || reopened.history()->rowCount() != 3 || reopened.downloads()->rowCount() || reopened.uploads()->rowCount() != 1 || !reopened.historyMessage().isEmpty()) {
        return fail("The desktop did not restore terminal history");
    }
    const int upload = reopened.sourceRow(0, 2);
    const int dest = upload ? 0 : retryRows;
    if (upload < 0 || (retryRows && !reopened.moveTransfer(upload, dest)) || reopened.sourceRow(0, 2) != dest)
        return fail("Reordering finished rows corrupted the filtered model");
    reopened.dismissResult(dest);
    if (!waitForIdle(reopened) || reopened.rowCount() != retryRows || reopened.history()->rowCount() != 3 ||
        reopened.uploads()->rowCount() || mb2::persistence::TransferStore{database}.visibleResults().size() != 2)
        return fail("Removing one result changed another row or its history");
    reopened.removeHistory(0);
    if (!waitForIdle(reopened) || reopened.history()->rowCount() != 2 || reopened.rowCount() != retryRows ||
        mb2::persistence::TransferStore{database}.recent(3).size() != 2)
        return fail("Removing one history item changed the queue");
    reopened.recordUpload(QStringLiteral("isolated.bin"), 5, true, false, 1);
    if (!waitForIdle(reopened)) return fail("Could not prepare mixed results");
    reopened.dismissFinished(1);
    if (!waitForIdle(reopened) || reopened.rowCount() != 1 || reopened.uploads()->rowCount() != 1 ||
        mb2::persistence::TransferStore{database}.visibleResults().size() != 1 ||
        mb2::persistence::TransferStore{database}.recent(4).size() != 3)
        return fail("Clearing downloads changed uploads or history");
    reopened.recordUpload(QStringLiteral("failed.bin"), 0, false, false, 1);
    reopened.recordUpload(QStringLiteral("cancelled.bin"), 0, false, true, 1);
    if (!waitForIdle(reopened)) return fail("Could not stage multiple upload outcomes");
    for (const int outcome : {2, 1, 0}) {
        reopened.dismissFinished(2, outcome);
        if (!waitForIdle(reopened) || reopened.rowCount() != outcome ||
            static_cast<int>(mb2::persistence::TransferStore{database}.visibleResults().size()) != outcome ||
            mb2::persistence::TransferStore{database}.recent(6).size() != 5 ||
            (outcome && reopened.data(reopened.index(0), Qt::DisplayRole).toString() != QStringLiteral("isolated.bin")))
            return fail("Clearing by outcome combined transfer states or changed history");
    }
    reopened.recordUpload("remaining.bin", 123, true, false, 4, {}, {}, {},
        {"C:/test/remaining.bin", "/remaining.bin", "saved@example.test", "AAAAAAAA", 123, 1234});
    if (!waitForIdle(reopened) || reopened.history()->rowCount() != 6) return fail("History setup failed");
    reopened.clearHistory();
    if (!waitForIdle(reopened) || reopened.history()->rowCount() || reopened.rowCount() != 1 ||
        !mb2::persistence::TransferStore{database}.recent(100).empty()) return fail("Clearing history affected transfers");
    const auto remaining = mb2::persistence::TransferStore{database}.visibleResults();
    if (remaining.size() != 1 || !remaining.front().uploadTarget ||
        !remaining.front().uploadTarget->label.empty() || remaining.front().uploadTarget->node != "AAAAAAAA" ||
        remaining.front().uploadTarget->ownerKey != mb2::desktop::LinkAccount::key(1234).toStdString())
        return fail("History lost the opaque reference to the upload account");
    {
        mb2::desktop::ProxyController saved{proxyDatabase};
        if (!waitForIdle(saved) || saved.verifiedCount() != 1 ||
            saved.index(0).data(saved.roleNames().key("routeScore")).toInt() != 85)
            return fail("Saved ranking did not survive a fresh controller");
        saved.resetRanking();
    }
    mb2::desktop::ProxyController proxies{proxyDatabase};
    if (!waitForIdle(proxies) || proxies.rowCount() != 1 || proxies.verifiedCount()) {
        return fail("The desktop did not restore the proxy catalog");
    }
    proxies.remove(0);
    if (!waitForIdle(proxies) || proxies.rowCount() != 0) {
        return fail("The desktop did not remove the saved proxy");
    }
    return EXIT_SUCCESS;
}

#include "desktop_smoke.moc"
