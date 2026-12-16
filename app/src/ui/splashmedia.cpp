#include "splashmedia.h"
#include "gifframes.h"

#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QThreadPool>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>

namespace SplashMedia {
namespace {
constexpr int StartupBudgetMs = 500;
constexpr int VideoBudgetWithFallbackMs = 350;

bool decodeLocal(const QString &path, bool video, const FrameSink &sink)
{
    const QFileInfo info(path);
    const QFileInfo directory(info.absolutePath());
    const auto limit = video ? VideoLimit : GifLimit;
    QFile file(path);
    if (!info.isFile() || info.isSymLink() || info.isJunction() || directory.isSymLink() || directory.isJunction()
        || !file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > limit) return false;
    auto bytes = file.read(limit + 1);
    if (file.error() != QFile::NoError || bytes.size() != file.size() || bytes.size() > limit) return false;
    file.close();
    if (video) return decodeVideo(bytes, sink);
    QBuffer buffer(&bytes);
    return buffer.open(QIODevice::ReadOnly) && GifFrames::read(buffer, true, DurationLimitMs, sink);
}
} // namespace

// The worker owns only its private feed. No queued callback can touch a deleted
// window, and cancelling a replay never waits for a system decoder on the GUI thread.
struct Player::Feed {
    struct Frame { QImage image; int startMs; int endMs; };
    std::mutex mutex;
    std::condition_variable room;
    std::deque<Frame> frames;
    bool cancelled = false;
    bool done = false;
    bool failed = false;

    void run(const QString &path, bool video)
    {
        bool success = false;
        try {
            success = decodeLocal(path, video, [this](QImage image, int start, int end) {
                std::unique_lock lock(mutex);
                // A single GIF frame can hold most of the entire clip.
                if (!room.wait_for(lock, std::chrono::milliseconds(DurationLimitMs + 1000),
                                   [this] { return cancelled || frames.size() < 3; })
                    || cancelled) return false;
                frames.push_back({std::move(image), start, end});
                return true;
            });
        } catch (...) {
            success = false;
        }
        std::lock_guard lock(mutex);
        failed = !success;
        done = true;
    }
};

Player::Player(QObject *parent) : QObject(parent)
{
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &Player::advance);
}

Player::~Player() { stop(); }

void Player::start(const QString &video, const QString &animation)
{
    stop();
    frame_ = {};
    endMs_ = 0;
    playback_.invalidate();
    loading_.start();
    fallback_ = video.isEmpty() ? QString() : animation;
    begin(video.isEmpty() ? animation : video, !video.isEmpty());
}

void Player::begin(const QString &path, bool video)
{
    feed_ = std::make_shared<Feed>();
    QThreadPool::globalInstance()->start([feed = feed_, path, video] { feed->run(path, video); });
    timer_.start(5);
}

void Player::stop()
{
    timer_.stop();
    if (auto feed = std::move(feed_)) {
        {
            std::lock_guard lock(feed->mutex);
            feed->cancelled = true;
        }
        feed->room.notify_all();
    }
}

void Player::advance()
{
    if (!feed_) return;
    const bool waiting = !playback_.isValid();
    const int now = waiting ? 0 : int(playback_.elapsed());
    bool changed = false;
    int delay = 5;
    std::unique_lock lock(feed_->mutex);
    const int budget = fallback_.isEmpty() ? StartupBudgetMs : VideoBudgetWithFallbackMs;
    if (feed_->failed || (waiting && feed_->frames.empty() && loading_.elapsed() >= budget)) {
        lock.unlock();
        stop();
        if (waiting && !fallback_.isEmpty() && loading_.elapsed() < StartupBudgetMs) {
            begin(std::exchange(fallback_, {}), false);
        } else {
            frame_ = {};
            emit unavailable();
        }
        return;
    }

    // Drop superseded frames after expensive paints; never stretch the clip or loop.
    auto &queue = feed_->frames;
    while (!queue.empty() && queue.front().startMs <= now) {
        frame_ = std::move(queue.front().image);
        endMs_ = queue.front().endMs;
        queue.pop_front();
        changed = true;
    }
    if (waiting && changed) playback_.start();
    const bool last = feed_->done && queue.empty();
    if (!queue.empty()) delay = queue.front().startMs - now;
    else if (last) delay = endMs_ - now;
    lock.unlock();
    if (changed) feed_->room.notify_one();
    if ((last && delay <= 0) || now >= DurationLimitMs) {
        stop();
        emit completed();
        return;
    }
    timer_.start(qMax(1, delay));
    if (changed) emit frameChanged();
}
} // namespace SplashMedia
