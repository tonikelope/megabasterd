#pragma once
#include "platform/credential_store.hpp"
#include <QByteArray>
#include <future>
#include <QtTypes>
#include <QString>
#include <memory>

namespace mb2::mega_service { struct UploadVideo; }

namespace mb2::desktop {
// Only live results may hold the full public URL. The journal stores the decision, never the key.
struct UploadSummary {
    QString localPath, destination, account, handle;
    qint64 bytes = -1;
    QString diagnostic{};
    quint64 identity = 0; // Runtime only, kept out of the encrypted report format.
    std::shared_ptr<const mega_service::UploadVideo> video{};
    bool folder = false;
};

// Shared only while handing a terminal result from the journal to history.
// Complete on the storage worker, even when the GUI event loop is stopping.
struct UploadCommit {
    QByteArray id;
    std::promise<bool> stored;
};

struct UploadLink {
    quint64 identity{};
    quint64 node{};
    std::shared_ptr<const platform::Secret> url;
};
} // namespace mb2::desktop
