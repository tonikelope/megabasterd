#pragma once

#include "smartproxy/proxy_catalog.hpp"

#include <QMap>
#include <QSet>
#include <QStringList>

namespace mb2::desktop {
class MiscNetwork;

// Plain feed credentials exist only during parsing and use. Cached rows are sealed.
struct ProxySources {
    static constexpr int maxActiveRequests = 8;
    static constexpr std::int64_t firstRemote = std::int64_t{1} << 60;
    QMap<QString, QStringList> feeds;
    QMap<QString, QString> schemes;
    using Auth = QMap<QString, std::shared_ptr<const smartproxy::FeedCredential>>;
    QMap<QString, Auth> auth;
    QByteArray keyId;
    void retainLocalFeeds(const ProxySources& previous);
    QString directive(const QString& url) const;
    static bool validScheme(const QString& scheme);
    QSet<QString> excluded;
    int refreshMinutes = 60;
    int testConcurrency = 20;
    bool testBlocked = false;
    bool refreshOnStartup = true;
    bool blockFailedTests = true;
    static constexpr int minTimeout = 1;
    static constexpr int maxTimeout = 120;
    int connectSeconds = 15;
    int cooldownSeconds = 300;
    bool random = true;
    bool rotateAfterSuccess = false;
    bool required = false;
    bool directFirst = true;

    static ProxySources load(const QString& path);
    void save(const QString& path) const;
    static QStringList urls(std::string_view text, QMap<QString, QString>* schemes = nullptr);
    int refresh(core::StopToken stop);
    int refresh(core::StopToken stop, MiscNetwork& network);
    void appendTo(std::vector<smartproxy::CatalogEntry>& entries) const;
};

} // namespace mb2::desktop
