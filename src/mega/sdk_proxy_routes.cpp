#include "mega/sdk_proxy_routes.hpp"

#include "smartproxy/range_pace.hpp"
#include <megaapi.h>
#ifdef MB2_SDK_RANGE_DETAILS
#include <mega/downloadrange.h>
#endif

#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace mb2::mega_service {
namespace {

using smartproxy::CredentialId;
using smartproxy::ProxyCredentialStatus;
using smartproxy::ProxyEndpoint;
using smartproxy::ProxyProtocol;
using smartproxy::RouteOutcome;
using smartproxy::RoutePolicy;
using Result = SdkProxyRoutePreparationStatus;
using Rejection = SdkProxyRouteRejectionReason;

std::optional<mega::MegaDownloadRouteProtocol> sdkProtocol(ProxyProtocol protocol) noexcept
{
    using NativeProtocol = mega::MegaDownloadRouteProtocol;
    switch (protocol) {
    case ProxyProtocol::httpConnect:
        return NativeProtocol::httpConnect;
    case ProxyProtocol::httpsConnect:
        return NativeProtocol::httpsConnect;
    case ProxyProtocol::socks4RemoteDns:
        return NativeProtocol::socks4RemoteDns;
    case ProxyProtocol::socks5RemoteDns:
        return NativeProtocol::socks5RemoteDns;
    case ProxyProtocol::socks5:
        return std::nullopt;
    }
    return std::nullopt;
}

void wipe(std::string& value) noexcept
{
    volatile auto* bytes = value.data();
    for (std::size_t index = 0; index < value.size(); ++index) {
        bytes[index] = '\0';
    }
}

class PreparedEndpoint {
public:
    PreparedEndpoint(mega::MegaDownloadRouteProtocol protocol, const ProxyEndpoint& endpoint, long timeoutMs)
        : native{protocol, std::string(endpoint.host()), endpoint.port(), {}, {}, timeoutMs}
    {
    }

    PreparedEndpoint(const PreparedEndpoint&) = delete;
    PreparedEndpoint& operator=(const PreparedEndpoint&) = delete;

    ~PreparedEndpoint()
    {
        wipe(native.username);
        wipe(native.password);
    }

    mega::MegaDownloadRouteEndpoint native;
    unsigned ordinal = 0;
    std::shared_ptr<smartproxy::RangePace> pace;
    DownloadTrace trace{};
    std::shared_ptr<smartproxy::RouteStatistics> statistics;
    RoutePolicy::Clock::duration cooldown{};
    mutable std::atomic_uint delivering{0};
};

struct EndpointKey {
    ProxyProtocol protocol;
    std::string_view host;
    std::uint16_t port;

