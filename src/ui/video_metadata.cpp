#include "video_metadata.hpp"
#include <map>
#include "mega/import_source.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>

namespace mb2::desktop::video {
namespace {

QString sourceName(const QString& path)
{
    static const QRegularExpression part(QStringLiteral(R"(\.part[0-9]+-[0-9]+$)"),
                                         QRegularExpression::CaseInsensitiveOption);
    return QFileInfo(path).fileName().remove(part);
}

// Match the entire suffix, including the total. Never borrow a header
// from another directory, another set size or a similarly named video.
QString firstVideoPart(const QString& path)
{
    static const QRegularExpression suffix(QStringLiteral(R"(\.part([1-9][0-9]{0,4})-([1-9][0-9]{0,4})\z)"),
                                           QRegularExpression::CaseInsensitiveOption);
    const auto match = suffix.match(path);
    if (!match.hasMatch() || !likelyVideo(path)) return {};
    const int count = match.captured(2).toInt();
    if (count < 2 || match.captured(1).toInt() > count) return {};
    auto first = path;
    first.replace(match.capturedStart(1), match.capturedLength(1), QStringLiteral("1"));
    return first;
}

QString resolution(int width, int height)
{
    // Match MegaDoctor's tiers, including cropped cinema frames and rotated recordings.
    constexpr std::array heights{144, 240, 360, 480, 576, 720, 1080, 1440, 2160};
    constexpr std::array widths{256, 426, 640, 854, 1024, 1280, 1920, 2560, 3840, 4096};
    const auto tier = [&](int size, const auto& standards) {
        if (size <= 0) return 0;
        if (size > standards.back()) return 2161;
        std::size_t best = 0;
        for (std::size_t i = 1; i < standards.size(); ++i)
            if (std::abs(size - standards[i]) <= std::abs(size - standards[best])) best = i;
        return heights[std::min(best, heights.size() - 1)];
    };
    int value = width <= 0 ? tier(height, heights) : tier(width, widths);
    if (width > 0 && height > 0) {
        const auto [low, high] = std::minmax(width, height);
        value = tier(low, heights);
        if (high <= 3LL * low) value = std::max(value, tier(high, widths));
    }
    if (!value) return {};
    return value > 2160 ? QStringLiteral("2160p+") : QString::number(value) + u'p';
}

QString hdr(const QJsonObject& stream)
{
    QString side;
    for (const auto& entry : stream.value("side_data_list").toArray())
        side += u' ' + entry.toObject().value("side_data_type").toString().toLower();
    if (side.contains("dovi") || side.contains("dolby vision")) return QStringLiteral("Dolby Vision");
    auto text = stream.value("color_transfer").toString().toLower();
    const auto tags = stream.value("tags").toObject();
    static const QRegularExpression relevant("colou?r|transfer|hdr|dolby|dovi|mastering|content light");
    for (auto it = tags.begin(); it != tags.end(); ++it) {
        const auto key = it.key().toLower();
        if (key.contains(relevant)) text += u' ' + key + u' ' + it.value().toString().toLower();
    }
    if (text.contains("arib-std-b67") || text.contains("hlg")) return QStringLiteral("HLG");
    if (text.contains("smpte2084") || text.contains("pq") || text.contains("hdr10") ||
        side.contains("mastering display") || side.contains("content light") || side.contains("dynamic hdr"))
        return QStringLiteral("HDR10");
    if (text.contains("dolby vision") || text.contains("dovi")) return QStringLiteral("Dolby Vision");
    return text.contains("hdr") ? QStringLiteral("HDR") : QString{};
}

QString line(QString value)
{
    static const QRegularExpression control(QStringLiteral(R"([\x00-\x1f\x7f\x{2028}\x{2029}\x{202A}-\x{202E}\x{2066}-\x{2069}])"));
    return value.replace(control, QStringLiteral(" ")).trimmed();
}

void details(QString& text, const QJsonObject& section)
{
    // Keep technical field names stable across locales. Never include ffprobe's full local path.
    for (auto it = section.begin(); it != section.end(); ++it) {
        if (it.key() == "filename" || it.value().isNull()) continue;
        const auto& value = it.value();
        QString field;
        if (value.isObject()) {
            if (it.key() == "disposition") {
                QStringList flags;
                const auto map = value.toObject();
                for (auto flag = map.begin(); flag != map.end(); ++flag)
                    if (flag.value().toInt()) flags << flag.key();
                field = flags.join(", ");
            } else if (it.key() != "tags") {
                field = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
            }
        } else if (value.isArray()) {
            field = QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
        } else field = value.toVariant().toString();
        if (!field.isEmpty()) text += line(it.key()) + QStringLiteral(" = ") + line(field) + u'\n';
    }
    const auto tags = section.value("tags").toObject();
    for (auto it = tags.begin(); it != tags.end(); ++it)
        text += QStringLiteral("TAG:") + line(it.key()) + QStringLiteral(" = ") + line(it.value().toString()) + u'\n';
}

} // namespace

bool likelyVideo(const QString& path)
{
    static const QSet<QString> extensions{
        "3g2","3gp","amv","asf","avi","divx","drc","f4v","flv","m2t","m2ts","m4v","mkv","mov","mp2",
        "mp4","mpe","mpeg","mpg","mpv","mts","mxf","nsv","ogm","ogv","qt","rm","rmvb","ts","vob","webm","wmv","y4m"};
    return extensions.contains(QFileInfo(sourceName(path)).suffix().toLower());
}

QString reportName(const QString& name)
{
    return sourceName(name).normalized(QString::NormalizationForm_C) + QStringLiteral(".txt");
}

// Generated companions share the same journal field. A TXT report always
// starts with [General], whereas a checksum is exactly 40 lowercase hex digits.
static bool isChecksum(const std::string& value)
{
    return value.size() == 40 && std::ranges::all_of(value, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

QString uploadName(const mega_service::UploadItem& item)
{
    if (item.remote) return QString::fromStdString(item.remote->info.name);
    if (!item.remoteRoot.empty()) return QString::fromStdString(mega_service::canonicalUploadName(item.remoteRoot));
    const auto source = QString::fromStdString(mega_service::uploadBaseName(item.source));
    if (isChecksum(item.generatedText)) return source + QStringLiteral(".sha1");
    return item.generatedText.empty() ? source + QString::fromStdString(item.part.suffix()) : reportName(source);
}

bool validReport(const mega_service::UploadItem& item)
{
    if (item.generatedText.empty()) return true;
    if (isChecksum(item.generatedText))
        return item.tree.empty() && !item.remote && item.remoteRoot.empty() && item.part.index == 1 &&
               item.part.count > 1 && item.part.offset == 0 &&
               mega_service::validUploadName(uploadName(item).toStdString());
    return item.tree.empty() && item.generatedText.size() <= static_cast<std::size_t>(maxResponse) &&
           item.generatedText.find('\0') == std::string::npos && item.generatedText.starts_with("[General]\n") &&
           likelyVideo(QString::fromStdU16String(item.source.filename().u16string())) &&
           mega_service::validUploadName(uploadName(item).toStdString());
}

QStringList labelsFromPrefix(const std::string& labels)
{
    if (labels.empty()) return {};
    const auto prefix = QString::fromStdString(labels);
    if (!prefix.startsWith('[') || !prefix.endsWith("] ")) return {};
    return prefix.mid(1, prefix.size() - 3).split("] [");
}

QString labelPrefix(const Metadata& info)
{
    return info.labels.isEmpty() ? QString{} : u'[' + info.labels.join(QStringLiteral("] [")) + QStringLiteral("] ");
}

mega_service::UploadVideoInfo snapshot(const Metadata& info)
{
    if (info.text.isEmpty() || info.text.size() > maxResponse) return {};
    const auto text = info.text.toUtf8();
    if (text.size() > maxResponse) return {};
    return std::make_shared<const mega_service::UploadVideo>(
        labelPrefix(info).toStdString(), qCompress(text, 1).toStdString());
}

QString reportText(const mega_service::UploadVideoInfo& video)
{
    if (!video) return {};
    const auto& bytes = video->compressedReport;
    return QString::fromUtf8(qUncompress(reinterpret_cast<const uchar*>(bytes.data()), static_cast<int>(bytes.size())));
}

void addReports(mega_service::UploadPlan& plan, const Metadata& preview, core::StopToken stop, bool createText, const Reports& cached)
{
    using namespace mega_service;
    if (plan.error != PlanError::none || plan.items.empty()) return;
    // Probe a split source only once, before it can be replaced by real parts.
    // Regular files without a preview need not wait for FFprobe to start uploading.
    std::map<std::filesystem::path, UploadVideoInfo> videos;
    HeaderCache headers(16 * 1024 * 1024);
    const auto selectedVideo = snapshot(preview);
    for (auto& item : plan.items) {
        if (item.remote || !item.tree.empty() || !item.generatedText.empty()) continue;
        const auto path = QString::fromStdU16String(item.source.u16string());
        if (selectedVideo) item.video = selectedVideo;
        else if (auto info = cached.value(path)) item.video = std::move(info);
        else if (const auto header = firstVideoPart(path); !header.isEmpty()) {
            // Capture before dispatch: part 1 may be deleted by its own upload.
            item.video = cached.value(header);
            if (!item.video) item.video = snapshot(read(path, stop, &headers));
        } else if (!createText && item.part.count > 1 && !stop.stop_requested()) {
            auto [entry, first] = videos.try_emplace(item.source);
            if (first) entry->second = snapshot(read(QString::fromStdU16String(item.source.u16string()), stop));
            item.video = entry->second;
        }
    }
    if (!createText) return;
    std::set<std::pair<std::string, QString>> names;
    std::int64_t remaining = std::numeric_limits<std::int64_t>::max();
    for (const auto& file : plan.items) {
        if (file.uploadBytes() < 0 || file.uploadBytes() > remaining) {
            plan = {PlanError::tooMany};
            return;
        }
        remaining -= file.uploadBytes();
        names.emplace(file.remoteDirectory, uploadName(file).toCaseFolded());
    }
    std::vector<UploadItem> entries;
    entries.reserve(plan.items.size());
    auto count = plan.items.size();
    std::int64_t reportSpace = 64LL * 1024 * 1024;
    for (auto& file : plan.items) {
        if (stop.stop_requested()) {
            plan = {PlanError::cancelled};
            return;
        }
        entries.push_back(std::move(file));
        auto& original = entries.back();
        if (original.remote || !original.tree.empty() || !original.generatedText.empty()) continue;
        const auto path = QString::fromStdU16String(original.source.u16string());
        if (!likelyVideo(path)) continue;
        // A selected TXT always wins. One report follows the first selected part, even across accounts.
        if (!names.emplace(original.remoteDirectory, reportName(path).toCaseFolded()).second) {
            // Suppressing the companion must not lose the display metadata
            // of a split file whose original may be removed before dispatch.
            if (!original.video && original.part.count > 1) {
                auto [it, first] = videos.try_emplace(original.source);
                if (first) it->second = snapshot(read(path, stop));
                original.video = it->second;
            }
            continue;
        }
        const auto info = !preview.text.isEmpty() ? preview : original.video
            ? Metadata{{}, reportText(original.video), {}} : read(path, stop);
        if (!original.video) original.video = snapshot(info);
        videos[original.source] = original.video;
        const auto& content = info.text;
        if (stop.stop_requested()) {
            plan = {PlanError::cancelled};
            return;
        }
        if (content.isEmpty()) continue;
        UploadItem report{original.source, original.part, original.target, {}, original.remoteDirectory,
                          content.toStdString()};
        if (!validReport(report)) continue;
        if (report.uploadBytes() > remaining || report.uploadBytes() > reportSpace || ++count > uploadEntryLimit) {
            plan = {PlanError::tooMany};
            return;
        }
        reportSpace -= report.uploadBytes();
        remaining -= report.uploadBytes();
        entries.push_back(std::move(report));
    }
    plan.items = std::move(entries);
}

QString stage(const mega_service::UploadItem& report, const QTemporaryDir& workspace)
{
    if (!workspace.isValid() || report.generatedText.empty() || !validReport(report)) return {};
    QFile target(workspace.filePath(uploadName(report)));
    if (!target.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        target.write(report.generatedText.data(), report.uploadBytes()) != report.uploadBytes() || !target.flush()) return {};
    target.close();
    return target.error() == QFile::NoError ? target.fileName() : QString{};
}

QString probeExecutable()
{
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    // Only use our versioned runtime. A user's PATH or media folder must
    // never select an unrelated executable.
    const QDir application(QCoreApplication::applicationDirPath());
#ifdef Q_OS_WIN
    const auto probe = application.filePath(QStringLiteral("media/ffprobe.exe"));
#elif defined(Q_OS_MACOS) && !defined(MB2_DESKTOP_TEST)
    const auto probe = application.filePath(QStringLiteral("../Resources/media/ffprobe"));
#else
    const auto probe = application.filePath(QStringLiteral("media/ffprobe"));
#endif
    return QFileInfo(probe).isExecutable() ? probe : QString{};
#else
    return QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
#endif
}

Metadata parse(const QString& fileName, const QByteArray& response)
{
    if (response.isEmpty() || response.size() > maxResponse) return {};
    const auto data = QJsonDocument::fromJson(response).object();
    const auto streams = data.value("streams").toArray();
    Metadata result;
    result.text = QStringLiteral("[General]\nfilename = ") + line(QFileInfo(fileName).fileName()) + u'\n';
    details(result.text, data.value("format").toObject());
    QHash<QString, int> counters;
    QStringList summary;
    bool content = false;
    for (const auto& item : streams) {
        const auto stream = item.toObject();
        auto type = stream.value("codec_type").toString("stream");
        const auto flags = stream.value("disposition").toObject();
        if (type == "video" && !flags.value("attached_pic").toInt() &&
            !flags.value("timed_thumbnails").toInt() && !flags.value("still_image").toInt()) {
            content = true;
            const auto tier = resolution(stream.value("width").toInt(), stream.value("height").toInt());
            const auto dynamic = hdr(stream);
            if (!tier.isEmpty()) result.labels << tier;
            if (!dynamic.isEmpty()) result.labels << dynamic;
            if (summary.isEmpty()) {
                const auto codec = line(stream.value("codec_name").toString()).toUpper();
                if (!codec.isEmpty()) summary << codec;
                const int width = stream.value("width").toInt(), height = stream.value("height").toInt();
                if (width > 0 && height > 0) summary << QStringLiteral("%1 × %2").arg(width).arg(height);
                const auto fps = stream.value("avg_frame_rate").toString().split(u'/');
                if (fps.size() == 2 && fps[0].toInt() > 0 && fps[1].toInt() > 0) {
                    const auto rate = fps[0].toDouble() / fps[1].toDouble();
                    summary << QLocale().toString(rate, 'g', 5) + QStringLiteral(" FPS");
                }
                if (!dynamic.isEmpty()) summary << dynamic;
            }
        }
        if (!type.isEmpty()) type[0] = type[0].toUpper();
        result.text += QStringLiteral("\n[%1 #%2]\n").arg(line(type)).arg(++counters[type]);
        details(result.text, stream);
    }
    if (!content) return {};
    const auto duration = data.value("format").toObject().value("duration").toString().toDouble();
    if (duration >= 1 && duration < 1e9) {
        result.seconds = duration;
        const auto seconds = static_cast<int>(duration);
        summary << QStringLiteral("%1:%2:%3").arg(seconds / 3600, 2, 10, QChar('0'))
                                              .arg(seconds / 60 % 60, 2, 10, QChar('0'))
                                              .arg(seconds % 60, 2, 10, QChar('0'));
    }
    result.summary = summary.join(QStringLiteral("   /   "));
    int chapter = 0;
    for (const auto& item : data.value("chapters").toArray()) {
        result.text += QStringLiteral("\n[Chapter #%1]\n").arg(++chapter);
        details(result.text, item.toObject());
    }
    if (result.text.toUtf8().size() > maxResponse) return {};
    return result;
}

namespace {

QStringList mediaArguments()
{
    // Limit analysis to local media containers, excluding network, playlists and concat scripts.
    const QString formats = QStringLiteral("mov,mp4,m4a,3gp,3g2,mj2,matroska,webm,asf,avi,flv,live_flv,mpegts,"
                                           "mpegvideo,mpeg,m4v,mxf,nsv,ogg,rm,yuv4mpegpipe,amv,hevc,h264,dirac");
    return {"-v", "error", "-max_alloc", "67108864", "-protocol_whitelist", "file",
            "-format_whitelist", formats, "-analyzeduration", "5000000", "-probesize", "8388608"};
}

QByteArray runTool(const QString& program, const QStringList& arguments, qsizetype limit, core::StopToken stop)
{
    if (program.isEmpty() || stop.stop_requested()) return {};
    QProcess probe;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("FFREPORT");
    const auto tools = QFileInfo(program).absolutePath();
#ifdef Q_OS_LINUX
    // RUNPATH on the program itself does not cover transitive dependencies.
    // Keep these libraries private to the child process.
    environment.insert(QStringLiteral("LD_LIBRARY_PATH"), tools);
#endif
    probe.setWorkingDirectory(tools);
    probe.setProcessEnvironment(environment);
    probe.setStandardInputFile(QProcess::nullDevice());
    probe.setStandardErrorFile(QProcess::nullDevice());
    probe.start(program, arguments, QIODevice::ReadOnly);
    if (!probe.waitForStarted(2500)) return {};
    QElapsedTimer time;
    time.start();
    QByteArray output;
    while (probe.state() != QProcess::NotRunning) {
        probe.waitForReadyRead(60);
        output += probe.readAllStandardOutput();
        if (stop.stop_requested() || time.elapsed() > 12000 || output.size() > limit) {
            probe.kill();
            probe.waitForFinished(1000);
            return {};
        }
    }
    output += probe.readAllStandardOutput();
    if (stop.stop_requested() || probe.exitStatus() != QProcess::NormalExit || probe.exitCode()) return {};
    return output.size() <= limit ? output : QByteArray{};
}

Metadata inspectVideo(const QString& program, const QString& source, const QString& name, core::StopToken stop)
{
    auto args = mediaArguments();
    args << "-show_format" << "-show_streams" << "-show_chapters" << "-of" << "json" << "-i"
         << QDir::toNativeSeparators(source);
    return parse(name, runTool(program, args, maxResponse, stop));
}

} // namespace

QByteArray previewFrame(const QString& snapshot, const QString& name, core::StopToken stop)
{
    const auto probe = probeExecutable();
    if (probe.isEmpty() || stop.stop_requested() || !likelyVideo(name)) return {};
#ifdef Q_OS_WIN
    const auto encoder = QFileInfo(probe).absoluteDir().filePath("ffmpeg.exe");
#else
    const auto encoder = QFileInfo(probe).absoluteDir().filePath("ffmpeg");
#endif
    if (!QFileInfo(encoder).isExecutable()) return {};
    const auto metadata = inspectVideo(probe, snapshot, name, stop);
    if (metadata.text.isEmpty()) return {};
    auto args = mediaArguments();
    // MegaBasterd sampled the second frame after 3% of the duration. Seek directly to that point.
    args << "-nostdin" << "-threads" << "2";
    if (metadata.seconds > 1) args << "-ss" << QString::number(metadata.seconds * 0.03, 'f', 3);
    args << "-i" << QDir::toNativeSeparators(snapshot) << "-map" << "0:V:0" << "-frames:v" << "1"
         << "-an" << "-sn" << "-dn" << "-map_metadata" << "-1" << "-filter_threads" << "1"
         << "-vf" << "scale=w='max(1,round(min(min(1000,ih*dar),1000*dar)))':"
                     "h='max(1,round(min(min(1000,ih),1000/dar)))',setsar=1"
         << "-pix_fmt" << "rgb24" << "-c:v" << "png" << "-threads" << "1" << "-f" << "image2pipe" << "pipe:1";
    return runTool(encoder, args, 4 * 1024 * 1024, stop);
}

Metadata read(const QString& source, core::StopToken stop, HeaderCache* headers)
{
    const QFileInfo original(source);
    if (stop.stop_requested() || !likelyVideo(source) || !original.isAbsolute() || !original.isFile() ||
        original.isSymLink() || !original.size()) return {};
    const auto program = probeExecutable();
    if (program.isEmpty()) return {};
    const auto header = firstVideoPart(source);
    if (!header.isEmpty()) {
        const auto* saved = headers ? headers->object(header) : nullptr;
        Metadata info;
        if (saved) info = *saved;
        else {
            const QFileInfo first(header);
            if (first.isFile() && !first.isSymLink() && first.size() > 0)
                info = inspectVideo(program, header, first.fileName(), stop);
            if (headers) headers->insert(header, new Metadata(info), 512 + 2 * info.text.size());
        }
        if (!info.text.isEmpty() || header == source || stop.stop_requested()) return info;
    }
    return inspectVideo(program, source, original.fileName(), stop);
}

} // namespace mb2::desktop::video
