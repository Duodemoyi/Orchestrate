#include "quickclipboard.h"
#include "clipboardcontent.h"
#include "clipboardmonitor.h"
#include "platform/windowactivation.h"
#include "ui/theme.h"
#include "widgets/emptyviewhint.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QScreen>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <QtConcurrentRun>
#include <QtMath>
#include <functional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
constexpr int ResultLimit = 80;
constexpr int OcrRole = Qt::UserRole + 1;
constexpr int ThumbnailPendingRole = Qt::UserRole + 2;
constexpr int ThumbnailLoadedRole = Qt::UserRole + 3;
constexpr int ShadowLeft = 10;
constexpr int ShadowTop = 8;
constexpr int ShadowRight = 10;
constexpr int ShadowBottom = 12;
constexpr int CardWidth = 388;
const QString PickerTitle = QStringLiteral("快捷剪贴板");

QSize iconSlotSize()
{
    return UiTheme::isCompact() ? QSize(36, 22) : QSize(42, 26);
}

int listRowHeight()
{
    return UiTheme::isCompact() ? 34 : 40;
}

int headerHeight()
{
    return UiTheme::isCompact() ? 28 : 32;
}

qreal cardRadius()
{
    return UiTheme::isCompact() ? 8.0 : 10.0;
}

QColor withAlpha(QColor color, int alpha)
{
    color.setAlpha(alpha);
    return color;
}

int ocrResultHeight(QPlainTextEdit *edit, int availableWidth)
{
    constexpr int maxHeight = 136;
    const auto *document = edit->document();
    const qreal margin = document->documentMargin();
    const qreal wrapWidth = availableWidth - 2 * margin;
    // QPlainTextEdit reserves both document margins and one pixel when fitting its last line.
    qreal height = 2 * margin + 1;
    for (auto block = document->begin(); block.isValid() && height < maxHeight; block = block.next()) {
        QTextLayout layout(block.text(), document->defaultFont(), edit->viewport());
        layout.setTextOption(document->defaultTextOption());
        layout.beginLayout();
        while (height < maxHeight) {
            QTextLine line = layout.createLine();
            if (!line.isValid()) break;
            line.setLeadingIncluded(true);
            line.setLineWidth(wrapWidth);
            height += line.height();
        }
        layout.endLayout();
    }
    return qBound(30, qCeil(height), maxHeight);
}

class QuickClipboardHeader final : public QWidget
{
public:
    QuickClipboardHeader(QWidget *parent, std::function<void(int)> selectTab, std::function<void(int)> cycleTab)
        : QWidget(parent), selectTab_(std::move(selectTab)), cycleTab_(std::move(cycleTab))
    {
        setObjectName(QStringLiteral("quickClipboardHeader"));
        setAttribute(Qt::WA_TranslucentBackground);
        setMouseTracking(true);
    }

    void updateState(const QString &tabName, bool isHistory, int tabIndex, int tabCount)
    {
        tabName_ = tabName.isEmpty() ? PickerTitle : tabName;
        isHistory_ = isHistory;
        tabIndex_ = tabIndex;
        tabCount_ = tabCount;
        setFixedHeight(headerHeight());
        setAccessibleName(tabName_);
        update();
    }

