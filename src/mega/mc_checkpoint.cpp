#include "mega/mc_checkpoint.hpp"
#include "core/temporary_folder.hpp"
#include "core/recovery_permissions.hpp"
#include "mega/megacrypter.hpp"
#include "mega/download_transport.hpp"

#include <QCryptographicHash>
#include <QtEndian>
#include <QTemporaryDir>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "mega/volume_staging.hpp"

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
    return mega_service::staging::recoveryEntry(path, directory);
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

// Pre-fix jobs may have verified chunks in the old cache. Import only
// recognized files, into the selected volume, before opening the ledger.
// Interrupted imports leave the original intact for the next retry.
bool importLegacy(const fs::path& folder, std::string_view id, bool sdk)
{
    const auto cache = mega_service::staging::legacyCachePath();
    if (cache.empty()) return true;
    const auto previous = location(cache, id);
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(previous, ec))) return true;
    if (!owned(previous, id, sdk)) return false;
    QTemporaryDir pending(QString::fromStdU16String((folder.parent_path() / ".mb2-import-XXXXXX").u16string()));
    if (!pending.isValid()) return false;
    const auto stage = fs::path(pending.path().toStdU16String());
    if (!normalEntry(stage, true)) return false;
    const auto data = sdk && fs::symlink_status(previous / "sdk.part", ec).type() != fs::file_type::not_found
                      ? "sdk.part" : "download";
    if (sdk && data == std::string_view("sdk.part") && fs::exists(previous / "download", ec)) return false;
    for (const auto* name : {"chunks", data}) {
        const auto from = previous / name;
        if (fs::symlink_status(from, ec).type() == fs::file_type::not_found) continue;
        if (!normalEntry(from, false)) return false;
        QFile input(from);
        if (!input.open(QIODevice::ReadOnly | QIODevice::ExistingOnly)) return false;
        mega_service::staging::Output output(stage / name);
        if (!output) return false;
        const auto size = input.size();
        qint64 copied = 0;
        while (copied < size) {
            const auto block = input.read(1024 * 1024);
            if (block.isEmpty() || !output.write(block.constData(), static_cast<std::size_t>(block.size())))
                return false;
            copied += block.size();
        }
        output.close();
        if (!output || copied != size || input.size() != size) return false;
    }
    if (!owned(stage, id, sdk) || mega_service::detail::publishWithoutReplacement(stage, folder)) return false;
    pending.setAutoRemove(false);
    if (normalEntry(previous / data, false) && !fs::remove(previous / data, ec)) return true;
    fs::remove(previous / "chunks", ec);
    fs::remove(previous, ec);
    return true;
}
} // namespace

bool Checkpoint::safeFile(const fs::path& file) { return normalEntry(file, false); }

fs::path Checkpoint::open(const fs::path& parent, std::string_view id, bool sdk)
{
    if (!validId(id)) return {};
    auto folder = location(parent, id);
    std::error_code status;
    if (fs::symlink_status(folder, status).type() == fs::file_type::not_found &&
        !importLegacy(folder, id, sdk)) return {};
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
    const auto parent = fs::canonical(custom ? temporaryFolder : destination.parent_path(), ec);
    if (!ec && (!custom || parent == temporaryFolder)) {
        folder = location(parent, id);
        if (fs::symlink_status(folder, ec).type() != fs::file_type::not_found) {
            if (owned(folder, id)) return Workspace::owned;
            return owned(folder, id, true) ? Workspace::sdk : Workspace::unavailable;
        }
    } else if (custom || ec != std::errc::no_such_file_or_directory) {
        return Workspace::unavailable;
    }
    // Older versions may have stored this job on another volume.
    const auto cache = mega_service::staging::legacyCachePath();
    if (cache.empty()) return Workspace::absent;
    folder = location(cache, id);
    if (!fs::exists(fs::symlink_status(folder, ec))) return Workspace::absent;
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
