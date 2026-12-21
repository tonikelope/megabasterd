#include "smartproxy/route_policy.hpp"
#include "smartproxy/route_statistics.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <random>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using namespace mb2::smartproxy;

constexpr auto at = RoutePolicy::TimePoint{} + 10s;
constexpr auto userA = static_cast<CredentialId>(41);
constexpr auto userB = static_cast<CredentialId>(42);

void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

ProxyEndpoint endpoint(std::string_view uri, std::optional<CredentialId> credential = {})
{
    auto parsed = ProxyEndpoint::parse(uri, credential);
    require(parsed.has_value(), "Expected a valid fixture endpoint");
    return std::move(*parsed);
}

void stressRoutes()
{
    const auto a = endpoint("http://a.test:80");
    const auto b = endpoint("http://b.test:80");
    const auto c = endpoint("http://c.test:80");
    constexpr std::array outcomes{RouteOutcome::completed, RouteOutcome::cancelled,
        RouteOutcome::proxyConnectionFailed, RouteOutcome::proxyAuthenticationRejected,
        RouteOutcome::originRateLimited, RouteOutcome::originQuotaExceeded,
        RouteOutcome::originTlsRejected, RouteOutcome::originIntegrityFailed, RouteOutcome::originRequestFailed};
    for (unsigned seed = 1; seed <= 32; ++seed) {
        RoutePolicy policy({.authorizedEndpoints = 3, .concurrentRequests = 5,
                            .concurrentRequestsPerEndpoint = 2, .proxyCooldown = 30s});
        std::mt19937 rng(seed);
        std::array<std::optional<RoutePolicy::Lease>, 12> workers;
        auto now = at;
        bool swapped = false;
        require(policy.replaceRoutes({a,b,c}), "Initial routes rejected");
        for (int step = 0; step < 1000; ++step) {
            now += std::chrono::milliseconds(rng() % 6000);
            auto i = unsigned(rng() % workers.size());
            if (rng() % 19 == 0) {
                swapped = !swapped;
                require(policy.replaceRoutes(swapped ? std::vector{c,b} : std::vector{a,b,c}), "Refresh failed");
            }
            if (workers[i]) {
                if (rng() % 4) workers[i]->complete(outcomes[rng() % outcomes.size()], now);
                workers[i].reset();
            } else {
                workers[i] = policy.acquire(RouteMode::requiredProxy, now, i);
                if (workers[i]) {
                    const auto* route = workers[i]->endpoint();
                    require(route && (!swapped || *route != a), "Direct or retired route selected");
                }
            }
            int total = 0, ca = 0, cb = 0, cc = 0;
            for (const auto& worker : workers) if (worker) {
                ++total;
                const auto& route = *worker->endpoint();
                if (route == a) ++ca;
                else if (route == b) ++cb;
                else if (route == c) ++cc;
                else require(false, "Unknown route");
            }
            if (total > 5 || std::max({ca, cb, cc}) > 2)
                throw std::runtime_error("Admission overflow seed=" + std::to_string(seed) + " step=" + std::to_string(step));
        }
        for (auto& worker : workers) worker.reset();
        std::array<std::optional<RoutePolicy::Lease>, 5> direct;
        for (auto& slot : direct) {
            slot = policy.acquire(RouteMode::direct, now);
            require(slot.has_value(), "Leaked global slot");
        }
    }
}

