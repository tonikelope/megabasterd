#include "mega/sdk_audit.hpp"
#include "mega/upload_tree.hpp"
#include "mega/upload_checkpoint_pump.hpp"
#include "mega/sdk_path.hpp"
#include "mega/private_download.hpp"
#include "mega/transfer_wait.hpp"
#include "mega/sdk_slot_window.hpp"
#include "mega/upload_cancellation.hpp"
#include "mega/upload_channels.hpp"
#include "mega/mega_account.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "mega/drive_batch.hpp"
#include "mega/drive_links.hpp"
#include "mega/import_tree.hpp"
#include "mega/public_link.hpp"
#include <unordered_set>
#include "mega/sdk_download_listener.hpp"

#include <megaapi.h>
#ifdef MEGA_USE_WSUPLOAD
#include <mega/transfer_activity.h>
#endif

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <random>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mb2::mega_service {
namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr std::size_t maxPageSize = 512;
constexpr std::size_t maxNodeOffset =
    static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::uint64_t maxNodeHandle = (std::uint64_t{1} << 48) - 1;

enum class SessionState { signedOut, authenticated, nodesReady };

struct WipeCString {
    void operator()(char *data) const noexcept {
        volatile char *bytes = data;
        for (std::size_t index = 0; bytes[index] != '\0'; ++index) {
            bytes[index] = '\0';
        }
        delete[] data;
    }
};

using SensitiveCString = std::unique_ptr<char[], WipeCString>;

SensitiveCString copySecret(std::string_view value) {
    SensitiveCString result(new char[value.size() + 1]);
    std::ranges::copy(value, result.get());
    result[value.size()] = '\0';
    return result;
}

bool validCString(std::string_view text) {
    return !text.empty() && text.find('\0') == std::string_view::npos;
}

std::string uploadName(const fs::path &filename) {
    try {
        // On POSIX, the native path can contain bytes that will not decode as UTF-8.
        (void)filename.u16string();
        return uploadBaseName(filename);
    } catch (const fs::filesystem_error &) {
        return {};
    } catch (const std::range_error &) {
        return {};
    }
}

bool nodeHandleValid(std::uint64_t handle) { return handle < maxNodeHandle; }

RemoteNode remoteNode(mega::MegaNode &node) {
    const auto kind = node.isFile()     ? RemoteNodeKind::file
                      : node.isFolder() ? RemoteNodeKind::folder
                                        : RemoteNodeKind::other;
    const auto *name = node.getName();
    RemoteNode item{node.getHandle(), kind, name ? name : "", node.getSize()};
    if (node.isExported()) {
        item.publicHandle = node.getPublicHandle();
        item.activeLink = nodeHandleValid(*item.publicHandle) && !node.isExpired() && !node.isTakenDown();
    }
    return item;
}

std::string uploadStagingName() {
    std::random_device random;
    std::uniform_int_distribution<unsigned int> hexDigit(0, 15);
    std::string name = ".megabasterd2-upload-";
    for (int digit = 0; digit < 32; ++digit) {
        name.push_back("0123456789abcdef"[hexDigit(random)]);
    }
    return name;
}

class UploadSnapshot {
  public:
    UploadSnapshot(const fs::path &cache, const std::string &name) {
        std::error_code error;
        auto candidate = cache / name;
        if (fs::create_directory(candidate, error)) {
            directory_ = std::move(candidate);
            file_ = directory_ / "file";
            thumbnail_ = directory_ / "thumbnail.jpg";
            preview_ = directory_ / "preview.jpg";
        }
    }

    ~UploadSnapshot() {
        if (!directory_.empty()) {
            std::error_code error;
            fs::remove(thumbnail_, error);
            fs::remove(preview_, error);
            fs::remove(file_, error);
            fs::remove(directory_, error);
        }
    }

    UploadSnapshot(const UploadSnapshot &) = delete;
    UploadSnapshot &operator=(const UploadSnapshot &) = delete;

    const fs::path &file() const { return file_; }
    const fs::path &thumbnail() const { return thumbnail_; }
    const fs::path &preview() const { return preview_; }

  private:
    fs::path directory_;
    fs::path file_, thumbnail_, preview_;
};

bool validSession(std::span<const std::byte> token) {
    return !token.empty() && token.size() <= platform::maxCredentialBytes &&
           std::ranges::all_of(token, [](std::byte value) {
               const auto byte = std::to_integer<unsigned char>(value);
               return byte > 0x20 && byte < 0x7f;
           });
}

std::string cachePath(const fs::path &directory) {
    if (!directory.is_absolute() ||
        directory.native().find(fs::path::value_type{}) != fs::path::string_type::npos) {
        return {};
    }
    std::error_code error;
    const auto canonical = fs::canonical(directory, error);
    if (error || canonical == canonical.root_path()) {
        return {};
    }
    const auto status = fs::status(canonical, error);
    if (error || !fs::is_directory(status)) {
        return {};
    }
#ifndef _WIN32
    constexpr auto shared = fs::perms::group_all | fs::perms::others_all;
    if ((status.permissions() & shared) != fs::perms::none) {
        return {};
    }
#endif
    return sdkPath(canonical);
}

Clock::time_point deadlineFor(std::chrono::milliseconds timeout) {
    const auto now = Clock::now();
    const auto maxWait =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now);
    return now + std::min(timeout, maxWait);
}

AccountResult stopped(core::StopToken stop) {
    return {stop.stop_requested() ? AccountStatus::cancelled : AccountStatus::timedOut};
}

AccountResult nativeResult(int code) {
    switch (code) {
    case mega::MegaError::API_OK:
        return {AccountStatus::success};
    case mega::MegaError::API_EARGS:
        return {AccountStatus::invalidInput, code};
    case mega::MegaError::API_EMFAREQUIRED:
        return {AccountStatus::mfaRequired, code};
    case mega::MegaError::API_ESID:
        return {AccountStatus::expiredSession, code};
    default:
        return {AccountStatus::sdkError, code};
    }
}

struct SourceStamp {
    std::int64_t bytes;
    std::int64_t seconds;
    std::int64_t nanoseconds;
    bool operator==(const SourceStamp &) const = default;
};

std::optional<SourceStamp> uploadSourceStamp(std::FILE *source) {
#ifdef _WIN32
    struct __stat64 info{};
    if (_fstat64(_fileno(source), &info) == 0 && info.st_size >= 0) {
        return SourceStamp{info.st_size, info.st_mtime, 0};
    }
#else
    struct stat info{};
    if (fstat(fileno(source), &info) == 0 && info.st_size >= 0) {
#ifdef __APPLE__
        const auto modified = info.st_mtimespec;
#else
        const auto modified = info.st_mtim;
#endif
        return SourceStamp{info.st_size, modified.tv_sec, modified.tv_nsec};
    }
#endif
    return std::nullopt;
}

AccountResult vaultResult(platform::CredentialStatus status) {
    if (status == platform::CredentialStatus::success) {
        return {AccountStatus::success};
    }
    return {status == platform::CredentialStatus::invalidInput ? AccountStatus::invalidInput
                                                               : AccountStatus::credentialFailure,
            0, status};
}

class AccountRequest final : public mega::MegaRequestListener {
  public:
    platform::Secret webLink;
    std::string email;
    std::int64_t used = -1, capacity = -1;
    std::uint64_t created = mega::INVALID_HANDLE;
    void onRequestFinish(mega::MegaApi *, mega::MegaRequest *request, mega::MegaError *error) override {
        {
            std::lock_guard lock(mutex_);
            if (error->getErrorCode() == mega::MegaError::API_OK && request &&
                request->getType() == mega::MegaRequest::TYPE_ACCOUNT_DETAILS) {
                std::unique_ptr<mega::MegaAccountDetails> details(request->getMegaAccountDetails());
                if (details && details->getStorageMax() >= 0 && details->getStorageUsed() >= 0) {
                    used = details->getStorageUsed();
                    capacity = details->getStorageMax();
                }
            }
            if (request && request->getType() == mega::MegaRequest::TYPE_GET_SESSION_TRANSFER_URL &&
                error->getErrorCode() == mega::MegaError::API_OK && request->getLink()) {
                const std::string_view link(request->getLink());
                webLink = platform::Secret(std::as_bytes(std::span(link.data(), link.size())));
            }
            if (request && (request->getType() == mega::MegaRequest::TYPE_CREATE_FOLDER ||
                            request->getType() == mega::MegaRequest::TYPE_COPY) &&
                error->getErrorCode() == mega::MegaError::API_OK)
                created = request->getType() == mega::MegaRequest::TYPE_COPY && request->getFlag()
                    ? mega::INVALID_HANDLE : request->getNodeHandle();
            if (request && request->getType() == mega::MegaRequest::TYPE_GET_USER_EMAIL &&
                error->getErrorCode() == mega::MegaError::API_OK && request->getEmail()) {
                email = request->getEmail();
                created = request->getNodeHandle();
            }
            code_ = error->getErrorCode();
        }
        ready_.notify_one();
    }

    std::optional<int> wait(Clock::time_point deadline, core::StopToken stop) {
        if (!core::waitUntil(ready_, mutex_, stop, deadline,
                             [this] { return code_.has_value(); })) {
            return std::nullopt;
        }
        std::lock_guard lock(mutex_);
        return code_;
    }

  private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<int> code_;
};

using detail::UploadTerminal;

class AccountUpload final : public mega::MegaTransferListener, public detail::UploadCheckpointPump {
  public:
    detail::UploadActivity activity;
    AccountUpload(UploadProgressObserver observer, detail::SlowUpload* monitor,
                  const UploadCheckpoints& checkpoints, const UploadCheckpointKey& key)
        : detail::UploadCheckpointPump(checkpoints, key), observer_(std::move(observer)), monitor_(monitor) {}

    void onTransferStart(mega::MegaApi*, mega::MegaTransfer* transfer) noexcept override {
        stopTarget.started(transfer->getTag());
    }

    void onTransferTemporaryError(mega::MegaApi*, mega::MegaTransfer*, mega::MegaError* error) override {
        if (error) activity.error.store(error->getErrorCode());
        if (monitor_) monitor_->inactive();
    }

    void onTransferUpdate(mega::MegaApi *, mega::MegaTransfer *transfer) noexcept override {
        activity.position.store(transfer->getTransferredBytes());
        if (monitor_) monitor_->progress(transfer->getTransferredBytes(), transfer->getTotalBytes(),
                                         transfer->getState() == mega::MegaTransfer::STATE_ACTIVE);
        if (!observer_) return;
        try {
            const auto total = std::max(0LL, transfer->getTotalBytes());
            observer_({std::clamp(transfer->getTransferredBytes(), 0LL, total), total,
                       std::max(0LL, transfer->getSpeed())});
        } catch (...) {
            observer_ = nullptr;
        }
    }

    void onTransferFinish(mega::MegaApi *, mega::MegaTransfer *transfer,
                          mega::MegaError *error) override {
        stopTarget.finished();
        if (monitor_) monitor_->inactive();
        result.finish({error->getErrorCode(), transfer->getNodeHandle(),
                       transfer->getParentHandle(), transfer->getTotalBytes(),
                       transfer->getState() == mega::MegaTransfer::STATE_CANCELLED,
                       transfer->getTargetOverride()});
    }

    detail::UploadStopTarget stopTarget;
    detail::Completion<UploadTerminal> result;

  private:
    UploadProgressObserver observer_;
    detail::SlowUpload* monitor_;
};

} // namespace

