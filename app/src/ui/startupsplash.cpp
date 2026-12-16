#include "startupsplash.h"

#include "motion.h"
#include "splashmedia.h"
#include "theme.h"

#include <QCloseEvent>
#include <QDebug>
#include <QGraphicsOpacityEffect>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QStyle>
#include <QTextBoundaryFinder>
#include <QTextLayout>
#include <QTimer>
#include <QVariantAnimation>

namespace {
constexpr int MaximumRevealMs = 1500;
constexpr int MinimumReadingMs = 1200;
constexpr int MaximumReadingMs = 4500;
constexpr int MaximumTextMs = 6500;
constexpr int MediaTimeoutMs = SplashMedia::DurationLimitMs + 1500; // Loading, handoff and timer jitter.

QString welcomeText()
{
    return QStringLiteral("欢迎使用Orchestrate！");
}

std::shared_ptr<QTextLayout> makeFragmentLayout(const QString &text, const QFont &font)
{
    auto layout = std::make_shared<QTextLayout>(text, font);
    layout->setCacheEnabled(true);
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    layout->setTextOption(option);
    layout->beginLayout();
    QTextLine line = layout->createLine();
    if (line.isValid()) line.setLineWidth(10000.0);
    layout->endLayout();
    return layout;
}
} // namespace

StartupSplash::StartupSplash(const QString &text, const QImage &brand, QWidget *parent)
    : QWidget(parent),
      hasNote_(!text.isEmpty()),
      text_(text.isEmpty() ? welcomeText() : text),
      brand_(brand)
{
    setObjectName(QStringLiteral("startupSplash"));
    setAccessibleName(text_);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    if (parent) {
        // Both cold start and replay follow the actual client area, including the header.
        setGeometry(parent->rect());
        parent->installEventFilter(this);
    }

    if (brand_.isNull())
        qWarning() << "Startup brand image is unavailable; using a text and outline fallback.";

    animation_ = new QVariantAnimation(this);
    animation_->setObjectName(QStringLiteral("splashRevealAnimation"));
    animation_->setStartValue(0.0);
    animation_->setEndValue(1.0);
    animation_->setEasingCurve(QEasingCurve::InOutCubic);
    connect(animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        progress_ = value.toReal();
        update();
    });
    connect(animation_, &QVariantAnimation::finished, this, [this] {
        progress_ = 1.0;
        update();
    });

    finishTimer_ = new QTimer(this);
    finishTimer_->setObjectName(QStringLiteral("splashFinishTimer"));
    finishTimer_->setSingleShot(true);
    connect(finishTimer_, &QTimer::timeout, this, [this] {
        requestFinish(SplashFinishReason::Completed);
    });
    rebuildTextLayout();
}

StartupSplash::~StartupSplash() = default;

QStringList StartupSplash::graphemeClusters(const QString &text)
{
    QStringList result;
    QTextBoundaryFinder boundaries(QTextBoundaryFinder::Grapheme, text);
    int start = 0;
    int end = boundaries.toNextBoundary();
    while (end != -1) {
        result.append(text.mid(start, end - start));
        start = end;
        end = boundaries.toNextBoundary();
    }
    return result;
}

SplashTiming StartupSplash::timingFor(const QString &text)
{
    const QString displayed = text.isEmpty() ? welcomeText() : text;
    const int count = qMax(1, static_cast<int>(graphemeClusters(displayed).size()));
    SplashTiming timing;
    // The fixed welcome sentence is about 2.5 s. Reveal is bounded independently
    // so a long note still leaves time to read the complete, settled sentence.
    timing.revealMs = qMin(MaximumRevealMs, 900 + count * 25);
    timing.readingMs = qBound(MinimumReadingMs,
                              MinimumReadingMs + qMax(0, count - 24) * 100,
                              MaximumReadingMs);
    timing.totalMs = qMin(MaximumTextMs, timing.revealMs + timing.readingMs);
    return timing;
}

