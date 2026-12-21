#include "mega/sdk_proxy_routes.hpp"
#include "mega/download_transport.hpp"

#include "platform/credential_store_backend.hpp"

#include "smartproxy/range_pace.hpp"
#include <megaapi.h>
#if __has_include(<mega/downloadrange.h>)
#include <mega/downloadrange.h>
#endif

#include <chrono>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using namespace mb2::mega_service;
using namespace mb2::smartproxy;
using NativeResult = mega::MegaDownloadRouteResult;
using Status = SdkProxyRoutePreparationStatus;
using Rejection = SdkProxyRouteRejectionReason;

constexpr std::int64_t authorizedId = 12;
constexpr auto activeCredential = static_cast<CredentialId>(authorizedId);
constexpr std::string_view vaultId = "0123456789abcdef0123456789abcdef";
constexpr char fixtureSecret[] = "\x01\x00\x04\x00\x04" "userpass";
unsigned vaultReads = 0;
unsigned vaultWrites = 0;

void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

RoutePolicy::Limits limits(std::size_t perEndpoint = 1)
{
    return {8, 2, perEndpoint, 1h};
}

CatalogEntry entry(std::int64_t id,
                   std::string_view address,
                   std::optional<CredentialId> credential = {},
                   bool ready = true)
{
    auto endpoint = ProxyEndpoint::parse(address, credential);
    require(endpoint.has_value(), "Invalid synthetic catalog fixture");
    return {id, std::move(*endpoint), credential ? std::string(vaultId) : std::string{}, ready};
}