NodeIssue AccountResult::nodeIssue() const noexcept {
    switch (sdkError) {
    case mega::MegaError::API_EEXIST: return NodeIssue::nameTaken;
    case mega::MegaError::API_EOVERQUOTA: return NodeIssue::noSpace;
    case mega::MegaError::API_ENOENT:
    case mega::MegaError::API_EACCESS: return NodeIssue::unavailable;
    default: return NodeIssue::none;
    }
}

void detail::applyAccountProxy(mega::MegaApi& sdk, mega::MegaRequestListener& listener, const AccountRoute& selected) {
    const auto route = selected ? selected : dataProxy();
    mega::MegaProxy proxy;
    proxy.setProxyType(route ? mega::MegaProxy::PROXY_CUSTOM : mega::MegaProxy::PROXY_NONE);
    if (route) {
        proxy.setProxyURL(route->endpoint.uri().c_str());
        if (!route->username.empty()) {
            const auto bytes = route->password.bytes();
            const auto password = copySecret(bytes.empty() ? std::string_view{} :
                std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            proxy.setCredentials(route->username.c_str(), password.get());
        }
    }
    sdk.setProxySettings(&proxy, &listener);
}

bool AccountProxy::valid() const {
    const auto type = endpoint.protocol();
    const auto bytes = password.bytes();
    const auto control = [](unsigned char ch) { return ch < 32 || ch == 127; };
    if (!endpoint.port() || endpoint.credential() ||
        type == smartproxy::ProxyProtocol::socks5 ||
        (username.empty() && !bytes.empty()) || username.size() > 1024 || bytes.size() > 1024 ||
        std::ranges::any_of(username, control) ||
        std::ranges::any_of(bytes, [control](std::byte b) { return control(std::to_integer<unsigned char>(b)); }))
        return false;
    if (type == smartproxy::ProxyProtocol::socks4RemoteDns) return bytes.empty() && username.size() <= 255;
    return type != smartproxy::ProxyProtocol::socks5RemoteDns || username.empty() ||
           (username.size() <= 255 && !bytes.empty() && bytes.size() <= 255);
}

void DriveDownloads::attach(std::uint64_t identity, mega::MegaApi* api, const AccountRoute& route) {
    std::lock_guard lock(mutex_);
    const auto [first, end] = sessions_.equal_range(identity);
    for (auto it = first; it != end; ++it) if (it->second.api == api) return;
    sessions_.emplace(identity, Session{api, route});
}

void DriveDownloads::detach(std::uint64_t identity, mega::MegaApi* api) {
    std::lock_guard lock(mutex_);
    const auto [first, end] = sessions_.equal_range(identity);
    for (auto it = first; it != end; ++it) {
        if (it->second.api == api) {
            sessions_.erase(it);
            return;
        }
    }
}

bool downloadSessionExpired(int sdkError) noexcept {
    return sdkError == mega::MegaError::API_ESID;
}

PublicLinkGrant DriveDownloads::publicLink(std::uint64_t identity, bool folder) const {
    if (!identity || identity == mega::INVALID_HANDLE) return {};
    std::lock_guard lock(mutex_);
    const auto [first, end] = sessions_.equal_range(identity);
    for (auto it = first; it != end; ++it) {
        const auto& registration = it->second;
        auto& api = *registration.api;
        if (api.getMyUserHandleBinary() != identity) continue;
        SensitiveCString token(folder ? api.getAccountAuth() : api.dumpSession());
        if (!token || !token[0] || api.getMyUserHandleBinary() != identity) continue;
        return {identity, folder, registration.route,
                std::shared_ptr<char>(token.release(), WipeCString{}), registration.lifetime};
    }
    return {};
}

DriveGrant DriveDownloads::authorize(const DriveDownload& source) const {
    using State = DriveGrant::State;
    if (!source.identity || !source.parent || !source.handle || source.name.empty() || source.size < 0)
        return {State::changed};
    std::lock_guard lock(mutex_);
    const auto [first, end] = sessions_.equal_range(source.identity);
    for (auto it = first; it != end; ++it) {
        auto& api = *it->second.api;
        if (api.getMyUserHandleBinary() != source.identity) continue;
        std::unique_ptr<mega::MegaNode> node(api.getNodeByHandle(source.handle));
        if (!node || !node->getName() || node->getHandle() != source.handle ||
            node->getParentHandle() != source.parent || source.name != node->getName() ||
            !api.isInCloud(node.get()) || api.getAccess(node.get()) != mega::MegaShare::ACCESS_OWNER)
            return {State::changed};
        if (source.folder) {
            return {node->isFolder() && api.getNumChildren(node.get()) == 0 ? State::emptyFolder : State::changed};
        }
        if (!node->isFile() || !node->isNodeKeyDecrypted() || node->getSize() != source.size)
            return {State::changed};
        std::shared_ptr<mega::MegaNode> authorized(api.authorizeNode(node.get()));
        if (!authorized || !authorized->isForeign() || authorized->getHandle() != source.handle ||
            api.getMyUserHandleBinary() != source.identity) return {State::changed};
        return {State::file, std::move(authorized), it->second.route};
    }
    return {};
}

struct MegaAccountSession::Impl {
    explicit Impl(fs::path directory, AccountRoute selected, std::shared_ptr<DriveDownloads> registry)
        : directory(std::move(directory)), route(std::move(selected)), downloads(std::move(registry)) {}

    ~Impl() { detach(); }

    void detach() {
        if (downloads && api) downloads->detach(accountHandle, api.get());
    }

    // A changed route applies before the next account request, never halfway
    // through a transfer sharing this SDK instance.
    AccountRoute applied;
    std::shared_ptr<const int> pins = std::make_shared<const int>(0);
    detail::UploadChannels uploads;
    void reset() {
        uploads.retire();
        detach();
        api.reset();
        accountHandle = mega::INVALID_HANDLE;
        state = SessionState::signedOut;
    }

    template <typename Submit>
    AccountResult request(core::StopToken stop, Clock::time_point deadline, Submit &&submit,
                          MegaAccountSession::Storage* storage = nullptr, std::uint64_t* created = nullptr,
                          platform::Secret* webLink = nullptr, std::string* email = nullptr,
                          std::unique_lock<std::mutex>* previewLock = nullptr) {
        if (stop.stop_requested() || Clock::now() >= deadline) {
            return stopped(stop);
        }

        AccountRequest listener;
        try {
            if (state != SessionState::signedOut && traffic == detail::Traffic::doctor &&
                pins.use_count() == 1 && !route) {
                detail::TrafficScope scope(traffic);
                const auto desired = detail::dataProxy();
                if (desired != applied) {
                    AccountRequest changed;
                    detail::applyAccountProxy(*api, changed, desired);
                    const auto status = changed.wait(deadline, stop);
                    if (!status) {
                        reset();
                        return stopped(stop);
                    }
                    api->removeRequestListener(&changed);
                    if (*status != mega::MegaError::API_OK) return nativeResult(*status);
                    applied = desired;
                }
            }
            std::forward<Submit>(submit)(*api, listener);
            // Only independent preview attachments can yield here. A reset
            // joins the callbacks and invalidates the borrowed SDK instance.
            const auto generation = uploads.generation();
            if (previewLock) previewLock->unlock();
            const auto code = listener.wait(deadline, stop);
            if (previewLock) {
                previewLock->lock();
                if (generation != uploads.generation()) return {AccountStatus::expiredSession};
            }
            if (!code) {
                // A request without an SDK cancel token must not finish on a reused session.
                reset();
                return stopped(stop);
            }
            api->removeRequestListener(&listener);
            if (storage && listener.used >= 0 && listener.capacity >= 0) {
                storage->used = listener.used;
                storage->capacity = listener.capacity;
                storage->available = std::max<std::int64_t>(0, listener.capacity - listener.used);
            }
            if (created) *created = listener.created;
            if (webLink) *webLink = std::move(listener.webLink);
            if (email) *email = std::move(listener.email);
            return nativeResult(*code);
        } catch (...) {
            if (previewLock && !previewLock->owns_lock()) previewLock->lock();
            // Destroy the SDK and join its callbacks before releasing the listener.
            reset();
            throw;
        }
    }

    template <typename Submit>
    AccountResult authenticate(core::StopToken stop, Clock::time_point deadline, Submit &&submit) {
        if (state != SessionState::signedOut) {
            return {AccountStatus::invalidState};
        }
        if (stop.stop_requested() || Clock::now() >= deadline) {
            return stopped(stop);
        }
        const auto cache = cachePath(directory);
        if (cache.empty()) {
            return {AccountStatus::invalidInput};
        }

        if (route && !route->valid()) return {AccountStatus::invalidInput};
        api = std::make_unique<mega::MegaApi>(nullptr, cache.c_str(), "MegaBasterd2");
        api->addRequestListener(&audit::requests);
        // Finish configuring the SDK before either login or fastLogin may enqueue a command.
        const auto configured = request(stop, deadline, [this](auto& sdk, auto& listener) {
            detail::TrafficScope scope(traffic);
            applied = route ? route : detail::dataProxy();
            detail::applyAccountProxy(sdk, listener, applied);
        });
        if (configured.status != AccountStatus::success) {
            reset();
            return configured;
        }
        const auto result = request(stop, deadline, std::forward<Submit>(submit));
        if (result.status != AccountStatus::success) {
            reset();
            return result;
        }
        accountHandle = api->getMyUserHandleBinary();
        if (accountHandle == mega::INVALID_HANDLE) {
            // Folder-link access also uses SDK fastLogin, but it does not identify an account.
            reset();
            return {AccountStatus::invalidInput};
        }
        state = SessionState::authenticated;
        return result;
    }

    AccountResult useSession(std::span<const std::byte> token, core::StopToken stop,
                             Clock::time_point deadline) {
        if (!validSession(token)) {
            return {AccountStatus::invalidInput};
        }
        bool submitted = false;
        const auto result = authenticate(stop, deadline, [token, &submitted](auto &sdk, auto &listener) {
            const auto chars =
                std::string_view(reinterpret_cast<const char *>(token.data()), token.size());
            const auto session = copySecret(chars);
            submitted = true;
            sdk.fastLogin(session.get(), &listener);
        });
        // Proxy setup can fail before the SDK has even seen the session.
        if (!submitted && result.status == AccountStatus::expiredSession)
            return {AccountStatus::sdkError, result.sdkError};
        if (submitted && result.sdkError == mega::MegaError::API_ENOENT) {
            return {AccountStatus::expiredSession, result.sdkError};
        }
        return result;
    }

    AccountResult requireNodes() {
        if (state != SessionState::nodesReady) {
            return {AccountStatus::invalidState};
        }
        if (api->getMyUserHandleBinary() != accountHandle) {
            reset();
            return {AccountStatus::expiredSession, mega::MegaError::API_ESID};
        }
        return {AccountStatus::success};
    }

    std::optional<tree::Member> inspectUpload(std::uint64_t id) {
        const std::unique_ptr<mega::MegaNode> node(api->getNodeByHandle(id));
        return describeUpload(node.get());
    }

    std::optional<tree::Member> describeUpload(mega::MegaNode* node) {
        if (!node || !node->getName() || !api->isInCloud(node)) return {};
        return tree::Member{remoteNode(*node), node->getParentHandle(),
            api->getAccess(node) == mega::MegaShare::ACCESS_OWNER,
            node->isFolder() ? api->getNumChildren(node) : 0};
    }

    std::unique_ptr<mega::MegaNode> driveFolder(std::optional<std::uint64_t> handle) {
        if (!handle) {
            return std::unique_ptr<mega::MegaNode>(api->getRootNode());
        }
        std::unique_ptr<mega::MegaNode> folder(api->getNodeByHandle(*handle));
        if (!folder || folder->getHandle() != *handle || !folder->isFolder() ||
            !api->isInCloud(folder.get())) {
            return {};
        }
        return folder;
    }

    std::unique_ptr<mega::MegaNode> ownedChild(std::uint64_t parent, std::uint64_t id,
                                              const std::string& label) {
        std::unique_ptr<mega::MegaNode> node(api->getNodeByHandle(id));
        if (!node || node->getHandle() != id || node->getParentHandle() != parent ||
            (!node->isFolder() && !node->isFile()) || !node->getName() || label != node->getName() ||
            !api->isInCloud(node.get()) || api->getAccess(node.get()) != mega::MegaShare::ACCESS_OWNER)
            return {};
        return node;
    }

    // The caller holds mutex. Creation and uploads must resolve the same verified folder handle.
    AccountResult writeChild(std::uint64_t parent, std::optional<std::uint64_t> child,
                             const std::string& expected, const std::string& requested, core::StopToken stop,
                             std::optional<RemoteNode>* output = nullptr) {
        const auto name = canonicalUploadName(requested);
        if (!nodeHandleValid(parent) || !validUploadName(name) ||
            (child && (!nodeHandleValid(*child) || *child == parent || name == expected || !validCString(expected))))
            return {AccountStatus::invalidInput};
        if (stop.stop_requested()) return {AccountStatus::cancelled};
        const auto ready = requireNodes();
        if (ready.status != AccountStatus::success) return ready;
        auto folder = driveFolder(parent);
        if (!folder || api->getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER)
            return nativeResult(mega::MegaError::API_EACCESS);
        auto target = child ? ownedChild(parent, *child, expected) : nullptr;
        if (child && !target) return nativeResult(mega::MegaError::API_ENOENT);
        if (std::unique_ptr<mega::MegaNode> conflict{api->getChildNode(folder.get(), name.c_str())};
            conflict && (!child || conflict->getHandle() != *child))
            return nativeResult(mega::MegaError::API_EEXIST);

        auto handle = child.value_or(mega::INVALID_HANDLE);
        const auto result = request(stop, deadlineFor(std::chrono::seconds{60}),
            [&](auto& sdk, auto& listener) {
                if (target) sdk.renameNode(target.get(), name.c_str(), &listener);
                else sdk.createFolder(name.c_str(), folder.get(), &listener);
            }, nullptr, child ? nullptr : &handle);
        if (result.status != AccountStatus::success) return result;
        const auto stillReady = requireNodes();
        if (stillReady.status != AccountStatus::success) return stillReady;
        auto confirmed = nodeHandleValid(handle) ? ownedChild(parent, handle, name) : nullptr;
        if (!confirmed || (!child && !confirmed->isFolder())) return nativeResult(mega::MegaError::API_EINTERNAL);
        if (output) *output = remoteNode(*confirmed);
        return result;
    }

    RootPage listPage(std::optional<std::uint64_t> handle, std::size_t offset, std::size_t pageSize,
                      const core::StopToken &stop);

    fs::path directory;
    AccountRoute route;
    detail::Traffic traffic = detail::Traffic::doctor;
    std::shared_ptr<DriveDownloads> downloads;
    std::mutex mutex;
    std::unique_ptr<mega::MegaApi> api;
    mega::MegaHandle accountHandle = mega::INVALID_HANDLE;
    SessionState state = SessionState::signedOut;
};

MegaAccountSession::MegaAccountSession(fs::path privateCacheDirectory, AccountRoute route,
                                       std::shared_ptr<DriveDownloads> downloads)
    : impl_(std::make_unique<Impl>(std::move(privateCacheDirectory), std::move(route), std::move(downloads))) {}

MegaAccountSession::~MegaAccountSession() = default;

std::uint64_t MegaAccountSession::identity() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->state == SessionState::signedOut ? 0 : impl_->accountHandle;
}

