#include "desktopnotifications.h"

#include "ui/motion.h"
#include "ui/theme.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QApplication>
#include <QCloseEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QQueue>
#include <QScreen>
#include <QTimer>

namespace {
constexpr int ReadingTimeMs = 8000;

class DismissButton final : public QAbstractButton
{
public:
    explicit DismissButton(QWidget *parent) : QAbstractButton(parent)
    {
        setObjectName(QStringLiteral("dismissTaskNotification"));
        setToolTip(QStringLiteral("关闭提醒"));
        setAccessibleName(toolTip());
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(width() / 2.0, height() / 2.0);
        if (underMouse() || isDown()) {
            p.setPen(Qt::NoPen);
            p.setBrush(isDown() ? UiTheme::Selection : UiTheme::Hover);
            p.drawRoundedRect(QRectF(-14, -14, 28, 28), 7, 7);
        }
        p.setPen(QPen(UiTheme::readableOnBackground(underMouse() ? UiTheme::Text : UiTheme::Muted),
                      1.6, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(-5, -5, 5, 5);
        p.drawLine(-5, 5, 5, -5);
    }
};

QColor resultInk(RunOutcomeKind outcome)
{
    switch (outcome) {
    case RunOutcomeKind::Succeeded: return UiTheme::Success;
    case RunOutcomeKind::Failed: return UiTheme::Danger;
    case RunOutcomeKind::Cancelled: return UiTheme::Muted;
    case RunOutcomeKind::PartialSuccess: return UiTheme::Warning;
    case RunOutcomeKind::Indeterminate: return UiTheme::Warning;
    case RunOutcomeKind::TerminalOpened: return UiTheme::Accent;
    }
    return UiTheme::Text;
}

void paintResultSymbol(QPainter &p, QPointF center, RunOutcomeKind outcome, const QColor &ink)
{
    p.save();
    p.translate(center);
    p.setPen(QPen(ink, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    if (outcome == RunOutcomeKind::TerminalOpened) {
        p.drawRoundedRect(QRectF(-9, -7, 18, 14), 2, 2);
        p.drawPolyline(QPolygonF{{-5, -3}, {-2, 0}, {-5, 3}});
        p.drawLine(1, 3, 5, 3);
    } else {
        p.drawEllipse(QPointF(), 8, 8);
        if (outcome == RunOutcomeKind::Succeeded) {
            p.drawPolyline(QPolygonF{{-4, 0}, {-1, 3}, {4, -3}});
        } else if (outcome == RunOutcomeKind::Cancelled) {
            p.drawLine(-3, 0, 3, 0);
        } else if (outcome == RunOutcomeKind::Failed || outcome == RunOutcomeKind::PartialSuccess) {
            p.drawLine(0, -4, 0, 1);
            p.drawPoint(0, 4);
        } else {
            p.drawPolyline(QPolygonF{{0, -4}, {0, 0}, {3, 2}});
        }
    }
    p.restore();
}
} // namespace

// A parentless tool window remains visible when the workspace is minimized or
// hidden. One presenter per workbench serializes simultaneous task completions.
class DesktopNotificationService::Popup final : public QWidget
{
public:
    explicit Popup(Activation activate)
        : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                           | Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
          activate_(std::move(activate))
    {
        setObjectName(QStringLiteral("taskNotification"));
        setWindowTitle(QStringLiteral("Orchestrate 任务提醒"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_QuitOnClose, false);
        expiry_.setObjectName(QStringLiteral("taskNotificationExpiry"));
        expiry_.setSingleShot(true);
        connect(&expiry_, &QTimer::timeout, this, &Popup::advance);
        connect(&dismiss_, &QAbstractButton::clicked, this, &Popup::advance);
        fade_.setStartValue(0.55);
        fade_.setEndValue(1.0);
        fade_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&UiMotion::instance(), &UiMotion::enabledChanged, this, [this](bool enabled) {
            if (!enabled) {
                fade_.stop();
                setWindowOpacity(1);
            }
        });
        connect(qApp, &QGuiApplication::screenRemoved, this, [this](QScreen *removed) {
            if (isVisible() && (removed == target_ || !target_))
                placeOn(QGuiApplication::primaryScreen());
        });
    }

    void enqueue(const RunNotification &notification, QScreen *screen)
    {
        pending_.enqueue(notification);
        // A settings sample has no run id and must never delay a real result.
        if (isVisible() && current_.id.isValid()) return;
        placeOn(screen);
        advance();
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !canOpen()) return;
        pressed_ = current_.id;
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) return;
        const auto pressed = std::exchange(pressed_, RunId{});
        const auto point = event->position().toPoint();
        if (!pressed.isValid() || pressed != current_.id || !rect().contains(point)
            || dismiss_.geometry().contains(point) || !canOpen()) return;
        // A leave guard may open a modal dialog. Consume this exact result
        // before navigating, so a queued completion can never steal the click.
        const auto notification = current_;
        const auto activate = activate_;
        advance();
        activate(notification);
    }

    void enterEvent(QEnterEvent *event) override
    {
        QWidget::enterEvent(event);
        if (expiry_.isActive()) {
            remaining_ = qMax(1000, expiry_.remainingTime());
            expiry_.stop();
        }
    }

    void leaveEvent(QEvent *event) override
    {
        QWidget::leaveEvent(event);
        if (isVisible()) expiry_.start(remaining_);
    }

    void changeEvent(QEvent *event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::StyleChange && isVisible()) arrange();
    }

