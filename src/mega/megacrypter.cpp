#include "core/network_audit.hpp"
#include "mega/sdk_account_proxy.hpp"
#include "mega/public_link.hpp"
#include "mega/megacrypter.hpp"
#include "mega/megacrypter_request.hpp"
#include "core/slot_ramp.hpp"
#include "mega/mc_checkpoint.hpp"
#include "mega/legacy_crypto.hpp"
#include "mega/download_transport.hpp"
#include "smartproxy/proxy_catalog.hpp"

#include <megaapi.h>
#ifdef MB2_SDK_ROUTE_PROVIDER
#include <mega/downloadrange.h>
#endif
#include <mega/utils.h>
#include <mega/crypto/cryptopp.h>
#include <curl/curl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <array>
#include <tuple>
#include <charconv>
#include <cstring>
#include <utility>
#include <future>
#include <vector>
#include <memory>
#include <new>
#include <mutex>
#include <thread>

namespace mb2::megacrypter {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using mega_service::Status;
using mega_service::FileResult;
using mega_service::detail::Provider;
using Bytes = QByteArray;
using Phase = mega_service::DownloadEvent::Phase;
struct RetryRoute {};
struct Error {
    Failure kind;
    int code = 0;
    mega_service::DownloadLimit limit{};
    bool apiLimit = false;
};
struct Wipe {
    Bytes& value;
    ~Wipe() { if (!value.isEmpty()) OPENSSL_cleanse(value.data(), static_cast<std::size_t>(value.size())); }
};

bool localFixture(const QUrl& url)
{
#ifdef MB2_MC_LOOPBACK_FIXTURE
    return (url.host() == QStringLiteral("127.0.0.1") || url.host() == QStringLiteral("localhost"))
        && url.scheme() == QStringLiteral("http") && url.port() > 1024;
#else
    (void)url;
    return false;
#endif
}

bool validOrigin(const QUrl& url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()) return false;
    if (localFixture(url)) return true;
    const auto host = url.host();
    return url.scheme() == QStringLiteral("https") && url.port(443) == 443 &&
           host.contains('.') && !mega_service::isMegaLinkHost(host.toStdString())
           && !host.endsWith(QStringLiteral(".local")) && !host.endsWith(QStringLiteral(".localhost"))
           && !host.back().isDigit();
}

QUrl linkUrl(std::string_view link)
{
    if (link.empty() || link.size() > 4096) return {};
    auto bytes = Bytes::fromRawData(link.data(), static_cast<qsizetype>(link.size()));
    const auto url = QUrl::fromEncoded(bytes, QUrl::StrictMode);
    if (!validOrigin(url) || url.hasQuery()) return {};
    auto path = url.path() + url.fragment();
    path.remove('/');
    static const QRegularExpression format(QStringLiteral("^![a-zA-Z0-9_-]{16,}![a-fA-F0-9]{8}$"));
    return format.match(path).hasMatch() ? url : QUrl{};
}

Bytes base64(const Bytes& data, bool url = false)
{
    const auto mode = url ? Bytes::Base64UrlEncoding : Bytes::Base64Encoding;
    auto decoded = Bytes::fromBase64Encoding(data, mode | Bytes::AbortOnBase64DecodingErrors);
    if (!decoded) throw Error{Failure::invalidReply};
    return std::move(decoded.decoded);
}

Bytes decrypt(const Bytes& data, const Bytes& key, const Bytes& iv)
{
    auto plain = legacy::decryptCbc(data, key, iv, legacy::Padding::pkcs7);
    if (!plain) throw Error{Failure::invalidReply};
    return std::move(*plain);
}

struct Metadata {
    Bytes key, passwordKey, expiry, displayName;
    std::int64_t size = 0;
    ~Metadata() {
        for (auto* value : {&key, &passwordKey, &expiry})
            if (!value->isEmpty()) OPENSSL_cleanse(value->data(), static_cast<std::size_t>(value->size()));
    }
};

void parseInfo(Metadata& info, const QJsonObject& json, std::span<const std::byte> password)
{
    const auto size = json.value("size");
    bool valid = true;
    info.size = size.isString() ? size.toString().toLongLong(&valid) : size.toInteger(-1);
    if (!valid || info.size < 0 || info.size > (std::int64_t{1} << 50)) throw Error{Failure::invalidReply};
    const auto expiry = json.value("expire").toString().toLatin1();
    if (const auto sep = expiry.indexOf('#'); sep >= 0) info.expiry = expiry.mid(sep + 1);
    const auto pass = json.value("pass");
    auto name = json.value("name").toString().toUtf8();
    const auto key = json.value("key").toString().toLatin1();
    if (pass.isString()) {
        const auto parts = pass.toString().toLatin1().split('#');
        if (parts.size() != 4) throw Error{Failure::invalidReply};
        const int log = parts[0].toInt(&valid);
        const auto salt = base64(parts[2]);
        const auto iv = base64(parts[3]);
        const auto check = base64(parts[1]);
        if (!valid || log < 1 || log > 21 || salt.size() != 16 || iv.size() != 16 || check.size() != 48)
            throw Error{Failure::invalidReply};
        if (password.empty()) throw Error{Failure::passwordRequired};
        info.passwordKey.resize(32);
        if (password.size() > 4096 || PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(password.data()),
            static_cast<int>(password.size()), reinterpret_cast<const unsigned char*>(salt.constData()), 16,
            1 << log, EVP_sha256(), 32, reinterpret_cast<unsigned char*>(info.passwordKey.data())) != 1)
            throw Error{Failure::wrongPassword};
        try {
            auto verification = decrypt(check, info.passwordKey, iv);
            Wipe wipe{verification};
            if (verification.size() != 32 || CRYPTO_memcmp(verification.constData(), info.passwordKey.constData(), 32))
                throw Error{Failure::wrongPassword};
        } catch (const Error&) { throw Error{Failure::wrongPassword}; }
        info.key = decrypt(base64(key), info.passwordKey, iv);
        name = decrypt(base64(name), info.passwordKey, iv);
    } else {
        if (pass.toBool(true)) throw Error{Failure::invalidReply};
        info.key = base64(key, true);
    }
    // A server-provided name or path must never choose the output location.
    info.displayName = name;
    if (info.key.size() != 32 || name.isEmpty() || name.contains('\0')) throw Error{Failure::invalidReply};
}

Bytes parseDownload(const QJsonObject& json, const Metadata& meta)
{
    auto bytes = json.value("url").toString().toUtf8();
    if (!meta.passwordKey.isEmpty()) {
        bytes = decrypt(base64(bytes), meta.passwordKey, base64(json.value("pass").toString().toLatin1()));
    }
    if (bytes.size() > 8192) throw Error{Failure::invalidReply};
    auto url = QUrl::fromEncoded(bytes, QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() || url.path().size() < 2)
        throw Error{Failure::invalidReply};
    if (!localFixture(url)) {
        const auto host = url.host();
        if ((!host.endsWith(".userstorage.mega.co.nz") && !host.endsWith(".userstorage.mega.nz")
             && !host.endsWith(".userstorage.mega.io")) || url.port(443) != 443)
            throw Error{Failure::invalidReply};
        if (url.scheme() == QStringLiteral("http")) url.setScheme(QStringLiteral("https"));
        if (url.scheme() != QStringLiteral("https")) throw Error{Failure::invalidReply};
    }
    return url.adjusted(QUrl::StripTrailingSlash).toEncoded();
}