bool MegaAccountSession::isOpen() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->state != SessionState::signedOut;
}

std::string MegaAccountSession::accountEmail() const {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->api || impl_->state == SessionState::signedOut ||
        impl_->api->getMyUserHandleBinary() != impl_->accountHandle) return {};
    const SensitiveCString email(impl_->api->getMyEmail());
    return email ? std::string{email.get()} : std::string{};
}

// Some accounts have no email in either SDK cache even after fetchNodes.
// Ask MEGA only for the authenticated user and bind the reply to that same handle.
AccountResult MegaAccountSession::requestOwnEmail(std::uint64_t expected, std::string& email,
                                                  core::StopToken stop) {
    email.clear();
    std::lock_guard lock(impl_->mutex);
    const auto current = [&] {
        return expected && expected != mega::INVALID_HANDLE && impl_->api &&
               impl_->state == SessionState::nodesReady && impl_->accountHandle == expected &&
               impl_->api->getMyUserHandleBinary() == expected;
    };
    if (!current()) return {AccountStatus::expiredSession};
    std::string address;
    std::uint64_t returned = mega::INVALID_HANDLE;
    const auto result = impl_->request(stop, deadlineFor(std::chrono::seconds{30}),
        [expected](auto& api, auto& listener) { api.getUserEmail(expected, &listener); },
        nullptr, &returned, nullptr, &address);
    if (result.status != AccountStatus::success) return result;
    if (stop.stop_requested()) return {AccountStatus::cancelled};
    if (!current()) return {AccountStatus::expiredSession};
    if (address.empty()) return {AccountStatus::sdkError};
    if (returned != expected) return {AccountStatus::identityMismatch};
    email = std::move(address);
    return result;
}

platform::Secret MegaAccountSession::recoveryKey(std::uint64_t expected, std::string_view password) const {
    if (!expected || expected == mega::INVALID_HANDLE || !validCString(password)) return {};
    std::lock_guard lock(impl_->mutex);
    if (!impl_->api || impl_->state == SessionState::signedOut || impl_->accountHandle != expected ||
        impl_->api->getMyUserHandleBinary() != expected) return {};
    const auto passphrase = copySecret(password);
    if (!impl_->api->checkPassword(passphrase.get())) return {};
    const SensitiveCString key(impl_->api->exportMasterKey());
    if (!key || impl_->api->getMyUserHandleBinary() != expected) return {};
    const std::string_view value(key.get());
    if (value.size() != 22) return {};
    return platform::Secret(std::as_bytes(std::span(value.data(), value.size())));
}

AccountResult MegaAccountSession::login(std::string_view email, std::string_view password,
                                        std::string_view mfaPin, core::StopToken stop,
                                        std::chrono::milliseconds timeout) {
    if (!validCString(email) || !validCString(password) ||
        (!mfaPin.empty() && !validCString(mfaPin)) ||
        timeout <= std::chrono::milliseconds::zero()) {
        return {AccountStatus::invalidInput};
    }
    const auto deadline = deadlineFor(timeout);
    std::lock_guard lock(impl_->mutex);
    return impl_->authenticate(
        stop, deadline, [email, password, mfaPin](auto &api, auto &listener) {
            const auto address = copySecret(email);
            const auto passphrase = copySecret(password);
            if (mfaPin.empty()) {
                api.login(address.get(), passphrase.get(), &listener);
                return;
            }
            const auto pin = copySecret(mfaPin);
            api.multiFactorAuthLogin(address.get(), passphrase.get(), pin.get(), &listener);
        });
}

AccountResult MegaAccountSession::fastLogin(std::span<const std::byte> sessionToken,
                                            core::StopToken stop,
                                            std::chrono::milliseconds timeout) {
    if (timeout <= std::chrono::milliseconds::zero()) {
        return {AccountStatus::invalidInput};
    }
    const auto deadline = deadlineFor(timeout);
    std::lock_guard lock(impl_->mutex);
    return impl_->useSession(sessionToken, stop, deadline);
}

AccountResult MegaAccountSession::restoreSession(platform::CredentialId id, core::StopToken stop,
                                                 std::chrono::milliseconds timeout) {
    if (id.kind != platform::CredentialKind::megaSession ||
        timeout <= std::chrono::milliseconds::zero()) {
        return {AccountStatus::invalidInput};
    }
    const auto deadline = deadlineFor(timeout);
    std::lock_guard lock(impl_->mutex);
    if (impl_->state != SessionState::signedOut) {
        return {AccountStatus::invalidState};
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return stopped(stop);
    }
    const auto stored = platform::readCredential(id);
    if (stored.status != platform::CredentialStatus::success) {
        return vaultResult(stored.status);
    }
    return impl_->useSession(stored.secret.bytes(), stop, deadline);
}

std::shared_ptr<const int> MegaAccountSession::pinUploadRoute() {
    std::lock_guard lock(impl_->mutex);
    return impl_->applied == detail::proxyFor(detail::Traffic::upload) ? impl_->pins : nullptr;
}

AccountResult MegaAccountSession::openUploadSession(MegaAccountSession& source,
                                                            std::uint64_t expected, core::StopToken stop) {
    if (&source == this || isOpen()) return {AccountStatus::invalidState};
    platform::Secret token;
    {
        std::lock_guard lock(source.impl_->mutex);
        if (!source.impl_->api || source.impl_->accountHandle != expected)
            return {AccountStatus::expiredSession};
        const SensitiveCString session(source.impl_->api->dumpSession());
        if (!session) return {AccountStatus::expiredSession};
        token = platform::Secret(std::as_bytes(std::span(session.get(), std::strlen(session.get()))));
    }
    impl_->traffic = detail::Traffic::upload;
    const auto signedIn = fastLogin(token.bytes(), stop);
    if (signedIn.status != AccountStatus::success) return signedIn;
    const auto fetched = fetchNodes(stop);
    if (fetched.status == AccountStatus::success && identity() != expected)
        return {AccountStatus::expiredSession};
    return fetched;
}

AccountResult MegaAccountSession::saveSession(platform::CredentialId id) {
    if (id.kind != platform::CredentialKind::megaSession) {
        return {AccountStatus::invalidInput};
    }
    std::lock_guard lock(impl_->mutex);
    if (impl_->state == SessionState::signedOut) {
        return {AccountStatus::invalidState};
    }
    const SensitiveCString session(impl_->api->dumpSession());
    if (!session) {
        impl_->reset();
        return {AccountStatus::expiredSession, mega::MegaError::API_ESID};
    }
    const auto bytes =
        std::as_bytes(std::span<const char>(session.get(), std::strlen(session.get())));
    return vaultResult(platform::writeCredential(id, bytes));
}

AccountResult MegaAccountSession::fetchNodes(core::StopToken stop,
                                             std::chrono::milliseconds timeout) {
    if (timeout <= std::chrono::milliseconds::zero()) {
        return {AccountStatus::invalidInput};
    }
    const auto deadline = deadlineFor(timeout);
    std::lock_guard lock(impl_->mutex);
    if (impl_->state == SessionState::signedOut) {
        return {AccountStatus::invalidState};
    }
    const auto result = impl_->request(
        stop, deadline, [](auto &api, auto &listener) { api.fetchNodes(&listener); });
    if (result.status == AccountStatus::success) {
        impl_->state = SessionState::nodesReady;
    } else if (result.status == AccountStatus::expiredSession) {
        impl_->reset();
    }
    return result;
}

bool MegaAccountSession::allowPrivateDownloads(std::uint64_t verifiedIdentity) {
    std::lock_guard lock(impl_->mutex);
    if (!verifiedIdentity || impl_->accountHandle != verifiedIdentity ||
        impl_->requireNodes().status != AccountStatus::success) return false;
    if (impl_->downloads) impl_->downloads->attach(verifiedIdentity, impl_->api.get(), impl_->route);
    return true;
}

RootPage MegaAccountSession::listRootPage(std::size_t offset, std::size_t pageSize,
                                          core::StopToken stop) {
    return impl_->listPage(std::nullopt, offset, pageSize, stop);
}

