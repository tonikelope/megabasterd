#pragma once

#include "smartproxy/proxy_catalog.hpp"

#include <QMap>
#include <QSet>
#include <QStringList>

class QNetworkAccessManager;

namespace mb2::desktop {

// Only source URLs and anonymous endpoints go into the cache. Local credentials
// stay in the native credential store managed by ProxyCatalog.
struct ProxySources {
    static constexpr int maxActiveRequests = 8;
    static constexpr std::int64_t firstRemote = std::int64_t{1} << 60;
    QMap<QString, QStringList> feeds;
    QSet<QString> excluded;
    int refreshMinutes = 60;
    int testConcurrency = 20;
    bool testBlocked = false;
    int connectSeconds = 8;
    int cooldownSeconds = 300;
    bool random = true;
    bool rotateAfterSuccess = false;
    bool required = false;
    bool directFirst = true;

    static ProxySources load(const QString& path);
    void save(const QString& path) const;
    static QStringList urls(std::string_view text);
    int refresh(core::StopToken stop);
    int refresh(core::StopToken stop, QNetworkAccessManager& network);
    void appendTo(std::vector<smartproxy::CatalogEntry>& entries) const;
};

} // namespace mb2::desktop
