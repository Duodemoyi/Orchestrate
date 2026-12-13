#include "markdownedit.h"
#include "recordimagestore.h"
#include "ui/theme.h"
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>
#include <cmath>

RecordImageHandler::RecordImageHandler(QObject *parent) : QObject(parent) {}

void RecordImageHandler::setStore(RecordImageStore *store)
{
    if (store_ == store) return;
    store_ = store;
    scaledCache_.clear();
}

void RecordImageHandler::clearCache()
{
    scaledCache_.clear();
}

QSizeF RecordImageHandler::intrinsicSize(QTextDocument *, int, const QTextFormat &format)
{
    const qreal w = qMax(48.0, format.doubleProperty(MarkdownText::ImageWidthProperty));
    const qreal h = qMax(24.0, format.doubleProperty(MarkdownText::ImageHeightProperty));
    return QSizeF(w, h);
}

void RecordImageHandler::drawObject(QPainter *painter, const QRectF &rect, QTextDocument *,
                                    int, const QTextFormat &format)
{
    const QString id = format.stringProperty(MarkdownText::ImageIdProperty);
    const QString alt = format.stringProperty(MarkdownText::ImageAltProperty);
    const QRectF visual = rect;
    if (visual.width() <= 1.0 || visual.height() <= 1.0) return;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    QPainterPath clip;
    clip.addRoundedRect(visual, 6.0, 6.0);

    const QImage source = store_ ? store_->image(id) : QImage();
    if (!source.isNull()) {
        const qreal dpr = painter->device() ? qMax(1.0, painter->device()->devicePixelRatioF()) : 1.0;
        const QSize targetPx(qMax(1, int(std::round(visual.width() * dpr))),
                             qMax(1, int(std::round(visual.height() * dpr))));
        const QString key = QStringLiteral("%1@%2x%3").arg(id).arg(targetPx.width()).arg(targetPx.height());
        QPixmap pm = scaledCache_.value(key);
        if (pm.isNull()) {
            if (scaledCache_.size() > 64) scaledCache_.clear();
            const QImage scaled = source.size() == targetPx
                ? source
                : source.scaled(targetPx, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            pm = QPixmap::fromImage(scaled);
            pm.setDevicePixelRatio(dpr);
            scaledCache_.insert(key, pm);
        }
        painter->save();
        painter->setClipPath(clip);
        painter->drawPixmap(visual, pm, QRectF(QPointF(0, 0), QSizeF(pm.size())));
        painter->restore();

        QColor edge = UiTheme::Border;
        edge.setAlpha(200);
        painter->setPen(QPen(edge, 1.0));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(clip);
    } else {
        painter->fillPath(clip, UiTheme::Sidebar);
        QPen dash(UiTheme::ControlBorder, 1.0, Qt::DashLine);
        painter->setPen(dash);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(clip);
        painter->setPen(UiTheme::Muted);
        QFont f = painter->font();
        f.setPointSizeF(10.0);
        painter->setFont(f);
        const QString caption = alt.isEmpty() ? QStringLiteral("图片缺失")
                                              : QStringLiteral("图片缺失：%1").arg(alt);
        painter->drawText(visual.adjusted(10, 8, -10, -8), Qt::AlignCenter | Qt::TextWordWrap, caption);
    }

    painter->restore();
}

ImageActionToolbar::ImageActionToolbar(QWidget *hostWindow)
    : QFrame(hostWindow)
{
    setObjectName(QStringLiteral("imageActionToolbar"));
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_StyledBackground, true);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(3);

    const auto makeAlignBtn = [this, layout](const QString &name, const QString &text,
                                             const QString &tip, MarkdownText::ImageAlign align) {
        auto *btn = new QToolButton(this);
        btn->setObjectName(name);
        btn->setText(text);
        btn->setToolTip(tip);
        btn->setAccessibleName(tip);
        btn->setCheckable(true);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setAutoRaise(true);
        connect(btn, &QToolButton::clicked, this, [this, align] { emit alignChosen(align); });
        layout->addWidget(btn);
        return btn;
    };

    alignLeft_ = makeAlignBtn(QStringLiteral("imageAlignLeft"), QStringLiteral("居左"),
                              QStringLiteral("图片靠左对齐"), MarkdownText::ImageAlign::Left);
    alignCenter_ = makeAlignBtn(QStringLiteral("imageAlignCenter"), QStringLiteral("居中"),
                                QStringLiteral("图片居中对齐"), MarkdownText::ImageAlign::Center);
    alignRight_ = makeAlignBtn(QStringLiteral("imageAlignRight"), QStringLiteral("居右"),
                               QStringLiteral("图片靠右对齐"), MarkdownText::ImageAlign::Right);

    auto *sep = new QFrame(this);
    sep->setFrameShape(QFrame::VLine);
    sep->setFixedWidth(1);
    sep->setStyleSheet(QStringLiteral("background: transparent; border-left: 1px solid palette(mid);"));
    layout->addWidget(sep);

    auto *resetBtn = new QToolButton(this);
    resetBtn->setObjectName(QStringLiteral("imageResetSize"));
    resetBtn->setText(QStringLiteral("原尺寸"));
    resetBtn->setToolTip(QStringLiteral("恢复图片默认尺寸"));
    resetBtn->setAccessibleName(QStringLiteral("恢复图片默认尺寸"));
    resetBtn->setFocusPolicy(Qt::NoFocus);
    resetBtn->setCursor(Qt::PointingHandCursor);
    resetBtn->setAutoRaise(true);
    connect(resetBtn, &QToolButton::clicked, this, &ImageActionToolbar::resetSizeRequested);
    layout->addWidget(resetBtn);

    auto *deleteBtn = new QToolButton(this);
    deleteBtn->setObjectName(QStringLiteral("imageDelete"));
    deleteBtn->setText(QStringLiteral("删除"));
    deleteBtn->setToolTip(QStringLiteral("删除此图片"));
    deleteBtn->setAccessibleName(QStringLiteral("删除此图片"));
    deleteBtn->setFocusPolicy(Qt::NoFocus);
    deleteBtn->setCursor(Qt::PointingHandCursor);
    deleteBtn->setAutoRaise(true);
    UiTheme::setRole(deleteBtn, "danger");
    connect(deleteBtn, &QToolButton::clicked, this, &ImageActionToolbar::deleteRequested);
    layout->addWidget(deleteBtn);

    hide();
}

void ImageActionToolbar::setCurrentAlign(MarkdownText::ImageAlign align)
{
    alignLeft_->setChecked(align == MarkdownText::ImageAlign::Left);
    alignCenter_->setChecked(align == MarkdownText::ImageAlign::Center);
    alignRight_->setChecked(align == MarkdownText::ImageAlign::Right);
}

void ImageActionToolbar::showNear(const QRect &anchorInHost, const QRect &boundsInHost)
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

    const int aboveY = anchorInHost.top() - sz.height() - 8;
    const int belowY = anchorInHost.bottom() + 8;
    int y = aboveY;
    if (y < bounds.top()) y = belowY;
    if (y + sz.height() > bounds.bottom() + 1) {
        y = qBound(bounds.top(), aboveY, qMax(bounds.top(), bounds.bottom() - sz.height() + 1));
    }
    setGeometry(QRect(QPoint(x, y), sz));
    raise();
    show();
}
