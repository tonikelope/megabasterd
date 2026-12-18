#pragma once

#include "mega/mega_service.hpp"
#include "mega/download_transport.hpp"
#ifdef MB2_SDK_CHECKPOINTS
#include <mega/download_checkpoint.h>
#endif

#include <megaapi.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

namespace mb2::mega_service::detail {

template <typename Result> class Completion {
  public:
    void finish(Result result) {
        {
            std::lock_guard lock(mutex_);
            value_.emplace(std::move(result));
        }
        ready_.notify_one();
    }

    std::optional<Result> wait(std::chrono::steady_clock::time_point deadline,
                               const core::StopToken &stop) {
        if (!core::waitUntil(ready_, mutex_, stop, deadline,
                             [this] { return value_.has_value(); })) {
            return std::nullopt;
        }
        std::lock_guard lock(mutex_);
        return std::move(value_);
    }

  private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Result> value_;
};

class DownloadListener final : public mega::MegaTransferListener
#ifdef MB2_SDK_CHECKPOINTS
    , public mega::DownloadCheckpointProvider
#endif
{
  public:
    explicit DownloadListener(DownloadProgressObserver observer, const SdkResume* resume = nullptr,
                              LimitNotice* limit = nullptr)
        : observer_(std::move(observer)), checkpoint_(resume ? resume->checkpoint : nullptr), limit_(limit) {}

#ifdef MB2_SDK_CHECKPOINTS
    std::shared_ptr<mega::DownloadCheckpoint> downloadCheckpoint() const noexcept override {
        return checkpoint_;
    }
#endif

    void onTransferTemporaryError(mega::MegaApi*, mega::MegaTransfer*, mega::MegaError* error) noexcept override {
        reportLimit(error);
    }

    void onTransferUpdate(mega::MegaApi *, mega::MegaTransfer *transfer) noexcept override {
        if (!observer_) {
            return;
        }
        try {
            const auto total = std::max(0LL, transfer->getTotalBytes());
            observer_({std::clamp(transfer->getTransferredBytes(), 0LL, total), total,
                       std::max(0LL, transfer->getSpeed())});
        } catch (...) {
            // Disable a failing observer while leaving the transfer and SDK worker healthy.
            observer_ = nullptr;
        }
    }

    void onTransferFinish(mega::MegaApi *, mega::MegaTransfer *transfer,
                          mega::MegaError *error) override {
        const auto code = error->getErrorCode();
        if (code != mega::MegaError::API_OK) {
            reportLimit(error);
            result.finish({Status::sdkError, code});
            return;
        }

        auto outcome = FileResult{Status::success, code, transfer->getTotalBytes()};
        try {
            if (const auto *path = transfer->getPath()) {
                const auto text = std::string_view(path);
                outcome.path = std::filesystem::path(std::u8string(text.begin(), text.end()));
            }
        } catch (...) {
            outcome = {Status::sdkError, mega::MegaError::API_EINTERNAL};
        }
        result.finish(std::move(outcome));
    }

    Completion<FileResult> result;

  private:
    void reportLimit(mega::MegaError* error) noexcept {
        if (!limit_ || !error) return;
        const auto code = error->getErrorCode();
        if (code == mega::MegaError::API_ETOOMANYCONNECTIONS) {
            // The connection cap has no quota time-left value. Use the queue's rate backoff.
            limit_->report(DownloadLimit::from(429, 0));
        } else if (code == mega::MegaError::API_EOVERQUOTA || code == mega::MegaError::API_ERATELIMIT) {
            // MegaApiImpl converts its internal deciseconds to seconds.
            limit_->report(DownloadLimit::from(code == mega::MegaError::API_EOVERQUOTA ? 509 : 429,
                                               error->getValue()));
        }
    }
    DownloadProgressObserver observer_;
    std::shared_ptr<mega::DownloadCheckpoint> checkpoint_;
    LimitNotice* limit_;
};

} // namespace mb2::mega_service::detail
