#include <mega.h>
#ifdef MB2_SDK_CHECKPOINTS
#include <megaapi_impl.h>
#include <mega/upload_resume.h>
#ifdef MEGA_USE_WSUPLOAD
#include <mega/transfer/ws/wsupload_engine.h>
#endif
#include "mega/upload_checkpoint_pump.hpp"
#include "mega/sdk_checkpoint.hpp"
#include "mega/sdk_download_listener.hpp"
#include "mega/sdk_path.hpp"
#include "core/slot_budget.hpp"
#include "mega/megacrypter.hpp"
#include <fstream>
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using namespace mega;
constexpr m_off_t MiB = 1024 * 1024;

// No SDK event loop or remote nodes. Forbid any HTTP request, even on failure.
struct OfflineIO final : CurlHttpIO {
    void post(HttpReq*, const char*, size_t) override { std::abort(); }
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void exercise(MegaClient& client, m_off_t size, int connections, m_off_t ceiling) {
    client.setmaxconnections(GET, connections);
    Transfer transfer(&client, GET);
    transfer.size = size;
    TransferSlot slot(&transfer);
    auto& buffer = slot.transferbuf;
    if (!ceiling) ceiling = slot.maxRequestSize;
    buffer.setIsRaid(&transfer, {"http://127.0.0.1/unused"}, 0, ceiling, false);
    require(slot.createconnectionsonce(), "SDK slot initialization failed");
    require(slot.connections == (size > 131072 ? connections : 1), "Incorrect slot count");

    // Complete all ranges in a batch together to make the scheduling trace deterministic.
    int requests = 0, batches = 0, shortRequests = 0;
    m_off_t largest = 0, cursor = 0, first = 0;
    while (cursor < size) {
        ++batches;
        for (auto i = static_cast<unsigned>(slot.connections); i-- && cursor < size;) {
            bool supplied = false, paused = false;
            const auto [start, end] = buffer.nextNPosForConnection(
                i, ceiling, static_cast<unsigned>(slot.connections), supplied, paused, 0);
            require(!supplied && !paused && start == cursor && start < end && end <= size,
                    "SDK skipped or repeated a byte range");
            require(end == size || end == ChunkedHash::chunkfloor(end), "Unaligned range");
            const auto bytes = end - start;
            require(bytes <= ceiling, "SDK exceeded its memory ceiling");
            if (requests == 0) first = bytes;
            largest = std::max(largest, bytes);
            if (bytes <= MiB) ++shortRequests;
            ++requests;
            cursor = buffer.transferPos(i) = end;
        }
        transfer.setProgresscompleted(cursor);
    }
#ifdef MB2_BOUNDED_RANGES
    if (connections == 6 && ceiling >= 20 * MiB && size >= 64 * MiB) {
        require(requests <= (size >= 845 * MiB ? 44 : 8) && shortRequests <= 1,
                "Regular downloads regressed to small HTTP requests");
    }
    require(largest <= std::min<m_off_t>(32, 120 / connections) * MiB,
            "The range exceeds the per-slot buffer budget");
#endif
    std::cout << "size=" << double(size) / MiB << " slots=" << slot.connections
              << " ceiling=" << ceiling / MiB << " first=" << double(first) / MiB
              << " largest=" << double(largest) / MiB << " requests=" << requests
              << " batches=" << batches << " at_most_1MiB=" << shortRequests << std::endl;
}
#ifdef MB2_SDK_CHECKPOINTS
void checkUploadCheckpoint(MegaClient& client, const std::filesystem::path& directory) {
    namespace service = mb2::mega_service;
    constexpr m_off_t unit = MiB / 8;
    for (bool ws : {false, true}) {
        std::string stored;
        service::UploadCheckpoints vault{
            [&](const auto&) { return stored; },
            [&](const auto&, std::string_view bytes) { stored = bytes; }
        };
        service::UploadCheckpointKey key{0, 77, 6 * unit};
        {
            bool unavailable = true;
            auto delayed = vault;
            delayed.save = [&](const auto&, std::string_view bytes) {
                if (unavailable) throw std::runtime_error("Journal temporarily unavailable");
                stored = bytes;
            };
            service::detail::UploadCheckpointPump pump(delayed, key);
            require(pump.wantsUploadCheckpoint(unit), "First ACK ignored");
            pump.acceptUploadCheckpoint("first");
            require(!pump.wantsUploadCheckpoint(unit) && pump.wantsUploadCheckpoint(3 * unit), "Rapid ACK ignored");
            pump.acceptUploadCheckpoint("latest");
            try { pump.flush(); } catch (const std::runtime_error&) {}
            unavailable = false;
            pump.flush();
            require(stored == "latest", "Upload shutdown discarded the latest confirmed state");
            stored.clear();
        }
        File source;
        const auto retry = directory / "retry.bin";
        {
            std::ofstream out(retry, std::ios::binary);
            out << std::string(unit, '\1') << std::string(2 * unit, '\2') << std::string(3 * unit, '\4');
        }
        const auto retryPath = LocalPath::fromAbsolutePath(service::sdkPath(retry));
        {
            auto input = client.fsaccess->newfileaccess();
            require(input->fopen(retryPath, OPEN_RDONLY, FSLogging::logOnError), "Open staged fixture");
            source.genfingerprint(input.get());
        }
        require(source.isvalid && source.size == key.size, "No local fingerprint");
        source.setLocalname(LocalPath::fromAbsolutePath(service::sdkPath(directory / "first.bin")));
        SymmCipher cipher;
        auto encrypt = [&](chunkmac_map& chunks, m_off_t start, unsigned count) {
            std::vector<mega::byte> data(count, static_cast<mega::byte>(start / unit + 1));
            chunks.ctr_encrypt(start, &cipher, data.data(), count, start, 0x1234, false);
        };
        {
            service::detail::UploadCheckpointPump pump(vault, key);
            Transfer upload(&client, PUT);
            static_cast<FileFingerprint&>(upload) = source;
            --upload.mtime;
            upload.lastaccesstime = m_time();
            upload.localfilename = source.getLocalname();
            upload.ctriv = 0x1234;
            upload.transferkey.fill(42);
            if (ws) {
                upload.ws_fileno = 33;
                upload.ws_session_url = "wss://127.0.0.1/fixture";
            } else upload.tempurls = {"http://127.0.0.1/unused"};
            cipher.setkey(upload.transferkey.data());
            chunkmac_map ack, pending;
            encrypt(ack, 0, unit);
            encrypt(pending, unit, 2 * unit);
            encrypt(ack, 3 * unit, 3 * unit);
            upload.chunkmacs.finishedUploadChunks(ack);
            upload.setProgresscompleted(4 * unit);
            upload.files.push_back(&source);
            offerUploadCheckpoint(&upload, pump);
            upload.files.clear();
            require(stored.empty(), "SDK thread wrote to the journal");
            pump.flush();
            require(!stored.empty(), "Missing SDK upload checkpoint");
        }

        // Re-staging gives identical content a new temporary name and timestamp.
        source.setLocalname(retryPath);
        auto& pending = client.multi_cachedtransfers[PUT];
        {
            service::detail::UploadCheckpointPump pump(vault, key);
            ScopedUploadCheckpoint attach(client, source, &pump);
            require(pending.size() == 1, "Missing transfer in native PUT lookup");
            auto* t = pending.begin()->second;
            require(t->localfilename == source.getLocalname() && t->mtime == source.mtime &&
                    t->transferkey.front() == 42 && t->ctriv == 0x1234, "Wrong staged source or key");
            require(t->progresscompleted == 4 * unit && t->pos == unit &&
                    !t->chunkmacs.finishedAt(unit) && t->chunkmacs.finishedAt(3 * unit),
                    "Resume skipped a hole or forgot a confirmed upload range");
            require(ws ? (t->ws_fileno == 33 && t->ws_session_url == "wss://127.0.0.1/fixture")
                       : t->tempurls.size() == 1, "Missing upload session");
            chunkmac_map gap, all, reference;
            encrypt(gap, unit, 2 * unit);
            t->chunkmacs.finishedUploadChunks(gap);
            encrypt(all, 0, unit);
            encrypt(all, unit, 2 * unit);
            encrypt(all, 3 * unit, 3 * unit);
            reference.finishedUploadChunks(all);
            require(t->chunkmacs.macsmac(&cipher) == reference.macsmac(&cipher),
                    "Resumed upload MAC differs from a continuous upload");
        }
        require(pending.empty(), "Unclaimed SDK checkpoint leaked into another submission");
        // The SDK accepts this offline target without a live account tree.
        // OfflineIO rejects all requests. Never run the network event loop.
        {
            source.targetuser = MegaClient::SUPPORT_USER_HANDLE;
            TransferDbCommitter committer(client.tctable);
            error result = API_OK;
            service::detail::UploadCheckpointPump dispatch(vault, key);
            {
                ScopedUploadCheckpoint attach(client, source, &dispatch);
                require(client.startxfer(PUT, &source, committer, true, false, true, UseLocalVersioningFlag,
                                         &result, 100 + int(ws)), "Native PUT admission failed");
            }
            const bool resumed = pending.empty() && source.transfer && source.transfer->restoredFromCache &&
                source.transfer->pos == unit && source.transfer->progresscompleted == 4 * unit;
            client.stopxfer(&source, &committer);
            require(resumed, "Native SDK restarted confirmed upload chunks");
        }
        ++source.size;
        service::detail::UploadCheckpointPump pump(vault, key);
        ScopedUploadCheckpoint changed(client, source, &pump);
        require(pending.empty(), "Applied checkpoint to changed file");
    }
    std::cout << "SDK PUT checkpoints passed for HTTP and WebSocket including gap and MAC checks\n";
}
#endif

#ifdef MB2_SDK_CHECKPOINTS
void checkRaidReconnect(MegaClient& client) {
    // Use real SDK child pools but never run the network loop. Disconnect
    // must release the unfinished pool without touching a completed range.
    client.setmaxconnections(GET, 2);
    Transfer transfer(&client, GET);
    transfer.size = 80 * MiB;
    TransferSlot slot(&transfer);
    const std::vector<std::string> urls(6, "https://127.0.0.1/unused");
    slot.transferbuf.setIsRaid(&transfer, urls, 0, slot.maxRequestSize, true);
    require(slot.createconnectionsonce() && slot.connections == 2, "CloudRAID slots unavailable");
    auto raid = slot.getcloudRaidPtr();
    auto& pending = slot.reqs[0];
    pending = std::make_shared<HttpReqDL>();
    pending->pos = 5 * MiB;
    pending->size = 5 * MiB;
    slot.reqs[1] = std::make_shared<HttpReqDL>();
    slot.reqs[1]->status = REQ_DONE;
    transfer.setProgresscompleted(5 * MiB);
    transfer.pos = transfer.size;
    client.transferSlotWindow[GET] = [](unsigned maximum, unsigned, long long) { return maximum; };
    for (int attempt = 0; attempt < 2; ++attempt) {
        require(raid && raid->balancedRequest(0, urls, pending->size, pending->pos, pending->size, -1),
                "CloudRAID range setup failed");
        pending->status = REQ_INFLIGHT;
        pending->bufpos = pending->notifiedbufpos = 4096;
        require(slot.dispatchWindow() == std::pair{1u, 1u}, "Completed RAID range kept a slot");
        slot.disconnect();
        require(slot.dispatchWindow() == std::pair{1u, 1u}, "Lost RAID reservation on reconnect");
        require(pending->status == REQ_PREPARED && !pending->bufpos && !pending->notifiedbufpos &&
                !raid->removeRaidReq(0), "CloudRAID reconnect kept a stale child pool");
        require(pending->pos == 5 * MiB && pending->size == 5 * MiB && slot.reqs[1]->status == REQ_DONE &&
                transfer.progresscompleted == 5 * MiB, "CloudRAID reconnect reset a completed range");
    }
    // A single failing storage part can be reconstructed. Do not retry
    // the whole URL set for a timeout, a busy node, or a repeated part.
    auto rejected = [&](uint8_t part, int status) {
        auto child = std::make_shared<HttpReqDL>();
        child->status = REQ_FAILURE;
        child->httpstatus = status;
        dstime delay = 0;
        require(raid->onRequestFailure(child, part, delay), "Missing CloudRAID failure handler");
        return child->status.load();
    };
    require(rejected(0, 403) == REQ_READY && rejected(0, 403) == REQ_READY &&
            rejected(1, 503) == REQ_READY && rejected(2, 0) == REQ_READY &&
            raid->checkTransferFailure().first == API_OK, "Single-part recovery lost its spare");
    require(rejected(3, 404) == REQ_FAILURE && raid->checkTransferFailure().first == API_EAGAIN &&
            transfer.progresscompleted == 5 * MiB, "Rejected CloudRAID URLs did not trigger renewal");
    client.transferSlotWindow[GET] = {};
}
#endif

void checkResume(MegaClient& client) {
    Transfer transfer(&client, GET);
    transfer.size = 64 * MiB;
    TransferBufferManager buffer;
    buffer.setIsRaid(&transfer, {"http://127.0.0.1/unused"}, 0, 40 * MiB, false);
    // Mark the second SDK chunk as cached. Neither of the adjacent requests may include it.
    constexpr m_off_t unit = MiB / 8;
    SymmCipher cipher;
    std::vector<mega::byte> bytes(2 * unit);
    cipher.setkey(bytes.data());
    transfer.chunkmacs.ctr_decrypt(unit, &cipher, bytes.data(), 2 * unit, unit, 0, true);
    bool supplied = false, paused = false;
    const auto first = buffer.nextNPosForConnection(0, 40 * MiB, 6, supplied, paused, 0);
    require(first.first == 0 && first.second == unit, "Range extended over cached chunk");
    buffer.transferPos(0) = first.second;
    const auto next = buffer.nextNPosForConnection(1, 40 * MiB, 6, supplied, paused, 0);
    require(next.first == 3 * unit && next.second > next.first, "Cached chunk requested twice");
}

#ifdef MB2_SDK_CHECKPOINTS
void checkCheckpoint(MegaClient& client, const std::filesystem::path& parent)
{
    namespace fs = std::filesystem;
    namespace service = mb2::mega_service;
    constexpr m_off_t unit = MiB / 8;
    constexpr m_off_t size = 8 * MiB + 13;
    std::vector<mega::byte> plaintext(size + 16, 0);
    for (m_off_t i = 0; i < size; ++i) plaintext[static_cast<size_t>(i)] = static_cast<mega::byte>(i % 251);
    auto encrypted = plaintext;
    std::array<mega::byte, 16> key{};
    key.fill(29);
    constexpr int64_t iv = 878;
    SymmCipher cipher;
    cipher.setkey(key.data());
    chunkmac_map expected;
    for (m_off_t pos = 0; pos < size; ) {
        const auto end = ChunkedHash::chunkceil(pos, size);
        expected.ctr_encrypt(pos, &cipher, encrypted.data() + pos, static_cast<unsigned>(end - pos), pos, iv, true);
        pos = end;
    }
    const auto meta = expected.macsmac(&cipher);
    const std::string id(32, 'f'), nodeKey(32, 'k'), attrs;
    fs::path directory;
    // Each attempt has a new listener, transfer, secret binding and file handle.
    auto attempt = [&](bool changed, auto test) {
        auto resume = service::detail::sdkResume(id, {});
        auto stage = resume.stage(parent);
        require(!stage.empty() && resume.owns(stage), "Could not open private SDK checkpoint");
        require(directory.empty() || stage == directory, "Unstable SDK checkpoint directory");
        directory = stage;
        service::detail::DownloadListener listener({}, &resume);
        MegaTransferPrivate request(MegaTransfer::TYPE_DOWNLOAD, &listener);
        MegaNodePrivate node("test.bin", MegaNode::TYPE_FILE, size, 1, 1, 73, &nodeKey, &attrs,
                             nullptr, nullptr, 0);
        MegaFileGet file(&client, &node, LocalPath::fromAbsolutePath(service::sdkPath(stage / "download")),
                         CollisionResolution::RenameNewWithN);
        Transfer t(&client, GET);
        t.size = size;
        t.ctriv = iv;
        t.metamac = meta;
        t.transferkey = key;
        if (changed) ++t.transferkey.front();
        file.setTransfer(&request);
        file.transfer = &t;
        t.files.push_back(&file);
        file.prepare(*client.fsaccess);
        t.files.clear();
        file.transfer = nullptr;
        require(t.downloadCheckpoint && t.localfilename == LocalPath::fromAbsolutePath(service::sdkPath(stage / "sdk.part")),
                "SDK did not select the listener checkpoint");
        m_off_t done = 0;
        t.chunkmacs.calcprogress(size, t.pos, done);
        t.setProgresscompleted(done);
        TransferBufferManager buffer;
        buffer.setIsRaid(&t, {"http://127.0.0.1/unused"}, t.pos, 40 * MiB, false);
        auto writePiece = [&](unsigned slot, m_off_t first, m_off_t end, bool success = true) {
            const auto length = static_cast<size_t>(end - first);
            auto piece = std::make_unique<RaidBufferManager::FilePiece>(first, length);
            std::copy_n(encrypted.data() + first, length, piece->buf.datastart());
            buffer.submitBuffer(slot, piece.release());
            auto output = buffer.getAsyncOutputBufferPointer(slot);
            output->finalize(true, size, iv, t.transfercipher(), &t.chunkmacs);
            require(std::equal(plaintext.data() + first, plaintext.data() + end, output->buf.datastart()),
                    "SDK fixture did not decrypt the supplied bytes");
            std::fstream f(stage / "sdk.part", std::ios::in | std::ios::out | std::ios::binary);
            f.seekp(first);
            f.write(reinterpret_cast<const char*>(output->buf.datastart()), static_cast<std::streamsize>(length));
            f.close();
            require(bool(f), "Checkpoint data write failed");
            buffer.bufferWriteCompleted(slot, success);
        };
        test(t, buffer, writePiece);
        t.finished = true; // cancellation goes through the actual SDK destructor
    };
    attempt(false, [&](auto& t, auto&, auto writePiece) {
        require(!t.progresscompleted, "Fresh SDK job has cached bytes");
        std::ofstream(directory / "sdk.part", std::ios::binary).close();
        writePiece(2, 6 * unit, size);
        writePiece(0, 0, unit);
        writePiece(1, unit, 3 * unit, false);
    });
    require(fs::is_regular_file(directory / "sdk.part"), "Cancelled SDK job lost its workspace");
    {
        auto resume = service::detail::sdkResume(id, {});
        auto& ledger = *resume.checkpoint;
        require(resume.stage(parent) == directory && ledger.bind(size, key.data(), iv, meta),
                "Cannot reopen sparse download");
        std::vector<mega::byte> output(2 * unit, 0x5a);
        const auto status = ledger.read(unit, output.data(), static_cast<unsigned>(output.size()));
        require(status == DownloadCheckpoint::Read::missing &&
                std::all_of(output.begin(), output.end(), [](auto c) { return c == 0x5a; }),
                "Sparse receipt triggered a read of uncommitted SDK payload");
        ledger.endRead();
    }
    attempt(true, [&](auto& t, auto&, auto) {
        require(!t.progresscompleted, "Different file key reused SDK data");
    });
    attempt(false, [&](auto& t, auto& buffer, auto writePiece) {
        require(t.pos == unit && t.progresscompleted == size - 5 * unit, "Out-of-order SDK recovery lost bytes");
        bool supplied = false, paused = false;
        const auto range = buffer.nextNPosForConnection(0, 40 * MiB, 6, supplied, paused, 0);
        require(range.first == unit && range.second == 6 * unit, "SDK re-requested a verified chunk");
        writePiece(0, unit, 6 * unit);
        require(t.chunkmacs.macsmac(t.transfercipher()) == meta, "Recovered file failed its meta MAC");
    });
    {
        std::fstream corrupt(directory / "sdk.part", std::ios::in | std::ios::out | std::ios::binary);
        corrupt.seekp(unit);
        corrupt.put('!');
    }
    attempt(false, [&](auto& t, auto& buffer, auto writePiece) {
        require(t.pos == unit && t.progresscompleted == size - 2 * unit, "Tampering not isolated to one chunk");
        bool supplied = false, paused = false;
        const auto range = buffer.nextNPosForConnection(0, 40 * MiB, 6, supplied, paused, 0);
        require(range.first == unit && range.second == 3 * unit, "Repair crossed chunk boundary");
        writePiece(0, unit, 3 * unit);
    });
    fs::rename(directory / "sdk.part", directory / "download");
    require(service::detail::canRetrySdkDownload({service::Status::unsafeDestination}, parent / "test.bin", id, {}) &&
            service::detail::canRetrySdkDownload({service::Status::sdkError, MegaError::API_EWRITE},
                                                parent / "test.bin", id, {}) &&
            !service::detail::canRetrySdkDownload({service::Status::sdkError, MegaError::API_EKEY},
                                                 parent / "test.bin", id, {}),
            "Local publication errors must preserve a complete recoverable stage");
    attempt(false, [&](auto& t, auto&, auto) {
        require(t.progresscompleted == size && t.chunkmacs.macsmac(t.transfercipher()) == meta,
                "Final short block or staging rename was not recovered");
    });
    {
        std::ifstream input(directory / "sdk.part", std::ios::binary);
        std::vector<mega::byte> actual(size);
        input.read(reinterpret_cast<char*>(actual.data()), size);
        require(input && std::equal(actual.begin(), actual.end(), plaintext.begin()) && input.peek() == EOF,
                "Reassembled file differs from original plaintext");
    }
    // A successful SDK callback describes the requested data. Even after the
    // SDK rename, the on-disk length must agree before the final name is used.
    const auto destination = fs::canonical(parent) / "test.bin";
    const auto result = service::detail::publishVerified(destination, {}, [&](const fs::path& stage) {
        fs::rename(stage / "sdk.part", stage / "download");
        fs::resize_file(stage / "download", size - 123);
        return service::FileResult{service::Status::success, 0, size};
    }, [&](const fs::path& folder) { return folder / directory.filename(); });
    require(!fs::exists(destination) && result.status == service::Status::sdkError &&
            result.sdkError == MegaError::API_EWRITE &&
            service::detail::canRetrySdkDownload(result, destination, id, {}),
            "A truncated SDK stage was published or lost its retry");
    attempt(false, [&](auto& t, auto& buffer, auto writePiece) {
        const auto boundary = ChunkedHash::chunkfloor(size);
        bool supplied = false, paused = false;
        const auto range = buffer.nextNPosForConnection(0, 40 * MiB, 6, supplied, paused, 0);
        require(t.progresscompleted == boundary && range.first == boundary && range.second == size,
                "SDK retry crossed the last intact chunk boundary");
        writePiece(0, boundary, size);
        require(t.chunkmacs.macsmac(t.transfercipher()) == meta, "SDK repaired tail failed the meta MAC");
    });
    require(fs::file_size(directory / "sdk.part") == size, "SDK retry did not restore the expected size");
    fs::resize_file(directory / "chunks", fs::file_size(directory / "chunks") - 1);
    attempt(false, [&](auto& t, auto&, auto) {
        require(t.progresscompleted == ChunkedHash::chunkfloor(size), "Torn receipt reused a truncated tag");
    });
    require(mb2::megacrypter::discardPartial(parent / "test.bin", id) && !fs::exists(directory),
            "Dismissed job left SDK data behind");
    std::cout << "SDK checkpoint: cancel, gap, changed key, corrupt chunk, meta MAC, rename and cleanup passed\n";
}
#endif

struct TestDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("mb2-sdk-" + std::to_string(std::random_device{}()) + "-" + std::to_string(std::random_device{}()));
    TestDirectory() { require(std::filesystem::create_directory(path), "Cannot isolate SDK cache"); }
    ~TestDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

} // namespace