RootPage MegaAccountSession::listFolderPage(std::uint64_t folderHandle, std::size_t offset,
                                            std::size_t pageSize, core::StopToken stop) {
    if (!nodeHandleValid(folderHandle)) {
        return {{AccountStatus::invalidInput}};
    }
    return impl_->listPage(folderHandle, offset, pageSize, stop);
}

RootPage MegaAccountSession::Impl::listPage(std::optional<std::uint64_t> handle, std::size_t offset,
                                            std::size_t pageSize, const core::StopToken &stop) {
    if (pageSize == 0 || pageSize > maxPageSize || offset > maxNodeOffset - pageSize - 1) {
        return {{AccountStatus::invalidInput}};
    }
    std::lock_guard lock(mutex);
    if (stop.stop_requested()) {
        return {{AccountStatus::cancelled}};
    }
    const auto ready = requireNodes();
    if (ready.status != AccountStatus::success) {
        return {ready};
    }

    const auto folder = driveFolder(handle);
    if (!folder || !nodeHandleValid(folder->getHandle())) {
        return {
            nativeResult(handle ? mega::MegaError::API_ENOENT : mega::MegaError::API_EINTERNAL)};
    }

    const std::unique_ptr<mega::MegaSearchFilter> filter(mega::MegaSearchFilter::createInstance());
    filter->byLocationHandle(folder->getHandle());
    const std::unique_ptr<mega::MegaSearchPage> pagination(
        mega::MegaSearchPage::createInstance(offset, pageSize + 1));
    const std::unique_ptr<mega::MegaCancelToken> cancel(mega::MegaCancelToken::createInstance());
    const core::StopCallback stopSearch(stop, [&cancel] { cancel->cancel(); });
    const std::unique_ptr<mega::MegaNodeList> children(api->getChildren(
        filter.get(), mega::MegaApi::ORDER_DEFAULT_ASC, cancel.get(), pagination.get()));
    if (stop.stop_requested()) {
        return {{AccountStatus::cancelled}};
    }
    const auto stillReady = requireNodes();
    if (stillReady.status != AccountStatus::success) {
        return {stillReady};
    }
    if (!children || children->size() < 0) {
        return {{AccountStatus::sdkError, mega::MegaError::API_EINTERNAL}};
    }

    const auto available = static_cast<std::size_t>(children->size());
    const auto count = std::min(pageSize, available);
    RootPage page{{AccountStatus::success}};
    page.folder = remoteNode(*folder);
    page.nodes.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        auto *node = children->get(static_cast<int>(index));
        if (!node) {
            return {{AccountStatus::sdkError, mega::MegaError::API_EINTERNAL}};
        }
        page.nodes.push_back(remoteNode(*node));
    }
    if (available > count) {
        page.nextOffset = offset + count;
    }
    return page;
}

std::optional<DriveSnapshot> MegaAccountSession::snapshot(core::StopToken stop) {
    std::lock_guard lock(impl_->mutex);
    if (stop.stop_requested() || impl_->requireNodes().status != AccountStatus::success) return {};
    auto root = impl_->driveFolder({});
    if (!root || root->getHandle() == mega::INVALID_HANDLE) return {};
    class Visitor final : public mega::MegaTreeProcessor {
      public:
        Visitor(core::StopToken token, std::uint64_t rootHandle, std::uint64_t account)
            : stop(token), tree{rootHandle, account, {}} {}
        bool processMegaNode(mega::MegaNode* node) override {
            if (stop.stop_requested() || !node) return false;
            if (node->getHandle() == tree.root) {
                sawRoot = true;
                return true;
            }
            if (tree.nodes.size() >= DriveSnapshot::maxNodes || !node->getName() ||
                node->getHandle() == mega::INVALID_HANDLE || node->getParentHandle() == mega::INVALID_HANDLE ||
                (!node->isFolder() && !node->isFile())) return false;
            auto item = remoteNode(*node);
            nameBytes += item.displayName.size();
            if (nameBytes > DriveSnapshot::maxNameBytes) return false;
            std::string link;
            if (node->isExported() && node->getPublicHandle() != mega::INVALID_HANDLE) {
                const std::unique_ptr<char[]> value(mega::MegaApi::handleToBase64(node->getPublicHandle()));
                if (value) link = value.get();
            }
            tree.nodes.push_back({std::move(item), node->getParentHandle(), std::move(link)});
            return true;
        }
        core::StopToken stop;
        DriveSnapshot tree;
        std::size_t nameBytes = 0;
        bool sawRoot = false;
    } visit(stop, root->getHandle(), impl_->accountHandle);
    if (!impl_->api->processMegaTree(root.get(), &visit) || !visit.sawRoot ||
        stop.stop_requested() || impl_->requireNodes().status != AccountStatus::success) return {};
    return std::move(visit.tree);
}

platform::Secret MegaAccountSession::webSession(std::uint64_t expected, core::StopToken stop) {
    std::lock_guard lock(impl_->mutex);
    if (!expected || expected == mega::INVALID_HANDLE || !impl_->api ||
        impl_->accountHandle != expected || impl_->api->getMyUserHandleBinary() != expected) return {};
    platform::Secret link;
    const auto result = impl_->request(stop, deadlineFor(std::chrono::seconds{30}),
        [](auto& api, auto& listener) { api.getSessionTransferURL("fm", &listener); },
        nullptr, nullptr, &link);
    if (result.status != AccountStatus::success || stop.stop_requested() ||
        !impl_->api || impl_->api->getMyUserHandleBinary() != expected) return {};
    return link;
}

MegaAccountSession::Storage MegaAccountSession::storage(core::StopToken stop) {
    std::lock_guard lock(impl_->mutex);
    Storage result{impl_->requireNodes(), impl_->accountHandle};
    if (result.result.status != AccountStatus::success) return result;
    result.result = impl_->request(stop, deadlineFor(std::chrono::seconds{30}),
        [](auto& api, auto& listener) { api.getAccountDetails(&listener); }, &result);
    if (result.result.status == AccountStatus::success && result.available < 0)
        result.result = nativeResult(mega::MegaError::API_EINTERNAL);
    return result;
}

DriveResult MegaAccountSession::transferNodes(MegaAccountSession& destination, const DriveSelection& selection,
                                              const DriveDestination& target, core::StopToken stop) {
    using Failure = DriveFailure;
    using Node = std::unique_ptr<mega::MegaNode>;
    auto& from = *impl_;
    auto& to = *destination.impl_;
    const bool local = &from == &to;
    const bool moveWithin = local && selection.move;
    if (const auto invalid = drive::validate(selection, target); invalid != Failure::none) return {invalid};
    if (stop.stop_requested()) return {Failure::cancelled};
    if (local != (selection.identity == target.identity)) return {Failure::invalid};
    std::unique_lock sourceLock(from.mutex, std::defer_lock);
    std::unique_lock targetLock(to.mutex, std::defer_lock);
    if (local) sourceLock.lock();
    else std::lock(sourceLock, targetLock);
    const auto ready = [&] {
        return !stop.stop_requested() && from.requireNodes().status == AccountStatus::success &&
               to.requireNodes().status == AccountStatus::success &&
               from.accountHandle == selection.identity && to.accountHandle == target.identity;
    };
    if (!ready()) return {Failure::unavailable};
    const auto resolveFolder = [&]() -> Node {
        auto folder = to.driveFolder(target.name.empty() ? std::nullopt : std::optional{target.folder});
        if (!folder || folder->getHandle() != target.folder ||
            (!target.name.empty() && (!folder->getName() || folder->getName() != target.name)) ||
            to.api->getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER) return {};
        return folder;
    };
    auto destinationFolder = resolveFolder();
    if (!destinationFolder) return {Failure::destination};

    // The target may be a descendant of a selected folder. Walk its ancestors once per batch.
    std::unordered_set<std::uint64_t> ancestors;
    if (local) {
        Node folder{destinationFolder->copy()};
        while (folder) {
            if (stop.stop_requested()) return {Failure::cancelled};
            if (!ancestors.insert(folder->getHandle()).second) return {Failure::destination};
            if (folder->getType() == mega::MegaNode::TYPE_ROOT) break;
            folder.reset(to.api->getParentNode(folder.get()));
        }
        if (!folder) return {Failure::destination};
    }

    struct Side {
        mega::MegaApi& api;
        bool safe(mega::MegaNode& node) const {
            return api.isInCloud(&node) && api.getAccess(&node) == mega::MegaShare::ACCESS_OWNER &&
                   !node.isExported() && !node.isShared() && !node.isTakenDown() &&
                   (!node.isFile() || !api.hasVersions(&node));
        }
        auto children(mega::MegaNode& folder) const {
            return std::unique_ptr<mega::MegaNodeList>(api.getChildren(&folder, mega::MegaApi::ORDER_NONE));
        }
    };
    const auto sourceNode = [&](const DriveItem& item) -> Node {
        auto node = from.ownedChild(selection.parent, item.handle, item.name);
        if (!node || node->isFolder() != item.folder || node->isTakenDown()) return {};
        return node;
    };
    const auto check = [&](const DriveItem& item, mega::MegaNode& node, mega::MegaNode& folder) {
        if (ancestors.contains(item.handle)) return Failure::destination;
        if (Node conflict{to.api->getChildNode(&folder, item.name.c_str())}) return Failure::conflict;
        if (!local && selection.move && !Side{*from.api}.safe(node)) return Failure::protectedItem;
        if (moveWithin) {
            const std::unique_ptr<mega::MegaError> error(from.api->checkMoveErrorExtended(&node, &folder));
            if (!error || error->getErrorCode() != mega::MegaError::API_OK) return Failure::destination;
        }
        return Failure::none;
    };
    std::int64_t available = 0;
    if (!moveWithin) {
        Storage storage{{AccountStatus::sdkError}};
        const auto queried = to.request(stop, deadlineFor(std::chrono::seconds{30}),
            [](auto& api, auto& listener) { api.getAccountDetails(&listener); }, &storage);
        if (stop.stop_requested()) return {Failure::cancelled};
        if (queried.status != AccountStatus::success || storage.available < 0) return {Failure::sdk};
        available = storage.available;
    }
    const auto inspect = [&](const DriveItem& item) {
        if (!ready()) return Failure::unavailable;
        auto node = sourceNode(item);
        if (!node) return Failure::unavailable;
        if (auto failure = check(item, *node, *destinationFolder); failure != Failure::none) return failure;
        if (!moveWithin) {
            const auto bytes = item.folder ? from.api->getSize(node.get()) : node->getSize();
            if (bytes < 0) return Failure::unavailable;
            if (bytes > available) return Failure::noSpace;
            available -= bytes;
        }
        return Failure::none;
    };
    const auto place = [&](const DriveItem& item, std::uint64_t& placed) {
        if (!ready()) return Failure::unavailable;
        auto node = sourceNode(item);
        auto folder = resolveFolder();
        if (!node || !folder) return Failure::unavailable;
        if (auto failure = check(item, *node, *folder); failure != Failure::none) return failure;
        // An authorized node carries its child tree in memory. Never export a public link as a fallback.
        Node authorized;
        if (!local) {
            authorized.reset(from.api->authorizeNode(node.get()));
            if (!authorized || !authorized->isForeign() || authorized->getHandle() != item.handle)
                return Failure::unavailable;
        }
        placed = item.handle;
        const auto result = to.request(stop, deadlineFor(std::chrono::minutes{5}),
            [&](auto& sdk, auto& listener) {
                if (moveWithin) sdk.moveNode(node.get(), folder.get(), &listener);
                else sdk.copyNode(local ? node.get() : authorized.get(), folder.get(), &listener);
            }, nullptr, moveWithin ? nullptr : &placed);
        if (stop.stop_requested()) return Failure::cancelled;
        if (result.status != AccountStatus::success) return Failure::sdk;
        if (!ready() || !nodeHandleValid(placed) || (!moveWithin && placed == item.handle))
            return Failure::unverified;
        auto actual = to.ownedChild(target.folder, placed, item.name);
        if (!actual || actual->isFolder() != item.folder ||
            (!item.folder && actual->getSize() != node->getSize())) return Failure::unverified;
        return Failure::none;
    };
    const auto verify = [&](const DriveItem& item, std::uint64_t placed) {
        if (!ready() || !resolveFolder()) return Failure::unavailable;
        auto a = sourceNode(item);
        auto b = to.ownedChild(target.folder, placed, item.name);
        Side source{*from.api}, dest{*to.api};
        auto remaining = DriveSnapshot::maxNodes;
        return a && b && drive::sameTree(source, *a, dest, *b, stop, remaining)
            ? Failure::none : Failure::unverified;
    };
    const auto trash = [&](const DriveItem& item) {
        if (!ready()) return Failure::unavailable;
        auto node = sourceNode(item);
        Node bin{from.api->getRubbishNode()};
        if (!node || !bin || !Side{*from.api}.safe(*node)) return Failure::unavailable;
        const auto moved = from.request(stop, deadlineFor(std::chrono::seconds{60}),
            [&](auto& sdk, auto& listener) { sdk.moveNode(node.get(), bin.get(), &listener); });
        if (stop.stop_requested()) return Failure::cancelled;
        if (moved.status != AccountStatus::success) return Failure::sdk;
        if (!ready()) return Failure::unverified;
        Node actual{from.api->getNodeByHandle(item.handle)};
        return actual && actual->getParentHandle() == bin->getHandle() && from.api->isInRubbish(actual.get())
            ? Failure::none : Failure::unverified;
    };
    return drive::execute(selection, target, stop, inspect, place, verify, trash);
}