using mega_service::DownloadReconnect;
struct ReconnectRange {};

struct Control {
    const mega_service::AccountRoute proxyRoute = mega_service::detail::dataProxy();
    Control(core::StopToken token, mega_service::TransferControl transport, const core::Bandwidth& pool = {})
        : stop(token), transfer(transport), share(pool) {}
    core::StopToken stop;
    mega_service::TransferControl transfer;
    std::atomic_bool failed{false};
    core::BandwidthShare share;
    mega_service::DownloadTrace trace{};
    std::mutex pacing;
    Clock::time_point updated = Clock::now();
    double credit = 0;

    // Share one bucket across every HTTP stream of this file. Never hold the
    // bucket lock during sleep. Re-read the live cap during long low-rate waits.
    bool consume(std::size_t count, DownloadReconnect::Request& request) {
        if (!share) {
            check();
            return !request.take();
        }
        auto remaining = static_cast<double>(count);
        while (!cancelled()) {
            const bool paused = transfer.paused();
            if (paused || request.take()) return false;
            double wait = 0.05;
            {
                std::lock_guard lock(pacing);
                const auto rate = static_cast<double>(share.rate());
                const auto now = Clock::now();
                const auto elapsed = std::chrono::duration<double>(now - updated).count();
                updated = now;
                if (rate == 0) { credit = 0; return true; }
                else {
                    credit = std::min(rate * 0.1, credit + elapsed * rate);
                    const auto paid = std::min(credit, remaining);
                    credit -= paid;
                    remaining -= paid;
                    if (remaining <= 0.001) return true;
                    wait = std::clamp(remaining / rate, 0.0005, 0.05);
                }
            }
            request.received();
            std::this_thread::sleep_for(std::chrono::duration<double>(wait));
        }
        return false;
    }
    void backoff(std::chrono::milliseconds delay) {
        const auto until = Clock::now() + delay;
        std::mutex mutex;
        std::condition_variable changed;
        core::waitUntil(changed, mutex, stop, until, [this] { return cancelled(); });
        check();
    }
    bool cancelled() const { return stop.stop_requested() || failed.load(std::memory_order_relaxed); }
    void check() const {
        while (!cancelled() && transfer.paused())
            std::this_thread::sleep_for(60ms);
        if (cancelled()) throw Error{Failure::network};
    }
};
class Sink {
    QFile out;
    Checkpoint& checkpoint;
    const Metadata& metadata;
    const std::int64_t size;
    mega::SymmCipher cipher;
    mega::chunkmac_map macs;
    std::int64_t iv = 0, expected = 0, received = 0;
    std::vector<std::pair<std::int64_t, std::int64_t>> recovered;
    std::size_t nextRecovered = 0;
    // With out-of-order ranges the extent can exceed the number of verified bytes.
    std::int64_t extent = 0;
    std::int64_t initial = 0;
    Clock::time_point start{Clock::now()};
    const mega_service::DownloadProgressObserver& notify;
    std::mutex mutex;
public:
    Sink(const std::filesystem::path& file, const Metadata& meta,
         const mega_service::DownloadProgressObserver& callback, Checkpoint& journal, Control& control)
        : out(file), checkpoint(journal), metadata(meta), size(meta.size), notify(callback) {
        const auto mode = QIODevice::ReadWrite | QIODevice::Unbuffered;
        if (!out.open(mode | QIODevice::NewOnly)) {
            if (!checkpoint.active() || !Checkpoint::safeFile(file) ||
                !out.open(mode | QIODevice::ExistingOnly)) throw Error{Failure::write};
        }
        cipher.setkey(reinterpret_cast<const mega::byte*>(meta.key.constData()), 0);
        std::memcpy(&iv, meta.key.constData() + 16, sizeof(iv));
        std::memcpy(&expected, meta.key.constData() + 24, sizeof(expected));
        extent = out.size();
        if (extent < 0) throw Error{Failure::write};
        // A resumed workspace may belong to a larger, older payload. Only
        // discard its excess here, before validating any saved chunks.
        if (extent > size) {
            if (!out.resize(size)) throw Error{Failure::write};
            extent = size;
        }
        if (notify) notify({0, size, 0});
        if (checkpoint.active() && extent) restore(control);
        initial = received;
        start = Clock::now();
    }
    void restore(Control& control) {
        Bytes buffer;
        for (std::int64_t offset = 0, end = 0; offset < extent; offset = end) {
            control.check();
            end = mega::ChunkedHash::chunkceil(offset, size);
            if (end > extent) break;
            const auto saved = checkpoint.receipt(offset);
            if (!saved) break;
            if (saved->empty()) continue;
            const auto length = end - offset;
            buffer.resize(static_cast<qsizetype>(length + 16));
            if (!out.seek(offset) || out.read(buffer.data(), length) != length) throw Error{Failure::write};
            const auto tag = Checkpoint::tag(metadata.key, size, offset, buffer.data(), length);
            if (tag.size() != saved->size() || CRYPTO_memcmp(tag.constData(), saved->data(), 32)) continue;
            // Recompute SDK chunk MACs from authenticated plaintext. No SDK
            // internal state is serialized or trusted across application versions.
            std::memset(buffer.data() + length, 0, 16);
            macs.ctr_encrypt(offset, &cipher, reinterpret_cast<mega::byte*>(buffer.data()),
                             static_cast<unsigned>(length), offset, iv, true);
            macs.updateContiguousProgress(size);
            macs.updateMacsmacProgress(&cipher);
            if (!recovered.empty() && recovered.back().second == offset) recovered.back().second = end;
            else recovered.emplace_back(offset, end);
            received += length;
            if (notify) notify({received, size, 0});
        }
    }
    // Called only under the range scheduler's lock. Ranges from other slots
    // can survive beyond a gap, even if the new run uses a single connection.
    std::int64_t gap(std::int64_t& cursor) {
        while (nextRecovered < recovered.size()) {
            const auto [first, end] = recovered[nextRecovered];
            if (cursor < first) return first;
            cursor = std::max(cursor, end);
            ++nextRecovered;
        }
        return size;
    }
    void write(std::int64_t offset, Bytes& bytes) {
        std::lock_guard lock(mutex);
        const auto length = bytes.size();
        // The SDK may touch the padded last block. Never write the padding to disk.
        bytes.append(16, '\0');
        auto* raw = reinterpret_cast<mega::byte*>(bytes.data());
        for (auto pos = offset; pos < offset + length;) {
            auto end = mega::ChunkedHash::chunkceil(pos, size);
            if (end > offset + length || end <= pos) throw Error{Failure::integrity};
            macs.ctr_decrypt(pos, &cipher, raw + (pos - offset), static_cast<unsigned>(end - pos), pos, iv, true);
            pos = end;
        }
        macs.updateContiguousProgress(size);
        macs.updateMacsmacProgress(&cipher);
        // A later seek past a truncated chunk would silently fill the gap
        // with zeroes. The MAC covers the received bytes, not that hole.
        if (out.size() != extent || !out.seek(offset) || out.write(bytes.constData(), length) != length)
            throw Error{Failure::write};
        extent = std::max<std::int64_t>(extent, offset + length);
        if (checkpoint.active() && !checkpoint.record(offset, Checkpoint::tag(metadata.key, size, offset, bytes.data(), length)))
            throw Error{Failure::write};
        received += length;
        const auto elapsed = std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
        if (notify) notify({received, size, (received - initial) * 1000 / elapsed});
    }
    void finish() {
        if (!out.flush() || extent != size || out.size() != size) throw Error{Failure::write};
        out.close();
        if (out.error() != QFileDevice::NoError) throw Error{Failure::write};
        const auto actual = macs.macsmac(&cipher);
        if (received != size || !macs.coversWholeFile(size) || CRYPTO_memcmp(&actual, &expected, sizeof(actual)))
            throw Error{Failure::integrity};
    }
};

