#include "account_web.hpp"
#include "proxy_test_file.hpp"
#include <QFile>
#include <QPointer>
#include "account_controller.hpp"
#include <QScopedValueRollback>
#include "mega/sdk_account_proxy.hpp"
#include "account_checks.hpp"
#include "session_check.hpp"
#include "upload_previews.hpp"
#include "upload_cleanup.hpp"
#include "link_clipboard.hpp"
#include <QSet>
#include "desktop_preferences.hpp"

#include "mega/mega_account.hpp"

#include <QDir>
#include <QCoreApplication>
#include <QJSEngine>
#include <QFileInfo>
#include <QDateTime>
#include <QLocale>
#include <map>
#include <mutex>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <limits>
#include <algorithm>
#include <QRunnable>
#include <QTemporaryDir>
#include <QUuid>
#include <QVariant>

#include <chrono>
#include <exception>
#include <filesystem>
#include <string_view>
#include <utility>

namespace mb2::desktop {
namespace {

using mega_service::AccountStatus;
using mega_service::LinkAction;
enum Role { DisplayName = Qt::UserRole + 1, NodeDetail, IsFolder, LinkState };
constexpr std::size_t pageSize = 64;

std::string_view bytesOf(const QByteArray& buffer)
{
    return {buffer.constData(), static_cast<std::size_t>(buffer.size())};
}

QString displayFailure(AccountStatus status, std::optional<platform::CredentialStatus> credentialStatus)
{
    switch (status) {
    case AccountStatus::success:
        return {};
    case AccountStatus::invalidInput:
        return AccountController::tr("Check the email, password and verification code.");
    case AccountStatus::identityMismatch:
        return AccountController::tr("This session belongs to a different MEGA account.");
    case AccountStatus::invalidState:
        return AccountController::tr("This action is unavailable in the current session.");
    case AccountStatus::mfaRequired:
        return AccountController::tr("Enter your email and password again with a verification code.");
    case AccountStatus::expiredSession:
        return AccountController::tr("This session expired. Sign in with your password to continue.");
    case AccountStatus::timedOut:
        return AccountController::tr("MEGA did not respond in time. Try again.");
    case AccountStatus::cancelled:
        return AccountController::tr("The account request was cancelled.");
    case AccountStatus::credentialFailure:
        if (credentialStatus == platform::CredentialStatus::notFound) {
            return AccountController::tr("No saved session was found for that email address.");
        }
        if (credentialStatus == platform::CredentialStatus::locked) {
            return AccountController::tr("Unlock the system credential store and try again.");
        }
        return AccountController::tr("The system credential store could not complete this action.");
    case AccountStatus::sdkError:
        return AccountController::tr("MEGA could not complete the account request.");
    }
    return {};
}

} // namespace

// SDK callbacks touch numeric counters only. A single GUI timer samples
// the active members of each folder; it never rescans the source tree.
struct AccountController::FolderMeters {
    std::mutex mutex;
    struct Member {
        TransferMeter meter;
        int granted = 0;
        std::shared_ptr<std::atomic<int>> connections = std::make_shared<std::atomic<int>>(0);
    };
    std::map<std::size_t, Member> active;

    void grant(std::size_t id, int count) {
        std::lock_guard guard(mutex);
        if (auto it = active.find(id); it != active.end()) it->second.granted = count;
    }
    QSet<size_t> completed;
    std::atomic_bool dirty{false};

    void confirm(size_t index) {
        std::lock_guard guard(mutex);
        completed.insert(index);
        dirty.store(true);
    }

    void update(std::size_t id, const mega_service::DownloadProgress* sample) {
        std::lock_guard guard(mutex);
        if (sample) active[id].meter.update(*sample);
        else active.erase(id);
    }

    QVariantList sample(const SavedUpload& record, TransferMeter::Clock::time_point now, bool paused) {
        QVariantList result;
        std::lock_guard guard(mutex);
        for (auto& [id, member] : active) {
            auto& meter = member.meter;
            if (id >= record.file.tree.size()) continue;
            const auto stats = meter.sample();
            const auto& file = record.file.tree[id];
            const auto fraction = stats[1] > 0 ? std::clamp(double(stats[0]) / double(stats[1]), 0.0, 1.0) : 0.;
            result.append(QVariantMap{
                {QStringLiteral("ordinal"), int(id)},
                {QStringLiteral("activeConnections"), member.connections->load()},
                {QStringLiteral("grantedSlots"), paused ? 0 : member.granted},
                {QStringLiteral("name"), QString::fromStdU16String(file.relative.generic_u16string())},
                {QStringLiteral("size"), QLocale{}.formattedDataSize(file.part.bytes)},
                {QStringLiteral("progress"), fraction},
                {QStringLiteral("rate"), qint64(meter.display(now, stats, paused))}});
        }
        return result;
    }
};

struct AccountController::Backend
{
    std::unique_ptr<QTemporaryDir> cache;
    std::unique_ptr<mega_service::MegaAccountSession> session;

    bool open(const std::shared_ptr<mega_service::DriveDownloads>& downloads)
    {
        if (session) {
            return true;
        }
        cache = std::make_unique<QTemporaryDir>();
        if (!cache->isValid()) {
            return false;
        }
        session = std::make_unique<mega_service::MegaAccountSession>(std::filesystem::path{cache->path().toStdU16String()}, mega_service::AccountRoute{}, downloads);
        return true;
    }
};

struct AccountController::Result
{
    mega_service::AccountResult action{AccountStatus::sdkError};
    std::optional<mega_service::AccountResult> listing;
    std::vector<VisibleNode> nodes;
    std::optional<std::size_t> nextOffset;
    FolderPath path;
    std::optional<std::uint64_t> folder;
    std::optional<mega_service::AccountUploadResult> upload;
    std::optional<bool> sessionOpen;
    std::optional<mega_service::AccountResult> savedSession;
    std::uint64_t identity = 0;
    std::optional<mega_service::MegaAccountSession::Storage> storage;
    std::optional<cache::Summary> snapshot;
    cache::Location temporaryView;
    bool cacheFailed = false;
    bool idleRelease = false;
    bool sourceChanged = false;
    bool localFileKept = false;
    std::string uploadVersion;
    mega_service::UploadVideoInfo video;
    bool stagingFailed = false;
    bool journalFailed = false;
    mega_service::UploadReceipts receipts;
    bool importUnavailable = false;
    bool renamed = false;
    std::optional<mega_service::LinkResult> links;
    LinkAction linkAction = LinkAction::copy;
    std::size_t linkCount = 0;
    std::function<bool(const QString&)> deliverUploadLink;
    AppClipboard::Request work;
    bool driveLinks = false;
    QList<quint64> revokedNodes;
    UploadLink shared;
};

AccountController::AccountController(QObject* parent)
    : QAbstractListModel(parent), backend_(std::make_shared<Backend>())
{
    connect(this, &AccountController::stateChanged, this, &AccountController::localizedDetailsChanged);
    // Search results can return the top-level controller to QML. It lives on the
    // desktop stack and owns every additional session.
    QJSEngine::setObjectOwnership(this, QJSEngine::CppOwnership);
    auto* owner = qobject_cast<AccountController*>(parent);
    if (owner) {
        downloads_ = owner->downloads_;
    }
    // QML sees the list of sessions change, but cannot observe the C++ reads
    // inside uploadOwners(). Ignore progress and other unrelated state changes.
    auto* root = owner ? owner : this;
    connect(this, &AccountController::stateChanged, root,
            [this, root, previous = std::uint64_t{}, label = QString{}]() mutable {
        const auto id = uploadOwnerId();
        const auto name = id ? accountName() : QString{};
        if (previous == id && label == name) return;
        previous = id;
        label = name;
        emit root->uploadOwnersChanged();
    });
    queue_ = owner ? owner->queue_ : new UploadQueue(this);
    connect(this, &AccountController::progressChanged, queue_, &UploadQueue::throughputChanged);
    pool_.setMaxThreadCount(1);
    pool_.setExpiryTimeout(5000);
}

void AccountController::setPreferences(DesktopPreferences& preferences)
{
    preferences_ = &preferences;
    queue_->setLimit(preferences.parallelUploads());
    connect(&preferences, &DesktopPreferences::limitsChanged, this, [this] {
        queue_->setLimit(preferences_->parallelUploads());
    });
}

AccountController::~AccountController()
{
    planningStop_.request_stop();
    stop_.request_stop();
    if (needsShutdown_ && !shuttingDown_) {
        pool_.start(QRunnable::create([this] { backend_.reset(); }));
    }
    pool_.waitForDone();
}

int AccountController::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(nodes_.size());
}

QVariant AccountController::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    const auto& node = nodes_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case DisplayName:
        return node.name;
    case NodeDetail:
        return node.detail;
    case IsFolder:
        return node.folder;
    case LinkState:
        return node.activeLink ? 1 : node.publicHandle ? 2 : 0;
    default:
        return {};
    }
}

QHash<int, QByteArray> AccountController::roleNames() const
{
    return {{DisplayName, "nodeName"}, {NodeDetail, "nodeDetail"}, {IsFolder, "isFolder"},
            {LinkState, "linkState"}};
}

bool AccountController::signedIn() const { return signedIn_; }
bool AccountController::mfaRequired() const { return mfaRequired_; }
bool AccountController::busy() const { return busy_ || preparing_ || queuedUploads_ > 0 || !parallel_.isEmpty(); }
bool AccountController::needsShutdown() const { return needsShutdown_ || !parallel_.isEmpty(); }
bool AccountController::hasMore() const { return nextOffset_.has_value(); }
QString AccountController::message() const
{
    if (!uploading_) return message_;
    if (uploadPaused()) return tr("Paused");
    if (!reconnectDetail_.isEmpty())
        return tr("Reconnection attempts") + QStringLiteral(" / ") + QString::number(reconnectAttempt_) +
            QStringLiteral(" / ") + QLocale{}.formattedDataSize(reconnectSpeed_) + QStringLiteral("/s");
    if (!canPauseUpload()) return tr("Working with MEGA…");
    return uploadingFolder() ? tr("Uploading folder…") : tr("Uploading file…");
}
QString AccountController::folderPath() const
{
    if (path_.empty()) return QStringLiteral("/");
    QString path;
    for (const auto& step : path_) path += u'/' + step.name;
    return path;
}
bool AccountController::canGoUp() const { return !path_.empty(); }
bool AccountController::canAppend() const
{
    return signedIn_ && !preparing_ && (!busy_ || uploading_) && !shuttingDown_ && currentFolder_.has_value();
}

QString AccountController::checkResult() const
{
    return checkState_ && checkRevision_ == revision_ ?
        AccountChecks::stateText(*checkState_) : QString{};
}

bool AccountController::checkSucceeded() const
{
    return checkRevision_ == revision_ && checkState_ == AccountCheckState::updated;
}

bool AccountController::canUpload() const { return signedIn_ && !busy() && !shuttingDown_ && currentFolder_.has_value(); }

bool AccountController::showRecoveryKey(const QString& password)
{
    if (!signedIn_ || !identity_ || busy_ || shuttingDown_ || readingKey_ || password.isEmpty()) return false;
    auto input = password.toUtf8();
    auto secret = std::make_shared<platform::Secret>(
        std::as_bytes(std::span(input.constData(), static_cast<std::size_t>(input.size()))));
    input.fill('\0');
    readingKey_ = true;
    const auto request = ++keyRequest_;
    const auto identity = identity_;
    const auto revision = revision_;
    pool_.start([this, request, identity, revision, secret] {
        auto result = std::make_shared<platform::Secret>();
        try {
            const auto bytes = secret->bytes();
            const std::string_view pass(reinterpret_cast<const char*>(bytes.data()), bytes.size());
#ifdef MB2_DESKTOP_TEST
            if (pass == "fixture-only") {
                constexpr std::string_view fake = "TEST-ONLY-TEST-ONLY-00";
                *result = platform::Secret(std::as_bytes(std::span(fake.data(), fake.size())));
            }
#else
            if (backend_ && backend_->session) *result = backend_->session->recoveryKey(identity, pass);
#endif
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, request, identity, revision, result] {
            readingKey_ = false;
            if (request != keyRequest_ || shuttingDown_) return;
            QString value;
            if (signedIn_ && identity == identity_ && revision == revision_ && !result->bytes().empty())
                value = QString::fromLatin1(reinterpret_cast<const char*>(result->bytes().data()),
                                            static_cast<qsizetype>(result->bytes().size()));
            emit recoveryKeyReady(value);
            value.fill(QChar::Null);
        }, Qt::QueuedConnection);
    });
    return true;
}

