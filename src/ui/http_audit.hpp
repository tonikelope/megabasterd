#pragma once
#include "../core/network_audit.hpp"
#include <QNetworkReply>
#include <QNetworkProxy>

namespace mb2::audit {
inline void monitor(QNetworkReply* reply, Service service) {
    const auto op = static_cast<int>(reply->operation());
    event(service, op);
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, service, op] {
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        event(service, op, status ? status : -static_cast<int>(reply->error()), true);
    });
}
}