    void resetWheel() { wheelDelta_ = 0; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const int pad = 12;
        const qreal centerY = height() / 2.0;

        // Right-aligned quiet keyboard hint.
        QFont hintFont = font();
        hintFont.setPixelSize(11);
        const QFontMetrics hintMetrics(hintFont);
        const QString hint = tabCount_ > 1 ? QStringLiteral("Tab 切页 · Alt+1–9") : QStringLiteral("Alt+1–9 取用");
        const int hintWidth = hintMetrics.horizontalAdvance(hint);
        const int hintLeft = width() - pad - hintWidth;
        painter.setFont(hintFont);
        painter.setPen(UiTheme::Muted);
        painter.drawText(QRect(hintLeft, 0, hintWidth, height()), Qt::AlignRight | Qt::AlignVCenter, hint);

        // Compute page indicator width so the tab name elides gracefully if long.
        int indicatorWidth = 0;
        const bool drawDots = tabCount_ > 1 && tabCount_ <= 7;
        QString counterText;
        if (drawDots) {
            indicatorWidth = 10 + 12 + (tabCount_ - 1) * 4 + (tabCount_ - 1) * 4;
        } else if (tabCount_ > 7) {
            counterText = QStringLiteral("%1/%2").arg(tabIndex_ + 1).arg(tabCount_);
            indicatorWidth = 8 + hintMetrics.horizontalAdvance(counterText);
        }

        int x = pad;
        if (isHistory_) {
            const QRect iconRect(x, qRound(centerY - 6.5), 13, 13);
            UiTheme::icon(QStringLiteral("star")).paint(&painter, iconRect);
            x = iconRect.right() + 6;
        }

        QFont titleFont = font();
        titleFont.setPixelSize(12);
        titleFont.setWeight(QFont::DemiBold);
        const QFontMetrics titleMetrics(titleFont);
        const int maxTitleWidth = qMax(24, hintLeft - 12 - indicatorWidth - x);
        const QString elided = titleMetrics.elidedText(tabName_, Qt::ElideRight, maxTitleWidth);
        const int titleWidth = titleMetrics.horizontalAdvance(elided);
        painter.setFont(titleFont);
        painter.setPen(UiTheme::Text);
        painter.drawText(QRect(x, 0, titleWidth, height()), Qt::AlignLeft | Qt::AlignVCenter, elided);
        x += titleWidth;

        dotRects_.clear();
        if (drawDots) {
            x += 10;
            painter.setPen(Qt::NoPen);
            for (int i = 0; i < tabCount_; ++i) {
                const bool active = i == tabIndex_;
                const int w = active ? 12 : 4;
                const QRectF dot(x, centerY - 2.0, w, 4.0);
                painter.setBrush(active ? UiTheme::Accent : withAlpha(UiTheme::ControlBorder, 185));
                painter.drawRoundedRect(dot, 2.0, 2.0);
                dotRects_.append(dot.adjusted(-2, -8, 2, 8).toRect());
                x += w + 4;
            }
        } else if (!counterText.isEmpty()) {
            x += 8;
            painter.setFont(hintFont);
            painter.setPen(UiTheme::Muted);
            painter.drawText(QRect(x, 0, indicatorWidth - 8, height()), Qt::AlignLeft | Qt::AlignVCenter, counterText);
        }
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }
        for (int i = 0; i < dotRects_.size(); ++i) {
            if (dotRects_.at(i).contains(event->position().toPoint())) {
                selectTab_(i);
                event->accept();
                return;
            }
        }
        if (auto *topWindow = window()->windowHandle(); topWindow && topWindow->startSystemMove()) {
            event->accept();
            return;
        }
        dragging_ = true;
        dragOffset_ = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragging_ && (event->buttons() & Qt::LeftButton)) {
            window()->move(event->globalPosition().toPoint() - dragOffset_);
            event->accept();
            return;
        }
        bool overDot = false;
        const QPoint pos = event->position().toPoint();
        for (const auto &dot : std::as_const(dotRects_)) {
            if (dot.contains(pos)) {
                overDot = true;
                break;
            }
        }
        setCursor(overDot ? Qt::PointingHandCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (dragging_ && event->button() == Qt::LeftButton) {
            dragging_ = false;
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const int delta = event->angleDelta().y();
        if (tabCount_ > 1 && delta != 0) {
            if ((wheelDelta_ > 0 && delta < 0) || (wheelDelta_ < 0 && delta > 0))
                wheelDelta_ = 0;
            wheelDelta_ += delta;
            const int steps = wheelDelta_ / QWheelEvent::DefaultDeltasPerStep;
            if (steps != 0) {
                wheelDelta_ -= steps * QWheelEvent::DefaultDeltasPerStep;
                cycleTab_(-steps);
            }
            event->accept();
            return;
        }
        QWidget::wheelEvent(event);
    }

private:
    QString tabName_ = PickerTitle;
    bool isHistory_ = false;
    int tabIndex_ = 0;
    int tabCount_ = 0;
    int wheelDelta_ = 0;
    bool dragging_ = false;
    QPoint dragOffset_;
    QList<QRect> dotRects_;
    std::function<void(int)> selectTab_;
    std::function<void(int)> cycleTab_;
};

class QuickClipboardItemDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(listRowHeight());
        return size;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);

        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        const bool compact = UiTheme::isCompact();
        const QRectF rowRect = QRectF(option.rect).adjusted(2.0, 1.0, -2.0, -1.0);
        const qreal rowRadius = compact ? 5.0 : 6.0;

        if (selected || hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected ? UiTheme::Selection : UiTheme::Hover);
            painter->drawRoundedRect(rowRect, rowRadius, rowRadius);
        }

        const QSize slot = iconSlotSize();
        const QRectF slotRect(rowRect.left() + 8.0, rowRect.center().y() - slot.height() / 2.0,
                              slot.width(), slot.height());
        const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
        const bool hasThumbnail = index.data(ThumbnailLoadedRole).toBool();

        if (hasThumbnail && !icon.isNull()) {
            const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
            const QPixmap pixmap = icon.pixmap(slot, dpr, QIcon::Normal, QIcon::Off);
            QPainterPath clip;
            clip.addRoundedRect(slotRect, 4.0, 4.0);
            painter->save();
            painter->setClipPath(clip);
            painter->fillRect(slotRect, UiTheme::IndexSurface);
            if (!pixmap.isNull()) {
                const QSizeF logical = pixmap.deviceIndependentSize();
                const QSizeF fitted = logical.scaled(slotRect.size(), Qt::KeepAspectRatio);
                const QRectF target(slotRect.center().x() - fitted.width() / 2.0,
                                    slotRect.center().y() - fitted.height() / 2.0,
                                    fitted.width(), fitted.height());
                painter->setRenderHint(QPainter::SmoothPixmapTransform);
                painter->drawPixmap(target, pixmap, QRectF(QPointF(0, 0), pixmap.size()));
            }
            painter->restore();
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(withAlpha(UiTheme::ControlBorder, 120), 1.0));
            painter->drawRoundedRect(slotRect.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
        } else {
            const QColor chipFill = selected ? withAlpha(UiTheme::Surface, 145) : UiTheme::IndexSurface;
            const QColor chipBorder = selected ? withAlpha(UiTheme::Accent, 60) : withAlpha(UiTheme::Border, 160);
            painter->setBrush(chipFill);
            painter->setPen(QPen(chipBorder, 1.0));
            painter->drawRoundedRect(slotRect.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
            const int glyph = compact ? 14 : 16;
            const QRect glyphRect(qRound(slotRect.center().x() - glyph / 2.0),
                                  qRound(slotRect.center().y() - glyph / 2.0), glyph, glyph);
            icon.paint(painter, glyphRect, Qt::AlignCenter, selected ? QIcon::Selected : QIcon::Normal);
        }

        qreal rightEdge = rowRect.right() - 8.0;
        const int number = index.row() + 1;
        if (number <= 9) {
            const qreal capSize = compact ? 18.0 : 19.0;
            const QRectF capRect(rightEdge - capSize, rowRect.center().y() - capSize / 2.0, capSize, capSize);
            painter->setBrush(selected ? withAlpha(UiTheme::Surface, 165) : UiTheme::IndexSurface);
            painter->setPen(QPen(selected ? withAlpha(UiTheme::Accent, 85) : UiTheme::Border, 1.0));
            painter->drawRoundedRect(capRect.adjusted(0.5, 0.5, -0.5, -0.5), 4.5, 4.5);
            QFont numFont = option.font;
            numFont.setPixelSize(11);
            numFont.setWeight(selected ? QFont::DemiBold : QFont::Normal);
            painter->setFont(numFont);
            painter->setPen(selected ? UiTheme::SelectionText : UiTheme::Muted);
            painter->drawText(capRect, Qt::AlignCenter, QString::number(number));
            rightEdge = capRect.left() - 6.0;
        }

        if (index.data(OcrRole).toBool()) {
            QFont badgeFont = option.font;
            badgeFont.setPixelSize(11);
            badgeFont.setWeight(QFont::DemiBold);
            const QFontMetrics badgeMetrics(badgeFont);
            const QString badge = QStringLiteral("识字");
            const qreal badgeW = badgeMetrics.horizontalAdvance(badge) + 12.0;
            const qreal badgeH = compact ? 18.0 : 19.0;
            const QRectF badgeRect(rightEdge - badgeW, rowRect.center().y() - badgeH / 2.0, badgeW, badgeH);
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected ? withAlpha(UiTheme::Surface, 170) : withAlpha(UiTheme::Accent, 30));
            painter->drawRoundedRect(badgeRect, 4.5, 4.5);
            painter->setFont(badgeFont);
            painter->setPen(selected ? UiTheme::SelectionText : UiTheme::Accent);
            painter->drawText(badgeRect, Qt::AlignCenter, badge);
            rightEdge = badgeRect.left() - 6.0;
        }

        const qreal textLeft = slotRect.right() + 10.0;
        const int textWidth = qMax(0, qFloor(rightEdge - textLeft));
        const QString title = index.data(Qt::DisplayRole).toString();
        const QFontMetrics textMetrics(option.font);
        const QString elided = textMetrics.elidedText(title, Qt::ElideRight, textWidth);
        painter->setFont(option.font);
        painter->setPen(selected ? UiTheme::SelectionText : UiTheme::Text);
        painter->drawText(QRectF(textLeft, rowRect.top(), textWidth, rowRect.height()),
                          Qt::AlignLeft | Qt::AlignVCenter, elided);

        painter->restore();
    }
};
} // namespace

