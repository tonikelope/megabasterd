#include "mega/upload_allocation.hpp"
#include <sodium.h>
#include "mega/upload_cancellation.hpp"
#include "mega/upload_channels.hpp"
#include "mega/upload_tree.hpp"
#include "mega/mega_account.hpp"
#include "mega/private_download.hpp"
#include "mega/drive_batch.hpp"
#include "mega/drive_links.hpp"
#include "mega/import_tree.hpp"

#include "mega/public_link.hpp"
#include <array>
#include <map>
#include <memory>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <condition_variable>
#include <mutex>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#undef small
#endif

namespace accounts = mb2::mega_service;
namespace platform = mb2::platform;
namespace fs = std::filesystem;

namespace {

using accounts::AccountStatus;
using namespace std::chrono_literals;

struct TestNode {
    const char* name;
    int id, parent;
    bool file;
    bool protectedItem = false;
    std::string key = std::string(32, 'f');
    std::vector<TestNode*> nodes{};
    bool isFile() const { return file; }
    bool isFolder() const { return !file; }
    int getSize() const { return 100; }
    int getHandle() const { return id; }
    int getParentHandle() const { return parent; }
    const char* getName() const { return name; }
    const std::string* getNodeKey() const { return &key; }
    int size() const { return static_cast<int>(nodes.size()); }
    TestNode* get(int i) { return nodes.at(static_cast<std::size_t>(i)); }
};
struct TestDrive {
    bool safe(const TestNode& node) const { return !node.protectedItem; }
    TestNode* children(TestNode& node) const { return &node; }
};

bool verifyDriveOperations() {
    using namespace accounts;
    const EmptyDrivePreview approved{11,1,2,100,{{3,1,"folder",0,1,0,true},{4,3,"file",100,1,1,false}}};
    auto changed = approved;
    changed.entries[1].size = 101;
    std::vector<std::uint64_t> removed;
    auto remove = [&](const auto& entry) { removed.push_back(entry.id); return DriveFailure::none; };
    if (drive::emptyConfirmed(approved, changed, {}, remove) == DriveFailure::none || !removed.empty()) return false;
    changed = approved;
    ++changed.identity;
    if (drive::emptyConfirmed(approved, changed, {}, remove) == DriveFailure::none || !removed.empty() ||
        drive::emptyConfirmed(approved, approved, {}, remove) != DriveFailure::none ||
        removed != std::vector<std::uint64_t>{4,3}) return false;
    DriveSelection source{11, 12, {{13, "Photos", true}, {14, "a.txt", false}}, true};
    DriveDestination target{21, 22, "Archive"};
    auto invalid = source;
    invalid.items.push_back(source.items.front());
    if (drive::validate(invalid, target) != DriveFailure::invalid ||
        drive::validate(source, {11, 12, {}}) != DriveFailure::destination ||
        drive::validate(source, {11, 13, {}}) != DriveFailure::destination) return false;
    invalid.items.back().handle = 24;
    if (drive::validate(invalid, target) != DriveFailure::conflict) return false;
    // Test the production two-stage barrier. Neither a rejected copy nor a failed comparison
    // of the second item may send the first item to the rubbish bin.
    for (int stage = 0; stage <= 7; ++stage) {
        mb2::core::StopSource stop;
        int checked = 0, placed = 0, verified = 0, trashed = 0;
        source.move = stage != 6;
        target.identity = stage == 7 ? 11 : 21;
        auto out = drive::execute(source, target, stop.get_token(),
            [&](const auto&) {
                return ++checked == 2 && stage == 0 ? DriveFailure::conflict : DriveFailure::none;
            },
            [&](const DriveItem& item, std::uint64_t& handle) {
                handle = 100 + item.handle;
                return ++placed == 2 && stage == 1 ? DriveFailure::sdk : DriveFailure::none;
            },
            [&](const DriveItem& item, std::uint64_t handle) {
                ++verified;
                if (verified == 2 && stage == 3) stop.request_stop();
                if (handle != item.handle + 100 || (stage == 2 && verified == 2) ||
                    (stage == 4 && verified == 4)) return DriveFailure::unverified;
                return DriveFailure::none;
            },
            [&](const auto&) { ++trashed; return DriveFailure::none; });
        if ((stage == 0 && placed) || (stage <= 3 && trashed) ||
            (stage == 4 && trashed != 1) || (stage == 5 && (trashed != 2 || verified != 4)) ||
            (stage > 5 && (verified || trashed)) || (stage < 5) != (out.failure != DriveFailure::none) ||
            out.trashed != static_cast<std::size_t>(trashed)) return false;
    }
    TestDrive from, to;
    TestNode a{"folder", 3, 1, false}, b{"folder", 4, 2, false};
    TestNode x{"x", 5, 3, true}, y{"x", 6, 4, true}, p{"empty", 7, 3, false}, q{"empty", 8, 4, false};
    a.nodes = {&x, &p};
    b.nodes = {&q, &y};
    const auto same = [&] {
        std::size_t remaining = 20;
        return drive::sameTree(from, a, to, b, {}, remaining);
    };
    if (!same()) return false;
    ImportInfo aInfo, bInfo;
    if (!detail::describeTree(from, a, aInfo, {}, 3) || !detail::describeTree(to, b, bInfo, {}, 3) ||
        aInfo.files != 1 || aInfo.folders != 2 || aInfo.bytes != 100 || bInfo.digest != aInfo.digest ||
        detail::describeTree(from, a, bInfo, {}, 2)) return false;
    b.nodes.push_back(&q);
    if (detail::describeTree(to, b, bInfo, {}, 4)) return false;
    b.nodes.pop_back();
    y.key[3] = 'z';
    if (!detail::describeTree(to, b, bInfo, {}, 3) || aInfo.digest == bInfo.digest) return false;
    if (same()) return false;
    y.key = x.key;
    p.protectedItem = true;
    if (same()) return false;
    p.protectedItem = false;
    b.nodes = {&y, &y};
    if (same()) return false;
    b.nodes.pop_back();
    if (same()) return false;
    std::cout << "Drive copy/move: conflicts, copy barrier, cancellation, child keys, empty folders and partial moves passed\n";
    return true;
}

class CacheFixture {
  public:
    CacheFixture() {
        std::random_device random;
        const auto candidate =
            fs::temp_directory_path() /
            ("mb2-account-smoke-" + std::to_string(random()) + "-" + std::to_string(random()));
        std::error_code error;
        if (fs::create_directory(candidate, error)) {
            path = candidate;
#ifndef _WIN32
            fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
#endif
        }
    }

    ~CacheFixture() {
        if (!path.empty()) {
            std::error_code error;
            fs::remove_all(path, error);
        }
    }