constexpr std::int64_t MiB = 1024 * 1024;

// A network range can span many SDK chunks. Advance the shared retry offset only
// after a whole chunk is written. Keep the final chunk until HTTP completion.
struct Body {
    virtual ~Body() = default;
    virtual void append(const char* data, std::int64_t count) = 0;
    virtual void finish() = 0;
};

// A range for playback is not a resumable, MAC-verified download. Keep its
// ciphertext in memory until a complete HTTP response has been received.
struct PlaybackBody final : Body {
    Bytes bytes;
    const qsizetype expected;
    explicit PlaybackBody(std::int64_t length) : expected(static_cast<qsizetype>(length)) {
        bytes.reserve(expected + 16);
    }
    void append(const char* data, std::int64_t count) override {
        bytes.append(data, static_cast<qsizetype>(count));
    }
    void finish() override {
        if (bytes.size() != expected) throw Error{Failure::network};
    }
};

class DataStream final : public Body {
    Sink& sink;
    std::int64_t& offset;
    const std::int64_t end;
    std::int64_t boundary;
    Bytes chunk;

    void flush() {
        sink.write(offset, chunk);
        offset = boundary;
        chunk.resize(0);
        if (offset < end) boundary = mega::ChunkedHash::chunkceil(offset, end);
    }
public:
    DataStream(Sink& target, std::int64_t& start, std::int64_t limit)
        : sink(target), offset(start), end(limit), boundary(mega::ChunkedHash::chunkceil(start, limit)) {
        chunk.reserve(static_cast<qsizetype>(std::min(MiB, end - offset)) + 16);
    }

    void append(const char* data, std::int64_t count) override {
        while (count > 0) {
            const auto part = std::min<std::int64_t>(count, boundary - offset - chunk.size());
            if (part <= 0) throw Error{Failure::network};
            chunk.append(data, static_cast<qsizetype>(part));
            data += part;
            count -= part;
            if (offset + chunk.size() == boundary && boundary < end) flush();
        }
    }

    void finish() override {
        if (offset + chunk.size() != end || boundary != end) throw Error{Failure::network};
        flush();
    }
};

struct Reply {
    Bytes bytes;
    std::int64_t remaining;
    Control* owner;
    Body* stream;
    CURL* handle;
    std::optional<DownloadReconnect::Request> request;
    bool interrupted = false;
    bool accepted = false;
    std::exception_ptr failure{};
    Clock::time_point lastData = Clock::now();
    std::chrono::seconds idleLimit{120};
    bool idle = false;
#ifdef MB2_SDK_ROUTE_PROVIDER
    mega::DownloadRangeObserver* observer = nullptr;
#endif
    std::int64_t timeLeft = 0;

    static size_t header(char* data, size_t width, size_t count, void* context) noexcept {
        if (width != 1) return 0;
        auto& self = *static_cast<Reply*>(context);
        QByteArrayView line(data, static_cast<qsizetype>(count));
        // Ignore interim responses and proxy tunnel headers.
        if (line.startsWith("HTTP/")) self.timeLeft = 0;
        constexpr QByteArrayView name("X-MEGA-Time-Left:");
        if (line.size() >= name.size() && line.first(name.size()).compare(name, Qt::CaseInsensitive) == 0) {
            const auto digits = line.sliced(name.size()).trimmed();
            std::int64_t seconds = 0;
            const auto end = digits.data() + digits.size();
            const auto parsed = std::from_chars(digits.data(), end, seconds);
            if (parsed.ec == std::errc{} && parsed.ptr == end)
                self.timeLeft = std::max(self.timeLeft, seconds);
        }
        return count;
    }

    static size_t receive(char* data, size_t width, size_t count, void* context) noexcept {
        auto& self = *static_cast<Reply*>(context);
        if (width != 1 || count > static_cast<std::uint64_t>(self.remaining)) return 0;
        try {
            if (self.stream) {
                if (!self.accepted) {
                    long status = 0;
                    curl_easy_getinfo(self.handle, CURLINFO_RESPONSE_CODE, &status);
                    if (status != 200 && status != 206) return 0;
                    self.accepted = true;
                }
                if (count) self.request->received(static_cast<std::int64_t>(count));
                if (!self.owner->consume(count, *self.request)) {
                    self.interrupted = !self.owner->cancelled();
                    return 0;
                }
                self.stream->append(data, static_cast<std::int64_t>(count));
            } else {
                self.bytes.append(data, static_cast<qsizetype>(count));
            }
            self.remaining -= static_cast<std::int64_t>(count);
            self.lastData = Clock::now();
        } catch (...) {
            self.failure = std::current_exception();
            return 0;
        }
        return count;
    }
};
int checkStop(void* ptr, curl_off_t, [[maybe_unused]] curl_off_t received, curl_off_t, curl_off_t)
{
    auto& reply = *static_cast<Reply*>(ptr);
    if (reply.owner->cancelled()) return 1;
    if (reply.request) {
        if (reply.owner->transfer.paused() && reply.owner->share) {
            reply.interrupted = true;
            return 1;
        }
        if (reply.request->take()) {
            reply.interrupted = true;
            return 1;
        }
    }
    reply.idle = Clock::now() - reply.lastData > reply.idleLimit;
#ifdef MB2_SDK_ROUTE_PROVIDER
    if (!reply.idle && reply.observer && received > 0)
        reply.idle = reply.observer->tooSlow(static_cast<std::uint64_t>(received), reply.owner->share.rate() > 0);
#endif
    return reply.idle ? 1 : 0;
}