    void closeEvent(QCloseEvent *event) override
    {
        if (!pending_.isEmpty()) {
            event->ignore();
            advance();
        } else {
            expiry_.stop();
            event->accept();
        }
    }

    void paintEvent(QPaintEvent *) override
    {
        const bool compact = UiTheme::isCompact();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal radius = compact ? 10 : 14;
        p.setPen(QPen(UiTheme::ControlBorder, 1));
        p.setBrush(UiTheme::Background);
        p.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), radius, radius);

        const int margin = compact ? 14 : 19;
        const int emblem = compact ? 40 : 48;
        const bool showEmblem = width() >= 310;
        if (showEmblem) {
            const QRect target(margin, (height() - emblem) / 2, emblem, emblem);
            QApplication::windowIcon().paint(&p, target);
        }
        const int left = showEmblem ? margin + emblem + (compact ? 12 : 16) : margin;
        const int textWidth = qMax(0, dismiss_.x() - left - 5);
        const int centerY = height() / 2 - (compact ? 12 : 14);
        QFont label = font();
        label.setPixelSize(compact ? 14 : 15);
        label.setWeight(QFont::DemiBold);
        const QString result = resultPhrase(current_.outcome);
        const int resultWidth = QFontMetrics(label).horizontalAdvance(result) + 24;

        QFont title = label;
        title.setPixelSize(compact ? 18 : 20);
        p.setFont(title);
        const int gap = compact ? 10 : 14;
        const auto command = p.fontMetrics().elidedText(current_.commandName.simplified(), Qt::ElideMiddle,
                                                        qMax(0, textWidth - gap - resultWidth));
        const int advance = p.fontMetrics().horizontalAdvance(command);
        p.setPen(UiTheme::readableOnBackground(UiTheme::Accent));
        p.drawText(QRect(left, centerY - 16, advance + 2, 32), Qt::AlignLeft | Qt::AlignVCenter, command);

        const auto ink = UiTheme::readableOnBackground(resultInk(current_.outcome));
        const int resultX = left + advance + gap;
        paintResultSymbol(p, QPointF(resultX + 9, centerY + 1), current_.outcome, ink);
        p.setPen(ink);
        p.setFont(label);
        p.drawText(QRect(resultX + 24, centerY - 14, resultWidth - 22, 30),
                   Qt::AlignLeft | Qt::AlignVCenter, result);

        label.setWeight(QFont::Normal);
        p.setFont(label);
        p.setPen(UiTheme::readableOnBackground(UiTheme::Muted));
        const QRect toolRect(left, height() / 2 + 2, width() - left - margin, 24);
        p.drawText(toolRect, Qt::AlignLeft | Qt::AlignVCenter,
                   p.fontMetrics().elidedText(current_.toolName.simplified(), Qt::ElideMiddle, toolRect.width()));
    }

