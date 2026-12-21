#pragma once
#include <QNetworkReply>

namespace mb2::desktop {
class MiscNetwork : public QObject {
public:
    using QObject::QObject;
    virtual QNetworkReply* get(const QNetworkRequest&);
    QNetworkReply* downloadHead(const QNetworkRequest&);
    QNetworkReply* head(const QNetworkRequest&);
    QNetworkReply* post(const QNetworkRequest&, const QByteArray&);
    bool proxied() const;
};
}
