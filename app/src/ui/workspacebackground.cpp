#include "workspacebackground.h"
#include "theme.h"

#include <QFile>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImageReader>
#include <QPainter>
#include <QPaintEvent>
#include <QWindow>
#include <QtMath>
#include <cstring>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

namespace {
// Qt normalizes even an explicit 10 ms GIF delay to 100 ms. Read the original
// delays once, skipping palettes and compressed sub-blocks without expanding pixels.
QList<int> gifFrameDelays(QByteArrayView gif)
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

QImage canvasImage(const QImage &image)
{
    return image.convertToFormat(image.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
                                                         : QImage::Format_RGB32);
}

// Qt's GIF handler returns composited canvases, even for a one-pixel update.
// Diff source pixels before scaling, including pixels cleared by GIF disposal.
QRegion changedTiles(const QImage &before, const QImage &after, const QRectF &dest, const QRect &viewport)
{
    const int tile = 32;
    if (before.size() != after.size()) return viewport;
    const qreal scale = dest.width() / after.width();
    if (scale <= 0) return {};
    const QRect crop = QRectF((viewport.x() - dest.x()) / scale, (viewport.y() - dest.y()) / scale,
                              viewport.width() / scale, viewport.height() / scale)
                           .toAlignedRect().intersected(after.rect());
    QRegion damage;
    for (int y = crop.top(); y <= crop.bottom(); y += tile) {
        const int bottom = qMin(y + tile, crop.bottom() + 1);
        int run = -1;
        for (int x = crop.left(); x <= crop.right(); x += tile) {
            const int width = qMin(tile, crop.right() + 1 - x);
            bool changed = false;
            for (int row = y; row < bottom && !changed; ++row)
                changed = std::memcmp(before.constScanLine(row) + x * 4,
                                      after.constScanLine(row) + x * 4, size_t(width) * 4) != 0;
            if (changed && run < 0) run = x;
            const int end = x + width;
            if (run >= 0 && (!changed || end > crop.right())) {
                const int right = changed ? end : x;
                const QRectF rect(dest.x() + run * scale, dest.y() + y * scale,
                                  (right - run) * scale, (bottom - y) * scale);
                damage += rect.toAlignedRect().intersected(viewport);
                run = -1;
            }
        }
    }
    return damage;
}

bool windowCloaked(const QWidget *window)
{
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows") && window && window->windowHandle()) {
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(reinterpret_cast<HWND>(window->winId()),
                                            DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
            return cloaked != 0;
    }
#else
    Q_UNUSED(window);
#endif
    return false;
}
}

WorkspaceBackground::WorkspaceBackground(QWidget *parent) : QWidget(parent), timer_(this)
{
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &WorkspaceBackground::advance);
}

WorkspaceBackground::~WorkspaceBackground() = default;

int WorkspaceBackground::nextFrameDelay(int declaredDelay, qint64 decodeMs, qint64 paintMs)
{
    const int target = declaredDelay > 0 ? declaredDelay : 100;
    const qint64 decode = qMax(qint64(0), decodeMs);
    const qint64 busy = decode + qMax(qint64(0), paintMs);
    if (busy >= target) return int(qBound(qint64(16), busy, qint64(250)));
    return int(qMax(qint64(1), qint64(target) - decode));
}

void WorkspaceBackground::setBackground(const SkinBackground &skin)
{
    if (skin_ == skin) return;
    const bool hadArtwork = !poster_.isNull();
    releaseDecoder();
    finished_ = false;
    lastPaintMs_ = 0;
    skin_ = skin;
    poster_ = skin.poster.isEmpty() ? QImage() : canvasImage(QImageReader(skin.poster, "png").read());
    frame_ = poster_;
    const bool hasArtwork = !poster_.isNull();
    invalidateBackdrop(!hasArtwork);
    if (hadArtwork != hasArtwork) {
        window()->setProperty("workspaceBackgroundActive", hasArtwork);
        QFile sheet(":/ui/workspace-background.qss");
        setStyleSheet(hasArtwork && sheet.open(QIODevice::ReadOnly) ? QString::fromUtf8(sheet.readAll()) : QString());
        setAttribute(Qt::WA_OpaquePaintEvent, hasArtwork);
    }
    update();
    syncPlayback();
}

void WorkspaceBackground::invalidateBackdrop(bool releasePixmap)
{
    backdropFullDirty_ = true;
    pendingBackdrop_ = {};
    if (releasePixmap) backdrop_ = {};
}

void WorkspaceBackground::releaseDecoder()
{
    timer_.stop();
    reader_.reset();
    encoded_.close();
    encoded_.setData({});
    frameDelays_ = {};
}

void WorkspaceBackground::resizeEvent(QResizeEvent *event)
{
    invalidateBackdrop();
    QWidget::resizeEvent(event);
}

void WorkspaceBackground::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    auto *handle = window()->windowHandle();
    if (host_ != handle) {
        if (host_) host_->removeEventFilter(this);
        host_ = handle;
        if (host_) host_->installEventFilter(this);
    }
    syncPlayback();
}

void WorkspaceBackground::hideEvent(QHideEvent *event)
{
    timer_.stop();
    invalidateBackdrop(true);
    QWidget::hideEvent(event);
}

bool WorkspaceBackground::eventFilter(QObject *source, QEvent *event)
{
    if (source == host_ && (event->type() == QEvent::Expose || event->type() == QEvent::WindowStateChange
                            || event->type() == QEvent::Show || event->type() == QEvent::Hide))
        syncPlayback();
    return QWidget::eventFilter(source, event);
}