QuickClipboard::QuickClipboard(AppDatabase &database, ClipboardMonitor &monitor)
    : QDialog(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::NoDropShadowWindowHint),
      database_(database), monitor_(monitor), thumbnailCache_(64)
{
    setWindowTitle(PickerTitle);
    setObjectName("quickClipboardWindow");
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_QuitOnClose, false);
    resize(CardWidth + ShadowLeft + ShadowRight, 260);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(ShadowLeft, ShadowTop, ShadowRight, ShadowBottom);
    outer->setSpacing(0);

    header_ = new QuickClipboardHeader(this, [this](int index) { selectTab(index); },
                                       [this](int step) { cycleTab(step); });
    outer->addWidget(header_);

    auto *listLayout = new QVBoxLayout;
    listLayout->setContentsMargins(4, 4, 4, 4);
    listLayout->setSpacing(0);
    list_ = new QListWidget(this);
    list_->setObjectName("quickClipboardItems");
    list_->setAccessibleName(QStringLiteral("剪贴板条目"));
    list_->setMinimumHeight(0);
    list_->setUniformItemSizes(true);
    list_->setMouseTracking(true);
    list_->setIconSize(iconSlotSize());
    list_->setItemDelegate(new QuickClipboardItemDelegate(list_));
    list_->viewport()->installEventFilter(this);
    list_->setTextElideMode(Qt::ElideRight);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    listLayout->addWidget(list_);
    outer->addLayout(listLayout);

    ocrPane_ = new QWidget(this);
    ocrPane_->setObjectName("quickClipboardOcrPane");
    ocrPane_->setAttribute(Qt::WA_TranslucentBackground);
    auto *ocrLayout = new QVBoxLayout(ocrPane_);
    ocrLayout->setContentsMargins(12, 7, 12, 9);
    ocrLayout->setSpacing(4);
    auto *ocrBar = new QHBoxLayout;
    ocrBar->setContentsMargins(0, 0, 0, 0);
    ocrBar->setSpacing(8);
    ocrCaption_ = new QLabel(QStringLiteral("本次识字 · 已自动复制"), ocrPane_);
    ocrCaption_->setObjectName("quickClipboardOcrCaption");
    UiTheme::setRole(ocrCaption_, "muted");
    auto *ocrHint = new QLabel(QStringLiteral("F6 切焦点"), ocrPane_);
    ocrHint->setObjectName("quickClipboardOcrHint");
    UiTheme::setRole(ocrHint, "muted");
    ocrBar->addWidget(ocrCaption_, 1);
    ocrBar->addWidget(ocrHint);
    ocrLayout->addLayout(ocrBar);
    result_ = new QPlainTextEdit(ocrPane_);
    result_->setObjectName("quickClipboardResult");
    result_->setAccessibleName(QStringLiteral("本次识字结果"));
    result_->setReadOnly(true);
    result_->setFrameShape(QFrame::NoFrame);
    result_->document()->setDocumentMargin(2);
    result_->hide();
    ocrLayout->addWidget(result_);
    ocrPane_->hide();
    outer->addWidget(ocrPane_);

    error_ = new QLabel(this);
    error_->setObjectName("quickClipboardError");
    error_->setTextFormat(Qt::PlainText);
    error_->setWordWrap(true);
    UiTheme::setRole(error_, "error");
    error_->hide();
    outer->addWidget(error_);

    connect(list_, &QListWidget::currentRowChanged, this, [this] { updateOcrPaneVisibility(); });
    connect(list_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        QTimer::singleShot(0, this, &QuickClipboard::loadVisibleThumbnail);
    });
    connect(new QShortcut(QKeySequence(Qt::Key_Tab), this), &QShortcut::activated, this, [this] { cycleTab(1); });
    connect(new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Tab), this), &QShortcut::activated, this, [this] { cycleTab(-1); });
    connect(new QShortcut(QKeySequence(Qt::Key_F6), this), &QShortcut::activated, this, [this] {
        if (!ocrPane_->isVisible()) return;
        if (result_->hasFocus()) list_->setFocus();
        else result_->setFocus();
    });
    for (int row = 0; row < 9; ++row) {
        const QKeySequence binding(QKeyCombination(Qt::AltModifier, Qt::Key(Qt::Key_1 + row)));
        connect(new QShortcut(binding, this), &QShortcut::activated, this, [this, row] {
            if (row >= list_->count()) return;
            list_->setCurrentRow(row);
            copyCurrent();
        });
    }
    connect(list_, &QListWidget::itemClicked, this, &QuickClipboard::copyCurrent);
    for (auto key : {Qt::Key_Return, Qt::Key_Enter})
        connect(new QShortcut(QKeySequence(key), this), &QShortcut::activated, this, &QuickClipboard::copyCurrent);
    connect(&monitor_, &ClipboardMonitor::recorded, this, [this] {
        if (!isVisible()) return;
        const quint64 generation = refreshGeneration_;
        QTimer::singleShot(0, this, [this, generation] {
            if (!isVisible() || generation != refreshGeneration_) return;
            refresh(true);
            fitAt(geometry().topLeft() + QPoint(ShadowLeft, ShadowTop), true);
        });
    });

    unfocusedWatcher_ = new QTimer(this);
    unfocusedWatcher_->setInterval(40);
    connect(unfocusedWatcher_, &QTimer::timeout, this, &QuickClipboard::checkUnfocusedDismiss);
}

