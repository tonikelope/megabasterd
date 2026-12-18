#pragma once

#include "smartproxy/proxy_catalog.hpp"
#include "mega/download_trace.hpp"
#include "smartproxy/proxy_credentials.hpp"
#include "smartproxy/route_policy.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace mega {
class MegaDownloadRouteProvider;
}

namespace mb2::mega_service {

struct SdkProxyRouteInput {
    smartproxy::CatalogEntry entry;
    // Load this credential from the same authorized entry before handing the input to the bridge.
    smartproxy::ProxyCredentialLoad preload;
};

enum class SdkProxyRoutePreparationStatus {
    ready,
    noEligibleRoutes,
    invalidLimits,
    tooManyRoutes,
    duplicateEndpoint,
};

enum class SdkProxyRouteRejectionReason {
    notReady,
    invalidCatalogEntry,
    unsupportedProtocol,
    credentialsUnavailable,
};

struct SdkProxyRouteRejection {
    std::int64_t catalogId;
    SdkProxyRouteRejectionReason reason;
    smartproxy::ProxyCredentialStatus credentialStatus;
};

struct SdkProxyRoutePreparation {
    SdkProxyRoutePreparationStatus status;
    std::shared_ptr<mega::MegaDownloadRouteProvider> provider{};
    std::vector<SdkProxyRouteRejection> rejected{};
};

// Prepare on the application worker that owns the authorized catalog selection and the preloaded
// secrets. Only ready results can be installed on a dedicated SDK instance. Abort a required-proxy
// job when preparation or SDK installation fails.
[[nodiscard]] SdkProxyRoutePreparation prepareSdkProxyRoutes(
    std::vector<SdkProxyRouteInput> inputs,
    smartproxy::RoutePolicy::Limits limits,
    std::chrono::milliseconds connectTimeout, DownloadTrace trace = {});

} // namespace mb2::mega_service
