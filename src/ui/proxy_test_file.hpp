#pragma once
#include <QByteArray>
#include <QString>
#include <optional>

namespace mb2::desktop {
struct ProxyTestFile {
    static constexpr int size = 256;
    QByteArray handle;
    QByteArray digest;

    static QByteArray contents();
    static std::optional<ProxyTestFile> parse(const QByteArray& link);
};
} // namespace mb2::desktop