class Http {
    Control& control;
    bool fresh = false;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle{curl_easy_init(), curl_easy_cleanup};
    // Keep a connection cache per worker. Wake a blocked poll from the stop
    // callback instead of waiting for libcurl's next idle progress tick.
    std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi{curl_multi_init(), curl_multi_cleanup};
    CURLcode perform() {
        auto* loop = multi.get();
        const core::StopCallback wake(control.stop, [loop] { (void)curl_multi_wakeup(loop); });
        if (control.cancelled()) return CURLE_ABORTED_BY_CALLBACK;
        if (curl_multi_add_handle(loop, handle.get()) != CURLM_OK) return CURLE_FAILED_INIT;
        CURLcode result = CURLE_ABORTED_BY_CALLBACK;
        int running = 0;
        while (!control.cancelled()) {
            if (curl_multi_perform(loop, &running) != CURLM_OK) {
                result = CURLE_RECV_ERROR;
                break;
            }
            if (!running) {
                int left = 0;
                const auto* msg = curl_multi_info_read(loop, &left);
                result = msg && msg->msg == CURLMSG_DONE && msg->easy_handle == handle.get()
                    ? msg->data.result : CURLE_RECV_ERROR;
                break;
            }
            // Bound reaction time to a sibling's failure even if its socket is silent.
            if (curl_multi_poll(loop, nullptr, 0, 100, nullptr) != CURLM_OK) {
                result = CURLE_RECV_ERROR;
                break;
            }
        }
        if (curl_multi_remove_handle(loop, handle.get()) != CURLM_OK) throw Error{Failure::network};
        return result;
    }
    template<class T> void set(CURLoption option, T value) {
        if (curl_easy_setopt(handle.get(), option, value) != CURLE_OK) throw Error{Failure::network};
    }
public:
    explicit Http(Control& value) : control(value) { if (!handle || !multi) throw Error{Failure::network}; }

