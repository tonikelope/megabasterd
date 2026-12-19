#pragma once
#include <functional>
#include <mutex>

namespace mb2::audit {
enum class Service { sdk, crypter, github, mail, feeds, dlc, automation };
inline std::mutex guard;
inline std::function<void(Service,int,int,bool)> sink;
inline void event(Service service, int action, int code = 0, bool finished = false) noexcept {
    try {
        std::lock_guard lock(guard);
        if (sink) sink(service, action, code, finished);
    } catch (...) {}
}
}
