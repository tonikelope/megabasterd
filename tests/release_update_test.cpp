#include "release_update.hpp"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <cstdlib>

#include <QTimer>
#include <QThread>

namespace mb2::desktop {
struct ReleaseUpdateTest {
    static bool simulate() {
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
        QTemporaryDir root;
        if (!root.isValid()) return false;
        ReleaseUpdate updater;
        updater.work_ = std::make_unique<QTemporaryDir>(root.path() + "/work-XXXXXX");
        updater.zip_.setFileName(updater.work_->filePath("package.zip"));
        if (!updater.work_->isValid()) return false;
#ifdef Q_OS_WIN
        updater.target_ = root.filePath("MegaBasterd2.exe");
        if (!QFile::copy(QCoreApplication::applicationFilePath(), updater.target_)) return false;
        QProcess archive;
        archive.setWorkingDirectory(root.path());
        archive.start(qEnvironmentVariable("SystemRoot") + "/System32/tar.exe",
                      {"-a", "-cf", updater.zip_.fileName(), "MegaBasterd2.exe"});
        if (!archive.waitForFinished() || archive.exitCode()) return false;
        const auto marker = root.filePath("restarted");
#else
        updater.target_ = root.filePath("installed");
        const auto marker = updater.target_ + "/bin/restarted";
        updater.package_.file = "v2.0.10/MegaBasterd2-2.0.10-Linux-x64.zip";
        if (!QDir().mkpath(updater.target_)) return false;
        if (QProcess::execute("/usr/bin/python3", {"-c", R"PY(
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w') as archive:
    app = zipfile.ZipInfo('MegaBasterd2-2.0.10-Linux-x64/bin/megabasterd2')
    app.external_attr = 0o100755 << 16
    archive.writestr(app, '#!/bin/sh\nif [ "$1" = "--check-startup" ]; then exit 0; fi\ntouch restarted\n')
)PY", updater.zip_.fileName()}) != 0) return false;
#endif
        QEventLoop loop;
        QObject::connect(&updater, &ReleaseUpdate::changed, &loop, [&] {
            if (updater.state() == "ready" || updater.state() == "error") loop.quit();
        });
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        updater.unpack();
        loop.exec();
        if (updater.state() != "ready") return false;
        updater.install();
        if (!updater.restart()) return false;
        for (int i = 0; i < 250 && !QFileInfo::exists(marker); ++i)
            QThread::msleep(20);
        return QFileInfo::exists(marker) &&
               QFileInfo::exists(updater.target_ + ".previous-2.0.9");
#else
        return true;
#endif
    }
};
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (QCoreApplication::applicationFilePath().endsWith("/MegaBasterd2.exe", Qt::CaseInsensitive)) {
        if (app.arguments().contains("--check-startup")) return EXIT_SUCCESS;
        QFile marker("restarted");
        return marker.open(QIODevice::NewOnly | QIODevice::WriteOnly) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#endif
    using namespace mb2::desktop;
    const auto release = [](QString version, QString platform, bool beta = false) {
        QJsonObject asset{{"name", "MegaBasterd2-" + version + "-" + platform + ".zip"},
                          {"state", "uploaded"}, {"size", 42}, {"digest", "sha256:" + QString(64, 'a')}};
        return QJsonObject{{"tag_name", "v" + version}, {"prerelease", beta}, {"draft", false},
                           {"assets", QJsonArray{asset}}};
    };
    QJsonArray rows{release("8.61", "Windows-x64"), release("2.0.20", "Windows-x64", true),
                    release("2.0.10", "Windows-x64"), release("2.0.9", "Windows-x64"),
                    release("2.0.11", "Linux-x64")};
    const auto json = QJsonDocument(rows).toJson();
    if (selectRelease(json, "2.0.8", "Windows-x64").version != "2.0.10" ||
        selectRelease(json, "2.0.10", "Windows-x64").size ||
        selectRelease(json, "2.0.9", "").version != "2.0.10" ||
        selectRelease(json, "2.0.8", "Linux-x64").version != "2.0.11" ||
        selectRelease("{}", "2.0.8", "").size != -1 ||
        selectRelease(QByteArray(json).replace("sha256:", "broken:"), "2.0.8", "Windows-x64").size != -1)
        return EXIT_FAILURE;
    app.setApplicationVersion("2.0.9");
    return ReleaseUpdateTest::simulate() ? EXIT_SUCCESS : EXIT_FAILURE;
}
