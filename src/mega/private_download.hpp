#pragma once

#include "mega/mega_account.hpp"
#include <map>
#include <mutex>

namespace mega {
class MegaApi;
class MegaNode;
}

namespace mb2::mega_service {

// Identifies the exact snapshot entry. A folder task represents an empty leaf.
struct DriveDownload {
    std::uint64_t identity = 0, parent = 0, handle = 0;
    std::int64_t size = 0;
    std::string name;
    bool folder = false;
};

struct DriveGrant {
    enum class State { disconnected, changed, file, emptyFolder };
    State state = State::disconnected;
    std::shared_ptr<mega::MegaNode> node{};
    AccountRoute route{};
};

// Short-lived authorization for one SDK transfer. A folder takes only
// getAccountAuth(). A public file uses fastLogin() in its own SDK instance.
// No persistent job or UI object owns either token.
struct PublicLinkGrant {
    std::uint64_t identity = 0;
    bool folder = false;
    AccountRoute route;
    std::shared_ptr<char> token;
    std::weak_ptr<const int> session;

    bool validFor(bool folderLink) const noexcept {
        return identity && folderLink == folder && token && *token && !session.expired();
    }
};

bool downloadSessionExpired(int sdkError) noexcept;

// The lock covers lookup and authorization only. SDK sessions unregister before
// logout or destruction. No worker holds a pointer to a live account after lookup.
class DriveDownloads {
public:
    DriveGrant authorize(const DriveDownload& source) const;
    PublicLinkGrant publicLink(std::uint64_t identity, bool folder) const;

private:
    friend class MegaAccountSession;
    struct Session {
        mega::MegaApi* api;
        AccountRoute route;
        // A re-login, even for the same identity, invalidates a folder worker.
        std::shared_ptr<const int> lifetime = std::make_shared<const int>(0);
    };
    mutable std::mutex mutex_;
    std::multimap<std::uint64_t, Session> sessions_;
    void attach(std::uint64_t identity, mega::MegaApi* api, const AccountRoute& route);
    void detach(std::uint64_t identity, mega::MegaApi* api);
};

FileResult downloadPrivateFile(const DriveGrant& grant, const std::filesystem::path& destination,
                               core::StopToken stop, DownloadProgressObserver observer,
                               TransferControl control, int connections, core::Bandwidth bandwidth);
} // namespace mb2::mega_service