    fs::path path;
};

bool driveLinks() {
    using namespace accounts;
    DriveSnapshot tree{1, 123, {
        {{2, RemoteNodeKind::file, "photo.jpg", 70}, 5, {}},
        {{3, RemoteNodeKind::file, "shared.txt", 3, 35, true}, 1, "id"},
        {{4, RemoteNodeKind::folder, "expired", -1, 40, false}, 5, "old"},
        {{5, RemoteNodeKind::folder, "Album", -1}, 1, {}},
        {{6, RemoteNodeKind::file, "photo.jpg", 11}, 1, {}}
    }};
    std::vector<LinkTarget> targets;
    auto copy = tree;
    const auto create = detail::reviewLinks(copy, LinkAction::create, {}, &targets);
    if (!create || create->files != 2 || create->folders != 1 || targets.size() != 3 ||
        targets[0].parent != 5 || targets[0].handle != 2 || targets[0].publicHandle ||
        targets[2].parent != 1 || targets[2].name != "photo.jpg") return false;
    copy = tree;
    const auto revoke = detail::reviewLinks(copy, LinkAction::revoke, {}, &targets);
    if (!revoke || revoke->files != 1 || revoke->folders != 1 || targets.size() != 2 ||
        targets[0].publicHandle != 35 || targets[1].publicHandle != 40) return false;
    std::ranges::reverse(tree.nodes);
    if (detail::reviewLinks(tree, LinkAction::create, {}) != create ||
        detail::reviewLinks(tree, LinkAction::copy, {})) return false;
    const auto altered = [&](auto mutation) {
        auto changed = tree;
        mutation(changed);
        return detail::reviewLinks(changed, LinkAction::create, {}) != create;
    };
    if (!altered([](auto& t) { ++t.identity; }) ||
        !altered([](auto& t) { t.nodes[1].node.publicHandle = 51; }) ||
        !altered([](auto& t) { t.nodes[1].node.activeLink = false; }) ||
        !altered([](auto& t) { t.nodes[0].node.bytes = 8; }) ||
        !altered([](auto& t) { t.nodes[0].parent = 1; }) ||
        !altered([](auto& t) { t.nodes[3].node.displayName += "2"; }) ||
        !altered([](auto& t) { t.nodes.pop_back(); })) return false;

    const auto invalid = [&](auto mutation) {
        auto changed = tree;
        mutation(changed);
        return !detail::reviewLinks(changed, LinkAction::create, {});
    };
    if (!invalid([](auto& t) { t.nodes[0].parent = 3; }) ||
        !invalid([](auto& t) { t.nodes[0].parent = 100; }) ||
        !invalid([](auto& t) { t.nodes[3].parent = 4; }) ||
        !invalid([](auto& t) { t.nodes.push_back(t.nodes[0]); })) return false;
    mb2::core::StopSource stop;
    stop.request_stop();
    MegaAccountSession session("relative-cache");
    if (detail::reviewLinks(tree, LinkAction::create, stop.get_token()) ||
        session.reviewDriveLinks(LinkAction::create) ||
        session.changeDriveLinks({*create, stop.get_token(), {}}).result.status != AccountStatus::cancelled)
        return false;
    DriveSnapshot empty{1, 123, {}};
    const auto nothing = detail::reviewLinks(empty, LinkAction::create, {});
    return nothing && !nothing->size();
}

bool rejectsBeforeSdk() {
    accounts::MegaAccountSession account("relative-cache");
    if (!account.accountEmail().empty()) return false;
    constexpr auto email = "offline@example.invalid";
    constexpr auto password = "offline fixture";
    constexpr std::string_view embeddedNull("12\0x", 4);
    const auto invalidSession = std::as_bytes(std::span(embeddedNull));
    const platform::CredentialId wrongKind{platform::CredentialKind::proxyCredential,
                                           "0123456789abcdef0123456789abcdef"};
    const platform::CredentialId malformedId{platform::CredentialKind::megaSession, "opaque-id"};
    const platform::CredentialId sessionId{platform::CredentialKind::megaSession,
                                           "0123456789abcdef0123456789abcdef"};

    if (account.snapshot() || account.storage().result.status != AccountStatus::invalidState) return false;
    if (account.isOpen() || account.login({}, password).status != AccountStatus::invalidInput ||
        account.login(email, password).status != AccountStatus::invalidInput ||
        account.login(email, password, embeddedNull).status != AccountStatus::invalidInput ||
        account.fastLogin(invalidSession).status != AccountStatus::invalidInput ||
        account.restoreSession(wrongKind).status != AccountStatus::invalidInput ||
        account.restoreSession(malformedId).status != AccountStatus::invalidInput ||
        account.fetchNodes({}, 0ms).status != AccountStatus::invalidInput ||
        account.fetchNodes().status != AccountStatus::invalidState || account.allowPrivateDownloads(1) ||
        account.saveSession(sessionId).status != AccountStatus::invalidState ||
        account.listRootPage(0, 64).result.status != AccountStatus::invalidState ||
        account.listRootPage(0, 513).result.status != AccountStatus::invalidInput ||
        account.listRootPage(std::numeric_limits<std::size_t>::max(), 1).result.status !=
            AccountStatus::invalidInput) {
        return false;
    }

    mb2::core::StopSource cancelled;
    cancelled.request_stop();
    return account.login(email, password, {}, cancelled.get_token()).status ==
               AccountStatus::cancelled &&
           account.restoreSession(sessionId, cancelled.get_token()).status ==
               AccountStatus::cancelled &&
           account.localSignOut().status == AccountStatus::success;
}

bool handlesOfflineNativeRejection(accounts::AccountRoute route = {}) {
    const CacheFixture cache;
    if (cache.path.empty()) {
        return false;
    }
    accounts::MegaAccountSession account(cache.path, std::move(route));
    // Pinned SDK Base64-decoding "AA" gives one zero byte. It rejects this locally as an
    // invalid account session, without enqueueing an auth command or opening a session DB.
    constexpr std::string_view impossibleSession = "AA";
    const auto result = account.fastLogin(std::as_bytes(std::span(impossibleSession)), {}, 5s);
    if (result.status != AccountStatus::invalidInput || result.sdkError != -2) {
        std::cerr << "Offline SDK parser returned account status "
                  << static_cast<int>(result.status) << " and SDK error " << result.sdkError
                  << ".\n";
        return false;
    }
    if (account.isOpen() || account.fetchNodes().status != AccountStatus::invalidState ||
        account.listRootPage(0, 32).result.status != AccountStatus::invalidState ||
        account.localSignOut().status != AccountStatus::success) {
        std::cerr << "Offline SDK parser rejection left account operations enabled.\n";
        return false;
    }
    // The SDK opens its global preferences and public file-service state during construction.
    for (const auto &entry : fs::directory_iterator(cache.path)) {
        const auto name = entry.path().filename().string();
        const auto database = std::string_view(name).substr(0, name.find(".db"));
        if (database.starts_with("megaclient_statecache") && !database.ends_with("_prefs")) {
            std::cerr
                << "An invalid local session unexpectedly opened an account state database.\n";
            return false;
        }
    }
    return true;
}

bool rejectsFolderAndUploadWithoutAnAccount() {
    const CacheFixture cache;
    if (cache.path.empty()) {
        return false;
    }
    constexpr std::uint64_t folderHandle = 4;
    constexpr auto invalidHandle = std::numeric_limits<std::uint64_t>::max();
    const auto source = cache.path / "example.bin";
    {
        std::ofstream file(source, std::ios::binary);
        file << "offline upload fixture";
        if (!file) {
            return false;
        }
    }

    accounts::MegaAccountSession account(cache.path);
    mb2::core::StopSource cancelled;
    cancelled.request_stop();
    auto updates = 0;
    const auto progress = [&](const auto &) { ++updates; };
    const auto upload = account.uploadFile(source, folderHandle, {}, 5s, progress);
    const auto cancelledUpload =
        account.uploadFile(source, folderHandle, cancelled.get_token(), 5s, progress);
    if (!accounts::hasPublicNodeKey("https://mega.app/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA", true) ||
        accounts::hasPublicNodeKey("https://mega.app/folder/ABCDEFGH#", true) ||
        accounts::hasPublicNodeKey("https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA/file/ABCDEF12", true))
        return false;
    const accounts::DriveSelection chosen{1, 4, {{5, "old", false}}, false};
    if (!verifyDriveOperations() ||
        account.previewEmptyDrive(cancelled.get_token()) ||
        account.emptyDrive({}) != accounts::DriveFailure::invalid ||
        account.emptyDrive({}, cancelled.get_token()) != accounts::DriveFailure::cancelled ||
        !accounts::MegaAccountSession::decodePublicHandle("abCdEF12") ||
        accounts::MegaAccountSession::encodeNodeHandle(*accounts::MegaAccountSession::decodePublicHandle("abCdEF12")) != "abCdEF12" ||
        accounts::MegaAccountSession::decodePublicHandle("abc/def!") ||
        account.deleteNodes(chosen).failure != accounts::DriveFailure::unavailable ||
        account.deleteNodes(chosen, cancelled.get_token()).failure != accounts::DriveFailure::cancelled ||
        account.transferNodes(account, chosen, {1, 9, "test"}).failure != accounts::DriveFailure::unavailable ||
        account.transferNodes(account, chosen, {1, 9, "test"}, cancelled.get_token()).failure != accounts::DriveFailure::cancelled ||
        account.transferNodes(account, chosen, {2, 9, "test"}).failure != accounts::DriveFailure::invalid)
        return false;
    using Action = accounts::LinkAction;
    const accounts::LinkTarget local{folderHandle, 5, "old", {}};
    const accounts::LinkTarget shared{folderHandle, 6, "shared", 7};
    const std::array create{local};
    const std::array existing{shared};
    const std::array repeated{local, local};
    const std::array mixed{local, shared};
    if (account.manageLinks(Action::create, {}).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::copyAll, existing).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::create, repeated).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::create, mixed).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::revoke, create).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::copy, create).result.status != AccountStatus::invalidInput ||
        account.manageLinks(Action::create, create).result.status != AccountStatus::invalidState ||
        account.manageLinks(Action::revoke, existing).result.status != AccountStatus::invalidState ||
        account.manageLinks(Action::copy, existing).result.status != AccountStatus::invalidState ||
        account.manageLinks(Action::copyAll, {}).result.status != AccountStatus::invalidState ||
        account.manageLinks(Action::create, create, cancelled.get_token()).result.status != AccountStatus::cancelled ||
        account.manageLinks(Action::revoke, existing, cancelled.get_token()).result.status != AccountStatus::cancelled)
        return false;
    if (account.ensureUploadFolder(folderHandle, "Folder/Child").result.status != AccountStatus::invalidState ||
        account.ensureUploadFolder(folderHandle, "../unsafe").result.status != AccountStatus::invalidInput ||
        account.ensureUploadFolder(invalidHandle, "Safe").result.status != AccountStatus::invalidInput ||
        account.ensureUploadFolder(folderHandle, "Safe", cancelled.get_token()).result.status != AccountStatus::cancelled ||
        account.createFolder(folderHandle, "Archives").status != AccountStatus::invalidState ||
        account.createFolder(invalidHandle, "Archives").status != AccountStatus::invalidInput ||
        account.createFolder(folderHandle, "../unsafe").status != AccountStatus::invalidInput ||
        account.createFolder(folderHandle, "New", cancelled.get_token()).status != AccountStatus::cancelled ||
        account.renameNode(folderHandle, 5, "old", "new").status != AccountStatus::invalidState ||
        account.renameNode(folderHandle, 5, "old", "new", cancelled.get_token()).status != AccountStatus::cancelled ||
        account.renameNode(folderHandle, 5, "old", "old").status != AccountStatus::invalidInput ||
        account.renameNode(folderHandle, folderHandle, "old", "new").status != AccountStatus::invalidInput ||
        account.renameNode(folderHandle, invalidHandle, "old", "new").status != AccountStatus::invalidInput ||
        account.renameNode(folderHandle, 5, "old", "bad/name").status != AccountStatus::invalidInput ||
        account.renameNode(folderHandle, 5, "", "new").status != AccountStatus::invalidInput)
        return false;
    if (upload.result.status != AccountStatus::invalidState || upload.sessionOpen || upload.node ||
        upload.disposition != accounts::UploadDisposition::none || !upload.stagingName.empty() ||
        cancelledUpload.result.status != AccountStatus::cancelled || cancelledUpload.sessionOpen ||
        cancelledUpload.disposition != accounts::UploadDisposition::none ||
        account.listFolderPage(folderHandle, 0, 64).result.status != AccountStatus::invalidState ||
        account.listFolderPage(invalidHandle, 0, 64).result.status != AccountStatus::invalidInput ||
        account.listFolderPage(folderHandle, 0, 513).result.status != AccountStatus::invalidInput ||
        account.listFolderPage(folderHandle, 0, 64, cancelled.get_token()).result.status !=
            AccountStatus::cancelled ||
        account.uploadFile(source, invalidHandle).result.status != AccountStatus::invalidInput ||
        account.uploadFile(source, folderHandle, {}, 0ms).result.status !=
            AccountStatus::invalidInput ||
        account.uploadFile(cache.path, folderHandle).result.status != AccountStatus::invalidInput ||
        account.uploadFile("relative-file.bin", folderHandle).result.status !=
            AccountStatus::invalidInput ||
        account.uploadFile(cache.path / "missing.bin", folderHandle).result.status !=
            AccountStatus::invalidInput ||
        updates != 0) {
        return false;
    }

    const auto link = cache.path / "link.bin";
    std::error_code linkError;
    fs::create_symlink(source, link, linkError);
    if (!linkError &&
        account.uploadFile(link, folderHandle).result.status != AccountStatus::invalidInput) {
        return false;
    }
