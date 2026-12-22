#include "doctor_import.hpp"
#include "account_email.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtEndian>
#include <array>
#include <deque>
#include <stdexcept>
#include <utility>
#include <sodium.h>
#include <openssl/evp.h>
#include <openssl/err.h>

namespace mb2::desktop::doctor {
namespace {
[[noreturn]] void reject() { throw std::runtime_error("Invalid MegaDoctor data"); }
void require(bool ok) { if (!ok) reject(); }
constexpr int maxSize = 128 * 1024 * 1024;
constexpr std::array names{"accounts", "nodes", "public_links", "free_space_cache", "excluded_accounts"};

// Read-only compatibility with MegaDoctor's SecureObjectFile. This historical
// format has no authentication tag. Always parse the full bounded grammar.
struct LegacyKey {
    std::array<unsigned char, 32> bytes{};
    ~LegacyKey() { sodium_memzero(bytes.data(), bytes.size()); }

    void derive(const platform::Secret& master) {
        const auto pass = master.bytes();
        require(!pass.empty() && pass.size() <= 4096);
        const auto salt = QByteArray::fromBase64("megadoctor");
        require(PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(pass.data()), static_cast<int>(pass.size()),
                                  reinterpret_cast<const unsigned char*>(salt.constData()), static_cast<int>(salt.size()),
                                  65536, EVP_sha256(), static_cast<int>(bytes.size()), bytes.data()) == 1);
    }

    QByteArrayView open(QByteArray& data) const {
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
        auto* p = reinterpret_cast<unsigned char*>(data.data());
        int written = 0, tail = 0;
        // A single, block-aligned update leaves one block for Final. Keep the
        // original size so scan's guard wipes the entire allocation on failure.
        if (!ctx || EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_ecb(), nullptr, bytes.data(), nullptr) != 1 ||
            EVP_DecryptUpdate(ctx.get(), p, &written, p, static_cast<int>(data.size())) != 1 ||
            written != data.size() - 16 || EVP_DecryptFinal_ex(ctx.get(), p + written, &tail) != 1) {
            ERR_clear_error();
            reject();
        }
        return QByteArrayView(data).first(written + tail);
    }
};

struct Description {
    QByteArray name, fields;
    int flags = 0, base = 0;
};
struct Value {
    enum Type { empty, descriptor, string, number, boolean, array, object } type = empty;
    int cls = 0;
    QString text;
    qint64 integer = 0;
    std::vector<int> children;
    ~Value() { if (!text.isEmpty() && text.isDetached()) text.fill(QChar::Null); }
};