QuickClipboard::~QuickClipboard()
{
    if (thumbnailFuture_.isRunning()) thumbnailFuture_.waitForFinished();
}

QString QuickClipboard::currentTabName() const
{
    return tabs_.value(tabIndex_).name;
}

QRect QuickClipboard::cardRect() const
{
    return rect().adjusted(ShadowLeft, ShadowTop, -ShadowRight, -ShadowBottom);
}

void QuickClipboard::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRectF card = QRectF(cardRect());
    const qreal radius = cardRadius();
    const bool dark = UiTheme::Surface.lightness() < 128;

    // Soft multi-pass ambient shadow within the outer transparent margin.
    struct ShadowLayer { qreal spread; qreal yOffset; int lightAlpha; int darkAlpha; };
    const ShadowLayer layers[] = {
        {7.0, 3.0, 4, 10},
        {5.0, 2.5, 7, 18},
        {3.0, 1.5, 11, 28},
        {1.0, 1.0, 16, 40},
    };
    painter.setPen(Qt::NoPen);
    for (const auto &layer : layers) {
        QColor shade = dark ? QColor(0, 0, 0) : QColor(15, 23, 42);
        shade.setAlpha(dark ? layer.darkAlpha : layer.lightAlpha);
        painter.setBrush(shade);
        const QRectF shadowRect = card.adjusted(-layer.spread, -layer.spread + layer.yOffset,
                                                layer.spread, layer.spread + layer.yOffset);
        painter.drawRoundedRect(shadowRect, radius + layer.spread * 0.5, radius + layer.spread * 0.5);
    }

    QPainterPath cardPath;
    cardPath.addRoundedRect(card, radius, radius);
    painter.fillPath(cardPath, UiTheme::Surface);

    // Clip section fills (header tint and OCR preview pane) strictly to the rounded card.
    painter.save();
    painter.setClipPath(cardPath);
    const QRectF headerArea(card.left(), card.top(), card.width(), header_->height());
    painter.fillRect(headerArea, UiTheme::Header);
    painter.setPen(QPen(UiTheme::Border, 1.0));
    painter.drawLine(QPointF(card.left(), headerArea.bottom() - 0.5),
                     QPointF(card.right(), headerArea.bottom() - 0.5));

    if (ocrPane_->isVisible()) {
        const QRect ocrGeo = ocrPane_->geometry();
        const QRectF ocrArea(card.left(), ocrGeo.top(), card.width(), card.bottom() - ocrGeo.top());
        painter.fillRect(ocrArea, UiTheme::IndexSurface);
        painter.setPen(QPen(UiTheme::Border, 1.0));
        painter.drawLine(QPointF(card.left(), ocrGeo.top() + 0.5),
                         QPointF(card.right(), ocrGeo.top() + 0.5));
    }
    painter.restore();

    // Crisp outer rim.
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(UiTheme::ControlBorder, dark ? 150 : 175), 1.0));
    painter.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    if (dark) {
        painter.setPen(QPen(QColor(255, 255, 255, 16), 1.0));
        painter.drawRoundedRect(card.adjusted(1.5, 1.5, -1.5, -1.5), qMax(0.0, radius - 1.0), qMax(0.0, radius - 1.0));
    }
}

