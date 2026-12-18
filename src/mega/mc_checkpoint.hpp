#pragma once

#include <QByteArrayView>
#include <QFile>
#include <optional>
#include <filesystem>
#include <string_view>

namespace mb2::megacrypter {

// One private workspace for each durable queue entry. The marker
// and per-chunk receipts contain no original link, URL, password or MEGA key.
class Checkpoint {
public:
    std::filesystem::path open(const std::filesystem::path& parent, std::string_view id, bool sdk = false);
    static bool hasData(const std::filesystem::path& destination, std::string_view id,
                        const std::filesystem::path& temporaryFolder);
    bool active() const { return ledger_.isOpen(); }
    void close() { window_.clear(); ledger_.close(); }
    // nullopt ends the scan. An empty view skips a gap. A nonempty tag is
    // valid until the next call on this checkpoint.
    std::optional<QByteArrayView> receipt(qint64 offset);
    bool record(qint64 offset, const QByteArray& mac);
    static bool safeFile(const std::filesystem::path& file);
    static QByteArray tag(const QByteArray& key, qint64 size, qint64 offset,
                          char* paddedData, qint64 length);
private:
    QFile ledger_;
    QByteArray window_;
    qint64 windowStart_ = 0;
};

} // namespace mb2::megacrypter