void endpointValidation()
{
    const auto dns = endpoint("HTTP://Proxy.Example.test.:8080", userA);
    require(dns.protocol() == ProxyProtocol::httpConnect && dns.host() == "proxy.example.test." &&
                dns.port() == 8080 && dns.credential() == userA,
            "DNS authority or credential identity was altered");
    require(endpoint("https://127.0.0.1:443").protocol() == ProxyProtocol::httpsConnect,
            "HTTPS proxy scheme was not recognized");
    require(endpoint("socks5://127.0.0.1:1080").protocol() == ProxyProtocol::socks5,
            "SOCKS5 proxy scheme was not recognized");
    const auto ipv6 = endpoint("socks5h://[2001:0db8:0:0::1]:65535", userB);
    require(ipv6 == endpoint("socks5h://[2001:db8::1]:65535", userB) &&
                ipv6.protocol() == ProxyProtocol::socks5RemoteDns,
            "IPv6 or remote DNS mode was not normalized");
    require(ProxyEndpoint::parse("http://[::ffff:192.0.2.1]:80").has_value(),
            "IPv4-mapped IPv6 was rejected");

    const auto legacy = endpoint("SoCkS4://proxy.test:80");
    require(legacy == endpoint("socks4a://proxy.test:80") &&
                legacy.protocol() == ProxyProtocol::socks4RemoteDns && legacy.uri() == "socks4a://proxy.test:80",
            "SOCKS4/4a must agree on proxy-side name resolution");
    constexpr std::array invalid{
        "", "http://", "http://proxy.test", "http://:80", "http://proxy.test:0",
        "http://proxy.test:65536", "http://proxy.test:+80", "http://proxy.test:80/path",
        "http://proxy.test:80?option", "http://proxy.test:80#part", "http://a:p@proxy.test:80",
        "http://user@proxy.test:80", "http:// proxy.test:80", "http://proxy\r\n.test:80",
        "http://proxy.test..:80", "http://proxy..test:80", "http://-proxy.test:80",
        "http://proxy-.test:80", "http://invalid%2etest:80", "http://proxy\\name:80",
        "http://127.1:80", "http://2130706433:80", "http://0x7f.0.0.1:80",
        "http://999.0.0.1:80", "http://0177.0.0.1:80", "http://[127.0.0.1]:80",
        "http://::1:80", "http://[::1]:", "http://[::ab::]:80", "http://[fe80::a%2]:80",
        "http://[fe80::1%lo0]:80", "http://[00001::]:80", "http://[::ffff:0192.0.2.1]:80",
        "file://proxy.test:80", "socks4b://proxy.test:80",
    };
    for (const std::string_view uri : invalid) {
        require(!ProxyEndpoint::parse(uri), std::string("Accepted malformed proxy fixture: ") + std::string(uri));
    }
    const std::string embeddedNull = std::string("http://127.0.0.1") + '\0' + "attacker.test:80";
    require(!ProxyEndpoint::parse(embeddedNull), "NUL-containing authority was accepted");
    require(!ProxyEndpoint::parse("http://proxy.test:80", CredentialId{}),
            "Invalid credential identity was accepted");
}

void admissionAndCooldown()
{
    RoutePolicy policy({.authorizedEndpoints = 2,
                        .concurrentRequests = 3,
                        .concurrentRequestsPerEndpoint = 2,
                        .proxyCooldown = 30s});
    const auto a = endpoint("http://proxy-a.test:80");
    const auto b = endpoint("socks5h://proxy-b.test:1080");
    require(!policy.acquire(RouteMode::requiredProxy, at), "Empty required policy fell back to direct");
    auto direct = policy.acquire(RouteMode::direct, at);
    require(direct && direct->active() && !direct->endpoint(), "Explicit direct mode was unavailable");
    direct->complete(RouteOutcome::completed, at);
    require(policy.replaceRoutes({a, b}), "Valid authorized routes were rejected");
    auto endpointToMove = endpoint("http://proxy-c.test:80");
    const auto movedEndpoint = std::move(endpointToMove);
    require(movedEndpoint.port() == 80 && !policy.replaceRoutes({endpointToMove}),
            "Moved-from endpoint was authorized");
    require(!policy.replaceRoutes({a, a}) &&
                !policy.replaceRoutes({a, b, endpoint("http://proxy-c.test:80")}),
            "Duplicate or over-limit replacement was accepted");
    auto one = policy.acquire(RouteMode::requiredProxy, at);
    auto two = policy.acquire(RouteMode::requiredProxy, at);
    auto three = policy.acquire(RouteMode::requiredProxy, at);
    require(one && two && three && one->endpoint() && two->endpoint() && three->endpoint() &&
                *one->endpoint() == a && *two->endpoint() == b && *three->endpoint() == a,
            "Policy did not alternate the authorized routes");
    require(!policy.acquire(RouteMode::direct, at) && !policy.acquire(RouteMode::requiredProxy, at),
            "Global admission limit was exceeded");
    one->complete(RouteOutcome::proxyConnectionFailed, at);
    two->complete(RouteOutcome::proxyAuthenticationRejected, at);
    three->complete(RouteOutcome::completed, at + 1s);
    require(!policy.acquire(RouteMode::requiredProxy, at + 29s), "Proxy cooldown was bypassed");
    require(policy.replaceRoutes({b, a}), "Reordered routes were rejected");
    require(!policy.acquire(RouteMode::requiredProxy, at + 29s), "Refresh silently erased route health");
    require(policy.acquire(RouteMode::requiredProxy, at + 30s).has_value(),
            "Route did not recover when cooldown elapsed");
}

