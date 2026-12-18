#include <mega.h>
#include <megaapi.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace {

using namespace mega;
using namespace std::chrono_literals;
constexpr std::size_t bodySize = 256 * 1024;

void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

std::uint16_t parsePort(std::string_view value)
{
    std::uint16_t port = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), port);
    require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && port > 0,
            "Invalid fixture port");
    return port;
}

struct RoutePlan {
    MegaDownloadRouteEndpoint endpoint;
    unsigned acquisitions = 0;
    unsigned completions = 0;
    MegaDownloadRouteOutcome outcome{MegaDownloadRouteResult::otherFailure, 0, 0, 0};
};

class Lease final : public MegaDownloadRouteLease {
public:
    explicit Lease(RoutePlan& plan) : mPlan(plan) {}

    const MegaDownloadRouteEndpoint& endpoint() const noexcept override { return mPlan.endpoint; }
    void finished(MegaDownloadRouteOutcome outcome) noexcept override
    {
        ++mPlan.completions;
        mPlan.outcome = outcome;
    }

private:
    RoutePlan& mPlan;
};

class Provider final : public MegaDownloadRouteProvider {
public:
    RoutePlan& plan(const HttpReq& request, MegaDownloadRouteEndpoint endpoint)
    {
        return mRoutes.try_emplace(request.getId(), RoutePlan{std::move(endpoint)}).first->second;
    }

    std::unique_ptr<MegaDownloadRouteLease> acquire(std::uint32_t requestId) noexcept override
    {
        ++attempts;
        const auto choice = mRoutes.find(requestId);
        if (choice == mRoutes.end()) {
            return {};
        }
        ++choice->second.acquisitions;
        return std::make_unique<Lease>(choice->second);
    }

    unsigned attempts = 0;

private:
    std::map<std::uint32_t, RoutePlan> mRoutes;
};

class CaptureLogs final : public Logger {
public:
    CaptureLogs() : mPreviousNetworkLogging(g_netLoggingOn.exchange(true))
    {
        SimpleLogger::setLogLevel(logVerbose);
        SimpleLogger::setOutputClass(this);
    }

    ~CaptureLogs() override
    {
        SimpleLogger::setOutputClass(nullptr);
        g_netLoggingOn.store(mPreviousNetworkLogging);
    }

    void log(const char*, int, const char*, const char* message) override
    {
        ++messages;
        const std::string_view line(message);
        exposedAuthentication |= line.find("fixture-a") != std::string_view::npos ||
                                 line.find("fixture-b") != std::string_view::npos ||
                                 line.find("fixture-https") != std::string_view::npos ||
                                 line.find("fixture-socks") != std::string_view::npos ||
                                 line.find("test-route-") != std::string_view::npos ||
                                 line.find("Proxy-Authorization") != std::string_view::npos;
        exposedRedirect |= line.find("/after-redirect") != std::string_view::npos;
    }

    bool exposedAuthentication = false;
    bool exposedRedirect = false;
    unsigned messages = 0;

private:
    const bool mPreviousNetworkLogging;
};

void start(CurlHttpIO& transport, HttpReq& request, std::uint16_t origin, std::string_view path, bool routed,
           std::string_view originHost = "127.0.0.1")
{
    const auto url = "https://" + std::string(originHost) + ":" + std::to_string(origin) + std::string(path);
    request.setreq(url.c_str(), REQ_BINARY);
    request.method = METHOD_POST;
    request.httpio = &transport;
    request.contentlength = -1;
    request.timeoutms = 3500;
    request.mRequiresPublicDownloadRoute = routed;
    transport.post(&request);
}

template<class Ready>
void drive(CurlHttpIO& transport, WAIT_CLASS& waiter, std::string_view scenario, Ready ready,
           std::chrono::milliseconds budget = 5s)
{
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("SDK provider deadline exceeded for " + std::string(scenario));
        }
        WAIT_CLASS::bumpds();
        waiter.init(1);
        waiter.wakeupby(&transport, Waiter::NEEDEXEC);
        waiter.wait();
        static_cast<EventTrigger&>(transport).checkevents(&waiter);
        WAIT_CLASS::bumpds();
        transport.doio();
    }
}

