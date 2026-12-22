#include "mega/sdk_audit.hpp"
#include "mega/sdk_path.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "mega/sdk_permissions.hpp"
#include "mega/private_download.hpp"
#include "mega/transfer_wait.hpp"
#include "mega/sdk_slot_window.hpp"
#include "mega/mega_public_folder.hpp"
#include "mega/download_transport.hpp"
#include "mega/folder_link.hpp"
#include "mega/sdk_download_listener.hpp"

#include <megaapi.h>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <system_error>
#include <utility>

namespace mb2::mega_service {
namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr std::size_t handleLength = 8;
constexpr std::size_t folderKeyLength = 22;
constexpr std::size_t maxPageSize = 512;
constexpr auto maxNodeOffset = static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::string_view sdkPrefix = "https://mega.nz/folder/";

class SdkFolderLink {
  public:
    explicit SdkFolderLink(const detail::FolderLink &link) {
        auto out = std::ranges::copy(sdkPrefix, bytes_.begin()).out;
        out = std::ranges::copy(link.handle, out).out;
        *out++ = '#';
        std::ranges::copy(link.key, out);
    }

    ~SdkFolderLink() {
        volatile char *bytes = bytes_.data();
        for (std::size_t index = 0; index < bytes_.size(); ++index) {
            bytes[index] = '\0';
        }
    }

    SdkFolderLink(const SdkFolderLink &) = delete;
    SdkFolderLink &operator=(const SdkFolderLink &) = delete;

    const char *data() const noexcept { return bytes_.data(); }

  private:
    std::array<char, sdkPrefix.size() + handleLength + 1 + folderKeyLength + 1> bytes_{};
};

std::optional<fs::path> privateDirectory(const fs::path &directory) {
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
    return canonical;
}

Clock::time_point deadlineFor(std::chrono::milliseconds timeout) {
    const auto now = Clock::now();
    const auto maxWait =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now);
    return now + std::min(timeout, maxWait);
}

PublicFolderResult stopped(const core::StopToken &stop) {
    return {stop.stop_requested() ? PublicFolderStatus::cancelled : PublicFolderStatus::timedOut};
}

PublicFolderResult nativeResult(int code) {
    switch (code) {
    case mega::MegaError::API_OK:
        return {PublicFolderStatus::success};
    case mega::MegaError::API_EARGS:
    case mega::MegaError::API_EKEY:
        return {PublicFolderStatus::invalidLink, code};
    case mega::MegaError::API_ENOENT:
        return {PublicFolderStatus::notFound, code};
    default:
        return {PublicFolderStatus::sdkError, code};
    }
}

class FolderRequest final : public mega::MegaRequestListener {
  public:
    std::shared_ptr<mega::MegaNode> publicFile;
    void onRequestFinish(mega::MegaApi *, mega::MegaRequest *request, mega::MegaError *error) override {
        if (error->getErrorCode() == mega::MegaError::API_OK && request &&
            request->getType() == mega::MegaRequest::TYPE_GET_PUBLIC_NODE) {
            if (request->getFlag()) return result_.finish(mega::MegaError::API_EKEY);
            publicFile.reset(request->getPublicMegaNode());
        }
        result_.finish(error->getErrorCode());
    }

    std::optional<int> wait(Clock::time_point deadline, const core::StopToken &stop) {
        return result_.wait(deadline, stop);
    }

  private:
    detail::Completion<int> result_;
};

template <typename Submit>
PublicFolderResult request(std::unique_ptr<mega::MegaApi> &api, Clock::time_point deadline,
                           const core::StopToken &stop, Submit &&submit,
                           std::shared_ptr<mega::MegaNode>* file = nullptr) {
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return stopped(stop);
    }

    FolderRequest listener;
    try {
        std::forward<Submit>(submit)(*api, listener);
        const auto code = listener.wait(deadline, stop);
        if (!code) {
            api.reset();
            return stopped(stop);
        }
        api->removeRequestListener(&listener);
        if (file) *file = std::move(listener.publicFile);
        return nativeResult(*code);
    } catch (...) {
        // Close the SDK and join its callbacks before releasing the listener.
        api.reset();
        throw;
    }
}

PublicFolderNode describe(mega::MegaNode &node) {
    const auto *name = node.getName();
    auto kind = PublicFolderNodeKind::other;
    if (node.isFile()) {
        kind = PublicFolderNodeKind::file;
    } else if (node.isFolder()) {
        kind = PublicFolderNodeKind::folder;
    }
    return {node.getHandle(), kind, name ? name : "", node.getSize()};
}