std::optional<EmptyDrivePreview> MegaAccountSession::previewEmptyDrive(core::StopToken stop)
{
    const auto quota = storage(stop);
    if (quota.result.status != AccountStatus::success || quota.used < 0 || stop.stop_requested()) return {};
    std::lock_guard lock(impl_->mutex);
    if (impl_->requireNodes().status != AccountStatus::success || impl_->accountHandle != quota.identity) return {};
    using Node = std::unique_ptr<mega::MegaNode>;
    auto& sdk = *impl_->api;
    Node root{sdk.getRootNode()}, bin{sdk.getRubbishNode()};
    if (!root || !bin || !nodeHandleValid(root->getHandle()) || !nodeHandleValid(bin->getHandle())) return {};
    EmptyDrivePreview plan{quota.identity, root->getHandle(), bin->getHandle(), quota.used, {}};
    std::vector<std::uint64_t> pending{plan.root, plan.bin};
    std::unordered_set<std::uint64_t> seen{plan.root, plan.bin};
    std::size_t names = 0;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (stop.stop_requested()) return {};
        Node folder{sdk.getNodeByHandle(pending[i])};
        if (!folder || folder->getHandle() != pending[i]) return {};
        std::unique_ptr<mega::MegaNodeList> children{sdk.getChildren(folder.get(), mega::MegaApi::ORDER_NONE)};
        if (!children || children->size() != sdk.getNumChildren(folder.get())) return {};
        const auto begin = plan.entries.size();
        for (int j = 0; j < children->size(); ++j) {
            auto* node = children->get(j);
            if (stop.stop_requested() || !node || !node->getName() || (!node->isFolder() && !node->isFile()) ||
                !nodeHandleValid(node->getHandle()) || !seen.insert(node->getHandle()).second ||
                node->getParentHandle() != pending[i] || plan.entries.size() >= DriveSnapshot::maxNodes) return {};
            names += std::strlen(node->getName());
            if (names > DriveSnapshot::maxNameBytes) return {};
            plan.entries.push_back({node->getHandle(), pending[i], node->getName(), node->getSize(),
                node->getModificationTime(), node->isFile() ? sdk.getNumVersions(node) : 0,
                node->isFolder()});
        }
        std::sort(plan.entries.begin() + begin, plan.entries.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        for (auto j = begin; j < plan.entries.size(); ++j)
            if (plan.entries[j].folder) pending.push_back(plan.entries[j].id);
    }
    return plan;
}

DriveFailure MegaAccountSession::emptyDrive(const EmptyDrivePreview& approved, core::StopToken stop)
{
    if (stop.stop_requested()) return DriveFailure::cancelled;
    if (approved.entries.empty() || !approved.identity || approved.identity != identity()) return DriveFailure::invalid;
    const auto current = previewEmptyDrive(stop);
    if (!current) return DriveFailure::unavailable;
    std::lock_guard lock(impl_->mutex);
    auto& sdk = *impl_->api;
    const auto result = drive::emptyConfirmed(approved, *current, stop, [&](const auto& entry) {
        if (impl_->accountHandle != approved.identity || impl_->requireNodes().status != AccountStatus::success)
            return DriveFailure::unavailable;
        std::unique_ptr<mega::MegaNode> node{sdk.getNodeByHandle(entry.id)};
        if (!node || node->getHandle() != entry.id || node->getParentHandle() != entry.parent ||
            !node->getName() || node->getName() != entry.name || node->isFolder() != entry.folder ||
            (!sdk.isInCloud(node.get()) && !sdk.isInRubbish(node.get())) ||
            sdk.getAccess(node.get()) != mega::MegaShare::ACCESS_OWNER) return DriveFailure::unavailable;
        if (entry.folder ? sdk.getNumChildren(node.get()) != 0 :
            (!node->isFile() || node->getSize() != entry.size || node->getModificationTime() != entry.modified ||
             sdk.getNumVersions(node.get()) != entry.versions)) return DriveFailure::unavailable;
        const auto deleted = impl_->request(stop, deadlineFor(std::chrono::seconds{60}),
            [&](auto& api, auto& listener) { api.remove(node.get(), &listener); });
        if (stop.stop_requested()) return DriveFailure::cancelled;
        if (deleted.status != AccountStatus::success) return DriveFailure::sdk;
        std::unique_ptr<mega::MegaNode> check{sdk.getNodeByHandle(entry.id)};
        return check ? DriveFailure::unverified : DriveFailure::none;
    });
    if (result != DriveFailure::none) return result;
    for (const auto id : {approved.root, approved.bin}) {
        std::unique_ptr<mega::MegaNode> folder{sdk.getNodeByHandle(id)};
        if (!folder || sdk.getNumChildren(folder.get()) != 0) return DriveFailure::unverified;
    }
    return DriveFailure::none;
}

std::string MegaAccountSession::encodeNodeHandle(std::uint64_t handle)
{
    if (!nodeHandleValid(handle)) return {};
    const std::unique_ptr<char[]> value(mega::MegaApi::handleToBase64(handle));
    return value ? value.get() : "";
}

std::optional<std::uint64_t> MegaAccountSession::decodePublicHandle(std::string_view text)
{
    if (text.size() != 8 || text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
                            != std::string_view::npos) return {};
    const auto handle = mega::MegaApi::base64ToHandle(std::string(text).c_str());
    if (!nodeHandleValid(handle)) return {};
    if (text != encodeNodeHandle(handle)) return {};
    return handle;
}

DriveResult MegaAccountSession::deleteNodes(const DriveSelection& selection, core::StopToken stop)
{
    using Failure = DriveFailure;
    using Node = std::unique_ptr<mega::MegaNode>;
    if (!selection.identity || !nodeHandleValid(selection.parent) || selection.items.empty() ||
        selection.items.size() > DriveSnapshot::maxNodes) return {Failure::invalid};
    if (stop.stop_requested()) return {Failure::cancelled};
    std::lock_guard lock(impl_->mutex);
    const auto ready = [&] { return impl_->requireNodes().status == AccountStatus::success &&
                                    impl_->accountHandle == selection.identity; };
    if (!ready()) return {Failure::unavailable};
    const auto resolve = [&](const DriveItem& item) -> Node {
        if (!ready()) return {};
        Node node = impl_->ownedChild(selection.parent, item.handle, item.name);
        if (!node || node->isFolder() != item.folder || node->isShared() || node->isTakenDown()) return {};
        return node;
    };
    // Validate the entire selection before the first deletion. Re-resolve every node at dispatch.
    std::unordered_set<std::uint64_t> seen;
    for (const auto& item : selection.items) {
        if (stop.stop_requested()) return {Failure::cancelled};
        if (!nodeHandleValid(item.handle) || !validCString(item.name) ||
            !seen.insert(item.handle).second || item.handle == selection.parent) return {Failure::invalid};
        if (!resolve(item)) return {Failure::unavailable};
    }
    DriveResult result;
    for (const auto& item : selection.items) {
        if (stop.stop_requested()) { result.failure = Failure::cancelled; break; }
        auto node = resolve(item);
        if (!node) { result.failure = Failure::unavailable; break; }
        const auto removed = impl_->request(stop, deadlineFor(std::chrono::seconds{60}),
            [&](auto& sdk, auto& listener) { sdk.remove(node.get(), &listener); });
        if (removed.status != AccountStatus::success || !ready()) {
            result.failure = stop.stop_requested() ? Failure::cancelled : Failure::sdk;
            break;
        }
        Node actual{impl_->api->getNodeByHandle(item.handle)};
        if (actual) {
            result.failure = Failure::unverified;
            break;
        }
        ++result.deleted;
    }
    return result;
}

std::optional<LinkTarget> MegaAccountSession::uploadedTarget(std::uint64_t identity, std::uint64_t handle)
{
    if (!identity || !nodeHandleValid(handle)) return {};
    std::lock_guard lock(impl_->mutex);
    if (impl_->requireNodes().status != AccountStatus::success || impl_->accountHandle != identity) return {};
    const std::unique_ptr<mega::MegaNode> node(impl_->api->getNodeByHandle(handle));
    if (!node || !node->getName() || node->getHandle() != handle || (!node->isFile() && !node->isFolder()) ||
        !impl_->api->isInCloud(node.get()) || impl_->api->getAccess(node.get()) != mega::MegaShare::ACCESS_OWNER ||
        node->isTakenDown() || node->isExpired()) return {};
    LinkTarget target{node->getParentHandle(), handle, node->getName(), {}};
    if (node->isExported()) {
        if (!nodeHandleValid(node->getPublicHandle())) return {};
        target.publicHandle = node->getPublicHandle();
    }
    return target;
}

LinkResult MegaAccountSession::manageLinks(LinkAction action, std::span<const LinkTarget> targets,
                                              core::StopToken stop) {
    return processLinks(action, targets, stop, nullptr);
}

std::optional<DriveLinkReview> MegaAccountSession::reviewDriveLinks(LinkAction action, core::StopToken stop)
{
    auto tree = snapshot(stop);
    if (!tree) return {};
    return detail::reviewLinks(*tree, action, stop);
}

LinkResult MegaAccountSession::changeDriveLinks(const DriveLinkBatch& batch, core::StopToken stop)
{
    if (stop.stop_requested() || batch.cancel.stop_requested()) return {{AccountStatus::cancelled}};
    if (!batch.approved.size()) return {};
    std::vector<LinkTarget> targets;
    {
        auto tree = snapshot(stop);
        if (!tree || detail::reviewLinks(*tree, batch.approved.action, stop, &targets) != batch.approved)
            return {stop.stop_requested() ? stopped(stop) : nativeResult(mega::MegaError::API_ENOENT)};
    }
    return processLinks(batch.approved.action, targets, stop, &batch);
}

