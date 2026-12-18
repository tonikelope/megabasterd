#pragma once

#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <QUrl>
#include <functional>
#include "core/cancellation.hpp"
#include <utility>

class QNetworkRequest;

namespace mb2::desktop {

class DlcImporter final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)

public:
    using Lookup = std::function<QByteArray(const QNetworkRequest&, const QByteArray&, mb2::core::StopToken)>;
    DlcImporter();
    ~DlcImporter() override;
    bool busy() const { return busy_; }
    Q_INVOKABLE bool acceptsFiles(const QList<QUrl>& files) const;
    Q_INVOKABLE bool hasInline(const QString& draft) const;
    Q_INVOKABLE void start(const QList<QUrl>& files, const QString& draft);
    Q_INVOKABLE void cancel();
    static QString withoutContainers(QString draft);
#ifdef MB2_DESKTOP_TEST
    void setLookup(Lookup lookup) { lookup_ = std::move(lookup); }
#endif

signals:
    void busyChanged();
    void ready(const QString& draft);
    void failed(bool serviceUnavailable);

private:
    QThreadPool pool_;
    Lookup lookup_;
    mb2::core::StopSource stop_;
    bool busy_{};
};

} // namespace mb2::desktop