void AccountController::signInImported(const QString& pin, bool rememberSession, bool foreground)
{
    if (!imported() || signedIn_ || busy_ || shuttingDown_) return;
#ifdef MB2_DESKTOP_TEST
    if (signInFixture_) { signInFixture_(); return; }
#endif
    const auto bytes = importedPassword_->bytes();
    start(Action::signIn, accountName_.toUtf8(),
          QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())),
          pin.trimmed().toUtf8(), {}, {}, {}, {}, rememberSession, foreground);
}

void AccountController::signIn(const QString& email, const QString& password, const QString& pin, bool rememberSession)
{
    if (!signedIn_ && !busy_) {
        if (!imported() && validAccountEmail(email.trimmed()) && !password.isEmpty()) {
            start(Action::signIn, email.trimmed().toUtf8(), password.toUtf8(), pin.trimmed().toUtf8(), {}, {}, {}, {}, rememberSession, true);
        } else {
            message_ = tr("Enter your email, password and any requested verification code.");
            emit stateChanged();
        }
    }
}

void AccountController::restore(const QString& email, bool foreground)
{
    if (!signedIn_ && !busy_) {
        if (validAccountEmail(email.trimmed()) && (!imported() || accountName_ == email.trimmed())) {
            start(Action::restore, email.trimmed().toUtf8(), {}, {}, {}, {}, {}, {}, false, foreground);
        } else {
            message_ = tr("Enter the email address used to save the session.");
            emit stateChanged();
        }
    }
}

void AccountController::saveSession()
{
    if (signedIn_) {
        start(Action::save);
    }
}

void AccountController::refresh(bool foreground)
{
    if (signedIn_) {
        start(Action::refresh, {}, {}, {}, {}, {}, {}, {}, false, foreground);
    }
}

void AccountController::loadMore()
{
    if (signedIn_ && nextOffset_) {
        start(Action::loadMore);
    }
}

void AccountController::enterFolder(int row)
{
    if (!signedIn_ || busy_ || row < 0 || row >= rowCount()) {
        return;
    }
    const auto& node = nodes_[static_cast<std::size_t>(row)];
    if (node.folder) {
        auto requested = path_;
        requested.push_back({node.handle, node.name});
        start(Action::browse, {}, {}, {}, std::move(requested));
    }
}

QString AccountController::nodeNameError(int row, const QString& revision, const QString& raw) const
{
    if (!canUpload() || !identity_ || revision != folderRevision() || row < -1 || row >= rowCount())
        return tr("The destination folder is unavailable.");
    const auto name = raw.normalized(QString::NormalizationForm_C);
    if (!mega_service::validUploadName(name.toStdString())) return tr("Invalid file or folder name.");
    for (int i = 0; i < rowCount(); ++i)
        if (i != row && nodes_[i].name.normalized(QString::NormalizationForm_C) == name)
            return tr("This folder already contains an item with that name.");
    return {};
}

bool AccountController::changeNodeName(int row, const QString& revision, const QString& raw)
{
    if (!nodeNameError(row, revision, raw).isEmpty()) return false;
    NodeEdit edit{identity_, *currentFolder_, {}, {}, raw.normalized(QString::NormalizationForm_C)};
    if (row >= 0) {
        const auto& node = nodes_[row];
        if (node.name == edit.name) return false;
        edit.handle = node.handle;
        edit.expected = node.name;
    }
#ifdef MB2_DESKTOP_TEST
    if (localDriveFixture_) {
        // Exercise the same post-edit routing with a synthetic listing and no SDK session.
        ++revision_;
        Result result;
        result.action.status = AccountStatus::success;
        result.renamed = edit.handle.has_value();
        result.listing = result.action;
        result.nodes = nodes_;
        result.folder = edit.parent;
        result.path = path_;
        if (edit.handle) result.nodes[row].name = edit.name;
        else result.nodes.push_back({900, edit.name, tr("Folder"), true});
        finish(Action::editNode, std::move(result), {});
        return true;
    }
#endif
    start(Action::editNode, {}, {}, {}, {}, {}, std::move(edit));
    return true;
}

void AccountController::copyNode(int row, const QString& revision, bool path) const
{
    if (!signedIn_ || revision != folderRevision() || row < 0 || row >= rowCount()) return;
    QString text;
    if (path) {
        text = QStringLiteral("/");
        for (const auto& parent : path_) text += parent.name + QLatin1Char('/');
    }
    AppClipboard::copy(text + nodes_[row].name);
}

QVariantMap AccountController::linkOptions(QList<int> rows) const
{
    std::ranges::sort(rows);
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    QVariantList create, copy, revoke;
    QStringList createLabels, revokeLabels;
    for (const int row : rows) {
        if (row < 0 || row >= rowCount()) return {};
        const auto& node = nodes_[row];
        if (node.publicHandle) {
            revoke.append(row);
            revokeLabels.append(node.name);
            if (node.activeLink) copy.append(row);
        } else {
            create.append(row);
            createLabels.append(node.name);
        }
    }
    return {{"createRows", create}, {"createLabels", createLabels}, {"copyRows", copy},
            {"revokeRows", revoke}, {"revokeLabels", revokeLabels}};
}

bool AccountController::changeLinks(const QList<int>& rows, const QString& revision, bool revoke)
{
    return requestLinks(rows, revision, revoke ? LinkAction::revoke : LinkAction::create);
}

bool AccountController::copyLinks(const QList<int>& rows, const QString& revision)
{
    return requestLinks(rows, revision, LinkAction::copy);
}

bool AccountController::copyAccountLinks()
{
    return requestLinks({}, folderRevision(), LinkAction::copyAll);
}

void AccountController::createProxyTestFile(core::StopSource stop, core::StopSource release,
        std::function<void(ProxyTestFile)> ready, std::function<void(bool)> done)
{
    if (!canUpload() || !cloudRoot_ || !identity_ || stop.stop_requested()) {
        done(true);
        return;
    }
    busy_ = true;
    stop_ = stop;
    emit stateChanged();
    // Keep this session reserved until the last probe releases the file. The
    // account shutdown path also requests stop, even without a GUI event loop.
    pool_.start([this,
#ifndef MB2_DESKTOP_TEST
                 root = *cloudRoot_, identity = identity_,
#endif
                 token = stop.get_token(), release,
                 ready = std::move(ready), done = std::move(done)]() mutable {
        const auto name = QStringLiteral("smart_proxy_test_do_not_remove_") +
                          QUuid::createUuid().toString(QUuid::WithoutBraces);
        std::optional<ProxyTestFile> file;
        std::optional<std::uint64_t> handle;
        bool clean = true;
        try {
            QTemporaryDir directory;
            if (directory.isValid() && !token.stop_requested()) {
                QFile local(directory.filePath(name));
                if (local.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
                    local.write(ProxyTestFile::contents()) == ProxyTestFile::size && local.flush()) {
                    local.close();
#ifdef MB2_DESKTOP_TEST
                    if (probeUploadFixture_) {
                        handle = 1;
                        file = ProxyTestFile::parse(probeUploadFixture_(local.fileName()));
                    }
#else
                    if (!backend_ || !backend_->session || backend_->session->identity() != identity)
                        throw std::runtime_error("Account unavailable");
                    auto& session = *backend_->session;
                    // Once dispatched, collect the publication receipt even on cancellation.
                    const auto upload = session.uploadFile(local.filesystemFileName(), root, {}, std::chrono::seconds{60});
                    clean = upload.disposition == mega_service::UploadDisposition::none;
                    if (upload.disposition == mega_service::UploadDisposition::published && upload.node &&
                        upload.node->displayName == name.toStdString() && upload.node->bytes == ProxyTestFile::size) {
                        handle = upload.node->handle;
                        if (!token.stop_requested() && upload.sessionOpen && session.identity() == identity) {
                            const mega_service::LinkTarget target{root, *handle, name.toStdString(), {}};
                            auto result = session.manageLinks(LinkAction::create, std::span(&target, 1));
                            if (result.result.status == AccountStatus::success && result.links.size() == 1) {
                                const auto bytes = result.links.front().bytes();
                                file = ProxyTestFile::parse(QByteArray(reinterpret_cast<const char*>(bytes.data()),
                                                                     static_cast<qsizetype>(bytes.size())));
                            }
                        }
                    }
#endif
                }
            }
        } catch (const std::exception&) {
            clean = false;
        }
        if (file && !token.stop_requested()) {
            QMetaObject::invokeMethod(this, [ready, value = *file] { ready(value); }, Qt::QueuedConnection);
            const core::StopCallback cancel(token, [&release] { release.request_stop(); });
            std::mutex mutex;
            std::condition_variable cv;
            while (!release.stop_requested())
                core::waitUntil(cv, mutex, release.get_token(), std::chrono::steady_clock::now() +
                                std::chrono::minutes{1}, [] { return false; });
        }
        // Never reuse a cancelled token for cleanup or find a file by its name alone.
        if (handle) {
            clean = false;
            try {
#ifdef MB2_DESKTOP_TEST
                clean = probeDeleteFixture_ && probeDeleteFixture_(name);
#else
                auto& session = *backend_->session;
                const auto target = session.uploadedTarget(identity, *handle);
                if (target && target->parent == root && target->name == name.toStdString()) {
                    if (target->publicHandle)
                        (void)session.manageLinks(LinkAction::revoke, std::span(&*target, 1));
                    const auto removed = session.deleteNodes({identity, root, {{*handle, target->name, false}}, false});
                    clean = removed.deleted == 1 && removed.failure == mega_service::DriveFailure::none;
                }
#endif
            } catch (const std::exception&) {
                clean = false;
            }
        }
        QMetaObject::invokeMethod(this, [this, clean, done] {
            busy_ = false;
            emit stateChanged();
            done(clean);
        }, Qt::QueuedConnection);
    });
}


void AccountController::readUploadLink(quint64 node, core::StopToken stop, std::function<void(std::optional<mega_service::LinkTarget>,
                                       std::shared_ptr<const platform::Secret>)> done, bool lookupOnly)
{
    // Use this account's serialized SDK worker, independently of the visible
    // folder, selected row, cache age and the user's current page.
    const auto identity = identity_;
    pool_.start([this, identity, node, stop, lookupOnly, done = std::move(done)] {
        if (stop.stop_requested()) return;
        std::optional<mega_service::LinkTarget> target;
        std::shared_ptr<const platform::Secret> url;
        try {
#ifdef MB2_DESKTOP_TEST
            if (uploadedTargetFixture_) {
                target = uploadedTargetFixture_(identity, node);
                if (!lookupOnly && target && target->publicHandle) {
                    const QByteArray text("https://example.test/fixture-only");
                    url = std::make_shared<platform::Secret>(
                        std::as_bytes(std::span(text.constData(), static_cast<std::size_t>(text.size()))));
                }
            }
#else
            if (backend_ && backend_->session) {
                target = backend_->session->uploadedTarget(identity, node);
                if (!lookupOnly && target && target->publicHandle) {
                    auto result = backend_->session->manageLinks(LinkAction::copy, std::span(&*target, 1), stop);
                    if (result.result.status == AccountStatus::success && result.links.size() == 1)
                        url = std::make_shared<platform::Secret>(std::move(result.links.front()));
                }
            }
#endif
        } catch (const std::exception&) { target.reset(); }
        QMetaObject::invokeMethod(this, [this, identity, node, done, target, url] {
            if (shuttingDown_) return;
            if (signedIn_ && identity == identity_ && target && target->handle == node) done(target, url);
            else done({}, {});
        }, Qt::QueuedConnection);
    });
}