LinkResult MegaAccountSession::processLinks(LinkAction action, std::span<const LinkTarget> targets,
                                             core::StopToken stop, const DriveLinkBatch* batch)
{
    LinkResult out;
    const bool all = action == LinkAction::copyAll;
    const auto cancelled = [&] { return stop.stop_requested() || (batch && batch->cancel.stop_requested()); };
    if (all != targets.empty() || targets.size() > DriveSnapshot::maxNodes) return out;
    std::unordered_set<std::uint64_t> seen;
    for (const auto& t : targets) {
        if (!nodeHandleValid(t.parent) || !nodeHandleValid(t.handle) || t.parent == t.handle ||
            !validCString(t.name) || !seen.insert(t.handle).second ||
            (action == LinkAction::create) == t.publicHandle.has_value() ||
            (t.publicHandle && !nodeHandleValid(*t.publicHandle))) return out;
    }

    std::lock_guard lock(impl_->mutex);
    const auto run = [&]() -> AccountResult {
        if (cancelled()) return {AccountStatus::cancelled};
        auto ready = impl_->requireNodes();
        if (ready.status != AccountStatus::success) return ready;
        if (batch && impl_->accountHandle != batch->approved.identity) return {AccountStatus::expiredSession};
        const auto collect = [&](mega::MegaNode& node) {
            if (!node.isExported() || node.isExpired() || node.isTakenDown()) return false;
            const SensitiveCString url(node.getPublicLink(true));
            if (!url || !hasPublicNodeKey(url.get(), node.isFolder()))
                return false;
            out.links.emplace_back(std::as_bytes(std::span(url.get(), std::strlen(url.get()))));
            return true;
        };
        if (all) {
            const std::unique_ptr<mega::MegaNodeList> links(
                impl_->api->getPublicLinks(mega::MegaApi::ORDER_DEFAULT_ASC));
            if (!links || links->size() < 0 || static_cast<std::size_t>(links->size()) > DriveSnapshot::maxNodes)
                return nativeResult(mega::MegaError::API_EINTERNAL);
            for (int i = 0; i < links->size(); ++i) {
                if (cancelled()) return {AccountStatus::cancelled};
                auto* node = links->get(i);
                if (!node || (!node->isFile() && !node->isFolder()) || !node->isExported() ||
                    node->isExpired() || node->isTakenDown() || !impl_->api->isInCloud(node) ||
                    impl_->api->getAccess(node) != mega::MegaShare::ACCESS_OWNER ||
                    !seen.insert(node->getHandle()).second) continue;
                if (!collect(*node)) return nativeResult(mega::MegaError::API_EINTERNAL);
                ++out.completed;
            }
            return impl_->requireNodes();
        }

        // Bind confirmation to the exact link, not just its file name or list position.
        const auto resolve = [&](const LinkTarget& target) {
            auto node = impl_->ownedChild(target.parent, target.handle, target.name);
            if (node && (node->isExported() != target.publicHandle.has_value() ||
                         (target.publicHandle && node->getPublicHandle() != *target.publicHandle)))
                node.reset();
            return node;
        };
        if (targets.size() > 1 && action != LinkAction::copy) {
            for (const auto& target : targets) {
                if (cancelled()) return {AccountStatus::cancelled};
                if (!resolve(target)) return nativeResult(mega::MegaError::API_ENOENT);
            }
        }
        for (const auto& target : targets) {
            if (cancelled()) return {AccountStatus::cancelled};
            ready = impl_->requireNodes();
            if (ready.status != AccountStatus::success) return ready;
            auto node = resolve(target);
            if (!node) return nativeResult(mega::MegaError::API_ENOENT);
            if (action == LinkAction::create || action == LinkAction::revoke) {
                const auto request = impl_->request(stop, deadlineFor(std::chrono::seconds{60}),
                    [&](auto& sdk, auto& listener) {
                        if (action == LinkAction::create) sdk.exportNode(node.get(), 0, false, false, &listener);
                        else sdk.disableExport(node.get(), &listener);
                    });
                if (request.status != AccountStatus::success) return request;
                ready = impl_->requireNodes();
                if (ready.status != AccountStatus::success) return ready;
                node = impl_->ownedChild(target.parent, target.handle, target.name);
                if (!node || node->isExported() != (action == LinkAction::create))
                    return nativeResult(mega::MegaError::API_EINTERNAL);
            }
            if (batch && action == LinkAction::create && (!nodeHandleValid(node->getPublicHandle()) ||
                node->isExpired() || node->isTakenDown())) return nativeResult(mega::MegaError::API_EINTERNAL);
            ++out.completed;
            if (batch && batch->progress) batch->progress(out.completed, target.handle);
            if (!batch && action != LinkAction::revoke && !collect(*node))
                return nativeResult(mega::MegaError::API_EINTERNAL);
        }
        return impl_->requireNodes();
    };
    out.result = run();
    if (out.result.status != AccountStatus::success) out.links.clear();
    return out;
}

UploadFolderResult MegaAccountSession::ensureUploadFolder(std::uint64_t parent, std::string_view directory,
                                                           core::StopToken stop, const std::atomic_bool* pause,
                                                           bool createMissing) {
    if (!nodeHandleValid(parent)) return {{AccountStatus::invalidInput}};
    std::lock_guard lock(impl_->mutex);
    const auto lookup = [&](std::uint64_t id, const std::string& name) -> UploadFolderResult {
        while (pause && pause->load() && !stop.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds{80});
        if (stop.stop_requested()) return {{AccountStatus::cancelled}};
        const auto ready = impl_->requireNodes();
        if (ready.status != AccountStatus::success) return {ready};
        const auto folder = impl_->driveFolder(id);
        if (!folder || impl_->api->getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER)
            return {nativeResult(mega::MegaError::API_EACCESS)};
        const std::unique_ptr<mega::MegaSearchFilter> filter(mega::MegaSearchFilter::createInstance());
        filter->byLocationHandle(id);
        filter->byName(name.c_str());
        const std::unique_ptr<mega::MegaCancelToken> cancel(mega::MegaCancelToken::createInstance());
        const core::StopCallback stopSearch(stop, [&cancel] { cancel->cancel(); });
        const std::unique_ptr<mega::MegaNodeList> matches(
            impl_->api->getChildren(filter.get(), mega::MegaApi::ORDER_NONE, cancel.get()));
        if (stop.stop_requested()) return {{AccountStatus::cancelled}};
        const auto current = impl_->requireNodes();
        if (current.status != AccountStatus::success) return {current};
        if (!matches || matches->size() < 0) return {nativeResult(mega::MegaError::API_EINTERNAL)};
        std::optional<std::uint64_t> found;
        for (int i = 0; i < matches->size(); ++i) {
            auto* node = matches->get(i);
            if (!node || !node->getName()) return {nativeResult(mega::MegaError::API_EINTERNAL)};
            if (name != node->getName()) continue;
            if (found || !node->isFolder()) return {nativeResult(mega::MegaError::API_EEXIST)};
            const auto owned = impl_->ownedChild(id, node->getHandle(), name);
            if (!owned || !owned->isFolder()) return {nativeResult(mega::MegaError::API_EACCESS)};
            found = owned->getHandle();
        }
        return {{AccountStatus::success}, found};
    };
    const auto create = [&](std::uint64_t id, const std::string& name) -> UploadFolderResult {
        if (!createMissing) return {nativeResult(mega::MegaError::API_ENOENT)};
        std::optional<RemoteNode> node;
        const auto result = impl_->writeChild(id, {}, {}, name, stop, &node);
        if (!node) return {result};
        return {result, node->handle, true};
    };
    return drive::ensureDirectory(parent, canonicalUploadName(std::string(directory)), stop, lookup, create);
}

AccountResult MegaAccountSession::createFolder(std::uint64_t parent, const std::string& name,
                                                core::StopToken stop) {
    std::lock_guard lock(impl_->mutex);
    return impl_->writeChild(parent, {}, {}, name, stop);
}

AccountResult MegaAccountSession::renameNode(std::uint64_t parent, std::uint64_t handle,
                                            const std::string& expected, const std::string& name,
                                            core::StopToken stop) {
    std::lock_guard lock(impl_->mutex);
    return impl_->writeChild(parent, handle, expected, name, stop);
}

bool detail::describeImport(mega::MegaApi& api, mega::MegaNode& root, ImportInfo& result, core::StopToken stop)
{
    struct Side {
        mega::MegaApi& api;
        bool safe(mega::MegaNode& node) const {
            return nodeHandleValid(node.getHandle()) && node.isNodeKeyDecrypted() && !node.isTakenDown();
        }
        auto children(mega::MegaNode& node) const {
            return std::unique_ptr<mega::MegaNodeList>(api.getChildren(&node, mega::MegaApi::ORDER_NONE));
        }
    } source{api};
    return describeTree(source, root, result, stop, DriveSnapshot::maxNodes);
}

AccountUploadResult MegaAccountSession::importPublic(const ImportGrant& grant, std::uint64_t parent,
                                                    core::StopToken stop)
{
    std::lock_guard lock(impl_->mutex);
    AccountUploadResult out{{AccountStatus::invalidInput}};
    out.sessionOpen = impl_->api != nullptr;
    const auto& info = grant.info;
    auto* node = grant.node.get();
    if (!node || (!node->isPublic() && !node->isForeign()) || !nodeHandleValid(parent) ||
        node->getHandle() != info.handle || !node->getName() || info.name != node->getName() ||
        !validUploadName(info.name) || info.folder != node->isFolder() || info.bytes < 0) return out;
    const auto execute = [&]() -> AccountResult {
        if (stop.stop_requested()) return stopped(stop);
        const auto ready = impl_->requireNodes();
        if (ready.status != AccountStatus::success) return ready;
        Storage storage{{AccountStatus::sdkError}};
        auto rc = impl_->request(stop, deadlineFor(std::chrono::seconds{30}),
            [](auto& api, auto& listener) { api.getAccountDetails(&listener); }, &storage);
        if (rc.status != AccountStatus::success) return rc;
        if (storage.available < info.bytes) return nativeResult(mega::MegaError::API_EOVERQUOTA);
        auto& api = *impl_->api;
        auto folder = impl_->driveFolder(parent);
        const auto collision = [&](const std::string& name) {
            return std::unique_ptr<mega::MegaNode>(api.getChildNode(folder.get(), name.c_str()));
        };
        if (!folder || api.getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER)
            return nativeResult(mega::MegaError::API_EACCESS);
        const auto staged = uploadStagingName();
        if (collision(info.name) || collision(staged)) return nativeResult(mega::MegaError::API_EEXIST);
        // copyNode can version a same-name child. First copy to a unique name and verify the returned tree.
        std::uint64_t id = mega::INVALID_HANDLE;
        out.stagingName = staged;
        out.disposition = UploadDisposition::unknown;
        rc = impl_->request(stop, deadlineFor(std::chrono::minutes{5}), [&](auto& sdk, auto& listener) {
            sdk.copyNode(node, folder.get(), staged.c_str(), &listener);
        }, nullptr, &id);
        if (rc.status != AccountStatus::success) return rc;
        if (!nodeHandleValid(id)) return nativeResult(mega::MegaError::API_EINTERNAL);
        auto copy = impl_->ownedChild(parent, id, staged);
        if (!copy) return nativeResult(mega::MegaError::API_EINTERNAL);
        out.disposition = UploadDisposition::staged;
        out.stagingFolderHandle = parent;
        out.node = remoteNode(*copy);
        ImportInfo actual;
        if (!detail::describeImport(api, *copy, actual, stop) || actual.folder != info.folder ||
            actual.files != info.files || actual.folders != info.folders || actual.bytes != info.bytes ||
            actual.digest != info.digest) return stop.stop_requested() ? stopped(stop) :
                nativeResult(mega::MegaError::API_EINTERNAL);
        folder = impl_->driveFolder(parent);
        if (!folder || api.getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER)
            return nativeResult(mega::MegaError::API_EACCESS);
        if (collision(info.name)) return nativeResult(mega::MegaError::API_EEXIST);
        out.disposition = UploadDisposition::unknown;
        rc = impl_->request(stop, deadlineFor(std::chrono::seconds{60}), [&](auto& sdk, auto& listener) {
            sdk.renameNode(copy.get(), info.name.c_str(), &listener);
        });
        if (rc.status != AccountStatus::success) return rc;
        auto published = impl_->ownedChild(parent, id, info.name);
        if (!published) return nativeResult(mega::MegaError::API_EINTERNAL);
        out.node = remoteNode(*published);
        out.bytes = info.bytes;
        out.disposition = UploadDisposition::published;
        out.stagingFolderHandle.reset();
        out.stagingName.clear();
        return rc;
    };
    out.result = execute();
    if (out.result.status == AccountStatus::expiredSession) impl_->reset();
    out.sessionOpen = impl_->api != nullptr;
    return out;
}