bool completed(const HttpReq& request)
{
    return request.status == REQ_SUCCESS || request.status == REQ_FAILURE;
}

bool intact(const HttpReq& request)
{
    if (request.status != REQ_SUCCESS || request.in.size() != bodySize) {
        return false;
    }
    for (std::size_t index = 0; index < request.in.size(); ++index) {
        if (static_cast<unsigned char>(request.in[index]) != static_cast<unsigned char>(index % 256)) {
            return false;
        }
    }
    return true;
}

void checkSingleRelease(const RoutePlan& plan, MegaDownloadRouteResult result, std::string_view label)
{
    require(plan.acquisitions == 1 && plan.completions == 1 && plan.outcome.result == result, label);
}

struct AdditionalProxies {
    MegaDownloadRouteEndpoint https;
    std::string httpsCa;
    MegaDownloadRouteEndpoint mismatchedHttps;
    std::string mismatchedHttpsCa;
    MegaDownloadRouteEndpoint socks;
    MegaDownloadRouteEndpoint four;
};

void run(std::uint16_t origin,
         const MegaDownloadRouteEndpoint& routeA,
         const MegaDownloadRouteEndpoint& routeB,
         std::uint16_t unavailablePort,
         const std::string& cert,
         const AdditionalProxies& additional)
{
    WAIT_CLASS waiter;
    HttpReqDL shutdownRequest;
    const auto provider = std::make_shared<Provider>();
    {
        CurlHttpIO transport;
        Proxy defaultProxy;
        defaultProxy.setProxyType(Proxy::NONE);
        transport.setproxy(defaultProxy);
        transport.setDownloadRouteFixtureCa(cert);

        HttpReqDL stock;
        start(transport, stock, origin, "/stock", false);
        drive(transport, waiter, "stock", [&] { return completed(stock); });
        require(intact(stock), "Stock route did not return intact fixture bytes");

        HttpReqDL missingProvider;
        start(transport, missingProvider, origin, "/missing-provider", true);
        require(missingProvider.status == REQ_FAILURE && !missingProvider.httpiohandle,
                "A marked request escaped without a provider");
        require(transport.setPublicDownloadRouteProvider(provider), "Could not install an idle provider");

        HttpReq invalidType(true);
        start(transport, invalidType, origin, "/invalid-type", true);
        require(invalidType.status == REQ_FAILURE && provider->attempts == 0,
                "An ineligible binary request reached the provider");
        HttpReqDL noRoute;
        start(transport, noRoute, origin, "/no-route", true);
        require(noRoute.status == REQ_FAILURE && !noRoute.httpiohandle && provider->attempts == 1,
                "An exhausted provider fell through to the stock route");

        HttpReqDL first;
        HttpReqDL second;
        const auto& firstRoute = provider->plan(first, routeA);
        const auto& secondRoute = provider->plan(second, routeB);
        start(transport, first, origin, "/parallel-a", true);
        start(transport, second, origin, "/parallel-b", true);
        require(!transport.setPublicDownloadRouteProvider({}), "An active provider could be removed");
        drive(transport, waiter, "parallel POST requests", [&] { return completed(first) && completed(second); });
        require(intact(first) && intact(second), "Parallel provider routes did not preserve the fixture bytes");
        checkSingleRelease(firstRoute, MegaDownloadRouteResult::completed, "First parallel lease outcome mismatch");
        checkSingleRelease(secondRoute, MegaDownloadRouteResult::completed, "Second parallel lease outcome mismatch");
        require(firstRoute.outcome.proxyConnectStatus == 200 && secondRoute.outcome.proxyConnectStatus == 200,
                "Parallel requests did not establish CONNECT tunnels");

        const auto check = [&](std::string_view path, const MegaDownloadRouteEndpoint& endpoint, auto verify,
                               std::string_view originHost = "127.0.0.1") {
            HttpReqDL request;
            const auto& plan = provider->plan(request, endpoint);
            start(transport, request, origin, path, true, originHost);
            drive(transport, waiter, path, [&] { return completed(request); });
            verify(request, plan);
        };

        const auto proxyTlsRejected = [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::tlsRejected, "Proxy certificate was accepted");
            require(request.status == REQ_FAILURE && plan.outcome.originHttpStatus == 0 &&
                        plan.outcome.proxyConnectStatus == 0 &&
                        plan.outcome.curlCode == static_cast<unsigned>(CURLE_PEER_FAILED_VERIFICATION),
                    "HTTPS proxy certificate failure did not precede the CONNECT request");
        };
        check("/untrusted-https-proxy", additional.https, proxyTlsRejected);

        transport.setDownloadRouteFixtureProxyCa(additional.httpsCa);
        check("/https-proxy", additional.https, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::completed, "Trusted HTTPS CONNECT lease failed");
            require(intact(request) && plan.outcome.proxyConnectStatus == 200,
                    "The HTTPS CONNECT route did not return intact fixture bytes");
        });

        transport.setDownloadRouteFixtureProxyCa(additional.mismatchedHttpsCa);
        check("/mismatched-https-proxy", additional.mismatchedHttps, proxyTlsRejected);
        transport.setDownloadRouteFixtureProxyCa({});

        check("/socks5h-proxy", additional.socks, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::completed, "Authenticated SOCKS5h lease failed");
            require(intact(request) && plan.outcome.proxyConnectStatus == 0,
                    "The SOCKS5h route did not return intact fixture bytes");
        }, "localhost");

        const auto fourOk = [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::completed, "SOCKS4/4a lease failed");
            require(intact(request) && plan.outcome.proxyConnectStatus == 0,
                    "The SOCKS4/4a route did not return intact fixture bytes");
        };
        check("/socks4-proxy", additional.four, fourOk);
        check("/socks4a-proxy", additional.four, fourOk, "localhost");

        auto invalidEndpoint = routeA;
        invalidEndpoint.host += "/invalid";
        check("/invalid-endpoint", invalidEndpoint, [](const HttpReqDL& request, const RoutePlan& plan) {
            require(request.status == REQ_FAILURE && !request.httpiohandle, "Invalid proxy endpoint reached curl");
            checkSingleRelease(plan, MegaDownloadRouteResult::configurationRejected, "Setup lease did not release once");
        });

        auto wrongAuthentication = routeB;
        wrongAuthentication.port = routeA.port;
        check("/wrong-proxy-auth", wrongAuthentication, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::proxyAuthenticationRejected, "Expected CONNECT 407 outcome");
            require(request.httpstatus == 0 && plan.outcome.proxyConnectStatus == 407,
                    "Proxy auth status was attributed to the origin");
        });

        transport.setDownloadRouteFixtureCa({});
        check("/untrusted-origin", routeA, [](const HttpReqDL&, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::tlsRejected, "Untrusted origin did not produce TLS failure");
            require(plan.outcome.proxyConnectStatus == 200, "TLS rejection did not occur after the proxy tunnel");
        });
        transport.setDownloadRouteFixtureCa(cert);

        auto unavailable = routeA;
        unavailable.port = unavailablePort;
        check("/broken-route", unavailable, [](const HttpReqDL& request, const RoutePlan& plan) {
            const auto result = plan.outcome.result;
            require(request.status == REQ_FAILURE && request.httpstatus == 0 &&
                        (result == MegaDownloadRouteResult::proxyConnectionFailed ||
                         (result == MegaDownloadRouteResult::otherFailure &&
                          plan.outcome.curlCode == static_cast<unsigned>(CURLE_OPERATION_TIMEDOUT))),
                    "Unavailable route did not fail before an origin request");
            checkSingleRelease(plan, result, "Unavailable route leaked or double-released its lease");
        });

        for (const int status : {429, 509}) {
            check("/" + std::to_string(status), routeA, [status](const HttpReqDL& request, const RoutePlan& plan) {
                checkSingleRelease(plan, status == 429 ? MegaDownloadRouteResult::originRateLimited
                                                       : MegaDownloadRouteResult::originQuotaExceeded,
                                   "Origin rate limit or quota was misclassified");
                require(request.httpstatus == status && plan.outcome.originHttpStatus == status &&
                            plan.outcome.proxyConnectStatus == 200,
                        "Provider changed the SDK service response");
            });
        }

        check("/redirect", routeA, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::otherFailure, "Redirect returned the wrong outcome");
            require(request.status == REQ_FAILURE && request.httpstatus == 302, "The origin redirect was followed");
        });
        check("/truncated", routeA, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::otherFailure, "Truncation was treated as a proxy error");
            require(request.status == REQ_FAILURE && request.in.size() == 4096, "A short body was accepted");
        });
        check("/after-truncated", routeA, [](const HttpReqDL& request, const RoutePlan& plan) {
            checkSingleRelease(plan, MegaDownloadRouteResult::completed, "Request after truncation failed");
            require(intact(request), "Resumed requests did not preserve payload bytes");
        });

        HttpReqDL cancelled;
        const auto& cancelledPlan = provider->plan(cancelled, routeB);
        start(transport, cancelled, origin, "/cancel", true);
        drive(transport, waiter, "cancellation", [&] { return !cancelled.in.empty() || completed(cancelled); });
        require(!cancelled.in.empty() && !completed(cancelled), "Routed request finished before cancellation");
        cancelled.disconnect();
        checkSingleRelease(cancelledPlan, MegaDownloadRouteResult::cancelled, "Cancelled lease was not released once");

        provider->plan(shutdownRequest, routeB);
        start(transport, shutdownRequest, origin, "/cancel", true);
        drive(transport, waiter, "transport destruction", [&] {
            return !shutdownRequest.in.empty() || completed(shutdownRequest);
        });
        require(!shutdownRequest.in.empty() && !completed(shutdownRequest), "Shutdown request was not active");
    }
    const auto& shutdownPlan = provider->plan(shutdownRequest, routeB);
    checkSingleRelease(shutdownPlan, MegaDownloadRouteResult::cancelled, "Shutdown did not release its routed lease");
    require(!shutdownRequest.httpio && !shutdownRequest.httpiohandle, "Shutdown left a request attached to transport");
}

