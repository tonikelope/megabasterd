#include <mega.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using mega::CurlHttpIO;
using mega::HttpReqDL;
using Route = HttpReqDL::LoopbackProxyRoute;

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

class LogProbe final : public mega::Logger {
public:
    LogProbe()
    {
        mega::SimpleLogger::setLogLevel(mega::logVerbose);
        mega::SimpleLogger::setOutputClass(this);
    }

    ~LogProbe() override { mega::SimpleLogger::setOutputClass(nullptr); }

    void log(const char*, int, const char*, const char* message) override
    {
        const std::string_view line(message);
        ++messages;
        credentialLogged |= line.find("fixture-a") != std::string_view::npos ||
                            line.find("fixture-b") != std::string_view::npos ||
                            line.find("test-route-") != std::string_view::npos ||
                            line.find("CURL outgoing header:") != std::string_view::npos;
    }

    int messages = 0;
    bool credentialLogged = false;
};

void start(CurlHttpIO& transport,
           HttpReqDL& request,
           const Route& route,
           std::string_view path,
           int timeoutMs = 8000)
{
    request.mLoopbackProxyRoute = route;
    const auto url = "https://127.0.0.1:" + std::to_string(route.originPort) + std::string(path);
    request.setreq(url.c_str(), mega::REQ_BINARY);
    request.method = mega::METHOD_GET;
    request.httpio = &transport;
    request.contentlength = -1;
    request.timeoutms = timeoutMs;
    transport.post(&request);
}

template<class Ready>
void drive(CurlHttpIO& transport, mega::WAIT_CLASS& waiter, std::string_view scenario, Ready ready)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("SDK transport deadline exceeded for " + std::string(scenario));
        }
        mega::WAIT_CLASS::bumpds();
        waiter.init(1);
        waiter.wakeupby(&transport, mega::Waiter::NEEDEXEC);
        waiter.wait();
        static_cast<mega::EventTrigger&>(transport).checkevents(&waiter);
        mega::WAIT_CLASS::bumpds();
        transport.doio();
    }
}

bool completed(const HttpReqDL& request)
{
    return request.status == mega::REQ_SUCCESS || request.status == mega::REQ_FAILURE;
}

bool intact(const HttpReqDL& request)
{
    if (request.status != mega::REQ_SUCCESS || request.in.size() != bodySize) {
        return false;
    }
    for (std::size_t index = 0; index < request.in.size(); ++index) {
        if (static_cast<unsigned char>(request.in[index]) != static_cast<unsigned char>(index % 256)) {
            return false;
        }
    }
    return true;
}

void run(const Route& routeA, const Route& routeB, std::uint16_t unavailablePort)
{
    mega::WAIT_CLASS waiter;
    CurlHttpIO transport;
    mega::Proxy defaultProxy;
    defaultProxy.setProxyType(mega::Proxy::NONE);
    transport.setproxy(defaultProxy);

    HttpReqDL first;
    HttpReqDL second;
    start(transport, first, routeA, "/parallel-a");
    start(transport, second, routeB, "/parallel-b");
    drive(transport, waiter, "parallel requests", [&] { return completed(first) && completed(second); });
    require(first.mLoopbackPeerPort == routeA.proxyPort && second.mLoopbackPeerPort == routeB.proxyPort,
            "SDK curl handles did not use their assigned proxy ports");
    require(first.mLoopbackConnectStatus == 200 && second.mLoopbackConnectStatus == 200 &&
                intact(first) && intact(second),
            "Concurrent routed SDK requests did not return intact bodies");

    const auto check = [&](std::string_view path, const Route& route, auto verify, int timeoutMs = 8000) {
        HttpReqDL request;
        start(transport, request, route, path, timeoutMs);
        drive(transport, waiter, path, [&] { return completed(request); });
        verify(request);
    };

    Route wrongAuth{routeA.originPort, routeA.proxyPort, routeB.username, routeB.password, routeA.caBundle};
    check("/wrong-proxy-auth", wrongAuth, [](const HttpReqDL& request) {
        require(request.status == mega::REQ_FAILURE && request.mLoopbackConnectStatus == 407 &&
                    request.httpstatus == 0,
                "SDK request did not distinguish proxy authentication failure");
    });

    Route untrusted = routeA;
    untrusted.caBundle.clear();
    check("/untrusted-origin", untrusted, [](const HttpReqDL& request) {
        require(request.status == mega::REQ_FAILURE && request.mLoopbackConnectStatus == 200 &&
                    request.mErrCode == static_cast<unsigned int>(CURLE_PEER_FAILED_VERIFICATION),
                "SDK request accepted an untrusted TLS origin");
    });

    Route unavailable = routeA;
    unavailable.proxyPort = unavailablePort;
    check("/broken-route", unavailable, [](const HttpReqDL& request) {
        const auto failure = static_cast<CURLcode>(request.mErrCode);
        require(request.status == mega::REQ_FAILURE && request.httpstatus == 0 &&
                    (failure == CURLE_COULDNT_CONNECT || failure == CURLE_OPERATION_TIMEDOUT),
                "SDK request did not fail when its required route was unavailable");
        std::cout << "Unavailable proxy curl status: " << request.mErrCode << '\n';
    }, 2000);

    for (const int status : {429, 509}) {
        check("/" + std::to_string(status), routeA, [status](const HttpReqDL& request) {
            require(request.status == mega::REQ_FAILURE && request.mLoopbackConnectStatus == 200 &&
                        request.httpstatus == status,
                    "SDK transport did not preserve the origin service status");
        });
    }

    check("/truncated", routeA, [](const HttpReqDL& request) {
        require(request.status == mega::REQ_FAILURE && request.in.size() == 4096,
                "SDK transport accepted a short response");
    });
    check("/after-truncated", routeA, [](const HttpReqDL& request) {
        require(intact(request), "Next SDK request failed integrity after truncated response");
    });

    HttpReqDL cancelled;
    start(transport, cancelled, routeB, "/cancel");
    drive(transport, waiter, "cancellation", [&] { return !cancelled.in.empty() || completed(cancelled); });
    require(!cancelled.in.empty() && !completed(cancelled), "SDK request finished before cancellation");
    cancelled.disconnect();
    require(cancelled.httpiohandle == nullptr && cancelled.status == mega::REQ_FAILURE,
            "SDK request retained its easy handle after cancellation");

    HttpReqDL protectedRequest;
    protectedRequest.protect = true;
    start(transport, protectedRequest, routeA, "/protected");
    require(protectedRequest.status == mega::REQ_FAILURE && protectedRequest.httpiohandle == nullptr,
            "Test route accepted a pinned request");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        require(argc == 6, "Expected origin port, two proxy ports, a closed port, and fixture CA");
        const auto origin = parsePort(argv[1]);
        LogProbe logger;
        run(Route{origin, parsePort(argv[2]), "fixture-a", "test-route-a", argv[5]},
            Route{origin, parsePort(argv[3]), "fixture-b", "test-route-b", argv[5]},
            parsePort(argv[4]));
        require(logger.messages > 0 && !logger.credentialLogged,
                "SDK verbose diagnostics exposed routed curl data or the log probe was inactive");
        std::cout << "SDK curl transport verified " << bodySize << " bytes on each parallel route\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
