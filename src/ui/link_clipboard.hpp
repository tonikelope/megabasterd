#pragma once

#include "core/cancellation.hpp"
#include <memory>
#include <optional>
#include <QObject>
#include <QString>

namespace mb2::desktop {

inline const auto linkClipboardTag = QStringLiteral("application/x-megabasterd2-original");

class AppClipboard final : public QObject {
    Q_OBJECT
public:
    static AppClipboard& instance();
    // GUI thread only. A slower vault or SDK lookup must never overwrite
    // a later copy, including one made outside the app.
    struct Work {
        QString label;
        core::StopSource stop;
        // Only a job started by this operation may be interrupted explicitly.
        std::optional<core::StopSource> ownedJob;
    };
    using Request = std::shared_ptr<Work>;
    static Request beginWork(const QString& label);
    static Request beginRequest(const QString& label = {});
    static Request pending();
    static bool current(const Request& request);
    static void discard();
    static void cancelWork();
    static QString workLabel();
    static void describe(const Request& request, const QString& label);
    static void copy(const QString& text, const QString& feedback = {}, bool notify = true);
    static void copyPublicLinks(const QString& text, qsizetype count = 1);

signals:
    void invalidated();
    void workChanged();
    void copied(const QString& feedback);
};

} // namespace mb2::desktop