void successfulBlockRotation()
{
    const auto a = endpoint("http://proxy-a.test:80");
    const auto b = endpoint("http://proxy-b.test:80");
    const auto c = endpoint("http://proxy-c.test:80");
    RoutePolicy policy({3, 5, 3, 30s, true});
    require(policy.replaceRoutes({a, b, c}), "Could not configure rotation");
    const auto acquire = [&](unsigned slot) { return policy.acquire(RouteMode::requiredProxy, at, slot); };
    auto one = acquire(0);
    auto part = acquire(0);
    auto two = acquire(1);
    require(one && part && two && *one->endpoint() == a && *two->endpoint() == b, "Worker mapping failed");
    one->complete(RouteOutcome::completed, at);
    one = acquire(0);
    require(one && *one->endpoint() == a, "Rotation split parallel parts of a worker");
    part->complete(RouteOutcome::originQuotaExceeded, at);
    one->complete(RouteOutcome::completed, at);
    one = acquire(0);
    require(one && *one->endpoint() == a, "A sibling success hid a service error");
    one->complete(RouteOutcome::completed, at);
    one = acquire(0);
    require(one && *one->endpoint() == c, "Rotation took a busy route or missed a free route");
    one->complete(RouteOutcome::cancelled, at);
    one = acquire(0);
    require(one && *one->endpoint() == c, "Cancellation enabled rotation");
    two->complete(RouteOutcome::completed, at);
    one->complete(RouteOutcome::completed, at);
    require(policy.replaceRoutes({a, b}), "Failed to switch to a two-route pool");
    one = acquire(0);
    two = acquire(1);
    require(one && two, "Missing worker route");
    one->complete(RouteOutcome::completed, at);
    one = acquire(0);
    require(one && *one->endpoint() == a, "Worker stalled with no spare route");
    one->complete(RouteOutcome::completed, at);
    two->complete(RouteOutcome::completed, at);
    two = acquire(1);
    one = acquire(0);
    require(one && two && *two->endpoint() == a && *one->endpoint() == b, "Idle workers did not exchange routes");
    require(policy.replaceRoutes({c}), "Failed to switch to one endpoint");
    auto fresh = acquire(0);
    two->complete(RouteOutcome::completed, at);
    one->complete(RouteOutcome::completed, at);
    require(fresh && !acquire(1), "Stale completions released a new worker's route");
    fresh->complete(RouteOutcome::completed, at);
    require(acquire(0).has_value(), "Single proxy rotation stalled");
    RoutePolicy sticky({2, 2, 1, 30s});
    require(sticky.replaceRoutes({a, b}), "Could not configure stable routes");
    auto stable = sticky.acquire(RouteMode::requiredProxy, at, 0);
    require(stable.has_value(), "Missing stable route");
    stable->complete(RouteOutcome::completed, at);
    stable = sticky.acquire(RouteMode::requiredProxy, at, 0);
    require(stable && *stable->endpoint() == a, "Default mode changed a successful route");
}