    Bytes request(const Bytes& url, const Bytes* post, std::int64_t limit, const Provider& routes = {},
                  unsigned worker = 0, Body* stream = nullptr, Phase phase = Phase::data,
                  [[maybe_unused]] std::int64_t offset = -1) {
        if (stream && control.share) {
            if (control.cancelled()) throw Error{Failure::network};
            if (control.transfer.paused()) throw ReconnectRange{};
        } else control.check();
        curl_easy_reset(handle.get());
        Reply reply{{}, limit, &control, stream, handle.get(), {}};
        if (post) reply.bytes.reserve(static_cast<qsizetype>(limit));
        else if (!stream) throw Error{Failure::network};
        set(CURLOPT_URL, url.constData());
        set(CURLOPT_NOSIGNAL, 1L);
        set(CURLOPT_TIMEOUT, post ? 30L : 0L);
        set(CURLOPT_CONNECTTIMEOUT, 15L);
        set(CURLOPT_FOLLOWLOCATION, 0L);
        set(CURLOPT_PROXY, "");
        if (const auto& proxy = control.proxyRoute; proxy && !routes) {
            set(CURLOPT_NOPROXY, "");
            set(CURLOPT_PROXY, proxy->endpoint.uri().c_str());
            if (!proxy->username.empty()) {
                const auto bytes = proxy->password.bytes();
                Bytes password(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
                set(CURLOPT_PROXYUSERNAME, proxy->username.c_str());
                set(CURLOPT_PROXYPASSWORD, password.constData());
                password.fill(0);
            }
        }
        set(CURLOPT_SSL_VERIFYPEER, 1L);
        set(CURLOPT_SSL_VERIFYHOST, 2L);
        set(CURLOPT_USERAGENT, "MegaBasterd2");
        set(CURLOPT_HEADERFUNCTION, &Reply::header);
        set(CURLOPT_HEADERDATA, &reply);
        set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
        set(CURLOPT_WRITEFUNCTION, &Reply::receive);
        set(CURLOPT_WRITEDATA, &reply);
        set(CURLOPT_NOPROGRESS, 0L);
        set(CURLOPT_XFERINFOFUNCTION, &checkStop);
        set(CURLOPT_XFERINFODATA, &reply);
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(nullptr, curl_slist_free_all);
        if (post) {
            headers.reset(curl_slist_append(nullptr, "Content-Type: application/json"));
            if (!headers) throw Error{Failure::network};
            set(CURLOPT_HTTPHEADER, headers.get());
            set(CURLOPT_POSTFIELDS, post->constData());
            set(CURLOPT_POSTFIELDSIZE, static_cast<long>(post->size()));
        }
#ifdef MB2_SDK_ROUTE_PROVIDER
        using Protocol = mega::MegaDownloadRouteProtocol;
        std::unique_ptr<mega::MegaDownloadRouteLease> lease;
        if (routes) {
            lease = routes->acquireForWorker(0, worker);
            if (!lease) {
                control.trace({phase == Phase::data ? Phase::unavailable : phase, worker + 1});
                throw Error{Failure::unavailable};
            }
            reply.observer = dynamic_cast<mega::DownloadRangeObserver*>(lease.get());
            if (reply.observer) reply.observer->range(0, offset, static_cast<std::uint64_t>(limit));
            const auto& proxy = lease->endpoint();
            set(CURLOPT_NOPROXY, "");
            set(CURLOPT_PROXY, proxy.host.c_str());
            set(CURLOPT_PROXYPORT, static_cast<long>(proxy.port));
            switch (proxy.protocol) {
            case Protocol::socks4RemoteDns: {
                // The validated storage origin is always a hostname outside loopback tests.
#ifdef MB2_MC_LOOPBACK_FIXTURE
                const bool ipv4 = QUrl::fromEncoded(url).host() == QStringLiteral("127.0.0.1");
#else
                constexpr bool ipv4 = false;
#endif
                set(CURLOPT_PROXYTYPE, static_cast<long>(ipv4 ? CURLPROXY_SOCKS4 : CURLPROXY_SOCKS4A));
                break;
            }
            case Protocol::socks5RemoteDns:
                set(CURLOPT_PROXYTYPE, static_cast<long>(CURLPROXY_SOCKS5_HOSTNAME));
                break;
            case Protocol::httpConnect:
            case Protocol::httpsConnect:
                set(CURLOPT_PROXYTYPE, static_cast<long>(proxy.protocol == Protocol::httpsConnect
                                                        ? CURLPROXY_HTTPS : CURLPROXY_HTTP));
                set(CURLOPT_HTTPPROXYTUNNEL, 1L);
                break;
            default: throw Error{Failure::unavailable};
            }
            set(CURLOPT_CONNECTTIMEOUT_MS, proxy.connectTimeoutMs);
            reply.idleLimit = std::chrono::seconds{std::max(10L, proxy.connectTimeoutMs / 500L)};
            if (!proxy.username.empty()) {
                set(CURLOPT_PROXYUSERNAME, proxy.username.c_str());
                if (proxy.protocol != Protocol::socks4RemoteDns)
                    set(CURLOPT_PROXYPASSWORD, proxy.password.c_str());
            }
        }
#else
        (void)worker;
        if (routes) throw Error{Failure::unavailable};
#endif
        if (fresh) {
            set(CURLOPT_FRESH_CONNECT, 1L);
            fresh = false;
        }
        if (stream) reply.request.emplace(control.transfer.reconnect);
        const auto began = Clock::now();
        audit::event(audit::Service::crypter, post ? 1 : 0);
        // Each worker owns a separate multi handle and issues one data
        // request at a time. Count only after curl establishes/reuses a
        // connection, excluding URL resolution, backoff and disk work.
        struct Connected {
            std::atomic_int* count;
            bool live = false;
            void release() {
                if (live) { --*count; live = false; }
            }
            ~Connected() { release(); }
        } connected{stream ? control.trace.connections.get() : nullptr};
        if (connected.count) {
#if LIBCURL_VERSION_NUM >= 0x075000
            set(CURLOPT_PREREQDATA, &connected);
            set(CURLOPT_PREREQFUNCTION, +[](void* data, char*, char*, int, int) -> int {
                auto& link = *static_cast<Connected*>(data);
                if (!link.live) { ++*link.count; link.live = true; }
                return CURL_PREREQFUNC_OK;
            });
#else
            connected.count->store(-1);
#endif
        }
        auto result = perform();
        connected.release();
        if (result == CURLE_ABORTED_BY_CALLBACK && reply.idle) result = CURLE_OPERATION_TIMEDOUT;
        reply.request.reset();
        long status = 0;
        curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
        audit::event(audit::Service::crypter, post ? 1 : 0, static_cast<int>(status ? status : -static_cast<long>(result)), true);
        long tunnel = 0;
        if (routes) curl_easy_getinfo(handle.get(), CURLINFO_HTTP_CONNECTCODE, &tunnel);
        if (!routes) control.trace({phase, post ? 0u : worker + 1, 0, status, 0, static_cast<unsigned>(result),
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()});
        const bool reconnect = reply.interrupted && !control.cancelled() &&
            (result == CURLE_ABORTED_BY_CALLBACK || result == CURLE_WRITE_ERROR) &&
            (!tunnel || tunnel == 200) && (!status || status == 200 || status == 206);
#ifdef MB2_SDK_ROUTE_PROVIDER
        if (lease) {
            using Outcome = mega::MegaDownloadRouteResult;
            const bool truncated = (status == 200 || status == 206) && reply.remaining &&
                (result == CURLE_PARTIAL_FILE || result == CURLE_RECV_ERROR || result == CURLE_OPERATION_TIMEDOUT ||
                 result == CURLE_OK || result == CURLE_HTTP2_STREAM);
            const bool rejected = !reply.failure && !reconnect && !control.cancelled() &&
                ((tunnel && tunnel != 200) || truncated || (!status && (
                    result == CURLE_COULDNT_RESOLVE_PROXY || result == CURLE_COULDNT_CONNECT ||
                    result == CURLE_OPERATION_TIMEDOUT || result == CURLE_RECV_ERROR || result == CURLE_SEND_ERROR ||
                    result == CURLE_GOT_NOTHING || result == CURLE_PROXY || result == CURLE_SSL_CONNECT_ERROR ||
                    result == CURLE_PEER_FAILED_VERIFICATION)));
            const auto outcome = tunnel == 407 ? Outcome::proxyAuthenticationRejected :
                rejected ? Outcome::proxyConnectionFailed :
                result == CURLE_COULDNT_RESOLVE_PROXY || (result == CURLE_COULDNT_CONNECT && tunnel == 0) ?
                Outcome::proxyConnectionFailed : status == 509 ? Outcome::originQuotaExceeded :
                status == 429 ? Outcome::originRateLimited :
                (reconnect || control.cancelled()) ? Outcome::cancelled :
                result == CURLE_OK && (status == 200 || status == 206) && !reply.remaining ?
                Outcome::completed : Outcome::otherFailure;
            lease->finished({outcome, status, tunnel, static_cast<unsigned>(result)});
            if (rejected || (status == 509 && (!tunnel || tunnel == 200))) {
                fresh = true;
                throw RetryRoute{};
            }
            // CONNECT errors belong to the proxy. They cannot establish a MEGA quota.
            if (tunnel && tunnel != 200) status = 0;
        }
#endif
        if (reply.failure) std::rethrow_exception(reply.failure);
        if (status == 429 || status == 509) {
            curl_off_t after = 0;
            // libcurl accepts both HTTP dates and decimal seconds.
            curl_easy_getinfo(handle.get(), CURLINFO_RETRY_AFTER, &after);
            const auto delay = mega_service::DownloadLimit::from(static_cast<int>(status),
                std::max<std::int64_t>(reply.timeLeft, after));
            throw Error{Failure::quota, static_cast<int>(status), delay, post != nullptr};
        }
        if (status == 403 || status == 410) throw Error{Failure::network, static_cast<int>(status)};
        if (reconnect) {
            fresh = true;
            throw ReconnectRange{};
        }
        if (result != CURLE_OK || (status != 200 && (post || status != 206))) throw Error{Failure::network};
        if (stream) {
            if (control.cancelled()) throw Error{Failure::network};
            stream->finish();
        }
        return std::move(reply.bytes);
    }
};

std::mutex permissionMutex;
std::vector<std::string> permitted;
bool permittedOrigin(const QUrl& url) {
    if (url.scheme() != QStringLiteral("https") || url.port(443) != 443 || !url.userInfo().isEmpty()) return false;
    const auto host = url.host(QUrl::EncodeUnicode).toStdString();
    std::lock_guard guard(permissionMutex);
    return std::find(permitted.begin(), permitted.end(), host) != permitted.end();
}
class Resolver {
    const mega_service::PublicLinkGrant* sid;