std::unique_ptr<mega::MegaNode> scopedNode(mega::MegaApi &api, mega::MegaHandle rootHandle,
                                           mega::MegaHandle handle) {
    auto node = std::unique_ptr<mega::MegaNode>(api.getNodeByHandle(handle));
    if (!node) {
        return nullptr;
    }
    const std::unique_ptr<mega::MegaNode> root(api.getRootNode(node.get()));
    if (!root || root->getHandle() != rootHandle) {
        return nullptr;
    }
    return node;
}

} // namespace

struct MegaPublicFolderSession::Impl {
    explicit Impl(fs::path directory) : directory(std::move(directory)) {}

    void reset() {
        api.reset();
        root = selected = mega::INVALID_HANDLE;
        fileOnly = false;
    }

    std::unique_ptr<mega::MegaNode> lookup(mega::MegaHandle handle) const {
        auto node = scopedNode(*api, root, handle);
        if (!node) return {};
        const auto parent = [&](std::uint64_t current) -> std::optional<std::uint64_t> {
            std::unique_ptr<mega::MegaNode> ancestor;
            if (current != handle) ancestor.reset(api->getNodeByHandle(current));
            auto* item = current == handle ? node.get() : ancestor.get();
            if (!item || item->getParentHandle() == mega::INVALID_HANDLE) return {};
            return item->getParentHandle();
        };
        if (!detail::inFolderSelection(root, selected, fileOnly, handle, parent)) return {};
        return node;
    }

    fs::path directory;
    AccountRoute route;
    std::uint64_t downloadIdentity = 0;
    std::weak_ptr<const int> downloadSession;
    std::mutex mutex;
    std::unique_ptr<mega::MegaApi> api;
    mega::MegaHandle root = mega::INVALID_HANDLE;
    mega::MegaHandle selected = mega::INVALID_HANDLE;
    bool fileOnly = false;
};

bool isPublicFolderLink(std::string_view link) noexcept { return detail::parseFolderLink(link).has_value(); }

MegaPublicFolderSession::MegaPublicFolderSession(fs::path privateCacheDirectory)
    : impl_(std::make_unique<Impl>(std::move(privateCacheDirectory))) {}

MegaPublicFolderSession::~MegaPublicFolderSession() = default;

bool MegaPublicFolderSession::isOpen() const noexcept {
    std::lock_guard lock(impl_->mutex);
    return impl_->api != nullptr;
}