private:
    bool canOpen() const
    {
        return activate_ && current_.id.isValid() && current_.toolDatabaseId > 0;
    }

    void placeOn(QScreen *screen)
    {
        if (!screen) return;
        if (target_ != screen) {
            disconnect(geometryConnection_);
            target_ = screen;
            setScreen(screen);
            geometryConnection_ = connect(screen, &QScreen::availableGeometryChanged, this, &Popup::arrange);
        }
        arrange();
    }

    void arrange()
    {
        if (!target_) return;
        const auto area = target_->availableGeometry();
        const bool compact = UiTheme::isCompact();
        const int inset = compact ? 12 : 18;
        const int w = qMin(compact ? 368 : 408, qMax(1, area.width() - 2 * inset));
        const int h = compact ? 84 : 100;
        setGeometry(area.right() + 1 - inset - w, area.bottom() + 1 - inset - h, w, h);
        dismiss_.setGeometry(w - 42, 6, 36, 36);
        update();
    }

    void advance()
    {
        expiry_.stop();
        if (pending_.isEmpty()) {
            hide();
            return;
        }
        current_ = pending_.dequeue();
        pressed_ = {};
        setCursor(canOpen() ? Qt::PointingHandCursor : Qt::ArrowCursor);
        setAccessibleDescription(canOpen() ? QStringLiteral("单击打开对应工具") : QString());
        const auto description = current_.toolName + QStringLiteral("，") + current_.commandName
            + QStringLiteral("，") + resultPhrase(current_.outcome);
        setAccessibleName(description);
        remaining_ = ReadingTimeMs;
        if (!isVisible()) {
            if (UiMotion::enabled()) {
                fade_.setDuration(UiMotion::duration(160));
                fade_.start();
            }
            show();
        }
        update();
        if (!underMouse()) expiry_.start(remaining_);
        QAccessibleAnnouncementEvent announcement(this, description);
        QAccessible::updateAccessibility(&announcement);
    }

    DismissButton dismiss_{this};
    QTimer expiry_{this};
    QPropertyAnimation fade_{this, "windowOpacity"};
    QPointer<QScreen> target_;
    QMetaObject::Connection geometryConnection_;
    QQueue<RunNotification> pending_;
    RunNotification current_;
    Activation activate_;
    RunId pressed_;
    int remaining_ = ReadingTimeMs;
};

DesktopNotificationService::DesktopNotificationService(QWidget *window, Activation activate)
    : window_(window), activate_(std::move(activate))
{
}

DesktopNotificationService::DesktopNotificationService(Sink sink)
    : sink_(std::move(sink))
{
}

DesktopNotificationService::~DesktopNotificationService() = default;

void DesktopNotificationService::preview()
{
    if (popup_ && popup_->isVisible()) return;
    dispatch({{}, 0, RunOutcomeKind::Succeeded, QStringLiteral("Orchestrate"), QStringLiteral("任务提醒预览")});
}

QString DesktopNotificationService::resultPhrase(RunOutcomeKind outcome)
{
    switch (outcome) {
    case RunOutcomeKind::Succeeded: return QStringLiteral("成功");
    case RunOutcomeKind::Failed: return QStringLiteral("失败");
    case RunOutcomeKind::Cancelled: return QStringLiteral("已取消");
    case RunOutcomeKind::PartialSuccess: return QStringLiteral("部分成功");
    case RunOutcomeKind::TerminalOpened: return QStringLiteral("已打开终端");
    case RunOutcomeKind::Indeterminate: return QStringLiteral("结果未确认");
    }
    return QStringLiteral("结果未确认");
}

NotificationDispatchStatus DesktopNotificationService::dispatch(const RunNotification &notification)
{
    if (sink_) return sink_(notification);
    if (!window_) return NotificationDispatchStatus::Unavailable;
    QScreen *screen = window_->isVisible() && !window_->isMinimized()
        ? window_->screen() : QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return NotificationDispatchStatus::Unavailable;
    if (!popup_) popup_ = std::make_unique<Popup>(activate_);
    popup_->enqueue(notification, screen);
    return NotificationDispatchStatus::Requested;
}
