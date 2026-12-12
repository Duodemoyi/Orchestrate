#include "theme.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QPainter>
#include <QPainterPath>
#include <QStyledItemDelegate>

namespace {
// Paint the type sample and a miniature workspace from the same live theme as the controls.
class AppearancePreview final : public QWidget
{
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF bounds = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
        QPainterPath panel;
        panel.addRoundedRect(bounds, 10, 10);
        QLinearGradient ground(bounds.topLeft(), bounds.bottomRight());
        ground.setColorAt(0, UiTheme::IndexSurface);
        ground.setColorAt(1, UiTheme::Selection);
        p.fillPath(panel, ground);
        p.setPen(QPen(UiTheme::Border, 1));
        p.drawPath(panel);
        p.setClipPath(panel);

        const qreal scale = qMin(width() / 402.0, height() / 194.0);
        p.translate(width() * .5, height() * .5);
        p.scale(scale, scale);
        p.translate(-201, -97);
        auto font = this->font();
        font.setPixelSize(60);
        font.setWeight(QFont::DemiBold);
        p.setFont(font);
        p.setPen(UiTheme::Text);
        p.drawText(QRectF(18, 39, 120, 83), Qt::AlignCenter, QStringLiteral("Aa"));
        qreal x = 39;
        for (const auto &color : {UiTheme::Sidebar, UiTheme::Surface, UiTheme::Text, UiTheme::Accent}) {
            p.setPen(QPen(UiTheme::Border, 1));
            p.setBrush(color);
            p.drawEllipse(QPointF(x, 137), 9, 9);
            x += 26;
        }

        const QRectF window(158, 15, 226, 164);
        QPainterPath frame;
        frame.addRoundedRect(window, 7, 7);
        p.fillPath(frame, UiTheme::Surface);
        p.save();
        p.setClipPath(frame, Qt::IntersectClip);
        p.fillRect(QRectF(window.topLeft(), QSizeF(34, window.height())), UiTheme::Sidebar);
        p.fillRect(QRectF(window.left() + 34, window.top(), 64, window.height()), UiTheme::IndexSurface);
        p.setPen(QPen(UiTheme::Border, 1));
        p.drawLine(QPointF(window.left() + 34, window.top()), QPointF(window.left() + 34, window.bottom()));
        p.drawLine(QPointF(window.left() + 98, window.top()), QPointF(window.left() + 98, window.bottom()));
        p.setPen(Qt::NoPen);
        const int pitch = UiTheme::isCompact() ? 14 : 18;
        for (int i = 0; i < 3; ++i) {
            p.setBrush(i == 0 ? UiTheme::Accent : UiTheme::Muted);
            p.drawRoundedRect(QRectF(166, 32 + i * pitch, i == 0 ? 16 : 11, 3), 1.5, 1.5);
        }
        p.setBrush(UiTheme::Muted);
        p.drawRoundedRect(QRectF(166, window.bottom() - 18, 11, 3), 1.5, 1.5);

        // Index column rows
        const int rowHeight = UiTheme::isCompact() ? 15 : 19;
        const int rowGap = UiTheme::isCompact() ? 4 : 6;
        for (int i = 0; i < 4; ++i) {
            const qreal y = window.top() + 18 + i * (rowHeight + rowGap);
            const QRectF row(window.left() + 40, y, 52, rowHeight);
            if (i == 0) {
                p.setBrush(UiTheme::Selection);
                p.drawRoundedRect(row, 4, 4);
            }
            p.setBrush(i == 0 ? UiTheme::SelectionText : UiTheme::Muted);
            p.drawRoundedRect(QRectF(row.left() + 6, row.center().y() - 1.5, i == 0 ? 34 : (i == 2 ? 24 : 30), 3), 1.5, 1.5);
        }

        // Content column title, text lines and centered standalone image block
        const qreal contentX = window.left() + 109;
        const int lineStep = UiTheme::isCompact() ? 9 : 11;
        p.setBrush(UiTheme::Text);
        p.drawRoundedRect(QRectF(contentX, window.top() + 18, 62, 5), 2.5, 2.5);