    friend bool operator==(const EndpointKey&, const EndpointKey&) = default;
};

struct EndpointHash {
    std::size_t operator()(const EndpointKey& key) const noexcept
    {
        const auto hostHash = std::hash<std::string_view>{}(key.host);
        const auto authority = (static_cast<std::size_t>(key.port) << 4) ^ static_cast<std::size_t>(key.protocol);
        return hostHash ^ authority;
    }
};

// Keys borrow the host from their immutable, heap-owned values. Lookups borrow the host from
// the RoutePolicy lease, so acquisition never copies a host or authentication data.
using PreparedEndpoints = std::unordered_map<EndpointKey, std::shared_ptr<const PreparedEndpoint>, EndpointHash>;

RouteOutcome routeOutcome(mega::MegaDownloadRouteOutcome outcome) noexcept
{
    using NativeResult = mega::MegaDownloadRouteResult;
    if (outcome.originHttpStatus == 429) {
        return RouteOutcome::originRateLimited;
    }
    if (outcome.originHttpStatus == 509) {
        return RouteOutcome::originQuotaExceeded;
    }
    // A successful CONNECT does not prove that the tunnel can deliver a
    // complete body. Never treat an HTTP error or a local cancel as a stall.
    if (outcome.result == NativeResult::otherFailure &&
        (!outcome.originHttpStatus || outcome.originHttpStatus == 200 || outcome.originHttpStatus == 206) &&
        (!outcome.proxyConnectStatus || outcome.proxyConnectStatus == 200)) {
        switch (outcome.curlCode) {
        case 18: // partial file
        case 28: // timeout after connect or during the body
        case 52: // empty reply
        case 55: // send
        case 56: // receive
        case 92: // HTTP/2 stream closed before completion
            return RouteOutcome::proxyConnectionFailed;
        }
    }
    // A CONNECT refusal is a proxy response, even when it happens to be 403.
    // Never redirect origin errors or service waits to another route.
    if (!outcome.originHttpStatus && outcome.result != NativeResult::cancelled) {
        const auto tunnel = outcome.proxyConnectStatus;
        if (tunnel && tunnel != 200)
            return smartproxy::proxyFailure(tunnel, outcome.curlCode);
        if ((!tunnel && outcome.curlCode == 28) ||
            (outcome.result == NativeResult::proxyConnectionFailed && outcome.curlCode != 7))
            return smartproxy::proxyFailure(tunnel, outcome.curlCode);
    }
    if (outcome.result == NativeResult::proxyConnectionFailed &&
        (outcome.originHttpStatus == 200 || outcome.originHttpStatus == 206))
        return RouteOutcome::proxyConnectionFailed;
    switch (outcome.result) {
    case NativeResult::completed:
        return outcome.originHttpStatus == 200 || outcome.originHttpStatus == 206
                   ? RouteOutcome::completed : RouteOutcome::originRequestFailed;
    case NativeResult::cancelled:
        return RouteOutcome::cancelled;
    case NativeResult::proxyConnectionFailed:
        return outcome.originHttpStatus == 0 && outcome.proxyConnectStatus == 0
                   ? smartproxy::proxyFailure(0, outcome.curlCode)
                   : RouteOutcome::originRequestFailed;
    case NativeResult::proxyAuthenticationRejected:
        return outcome.originHttpStatus == 0 && outcome.proxyConnectStatus == 407
                   ? RouteOutcome::proxyAuthenticationRejected
                   : RouteOutcome::originRequestFailed;
    case NativeResult::originRateLimited:
        return RouteOutcome::originRateLimited;
    case NativeResult::originQuotaExceeded:
        return RouteOutcome::originQuotaExceeded;
    case NativeResult::tlsRejected:
        return RouteOutcome::originTlsRejected;
    case NativeResult::configurationRejected:
    case NativeResult::otherFailure:
        return RouteOutcome::originRequestFailed;
    }
    return RouteOutcome::originRequestFailed;
}

class SdkRouteLease final : public mega::MegaDownloadRouteLease
#ifdef MB2_SDK_RANGE_DETAILS
    , public mega::DownloadRangeObserver
#endif
{
public:
    SdkRouteLease(RoutePolicy::Lease route, std::shared_ptr<const PreparedEndpoint> endpoint, unsigned worker) noexcept
        : mWorker(worker), mRoute(std::move(route)), mEndpoint(std::move(endpoint))
    {
    }

    ~SdkRouteLease() override { releaseDelivery(); }

    const mega::MegaDownloadRouteEndpoint& endpoint() const noexcept override { return mEndpoint->native; }
#ifdef MB2_SDK_RANGE_DETAILS
    bool tooSlow(std::uint64_t received, bool limited) noexcept override
    {
        limited_ |= limited;
        if (received && !delivering_ && mEndpoint->trace.delivering && mRoute.active()) {
            delivering_ = true;
            if (mEndpoint->delivering.fetch_add(1, std::memory_order_relaxed) == 0)
                mEndpoint->trace.delivering->fetch_add(1, std::memory_order_relaxed);
        }
        if (!received || received >= event_.size || !mEndpoint->pace) return false;
        event_.slow = window_.retire(*mEndpoint->pace, mEndpoint->ordinal, received, limited,
                                     RoutePolicy::Clock::now(), event_.size - received);
        return event_.slow;
    }
    void range(std::uint32_t request, std::int64_t start, std::uint64_t size) noexcept override
    {
        event_.request = request;
        event_.start = start;
        event_.size = size;
    }
#endif
    void finished(mega::MegaDownloadRouteOutcome outcome) noexcept override
    {
        releaseDelivery();
        if (!mRoute.active()) return;
        const auto result = event_.slow && outcome.result == mega::MegaDownloadRouteResult::otherFailure &&
            (outcome.originHttpStatus == 200 || outcome.originHttpStatus == 206)
            ? RouteOutcome::proxyConnectionFailed : routeOutcome(outcome);
        const auto now = RoutePolicy::Clock::now();
        const bool quota = result == RouteOutcome::originQuotaExceeded && outcome.originHttpStatus == 509 &&
                           (!outcome.proxyConnectStatus || outcome.proxyConnectStatus == 200) && mEndpoint->statistics;
        if (quota) {
            const auto deadline = RoutePolicy::TimePoint::max() - mEndpoint->cooldown;
            mEndpoint->statistics->deferQuota(now >= deadline ? RoutePolicy::TimePoint::max() : now + mEndpoint->cooldown);
            if (mEndpoint->trace.routeQuota) mEndpoint->trace.routeQuota->store(true);
        }
        const auto until = mRoute.complete(result, now, limited_ ? 0 : event_.size);
        if (mEndpoint->pace) {
            if (until > now) mEndpoint->pace->blocked(mEndpoint->ordinal, now);
            else if (result == RouteOutcome::completed)
                mEndpoint->pace->completed(mEndpoint->ordinal, event_.size, start_, now);
        }
        event_.worker = mWorker;
        event_.ordinal = mEndpoint->ordinal;
        event_.http = outcome.originHttpStatus;
        event_.tunnel = outcome.proxyConnectStatus;
        event_.curl = outcome.curlCode;
        event_.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_).count();
        if (until > now && (quota || result == RouteOutcome::proxyUnavailable || result == RouteOutcome::proxyConnectionFailed ||
                            result == RouteOutcome::proxyAuthenticationRejected))
            event_.blockedMs = until == decltype(until)::max() ? -1 :
                std::chrono::ceil<std::chrono::milliseconds>(until - now).count();
        mEndpoint->trace(event_);
    }

private:
    void releaseDelivery() noexcept {
        if (std::exchange(delivering_, false) && mEndpoint->delivering.fetch_sub(1, std::memory_order_relaxed) == 1)
            mEndpoint->trace.delivering->fetch_sub(1, std::memory_order_relaxed);
    }
    bool limited_ = false;
    bool delivering_ = false;
    RoutePolicy::Clock::time_point start_{RoutePolicy::Clock::now()};
    smartproxy::RangePace::Window window_;
    DownloadEvent event_{DownloadEvent::Phase::route};
    unsigned mWorker;
    RoutePolicy::Lease mRoute;
    const std::shared_ptr<const PreparedEndpoint> mEndpoint;
};

