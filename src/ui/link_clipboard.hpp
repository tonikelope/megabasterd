#pragma once

#include <QObject>
#include <QString>

namespace mb2::desktop {

inline const auto linkClipboardTag = QStringLiteral("application/x-megabasterd2-original");

class AppClipboard final : public QObject {
    Q_OBJECT
public:
    static AppClipboard& instance();
    static void copy(const QString& text, const QString& feedback = {}, bool notify = true);
    static void copyPublicLinks(const QString& text, qsizetype count = 1);

signals:
    void copied(const QString& feedback);
};

} // namespace mb2::desktop