#ifndef _WIN32
    const auto unsafe = cache.path / "bad:name.bin";
    const auto malformedUtf8 = cache.path / "bad-\xff.bin";
    std::ofstream(unsafe).put('x');
    std::error_code fileError;
    std::ofstream(malformedUtf8).put('x');
    if (account.uploadFile(unsafe, folderHandle).result.status != AccountStatus::invalidInput ||
        (fs::exists(malformedUtf8, fileError) &&
         account.uploadFile(malformedUtf8, folderHandle).result.status !=
             AccountStatus::invalidInput)) {
        return false;
    }
#endif
    return true;
}

bool recoverPublishedFile() {
    using namespace accounts;
    const std::string name = "part.bin.part2-3";
    const tree::Member original{{75, RemoteNodeKind::file, name, 41}, 42, true, 0};
    std::optional<tree::Member> node = original;
    int lookups = 0;
    const auto inspect = [&](std::uint64_t id) {
        ++lookups;
        return id == 75 ? node : std::optional<tree::Member>{};
    };
    const auto verify = [&](std::int64_t bytes = 41) {
        return tree::recoverFile(75, 42, name, bytes, inspect, {});
    };
    const auto ok = verify();
    if (ok.result.status != AccountStatus::success || ok.disposition != UploadDisposition::published ||
        !ok.node || ok.node->handle != 75 || ok.bytes != 41 || lookups != 1) return false;
    mb2::core::StopSource halt;
    halt.request_stop();
    if (tree::recoverFile(75, 42, name, 41, inspect, halt.get_token()).result.status != AccountStatus::cancelled ||
        lookups != 1) return false;
    const auto rejected = [&] {
        const auto result = verify();
        node = original;
        return !result.node && result.treeConflict && result.disposition == UploadDisposition::none;
    };
    node.reset();
    if (!rejected()) return false;
    node->owned = false;
    if (!rejected()) return false;
    ++node->parent;
    if (!rejected()) return false;
    ++node->node.handle;
    if (!rejected()) return false;
    ++node->node.bytes;
    if (!rejected()) return false;
    node->node.kind = RemoteNodeKind::folder;
    if (!rejected()) return false;
    node->node.displayName += ".other";
    if (!rejected()) return false;
    node->node.bytes = 0;
    return verify(0).disposition == UploadDisposition::published;
}

bool parallelTree(const accounts::UploadItem& item) {
    using namespace accounts;
    std::mutex mutex;
    std::condition_variable done;
    std::map<std::uint64_t, tree::Member> cloud;
    std::vector<std::size_t> files;
    for (std::size_t i = 0; i < item.tree.size(); ++i)
        if (!item.tree[i].directory) files.push_back(i);
    if (files.size() != 3) return false;
    UploadCapacity capacity(6);
    capacity.distribute(6, 3); // three folders, two places each
    UploadReceipts disk, current;
    mb2::core::StopSource shutdown;
    int live = 0, peak = 0, sent = 0, confirmed = 0;
    bool retry = false, fault = false;
    const auto publish = [&](const UploadTreeEntry& entry, std::uint64_t parent, std::int64_t) {
        std::lock_guard lock(mutex);
        const auto id = 100 + static_cast<std::size_t>(&entry - item.tree.data());
        AccountUploadResult reply{{AccountStatus::success}};
        reply.node = RemoteNode{id, entry.directory ? RemoteNodeKind::folder : RemoteNodeKind::file,
            entry.relative.empty() ? uploadBaseName(item.source) : uploadBaseName(entry.relative), entry.part.bytes};
        if (parent != 42) ++cloud.at(parent).children;
        if (!cloud.emplace(id, tree::Member{*reply.node, parent, true, 0}).second) fault = true;
        reply.disposition = UploadDisposition::published;
        return reply;
    };
    tree::FilePublisher pool;
    pool.capacity = &capacity;
    pool.send = [&](std::size_t index, std::uint64_t parent, auto token, auto update, auto grant) {
        std::unique_lock lock(mutex);
        peak = std::max(++live, peak);
        ++sent;
        grant(2);
        update({1, item.tree[index].part.bytes, 1});
        if (!retry && index == files.front()) {
            if (!done.wait_for(lock, std::chrono::seconds{3}, [&] { return token.stop_requested(); })) fault = true;
            --live;
            return AccountUploadResult{{AccountStatus::cancelled}};
        }
        --live;
        lock.unlock();
        return publish(item.tree[index], parent, 0);
    };
    auto run = [&](mb2::core::StopToken stop) {
        return tree::upload(item.source, item.tree, item.part.bytes, 42, current,
            [&](std::size_t i, std::uint64_t id) {
                std::lock_guard lock(mutex);
                if (disk.size() <= i) disk.resize(i + 1, pendingMember);
                disk[i] = id;
                if (!item.tree[i].directory && ++confirmed == 2) {
                    shutdown.request_stop();
                    done.notify_all();
                }
            },
            [&](std::uint64_t id) -> std::optional<tree::Member> { return cloud.at(id); },
            publish, stop, {}, {}, pool);
    };
    const auto cancelled = run(shutdown.get_token());
    if (fault || peak != 2 || live || sent != 3 || current != disk ||
        cancelled.result.status != AccountStatus::cancelled || disk[files[0]] != pendingMember ||
        disk[files[1]] == pendingMember || disk[files[2]] == pendingMember) return false;
    retry = true;
    current = disk;
    const auto result = run({});
    if (fault || sent != 4 || result.disposition != UploadDisposition::published ||
        result.bytes != item.part.bytes || current != disk || capacity.members(6) != 2) return false;
    std::cout << "Parallel folder: 2 members under a shared 6-slot limit, out-of-order receipts, cancelled and resumed only missing file\n";
    return true;
}