    Http api;
    Bytes address;
    QString link;
    Metadata info;
    std::mutex mutex;
    Bytes dataUrl;
    QJsonObject invoke(bool dl) {
        auto payload = detail::requestBody(link, dl, info.expiry, sid);
        Wipe wipe{payload};
        if (payload.isEmpty() || (dl && sid && !permittedOrigin(QUrl::fromEncoded(address))))
            throw Error{Failure::unavailable};
        auto body = api.request(address, &payload, 262144, {}, 0, nullptr, dl ? Phase::resolve : Phase::info);
        Wipe wipeBody{body};
        const auto json = QJsonDocument::fromJson(body).object();
        if (json.isEmpty()) throw Error{Failure::invalidReply};
        if (json.contains("error")) {
            bool valid = false;
            const auto code = json.value("error").toVariant().toInt(&valid);
            if (!valid || code) throw Error{Failure::service, code};
        }
        return json;
    }
public:
    Resolver(Control& ctrl, const QUrl& origin, std::string_view input, std::span<const std::byte> password, bool infoOnly = false)
        : sid(ctrl.transfer.account), api(ctrl), address(origin.resolved(QUrl(QStringLiteral("/api"))).toEncoded()),
          link(QString::fromUtf8(input.data(), static_cast<qsizetype>(input.size()))) {
        parseInfo(info, invoke(false), password);
        if (!infoOnly) dataUrl = parseDownload(invoke(true), info);
    }
    const Metadata& metadata() const { return info; }
    Bytes url(const Bytes& expired = {}) {
        std::lock_guard lock(mutex);
        if (!expired.isEmpty() && dataUrl == expired) dataUrl = parseDownload(invoke(true), info);
        return dataUrl;
    }
};

// A failed range can put the last usable route on cooldown after dispatch.
// Only a timed block can wake the queue. An empty or unusable catalog needs user action.
bool allRoutesCooling(std::span<const smartproxy::CatalogEntry> entries)
{
    const auto now = smartproxy::RoutePolicy::Clock::now();
    bool blocked = false;
    for (const auto& entry : entries) {
        if (!entry.supportsRouting()) continue;
        if (!entry.statistics || entry.statistics->available(now)) return false;
        blocked = true;
    }
    return blocked;
}

void transfer(Control& control, Resolver& resolver, Sink& sink, const Provider& routes, int workers, int eligible, bool automatic)
{
    const auto size = resolver.metadata().size;
    // Skip authenticated runs before claiming a slot. A complete staged
    // file still has to pass the final MAC, but needs no network worker.
    std::int64_t cursor = 0;
    auto gapEnd = sink.gap(cursor);
    if (cursor >= size) {
        sink.finish();
        return;
    }
    const auto count = static_cast<unsigned>(std::min<std::int64_t>(
        std::clamp(workers, 1, 20), std::max<std::int64_t>(1, (size + MiB - 1) / MiB)));
    const auto ceiling = automatic && routes ?
        static_cast<unsigned>(std::min<std::int64_t>(std::clamp(eligible, 1, core::SlotBudget::maximum), std::max<std::int64_t>(1, (size + MiB - 1) / MiB))) : count;
    const bool adaptive = automatic && routes && ceiling > 1;
    // A single slot streams to EOF. Split the final wave between the slots
    // once, avoiding a long tail of progressively smaller HTTP requests.
    constexpr auto window = 20 * MiB;
    core::SlotClaim claim(control.share.slotBudget(), automatic && routes);
    core::SlotRamp ramp(static_cast<int>(std::min(count, ceiling)));
    core::SlotRecovery recovery(control.transfer.retrySlots);
    int granted = -1;
    auto tailSlots = count;
    const auto nextEnd = [&](std::int64_t start, std::int64_t target) -> std::int64_t {
        if (ceiling == 1) return size;
        auto length = window;
        if (adaptive) {
            // Begin with a short request. Keep fast routes busy without giving
            // a weak route the last large part of the file.
            length = std::min(target, std::max<std::int64_t>(MiB, (size - start) / std::max(1, granted)));
            if (size - start <= length) return size;
        } else if (size - start <= window * granted) {
            tailSlots = std::min(tailSlots, static_cast<unsigned>(granted));
            if (tailSlots == 1 && size - start <= window) return size;
            if (tailSlots > 1) length = std::min(window, (size - start) / tailSlots--);
        }
        const auto end = mega::ChunkedHash::chunkfloor(start + length);
        return end > start ? end : mega::ChunkedHash::chunkceil(start, size);
    };
    std::mutex assign;
    std::condition_variable changed;
    // A trace callback can request cancellation while the scheduler holds assign.
    const core::StopCallback wakeSlots(control.stop, [&] { changed.notify_all(); });
    std::deque<std::pair<std::int64_t, std::int64_t>> pending;
    unsigned inFlight = 0;
    unsigned started = 1;
    int live = 1;
    bool threadLimit = false;
    std::vector<std::future<void>> others(ceiling - 1);
    std::function<void(unsigned)> worker;
    // All scheduling, including startup, is serialized by assign. No extra
    // threads are started for transfers that don't benefit from more slots.
    std::int64_t completed = 0;
    const auto refreshWindow = [&] {
        // Retired routes must not be re-created just because another job finished.
        int wanted = threadLimit || live < static_cast<int>(started) ? std::min(live, ramp.wanted()) : ramp.wanted();
        // Once the last range is assigned, a slow response must not hold
        // slots for workers with no more data to fetch. A returned range
        // still needs one worker, even after reaching the end of the file.
        if (cursor >= size) wanted = std::min(wanted, static_cast<int>(inFlight + pending.size()));
        const bool paused = control.transfer.paused();
        if (paused) recovery.suspend();
        else if (control.transfer.retrySlots) wanted = recovery.apply(wanted, Clock::now(), completed, granted);
        int target = claim.update(paused ? 0 : wanted, static_cast<int>(inFlight));
        while (live < target && started < ceiling && !control.cancelled()) {
            try {
                others[started - 1] = std::async(std::launch::async, std::cref(worker), started);
            } catch (const std::system_error&) {
                threadLimit = true;
            } catch (const std::bad_alloc&) {
                threadLimit = true;
            }
            if (threadLimit) {
                // Keep the workers we already own and join them before their
                // captures go out of scope, even under resource pressure.
                target = claim.update(live, static_cast<int>(inFlight));
                break;
            }
            ++live;
            ++started;
        }
        // An idle file must not take bandwidth from a peer holding the last
        // slot. Count requests that are still draining after a limit change.
        control.share.include(!paused && (target > 0 || inFlight > 0));
        if (granted != target) {
            granted = target;
            control.trace({.phase = Phase::concurrency, .count = granted});
        }
    };
    std::exception_ptr failure;
    std::optional<Error> serviceDelay;
    worker = [&](unsigned number) {
        try {
            Http client(control);
            std::int64_t target = MiB;
            for (;;) {
                std::int64_t start = 0, end = 0;
                {
                    std::unique_lock lock(assign);
                    for (;;) {
                        if (control.cancelled()) return;
                        if (cursor >= size && pending.empty() && (!routes || !inFlight)) return;
                        refreshWindow();
                        if (static_cast<int>(inFlight) >= granted || control.transfer.paused()) {
                            // Another file can release slots without a signal on this file.
                            changed.wait_for(lock, 150ms);
                            continue;
                        }
                        if (!pending.empty()) {
                            std::tie(start, end) = pending.front();
                            pending.pop_front();
                            break;
                        }
                        if (cursor < size) {
                            start = cursor;
                            end = cursor = std::min(gapEnd, nextEnd(start, target));
                            if (cursor == gapEnd) gapEnd = sink.gap(cursor);
                            break;
                        }
                        // A healthy slot may have finished first. Keep it available
                        // until all other ranges are complete or handed back.
                        if (!routes || !inFlight) return;
                        changed.wait_for(lock, 150ms);
                    }
                    ++inFlight;
                }
                const auto initial = start;
                const auto began = Clock::now();
                const auto giveBack = [&] {
                    std::lock_guard lock(assign);
                    if (start < end) pending.emplace_back(start, end);
                    --inFlight;
                    control.trace({.phase = Phase::reassign, .worker = number + 1, .count = --live});
                    changed.notify_all();
                };
                auto base = resolver.url();
                int failedRoutes = 0;
                bool deferred = false;
                for (int attempt = 0; ; ) {
                    try {
                        const auto suffix = "/" + Bytes::number(static_cast<qlonglong>(start)) +
                            (end == size ? Bytes{} : "-" + Bytes::number(static_cast<qlonglong>(end - 1)));
                        DataStream stream(sink, start, end);
                        client.request(base + suffix, nullptr, end - start, routes, number, &stream, Phase::data, start);
                        break;
                    } catch (const RetryRoute&) {
                        // A broken tunnel or a truncated body leaves start at the
                        // last committed boundary. An idle healthy slot can take it.
                        control.check();
                        if (++failedRoutes < eligible) {
                            std::lock_guard lock(assign);
                            if (static_cast<unsigned>(live) <= inFlight || cursor < size) continue;
                        }
                        giveBack();
                        return;
                    } catch (const ReconnectRange&) {
                        // Paused ranges must release their slots and compete again
                        // on resume. The sink owns every already committed chunk.
                        if (control.transfer.paused()) {
                            deferred = true;
                            break;
                        }
                        // DataStream advanced start only after each complete chunk.
                        // Retry its suffix without using a network retry or renewing the URL.
                        continue;
                    } catch (const Error& e) {
                        if (routes && e.kind == Failure::unavailable) {
                            giveBack();
                            return;
                        }
                        if (e.kind != Failure::network || attempt >= 2 || control.cancelled()) throw;
                        if (e.code == 403 || e.code == 410) {
                            if (attempt) throw;
                            base = resolver.url(base);
                        } else control.backoff(attempt ? 450ms : 150ms);
                        ++attempt;
                    }
                }
                std::lock_guard lock(assign);
                --inFlight;
                if (deferred) {
                    if (start < end) pending.emplace_back(start, end);
                    refreshWindow();
                    changed.notify_all();
                    continue;
                }
                // Direct workers can exit at the top of the next iteration.
                // Return their reservations before that early exit.
                if (cursor >= size && inFlight) refreshWindow();
                if (!inFlight) changed.notify_all();
                completed += end - initial;
                if (adaptive && cursor < size && !control.cancelled()) {
                    const auto now = Clock::now();
                    const auto bytes = end - initial;
                    const auto ms = std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(now - began).count());
                    target = std::clamp<std::int64_t>(bytes * 3000 / ms, MiB, std::min<std::int64_t>(window, target * 2));
                    const auto available = static_cast<int>(std::min<std::int64_t>(ceiling, (size - cursor) / MiB));
                    if (!control.transfer.paused() && live == static_cast<int>(started)) {
                        ramp.sample(now, completed, granted, available, control.share.rate(), static_cast<int>(ceiling));
                    }
                }
            }
        } catch (const Error& e) {
            std::lock_guard lock(assign);
            if (e.limit && (!serviceDelay || serviceDelay->limit.delay(0) < e.limit.delay(0)))
                serviceDelay = e;
            if (!failure) failure = std::current_exception();
            control.failed.store(true);
            changed.notify_all();
        } catch (...) {
            std::lock_guard lock(assign);
            if (!failure) failure = std::current_exception();
            control.failed.store(true);
            changed.notify_all();
        }
    };
    {
        std::lock_guard lock(assign);
        ramp.sample(Clock::now(), 0, 0, 0, 0, static_cast<int>(ceiling));
        refreshWindow();
    }
    worker(0);
    for (unsigned i = 1; ; ++i) {
        {
            std::lock_guard lock(assign);
            if (i >= started) break;
        }
        // Workers only append higher-numbered futures. Wait outside the lock.
        others[i - 1].get();
    }
    if (serviceDelay) throw *serviceDelay;
    if (failure) std::rethrow_exception(failure);
    if (!pending.empty()) throw Error{Failure::unavailable};
    sink.finish();
}
} // namespace