// Read just the serialization grammar emitted by the five MegaDoctor collections.
// A handle is an index, never a pointer from the stream. Classes have no executable behavior.
class Reader {
    QByteArrayView bytes;
    qsizetype pos = 0;
    int depth = 0;
    std::deque<Value> values{1};
    std::vector<Description> types{{}};
    QByteArrayView take(qsizetype length) {
        require(length >= 0 && length <= bytes.size() - pos);
        auto result = bytes.sliced(pos, length);
        pos += length;
        return result;
    }
    template<typename T> T get() { return qFromBigEndian<T>(take(sizeof(T)).data()); }
    int byte() { return get<quint8>(); }
    QByteArray ascii() { return take(get<quint16>()).toByteArray(); }
    int add(Value::Type type) {
        require(values.size() < 1500000);
        values.emplace_back().type = type;
        return static_cast<int>(values.size()) - 1;
    }
    int reference() {
        const auto n = get<quint32>();
        require(n >= 0x7e0000 && n - 0x7e0000 < values.size() - 1);
        return static_cast<int>(n - 0x7e0000 + 1);
    }
    QString modifiedUtf() {
        auto src = take(get<quint16>());
        QString result;
        result.reserve(src.size());
        for (qsizetype i = 0; i < src.size();) {
            auto c = static_cast<unsigned char>(src[i++]);
            uint code = c;
            if (c >= 128) {
                require(c >= 192 && c < 240);
                code = c & (c < 224 ? 31 : 15);
                for (int j = 0; j < (c < 224 ? 1 : 2); ++j) {
                    require(i < src.size());
                    auto d = static_cast<unsigned char>(src[i++]);
                    require((d & 192) == 128);
                    code = (code << 6) | (d & 63);
                }
                require(code >= (c < 224 ? 128u : 2048u));
            }
            require(code != 0);
            result.append(QChar(static_cast<ushort>(code)));
        }
        require(result.isValidUtf16());
        return result;
    }
    int description(int level = 0) {
        require(level < 12);
        const int tag = byte();
        if (tag == 0x70) return 0;
        if (tag == 0x71) {
            const auto& d = values[reference()];
            require(d.type == Value::descriptor && d.cls > 0);
            return d.cls;
        }
        require(tag == 0x72 && types.size() < 64);
        Description d;
        d.name = ascii();
        require(d.name == "java.lang.Long" || d.name == "java.lang.Number" || d.name == "java.lang.Boolean" ||
                d.name == "[Ljava.lang.Object;" || d.name == "[Ljava.util.concurrent.ConcurrentHashMap$Segment;" ||
                d.name == "java.util.concurrent.ConcurrentHashMap" || d.name == "java.util.concurrent.ConcurrentHashMap$Segment" ||
                d.name == "java.util.concurrent.ConcurrentLinkedQueue" ||
                d.name == "java.util.concurrent.locks.ReentrantLock" || d.name == "java.util.concurrent.locks.ReentrantLock$Sync" ||
                d.name == "java.util.concurrent.locks.ReentrantLock$NonfairSync" ||
                d.name == "java.util.concurrent.locks.AbstractQueuedSynchronizer" ||
                d.name == "java.util.concurrent.locks.AbstractOwnableSynchronizer");
        take(8);
        const int handle = add(Value::descriptor);
        d.flags = byte();
        require(d.flags == 2 || d.flags == 3);
        int fields = get<quint16>();
        require(fields <= 12);
        for (int i = 0; i < fields; ++i) {
            char type = static_cast<char>(byte());
            ascii();
            if (type == 'L' || type == '[') require(values[value()].type == Value::string);
            d.fields.append(type);
        }
        require(byte() == 0x78);
        d.base = description(level + 1);
        require(types.size() < 64);
        types.push_back(std::move(d));
        return values[handle].cls = static_cast<int>(types.size()) - 1;
    }
    void fields(Value& v, int cls) {
        const auto d = types[cls];
        if (d.base) fields(v, d.base);
        for (char f : d.fields) {
            switch (f) {
            case 'L': case '[': value(); break;
            case 'F': case 'I': take(4); break;
            case 'J': v.integer = get<qint64>(); break;
            case 'Z': v.integer = byte(); break;
            default: reject();
            }
        }
        if (d.flags & 1) {
            require(d.name == "java.util.concurrent.ConcurrentHashMap" || d.name == "java.util.concurrent.ConcurrentLinkedQueue");
            while (true) {
                require(pos < bytes.size());
                if (bytes[pos] == 0x78) { ++pos; break; }
                require(v.children.size() < 1000010);
                v.children.push_back(value());
            }
        }
    }
    int value() {
        require(++depth <= 32);
        struct Guard { int& n; ~Guard() { --n; } } guard{depth};
        const int tag = byte();
        if (tag == 0x70) return 0;
        if (tag == 0x71) return reference();
        if (tag == 0x74) {
            int id = add(Value::string);
            values[id].text = modifiedUtf();
            return id;
        }
        require(tag == 0x73 || tag == 0x75);
        int cls = description();
        require(cls > 0);
        const auto& name = types[cls].name;
        int id = add(tag == 0x75 ? Value::array : name == "java.lang.Long" ? Value::number :
                     name == "java.lang.Boolean" ? Value::boolean : Value::object);
        auto& v = values[id];
        v.cls = cls;
        require(name.startsWith('[') == (tag == 0x75));
        if (tag == 0x75) {
            const auto n = get<quint32>();
            require(n <= 64);
            for (quint32 j = 0; j < n; ++j) v.children.push_back(value());
        } else fields(v, cls);
        return id;
    }
public:
    explicit Reader(QByteArrayView data) : bytes(data) { types.reserve(64); }
    const QString& string(int h) const {
        require(values[h].type == Value::string);
        return values[h].text;
    }
    qint64 number(int h, Value::Type kind = Value::number) const {
        require(values[h].type == kind);
        return values[h].integer;
    }
    const std::vector<int>& array(int h, size_t count) const {
        require(values[h].type == Value::array && values[h].children.size() == count);
        return values[h].children;
    }
    template<typename Fn> void read(bool queue, Fn fn) {
        require(get<quint32>() == 0xaced0005);
        const auto& root = values[value()];
        require(pos == bytes.size() && root.type == Value::object);
        require(types[root.cls].name == (queue ? "java.util.concurrent.ConcurrentLinkedQueue" : "java.util.concurrent.ConcurrentHashMap"));
        const auto& data = root.children;
        size_t step = queue ? 1 : 2;
        require(data.size() >= step && data.size() % step == 0 && !data.back() && (queue || !data[data.size()-2]));
        for (size_t i = 0; i + step < data.size(); i += step) fn(string(data[i]), queue ? 0 : data[i+1]);
    }
};