void StartupSplash::start()
{
    start(timingFor(text_), UiMotion::enabled());
}

void StartupSplash::start(const SplashTiming &timing, bool animated)
{
    if (started_ || state_ != SplashState::Showing) return;
    // A hidden widget may still be waiting for its first resize event.
    if (layoutSize_ != size()) rebuildTextLayout();
    started_ = true;
    timing_ = timing;
    animated_ = animated;
    const auto &art = UiTheme::launchArtwork();
    if (!art.stillFramePath.isEmpty()) {
        if (animated_) introFrame_.load(art.firstFramePath, "PNG");
        else loadStillFrame();
    }
    // The film supplies its own brand reveal. Animate only a real reminder.
    if (animated_ && (hasNote_ || art.stillFramePath.isEmpty())) {
        progress_ = 0.0;
        animation_->setDuration(timing_.revealMs);
        animation_->start();
    } else {
        // Reduced motion changes only painting, never the calculated stay time.
        progress_ = 1.0;
    }
    if (animated_ && (!art.videoPath.isEmpty() || !art.animationPath.isEmpty()))
        startMedia(art.videoPath, art.animationPath);
    else
        finishTimer_->start(timing_.totalMs);
    update();
}

void StartupSplash::startMedia(const QString &video, const QString &animation)
{
    elapsed_.start();
    finishTimer_->start(MediaTimeoutMs); // Independent of codec completion or a stalled worker.
    media_ = new SplashMedia::Player(this);
    connect(media_, &SplashMedia::Player::frameChanged, this, qOverload<>(&StartupSplash::update));
    connect(&UiMotion::instance(), &UiMotion::enabledChanged, this, [this](bool enabled) {
        if (enabled || !media_ || state_ != SplashState::Showing) return;
        if (handoff_) {
            requestFinish(SplashFinishReason::Completed);
            return;
        }
        animated_ = false;
        animation_->stop();
        progress_ = 1.0;
        useStaticArtwork();
    });
    connect(media_, &SplashMedia::Player::unavailable, this, &StartupSplash::useStaticArtwork);
    connect(media_, &SplashMedia::Player::completed, this, [this] {
        // A short clip must not cut off a saved reminder. Hold its last frame
        // for any remaining reading time, but never append a second welcome.
        const int remaining = hasNote_ ? qMax(0, timing_.totalMs - int(elapsed_.elapsed())) : 0;
        QTimer::singleShot(remaining, this, &StartupSplash::fadeToWorkspace);
    });
    media_->start(video, animation);
}

void StartupSplash::useStaticArtwork()
{
    media_->stop();
    media_->deleteLater();
    media_ = nullptr;
    if (!UiTheme::launchArtwork().stillFramePath.isEmpty()) loadStillFrame();
    finishTimer_->start(qMax(1, timing_.totalMs - int(elapsed_.elapsed())));
    update();
}

void StartupSplash::loadStillFrame()
{
    animation_->stop();
    progress_ = 1.0;
    animated_ = false;
    introFrame_.load(UiTheme::launchArtwork().stillFramePath, "PNG");
}

void StartupSplash::fadeToWorkspace()
{
    if (state_ != SplashState::Showing || handoff_ || !media_) return;
    if (!isVisible() || window()->isMinimized()) {
        requestFinish(SplashFinishReason::Completed);
        return;
    }
    // Fade the complete child, including letterboxing, never the native window.
    auto *opacity = new QGraphicsOpacityEffect(this);
    opacity->setOpacity(1.0);
    setGraphicsEffect(opacity);
    handoff_ = new QPropertyAnimation(opacity, "opacity", this);
    handoff_->setDuration(240);
    handoff_->setStartValue(1.0);
    handoff_->setEndValue(0.0);
    handoff_->setEasingCurve(QEasingCurve::InOutSine);
    connect(handoff_, &QPropertyAnimation::finished, this, [this] {
        requestFinish(SplashFinishReason::Completed);
    });
    emit revealWorkspaceRequested();
    if (state_ != SplashState::Showing) return;
    raise();
    setFocus(Qt::OtherFocusReason);
    handoff_->start();
}

