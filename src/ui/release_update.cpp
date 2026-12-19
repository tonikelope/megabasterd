#include "http_audit.hpp"
#include "release_update.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>
#include <QStandardPaths>
#include <QVersionNumber>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_LINUX)
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace mb2::desktop {
static QString releaseFile(const QString& version, const QString& platform)
{
    return platform == "Windows-x64-Setup"
        ? QString("MegaBasterd2-%1-Windows-x64-Setup.exe").arg(version)
        : QString("MegaBasterd2-%1-%2.zip").arg(version, platform.isEmpty() ? QStringLiteral("Windows-x64") : platform);
}

static void restrictAssetRedirects(QNetworkReply* reply)
{
    QObject::connect(reply, &QNetworkReply::redirected, reply, [reply](const QUrl& to) {
        if (to.scheme() == "https" && to.host() == "release-assets.githubusercontent.com" &&
            to.port(443) == 443 && to.userInfo().isEmpty()) reply->redirectAllowed();
        else reply->abort();
    });
}

ReleasePackage selectRelease(const QByteArray& json, const QString& current, const QString& platform)
{
    const auto doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) return {{}, {}, {}, -1};
    ReleasePackage best;
    auto latest = QVersionNumber::fromString(current);
    const QRegularExpression stable("^v?([0-9]{1,6}\\.[0-9]{1,6}\\.[0-9]{1,6})$");
    const QRegularExpression sha("^sha256:([a-f0-9]{64})$");
    for (const auto& entry : doc.array()) {
        const auto row = entry.toObject();
        if (row["draft"].toBool(true) || row["prerelease"].toBool(true)) continue;
        const auto tag = row["tag_name"].toString();
        const auto version = stable.match(tag).captured(1);
        const auto number = QVersionNumber::fromString(version);
        if (version.isEmpty() || number <= latest) continue;
        const auto file = releaseFile(version, platform);
        for (const auto& value : row["assets"].toArray()) {
            const auto asset = value.toObject();
            if (asset["name"].toString() != file || asset["state"].toString() != "uploaded") continue;
            const auto digest = sha.match(asset["digest"].toString()).captured(1);
            const auto bytes = asset["size"].toInteger();
            latest = number;
            best = {version, tag + "/" + file, QByteArray::fromHex(digest.toLatin1()),
                    digest.isEmpty() || bytes <= 0 || bytes > 512 * 1024 * 1024 ? -1 : bytes};
        }
    }
    return best;
}

ReleaseUpdate::ReleaseUpdate()
{
#if defined(Q_OS_WIN) && defined(Q_PROCESSOR_X86_64)
    const QDir home(QCoreApplication::applicationDirPath() + "/..");
    if (home.exists("unins000.exe") && home.exists("LICENSE")) {
        platform_ = "Windows-x64-Setup";
        target_ = home.absolutePath();
        return;
    }
    target_ = QDir::fromNativeSeparators(qEnvironmentVariable("MB2_PORTABLE_PATH"));
    if (!QDir::isAbsolutePath(target_) || !target_.endsWith("/MegaBasterd2.exe", Qt::CaseInsensitive)) return;
#elif defined(Q_OS_LINUX) && defined(Q_PROCESSOR_X86_64)
    target_ = QFileInfo(QCoreApplication::applicationDirPath()).absolutePath();
    if (QFileInfo::exists("/.dockerenv") || QFileInfo::exists("/run/.containerenv") ||
        !QFileInfo::exists(target_ + "/licenses/mega-sdk.txt") ||
        !QFileInfo::exists(target_ + "/bin/megabasterd2") || !QFileInfo(target_).fileName().startsWith("MegaBasterd2-")) return;
#else
    return;
#endif
    if (!QFileInfo(target_).exists() || QFileInfo(target_).isSymLink()) return;
#ifdef Q_OS_WIN
    platform_ = "Windows-x64";
#else
    platform_ = "Linux-x64";
#endif
}

ReleaseUpdate::~ReleaseUpdate()
{
    cancel();
    if (child_) {
        child_->disconnect(this);
        child_->kill();
        child_->waitForFinished();
    }
}

void ReleaseUpdate::setState(QString state)
{
    state_ = state;
    if (!updateAnnounced_ && state_ == "available" && !package_.version.isEmpty()) {
        updateAnnounced_ = true;
        emit updateAvailable(package_.version);
    }
    emit changed();
}