class SdkRouteProvider final : public mega::MegaDownloadRouteProvider {
public:
    SdkRouteProvider(std::unique_ptr<RoutePolicy> policy, PreparedEndpoints endpoints) noexcept
        : mPolicy(std::move(policy)), mEndpoints(std::move(endpoints))
    {
    }

    std::unique_ptr<mega::MegaDownloadRouteLease> acquire(std::uint32_t) noexcept override
    {
        return leaseFor({});
    }

    std::unique_ptr<mega::MegaDownloadRouteLease> acquireForWorker(std::uint32_t, unsigned worker) noexcept override
    {
        return leaseFor(worker);
    }

private:
    std::unique_ptr<mega::MegaDownloadRouteLease> leaseFor(std::optional<unsigned> worker) noexcept
    {
        try {
            auto route = mPolicy->acquire(smartproxy::RouteMode::requiredProxy, RoutePolicy::Clock::now(), worker);
            if (!route || !route->endpoint()) {
                return {};
            }
            const auto& endpoint = *route->endpoint();
            const auto prepared = mEndpoints.find({endpoint.protocol(), endpoint.host(), endpoint.port()});
            if (prepared == mEndpoints.end()) {
                return {};
            }
            return std::make_unique<SdkRouteLease>(std::move(*route), prepared->second, worker ? *worker + 1 : 0);
        } catch (const std::exception&) {
            // The SDK treats a missing lease as unavailable and never opens a stock connection.
            return {};
        }
    }

private:
    const std::unique_ptr<RoutePolicy> mPolicy;
    const PreparedEndpoints mEndpoints;
};