bool validSidDomain(std::string_view host) {
    if (host.empty() || host.size() > 253) return false;
    const auto name = QString::fromLatin1(host.data(), static_cast<qsizetype>(host.size()));
    static const QRegularExpression dns(QStringLiteral("^(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?[.])+[a-z][a-z0-9-]{0,61}[a-z0-9]$"));
    if (!dns.match(name).hasMatch()) return false;
    const QUrl origin(QStringLiteral("https://") + name, QUrl::StrictMode);
    return validOrigin(origin) && origin.host(QUrl::EncodeUnicode) == name;
}
void setSidDomains(std::vector<std::string> hosts) {
    std::erase_if(hosts, [](const auto& host) { return !validSidDomain(host); });
    std::lock_guard guard(permissionMutex);
    permitted = std::move(hosts);
}
bool sidAllowed(std::string_view link) { return permittedOrigin(linkUrl(link)); }
bool accepts(std::string_view link) { return !linkUrl(link).isEmpty(); }

Result inspect(std::string_view link, core::StopToken stop)
{
    const auto url = linkUrl(link);
    if (url.isEmpty()) return {{Status::invalidInput}};
    if (stop.stop_requested()) return {{Status::cancelled}};
    static const auto curl = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl != CURLE_OK) return {{Status::sdkError}, Failure::network};
    Control control{stop, nullptr};
    try {
        Resolver resolver(control, url, link, {}, true);
        const auto& meta = resolver.metadata();
        return {{Status::success, 0, meta.size, {}, meta.displayName.toStdString()}};
    } catch (const Error& failure) {
        return {{stop.stop_requested() ? Status::cancelled : Status::sdkError}, failure.kind, failure.code,
                false, failure.limit, failure.apiLimit};
    }
}

