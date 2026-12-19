#include "http_audit.hpp"
#include "dlc_importer.hpp"
#include "desktop_preferences.hpp"
#include "mega/legacy_crypto.hpp"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QXmlStreamReader>
#include <algorithm>
#include <utility>

namespace mb2::desktop {
namespace {
constexpr int maxDraft = 2 * 1024 * 1024;
constexpr int maxFiles = 32;
constexpr int maxReply = 16384;
constexpr int idLength = 88;
const QRegularExpression inlineDlc{QStringLiteral(R"((?<!\S)dlc://(\S*))"), QRegularExpression::CaseInsensitiveOption};

QByteArray fetch(const QNetworkRequest& request, const QByteArray& body, mb2::core::StopToken stop)
{
    if (stop.stop_requested()) return {};
    QNetworkAccessManager manager;
    auto* reply = manager.post(request, body);
    mb2::audit::monitor(reply, mb2::audit::Service::dlc);
    reply->setReadBufferSize(maxReply + 1);
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (stop.stop_requested()) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        if (reply->bytesAvailable() > maxReply) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    poll.start(75);
    QTimer::singleShot(15000, reply, &QNetworkReply::abort);
    if (!reply->isFinished()) loop.exec();
    if (reply->error() != QNetworkReply::NoError || reply->bytesAvailable() > maxReply ||
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return {};
    return reply->readAll();
}

QByteArray decode(QByteArray input)
{
    input.removeIf([](char c) { return c == '\r' || c == '\n' || c == ' ' || c == '\t'; });
    return QByteArray::fromBase64(input, QByteArray::AbortOnBase64DecodingErrors);
}

QByteArray unpad(const QByteArray& text)
{
    // Match Java String.trim() for zero, space and PKCS-padded DLCs.
    qsizetype start = 0, end = text.size();
    while (start < end && static_cast<unsigned char>(text.at(start)) <= 32) ++start;
    while (end > start && static_cast<unsigned char>(text.at(end - 1)) <= 32) --end;
    return text.mid(start, end - start);
}

QByteArray requestKey(const QByteArray& id, const DlcImporter::Lookup& lookup, mb2::core::StopToken stop)
{
    // Legacy JDownloader DLC protocol. Only the identifier belongs in the POST.
    QNetworkRequest request{QUrl(QStringLiteral("https://service.jdownloader.org/dlcrypt/service.php"))};
    request.setRawHeader("rev", "34065");
    request.setRawHeader("Content-Type", "application/x-www-form-urlencoded");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    const auto reply = lookup(request, "destType=jdtc6&b=JD&srcType=dlc&data=" + id.toPercentEncoding() + "&v=34065", stop);
    if (reply.isEmpty() || reply.size() > maxReply) return {};
    static const QRegularExpression rc{QStringLiteral(R"(<rc\s*>([^<]+)</rc\s*>)")};
    const auto key = decode(rc.match(QString::fromLatin1(reply)).captured(1).toLatin1());
    const auto plain = legacy::decryptBlocks(key, QByteArray::fromHex("447E787351E60E2C6A96B3964BE0C9BD"),
                                              {}, EVP_aes_128_ecb(), legacy::Padding::none, 128);
    return plain ? decode(unpad(*plain)) : QByteArray{};
}

bool readLinks(const QByteArray& body, const QByteArray& key, QStringList& links, mb2::core::StopToken stop)
{
    const auto plain = legacy::decryptBlocks(body, key, key, EVP_aes_128_cbc(), legacy::Padding::none, maxDraft);
    if (!plain) return false;
    QXmlStreamReader xml(decode(unpad(*plain)));
    int depth = 0, fileDepth = 0;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (stop.stop_requested() || token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference)
            return false;
        if (xml.isEndElement()) {
            if (fileDepth == depth) fileDepth = 0;
            --depth;
        } else if (xml.isStartElement()) {
            if (++depth > 64 || (depth == 1 && xml.name() != u"dlc")) return false;
            if (xml.name() == u"file") {
                if (fileDepth) return false;
                fileDepth = depth;
            } else if (fileDepth && xml.name() == u"url") {
                const auto data = decode(xml.readElementText().toLatin1());
                --depth;
                if (data.isEmpty() || !data.isValidUtf8()) return false;
                links.append(DesktopPreferences::extractLinks(QString::fromUtf8(data)));
            }
        }
    }
    return !xml.hasError() && !links.isEmpty();
}

struct Container {
    QByteArray id;
    QByteArray body;
};

bool append(QList<Container>& items, QByteArray data)
{
    if (data.startsWith("\xef\xbb\xbf")) data.remove(0, 3);
    data = data.trimmed();
    if (data.size() <= idLength || data.size() > maxDraft || items.size() >= maxFiles) return false;
    auto id = data.right(idLength);
    if (decode(id).toBase64() != id) return false;
    auto body = decode(data.chopped(idLength));
    if (body.isEmpty() || body.size() % 16) return false;
    items.append(Container{std::move(id), std::move(body)});
    return true;
}

struct Result {
    QString text;
    bool serviceUnavailable{};
};

Result readDraft(const QList<QUrl>& files, QString draft, const DlcImporter::Lookup& lookup, mb2::core::StopToken stop)
{
    if (draft.size() > maxDraft) return {};
    QList<Container> items;
    if (files.isEmpty()) {
        auto matches = inlineDlc.globalMatch(draft);
        while (matches.hasNext()) {
            if (stop.stop_requested() || !append(items, matches.next().captured(1).toLatin1())) return {};
        }
        draft = DlcImporter::withoutContainers(draft).trimmed();
    } else {
        qsizetype remaining = 4 * maxDraft;
        for (const auto& url : files) {
            QFile file(url.toLocalFile());
            const QFileInfo info(file);
            if (stop.stop_requested() || !info.isFile() || info.isSymLink() ||
                info.size() > std::min<qsizetype>(remaining, maxDraft) || !file.open(QIODevice::ReadOnly)) return {};
            auto bytes = file.read(maxDraft + 1);
            remaining -= bytes.size();
            if (remaining < 0 || file.error() != QFileDevice::NoError || !file.atEnd() ||
                !append(items, std::move(bytes))) return {};
        }
    }
    if (items.isEmpty()) return {};
    QSet<QString> seen;
    const auto existing = DesktopPreferences::extractLinks(draft);
    for (const auto& url : existing) seen.insert(url);
    QHash<QByteArray, QByteArray> keys;
    for (const auto& item : std::as_const(items)) {
        if (stop.stop_requested()) return {};
        if (!keys.contains(item.id)) {
            const auto key = requestKey(item.id, lookup, stop);
            if (key.size() != 16) return {{}, true};
            keys.insert(item.id, key);
        }
        QStringList links;
        if (!readLinks(item.body, keys.value(item.id), links, stop)) return {};
        for (const auto& link : std::as_const(links)) {
            if (seen.contains(link)) continue;
            if (!draft.isEmpty() && !draft.endsWith('\n')) draft += '\n';
            if (draft.size() + link.size() > maxDraft) return {};
            draft += link;
            seen.insert(link);
        }
    }
    return {draft};
}
} // namespace

DlcImporter::DlcImporter() : lookup_(fetch)
{
    pool_.setMaxThreadCount(1);
}

DlcImporter::~DlcImporter()
{
    stop_.request_stop();
    pool_.waitForDone();
}

bool DlcImporter::acceptsFiles(const QList<QUrl>& files) const
{
    return !files.isEmpty() && std::all_of(files.begin(), files.end(), [](const QUrl& file) {
        return file.isLocalFile() && file.host().isEmpty() && !QDir::fromNativeSeparators(file.toLocalFile()).startsWith("//") &&
               file.fileName().endsWith(".dlc", Qt::CaseInsensitive);
    });
}

bool DlcImporter::hasInline(const QString& draft) const
{
    return draft.contains("dlc://", Qt::CaseInsensitive) && draft.contains(inlineDlc);
}

QString DlcImporter::withoutContainers(QString draft)
{
    if (draft.contains("dlc://", Qt::CaseInsensitive)) draft.remove(inlineDlc);
    return draft;
}

void DlcImporter::start(const QList<QUrl>& files, const QString& draft)
{
    if (busy_) return;
    if (!files.isEmpty() && (files.size() > maxFiles || !acceptsFiles(files))) {
        emit failed(false);
        return;
    }
    stop_ = mb2::core::StopSource{};
    busy_ = true;
    emit busyChanged();
    pool_.start([this, files, draft, lookup = lookup_, token = stop_.get_token()] {
        const auto result = readDraft(files, draft, lookup, token);
        QMetaObject::invokeMethod(this, [this, token, result] {
            if (token.stop_requested()) return;
            busy_ = false;
            emit busyChanged();
            if (result.text.isEmpty()) emit failed(result.serviceUnavailable);
            else emit ready(result.text);
        }, Qt::QueuedConnection);
    });
}

void DlcImporter::cancel()
{
    if (!busy_) return;
    stop_.request_stop();
    pool_.clear();
    busy_ = false;
    emit busyChanged();
}

} // namespace mb2::desktop