constexpr std::size_t benchmarkBlockSize = 64 * 1024;
using BenchmarkClock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

std::size_t parseSize(std::string_view value)
{
    std::size_t parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    require(result.ec == std::errc{} && result.ptr == value.data() + value.size(), "Invalid benchmark size");
    return parsed;
}

std::optional<MegaDownloadRouteProtocol> benchmarkProtocol(std::string_view mode)
{
    if (mode == "stock") return std::nullopt;
    if (mode == "http-connect") return MegaDownloadRouteProtocol::httpConnect;
    if (mode == "https-connect") return MegaDownloadRouteProtocol::httpsConnect;
    if (mode == "socks5h") return MegaDownloadRouteProtocol::socks5RemoteDns;
    throw std::invalid_argument("Unknown benchmark route");
}

struct BenchmarkMeasurement {
    std::size_t verifiedBytes;
    double setupMs;
    double transportMs;
    double verificationMs;
};

BenchmarkMeasurement benchmarkRanges(char** arguments)
{
    const auto started = BenchmarkClock::now();
    const auto protocol = benchmarkProtocol(arguments[2]);
    const auto originPort = parsePort(arguments[3]);
    const std::string originHost = protocol == MegaDownloadRouteProtocol::socks5RemoteDns ? "localhost" : "127.0.0.1";
    const auto origin = "https://" + originHost + ":" + std::to_string(originPort) + "/benchmark";
    const auto parallel = parseSize(arguments[8]);
    const auto bytes = parseSize(arguments[9]);
    require(parallel >= 1 && parallel <= 8 && bytes % benchmarkBlockSize == 0 &&
                bytes / benchmarkBlockSize >= parallel && bytes <= 128 * 1024 * 1024,
            "The benchmark needs 1 to 8 workers and at most 128 MiB of aligned fixture bytes");
    const auto offset = [blocks = bytes / benchmarkBlockSize, parallel](std::size_t range) {
        return blocks * range / parallel * benchmarkBlockSize;
    };

    WAIT_CLASS waiter;
    CurlHttpIO transport;
    Proxy stock;
    stock.setProxyType(Proxy::NONE);
    transport.setproxy(stock);
    transport.setDownloadRouteFixtureCa(arguments[6]);
    transport.setDownloadRouteFixtureProxyCa(arguments[7]);
    const auto provider = std::make_shared<Provider>();
    std::array<std::uint16_t, 2> ports{};
    if (protocol) {
        ports = {parsePort(arguments[4]), parsePort(arguments[5])};
        require(ports[0] != ports[1], "Routed benchmark needs two distinct loopback ports");
        require(transport.setPublicDownloadRouteProvider(provider), "Could not install benchmark routes");
    }

    std::vector<std::unique_ptr<HttpReqDL>> requests;
    std::vector<const RoutePlan*> plans;
    requests.reserve(parallel);
    plans.reserve(parallel);
    constexpr std::array<std::string_view, 2> usernames{"fixture-bench-a", "fixture-bench-b"};
    constexpr std::array<std::string_view, 2> passwords{"test-route-bench-a", "test-route-bench-b"};
    for (std::size_t range = 0; range < parallel; ++range) {
        auto request = std::make_unique<HttpReqDL>();
        request->prepare(origin.c_str(), nullptr, 0,
                         static_cast<m_off_t>(offset(range)), static_cast<m_off_t>(offset(range + 1)));
        request->method = METHOD_POST;
        request->httpio = &transport;
        request->contentlength = -1;
        request->timeoutms = 30000;
        request->mRequiresPublicDownloadRoute = protocol.has_value();
        if (protocol) {
            const auto route = range % ports.size();
            const auto& plan = provider->plan(*request, {
                *protocol, "127.0.0.1", ports[route],
                std::string(usernames[route]), std::string(passwords[route]), 3000,
            });
            plans.push_back(&plan);
        }
        requests.push_back(std::move(request));
    }

    const auto ready = BenchmarkClock::now();
    std::cout << "ready\n" << std::flush;
    const auto submitted = BenchmarkClock::now();
    for (const auto& request : requests) {
        transport.post(request.get());
    }
    drive(transport, waiter, "benchmark ranges", [&] {
        return std::all_of(requests.begin(), requests.end(), [](const auto& request) { return completed(*request); });
    }, 30s);
    const auto received = BenchmarkClock::now();

    std::vector<std::uint8_t> assembled(bytes);
    for (std::size_t range = 0; range < parallel; ++range) {
        const auto& request = *requests[range];
        const auto size = offset(range + 1) - offset(range);
        require(request.status == REQ_SUCCESS && request.httpstatus == 200 && request.buf &&
                    request.bufpos == static_cast<m_off_t>(size), "An SDK range returned the wrong byte count");
        std::copy_n(request.buf, size, assembled.data() + offset(range));
    }
    for (const auto* plan : plans) {
        checkSingleRelease(*plan, MegaDownloadRouteResult::completed, "A benchmark route did not finish exactly once");
    }
    for (std::size_t block = 0; block < bytes; block += benchmarkBlockSize) {
        // Each block identifies its absolute file offset, so a misplaced range fails verification.
        for (std::size_t index = 0; index < benchmarkBlockSize; ++index) {
            const auto expected = index < 8
                ? static_cast<std::uint8_t>(static_cast<std::uint64_t>(block) >> ((7 - index) * 8))
                : static_cast<std::uint8_t>(index % 256);
            require(assembled[block + index] == expected, "Reassembled benchmark file did not match the origin bytes");
        }
    }
    return {assembled.size(), Milliseconds(ready - started).count(),
            Milliseconds(received - submitted).count(), Milliseconds(BenchmarkClock::now() - received).count()};
}