Result play(std::string_view link, std::span<const std::byte> password, core::StopToken stop,
            const mega_service::Playback& playback, core::Bandwidth bandwidth,
            std::span<const smartproxy::CatalogEntry> routes, mega_service::SmartProxyOptions options,
            const mega_service::PublicLinkGrant* sid)
{
    Provider provider;
    if (!routes.empty()) {
        auto prepared = mega_service::detail::prepareAuthorizedRoutes(routes, stop, options);
        if (!prepared.provider) return {{prepared.status}};
        provider = std::move(prepared.provider);
    }
    const auto url = linkUrl(link);
    if (url.isEmpty() || !playback) return {{Status::invalidInput}};
    if (stop.stop_requested()) return {{Status::cancelled}};
    static const auto curl = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl != CURLE_OK) return {{Status::sdkError}, Failure::network};
    if (sid && (!sid->validFor(true) || !permittedOrigin(url) || !routes.empty())) return {{Status::invalidInput}};
    mega_service::TransferControl transport;
    transport.account = sid;
    Control control{stop, transport, bandwidth};
    control.trace = options.trace;
    control.share.include(false);
    try {
        Resolver resolver(control, url, link, password);
        const auto& meta = resolver.metadata();
        FileResult info{Status::success, 0, meta.size, {}, meta.displayName.toStdString()};
        Http http(control);
        mega::SymmCipher cipher;
        cipher.setkey(reinterpret_cast<const mega::byte*>(meta.key.constData()), 0);
        std::int64_t iv = 0;
        std::memcpy(&iv, meta.key.constData() + 16, sizeof(iv));
        const auto read = [&](std::int64_t offset, std::span<std::byte> output) {
            if (!mega_service::validPlaybackRead(meta.size, offset, output.size())) return false;
            const auto start = offset - offset % 16;
            const auto end = offset + static_cast<std::int64_t>(output.size());
            const auto suffix = "/" + Bytes::number(static_cast<qlonglong>(start)) +
                (end == meta.size ? Bytes{} : "-" + Bytes::number(static_cast<qlonglong>(end - 1)));
            auto base = resolver.url();
            for (int attempt = 0; ; ++attempt) {
                try {
                    PlaybackBody body(end - start);
                    control.share.include(true);
                    http.request(base + suffix, nullptr, end - start, provider, 0, &body, Phase::data, start);
                    control.share.include(false);
                    // The SDK CTR routine operates on whole AES blocks, even at EOF.
                    body.bytes.resize((body.expected + 15) / 16 * 16, char{});
                    cipher.ctr_crypt(reinterpret_cast<mega::byte*>(body.bytes.data()),
                                     static_cast<unsigned>(body.bytes.size()), start, iv, nullptr, false, false);
                    std::memcpy(output.data(), body.bytes.constData() + (offset - start), output.size());
                    OPENSSL_cleanse(body.bytes.data(), static_cast<std::size_t>(body.bytes.size()));
                    return true;
                } catch (const RetryRoute&) {
                    if (control.cancelled() || attempt >= 4) throw Error{Failure::unavailable};
                } catch (const Error& e) {
                    if (control.cancelled() || e.kind != Failure::network || attempt >= 2) throw;
                    if (e.code == 403 || e.code == 410) {
                        if (attempt) throw;
                        base = resolver.url(base);
                    } else control.backoff(attempt ? 450ms : 150ms);
                }
            }
        };
        if (!playback(info, read)) return {{stop.stop_requested() ? Status::cancelled : Status::sdkError}};
        return {info};
    } catch (const Error& e) {
        return {{stop.stop_requested() ? Status::cancelled : Status::sdkError}, e.kind, e.code, false, e.limit, e.apiLimit};
    }
}

Result download(std::string_view link, std::span<const std::byte> password,
                const std::filesystem::path& destination, core::StopToken stop,
                const mega_service::DownloadProgressObserver& progress, mega_service::TransferControl transport,
                std::optional<std::span<const smartproxy::CatalogEntry>> routes,
                mega_service::SmartProxyOptions options,
    const std::function<std::filesystem::path(const std::string&)>& chooseName, Recovery recovery)
{
    const auto url = linkUrl(link);
    if (url.isEmpty()) return {{Status::invalidInput}};
    if (stop.stop_requested()) return {{Status::cancelled}};
    static const auto curl = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (curl != CURLE_OK) return {{Status::sdkError}, Failure::network};
    if (transport.account && (!permittedOrigin(url) || routes || !transport.account->validFor(true)))
        return {{Status::invalidInput}};
    Control control{stop, transport, options.bandwidth};
    control.share.include(false); // Resolving metadata does not consume file slots.
    control.trace = options.trace;
    Result result;
    Checkpoint checkpoint;
    mega_service::detail::ResumeStage resume;
    if (!recovery.id.empty()) resume = [&](const auto& parent) { return checkpoint.open(parent, recovery.id); };
    try {
        Provider provider;
        if (routes) {
            auto prepared = mega_service::detail::prepareAuthorizedRoutes(*routes, stop, options);
            if (stop.stop_requested()) return {{Status::cancelled}};
            if (!prepared.provider) return {{prepared.status}};
            provider = std::move(prepared.provider);
        }
        std::optional<Resolver> resolver;
        auto target = destination;
        // A protected name is available only after the password has been verified.
        if (chooseName) {
            resolver.emplace(control, url, link, password);
            const auto component = chooseName(resolver->metadata().displayName.toStdString());
            if (component.empty() || component != component.filename() || component == "." || component == "..")
                return {{Status::unsafeDestination}};
            target = destination.parent_path() / component;
        }
        result.file = mega_service::detail::publishVerified(target, stop, [&](const std::filesystem::path& staging) -> FileResult {
            if (!resolver) resolver.emplace(control, url, link, password);
            Sink sink(staging / "download", resolver->metadata(), progress, checkpoint, control);
            transfer(control, *resolver, sink, provider, options.crypterWorkers, options.eligible, options.autoSlots);
            return {Status::success, 0, resolver->metadata().size};
        }, resume, transport.temporaryFolder);
    } catch (const Error& failure) {
        if (stop.stop_requested()) result.file.status = Status::cancelled;
        else {
            result.failure = failure.kind;
            result.serviceCode = failure.code;
            result.limit = failure.limit;
            result.apiLimit = failure.apiLimit;
            result.file.status = Status::sdkError;
            if (failure.kind == Failure::unavailable)
                result.file.status = routes && allRoutesCooling(*routes) ? Status::routeCooling : Status::routeUnavailable;
        }
    }
    // A destination can appear between validation and publication. A second
    // click on Retry can also hit the collision before opening the workspace.
    const std::filesystem::path defaultFolder;
    const auto& folder = transport.temporaryFolder ? *transport.temporaryFolder : defaultFolder;
    if (result.file.status == Status::unsafeDestination && !recovery.id.empty()) {
        result.retryLocal = checkpoint.active() || Checkpoint::hasData(destination, recovery.id, folder);
    } else if (checkpoint.active() && result.file.status == Status::sdkError &&
               (result.failure == Failure::write || result.failure == Failure::none)) {
        // Includes a full temporary disk or a failed cross-volume final copy.
        result.failure = Failure::write;
        result.retryLocal = true;
    }
    if (checkpoint.active()) {
        checkpoint.close();
        const bool retry = result.retryLocal || result.failure == Failure::unavailable || result.failure == Failure::network || result.failure == Failure::quota ||
                           result.failure == Failure::passwordRequired || result.failure == Failure::wrongPassword;
        const bool preserve = result.file.status == Status::cancelled && recovery.preserveOnStop &&
                              recovery.preserveOnStop->load(std::memory_order_relaxed);
        if (!preserve && !retry) discardPartial(destination, recovery.id, folder);
    }
    return result;
}
} // namespace mb2::megacrypter