bool recoverTree(const accounts::UploadItem& item) {
    using namespace accounts;
    const auto rootName = item.remoteRoot.empty() ? uploadBaseName(item.source) : item.remoteRoot;
    for (std::size_t cutoff = 1; cutoff <= item.tree.size(); ++cutoff) {
        std::map<std::uint64_t, tree::Member> cloud;
        UploadReceipts disk, current;
        mb2::core::StopSource shutdown;
        std::size_t writes = 0;
        std::int64_t transferred = 0;
        bool failure = false;
        const auto inspect = [&](std::uint64_t handle) -> std::optional<tree::Member> {
            if (!cloud.contains(handle)) return {};
            return cloud.at(handle);
        };
        const auto publish = [&](const UploadTreeEntry& entry, std::uint64_t parent, std::int64_t base) {
            AccountUploadResult reply{{AccountStatus::success}};
            if (base != transferred) failure = true;
            const auto handle = 100 + writes++;
            const auto name = entry.relative.empty() ? rootName : uploadBaseName(entry.relative);
            const auto kind = entry.directory ? RemoteNodeKind::folder : RemoteNodeKind::file;
            reply.node = RemoteNode{handle, kind, name, entry.part.bytes};
            if (parent != 42) ++cloud.at(parent).children;
            cloud.emplace(handle, tree::Member{*reply.node, parent, true, 0});
            if (!entry.directory) transferred += entry.part.bytes;
            reply.disposition = UploadDisposition::published;
            return reply;
        };
        const auto record = [&](std::size_t index, std::uint64_t id) {
            if (index != disk.size()) failure = true;
            disk.push_back(id);
            if (disk.size() == cutoff) shutdown.request_stop();
        };
        const auto run = [&](std::uint64_t parent, mb2::core::StopToken stop = {}) {
            return tree::upload(item.source, item.tree, item.part.bytes, parent, current, record, inspect, publish, stop, {}, item.remoteRoot);
        };
        const auto partial = run(42, shutdown.get_token());
        if (partial.result.status != AccountStatus::cancelled || partial.disposition == UploadDisposition::published ||
            disk.size() != cutoff || writes != cutoff || current != disk) return false;
        current = disk;
        const auto before = cloud;
        const auto rejected = [&] {
            auto result = run(42);
            cloud = before;
            return result.treeConflict && writes == cutoff && current == disk &&
                   result.disposition != UploadDisposition::published;
        };
        if (!run(44).treeConflict || writes != cutoff) return false;
        cloud.at(100).owned = false;
        if (!rejected()) return false;
        cloud.at(100).children++; // Unrelated content must never become part of a public link.
        if (!rejected()) return false;
        cloud.at(disk.back()).node.displayName += "-renamed";
        if (!rejected()) return false;
        cloud.at(disk.back()).node.handle += 50;
        if (!rejected()) return false;
        cloud.at(disk.back()).parent = 73;
        if (!rejected()) return false;
        cloud.erase(disk.back());
        if (!rejected()) return false;
        if (!item.tree[cutoff - 1].directory) {
            ++cloud.at(disk.back()).node.bytes;
            if (!rejected()) return false;
        }
        const auto done = run(42);
        if (failure || done.disposition != UploadDisposition::published || !done.node || done.node->handle != 100 ||
            done.bytes != item.part.bytes || transferred != item.part.bytes || disk.size() != item.tree.size() ||
            writes != item.tree.size() || current != disk) return false;
        // A crash between final verification and dismissing the job needs zero new writes.
        if (run(42).disposition != UploadDisposition::published || writes != item.tree.size()) return false;
        cloud.at(100).children++;
        if (!run(42).treeConflict || writes != item.tree.size()) return false;
    }
    UploadReceipts current;
    int writes = 0;
    const auto failed = tree::upload(item.source, item.tree, item.part.bytes, 42, current,
        [](auto, auto) { throw std::runtime_error("full"); },
        [](auto) -> std::optional<tree::Member> { return {}; },
        [&](const auto&, auto, auto) {
            ++writes;
            AccountUploadResult reply{{AccountStatus::success}};
            reply.node = RemoteNode{55, RemoteNodeKind::folder, rootName, 0};
            reply.disposition = UploadDisposition::published;
            return reply;
        }, {}, {}, item.remoteRoot);
    return failed.receiptFailed && writes == 1 && current == UploadReceipts{55} &&
           failed.disposition != UploadDisposition::published && failed.result.status != AccountStatus::success;
}

bool canonicalUploads() {
    using namespace accounts;
    CacheFixture cache;
    if (cache.path.empty()) return false;
    const auto root = cache.path / fs::path{u8"A\u0301lbum"};
    const auto branch = root / fs::path{u8"Dia\u0301rio"};
    const auto original = branch / fs::path{u8"Cafe\u0301.mkv"};
    const auto other = cache.path / "another" / fs::path{u8"Caf\u00e9.mkv"};
    fs::create_directories(branch);
    fs::create_directories(other.parent_path());
    std::ofstream(original) << "1234";
    std::ofstream(other) << "5678";
    const std::string name = "Caf\xc3\xa9.mkv";
    const std::string album = "\xc3\x81lbum";
    // The local path must still reference the decomposed name. MEGA returns NFC.
    if (uploadBaseName(original) != name || uploadBaseName(root) != album) return false;
    auto folder = prepareUploads(inspectUploads({root}));
    if (folder.error != PlanError::none || folder.items.size() != 1 || folder.items[0].source != root ||
        folder.items[0].tree.size() != 3 || root / folder.items[0].tree[2].relative != original ||
        !uploadSelectionUnchanged(folder.items[0]) || !recoverTree(folder.items[0])) return false;
    auto parts = prepareUploadParts(inspectUploads({original}), 2, 0);
    if (parts.error != PlanError::none || parts.items.size() != 2 || parts.items[0].source != original ||
        parts.items[0].remoteDirectory != name || !uploadSelectionUnchanged(parts.items[0])) return false;
    const auto pair = inspectUploads({original, other});
    if (pair.error != PlanError::none || prepareUploads(pair).error != PlanError::conflict ||
        prepareUploadParts(pair, 2, 0).error != PlanError::conflict) return false;
    const auto lookup = [&](std::uint64_t handle) -> std::optional<tree::Member> {
        return tree::Member{{handle, RemoteNodeKind::file, name, 4}, 42, true, 0};
    };
    if (tree::recoverFile(75, 42, "Cafe\xcc\x81.mkv", 4, lookup, {}).disposition != UploadDisposition::published)
        return false;
    // Simulate a manifest restored on a filesystem that can store both spellings.
    auto entries = folder.items[0].tree;
    entries.push_back(entries.back());
    entries.back().relative.replace_filename(other.filename());
    UploadReceipts receipts;
    int writes = 0;
    const auto attempt = tree::upload(root, entries, 8, 42, receipts, {}, lookup,
        [&](const UploadTreeEntry&, std::uint64_t, std::int64_t) {
            ++writes;
            return AccountUploadResult{{AccountStatus::invalidInput}};
        }, {}, {});
    return writes == 0 && receipts.empty() && attempt.disposition == UploadDisposition::none;
}

