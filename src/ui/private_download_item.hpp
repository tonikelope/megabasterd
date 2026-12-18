#pragma once

#include "mega/private_download.hpp"
#include <QDataStream>
#include <QIODevice>
#include <QString>

namespace mb2::desktop {

// This descriptor lives in the vault, never on the clipboard. It cannot authorize
// a transfer. Each attempt needs an open session and a fresh SDK authorization.
struct PrivateDownloadItem {
    mega_service::DriveDownload node;
    QString account;
    int depth = 0;
    static constexpr auto tag = "mb2-drive:1:";

    QByteArray encode() const {
        const auto label = account.toUtf8();
        QByteArray result;
        QDataStream out(&result, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << quint64(node.identity) << quint64(node.parent) << quint64(node.handle)
            << qint64(node.size) << quint8(node.folder) << quint8(depth) << quint16(label.size());
        result += label;
        result.append(node.name.data(), static_cast<qsizetype>(node.name.size()));
        return tag + result;
    }

    static std::optional<PrivateDownloadItem> decode(std::string_view input) {
        if (!input.starts_with(tag)) return {};
        input.remove_prefix(std::string_view(tag).size());
        constexpr std::size_t header = 36;
        if (input.size() <= header || input.size() > 8192) return {};
        QDataStream in(QByteArray::fromRawData(input.data(), header));
        in.setVersion(QDataStream::Qt_6_0);
        quint64 identity, parent, handle;
        qint64 size;
        quint8 folder, depth;
        quint16 label;
        in >> identity >> parent >> handle >> size >> folder >> depth >> label;
        input.remove_prefix(header);
        if (in.status() != QDataStream::Ok || !identity || !parent || !handle || size < 0 ||
            folder > 1 || (folder && size) || depth > 128 || label >= input.size()) return {};
        const auto account = QString::fromUtf8(input.data(), label);
        input.remove_prefix(label);
        if (input.find('\0') != input.npos) return {};
        return PrivateDownloadItem{{identity, parent, handle, size, std::string(input), folder != 0}, account, depth};
    }
};
} // namespace mb2::desktop
