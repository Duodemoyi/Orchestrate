#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>

namespace SplashMedia {
constexpr qint64 GifLimit = 4 * 1024 * 1024;
constexpr qint64 VideoLimit = 32 * 1024 * 1024;
constexpr int DurationLimitMs = 15000;
constexpr int VideoFpsLimit = 60;
constexpr int VideoFrameLimit = DurationLimitMs * VideoFpsLimit / 1000;

// Timestamps are relative to the first frame. A false sink result cancels decoding.
using FrameSink = std::function<bool(QImage, int startMs, int endMs)>;
bool decodeVideo(const QByteArray &bytes, const FrameSink &sink = {});

class Player final : public QObject
{
    Q_OBJECT
public:
    explicit Player(QObject *parent = nullptr);
    ~Player() override;
    void start(const QString &video, const QString &animation);
    void stop();
    const QImage &frame() const { return frame_; }

signals:
    void frameChanged();
    void completed();
    void unavailable();

private:
    struct Feed;
    void begin(const QString &path, bool video);
    void advance();

    std::shared_ptr<Feed> feed_;
    QString fallback_;
    QTimer timer_;
    QElapsedTimer loading_;
    QElapsedTimer playback_;
    QImage frame_;
    int endMs_ = 0;
};
} // namespace SplashMedia