void workerAffinity()
{
    RoutePolicy policy({.authorizedEndpoints = 2,
                        .concurrentRequests = 4,
                        .concurrentRequestsPerEndpoint = 2,
                        .proxyCooldown = 30s});
    const auto a = endpoint("http://proxy-a.test:80");
    const auto b = endpoint("http://proxy-b.test:80");
    require(policy.replaceRoutes({a, b}), "Failed to configure worker routes");
    auto first = policy.acquire(RouteMode::requiredProxy, at, 1);
    auto part = policy.acquire(RouteMode::requiredProxy, at, 1);
    auto second = policy.acquire(RouteMode::requiredProxy, at, 0);
    require(first && part && second && first->endpoint() && part->endpoint() && second->endpoint()
            && *first->endpoint() == b && *part->endpoint() == b && *second->endpoint() == a,
            "Parallel worker requests did not retain their assigned routes");
    require(!policy.acquire(RouteMode::requiredProxy, at, 1), "Saturated worker switched routes");
    first->complete(RouteOutcome::proxyConnectionFailed, at);
    require(!policy.acquire(RouteMode::requiredProxy, at + 1s, 1)
            && policy.acquire(RouteMode::requiredProxy, at + 1s, 0),
            "An unavailable route must block only its own worker");
    const auto c = endpoint("http://proxy-c.test:80");
    RoutePolicy backup({.authorizedEndpoints = 3, .concurrentRequests = 4,
                        .concurrentRequestsPerEndpoint = 2, .proxyCooldown = 30s});
    require(backup.replaceRoutes({a, b, c}), "Could not configure backup");
    auto left = backup.acquire(RouteMode::requiredProxy, at, 0);
    auto right = backup.acquire(RouteMode::requiredProxy, at, 1);
    require(left && right, "Could not start workers");
    left->complete(RouteOutcome::proxyConnectionFailed, at);
    auto replacement = backup.acquire(RouteMode::requiredProxy, at + 1s, 0);
    require(replacement && *replacement->endpoint() == c, "Worker failed to select spare proxy");
    replacement->complete(RouteOutcome::originQuotaExceeded, at + 1s);
    auto same = backup.acquire(RouteMode::requiredProxy, at + 2s, 0);
    require(same && *same->endpoint() == c, "Origin quota changed the worker route");
    const auto until = same->complete(RouteOutcome::proxyConnectionFailed, at + 2s);
    require(until == at + 32s, "Missing cooldown deadline");
    require(!backup.acquire(RouteMode::requiredProxy, at + 3s, 0), "Duplicated an unproven tunnel");
    right->complete(RouteOutcome::completed, at + 3s);
    right = backup.acquire(RouteMode::requiredProxy, at + 3s, 1);
    require(right && *right->endpoint() == b, "Lost the working route");
    auto borrowed = backup.acquire(RouteMode::requiredProxy, at + 3s, 0);
    require(borrowed && *borrowed->endpoint() == b && !backup.acquire(RouteMode::requiredProxy, at + 3s, 1),
            "Failed worker stalled or exceeded the only healthy endpoint's capacity");
    borrowed->complete(RouteOutcome::completed, at + 4s);
    right->complete(RouteOutcome::completed, at + 4s);
    auto restored = backup.acquire(RouteMode::requiredProxy, at + 33s, 0);
    require(restored && *restored->endpoint() != b, "Worker did not regain an exclusive route");
}

void leaseRefreshAndOutcomes()
{
    RoutePolicy policy({.authorizedEndpoints = 2,
                        .concurrentRequests = 3,
                        .concurrentRequestsPerEndpoint = 1,
                        .proxyCooldown = 30s});
    const auto initial = endpoint("http://proxy.test:80", userA);
    const auto updated = endpoint("http://PROXY.test:80", userB);
    require(policy.replaceRoutes({initial}), "Initial configuration failed");
    auto old = policy.acquire(RouteMode::requiredProxy, at);
    require(old && old->endpoint() && old->endpoint()->credential() == userA,
            "Wrong initial credential identity");
    require(!policy.replaceRoutes({initial, updated}), "Duplicate authority with different credentials was accepted");
    require(policy.replaceRoutes({}) && policy.replaceRoutes({updated}), "Replacing the active endpoint failed");
    require(old->endpoint()->credential() == userA, "Refresh mutated an in-flight lease");
    require(!policy.acquire(RouteMode::requiredProxy, at), "Refresh bypassed the endpoint concurrency cap");
    old->complete(RouteOutcome::proxyAuthenticationRejected, at);
    old->complete(RouteOutcome::proxyConnectionFailed, at);
    require(!old->active() && !old->endpoint(), "Completed lease remained active");

    constexpr std::array outcomes{
        RouteOutcome::originRateLimited, RouteOutcome::originQuotaExceeded,
        RouteOutcome::originTlsRejected, RouteOutcome::originIntegrityFailed,
        RouteOutcome::originRequestFailed, RouteOutcome::cancelled,
    };
    for (const RouteOutcome outcome : outcomes) {
        auto current = policy.acquire(RouteMode::requiredProxy, at);
        require(current && current->endpoint() && current->endpoint()->credential() == userB,
                "An obsolete credential or ordinary origin outcome affected route health");
        current->complete(outcome, at);
    }

    auto current = policy.acquire(RouteMode::requiredProxy, at);
    require(current.has_value(), "Neutral results exhausted the route");
    auto adopted = std::move(*current);
    require(adopted.active() && !current->active(), "Move duplicated a route lease");
    auto direct = policy.acquire(RouteMode::direct, at);
    require(direct.has_value(), "Direct lease was unavailable");
    *direct = std::move(adopted);
    require(direct->active() && direct->endpoint() && !adopted.active(), "Move assignment lost ownership");
    const auto directOne = policy.acquire(RouteMode::direct, at);
    const auto directTwo = policy.acquire(RouteMode::direct, at);
    require(directOne && directTwo && !policy.acquire(RouteMode::direct, at),
            "Move assignment did not preserve the admission count");
}