PublicFolderOpen MegaPublicFolderSession::open(std::string_view httpsLink, core::StopToken stop,
                                               std::chrono::milliseconds timeout, const PublicLinkGrant* account) {
    if (account && !account->validFor(true))
        return {{PublicFolderStatus::sdkError, mega::MegaError::API_ESID}};
    if (timeout <= std::chrono::milliseconds::zero()) {
        return {{PublicFolderStatus::invalidInput}};
    }
    const auto link = detail::parseFolderLink(httpsLink);
    if (!link) {
        return {{PublicFolderStatus::invalidLink}};
    }
    const auto deadline = deadlineFor(timeout);

    std::lock_guard lock(impl_->mutex);
    if (impl_->api) {
        return {{PublicFolderStatus::invalidState}};
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return {stopped(stop)};
    }
    const auto cache = privateDirectory(impl_->directory);
    if (!cache) {
        return {{PublicFolderStatus::invalidInput}};
    }

    auto api = std::make_unique<mega::MegaApi>(nullptr, sdkPath(*cache).c_str(), "MegaBasterd2");
    detail::applyOutputPermissions(*api);
    api->addRequestListener(&audit::requests);
    if (account || impl_->route || detail::dataProxy()) {
        const auto configured = request(api, deadline, stop, [&](auto& sdk, auto& listener) {
            detail::applyAccountProxy(sdk, listener, account ? account->route : impl_->route);
        });
        if (configured.status != PublicFolderStatus::success) return {configured};
    }
    if (account) {
        if (!account->validFor(true)) return {{PublicFolderStatus::sdkError, mega::MegaError::API_ESID}};
        api->setAccountAuth(account->token.get());
    }
    impl_->downloadIdentity = account ? account->identity : 0;
    impl_->downloadSession = account ? account->session : std::weak_ptr<const int>{};
    const auto login = request(api, deadline, stop, [&link](auto &sdk, auto &listener) {
        const SdkFolderLink canonical(*link);
        sdk.loginToFolder(canonical.data(), nullptr, false, &listener);
    });
    if (login.status != PublicFolderStatus::success) {
        return {login};
    }

    const auto fetched =
        request(api, deadline, stop, [](auto &sdk, auto &listener) { sdk.fetchNodes(&listener); });
    if (fetched.status != PublicFolderStatus::success) {
        return {fetched};
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return {stopped(stop)};
    }

    const std::unique_ptr<mega::MegaNode> root(api->getRootNode());
    if (!root || root->getHandle() == mega::INVALID_HANDLE || !root->isFolder()) {
        return {{PublicFolderStatus::sdkError, mega::MegaError::API_EINTERNAL}};
    }
    if (!root->isNodeKeyDecrypted()) {
        return {{PublicFolderStatus::invalidLink, mega::MegaError::API_EKEY}};
    }
    PublicFolderOpen result{{PublicFolderStatus::success}, describe(*root)};
    if (!link->selectedHandle.empty()) {
        std::array<char, handleLength + 1> encoded{};
        std::ranges::copy(link->selectedHandle, encoded.begin());
        const auto handle = mega::MegaApi::base64ToHandle(encoded.data());
        const auto selected = scopedNode(*api, root->getHandle(), handle);
        if (!selected) {
            return {{PublicFolderStatus::notFound}};
        }
        if (!selected->isNodeKeyDecrypted()) {
            return {{PublicFolderStatus::invalidLink, mega::MegaError::API_EKEY}};
        }
        auto entry = describe(*selected);
        if (link->selectedKind && entry.kind != *link->selectedKind) {
            return {{PublicFolderStatus::invalidLink}};
        }
        result.requestedNode.emplace(std::move(entry));
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return {stopped(stop)};
    }
    impl_->root = root->getHandle();
    impl_->selected = result.requestedNode ? result.requestedNode->handle : impl_->root;
    impl_->fileOnly = result.requestedNode && result.requestedNode->kind == PublicFolderNodeKind::file;
    impl_->api = std::move(api);
    return result;
}

ImportGrant resolvePublicImport(std::string_view link, const fs::path& directory,
    const AccountRoute& route, core::StopToken stop, bool authorize)
{
    if (stop.stop_requested() || (route && !route->valid())) return {};
    detail::TrafficScope importing(detail::Traffic::upload);
    ImportGrant result;
    if (isPublicFileLink(link)) {
        const auto cache = privateDirectory(directory);
        if (!cache) return {};
        const auto deadline = deadlineFor(std::chrono::seconds{60});
        auto api = std::make_unique<mega::MegaApi>(nullptr, sdkPath(*cache).c_str(), "MegaBasterd2");
        detail::applyOutputPermissions(*api);
        api->addRequestListener(&audit::requests);
        const auto configured = request(api, deadline, stop, [&](auto& sdk, auto& listener) {
            detail::applyAccountProxy(sdk, listener, route);
        });
        if (configured.status != PublicFolderStatus::success) return {};
        const auto resolved = request(api, deadline, stop, [&](auto& sdk, auto& listener) {
            sdk.getPublicNode(std::string(link).c_str(), &listener);
        }, &result.node);
        if (resolved.status != PublicFolderStatus::success || !result.node || !result.node->isPublic() ||
            !result.node->isFile() || !detail::describeImport(*api, *result.node, result.info, stop)) return {};
        if (!authorize) result.node.reset();
        return result;
    }
    if (!isPublicFolderLink(link)) return {};
    MegaPublicFolderSession session(directory);
    session.impl_->route = route;
    const auto opened = session.open(link, stop);
    if (opened.result.status != PublicFolderStatus::success || !opened.root) return {};
    auto& api = *session.impl_->api;
    const auto handle = opened.requestedNode ? opened.requestedNode->handle : opened.root->handle;
    auto node = scopedNode(api, opened.root->handle, handle);
    if (!node || !detail::describeImport(api, *node, result.info, stop) || stop.stop_requested()) return {};
    // Authorization includes the child tree. Bound depth and count before asking the SDK to recurse.
    if (authorize) {
        result.node.reset(api.authorizeNode(node.get()));
        if (!result.node || !result.node->isForeign() || result.node->getHandle() != handle) return {};
    }
    return result;
}

