#pragma once

#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <zlib.h>

namespace mb2::desktop::settings_zip {

// A single uncompressed JSON member. Restrict imports to the exact layout
// generated here. No filesystem extraction, paths, extensions or decompressor.
inline constexpr quint16 nameSize = sizeof("settings.json") - 1;
inline constexpr qsizetype overhead = 30 + 46 + 22 + 2 * nameSize;
inline constexpr qsizetype limit = 9 * 1024 * 1024;

inline QByteArray encode(const QByteArray& json)
{
    if (json.isEmpty() || json.size() > limit) return {};
    const auto size = static_cast<quint32>(json.size());
    const auto crc = static_cast<quint32>(crc32(0, reinterpret_cast<const Bytef*>(json.constData()), size));
    QByteArray bytes;
    bytes.reserve(overhead + json.size());
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    constexpr quint16 zero = 0, version = 20;
    const auto header = [&] {
        out << version << zero << zero << zero << quint16{33} << crc << size << size << nameSize << zero;
    };
    out << quint32{0x04034b50};
    header();
    out.writeRawData("settings.json", nameSize);
    out.writeRawData(json.constData(), static_cast<int>(size));
    const auto offset = static_cast<quint32>(bytes.size());
    out << quint32{0x02014b50} << version;
    header();
    out << zero << zero << zero << quint32{0} << quint32{0};
    out.writeRawData("settings.json", nameSize);
    const auto length = static_cast<quint32>(bytes.size()) - offset;
    out << quint32{0x06054b50} << zero << zero << quint16{1} << quint16{1} << length << offset << zero;
    return out.status() == QDataStream::Ok && bytes.size() == overhead + json.size() ? bytes : QByteArray{};
}

inline QByteArray decode(const QByteArray& bytes)
{
    if (bytes.size() <= overhead || bytes.size() > limit + overhead) return {};
    const auto json = bytes.mid(30 + nameSize, bytes.size() - overhead);
    return encode(json) == bytes ? json : QByteArray{};
}

} // namespace mb2::desktop::settings_zip
