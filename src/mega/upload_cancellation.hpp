#pragma once

#include "core/cancellation.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>

namespace mb2::mega_service::detail {

// A cancel token alone does not wake the SDK waiter. Also address the exact
// transfer once it has been tagged. Never cancel all uploads on the account.
class UploadStopTarget {
    std::atomic<int> tag_{-1};

public:
    void started(int tag) noexcept { tag_.store(tag); }
    void finished() noexcept { tag_.store(-1); }
    int tag() const noexcept { return tag_.load(); }

    template<class Api>
    void wake(Api& api) {
        const int tag = tag_.exchange(-1);
        if (tag >= 0) api.cancelTransferByTag(tag);
    }
};

struct UploadTerminal {
    int sdkError;
    std::uint64_t handle, folder;
    std::int64_t bytes;
    bool cancelled, targetOverridden;

    bool cancelledBeforePublication(std::uint64_t destination, std::uint64_t invalidHandle,
                                    int incomplete) const noexcept {
        return cancelled && sdkError == incomplete && handle == invalidHandle &&
               !targetOverridden && folder == destination;
    }
};

// A requested stop wakes the normal wait before the SDK has delivered onTransferFinish.
// Drain that callback on the worker with an independent, bounded wait. A timeout is
// inconclusive: the caller must retire the session and must not schedule a second upload.
template<class Completion, class Cancel>
std::optional<UploadTerminal> settleUploadStop(Completion& completion, Cancel cancel)
{
    cancel();
    return completion.wait(std::chrono::steady_clock::now() + std::chrono::seconds{3}, core::StopToken{});
}

} // namespace mb2::mega_service::detail