void exitQuota()
{
    auto a = std::make_shared<RouteStatistics>();
    auto b = std::make_shared<RouteStatistics>();
    const auto first = endpoint("http://a.test:8080");
    const auto spare = endpoint("http://b.test:8080");
    RoutePolicy one({2, 2, 2, 60s}), two({2, 2, 2, 60s});
    for (auto* p : {&one, &two})
        require(p->replaceRoutes({first, spare}, {a, b}), "Shared quota catalog");
    auto slot = one.acquire(RouteMode::requiredProxy, at, 0);
    auto peer = two.acquire(RouteMode::requiredProxy, at, 0);
    require(slot && peer && *slot->endpoint() == first && *peer->endpoint() == first, "Quota setup");
    a->deferQuota(at + 60s);
    slot->complete(RouteOutcome::originQuotaExceeded, at);
    peer->complete(RouteOutcome::completed, at + 1s);
    a->deferQuota(at + 10s);
    a->resetRanking();
    require(a->sample().quotaBlocked && !a->available(at + 59s), "Late success or reset lost a quota deadline");
    auto replacement = two.acquire(RouteMode::requiredProxy, at + 2s, 0);
    require(replacement && *replacement->endpoint() == spare, "Worker retained exhausted route");
    b->deferQuota(at + 90s);
    replacement->complete(RouteOutcome::originQuotaExceeded, at + 3s);
    require(!one.acquire(RouteMode::requiredProxy, at + 59s), "Exhaustion fell back to direct");
    auto retry = one.acquire(RouteMode::requiredProxy, at + 60s);
    require(retry && *retry->endpoint() == first, "First available exit did not recover");
}