void ReleaseUpdate::check()
{
    if (active_ || child_ || state_ == "installing" || state_ == "ready") return;
    package_ = {};
    request(QUrl("https://api.github.com/repos/tonikelope/megabasterd/releases?per_page=30"));
}

void ReleaseUpdate::checkWebRelease()
{
    // GitHub's web redirect identifies a version, never a trusted installer.
    QNetworkRequest req(QUrl(QStringLiteral("https://github.com/tonikelope/megabasterd/releases/latest")));
    req.setRawHeader("User-Agent", "MegaBasterd2/" + QCoreApplication::applicationVersion().toLatin1());
    req.setTransferTimeout(15000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto* reply = active_ = network_.head(req);
    mb2::audit::monitor(reply, mb2::audit::Service::github);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        active_ = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status < 300 || status >= 400)
            return setState("error");
        const auto location = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        acceptReleaseRedirect(reply->url().resolved(location));
    });
}

void ReleaseUpdate::acceptReleaseRedirect(const QUrl& url)
{
    static const QRegularExpression stable(QStringLiteral(
        "^https://github\\.com/tonikelope/megabasterd/releases/tag/(v?([0-9]{1,6}\\.[0-9]{1,6}\\.[0-9]{1,6}))$"));
    const auto match = stable.match(url.toString(QUrl::FullyEncoded));
    const auto current = QVersionNumber::fromString(QCoreApplication::applicationVersion());
    if (!match.hasMatch() || current.isNull()) return setState("error");
    if (QVersionNumber::fromString(match.captured(2)) <= current) return setState("current");
    if (automatic()) return checkWebAsset(match.captured(1), match.captured(2));
    package_ = {match.captured(2), match.captured(1), {}, 0};
    setState("available");
}

QByteArray ReleaseUpdate::webDigest(const QByteArray& html, const QString& file)
{
    // Match the exact asset and digest in one GitHub-generated list item.
    const auto anchor = QByteArray("<a href=\"/tonikelope/megabasterd/releases/download/") + file.toUtf8() + "\"";
    const auto pos = html.indexOf(anchor);
    if (pos < 0 || html.indexOf(anchor, pos + 1) >= 0) return {};
    const auto end = html.indexOf("</li>", pos);
    if (end < 0) return {};
    const auto row = html.mid(pos, end - pos);
    if (row.contains("<li ") || row.indexOf("<a href=", 8) >= 0) return {};
    static const QRegularExpression digest(QStringLiteral(">sha256:([a-f0-9]{64})</span>"));
    const auto text = QString::fromUtf8(row);
    auto matches = digest.globalMatch(text);
    if (!matches.hasNext()) return {};
    const auto hex = matches.next().captured(1);
    return matches.hasNext() ? QByteArray{} : QByteArray::fromHex(hex.toLatin1());
}

void ReleaseUpdate::checkWebAsset(const QString& tag, const QString& version)
{
    QNetworkRequest req(QUrl("https://github.com/tonikelope/megabasterd/releases/expanded_assets/" + tag));
    req.setTransferTimeout(15000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto* reply = active_ = network_.get(req);
    mb2::audit::monitor(reply, mb2::audit::Service::github);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > 4 * 1024 * 1024) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, tag, version] {
        active_ = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError ||
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return setState("error");
        const auto file = tag + "/" + releaseFile(version, platform_);
        const auto digest = webDigest(reply->readAll(), file);
        if (digest.size() != 32) return setState("error");
        checkWebSize({version, file, digest, 0});
    });
}

void ReleaseUpdate::checkWebSize(ReleasePackage candidate)
{
    QNetworkRequest req(QUrl("https://github.com/tonikelope/megabasterd/releases/download/" + candidate.file));
    req.setTransferTimeout(15000);
    req.setMaximumRedirectsAllowed(4);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    auto* reply = active_ = network_.head(req);
    mb2::audit::monitor(reply, mb2::audit::Service::github);
    restrictAssetRedirects(reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, candidate]() mutable {
        active_ = nullptr;
        reply->deleteLater();
        const auto size = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        if (reply->error() != QNetworkReply::NoError ||
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            size <= 0 || size > 512 * 1024 * 1024) return setState("error");
        candidate.size = size;
        package_ = std::move(candidate);
        setState("available");
    });
}