bool folderUpload() {
    using namespace accounts;
    CacheFixture cache;
    if (cache.path.empty()) return false;
    const auto root = cache.path / fs::path{u8"Álbum"};
    const auto branch = root / "z";
    fs::create_directories(branch / "empty");
    fs::create_directories(root / "vacant");
    std::ofstream(branch / "b") << "1234";
    std::ofstream(branch / "c") << "56";
    std::ofstream(root / "a") << "abc";
    const std::vector<UploadTarget> small{{"b", 20, 3, false}, {"a", 10, 6, false}, {"x", 30, 99, true}};
    const std::vector<UploadTarget> whole{{"b", 20, 10, false}, {"a", 10, 6, false}};
    if (planUploads({root}, small, 0).error != PlanError::capacity) return false;
    auto selection = inspectUploads({root, root});
    if (selection.error != PlanError::none || selection.bytes != 9 || selection.files != 3 ||
        selection.folders != 4 || selection.sources.size() != 1) return false;
    // Selection order follows the inspected tree, not the platform's
    // enumeration order. Excluding b changes the largest branch and its target.
    std::vector<bool> keep{true};
    for (const auto& group : selection.sources.front().branches)
        for (const auto& e : group.entries) keep.push_back(e.relative.filename() != "b");
    std::ofstream(root / "late.txt") << "not reviewed";
    const auto subset = filterUploads(selection, keep);
    if (subset.error != PlanError::none || subset.files != 2 || subset.folders != 4 ||
        subset.bytes != 5 || subset.sources.front().branches.front().bytes != 3) return false;
    const auto complete = allocateUploads(subset, small, 0);
    if (complete.error != PlanError::none || complete.items.size() != 1 || complete.items[0].target != 1 ||
        complete.items[0].part.bytes != 5 || complete.items[0].tree.size() != 6 ||
        !uploadSelectionUnchanged(complete.items.front())) return false;
    for (const auto& node : complete.items.front().tree)
        if (node.relative.filename() == "b" || node.relative.filename() == "late.txt") return false;
    const auto distributed = allocateUploads(subset, {{"a", 10, 3, false}, {"b", 20, 2, false}},
                                               0, {}, Allocation::splitFolder);
    if (distributed.error != PlanError::none || distributed.items.size() != 3 ||
        distributed.items[0].source != root / "a" || distributed.items[0].target != 0 ||
        distributed.items[1].source != branch || distributed.items[1].target != 1 ||
        distributed.items[1].part.bytes != 2 || distributed.items[1].tree.size() != 3 ||
        distributed.items[2].source != root / "vacant") return false;
    auto named = subset;
    named.remoteRoot = "Viajes 2026";
    const auto album = allocateUploads(named, small, 0, {}, Allocation::singleAccount, 0, "/Fotos");
    if (album.items.size() != 1 || album.items.front().source != root ||
        album.items.front().remoteDirectory != "Fotos" || album.items.front().remoteRoot != named.remoteRoot ||
        !recoverTree(album.items.front())) return false;
    const auto namedParts = allocateUploads(named, small, 0, {}, Allocation::splitFolder, 0, "/Fotos/");
    if (namedParts.items.size() != 3) return false;
    for (const auto& job : namedParts.items)
        if (job.remoteDirectory != "Fotos/Viajes 2026" || !job.remoteRoot.empty()) return false;
    for (const auto& name : {std::string{".."}, std::string{"path/name"}, std::string(256, 'x')}) {
        named.remoteRoot = name;
        if (prepareUploads(named, false).error != PlanError::unreadable ||
            prepareUploads(named, true).error != PlanError::unreadable) return false;
    }
    auto invalid = keep;
    invalid[1] = false;
    if (filterUploads(selection, invalid).error == PlanError::none ||
        filterUploads(selection, {}).error == PlanError::none ||
        filterUploads(selection, std::vector<bool>(keep.size(), false)).error == PlanError::none) return false;
    mb2::core::StopSource interrupted;
    interrupted.request_stop();
    if (filterUploads(selection, keep, interrupted.get_token()).error != PlanError::cancelled) return false;
    const auto mixed = inspectUploads({root, root / "a"});
    std::vector<bool> last(mixed.files + mixed.folders, false);
    last.back() = true;
    const auto singleFile = filterUploads(mixed, last);
    if (singleFile.sources.size() != 1 || singleFile.folders || singleFile.files != 1 ||
        prepareUploadParts(singleFile, 2, 2).items.size() != 1) return false;
    fs::remove(root / "late.txt");
    const auto joined = allocateUploads(std::move(selection), whole, 0);
    if (joined.error != PlanError::none || joined.items.size() != 1 || joined.items[0].target != 0 ||
        joined.items[0].tree.size() != 7 || joined.items[0].part.bytes != 9) return false;
    for (auto path : {"", "/", "2026", "2026/", "/Cámara/2026/", "A/B/C"})
        if (!validUploadPath(path)) return false;
    for (auto path : {".", "/..", "A//B", "//", "///", "A//", "A/../B", "A/./B", "A/B.", "A/NUL",
                      "A/B ", "A/?", "A\\B", "A/B\n"})
        if (validUploadPath(path)) return false;
    if (validUploadDirectory("/a") || validUploadDirectory("a/") ||
        validUploadDirectory(std::string(4097, 'a'))) return false;
    const auto extra = cache.path / "Other";
    fs::create_directory(extra);
    std::ofstream(extra / "a") << "0";
    auto grouped = [&](const char* path) {
        return allocateUploads(inspectUploads({root, extra}), whole, 0, {}, Allocation::splitFolder, 0, path);
    };
    const auto both = grouped("/");
    if (both.items.size() != 4 || both.items[0].remoteDirectory != "Álbum" ||
        both.items[3].remoteDirectory != "Other" || grouped("Shared").error != PlanError::conflict ||
        grouped("../unsafe").error != PlanError::unreadable) return false;
    const auto custom = allocateUploads(inspectUploads({root}), whole, 0, {}, Allocation::splitFolderOneAccount,
                                        0, "/Fotos/2026/");
    if (custom.items.size() != 3 || custom.items[2].remoteDirectory != "Fotos/2026") return false;
    const auto children = planUploads({root}, small, 0, {}, Allocation::splitFolder);
    if (children.error != PlanError::none || children.items.size() != 3 ||
        children.items[1].remoteDirectory != "Álbum" || children.items[0].source != branch || children.items[0].target != 1 ||
        children.items[0].tree.size() != 4 || children.items[0].part.bytes != 6 ||
        children.items[1].source != root / "a" || children.items[1].target != 0 ||
        !children.items[1].tree.empty() || children.items[1].part.sourceBytes != 3 ||
        children.items[2].source != root / "vacant" || children.items[2].tree.size() != 1 ||
        children.items[2].part.bytes != 0) return false;
    for (const auto& item : children.items) if (!uploadSelectionUnchanged(item)) return false;
    const auto kept = planUploads({root}, whole, 0, {}, Allocation::splitFolderOneAccount);
    if (kept.items.size() != 3 || kept.items[0].target || kept.items[1].target || kept.items[2].target ||
        planUploads({root}, small, 0, {}, Allocation::splitFolderOneAccount).error != PlanError::capacity ||
        planUploads({root / "vacant"}, small, 0, {}, Allocation::splitFolder).items.size() != 1)
        return false;
    const auto split = planUploads({root}, small, 0, {}, Allocation::distributeBranches);
    if (split.error != PlanError::none || split.items.size() != 2 || split.items[0].target != 1 ||
        split.items[0].part.bytes != 6 || split.items[1].target != 0 || split.items[1].part.bytes != 3)
        return false;
    const auto single = planUploads({branch / "b", root / "a"}, whole, 0, {}, Allocation::singleAccount);
    if (single.items.size() != 2 || single.items[0].target != 0 || single.items[1].target != 0) return false;
    const auto blocked = planUploads({root}, {{"a", 1, 5, false}, {"b", 2, 5, false}}, 0, {},
                                    Allocation::distributeBranches);
    if (blocked.error != PlanError::capacity || !blocked.items.empty()) return false;
    std::map<fs::path, std::uint64_t> created;
    for (const auto& item : split.items) {
        created.clear();
        bool empty = false;
        const auto visit = [&](const UploadTreeEntry& entry, std::uint64_t parent) -> std::optional<std::uint64_t> {
            if (entry.relative.empty() ? parent != 42 : created.at(entry.relative.parent_path()) != parent)
                return {};
            if (entry.relative == fs::path("z") / "empty") empty = true;
            if (entry.relative.parent_path() == "z" && item.target != 1) return {};
            return created[entry.relative] = 100 + created.size();
        };
        if (!walkUploadTree(root, item.tree, 42, {}, visit) || (item.target == 1 && !empty)) return false;
    }
    if (!recoverPublishedFile() || !recoverTree(joined.items.front()) || !parallelTree(joined.items.front())) return false;
    for (const auto& item : split.items) if (!recoverTree(item)) return false;
    std::cout << "Recovered nested and distributed folders at every entry boundary, including replaced, moved and extra nodes.\n";
    const auto empty = planUploads({root / "vacant"}, small, 0);
    if (empty.items.size() != 1 || empty.items[0].tree.size() != 1 || !recoverTree(empty.items[0])) return false;
    mb2::core::StopSource stop;
    int visited = 0;
    const auto cancel = [&](const auto&, auto) { ++visited; stop.request_stop(); return 55; };
    if (walkUploadTree(root, joined.items[0].tree, 42, stop.get_token(), cancel) || visited != 1 ||
        planUploads({root}, whole, 0, stop.get_token()).error != PlanError::cancelled) return false;
    std::ofstream(branch / "c", std::ios::app) << "7";
    if (walkUploadTree(root, joined.items[0].tree, 42, {}, [](const auto&, auto) { return 55; })) return false;
    std::error_code ec;
    fs::create_directory_symlink(branch, root / "alias", ec);
    return ec || planUploads({root}, whole, 0).error == PlanError::unreadable;
}