void sessionCooldown()
{
    auto shared = std::make_shared<RouteStatistics>();
    RoutePolicy one({1, 2, 2, 300s}), two({1, 2, 2, 300s});
    const auto a = endpoint("http://proxy.test:8080");
    require(one.replaceRoutes({a}, {shared}) && two.replaceRoutes({a}, {shared}), "Catalog setup");
    const auto take = [&](RoutePolicy& p, auto when, RouteOutcome outcome) {
        auto slot = p.acquire(RouteMode::requiredProxy, when);
        require(slot.has_value(), "Expected an eligible session route");
        slot->complete(outcome, when);
    };
    take(one, at, RouteOutcome::completed);
    auto concurrent = two.acquire(RouteMode::requiredProxy, at);
    require(concurrent.has_value(), "Second download");
    take(one, at, RouteOutcome::proxyConnectionFailed);
    concurrent->complete(RouteOutcome::proxyConnectionFailed, at + 1s);
    require(!two.acquire(RouteMode::requiredProxy, at + 9s), "Cooldown bypassed by another download");
    take(two, at + 10s, RouteOutcome::proxyConnectionFailed);
    require(!one.acquire(RouteMode::requiredProxy, at + 29s), "Repeated failures did not back off");
    take(one, at + 30s, RouteOutcome::completed);
    take(one, at + 30s, RouteOutcome::originRateLimited);
    take(two, at + 30s, RouteOutcome::originQuotaExceeded);
    take(two, at + 30s, RouteOutcome::proxyConnectionFailed);
    auto parallel = two.acquire(RouteMode::requiredProxy, at + 40s);
    require(parallel.has_value(), "Expected a simultaneous proxy request");
    take(one, at + 40s, RouteOutcome::proxyAuthenticationRejected);
    parallel->complete(RouteOutcome::proxyAuthenticationRejected, at + 60s);
    require(shared->sample().blockedUntil == at + 340s,
            "Parallel HTTP 407 replies kept extending one cooldown");
    require(!two.acquire(RouteMode::requiredProxy, at + 339s), "Credential rejection backoff too short");
    take(two, at + 340s, RouteOutcome::completed);
    const auto stats = shared->sample();
    require(stats.authenticationErrors == 2 && stats.quotaLimits == 1 && stats.rateLimits == 1,
            "Proxy authentication and origin limits were conflated");
    require(stats.active == 0 && stats.success == 3 && stats.serviceErrors == 2 && stats.proxyErrors == 6,
            "Shared route statistics counted a transfer twice");
    auto rejected = two.acquire(RouteMode::requiredProxy, at + 341s);
    require(rejected.has_value(), "Expected an available route after recovery");
    take(one, at + 341s, RouteOutcome::proxyConnectionFailed);
    rejected->complete(RouteOutcome::proxyAuthenticationRejected, at + 342s);
    require(shared->sample().blockedUntil == at + 642s,
            "A connection failure masked a simultaneous authentication rejection");
    take(one, at + 642s, RouteOutcome::proxyAuthenticationRejected);
    require(shared->sample().suspended() && !two.acquire(RouteMode::requiredProxy, at + 24h),
            "Repeated independent HTTP 407 did not suspend the proxy");
    require(shared->probe(RouteOutcome::completed, 25ms, at + 643s, 300s, RoutePolicy::TimePoint::max()) &&
            shared->sample().verified && !shared->sample().bytesPerSecond, "Successful probe did not recover authentication");
    take(one, at + 644s, RouteOutcome::proxyUnavailable);
    require(shared->sample().blockedUntil == at + 944s, "Confirmed outage used short retry");
    shared->probe(RouteOutcome::completed, 10ms, at + 645s, 300s, at + 944s);
    take(one, at + 646s, RouteOutcome::completed);
    shared->deferQuota(at + 900s);
    require(!shared->probe(RouteOutcome::completed, 10ms, at + 647s, 300s, at + 900s) &&
            !shared->available(at + 648s), "A probe cleared a quota block");

    const auto never = RoutePolicy::TimePoint::max();
    require(shared->probe(RouteOutcome::originQuotaExceeded, 20ms, at + 901s, 300s, at + 900s) &&
            shared->sample().testFailed && !shared->sample().verified && !shared->sample().score(at + 1300s),
            "An expired HTTP 509 restored a green score after a failed test");
    require(shared->probe(RouteOutcome::completed, 20ms, at + 1300s, 300s, at + 1201s) &&
            shared->sample().verified && !shared->sample().testFailed, "Retest did not restore a valid route");
    shared->begin();
    require(shared->probe(RouteOutcome::originQuotaExceeded, 20ms, at + 1301s, 300s, RoutePolicy::TimePoint::min(), true),
            "Permanent HTTP 509 test was ignored");
    shared->end(RouteOutcome::completed, 40ms, at + 1302s, 300s);
    require(!shared->available(at + 24h) && !shared->sample().verified && shared->sample().testBlocked,
            "Late success cleared permanent test failure");
    shared->resetRanking();
    require(shared->sample().testBlocked && shared->probe(RouteOutcome::completed, 20ms, at + 1303s, 300s, never, true) &&
            shared->available(at + 1304s) && shared->sample().verified && !shared->sample().testFailed,
            "Manual retest did not clear permanent failure");
}

void concurrentAdmission()
{
    RoutePolicy policy({.authorizedEndpoints = 3,
                        .concurrentRequests = 3,
                        .concurrentRequestsPerEndpoint = 1,
                        .proxyCooldown = 1s});
    require(policy.replaceRoutes({endpoint("http://proxy-a.test:80"), endpoint("http://proxy-b.test:80")}),
            "Concurrent fixture configuration failed");

    std::array<std::optional<RoutePolicy::Lease>, 16> leases;
    std::array<std::future<void>, leases.size()> workers;
    for (std::size_t index = 0; index < leases.size(); ++index) {
        workers[index] = std::async(std::launch::async, [&policy, &leases, index] {
            leases[index] = policy.acquire(RouteMode::requiredProxy, at);
        });
    }
    for (auto& worker : workers) {
        worker.get();
    }
    require(std::ranges::count_if(leases, [](const auto& lease) { return lease.has_value(); }) == 2,
            "Concurrent callers bypassed the endpoint cap");
    for (auto& lease : leases) {
        lease.reset();
    }
    require(policy.acquire(RouteMode::requiredProxy, at).has_value(), "Lease destruction left capacity occupied");
}

} // namespace

int main()
{
    try {
        stressRoutes();
        endpointValidation();
        admissionAndCooldown();
        workerAffinity();
        successfulBlockRotation();
        leaseRefreshAndOutcomes();
        sessionCooldown();
        exitQuota();
        concurrentAdmission();
        std::cout << "SmartProxy policy passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