void ReleaseUpdate::openRelease() const
{
    const auto tag = package_.file.section('/', 0, 0);
    QDesktopServices::openUrl(QUrl("https://github.com/tonikelope/megabasterd/releases" +
                                  (tag.isEmpty() ? QString{} : "/tag/" + tag)));
}

void ReleaseUpdate::download()
{
    if (!automatic() || state_ != "available" || active_) return;
    work_ = std::make_unique<QTemporaryDir>(QFileInfo(target_).absolutePath() + "/.mb2-update-XXXXXX");
    if (!work_->isValid()) return setState("error");
    zip_.setFileName(work_->filePath(platform_ == "Windows-x64-Setup" ? "setup.exe" : "package.zip"));
    if (!zip_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return setState("error");
    hash_.reset();
    progress_ = 0;
    request(QUrl("https://github.com/tonikelope/megabasterd/releases/download/" + package_.file));
}

void ReleaseUpdate::cancel()
{
    if (!active_) return;
    auto* reply = active_;
    active_ = nullptr;
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
    zip_.close();
    work_.reset();
    setState(package_.size > 0 ? "available" : "idle");
}

void ReleaseUpdate::request(const QUrl& url)
{
    const bool downloading = zip_.isOpen();
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "MegaBasterd2/" + QCoreApplication::applicationVersion().toLatin1());
    req.setTransferTimeout(30000);
    req.setMaximumRedirectsAllowed(4);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    auto* reply = active_ = network_.get(req);
    mb2::audit::monitor(reply, mb2::audit::Service::github);
    if (downloading) restrictAssetRedirects(reply);
    else connect(reply, &QNetworkReply::redirected, reply, [reply] { reply->abort(); });
    auto consume = [this, reply, downloading] {
        if (!downloading) return reply->bytesAvailable() <= 4 * 1024 * 1024;
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return true;
        const auto data = reply->readAll();
        if (zip_.pos() + data.size() > package_.size || zip_.write(data) != data.size()) return false;
        hash_.addData(data);
        const auto percent = int(zip_.pos() * 100 / package_.size);
        if (percent != progress_) { progress_ = percent; emit changed(); }
        return true;
    };
    connect(reply, &QNetworkReply::readyRead, this, [reply, consume] { if (!consume()) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, downloading, consume] {
        active_ = nullptr;
        reply->deleteLater();
        const bool ok = reply->error() == QNetworkReply::NoError &&
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 && consume();
        if (!downloading) {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 429 || (status == 403 && (reply->rawHeader("X-RateLimit-Remaining") == "0" ||
                reply->hasRawHeader("Retry-After")))) return checkWebRelease();
            if (!ok) return setState("error");
            package_ = selectRelease(reply->readAll(), QCoreApplication::applicationVersion(), platform_);
            return setState(package_.size < 0 && automatic() ? "error" : package_.size ? "available" : "current");
        }
        const bool valid = ok && zip_.flush() && zip_.size() == package_.size && hash_.result() == package_.digest;
        zip_.close();
        if (!valid) { work_.reset(); return setState("error"); }
        if (platform_ == "Windows-x64-Setup") return setState("ready");
        unpack();
    });
    setState(downloading ? "downloading" : "checking");
}
void ReleaseUpdate::unpack()
{
    setState("testing");
#ifdef Q_OS_WIN
    wchar_t system[MAX_PATH]{};
    if (!GetSystemDirectoryW(system, MAX_PATH)) return setState("error");
    staged_ = work_->filePath("MegaBasterd2.exe");
    run(QString::fromWCharArray(system) + "/tar.exe",
        {"-xf", zip_.fileName(), "-C", work_->path(), "MegaBasterd2.exe"}, false);
#else
    staged_ = work_->filePath(QFileInfo(package_.file).completeBaseName());
    run("/usr/bin/unzip", {"-qq", zip_.fileName(), "-d", work_->path()}, false);
#endif
}

static QString executable(const QString& path)
{
#ifdef Q_OS_WIN
    return path;
#else
    return path + "/bin/megabasterd2";
#endif
}

