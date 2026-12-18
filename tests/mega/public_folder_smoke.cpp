#include "mega/folder_link.hpp"

#include <array>
#include <iostream>
#include <limits>
#include <string_view>

namespace folders = mb2::mega_service;

namespace {

using folders::PublicFolderStatus;
using namespace std::chrono_literals;

constexpr std::string_view modern = "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA";

bool linkGrammar() {
    const auto nested = folders::detail::parseFolderLink("https://mega.nz/#F!ABCDEFGH@QRSTUVWX!AAAAAAAAAAAAAAAAAAAAAA");
    if (!nested || nested->handle != "ABCDEFGH" || nested->key != "AAAAAAAAAAAAAAAAAAAAAA" ||
        nested->selectedHandle != "QRSTUVWX" || nested->selectedKind != folders::PublicFolderNodeKind::folder)
        return false;
    using folders::detail::inFolderSelection;
    const auto parent = [](std::uint64_t id) -> std::optional<std::uint64_t> {
        if (id == 8) return {};
        if (id == 9) return 10;
        if (id == 10) return 9;
        return id / 2;
    };
    if (!inFolderSelection(1, 2, false, 2, parent) || !inFolderSelection(1, 2, false, 11, parent) ||
        inFolderSelection(1, 2, false, 6, parent) || inFolderSelection(1, 2, false, 1, parent) ||
        inFolderSelection(1, 2, false, 8, parent) || inFolderSelection(1, 2, false, 10, parent) ||
        !inFolderSelection(1, 4, true, 4, parent) || inFolderSelection(1, 4, true, 5, parent))
        return false;
    constexpr std::array<std::string_view, 10> accepted{
        modern,
        "https://mega.app/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://www.mega.app/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA",
        "HTTPS://WWW.MEGA.NZ/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.co.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA/file/QRSTUVWX",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA/folder/QRSTUVWX",
        "https://mega.co.nz/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.co.nz/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA!QRSTUVWX",
        "https://mega.co.nz/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA?QRSTUVWX",
        "https://mega.nz/#F*QRSTUVWX!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA",
    };
    for (const auto link : accepted) {
        if (!folders::isPublicFolderLink(link)) {
            return false;
        }
    }

    constexpr std::array<std::string_view, 28> rejected{
        "https://mega.nz/#F!ABCDEFGH@!AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/#F!ABCDEFGH@QRSTUVWX!AAAAAAAAAAAAAAAAAAAAAA!ABCDEFGH",
        "https://mega.nz/#F*ABCDEFGH!ABCDEFGH@QRSTUVWX!AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/#F!ABCDEFGH@QR!TUVWX!AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/folder/ABCDEFGH@QRSTUVWX#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.app.invalid/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "",
        "mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "http://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz.evil.invalid/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz@evil.invalid/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://evil.invalid@mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz:443/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz//folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/./folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/folder/ABCDEFGH?anything#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/folder/ABCDE%2F#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/file/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/folder/ABCDEFGHA#AAAAAAAAAAAAAAAAAAAAAA",
        "https://mega.nz/folder/ABCDEFGH",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA=",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAA+",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA/file/QRSTUVWX/extra",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA/folder/",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA?QRSTUVWX",
        "https://mega.nz/#F!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA!",
        "https://mega.nz/#F*QRSTUVWX!ABCDEFGH!AAAAAAAAAAAAAAAAAAAAAA!QRSTUVWX",
        "https://mega.nz/folder/ABCDEFGH#AAAAAAAAAAAAAAAAAAAAAA\n",
    };
    for (const auto link : rejected) {
        if (folders::isPublicFolderLink(link)) {
            return false;
        }
    }
    constexpr std::string_view embeddedNull("https://mega.nz/\0folder/", 24);
    return !folders::isPublicFolderLink(embeddedNull);
}

bool rejectsBeforeSdk() {
    folders::MegaPublicFolderSession session("relative-cache");
    mb2::core::StopSource cancelled;
    cancelled.request_stop();

    const auto invalidHandle = std::numeric_limits<std::uint64_t>::max();
    const auto invalid = session.open("http://mega.nz/");
    const auto stopped = session.open(modern, cancelled.get_token());
    const auto noCache = session.open(modern);
    if (session.isOpen() || invalid.result.status != PublicFolderStatus::invalidLink ||
        invalid.root || stopped.result.status != PublicFolderStatus::cancelled || stopped.root ||
        noCache.result.status != PublicFolderStatus::invalidInput || noCache.root ||
        session.open(modern, {}, 0ms).result.status != PublicFolderStatus::invalidInput ||
        session.listChildren(0, 0, 0).result.status != PublicFolderStatus::invalidInput ||
        session.listChildren(0, 0, 513).result.status != PublicFolderStatus::invalidInput ||
        session.listChildren(0, std::numeric_limits<std::size_t>::max(), 1).result.status !=
            PublicFolderStatus::invalidInput ||
        session.listChildren(0, 0, 64).result.status != PublicFolderStatus::invalidState ||
        session.listChildren(0, 0, 64, cancelled.get_token()).result.status !=
            PublicFolderStatus::cancelled ||
        session.selectFile(invalidHandle).result.status != PublicFolderStatus::invalidInput ||
        session.selectFile(0).result.status != PublicFolderStatus::invalidState ||
        session.selectFile(0, cancelled.get_token()).result.status !=
            PublicFolderStatus::cancelled) {
        return false;
    }
    session.close();
    return !session.isOpen() &&
           session.listChildren(0, 0, 64).result.status == PublicFolderStatus::invalidState;
}

bool rejectsDownloadsBeforeSdk() {
    folders::MegaPublicFolderSession session("relative-cache");
    mb2::core::StopSource cancelled;
    cancelled.request_stop();
    const auto invalidHandle = std::numeric_limits<std::uint64_t>::max();
    bool progressCalled = false;
    const auto beforeOpen = session.downloadFile(
        0, "unused-staging", {}, 5s,
        [&progressCalled](const folders::DownloadProgress &) { progressCalled = true; });
    const auto beforeStart = session.downloadFile(0, "unused-staging", cancelled.get_token());
    const auto invalid = session.downloadFile(invalidHandle, "unused-staging");
    return beforeOpen.transfer.status == folders::Status::sdkError && !beforeOpen.sessionOpen &&
           beforeOpen.transfer.path.empty() && !progressCalled &&
           beforeStart.transfer.status == folders::Status::cancelled && !beforeStart.sessionOpen &&
           beforeStart.transfer.path.empty() &&
           invalid.transfer.status == folders::Status::invalidInput && !invalid.sessionOpen &&
           session.downloadFile(0, "unused-staging", {}, 0ms).transfer.status ==
               folders::Status::invalidInput;
}

} // namespace

int main() {
    if (!linkGrammar()) {
        std::cerr << "Public-folder HTTPS link grammar check failed.\n";
        return 1;
    }
    if (!rejectsBeforeSdk()) {
        std::cerr << "Public-folder preflight, cancellation, or session-state check failed.\n";
        return 1;
    }
    if (!rejectsDownloadsBeforeSdk()) {
        std::cerr << "Public-folder download preflight check failed.\n";
        return 1;
    }
    return 0;
}
