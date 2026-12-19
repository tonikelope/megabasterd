#pragma once
#include "mega/upload_checkpoint_store.hpp"
#include <chrono>
#include <mutex>
#include <utility>
#ifdef MB2_UPLOAD_CHECKPOINTS
#include <mega/upload_checkpoint.h>
#include <sodium.h>
#endif

namespace mb2::mega_service::detail {
#ifdef MB2_UPLOAD_CHECKPOINTS
// A listener is private to one file. Only the SDK thread touches last_ and
// next_. Swap the latest record under the lock, then do SQLite I/O outside it.
class UploadCheckpointPump : public mega::UploadCheckpointProvider {
    const UploadCheckpoints& storage_;
    UploadCheckpointKey key_;
    std::mutex mutex_;
    std::string restore_, pending_;
    long long offered_{};
    long long last_{};

    static void wipe(std::string& data) noexcept {
        if (!data.empty()) sodium_memzero(data.data(), data.size());
        data.clear();
    }

public:
    UploadCheckpointPump(const UploadCheckpoints& storage, const UploadCheckpointKey& key)
        : storage_(storage), key_(key) {
        if (storage_.load && key.size > 0) restore_ = storage_.load(key);
    }
    ~UploadCheckpointPump() override {
        wipe(restore_);
        wipe(pending_);
    }
    std::string takeUploadCheckpoint() noexcept override {
        return std::exchange(restore_, {});
    }
    bool wantsUploadCheckpoint(long long confirmed) noexcept override {
        if (!storage_.save || confirmed == last_ || confirmed <= 0 || confirmed >= key_.size) return false;
        // Keep every newly acknowledged state until the worker flushes.
        // Never skip the final update merely because a previous ACK was recent.
        offered_ = confirmed;
        return true;
    }
    void acceptUploadCheckpoint(std::string&& data) noexcept override {
        if (data.empty()) return;
        last_ = offered_;
        std::lock_guard lock(mutex_);
        wipe(pending_);
        pending_.swap(data);
    }
    void flush() {
        std::string snapshot;
        {
            std::lock_guard lock(mutex_);
            snapshot.swap(pending_);
        }
        if (snapshot.empty()) return;
        try {
            storage_.save(key_, snapshot);
        } catch (...) {
            std::lock_guard lock(mutex_);
            if (pending_.empty()) snapshot.swap(pending_);
            wipe(snapshot);
            throw;
        }
        wipe(snapshot);
    }
};
#else
struct UploadCheckpointPump {
    UploadCheckpointPump(const UploadCheckpoints&, const UploadCheckpointKey&) {}
    void flush() {}
};
#endif
} // namespace mb2::mega_service::detail
