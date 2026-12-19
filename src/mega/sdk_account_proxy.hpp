#pragma once

#include "mega/mega_account.hpp"
#include <atomic>

namespace mega {
class MegaApi;
class MegaRequestListener;
}

namespace mb2::mega_service::detail {
enum class Traffic : unsigned { download = 1, upload = 2, streaming = 4, doctor = 8, misc = 16 };
struct ProxySettings {
    AccountRoute route;
    unsigned mask = 0;
};
using ProxySnapshot = std::shared_ptr<const ProxySettings>;
inline std::atomic<ProxySnapshot> activeProxy{nullptr};
inline thread_local ProxySnapshot pinnedProxy;
inline thread_local Traffic dataTraffic = Traffic::download;
inline ProxySnapshot snapshot() {
    return pinnedProxy ? pinnedProxy : activeProxy.load();
}
inline void publishProxy(AccountRoute route, unsigned mask) {
    activeProxy.store(std::make_shared<const ProxySettings>(ProxySettings{std::move(route),mask}));
}
inline AccountRoute proxyFor(Traffic category) {
    const auto settings = snapshot();
    return settings && (settings->mask & static_cast<unsigned>(category)) ? settings->route : AccountRoute{};
}
// A transfer owns an immutable snapshot. Qt reuses worker threads, so restore
// both the previous activity and its snapshot when leaving a nested operation.
struct TrafficScope {
    Traffic previous = dataTraffic;
    ProxySnapshot previousSettings = pinnedProxy;
    explicit TrafficScope(Traffic category, ProxySnapshot settings = snapshot()) {
        dataTraffic = category;
        pinnedProxy = std::move(settings);
    }
    ~TrafficScope() { dataTraffic = previous; pinnedProxy = std::move(previousSettings); }
    TrafficScope(const TrafficScope&) = delete;
    TrafficScope& operator=(const TrafficScope&) = delete;
};
inline AccountRoute dataProxy() { return proxyFor(dataTraffic); }
void applyAccountProxy(mega::MegaApi& sdk, mega::MegaRequestListener& listener, const AccountRoute& route);
}