AccountUploadResult MegaAccountSession::uploadTree(const fs::path& source,
    const std::vector<UploadTreeEntry>& entries, std::int64_t bytes, std::uint64_t destination,
    core::StopToken stop, UploadProgressObserver observer, const std::atomic_bool* pause,
    int connections, core::Bandwidth bandwidth, UploadPreviewWriter previews,
    UploadReceipts* progress, SaveUploadReceipt save, UploadRecovery recovery, const std::string& remoteRoot,
    UploadCapacity* capacity) {
    UploadReceipts local;
    const auto wait = [&] {
        while (pause && pause->load() && !stop.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds{80});
        return !stop.stop_requested();
    };
    const auto inspect = [&](std::uint64_t id) -> std::optional<tree::Member> {
        if (!wait()) return {};
        std::lock_guard lock(impl_->mutex);
        if (impl_->requireNodes().status != AccountStatus::success) return {};
        return impl_->inspectUpload(id);
    };
    const auto publish = [&](const UploadTreeEntry& entry, std::uint64_t parent, std::int64_t base)
        -> AccountUploadResult {
        if (!wait()) return {{AccountStatus::cancelled}};
        if (!entry.directory) {
            recovery.ordinal = static_cast<std::size_t>(&entry - entries.data());
            return uploadFile(source / entry.relative, parent, stop, std::chrono::hours{24},
                [&, base](const DownloadProgress& update) {
                    if (observer) observer({base + update.transferredBytes, bytes, update.bytesPerSecond});
                }, pause, connections, bandwidth, entry.part, previews, recovery);
        }
        const auto name = entry.relative.empty() && !remoteRoot.empty() ? remoteRoot :
            uploadName((entry.relative.empty() ? source : entry.relative).filename());
        std::lock_guard lock(impl_->mutex);
        AccountUploadResult result{{AccountStatus::invalidInput}};
        result.result = impl_->writeChild(parent, {}, {}, name, stop, &result.node);
        if (result.node) result.disposition = UploadDisposition::published;
        return result;
    };
    tree::FilePublisher files;
#ifdef MEGA_USE_WSUPLOAD
    UploadCapacity standalone{std::clamp(connections, 1, 20)};
    files.capacity = capacity ? capacity : &standalone;
    files.connections = connections;
    // Every member claims from the same live upload budget as loose files.
    // Standalone callers without a bandwidth pool still need a shared cap.
    if (!bandwidth) recovery.folderSlots = std::make_shared<core::SlotBudget>(std::clamp(connections, 1, 20));
    files.slotsChanged = recovery.slotChanged;
    files.send = [&](std::size_t index, std::uint64_t parent, core::StopToken token,
                     UploadProgressObserver update, std::function<void(int)> notify) {
        const auto& entry = entries[index];
        auto member = recovery;
        member.ordinal = index;
        member.slotChanged = [index, notify = std::move(notify), reportSlots = recovery.memberSlots](int count) {
            if (reportSlots) reportSlots(index, count);
            notify(count);
        };
        while (pause && pause->load() && !token.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
        if (token.stop_requested()) return AccountUploadResult{{AccountStatus::cancelled}};
        const auto report = [&](const DownloadProgress& progress) {
            if (recovery.memberProgress) recovery.memberProgress(index, &progress);
            update(progress);
        };
        report({0, entry.part.bytes, 0});
        auto result = uploadFile(source / entry.relative, parent, token, std::chrono::hours{24},
                                 report, pause, connections, bandwidth, entry.part, previews, std::move(member));
        if (recovery.memberProgress) recovery.memberProgress(index, nullptr);
        return result;
    };
#else
    (void)capacity;
#endif
    auto result = tree::upload(source, entries, bytes, destination, progress ? *progress : local,
                               save, inspect, publish, stop, observer, remoteRoot, files);
    result.sessionOpen = isOpen();
    if (!result.sessionOpen && result.treeConflict) {
        result.treeConflict = false;
        result.result = {AccountStatus::expiredSession};
    }
    return result;
}

AccountUploadResult MegaAccountSession::uploadFile(const fs::path &localFile,
                                                   std::uint64_t folderHandle, core::StopToken stop,
                                                   std::chrono::milliseconds timeout,
                                                   UploadProgressObserver observer, const std::atomic_bool* pause, int connections, core::Bandwidth bandwidth,
                                                   std::optional<UploadPart> part, UploadPreviewWriter previews,
                                                   UploadRecovery recovery,
                                                   std::optional<std::uint64_t> publishedHandle,
                                                   SaveUploadReceipt save) {
    auto deadline = deadlineFor(std::max(timeout, std::chrono::milliseconds::zero()));
    std::unique_lock lock(impl_->mutex);
    AccountUploadResult outcome{{AccountStatus::invalidInput}};
    outcome.sessionOpen = impl_->state != SessionState::signedOut;
    if (timeout <= std::chrono::milliseconds::zero() || !nodeHandleValid(folderHandle) ||
        !localFile.is_absolute() ||
        localFile.native().find(fs::path::value_type{}) != fs::path::string_type::npos) {
        return outcome;
    }
    if (part && (part->offset < 0 || part->bytes < 0 || part->offset > part->sourceBytes ||
                 part->bytes > part->sourceBytes - part->offset || part->index < 1 ||
                 part->count < part->index)) return outcome;
    const auto fileName = uploadName(localFile.filename()) + (part ? part->suffix() : std::string{});
    std::error_code fileError;
    if (!validUploadName(fileName) || (publishedHandle && !part) ||
        (!publishedHandle && !fs::is_regular_file(fs::symlink_status(localFile, fileError)))) {
        return outcome;
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        outcome.result = stopped(stop);
        return outcome;
    }
    outcome.result = impl_->requireNodes();
    outcome.sessionOpen = impl_->api != nullptr;
    if (outcome.result.status != AccountStatus::success) {
        return outcome;
    }
    auto &api = *impl_->api;
    auto folder = impl_->driveFolder(folderHandle);
    if (!folder || api.getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER) {
        outcome.result = nativeResult(mega::MegaError::API_EACCESS);
        return outcome;
    }
    if (publishedHandle) {
        // The SDK confirmed publication before the process stopped. This path
        // never opens a local file or starts a second transfer, even on mismatch.
        outcome = tree::recoverFile(*publishedHandle, folderHandle, fileName, part->bytes,
            [this](std::uint64_t id) { return impl_->inspectUpload(id); }, stop);
        outcome.sessionOpen = true;
        return outcome;
    }
    auto sourceNameTaken = [&] {
        return static_cast<bool>(
            std::unique_ptr<mega::MegaNode>(api.getChildNode(folder.get(), fileName.c_str())));
    };
    if (sourceNameTaken()) {
        outcome.result = nativeResult(mega::MegaError::API_EEXIST);
        return outcome;
    }

    auto source = openUploadSource(localFile);
    const auto stamp = source ? uploadSourceStamp(source.get()) : std::nullopt;
    const auto unchanged = [&] {
        return !part || (stamp->bytes == part->sourceBytes &&
            fs::last_write_time(localFile, fileError) == part->modified && !fileError);
    };
    if (!stamp || !unchanged()) {
        outcome.result = nativeResult(mega::MegaError::API_EREAD);
        return outcome;
    }
    const auto stagingName = uploadStagingName();
    const auto cache = fs::canonical(impl_->directory, fileError);
    if (fileError || cachePath(cache).empty()) {
        outcome.result = nativeResult(mega::MegaError::API_EWRITE);
        return outcome;
    }
    const UploadSnapshot snapshot(cache, stagingName);
    if (snapshot.file().empty()) {
        outcome.result = nativeResult(mega::MegaError::API_EWRITE);
        return outcome;
    }
    const auto uploadBytes = part ? part->bytes : stamp->bytes;
    UploadCheckpointKey scope{recovery.ordinal, folderHandle, uploadBytes};
    fs::path input;
    // Hashing or staging a range may take minutes. Keep sibling SDK callbacks
    // and cancellation responsive, and reject a replaced session on return.
    const auto generation = impl_->uploads.generation();
    lock.unlock();
    const auto copied = prepareUploadSource(source.get(), localFile, snapshot.file(),
        part ? part->offset : 0, stamp->bytes, stop, deadline, recovery.checkpoints, scope, input);
    lock.lock();
    if (generation != impl_->uploads.generation()) {
        outcome.sessionOpen = false;
        outcome.result = {AccountStatus::expiredSession};
        return outcome;
    }
    if (copied != CopyStatus::success || uploadSourceStamp(source.get()) != stamp || !unchanged()) {
        outcome.result = copied == CopyStatus::stopped ? stopped(stop) :
            nativeResult(copied == CopyStatus::writeError ? mega::MegaError::API_EWRITE : mega::MegaError::API_EREAD);
        return outcome;
    }
    if (input != localFile) source.reset();

    // The pinned SDK can replace a same-name node at transfer completion. Only upload to an
    // unused random name, and publish by renaming the resulting handle after another name check.
    outcome.result = impl_->requireNodes();
    outcome.sessionOpen = impl_->api != nullptr;
    if (outcome.result.status != AccountStatus::success) {
        return outcome;
    }
    folder = impl_->driveFolder(folderHandle);
    if (!folder || api.getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER) {
        outcome.result = nativeResult(mega::MegaError::API_EACCESS);
        return outcome;
    }
    const std::unique_ptr<mega::MegaNode> existingStage(
        api.getChildNode(folder.get(), stagingName.c_str()));
    if (sourceNameTaken() || existingStage) {
        outcome.result = nativeResult(mega::MegaError::API_EEXIST);
        return outcome;
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        outcome.result = stopped(stop);
        return outcome;
    }

    mega::MegaUploadOptions options;
    options.fileName = stagingName;
    if (stamp->seconds >= 0) {
        options.mtime = stamp->seconds;
    }
    detail::SlowUpload monitor;
    auto* watch = recovery.minimumBytesPerSecond ? &monitor : nullptr;
    AccountUpload listener(std::move(observer), watch, recovery.checkpoints, scope);
    const std::unique_ptr<mega::MegaCancelToken> cancel(mega::MegaCancelToken::createInstance());
    const core::StopCallback stopTransfer(stop, [&cancel] { cancel->cancel(); });
    const auto inputPath = sdkPath(input);
    outcome.stagingName = stagingName;
    outcome.disposition = UploadDisposition::unknown;
    std::optional<UploadTerminal> terminal;
    try {
#ifdef MEGA_USE_WSUPLOAD
        detail::WsUploadWindow window(bandwidth ? bandwidth->slotBudget : nullptr, connections, uploadBytes, recovery.folderSlots);
        detail::UploadChannels::Channel<mega::MegaApi> channel(impl_->uploads, api, listener.stopTarget, window.ceiling());
        mega::activity::Registration activity(stagingName, {
            recovery.memberConnections ? recovery.memberConnections(recovery.ordinal) : nullptr,
            recovery.connections, channel.window()});
        detail::SharedUploadWait wait{channel, listener.result, lock};
        const auto available = [&](bool paused) {
            const bool granted = window.poll(paused, [&](int grant) {
                channel.grant(grant);
                if (recovery.slotChanged) recovery.slotChanged(grant);
            });
            channel.reconcile(mega::MegaTransfer::TYPE_UPLOAD,
                              bandwidth && bandwidth->slotBudget ? bandwidth->slotBudget->limit() : connections);
            return granted ? detail::DispatchState::running : detail::DispatchState::pauseSdk;
        };
        // Do not enqueue a WS file before it owns at least one slot.
        while (available(pause && pause->load()) != detail::DispatchState::running) {
            if (stop.stop_requested() || Clock::now() >= deadline) {
                outcome.disposition = UploadDisposition::none;
                outcome.result = stopped(stop);
                return outcome;
            }
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            lock.lock();
            channel.check();
        }
#else
        auto& channel = api;
        auto& wait = listener.result;
        detail::SdkSlotWindow window{api, mega::MegaTransfer::TYPE_UPLOAD, bandwidth,
                                     uploadBytes, 0, recovery.slotChanged};
        api.setMaxConnections(mega::MegaTransfer::TYPE_UPLOAD, std::clamp(connections, 1, 20));
        const auto available = [&](bool paused) { return window.poll(paused); };
#endif
        core::BandwidthShare share{bandwidth};
        if (!channel.setMaxUploadSpeed(share.rate()) && share.rate() > 0) {
            outcome.disposition = UploadDisposition::none;
            outcome.result = nativeResult(mega::MegaError::API_EINTERNAL);
            return outcome;
        }
        api.startUploadByHandle(inputPath, folderHandle, cancel.get(), &options, &listener);
        terminal = detail::waitForTransfer(channel, mega::MegaTransfer::TYPE_UPLOAD, wait,
                                           deadline, stop, pause, share, watch, recovery,
                                           [&](bool paused) {
                                               listener.flush();
                                               const auto state = available(paused);
                                               const bool idle = paused || state != detail::DispatchState::running;
                                               listener.activity.sample(Clock::now(), idle, recovery);
                                               return state;
                                           });
        if (!terminal && stop.stop_requested()) {
            terminal = detail::settleUploadStop(wait, [&] {
                cancel->cancel();
                if (pause) channel.pauseTransfers(false, mega::MegaTransfer::TYPE_UPLOAD);
                listener.stopTarget.wake(api);
            });
        }
        if (!terminal) {
            cancel->cancel();
            impl_->reset();
            listener.flush();
            outcome.sessionOpen = false;
            outcome.result = stopped(stop);
            return outcome;
        }
        api.removeTransferListener(&listener);
        if (recovery.slotChanged) recovery.slotChanged(0);
        if (recovery.memberConnections) {
            if (auto meter = recovery.memberConnections(recovery.ordinal)) meter->store(0);
        } else if (recovery.connections) recovery.connections->store(0);
        listener.activity.sample(Clock::now(), false, recovery);
        if (terminal->sdkError != mega::MegaError::API_OK) listener.flush();
    } catch (const detail::UploadChannels::Retired&) {
        listener.flush();
        outcome.sessionOpen = false;
        outcome.result = {AccountStatus::expiredSession};
        return outcome;
    } catch (...) {
        cancel->cancel();
        impl_->reset();
        // Drain a late ACK or retry the pending snapshot after a journal error.
        try { listener.flush(); } catch (...) {}
        throw;
    }
    if (terminal->sdkError != mega::MegaError::API_OK) {
        if (terminal->cancelled && stop.stop_requested()) {
            outcome.result = {AccountStatus::cancelled, terminal->sdkError};
            if (terminal->cancelledBeforePublication(folderHandle, mega::INVALID_HANDLE,
                                                       mega::MegaError::API_EINCOMPLETE)) {
                folder = impl_->driveFolder(folderHandle);
                if (folder && !std::unique_ptr<mega::MegaNode>(api.getChildNode(folder.get(), stagingName.c_str()))) {
                    outcome.disposition = UploadDisposition::none;
                    outcome.stagingName.clear();
                }
            }
        } else {
            outcome.result = nativeResult(terminal->sdkError);
            outcome.disposition = UploadDisposition::none;
            outcome.stagingName.clear();
        }
        if (outcome.result.status == AccountStatus::expiredSession) {
            impl_->reset();
            outcome.sessionOpen = false;
        }
        return outcome;
    }
    outcome.result = impl_->requireNodes();
    outcome.sessionOpen = impl_->api != nullptr;
    if (outcome.result.status != AccountStatus::success) {
        return outcome;
    }
    std::unique_ptr<mega::MegaNode> stage(api.getNodeByHandle(terminal->handle));
    outcome.targetOverridden = terminal->targetOverridden;
    if (terminal->folder != folderHandle || terminal->bytes != uploadBytes || !stage ||
        stage->getHandle() != terminal->handle || !stage->isFile() ||
        stage->getSize() != uploadBytes || !stage->getName() || stage->getName() != stagingName) {
        outcome.result = nativeResult(mega::MegaError::API_EINTERNAL);
        return outcome;
    }

    outcome.node = remoteNode(*stage);
    outcome.bytes = terminal->bytes;
    outcome.disposition = UploadDisposition::staged;
    const auto actualFolder = stage->getParentHandle();
    if (nodeHandleValid(actualFolder)) {
        outcome.stagingFolderHandle = actualFolder;
    }
    if (source && (uploadSourceStamp(source.get()) != stamp || !unchanged())) {
        outcome.result = nativeResult(mega::MegaError::API_EREAD);
        return outcome;
    }
    if (outcome.targetOverridden || actualFolder != folderHandle) {
        outcome.result = nativeResult(mega::MegaError::API_ENOENT);
        return outcome;
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        outcome.result = stopped(stop);
        return outcome;
    }
    folder = impl_->driveFolder(folderHandle);
    if (!folder || api.getAccess(folder.get()) != mega::MegaShare::ACCESS_OWNER) {
        outcome.result = nativeResult(mega::MegaError::API_EACCESS);
        return outcome;
    }
    if (sourceNameTaken()) {
        outcome.result = nativeResult(mega::MegaError::API_EEXIST);
        return outcome;
    }

    // Rename only changes the name attribute of this handle. A concurrent same-name creation
    // can still leave two names in the folder, but this operation cannot replace the other node.
    outcome.result = impl_->request(stop, deadline, [&](auto &sdk, auto &rename) {
        sdk.renameNode(stage.get(), fileName.c_str(), &rename);
    });
    if (!impl_->api) {
        outcome.sessionOpen = false;
        outcome.disposition = UploadDisposition::unknown;
    } else if (outcome.result.status == AccountStatus::expiredSession) {
        impl_->reset();
        outcome.sessionOpen = false;
    } else if (outcome.result.status == AccountStatus::success) {
        outcome.disposition = UploadDisposition::published;
        outcome.stagingName.clear();
        outcome.stagingFolderHandle.reset();
        const std::unique_ptr<mega::MegaNode> published(api.getNodeByHandle(terminal->handle));
        const auto *name = published ? published->getName() : nullptr;
        outcome.node->displayName = name && name != stagingName ? name : fileName;
        if (save && part) {
            // A committed rename is final even if local storage is unavailable.
            // Never convert a persistence error into a new upload.
            try {
                const auto verified = tree::recoverFile(terminal->handle, folderHandle, fileName, uploadBytes,
                    [&](std::uint64_t) { return impl_->describeUpload(published.get()); }, {});
                if (verified.disposition == UploadDisposition::published) save(0, terminal->handle);
                else outcome.receiptFailed = true;
            } catch (const std::exception&) {
                outcome.receiptFailed = true;
            }
        }
        // Attributes are optional. A failed preview must never trigger a second upload of a published file.
        if (previews && (!part || part->count == 1) && published && name && fileName == name &&
            published->getParentHandle() == folderHandle && published->getSize() == uploadBytes &&
            (!published->hasThumbnail() || !published->hasPreview()) && !stop.stop_requested()) {
            try {
                // FFmpeg uses local files only. Siblings can submit and collect
                // transfers while it runs. Never reuse a replaced session.
                lock.unlock();
                bool ready = false;
                try { ready = previews(input, fileName, snapshot.thumbnail(), snapshot.preview(), stop); }
                catch (...) { lock.lock(); throw; }
                lock.lock();
                if (generation != impl_->uploads.generation()) {
                    outcome.sessionOpen = false;
                    return outcome;
                }
                if (ready) {
                    const auto until = std::min(deadline, deadlineFor(std::chrono::seconds{30}));
                    for (const bool isThumbnail : {true, false}) {
                        if (stop.stop_requested() || Clock::now() >= until) break;
                        std::unique_ptr<mega::MegaNode> target(api.getNodeByHandle(terminal->handle));
                        if (!target || !target->isFile() || target->getParentHandle() != folderHandle ||
                            target->getSize() != uploadBytes || !target->getName() || target->getName() != fileName ||
                            api.getAccess(target.get()) != mega::MegaShare::ACCESS_OWNER) break;
                        if (isThumbnail ? target->hasThumbnail() : target->hasPreview()) continue;
                        const auto path = sdkPath(isThumbnail ? snapshot.thumbnail() : snapshot.preview());
                        const auto attached = impl_->request(stop, until, [&](auto& sdk, auto& listener) {
                            if (isThumbnail) sdk.setThumbnail(target.get(), path.c_str(), &listener);
                            else sdk.setPreview(target.get(), path.c_str(), &listener);
                        }, nullptr, nullptr, nullptr, nullptr, &lock);
                        if (generation != impl_->uploads.generation()) break;
                        if (attached.status == AccountStatus::expiredSession) impl_->reset();
                        if (!impl_->api || attached.status != AccountStatus::success) break;
                    }
                }
            } catch (const std::exception&) {
                // The original node is already committed and verified.
            }
            outcome.sessionOpen = impl_->api != nullptr;
        }
    }
    return outcome;
}

void MegaAccountSession::endTemporarySession() noexcept {
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->state == SessionState::signedOut) return;
        impl_->detach();
        (void)impl_->request({}, deadlineFor(std::chrono::seconds{5}),
                             [](auto &api, auto &listener) { api.logout(&listener); });
        impl_->reset();
    } catch (...) {
        // Best effort only. The temporary client is destroyed immediately afterwards.
    }
}

AccountResult MegaAccountSession::localSignOut(core::StopToken stop,
                                               std::chrono::milliseconds timeout) {
    if (timeout <= std::chrono::milliseconds::zero()) {
        return {AccountStatus::invalidInput};
    }
    const auto deadline = deadlineFor(timeout);
    std::lock_guard lock(impl_->mutex);
    if (impl_->state == SessionState::signedOut) {
        return {AccountStatus::success};
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return stopped(stop);
    }
    impl_->detach();
    const auto result = impl_->request(
        stop, deadline, [](auto &api, auto &listener) { api.localLogout(&listener); });
    impl_->reset();
    return result;
}

} // namespace mb2::mega_service
