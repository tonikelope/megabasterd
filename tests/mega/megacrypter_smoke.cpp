#include "mega/megacrypter.hpp"
#include "mega/mc_checkpoint.hpp"
#include "core/recovery_permissions.hpp"
#include "mega/sdk_playback.hpp"
#include "mega/private_download.hpp"
#include "mega/download_transport.hpp"

#include "smartproxy/proxy_catalog.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QUuid>
#include <QDir>
#include <QTemporaryDir>
#include <iostream>
#include <cstdlib>
#include <thread>
#include <future>

#ifdef MB2_SDK_ROUTE_PROVIDER
#include "platform/credential_store_backend.hpp"
#include <map>
#include <utility>

// Use the normal list importer, catalog, credential codec and SDK route
// provider. The fixture never opens the user's credential store.
namespace mb2::platform::detail {
static std::map<std::string, Secret> testVault;

CredentialRead readNativeCredential(const std::string& key)
{
    const auto& vault = std::as_const(testVault);
    const auto item = vault.find(key);
    if (item == vault.end()) return {CredentialStatus::notFound};
    return copyNativeCredential(item->second.bytes());
}

CredentialStatus writeNativeCredential(const std::string& key, std::span<const std::byte> bytes)
{
    testVault.insert_or_assign(key, Secret{bytes});
    return CredentialStatus::success;
}

CredentialStatus eraseNativeCredential(const std::string& key)
{
    return testVault.erase(key) ? CredentialStatus::success : CredentialStatus::notFound;
}
} // namespace mb2::platform::detail
#endif