bool uploadDirectories() {
    using namespace accounts;
    std::map<std::pair<std::uint64_t, std::string>, std::uint64_t> folders{{{5, "Music"}, 8}};
    const auto lookup = [&](auto id, const auto& name) -> UploadFolderResult {
        if (name == "Conflict") return {{AccountStatus::sdkError}};
        const auto it = folders.find({id, name});
        if (it == folders.end()) return {{AccountStatus::success}};
        return {{AccountStatus::success}, it->second};
    };
    const auto create = [&](auto id, const auto& name) -> UploadFolderResult {
        const auto handle = 9 + folders.size();
        folders.emplace(std::pair{id, name}, handle);
        return {{AccountStatus::success}, handle, true};
    };
    const auto ensure = [&](std::string_view path) { return drive::ensureDirectory(5, path, {}, lookup, create); };
    const auto first = ensure("Music/Live/2026");
    const auto again = ensure("Music/Live/2026");
    if (first.result.status != AccountStatus::success || first.handle != 11 || !first.created ||
        again.handle != first.handle || again.created || folders.size() != 3 ||
        folders.at({8, "Live"}) != 10 || folders.at({10, "2026"}) != 11) return false;
    const auto partial = ensure("New/Conflict/Skipped");
    if (partial.result.status != AccountStatus::sdkError || !partial.created || partial.handle ||
        ensure("Rejected/../Root").result.status != AccountStatus::invalidInput || folders.size() != 4) return false;
    const auto race = drive::ensureDirectory(5, "Changed", {}, lookup,
        [](auto, const auto&) -> UploadFolderResult { return {{AccountStatus::success}, 6, true}; });
    return !race.handle && race.created && race.result.status == AccountStatus::invalidState;
}

bool protectedSource() {
#ifdef _WIN32
    using namespace accounts;
    using Clock = std::chrono::steady_clock;
    CacheFixture cache;
    if (cache.path.empty()) return false;
    const auto path = cache.path / "movie.mkv";
    const auto staging = cache.path / "unused";
    UploadCheckpoints store;
    store.save = [](const auto&, auto) {};
    fs::path input;
    const auto prepare = [&](FileReader& source, UploadCheckpointKey& scope, mb2::core::StopToken stop = {}) {
        return prepareUploadSource(source.get(), path, staging, 0, scope.size, stop,
                                   Clock::now() + 2s, store, scope, input);
    };
    std::ofstream(path, std::ios::binary) << "ABCD";
    auto file = openUploadSource(path);
    UploadCheckpointKey first{0, 7, 4};
    if (prepare(file, first) != CopyStatus::success || input != path ||
        fs::exists(staging) || !std::ifstream(input, std::ios::binary) ||
        std::ofstream(path, std::ios::binary | std::ios::app)) return false;
    mb2::core::StopSource cancel;
    cancel.request_stop();
    auto again = first;
    if (prepare(file, again, cancel.get_token()) != CopyStatus::stopped) return false;
    file.reset();
    file = openUploadSource(path);
    if (prepare(file, again) != CopyStatus::success || first.digest != again.digest) return false;
    store.hasContentDigest = [] { return true; };
    UploadDigest hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>("ABCD"), 4);
    if (prepare(file, again) != CopyStatus::success || again.nativeVersion ||
        again.digest != hash || fs::exists(staging)) return false;
    store.hasContentDigest = {};
    file.reset();
    const auto stamp = fs::last_write_time(path);
    std::ofstream(path, std::ios::binary) << "AXCD";
    fs::last_write_time(path, stamp);
    file = openUploadSource(path);
    if (prepare(file, again) != CopyStatus::success || again.digest == first.digest) return false;
    file.reset();
    if (!first.nativeVersion) {
        std::cout << "Source checked with content hash. No native file version on test volume.\n";
        return true;
    }
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD returned{};
    LARGE_INTEGER size{};
    size.QuadPart = 14459751923LL;
    const bool sparse = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr) &&
        SetFilePointerEx(handle, size, nullptr, FILE_BEGIN) && SetEndOfFile(handle);
    CloseHandle(handle);
    if (!sparse) return false;
    UploadCheckpointKey big{0, 7, size.QuadPart};
    const auto start = Clock::now();
    file = openUploadSource(path);
    if (prepare(file, big) != CopyStatus::success || !big.nativeVersion || input != path ||
        _ftelli64(file.get()) != 0 || fs::exists(staging) || fs::file_size(path) != 14459751923ULL) return false;
    std::cout << "Direct sparse 14459751923 bytes prepared in "
              << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count()
              << " us without staging.\n";
#endif
    return true;
}