        p.setBrush(UiTheme::Muted);
        p.drawRoundedRect(QRectF(contentX, window.top() + 32, 102, 3), 1.5, 1.5);
        p.drawRoundedRect(QRectF(contentX, window.top() + 32 + lineStep, 84, 3), 1.5, 1.5);

        const qreal mediaH = UiTheme::isCompact() ? 36 : 38;
        const QRectF media(contentX + 16, window.top() + 32 + lineStep * 2 + 5, 70, mediaH);
        p.setBrush(UiTheme::Selection);
        p.drawRoundedRect(media, 4, 4);
        p.setBrush(UiTheme::Accent);
        p.drawEllipse(QPointF(media.left() + 16, media.top() + 11), 3.5, 3.5);
        QPainterPath hills;
        hills.moveTo(media.left() + 8, media.bottom() - 6);
        hills.lineTo(media.left() + 26, media.top() + 17);
        hills.lineTo(media.left() + 39, media.top() + 24);
        hills.lineTo(media.left() + 50, media.top() + 15);
        hills.lineTo(media.right() - 8, media.bottom() - 6);
        hills.closeSubpath();
        p.fillPath(hills, UiTheme::Accent);

        p.setBrush(UiTheme::Muted);
        for (int i = 0; i < 3; ++i) {
            const qreal y = media.bottom() + 9 + i * lineStep;
            p.drawRoundedRect(QRectF(contentX, y, i == 2 ? 68 : 102, 3), 1.5, 1.5);
        }
        p.restore();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(UiTheme::ControlBorder, .8));
        p.drawPath(frame);
    }
};

class AppearanceOptionDelegate final : public QStyledItemDelegate
{
public:
    explicit AppearanceOptionDelegate(QComboBox *choice) : QStyledItemDelegate(choice), choice_(choice) {}

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const bool chosen = index.row() == choice_->currentIndex();
        QStyleOptionViewItem row(option);
        // Qt moves the list selection as the user browses. The check follows the applied value.
        const bool browsing = row.state.testFlag(QStyle::State_Selected) || row.state.testFlag(QStyle::State_MouseOver);
        row.state.setFlag(QStyle::State_MouseOver, browsing && !chosen);
        row.state.setFlag(QStyle::State_Selected, chosen);
        row.state.setFlag(QStyle::State_HasFocus, false);
        QStyledItemDelegate::paint(painter, row, index);
        if (!chosen) return;

        const QRect mark = QStyle::alignedRect(option.direction, Qt::AlignTrailing | Qt::AlignVCenter,
                                                QSize(14, 14), option.rect.adjusted(7, 0, -7, 0));
        painter->save();
        painter->translate(mark.topLeft());
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(UiTheme::SelectionText, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->drawPolyline(QPolygonF{{2, 7}, {5.5, 10.5}, {12, 4}});
        painter->restore();
    }

private:
    QComboBox *choice_;
};
}

QWidget *UiTheme::createAppearancePreview(QWidget *parent)
{
    auto *preview = new AppearancePreview(parent);
    preview->setObjectName(QStringLiteral("appearancePreview"));
    preview->setAccessibleName(QStringLiteral("当前风格和布局的字样、配色与工作区预览"));
    preview->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return preview;
}

void UiTheme::styleAppearanceChoice(QComboBox *choice)
{
    setRole(choice, "appearanceChoice");
    choice->setIconSize(QSize(22, 16));
    choice->setCursor(Qt::PointingHandCursor);
    auto *list = choice->view();
    auto *popup = list->window();
    popup->setWindowFlags(popup->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    popup->setAttribute(Qt::WA_TranslucentBackground);
    setRole(popup, "appearancePopup");
    popup->setContentsMargins(0, 5, 0, 5);
    setRole(list, "appearanceOptions");
    choice->setItemDelegate(new AppearanceOptionDelegate(choice));
}