PublicFolderPage MegaPublicFolderSession::listChildren(std::uint64_t parentHandle,
                                                       std::size_t offset, std::size_t pageSize,
                                                       core::StopToken stop) {
    if (parentHandle == mega::INVALID_HANDLE || pageSize == 0 || pageSize > maxPageSize ||
        offset > maxNodeOffset - pageSize - 1) {
        return {{PublicFolderStatus::invalidInput}};
    }
    std::lock_guard lock(impl_->mutex);
    if (stop.stop_requested()) {
        return {stopped(stop)};
    }
    if (!impl_->api) {
        return {{PublicFolderStatus::invalidState}};
    }
    const auto parent = impl_->lookup(parentHandle);
    if (!parent || !parent->isFolder()) {
        return {{PublicFolderStatus::notFound}};
    }

    const std::unique_ptr<mega::MegaSearchFilter> filter(mega::MegaSearchFilter::createInstance());
    filter->byLocationHandle(parent->getHandle());
    const std::unique_ptr<mega::MegaSearchPage> pagination(
        mega::MegaSearchPage::createInstance(offset, pageSize + 1));
    const std::unique_ptr<mega::MegaCancelToken> cancel(mega::MegaCancelToken::createInstance());
    const core::StopCallback stopSearch(stop, [&cancel] { cancel->cancel(); });
    const std::unique_ptr<mega::MegaNodeList> children(impl_->api->getChildren(
        filter.get(), mega::MegaApi::ORDER_DEFAULT_ASC, cancel.get(), pagination.get()));
    if (stop.stop_requested()) {
        return {stopped(stop)};
    }
    if (!children || children->size() < 0) {
        return {{PublicFolderStatus::sdkError, mega::MegaError::API_EINTERNAL}};
    }

    const auto available = static_cast<std::size_t>(children->size());
    const auto count = std::min(pageSize, available);
    PublicFolderPage page{{PublicFolderStatus::success}};
    page.nodes.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        auto *node = children->get(static_cast<int>(index));
        if (!node) {
            return {{PublicFolderStatus::sdkError, mega::MegaError::API_EINTERNAL}};
        }
        page.nodes.push_back(describe(*node));
    }
    if (available > count) {
        page.nextOffset = offset + count;
    }
    return page;
}

PublicFolderSelection MegaPublicFolderSession::selectFile(std::uint64_t fileHandle,
                                                          core::StopToken stop) {
    if (fileHandle == mega::INVALID_HANDLE) {
        return {{PublicFolderStatus::invalidInput}};
    }
    std::lock_guard lock(impl_->mutex);
    if (stop.stop_requested()) {
        return {stopped(stop)};
    }
    if (!impl_->api) {
        return {{PublicFolderStatus::invalidState}};
    }
    const auto file = impl_->lookup(fileHandle);
    if (!file || !file->isFile()) {
        return {{PublicFolderStatus::notFound}};
    }
    if (!file->isNodeKeyDecrypted()) {
        return {{PublicFolderStatus::invalidLink, mega::MegaError::API_EKEY}};
    }
    return {{PublicFolderStatus::success}, describe(*file)};
}

