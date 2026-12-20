#pragma once
#include "platform/credential_store.hpp"
#include <QString>
#include <QByteArray>

class QSettings;

namespace mb2::desktop::profile {
struct Request {
    QString file;
    bool saving = false;
    platform::Secret password;
    QByteArray results;
};

// Called only after desktop writers have stopped, under the instance lock.
bool run(const Request& request, const QString& root, QSettings& settings);
bool selfTest(const QString& fixtures);
#if defined(_WIN32) && defined(MB2_DESKTOP_TEST)
bool legacyReferences(const QString& root, QSettings& settings);
#endif
}
