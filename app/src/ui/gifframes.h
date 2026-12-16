#pragma once

#include <QByteArrayView>
#include <QImage>
#include <QList>
#include <functional>

class QIODevice;

namespace GifFrames {
QList<int> delays(QByteArrayView gif);
using Sink = std::function<bool(QImage, int startMs, int endMs)>;
// A zero duration limit keeps the workspace's existing looping GIF policy.
bool read(QIODevice &file, bool decode, int durationLimitMs = 0, const Sink &sink = {});
} // namespace GifFrames