PublicFolderDownload MegaPublicFolderSession::downloadFile(
    std::uint64_t fileHandle, const fs::path &privateEmptyStagingDirectory, core::StopToken stop,
    std::chrono::milliseconds timeout, DownloadProgressObserver observer,
    std::shared_ptr<mega::MegaDownloadRouteProvider> provider, TransferControl control, int connections, core::Bandwidth bandwidth) {
    auto deadline =
        timeout > std::chrono::milliseconds::zero() ? deadlineFor(timeout) : Clock::now();
    std::lock_guard lock(impl_->mutex);
    const auto outcome = [this](FileResult result) {
        return PublicFolderDownload{std::move(result), impl_->api != nullptr};
    };
    const auto interrupted = [&stop] {
        return FileResult{stop.stop_requested() ? Status::cancelled : Status::timedOut};
    };

    if (fileHandle == mega::INVALID_HANDLE || timeout <= std::chrono::milliseconds::zero()) {
        return outcome({Status::invalidInput});
    }
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return outcome(interrupted());
    }
    if (!impl_->api) {
        return outcome({Status::sdkError, mega::MegaError::API_EACCESS});
    }
    if ((impl_->downloadIdentity != 0) != (control.account != nullptr) ||
        (control.account && (!control.account->validFor(true) ||
         control.account->identity != impl_->downloadIdentity ||
         control.account->session.lock() != impl_->downloadSession.lock())))
        return outcome({Status::sdkError, mega::MegaError::API_ESID});
    const auto file = impl_->lookup(fileHandle);
    if (!file || !file->isFile()) {
        return outcome({Status::sdkError, mega::MegaError::API_ENOENT});
    }
    if (!file->isNodeKeyDecrypted()) {
        return outcome({Status::sdkError, mega::MegaError::API_EKEY});
    }
    const auto expectedSize = file->getSize();
    if (expectedSize < 0) {
        return outcome({Status::sdkError, mega::MegaError::API_EINTERNAL});
    }

    const auto directory = privateDirectory(privateEmptyStagingDirectory);
    std::error_code error;
    if (!directory || (control.resume ? !control.resume->owns || !control.resume->owns(*directory) :
                       !fs::is_empty(*directory, error) || error)) {
        return outcome({Status::unsafeDestination});
    }
    const auto staged = *directory / "download";
    const auto sdkDestination = sdkPath(staged);

    detail::DownloadListener listener(std::move(observer), control.resume, control.limit);
    const std::unique_ptr<mega::MegaCancelToken> cancel(mega::MegaCancelToken::createInstance());
    const core::StopCallback stopDownload(stop, [&cancel] { cancel->cancel(); });
    if (stop.stop_requested() || Clock::now() >= deadline) {
        return outcome(interrupted());
    }

    std::optional<FileResult> result;
    try {
#ifdef MB2_SDK_ROUTE_PROVIDER
        if (provider && !impl_->api->setPublicDownloadRouteProvider(provider)) {
            return outcome({Status::routeUnavailable});
        }
#else
        if (provider) return outcome({Status::routeUnavailable});
#endif
        detail::SdkSlotWindow window{*impl_->api, bandwidth, expectedSize, control};
        impl_->api->setMaxConnections(mega::MegaTransfer::TYPE_DOWNLOAD,
            connections ? std::clamp(connections, 1, core::SlotBudget::maximum) : (provider ? 2 : 4));
        core::BandwidthShare share{bandwidth};
        if (!impl_->api->setMaxDownloadSpeed(share.rate()) && share.rate() > 0)
            return outcome({Status::sdkError});
        impl_->api->startDownload(file.get(), sdkDestination.c_str(), nullptr, nullptr, false,
                                  cancel.get(), mega::MegaTransfer::COLLISION_CHECK_ALWAYSERROR,
                                  mega::MegaTransfer::COLLISION_RESOLUTION_NEW_WITH_N, false,
                                  &listener);
        result = detail::waitForTransfer(*impl_->api, mega::MegaTransfer::TYPE_DOWNLOAD,
                                         listener.result, deadline, stop, control, share, nullptr, {},
                                         [&window](bool paused) { return window.poll(paused); });
        if (!result) {
            // The caller may remove staging immediately. Join the SDK before releasing it.
            cancel->cancel();
            impl_->reset();
            return outcome(interrupted());
        }
        impl_->api->removeTransferListener(&listener);
#ifdef MB2_SDK_ROUTE_PROVIDER
        // Never allow a later direct transfer to inherit a previous proxy or credentials.
        if (provider && !impl_->api->setPublicDownloadRouteProvider({})) impl_->reset();
#endif
    } catch (...) {
        cancel->cancel();
        impl_->reset();
        throw;
    }

    if (stop.stop_requested() && (result->status == Status::success ||
                                  result->sdkError == mega::MegaError::API_EINCOMPLETE)) {
        return outcome({Status::cancelled});
    }
    if (result->status != Status::success) {
        return outcome(std::move(*result));
    }
    const auto &reported = result->path;
    if (result->bytes != expectedSize || reported.filename() != staged.filename() ||
        !fs::equivalent(reported.parent_path(), *directory, error) || error ||
        fs::symlink_status(staged, error).type() != fs::file_type::regular || error ||
        fs::file_size(staged, error) != static_cast<std::uintmax_t>(expectedSize) || error) {
        return outcome({Status::sdkError, mega::MegaError::API_EWRITE});
    }
    if (stop.stop_requested()) {
        return outcome({Status::cancelled});
    }
    result->path = staged;
    return outcome(std::move(*result));
}

void MegaPublicFolderSession::close() {
    std::lock_guard lock(impl_->mutex);
    impl_->reset();
}

} // namespace mb2::mega_service
