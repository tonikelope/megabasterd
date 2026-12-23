#pragma once

#include "mega/upload_plan.hpp"
#include <QTemporaryDir>
#include <QHash>
#include <QCache>
#include <QStringList>
#include <QByteArray>

namespace mb2::desktop::video {

inline constexpr qsizetype maxResponse = 2 * 1024 * 1024;

struct Metadata {
    QStringList labels;
    QString text;
    QString summary;
    double seconds = 0;
};

[[nodiscard]] bool likelyVideo(const QString& path);
[[nodiscard]] QString reportName(const QString& name);
[[nodiscard]] QString probeExecutable();
[[nodiscard]] QString uploadName(const mega_service::UploadItem& item);
[[nodiscard]] bool validReport(const mega_service::UploadItem& item);
QStringList labelsFromPrefix(const std::string& labels);
QString labelPrefix(const Metadata& info);
[[nodiscard]] mega_service::UploadVideoInfo snapshot(const Metadata& info);
[[nodiscard]] QString reportText(const mega_service::UploadVideoInfo& video);
using Reports = QHash<QString, mega_service::UploadVideoInfo>;
void addReports(mega_service::UploadPlan& plan, const Metadata& preview, core::StopToken stop, bool createText = true,
                const Reports& cached = {});
[[nodiscard]] QString stage(const mega_service::UploadItem& report, const QTemporaryDir& workspace);
[[nodiscard]] Metadata parse(const QString& fileName, const QByteArray& response);
[[nodiscard]] QByteArray previewFrame(const QString& snapshot, const QString& name, core::StopToken stop);
using HeaderCache = QCache<QString, Metadata>;
[[nodiscard]] Metadata read(const QString& source, core::StopToken stop, HeaderCache* headers = nullptr);

} // namespace mb2::desktop::video