void AccountController::reviewDriveLinks(LinkAction action,
        std::function<void(std::optional<mega_service::DriveLinkReview>)> done)
{
    busy_ = true;
    ++revision_;
    stop_ = core::StopSource{};
    emit stateChanged();
    pool_.start([this, action, done = std::move(done), stop = stop_.get_token()] {
        std::optional<mega_service::DriveLinkReview> review;
        try {
#ifdef MB2_DESKTOP_TEST
            if (linkReviewFixture_) review = linkReviewFixture_(action);
#else
            if (backend_->session) review = backend_->session->reviewDriveLinks(action, stop);
#endif
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, done, stop, review] {
            if (shuttingDown_) return;
            busy_ = false;
            emit stateChanged();
            done(stop.stop_requested() ? std::nullopt : review);
        }, Qt::QueuedConnection);
    });
}

bool AccountController::requestLinks(const QList<int>& rows, const QString& revision, LinkAction action)
{
    if (!canUpload() || !identity_ || revision != folderRevision() ||
        rows.isEmpty() != (action == LinkAction::copyAll)) return false;
    LinkJob job{identity_, action, {}};
    QSet<int> seen;
    for (const int row : rows) {
        if (row < 0 || row >= rowCount() || seen.contains(row)) return false;
        seen.insert(row);
        const auto& node = nodes_[row];
        if ((action == LinkAction::create) == node.publicHandle.has_value() ||
            (action == LinkAction::copy && !node.activeLink)) return false;
        job.targets.push_back({*currentFolder_, node.handle, node.name.toStdString(), node.publicHandle});
    }
#ifdef MB2_DESKTOP_TEST
    if (localDriveFixture_) {
        ++revision_;
        Result result;
        result.action.status = AccountStatus::success;
        result.links.emplace();
        result.links->result = result.action;
        result.linkAction = action;
        result.linkCount = job.targets.size();
        result.nodes = nodes_;
        for (int i = 0; i < rowCount(); ++i) {
            auto& node = result.nodes[i];
            if (action == LinkAction::copyAll ? !node.activeLink : !seen.contains(i)) continue;
            if (action == LinkAction::create) {
                node.publicHandle = node.handle + 1;
                node.activeLink = true;
            } else if (action == LinkAction::revoke) {
                result.revokedNodes.push_back(node.handle);
                node.publicHandle.reset();
                node.activeLink = false;
            }
            if (node.activeLink) {
                const std::string_view url = node.folder ? "https://mega.app/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA" :
                    "https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
                result.links->links.emplace_back(std::as_bytes(std::span(url)));
            }
            ++result.links->completed;
        }
        if (action == LinkAction::create || action == LinkAction::revoke) {
            result.listing = result.action;
            result.folder = currentFolder_;
            result.path = path_;
        }
        finish(Action::links, std::move(result), {});
        return true;
    }
#endif
    start(Action::links, {}, {}, {}, {}, {}, {}, std::move(job));
    return true;
}

void AccountController::up()
{
    if (signedIn_ && !busy_ && canGoUp()) {
        auto requested = path_;
        requested.pop_back();
        start(Action::browse, {}, {}, {}, std::move(requested));
    }
}

QString AccountController::storageText() const
{
    const auto value = displayedFree();
    return value < 0 ? tr("Unknown") : tr("%1 free").arg(QLocale{}.formattedDataSize(value));
}

QString AccountController::cacheDate() const
{
    return !snapshot_ ? QString{} : tr("Last update") + u' ' +
        QLocale{}.toString(QDateTime::fromMSecsSinceEpoch(snapshot_->updated), QLocale::ShortFormat);
}

QString AccountController::cacheDetails() const
{
    if (!snapshot_ && used_ < 0) return {};
    const auto used = used_ >= 0 ? used_ : snapshot_->used;
    const auto capacity = capacity_ >= 0 ? capacity_ : snapshot_->capacity;
    const QLocale locale;
    const auto sep = QStringLiteral(" / ");
    auto text = used < 0 ? storageText() : tr("Used") + u' ' + locale.formattedDataSize(used) + QStringLiteral(" / ") +
        locale.formattedDataSize(capacity) + sep + storageText();
    if (snapshot_) {
        text += sep + tr("Files") + u' ' + locale.toString(snapshot_->files) +
            sep + tr("Folders") + u' ' + locale.toString(snapshot_->folders) +
            sep + tr("Public links") + u' ' + locale.toString(snapshot_->links);
    }
    return text;
}

QString AccountController::emptySummary() const
{
    if (!emptyStep()) return {};
    return QLocale{}.formattedDataSize(erase_->used) + QStringLiteral(" / ") +
        QLocale{}.toString(static_cast<qulonglong>(erase_->entries.size()));
}

void AccountController::dismissEmpty()
{
    ++reviewEpoch_;
    erase_.reset();
    eraseStep_ = 0;
    emit stateChanged();
}

void AccountController::reviewEmpty()
{
    if (!canUpload() || !identity_ || queue_->allocating()) return;
    dismissEmpty();
    busy_ = true;
    ++revision_;
    message_ = tr("Checking available space…");
    stop_ = core::StopSource{};
    emit stateChanged();
    const auto done = [this, epoch = reviewEpoch_](std::optional<mega_service::EmptyDrivePreview> preview) {
        if (shuttingDown_) return;
        busy_ = false;
        message_.clear();
        if (epoch == reviewEpoch_) {
            if (!preview || preview->identity != identity_ || preview->used < 0)
                message_ = tr("Unable to verify the available space.");
            else if (preview->entries.empty())
                message_ = tr("The cloud drive and the Rubbish Bin are empty.");
            else {
                erase_ = std::make_shared<const mega_service::EmptyDrivePreview>(std::move(*preview));
                eraseRevision_ = revision_;
                eraseStep_ = 1;
            }
        }
        emit stateChanged();
    };
#ifdef MB2_DESKTOP_TEST
    done(mega_service::EmptyDrivePreview{identity_,1,2,2048,{{5,1,"test",2048,1,1,false}}});
#else
    pool_.start([this, done, stop = stop_.get_token()] {
        std::optional<mega_service::EmptyDrivePreview> preview;
        try {
            if (backend_->session) preview = backend_->session->previewEmptyDrive(stop);
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [done, preview = std::move(preview)]() mutable {
            done(std::move(preview));
        }, Qt::QueuedConnection);
    });
#endif
}

