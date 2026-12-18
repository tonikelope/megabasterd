#include "upload_imports.hpp"
#include "mega/public_link.hpp"
#include "mega/mega_public_folder.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <limits>

namespace mb2::desktop::imports {
namespace {
bool supported(std::string_view link)
{
    return mega_service::isPublicFileLink(link) || mega_service::isPublicFolderLink(link);
}
}

QList<QUrl> links(const QString& text)
{
    if (text.isEmpty() || text.size() > 2 * 1024 * 1024) return {};
    static const QRegularExpression separators(QStringLiteral(R"([\s,;]+)"));
    QSet<QUrl> seen;
    QList<QUrl> result;
    for (const auto& token : text.split(separators, Qt::SkipEmptyParts)) {
        const auto bytes = token.toUtf8();
        if (!supported({bytes.constData(), static_cast<std::size_t>(bytes.size())})) return {};
        const QUrl link(token, QUrl::StrictMode);
        if (!link.isValid() || link.hasQuery() || !link.userInfo().isEmpty()) return {};
        if (seen.contains(link)) continue;
        seen.insert(link);
        result.append(link);
        if (result.size() > static_cast<qsizetype>(mega_service::uploadEntryLimit)) return {};
    }
    return result;
}

bool valid(const mega_service::UploadItem& item)
{
    if (!item.remote) return item.source.is_absolute();
    const auto& info = item.remote->info;
    const auto& part = item.part;
    return item.source.empty() && item.generatedText.empty() && item.tree.empty() &&
           !item.remote->link.bytes().empty() && supported(item.remote->url()) &&
           info.handle < (1ULL << 48) && mega_service::validUploadName(info.name) &&
           info.bytes >= 0 && info.bytes == part.sourceBytes && info.bytes == part.bytes &&
           part.offset == 0 && part.index == 1 && part.count == 1 &&
           (info.folder ? info.folders > 0 : (info.files == 1 && info.folders == 0));
}

Resolver resolver(std::shared_ptr<const mega_service::AccountProxy> route)
{
    return [route = std::move(route)](std::string_view link, core::StopToken stop, bool authorize) {
        QTemporaryDir directory;
        if (!directory.isValid() || stop.stop_requested()) return mega_service::ImportGrant{};
        return mega_service::resolvePublicImport(link, std::filesystem::path(directory.path().toStdU16String()),
                                                route, stop, authorize);
    };
}

mega_service::UploadSelection inspect(const QList<QUrl>& urls, const Resolver& resolve, core::StopToken stop)
{
    using namespace mega_service;
    if (!resolve || urls.isEmpty()) return {PlanError::unreadable};
    if (urls.size() > static_cast<qsizetype>(uploadEntryLimit)) return {PlanError::tooMany};
    UploadSelection result;
    QSet<QString> names;
    for (const auto& url : urls) {
        if (stop.stop_requested()) return {PlanError::cancelled};
        const auto bytes = url.toEncoded();
        const std::string_view link{bytes.constData(), static_cast<std::size_t>(bytes.size())};
        if (!supported(link)) return {PlanError::unreadable};
        auto resolved = resolve(link, stop, false);
        if (stop.stop_requested()) return {PlanError::cancelled};
        auto& info = resolved.info;
        if (!validUploadName(info.name) || info.bytes < 0 ||
            info.bytes > std::numeric_limits<std::int64_t>::max() - result.bytes) return {PlanError::unreadable};
        const auto name = QString::fromStdString(info.name).normalized(QString::NormalizationForm_C);
        if (names.contains(name)) return {PlanError::conflict};
        names.insert(name);
        result.files += info.files;
        result.folders += info.folders;
        result.bytes += info.bytes;
        auto& source = result.sources.emplace_back();
        source.part.bytes = source.part.sourceBytes = info.bytes;
        source.remote = std::make_shared<ImportSource>(ImportSource{
            std::move(info), platform::Secret(std::as_bytes(std::span(link.data(), link.size())))});
    }
    return result;
}
} // namespace mb2::desktop::imports
