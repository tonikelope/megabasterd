#include "desktop_preferences.hpp"
#include "mega/legacy_crypto.hpp"
#include "mega/mega_public_folder.hpp"
#include "mega/megacrypter.hpp"
#include "mega/public_link.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>

namespace mb2::desktop {
namespace {

constexpr auto insensitive = Qt::CaseInsensitive;
constexpr int maxLink = 4096;

// Format constants from MegaBasterd's CryptTools.decryptMegaDownloaderLink.
// CBC has no authenticity check here. Accept only a validated MEGA node
// of the declared kind, never an arbitrary URL supplied by the plaintext.
QString megaDownloader(const QString& text)
{
    static const QRegularExpression scheme{QStringLiteral(R"(\Amega://(f?)enc(2?)\?([A-Za-z0-9_-]+={0,2})\z)"),
                                           QRegularExpression::CaseInsensitiveOption};
    const auto match = scheme.match(text);
    if (!match.hasMatch() || text.size() > 256) return {};
    static const auto first = QByteArray::fromHex("6B316F36416C2D316B7A3F217A30357958585858585858585858585858585858");
    static const auto second = QByteArray::fromHex("ED1F4C200B35139806B260563B3D3876F011B4750F3A1A4A5EFD0BBE67554B44");
    static const auto iv = QByteArray::fromHex("79F10A01844A0B27FF5B2D4E0ED3163E");
    const auto binary = QByteArray::fromBase64Encoding(match.captured(3).toLatin1(),
        QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    if (!binary) return {};
    auto clear = legacy::decryptCbc(binary.decoded, match.capturedLength(2) ? second : first, iv, legacy::Padding::none);
    if (!clear) return {};
    const bool folder = match.capturedLength(1) > 0;
    QByteArrayView data(*clear);
    while (!data.empty() && static_cast<unsigned char>(data.front()) <= 32) data = data.sliced(1);
    while (!data.empty() && static_cast<unsigned char>(data.back()) <= 32) data.chop(1);
    if (folder && data.startsWith('F')) data = data.sliced(1);
    const auto result = data.startsWith('!') ?
        (folder ? QStringLiteral("https://mega.nz/#F") : QStringLiteral("https://mega.nz/#")) +
            QString::fromLatin1(data) : QString{};
    OPENSSL_cleanse(clear->data(), static_cast<std::size_t>(clear->size()));
    return result;
}

QString unescape(QString text)
{
    if (!text.contains('%')) return text;
    static const QRegularExpression broken{QStringLiteral("%(?![0-9a-fA-F]{2})")};
    if (broken.match(text).hasMatch()) return {};
    return QUrl::fromPercentEncoding(text.toUtf8());
}

QString megaPath(QString path)
{
    if (path.startsWith('/')) path.remove(0, 1);
    if (path.startsWith('#')) path.remove(0, 1);
    if (path.startsWith('/')) path.remove(0, 1);
    if (path.startsWith("f!")) path[0] = 'F';
    if (path.startsWith("!") || path.startsWith("F!") || path.startsWith("F*") || path.startsWith("N!")) path.prepend('#');
    return QStringLiteral("https://mega.nz/") + path;
}

QString canonical(QString text, bool direct)
{
    if (text.isEmpty() || text.size() > maxLink) return {};
    if (text.startsWith("mega://", insensitive)) {
        auto body = text.mid(7);
        if (body.startsWith("enc", insensitive) || body.startsWith("fenc", insensitive))
            text = megaDownloader(text);
        else text = megaPath(body);
    } else if (text.startsWith("moz-extension://", insensitive) ||
               text.startsWith("chrome-extension://", insensitive)) {
        const QUrl extension(text, QUrl::StrictMode);
        if (!extension.isValid() || extension.host().isEmpty() || !extension.userInfo().isEmpty() ||
            extension.hasQuery() || !extension.hasFragment()) return {};
        text = megaPath(extension.fragment());
    } else if (!text.startsWith("https://", insensitive) && !text.startsWith("http://", insensitive)) {
        text.prepend(QStringLiteral("https://"));
        direct = false;
    }

    // QUrl rejects the extra fragment separators used by Java downloads.
    if (text.contains("/#N!")) {
        if (text.startsWith("http://", insensitive)) text.insert(4, 's');
        if (!mega_service::isLegacyFolderFileLink(text.toStdString())) return {};
        return QStringLiteral("https://mega.nz") + text.mid(text.indexOf("/#N!")).replace("=###n=", "###n=");
    }
    QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.hasQuery() || !url.userInfo().isEmpty() || url.host().isEmpty()) return {};
    const bool mega = mega_service::isMegaLinkHost(url.host().toStdString());
    if (mega) {
        if (url.scheme() == "http") url.setScheme("https");
        if (url.host().startsWith("www.")) url.setHost(url.host().mid(4));
    }
    const auto candidate = url.toString();
    const auto encoded = candidate.toUtf8();
    const std::string_view value{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    const bool accepted = mega ? mega_service::isPublicFileLink(value) || mega_service::isPublicFolderLink(value)
                               : direct && megacrypter::accepts(value);
    return accepted ? candidate : QString{};
}

} // namespace

QStringList DesktopPreferences::extractLinks(const QString& text)
{
    // Bounded local decoding shared by paste, drop, clipboard and watched files.
    // Each level consists of disjoint tokens whose decoded sizes shrink by 1/4.
    constexpr int maxDepth = 4;
    if (text.isEmpty() || text.size() > 2 * 1024 * 1024) return {};
    static const QRegularExpression tokens{QStringLiteral(
        R"rx((?<![\p{L}\p{N}._@/%+-])(?:(?:(?:https?|mega|moz-extension|chrome-extension)(?:://|%3a%2f%2f)|(?:www\.)?mega(?:\.nz|\.co\.nz|\.app)(?:/|%2f))[^\s<>"'()\[\]{},;]+|([a-z0-9+/_-]{52,}+={0,2}+)(?![a-z0-9+/_=-])))rx"),
        QRegularExpression::CaseInsensitiveOption};
    static const QRegularExpression target{QStringLiteral(R"(\A(?:url|link|target|destination|redirect|redirect_uri|dest|to|q|u)\z)"),
                                            QRegularExpression::CaseInsensitiveOption};
    QSet<QString> seen;
    QStringList output;
    const auto add = [&](const QString& candidate) {
        if (candidate.isEmpty() || seen.contains(candidate)) return;
        seen.insert(candidate);
        output.append(candidate);
    };
    const auto scan = [&](auto& self, const QString& input, int depth) -> void {
        const bool direct = depth == 0;
        auto matches = tokens.globalMatch(input);
        while (matches.hasNext()) {
            const auto part = matches.next();
            if (part.capturedLength(1)) {
                if (depth == maxDepth) continue;
                const auto chunk = part.captured(1).toLatin1();
                const auto mode = chunk.contains('_') || chunk.contains('-') ?
                    QByteArray::Base64UrlEncoding : QByteArray::Base64Encoding;
                auto decoded = QByteArray::fromBase64Encoding(chunk, mode | QByteArray::AbortOnBase64DecodingErrors);
                if (decoded && !decoded.decoded.contains('\0') && decoded.decoded.isValidUtf8())
                    self(self, QString::fromUtf8(decoded.decoded), depth + 1);
                continue;
            }
            if (part.capturedLength() > maxLink) continue;
            auto raw = part.captured();
            while (raw.endsWith('.') || raw.endsWith(':')) raw.chop(1);
            // Only unwrap explicit MEGA targets. Keep the outer query out of
            // the inner key and reject all third-party destinations.
            if (direct && raw.contains('?') &&
                (raw.startsWith("https://", insensitive) || raw.startsWith("http://", insensitive))) {
                const QUrl wrapper(raw, QUrl::StrictMode);
                if (wrapper.hasQuery()) {
                    if (wrapper.isValid() && !wrapper.host().isEmpty() && wrapper.userInfo().isEmpty()) {
                        const auto fields = QUrlQuery(wrapper).queryItems(QUrl::FullyEncoded);
                        for (const auto& field : fields) {
                            if (!target.match(field.first).hasMatch()) continue;
                            auto value = unescape(field.second);
                            if (wrapper.hasFragment() && !value.contains('#'))
                                value += '#' + wrapper.fragment();
                            add(canonical(value, false));
                        }
                    }
                    continue;
                }
            }
            add(canonical(unescape(raw), direct));
        }
    };
    scan(scan, DlcImporter::withoutContainers(text), 0);
    return output;
}

} // namespace mb2::desktop
