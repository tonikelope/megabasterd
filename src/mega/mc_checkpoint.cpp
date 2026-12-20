#include "mega/mc_checkpoint.hpp"
#include "core/temporary_folder.hpp"
#include "core/recovery_permissions.hpp"
#include "mega/megacrypter.hpp"
#include "mega/download_transport.hpp"

#include <QCryptographicHash>
#include <QtEndian>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#ifdef __linux__
#include "mega/linux_staging.hpp"
#endif
#endif

namespace mb2::megacrypter {
namespace {
namespace fs = std::filesystem;
constexpr qint64 digestSize = 32;

bool validId(std::string_view id)
{
    return id.size() == 32 && std::ranges::all_of(id, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

QByteArray digest(QByteArray domain, std::string_view id)
{
    domain.append(id.data(), static_cast<qsizetype>(id.size()));
    return QCryptographicHash::hash(domain, QCryptographicHash::Sha256);
}

fs::path location(const fs::path& parent, std::string_view id)
{
    return parent / (".megabasterd2-" + digest("mc-directory-v1", id).first(16).toHex().toStdString() + ".mctemp");
}

bool normalEntry(const fs::path& path, bool directory)
{
#ifdef _WIN32
    std::error_code ec;
    if (fs::symlink_status(path, ec).type() != (directory ? fs::file_type::directory : fs::file_type::regular) || ec)
        return false;
    const auto flags = GetFileAttributesW(path.c_str());
    if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return directory || (fs::hard_link_count(path, ec) == 1 && !ec);
#else
    return core::recoveryEntryAllowed(path, directory);
#endif
}

// MEGA uses 128 KiB, 256 KiB, ... 1 MiB, then 1 MiB per chunk.
// Direct addressing keeps the journal bounded even after repeated crashes.
qint64 receiptPosition(qint64 offset)
{
    constexpr qint64 unit = 128 * 1024;
    qint64 i = 0;
    for (; i < 7 && offset > 0; ++i) offset -= (i + 1) * unit;
    return digestSize * (1 + i + offset / (8 * unit));
}

bool owned(const fs::path& folder, std::string_view id, bool sdk = false)
{
    const auto path = folder / "chunks";
    if (!normalEntry(folder, true) || !normalEntry(path, false)) return false;
    QFile ledger(path);
    return ledger.open(QIODevice::ReadOnly | QIODevice::ExistingOnly) &&
        ledger.read(digestSize) == digest(sdk ? "sdk-receipts-v1" : "mc-receipts-v1", id);
}
} // namespace

bool Checkpoint::safeFile(const fs::path& file) { return normalEntry(file, false); }

fs::path Checkpoint::open(const fs::path& parent, std::string_view id, bool sdk)
{
    if (!validId(id)) return {};
    auto folder = location(parent, id);
#ifdef __linux__
    // A previous SMB attempt may still own verified blocks even when the
    // share has disappeared and its mount point now looks like a local disk.
    const auto cache = mega_service::linux_io::cachePath();
    if (!cache.empty() && cache != parent) {
        std::error_code ec;
        const auto previous = location(cache, id);
        // A symlink or an inaccessible entry is not evidence that the old
        // checkpoint vanished. Never create a competing copy under a mount.
        if (previous != folder && fs::symlink_status(previous, ec).type() != fs::file_type::not_found &&
            !fs::equivalent(cache, parent, ec)) return {};
    }
#endif
    const auto path = folder / "chunks";
    ledger_.setFileName(path);
    if (mega_service::detail::createPrivateDirectory(folder)) {
        if (!normalEntry(folder, true) ||
            !ledger_.open(QIODevice::ReadWrite | QIODevice::NewOnly | QIODevice::Unbuffered)) {
            std::error_code ec;
            fs::remove(folder, ec);
            return {};
        }
        if (ledger_.write(digest(sdk ? "sdk-receipts-v1" : "mc-receipts-v1", id)) != digestSize || !ledger_.flush()) {
            ledger_.remove();
            std::error_code ec;
            fs::remove(folder, ec);
            return {};
        }
    } else if (!owned(folder, id, sdk) ||
               !ledger_.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered)) return {};
    return folder;
}

std::optional<QByteArrayView> Checkpoint::receipt(qint64 offset)
{
    // One small ledger read covers 128 chunks. Never read or hash the
    // corresponding data for zero-filled holes left by out-of-order slots.
    const auto position = receiptPosition(offset);
    if (position < windowStart_ || position - windowStart_ >= window_.size()) {
        if (!ledger_.seek(position)) return std::nullopt;
        window_ = ledger_.read(4096);
        windowStart_ = position;
    }
    const auto index = position - windowStart_;
    if (window_.size() - index < digestSize) return std::nullopt;
    const auto tag = QByteArrayView(window_).sliced(index, digestSize);
    if (std::ranges::all_of(tag, [](char c) { return !c; })) return QByteArrayView{};
    return tag;
}

bool Checkpoint::record(qint64 offset, const QByteArray& mac)
{
    window_.clear();
    return mac.size() == digestSize && ledger_.seek(receiptPosition(offset)) && ledger_.write(mac) == digestSize;
}

QByteArray Checkpoint::tag(const QByteArray& key, qint64 size, qint64 offset, char* paddedData, qint64 length)
{
    // Reuse the SDK padding. The tag is valid for this exact file, size and
    // chunk position. The SDK's complete-file MAC is still mandatory.
    qToLittleEndian(offset, paddedData + length);
    qToLittleEndian(size, paddedData + length + 8);
    QByteArray mac(digestSize, Qt::Uninitialized);
    unsigned written = 0;
    if (key.size() != 32 || !HMAC(EVP_sha256(), key.constData(), 32,
            reinterpret_cast<unsigned char*>(paddedData), static_cast<std::size_t>(length + 16),
            reinterpret_cast<unsigned char*>(mac.data()), &written) || written != digestSize) return {};
    return mac;
}

namespace {
enum class Workspace { absent, owned, sdk, unavailable };
Workspace lookup(const fs::path& destination, std::string_view id, const fs::path& temporaryFolder, fs::path& folder)
{
    if (!validId(id) || !destination.is_absolute()) return Workspace::unavailable;
    std::error_code ec;
    const bool custom = !temporaryFolder.empty();
    if (custom && !core::validTemporaryFolder(temporaryFolder)) return Workspace::unavailable;
#ifdef __linux__
    // Cleanup and retry must not lose local receipts on an offline share.
    const auto cache = mega_service::linux_io::cachePath();
    if (!cache.empty()) {
        folder = location(cache, id);
        if (fs::symlink_status(folder, ec).type() != fs::file_type::not_found) {
            if (owned(folder, id)) return Workspace::owned;
            // Do not forget the cached job if an offline mount looks empty
            // and its local recovery permissions have changed.
            return owned(folder, id, true) ? Workspace::sdk : Workspace::unavailable;
        }
    }
#endif
    const auto parent = fs::canonical(custom ? temporaryFolder : destination.parent_path(), ec);
    // Keep a cleanup request if the user has disconnected the temporary drive.
    if (custom && (ec || parent != temporaryFolder)) return Workspace::unavailable;
    if (ec) return ec == std::errc::no_such_file_or_directory && fs::is_directory(destination.root_path(), ec)
        ? Workspace::absent : Workspace::unavailable;
    const auto workspace = mega_service::detail::checkpointParent(parent);
    if (workspace.empty()) return Workspace::unavailable;
    folder = location(workspace, id);
    if (fs::symlink_status(folder, ec).type() == fs::file_type::not_found) return Workspace::absent;
    if (owned(folder, id)) return Workspace::owned;
    return owned(folder, id, true) ? Workspace::sdk : Workspace::unavailable;
}
} // namespace

bool Checkpoint::hasData(const fs::path& destination, std::string_view id, const fs::path& temporaryFolder)
{
    fs::path folder;
    const auto status = lookup(destination, id, temporaryFolder, folder);
    if (status == Workspace::sdk) return safeFile(folder / "sdk.part") || safeFile(folder / "download");
    return status == Workspace::owned && safeFile(folder / "download");
}

bool discardPartial(const fs::path& destination, std::string_view id, const fs::path& temporaryFolder)
{
    fs::path folder;
    const auto status = lookup(destination, id, temporaryFolder, folder);
    if (status != Workspace::owned && status != Workspace::sdk) return status == Workspace::absent;
    std::error_code ec;
    const auto removeData = [&](const fs::path& data) {
        return fs::symlink_status(data, ec).type() == fs::file_type::not_found ||
               (Checkpoint::safeFile(data) && fs::remove(data, ec));
    };
    if (!removeData(folder / "download") ||
        (status == Workspace::sdk && !removeData(folder / "sdk.part"))) return false;
    // Never recursively remove a recovered directory or an unknown child.
    if (!fs::remove(folder / "chunks", ec)) return false;
    fs::remove(folder, ec);
    return true;
}
} // namespace mb2::megacrypter
