#include "mega/sdk_checkpoint.hpp"
#include "mega/mc_checkpoint.hpp"

#include <mega/download_checkpoint.h>
#include <megaapi.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace mb2::mega_service::detail {
namespace {
namespace fs = std::filesystem;
using megacrypter::Checkpoint;

class SdkCheckpoint final : public mega::DownloadCheckpoint {
public:
    SdkCheckpoint(std::string id, core::StopToken stop) : id_(std::move(id)), stop_(std::move(stop)) {}
    ~SdkCheckpoint() override { OPENSSL_cleanse(key_.data(), key_.size()); }

    fs::path open(const fs::path& parent)
    {
        const auto directory = ledger_.open(parent, id_, true);
        if (directory.empty()) return {};
        const auto file = directory / "sdk.part";
        const auto completed = directory / "download";
        std::error_code ec;
        const bool present = fs::symlink_status(file, ec).type() != fs::file_type::not_found;
        if (present && !Checkpoint::safeFile(file)) return {};
        // A crash between the SDK rename and final publication leaves a complete
        // file. Recover through the same receipt and SDK checks as a partial one.
        if (fs::symlink_status(completed, ec).type() != fs::file_type::not_found) {
            if (present || !Checkpoint::safeFile(completed) || !QFile::rename(completed, file))
                return {};
        }
        directory_ = directory;
        return directory_;
    }

    bool owns(const fs::path& path) const { return !directory_.empty() && path == directory_; }

    bool bind(int64_t size, const unsigned char* key, int64_t iv, int64_t meta) noexcept override
    {
        try {
            if (size < 0 || !ledger_.active() || directory_.empty()) return false;
            const auto part = directory_ / "sdk.part";
            std::error_code ec;
            if (fs::symlink_status(part, ec).type() != fs::file_type::not_found) {
                if (!Checkpoint::safeFile(part)) return false;
                const auto bytes = fs::file_size(part, ec);
                if (ec) return false;
                if (bytes > static_cast<uint64_t>(size)) {
                    // A shorter replacement cannot reuse any receipt.
                    fs::resize_file(part, 0, ec);
                    if (ec) return false;
                } else if (bytes != 0) {
                    input_ = std::make_unique<QFile>(part);
                    if (!input_->open(QIODevice::ReadOnly | QIODevice::ExistingOnly)) {
                        input_.reset();
                        return false;
                    }
                    available_ = static_cast<qint64>(bytes);
                }
            }
            std::memcpy(key_.data(), key, 16);
            qToLittleEndian<qint64>(iv, key_.data() + 16);
            qToLittleEndian<qint64>(meta, key_.data() + 24);
            qToLittleEndian<qint64>(size, key_.data() + 32);
            return true;
        } catch (...) { return false; }
    }

    Read read(int64_t offset, unsigned char* data, unsigned length) noexcept override
    {
        if (!input_ || stop_.stop_requested() || offset > available_ - length) return Read::stop;
        try {
            const auto receipt = ledger_.receipt(offset);
            if (!receipt) return Read::stop;
            if (receipt->empty() || !input_->seek(offset) ||
                input_->read(reinterpret_cast<char*>(data), length) != length) return Read::missing;
            const auto actual = tag(offset, data, length);
            if (actual.size() == receipt->size() &&
                !CRYPTO_memcmp(receipt->data(), actual.constData(), 32)) return Read::verified;
            return Read::missing;
        } catch (...) { return Read::stop; }
    }

    void endRead() noexcept override { input_.reset(); }
    std::atomic_bool writeFailed{false};

    void record(int64_t offset, const unsigned char* data, unsigned length) noexcept override
    {
        try {
            if (!ledger_.record(offset, tag(offset, data, length))) writeFailed.store(true);
        } catch (...) { writeFailed.store(true); }
    }

private:
    QByteArray tag(int64_t offset, const unsigned char* data, unsigned length)
    {
        // Distinct fixed-length HMAC key per file, size and chunk. Use the
        // SDK's plaintext buffer in place without modifying it or copying a MiB.
        qToLittleEndian<qint64>(offset, key_.data() + 40);
        QByteArray digest(32, Qt::Uninitialized);
        unsigned written = 0;
        if (!HMAC(EVP_sha256(), key_.data(), static_cast<int>(key_.size()), data, length,
                  reinterpret_cast<unsigned char*>(digest.data()), &written) || written != 32) return {};
        return digest;
    }

    std::array<unsigned char, 48> key_{};
    std::string id_;
    core::StopToken stop_;
    Checkpoint ledger_;
    fs::path directory_;
    std::unique_ptr<QFile> input_;
    qint64 available_ = 0;
};
} // namespace

SdkResume sdkResume(std::string id, core::StopToken stop)
{
    auto checkpoint = std::make_shared<SdkCheckpoint>(std::move(id), std::move(stop));
    return {[checkpoint](const fs::path& parent) { return checkpoint->open(parent); },
            checkpoint, [checkpoint](const fs::path& path) { return checkpoint->owns(path); },
            [checkpoint] { return checkpoint->writeFailed.load(); }};
}

bool canRetrySdkDownload(const FileResult& result, const fs::path& destination, std::string_view id,
                         const fs::path& temporaryFolder)
{
    using Error = mega::MegaError;
    if (result.status == Status::sdkError) {
        switch (result.sdkError) {
        case Error::API_EWRITE:
        case Error::API_EREAD:
        case Error::API_EAGAIN:
        case Error::API_ETEMPUNAVAIL:
        case Error::API_ETOOMANYCONNECTIONS:
        case Error::API_EOVERQUOTA:
        case Error::API_ERATELIMIT: break;
        default: return false;
        }
    } else if (result.status != Status::unsafeDestination && result.status != Status::timedOut) return false;
    return Checkpoint::hasData(destination, id, temporaryFolder);
}
} // namespace mb2::mega_service::detail
