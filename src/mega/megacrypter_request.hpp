#pragma once
#include "mega/megacrypter.hpp"
#include "mega/private_download.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstring>

namespace mb2::megacrypter::detail {
// The caller clears the serialized request immediately after the HTTP call.
inline QByteArray requestBody(const QString& link, bool dl, const QByteArray& expiry,
                              const mega_service::PublicLinkGrant* sid)
{
    QJsonObject request{{"m", dl ? "dl" : "info"}, {"link", link}};
    if (dl) {
        request.insert("ssl", true);
        if (!expiry.isEmpty()) request.insert("noexpire", QString::fromLatin1(expiry));
    }
    auto payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    if (dl && sid) {
        // getAccountAuth() supplies only the Base64url SID. Never serialize
        // dumpSession(), even if the caller passes a file login by mistake.
        if (!sid->validFor(true) || !sidAllowed(link.toStdString()))
            return {};
        const auto value = QByteArray::fromRawData(sid->token.get(), static_cast<qsizetype>(std::strlen(sid->token.get())));
        if (value.isEmpty() || value.size() > 256 || !std::ranges::all_of(value, [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        })) return {};
        payload.reserve(payload.size() + value.size() + 16);
        payload.chop(1);
        payload.append(R"(,"sid":")").append(value).append(R"("})");
    }
    return payload;
}
} // namespace mb2::megacrypter::detail