void QuickClipboard::openAtCursor(const QString &recognizedText, int historyId, const QString &notice, bool copied)
{
    ++refreshGeneration_;
    if (unfocusedWatcher_) unfocusedWatcher_->stop();
    static_cast<QuickClipboardHeader *>(header_)->resetWheel();
    recognizedText_ = recognizedText;
    recognizedId_ = historyId;
    notice_ = notice;
    ocrCaption_->setText(copied ? QStringLiteral("本次识字 · 已自动复制") : QStringLiteral("本次识字 · 未复制到剪贴板"));
    result_->setPlainText(recognizedText);
    list_->setIconSize(iconSlotSize());
    QString error;
    tabs_ = database_.clipboardTabs(&error);
    if (!error.isEmpty()) notice_ = error;
    tabIndex_ = 0;
    for (int index = 0; index < tabs_.size(); ++index) {
        if (tabs_.at(index).history) {
            tabIndex_ = index;
            break;
        }
    }
    const QPoint cursor = QCursor::pos();
    if (auto *targetScreen = QGuiApplication::screenAt(cursor)) setScreen(targetScreen);
    refresh();
    fitAt(cursor, false);
    show();
    fitAt(cursor, false);
    WindowActivation::activate(this);
    list_->setFocus();
    armUnfocusedDismiss(refreshGeneration_);
}

void QuickClipboard::syncHeader()
{
    const auto tab = tabs_.value(tabIndex_);
    static_cast<QuickClipboardHeader *>(header_)->updateState(tab.name, tab.history, tabIndex_, tabs_.size());
    setWindowTitle(tabs_.size() > 1 && !tab.name.isEmpty()
                       ? tab.name + QStringLiteral(" · ") + PickerTitle
                       : PickerTitle);
}

void QuickClipboard::updateOcrPaneVisibility()
{
    const auto *item = list_->currentItem();
    const bool visible = item && item->data(OcrRole).toBool();
    const bool changed = visible != !ocrPane_->isHidden();
    ocrPane_->setVisible(visible);
    result_->setVisible(visible);
    if (changed && isVisible()) {
        fitAt(geometry().topLeft() + QPoint(ShadowLeft, ShadowTop), true);
        update();
    }
}

void QuickClipboard::fitAt(const QPoint &anchor, bool anchorIsCardTopLeft)
{
    list_->ensurePolished();
    const int rowHeight = listRowHeight();
    const int visibleRows = list_->count() ? qMin(list_->count(), 8) : 2;
    list_->setFixedHeight(visibleRows * rowHeight);
    if (!ocrPane_->isHidden()) {
        result_->ensurePolished();
        const auto margins = ocrPane_->layout()->contentsMargins();
        result_->setFixedHeight(ocrResultHeight(result_, CardWidth - margins.left() - margins.right()));
        ocrPane_->layout()->activate();
    }
    // Refresh the window's minimum size before shrinking it. The layout also measures wrapped errors.
    layout()->activate();
    const int totalWidth = CardWidth + ShadowLeft + ShadowRight;
    const int totalHeight = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(totalWidth) : sizeHint().height();
    resize(totalWidth, totalHeight);

    auto *targetScreen = QGuiApplication::screenAt(anchor);
    if (!targetScreen) targetScreen = screen();
    if (!targetScreen) targetScreen = QGuiApplication::primaryScreen();
    if (targetScreen) {
        setScreen(targetScreen);
        const auto area = targetScreen->availableGeometry().adjusted(4, 4, -4, -4);
        const int cardX = qBound(area.left(), anchor.x(), qMax(area.left(), area.right() + 1 - CardWidth));
        const int cardY = qBound(area.top(), anchor.y(), qMax(area.top(), area.bottom() + 1 - cardRect().height()));
        move(cardX - ShadowLeft, cardY - ShadowTop);
    } else if (anchorIsCardTopLeft) {
        move(anchor.x() - ShadowLeft, anchor.y() - ShadowTop);
    }
}