int main() try {
    TestDirectory directory;
    const auto cache = directory.path.u8string();
    auto db = std::make_unique<DBACCESS_CLASS>(
        LocalPath::fromAbsolutePath(std::string(cache.begin(), cache.end())));
    struct Reporter final : MegaApp {
        dstime delay = -1;
        void transfer_failed(Transfer*, const Error& e, dstime value) override {
            if (e == API_ERATELIMIT) delay = value;
        }
    } app;
    auto io = std::make_unique<OfflineIO>();
    auto client = std::make_unique<MegaClient>(&app, std::make_shared<WAIT_CLASS>(),
        io.get(), db.release(), nullptr, "MB2-local-test", 1);
    for (const int count : {1, 6, 20}) {
        for (auto size : {8, 24, 64, 845}) exercise(*client, size * MiB + 13, count, 0);
    }
    for (auto cap : {2, 4, 8, 16, 40}) exercise(*client, 845 * MiB, 6, cap * MiB);
    exercise(*client, 131072, 6, 0);
    checkResume(*client);
#ifdef MB2_SDK_CHECKPOINTS
    checkRaidReconnect(*client);
    checkUploadCheckpoint(*client, directory.path);
    {
        namespace service = mb2::mega_service;
        Transfer transfer(client.get(), GET);
        TransferSlot slot(&transfer);
        auto req = std::make_shared<HttpReqDL>();
        req->httpstatus = 429;
        req->timeleft = 17;
        dstime backoff = 0;
        slot.processRequestFailure(client.get(), req, backoff, 0);
        require(backoff == 170 && app.delay == 170, "SDK lost the service delay");
        service::LimitNotice limits;
        service::detail::DownloadListener listener({}, nullptr, &limits);
        MegaErrorPrivate connections(API_ETOOMANYCONNECTIONS);
        listener.onTransferTemporaryError(nullptr, nullptr, &connections);
        const auto throttle = limits.take();
        require(throttle.status == 429 && throttle.delay(0) == 2 && throttle.delay(1) == 4,
                "Connection cap must back off without reporting quota");
        service::detail::DownloadListener terminal({}, nullptr, &limits);
        terminal.onTransferFinish(nullptr, nullptr, &connections);
        require(limits.take().status == 429, "Terminal connection cap did not reach the queue");
        MegaErrorPrivate rate(API_ERATELIMIT, static_cast<long long>(app.delay / 10));
        MegaErrorPrivate quota(API_EOVERQUOTA, 121LL);
        listener.onTransferTemporaryError(nullptr, nullptr, &rate);
        require(limits.get().status == 429 && limits.get().seconds == 17, "Rate notice lost");
        listener.onTransferTemporaryError(nullptr, nullptr, &quota);
        listener.onTransferTemporaryError(nullptr, nullptr, &rate);
        require(limits.get().status == 509 && limits.get().seconds == 121, "Quota shortened");
        req->httpstatus = 509;
        req->timeleft = 121;
        const auto result = slot.processRequestFailure(client.get(), req, backoff, 0);
        require(result.first == API_EOVERQUOTA && result.second == 1210, "Invalid quota duration");
    }
    checkCheckpoint(*client, directory.path);
#ifdef MEGA_USE_WSUPLOAD
    {
        // No files or transport. Hold the engine lock while exercising the
        // real SDK pool, so workers cannot start handshakes or race the test.
        ws::UploadEngine::Impl engine(*client);
        std::lock_guard lock(engine.uploadMutex);
        auto& pools = engine.poolMgr.mPools;
        pools.push_back(std::make_unique<ws::WsPool>(
            std::make_pair(std::string("wss://127.0.0.1/unused"), m_off_t{0}), 0, &engine, 6));
        auto& pool = *pools.back();
        const auto now = ws::SteadyTime::ds();
        const auto* last = pool.mActiveThreads.back().get();
        pool.applyDispatchWindow(2, 6, now);
        require(pool.mActiveThreads.size() == 6 && last->parkedSince == now &&
                !pool.mActiveThreads[1]->parkedSince, "WS surplus did not park");
        pool.applyDispatchWindow(6, 6, now + 30);
        require(pool.mActiveThreads.back().get() == last && !last->parkedSince &&
                pool.mExitingThreads.empty(), "WS refill replaced warm workers");
        pool.applyDispatchWindow(2, 4, now + 31);
        require(pool.mActiveThreads.size() == 4 && pool.mExitingThreads.size() == 2 &&
                pool.mExitingThreads.back()->drainBeforeExit, "WS capacity not returned");
        pool.applyDispatchWindow(2, 4, now + 81);
        require(pool.mActiveThreads.size() == 2 && pool.mExitingThreads.size() == 4,
                "WS idle workers retained beyond the reuse interval");
    }
#endif
    {
        auto budget = std::make_shared<mb2::core::SlotBudget>(40);
        mb2::core::SlotClaim first(budget), second(budget);
        static_assert(mb2::core::SlotBudget::maximum == MegaClient::MAX_NUM_CONNECTIONS);
        client->setmaxconnections(GET, mb2::core::SlotBudget::maximum);
        Transfer transfer(client.get(), GET);
        transfer.size = 512 * MiB;
        TransferSlot slot(&transfer);
        slot.transferbuf.setIsRaid(&transfer, {"http://127.0.0.1/unused"}, 0, 40 * MiB, false);
        require(slot.createconnectionsonce() && slot.dispatchWindow().first == 100, "SDK baseline");
        client->transferSlotWindow[GET] = [&](unsigned maximum, unsigned occupied, long long) {
            return static_cast<unsigned>(first.update(static_cast<int>(maximum), static_cast<int>(occupied)));
        };
        require(slot.dispatchWindow().first == 40, "SDK did not enforce global cap");
        slot.reqs[39] = std::make_shared<HttpReqDL>();
        slot.reqs[39]->status = REQ_PREPARED;
        // An outstanding request in lane 39 occupies one slot, not forty.
        // Leave it in flight and issue at most 19 more in the low lanes.
        require(second.update(40, 0) == 0 && slot.dispatchWindow() == std::pair{19u, 1u} &&
                second.update(40, 0) == 20, "SDK withheld idle slots below an occupied high lane");
        transfer.pos = transfer.size;
        require(slot.dispatchWindow() == std::pair{0u, 1u} && second.update(40, 0) == 39,
                "SDK failed to lend unused slots during the last range");
        transfer.pos = 0;
        slot.reqs[39]->status = REQ_READY;
        require(second.update(40, 0) == 39 && slot.dispatchWindow().first == 1 &&
                second.update(40, 0) == 20, "SDK exceeded the budget on retry");
        require(slot.dispatchWindow() == std::pair{20u, 0u} && second.update(40, 0) == 20,
                "SDK did not release a completed range");
        budget->setLimit(1);
        require(slot.dispatchWindow().first == 0 && second.update(40, 0) == 0 &&
                slot.dispatchWindow().first == 1, "SDK failed to recover from budget wait");
        auto uploads = std::make_shared<mb2::core::SlotBudget>(7);
        mb2::core::SlotClaim upload(uploads);
        client->setmaxconnections(PUT, 12);
        Transfer sending(client.get(), PUT);
        sending.size = 128 * MiB;
        TransferSlot writer(&sending);
        writer.transferbuf.setIsRaid(&sending, {"http://127.0.0.1/unused"}, 0, 40 * MiB, false);
        require(writer.createconnectionsonce() && writer.dispatchWindow().first == 12, "Upload capacity");
        client->transferSlotWindow[PUT] = [&](unsigned maximum, unsigned occupied, long long) {
            return static_cast<unsigned>(upload.update(static_cast<int>(maximum), static_cast<int>(occupied)));
        };
        require(writer.dispatchWindow().first == 7 && slot.dispatchWindow().first == 1, "Directions shared a budget");
        uploads->setLimit(3);
        require(writer.dispatchWindow().first == 3 && slot.dispatchWindow().first == 1, "Upload limit not applied");
        writer.reqs[6] = std::make_shared<HttpReqUL>();
        writer.reqs[6]->status = REQ_PREPARED;
        require(writer.dispatchWindow() == std::pair{2u, 1u}, "Reissued a pending PUT reservation");
        sending.pos = sending.size;
        mb2::core::SlotClaim otherUpload(uploads);
        require(writer.dispatchWindow() == std::pair{0u, 1u} && otherUpload.update(3, 0) == 2,
                "PUT did not release idle capacity during the last range");
        client->transferSlotWindow[PUT] = {};
        client->transferSlotWindow[GET] = {};
    }
    {
        // Exhaust the active lane masks for a six-slot transfer. A shrinking
        // grant can drain occupied lanes but must never reissue excess work.
        client->setmaxconnections(GET, 6);
        Transfer transfer(client.get(), GET);
        transfer.size = 128 * MiB;
        TransferSlot slot(&transfer);
        slot.transferbuf.setIsRaid(&transfer, {"http://127.0.0.1/unused"}, 0, 40 * MiB, false);
        require(slot.createconnectionsonce() && slot.connections == 6, "Six lanes unavailable");
        unsigned grant = 0;
        client->transferSlotWindow[GET] = [&](unsigned maximum, unsigned, long long) {
            return std::min(maximum, grant);
        };
        for (unsigned mask = 0; mask < 64; ++mask) {
            unsigned active = 0;
            for (unsigned i = 0; i < 6; ++i) {
                slot.reqs[i] = std::make_shared<HttpReqDL>();
                const bool occupied = (mask & (1u << i)) != 0;
                slot.reqs[i]->status = occupied ? REQ_PREPARED : REQ_READY;
                if (occupied) ++active;
            }
            for (grant = 0; grant <= 6; ++grant) {
                const auto [prefix, busy] = slot.dispatchWindow();
                require(busy == active && prefix <= grant, "Invalid busy count or dispatch window");
                unsigned extra = 0, outside = 0;
                for (unsigned i = 0; i < 6; ++i) {
                    if (i < prefix && slot.reqs[i]->status == REQ_READY) ++extra;
                    if (i >= prefix && slot.reqs[i]->status != REQ_READY) ++outside;
                }
                require(active + extra == std::max(active, grant) &&
                        (!prefix || prefix + outside == grant),
                        "Dispatch overbooked the pool or left idle slots");
            }
        }
        client->transferSlotWindow[GET] = {};
        std::cout << "SDK slot reuse: all 448 occupancy and grant combinations passed\n";
    }
#endif
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