void StartupSplash::stopAnimationAndTimer()
{
    if (media_) media_->stop();
    if (handoff_) handoff_->stop();
    animation_->stop();
    finishTimer_->stop();
    disconnect(animation_, nullptr, this, nullptr);
    disconnect(finishTimer_, nullptr, this, nullptr);
}

void StartupSplash::requestFinish(SplashFinishReason reason)
{
    if (state_ != SplashState::Showing) return;
    state_ = SplashState::Finishing;
    stopAnimationAndTimer();
    // Keep accepting the matching release/key-up until the deferred handoff;
    // disabling here would produce an unaccepted event and risk click-through.
    emit finishRequested(reason);
}

void StartupSplash::closeForStartup()
{
    if (state_ == SplashState::Closed) return;
    stopAnimationAndTimer();
    state_ = SplashState::Closed;
    close();
}

QRect StartupSplash::brandRect() const
{
    if (layoutSize_ != size()) const_cast<StartupSplash *>(this)->rebuildTextLayout();
    return brandRect_;
}

void StartupSplash::rebuildTextLayout()
{
    const int horizontalMargin = qBound(12, width() / 10, 48);
    const int layoutWidth = qBound(1, width() - 2 * horizontalMargin, 1000);
    const bool compact = height() < 360;
    const int top = compact ? qMax(4, height() / 30) : 32;
    const int gap = compact ? qMax(6, height() / 24) : 36;
    const int bottom = compact ? qMax(8, height() / 20) : 40;
    const int baseFontSize = width() < 560 ? 20 : qBound(24, height() / 26, 34);
    const int baseIconSide = qMin(compact ? 112 : qBound(168, height() / 3, 320), qMax(0, width() / 3));
    const auto makeLayout = [&](int pixelSize) {
        QFont textFont(font());
        textFont.setPixelSize(pixelSize);
        textFont.setWeight(QFont::Medium);
        auto layout = std::make_unique<QTextLayout>(text_, textFont);
        layout->setCacheEnabled(true);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        option.setAlignment(Qt::AlignHCenter);
        layout->setTextOption(option);
        layout->beginLayout();
        qreal y = 0.0;
        while (true) {
            QTextLine line = layout->createLine();
            if (!line.isValid()) break;
            line.setLineWidth(layoutWidth);
            line.setPosition(QPointF(0.0, y));
            y += line.height();
        }
        layout->endLayout();
        return layout;
    };

    std::unique_ptr<QTextLayout> selected;
    int selectedIconSide = baseIconSide;
    int selectedFontSize = baseFontSize;
    // Prefer the largest readable font, shrinking the brand before the text.
    // Both dimensions participate; no clipped fixed-height fallback is allowed.
    for (int pixelSize = baseFontSize; pixelSize >= 4; --pixelSize) {
        auto candidate = makeLayout(pixelSize);
        const int availableIconHeight = qFloor(height() - top - gap - bottom
                                               - candidate->boundingRect().height());
        const int candidateIcon = qMax(0, qMin(baseIconSide, availableIconHeight));
        const bool fitsIntro = UiTheme::launchArtwork().stillFramePath.isEmpty()
            || !hasNote_ || candidate->boundingRect().height() <= height() * 0.42;
        if ((fitsIntro && candidateIcon >= 24) || (pixelSize <= 6 && candidate->boundingRect().height()
                                    <= height() - top - gap - bottom)) {
            selected = std::move(candidate);
            selectedIconSide = candidateIcon;
            selectedFontSize = pixelSize;
            break;
        }
    }
    if (!selected) {
        selected = makeLayout(3);
        selectedFontSize = 3;
        selectedIconSide = 0;
    }
    textLayout_ = std::move(selected);
    const int freeHeight = height() - top - bottom - gap - selectedIconSide
        - qCeil(textLayout_->boundingRect().height());
    brandRect_ = QRect((width() - selectedIconSide) / 2, top + qMax(0, freeHeight / 2),
                       selectedIconSide, selectedIconSide);
    textOrigin_ = QPointF((width() - layoutWidth) / 2.0, brandRect_.bottom() + gap);

    QFont textFont(font());
    textFont.setPixelSize(selectedFontSize);
    textFont.setWeight(QFont::Medium);
    graphemes_.clear();
    const QStringList clusters = graphemeClusters(text_);
    int textPosition = 0;
    for (const QString &cluster : clusters) {
        const int length = cluster.size();
        const QTextLine line = textLayout_->lineForTextPosition(textPosition);
        if (line.isValid()) {
            const qreal x = line.cursorToX(textPosition);
            GraphemeLayout item;
            item.text = cluster;
            item.position = textOrigin_ + QPointF(x, line.y());
            item.layout = makeFragmentLayout(cluster, textFont);
            graphemes_.append(std::move(item));
        }
        textPosition += length;
    }

    layoutSize_ = size();
}