void QuickClipboard::selectTab(int index)
{
    if (tabs_.isEmpty()) return;
    index = qBound(0, index, tabs_.size() - 1);
    if (index != tabIndex_) {
        tabIndex_ = index;
        refresh();
        fitAt(geometry().topLeft() + QPoint(ShadowLeft, ShadowTop), true);
    } else {
        syncHeader();
    }
    list_->setFocus();
}

void QuickClipboard::cycleTab(int step)
{
    const auto count = tabs_.size();
    if (count == 0) return;
    const auto offset = step % count;
    selectTab((tabIndex_ + count + offset) % count);
}

void QuickClipboard::refresh(bool keepSelection)
{
    const int previous = list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toInt() : 0;
    list_->clear();
    syncHeader();
    QString error;
    const auto tab = tabs_.value(tabIndex_);
    const auto items = tab.id ? database_.clipboardItems(tab.id, -1, {}, &error, ResultLimit)
                              : QList<AppDatabase::ClipboardItem>{};
    list_->setAccessibleName(tab.name + QStringLiteral(" 剪贴板条目"));
    int row = 0;
    const auto addEntry = [this](const QIcon &icon, const QString &title, int id) {
        auto *entry = new QListWidgetItem(icon, title, list_);
        entry->setData(Qt::UserRole, id);
        return entry;
    };
    const bool showResult = openedFromOcr() && (tab.history || tabs_.isEmpty());
    if (showResult) {
        auto *entry = addEntry(UiTheme::icon("note"), recognizedText_.left(240).simplified(), recognizedId_);
        entry->setData(OcrRole, true);
    }
    for (const auto &item : items) {
        if (showResult && item.id == recognizedId_) continue;
        if (list_->count() == ResultLimit) break;
        QString title = item.title.isEmpty() ? item.text.simplified() : item.title;
        if (title.isEmpty()) {
            title = ClipboardContent::kindName(item.kind);
            if (item.createdAt.isValid())
                title += QStringLiteral(" · ") + item.createdAt.toLocalTime().toString("MM-dd HH:mm");
        }
        const auto icon = item.kind == "image" ? "picture" : item.kind == "files" ? "files" : "note";
        auto *entry = addEntry(UiTheme::icon(icon), title, item.id);
        if (item.kind == "image") {
            const auto targetSize = list_->iconSize() * devicePixelRatioF();
            if (const auto *cached = thumbnailCache_.object(item.id); cached && cached->pixelSize == targetSize) {
                entry->setIcon(cached->icon);
                entry->setData(ThumbnailLoadedRole, true);
                entry->setData(ThumbnailPendingRole, false);
            } else {
                entry->setData(ThumbnailPendingRole, true);
            }
        } else {
            entry->setData(ThumbnailPendingRole, false);
        }
        entry->setToolTip(Qt::convertFromPlainText(item.text.isEmpty() ? title : item.text));
        if (keepSelection && item.id == previous) row = list_->row(entry);
    }
    list_->setCurrentRow(row);
    updateOcrPaneVisibility();
    error_->setText(error.isEmpty() ? notice_ : error);
    error_->setVisible(!error_->text().isEmpty());
    EmptyViewHint::update(list_, list_->count() || !error_->text().isEmpty() ? QString() : QStringLiteral("暂无条目"));
    QTimer::singleShot(0, this, &QuickClipboard::loadVisibleThumbnail);
    update();
}

void QuickClipboard::loadVisibleThumbnail()
{
    if (!isVisible() || loadingThumbnail_) return;
    const auto size = list_->iconSize() * devicePixelRatioF();
    for (int row = 0; row < list_->count(); ++row) {
        auto *entry = list_->item(row);
        if (!entry->data(ThumbnailPendingRole).toBool()
            || !list_->visualItemRect(entry).intersects(list_->viewport()->rect())) continue;
        entry->setData(ThumbnailPendingRole, false);
        const int itemId = entry->data(Qt::UserRole).toInt();
        if (const auto *cached = thumbnailCache_.object(itemId); cached && cached->pixelSize == size) {
            entry->setData(ThumbnailLoadedRole, true);
            entry->setIcon(cached->icon);
            continue;
        }
        loadingThumbnail_ = true;
        const QPersistentModelIndex index(list_->model()->index(row, 0));
        const auto payload = database_.clipboardItem(itemId).payload;
        thumbnailFuture_ = QtConcurrent::run([payload, size] {
            try {
                return ClipboardContent::previewImage(payload, size);
            } catch (...) {
                return QImage{};
            }
        });
        thumbnailFuture_.then(this, [this, index, itemId, size](const QImage &image) {
            if (!image.isNull()) {
                const QIcon icon(QPixmap::fromImage(image));
                thumbnailCache_.insert(itemId, new CachedThumbnail{size, icon});
                if (index.isValid()) {
                    list_->model()->setData(index, true, ThumbnailLoadedRole);
                    list_->model()->setData(index, icon, Qt::DecorationRole);
                }
            }
            loadingThumbnail_ = false;
            loadVisibleThumbnail();
        });
        break;
    }
}

