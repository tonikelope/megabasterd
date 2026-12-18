#include "mega/upload_tree.hpp"

#include <map>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <set>
#include <stdexcept>

namespace mb2::mega_service::tree {
namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t invalidHandle = (std::uint64_t{1} << 48) - 1;

// Validate *all* previously confirmed nodes before permitting a new write. The
// direct child counts also reject extra content before a folder can be shared.
std::optional<RemoteNode> verify(const std::string& rootName, const std::vector<UploadTreeEntry>& entries,
    const UploadReceipts& receipts, std::uint64_t destination, const Inspect& inspect, core::StopToken stop)
{
    std::optional<RemoteNode> root;
    std::map<fs::path, std::size_t> folders;
    std::vector<int> children(receipts.size());
    std::set<std::uint64_t> seen{destination};
    for (std::size_t i = 0; i < receipts.size(); ++i) {
        if (receipts[i] == pendingMember && !entries[i].directory) continue;
        if (stop.stop_requested() || receipts[i] >= invalidHandle || !seen.insert(receipts[i]).second) return {};
        const auto& entry = entries[i];
        const auto member = inspect(receipts[i]);
        if (!member || !member->owned || member->node.handle != receipts[i]) return {};
        auto parent = destination;
        if (i) {
            const auto found = folders.find(entry.relative.parent_path());
            if (found == folders.end() || --children[found->second] < 0) return {};
            parent = receipts[found->second];
        }
        const auto& node = member->node;
        if (parent != member->parent || node.displayName != (i ? uploadBaseName(entry.relative) : rootName)) return {};
        if (entry.directory) {
            if (node.kind != RemoteNodeKind::folder || member->children < 0 ||
                !folders.emplace(entry.relative, i).second) return {};
            children[i] = member->children;
        } else if (node.kind != RemoteNodeKind::file || node.bytes != entry.part.bytes) return {};
        if (!i) root = node;
    }
    for (int count : children) if (count != 0) return {};
    return root;
}
// Only the coordinator walks the source tree and creates directories. File
// workers never block a sibling on its network transfer or completion order.
class FolderPool {
    const FilePublisher& files_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<std::thread> workers_;
    std::deque<std::function<void()>> queue_;
    std::size_t busy_ = 0;
    bool closing_ = false;

    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            changed_.wait(lock, [&]{ return closing_ || !queue_.empty(); });
            if (queue_.empty()) return;
            auto work = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            work();
            lock.lock();
            --busy_;
            changed_.notify_all();
        }
    }

public:
    explicit FolderPool(const FilePublisher& files) : files_(files) {}
    FolderPool(const FolderPool&) = delete;
    ~FolderPool() { drain(); }

    bool submit(core::StopToken stop, std::function<void()> work) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            if (busy_ < static_cast<std::size_t>(files_.capacity->members(files_.connections))) {
                if (busy_ == workers_.size()) workers_.emplace_back([this] { run(); });
                queue_.push_back(std::move(work));
                ++busy_;
                changed_.notify_all();
                return true;
            }
            changed_.wait_for(lock, std::chrono::milliseconds{100});
        }
        return false;
    }

    void drain() {
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
        }
        changed_.notify_all();
        for (auto& worker : workers_) if (worker.joinable()) worker.join();
        workers_.clear();
    }
};
} // namespace

AccountUploadResult recoverFile(std::uint64_t handle, std::uint64_t parent,
    const std::string& name, std::int64_t bytes, const Inspect& inspect, core::StopToken stop)
{
    AccountUploadResult result{{AccountStatus::invalidInput}};
    if (!inspect || parent >= invalidHandle || handle >= invalidHandle || handle == parent ||
        name.empty() || bytes < 0) return result;
    if (stop.stop_requested()) return {{AccountStatus::cancelled}};
    const auto member = inspect(handle);
    if (stop.stop_requested()) return {{AccountStatus::cancelled}};
    if (!member || !member->owned || member->parent != parent || member->node.handle != handle ||
        member->node.kind != RemoteNodeKind::file || member->node.displayName != canonicalUploadName(name) ||
        member->node.bytes != bytes) {
        result.result = {AccountStatus::invalidState};
        result.treeConflict = true;
        return result;
    }
    result.result = {AccountStatus::success};
    result.node = member->node;
    result.bytes = bytes;
    result.disposition = UploadDisposition::published;
    return result;
}