SdkProxyRoutePreparation oneRoute()
{
    std::vector<SdkProxyRouteInput> inputs;
    inputs.push_back({entry(1, "http://proxy.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    return prepareSdkProxyRoutes(std::move(inputs), limits(), 5s);
}

void authorizationAndLifetime()
{
    std::vector<SdkProxyRouteInput> inputs;
    auto authenticated = entry(authorizedId, "https://proxy.example.test:8443", activeCredential);
    auto metrics = std::make_shared<mb2::smartproxy::RouteStatistics>();
    authenticated.statistics = metrics;
    auto preload = loadProxyCredentials(authenticated);
    require(preload.status == ProxyCredentialStatus::loaded && vaultReads == 1,
            "Authorized fixture secret did not preload exactly once");
    inputs.push_back({std::move(authenticated), std::move(preload)});
    inputs.push_back({entry(13, "http://locked.example.test:8080", static_cast<CredentialId>(13)),
                      {ProxyCredentialStatus::locked}});
    inputs.push_back({entry(14, "socks5://local-dns.example.test:1080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(15, "http://pending.example.test:8080", {}, false), {ProxyCredentialStatus::notReady}});
    mb2::mega_service::DownloadTrace trace;
    trace.delivering = std::make_shared<std::atomic_int>(0);
    auto prepared = prepareSdkProxyRoutes(std::move(inputs), limits(2), 120s, trace);
    require(prepared.status == Status::ready && prepared.provider && prepared.rejected.size() == 3,
            "Unavailable or unsupported entries prevented an authorized route from remaining usable");
    require(prepared.rejected[0].catalogId == 13 && prepared.rejected[0].reason == Rejection::credentialsUnavailable &&
                prepared.rejected[0].credentialStatus == ProxyCredentialStatus::locked &&
                prepared.rejected[1].reason == Rejection::unsupportedProtocol &&
                prepared.rejected[2].reason == Rejection::notReady,
            "Route preparation did not return precise rejection reasons");

    auto first = prepared.provider->acquire(101);
    auto second = prepared.provider->acquire(102);
    require(first && second && !prepared.provider->acquire(103), "Provider exceeded its required-route capacity");
    const auto& endpoint = first->endpoint();
    require(&endpoint == &second->endpoint() && endpoint.protocol == mega::MegaDownloadRouteProtocol::httpsConnect &&
                endpoint.host == "proxy.example.test" && endpoint.port == 8443 &&
                endpoint.connectTimeoutMs == 120000 && endpoint.username == "user" && endpoint.password == "pass",
            "Leases did not share the expected authorized endpoint and credential");
    prepared.provider.reset();
    require(first->endpoint().username == "user" && second->endpoint().password == "pass",
            "Destroying the provider invalidated its live leases");
    require(metrics->sample().active == 2, "Route statistics lost simultaneous leases");
#if __has_include(<mega/downloadrange.h>)
    require(!*trace.delivering, "Idle leases must not count as delivering");
    for (auto* lease : {first.get(), second.get()}) {
        auto* observer = dynamic_cast<mega::DownloadRangeObserver*>(lease);
        require(observer, "Range observer missing");
        observer->range(1, 0, 2048);
        (void)observer->tooSlow(12, false);
        (void)observer->tooSlow(13, false);
    }
    require(*trace.delivering == 1, "Two concurrent requests to one proxy counted twice");
#endif
    first->finished({NativeResult::completed, 200, 200, 0});
    first->finished({NativeResult::proxyConnectionFailed, 0, 0, 7});
    second.reset();
    require(!*trace.delivering, "Destroyed or completed route retained a delivery counter");
    const auto sample = metrics->sample();
    require(sample.active == 0 && sample.verified && sample.success == 1 && sample.proxyErrors == 0 &&
            sample.serviceErrors == 0, "Cancellation or repeated callback corrupted route statistics");
    first.reset();
    require(vaultReads == 1 && vaultWrites == 0, "An SDK acquisition or release accessed the vault");
}

void comparePace()
{
    const auto now = RangePace::Clock::now();
    RangePace pace{2};
    pace.addRoute();
    pace.addRoute();
    RangePace::Window sample;
    require(!sample.retire(pace, 1, 100, false, now) &&
            !sample.retire(pace, 1, 110, false, now + 10s), "Slow route had no proven alternative");
    pace.completed(1, 262144, now + 9s, now + 10s);
    require(!sample.retire(pace, 1, 111, false, now + 20s), "Compared a proxy with itself");
    pace.completed(2, 524288, now + 19s, now + 20s);
    require(!sample.retire(pace, 1, 112, false, now + 29s) &&
            sample.retire(pace, 1, 115, false, now + 30s), "Missed a trickling range");
    require(!sample.retire(pace, 1, 120, true, now + 40s) &&
            !sample.retire(pace, 1, 121, false, now + 41s) &&
            !sample.retire(pace, 1, 124, false, now + 51s), "Rate cap or old sample penalized a proxy");

    // A fast first block may belong to the very route which slows down next.
    // The other route is slower than that block but can still rescue the file.
    RangePace peers{3};
    for (int i = 0; i < 3; ++i) peers.addRoute();
    RangePace::Window formerLeader;
    peers.completed(1, 1048576, now, now + 1s);
    peers.completed(2, 262144, now, now + 2s);
    require(!formerLeader.retire(peers, 1, 100, false, now + 2s) &&
            formerLeader.retire(peers, 1, 200, false, now + 12s), "Fastest route hid its replacement");

    RangePace::Window burst;
    require(!burst.retire(peers, 3, 8192, false, now + 2s) &&
            !burst.retire(peers, 3, 131072, false, now + 2150ms) &&
            !burst.retire(peers, 3, 151552, false, now + 12s) &&
            burst.retire(peers, 3, 152064, false, now + 12200ms), "Initial burst hid a trickling range");

    peers.blocked(2, now + 13s);
    require(!formerLeader.retire(peers, 1, 300, false, now + 22s),
            "Blocked proxy still counted as a usable alternative");

    // A previous leader now trickles. The second-fastest route failed, but
    // the third one still delivered a verified range in this same window.
    const auto shared = std::make_shared<RouteStatistics>();
    RangePace pool{3};
    pool.addRoute();
    pool.addRoute();
    pool.addRoute(shared);
    RangePace::Window stalled;
    pool.completed(1, 1048576, now, now + 1s);
    pool.completed(2, 524288, now, now + 1s);
    pool.completed(3, 131072, now, now + 1s);
    pool.blocked(2, now + 2s);
    require(!stalled.retire(pool, 1, 500, false, now + 2s) &&
            stalled.retire(pool, 1, 1500, false, now + 12s),
            "Losing one route erased a healthy third alternative");

    // Another transfer using the same catalog has just blocked the only peer.
    // Wait out its cooldown. Pre-failure throughput is still stale.
    shared->begin();
    shared->end(RouteOutcome::proxyConnectionFailed, 1ms, now + 13s, 5s);
    pool.completed(2, 262144, now, now + 1s); // arrived late, before the failure
    require(!stalled.retire(pool, 1, 2000, false, now + 22s),
            "An old completion or another transfer's blocked route counted as healthy");
    shared->begin();
    shared->end(RouteOutcome::completed, 25ms, now + 24s, 5s);
    pool.completed(3, 262144, now + 23s, now + 24s);
    require(stalled.retire(pool, 1, 2500, false, now + 32s),
            "A fresh success after cooldown did not restore the alternative");
    pool.blocked(3, now + 18s); // delivered after the recovery above
    require(stalled.retire(pool, 1, 3000, false, now + 42s),
            "A late failure erased newer successful evidence");
}

void singleSlotPace()
{
    const auto now = RangePace::Clock::now();
    const auto spare = std::make_shared<RouteStatistics>();
    RangePace routes{2};
    routes.addRoute(std::make_shared<RouteStatistics>());
    routes.addRoute(spare);
    constexpr auto remaining = 1u << 20;
    RangePace::Window single, sibling;
    for (auto* window : {&single, &sibling})
        require(!window->retire(routes, 1, 32768, false, now, remaining) &&
                !window->retire(routes, 1, 32818, false, now + 10s, remaining),
                "A short dip abandoned a live route");
    require(single.retire(routes, 1, 32868, false, now + 20s, remaining),
            "An unusable first route held the only slot despite an idle spare");
    require(!sibling.retire(routes, 1, 32868, false, now + 20s, remaining),
            "More than one stalled worker raced for a single spare");

    RangePace::Window guarded;
    const auto attempt = [&](int seconds, unsigned bytes, bool limited = false, unsigned left = 1u << 20) {
        return guarded.retire(routes, 1, bytes, limited, now + std::chrono::seconds{seconds}, left);
    };
    require(!attempt(30, 1) && !attempt(40, 2) && !attempt(50, 3, true) &&
            !attempt(51, 4) && !attempt(61, 5), "A bandwidth cap counted as starvation");
    require(!attempt(62, 100000) && !attempt(72, 100001) &&
            !attempt(82, 100002, false, 8192), "A burst or a nearly complete tail was discarded");
    spare->begin();
    require(!attempt(92, 100003), "A busy spare prompted an unproven handoff");
    spare->end(RouteOutcome::proxyConnectionFailed, 1ms, now + 93s, 30s);
    require(!attempt(102, 100004) && !attempt(132, 100005),
            "A broken spare prompted an unproven handoff");
    spare->begin();
    spare->end(RouteOutcome::completed, 25ms, now + 133s, 30s);
    require(attempt(142, 100006), "A recovered spare was never considered");
}

void delayedFallback()
{
    const auto now = RangePace::Clock::now();
    const auto spare = std::make_shared<RouteStatistics>();
    RangePace pool{2};
    pool.addRoute();
    pool.addRoute(spare);
    spare->begin();
    spare->end(RouteOutcome::completed, 1s, now + 1s, 30s);
    pool.completed(2, 1048576, now, now + 1s);
    RangePace::Window late;
    const auto slow = [&](int t) {
        return late.retire(pool, 1, 100 + 5 * t, false, now + std::chrono::seconds{t}, 1u << 20);
    };
    require(!slow(40) && !slow(50), "An expired speed sample triggered the fast path");
    require(slow(60), "An old success permanently disqualified an idle verified route");

    RangePace::Window tail;
    const auto nearEnd = [&](int t, unsigned left) {
        return tail.retire(pool, 1, 1048576 - left, false, now + std::chrono::seconds{t}, left);
    };
    require(!nearEnd(70, 8192) && !nearEnd(80, 8142) && !nearEnd(90, 8092),
            "An uncertain alternative caused a premature tail retry");
    require(nearEnd(100, 8042), "The last few KiB kept a slot busy indefinitely");

    RangePace::Window close;
    for (int i = 0; i <= 4; ++i)
        require(!close.retire(pool, 1, 200 + 50 * i, false, now + 110s + 10s * i, 600 - 50 * i),
                "A short remaining wait caused the last chunk to be replayed");

    // The curl progress callbacks can split the fast prefix at any byte.
    // A final packet smaller than 80 KiB used to pollute the first slow window.
    for (const auto packet : {0u, 8191u, 10240u, 32768u, 76800u, 81919u, 81920u}) {
        RangePace split{2};
        split.addRoute();
        split.addRoute(spare);
        RangePace::Window fragmented;
        constexpr auto prefix = 1048576u - 8192u;
        const auto sample = [&](unsigned received, auto elapsed) {
            return fragmented.retire(split, 1, received, false, now + elapsed, 1048576u - received);
        };
        require(!sample(512, 0ms) && !sample(prefix - packet, 40ms) && !sample(prefix, 60ms) &&
                !sample(prefix + 50, 10100ms) && !sample(prefix + 100, 20100ms),
                "A fast prefix caused a premature handoff");
        require(sample(prefix + 150, 30100ms), "Packet boundaries delayed tail recovery");
    }

    // Another transfer's failure invalidates the old success after cooldown.
    spare->begin();
    spare->end(RouteOutcome::proxyConnectionFailed, 1ms, now + 151s, 30s);
    require(!slow(160) && !slow(180), "Expired evidence resurrected a failed proxy");
    spare->begin();
    spare->end(RouteOutcome::completed, 1s, now + 181s, 30s);
    require(slow(190), "Newly verified idle proxy did not recover");
    pool.completed(2, 65536, now + 60s, now + 191s);
    RangePace::Window comparable;
    for (int i = 0; i <= 2; ++i)
        require(!comparable.retire(pool, 1, 1000 + 5000 * i, false, now + 192s + 10s * i, 1u << 20),
                "A recent comparable speed prompted an unnecessary switch");
}

void quotaSwitch()
{
    auto first = entry(1, "http://first.example.test:8080");
    auto second = entry(2, "http://second.example.test:8080");
    first.statistics = std::make_shared<RouteStatistics>();
    second.statistics = std::make_shared<RouteStatistics>();
    DownloadTrace trace;
    trace.routeQuota = std::make_shared<std::atomic_bool>(false);
    std::vector<SdkProxyRouteInput> inputs;
    inputs.push_back({first, {ProxyCredentialStatus::notRequired}});
    inputs.push_back({second, {ProxyCredentialStatus::notRequired}});
    auto prepared = prepareSdkProxyRoutes(std::move(inputs), limits(), 5s, trace);
    require(prepared.provider != nullptr, "Could not prepare quota routes");
    auto request = prepared.provider->acquireForWorker(1, 0);
    require(request && request->endpoint().host == "first.example.test", "Initial route missing");
    request->finished({NativeResult::originQuotaExceeded, 509, 200, 22});
    const auto sample = first.statistics->sample();
    require(trace.routeQuota->load() && sample.quotaBlocked && sample.quotaLimits == 1 &&
            !sample.proxyErrors && sample.blockedUntil > RoutePolicy::Clock::now(), "Exit quota was not isolated");
    auto retry = prepared.provider->acquireForWorker(2, 0);
    require(retry && retry->endpoint().host == "second.example.test", "Quota kept the worker on an exhausted exit");
    retry->finished({NativeResult::originRateLimited, 429, 200, 22});
    require(!second.statistics->sample().quotaBlocked, "Rate limit confused with quota");
}

void typedOutcomeHealth()
{
    auto prepared = oneRoute();
    require(prepared.status == Status::ready && prepared.provider, "Could not prepare the outcome fixture");
    constexpr mega::MegaDownloadRouteOutcome neutral[] = {
        {NativeResult::originRateLimited, 429, 200, 22},
        {NativeResult::originQuotaExceeded, 509, 200, 22},
        {NativeResult::proxyConnectionFailed, 429, 0, 7},
        {NativeResult::proxyAuthenticationRejected, 509, 407, 22},
        {NativeResult::proxyConnectionFailed, 0, 200, 7},
        {NativeResult::proxyAuthenticationRejected, 407, 200, 22},
        {NativeResult::tlsRejected, 0, 200, 60},
        {NativeResult::otherFailure, 403, 200, 28},
        {NativeResult::otherFailure, 503, 200, 56},
        {NativeResult::cancelled, 200, 200, 28},
        {NativeResult::configurationRejected, 0, 0, 43},
        {NativeResult::cancelled, 0, 0, 0},
    };
    for (const auto outcome : neutral) {
        auto lease = prepared.provider->acquire(1);
        require(lease && lease->endpoint().host == "proxy.example.test", "A neutral SDK outcome changed route health");
        require(!prepared.provider->acquire(2), "Another lease bypassed the endpoint concurrency bound");
        lease->finished(outcome);
    }
    auto healthy = prepared.provider->acquire(3);
    require(healthy != nullptr, "Neutral outcomes exhausted the route");
    healthy->finished({NativeResult::completed, 200, 200, 0});
    healthy->finished({NativeResult::proxyConnectionFailed, 0, 0, 7});
    require(prepared.provider->acquire(4) != nullptr, "A second completion changed a terminal lease's health");

    constexpr mega::MegaDownloadRouteOutcome failures[]{
        {NativeResult::proxyConnectionFailed, 0, 0, 7},
        {NativeResult::proxyAuthenticationRejected, 0, 407, 22},
        {NativeResult::otherFailure, 0, 0, 28},
        {NativeResult::otherFailure, 0, 200, 28},
        {NativeResult::otherFailure, 200, 200, 28},
        {NativeResult::otherFailure, 200, 200, 18},
        {NativeResult::otherFailure, 206, 200, 56},
        {NativeResult::otherFailure, 0, 200, 52},
        {NativeResult::otherFailure, 206, 200, 92},
        {NativeResult::otherFailure, 0, 502, 56},
        {NativeResult::otherFailure, 0, 509, 56},
        {NativeResult::otherFailure, 0, 429, 56},
        {NativeResult::otherFailure, 0, 403, 56},
    };
    for (const auto outcome : failures) {
        auto failing = oneRoute();
        require(failing.provider != nullptr, "Could not prepare the failure fixture");
        auto lease = failing.provider->acquire(1);
        require(lease != nullptr, "Could not acquire the failure fixture");
        lease->finished(outcome);
        require(!failing.provider->acquire(2), "A confirmed proxy failure bypassed cooldown or fell back to direct");
    }
}

void prioritizeWorkingRoutes()
{
    const auto now = RoutePolicy::Clock::now();
    std::vector<CatalogEntry> routes;
    auto add = [&](const char* uri) {
        auto& next = routes.emplace_back(entry(static_cast<std::int64_t>(routes.size() + 1), uri));
        return next.statistics = std::make_shared<RouteStatistics>();
    };
    const auto failed = add("http://failed.example.test:8080");
    const auto fresh = add("http://fresh.example.test:8080");
    const auto blocked = add("http://blocked.example.test:8080");
    const auto spare = add("http://spare.example.test:8080");
    const auto fast = add("http://fast.example.test:8080");
    const auto stale = add("http://stale.example.test:8080");
    auto complete = [&](const auto& stats, auto duration, auto at) {
        stats->begin();
        stats->end(RouteOutcome::completed, duration, at, 5min, 1024 * 1024);
    };
    failed->begin();
    failed->end(RouteOutcome::proxyConnectionFailed, 1s, now - 10min, 5min);
    blocked->begin();
    blocked->end(RouteOutcome::proxyConnectionFailed, 1s, now, 5min);
    complete(fast, 500ms, now);
    complete(spare, 750ms, now);
    complete(stale, 100ms, now - 6min);
    require(fast->sample().bytesPerSecond == 2097152, "Range speed not measured in bytes per second");
    auto check = [&](bool shuffle, std::initializer_list<std::string_view> expected) {
        SmartProxyOptions options;
        options.randomOrder = shuffle;
        options.autoSlots = true;
        options.connections = 6;
        auto pool = mb2::mega_service::detail::prepareAuthorizedRoutes(routes, {}, options);
        require(options.connections == 5, "Eligible routes must remain available for recovery");
        require(pool.provider && options.eligible == 5, "Cooldown was lost in adaptive route selection");
        unsigned worker = 0;
        for (auto host : expected) {
            auto slot = pool.provider->acquireForWorker(0, worker++);
            require(slot && slot->endpoint().host == host, "Route order lost health, load or recent speed");
            slot->finished({NativeResult::cancelled, 0, 0, 0});
        }
    };
    for (bool shuffle : {false, true}) {
        check(shuffle, {"fast.example.test", "spare.example.test", "stale.example.test",
                        "fresh.example.test", "failed.example.test"});
        fast->begin();
        check(shuffle, {"spare.example.test", "fast.example.test"});
        fast->end(RouteOutcome::cancelled, 1s, now, 5min);
    }
    complete(fresh, 250ms, now);
    check(true, {"fresh.example.test", "fast.example.test"});
    fresh->begin();
    fresh->end(RouteOutcome::proxyConnectionFailed, 1s, now, 5min);
    require(!fresh->sample().verified && !fresh->sample().score(now) && !fresh->sample().bytesPerSecond,
            "A broken proxy retained its speed bonus");
    fresh->begin();
    fresh->end(RouteOutcome::proxyConnectionFailed, 1s, now + 1s, 5min);
    require(fresh->sample().observations == 2, "Parallel failures counted as multiple incidents");
    complete(fresh, 250ms, now + 11s);
    require(fresh->sample().score(now + 11s) < fast->sample().score(now + 11s), "A speed spike erased a failure");
    for (int i = 0; i < 16; ++i) complete(fresh, 250ms, now + 12s);
    const auto recovered = fresh->sample().score(now + 12s);
    require(recovered > 90 && recovered <= 100 && fresh->sample().score(now + 6min) == 70,
            "Recent recovery or stale speed not reflected in the score");
    for (auto outcome : {RouteOutcome::originRateLimited, RouteOutcome::originQuotaExceeded, RouteOutcome::cancelled}) {
        fresh->begin();
        fresh->end(outcome, 1s, now + 13s, 5min);
        require(fresh->sample().score(now + 13s) == recovered, "Origin or cancellation hurt proxy score");
    }
}

void rotateOnlyAfterData()
{
    std::vector<SdkProxyRouteInput> inputs;
    inputs.push_back({entry(1, "http://first.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(2, "http://second.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    auto options = limits();
    options.rotateAfterSuccess = true;
    auto prepared = prepareSdkProxyRoutes(std::move(inputs), options, 5s);
    require(prepared.provider != nullptr, "Could not prepare rotation");
    for (auto status : {204, 429, 509, 206}) {
        auto slot = prepared.provider->acquireForWorker(1, 0);
        require(slot && slot->endpoint().host == "first.example.test", "Non-data reply rotated a route");
        slot->finished({NativeResult::completed, status, 200, 0});
    }
    auto slot = prepared.provider->acquireForWorker(2, 0);
    require(slot && slot->endpoint().host == "second.example.test", "HTTP 206 did not rotate the worker");
    slot->finished({NativeResult::completed, 200, 200, 0});
    slot = prepared.provider->acquireForWorker(3, 0);
    require(slot && slot->endpoint().host == "first.example.test", "HTTP 200 did not rotate the worker");
}

void authorizedPoolCapacity()
{
    std::vector<SdkProxyRouteInput> inputs;
    inputs.push_back({entry(1, "http://first.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(2, "socks5h://second.example.test:1080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(3, "http://third.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    auto prepared = prepareSdkProxyRoutes(std::move(inputs), limits(), 5s);
    require(prepared.status == Status::ready && prepared.provider, "Could not prepare authorized route pool");

    auto first = prepared.provider->acquire(1);
    auto second = prepared.provider->acquire(2);
    require(first && second && first->endpoint().host == "first.example.test" &&
                second->endpoint().host == "second.example.test" &&
                second->endpoint().protocol == mega::MegaDownloadRouteProtocol::socks5RemoteDns,
            "The pool must acquire only its configured routes and preserve proxy-side DNS");
    require(!prepared.provider->acquire(3), "A third authorized endpoint bypassed the global request bound");

    first->finished({NativeResult::proxyConnectionFailed, 0, 0, 7});
    auto third = prepared.provider->acquire(3);
    require(third && third->endpoint().host == "third.example.test", "Cooldown did not preserve the other routes");
    third.reset();
    third = prepared.provider->acquire(4);
    require(third && third->endpoint().host == "third.example.test",
            "Dropping a lease did not release its capacity or bypassed authorization");
}

void failClosedPreparation()
{
    std::vector<SdkProxyRouteInput> inputs;
    inputs.push_back({entry(13, "http://missing.example.test:8080", static_cast<CredentialId>(13)),
                      {ProxyCredentialStatus::missing}});
    inputs.push_back({entry(14, "socks5://local-dns.example.test:1080"), {ProxyCredentialStatus::notRequired}});
    const auto empty = prepareSdkProxyRoutes(std::move(inputs), limits(), 5s);
    require(empty.status == Status::noEligibleRoutes && !empty.provider && empty.rejected.size() == 2,
            "Unavailable or unsupported routes produced a provider");

    inputs.clear();
    inputs.push_back({entry(1, "http://proxy.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(2, "http://PROXY.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    const auto duplicate = prepareSdkProxyRoutes(std::move(inputs), limits(), 5s);
    require(duplicate.status == Status::duplicateEndpoint && !duplicate.provider,
            "Duplicate authorized endpoints produced a partial provider");

    inputs.clear();
    inputs.push_back({entry(1, "http://a.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    inputs.push_back({entry(2, "http://b.example.test:8080"), {ProxyCredentialStatus::notRequired}});
    const auto tooMany = prepareSdkProxyRoutes(std::move(inputs), {1, 2, 1, 1h}, 5s);
    require(tooMany.status == Status::tooManyRoutes && !tooMany.provider, "Oversized pool produced a provider");
    require(prepareSdkProxyRoutes({}, limits(), 120001ms).status == Status::invalidLimits &&
                prepareSdkProxyRoutes({}, limits(), 0ms).status == Status::invalidLimits &&
                prepareSdkProxyRoutes({}, {0, 2, 1, 1h}, 5s).status == Status::invalidLimits,
            "Invalid time or route policy limits were accepted");
}

} // namespace

namespace mb2::platform::detail {

CredentialRead readNativeCredential(const std::string& key)
{
    ++vaultReads;
    if (key != "proxy:0123456789abcdef0123456789abcdef") {
        return {CredentialStatus::notFound};
    }
    const auto bytes = std::as_bytes(std::span(fixtureSecret, sizeof(fixtureSecret) - 1));
    return {CredentialStatus::success, Secret(bytes)};
}

CredentialStatus writeNativeCredential(const std::string&, std::span<const std::byte>)
{
    ++vaultWrites;
    return CredentialStatus::accessDenied;
}

CredentialStatus eraseNativeCredential(const std::string&)
{
    return CredentialStatus::accessDenied;
}

} // namespace mb2::platform::detail

int main()
{
    try {
        authorizationAndLifetime();
        comparePace();
        singleSlotPace();
        delayedFallback();
        typedOutcomeHealth();
        quotaSwitch();
        prioritizeWorkingRoutes();
        rotateOnlyAfterData();
        authorizedPoolCapacity();
        failClosedPreparation();
        std::cout << "SDK proxy route bridge passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
