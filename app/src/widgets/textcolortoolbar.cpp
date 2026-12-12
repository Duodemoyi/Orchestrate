#include "textcolortoolbar.h"
#include "ui/theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QToolButton>

namespace {
QIcon colorSwatchIcon(MarkdownText::TextColor color)
{
    const int px = 16;
    const int dpr = 3;
    QPixmap pm(px * dpr, px * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF dot(2.0, 2.0, 12.0, 12.0);
    if (color == MarkdownText::TextColor::Rainbow) {
        QLinearGradient grad(dot.topLeft(), dot.bottomRight());
        grad.setColorAt(0.0, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 0, 6));
        grad.setColorAt(0.2, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 1, 6));
        grad.setColorAt(0.4, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 2, 6));
        grad.setColorAt(0.6, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 3, 6));
        grad.setColorAt(0.8, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 4, 6));
        grad.setColorAt(1.0, MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, 5, 6));
        p.setBrush(grad);
    } else {
        p.setBrush(MarkdownText::resolvedColor(color));
    }
    QColor border = UiTheme::ControlBorder;
    border.setAlpha(150);
    p.setPen(QPen(border, 1.0));
    p.drawEllipse(dot);
    p.end();
    return QIcon(pm);
}
} // namespace

TextColorToolbar::TextColorToolbar(QWidget *hostWindow)
    : QFrame(hostWindow)
{
    setObjectName(QStringLiteral("textColorToolbar"));
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_StyledBackground, true);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(4);

    const auto makeButton = [this, layout](const QString &name, const QString &label,
                                           const QString &tip, MarkdownText::TextColor color) {
        auto *button = new QToolButton(this);
        button->setObjectName(name);
        button->setText(label);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setIconSize(QSize(14, 14));
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        button->setAutoRaise(true);
        connect(button, &QToolButton::clicked, this, [this, color] { emit colorChosen(color); });
        layout->addWidget(button);
        return button;
    };

    defaultButton_ = makeButton(QStringLiteral("colorDefault"), QStringLiteral("默认"),
                                QStringLiteral("恢复默认字体颜色"), MarkdownText::TextColor::Default);
    redButton_ = makeButton(QStringLiteral("colorRed"), QStringLiteral("红"),
                            QStringLiteral("设为红色字体"), MarkdownText::TextColor::Red);
    yellowButton_ = makeButton(QStringLiteral("colorYellow"), QStringLiteral("黄"),
                               QStringLiteral("设为黄色字体"), MarkdownText::TextColor::Yellow);
    rainbowButton_ = makeButton(QStringLiteral("colorRainbow"), QStringLiteral("彩"),
                                QStringLiteral("设为彩虹彩色字体"), MarkdownText::TextColor::Rainbow);

    refreshIcons();
    hide();
}

void TextColorToolbar::refreshIcons()
{
    defaultButton_->setIcon(colorSwatchIcon(MarkdownText::TextColor::Default));
    redButton_->setIcon(colorSwatchIcon(MarkdownText::TextColor::Red));
    yellowButton_->setIcon(colorSwatchIcon(MarkdownText::TextColor::Yellow));
    rainbowButton_->setIcon(colorSwatchIcon(MarkdownText::TextColor::Rainbow));
}

void TextColorToolbar::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        refreshIcons();
    }
}

void TextColorToolbar::showNear(const QRect &anchorInHost, const QRect &boundsInHost, bool preferBelow)
{
    auto *host = parentWidget();
    if (!host) return;
    adjustSize();
    const QSize sz = sizeHint();
    const int margin = 8;
    const QRect hostBounds = host->rect().adjusted(margin, margin, -margin, -margin);
    QRect bounds = boundsInHost.isValid() ? boundsInHost.adjusted(margin, margin, -margin, -margin) : hostBounds;
    bounds = bounds.intersected(hostBounds);
    if (bounds.width() < sz.width()) {
        bounds.setLeft(hostBounds.left());
        bounds.setRight(hostBounds.right());
    }
    if (bounds.height() < sz.height()) {
        bounds.setTop(hostBounds.top());
        bounds.setBottom(hostBounds.bottom());
    }

    int x = anchorInHost.center().x() - sz.width() / 2;
    x = qBound(bounds.left(), x, qMax(bounds.left(), bounds.right() - sz.width() + 1));

    const int aboveY = anchorInHost.top() - sz.height() - 6;
    const int belowY = anchorInHost.bottom() + 6;
    int y = preferBelow ? belowY : aboveY;
    if (preferBelow) {
        if (y + sz.height() > bounds.bottom() + 1 && aboveY >= bounds.top()) y = aboveY;
    } else {
        if (y < bounds.top() && belowY + sz.height() <= bounds.bottom() + 1) y = belowY;
    }
    y = qBound(bounds.top(), y, qMax(bounds.top(), bounds.bottom() - sz.height() + 1));
    setGeometry(QRect(QPoint(x, y), sz));
    raise();
    show();
}

void TextColorToolbar::addColorMenu(QMenu *menu, QObject *context, bool enabled,
                                    const std::function<void(MarkdownText::TextColor)> &apply)
{
    if (!menu) return;
    auto *sub = menu->addMenu(QStringLiteral("字体颜色"));
    sub->setEnabled(enabled);
    const QString defaultLabel = UiTheme::Surface.lightnessF() < 0.5
        ? QStringLiteral("默认（浅色）") : QStringLiteral("默认（黑色）");
    const std::pair<QString, MarkdownText::TextColor> items[] = {
        {defaultLabel, MarkdownText::TextColor::Default},
        {QStringLiteral("红色"), MarkdownText::TextColor::Red},
        {QStringLiteral("黄色"), MarkdownText::TextColor::Yellow},
        {QStringLiteral("彩色（彩虹）"), MarkdownText::TextColor::Rainbow},
    };
    for (const auto &[label, color] : items) {
        auto *action = sub->addAction(colorSwatchIcon(color), label);
        action->setEnabled(enabled);
        QObject::connect(action, &QAction::triggered, context, [apply, color] { apply(color); });
    }
}