int StartupSplash::noteTop() const
{
    return height() - qMin(40, height() / 12) - qCeil(textLayout_->boundingRect().height());
}

QRect StartupSplash::introRect(const QSize &frameSize) const
{
    // The star under the wordmark ends above row 800 of the 1024-pixel
    // master. Use the blank lower part first, then reduce the whole film.
    const int limit = hasNote_ ? qMax(1, noteTop() - qBound(6, height() / 32, 24)) : height();
    const int available = qMin(height(), limit * 1024 / 800);
    const QSize scaled = frameSize.scaled(width(), available, Qt::KeepAspectRatio);
    const int top = qMin((height() - scaled.height()) / 2, limit - qCeil(scaled.height() * 800.0 / 1024));
    return QRect(QPoint((width() - scaled.width()) / 2, qMax(0, top)), scaled);
}

void StartupSplash::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    const auto &art = UiTheme::launchArtwork();
    const auto base = art.background.isValid() ? art.background : palette().color(QPalette::Window);
    // Fill the last physical pixel fully even at fractional display scales.
    painter.fillRect(rect(), base);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    if (!started_ && !art.stillFramePath.isEmpty()) return;
    if (!introFrame_.isNull()) {
        const auto &frame = media_ && !media_->frame().isNull() ? media_->frame() : introFrame_;
        painter.drawImage(introRect(frame.size()), frame);
        if (hasNote_ && textLayout_) {
            painter.translate(0, noteTop() - textOrigin_.y());
            drawText(painter);
        }
        return;
    }
    if (media_) {
        const auto &frame = media_->frame().isNull() ? art.backdrop : media_->frame();
        if (!frame.isNull()) {
            const QSize scaled = frame.size().scaled(size(), Qt::KeepAspectRatio);
            painter.drawImage(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, scaled, rect()), frame);
        }
        if (hasNote_ && textLayout_) {
            const qreal y = noteTop();
            QLinearGradient veil(0, qMax(0.0, y - 90), 0, qMax(1.0, y - 4));
            auto clear = base;
            clear.setAlpha(0);
            veil.setColorAt(0, clear);
            veil.setColorAt(1, base);
            painter.fillRect(rect(), veil);
            painter.translate(0, y - textOrigin_.y());
            drawText(painter);
        }
        return;
    }
    const QRect icon = brandRect();
    if (!art.backdrop.isNull()) {
        const QSize scaled = art.backdrop.size().scaled(size(), Qt::KeepAspectRatioByExpanding);
        const QRect target = QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, scaled, rect());
        painter.drawImage(target, art.backdrop);
        // Keep text on a legible background even when the image is very busy.
        QLinearGradient veil(0, 0, 0, qMax<qreal>(1, textOrigin_.y() - 8));
        QColor transparent = base;
        transparent.setAlpha(44);
        veil.setColorAt(0, transparent);
        veil.setColorAt(1, base);
        painter.fillRect(rect(), veil);
    } else if (!icon.isEmpty()) {
        QRadialGradient glow(icon.center(), icon.width() * 1.45);
        glow.setColorAt(0, QColor(255, 255, 255, base.lightness() > 150 ? 155 : 20));
        glow.setColorAt(1, QColor(255, 255, 255, 0));
        painter.fillRect(rect(), glow);
    }
    if (!icon.isEmpty() && !brand_.isNull()) {
        painter.drawImage(icon, brand_);
    } else if (icon.width() >= 12) {
        const int inset = qMin(18, icon.width() / 4);
        painter.save();
        painter.setPen(QPen(QColor(176, 138, 69), 3.0));
        painter.drawEllipse(icon.adjusted(inset, inset, -inset, -inset));
        painter.translate(icon.center());
        painter.rotate(-24);
        painter.drawEllipse(QRectF(-icon.width() * 0.42, -icon.height() * 0.16,
                                   icon.width() * 0.84, icon.height() * 0.32));
        painter.rotate(24);
        painter.drawLine(QPointF(-icon.width() / 6.0, icon.height() / 5.6),
                         QPointF(icon.width() / 4.9, -icon.height() / 5.25));
        painter.restore();
    }

    drawText(painter);
}

