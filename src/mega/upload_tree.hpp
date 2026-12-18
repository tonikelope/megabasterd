#pragma once
#include "mega/mega_account.hpp"

namespace mb2::mega_service::tree {

struct Member {
    RemoteNode node;
    std::uint64_t parent;
    bool owned;
    int children;
};

using Inspect = std::function<std::optional<Member>(std::uint64_t)>;
using Publish = std::function<AccountUploadResult(const UploadTreeEntry&, std::uint64_t, std::int64_t)>;

struct FilePublisher {
    UploadCapacity* capacity = nullptr;
    int connections = 6;
    std::function<AccountUploadResult(std::size_t, std::uint64_t, core::StopToken,
        UploadProgressObserver, std::function<void(int)>)> send;
    std::function<void(int)> slotsChanged;
};

// Only an authenticated receipt for this account and job can select a file.
// Never infer completion from an equivalent name and size at the destination.
[[nodiscard]] AccountUploadResult recoverFile(std::uint64_t handle, std::uint64_t parent,
    const std::string& name, std::int64_t bytes, const Inspect& inspect, core::StopToken stop);

[[nodiscard]] AccountUploadResult upload(const std::filesystem::path& source,
    const std::vector<UploadTreeEntry>& entries, std::int64_t bytes, std::uint64_t destination,
    UploadReceipts& receipts, const SaveUploadReceipt& save, const Inspect& inspect, const Publish& publish,
    core::StopToken stop, const UploadProgressObserver& observer = {}, const std::string& remoteRoot = {},
    const FilePublisher& files = {});

} // namespace mb2::mega_service::tree