void ReleaseUpdate::run(QString command, QStringList arguments, bool probe)
{
    auto* process = child_ = new QProcess(this);
    process->setWorkingDirectory(work_->path());
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto& key : {"LD_LIBRARY_PATH", "QT_PLUGIN_PATH", "QML_IMPORT_PATH", "MB2_DESKTOP_READY"})
        env.remove(key);
    if (probe) {
#ifdef Q_OS_WIN
        // The portable and installed runtimes ship qwindows, not qoffscreen.
        env.insert("QT_QPA_PLATFORM", "windows");
        env.insert("QT_QPA_DISABLE_MESSAGE_BOX", "1");
#else
        env.insert("QT_QPA_PLATFORM", "offscreen");
#endif
        env.insert("QT_QUICK_BACKEND", "software");
    }
    process->setProcessEnvironment(env);
    auto finish = [this, process, probe](bool success) {
        if (child_ != process) return;
        child_ = nullptr;
        process->deleteLater();
        if (!success || !QFileInfo(executable(staged_)).isExecutable() || QFileInfo(executable(staged_)).isSymLink()) {
            work_.reset();
            return setState("error");
        }
        if (!probe) return run(executable(staged_), {"--check-startup"}, true);
        setState("ready");
    };
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) finish(false);
    });
    connect(process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(code == 0 && status == QProcess::NormalExit);
    });
    QTimer::singleShot(90000, process, [process] { if (process->state() != QProcess::NotRunning) process->kill(); });
    process->start(command, arguments);
}

void ReleaseUpdate::install()
{
    if (state_ != "ready") return;
    setState("installing");
    emit restartRequested();
}

static bool movePath(const QString& from, const QString& to)
{
#ifdef Q_OS_WIN
    return MoveFileW(QDir::toNativeSeparators(from).toStdWString().c_str(),
                     QDir::toNativeSeparators(to).toStdWString().c_str());
#else
    return QDir().rename(from, to);
#endif
}

bool ReleaseUpdate::restart()
{
#ifdef Q_OS_WIN
    if (state_ == "installing" && platform_ == "Windows-x64-Setup") {
        // Keep the verified setup in the user's download folder after the app exits.
        const auto location = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        if (location.isEmpty() || !QDir().mkpath(location)) return false;
        const QDir downloads(location);
        const auto setup = downloads.filePath(QFileInfo(package_.file).fileName());
        if (!QFileInfo::exists(setup) && !QFile::copy(zip_.fileName(), setup)) return false;
        QFile file(setup);
        QCryptographicHash sha(QCryptographicHash::Sha256);
        if (QFileInfo(setup).isSymLink() || !file.open(QIODevice::ReadOnly) ||
            file.size() != package_.size || !sha.addData(&file) || sha.result() != package_.digest) return false;
        return QProcess::startDetached(setup, {"/SILENT", "/NORESTART", "/MB2UPDATE=1"}, downloads.path());
    }
#endif
    const auto backup = target_ + ".previous-" + QCoreApplication::applicationVersion();
    if (state_ != "installing" || QFileInfo::exists(backup)) return false;
#ifdef Q_OS_LINUX
    // Keep the installed path valid even across interruption. Never let the temporary
    // directory destructor delete the old installation after an exchange.
    auto exchange = [&] {
        return syscall(SYS_renameat2, AT_FDCWD, QFile::encodeName(target_).constData(),
                       AT_FDCWD, QFile::encodeName(staged_).constData(), RENAME_EXCHANGE) == 0;
    };
    work_->setAutoRemove(false);
    if (!exchange()) { work_->setAutoRemove(true); return false; }
    if (!movePath(staged_, backup)) {
        if (exchange()) work_->setAutoRemove(true);
        return false;
    }
    work_->setAutoRemove(true);
    if (QProcess::startDetached(executable(target_), {}, QFileInfo(executable(target_)).absolutePath())) return true;
    staged_ = backup;
    exchange();
    return false;
#else
    if (!movePath(target_, backup)) return false;
    if (movePath(staged_, target_)) {
        if (QProcess::startDetached(executable(target_), {}, QFileInfo(executable(target_)).absolutePath())) return true;
        if (!movePath(target_, staged_)) return false;
    }
    movePath(backup, target_);
    return false;
#endif
}
} // namespace mb2::desktop
