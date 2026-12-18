#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <version>

#if defined(__cpp_lib_jthread) && (__cpp_lib_jthread >= 201911L) &&                                \
    !defined(MB2_FORCE_PORTABLE_STOP_TOKEN)
#include <stop_token>
#else
#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#endif

namespace mb2::core {

#if defined(__cpp_lib_jthread) && (__cpp_lib_jthread >= 201911L) &&                                \
    !defined(MB2_FORCE_PORTABLE_STOP_TOKEN)

using StopSource = std::stop_source;
using StopToken = std::stop_token;

template <typename Callback> class StopCallback {
  public:
    StopCallback(const StopToken &token, Callback callback)
        : callback_(token, std::move(callback)) {}

  private:
    std::stop_callback<Callback> callback_;
};

#else

namespace detail {

struct StopRegistration {
    virtual ~StopRegistration() = default;
    virtual void invoke() noexcept = 0;

    // Both flags are guarded by the owning stop state's mutex.
    bool removed = false;
    bool running = false;
};

template <typename Callback> struct TypedStopRegistration final : StopRegistration {
    explicit TypedStopRegistration(Callback callback) : callback_(std::move(callback)) {}
    void invoke() noexcept override { callback_(); }

  private:
    Callback callback_;
};

struct StopState {
    std::atomic<bool> requested{false};
    std::mutex mutex;
    std::condition_variable callbackFinished;
    std::thread::id requestingThread;
    std::vector<std::shared_ptr<StopRegistration>> registrations;
};

} // namespace detail

class StopToken {
  public:
    StopToken() = default;
    [[nodiscard]] bool stop_requested() const noexcept {
        return state_ && state_->requested.load(std::memory_order_acquire);
    }

  private:
    friend class StopSource;
    template <typename Callback> friend class StopCallback;
    explicit StopToken(std::shared_ptr<detail::StopState> state) : state_(std::move(state)) {}
    std::shared_ptr<detail::StopState> state_;
};

class StopSource {
  public:
    [[nodiscard]] StopToken get_token() const noexcept { return StopToken(state_); }
    [[nodiscard]] bool stop_requested() const noexcept { return get_token().stop_requested(); }

    bool request_stop() noexcept {
        const auto state = state_;
        if (!state) {
            return false;
        }

        std::vector<std::shared_ptr<detail::StopRegistration>> pending;
        {
            std::lock_guard lock(state->mutex);
            if (state->requested.exchange(true, std::memory_order_acq_rel)) {
                return false;
            }
            state->requestingThread = std::this_thread::get_id();
            pending.swap(state->registrations);
        }

        for (const auto &registration : pending) {
            {
                std::lock_guard lock(state->mutex);
                if (registration->removed) {
                    continue;
                }
                registration->running = true;
            }

            registration->invoke();

            {
                std::lock_guard lock(state->mutex);
                registration->running = false;
            }
            state->callbackFinished.notify_all();
        }
        return true;
    }

  private:
    std::shared_ptr<detail::StopState> state_ = std::make_shared<detail::StopState>();
};

template <typename Callback> class StopCallback {
  public:
    StopCallback(const StopToken &token, Callback callback) : state_(token.state_) {
        if (!state_) {
            return;
        }
        registration_ =
            std::make_shared<detail::TypedStopRegistration<Callback>>(std::move(callback));
        {
            std::lock_guard lock(state_->mutex);
            if (!state_->requested.load(std::memory_order_acquire)) {
                state_->registrations.push_back(registration_);
                return;
            }
        }
        registration_->invoke();
    }

    ~StopCallback() {
        if (!registration_) {
            return;
        }
        std::unique_lock lock(state_->mutex);
        registration_->removed = true;
        std::erase(state_->registrations, registration_);
        if (state_->requestingThread != std::this_thread::get_id()) {
            state_->callbackFinished.wait(lock, [this] { return !registration_->running; });
        }
    }

    StopCallback(const StopCallback &) = delete;
    StopCallback &operator=(const StopCallback &) = delete;

  private:
    std::shared_ptr<detail::StopState> state_;
    std::shared_ptr<detail::StopRegistration> registration_;
};

#endif

// Invoke with the wait mutex unlocked. It protects the ready predicate and is also acquired by
// the stop callback, so cancellation cannot be missed as the condition variable begins waiting.
template <typename Clock, typename Duration, typename Predicate>
bool waitUntil(std::condition_variable &condition, std::mutex &mutex, const StopToken &stop,
               const std::chrono::time_point<Clock, Duration> &deadline, Predicate ready) {
    const StopCallback wakeOnStop(stop, [&] {
        std::lock_guard lock(mutex);
        condition.notify_all();
    });
    std::unique_lock lock(mutex);
    condition.wait_until(lock, deadline, [&] { return ready() || stop.stop_requested(); });
    return ready();
}

} // namespace mb2::core
