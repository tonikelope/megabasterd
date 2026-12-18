#pragma once

#include "core/cancellation.hpp"
#include "../../src/ui/desktop_preferences.hpp"
#include <QEventLoop>
#include <QFile>
#include <QNetworkRequest>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <atomic>

namespace dlc_test {
// Synthetic file, folder, unsupported host and a duplicate. Encrypted with the
// OpenSSL CLI using the ASCII key 0123456789ABCDEF, separately from the reader.
inline const QByteArray id = QByteArray(64, static_cast<char>(0xfb)).toBase64();
inline const QByteArray container = QByteArray(
    "z4v00n4jJv+h7vPjemJhaIEznz34kSIIXfhqfGfzB4+2q1n0Nrb2njE708YiTmRH0wj9CKLqxaSbeRjjPygTjO3Lv0Lp"
    "x/T+Y6SMjTz37S+1F8arNF6QbE0BIltxqsOhycCQEc/XDmrR0DIz2aIYEdMJ+IL+MUQ7dIae0zHfOWHtLIgrES58AalO"
    "RHpb6g8onBNrtn+bxIVyVhi4QNwAe98BRLBqkzLQGa5vFSLBxCr1Clvi5dOF5UgTkhCOSpsL2XdJknhmlkv+yXXa8Akw"
    "VX0ToNAx5MiElzyrqZooci/NYxUpAK6vm04CVR7IDib/UsypuBDA8bVISU1gmDKHH/l7BV6rYFRk56r0BCvHkOCeoNuP"
    "1El3oNXZ5Lf/EkhAPRB6yIPlkv8QYetXqpcSEgF7XRPtykkf94k8E/roqfyzL+iIcAbyCDw2pmE+jt9DjiHK8WMW0Lth"
    "zDdlBgXL4TvWl9Q/DytxRluc9HqMUGhX6rZ+XOdlwFuHGAIOldwYNt7qHhW0XlaxJ1UVsxTH3g9v2ImNvRDnAuLZmBRd"
    "N6uhgwLaIAi6hI+ecJ0Iauk0Qy+EwjJFRnMBFG3GtJQS7ssxKM65KRISjtADdK5Wa593szifHSm9wnHOULDd0wDojA8i"
    "2GKooTH/FLv30FP4S3k542i+9ofTF0O/hXBop/6wiOL4/LJMjAt36MDsNsFyVkZvQqFXhQDh09dggmEfkNOnNL/3++qn"
    "7b8rDrb499hZtKGx6T17ARMuRATzQrgeK4L7BwBIx2z+LkP41umHfw==") + id;
inline const QByteArray reply = "<response><rc>k3xiZg+8lv5rZRD4/0bw1LJmN248m5FqjzMmG7lGnYA=</rc></response>";
inline const QString fileLink = QStringLiteral("https://mega.nz/file/AbCdEfgh#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
inline const QString folderLink = QStringLiteral("https://mega.nz/#F!AAAAAAAA!AAAAAAAAAAAAAAAAAAAAAA");

inline QByteArray service(const QNetworkRequest& req, const QByteArray& data, mb2::core::StopToken)
{
    if (req.url() != QUrl("https://service.jdownloader.org/dlcrypt/service.php") ||
        req.rawHeader("rev") != "34065" || req.rawHeader("Content-Type") != "application/x-www-form-urlencoded" ||
        req.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() != QNetworkRequest::ManualRedirectPolicy ||
        req.attribute(QNetworkRequest::CookieLoadControlAttribute).toInt() != QNetworkRequest::Manual ||
        data != "destType=jdtc6&b=JD&srcType=dlc&data=" + id.toPercentEncoding() + "&v=34065") return {};
    return reply;
}

inline bool verify()
{
    using namespace mb2::desktop;
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    QFile local(directory.filePath("sample.DLC"));
    const auto bytes = "\xef\xbb\xbf" + container.left(80) + "\r\n" + container.mid(80) + "\r\n";
    if (!local.open(QIODevice::WriteOnly) || local.write(bytes) != bytes.size()) return false;
    local.close();
    const auto url = QUrl::fromLocalFile(local.fileName());
    const QString inlineText = "DLC://" + QString::fromLatin1(container);
    const auto draft = "my downloads\n" + fileLink;
    const auto mixed = draft + "\n" + inlineText;
    QString result;
    int errors = 0, responses = 0;
    std::atomic_int requests{};
    DlcImporter reader;
    reader.setLookup([&](const QNetworkRequest& req, const QByteArray& data, mb2::core::StopToken token) {
        ++requests;
        return service(req, data, token);
    });
    if (!reader.hasInline(mixed) || reader.hasInline(draft) || !reader.acceptsFiles({url}) ||
        reader.acceptsFiles({QUrl("https://example.test/x.dlc")}) || reader.acceptsFiles({url, QUrl("file:///x.txt")}) ||
        DesktopPreferences::extractLinks(mixed) != QStringList{fileLink} || requests) return false;
    QEventLoop loop;
    QObject::connect(&reader, &DlcImporter::ready, &loop, [&](const QString& value) {
        ++responses;
        result = value;
        loop.quit();
    });
    QObject::connect(&reader, &DlcImporter::failed, &loop, [&](bool serviceError) {
        ++responses;
        errors = serviceError ? 2 : 1;
        loop.quit();
    });
    QTimer timeout;
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    const auto run = [&](const QList<QUrl>& paths, const QString& text, int expected, const QString& output = {}) {
        responses = errors = 0;
        result.clear();
        reader.start(paths, text);
        timeout.start(4000);
        if (reader.busy()) loop.exec();
        timeout.stop();
        return !reader.busy() && responses == 1 && errors == expected && result == output;
    };
    if (!run({url, url}, draft, 0, draft + "\n" + folderLink) || requests != 1 ||
        !run({}, mixed, 0, draft + "\n" + folderLink) || requests != 2 ||
        !run({}, mixed + "\ndlc://bad", 1) || !run({}, QString(2097153, 'a'), 1) ||
        !run({QUrl("https://example.test/sample.dlc")}, {}, 1) || requests != 2) return false;
    // Even an otherwise valid document must not leak a partial list on XML errors.
    const auto bad = QByteArray(
    "z4v00n4jJv+h7vPjemJhaIEznz34kSIIXfhqfGfzB4+2q1n0Nrb2njE708YiTmRH0wj9CKLqxaSbeRjjPygTjO3Lv0Lp"
    "x/T+Y6SMjTz37S+1F8arNF6QbE0BIltxqsOhycCQEc/XDmrR0DIz2aIYEdMJ+IL+MUQ7dIae0zHfOWHtLIgrES58AalO"
    "RHpb6g8onBNrtn+bxIVyVhi4QNwAe98BRLBqkzLQGa5vFSLBxCr1Clvi5dOF5UgTkhCOSpsLdEm/8YVRshxGI9rwI33P"
    "zA==") + id;
    if (!run({}, mixed + "\ndlc://" + QString::fromLatin1(bad), 1) || requests != 3) return false;
    for (const auto& invalid : {QByteArray{}, QByteArray("<rc>bad!</rc>"), QByteArray(16385, 'x') + reply}) {
        reader.setLookup([invalid](const auto&, const auto&, auto) { return invalid; });
        if (!run({url}, draft, 2)) return false;
    }
    reader.setLookup([](const auto&, const auto&, mb2::core::StopToken token) {
        while (!token.stop_requested()) QThread::msleep(1);
        return reply;
    });
    reader.start({url}, draft);
    reader.cancel();
    reader.setLookup(service);
    return run({}, inlineText, 0, fileLink + "\n" + folderLink);
}
} // namespace dlc_test
