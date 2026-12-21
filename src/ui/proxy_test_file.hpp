#pragma once
#include <QByteArray>
#include <QString>
#include <optional>

namespace mb2::desktop {
struct ProxyTestFile {
    static constexpr int size = 1024;
    static constexpr auto name = "smart_proxy_test_do_not_remove";
    QByteArray handle;
    QByteArray digest;

    static QByteArray contents();
    static std::optional<ProxyTestFile> parse(const QByteArray& link);
    static std::optional<ProxyTestFile> load(const QString& path);
    static bool save(const QString& path, const QByteArray& link);
};
} // namespace mb2::desktop