void QuickClipboard::hideEvent(QHideEvent *event)
{
    QDialog::hideEvent(event);
    if (unfocusedWatcher_) unfocusedWatcher_->stop();
    static_cast<QuickClipboardHeader *>(header_)->resetWheel();
    recognizedText_.clear();
    recognizedId_ = 0;
    notice_.clear();
    result_->clear();
    result_->hide();
    ocrPane_->hide();
    list_->clear();
    emit dismissed();
}

void QuickClipboard::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::ActivationChange) {
        if (isActiveWindow()) {
            if (unfocusedWatcher_) unfocusedWatcher_->stop();
        } else if (isVisible()) {
            hide();
        }
    }
}

void QuickClipboard::armUnfocusedDismiss(quint64 generation)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() != QStringLiteral("windows")) return;
    QTimer::singleShot(60, this, [this, generation] {
        if (generation != refreshGeneration_ || !isVisible() || isActiveWindow()) return;
        unfocusedInitialForeground_ = reinterpret_cast<quintptr>(GetForegroundWindow());
        unfocusedPointerDown_ = ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)
                                  | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) != 0;
        unfocusedEscapeDown_ = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (unfocusedWatcher_) unfocusedWatcher_->start();
    });
#else
    Q_UNUSED(generation);
#endif
}

void QuickClipboard::checkUnfocusedDismiss()
{
#ifdef Q_OS_WIN
    if (!isVisible() || isActiveWindow()) {
        if (unfocusedWatcher_) unfocusedWatcher_->stop();
        return;
    }
    const HWND foreground = GetForegroundWindow();
    const HWND own = reinterpret_cast<HWND>(effectiveWinId());
    if (foreground && foreground != own
        && reinterpret_cast<quintptr>(foreground) != unfocusedInitialForeground_) {
        hide();
        return;
    }
    const bool escDown = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if (escDown && !unfocusedEscapeDown_) {
        hide();
        return;
    }
    unfocusedEscapeDown_ = escDown;
    const bool pointerDown = ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)
                               | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) != 0;
    if (pointerDown && !unfocusedPointerDown_ && !frameGeometry().contains(QCursor::pos())) {
        hide();
        return;
    }
    unfocusedPointerDown_ = pointerDown;
#endif
}

bool QuickClipboard::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize)
        QTimer::singleShot(0, this, &QuickClipboard::loadVisibleThumbnail);
    return QDialog::eventFilter(watched, event);
}

void QuickClipboard::copyCurrent()
{
    if (result_->hasFocus() && result_->textCursor().hasSelection()) {
        QString selected = result_->textCursor().selectedText();
        selected.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        if (!selected.trimmed().isEmpty()) {
            QString error;
            quint32 sequence = 0;
            if (!monitor_.copyText(selected, &error, &sequence)) {
                error_->setText(error);
                error_->show();
                fitAt(geometry().topLeft() + QPoint(ShadowLeft, ShadowTop), true);
                return;
            }
            emit copied(sequence);
            return;
        }
    }
    const auto *item = list_->currentItem();
    if (!item) return;
    QString error;
    quint32 sequence = 0;
    const bool copiedOk = item->data(OcrRole).toBool()
        ? monitor_.copyText(recognizedText_, &error, &sequence, recognizedId_ ? nullptr : &recognizedId_)
        : monitor_.copyItem(item->data(Qt::UserRole).toInt(), &error, &sequence);
    if (!copiedOk) {
        error_->setText(error);
        error_->show();
        fitAt(geometry().topLeft() + QPoint(ShadowLeft, ShadowTop), true);
        return;
    }
    emit copied(sequence);
}
