#pragma once

#include "mega/playback.hpp"
#include <megaapi.h>
#include <cstring>
#include <mutex>
#include <condition_variable>

namespace mb2::mega_service::detail {

// The SDK owns the callback thread. It must never wait for the player socket.
// The listener outlives MegaApi, even if cancellation wins the race with a read.
class PlaybackListener final : public mega::MegaTransferListener {
    std::mutex mutex_;
    std::condition_variable changed_;
    std::span<std::byte> remaining_;
    bool finished_ = false, ok_ = false, closed_ = false;

public:
    bool onTransferData(mega::MegaApi*, mega::MegaTransfer*, char* data, std::size_t count) override {
        std::lock_guard lock(mutex_);
        if (closed_ || !data || count > remaining_.size()) {
            closed_ = true;
            return false;
        }
        std::memcpy(remaining_.data(), data, count);
        remaining_ = remaining_.subspan(count);
        return true;
    }

    void onTransferFinish(mega::MegaApi*, mega::MegaTransfer*, mega::MegaError* error) override {
        std::lock_guard lock(mutex_);
        ok_ = !closed_ && remaining_.empty() && error && error->getErrorCode() == mega::MegaError::API_OK;
        finished_ = true;
        changed_.notify_one();
    }

    template<class Start>
    bool receive(std::span<std::byte> output, const core::StopToken& stop, Start start) {
        {
            std::lock_guard lock(mutex_);
            if (closed_ || stop.stop_requested()) return false;
            remaining_ = output;
            finished_ = ok_ = false;
        }
        start();
        using namespace std::chrono;
        const bool finished = core::waitUntil(changed_, mutex_, stop, steady_clock::now() + seconds(120),
                                              [this] { return finished_; });
        std::lock_guard lock(mutex_);
        remaining_ = {};
        closed_ = !finished || !ok_ || stop.stop_requested();
        return !closed_;
    }
};
} // namespace mb2::mega_service::detail
