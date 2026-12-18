#include "core/cancellation.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace core = mb2::core;

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

bool handlesRegistration() {
    int observed = 0;
    const core::StopToken inert;
    const core::StopCallback noSource(inert, [&] { observed += 100; });
    core::StopSource source;
    auto requester = source;
    const auto token = source.get_token();
    {
        const core::StopCallback removed(token, [&] { observed += 100; });
    }
    const core::StopCallback counted(
        token, [increment = std::make_unique<int>(1), &observed] { observed += *increment; });
    if (token.stop_requested() || !requester.request_stop() || requester.request_stop() ||
        observed != 1 || !source.stop_requested()) {
        return false;
    }
    const core::StopCallback late(token, [&] { observed += 2; });
    return observed == 3 && !inert.stop_requested();
}

bool wakesWaiterOnStop() {
    core::StopSource source;
    std::condition_variable ready;
    std::mutex mutex;
    std::promise<void> predicateEntered;
    auto entered = predicateEntered.get_future();
    bool completed = true;
    std::thread waiter([&] {
        bool first = true;
        completed = core::waitUntil(ready, mutex, source.get_token(), Clock::now() + 2s, [&] {
            if (first) {
                first = false;
                predicateEntered.set_value();
            }
            return false;
        });
    });
    entered.wait();
    const auto start = Clock::now();
    const auto requested = source.request_stop();
    waiter.join();
    if (!requested || completed || Clock::now() - start >= 1500ms) {
        return false;
    }

    const auto deadline = Clock::now();
    return core::waitUntil(ready, mutex, source.get_token(), deadline, [] { return true; }) &&
           !core::waitUntil(ready, mutex, {}, deadline, [] { return false; });
}

bool waitsForRunningCallbackOnRemoval() {
    core::StopSource source;
    std::promise<void> callbackEntered;
    std::promise<void> releaseCallback;
    std::promise<void> destructorEntered;
    std::promise<bool> removed;
    auto mayFinish = releaseCallback.get_future();
    auto destructorResult = removed.get_future();
    std::atomic<bool> finished{false};
    using Callback = core::StopCallback<std::function<void()>>;
    auto registration = std::make_unique<Callback>(source.get_token(), [&] {
        callbackEntered.set_value();
        mayFinish.wait();
        finished.store(true);
    });

    std::thread requester([&] { source.request_stop(); });
    callbackEntered.get_future().wait();
    std::thread remover([&] {
        destructorEntered.set_value();
        registration.reset();
        removed.set_value(finished.load());
    });
    destructorEntered.get_future().wait();
    const auto removedTooSoon = destructorResult.wait_for(20ms) == std::future_status::ready;
    releaseCallback.set_value();
    requester.join();
    remover.join();
    return !removedTooSoon && destructorResult.get();
}

bool letsCallbackRemoveItself() {
    core::StopSource source;
    std::optional<core::StopCallback<std::function<void()>>> registration;
    bool called = false;
    registration.emplace(source.get_token(), [&] {
        called = true;
        registration.reset();
    });
    return source.request_stop() && called && !registration;
}

} // namespace

int main() {
    if (!handlesRegistration() || !wakesWaiterOnStop() || !waitsForRunningCallbackOnRemoval() ||
        !letsCallbackRemoveItself()) {
        std::cerr << "Cancellation notification or callback lifetime check failed.\n";
        return 1;
    }
    return 0;
}