template<typename Fn> QByteArray scan(const QString& directory, Fn fn) {
    require(QDir::isAbsolutePath(directory) && !directory.isEmpty());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    int left = maxSize;
    for (size_t i = 0; i < names.size(); ++i) {
        QFile file(QDir(directory).filePath("megadoctor_" + QString::fromLatin1(names[i])));
        QFileInfo info(file);
        hash.addData(QByteArray::number(i));
        if (i && !info.exists()) continue;
        require(info.isFile() && !info.isSymLink() && info.size() > 0 && info.size() <= left && file.open(QIODevice::ReadOnly));
        QByteArray bytes = file.read(left + 1);
        struct Wipe { QByteArray& b; ~Wipe() { sodium_memzero(b.data(), b.size()); } } wipe{bytes};
        require(bytes.size() == info.size() && file.error() == QFile::NoError);
        left -= static_cast<int>(bytes.size());
        hash.addData(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
        fn(i, bytes, info.lastModified().toMSecsSinceEpoch());
    }
    return hash.result();
}
} // namespace

QByteArray fingerprint(const QString& directory) {
    return scan(directory, [](size_t, const QByteArray&, qint64) {});
}

Batch read(const QString& directory, QSet<QString> existing, const platform::Secret* master, core::StopToken stop) {
    Batch batch;
    LegacyKey keyMaterial;
    QHash<QString, int> rows;
    QList<std::shared_ptr<cache::Imported>> data;
    QHash<QPair<int,QString>, qsizetype> paths;
    batch.fingerprint = scan(directory, [&](size_t i, QByteArray& bytes, qint64 timestamp) {
        require(!stop.stop_requested());
        const bool plain = QByteArrayView(bytes).startsWith(QByteArrayView("\xac\xed\0\x05", 4));
        if (!plain) {
            require(bytes.size() >= 16 && bytes.size() % 16 == 0);
            if (!i && !master) throw PasswordRequired{};
            require(master != nullptr);
            if (!i) keyMaterial.derive(*master);
        } else {
            require(!master);
        }
        Reader r(plain ? QByteArrayView(bytes) : keyMaterial.open(bytes));
        r.read(i == 4, [&](const QString& key, int h) {
            require(!stop.stop_requested());
            if (!i) {
                const auto email = key.trimmed();
                const auto name = email.toCaseFolded();
                const auto& password = r.string(h);
                if (!validAccountEmail(email) || password.isEmpty() || password.size() > 1024 ||
                    password.contains(QChar::Null) || password.contains(u'\n') || password.contains(u'\r') || existing.contains(name)) {
                    ++batch.skipped;
                    return;
                }
                require(batch.accounts.size() < 10000);
                existing.insert(name);
                auto utf = password.toUtf8();
                auto secret = std::make_shared<platform::Secret>(
                    std::as_bytes(std::span(utf.constData(), static_cast<size_t>(utf.size()))));
                sodium_memzero(utf.data(), utf.size());
                rows.insert(name, static_cast<int>(batch.accounts.size()));
                data.push_back(std::make_shared<cache::Imported>());
                batch.accounts.append(Account{email, std::move(secret), data.last()});
                return;
            }
            const auto* a = i <= 2 ? &r.array(h, i == 1 ? 4 : 3) : nullptr;
            const auto email = (a ? r.string((*a)[i == 1 ? 1 : 0]) : key).trimmed().toCaseFolded();
            int idx = rows.value(email, -1);
            if (idx < 0) {
                if (!existing.contains(email)) ++batch.unmatched;
                return;
            }
            auto& cache = *data[idx];
            if (i == 4) {
                batch.accounts[idx].excluded = true;
                ++batch.exclusions;
                return;
            }
            cache.info.updated = cache.info.updated ? std::min(cache.info.updated, timestamp) : timestamp;
            if (i == 3) {
                cache.info.knownFree = std::max<qint64>(0, r.number(h));
                ++batch.spaces;
                return;
            }
            QString path = r.string((*a)[i == 1 ? 2 : 1]);
            require(!path.isEmpty() && path.size() <= 32768);
            if (!path.startsWith(u'/')) path.prepend(u'/');
            const auto pair = qMakePair(idx, path);
            if (i == 1) {
                const bool folder = r.number((*a)[3], Value::boolean) != 0;
                paths.insert(pair, cache.nodes.size());
                cache.nodes.append({path, folder, r.number((*a)[0]), key, {}});
                if (folder) ++cache.info.folders;
                else ++cache.info.files;
                ++batch.nodes;
            } else {
                require(key.size() == 8);
                const auto found = paths.value(pair, -1);
                if (found >= 0 && cache.nodes[found].link.isEmpty()) cache.nodes[found].link = key;
                else cache.nodes.append({path, r.string((*a)[2]) == "folder", -1, {}, key});
                ++cache.info.links;
                ++batch.links;
            }
        });
    });
    require(!stop.stop_requested() && batch.fingerprint == fingerprint(directory));
    return batch;
}
} // namespace mb2::desktop::doctor