AccountUploadResult upload(const fs::path& source, const std::vector<UploadTreeEntry>& entries,
    std::int64_t bytes, std::uint64_t destination, UploadReceipts& receipts, const SaveUploadReceipt& save,
    const Inspect& inspect, const Publish& publish, core::StopToken stop, const UploadProgressObserver& observer,
    const std::string& remoteRoot, const FilePublisher& files)
{
    AccountUploadResult result{{AccountStatus::invalidInput}};
    if (!source.is_absolute() || destination >= invalidHandle || bytes < 0 || !inspect || !publish ||
        entries.empty() || entries.size() > uploadEntryLimit || receipts.size() > entries.size() ||
        !entries.front().directory || !entries.front().relative.empty()) return result;
    const auto mismatch = [&] {
        AccountUploadResult error{{stop.stop_requested() ? AccountStatus::cancelled : AccountStatus::invalidState}};
        error.treeConflict = !stop.stop_requested();
        return error;
    };
    if (!validUploadRoot(remoteRoot)) return result;
    const auto rootName = remoteRoot.empty() ? uploadBaseName(source) : canonicalUploadName(remoteRoot);
    if (!validUploadName(rootName)) return result;
    if (!receipts.empty() && !verify(rootName, entries, receipts, destination, inspect, stop)) return mismatch();
    core::StopSource cancel;
    const core::StopCallback relay(stop, [&] { cancel.request_stop(); });
    const auto token = cancel.get_token();
    const bool parallel = files.capacity && files.send;
    std::mutex commits, meter;
    std::optional<AccountUploadResult> failed;
    std::int64_t completed = 0, transferred = 0, rate = 0;
    int granted = 0;
    for (std::size_t i = 0; i < receipts.size(); ++i) {
        if (receipts[i] == pendingMember || entries[i].directory) continue;
        if (entries[i].part.bytes < 0 || entries[i].part.bytes > bytes - transferred) return mismatch();
        transferred += entries[i].part.bytes;
    }
    if (!receipts.empty() && observer) observer({transferred, bytes, 0});
    receipts.resize(entries.size(), pendingMember);
    // Each worker owns a distinct vector element. Only storage and event
    // aggregation need serialization, never the network operation.
    const auto record = [&](std::size_t pos, AccountUploadResult reply) {
        const auto& entry = entries[pos];
        std::unique_lock lock(commits);
        if (reply.disposition == UploadDisposition::published) {
            reply.disposition = UploadDisposition::none;
            if (!reply.node || reply.node->handle >= invalidHandle ||
                reply.node->displayName != (pos ? uploadBaseName(entry.relative) : rootName) ||
                reply.node->kind != (entry.directory ? RemoteNodeKind::folder : RemoteNodeKind::file) ||
                (!entry.directory && reply.node->bytes != entry.part.bytes)) {
                reply.treeConflict = true;
            } else {
                receipts[pos] = reply.node->handle;
                try {
                    if (save) save(pos, receipts[pos]);
                    return true;
                } catch (...) { reply.receiptFailed = true; }
            }
        }
        if (reply.result.status == AccountStatus::success) reply.result = {AccountStatus::invalidState};
        if (!failed || (failed->disposition == UploadDisposition::none && reply.disposition != UploadDisposition::none))
            failed = std::move(reply);
        lock.unlock();
        cancel.request_stop();
        return false;
    };
    const auto send = [&](std::size_t pos, std::uint64_t parent) noexcept {
        std::int64_t offset = 0, speed = 0;
        int connections = 0;
        const auto update = [&](const DownloadProgress& progress) {
            std::lock_guard lock(meter);
            const auto sent = std::clamp(progress.transferredBytes, std::int64_t{0}, entries[pos].part.bytes);
            transferred += sent - offset;
            offset = sent;
            rate += progress.bytesPerSecond - speed;
            speed = progress.bytesPerSecond;
            if (observer) observer({transferred, bytes, rate});
        };
        const auto slots = [&](int count) {
            std::lock_guard lock(meter);
            granted += count - connections;
            connections = count;
            if (files.slotsChanged) files.slotsChanged(granted);
        };
        try {
            auto reply = files.send(pos, parent, token, update, slots);
            const bool ok = record(pos, std::move(reply));
            slots(0);
            update({ok ? entries[pos].part.bytes : offset, bytes, 0});
        } catch (...) {
            cancel.request_stop();
        }
    };
    FolderPool pool(files);
    std::size_t index = 0;
    const auto visit = [&](const UploadTreeEntry& entry, std::uint64_t parent) -> std::optional<std::uint64_t> {
        if (!entry.directory && (entry.part.bytes < 0 || entry.part.bytes > bytes - completed)) return {};
        const auto pos = index++;
        const auto base = completed;
        if (!entry.directory) completed += entry.part.bytes;
        if (receipts[pos] == pendingMember) {
            if (parallel && !entry.directory) {
                if (!pool.submit(token, [&, pos, parent] { send(pos, parent); })) return {};
                return 0; // Only directory handles are consumed by the walker.
            }
            if (!record(pos, publish(entry, parent, base))) return {};
        }
        return receipts[pos];
    };
    bool walked = false;
    try {
        walked = walkUploadTree(source, entries, destination, token, visit);
    } catch (...) { cancel.request_stop(); }
    if (!walked) cancel.request_stop();
    pool.drain();
    while (!receipts.empty() && receipts.back() == pendingMember) receipts.pop_back();
    if (failed || !walked || token.stop_requested() || completed != bytes || index != entries.size() ||
        receipts.size() != entries.size() || std::find(receipts.begin(), receipts.end(), pendingMember) != receipts.end()) {
        if (failed) result = std::move(*failed);
        if (stop.stop_requested()) result.result = {AccountStatus::cancelled};
        else if (!failed || result.result.status == AccountStatus::success) result.result = {AccountStatus::invalidState};
        return result;
    }
    const auto root = verify(rootName, entries, receipts, destination, inspect, stop);
    if (!root || stop.stop_requested()) return mismatch();
    result.result = {AccountStatus::success};
    result.node = root;
    result.bytes = completed;
    result.disposition = UploadDisposition::published;
    return result;
}
} // namespace mb2::mega_service::tree
