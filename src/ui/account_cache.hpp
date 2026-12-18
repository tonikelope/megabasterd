#pragma once

#include "mega/mega_account.hpp"

#include <QByteArray>
#include <QString>
#include <QList>
#include <QSet>
#include <algorithm>
#include <optional>
#include <memory>

namespace mb2::desktop::cache {
struct Summary {
    quint64 identity = 0;
    qint64 updated = 0, used = 0, capacity = 0;
    quint32 files = 0, folders = 0, links = 0;
    qint64 knownFree = -1;
    qint64 free() const { return used < 0 ? knownFree : std::max<qint64>(0, capacity - used); }
};
struct Imported {
    struct Node { QString path; bool folder; qint64 size; QString handle, link; };
    Summary info{0, 0, -1, -1};
    QList<Node> nodes;
};
struct Match {
    QString path;
    bool folder;
    qint64 bytes;
    QString handle{}, link{};
    quint64 sdkId = 0, parentId = 0;
    QString name{};
};
// Worker thread only. No account address, account password or public link key in this file.
struct Snapshot;
struct Location {
    QString directory;
    QByteArray id;
    std::shared_ptr<const Imported> imported{};
    std::shared_ptr<const Snapshot> memory{};
    bool persistent() const;
    bool valid() const { return memory || persistent(); }
    static Location temporary(const mega_service::MegaAccountSession::Storage& storage,
                              const mega_service::DriveSnapshot& tree, core::StopToken stop);
    QString fileName() const;
    std::optional<Summary> read() const;
    std::optional<Summary> replace(const mega_service::MegaAccountSession::Storage& storage,
                                   const mega_service::DriveSnapshot& tree, core::StopToken stop) const;
    std::optional<QList<Match>> find(const QString& name, const QSet<QByteArray>& publicIds,
                                     int limit, core::StopToken stop) const;
    bool erase() const;
};
} // namespace mb2::desktop::cache