void WorkspaceBackground::syncPlayback()
{
    if (finished_ || poster_.isNull() || skin_.animation.isEmpty() || !isVisible()
        || !host_ || !host_->isExposed() || window()->isMinimized()) {
        timer_.stop();
        return;
    }
    if (!timer_.isActive()) advance();
}

void WorkspaceBackground::advance()
{
    if (!isVisible() || !host_ || !host_->isExposed() || window()->isMinimized()) return;
    if (windowCloaked(window())) {
        timer_.setTimerType(Qt::CoarseTimer);
        timer_.start(500);
        return;
    }
    if (!encoded_.isOpen()) {
        // Keep compressed bytes, not an open package file or a cache of expanded frames.
        QFile file(skin_.animation);
        constexpr int limit = 4 * 1024 * 1024;
        if (!file.open(QIODevice::ReadOnly) || file.size() > limit) { finished_ = true; return; }
        const auto bytes = file.read(limit + 1);
        if (bytes.size() > limit || bytes.isEmpty() || file.error() != QFile::NoError) { finished_ = true; return; }
        encoded_.setData(bytes);
        encoded_.open(QIODevice::ReadOnly);
        frameDelays_ = gifFrameDelays(bytes);
    }
    QElapsedTimer work;
    work.start();
    if (!reader_ || !reader_->canRead()) {
        reader_.reset();
        encoded_.seek(0);
        reader_ = std::make_unique<QImageReader>(&encoded_, "gif");
        reader_->setAutoDetectImageFormat(false);
    }
    const QImage image = reader_->read();
    if (image.isNull()) {
        finished_ = true;
        releaseDecoder();
        displayFrame(poster_);
        return;
    }
    displayFrame(canvasImage(image));
    if (reader_->currentImageNumber() == 0 && !reader_->canRead()) {
        finished_ = true;
        releaseDecoder();
        return;
    }
    const int declared = frameDelays_.value(reader_->currentImageNumber());
    const int delay = declared > 0 ? declared : reader_->nextImageDelay();
    const qint64 decodeMs = work.elapsed();
    const int nextDelay = nextFrameDelay(delay, decodeMs, lastPaintMs_);
    const bool allowPrecise = nextDelay < 50 && decodeMs + lastPaintMs_ < delay
        && (QGuiApplication::platformName() != QStringLiteral("windows") || window()->isActiveWindow());
    timer_.setTimerType(allowPrecise ? Qt::PreciseTimer : Qt::CoarseTimer);
    timer_.start(nextDelay);
}

QRectF WorkspaceBackground::imageRect(const QSize &source) const
{
    const QSizeF size = QSizeF(source).scaled(QSizeF(this->size()), Qt::KeepAspectRatioByExpanding);
    return QRectF((width() - size.width()) * skin_.anchorX, (height() - size.height()) / 2,
                  size.width(), size.height());
}

void WorkspaceBackground::displayFrame(QImage image)
{
    const auto damage = changedTiles(frame_, image, imageRect(image.size()), rect());
    frame_ = std::move(image);
    if (!damage.isEmpty()) {
        if (!backdropFullDirty_) pendingBackdrop_ += damage;
        update(damage);
    }
}

bool WorkspaceBackground::ensureBackdrop()
{
    const qreal dpr = devicePixelRatioF();
    const QSize physical(qCeil(width() * dpr), qCeil(height() * dpr));
    if (physical.isEmpty() || frame_.isNull()) {
        backdrop_ = {};
        return false;
    }
    const bool rebuild = backdropFullDirty_ || backdrop_.size() != physical
        || !qFuzzyCompare(backdrop_.devicePixelRatio(), dpr)
        || backdropSurface_ != UiTheme::Surface;
    if (!rebuild && pendingBackdrop_.isEmpty()) return false;

    QRegion dirty;
    if (rebuild) {
        if (backdrop_.size() != physical) backdrop_ = QPixmap(physical);
        backdrop_.setDevicePixelRatio(dpr);
        backdropSurface_ = UiTheme::Surface;
        backdropFullDirty_ = false;
        pendingBackdrop_ = {};
        dirty = QRegion(rect());
    } else {
        dirty = std::exchange(pendingBackdrop_, {}).intersected(rect());
        if (dirty.isEmpty()) return false;
    }

    QPainter painter(&backdrop_);
    painter.setClipRegion(dirty);
    const QRect bounds = dirty.boundingRect();
    if (frame_.hasAlphaChannel()) painter.fillRect(bounds, UiTheme::Surface);
    painter.drawImage(imageRect(frame_.size()), frame_);
    QLinearGradient wash(0, 0, width(), height() * .1);
    QColor tint = UiTheme::Surface;
    tint.setAlphaF(skin_.tintLeft);
    wash.setColorAt(0.5, tint);
    tint.setAlphaF(skin_.tintRight);
    wash.setColorAt(0.90, tint);
    painter.fillRect(bounds, wash);
    return true;
}

void WorkspaceBackground::paintEvent(QPaintEvent *event)
{
    if (frame_.isNull()) { QWidget::paintEvent(event); return; }
    QElapsedTimer paintWork;
    paintWork.start();
    const bool updatedBackdrop = ensureBackdrop();
    if (!backdrop_.isNull()) {
        QPainter painter(this);
        painter.setClipRegion(event->region());
        painter.drawPixmap(0, 0, backdrop_);
    }
    if (updatedBackdrop) lastPaintMs_ = paintWork.elapsed();
}
