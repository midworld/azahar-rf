// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include <cstring>
#include <sys/stat.h>
#include <zlib.h>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QtEndian>
#include "citra_qt/configuration/shader_pack.h"

namespace QtShaderPack {
namespace {

// RF distributes a conventional, single-volume ZIP. Accept only stored or deflated entries.
// None of the ZIP attributes, extra fields or permission bits are applied to the filesystem.
constexpr qsizetype MaxEntries = 20000;
constexpr qsizetype MaxFile = 32 * 1024 * 1024;
constexpr qsizetype MaxTotal = 512 * 1024 * 1024;

quint16 U16(const char* p) {
    return qFromLittleEndian<quint16>(p);
}

quint32 U32(const char* p) {
    return qFromLittleEndian<quint32>(p);
}

bool WriteEntry(QFile* file, QByteArrayView data, bool stored, quint32 expected_size,
               quint32 expected_crc, const std::atomic_bool& cancelled) {
    if (file && !file->open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        return false;
    }
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());
    if (!stored && inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        return false;
    }
    std::array<Bytef, 64 * 1024> buffer;
    quint32 written = 0;
    uLong crc = crc32(0, nullptr, 0);
    bool complete = false;
    while (!cancelled.load()) {
        stream.next_out = buffer.data();
        stream.avail_out = buffer.size();
        int status = Z_OK;
        if (stored) {
            const auto count = std::min(stream.avail_in, stream.avail_out);
            std::copy_n(stream.next_in, count, buffer.begin());
            stream.next_in += count;
            stream.avail_in -= count;
            stream.avail_out -= count;
            status = stream.avail_in == 0 ? Z_STREAM_END : Z_OK;
        } else {
            status = inflate(&stream, Z_NO_FLUSH);
        }
        const auto n = static_cast<uInt>(buffer.size() - stream.avail_out);
        if ((status != Z_OK && status != Z_STREAM_END) || n > expected_size - written ||
            (file && file->write(reinterpret_cast<const char*>(buffer.data()), n) != n)) {
            break;
        }
        written += n;
        crc = crc32(crc, buffer.data(), n);
        if (status == Z_STREAM_END) {
            complete = stream.avail_in == 0 && written == expected_size && crc == expected_crc;
            break;
        }
    }
    if (!stored) {
        inflateEnd(&stream);
    }
    return complete && (!file || file->flush());
}

} // Anonymous namespace

bool Extract(const QByteArray& zip, const QString& staging, const std::atomic_bool& cancelled) {
    // Use 64-bit offsets throughout, including when adding untrusted 32-bit sizes.
    const qint64 size = zip.size();
    if (size < 22 || size > MaxDownload || cancelled.load()) {
        return false;
    }
    const char* bytes = zip.constData();
    qint64 end = size - 22;
    while (end >= 0 && size - end <= 22 + 65535 &&
           (U32(bytes + end) != 0x06054b50 || end + 22 + U16(bytes + end + 20) != size)) {
        --end;
    }
    if (end < 0 || size - end > 22 + 65535 || U32(bytes + end + 4) != 0) {
        return false;
    }
    const int entries = U16(bytes + end + 10);
    const qint64 directory = U32(bytes + end + 16);
    if (entries > MaxEntries || U16(bytes + end + 8) != entries ||
        directory + U32(bytes + end + 12) != end) {
        return false;
    }

    qint64 cursor = directory;
    qint64 total = 0;
    qint64 compressed = 0;
    QSet<QString> paths;
    bool has_preset = false;
    for (int i = 0; i < entries; ++i) {
        if (cancelled.load() || cursor + 46 > end) {
            return false;
        }
        const char* entry = bytes + cursor;
        const auto flags = U16(entry + 8);
        const auto method = U16(entry + 10);
        const auto crc = U32(entry + 16);
        const auto packed = U32(entry + 20);
        const auto unpacked = U32(entry + 24);
        const int length = U16(entry + 28);
        const auto attributes = U32(entry + 38);
        const auto type = (attributes >> 16) & S_IFMT;
        const qint64 offset = U32(entry + 42);
        cursor += 46 + length + U16(entry + 30) + U16(entry + 32);
        compressed += packed;
        total += unpacked;
        if (U32(entry) != 0x02014b50 || cursor > end || length == 0 || length > 512 ||
            (flags & ~0x080e) != 0 || (method != 0 && method != 8) || U16(entry + 34) != 0 ||
            offset + 30 > directory || unpacked > MaxFile || total > MaxTotal ||
            compressed > directory || (attributes & 0x400) != 0) {
            return false;
        }
        const char* local = bytes + offset;
        const qint64 start = offset + 30 + length + U16(local + 28);
        if (start + packed > directory || U32(local) != 0x04034b50 || U16(local + 6) != flags ||
            U16(local + 8) != method || U16(local + 26) != length ||
            std::memcmp(entry + 46, local + 30, length) != 0 ||
            (!(flags & 8) && (U32(local + 14) != crc || U32(local + 18) != packed ||
                             U32(local + 22) != unpacked))) {
            return false;
        }

        const QByteArray raw(entry + 46, length);
        QString name = QString::fromUtf8(raw);
        if (name.toUtf8() != raw || name.contains(QLatin1Char(':')) ||
            name.contains(QLatin1Char('\\')) || name.count(QLatin1Char('/')) > 32 ||
            std::any_of(name.cbegin(), name.cend(), [](QChar c) {
                return c.category() == QChar::Other_Control || c.category() == QChar::Other_Format;
            })) {
            return false;
        }
        const bool folder = name.endsWith(QLatin1Char('/'));
        if (folder) {
            name.chop(1);
        }
        if (name.isEmpty() || !QDir::isRelativePath(name) || QDir::cleanPath(name) != name ||
            name == QStringLiteral(".") || name == QStringLiteral("..") ||
            name.startsWith(QStringLiteral("../")) || paths.contains(name) ||
            (type != 0 && type != (folder ? S_IFDIR : S_IFREG))) {
            return false;
        }
        paths.insert(name);
        const QString path = staging + QLatin1Char('/') + name;
        QFile file(path);
        if ((folder && unpacked != 0) ||
            !QDir().mkpath(folder ? path : QFileInfo(file).absolutePath()) ||
            !WriteEntry(folder ? nullptr : &file, QByteArrayView(bytes + start, packed),
                        method == 0, unpacked, crc, cancelled)) {
            return false;
        }
        has_preset |= !folder && name.endsWith(QStringLiteral(".slangp"), Qt::CaseInsensitive);
    }
    return has_preset && cursor == end && !cancelled.load();
}

} // namespace QtShaderPack
