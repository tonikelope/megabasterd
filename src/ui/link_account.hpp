#pragma once

#include "account_email.hpp"
#include <QDataStream>
#include <QIODevice>
#include <optional>
#include <string_view>

namespace mb2::desktop {

// Vault-only metadata. It identifies the account to ask for a fresh grant,
// never a password, session string or reusable authorization.
struct LinkAccount {
    quint64 identity = 0;
    QString email;
    static constexpr auto tag = "mb2-account:1:";

    bool valid() const {
        return identity && identity != ~quint64{} && validAccountEmail(email);
    }
    static QByteArray key(quint64 id) {
        return QCryptographicHash::hash("drive:" + QByteArray::number(id),
                                        QCryptographicHash::Sha256).first(16).toHex();
    }
    QByteArray wrap(const QByteArray& source) const {
        const auto label = email.toUtf8();
        QByteArray result;
        QDataStream out(&result, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << identity << quint16(label.size());
        return tag + result + label + source;
    }
    static std::optional<LinkAccount> peel(std::string_view& source) {
        constexpr auto prefix = std::string_view{tag}.size();
        constexpr auto header = sizeof(quint64) + sizeof(quint16);
        if (!source.starts_with(tag) || source.size() <= prefix + header) return {};
        QDataStream in(QByteArray::fromRawData(source.data() + prefix, header));
        in.setVersion(QDataStream::Qt_6_0);
        LinkAccount account;
        quint16 length = 0;
        in >> account.identity >> length;
        if (in.status() != QDataStream::Ok || length > 1280 || source.size() <= prefix + header + length) return {};
        const auto label = QByteArray::fromRawData(source.data() + prefix + header, length);
        account.email = QString::fromUtf8(label);
        if (!account.valid() || account.email.toUtf8() != label) return {};
        source.remove_prefix(prefix + header + length);
        return account;
    }
};

} // namespace mb2::desktop