void StartupSplash::drawText(QPainter &painter)
{
    if (!textLayout_) return;
    const auto &art = UiTheme::launchArtwork();
    painter.setPen(art.text.isValid() ? art.text : palette().color(QPalette::WindowText));
    if (!animated_ || progress_ >= 1.0 || graphemes_.isEmpty()) {
        // The settled and reduced-motion paths use the exact same full layout.
        textLayout_->draw(&painter, textOrigin_);
        return;
    }

    if (art.fadeOnly) {
        painter.setOpacity(progress_);
        textLayout_->draw(&painter, textOrigin_);
        return;
    }
    const int count = graphemes_.size();
    for (int index = 0; index < count; ++index) {
        const auto &item = graphemes_.at(index);
        const qreal stagger = count <= 1 ? 0.0 : 0.72 * index / count;
        const qreal local = qBound<qreal>(0.0, (progress_ - stagger) / 0.28, 1.0);
        if (local <= 0.0 || !item.layout) continue;
        painter.save();
        painter.setOpacity(local);
        item.layout->draw(&painter, item.position + QPointF(0.0, (1.0 - local) * 6.0));
        painter.restore();
    }
}

bool StartupSplash::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == parentWidget()) {
        if (event->type() == QEvent::Resize) setGeometry(parentWidget()->rect());
        if (event->type() == QEvent::Hide) requestFinish(SplashFinishReason::Skipped);
    }
    return QWidget::eventFilter(watched, event);
}

bool StartupSplash::event(QEvent *event)
{
    // Tab and shortcuts must not move focus into the covered workspace.
    if (!isWindow() && event->type() == QEvent::ShortcutOverride) {
        event->accept();
        return true;
    }
    if (!isWindow() && event->type() == QEvent::KeyPress) {
        keyPressEvent(static_cast<QKeyEvent *>(event));
        return true;
    }
    return QWidget::event(event);
}

void StartupSplash::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    rebuildTextLayout();
}

void StartupSplash::mousePressEvent(QMouseEvent *event)
{
    event->accept();
    requestFinish(SplashFinishReason::Skipped);
}

void StartupSplash::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        event->accept();
        requestFinish(SplashFinishReason::Skipped);
        return;
    }
    if (isWindow()) QWidget::keyPressEvent(event);
    else event->accept();
}

void StartupSplash::closeEvent(QCloseEvent *event)
{
    event->accept();
    if (state_ != SplashState::Closed) requestFinish(SplashFinishReason::Skipped);
}
