#include "watch_folder.hpp"

#include "desktop_preferences.hpp"
#include "download_waits.hpp"
#include "proxy_controller.hpp"
#include "transfer_controller.hpp"

#include <algorithm>
#include <QDateTime>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QPointer>
#include <QStringDecoder>
#include <QUuid>

namespace mb2::desktop {
namespace {
constexpr qint64 maxBytes = 2 * 1024 * 1024;

bool directorySafe(const QFileInfo& dir)
{
    return dir.isAbsolute() && dir.isDir() && !dir.isRoot() && !dir.isSymLink() &&
           !dir.isJunction() && dir.isReadable() && dir.isWritable();
}

QByteArray readStable(const QString& path, qint64 size, qint64 modified)
{
    const auto matches = [&](const QFileInfo& file) {
        return file.isFile() && !file.isSymLink() && file.size() == size &&
               file.lastModified().toMSecsSinceEpoch() == modified;
    };
    QFile file(path);
    if (!matches(QFileInfo(path)) || !file.open(QIODevice::ReadOnly)) return {};
    auto bytes = file.read(maxBytes + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() != size || !matches(QFileInfo(path))) return {};
    return bytes;
}

QByteArray fingerprint(const QString& path, qint64 modified, const QByteArray& bytes)
{
    QCryptographicHash digest(QCryptographicHash::Sha256);
    digest.addData(path.toUtf8());
    digest.addData(QByteArrayView("\0", 1));
    digest.addData(QByteArray::number(modified));
    digest.addData(QByteArrayView("\0", 1));
    digest.addData(bytes);
    return digest.result();
}

bool archive(const QString& path, qint64 size, qint64 modified, const QByteArray& token)
{
    const QFileInfo input(path);
    const auto inbox = input.absoluteDir();
    const auto archivePath = inbox.filePath(QStringLiteral("processed"));
    if (!directorySafe(QFileInfo(inbox.absolutePath())) || !inbox.mkpath(QStringLiteral("processed")) ||
        !directorySafe(QFileInfo(archivePath))) return false;
    const auto bytes = readStable(path, size, modified);
    if (bytes.isEmpty() || fingerprint(path, modified, bytes) != token) return false;
    const QDir output(archivePath);
    auto target = output.filePath(input.fileName());
    if (QFileInfo::exists(target)) {
        const auto suffix = QString::fromLatin1(token.first(8).toHex());
        target = output.filePath(input.completeBaseName() + "-" + suffix + "." + input.suffix());
        // A producer can resend the same bytes with the same timestamp.
        // The import token must stay stable, but each archive name must be free.
        if (QFileInfo::exists(target) || QFileInfo(target).fileName().toUtf8().size() > 255)
            target = output.filePath(QUuid::createUuid().toString(QUuid::Id128) + "." + input.suffix());
    }
    return QFile::rename(path, target);
}
} // namespace

std::string InboxBatch::entryId(const QByteArray& source, std::uint64_t handle) const
{
    QCryptographicHash digest(QCryptographicHash::Sha256);
    digest.addData(token);
    const auto pending = DownloadScope::unresolved;
    digest.addData(QByteArrayView(source).sliced(source.startsWith(pending.data()) ? qsizetype(pending.size()) : 0));
    digest.addData(QByteArrayView("\0", 1));
    digest.addData(QByteArray::number(static_cast<qulonglong>(handle)));
    return digest.result().first(16).toHex().toStdString();
}

void InboxBatch::acknowledge(bool accepted)
{
    ok &= accepted;
    if (--remaining == 0) finished(ok);
}

WatchFolder::WatchFolder(DesktopPreferences& prefs, TransferController& transfers, ProxyController& proxies,
                         FindAccount findAccount)
    : prefs_(prefs), transfers_(transfers), proxies_(proxies), findAccount_(std::move(findAccount))
{
    io_.setMaxThreadCount(1);
    resolver_.setTransferController(transfers);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &WatchFolder::scan);
    connect(&prefs_, &DesktopPreferences::watchChanged, this, &WatchFolder::reset);
    connect(&prefs_, &DesktopPreferences::destinationChanged, this, &WatchFolder::reset);
    connect(&prefs_, &DesktopPreferences::downloadAccountChanged, this, &WatchFolder::reset);
    connect(&resolver_, &PublicFolderController::reviewSelection, this, [this] {
        resolver_.inbox_.reset();
        resolver_.close();
        advance(false);
    });
    reset();
}

