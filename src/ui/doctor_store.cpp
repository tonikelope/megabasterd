#include "doctor_store.hpp"
#include "account_email.hpp"
#include "sealed_file.hpp"
#include <QDataStream>

namespace mb2::desktop::doctor {
namespace {
constexpr int maxIndex = 192 * 1024 * 1024;
constexpr sealed::Format format{"MB2BOOK1", platform::CredentialKind::importedAccount};
using sealed::Buffer;
using sealed::valid;

bool decode(Buffer& buffer, QList<QByteArray>& ids, QHash<QByteArray, Account>& records) {
    QDataStream in(buffer.data);
    in.setVersion(QDataStream::Qt_6_0);
    QSet<QByteArray> seen;
    quint32 count = 0;
    in >> count;
    if (count > 10000) return false;
    for (quint32 i = 0; i < count; ++i) {
        QByteArray id;
        bool included = false;
        in >> id >> included;
        if (!valid(id) || seen.contains(id)) return false;
        seen.insert(id);
        ids.append(id);
        if (!included) continue;
        Account row;
        Buffer password;
        auto data = std::make_shared<cache::Imported>();
        auto& info = data->info;
        quint32 nodes = 0;
        in >> row.email >> password.data >> row.excluded >> info.updated >> info.knownFree
           >> info.files >> info.folders >> info.links >> nodes;
        if (!validAccountEmail(row.email) || password.data.isEmpty() || password.data.size() > 4096 ||
            nodes > 1000000 || in.status() != QDataStream::Ok) return false;
        row.password = std::make_shared<platform::Secret>(
            std::as_bytes(std::span(password.data.constData(), static_cast<size_t>(password.data.size()))));
        for (quint32 j = 0; j < nodes; ++j) {
            cache::Imported::Node node{};
            in >> node.path >> node.folder >> node.size >> node.handle >> node.link;
            if (in.status() != QDataStream::Ok || node.path.isEmpty()) return false;
            data->nodes.append(std::move(node));
        }
        row.data = std::move(data);
        records.insert(id, std::move(row));
    }
    return in.status() == QDataStream::Ok && in.atEnd();
}
} // namespace

bool Store::load(const QString& path, QList<QByteArray>& ids) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxIndex) return false;
    if (file.peek(8) != format.prefix) {
        QSet<QByteArray> seen;
        while (!file.atEnd()) {
            auto line = file.readLine(35);
            if (line.size() != 33 || !line.endsWith('\n')) return false;
            line.chop(1);
            if (!valid(line) || seen.contains(line) || ids.size() >= 10000) return false;
            seen.insert(line);
            ids.append(line);
        }
        return file.error() == QFile::NoError;
    }
    Buffer plain;
    return format.read(file, keyId, plain) && decode(plain, ids, records);
}

bool Store::save(const QString& path, const QList<QByteArray>& ids) {
    if (ids.size() > 10000) return false;
    if (records.isEmpty()) {
        QByteArray raw;
        for (const auto& id : ids) raw.append(id).append('\n');
        if (!sealed::commit(path, raw)) return false;
        if (!keyId.isEmpty()) {
            (void)platform::eraseCredential(format.credential(keyId));
            keyId.clear();
        }
        return true;
    }
    Buffer plain;
    QDataStream out(&plain.data, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << quint32(ids.size());
    for (const auto& id : ids) {
        const auto row = records.constFind(id);
        out << id << (row != records.cend());
        if (row == records.cend()) continue;
        const auto bytes = row->password->bytes();
        const auto& data = *row->data;
        const auto& info = data.info;
        out << row->email << QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()))
            << row->excluded << info.updated << info.knownFree << info.files << info.folders << info.links << quint32(data.nodes.size());
        for (const auto& node : data.nodes) out << node.path << node.folder << node.size << node.handle << node.link;
        if (out.status() != QDataStream::Ok || plain.data.size() > maxIndex - 128) return false;
    }
    return out.status() == QDataStream::Ok && format.write(path, keyId, plain);
}
} // namespace mb2::desktop::doctor
