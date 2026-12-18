#pragma once

#include <QFile>
#include <algorithm>
#ifdef MB2_DESKTOP_TEST
#include <atomic>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace mb2::desktop::detail {

// One reader per source. Reopen the same file object rather than resolving
// the path again. All native I/O uses explicit 64-bit offsets.
class FileReader {
    QFile& file_;
#ifdef Q_OS_WIN
    static HANDLE handle(QFile& file) {
        const auto fd = file.handle();
        return fd < 0 ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    }
    static bool position(HANDLE fd, qint64 offset) {
        LARGE_INTEGER pos;
        pos.QuadPart = offset;
        return SetFilePointerEx(fd, pos, nullptr, FILE_BEGIN);
    }
    HANDLE input_ = INVALID_HANDLE_VALUE;
    bool clone_ = false;
#endif

public:
#ifdef MB2_DESKTOP_TEST
    inline static std::atomic<qint64> nativeBytes{0};
    inline static std::atomic<qint64> clonedBytes{0};
#endif
    explicit FileReader(QFile& file) : file_(file) {
#ifdef Q_OS_WIN
        const auto source = handle(file);
        if (source == INVALID_HANDLE_VALUE) return;
        input_ = ReOpenFile(source, GENERIC_READ, FILE_SHARE_READ, FILE_FLAG_SEQUENTIAL_SCAN);
        DWORD flags = 0;
        clone_ = input_ != INVALID_HANDLE_VALUE &&
            GetVolumeInformationByHandleW(input_, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
            (flags & FILE_SUPPORTS_BLOCK_REFCOUNTING);
#endif
    }
    ~FileReader() {
#ifdef Q_OS_WIN
        if (input_ != INVALID_HANDLE_VALUE) CloseHandle(input_);
#endif
    }
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    // A block clone shares disk extents with copy-on-write semantics. Volumes
    // without that feature never receive a clone control request. Keep the
    // last unaligned bytes and every unsupported volume on the regular path.
    qint64 tryClone(QFile& out, qint64 src, qint64 dst, qint64 length, qint64 outSize) {
#ifdef Q_OS_WIN
        constexpr qint64 granularity = 64 * 1024;
        if (!clone_ || src % granularity || dst % granularity || length < granularity) return 0;
        DUPLICATE_EXTENTS_DATA data{};
        data.FileHandle = input_;
        data.SourceFileOffset.QuadPart = src;
        data.TargetFileOffset.QuadPart = dst;
        data.ByteCount.QuadPart = std::min<qint64>(length, 64 * 1024 * 1024) / granularity * granularity;
        DWORD returned = 0;
        if ((!dst && !out.resize(outSize)) ||
            !DeviceIoControl(handle(out), FSCTL_DUPLICATE_EXTENTS_TO_FILE,
                             &data, sizeof(data), nullptr, 0, &returned, nullptr)) {
            clone_ = false;
            return 0;
        }
#ifdef MB2_DESKTOP_TEST
        clonedBytes += data.ByteCount.QuadPart;
#endif
        return data.ByteCount.QuadPart;
#else
        (void)out; (void)src; (void)dst; (void)length; (void)outSize;
        return 0;
#endif
    }

    bool copy(QFile& out, qint64 src, qint64 dst, char* buffer, qint64 length) {
#ifdef Q_OS_WIN
        const auto target = handle(out);
        if (input_ != INVALID_HANDLE_VALUE && target != INVALID_HANDLE_VALUE) {
            DWORD read = 0, written = 0;
            const bool success = position(input_, src) && position(target, dst) &&
                   ReadFile(input_, buffer, static_cast<DWORD>(length), &read, nullptr) && read == length &&
                   WriteFile(target, buffer, read, &written, nullptr) && written == read;
#ifdef MB2_DESKTOP_TEST
            if (success) nativeBytes += written;
#endif
            return success;
        }
#endif
        return file_.seek(src) && out.seek(dst) && file_.read(buffer, length) == length &&
               out.write(buffer, length) == length;
    }

    static bool flush(QFile& output, bool durable) {
        if (!output.flush()) return false;
#ifdef Q_OS_WIN
        if (durable) return FlushFileBuffers(handle(output)) != 0;
#else
        if (durable) return ::fsync(output.handle()) == 0;
#endif
        return true;
    }
};

} // namespace mb2::desktop::detail