WatchFolder::~WatchFolder()
{
    resolver_.requestShutdown();
    io_.waitForDone();
}

void WatchFolder::reset()
{
    ++generation_;
    timer_.stop();
    resolver_.cancel();
    resolver_.inbox_.reset();
    inputs_.clear();
    error_.clear();
    prefs_.setWatchError({});
    if (prefs_.watchEnabled()) timer_.start(0);
}

void WatchFolder::scan()
{
    if (!prefs_.watchEnabled()) return;
    if (!transfers_.canQueue() || resolver_.busy()) {
        timer_.start(1000);
        return;
    }
    const auto path = prefs_.watchUrl().toLocalFile();
    const auto output = prefs_.destination().toLocalFile();
    io_.start([this, generation = generation_, path, output] {
        QList<Input> files;
        const bool valid = DesktopPreferences::validWatchPath(path, output);
        if (valid) {
            QDirIterator entries(path, {"*.txt"}, QDir::Files | QDir::NoSymLinks);
            while (entries.hasNext()) {
                const auto f = entries.nextFileInfo();
                if (f.isFile() && !f.isSymLink() && f.suffix().compare("txt", Qt::CaseInsensitive) == 0)
                    files.append({f.absoluteFilePath(), f.size(), f.lastModified().toMSecsSinceEpoch(), {}});
            }
        }
        QMetaObject::invokeMethod(this, [this, generation, files = std::move(files), valid, path]() mutable {
            if (generation != generation_) return;
            error_ = valid ? QString{} : path;
            inputs_ = std::move(files);
            // Give producers time to finish writing, even for brand-new files.
            QTimer::singleShot(inputs_.isEmpty() ? 0 : 1000, this, [this, generation] {
                if (generation == generation_) next();
            });
        });
    });
}

void WatchFolder::next()
{
    if (inputs_.isEmpty() || !transfers_.canQueue()) {
        prefs_.setWatchError(error_);
        timer_.start(prefs_.watchInterval() * 1000);
        return;
    }
    current_ = inputs_.takeFirst();
    io_.start([this, generation = generation_, input = current_] {
        QStringList links;
        QByteArray token;
        if (input.size > 0 && input.size <= maxBytes && directorySafe(QFileInfo(QFileInfo(input.path).absolutePath()))) {
            const auto bytes = readStable(input.path, input.size, input.modified);
            if (!bytes.isEmpty()) {
                const auto codec = QStringConverter::encodingForData(bytes).value_or(QStringConverter::Utf8);
                QStringDecoder decoder(codec, QStringConverter::Flag::Stateless);
                const QString text = decoder(bytes);
                if (!decoder.hasError() && !text.contains(QChar::Null)) {
                    links = DesktopPreferences::extractLinks(text);
                    token = fingerprint(input.path, input.modified, bytes);
                }
            }
        }
        QMetaObject::invokeMethod(this, [this, generation, token, links] {
            if (generation != generation_) return;
            current_.token = token;
            submit(links);
        });
    });
}

void WatchFolder::submit(QStringList links)
{
    if (links.isEmpty()) return advance(false);
    QObject* account = nullptr;
    const auto key = prefs_.downloadAccount();
    if (!key.isEmpty() && std::ranges::any_of(links, [this](const auto& link) { return transfers_.usesDownloadAccount(link); })) {
        account = findAccount_(key);
        if (!account) return advance(false);
    }
    if (!resolver_.selectDownloadAccount(account)) return advance(false);
    auto batch = std::make_shared<InboxBatch>();
    batch->token = current_.token;
    batch->finished = [self = QPointer<WatchFolder>(this), generation = generation_](bool ok) {
        if (self && self->generation_ == generation) self->complete(ok);
    };
    resolver_.inbox_ = std::move(batch);
    resolver_.addFiles(links, prefs_.destination(), proxies_.requiredByDefault());
}

void WatchFolder::complete(bool accepted)
{
    if (!accepted) return advance(false);
    io_.start([this, generation = generation_, input = current_] {
        const bool moved = archive(input.path, input.size, input.modified, input.token);
        QMetaObject::invokeMethod(this, [this, generation, moved] {
            if (generation == generation_) advance(moved);
        });
    });
}

void WatchFolder::advance(bool success)
{
    if (!success && error_.isEmpty()) error_ = QFileInfo(current_.path).fileName();
    next();
}

} // namespace mb2::desktop