bool AccountController::viewInBrowser(QObject* browser)
{
    QPointer<AccountWeb> web = qobject_cast<AccountWeb*>(browser);
    if (!web || busy() || shuttingDown_ || !signedIn_ || !identity_) return false;
    stop_ = core::StopSource{};
    busy_ = true;
    const auto expected = identity_;
    message_ = tr("Working with MEGA…");
    emit stateChanged();
    pool_.start([this, web, expected, stop = stop_.get_token()] {
        platform::Secret result;
        try {
            if (backend_->session) result = backend_->session->webSession(expected, stop);
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, web, expected, stop, link = std::move(result)] {
            bool opened = false;
            if (web && !shuttingDown_ && !stop.stop_requested() && signedIn_ && identity_ == expected) {
                // A transfer fragment is a credential. Never send it to QML, the shell or a fallback browser.
                const auto bytes = link.bytes();
                const auto url = QUrl::fromEncoded(QByteArrayView(reinterpret_cast<const char*>(bytes.data()),
                                                                  bytes.size()), QUrl::StrictMode);
                if (AccountWeb::trusted(url) && url.path() == "/" && !url.hasQuery() &&
                    url.fragment().startsWith("sitetransfer!") && url.fragment().size() > 13)
                    opened = openAccountBrowser(*web, url, AccountWeb::script(AccountWeb::Browse), false);
            }
            busy_ = false;
            message_ = opened || stop.stop_requested() ? QString{} : tr("MEGA could not complete the account request.");
            emit stateChanged();
            emit browserStarted(opened);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool AccountController::confirmEmpty(int step)
{
    if (!canUpload() || queue_->allocating() || step != emptyStep() || !erase_ ||
        erase_->identity != identity_ || step < 1 || step > 2) return false;
    if (step == 1) {
        eraseStep_ = 2;
        emit stateChanged();
        return true;
    }
    auto approved = std::exchange(erase_, {});
    eraseStep_ = 0;
    ++revision_;
    stop_ = core::StopSource{};
    busy_ = true;
    message_ = tr("Working with MEGA…");
    emit stateChanged();
#ifdef MB2_DESKTOP_TEST
    // No desktop test binary may send a permanent deletion to the SDK.
    busy_ = false;
    emit stateChanged();
#else
    pool_.start([this, approved, stop = stop_.get_token()] {
        auto result = mega_service::DriveFailure::sdk;
        try {
            if (backend_->session) result = backend_->session->emptyDrive(*approved, stop);
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, result] {
            if (shuttingDown_) return;
            busy_ = false;
            emit linksInvalidated(identity_, {});
            afterRefresh_ = result == mega_service::DriveFailure::none ?
                tr("The cloud drive and the Rubbish Bin are empty.") :
                result == mega_service::DriveFailure::unavailable ?
                    tr("The account contents have changed. Refresh and try again.") :
                    tr("The account could not be emptied.");
            start(Action::refresh, {}, {}, {}, FolderPath{});
        }, Qt::QueuedConnection);
    });
#endif
    return true;
}

bool AccountController::transferSelection(mega_service::DriveSelection selection, AccountController* destination,
                                          const mega_service::DriveDestination& folder, bool permanentDelete,
                                          std::function<void(bool, QString)> completed)
{
    using namespace mega_service;
    if (!canUpload() || selection.identity != identity_ || selection.items.empty() ||
        (destination && (!destination->canUpload() || destination->queue_ != queue_ ||
                         destination->identity_ != folder.identity))) return false;
    if (permanentDelete != (destination == nullptr) || (permanentDelete && selection.move)) return false;
    const bool move = selection.move;
    QPointer<AccountController> peer(destination == this ? nullptr : destination);
    const auto target = destination ? destination->backend_ : nullptr;
    busy_ = true;
    ++revision_;
    message_ = permanentDelete ? tr("Deleting…") : move ? tr("Moving…") : tr("Copying…");
    stop_ = core::StopSource{};
    if (peer) {
        peer->busy_ = true;
        ++peer->revision_;
        peer->message_ = message_;
        emit peer->stateChanged();
    }
    emit stateChanged();
    // Pin both SDK sessions until the job finishes, even during simultaneous app shutdown.
    pool_.start([this, source = backend_, target, peer, selection = std::move(selection), folder,
                 stop = stop_.get_token(), permanentDelete, move, completed = std::move(completed)] {
        DriveResult outcome{DriveFailure::sdk};
        try {
#ifdef MB2_DESKTOP_TEST
            if (completed && permanentDelete && uploadedTargetFixture_ && selection.items.size() == 1) {
                const auto& item = selection.items.front();
                const auto current = uploadedTargetFixture_(selection.identity, item.handle);
                if (current && current->parent == selection.parent && current->handle == item.handle &&
                    current->name == item.name && current->folder == item.folder)
                    outcome = {DriveFailure::none, 0, 0, 1};
            } else
#endif
            if (source && source->session) {
                if (permanentDelete) outcome = source->session->deleteNodes(selection, stop);
                else if (target && target->session)
                    outcome = source->session->transferNodes(*target->session, selection, folder, stop);
            }
        } catch (const std::exception&) {}
        QMetaObject::invokeMethod(this, [this, peer, outcome, permanentDelete, move, completed] {
            const bool success = outcome.failure == DriveFailure::none;
            const auto report = [&]() -> QString {
                if (success) return permanentDelete ? tr("Deleted permanently.") :
                    move ? tr("Move completed.") : tr("Copy completed.");
                if (outcome.failure == DriveFailure::conflict) return tr("This folder already contains an item with that name.");
                if (outcome.failure == DriveFailure::noSpace) return tr("No account has enough free space.");
                if (outcome.failure == DriveFailure::protectedItem) return tr("This item is shared, public or has previous versions.");
                if (outcome.failure == DriveFailure::destination) return tr("The destination folder is unavailable.");
                return permanentDelete ? tr("Could not delete all items.") :
                    move ? tr("Could not complete the move. Check both folders before retrying.") :
                           tr("Could not complete the copy. Check the destination before retrying.");
            }();
            const auto update = [&report](AccountController* account, bool changed) {
                if (!account || account->shuttingDown_) return;
                account->busy_ = false;
                if (changed) {
                    account->afterRefresh_ = report;
                    account->start(Action::refresh, {}, {}, {}, FolderPath{});
                } else {
                    account->message_ = report;
                    emit account->stateChanged();
                }
            };
            if (permanentDelete || outcome.trashed) emit linksInvalidated(identity_, {});
            if (completed) completed(success && outcome.deleted == 1, report);
#ifdef MB2_DESKTOP_TEST
            if (completed && uploadedTargetFixture_) { update(this, false); return; }
#endif
            update(peer, true);
            update(this, permanentDelete || move || !peer);
        }, Qt::QueuedConnection);
    });
    return true;
}

void AccountController::queryStorage()
{
    if (!canUpload()) return;
#ifdef MB2_DESKTOP_TEST
    if (allocationFixture_) { allocationFixture_(); return; }
#endif
    start(Action::storage);
}

void AccountController::upload(const QUrl& localFile)
{
    uploadToFolder({localFile}, false, {});
}

bool AccountController::validUploadPath(const QString& path) const
{
    return mega_service::validUploadPath(path.normalized(QString::NormalizationForm_C).toStdString());
}

void AccountController::uploadToFolder(const QList<QUrl>& files, bool share, const QString& remotePath,
                                       bool splitFolder, bool includeMetadata)
{
    QScopedValueRollback restore(queue_->request_);
    if (queue_->request_.id.isEmpty()) {
        queue_->request_.files = files;
        queue_->request_.directory = remotePath;
        queue_->request_.share = share;
        queue_->request_.metadata = includeMetadata;
        queue_->request_.distribute = splitFolder;
        queue_->request_.simple = true;
    }
    prepareBatch(files, share, remotePath, includeMetadata,
        [splitFolder](mega_service::UploadSelection selection, core::StopToken stop, std::string_view path, const cleanup::Progress&) {
            return mega_service::prepareUploads(std::move(selection), splitFolder, stop, path);
        });
}

struct AccountController::BatchPlan {
    std::uint64_t identity;
    UploadTarget target;
    std::uint64_t generation;
    bool fromRoot, share, split, removeOriginal, removeUploaded, verifyParts;
    mega_service::UploadPlan plan{mega_service::PlanError::unreadable};
    cleanup::Pending pending{};
    cleanup::Progress progress{};
};

void AccountController::prepareBatch(const QList<QUrl>& files, bool shareAfterUpload, const QString& remotePath,
                                     bool includeMetadata, UploadPlanner planner, bool split, bool removeOriginal, bool removeUploaded, bool verifyParts)
{
    if (files.isEmpty()) return;
    auto directory = remotePath.normalized(QString::NormalizationForm_C).toStdString();
    if (!mega_service::validUploadPath(directory)) {
        planningMessage_ = tr("The destination folder is unavailable.");
        emit stateChanged();
        return;
    }
    if (!canAppend() || !queue_->acceptsDraft(files)) return;
    using namespace mega_service;
    const bool fromRoot = directory.starts_with('/');
    const bool replay = !queue_->request_.id.isEmpty();
    const auto folder = replay ? std::optional<std::uint64_t>(queue_->request_.folder)
                               : fromRoot ? cloudRoot_ : currentFolder_;
    if (!replay) queue_->request_.destinationPath = fromRoot ? QStringLiteral("/") : folderPath();
    if (!folder) {
        planningMessage_ = tr("The destination folder is unavailable.");
        emit stateChanged();
        return;
    }
    std::vector<std::filesystem::path> paths;
    if (!queue_->request_.selection && (!queue_->selection_ || queue_->selectionFiles_ != files)) {
        for (const auto& url : files) {
            if (!url.isLocalFile()) {
                message_ = tr("Some files could not be read.");
                emit stateChanged();
                return;
            }
            paths.emplace_back(url.adjusted(QUrl::StripTrailingSlash).toLocalFile().toStdU16String());
        }
    }
    const auto preview = queue_->selectedSources() == 1 && queue_->selectionFiles_ == files
        ? queue_->video_ : video::Metadata{};
    const auto reports = queue_->selectionFiles_ == files ? queue_->reports_ : video::Reports{};
    std::optional<UploadSelection> inspected;
    if (queue_->request_.selection) inspected = *queue_->request_.selection;
    else if (queue_->selection_ && queue_->selectionFiles_ == files) {
        inspected = std::move(queue_->selection_);
        queue_->clearSelection();
    }
    keepParts_ = std::make_shared<std::atomic_bool>(false);
    planningStop_ = core::StopSource{};
    auto batch = std::make_shared<BatchPlan>(BatchPlan{identity_, {*folder, queue_->request_.destinationPath}, queue_->generation(),
        fromRoot, shareAfterUpload, split, removeOriginal, removeUploaded, verifyParts});
    queue_->request_.identity = identity_;
    queue_->request_.account = importId_;
    queue_->request_.folder = *folder;
    if (inspected && !queue_->request_.selection) queue_->request_.selection = std::make_shared<const UploadSelection>(*inspected);
    const auto savedRequest = queue_->rememberRequest(batch.get());
    activeCut_ = batch.get();
    if (split) batch->progress = queue_->splitProgress();
    preparing_ = true;
    planningMessage_ = tr("Preparing files…");
    emit stateChanged();
    // Never queue a directory walk behind the SDK transfer it is meant to follow.
    queue_->planner_.start([guard = QPointer<AccountController>(this), queue = queue_, batch, savedRequest,
        planner = std::move(planner), paths = std::move(paths), inspected = std::move(inspected),
        directory = std::move(directory), preview, reports, includeMetadata, stop = planningStop_.get_token()]() mutable {
        try {
            if (savedRequest.valid()) static_cast<void>(savedRequest.get());
            if (!inspected) inspected = inspectUploads(paths, stop);
            batch->plan = planner(std::move(*inspected), stop, directory, batch->progress);
            video::addReports(batch->plan, preview, stop, includeMetadata, reports);
            if (!batch->split)
                batch->pending = cleanup::prepare(batch->plan, false, false, batch->removeUploaded, stop);
        } catch (const std::exception&) { batch->plan = {PlanError::unreadable}; }
        QMetaObject::invokeMethod(queue, [guard, batch] {
            if (guard) guard->finishPlan(batch);
        }, Qt::QueuedConnection);
    });
}

void AccountController::finishPlan(const std::shared_ptr<BatchPlan>& batch)
{
    using namespace mega_service;
    if (shuttingDown_) return;
    preparing_ = false;
    activeCut_ = nullptr;
    auto& plan = batch->plan;
    if (planningStop_.stop_requested() || batch->generation != queue_->generation()) plan.error = PlanError::cancelled;
    if (plan.error == PlanError::none && (!canAppend() || identity_ != batch->identity ||
        (batch->fromRoot && cloudRoot_ != batch->target.handle))) plan.error = PlanError::capacity;
    if (plan.error == PlanError::none && available_ >= 0) {
        auto remaining = available_ - queue_->reserved(identity_);
        for (const auto& item : plan.items) {
            if (remaining < item.uploadBytes()) {
                plan.error = PlanError::capacity;
                break;
            }
            remaining -= item.uploadBytes();
        }
    }
    const QList<AccountController*> owners{this};
    if (plan.error != PlanError::none) {
        planningMessage_ = plan.error == PlanError::capacity ? tr("No account has enough free space.") :
            plan.error == PlanError::tooMany ? tr("The selected files exceed the upload queue limit.") :
            plan.error == PlanError::conflict ? tr("A file with this name is already in the upload list.") :
            plan.error == PlanError::cancelled ? tr("Upload cancelled.") : tr("Some files could not be read.");
    } else if (plan.items.size() + static_cast<std::size_t>(queue_->count()) > uploadEntryLimit) {
        planningMessage_ = tr("The selected files exceed the upload queue limit.");
    } else if (queue_->overlaps(plan.items, owners, batch->fromRoot, &batch->target)) {
        planningMessage_ = tr("A file with this name is already in the upload list.");
    } else if (batch->split) {
        // Check space and destination before writing parts. Recheck both
        // after the worker finishes, since other jobs can reserve space.
        preparing_ = true;
        const auto token = planningStop_.get_token();
        activeCut_ = batch.get();
        cleanup::Ready ready;
        auto saved = queue_->reserveParts(batch.get(), plan.items, owners, batch->fromRoot, batch->share,
                                          batch->removeOriginal, batch->removeUploaded, batch->verifyParts, ready, &batch->target);
        queue_->cutter_.start([guard = QPointer<AccountController>(this), queue = queue_, batch, token, saved, ready, keep = keepParts_] {
            try {
                if (saved.valid()) static_cast<void>(saved.get());
                batch->pending = cleanup::prepare(batch->plan, true, batch->removeOriginal, batch->removeUploaded, token, batch->progress, keep, ready, {}, batch->verifyParts);
            } catch (const std::exception&) { batch->plan = {PlanError::unreadable}; }
            batch->split = false;
            QMetaObject::invokeMethod(queue, [guard, queue, batch] {
                queue->cuttingBytes_.remove(batch.get());
                if (guard) {
                    guard->activeCut_ = nullptr;
                    guard->finishPlan(batch);
                }
                queue->abandonCut(batch.get());
            }, Qt::QueuedConnection);
        });
        return;
    } else {
        planningMessage_.clear();
        queue_->enqueue(std::move(plan.items), owners, batch->share, batch->fromRoot, std::move(batch->pending), batch.get(), &batch->target);
    }
    queue_->abandonCut(batch.get());
    emit stateChanged();
}

QString AccountController::uploadVideoId() const
{
    if (!uploading_ || !uploadRecord_ || !uploadRecord_->file.video || cleanupFinal_ || shuttingDown_ ||
        stop_.stop_requested()) return {};
    return QString::fromLatin1(uploadRecord_->id);
}

QString AccountController::uploadSizeText() const
{
    return uploadRecord_ ? QLocale{}.formattedDataSize(uploadRecord_->file.uploadBytes()) : QString{};
}

QVariantMap AccountController::uploadCleanup() const
{
    if (!uploading_ || cleanupFinal_ || shuttingDown_ || stop_.stop_requested()) return {};
    return UploadQueue::cleanupInfo(uploadRecord_, true);
}

AccountController* AccountController::uploadWorker()
{
    if (!uploading_) return this;
    auto* worker = static_cast<AccountController*>(createSession());
    worker->parallelOwner_ = this;
    worker->backend_ = backend_;
    worker->signedIn_ = signedIn_;
    worker->identity_ = identity_;
    worker->accountName_ = accountName_;
    worker->currentFolder_ = currentFolder_;
    worker->cloudRoot_ = cloudRoot_;
#ifdef MB2_DESKTOP_TEST
    worker->uploadFixture_ = uploadFixture_;
    worker->treeFixture_ = treeFixture_;
#endif
    parallel_.append(worker);
    refreshAfterBatch_ = true;
    return worker;
}

void AccountController::retireWorker()
{
    if (!parallelOwner_) return;
    auto* owner = parallelOwner_;
    owner->parallel_.removeOne(this);
    // Keep an outstanding shutdown notification alive until the worker has joined.
    if (!shuttingDown_) {
        needsShutdown_ = false;
        backend_.reset();
        deleteLater();
    }
    emit owner->stateChanged();
}

void AccountController::refreshAfterUploads()
{
    if (!refreshAfterBatch_ || busy() || shuttingDown_) return;
    refreshAfterBatch_ = false;
#ifdef MB2_DESKTOP_TEST
    if (uploadFixture_ || treeFixture_) return;
#endif
    if (signedIn_) refresh();
}

QVariantMap AccountController::folderMember(int row) const
{
    if (!uploadRecord_ || row < 0 || row >= memberCount()) return {};
    const auto index = memberRows_[size_t(row)];
    for (const auto& member : uploadMembers_) {
        auto data = member.toMap();
        if (data.value("ordinal").toInt() == int(index)) {
            data.insert("active", true);
            return data;
        }
    }
    const auto& file = uploadRecord_->file.tree[index];
    bool complete = index < uploadRecord_->receipts.size() && uploadRecord_->receipts[index] != mega_service::pendingMember;
    if (folderMeters_) {
        std::lock_guard guard(folderMeters_->mutex);
        complete = complete || folderMeters_->completed.contains(index);
    }
    return {{"name", QString::fromStdU16String(file.relative.generic_u16string())},
            {"size", QLocale{}.formattedDataSize(file.part.bytes)}, {"active", false},
            {"progress", complete ? 1. : 0.}, {"rate", 0}};
}

void AccountController::beginUpload(UploadRecord item, UploadStart saved)
{
    cleanupFinal_ = false;
    cleanupSaved_ = {};
    uploadSaved_ = std::move(saved);
    uploadRecord_ = std::move(item);
    const auto& videoInfo = uploadRecord_->file.video;
    uploadVideoLabels_ = videoInfo ? video::labelsFromPrefix(videoInfo->labels) : QStringList{};
    memberRows_.clear();
    for (size_t i = 0; i < uploadRecord_->file.tree.size(); ++i)
        if (!uploadRecord_->file.tree[i].directory) memberRows_.push_back(i);
    ++memberRevision_;
    emit uploadMembersChanged();
    start(Action::upload, {}, {}, {}, {}, QString::fromStdU16String(uploadRecord_->file.source.u16string()));
}

QString AccountController::uploadDisplayName(const QUrl& localFile) const
{
    if (!localFile.isLocalFile()) return {};
    const auto path = localFile.adjusted(QUrl::StripTrailingSlash);
    return path.fileName().isEmpty() || QDir(path.toLocalFile()).isRoot() ? QString{} : path.fileName();
}

QVariantMap AccountController::activeRestart() const
{
    // Folders may have committed children. A server-side copy cannot be stopped reliably.
    if (!uploading_ || !uploadRecord_ || !signedIn_ || shuttingDown_ || stop_.stop_requested() ||
        uploadRecord_->file.remote || !uploadRecord_->file.tree.empty()) return {};
    return {{QStringLiteral("token"), QString::fromLatin1(uploadRecord_->id) + u'/' + QString::number(revision_)},
            {QStringLiteral("folder"), uploadRecord_->folder},
            {QStringLiteral("share"), uploadRecord_->shareAfterUpload}};
}

bool AccountController::restartUpload(const QString& token)
{
    if (token.isEmpty() || activeRestart().value(QStringLiteral("token")).toString() != token) return false;
    restartRequested_ = true;
    stop_.request_stop();
    emit stateChanged();
    return true;
}

void AccountController::pauseUpload(bool paused)
{
    if (!uploading_ || shuttingDown_) return;
    individuallyPaused_ = paused;
    updatePause();
}

void AccountController::refreshUploadProgress(TransferMeter::Clock::time_point now)
{
    if (!uploading_ || !uploadMeter_) return;
    int memberTotal = 0;
    if (folderMeters_ && uploadRecord_) {
        auto members = folderMeters_->sample(*uploadRecord_, now, paused_.load() || stop_.stop_requested());
        for (const auto& member : members) memberTotal += member.toMap().value("activeConnections").toInt();
        if (folderMeters_->dirty.exchange(false) || members != uploadMembers_) {
            ++memberRevision_;
            uploadMembers_ = std::move(members);
            emit uploadMembersChanged();
        }
    }
    // A folder may be between files while its previews are attached.
    // The last pool snapshot then has no remaining owner to clear its total.
    int count = connectionMeter_ ? connectionMeter_->load() : -1;
    if (folderMeters_) count = std::min(count, memberTotal);
    if (!uploadSlots_) count = 0;
    if (count != uploadConnections_) {
        uploadConnections_ = count;
        emit progressChanged();
    }
    const auto sample = uploadMeter_->sample();
    if (sample[1] <= 0 || sample[0] < 0) return;
    const auto speed = uploadMeter_->display(now, sample, paused_.load() || stop_.stop_requested());
    const auto fraction = std::clamp(static_cast<double>(sample[0]) / static_cast<double>(sample[1]), 0.0, 1.0);
    if (progress_ == fraction && uploadRate_ == speed) return;
    progress_ = fraction;
    uploadRate_ = speed;
    emit progressChanged();
}

void AccountController::updatePause()
{
    // A server-side copy already in flight cannot be paused by the file transfer API.
    if (!uploading_ || !uploadRecord_ || uploadRecord_->file.remote) return;
    const bool paused = individuallyPaused_ || queue_->suspended();
    paused_.store(paused);
    if (uploadMeter_) uploadMeter_->reset();
    uploadRate_ = 0;
    emit progressChanged();
    message_ = paused ? tr("Paused") : reconnectDetail_.isEmpty() ? (uploadingFolder() ? tr("Uploading folder…") : tr("Uploading file…")) : reconnectDetail_;
    emit stateChanged();
}

void AccountController::cancel()
{
    if (busy_ && !shuttingDown_) {
        restartRequested_ = false;
        if (stop_.request_stop() && uploading_) emit stateChanged();
    }
}

void AccountController::clearTemporaryDrive()
{
    if (!cacheLocation_.memory) return;
    cacheLocation_ = {};
    snapshot_.reset();
    emit temporaryDriveClosed(this);
    emit contentsUpdated();
}

void AccountController::releaseOnDemandSession()
{
    if (!onDemandSession_ || !signedIn_ || busy() || shuttingDown_) return;
    onDemandSession_ = false;
    busy_ = needsShutdown_ = true;
    ++revision_;
    emit stateChanged();
    pool_.start([this] {
        // Only a dedicated, unsaved on-demand login belongs to us.
        // Destroy the SDK and its temporary directory off the GUI thread.
        if (backend_->session) backend_->session->endTemporarySession();
        backend_->session.reset();
        backend_->cache.reset();
        QMetaObject::invokeMethod(this, [this] {
            Result result;
            result.action = {AccountStatus::success};
            result.sessionOpen = false;
            result.idleRelease = true;
            finish(Action::signOut, std::move(result), {});
        }, Qt::QueuedConnection);
    });
}

void AccountController::signOut()
{
    if (signedIn_) {
        start(Action::signOut);
    }
}

void AccountController::requestShutdown()
{
    if (shuttingDown_) {
        return;
    }
    shuttingDown_ = true;
    const auto workers = parallel_;
    for (auto* worker : workers) {
        connect(worker, &AccountController::shutdownReady, this, [this, worker] {
            parallel_.removeOne(worker);
            worker->deleteLater();
            emit shutdownReady();
        });
        worker->requestShutdown();
    }
    if (!planningStop_.stop_requested()) cancelPreparation(true);
    if (!needsShutdown_) {
        emit shutdownReady();
        return;
    }
    stop_.request_stop();
    busy_ = true;
    emit stateChanged();
    pool_.start(QRunnable::create([this] {
        backend_.reset();
        QMetaObject::invokeMethod(this, [this] {
            busy_ = false;
            uploading_ = false;
            needsShutdown_ = false;
            emit stateChanged();
            emit shutdownReady();
        }, Qt::QueuedConnection);
    }));
}

void AccountController::start(Action action, QByteArray email, QByteArray password, QByteArray pin,
                              std::optional<FolderPath> path, QString uploadPath, std::optional<NodeEdit> edit,
                              std::optional<LinkJob> links, bool rememberSession, bool foreground)
{
    if (busy_ || shuttingDown_ || (action != Action::upload && (queuedUploads_ > 0 || preparing_ || !parallel_.isEmpty()))) {
        return;
    }

    if (action == Action::save || action == Action::signIn || action == Action::restore)
        onDemandSession_ = false;
    ++revision_;
    if (!preparing_ && action != Action::upload) planningMessage_.clear();
    busy_ = true;
    // Keep the verified baseline while a transfer is active. The queue reserves the
    // running bytes separately. Falling back to an older snapshot here can overbook.
    if (action == Action::storage || action == Action::refresh)
        used_ = capacity_ = available_ = -1;
    if (!email.isEmpty()) accountName_ = QString::fromUtf8(email);
    individuallyPaused_ = false;
    paused_.store(false);
    uploadRate_ = 0;
    uploading_ = action == Action::upload;
    restartRequested_ = false;
    reconnectDetail_.clear();
    const bool remote = uploading_ && uploadRecord_->file.remote;
    if (uploading_ && !remote) uploadMeter_ = std::make_shared<TransferMeter>();
    if (uploading_ && !uploadRecord_->file.tree.empty()) folderMeters_ = std::make_shared<FolderMeters>();
    constexpr int fileSlots = 6; // Folder preparation bound, independent of SDK connections.
    uploadConnections_ = -1;
    connectionMeter_ = uploading_ && !remote ? std::make_shared<std::atomic<int>>(0) : nullptr;
    if (uploading_) peakSlots_ = uploadSlots_ = 0;
    uploadName_ = uploading_ ? video::uploadName(uploadRecord_->file) : QString{};
    progress_ = -1;
    needsShutdown_ = true;
    message_ = uploading_ && !remote ? (uploadingFolder() ? tr("Uploading folder…") : tr("Uploading file…")) :
        action == Action::storage ? tr("Checking available space…") : tr("Working with MEGA…");
    managingLinks_ = links.has_value();
    if (links) {
        message_ = links->action == LinkAction::create ? tr("Creating public links…") :
                   links->action == LinkAction::revoke ? tr("Revoking public links…") : tr("Copying public links…");
    }
    stop_ = core::StopSource{};
    AppClipboard::Request work;
    if (links && !links->drive && !links->deliverUploadLink) {
        work = links->action == LinkAction::revoke ? AppClipboard::beginWork(message_) :
                                                     AppClipboard::beginRequest(message_);
    } else if (foreground || action == Action::browse || action == Action::loadMore || action == Action::editNode ||
               action == Action::save) {
        work = AppClipboard::beginWork(message_);
    }
    if (work) work->ownedJob = stop_;
    emit stateChanged();
    emit progressChanged();

    pool_.start(QRunnable::create([this, action, work = std::move(work), email = std::move(email), password = std::move(password),
                                   pin = std::move(pin), id = credentialId_, offset = nextOffset_.value_or(0),
                                   edit = std::move(edit), links = std::move(links),
                                   requested = path ? std::move(*path) : path_,
                                   capacity = queue_ ? queue_->capacity_ : nullptr,
                                   bandwidth = preferences_ ? preferences_->uploadPool() : core::Bandwidth{},
                                   minimum = preferences_ ? preferences_->recoveryThreshold() : nullptr,
                                   resolve = remote ? queue_->importResolver() : imports::Resolver{},
                                   previews = preferences_ && preferences_->uploadPreviews() ? writeUploadPreviews : nullptr,
                                   connectionsMeter = connectionMeter_, members = folderMeters_, meter = uploadMeter_, connections = fileSlots, file = std::move(uploadPath), record = uploadRecord_, saved = std::move(uploadSaved_),
                                   lastFile = !queuedUploads_ && !parallelOwner_ && parallel_.isEmpty() && !refreshAfterBatch_, location = cacheLocation_, rememberSession,
                                   expectedIdentity = snapshot_ ? snapshot_->identity : 0,
                                   stop = stop_.get_token()]() mutable {
        Result result;
        result.work = std::move(work);
        const bool authenticating = action == Action::signIn || action == Action::restore;
        if (authenticating) result.sessionOpen = false;
        if (links) result.deliverUploadLink = std::move(links->deliverUploadLink);
        if (links && links->drive) {
            result.driveLinks = true;
            result.linkAction = links->action;
            result.linkCount = links->drive->approved.size();
            links->drive->progress = [this, &result, last = std::chrono::steady_clock::time_point{}]
                    (std::size_t done, std::uint64_t handle) mutable {
                if (result.linkAction == LinkAction::revoke) result.revokedNodes.push_back(handle);
                const auto now = std::chrono::steady_clock::now();
                if (done == result.linkCount || now - last >= std::chrono::milliseconds{150}) {
                    last = now;
                    QMetaObject::invokeMethod(this, [this, done] {
                        if (managingLinks_) emit driveLinkProgress(static_cast<int>(done));
                    }, Qt::QueuedConnection);
                }
            };
#ifdef MB2_DESKTOP_TEST
            // Account-wide operations in this target only use synthetic drives.
            try {
                if (linkBatchFixture_) result.links = linkBatchFixture_(*links->drive);
                if (result.links) result.action = result.links->result;
            } catch (const std::exception&) {}
            QMetaObject::invokeMethod(this, [this, result = std::move(result)]() mutable {
                finish(Action::links, std::move(result), {});
            }, Qt::QueuedConnection);
            return;
#endif
        }
        std::optional<QTemporaryDir> generated;
        mega_service::ImportGrant grant;
        mega_service::SaveUploadReceipt checkpoint;
        if (record) {
            // The serial storage worker commits the batch and the started marker before any remote work.
            try {
                if (saved.valid()) checkpoint = saved.get().receipt;
                if (members) {
                    checkpoint = [members, write = std::move(checkpoint)](size_t i, std::uint64_t handle) {
                        if (write) write(i, handle);
                        if (handle != mega_service::pendingMember) members->confirm(i);
                    };
                }
                result.receipts = record->receipts;
            } catch (const std::exception&) {
                // In durable mode, never write to MEGA if the upload could not
                // be recorded locally. Retain the source for an explicit retry.
                result.journalFailed = true;
                QMetaObject::invokeMethod(this, [this, action, result = std::move(result)]() mutable {
                    finish(action, std::move(result), {});
                }, Qt::QueuedConnection);
                return;
            }
            if (record->file.remote) {
                const auto& source = *record->file.remote;
                try {
                    if (resolve && !stop.stop_requested()) grant = resolve(source.url(), stop, true);
                    result.importUnavailable = grant.info.name.empty();
#ifdef MB2_DESKTOP_TEST
                    if (!uploadFixture_)
#endif
                        result.importUnavailable |= !grant.node;
                    result.sourceChanged = !result.importUnavailable && grant.info != source.info;
                } catch (const std::exception&) { result.importUnavailable = true; }
            } else if (!record->publishedFile() && !record->file.detachedReport &&
                       (record->restored || !record->file.remoteDirectory.empty() || !record->file.generatedText.empty())) {
                try { result.sourceChanged = !mega_service::uploadSelectionUnchanged(record->file, stop); }
                catch (const std::exception&) { result.sourceChanged = true; }
            }
            if (!record->publishedFile() && !result.sourceChanged && !stop.stop_requested()) {
                // Capture an individual file even if cleanup is enabled mid-upload.
                // Folder consent is always sealed before dispatch. Its full manifest
                // is checked again after confirmation, never scanned on the UI thread.
                result.uploadVersion = record->file.tree.empty() ? cleanup::sourceVersion(record->file, stop)
                                                                  : record->file.removeVersion;
            }
            bool stagingFailed = false;
            if (!result.sourceChanged && !stop.stop_requested() && !record->file.generatedText.empty()) {
                generated.emplace();
                file = video::stage(record->file, *generated);
                stagingFailed = file.isEmpty();
            }
            if (result.sourceChanged || result.importUnavailable || stagingFailed || stop.stop_requested()) {
                result.importUnavailable = result.importUnavailable && !stop.stop_requested();
                result.sourceChanged = result.sourceChanged && !stop.stop_requested();
                result.action.status = stop.stop_requested() ? AccountStatus::cancelled : AccountStatus::invalidInput;
                if (stagingFailed) result.stagingFailed = true;
                QMetaObject::invokeMethod(this, [this, action, result = std::move(result)]() mutable {
                    finish(action, std::move(result), {});
                }, Qt::QueuedConnection);
                return;
            }
            // Probe only the current file, never block the GUI or scan an entire batch up front.
            const auto& item = record->file;
            if (!item.remote && item.tree.empty() && item.generatedText.empty() &&
                !item.video && item.part.count == 1 && !stop.stop_requested() && video::likelyVideo(file)) {
                try {
                    result.video = video::snapshot(video::read(file, stop));
                    if (result.video && !result.video->labels.empty()) {
                        QMetaObject::invokeMethod(this, [this, id = record->id, labels = video::labelsFromPrefix(result.video->labels)] {
                            if (!uploading_ || !uploadRecord_ || uploadRecord_->id != id || stop_.stop_requested()) return;
                            uploadVideoLabels_ = labels;
                            emit stateChanged();
                        }, Qt::QueuedConnection);
                    }
                } catch (const std::exception&) {
                    // Optional metadata must never prevent an upload.
                }
            }
        }
#ifdef MB2_DESKTOP_TEST
        // Exercise the same worker and completion path for confirmed publication.
        if (action == Action::links && links && uploadedTargetFixture_ &&
            links->action == LinkAction::create && links->targets.size() == 1) {
            const auto& expected = links->targets.front();
            const auto current = uploadedTargetFixture_(links->identity, expected.handle);
            result.links.emplace();
            result.linkAction = links->action;
            result.linkCount = 1;
            if (current && !current->publicHandle && current->parent == expected.parent && current->name == expected.name) {
                result.links->result = {AccountStatus::success};
                result.links->completed = 1;
                const std::string_view link = "https://example.test/created-only";
                result.links->links.emplace_back(std::as_bytes(std::span(link)));
            } else {
                // processLinks returns API_ENOENT if the approved node was renamed.
                result.links->result = {AccountStatus::sdkError, -9};
            }
            result.action = result.links->result;
            QMetaObject::invokeMethod(this, [this, result = std::move(result)]() mutable {
                finish(Action::links, std::move(result), {});
            }, Qt::QueuedConnection);
            return;
        }
        // The desktop test target can exercise the real per-account workers without a remote session.
        if (action == Action::upload && treeFixture_ && !record->file.tree.empty()) {
            if (members && meter) {
                std::int64_t received = 0;
                int shown = 0;
                for (std::size_t i = 0; i < record->file.tree.size(); ++i) {
                    const auto& entry = record->file.tree[i];
                    if (entry.directory) continue;
                    if (++shown > 2) break;
                    const auto total = entry.part.bytes;
                    const mega_service::DownloadProgress sample{total / static_cast<std::int64_t>(i + 1), total, 524288};
                    members->update(i, &sample);
                    members->grant(i, std::max(1, connections / 2));
                    received += sample.transferredBytes;
                }
                meter->update({received, record->file.part.bytes, 1048576});
            }
            result.upload = treeFixture_(*record, result.receipts, checkpoint, stop);
            result.action = result.upload->result;
            QMetaObject::invokeMethod(this, [this, action, result = std::move(result)]() mutable {
                finish(action, std::move(result), {});
            }, Qt::QueuedConnection);
            return;
        }
        if (action == Action::upload && uploadFixture_) {
            const bool ok = uploadFixture_(file, stop);
            result.action.status = ok ? AccountStatus::success :
                stop.stop_requested() ? AccountStatus::cancelled : AccountStatus::sdkError;
            result.upload.emplace();
            result.upload->result = result.action;
            result.upload->sessionOpen = true;
            result.upload->bytes = record->file.uploadBytes();
            result.upload->disposition = ok ? mega_service::UploadDisposition::published :
                                              mega_service::UploadDisposition::none;
            QMetaObject::invokeMethod(this, [this, action, result = std::move(result)]() mutable {
                finish(action, std::move(result), {});
            }, Qt::QueuedConnection);
            return;
        }
#endif
        try {
            if (!email.isEmpty()) {
                id = accountKey(QString::fromUtf8(email));
            }
            if (action == Action::restore) {
                email.fill('\0');
            }
            if (backend_->open(downloads_)) {
                auto& session = *backend_->session;
                const auto sessionId = sessionKey(id);
                const platform::CredentialId credential{platform::CredentialKind::megaSession, bytesOf(sessionId)};
                bool createdDestination = false;
                switch (action) {
                case Action::signIn:
                    result.action = session.login(bytesOf(email), bytesOf(password), bytesOf(pin), stop);
                    break;
                case Action::restore:
                    result.action = session.restoreSession(credential, stop);
                    break;
                case Action::save:
                    result.action = session.saveSession(credential);
                    break;
                case Action::refresh:
                case Action::loadMore:
                case Action::browse:
                    result.action.status = AccountStatus::success;
                    break;
                case Action::storage:
                    result.storage = session.storage(stop);
                    result.action = result.storage->result;
                    break;
                case Action::editNode:
                    if (!edit || edit->identity != session.identity()) {
                        result.action.status = AccountStatus::expiredSession;
                        break;
                    }
                    result.renamed = edit->handle.has_value();
                    result.action = edit->handle
                        ? session.renameNode(edit->parent, *edit->handle, edit->expected.toStdString(),
                                             edit->name.toStdString(), stop)
                        : session.createFolder(edit->parent, edit->name.toStdString(), stop);
                    break;
                case Action::links:
                    if (!links || links->identity != session.identity()) {
                        result.action.status = AccountStatus::expiredSession;
                        break;
                    }
                    result.linkAction = links->action;
                    if (links->drive) {
                        result.links = session.changeDriveLinks(*links->drive, stop);
                    } else {
                        result.linkCount = links->targets.size();
                        result.links = session.manageLinks(links->action, links->targets, stop);
                    }
                    result.action = result.links->result;
                    if (!links->drive && links->action == LinkAction::revoke) {
                        for (std::size_t i = 0; i < result.links->completed; ++i)
                            result.revokedNodes.append(links->targets[i].handle);
                    }
                    break;
                case Action::upload: {
                    const auto observe = [meter](const mega_service::DownloadProgress& update) {
                        if (meter) meter->update(update);
                    };
                    if (record->identity != session.identity()) {
                        result.action.status = AccountStatus::expiredSession;
                        break;
                    }
                    // Never switch the proxy on a shared SDK while concurrent jobs are running.
                    using mega_service::detail::Traffic;
                    mega_service::detail::TrafficScope uploadScope(Traffic::upload);
                    const auto pinnedRoute = session.pinUploadRoute();
                    std::unique_ptr<QTemporaryDir> uploadCache;
                    std::unique_ptr<mega_service::MegaAccountSession> isolated;
                    if (!pinnedRoute) {
                        uploadCache = std::make_unique<QTemporaryDir>();
                        result.action = {AccountStatus::sdkError};
                        if (uploadCache->isValid()) {
                            isolated = std::make_unique<mega_service::MegaAccountSession>(
                                std::filesystem::path{uploadCache->path().toStdU16String()});
                            result.action = isolated->openUploadSession(session, record->identity, stop);
                        }
                        if (result.action.status != AccountStatus::success) {
                            result.upload.emplace();
                            result.upload->result = result.action;
                            result.upload->sessionOpen = session.isOpen();
                            break;
                        }
                    }
                    auto& uploader = isolated ? *isolated : session;
                    const auto& item = record->file;
                    auto parent = record->destination;
                    if (!item.remoteDirectory.empty()) {
                        const auto resolved = uploader.ensureUploadFolder(parent, item.remoteDirectory, stop, &paused_,
                                                                         result.receipts.empty());
                        createdDestination = resolved.created;
                        if (!resolved.handle) {
                            result.action = resolved.result;
                            result.upload.emplace();
                            result.upload->result = result.action;
                            result.upload->sessionOpen = uploader.isOpen();
                            break;
                        }
                        parent = *resolved.handle;
                    }
                    mega_service::UploadRecovery recovery{minimum, [this, record](int attempt, std::int64_t speed) {
                        QMetaObject::invokeMethod(this, [this, record, attempt, speed] {
                            if (!uploading_ || !uploadRecord_ || uploadRecord_->id != record->id) return;
                            reconnectAttempt_ = attempt;
                            reconnectSpeed_ = speed;
                            reconnectDetail_ = tr("Reconnection attempts") + QStringLiteral(" / ") + QString::number(attempt) +
                                QStringLiteral(" / ") + QLocale{}.formattedDataSize(speed) + QStringLiteral("/s");
                            if (!paused_.load()) message_ = reconnectDetail_;
                            emit stateChanged();
                        }, Qt::QueuedConnection);
                    }, [this, record](int limit) {
                        QMetaObject::invokeMethod(this, [this, record, limit] {
                            if (!uploading_ || !uploadRecord_ || uploadRecord_->id != record->id || limit < 0 || limit == uploadSlots_) return;
                            uploadSlots_ = limit;
                            peakSlots_ = std::max(peakSlots_, limit);
                            emit stateChanged();
                        }, Qt::QueuedConnection);
                    }};
                    recovery.connections = connectionsMeter;
                    recovery.trace = [this](mega_service::UploadEvent event) {
                        QMetaObject::invokeMethod(this, [this, event] {
                            if (preferences_) preferences_->diagnostics()->uploadActivity(event);
                        }, Qt::QueuedConnection);
                    };
                    if (members) {
                        recovery.memberProgress = [members](std::size_t i, const auto* p) { members->update(i, p); };
                        recovery.memberConnections = [members](std::size_t i) {
                            std::lock_guard guard(members->mutex);
                            return members->active.at(i).connections;
                        };
                        recovery.memberSlots = [members](std::size_t i, int count) { members->grant(i, count); };
                    }
                    if (saved.valid()) recovery.checkpoints = saved.get().checkpoints;
                    if (item.remote) {
                        result.upload = uploader.importPublic(grant, parent, stop);
                    } else if (generated) {
                        result.upload = uploader.uploadFile(std::filesystem::path{file.toStdU16String()}, parent, stop,
                            std::chrono::hours{24}, std::move(observe), &paused_, connections, bandwidth, std::nullopt,
                            nullptr, std::move(recovery));
                    } else if (!item.tree.empty()) {
                        result.upload = uploader.uploadTree(item.source, item.tree, item.part.bytes,
                            parent, stop, std::move(observe), &paused_, connections, bandwidth, previews,
                            &result.receipts, std::move(checkpoint), std::move(recovery), item.remoteRoot, capacity.get());
                    } else {
                        result.upload = uploader.uploadFile(item.source, parent, stop,
                            std::chrono::hours{24}, std::move(observe), &paused_, connections, bandwidth,
                            item.part, previews, std::move(recovery),
                            record->publishedFile() ? std::optional{record->receipts.front()} : std::nullopt,
                            std::move(checkpoint));
                    }
                    result.action = result.upload->result;
                    // Publishing a link is a separate, optional operation. Never retry completed bytes
                    // or share anything except the exact file or folder created for this job.
                    if (record->shareAfterUpload && result.upload->sessionOpen && !stop.stop_requested() &&
                        result.upload->disposition == mega_service::UploadDisposition::published &&
                        result.upload->node && uploader.identity() == record->identity) {
                        const auto& node = *result.upload->node;
                        const auto expected = video::uploadName(item).toStdString();
                        if (node.displayName == expected) {
                            const mega_service::LinkTarget target{parent, node.handle, expected, {}};
                            auto link = uploader.manageLinks(LinkAction::create, std::span(&target, 1), stop);
                            if (link.result.status == AccountStatus::success && link.links.size() == 1) {
                                result.shared = {record->identity, node.handle,
                                    std::make_shared<platform::Secret>(std::move(link.links.front()))};
                            } else if (link.result.status == AccountStatus::expiredSession) {
                                result.upload->sessionOpen = false;
                            }
                        }
                    }
                    break;
                }
                case Action::signOut:
                    result.action = session.localSignOut(stop);
                    break;
                }
                email.fill('\0');
                password.fill('\0');
                pin.fill('\0');

                const bool uploadChangedFolder = result.upload && result.upload->sessionOpen &&
                    (createdDestination || !result.receipts.empty() ||
                     result.upload->disposition != mega_service::UploadDisposition::none);
                const bool changedLinks = result.links && session.isOpen() && !stop.stop_requested() &&
                    (result.linkAction == LinkAction::create || result.linkAction == LinkAction::revoke);
                if ((result.action.status == AccountStatus::success || uploadChangedFolder || changedLinks) &&
                    (action != Action::links || changedLinks) &&
                    action != Action::save && action != Action::signOut && action != Action::storage &&
                    (action != Action::upload || lastFile)) {
                    if (authenticating) {
                        const auto checked = admitAccount(session, id, expectedIdentity, stop,
                            action == Action::signIn && rememberSession, result.savedSession);
                        if (checked.status != AccountStatus::success) {
                            // A rejected password login owns a new server session.
                            // A restored token may still be in use by another client.
                            if (action == Action::signIn) session.endTemporarySession();
                            result.action = result.listing.emplace(checked);
                        } else result.sessionOpen = true;
                    } else if (action == Action::refresh) {
                        result.listing = session.fetchNodes(stop);
                    }
                    if (!result.listing || result.listing->status == AccountStatus::success) {
                        const auto start = action == Action::loadMore ? offset : 0;
                        auto page = requested.empty() ? session.listRootPage(start, pageSize, stop) :
                                                        session.listFolderPage(requested.back().handle, start, pageSize, stop);
                        result.listing = page.result;
                        result.nextOffset = page.nextOffset;
                        result.path = std::move(requested);
                        if (page.folder) {
                            result.folder = page.folder->handle;
                        }
                        result.nodes.reserve(page.nodes.size());
                        const QLocale locale;
                        for (const auto& node : page.nodes) {
                            const bool isFolder = node.kind == mega_service::RemoteNodeKind::folder;
                            result.nodes.push_back({node.handle, QString::fromStdString(node.displayName),
                                isFolder ? tr("Folder") : locale.formattedDataSize(node.bytes), isFolder,
                                node.publicHandle, node.activeLink});
                        }
                    }
                    // Refresh once per batch. A failed cache update must never turn a published upload into a failure.
                    if (result.listing && result.listing->status == AccountStatus::success && !stop.stop_requested() &&
                        (action == Action::signIn || action == Action::restore || action == Action::refresh ||
                         action == Action::upload || action == Action::editNode || changedLinks)) {
                        try {
                            result.storage = session.storage(stop);
                            if (result.storage->result.status == AccountStatus::success) {
                                if (const auto treeSnapshot = session.snapshot(stop)) {
                                    if (location.persistent()) {
                                        result.snapshot = location.replace(*result.storage, *treeSnapshot, stop);
                                    } else {
                                        result.temporaryView = cache::Location::temporary(*result.storage, *treeSnapshot, stop);
                                        if (result.temporaryView.valid()) result.snapshot = result.temporaryView.read();
                                    }
                                }
                            }
                        } catch (const std::exception&) {}
                        result.cacheFailed = !result.snapshot && !stop.stop_requested();
                    }
                }
            }
        } catch (const std::exception&) {
            if (result.action.status == AccountStatus::success) {
                result.listing = mega_service::AccountResult{AccountStatus::sdkError};
            } else {
                result.action.status = AccountStatus::sdkError;
            }
        }
        if (backend_->session && result.sessionOpen != false) {
            result.sessionOpen = backend_->session->isOpen();
            result.identity = backend_->session->identity();
        }
        // Release the native worker and temporary SDK database when no session survives.
        if (action == Action::signOut || (action != Action::upload && result.sessionOpen == false)) {
            backend_->session.reset();
            backend_->cache.reset();
        }
        email.fill('\0');
        password.fill('\0');
        pin.fill('\0');
        QMetaObject::invokeMethod(this, [this, action, result = std::move(result), id = std::move(id)]() mutable {
            finish(action, std::move(result), std::move(id));
        }, Qt::QueuedConnection);
    }));
}

std::shared_future<bool> AccountController::reportUpload(Result& result, UploadRecord original, bool published,
                                                         bool cancelled, QString detail)
{
    if (published && result.upload->receiptFailed)
        detail = UploadQueue::tr("Changes to the upload list could not be saved.");
    if (published && result.localFileKept) {
        if (!detail.isEmpty()) detail += QStringLiteral(" / ");
        detail += original && !original->file.tree.empty()
            ? QCoreApplication::translate("UploadOptions", "Local folder kept")
            : QCoreApplication::translate("UploadOptions", "Local file kept");
        message_ = detail;
    }
    if (published && original && original->shareAfterUpload && !result.shared.url) {
        if (!detail.isEmpty()) detail += QStringLiteral(" / ");
        detail += tr("The upload completed but the link could not be created.");
        message_ = detail;
    }
    if (!reconnectDetail_.isEmpty()) {
        if (published && detail.isEmpty()) detail = QLocale{}.formattedDataSize(result.upload->bytes);
        if (!detail.isEmpty()) detail += QStringLiteral(" / ");
        detail += reconnectDetail_;
    }
    if (!signedIn_) result.shared = {};
    UploadSummary summary;
    if (original) {
        // This is the human-readable source in the optional encrypted report.
        summary.folder = !original->file.tree.empty();
        summary.video = original->file.video ? original->file.video : result.video;
        const auto prefix = summary.video ? QString::fromStdString(summary.video->labels) : QString{};
        summary.localPath = prefix + QDir::toNativeSeparators(QString::fromStdU16String(original->file.source.u16string()));
        summary.account = accountName_;
        summary.identity = original->identity;
        summary.destination = uploadPath(original->folder, uploadName_);
        summary.bytes = original->file.uploadBytes();
    }
    if (published && result.upload->node) {
        const auto& node = *result.upload->node;
        summary.handle = QString::fromStdString(mega_service::MegaAccountSession::encodeNodeHandle(node.handle));
        if (original && !node.displayName.empty())
            summary.destination = uploadPath(original->folder, QString::fromStdString(node.displayName));
    }
    std::shared_future<bool> saved;
    std::shared_ptr<UploadCommit> handoff;
    if (original && queue_->trackResults_) {
        handoff = std::make_shared<UploadCommit>();
        handoff->id = original->id;
        saved = handoff->stored.get_future().share();
    }
    emit uploadEnded(uploadName_, published ? result.upload->bytes : 0, published, cancelled,
                     peakSlots_, detail, std::move(result.shared), published ? UploadRecord{} : std::move(original),
                     std::move(summary), std::move(handoff));
    return saved;
}

void AccountController::finish(Action action, Result result, QByteArray credentialId)
{
    // The SDK callback holds the manifest from the start. Only the current
    // GUI-owned consent may authorize removing a file after publication.
    if (action == Action::upload && !cleanupFinal_ && result.upload && uploadRecord_ &&
        result.upload->disposition == mega_service::UploadDisposition::published &&
        !uploadRecord_->file.removeVersion.empty()) {
        cleanupFinal_ = true;
        const auto current = uploadRecord_;
        const auto token = stop_.get_token();
        const bool confirmed = !shuttingDown_ && !token.stop_requested() &&
            result.action.status == AccountStatus::success && !result.upload->receiptFailed &&
            !result.journalFailed && result.upload->node && !current->publishedFile() &&
            result.upload->bytes == current->file.part.bytes && result.uploadVersion == current->file.removeVersion &&
            (current->file.tree.empty()
                ? result.upload->node->kind == mega_service::RemoteNodeKind::file &&
                  result.upload->node->bytes == current->file.part.bytes
                : result.upload->node->kind == mega_service::RemoteNodeKind::folder &&
                  result.receipts.size() == current->file.tree.size() &&
                  std::ranges::find(result.receipts, mega_service::pendingMember) == result.receipts.end() &&
                  result.receipts.front() == result.upload->node->handle);
        result.localFileKept = true;
        if (confirmed) {
            emit stateChanged();
            pool_.start([this, current, token, saved = std::move(cleanupSaved_),
                         result = std::move(result), id = std::move(credentialId)]() mutable {
                try {
                    if (saved.valid()) static_cast<void>(saved.get());
                    result.localFileKept = !cleanup::removePublished(current->file, true, token);
                } catch (const std::exception&) { result.journalFailed = true; }
                QMetaObject::invokeMethod(this, [this, result = std::move(result), id = std::move(id)]() mutable {
                    finish(Action::upload, std::move(result), std::move(id));
                }, Qt::QueuedConnection);
            });
            return;
        }
    }
    if (preferences_) preferences_->diagnostics()->account(static_cast<int>(action),
        static_cast<int>(result.action.status), result.action.sdkError);
    if (action == Action::upload) {
        const bool published = result.upload && result.upload->disposition == mega_service::UploadDisposition::published;
        if (shuttingDown_) {
            // The SDK confirmed publication before it observed the stop request.
            // Retain the full destination even if the UI is already closing.
            std::shared_future<bool> saved;
            if (published) saved = reportUpload(result, std::move(uploadRecord_), true, false, {});
            queue_->finished(this, published, false, {}, std::move(saved));
            uploadRecord_.reset();
        }
        uploadConnections_ = -1;
        connectionMeter_.reset();
        uploadMeter_.reset();
        folderMeters_.reset();
        memberRows_.clear();
        if (!uploadMembers_.isEmpty()) {
            ++memberRevision_;
            uploadMembers_.clear();
            emit uploadMembersChanged();
        }
        uploadRate_ = 0;
        emit progressChanged();
    }
    if (shuttingDown_) {
        return;
    }
    busy_ = false;
    managingLinks_ = false;
    uploading_ = false;
    const bool success = result.action.status == AccountStatus::success;
    if (action == Action::signIn || action == Action::restore) {
        signedIn_ = success;
        loginTimedOut_ = result.action.status == AccountStatus::timedOut;
        mfaRequired_ = !success && (result.action.status == AccountStatus::mfaRequired ||
                                   (action == Action::signIn && mfaRequired_));
        if (success) {
            credentialId_ = std::move(credentialId);
            excluded_ = QSettings{}.value(QStringLiteral("allocationExcluded/") +
                QString::fromLatin1(credentialId_), excluded_).toBool();
        }
    }
    message_ = displayFailure(result.action.status, result.action.credentialStatus);
    if (result.identity) identity_ = result.identity;
    // A second file may have joined after this worker was submitted. Only the
    // final batch refresh may replace the shared account's quota and tree.
    if (action == Action::upload && (parallelOwner_ || refreshAfterBatch_)) {
        result.storage.reset();
        result.snapshot.reset();
        result.listing.reset();
    }
    if (result.snapshot) {
        if (result.temporaryView.memory) cacheLocation_ = std::move(result.temporaryView);
        snapshot_ = result.snapshot;
        emit contentsUpdated();
    }
    if (result.storage && result.storage->result.status == AccountStatus::success) {
        available_ = result.storage->available;
        used_ = result.storage->used;
        capacity_ = result.storage->capacity;
        identity_ = result.storage->identity;
    } else if (action == Action::upload && uploadRecord_) {
        // The SDK refreshes storage at batch boundaries. Debit each publication
        // before finished() releases its reservation, including one part or subtree.
        if (result.upload && result.upload->disposition == mega_service::UploadDisposition::published) {
            const auto bytes = uploadRecord_->remainingBytes();
            auto& owner = parallelOwner_ ? *parallelOwner_ : *this;
            if (owner.available_ >= 0) owner.available_ -= std::min(owner.available_, bytes);
            if (owner.used_ >= 0) owner.used_ = bytes <= std::numeric_limits<std::int64_t>::max() - owner.used_ ? owner.used_ + bytes : -1;
        } else if ((!uploadRecord_->file.tree.empty() && !result.sourceChanged) ||
                   (result.upload && result.upload->disposition != mega_service::UploadDisposition::none)) {
            // A partial tree or unconfirmed write can consume space. Require a fresh check.
            auto& owner = parallelOwner_ ? *parallelOwner_ : *this;
            owner.used_ = owner.available_ = -1;
        }
    }
    if (action == Action::editNode) {
        if (success) message_ = result.renamed ? tr("Name changed.") : tr("Folder created.");
        else if (result.action.status == AccountStatus::invalidInput) message_ = tr("Invalid file or folder name.");
        else if (result.action.nodeIssue() == mega_service::NodeIssue::nameTaken)
            message_ = tr("This folder already contains an item with that name.");
        else if (result.action.nodeIssue() == mega_service::NodeIssue::unavailable)
            message_ = tr("The destination folder is unavailable.");
    }
    if (result.links) {
        const auto& outcome = *result.links;
        const bool revoke = result.linkAction == LinkAction::revoke;
        if (success && revoke) {
            message_ = outcome.completed == 1 ? tr("Public link revoked.") :
                tr("Links revoked") + QStringLiteral(" / ") + QString::number(outcome.completed);
        } else if (success && result.driveLinks) {
            message_ = tr("Links created") + QStringLiteral(" / ") + QString::number(outcome.completed);
        } else if (success && outcome.links.empty()) {
            message_ = tr("No active public links.");
        } else if (success) {
            QStringList text;
            text.reserve(outcome.links.size());
            for (const auto& link : outcome.links) {
                const auto bytes = link.bytes();
                text.append(QString::fromUtf8(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            }
            if (result.deliverUploadLink) {
                const bool copied = text.size() == 1 && result.deliverUploadLink(text.front());
                message_ = copied ? QString{} :
                    tr("Links created") + QStringLiteral(" / ") + QString::number(outcome.completed);
            } else {
                if (!result.work || AppClipboard::current(result.work))
                    AppClipboard::copyPublicLinks(text.join(QStringLiteral("\n\n")), text.size());
                message_.clear();
            }
        } else {
            if (result.action.nodeIssue() == mega_service::NodeIssue::unavailable)
                message_ = tr("The selected item has changed. Refresh and try again.");
            if ((revoke || result.linkAction == LinkAction::create) &&
                !(result.deliverUploadLink && !outcome.completed &&
                  result.action.nodeIssue() == mega_service::NodeIssue::unavailable))
                message_ += QStringLiteral("  ") + tr("%1 of %2").arg(outcome.completed).arg(result.linkCount)
                    + QStringLiteral(" / ") + tr("Some changes may already be visible. Refresh before trying again.");
        }
    }
    // A user publishing from Transfers or History cannot see the account's
    // status line. Forward the failure in place without exposing a stale link.
    if (result.deliverUploadLink && (!success || !result.links || result.links->links.size() != 1))
        result.deliverUploadLink({});
    if (success && action == Action::save) {
        message_ = tr("Session saved in the system credential store.");
    }
    if (!result.revokedNodes.empty()) emit linksInvalidated(identity_, result.revokedNodes);
    if (action == Action::signOut || result.sessionOpen == false || result.action.status == AccountStatus::expiredSession ||
        (result.listing && result.listing->status == AccountStatus::expiredSession) ||
        (result.upload && !result.upload->sessionOpen)) {
        if (identity_ && !result.idleRelease) emit linksInvalidated(identity_, {});
        if (result.sessionOpen == false || action == Action::signOut) needsShutdown_ = false;
        onDemandSession_ = false;
        signedIn_ = false;
        available_ = used_ = capacity_ = -1;
        identity_ = 0;
        if (result.idleRelease) message_.clear();
        else clearTemporaryDrive();
        credentialId_.clear();
        path_.clear();
        currentFolder_.reset();
        cloudRoot_.reset();
        clearNodes();
    }
    if (result.listing && signedIn_) {
        if (result.listing->status == AccountStatus::success) {
            if (action != Action::loadMore) {
                clearNodes();
            }
            path_ = std::move(result.path);
            currentFolder_ = result.folder;
            if (path_.empty()) cloudRoot_ = result.folder;
            appendNodes(std::move(result.nodes), result.nextOffset);
        } else {
            const auto failure = displayFailure(result.listing->status, result.listing->credentialStatus);
            message_ = result.links ? message_ + QStringLiteral("  ") + failure : failure;
        }
    }
    if (result.upload) {
        using mega_service::UploadDisposition;
        const auto staged = QString::fromStdString(result.upload->stagingName);
        switch (result.upload->disposition) {
        case UploadDisposition::published:
            message_ = tr("File uploaded.");
            break;
        case UploadDisposition::staged:
            message_ = result.upload->targetOverridden ?
                           tr("MEGA moved the uploaded file to the Rubbish Bin as %1.").arg(staged) :
                           tr("The uploaded file remains in this folder as %1.").arg(staged);
            break;
        case UploadDisposition::unknown:
            message_ = result.upload->targetOverridden ?
                tr("The upload was redirected. Check the MEGA Rubbish Bin for %1 before retrying.").arg(staged) :
                staged.isEmpty() ? tr("MEGA could not confirm the upload. Refresh before retrying.") :
                tr("MEGA could not confirm the upload. Check this folder for %1 before retrying.").arg(staged);
            break;
        case UploadDisposition::none:
            if (result.action.nodeIssue() == mega_service::NodeIssue::nameTaken) {
                message_ = tr("A file or folder with that name already exists at the destination.");
            } else if (result.action.nodeIssue() == mega_service::NodeIssue::unavailable) {
                message_ = tr("The destination folder is unavailable.");
            } else if (result.action.nodeIssue() == mega_service::NodeIssue::noSpace) {
                message_ = tr("No account has enough free space.");
            } else if (result.action.status == AccountStatus::invalidInput && uploadRecord_ && uploadRecord_->file.remote) {
                message_ = UploadQueue::tr("Could not read the MEGA links.");
            } else if (result.action.status == AccountStatus::invalidInput) {
                message_ = tr("Choose a regular local file with a valid name for this folder.");
            }
            break;
        }
    }
    if (action == Action::refresh && !afterRefresh_.isEmpty()) {
        const auto report = std::exchange(afterRefresh_, QString{});
        message_ = success && result.listing && result.listing->status == AccountStatus::success
            ? report : report + QStringLiteral(" / ") + message_;
    }
    if (success && result.savedSession) {
        const auto& saved = *result.savedSession;
        if (!message_.isEmpty()) message_ += QStringLiteral(" / ");
        message_ += saved.status == AccountStatus::success ?
            tr("Session saved in the system credential store.") : displayFailure(saved.status, saved.credentialStatus);
    }
    if (result.cacheFailed) message_ += QStringLiteral("  ") + tr("Could not update the local copy.");
    if (action == Action::upload) {
        if (result.journalFailed || (result.upload && result.upload->receiptFailed))
            message_ = UploadQueue::tr("Changes to the upload list could not be saved.");
        else if (result.upload && result.upload->treeConflict)
            message_ = tr("The folder in MEGA has changed. Check its contents before resuming.");
        else if (result.importUnavailable) message_ = UploadQueue::tr("Could not read the MEGA links.");
        else if (result.stagingFailed) message_ = tr("Some files could not be read.");
        else if (result.sourceChanged) message_ = tr("The source file or folder has changed.");
        else if (uploadRecord_ && !uploadRecord_->file.tree.empty() && !success)
            message_ += QStringLiteral("  ") + tr("Some items may already be in the destination folder.");
        if (result.sourceChanged && uploadRecord_ && uploadRecord_->restored && !stop_.stop_requested())
            emit queue_->recoveryFailed({}, uploadName_, message_);
        auto original = std::move(uploadRecord_);
        const bool published = result.upload &&
            result.upload->disposition == mega_service::UploadDisposition::published;
        if (!published && original && result.receipts != original->receipts) {
            auto updated = std::make_shared<SavedUpload>(*original);
            updated->receipts = std::move(result.receipts);
            original = std::move(updated);
        }
        const bool cancelled = result.action.status == AccountStatus::cancelled;
        const bool interrupted = !published && !signedIn_ && !stop_.stop_requested();
        const bool uncertain = result.upload && !published &&
            result.upload->disposition != mega_service::UploadDisposition::none;
        if (restartRequested_ && cancelled && !published && !uncertain && queue_->restartActive(this, original)) {
            emit stateChanged();
            return;
        }
        std::shared_future<bool> saved;
        if (!interrupted) {
            saved = reportUpload(result, std::move(original), published, cancelled,
                                 !published && (!cancelled || uncertain) ? message_ : QString{});
        }
        queue_->finished(this, published, interrupted, interrupted ? std::move(original) : UploadRecord{},
                         std::move(saved), result.sourceChanged);
    }
    if (signedIn_ && identity_ && (action == Action::signIn || action == Action::restore || action == Action::refresh) &&
        result.listing && result.listing->status == AccountStatus::success) emit driveReady(identity_);
    emit stateChanged();
    if (action == Action::refresh)
        emit refreshFinished(success && signedIn_ && result.listing && result.listing->status == AccountStatus::success &&
                             result.snapshot && result.snapshot->identity == identity_ && !result.cacheFailed,
                             result.action.status == AccountStatus::expiredSession ||
                             (result.listing && result.listing->status == AccountStatus::expiredSession));
    if (result.driveLinks) {
        const auto count = result.links ? result.links->completed : 0;
        emit driveLinksFinished(success && count == result.linkCount && !result.cacheFailed &&
            (!result.listing || result.listing->status == AccountStatus::success), static_cast<int>(count));
    }
}

void AccountController::clearNodes()
{
    beginResetModel();
    nodes_.clear();
    nextOffset_.reset();
    endResetModel();
}

void AccountController::appendNodes(std::vector<VisibleNode> nodes, std::optional<std::size_t> nextOffset)
{
    nextOffset_ = nextOffset;
    if (!nodes.empty()) {
        const auto first = rowCount();
        beginInsertRows({}, first, first + static_cast<int>(nodes.size()) - 1);
        for (auto& node : nodes) {
            nodes_.push_back(std::move(node));
        }
        endInsertRows();
    }
}

} // namespace mb2::desktop
