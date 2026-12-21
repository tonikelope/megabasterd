#pragma once
#include "../../src/ui/automation.hpp"
#include <QCoreApplication>
#include <QFile>
#include "../../src/ui/profile_reset.hpp"
#include <QJSEngine>
#include "../../src/ui/account_web.hpp"
#include "../../src/platform/credential_store.hpp"
#include <QSettings>
#ifdef Q_OS_WIN
#include "../../src/platform/windows_profile.hpp"
#endif
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>

namespace action_test {
using mb2::desktop::Automation;
inline bool probe(int port, const QString& value)
{
    if (port < 1024 || port > 65535 || !value.startsWith("event ")) return false;
    if (value == "event 88") QThread::msleep(10000);
    if (value == "event 89") return false;
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, quint16(port));
    if (!socket.waitForConnected(5000) || socket.write(value.toUtf8() + "\n") < 0) return false;
    return socket.waitForBytesWritten(5000);
}

inline bool accountBrowser()
{
    using Web = mb2::desktop::AccountWeb;
    if (Web::trusted(QUrl("https://mega.nz.attacker.test/")) || Web::trusted(QUrl("https://test@mega.nz/")) ||
        Web::trusted(QUrl("http://mega.nz/")) || Web::trusted(QUrl("https://mega.nz:443/login")) ||
        !Web::trusted(QUrl("https://mega.nz/fm"))) return false;
    QJSEngine engine;
    if (engine.evaluate(R"JS(
        var window = this, top = this, location = {origin:'https://mega.nz'}, tick, focused = 0, closed = 0;
        var login = {value:'', dispatchEvent:function(){}};
        function Event(){}
        function setTimeout(){}
        function setInterval(fn){ tick = fn; }
        function clearInterval(){ tick = null; }
        function getComputedStyle() {return {visibility:'visible'};}
        var offer = {getClientRects:function(){return [1];}, click:function(){++closed;}};
        var document = {
            querySelectorAll:function(s) {
                if (s.includes('positive') || !s.includes('.upgrade-to-pro-dialog button.close-dialog'))
                    throw Error('Unexpected offer selector');
                return [offer];
            },
            querySelector:function(s) {
                if (s === 'input#login-name3') return login;
                if (s.includes('download-button')) return {offsetWidth:30, focus:function(){++focused;}};
                return null;
            }
        };
    )JS").isError()) return false;
    return !engine.evaluate(Web::script(Web::Browse)).isError() &&
           engine.evaluate("tick(); tick(); closed === 1 && focused === 0 && !login.value").toBool() &&
           !engine.evaluate(Web::script(Web::PersonalData, "selected@example.test")).isError() &&
           engine.evaluate("tick(); tick(); login.value === 'selected@example.test' && focused === 1 && !tick").toBool();
}

inline bool resetFixture()
{
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    QDir root(directory.path());
    if (!root.mkpath("account-cache") || !root.mkpath("folder-trees")) return false;
    const auto account = "account-cache/" + QString(32, 'f') + ".mb2";
    const auto tree = "folder-trees/" + QString(64, '1') + ".tree";
    QStringList names{account, tree, "accounts.ids", "transfer-history.sqlite3", "uploads.sqlite3-wal",
                      "smartproxy.sqlite3", "account-cache/notes.txt", "folder-trees/test.tree", "file.txt"};
    for (const auto& file : names) {
        QFile f(root.filePath(file));
        if (!f.open(QIODevice::NewOnly | QIODevice::WriteOnly) || f.write("fixture") != 7) return false;
    }
    QSettings settings(root.filePath("local.ini"), QSettings::IniFormat);
    settings.setValue("desktop/downloadAccount", "test");
    settings.setValue("desktop/theme", 1);
    using mb2::desktop::resetProfile;
    if (resetProfile(root.path(), root.path(), settings, false, [](bool){return false;}) ||
        !root.exists(account) || !root.exists("accounts.ids")) return false;
    if (!resetProfile(root.path(), root.path(), settings, false, [](bool all){return !all;}) ||
        root.exists(account) || root.exists("accounts.ids") || settings.contains("desktop/downloadAccount") ||
        !settings.contains("desktop/theme") || !root.exists("transfer-history.sqlite3") || !root.exists(tree)) return false;
    if (!resetProfile(root.path(), root.path(), settings, true, [](bool all){return all;}) ||
        !settings.allKeys().isEmpty() || root.exists(tree) || root.exists("smartproxy.sqlite3") ||
        root.exists("transfer-history.sqlite3") || root.exists("uploads.sqlite3-wal")) return false;
    return root.exists("file.txt") && root.exists("folder-trees/test.tree") && root.exists("account-cache/notes.txt");
}

inline bool verify()
{
    if (!resetFixture()) { qWarning("Profile reset fixture failed"); return false; }
    if (!accountBrowser()) { qWarning("Account web flow fixture failed"); return false; }
    QTemporaryDir directory;
    QTcpServer web;
    if (!directory.isValid() || !web.listen(QHostAddress::LocalHost)) return false;
#ifdef Q_OS_WIN
    mb2::platform::useWindowsProfile(std::filesystem::path{directory.path().toStdU16String()});
#endif
    const auto profile = directory.filePath("local.ini");
    const auto wait = [](auto predicate) {
        QElapsedTimer time;
        time.start();
        while (!predicate() && time.elapsed() < 8000) {
            QCoreApplication::processEvents();
            QThread::msleep(3);
        }
        return predicate();
    };
    const auto port = QString::number(web.serverPort());
    const auto command = '"' + QCoreApplication::applicationFilePath() + "\" --automation-probe " + port + " \"event %1\"";
    const auto endpoint = "http://127.0.0.1:" + port + "/hook%1?key=fixture";
    QStringList received;
    QList<QByteArray> requests;
    QObject::connect(&web, &QTcpServer::newConnection, &web, [&] {
        while (auto* socket = web.nextPendingConnection()) {
            QObject::connect(socket, &QTcpSocket::readyRead, &web, [&, socket] {
                if (!socket->canReadLine()) return;
                if (socket->peek(6) == "event ") {
                    received.append(QString::fromUtf8(socket->readLine()).trimmed());
                    return;
                }
                if (!socket->peek(8192).contains("\r\n\r\n")) return;
                const auto request = socket->readAll();
                requests.append(request);
                socket->write(request.startsWith("GET /redirect ") ?
                    "HTTP/1.1 302 Found\r\nLocation: /wrong\r\nContent-Length: 0\r\n\r\n" :
                    "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
            });
        }
    });
    const auto save = [&](Automation& actions, int id, const QString& text, bool enabled) {
        bool called = false, ok = false;
        const auto connection = QObject::connect(&actions, &Automation::saved, [&](int event, bool success) {
            called = true;
            ok = event == id && success;
        });
        actions.save(id, text, enabled);
        const bool tracked = actions.pending();
        wait([&] { return called; });
        QObject::disconnect(connection);
        if (!tracked || !ok) qWarning("Action %d save failed: valid=%d pending=%d callback=%d", id,
                                      int(actions.valid(id, text)), int(tracked), int(called));
        return tracked && ok;
    };
    const auto check = [](int at) { qCritical("Automation regression at line %d", at); return false; };
    // Always purge temporary native records, including after a failed assertion.
    struct Cleanup {
        QString path;
        ~Cleanup() {
            QSettings config(path, QSettings::IniFormat);
            config.beginGroup("automation");
            for (const auto& key : config.childKeys()) {
                const auto id = config.value(key).toString().toStdString();
                (void)mb2::platform::eraseCredential({mb2::platform::CredentialKind::automation, id});
            }
        }
    } cleanup{profile};
    {
        Automation actions(profile);
        if (!actions.ready() || actions.valid(0, "x\nbad") || actions.valid(1, "\"bad") ||
            actions.valid(0, "\"  \" data") || actions.valid(3, "http://example.test:0/") ||
            actions.valid(3, "file:///test") || actions.valid(4, "https://me:password@example.test/")) return check(__LINE__);
        for (int i = 0; i < Automation::Count; ++i) {
            const bool isCommand = i < 3 || i >= 9;
            if (actions.actionId(i % 6, !isCommand) != i) return check(__LINE__);
            auto text = isCommand ? command.arg(i) : endpoint.arg(i);
            if (actions.enabled(i) || !save(actions, i, text, true)) return check(__LINE__);
        }
        QFile file(profile);
        if (!file.open(QIODevice::ReadOnly)) return check(__LINE__);
        const auto contents = file.readAll();
        if (contents.contains("--automation-probe") || contents.contains("key=fixture")) return check(__LINE__);
    }
    Automation actions(profile);
    if (!actions.pending()) return check(__LINE__);
    actions.quotaReached(40);
    actions.cancelDeferredQuota(40);
    actions.checksFinished();
    actions.checksFinished();
    int executed = 0, failures = 0;
    QObject::connect(&actions, &Automation::executed, [&](int, bool ok, bool) { ++executed; failures += !ok; });
    if (!wait([&] { return actions.ready() && !actions.pending(); }) || executed != 2 || failures)
        return check(__LINE__);
    actions.drained(true, true, true, false);
    if (actions.pending()) return check(__LINE__);
    QList<quint64> retries;
    QObject::connect(&actions, &Automation::quotaCommandSucceeded, [&](quint64 incident) { retries.append(incident); });
    actions.quotaReached(42);
    actions.quotaReached(43);
    actions.completed(false);
    actions.completed(false);
    actions.drained(true, false, false, true);
    actions.completed(true);
    actions.drained(false, true, true, true);
    actions.searchFinished();
    if (!wait([&] { return !actions.pending() && received.size() == 6 && requests.size() == 6; }) ||
        executed != 12 || failures || !wait([&] { return retries == QList<quint64>{42}; })) return check(__LINE__);
    received.sort();
    if (received != QStringList{"event 0", "event 1", "event 10", "event 11", "event 2", "event 9"}) return check(__LINE__);
    std::ranges::sort(requests);
    for (int i = 0; i < 6; ++i) {
        const auto& request = requests[i];
        if (!request.startsWith("GET /hook" + QByteArray::number(i + 3) + "?key=fixture HTTP/") ||
            request.contains("Cookie:") || request.contains("Authorization:") || !request.endsWith("\r\n\r\n"))
            return check(__LINE__);
    }
    actions.quotaReached();
    actions.completed(false);
    actions.completed(true);
    actions.drained(true, true, true, false);
    if (!wait([&] { return !actions.pending(); }) || requests.size() != 8 || received.size() != 6)
        return check(__LINE__);
    // The failed batch can notify the separate queues, never the clean-only combined action.
    if (requests[6].startsWith("GET /hook3?") || requests[7].startsWith("GET /hook3?")) return check(__LINE__);
    actions.test(0, command.arg(90));
    actions.test(3, "http://127.0.0.1:" + port + "/redirect");
    if (!wait([&] { return !actions.pending() && received.size() == 7; }) ||
        received.last() != "event 90" || retries.size() != 1 || failures != 1 || requests.size() != 9) return check(__LINE__);
    if (!save(actions, Automation::Quota, directory.filePath("missing-command"), true)) return check(__LINE__);
    actions.quotaReached(44);
    if (!wait([&] { return !actions.pending(); }) || failures != 2 || retries.size() != 1) return check(__LINE__);
    using R = Automation::Recovery;
    QList<R> events;
    QObject::connect(&actions, &Automation::recovery, [&](R event, quint64, int) { events.append(event); });
    if (!save(actions, Automation::Quota, command.arg(89), true)) return check(__LINE__);
    actions.quotaReached(45);
    if (!wait([&] { return events.contains(R::Failed); }) || retries.size() != 1) return check(__LINE__);
    if (!save(actions, Automation::Quota, command.arg(88), true)) return check(__LINE__);
    actions.quotaTimeoutMs = 250;
    actions.quotaReached(46);
    if (!wait([&] { return !actions.pending(); })) return check(__LINE__);
    actions.quotaReached(47);
    if (!events.contains(R::Busy) || !wait([&] { return events.contains(R::TimedOut); })) return check(__LINE__);
    actions.quotaReached(48);
    if (!events.contains(R::Cooldown) || retries.size() != 1 || actions.pending()) return check(__LINE__);
    for (int i = 0; i < Automation::Count; ++i)
        if (!save(actions, i, {}, false) || actions.enabled(i)) return check(__LINE__);
    return true;
}
} // namespace action_test
