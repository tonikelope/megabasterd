#include "upload_previews.hpp"
#include "video_metadata.hpp"

#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QSet>
#include <algorithm>

namespace mb2::desktop {
namespace {

QString pathString(const std::filesystem::path& file)
{
    return QString::fromStdU16String(file.u16string());
}

QImage sourceImage(const QString& path, const QString& name, core::StopToken stop)
{
    if (video::likelyVideo(name))
        return QImage::fromData(video::previewFrame(path, name, stop), "PNG");

    auto extension = name.sliced(name.lastIndexOf(u'.') + 1).toLower();
    if (extension == "jpg" || extension == "jpe") extension = "jpeg";
    static const QSet<QString> formats{"jpeg", "png", "gif", "webp", "bmp"};
    if (!formats.contains(extension)) return {};
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly) || input.size() < 12) return {};
    QImageReader reader(&input, extension.toLatin1());
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > 32768 || size.height() > 32768 ||
        qint64(size.width()) * size.height() > 64000000 || stop.stop_requested()) return {};
    if (size.width() > 1000 || size.height() > 1000) {
        const auto scaled = size.scaled(1000, 1000, Qt::KeepAspectRatio);
        if (scaled.isEmpty()) return {};
        reader.setScaledSize(scaled);
    }
    return reader.read();
}

bool saveJpeg(const QImage& pixels, const std::filesystem::path& path)
{
    // Do not carry GPS, comments, EXIF or other tags over to the SDK attributes.
    QImage clean(pixels.size(), QImage::Format_RGB32);
    if (clean.isNull()) return false;
    clean.fill(Qt::white);
    QPainter painter(&clean);
    painter.drawImage(0, 0, pixels);
    painter.end();
    QFile file(pathString(path));
    return file.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
           clean.save(&file, "JPEG", 87) && file.flush() && file.error() == QFile::NoError;
}

} // namespace

bool writeUploadPreviews(const std::filesystem::path& snapshot, std::string_view displayName,
                         const std::filesystem::path& thumbnail, const std::filesystem::path& preview,
                         core::StopToken stop)
{
    if (stop.stop_requested() || displayName.find('.') == std::string_view::npos) return false;
    auto image = sourceImage(pathString(snapshot), QString::fromUtf8(displayName.data(), displayName.size()), stop);
    if (image.isNull() || stop.stop_requested()) return false;
    if (image.width() > 1000 || image.height() > 1000)
        image = image.scaled(1000, 1000, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (image.isNull()) return false;
    const int side = std::min(image.width(), image.height());
    const auto square = image.copy((image.width() - side) / 2, (image.height() - side) / 2, side, side)
                             .scaled(200, 200, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return !square.isNull() && saveJpeg(square, thumbnail) && !stop.stop_requested() && saveJpeg(image, preview);
}

} // namespace mb2::desktop