bool liveUploadSlots() {
    using namespace accounts;
    auto pool = std::make_shared<mb2::core::SlotBudget>(6);
    constexpr auto big = 14459751923LL;
    detail::WsUploadWindow a(pool, 6, big), b(pool, 6, big), c(pool, 1, big);
    int ac = 0, bc = 0, cc = 0, calls = 0;
    auto poll = [&](auto& item, int& count, bool paused = false) {
        const bool available = item.poll(paused, [&](int n) { count = n; ++calls; });
        return available == (count > 0) ? count : -1;
    };
    bc = 6; // Before its first poll the UI shows the requested limit.
    if (poll(a, ac) != 6 || poll(a, ac) != 6 || calls != 1 || poll(b, bc) || calls != 2 ||
        poll(a, ac) != 3 || poll(b, bc) != 3 || poll(c, cc) || poll(b, bc) != 2 ||
        poll(c, cc) != 1 || poll(a, ac, true) || poll(b, bc) != 5) return false;
    pool->setLimit(1);
    if (poll(c, cc) || poll(b, bc) != 1 || poll(a, ac) || poll(b, bc) || poll(a, ac) != 1) return false;
    pool->setLimit(32);
    if (poll(b, bc) != 6 || poll(a, ac) != 6 || poll(c, cc) != 1) return false;
    for (const int count : {1, 2, 3, 4, 6}) {
        auto budget = std::make_shared<mb2::core::SlotBudget>(6);
        std::vector<std::unique_ptr<detail::WsUploadWindow>> files;
        std::array<int, 6> grants{};
        for (int i = 0; i < count; ++i)
            files.emplace_back(std::make_unique<detail::WsUploadWindow>(pool, 6, big, budget));
        for (int pass = 0; pass < 4; ++pass)
            for (int i = 0; i < count; ++i) poll(*files[i], grants[i]);
        for (int i = 0; i < count; ++i)
            if (grants[i] != 6 / count + int(i < 6 % count)) return false;
    }
    detail::WsUploadWindow small(pool, 20, 200);
    int limit = 0;
    if (poll(small, limit) != 1) return false;
    {
        auto global = std::make_shared<mb2::core::SlotBudget>(32);
        std::vector<std::unique_ptr<detail::WsUploadWindow>> windows;
        for (int group = 0; group < 3; ++group) {
            for (int i = 0; i < 6; ++i)
                windows.emplace_back(std::make_unique<detail::WsUploadWindow>(global, 6, 8 * 1048576));
        }
        std::array<int, 18> grants{};
        auto check = [&](int cap, bool pauseMiddle) {
            global->setLimit(cap);
            for (int round = 0; round < 4; ++round) {
                for (std::size_t i = 0; i < windows.size(); ++i)
                    windows[i]->poll(pauseMiddle && i / 6 == 1, [&](int n) { grants[i] = n; });
            }
            int total = 0;
            for (int group = 0; group < 3; ++group) {
                int sum = 0;
                for (int i = 0; i < 6; ++i) sum += grants[group * 6 + i];
                if (sum > 36 || (pauseMiddle && group == 1 && sum != 0)) return false;
                total += sum;
            }
            return total == std::min(cap, pauseMiddle ? 72 : 108);
        };
        if (!check(32, false) || !check(32, true) || !check(100, false) || !check(4, false) ||
            !check(1, false) || !check(32, false)) return false;
        // A single large folder can now use all 32 global slots. The
        // standalone video competes for the same budget, even on live edits.
        windows.resize(6);
        for (int pass = 0; pass < 4; ++pass)
            for (int i = 0; i < 6; ++i) poll(*windows[i], grants[i]);
        for (int i = 0; i < 6; ++i) if (grants[i] != (i < 2 ? 6 : 5)) return false;
        detail::WsUploadWindow loose(global, 6, big);
        int looseGrant = 0;
        for (int cap : {32, 7, 3, 32}) {
            global->setLimit(cap);
            for (int pass = 0; pass < 4; ++pass) {
                for (int i = 0; i < 6; ++i) poll(*windows[i], grants[i]);
                poll(loose, looseGrant);
            }
            int total = looseGrant;
            for (int i = 0; i < 6; ++i) total += grants[i];
            if (total != cap || (cap >= 7 && looseGrant < 1)) return false;
        }
        std::cout << "Three folder windows: 18 parallel files, independent pause, live caps 4/1/32 passed\n";
    }
    using P = UploadEvent::Phase;
    UploadRecovery policy;
    std::vector<P> events;
    policy.trace = [&](UploadEvent e) { events.push_back(e.phase); };
    const auto now = std::chrono::steady_clock::now();
    detail::UploadActivity log(now);
    log.position = 42;
    log.sample(now + 1s, false, policy);
    log.sample(now + 30s, true, policy);
    log.error = -3;
    log.sample(now + 31s, false, policy);
    log.sample(now + 46s, false, policy);
    log.sample(now + 62s, false, policy);
    log.position = 43;
    log.sample(now + 63s, false, policy);
    return events == std::vector<P>{P::firstProgress, P::temporaryError, P::stalled, P::resumed};
}

bool batchUpload() {
    using namespace accounts;
    CacheFixture cache;
    if (cache.path.empty()) return false;
    const auto source = cache.path / "example.dat";
    const auto more = cache.path / "second.dat";
    std::ofstream(source, std::ios::binary) << "0123456789";
    std::ofstream(more, std::ios::binary) << "AB";
    const std::vector<UploadTarget> accountsList{
        {"b", 20, 6, false}, {"a", 10, 6, false}, {"c", 30, 100, true}, {"d", 20, 6, false}};
    auto result = planUploads({source, source, more}, accountsList, 4);
    if (result.error != PlanError::none || result.items.size() != 4 ||
        result.items[0].target != 1 || result.items[1].target != 0 ||
        result.items[2].target != 1 || result.items[3].target != 0 ||
        !result.items[3].part.suffix().empty()) return false;
    const std::vector<UploadTarget> lastOnly{{"a", 1, 2, false}};
    auto single = [&](int part) {
        return allocateUploads(inspectUploads({source}), lastOnly, 4, {}, Allocation::independent, part);
    };
    const auto last = single(3);
    for (auto [input, expected] : std::initializer_list<std::pair<const char*, const char*>>{
            {"/", "example.dat"}, {"", "example.dat"}, {"/Backups/Media", "Backups/Media/example.dat"},
            {"Backups/Media/", "Backups/Media"}}) {
        const auto selected = allocateUploads(inspectUploads({source}), lastOnly, 4, {},
                                              Allocation::independent, 3, input);
        if (selected.items.size() != 1 || selected.items.front().remoteDirectory != expected) return false;
    }
    if (!result.items[3].remoteDirectory.empty() || result.items[0].remoteDirectory != "example.dat") return false;
    if (last.error != PlanError::none || last.items.size() != 1 || last.items.front().part.count != 3 ||
        last.items.front().part.index != 3 || last.items.front().part.offset != 8 || last.items.front().part.bytes != 2 ||
        single(2).error != PlanError::capacity || single(4).error != PlanError::unreadable ||
        single(-1).error != PlanError::unreadable) return false;
    const auto blocked = planUploads({source}, accountsList, 0);
    if (blocked.error != PlanError::capacity || !blocked.items.empty() ||
        planUploads({source, more}, {{"a", 1, 10, false}, {"b", 1, 10, false}}, 0).error != PlanError::capacity ||
        planUploads({cache.path}, accountsList, 1).error != PlanError::unreadable) return false;
    if (planUploads({source}, accountsList, 5).items.size() != 2) return false;
#ifdef _WIN32
    std::FILE* input = nullptr;
    if (_wfopen_s(&input, source.c_str(), L"rb") != 0) return false;
#else
    std::FILE* input = std::fopen(source.c_str(), "rb");
#endif
    const auto closeFile = [](std::FILE* stream) { std::fclose(stream); };
    std::unique_ptr<std::FILE, decltype(closeFile)> file(input, closeFile);
    if (!input) return false;
    std::string joined;
    for (int i = 0; i < 3; ++i) {
        const auto& part = result.items[static_cast<std::size_t>(i)].part;
        if (part.suffix() != ".part" + std::to_string(i + 1) + "-3") return false;
        const auto output = cache.path / part.suffix();
        UploadDigest digest{}, expected{};
        if (copyUploadRange(input, output, part.offset, part.bytes, {},
                std::chrono::steady_clock::now() + 5s, &digest) != CopyStatus::success) return false;
        std::ifstream stream(output, std::ios::binary);
        const auto start = joined.size();
        joined.append(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        crypto_hash_sha256(expected.data(), reinterpret_cast<const unsigned char*>(joined.data() + start),
                           joined.size() - start);
        if (digest != expected) return false;
    }
    mb2::core::StopSource stop;
    stop.request_stop();
    return joined == "0123456789" && fs::file_size(source) == 10 &&
        planUploads({source}, accountsList, 4, stop.get_token()).error == PlanError::cancelled &&
        copyUploadRange(input, cache.path / "cancelled", 0, 4, stop.get_token(),
            std::chrono::steady_clock::now() + 5s) == CopyStatus::stopped &&
        !fs::exists(cache.path / "cancelled");
}
} // namespace