static bool checkRecoveryPermissions()
{
#ifndef _WIN32
    using namespace mb2::megacrypter;
    namespace fs = std::filesystem;
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const auto parent = fs::canonical(fs::path(directory.path().toStdU16String()));
    const auto destination = parent / "output";
#ifdef __linux__
    const auto oldCache = qgetenv("XDG_CACHE_HOME");
    const auto cache = parent / "megabasterd2";
    if (!qputenv("XDG_CACHE_HOME", directory.path().toUtf8()) || !fs::create_directory(cache)) return false;
    {
        const std::string id(32, 'c');
        Checkpoint cached;
        const auto folder = cached.open(cache, id);
        if (folder.empty()) return false;
        cached.close();
        Checkpoint competing;
        if (::chmod(folder.c_str(), 0770) || discardPartial(destination, id) ||
            !competing.open(parent, id).empty() || !fs::exists(folder / "chunks")) return false;
        if (::chmod(folder.c_str(), 0700) || !discardPartial(destination, id) || fs::exists(folder)) return false;
    }
    for (bool sdk : {false, true}) {
        const std::string id(32, sdk ? 'd' : 'e');
        Checkpoint cached;
        const auto old = cached.open(cache, id, sdk);
        if (old.empty() || !cached.record(0, QByteArray(32, 'z'))) return false;
        cached.close();
        const auto name = sdk ? "sdk.part" : "download";
        QFile data(old / name);
        if (!data.open(QIODevice::NewOnly | QIODevice::WriteOnly) || data.write("partial") != 7) return false;
        data.close();
        Checkpoint next;
        const auto moved = next.open(parent, id, sdk);
        if (moved.parent_path() != parent || fs::exists(old) || fs::file_size(moved / name) != 7 ||
            next.receipt(0) != QByteArrayView(QByteArray(32, 'z'))) return false;
        next.close();
        if (!discardPartial(destination, id) || fs::exists(moved)) return false;
    }
    if (oldCache.isNull()) qunsetenv("XDG_CACHE_HOME");
    else qputenv("XDG_CACHE_HOME", oldCache);
#endif
    for (bool sdk : {false, true}) {
        const std::string id(32, sdk ? 'a' : 'b');
        Checkpoint ledger;
        const auto folder = ledger.open(parent, id, sdk);
        if (folder.empty()) return false;
        ledger.close();
        QFile data(folder / (sdk ? "sdk.part" : "download"));
        if (!data.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
        data.close();
        if (::chmod(folder.c_str(), 0770) || !ledger.open(parent, id, sdk).empty() ||
            Checkpoint::hasData(destination, id, {}) || discardPartial(destination, id, {})) return false;
        mb2::core::trustRecoveryGroup = true;
        if (ledger.open(parent, id, sdk) != folder || !Checkpoint::hasData(destination, id, {})) return false;
        ledger.close();
        if (::chmod(folder.c_str(), 0771) || !ledger.open(parent, id, sdk).empty() ||
            discardPartial(destination, id, {})) return false;
        if (::chmod(folder.c_str(), 0770) || !discardPartial(destination, id, {}) || fs::exists(folder)) return false;
        mb2::core::trustRecoveryGroup = false;
    }
#endif
    return true;
}

static bool checkSparseLedger()
{
    if (!checkRecoveryPermissions()) return false;
    QTemporaryDir directory;
    mb2::megacrypter::Checkpoint ledger;
    if (!directory.isValid() || ledger.open(directory.path().toStdU16String(), std::string(32, 'f')).empty())
        return false;
    // The logical payload spans several receipt windows. Only create the journal.
    constexpr qint64 unit = 128 * 1024;
    constexpr auto offset = [](qint64 i) {
        return (i < 7 ? i * (i + 1) / 2 : 28 + (i - 7) * 8) * unit;
    };
    const QByteArray first(32, 'a'), later(32, 'b');
    if (!ledger.record(offset(0), first) || !ledger.record(offset(257), later)) return false;
    for (int i = 0; i <= 257; ++i) {
        const auto receipt = ledger.receipt(offset(i));
        if (!receipt || (i == 0 ? *receipt != first : i == 257 ? *receipt != later : !receipt->empty()))
            return false;
    }
    if (ledger.receipt(offset(258))) return false;
    const auto gap = ledger.receipt(offset(127));
    if (!gap || !gap->empty() || !ledger.record(offset(127), later)) return false;
    const auto filled = ledger.receipt(offset(127));
    return filled && *filled == later;
}

// Pass a mounted filesystem as the optional second argument to exercise
// real cross-volume staging, retry and cleanup without contacting MEGA.
static bool checkVolume(const QString& root)
{
    using namespace mb2;
    using namespace mb2::mega_service;
    namespace fs = std::filesystem;
    QTemporaryDir external(root + "/mb2-volume-XXXXXX");
    QTemporaryDir local;
    if (!external.isValid() || !local.isValid()) return false;
    const auto disk = fs::canonical(fs::path(external.path().toStdU16String()));
    const auto home = fs::canonical(fs::path(local.path().toStdU16String()));
    for (const auto& dest : {disk, home}) {
        for (const auto& temp : {disk, home, fs::path{}}) {
            const auto target = dest / "result.bin";
            megacrypter::Checkpoint ledger;
            const auto job = QUuid::createUuid().toString(QUuid::Id128).toStdString();
            const auto expected = temp.empty() ? dest : temp;
            const auto resume = [&](const fs::path& parent) {
                if (parent != expected) return fs::path{};
                return ledger.open(parent, job);
            };
            const auto run = [&](bool retry) {
                auto result = mega_service::detail::publishVerified(target, {}, [&](const fs::path& stage) -> FileResult {
                    if (stage.parent_path() != expected || !fs::exists(stage / "chunks")) return {Status::sdkError};
                    QFile part(stage / "download");
                    if (retry) {
                        if (!part.open(QIODevice::ReadOnly) || part.readAll() != "verified") return {Status::sdkError};
                        return {Status::success, 0, 8};
                    }
                    if (!part.open(QIODevice::WriteOnly | QIODevice::NewOnly) || part.write("verified") != 8)
                        return {Status::sdkError};
                    return {Status::cancelled};
                }, resume, &temp);
                ledger.close();
                return result.status;
            };
            if (run(false) != Status::cancelled || fs::exists(target) ||
                !megacrypter::Checkpoint::hasData(target, job, temp) || run(true) != Status::success ||
                !megacrypter::discardPartial(target, job, temp)) return false;
            QFile file(target);
            if (!file.open(QIODevice::ReadOnly) || file.readAll() != "verified" || !file.remove()) return false;
        }
    }
    // A non-resumable transfer must obey the same location rule. On a
    // small external test image this file fits once, but not twice.
    const auto direct = disk / "direct";
    const auto bytes = qEnvironmentVariableIsSet("MB2_TEST_LARGE_VOLUME") ? 64 * 1024 * 1024 : 4096;
    auto write = [&](const fs::path& stage) -> FileResult {
        if (stage.parent_path() != disk) return {Status::invalidInput};
        QFile file(stage / "download");
        if (!file.open(QIODevice::NewOnly | QIODevice::WriteOnly) || !file.resize(bytes)) return {Status::sdkError};
        return {Status::success, 0, bytes};
    };
    if (mega_service::detail::publishVerified(direct, {}, write).status != Status::success ||
        fs::file_size(direct) != static_cast<std::uintmax_t>(bytes) || !fs::remove(direct)) return false;
    // Keep both directories alive so the filesystem cannot reuse an inode.
    const auto current = disk / "current";
    if (!fs::create_directory(current)) return false;
    const auto swap = [&](const fs::path& stage) -> FileResult {
        QFile part(stage / "download");
        if (!part.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return {Status::sdkError};
        fs::rename(current, disk / "previous");
        fs::create_directory(current);
        return {Status::success};
    };
    if (mega_service::detail::publishVerified(current / "wrong.bin", {}, swap, {}, &home).status !=
        Status::unsafeDestination || !fs::remove(current) || !fs::remove(disk / "previous")) return false;
    return fs::is_empty(disk) && fs::is_empty(home);
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc == 3 && std::string_view(argv[1]) == "--volume") return checkVolume(app.arguments().at(2)) ? 0 : 1;
    if (argc < 2 || argc != (std::string_view(argv[1]) == "--checkpoint" ? 6 : 33)) return 2;
    using namespace mb2;
    using namespace megacrypter;
    using mega_service::Status;
    if (std::string_view(argv[1]) != "--checkpoint" && !checkVolume(QDir::tempPath())) return 94;
    if (std::string_view(argv[1]) != "--checkpoint" && !checkSparseLedger()) {
        std::cerr << "Sparse download checkpoint window failed\n";
        return 1;
    }
    if (std::string_view(argv[1]) == "--checkpoint") {
        const auto link = std::string(argv[2]) + "/!" + argv[4] + "abcdefghijklmnop!abcd1234";
        const auto target = std::filesystem::path{QString::fromLocal8Bit(argv[3]).toStdU16String()} / "file.bin";
        const auto mode = std::string_view(argv[5]);
        const auto alternate = std::string_view(argv[4]) == "alternate";
        const auto root = alternate ? target.parent_path().parent_path() / "scratch" : std::filesystem::path{};
        const mega_service::TransferControl control{nullptr, nullptr, &root};
        constexpr auto job = "fbbae40707fb432b90fcf98bb6a68c58";
        if (mode == "clean") {
            discardPartial(target, job, root);
            return 0;
        }
        core::StopSource halt;
        std::atomic_bool preserve{mode != "cancel"};
        mega_service::SmartProxyOptions options;
        options.crypterWorkers = mode == "clip-end" ? 6 : mode == "gap" ? 2 : 1;
        bool clipped = false;
        std::filesystem::path partial;
        if (mode == "clip-end" || mode == "clip-middle") {
            Checkpoint fixture;
            const auto directory = fixture.open(target.parent_path(), job);
            if (directory.empty() || std::filesystem::exists(directory / "download")) return 120;
            partial = directory / "download";
        }
        std::atomic_bool claimed{false};
        options.trace.sink = [&](mega_service::DownloadEvent event) {
            if (event.phase == mega_service::DownloadEvent::Phase::concurrency && event.count > 0) claimed = true;
        };
        std::int64_t last = 0, restored = 0;
        const auto result = download(link, {}, target, halt.get_token(), [&](const auto& progress) {
            if (progress.transferredBytes < last || progress.transferredBytes > progress.totalBytes)
                std::_Exit(71);
            last = progress.transferredBytes;
            if (!progress.bytesPerSecond) restored = last;
            if (!clipped && ((mode == "clip-end" && last == progress.totalBytes) ||
                             (mode == "clip-middle" && last == 786432))) {
                // Simulate a change to the workspace after a chunk was acknowledged.
                QFile part(partial);
                if (!part.open(QIODevice::ReadWrite | QIODevice::ExistingOnly) ||
                    !part.resize(last - 123)) std::_Exit(119);
                clipped = true;
            }
            if (mode == "race" && last == progress.totalBytes) {
                QFile other(target);
                if (!other.open(QIODevice::NewOnly | QIODevice::WriteOnly) || other.write("keep") != 4) std::_Exit(84);
            }
            if (mode == "gap" && last == progress.totalBytes - 4718592) std::_Exit(73);
            if (mode == "complete-cut" && last == progress.totalBytes) std::_Exit(73);
            if (last == 786432) {
                if (mode == "crash") std::_Exit(73); // Deliberately bypass QFile and checkpoint destructors.
                if (mode == "shutdown" || mode == "cancel") halt.request_stop();
            }
        }, control, {}, options, {}, {job, &preserve});
        if (mode == "restore" && std::string_view(argv[4]) == "finished" && claimed) return 118;
        std::cout << restored << std::endl;
        if (mode == "cancel" || mode == "shutdown") return result.file.status == Status::cancelled ? 0 : 74;
        if (mode == "offline") return result.file.status == Status::temporaryUnavailable ? 0 : 78;
        if (mode == "clip-end" || mode == "clip-middle")
            return clipped && result.file.status != Status::success && result.failure == Failure::write &&
                    result.retryLocal && !std::filesystem::exists(target) ? 0 : 121;
        if (mode == "race") return last > 0 && result.retryLocal && result.file.status != Status::success ? 0 : 85;
        if (mode == "unsafe" && std::string_view(argv[4]) == "collision" && !result.retryLocal) return 86;
        if (mode == "unsafe") return result.file.status == Status::unsafeDestination ? 0 : 75;
        if (mode == "badmac") return result.failure == Failure::integrity ? 0 : 76;
        return result.file.status == Status::success && last == result.file.bytes ? 0 : 77;
    }
    {
        mega_service::detail::PlaybackListener listener;
        std::array<std::byte, 3> buffer{};
        char block[] = "abc";
        core::StopSource halt;
        bool first = false;
        if (listener.receive(buffer, halt.get_token(), [&] {
                first = listener.onTransferData(nullptr, nullptr, block, 2);
                halt.request_stop();
            }) || !first || listener.onTransferData(nullptr, nullptr, block, 1) ||
            buffer[2] != std::byte{} || mega_service::validPlaybackRead(INT64_MAX, INT64_MAX - 2, 3) ||
            mega_service::validPlaybackRead(100, -1, 1) || mega_service::validPlaybackRead(100, 10, 0))
            return 89;
    }
    const auto url = std::string(argv[1]);
    QTemporaryDir tmp;
    if (!tmp.isValid() || accepts("https://example.test/ordinary") || accepts("https://mega.nz/!1234567890123456!0123abcd")
        || !accepts("https://example.test/!abcdefghijklmnopqrst/uvwxyz!0123abcd")) return 3;
    const auto metadata = inspect(url + "/!plainabcdefghijklmnop!abcd1234", {});
    if (metadata.file.status != Status::success || metadata.file.displayName != "file.bin" ||
        inspect(url + "/!protectedabcdefghijklmnop!abcd1234", {}).failure != Failure::passwordRequired) return 8;
    const auto path = std::filesystem::path{tmp.filePath("file.bin").toStdU16String()};
    {
        // Non-resumable SDK downloads use this same stage and publication path.
        namespace fs = std::filesystem;
        const auto scratch = fs::canonical(path.parent_path()) / u8"scratch-ñ";
        int calls = 0;
        const auto stage = [&](const fs::path& folder) -> mega_service::FileResult {
            ++calls;
            if (folder.parent_path() != scratch || fs::exists(path)) return {Status::invalidInput};
            QFile file(folder / "download");
            if (!file.open(QIODevice::NewOnly | QIODevice::WriteOnly) || file.write("ok") != 2)
                return {Status::sdkError};
            return {Status::success, 0, 2};
        };
        const auto publish = [&] {
            return mega_service::detail::publishVerified(path, {}, stage, {}, &scratch).status;
        };
        if (publish() != Status::temporaryUnavailable || calls || !fs::create_directory(scratch) ||
            publish() != Status::success || calls != 1 || publish() != Status::unsafeDestination ||
            calls != 1 || !fs::is_empty(scratch) || !fs::remove(scratch) || !fs::remove(path)) return 83;
#if !defined(_WIN32) && !defined(__APPLE__)
        // Force the fallback even on ext4 with native RENAME_NOREPLACE.
        const std::string id(32, '9');
        Checkpoint ledger;
        const auto stageFolder = ledger.open(fs::canonical(path.parent_path()), id);
        if (stageFolder.empty()) return 90;
        ledger.close();
        const auto verified = stageFolder / "download";
        QFile temporary(verified), existing(path);
        if (!temporary.open(QIODevice::NewOnly | QIODevice::WriteOnly) || temporary.write("new") != 3 ||
            !existing.open(QIODevice::NewOnly | QIODevice::WriteOnly) || existing.write("old") != 3) return 91;
        temporary.close();
        existing.close();
        if (mega_service::detail::publishByLink(verified, path) != std::errc::file_exists ||
            !existing.open(QIODevice::ReadOnly) || existing.readAll() != "old" || !existing.remove() ||
            mega_service::detail::publishByLink(verified, path)) return 92;
        if (fs::exists(verified) || fs::hard_link_count(path) != 1 ||
            !discardPartial(path, id) || fs::exists(stageFolder) || !existing.open(QIODevice::ReadOnly) ||
            existing.readAll() != "new" || !existing.remove()) {
            std::cerr << "Exclusive link publication left a hidden download or damaged the result\n";
            return 93;
        }
#endif
        // Exercise the same copy path used on EXDEV even on a single-volume builder.
        const auto source = path.parent_path() / "verified";
        QFile sample(source);
        const QByteArray payload(2 * 1024 * 1024 + 7, 'x');
        if (!sample.open(QIODevice::NewOnly | QIODevice::WriteOnly) || sample.write(payload) != payload.size()) return 79;
        sample.close();
        const auto copy = [&](qint64 size, core::StopToken stop = {}) {
            return mega_service::detail::copyAndPublish(source, path, stop, {Status::success, 0, size}).status;
        };
        core::StopSource halt;
        halt.request_stop();
        if (copy(payload.size(), halt.get_token()) != Status::cancelled ||
            copy(payload.size() + 1) != Status::sdkError || copy(payload.size() - 1) != Status::sdkError ||
            std::filesystem::exists(path) || copy(payload.size()) != Status::success) return 80;
        if (!sample.open(QIODevice::WriteOnly | QIODevice::Truncate) || sample.write("new") != 3) return 81;
        sample.close();
        QFile published(path);
        if (copy(3) == Status::success || !published.open(QIODevice::ReadOnly) || published.readAll() != payload ||
            !published.remove() || !sample.remove()) return 82;
        std::cout << "Verified bounded copy, cancellation, short and long sources, no replacement" << std::endl;
    }
    mega_service::PublicLinkGrant account;
    mega_service::TransferControl bound;
    bound.account = &account;
    if (download(url + "/!plainabcdefghijklmnop!abcd1234", {}, path, {}, {}, bound).file.status !=
        Status::invalidInput) return 85;
    const auto invoke = [&](const std::string& kind, std::string_view password = {}, bool cancel = false) {
        core::StopSource stop;
        return download(url + "/!" + kind + "abcdefghijklmnop!abcd1234",
                        std::as_bytes(std::span(password)), path, stop.get_token(), [&](const auto& progress) {
                            if (cancel && progress.transferredBytes) stop.request_stop();
                        });
    };
    constexpr std::string_view correct = "test-\xc3\xb1-key";
    {
        QFile plain(QString::fromLocal8Bit(argv[2]));
        if (!plain.open(QIODevice::ReadOnly)) return 87;
        const auto link = url + "/!protectedabcdefghijklmnop!abcd1234";
        const auto verify = [&](const mega_service::FileResult& info, const mega_service::PlaybackRead& read) {
            if (info.bytes != plain.size() || info.displayName != "file.bin") return false;
            for (const auto& [offset, length] : std::array<std::pair<qint64, int>, 6>{{
                    {0, 1}, {49, 65539}, {info.bytes - 87, 87}, {1000001, 1048576}, {17, 16}, {6192, 1}}}) {
                QByteArray block(length, char{});
                if (!read(offset, std::as_writable_bytes(std::span(block.data(), length))) ||
                    !plain.seek(offset) || block != plain.read(length)) return false;
            }
            return true;
        };
        if (play(link, {}, {}, verify).failure != Failure::passwordRequired ||
            play(link, std::as_bytes(std::span(correct)), {}, verify).file.status != Status::success)
            return 88;
        std::cout << "Verified six protected playback seeks including unaligned AES blocks and EOF\n";
    }
    for (const auto& test : {"plain", "protected", "renew", "empty"}) {
        const auto result = invoke(test, correct);
        if (result.file.status != Status::success) {
            std::cerr << test << " failed " << static_cast<int>(result.failure) << "/" << result.serviceCode << '\n';
            return 4;
        }
        QFile actual{tmp.filePath("file.bin")}, original{QString::fromLocal8Bit(argv[2])};
        if (!actual.open(QIODevice::ReadOnly) || !original.open(QIODevice::ReadOnly)
            || actual.readAll() != (std::string_view(test) == "empty" ? QByteArray{} : original.readAll())) return 5;
        actual.close();
        if (invoke(test, correct).file.status != Status::unsafeDestination || !actual.remove()) return 6;
    }
    mega_service::SmartProxyOptions opts;
    {
        auto pool = std::make_shared<core::BandwidthPool>();
        pool->slotBudget->setLimit(4);
        std::atomic_bool reduced = false;
        const auto concurrent = [&](const std::string& kind, int wanted) {
            mega_service::SmartProxyOptions options;
            options.crypterWorkers = wanted;
            options.bandwidth = pool;
            int first = -1;
            options.trace.sink = [&](mega_service::DownloadEvent event) {
                if (event.phase == mega_service::DownloadEvent::Phase::concurrency && first == -1)
                    first = event.count;
            };
            const auto target = path.parent_path() / kind;
            const auto result = download(url + "/!" + kind + "abcdefghijklmnop!abcd1234", {}, target, {},
                [&](const auto& progress) {
                    if (progress.transferredBytes > 0 && !reduced.exchange(true)) pool->slotBudget->setLimit(2);
                }, nullptr, {}, options);
            if (result.file.status != Status::success || first != 2) return false;
            QFile copy(QString::fromStdU16String(target.u16string())), original(QString::fromLocal8Bit(argv[2]));
            if (!copy.open(QIODevice::ReadOnly) || !original.open(QIODevice::ReadOnly)) return false;
            const auto expected = original.readAll();
            for (int i = 0; i < 5; ++i) if (copy.read(expected.size()) != expected) return false;
            return copy.atEnd() && copy.remove();
        };
        auto first = std::async(std::launch::async, concurrent, "shareda", 2);
        const auto second = concurrent("sharedb", 6);
        if (!first.get() || !second || !reduced || pool->active) return 105;
        core::SlotClaim later(pool->slotBudget);
        if (later.update(6, 0) != 2) return 106;
        std::cout << "Verified two files sharing four slots, live reduction to two and identical output\n";
    }
    {
        auto pool = std::make_shared<core::BandwidthPool>();
        pool->slotBudget->setLimit(1);
        mega_service::SmartProxyOptions options;
        options.crypterWorkers = 1;
        options.bandwidth = pool;
        // A second file may wait for a slot. Only the file doing work should
        // divide the bandwidth cap while its peer waits for the first grant.
        {
            core::SlotClaim first(pool->slotBudget);
            core::BandwidthShare sending(pool);
            if (first.update(1, 0) != 1) return 114;
            pool->bytesPerSecond = 1048576;
            std::int64_t whileWaiting = -1;
            int onceGranted = -1;
            options.trace.sink = [&](mega_service::DownloadEvent event) {
                if (event.phase != mega_service::DownloadEvent::Phase::concurrency) return;
                if (!event.count) {
                    whileWaiting = sending.rate();
                    (void)first.update(0, 0);
                    pool->bytesPerSecond = 0;
                } else {
                    onceGranted = pool->active.load();
                }
            };
            const auto next = download(url + "/!slotwaitabcdefghijklmnop!abcd1234", {}, path, {},
                                       {}, nullptr, {}, options);
            if (next.file.status != Status::success || !std::filesystem::remove(path)) return 115;
            if (whileWaiting != 1048576 || onceGranted != 2 || pool->active != 1) {
                std::cerr << "Slot wait left " << whileWaiting << " of 1048576 B/s for the active peer\n";
                return 116;
            }
            std::cout << "Slot wait preserved the active peer's entire cap until dispatch\n";
        }
        std::atomic_bool pause{false}, reached{false}, drained{false};
        options.trace.sink = [&](mega_service::DownloadEvent event) {
            if (event.phase == mega_service::DownloadEvent::Phase::concurrency && !event.count && pause)
                drained = true;
        };
        auto active = std::async(std::launch::async, [&] {
            return download(url + "/!pausedabcdefghijklmnop!abcd1234", {}, path, {},
                [&](const auto& progress) {
                    if (progress.transferredBytes && !reached.exchange(true)) pause = true;
                }, {&pause}, {}, options);
        });
        for (int i = 0; i < 250 && !drained; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        bool granted = false;
        {
            core::SlotClaim other(pool->slotBudget);
            granted = other.update(6, 0) == 1;
        }
        pause = false;
        if (active.get().file.status != Status::success || !drained || !granted || pool->active) return 112;
        QFile copy(QString::fromStdU16String(path.u16string())), original(QString::fromLocal8Bit(argv[2]));
        if (!copy.open(QIODevice::ReadOnly) || !original.open(QIODevice::ReadOnly) ||
            copy.readAll() != original.readAll() || !copy.remove()) return 113;
        std::cout << "Paused stream released its only slot and resumed with identical bytes.\\n";
    }
    for (const auto& test : {"single", "interrupted", "parallel", "large"}) {
        const auto large = std::string_view(test) == "large";
        const bool parallel = std::string_view(test) == "parallel";
        opts.crypterWorkers = large ? 2 : parallel ? 6 : 1;
        std::atomic_int replies{0};
        int lent = 0;
        if (parallel) {
            // The fixture waits for all six requests before replying. Stall one
            // just before it commits its last chunk while the other five drain.
            opts.bandwidth = std::make_shared<core::BandwidthPool>();
            opts.bandwidth->slotBudget->setLimit(6);
            opts.trace.sink = [&](mega_service::DownloadEvent event) {
                if (event.phase != mega_service::DownloadEvent::Phase::data || replies.fetch_add(1)) return;
                core::SlotClaim peer(opts.bandwidth->slotBudget);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                do {
                    lent = peer.update(6, 0);
                    if (lent >= 5) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                } while (std::chrono::steady_clock::now() < deadline);
            };
        }
        const auto caller = std::this_thread::get_id();
        std::int64_t previous = -1;
        bool valid = true;
        const auto streamed = download(url + "/!" + test + "abcdefghijklmnop!abcd1234", {}, path, {},
            [&](const auto& update) {
                if (opts.crypterWorkers == 1 && std::this_thread::get_id() != caller) valid = false;
                if (update.transferredBytes <= previous || update.transferredBytes > update.totalBytes ||
                    update.transferredBytes - previous > 1024 * 1024) valid = false;
                previous = update.transferredBytes;
            }, nullptr, {}, opts);
        if (parallel) {
            opts.trace.sink = {};
            opts.bandwidth.reset();
            if (replies != 6 || lent != 5) {
                std::cerr << "Peer received " << lent << " of five idle slots during the last range\n";
                return 117;
            }
            std::cout << "Last range retained one slot and released the other five to a peer\n";
        }
        if (!valid || streamed.file.status != Status::success || previous != streamed.file.bytes) return 14;
        QFile actual{tmp.filePath("file.bin")}, original{QString::fromLocal8Bit(argv[2])};
        if (!actual.open(QIODevice::ReadOnly) || !original.open(QIODevice::ReadOnly)) return 15;
        const auto referenceBytes = original.readAll();
        for (int i = 0; i < (large ? 5 : 1); ++i) {
            if (actual.read(referenceBytes.size()) != referenceBytes) return 15;
        }
        if (!actual.atEnd()) return 15;
        actual.close();
        if (!actual.remove()) return 16;
    }
    // Interrupt three successive ranges and then exercise both ordinary
    // network retries. No metadata refresh or duplicate delivery is allowed.
    mega_service::DownloadReconnect reset;
    if (reset.request()) return 24;
    opts.crypterWorkers = 1;
    int attempts = 0;
    const auto recovered = download(url + "/!reconnectabcdefghijklmnop!abcd1234", {}, path, {},
        [&](const auto&) { if (attempts < 3 && reset.request()) ++attempts; },
        {nullptr, &reset}, {}, opts);
    if (attempts != 3 || reset.active() || !reset.activity() || recovered.file.status != Status::success ||
        !std::filesystem::remove(path)) return 25;
    opts.crypterWorkers = 5;
    opts.bandwidth = std::make_shared<core::BandwidthPool>();
    opts.bandwidth->bytesPerSecond = 6 * 1024 * 1024;
    const auto began = std::chrono::steady_clock::now();
    const auto protectedFile = download(url + "/!protectedabcdefghijklmnop!abcd1234",
        std::as_bytes(std::span(correct)), path.parent_path() / "unknown.bin", {}, {}, nullptr, {}, opts,
        [](const std::string& decrypted) { return std::filesystem::path(decrypted); });
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::cout << "Capped file in seconds: " << elapsed << std::endl;
    if (elapsed < 1.37 || opts.bandwidth->active.load() != 0) return 13;
    opts.bandwidth->bytesPerSecond = 0;
    if (protectedFile.file.status != Status::success || protectedFile.file.path != path ||
        !std::filesystem::remove(path)) return 9;
#ifdef MB2_SDK_ROUTE_PROVIDER
    QTemporaryDir proxyDir;
    if (!proxyDir.isValid()) return 10;
    smartproxy::ProxyCatalog catalog{std::filesystem::path{proxyDir.filePath("catalog.sqlite").toStdU16String()}};
    const auto imported = catalog.importAuthorizedList(
        std::string("http://127.0.0.1:") + argv[3] + "/@bG9jYWwtYQ==:YWI/\r\n127.0.0.1:" +
        argv[4] + "@bG9jYWwtYg:Yzpk\n");
    if (imported.saved != 2 || imported.skipped || imported.credentialsUnavailable) return 10;
    auto proxies = catalog.entries();
    if (proxies.size() != 2) return 10;
    for (auto& entry : proxies) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
    opts.bandwidth.reset();
    {
        core::StopSource halt;
        mega_service::DownloadReconnect monitor;
        auto settings = opts;
        settings.crypterWorkers = 2;
        settings.trace.connections = std::make_shared<std::atomic_int>(0);
        settings.trace.delivering = std::make_shared<std::atomic_int>(0);
        const auto target = path.parent_path() / "abortstall.bin";
        auto pending = std::async(std::launch::async, [&] {
            return download(url + "/!abortstallabcdefghijklmnop!abcd1234", {}, target, halt.get_token(), {},
                            {nullptr, &monitor}, std::span<const smartproxy::CatalogEntry>(proxies), settings);
        });
        using namespace std::chrono;
        const auto deadline = steady_clock::now() + seconds(4);
        while ((monitor.payload() < 32768 || *settings.trace.delivering != 2) && steady_clock::now() < deadline)
            std::this_thread::sleep_for(milliseconds(5));
        const auto payload = monitor.payload();
        const int connected = *settings.trace.connections;
        const int delivering = *settings.trace.delivering;
        const auto begin = steady_clock::now();
        halt.request_stop();
        const auto cancelled = pending.get();
        const auto delay = duration_cast<milliseconds>(steady_clock::now() - begin);
        std::cout << "Cancel two stalled tunnels: " << payload << " bytes, " << delay.count() << " ms" << std::endl;
        if (connected != 2 || *settings.trace.connections || delivering != 2 || *settings.trace.delivering || payload != 32768 || cancelled.file.status != Status::cancelled || delay > milliseconds(350) ||
            monitor.active() || std::filesystem::exists(target)) return 115;
        for (const auto& entry : proxies) {
            const auto stats = entry.statistics->sample();
            if (stats.active || stats.proxyErrors || stats.serviceErrors) return 116;
        }
    }
    const auto other = path.parent_path() / "concurrent.bin";
    auto parallel = std::async(std::launch::async, [&] {
        return download(url + "/!routedabcdefghijklmnop!abcd1234", {}, other, {}, {}, nullptr,
                        std::span<const smartproxy::CatalogEntry>(proxies), opts);
    });
    const auto routed = download(url + "/!routedabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                  std::span<const smartproxy::CatalogEntry>(proxies), opts);
    QFile verified{tmp.filePath("file.bin")}, reference{QString::fromLocal8Bit(argv[2])};
    if (routed.file.status != Status::success || !verified.open(QIODevice::ReadOnly) ||
        !reference.open(QIODevice::ReadOnly) || verified.readAll() != reference.readAll()) return 11;
    QFile concurrent{tmp.filePath("concurrent.bin")};
    if (parallel.get().file.status != Status::success || !concurrent.open(QIODevice::ReadOnly) ||
        !reference.seek(0) || concurrent.readAll() != reference.readAll()) return 17;
    for (const auto& entry : proxies) {
        const auto stats = entry.statistics->sample();
        if (stats.success < 2 || !stats.verified || stats.active || stats.proxyErrors || stats.serviceErrors) return 18;
    }
    verified.close();
    concurrent.close();
    if (!verified.remove() || !concurrent.remove()) return 12;
    opts.crypterWorkers = 2;
    bool requested = false;
    const auto resumed = download(url + "/!stalledabcdefghijklmnop!abcd1234", {}, path, {},
        [&](const auto&) { if (!requested) requested = reset.request(); },
        {nullptr, &reset}, std::span<const smartproxy::CatalogEntry>(proxies), opts);
    if (!requested || reset.active() || resumed.file.status != Status::success ||
        !verified.open(QIODevice::ReadOnly) || !reference.seek(0) ||
        verified.readAll() != reference.readAll()) return 26;
    verified.close();
    if (!verified.remove()) return 27;
    for (const auto& entry : proxies) {
        const auto stats = entry.statistics->sample();
        if (stats.active || stats.proxyErrors || stats.serviceErrors || !stats.verified) return 28;
    }
    std::cout << "Verified two local MegaCrypter routes\n";
    auto spare = smartproxy::ProxyEndpoint::parse(std::string("http://127.0.0.1:") + argv[5]);
    if (!spare) return 19;
    proxies.push_back({5, std::move(*spare), {}, true, std::make_shared<smartproxy::RouteStatistics>()});
    opts.rotateAfterSuccess = true;
    opts.crypterWorkers = 2;
    const auto rotated = download(url + "/!rotateabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                  std::span<const smartproxy::CatalogEntry>(proxies), opts);
    if (rotated.file.status != Status::success || !verified.open(QIODevice::ReadOnly) ||
        !reference.seek(0) || proxies.back().statistics->sample().success != 1) return 20;
    const auto expected = reference.readAll();
    for (int i = 0; i < 5; ++i)
        if (verified.read(expected.size()) != expected) return 21;
    if (!verified.atEnd()) return 22;
    verified.close();
    if (!verified.remove()) return 23;
    // A small first range must trigger runtime growth, never over the
    // authorized endpoint count, without consuming a second metadata URL.
    std::atomic_int peak{0}, initialSlots{0};
    opts.rotateAfterSuccess = false;
    opts.crypterWorkers = 1;
    opts.autoSlots = true;
    opts.trace.sink = [&](mega_service::DownloadEvent event) {
        if (event.phase != mega_service::DownloadEvent::Phase::concurrency) return;
        if (!initialSlots) initialSlots = event.count;
        if (peak < event.count) peak = event.count;
    };
    const auto grown = download(url + "/!recoverabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                std::span<const smartproxy::CatalogEntry>(proxies), opts);
    if (grown.file.status != Status::success || initialSlots != 1 || peak < 2 || peak > 3 ||
        !verified.open(QIODevice::ReadOnly) || verified.readAll() != expected) return 89;
    verified.close();
    if (!verified.remove()) return 90;
    std::cout << "Verified runtime growth from 1 to " << peak << " slots\n";
    peak = initialSlots = 0;
    opts.crypterWorkers = 3;
    mega_service::TransferControl recoveryControl;
    recoveryControl.retrySlots = 1;
    std::atomic_bool held{false};
    const auto throttled = download(url + "/!recoverabcdefghijklmnop!abcd1234", {}, path, {},
        [&](const auto& progress) {
            if (progress.transferredBytes > 0 && !held.exchange(true))
                std::this_thread::sleep_for(std::chrono::milliseconds{5100});
        }, recoveryControl, std::span<const smartproxy::CatalogEntry>(proxies), opts);
    if (throttled.file.status != Status::success || initialSlots != 1 || peak != 2 || !held ||
        !verified.open(QIODevice::ReadOnly) || verified.readAll() != expected) return 119;
    verified.close();
    if (!verified.remove()) return 120;
    std::cout << "Recovered from one to two slots on the same limited download\n";
    peak = initialSlots = 0;
    opts.crypterWorkers = 6;
    auto scalingRoutes = proxies;
    for (int i = 10; i < 16; ++i) {
        auto proxy = smartproxy::ProxyEndpoint::parse(std::string("http://127.0.0.1:") + argv[i]);
        if (!proxy) return 91;
        scalingRoutes.push_back({i, std::move(*proxy), {}, true, std::make_shared<smartproxy::RouteStatistics>()});
    }
    const auto scaled = download(url + "/!scaleabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                std::span<const smartproxy::CatalogEntry>(scalingRoutes), opts);
    if (scaled.file.status != Status::success || initialSlots != 6 || peak != 9 ||
        !verified.open(QIODevice::ReadOnly)) return 92;
    for (int i = 0; i < 5; ++i)
        if (verified.read(expected.size()) != expected) return 93;
    verified.close();
    if (!verified.remove()) return 94;
    std::cout << "Verified runtime growth from 6 to 9 slots on 9 distinct proxies\n";
    for (int i = 16; i < argc - 1; ++i) {
        auto proxy = smartproxy::ProxyEndpoint::parse(std::string("http://127.0.0.1:") + argv[i]);
        if (!proxy) return 101;
        scalingRoutes.push_back({i, std::move(*proxy), {}, true, std::make_shared<smartproxy::RouteStatistics>()});
    }
    opts.bandwidth = std::make_shared<core::BandwidthPool>();
    opts.bandwidth->slotBudget->setLimit(23);
    opts.crypterWorkers = 16;
    peak = initialSlots = 0;
    const auto capped = download(url + "/!scaleabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                std::span<const smartproxy::CatalogEntry>(scalingRoutes), opts);
    if (capped.file.status != Status::success || initialSlots != 16 || peak != 23 ||
        !verified.open(QIODevice::ReadOnly)) return 102;
    for (int i = 0; i < 5; ++i)
        if (verified.read(expected.size()) != expected) return 103;
    verified.close();
    if (!verified.remove()) return 104;
    opts.bandwidth.reset();
    std::cout << "Verified SmartProxy runtime growth from 16 to 23 slots, capped at 23 of 25 routes\n";
    // Check an almost finished stream alongside the other slow-tunnel cases.
    // The last incomplete MEGA chunk must be retried from its own boundary.
    auto tail = std::async(std::launch::async, [&, pool = proxies]() mutable {
        const auto target = path.parent_path() / "slow-tail.bin";
        auto pair = std::span<smartproxy::CatalogEntry>(pool).first(2);
        for (auto& entry : pair) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
        std::atomic<std::int64_t> retired{0};
        mega_service::SmartProxyOptions options;
        options.autoSlots = false;
        options.crypterWorkers = 1;
        options.trace.sink = [&](mega_service::DownloadEvent event) {
            if (event.phase == mega_service::DownloadEvent::Phase::route &&
                event.slow && event.blockedMs > 0) retired = event.elapsedMs;
        };
        const auto result = download(url + "/!tailtrickleabcdefghijklmnop!abcd1234", {}, target, {}, {}, nullptr,
                                     std::span<const smartproxy::CatalogEntry>(pair), options);
        QFile copy{QString::fromStdU16String(target.u16string())};
        return result.file.status == Status::success && pair[0].statistics->sample().proxyErrors == 1 &&
               pair[1].statistics->sample().success == 1 && copy.open(QIODevice::ReadOnly) &&
               copy.readAll() == expected && copy.remove() ? retired.load() : 0;
    });
    // A real curl progress callback must distinguish a trickle from a stall.
    // Keep counters isolated from the other routing fixtures.
    auto trio = proxies;
    for (auto& entry : trio) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
    std::atomic<std::int64_t> slowMs{0};
    opts.autoSlots = false;
    opts.crypterWorkers = 3;
    opts.trace.sink = [&](mega_service::DownloadEvent event) {
        if (event.phase == mega_service::DownloadEvent::Phase::route &&
            event.slow && event.blockedMs > 0 && event.start >= 0 && event.size)
            slowMs = event.elapsedMs;
    };
    const auto rescued = download(url + "/!trickleabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                  std::span<const smartproxy::CatalogEntry>(trio), opts);
    std::cout << "Trickling tunnel retired in " << slowMs.load() << " ms" << std::endl;
    if (rescued.file.status != Status::success || slowMs < 10000 || slowMs >= 16000 ||
        !verified.open(QIODevice::ReadOnly)) return 110;
    for (int i = 0; i < 5; ++i)
        if (verified.read(expected.size()) != expected) return 111;
    if (!verified.atEnd() || trio[0].statistics->sample().proxyErrors != 1 ||
        trio[1].statistics->sample().proxyErrors != 1 || trio[2].statistics->sample().success != 3) return 112;
    verified.close();
    if (!verified.remove()) return 113;
    // A single continuous request cannot rely on another slot finishing a
    // range. Leave the second tunnel idle until the first is retired.
    auto single = std::span<smartproxy::CatalogEntry>(trio).first(2);
    for (auto& entry : single) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
    opts.crypterWorkers = 1;
    slowMs = 0;
    const auto handedOff = download(url + "/!singletrickleabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                    std::span<const smartproxy::CatalogEntry>(single), opts);
    std::cout << "Single-slot trickle retired in " << slowMs.load() << " ms" << std::endl;
    if (handedOff.file.status != Status::success || slowMs < 20000 || slowMs >= 28000 ||
        single[0].statistics->sample().proxyErrors != 1 || single[1].statistics->sample().success != 1 ||
        !verified.open(QIODevice::ReadOnly) || verified.readAll() != expected) return 122;
    verified.close();
    if (!verified.remove()) return 123;
    const auto tailMs = tail.get();
    std::cout << "Slow tail retired in " << tailMs << " ms" << std::endl;
    if (tailMs < 30000 || tailMs >= 38000) {
        std::cerr << "Tail recovery failed at " << tailMs << " ms\n";
        return 124;
    }
    std::atomic_bool blockedRange{}, recoveredRange{};
    opts.trace.sink = [&](mega_service::DownloadEvent event) {
        if (event.phase != mega_service::DownloadEvent::Phase::route || !event.size) return;
        if (event.start == 0 && event.blockedMs > 0) blockedRange = true;
        if (event.start > 0 && !event.blockedMs && !event.curl && blockedRange.load()) recoveredRange = true;
    };
    opts.autoSlots = false;
    opts.crypterWorkers = 1;
    // Only the first tunnel truncates the body. Isolate this recovery scenario
    // from speed samples collected by the earlier parallel downloads.
    for (auto& entry : proxies) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
    const auto broken = download(url + "/!brokenabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                                std::span<const smartproxy::CatalogEntry>(proxies), opts);
    if (broken.file.status != Status::success || !verified.open(QIODevice::ReadOnly) ||
        verified.readAll() != expected) return 95;
    verified.close();
    if (!verified.remove()) return 96;
    if (!blockedRange || !recoveredRange) return 105;
    opts.trace = {};
    std::cout << "Verified truncated body resumed at first missing chunk on second proxy\n";
    std::vector<smartproxy::CatalogEntry> unhealthy;
    for (int i = 6; i < 10; ++i) {
        auto proxy = smartproxy::ProxyEndpoint::parse(std::string("http://127.0.0.1:") + argv[i]);
        if (!proxy) return 80;
        unhealthy.push_back({i, std::move(*proxy), {}, true, std::make_shared<smartproxy::RouteStatistics>()});
    }
    opts.rotateAfterSuccess = false;
    const auto recover = [&] {
        return download(url + "/!recoverabcdefghijklmnop!abcd1234", {}, path, {}, {}, nullptr,
                        std::span<const smartproxy::CatalogEntry>(unhealthy), opts);
    };
    unhealthy.push_back(proxies.back());
    for (const int requestedCount : {1, 5}) {
        for (auto& entry : unhealthy) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
        opts.crypterWorkers = requestedCount;
        const auto retry = recover();
        if (retry.file.status != Status::success || !verified.open(QIODevice::ReadOnly) ||
            verified.readAll() != expected) return 80 + requestedCount;
        verified.close();
        if (!verified.remove()) return 86;
    }
    unhealthy.pop_back();
    for (auto& entry : unhealthy) entry.statistics = std::make_shared<smartproxy::RouteStatistics>();
    if (recover().file.status != Status::routeCooling || std::filesystem::exists(path)) return 87;
    for (const auto& entry : unhealthy) {
        const auto stats = entry.statistics->sample();
        if (stats.active || stats.success || stats.proxyErrors != 1 || stats.serviceErrors) return 88;
    }
    if (recover().file.status != Status::routeCooling || std::filesystem::exists(path)) return 97;
    for (const auto& entry : unhealthy)
        if (entry.statistics->sample().proxyErrors != 1) return 98; // No new tunnel during cooldown.
    std::cout << "Verified recovery with four failing tunnels, one healthy route and no direct fallback\n";

    for (const auto& entry : catalog.entries())
        if (catalog.remove(entry.id) != smartproxy::CatalogRemoval::removed) return 29;
    if (!platform::detail::testVault.empty()) return 30;

    const auto importedFour = catalog.importAuthorizedList(
        std::string("socks4://127.0.0.1:") + argv[32] + "@Zml4dHVyZS1zb2Nrcw==:\n");
    const auto legacy = catalog.entries();
    if (importedFour.saved != 1 || legacy.size() != 1) return 106;
    opts.crypterWorkers = 1;
    opts.autoSlots = false;
    for (const auto* kind : {"fourip", "fourdomain"}) {
        const auto transferred = download(url + "/!" + kind + "abcdefghijklmnop!abcd1234", {}, path,
                                          {}, {}, nullptr, std::span<const smartproxy::CatalogEntry>(legacy), opts);
        if (transferred.file.status != Status::success || !verified.open(QIODevice::ReadOnly) ||
            verified.readAll() != expected) return 107;
        verified.close();
        if (!verified.remove()) return 108;
    }
    if (catalog.remove(legacy.front().id) != smartproxy::CatalogRemoval::removed ||
        !platform::detail::testVault.empty()) return 109;
#endif
    const auto api = invoke("busyapi"), wait = invoke("wait"), busy = invoke("busy"),
               date = invoke("httpdate"), quota = invoke("quota");
    if (api.limit.status != 429 || !api.apiLimit || api.limit.seconds != 72 ||
        wait.limit.status != 509 || wait.apiLimit || wait.limit.seconds != 123 ||
        busy.limit.status != 429 || busy.apiLimit || busy.limit.seconds != 17 ||
        date.limit.status != 429 || date.limit.seconds < 165 || date.limit.seconds > 181 ||
        quota.limit.status != 509 || quota.limit.delay(0) != 3600) return 80;
    if (invoke("protected").failure != Failure::passwordRequired ||
        invoke("protected", "wrong").failure != Failure::wrongPassword ||
        invoke("corrupt").failure != Failure::integrity || invoke("truncated").failure != Failure::network ||
        invoke("oversized").failure != Failure::network ||
        invoke("badurl").failure != Failure::invalidReply || invoke("malformed").failure != Failure::invalidReply ||
        invoke("missing").failure != Failure::service || quota.failure != Failure::quota ||
        invoke("plain", {}, true).file.status != Status::cancelled ||
        std::filesystem::exists(path) || !std::filesystem::is_empty(path.parent_path())) return 7;
    return 0;
}