struct ProcessUsage {
    std::optional<double> cpuMs;
    std::optional<std::uint64_t> peakRssBytes;
};

ProcessUsage benchmarkProcessUsage()
{
    ProcessUsage result{};
#ifdef _WIN32
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        const auto ticks = [](FILETIME time) {
            return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) + time.dwLowDateTime;
        };
        result.cpuMs = static_cast<double>(ticks(kernel) + ticks(user)) / 10000;
    }
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, counters.cb)) {
        result.peakRssBytes = counters.PeakWorkingSetSize;
    }
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        const auto ms = [](timeval time) {
            return static_cast<double>(time.tv_sec) * 1000 + static_cast<double>(time.tv_usec) / 1000;
        };
        result.cpuMs = ms(usage.ru_utime) + ms(usage.ru_stime);
        result.peakRssBytes = static_cast<std::uint64_t>(usage.ru_maxrss);
#ifndef __APPLE__
        *result.peakRssBytes *= 1024;
#endif
    }
#endif
    return result;
}

template<class Value>
void writeMetric(const std::optional<Value>& value)
{
    if (value) {
        std::cout << *value;
    } else {
        std::cout << "null";
    }
}

void runBenchmark(int argc, char** argv)
{
    require(argc == 10, "Expected benchmark mode, loopback ports, fixture CAs, worker count and file bytes");
    const auto measurement = benchmarkRanges(argv);
    const auto resource = benchmarkProcessUsage();
    std::cout << std::setprecision(10)
              << "{\"verified_bytes\":" << measurement.verifiedBytes
              << ",\"native_setup_ms\":" << measurement.setupMs
              << ",\"transport_ms\":" << measurement.transportMs
              << ",\"verification_ms\":" << measurement.verificationMs << ",\"cpu_ms\":";
    writeMetric(resource.cpuMs);
    std::cout << ",\"peak_rss_bytes\":";
    writeMetric(resource.peakRssBytes);
    std::cout << "}\n";
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc > 1 && std::string_view(argv[1]) == "--benchmark") {
            runBenchmark(argc, argv);
            return 0;
        }
        require(argc == 12, "Expected loopback origin/proxy ports and fixture CAs");
        CaptureLogs logger;
        run(parsePort(argv[1]),
            {MegaDownloadRouteProtocol::httpConnect, "127.0.0.1", parsePort(argv[2]), "fixture-a", "test-route-a", 1500},
            {MegaDownloadRouteProtocol::httpConnect, "127.0.0.1", parsePort(argv[3]), "fixture-b", "test-route-b", 1500},
            parsePort(argv[4]), argv[5],
            {{MegaDownloadRouteProtocol::httpsConnect, "127.0.0.1", parsePort(argv[6]),
               "fixture-https", "test-route-https", 1500}, argv[7],
             {MegaDownloadRouteProtocol::httpsConnect, "127.0.0.1", parsePort(argv[8]),
               "fixture-https", "test-route-https", 1500}, argv[9],
             {MegaDownloadRouteProtocol::socks5RemoteDns, "127.0.0.1", parsePort(argv[10]),
               "fixture-socks", "test-route-socks", 1500},
             {MegaDownloadRouteProtocol::socks4RemoteDns, "127.0.0.1", parsePort(argv[11]),
               "fixture-socks", "", 1500}});
        require(logger.messages > 0 && !logger.exposedAuthentication, "Proxy authentication reached SDK diagnostics");
        require(!logger.exposedRedirect, "A routed redirect target reached SDK diagnostics");
        std::cout << "Public download route provider verified HTTP CONNECT, HTTPS CONNECT, SOCKS4/4a and SOCKS5h\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