std::optional<Rejection> validate(const SdkProxyRouteInput& input,
                                  const std::optional<mega::MegaDownloadRouteProtocol>& protocol) noexcept
{
    const auto& entry = input.entry;
    if (!entry.ready || input.preload.status == ProxyCredentialStatus::notReady) {
        return Rejection::notReady;
    }
    const auto credential = entry.endpoint.credential();
    if (entry.id <= 0 || !entry.endpoint.port() || entry.endpoint.host().empty() ||
        (credential.has_value() != !entry.vaultId.empty()) ||
        (credential && *credential != static_cast<CredentialId>(entry.id))) {
        return Rejection::invalidCatalogEntry;
    }
    if (!protocol) {
        return Rejection::unsupportedProtocol;
    }
    if (credential) {
        if (input.preload.status != ProxyCredentialStatus::loaded || !input.preload.credentials ||
            input.preload.credentials->username().empty() ||
            (*protocol == mega::MegaDownloadRouteProtocol::socks4RemoteDns &&
             (!input.preload.credentials->password().empty() || input.preload.credentials->username().size() > 255))) {
            return Rejection::credentialsUnavailable;
        }
    } else if (input.preload.status != ProxyCredentialStatus::notRequired || input.preload.credentials) {
        return Rejection::invalidCatalogEntry;
    }
    return std::nullopt;
}

} // namespace

SdkProxyRoutePreparation prepareSdkProxyRoutes(std::vector<SdkProxyRouteInput> inputs,
                                               RoutePolicy::Limits limits,
                                               std::chrono::milliseconds connectTimeout, DownloadTrace trace)
{
    using namespace std::chrono_literals;
    if (connectTimeout < 1ms || connectTimeout > 120s) {
        return {Result::invalidLimits};
    }

    std::unique_ptr<RoutePolicy> policy;
    try {
        policy = std::make_unique<RoutePolicy>(limits);
    } catch (const std::invalid_argument&) {
        return {Result::invalidLimits};
    }
    if (inputs.size() > limits.authorizedEndpoints) {
        return {Result::tooManyRoutes};
    }

    SdkProxyRoutePreparation result{Result::noEligibleRoutes};
    PreparedEndpoints prepared;
    std::vector<ProxyEndpoint> endpoints;
    prepared.reserve(inputs.size());
    endpoints.reserve(inputs.size());
    std::vector<std::shared_ptr<smartproxy::RouteStatistics>> session;
    session.reserve(inputs.size());
    const auto pace = inputs.size() > 1 ? std::make_shared<smartproxy::RangePace>(inputs.size()) : nullptr;
    for (auto& input : inputs) {
        const auto protocol = sdkProtocol(input.entry.endpoint.protocol());
        if (const auto rejected = validate(input, protocol)) {
            result.rejected.push_back({input.entry.id, *rejected, input.preload.status});
            continue;
        }

        auto& endpoint = input.entry.endpoint;
        auto native = std::make_shared<PreparedEndpoint>(*protocol, endpoint, static_cast<long>(connectTimeout.count()));
        session.push_back(input.entry.statistics);
        if (pace) pace->addRoute(input.entry.statistics);
        native->ordinal = static_cast<unsigned>(endpoints.size() + 1);
        native->trace = trace;
        native->statistics = input.entry.statistics;
        native->cooldown = std::max<RoutePolicy::Clock::duration>(limits.proxyCooldown, std::chrono::seconds{1});
        native->pace = pace;
        if (const auto& credentials = input.preload.credentials) {
            native->native.username.assign(credentials->username());
            native->native.password.assign(credentials->password());
        }
        const EndpointKey key{endpoint.protocol(), native->native.host, endpoint.port()};
        if (!prepared.emplace(key, std::move(native)).second) {
            result.status = Result::duplicateEndpoint;
            return result;
        }
        endpoints.push_back(std::move(endpoint));
    }

    if (endpoints.empty()) {
        return result;
    }
    if (!policy->replaceRoutes(endpoints, session)) {
        result.status = Result::duplicateEndpoint;
        return result;
    }
    result.provider = std::make_shared<SdkRouteProvider>(std::move(policy), std::move(prepared));
    result.status = Result::ready;
    return result;
}

} // namespace mb2::mega_service
