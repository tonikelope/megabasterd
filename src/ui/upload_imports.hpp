#pragma once
#include "mega/import_source.hpp"
#include "mega/upload_plan.hpp"
#include <QUrl>
#include <QList>
#include <functional>

namespace mb2::desktop::imports {
using Resolver = std::function<mega_service::ImportGrant(std::string_view, core::StopToken, bool)>;

[[nodiscard]] QList<QUrl> links(const QString& text);
[[nodiscard]] bool valid(const mega_service::UploadItem& item);
[[nodiscard]] Resolver resolver(std::shared_ptr<const mega_service::AccountProxy> route);
[[nodiscard]] mega_service::UploadSelection inspect(const QList<QUrl>& urls, const Resolver& resolve,
                                                     core::StopToken stop);
} // namespace mb2::desktop::imports