static bool slowUploads() {
    using Watch = accounts::detail::SlowUpload;
    Watch watch;
    auto minimum = std::make_shared<std::atomic<int>>(0);
    int reconnects = 0, attempts = 0;
    std::int64_t last = -1;
    accounts::UploadRecovery policy{minimum, [&](int n, std::int64_t rate) { attempts = n; last = rate; }};
    const auto at = [&](int seconds, bool pause = false, int cap = 0) {
        watch.sample(Watch::Clock::time_point{} + std::chrono::seconds{seconds}, pause, cap, policy,
                     [&] { ++reconnects; });
    };
    watch.progress(0, 1000000, true);
    at(0);
    at(30);
    *minimum = 1024;
    at(31);
    watch.progress(30720, 1000000, true);
    at(61); // exact threshold
    at(90);
    if (reconnects) return false;
    watch.progress(30750, 1000000, true);
    at(91);
    if (reconnects != 1 || attempts != 1 || last != 1) return false;
    at(120, true);
    at(121);
    at(151, false, 1024);
    at(181, false, 512);
    at(211);
    watch.inactive(); // SDK retry or quota wait between samples
    watch.progress(30750, 1000000, true);
    at(241);
    at(305); // machine slept
    *minimum = 2048;
    at(335);
    watch.progress(1000000, 1000000, true);
    at(365);
    watch.progress(1234, 1000000, true);
    at(395);
    *minimum = 0;
    at(425);
    if (attempts != 1) return false;
    *minimum = 512;
    for (int i = 0; i <= 20; ++i) at(455 + 30 * i);
    return reconnects == 10 && attempts == 10 && last == 0;
}

bool cancelledUploads()
{
    using namespace accounts::detail;
    using Clock = std::chrono::steady_clock;
    constexpr auto invalid = std::numeric_limits<std::uint64_t>::max();
    constexpr int incomplete = -13;
    struct Api {
        int calls = 0, tag = -1;
        void cancelTransferByTag(int value) { ++calls; tag = value; }
    } api;
    struct Client {
        int paused = -1, slots = 0, reconnects = 0, changes = 0;
        std::int64_t speed = 0;
        void pauseTransferByTag(int tag, bool value) { paused = value ? tag : -1; }
        void setMaxConnections(int, int n) { slots = n; ++changes; }
        bool setMaxUploadSpeed(std::int64_t n) { speed = n; return true; }
        void retryPendingConnections(bool, bool) { ++reconnects; }
    } client;
    UploadChannels group;
    UploadStopTarget first, second;
    second.started(29);
    UploadChannels::Channel<Client> a(group, client, first, 6), b(group, client, second, 6);
    a.grant(6);
    b.grant(3);
    b.reconcile(1, 32);
    const auto prior = b.window();
    if (prior != a.window() || prior->load() != 9 || client.slots != 32 || !a.setMaxUploadSpeed(400) || client.speed != 800) return false;
    a.pauseTransfers(true, 1);
    if (client.paused != -1) return false;
    first.started(17);
    a.grant(0);
    a.reconcile(1, 32);
    a.retryPendingConnections(true, false);
    if (client.changes != 1 || prior->load() != 3 || client.paused != 17 || client.reconnects || !b.setMaxUploadSpeed(400) || client.speed != 400)
        return false;
    a.pauseTransfers(false, 1);
    if (client.paused != -1 || second.tag() != 29) return false;
    {
        UploadChannels::Channel<Client> c(group, client, first, 6);
        for (int i = 0; i < 548; ++i) {
            c.grant(i % 7);
            c.reconcile(1, 32);
            if (prior->load() != 3 + i % 7 || client.changes != 1) return false;
        }
    }
    if (prior->load() != 3) return false;
    b.reconcile(1, 12);
    if (client.changes != 2 || client.slots != 12) return false;
    group.retire();
    if (prior->load()) return false;
    UploadChannels::Channel<Client> fresh(group, client, first, 6);
    fresh.grant(4);
    fresh.reconcile(1, 12);
    if (prior->load() || fresh.window()->load() != 4 || client.changes != 3) return false;
    try { b.check(); return false; } catch (const UploadChannels::Retired&) {}
    UploadStopTarget target;
    target.wake(api);
    target.started(19);
    target.finished();
    target.wake(api);
    if (api.calls) return false;
    target.started(31);
    target.wake(api);
    target.wake(api);
    if (api.calls != 1 || api.tag != 31) return false;

    struct Callback {
        bool cancelled = false;
        bool waited = false;
        std::optional<UploadTerminal> delivered;
        auto wait(Clock::time_point deadline, mb2::core::StopToken stop) {
            const auto time = deadline - Clock::now();
            waited = cancelled && !stop.stop_requested() && time > 0s && time <= 3s;
            return delivered;
        }
    };
    Callback listener;
    const auto settle = [&] {
        listener.cancelled = listener.waited = false;
        return settleUploadStop(listener, [&] { listener.cancelled = true; });
    };
    if (settle() || !listener.waited) return false;
    listener.delivered = UploadTerminal{incomplete, invalid, 3, 0, true, false};
    const auto cancelled = settle();
    if (!listener.waited || !cancelled || !cancelled->cancelledBeforePublication(3, invalid, incomplete)) return false;
    for (const auto& event : {UploadTerminal{0, 7, 3, 50, false, false},
                              UploadTerminal{incomplete, 7, 3, 0, true, false},
                              UploadTerminal{incomplete, invalid, 4, 0, true, false},
                              UploadTerminal{incomplete, invalid, 3, 0, true, true},
                              UploadTerminal{incomplete, invalid, 3, 0, false, false},
                              UploadTerminal{-1, invalid, 3, 0, true, false}}) {
        listener.delivered = event;
        const auto finished = settle();
        if (!listener.waited || !finished || finished->cancelledBeforePublication(3, invalid, incomplete)) return false;
    }
    return true;
}

int main() {
    if (!protectedSource() || !liveUploadSlots()) {
        std::cerr << "Direct upload protection or live upload budget failed.\\n";
        return 2;
    }
    if (!cancelledUploads()) {
        std::cerr << "Upload cancellation acknowledgement or publication race failed.\n";
        return 2;
    }
    if (!slowUploads()) {
        std::cerr << "Upload recovery bounds, settings or timing failed." << std::endl;
        return 2;
    }
    accounts::DriveDownloads downloads;
    if (downloads.authorize({}).state != accounts::DriveGrant::State::changed ||
        downloads.authorize({17, 7, 45, 99, "test", false}).state != accounts::DriveGrant::State::disconnected)
        return 2;
    if (!canonicalUploads()) {
        std::cerr << "MEGA canonical name, decomposed local path or duplicate detection failed.\n";
        return 2;
    }
    if (!folderUpload()) {
        std::cerr << "Folder allocation or hierarchy failed." << std::endl;
        return 2;
    }
    if (!batchUpload()) {
        std::cerr << "Upload planning, reservation or splitting failed." << std::endl;
        return 2;
    }
    if (!driveLinks()) {
        std::cerr << "Account link review or scope changed." << std::endl;
        return 2;
    }
    if (!rejectsBeforeSdk()) {
        std::cerr << "Account input, cancellation, or session-state contract failed.\n";
        return 1;
    }
    const auto proxy = [](const char* uri, const std::string& user, std::string_view password) {
        return std::make_shared<accounts::AccountProxy>(accounts::AccountProxy{
            *mb2::smartproxy::ProxyEndpoint::parse(uri), user, platform::Secret(std::as_bytes(std::span(password)))});
    };
    if (proxy("http://127.0.0.1:80", "", "unexpected")->valid() ||
        proxy("socks5h://localhost:9001", "name", "")->valid() ||
        proxy("socks5h://localhost:9001", "name", std::string(256, 'x'))->valid() ||
        !proxy("https://127.0.0.1:443", "", "")->valid() ||
        !proxy("socks4a://localhost:9001", "fixture", "")->valid() ||
        proxy("socks4a://localhost:9001", "fixture", "unexpected")->valid() ||
        proxy("socks5://localhost:9001", "", "")->valid() ||
        !handlesOfflineNativeRejection(proxy("https://localhost:9001", "fixture", "dummy")) ||
        !handlesOfflineNativeRejection(proxy("socks4a://localhost:9001", "fixture", "")) ||
        proxy("http://localhost:8080", "a\nb", "")->valid() ||
        !handlesOfflineNativeRejection() ||
        !handlesOfflineNativeRejection(proxy("http://127.0.0.1:9001", "", "")) ||
        !handlesOfflineNativeRejection(proxy("socks5h://[::1]:9001", "fixture", "dummy"))) {
        std::cerr << "The SDK offline account rejection did not return to a signed-out state.\n";
        return 1;
    }
    if (!uploadDirectories() || !rejectsFolderAndUploadWithoutAnAccount()) {
        std::cerr << "Account folder or upload preflight accepted invalid or unsigned input.\n";
        return 1;
    }
    return 0;
}
