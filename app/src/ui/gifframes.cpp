#include "gifframes.h"

#include <QImageReader>
#include <QIODevice>
#include <QtEndian>
#include <utility>

namespace GifFrames {
// Qt normalizes even an explicit 10 ms GIF delay to 100 ms. Read the original
// delays once, skipping palettes and compressed sub-blocks without expanding pixels.
QList<int> delays(QByteArrayView gif)
{
    const auto byte = [&](qsizetype i) { return static_cast<quint8>(gif[i]); };
    const auto paletteBytes = [](int flags) { return (flags & 0x80) ? 3 * (2 << (flags & 7)) : 0; };
    if (gif.size() < 13) return {};
    qsizetype offset = 13 + paletteBytes(byte(10));
    QList<int> delays;
    int pending = 0;
    while (offset < gif.size()) {
        const int block = byte(offset++);
        if (block == 0x3b) return delays;
        if (block == 0x21) {
            if (offset >= gif.size()) return {};
            const int label = byte(offset++);
            if (label == 0xf9) {
                if (gif.size() - offset < 6 || byte(offset) != 4) return {};
                pending = (byte(offset + 2) | (byte(offset + 3) << 8)) * 10;
            } else if (label == 0x01) {
                pending = 0; // Plain text consumes the preceding graphic control.
            }
        } else if (block == 0x2c) {
            if (gif.size() - offset < 9) return {};
            offset += 9 + paletteBytes(byte(offset + 8));
            if (offset >= gif.size()) return {};
            ++offset; // LZW minimum code size, followed by the image sub-blocks.
            delays.append(pending);
            pending = 0;
        } else {
            return {};
        }
        int length;
        do {
            if (offset >= gif.size()) return {};
            length = byte(offset++);
            offset += length;
        } while (length);
    }
    return {};
}

bool read(QIODevice &file, bool decode, int durationLimitMs, const Sink &sink)
{
    constexpr quint32 ImageAxisLimit = 4096;
    constexpr quint64 ImagePixelLimit = 4 * 1024 * 1024;
    const auto header = file.peek(13);
    if (header.size() != 13 || (!header.startsWith("GIF89a") && !header.startsWith("GIF87a"))) return false;
    const auto width = qFromLittleEndian<quint16>(header.constData() + 6);
    const auto height = qFromLittleEndian<quint16>(header.constData() + 8);
    const auto pixels = quint64(width) * height;
    if (!pixels || width > ImageAxisLimit || height > ImageAxisLimit || pixels > ImagePixelLimit
        || !file.seek(file.size() - 1) || file.read(1) != ";") return false;
    if (!decode) return true;
    if (!file.seek(0)) return false;
    QList<int> timing;
    if (durationLimitMs) {
        timing = delays(file.readAll());
        if (timing.isEmpty() || timing.size() > 512 || !file.seek(0)) return false;
        int total = 0;
        for (auto &delay : timing) {
            if (!delay) delay = 100;
            total += delay;
            if (total > durationLimitMs) return false;
        }
    }
    QImageReader reader(&file, "gif");
    reader.setAutoDetectImageFormat(false);
    const int count = reader.imageCount();
    if (count < 1 || count > 512 || pixels * count > 64 * 1024 * 1024
        || (durationLimitMs && timing.size() != count)) return false;
    int start = 0;
    for (int i = 0; i < count; ++i) {
        auto image = reader.read();
        if (image.size() != QSize(width, height)) return false;
        const int end = start + timing.value(i);
        if (sink && !sink(std::move(image), start, end)) return false;
        start = end;
    }
    return true;
}
} // namespace GifFrames
