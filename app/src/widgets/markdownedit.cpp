#include "markdownedit.h"
#include "mathpreview.h"
#include "recordimagestore.h"
#include "textcolortoolbar.h"
#include "textlayoutguard.h"
#include "ui/theme.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTextLayout>
#include <QTextTable>
#include <QToolButton>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
const QString RecordImageMimeType = QStringLiteral("application/x-orchestrate-record-image-md");
constexpr qreal HandleVisualSize = 8.0;
constexpr qreal HandleHitHalf = 7.0;

QString altFromFilePath(const QString &filePath)
{
    QString base = QFileInfo(filePath).completeBaseName().trimmed();
    base.remove(QLatin1Char('['));
    base.remove(QLatin1Char(']'));
    base.remove(QLatin1Char('\r'));
    base.remove(QLatin1Char('\n'));
    return base.isEmpty() ? QStringLiteral("图片") : base.left(64);
}

QString sanitizeExportBaseName(QString name)
{
    static const QString illegal = QStringLiteral("\\/:*?\"<>|");
    for (int i = 0; i < name.size(); ++i) {
        const QChar ch = name.at(i);
        if (illegal.contains(ch) || ch.unicode() < 32) name[i] = QLatin1Char('_');
    }
    name = name.trimmed();
    while (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' '))) name.chop(1);
    return name.isEmpty() ? QStringLiteral("image") : name.left(64);
}

bool shouldPasteImage(const QMimeData *data)
{
    if (!data) return false;
    if (data->hasFormat(RecordImageMimeType)) return true;
    if (data->hasUrls()) {
        for (const auto &url : data->urls()) {
            if (url.isLocalFile() && RecordImageStore::isSupportedImageFile(url.toLocalFile())) return true;
        }
    }
    if (!RecordImageStore::hasImageMimeData(data)) return false;
    if (!data->hasText()) return true;
    const QString trimmed = data->text().trimmed();
    if (trimmed.isEmpty()) return true;
    // Browsers sometimes put an image URL alongside image/png when copying an image,
    // whereas Excel/WPS/Word put actual cell/document text alongside a preview CF_DIB bitmap.
    if (!trimmed.contains(QLatin1Char('\n')) && !trimmed.contains(QLatin1Char('\t')) && !trimmed.contains(QLatin1Char(' '))) {
        const QUrl url(trimmed);
        if (url.isValid() && (url.scheme() == QStringLiteral("http") || url.scheme() == QStringLiteral("https")
                              || url.scheme() == QStringLiteral("file") || url.scheme() == QStringLiteral("data"))) {
            return true;
        }
    }
    return false;
}

void applyMinimalDiff(QPlainTextEdit *source, const QString &before, const QString &after)
{
    int cp = 0;
    const int minLen = qMin(int(before.size()), int(after.size()));
    while (cp < minLen && before.at(cp) == after.at(cp)) ++cp;
    int cs = 0;
    while (cs < minLen - cp && before.at(before.size() - 1 - cs) == after.at(after.size() - 1 - cs)) ++cs;
    const int removeLen = int(before.size()) - cp - cs;
    const QString insertText = after.mid(cp, int(after.size()) - cp - cs);
    if (removeLen == 0 && insertText.isEmpty()) return;

    auto cursor = source->textCursor();
    cursor.beginEditBlock();
    cursor.setPosition(cp);
    cursor.setPosition(cp + removeLen, QTextCursor::KeepAnchor);
    TextLayoutGuard::prepareInsertion(source, cursor, insertText);
    cursor.insertText(insertText);
    cursor.endEditBlock();
}
} // namespace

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

MarkdownEdit::MarkdownEdit(QPlainTextEdit *source, QWidget *parent)
    : QTextEdit(parent), source_(source), math_(new MathPreview(this)),
      imageHandler_(new RecordImageHandler(this))
{
    setAcceptRichText(false);
    setAcceptDrops(false); // Enabled automatically when an image store is attached.
    setUndoRedoEnabled(false);
    viewport()->setMouseTracking(true);
    document()->documentLayout()->registerHandler(MarkdownText::ImageObjectType, imageHandler_);

    refreshTimer_.setSingleShot(true);
    connect(&refreshTimer_, &QTimer::timeout, this, &MarkdownEdit::refresh);
    imageStatusTimer_.setSingleShot(true);
    connect(&imageStatusTimer_, &QTimer::timeout, this, [this] { emit imageStatusChanged({}); });
    autoScrollTimer_.setInterval(30);
    connect(&autoScrollTimer_, &QTimer::timeout, this, &MarkdownEdit::onDragAutoScroll);

    connect(document(), &QTextDocument::contentsChange, this, &MarkdownEdit::changed);
    connect(this, &QTextEdit::cursorPositionChanged, this, &MarkdownEdit::rememberCursor);
    connect(this, &QTextEdit::selectionChanged, this, &MarkdownEdit::rememberCursor);
    connect(source_, &QPlainTextEdit::textChanged, this, &MarkdownEdit::syncSource);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        updateFloatingToolbars();
        viewport()->update();
    });
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        updateFloatingToolbars();
        viewport()->update();
    });
    connect(math_, &MathPreview::ready, this, [this] {
        // Only blocks containing formulas need rebuilding when results arrive.
        for (int i = 0; i < blocks_.size(); ++i)
            if (!MathText::spans(blocks_[i].text).isEmpty()) rendered_[i].key.clear();
        if (isVisible() || isReadOnly()) refreshTimer_.start(0);
        updateMathStatus();
    });
    syncSource();
}

MarkdownEdit::~MarkdownEdit()
{
    if (colorToolbar_) colorToolbar_->deleteLater();
    if (imageToolbar_) imageToolbar_->deleteLater();
}

void MarkdownEdit::setReading(bool reading)
{
    if (isReadOnly() == reading) return;
    setReadOnly(reading);
    setAcceptDrops(!reading && imageStore_ != nullptr);
    if (reading) {
        clearImageSelection();
        hideFloatingToolbars();
    }
    refresh();
}

void MarkdownEdit::setImageStore(RecordImageStore *store)
{
    if (imageStore_ == store) return;
    imageStore_ = store;
    imageHandler_->setStore(store);
    setAcceptDrops(!isReadOnly() && store != nullptr);
    force_ = true;
    if (isVisible() || isReadOnly()) refreshTimer_.start(0);
}

RecordImageStore *MarkdownEdit::imageStore() const
{
    return imageStore_;
}

void MarkdownEdit::setBaseFont(const QFont &font)
{
    if (this->font() == font && !force_) return;
    updating_ = true;
    setFont(font); document()->setDefaultFont(font);
    updating_ = false;
    force_ = true; refresh();
}

void MarkdownEdit::syncSource()
{
    if (updating_) return;
    const auto cursor = source_->textCursor();
    position_ = cursor.position(); anchor_ = cursor.anchor();
    if (isVisible() || isReadOnly()) refreshTimer_.start(0);
}

int MarkdownEdit::sourcePosition(int p) const
{
    if (blocks_.isEmpty()) return 0;
    auto it = std::upper_bound(offsets_.begin(), offsets_.end(), p);
    const int index = qMax(0, int(it - offsets_.begin()) - 1);
    const auto &map = rendered_[index].sourcePositions;
    return blocks_[index].start + map[qBound(0, p - offsets_[index], int(map.size()) - 1)];
}

int MarkdownEdit::viewPosition(int p) const
{
    if (blocks_.isEmpty()) return 0;
    int index = 0;
    while (index + 1 < blocks_.size() && blocks_[index + 1].start <= p) ++index;
    const auto &map = rendered_[index].sourcePositions;
    const int local = p - blocks_[index].start;
    auto found = std::lower_bound(map.begin(), map.end(), local);
    return offsets_[index] + qMin(int(found - map.begin()), int(map.size()) - 1);
}

void MarkdownEdit::setSourceCursor(int position, int anchor)
{
    position_ = qBound(0, position, int(source_->toPlainText().size()));
    anchor_ = anchor < 0 ? position_ : qBound(0, anchor, int(source_->toPlainText().size()));
    cursorActivated_ = true;
    clearImageSelection();
    refresh();
}

void MarkdownEdit::resetCursorActivation()
{
    cursorActivated_ = false;
    clearImageSelection();
    if (isVisible() || isReadOnly()) refresh();
}

void MarkdownEdit::activateCursor()
{
    if (cursorActivated_ || isReadOnly()) return;
    // The first visible heading character maps past its hidden Markdown prefix.
    rememberCursor();
    cursorActivated_ = true;
}

void MarkdownEdit::rememberCursor()
{
    if (updating_ || composing_ || snapshot_ != source_->toPlainText()) return;
    const auto cursor = textCursor();
    position_ = sourcePosition(cursor.position()); anchor_ = sourcePosition(cursor.anchor());
    if (cursor.hasSelection()) {
        if (cursor.position() == 0) position_ = 0;
        if (cursor.anchor() == 0) anchor_ = 0;
        if (cursor.position() == document()->characterCount() - 1) position_ = int(snapshot_.size());
        if (cursor.anchor() == document()->characterCount() - 1) anchor_ = int(snapshot_.size());
    }
    if (!isReadOnly()) {
        cursorActivated_ = true;
        refreshTimer_.start(0);
    }
    updateFloatingToolbars();
}

void MarkdownEdit::refresh()
{
    if (updating_ || composing_ || selecting_ || dragMode_ == DragMode::Resizing) return;
    refreshTimer_.stop();
    const QString text = source_->toPlainText();
    const int topSource = sourcePosition(cursorForPosition(QPoint(0, 0)).position());
    const int topOffset = cursorRect(cursorForPosition(QPoint(0, 0))).top();
    const auto next = MarkdownText::parse(text);
    const qreal viewportW = viewport()->width() > 60 ? qreal(viewport()->width()) : 640.0;
    const int vwBucket = int(std::round(viewportW));
    lastViewportWidth_ = viewport()->width();

    QVector<MarkdownText::Rendered> presentation;
    presentation.reserve(next.size());
    // Match the unchanged tail as well as the prefix, so edits don't invalidate
    // the rest of a long note merely because its absolute offsets moved.
    int commonPrefix = 0, commonSuffix = 0;
    while (commonPrefix < blocks_.size() && commonPrefix < next.size()
        && blocks_[commonPrefix].text == next[commonPrefix].text && blocks_[commonPrefix].kind == next[commonPrefix].kind) ++commonPrefix;
    while (commonSuffix < blocks_.size() - commonPrefix && commonSuffix < next.size() - commonPrefix
        && blocks_[blocks_.size() - 1 - commonSuffix].text == next[next.size() - 1 - commonSuffix].text
        && blocks_[blocks_.size() - 1 - commonSuffix].kind == next[next.size() - 1 - commonSuffix].kind) ++commonSuffix;
    math_->request(text, font().pointSizeF() * logicalDpiY() / 72.0);
    renderedCount_ = 0;
    for (int i = 0; i < next.size(); ++i) {
        const auto &b = next[i];
        int start = -1, end = -1;
        const int low = qMin(position_, anchor_), high = qMax(position_, anchor_);
        if (!isReadOnly() && cursorActivated_ && high >= b.start && low <= b.start + int(b.text.size())) {
            start = qMax(0, low - b.start); end = qMin(int(b.text.size()), high - b.start);
        }
        const QString key = MarkdownText::cacheKey(b, start, end, vwBucket);
        const int old = i < commonPrefix ? i : i >= next.size() - commonSuffix ? i + int(blocks_.size()) - int(next.size()) : -1;
        if (!force_ && old >= 0 && rendered_[old].key == key) presentation.append(rendered_[old]);
        else {
            presentation.append(MarkdownText::render(b, font(), math_->images(), start, end,
                                                     devicePixelRatioF(), imageStore_, viewportW));
            ++renderedCount_;
        }
    }
    int prefix = 0, suffix = 0;
    if (!force_) {
        while (prefix < rendered_.size() && prefix < presentation.size() && rendered_[prefix].key == presentation[prefix].key) ++prefix;
        while (suffix < rendered_.size() - prefix && suffix < presentation.size() - prefix
            && rendered_[rendered_.size() - 1 - suffix].key == presentation[presentation.size() - 1 - suffix].key) ++suffix;
    }
    const bool documentChanged = (prefix != presentation.size() || prefix != rendered_.size());
    if (documentChanged && suffix > 0) {
        // Avoid patching directly against a QTextTable frame start boundary.
        const int oldSuffixIdx = int(rendered_.size()) - suffix;
        if (oldSuffixIdx >= 0 && oldSuffixIdx < blocks_.size() && blocks_[oldSuffixIdx].kind == MarkdownText::Kind::Table) {
            --suffix;
        }
    }
    updating_ = true;
    const bool longLine = TextLayoutGuard::hasLongLine(text);
    // Do not enable wrapping on the old, potentially enormous document when
    // undoing a paste or loading a shorter note.
    if (longLine) setLineWrapMode(QTextEdit::NoWrap);
    if (documentChanged) {
        QTextCursor patch(document());
        QTextCharFormat baseChar;
        baseChar.setFont(font());
        const int oldMidCount = int(rendered_.size()) - prefix - suffix;
        const int newMidCount = int(presentation.size()) - prefix - suffix;
        const int docEnd = document()->characterCount() - 1;

        if (prefix == 0 && suffix == 0) {
            patch.setPosition(0);
            patch.setPosition(docEnd, QTextCursor::KeepAnchor);
            patch.removeSelectedText();
            for (int i = 0; i < presentation.size(); ++i) {
                if (i > 0) patch.insertBlock(presentation[i].firstBlockFormat, baseChar);
                else { patch.setBlockFormat(presentation[i].firstBlockFormat); patch.setBlockCharFormat(baseChar); }
                patch.insertFragment(presentation[i].fragment);
            }
        } else if (suffix == 0) {
            if (oldMidCount > 0) {
                const int begin = qMax(0, offsets_[prefix] - 1);
                patch.setPosition(begin);
                patch.setPosition(docEnd, QTextCursor::KeepAnchor);
                patch.removeSelectedText();
            } else {
                patch.setPosition(docEnd);
            }
            for (int i = prefix; i < presentation.size(); ++i) {
                patch.insertBlock(presentation[i].firstBlockFormat, baseChar);
                patch.insertFragment(presentation[i].fragment);
            }
        } else {
            const int begin = offsets_[prefix];
            const int finish = offsets_[rendered_.size() - suffix];
            patch.setPosition(begin);
            patch.setPosition(finish, QTextCursor::KeepAnchor);
            patch.removeSelectedText();
            const int suffixStart = int(presentation.size()) - suffix;
            if (newMidCount > 0) {
                for (int i = prefix; i < suffixStart; ++i) {
                    if (i > prefix) patch.insertBlock(presentation[i].firstBlockFormat, baseChar);
                    else { patch.setBlockFormat(presentation[i].firstBlockFormat); patch.setBlockCharFormat(baseChar); }
                    patch.insertFragment(presentation[i].fragment);
                }
                patch.insertBlock(presentation[suffixStart].firstBlockFormat, baseChar);
            } else {
                patch.setBlockFormat(presentation[suffixStart].firstBlockFormat);
                patch.setBlockCharFormat(baseChar);
            }
        }
    }
    blocks_ = next; rendered_ = presentation; snapshot_ = text;
    offsets_.clear(); int pos = 0;
    for (const auto &r : rendered_) { offsets_.append(pos); pos += r.length() + 1; }
    force_ = false;
    if (!longLine) setLineWrapMode(QTextEdit::WidgetWidth);
    auto cursor = textCursor();
    cursor.setPosition(qBound(0, viewPosition(anchor_), document()->characterCount() - 1));
    cursor.setPosition(qBound(0, viewPosition(position_), document()->characterCount() - 1), QTextCursor::KeepAnchor);
    setTextCursor(cursor);
    QTextCursor top(document()); top.setPosition(qBound(0, viewPosition(topSource), document()->characterCount() - 1));
    verticalScrollBar()->setValue(verticalScrollBar()->value() + cursorRect(top).top() - topOffset);
    updating_ = false;

    if (selectedImageSourceStart_ >= 0 && !findSelectedImage(nullptr)) {
        selectedImageSourceStart_ = -1;
        setCursorWidth(1);
    }
    updateMathStatus();
    updateFloatingToolbars();
    viewport()->update();
}

void MarkdownEdit::updateMathStatus()
{
    if (math_->pending()) { emit mathStatusChanged(QStringLiteral("公式排版中…")); return; }
    const auto text = source_->toPlainText();
    for (const auto &span : MathText::spans(text)) if (!math_->images().contains(text.mid(span.start, span.length))) {
        emit mathStatusChanged(QStringLiteral("部分公式暂未渲染，已保留原文")); return;
    }
    emit mathStatusChanged({});
}

void MarkdownEdit::showImageStatus(const QString &message)
{
    emit imageStatusChanged(message);
    if (!message.isEmpty()) imageStatusTimer_.start(4500);
    else imageStatusTimer_.stop();
}

void MarkdownEdit::changed(int position, int removed, int added)
{
    if (updating_ || isReadOnly()) return;
    cursorActivated_ = true;
    const int start = sourcePosition(position), end = sourcePosition(position + removed);
    QTextCursor addedText(document());
    addedText.setPosition(position); addedText.setPosition(position + added, QTextCursor::KeepAnchor);
    QString value = addedText.selectedText(); value.replace(QChar::ParagraphSeparator, '\n');
    updating_ = true;
    auto cursor = source_->textCursor();
    cursor.setPosition(start); cursor.setPosition(end, QTextCursor::KeepAnchor);
    TextLayoutGuard::prepareInsertion(source_, cursor, value);
    cursor.insertText(value); source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false;
    // Qt has already changed the live document. Restore its affected segment
    // before the next projection diff, while keeping IME preedit undisturbed.
    force_ = true;
    refreshTimer_.start(0);
}

void MarkdownEdit::updateDragAutoScroll(const QPointF &viewportPos)
{
    constexpr qreal EdgeZone = 28.0;
    const qreal h = qreal(viewport()->height());
    if (viewportPos.y() < EdgeZone) {
        autoScrollDelta_ = -qMax(6, int((EdgeZone - viewportPos.y()) * 0.8));
        if (!autoScrollTimer_.isActive()) autoScrollTimer_.start();
    } else if (viewportPos.y() > h - EdgeZone) {
        autoScrollDelta_ = qMax(6, int((viewportPos.y() - (h - EdgeZone)) * 0.8));
        if (!autoScrollTimer_.isActive()) autoScrollTimer_.start();
    } else {
        stopDragAutoScroll();
    }
}

void MarkdownEdit::stopDragAutoScroll()
{
    autoScrollDelta_ = 0;
    if (autoScrollTimer_.isActive()) autoScrollTimer_.stop();
}

void MarkdownEdit::onDragAutoScroll()
{
    if (autoScrollDelta_ == 0 || (dragMode_ != DragMode::MovingImage && !externalFileDragActive_)) {
        stopDragAutoScroll();
        return;
    }
    auto *sb = verticalScrollBar();
    const int before = sb->value();
    sb->setValue(before + autoScrollDelta_);
    if (sb->value() == before) return;
    if (dragMode_ == DragMode::MovingImage) {
        computeImageDropTarget(dragCurrentPos_);
        viewport()->update();
    } else if (externalFileDragActive_) {
        qreal indicatorY = -1;
        if (computeBlockDropBoundary(externalDragPos_, nullptr, nullptr, &indicatorY)) {
            externalDropIndicatorY_ = indicatorY;
        }
        viewport()->update();
    }
}

void MarkdownEdit::replaceSource(int start, int length, const QString &text, bool preserveColorTags, bool stepBackOne)
{
    cursorActivated_ = true;
    updating_ = true;
    auto cursor = source_->textCursor();
    const QString before = source_->toPlainText();
    const int total = int(before.size());
    if (preserveColorTags && before.contains(QStringLiteral("{color:"))) {
        const auto res = MarkdownText::replacePreservingColorTags(before, start, length, text, true);
        if (res.replaceLength > 0 || !res.replacement.isEmpty()) {
            cursor.setPosition(qBound(0, res.replaceStart, total));
            cursor.setPosition(qBound(0, res.replaceStart + res.replaceLength, total), QTextCursor::KeepAnchor);
            TextLayoutGuard::prepareInsertion(source_, cursor, res.replacement);
            cursor.insertText(res.replacement);
        }
        const int finalPos = stepBackOne ? qMax(0, res.cursorPosition - 1) : res.cursorPosition;
        cursor.setPosition(qBound(0, finalPos, int(source_->toPlainText().size())));
    } else {
        cursor.setPosition(qBound(0, start, total));
        cursor.setPosition(qBound(0, start + length, total), QTextCursor::KeepAnchor);
        TextLayoutGuard::prepareInsertion(source_, cursor, text);
        cursor.insertText(text);
        int newPos = stepBackOne ? qMax(0, cursor.position() - 1) : cursor.position();
        const QString current = source_->toPlainText();
        const QString cleaned = MarkdownText::cleanupEmptyColorTags(current);
        if (cleaned != current) {
            const QString prefixClean = MarkdownText::cleanupEmptyColorTags(current.left(newPos));
            applyMinimalDiff(source_, current, cleaned);
            newPos = int(prefixClean.size());
        }
        cursor.setPosition(qBound(0, newPos, int(source_->toPlainText().size())));
    }
    source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false; refresh(); ensureCursorVisible();
}

void MarkdownEdit::editTextProtectingImages(int start, int length, QString value)
{
    value.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    value.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QString raw = source_->toPlainText();
    const int total = int(raw.size());
    int s = qBound(0, start, total);
    int e = qBound(s, start + qMax(0, length), total);
    bool stepBackOne = false;

    if (s == e) {
        if (!value.isEmpty()) {
            for (const auto &b : blocks_) {
                if (b.kind != MarkdownText::Kind::Image) continue;
                const int bStart = b.start;
                const int bEnd = b.start + int(b.text.size());
                if (s == bStart) {
                    if (value == QStringLiteral("\n")) {
                        // Pressing Enter before an image places the caret on the newly created blank line above it.
                        stepBackOne = true;
                    } else if (!value.endsWith(QLatin1Char('\n'))) {
                        value.append(QLatin1Char('\n'));
                        stepBackOne = true;
                    }
                    break;
                }
                if (s > bStart && s <= bEnd) {
                    s = e = bEnd;
                    if (!value.startsWith(QLatin1Char('\n'))) value.prepend(QLatin1Char('\n'));
                    break;
                }
            }
        }
    } else if (raw.contains(QStringLiteral("record-image:"))) {
        // Ensure deleting or replacing a selection never glues adjacent text onto a standalone image line.
        int prefixLineStart = (s > 0) ? raw.lastIndexOf(QLatin1Char('\n'), s - 1) : -1;
        prefixLineStart = (prefixLineStart >= 0) ? prefixLineStart + 1 : 0;
        const QString prefixLine = raw.mid(prefixLineStart, s - prefixLineStart);
        const bool prefixIsImage = MarkdownText::parseStandaloneImage(prefixLine, nullptr);
        const bool prefixHasText = !prefixLine.trimmed().isEmpty();

        int suffixLineEnd = raw.indexOf(QLatin1Char('\n'), e);
        if (suffixLineEnd < 0) suffixLineEnd = total;
        const QString suffixLine = raw.mid(e, suffixLineEnd - e);
        const bool suffixIsImage = MarkdownText::parseStandaloneImage(suffixLine, nullptr);
        const bool suffixHasText = !suffixLine.trimmed().isEmpty();

        if (value.isEmpty()) {
            if (prefixIsImage && suffixHasText) {
                value = QStringLiteral("\n");
            } else if (prefixHasText && suffixIsImage) {
                value = QStringLiteral("\n");
                stepBackOne = true;
            }
        } else {
            if (prefixIsImage && !value.startsWith(QLatin1Char('\n'))) {
                value.prepend(QLatin1Char('\n'));
            }
            if (suffixIsImage && !value.endsWith(QLatin1Char('\n'))) {
                value.append(QLatin1Char('\n'));
                stepBackOne = true;
            }
        }
    }

    replaceSource(s, e - s, value, true, stepBackOne);
}

void MarkdownEdit::applyColorToSelection(MarkdownText::TextColor color)
{
    if (isReadOnly() || position_ == anchor_) return;
    clearImageSelection();
    cursorActivated_ = true;
    const QString current = source_->toPlainText();
    const auto edited = MarkdownText::applyTextColor(current, anchor_, position_, color, true);
    if (edited.text == current) {
        updateFloatingToolbars();
        return;
    }
    updating_ = true;
    applyMinimalDiff(source_, current, edited.text);
    auto cursor = source_->textCursor();
    cursor.setPosition(edited.selectionStart);
    cursor.setPosition(edited.selectionEnd, QTextCursor::KeepAnchor);
    source_->setTextCursor(cursor);
    anchor_ = edited.selectionStart;
    position_ = edited.selectionEnd;
    updating_ = false;
    refresh();
    ensureCursorVisible();
}

void MarkdownEdit::history(bool redo)
{
    cursorActivated_ = true;
    clearImageSelection();
    updating_ = true;
    auto cursor = source_->textCursor();
    if (redo) source_->document()->redo(&cursor); else source_->document()->undo(&cursor);
    source_->setTextCursor(cursor); position_ = anchor_ = cursor.position();
    updating_ = false; refresh(); ensureCursorVisible();
}

QVector<MarkdownEdit::RenderedImageInfo> MarkdownEdit::renderedImages() const
{
    QVector<RenderedImageInfo> list;
    auto *layout = document()->documentLayout();
    if (!layout) return list;
    // Ensure document layout has computed positions before querying rects.
    layout->documentSize();
    const QPointF scrollOffset(horizontalScrollBar()->value(), verticalScrollBar()->value());

    for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment frag = it.fragment();
            if (!frag.isValid()) continue;
            const QTextCharFormat fmt = frag.charFormat();
            if (fmt.objectType() != MarkdownText::ImageObjectType) continue;

            const QString id = fmt.stringProperty(MarkdownText::ImageIdProperty);
            const QString alt = fmt.stringProperty(MarkdownText::ImageAltProperty);
            const auto align = MarkdownText::ImageAlign(fmt.intProperty(MarkdownText::ImageAlignProperty));
            const qreal w = fmt.doubleProperty(MarkdownText::ImageWidthProperty);
            const qreal h = fmt.doubleProperty(MarkdownText::ImageHeightProperty);
            const int requestedWidth = fmt.intProperty(MarkdownText::ImageRequestedWidthProperty);
            const int viewPos = frag.position();
            int srcStart = -1;
            int srcLen = 0;
            if (!blocks_.isEmpty() && !offsets_.isEmpty()) {
                auto it = std::upper_bound(offsets_.begin(), offsets_.end(), viewPos);
                const int blockIdx = qMax(0, int(it - offsets_.begin()) - 1);
                if (blockIdx < blocks_.size()) {
                    const auto &b = blocks_[blockIdx];
                    if (b.kind == MarkdownText::Kind::Image) {
                        srcStart = b.start + b.image.start;
                        srcLen = b.image.length;
                    } else {
                        const int mappedStart = sourcePosition(viewPos);
                        const int storedLen = fmt.intProperty(MarkdownText::ImageSourceLengthProperty);
                        if (mappedStart >= 0 && storedLen > 0 && mappedStart + storedLen <= snapshot_.size()
                            && snapshot_.mid(mappedStart, storedLen).contains(id)) {
                            srcStart = mappedStart;
                            srcLen = storedLen;
                        } else {
                            for (const auto &tok : MarkdownText::imageTokens(b.text)) {
                                if (tok.id == id && b.start + tok.start >= mappedStart - 2) {
                                    srcStart = b.start + tok.start;
                                    srcLen = tok.length;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (srcStart < 0 || srcLen <= 0 || srcStart + srcLen > snapshot_.size()) continue;

            QRectF objDocRect;
            QTextLayout *bl = block.layout();
            if (bl && bl->lineCount() > 0) {
                const int rel = viewPos - block.position();
                const QTextLine line = bl->lineForTextPosition(rel);
                if (line.isValid()) {
                    const qreal x = bl->position().x() + line.cursorToX(rel);
                    const qreal top = bl->position().y() + line.position().y() + line.ascent() - h;
                    objDocRect = QRectF(x, top, w, h);
                }
            }
            if (!objDocRect.isValid() || objDocRect.isEmpty()) continue;

            list.append({viewPos, srcStart, srcLen, id, alt, requestedWidth, align,
                         objDocRect, objDocRect.translated(-scrollOffset)});
        }
    }
    return list;
}

bool MarkdownEdit::findSelectedImage(RenderedImageInfo *out) const
{
    if (selectedImageSourceStart_ < 0) return false;
    for (const auto &info : renderedImages()) {
        if (info.sourceStart == selectedImageSourceStart_) {
            if (out) *out = info;
            return true;
        }
    }
    return false;
}

bool MarkdownEdit::imageAtViewportPos(const QPointF &pos, RenderedImageInfo *out) const
{
    const auto list = renderedImages();
    for (int i = int(list.size()) - 1; i >= 0; --i) {
        if (list[i].visualViewportRect.adjusted(-2, -2, 2, 2).contains(pos)) {
            if (out) *out = list[i];
            return true;
        }
    }
    return false;
}

QRectF MarkdownEdit::imageRectInViewport(int sourceStart) const
{
    for (const auto &info : renderedImages()) {
        if (info.sourceStart == sourceStart) return info.visualViewportRect;
    }
    return {};
}

bool MarkdownEdit::selectImageAtSource(int sourceStart)
{
    if (isReadOnly()) return false;
    selectedImageSourceStart_ = sourceStart;
    RenderedImageInfo info;
    if (!findSelectedImage(&info)) {
        selectedImageSourceStart_ = -1;
        setCursorWidth(1);
        hideFloatingToolbars();
        viewport()->update();
        return false;
    }
    setCursorWidth(0);
    updateFloatingToolbars();
    viewport()->update();
    return true;
}

void MarkdownEdit::clearImageSelection()
{
    stopDragAutoScroll();
    if (selectedImageSourceStart_ < 0 && dragMode_ == DragMode::None) return;
    const bool wasResizing = (dragMode_ == DragMode::Resizing);
    const bool wasMoving = (dragMode_ == DragMode::MovingImage);
    selectedImageSourceStart_ = -1;
    dragMode_ = DragMode::None;
    resizeHandle_ = ResizeHandle::None;
    moveTargetBlock_ = -1;
    moveIndicatorRect_ = {};
    setCursorWidth(1);
    if (imageToolbar_) imageToolbar_->hide();
    if (wasResizing) {
        force_ = true;
        refresh();
    }
    if (wasResizing || wasMoving) {
        viewport()->setCursor(Qt::IBeamCursor);
    }
    viewport()->update();
}

QVector<QPair<MarkdownEdit::ResizeHandle, QRectF>> MarkdownEdit::resizeHandles(const QRectF &r) const
{
    const qreal half = HandleVisualSize * 0.5;
    const auto box = [half](const QPointF &c) {
        return QRectF(c.x() - half, c.y() - half, HandleVisualSize, HandleVisualSize);
    };
    return {
        {ResizeHandle::TopLeft, box(r.topLeft())},
        {ResizeHandle::TopRight, box(r.topRight())},
        {ResizeHandle::BottomLeft, box(r.bottomLeft())},
        {ResizeHandle::BottomRight, box(r.bottomRight())},
        {ResizeHandle::MidLeft, box(QPointF(r.left(), r.center().y()))},
        {ResizeHandle::MidRight, box(QPointF(r.right(), r.center().y()))},
    };
}

MarkdownEdit::ResizeHandle MarkdownEdit::hitResizeHandle(const QRectF &visualRect, const QPointF &pos) const
{
    for (const auto &[handle, box] : resizeHandles(visualRect)) {
        const QRectF hit(box.center().x() - HandleHitHalf, box.center().y() - HandleHitHalf,
                         HandleHitHalf * 2.0, HandleHitHalf * 2.0);
        if (hit.contains(pos)) return handle;
    }
    return ResizeHandle::None;
}

void MarkdownEdit::updateHoverCursor(const QPointF &pos)
{
    if (isReadOnly()) {
        viewport()->setCursor(Qt::IBeamCursor);
        return;
    }
    RenderedImageInfo selected;
    if (findSelectedImage(&selected)) {
        const ResizeHandle h = hitResizeHandle(selected.visualViewportRect, pos);
        if (h == ResizeHandle::TopLeft || h == ResizeHandle::BottomRight) {
            viewport()->setCursor(Qt::SizeFDiagCursor);
            return;
        }
        if (h == ResizeHandle::TopRight || h == ResizeHandle::BottomLeft) {
            viewport()->setCursor(Qt::SizeBDiagCursor);
            return;
        }
        if (h == ResizeHandle::MidLeft || h == ResizeHandle::MidRight) {
            viewport()->setCursor(Qt::SizeHorCursor);
            return;
        }
    }
    if (imageAtViewportPos(pos, nullptr)) {
        viewport()->setCursor(Qt::OpenHandCursor);
        return;
    }
    viewport()->setCursor(Qt::IBeamCursor);
}

int MarkdownEdit::maxAllowedImageWidth() const
{
    const qreal vw = viewport()->width() > 60 ? qreal(viewport()->width()) : 640.0;
    return int(std::round(qMax(120.0, vw - 32.0)));
}

bool MarkdownEdit::hasColorableSelection() const
{
    const auto cur = textCursor();
    if (!cur.hasSelection()) return false;
    const QString selectedView = cur.selectedText();
    for (const QChar ch : selectedView) {
        if (ch != QChar::ObjectReplacementCharacter && ch != QChar::ParagraphSeparator && !ch.isSpace()) {
            return true;
        }
    }
    return false;
}

void MarkdownEdit::updateFloatingToolbars()
{
    if (isReadOnly() || !isVisible() || !hasFocus()
        || dragMode_ == DragMode::Resizing || dragMode_ == DragMode::MovingImage) {
        hideFloatingToolbars();
        return;
    }
    auto *host = window();
    if (!host) return;
    const QRect editorBounds(viewport()->mapTo(host, viewport()->rect().topLeft()),
                             viewport()->mapTo(host, viewport()->rect().bottomRight()));

    RenderedImageInfo selected;
    if (findSelectedImage(&selected)) {
        if (colorToolbar_) colorToolbar_->hide();
        if (!selected.visualViewportRect.intersects(QRectF(viewport()->rect()))) {
            if (imageToolbar_) imageToolbar_->hide();
            return;
        }
        if (!imageToolbar_) {
            imageToolbar_ = new ImageActionToolbar(host);
            connect(imageToolbar_, &ImageActionToolbar::alignChosen, this, [this](MarkdownText::ImageAlign align) {
                setSelectedImageAlign(align);
            });
            connect(imageToolbar_, &ImageActionToolbar::resetSizeRequested, this, [this] {
                setSelectedImageWidth(0);
            });
            connect(imageToolbar_, &ImageActionToolbar::deleteRequested, this, &MarkdownEdit::deleteSelectedImage);
        } else if (imageToolbar_->parentWidget() != host) {
            imageToolbar_->setParent(host);
        }
        imageToolbar_->setCurrentAlign(selected.align);
        const QRect clipped = selected.visualViewportRect.toAlignedRect().intersected(viewport()->rect());
        const QPoint tl = viewport()->mapTo(host, clipped.topLeft());
        const QPoint br = viewport()->mapTo(host, clipped.bottomRight());
        imageToolbar_->showNear(QRect(tl, br), editorBounds);
        return;
    }

    if (imageToolbar_) imageToolbar_->hide();

    if (selecting_ || !hasColorableSelection()) {
        if (colorToolbar_) colorToolbar_->hide();
        return;
    }
    const auto cur = textCursor();
    if (!colorToolbar_) {
        colorToolbar_ = new TextColorToolbar(host);
        connect(colorToolbar_, &TextColorToolbar::colorChosen, this, &MarkdownEdit::applyColorToSelection);
    } else if (colorToolbar_->parentWidget() != host) {
        colorToolbar_->setParent(host);
    }
    QTextCursor s(document()); s.setPosition(cur.selectionStart());
    QTextCursor e(document()); e.setPosition(cur.selectionEnd());
    QRect sel = cursorRect(s).united(cursorRect(e)).intersected(viewport()->rect());
    if (sel.isEmpty()) {
        colorToolbar_->hide();
        return;
    }
    const QPoint tl = viewport()->mapTo(host, sel.topLeft());
    const QPoint br = viewport()->mapTo(host, sel.bottomRight());
    colorToolbar_->showNear(QRect(tl, br), editorBounds);
}

void MarkdownEdit::hideFloatingToolbars()
{
    if (colorToolbar_) colorToolbar_->hide();
    if (imageToolbar_) imageToolbar_->hide();
}

bool MarkdownEdit::updateImageToken(int sourceStart, int sourceLength, const QString &id,
                                    const QString &alt, int width, MarkdownText::ImageAlign align)
{
    const QString text = source_->toPlainText();
    if (sourceStart < 0 || sourceLength <= 0 || sourceStart + sourceLength > text.size()) return false;
    if (!text.mid(sourceStart, sourceLength).contains(id)) return false;
    const QString replacement = MarkdownText::formatImageMarkdown(id, alt, width, align);
    if (text.mid(sourceStart, sourceLength) == replacement) {
        selectedImageSourceStart_ = sourceStart;
        updateFloatingToolbars();
        viewport()->update();
        return true;
    }
    updating_ = true;
    auto cursor = source_->textCursor();
    cursor.beginEditBlock();
    cursor.setPosition(sourceStart);
    cursor.setPosition(sourceStart + sourceLength, QTextCursor::KeepAnchor);
    cursor.insertText(replacement);
    cursor.endEditBlock();
    source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false;
    selectedImageSourceStart_ = sourceStart;
    force_ = true;
    refresh();
    return true;
}

bool MarkdownEdit::setSelectedImageAlign(MarkdownText::ImageAlign align)
{
    RenderedImageInfo info;
    if (isReadOnly() || !findSelectedImage(&info)) return false;
    int width = info.requestedWidth;
    if (width > 0) width = qBound(48, width, maxAllowedImageWidth());
    return updateImageToken(info.sourceStart, info.sourceLength, info.id, info.alt, width, align);
}

bool MarkdownEdit::setSelectedImageWidth(int width)
{
    RenderedImageInfo info;
    if (isReadOnly() || !findSelectedImage(&info)) return false;
    const int clamped = width > 0 ? qBound(48, width, maxAllowedImageWidth()) : 0;
    return updateImageToken(info.sourceStart, info.sourceLength, info.id, info.alt, clamped, info.align);
}

void MarkdownEdit::deleteSelectedImage()
{
    RenderedImageInfo info;
    if (isReadOnly() || !findSelectedImage(&info)) return;
    const QString raw = source_->toPlainText();
    int removeStart = info.sourceStart;
    int removeLen = info.sourceLength;

    // If the image sits alone on its line, remove its line break cleanly too.
    for (const auto &b : blocks_) {
        if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
            removeStart = b.start;
            removeLen = int(b.text.size());
            if (removeStart + removeLen < raw.size() && raw.at(removeStart + removeLen) == QLatin1Char('\n')) {
                ++removeLen;
            } else if (removeStart > 0 && raw.at(removeStart - 1) == QLatin1Char('\n')) {
                --removeStart;
                ++removeLen;
            }
            break;
        }
    }
    clearImageSelection();
    replaceSource(removeStart, removeLen, {});
}

void MarkdownEdit::copyImageToClipboard(const RenderedImageInfo &info) const
{
    auto *mime = new QMimeData;
    const QString md = snapshot_.mid(info.sourceStart, info.sourceLength);
    mime->setText(md);
    mime->setData(RecordImageMimeType, md.toUtf8());
    if (imageStore_) {
        const QImage img = imageStore_->image(info.id);
        if (!img.isNull()) mime->setImageData(img);
    }
    QApplication::clipboard()->setMimeData(mime);
}

void MarkdownEdit::exportImageDialog(const RenderedImageInfo &info)
{
    if (!imageStore_) return;
    const QString ext = QFileInfo(info.id).suffix();
    const QString suggested = sanitizeExportBaseName(info.alt) + QLatin1Char('.') + ext;
    const QString dest = QFileDialog::getSaveFileName(
        this, QStringLiteral("图片另存为"), suggested,
        QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.webp *.bmp)"));
    if (dest.isEmpty()) return;
    QString error;
    if (!imageStore_->exportImage(info.id, dest, &error)) {
        showImageStatus(error);
    } else {
        showImageStatus(QStringLiteral("图片已导出"));
    }
}

void MarkdownEdit::pickAndInsertImages()
{
    if (isReadOnly() || !imageStore_) return;
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择要插入的图片"), {},
        QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.webp *.bmp *.gif)"));
    if (!files.isEmpty()) insertImageFiles(files);
}

bool MarkdownEdit::insertImageMarkdownList(const QStringList &tokens, int targetSourcePos)
{
    if (isReadOnly() || tokens.isEmpty()) return false;
    activateCursor();
    refresh();
    const QString raw = source_->toPlainText();
    int start = targetSourcePos >= 0 ? qBound(0, targetSourcePos, int(raw.size())) : qMin(position_, anchor_);
    int length = targetSourcePos >= 0 ? 0 : qAbs(position_ - anchor_);

    // Avoid smashing block-level Markdown structures or leaving orphan prefixes/color tags.
    auto blockAt = [this](int pos) -> const MarkdownText::Block * {
        for (const auto &b : blocks_) {
            if (pos >= b.start && pos <= b.start + int(b.text.size())) return &b;
        }
        return nullptr;
    };

    if (length == 0) {
        if (const auto *b = blockAt(start)) {
            const int bEnd = b->start + int(b->text.size());
            if (b->kind == MarkdownText::Kind::Image) {
                start = (start <= b->start) ? b->start : bEnd;
            } else if (b->kind == MarkdownText::Kind::Table || b->kind == MarkdownText::Kind::Code
                       || b->kind == MarkdownText::Kind::Formula) {
                start = (start <= b->start) ? b->start : bEnd;
            } else if (b->kind == MarkdownText::Kind::Heading || b->kind == MarkdownText::Kind::List
                       || b->kind == MarkdownText::Kind::Quote) {
                start = (start <= b->start + b->prefix) ? b->start : bEnd;
            } else if (start > b->start && start < bEnd) {
                // Don't split right inside an inline $math$ span.
                for (const auto &span : MathText::spans(b->text)) {
                    const int s = b->start + int(span.start);
                    const int e = s + int(span.length);
                    if (start > s && start < e) {
                        start = e;
                        break;
                    }
                }
                // Don't split inside inline Markdown formatting (`code`, **bold**, ~~strike~~, [link](url)).
                const int localBeforeInline = start - b->start;
                for (int i = 0; i < b->text.size();) {
                    const QChar ch = b->text.at(i);
                    if (ch == QLatin1Char('`') || ch == QLatin1Char('*') || ch == QLatin1Char('_') || ch == QLatin1Char('~')) {
                        int n = 1;
                        while (i + n < b->text.size() && b->text.at(i + n) == ch) ++n;
                        if (ch != QLatin1Char('`')) n = qMin(n, ch == QLatin1Char('~') ? 2 : 3);
                        const QString marker(n, ch);
                        const int close = b->text.indexOf(marker, i + n);
                        if ((ch != QLatin1Char('~') || n == 2) && close > i + n) {
                            const int spanEnd = close + n;
                            if (localBeforeInline > i && localBeforeInline < spanEnd) {
                                start = b->start + spanEnd;
                                break;
                            }
                            i = spanEnd;
                            continue;
                        }
                    } else if (ch == QLatin1Char('[') && (i == 0 || b->text.at(i - 1) != QLatin1Char('!'))) {
                        const int labelEnd = b->text.indexOf(QStringLiteral("]("), i + 1);
                        const int urlEnd = labelEnd >= 0 ? b->text.indexOf(QLatin1Char(')'), labelEnd + 2) : -1;
                        if (labelEnd > i && urlEnd > labelEnd) {
                            const int spanEnd = urlEnd + 1;
                            if (localBeforeInline > i && localBeforeInline < spanEnd) {
                                start = b->start + spanEnd;
                                break;
                            }
                            i = spanEnd;
                            continue;
                        }
                    }
                    ++i;
                }
                // Snap past opening/closing color tags if sitting directly on a tag boundary.
                const int local = start - b->start;
                for (const auto &run : MarkdownText::parseColorRuns(b->text)) {
                    if (run.color == MarkdownText::TextColor::Default) continue;
                    if (local == run.sourceStart) {
                        start = b->start + MarkdownText::adjustCursorPastColorTag(b->text, local, true);
                        break;
                    }
                    if (local == run.sourceStart + run.sourceLength) {
                        start = b->start + MarkdownText::adjustCursorPastColorTag(b->text, local, false);
                        break;
                    }
                }
            }
        }
    } else {
        int end = start + length;
        if (const auto *bStart = blockAt(start)) {
            const int local = start - bStart->start;
            for (const auto &run : MarkdownText::parseColorRuns(bStart->text)) {
                if (run.color != MarkdownText::TextColor::Default && local == run.sourceStart) {
                    start = bStart->start + MarkdownText::adjustCursorPastColorTag(bStart->text, local, true);
                    break;
                }
            }
        }
        if (const auto *bEnd = blockAt(end)) {
            const int local = end - bEnd->start;
            for (const auto &run : MarkdownText::parseColorRuns(bEnd->text)) {
                if (run.color != MarkdownText::TextColor::Default && local == run.sourceStart + run.sourceLength) {
                    end = bEnd->start + MarkdownText::adjustCursorPastColorTag(bEnd->text, local, false);
                    break;
                }
            }
        }
        length = qMax(0, end - start);
    }

    const bool needLeadingBreak = start > 0 && raw.at(start - 1) != QLatin1Char('\n');
    const bool needTrailingBreak = (start + length) < raw.size() && raw.at(start + length) != QLatin1Char('\n');

    QString insertion;
    if (needLeadingBreak) insertion += QLatin1Char('\n');
    for (int i = 0; i < tokens.size(); ++i) {
        if (i > 0) insertion += QLatin1Char('\n');
        insertion += tokens[i];
    }
    if (needTrailingBreak) insertion += QLatin1Char('\n');

    replaceSource(start, length, insertion, true);
    const QString afterText = source_->toPlainText();
    const int searchFrom = qMax(0, position_ - int(tokens.last().size()));
    const int selectOffset = afterText.lastIndexOf(tokens.last(), searchFrom);
    if (selectOffset >= 0) selectImageAtSource(selectOffset);
    return true;
}

bool MarkdownEdit::insertImageFiles(const QStringList &paths, int targetSourcePos)
{
    if (isReadOnly() || !imageStore_ || paths.isEmpty()) return false;
    QStringList tokens;
    QString firstError;
    for (const QString &path : paths) {
        QString error;
        const QString id = imageStore_->stageFile(path, &error);
        if (!id.isEmpty()) {
            tokens.append(MarkdownText::formatImageMarkdown(id, altFromFilePath(path), 0, MarkdownText::ImageAlign::Center));
        } else if (firstError.isEmpty()) {
            firstError = error;
        }
    }
    if (tokens.isEmpty()) {
        if (!firstError.isEmpty()) showImageStatus(firstError);
        return false;
    }
    showImageStatus({});
    return insertImageMarkdownList(tokens, targetSourcePos);
}

bool MarkdownEdit::insertImagesFromMimeData(const QMimeData *data, int targetSourcePos)
{
    if (isReadOnly() || !imageStore_ || !data) return false;
    if (data->hasFormat(RecordImageMimeType)) {
        const QString md = QString::fromUtf8(data->data(RecordImageMimeType)).trimmed();
        const auto toks = MarkdownText::imageTokens(md);
        if (!toks.isEmpty() && imageStore_->hasImage(toks.first().id)) {
            showImageStatus({});
            return insertImageMarkdownList({md}, targetSourcePos);
        }
    }
    if (!RecordImageStore::hasImageMimeData(data)) return false;

    QStringList tokens;
    QString error;
    if (data->hasUrls()) {
        QStringList imagePaths;
        for (const auto &url : data->urls()) {
            if (url.isLocalFile() && RecordImageStore::isSupportedImageFile(url.toLocalFile())) {
                imagePaths.append(url.toLocalFile());
            }
        }
        if (!imagePaths.isEmpty()) return insertImageFiles(imagePaths, targetSourcePos);
    }

    const QStringList ids = imageStore_->stageMimeData(data, &error);
    if (ids.isEmpty()) {
        if (!error.isEmpty()) showImageStatus(error);
        return false;
    }
    for (const QString &id : ids) {
        tokens.append(MarkdownText::formatImageMarkdown(id, QStringLiteral("图片"), 0, MarkdownText::ImageAlign::Center));
    }
    showImageStatus({});
    return insertImageMarkdownList(tokens, targetSourcePos);
}

QRectF MarkdownEdit::blockDocRect(int blockIndex) const
{
    if (blockIndex < 0 || blockIndex >= blocks_.size() || blockIndex >= offsets_.size()) return {};
    const auto &b = blocks_[blockIndex];
    if (b.kind == MarkdownText::Kind::Image) {
        const QRectF vis = imageRectInViewport(b.start + b.image.start);
        if (vis.isValid()) return vis.translated(horizontalScrollBar()->value(), verticalScrollBar()->value());
    }
    auto *layout = document()->documentLayout();
    if (!layout) return {};
    const int startPos = offsets_[blockIndex];
    const int endPos = qMin(document()->characterCount() - 1, startPos + rendered_[blockIndex].length());
    QTextBlock tb = document()->findBlock(startPos);
    if (!tb.isValid()) return {};
    QRectF rect = layout->blockBoundingRect(tb);
    for (QTextBlock cur = tb.next(); cur.isValid() && cur.position() <= endPos; cur = cur.next()) {
        rect = rect.united(layout->blockBoundingRect(cur));
    }
    return rect;
}

bool MarkdownEdit::computeBlockDropBoundary(const QPointF &viewportPos, int *blockIndex,
                                            bool *after, qreal *indicatorY, int skipBlock) const
{
    if (blocks_.isEmpty()) return false;
    const qreal scrollY = verticalScrollBar()->value();
    const qreal docY = viewportPos.y() + scrollY;

    int best = -1;
    QRectF bestRect;
    for (int i = 0; i < blocks_.size(); ++i) {
        if (i == skipBlock && blocks_.size() > 1) continue;
        const QRectF r = blockDocRect(i);
        if (!r.isValid()) continue;
        best = i;
        bestRect = r;
        if (docY <= r.bottom()) break;
    }
    if (best < 0) return false;
    const bool dropAfter = docY > bestRect.center().y();
    if (blockIndex) *blockIndex = best;
    if (after) *after = dropAfter;
    if (indicatorY) *indicatorY = (dropAfter ? bestRect.bottom() : bestRect.top()) - scrollY;
    return true;
}

void MarkdownEdit::computeImageDropTarget(const QPointF &viewportPos)
{
    moveTargetBlock_ = -1;
    moveIndicatorRect_ = {};
    if (blocks_.isEmpty()) return;

    int draggedBlock = -1;
    for (int i = 0; i < blocks_.size(); ++i) {
        if (blocks_[i].kind == MarkdownText::Kind::Image
            && blocks_[i].start + blocks_[i].image.start == selectedImageSourceStart_) {
            draggedBlock = i;
            break;
        }
    }

    int bestBlock = -1;
    bool after = false;
    qreal lineY = -1;
    if (!computeBlockDropBoundary(viewportPos, &bestBlock, &after, &lineY, draggedBlock)) return;

    const qreal vw = qMax(1.0, qreal(viewport()->width()));
    moveTargetBlock_ = bestBlock;
    moveAfterBlock_ = after;
    moveIndicatorRect_ = QRectF(12.0, qBound(2.0, lineY, qreal(viewport()->height()) - 4.0), vw - 24.0, 3.0);
}

void MarkdownEdit::commitImageMove()
{
    if (moveTargetBlock_ < 0 || moveTargetBlock_ >= blocks_.size()) return;
    RenderedImageInfo info;
    if (!findSelectedImage(&info)) return;

    const QString raw = source_->toPlainText();
    int removeStart = info.sourceStart;
    int removeLen = info.sourceLength;
    int sourceBlock = -1;
    for (int i = 0; i < blocks_.size(); ++i) {
        if (blocks_[i].kind == MarkdownText::Kind::Image
            && blocks_[i].start + blocks_[i].image.start == info.sourceStart) {
            sourceBlock = i;
            removeStart = blocks_[i].start;
            removeLen = int(blocks_[i].text.size());
            if (removeStart + removeLen < raw.size() && raw.at(removeStart + removeLen) == QLatin1Char('\n')) {
                ++removeLen;
            } else if (removeStart > 0 && raw.at(removeStart - 1) == QLatin1Char('\n')) {
                --removeStart;
                ++removeLen;
            }
            break;
        }
    }

    if (sourceBlock == moveTargetBlock_) {
        updateFloatingToolbars();
        viewport()->update();
        return;
    }

    const auto &target = blocks_[moveTargetBlock_];
    int insertAt = moveAfterBlock_ ? (target.start + int(target.text.size())) : target.start;
    int width = info.requestedWidth;
    if (width > 0) width = qBound(48, width, maxAllowedImageWidth());
    const QString tokenMd = MarkdownText::formatImageMarkdown(info.id, info.alt, width, info.align);

    QString updated = raw;
    updated.remove(removeStart, removeLen);
    if (insertAt > removeStart) insertAt = qMax(removeStart, insertAt - removeLen);
    insertAt = qBound(0, insertAt, int(updated.size()));

    QString piece;
    if (insertAt > 0 && updated.at(insertAt - 1) != QLatin1Char('\n')) piece += QLatin1Char('\n');
    const int tokenRel = int(piece.size());
    piece += tokenMd;
    if (insertAt < updated.size() && updated.at(insertAt) != QLatin1Char('\n')) piece += QLatin1Char('\n');

    updated.insert(insertAt, piece);
    const int newTokenStart = insertAt + tokenRel;
    if (updated == raw) {
        selectedImageSourceStart_ = newTokenStart;
        updateFloatingToolbars();
        viewport()->update();
        return;
    }

    updating_ = true;
    applyMinimalDiff(source_, raw, updated);
    auto cursor = source_->textCursor();
    cursor.setPosition(newTokenStart + int(tokenMd.size()));
    source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false;

    selectedImageSourceStart_ = newTokenStart;
    setCursorWidth(0);
    force_ = true;
    refresh();
}

void MarkdownEdit::keyPressEvent(QKeyEvent *event)
{
    if (isReadOnly()) { QTextEdit::keyPressEvent(event); return; }

    if (hasSelectedImage()) {
        RenderedImageInfo info;
        if (findSelectedImage(&info)) {
            switch (event->key()) {
            case Qt::Key_Control:
            case Qt::Key_Shift:
            case Qt::Key_Alt:
            case Qt::Key_Meta:
            case Qt::Key_AltGr:
            case Qt::Key_CapsLock:
            case Qt::Key_NumLock:
            case Qt::Key_ScrollLock:
                return;
            default:
                break;
            }
            if (event->key() == Qt::Key_Escape) {
                clearImageSelection();
                return;
            }
            if (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete) {
                deleteSelectedImage();
                return;
            }
            if (event->matches(QKeySequence::Copy)) {
                copyImageToClipboard(info);
                return;
            }
            if (event->matches(QKeySequence::Cut)) {
                copyImageToClipboard(info);
                deleteSelectedImage();
                return;
            }
            if (event->matches(QKeySequence::Paste)) {
                int after = info.sourceStart + info.sourceLength;
                for (const auto &b : blocks_) {
                    if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
                        after = b.start + int(b.text.size());
                        break;
                    }
                }
                clearImageSelection();
                position_ = anchor_ = after;
                const auto *clip = QApplication::clipboard()->mimeData();
                if (clip && imageStore_ && shouldPasteImage(clip)) {
                    insertImagesFromMimeData(clip, after);
                } else if (clip && clip->hasText()) {
                    editTextProtectingImages(after, 0, clip->text());
                }
                return;
            }
            if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
                int after = info.sourceStart + info.sourceLength;
                for (const auto &b : blocks_) {
                    if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
                        after = b.start + int(b.text.size());
                        break;
                    }
                }
                clearImageSelection();
                replaceSource(after, 0, QStringLiteral("\n"));
                return;
            }
            if (event->matches(QKeySequence::Undo)) { history(false); return; }
            if (event->matches(QKeySequence::Redo)) { history(true); return; }
            if (event->modifiers() == Qt::NoModifier) {
                if (event->key() == Qt::Key_Left) {
                    clearImageSelection();
                    setSourceCursor(info.sourceStart);
                    return;
                }
                if (event->key() == Qt::Key_Right) {
                    clearImageSelection();
                    setSourceCursor(qMin(int(snapshot_.size()), info.sourceStart + info.sourceLength));
                    return;
                }
                if (event->key() == Qt::Key_Up) {
                    int blockStart = info.sourceStart;
                    for (const auto &b : blocks_) {
                        if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
                            blockStart = b.start;
                            break;
                        }
                    }
                    clearImageSelection();
                    setSourceCursor(blockStart > 0 ? blockStart - 1 : 0);
                    return;
                }
                if (event->key() == Qt::Key_Down) {
                    int blockEnd = info.sourceStart + info.sourceLength;
                    for (const auto &b : blocks_) {
                        if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
                            blockEnd = b.start + int(b.text.size());
                            break;
                        }
                    }
                    clearImageSelection();
                    setSourceCursor(blockEnd < snapshot_.size() ? blockEnd + 1 : blockEnd);
                    return;
                }
            }
            if (!event->text().isEmpty() && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
                int after = info.sourceStart + info.sourceLength;
                bool standalone = false;
                for (const auto &b : blocks_) {
                    if (b.kind == MarkdownText::Kind::Image && b.start + b.image.start == info.sourceStart) {
                        after = b.start + int(b.text.size());
                        standalone = true;
                        break;
                    }
                }
                QString value = event->text();
                value.replace('\r', '\n');
                clearImageSelection();
                replaceSource(after, 0, standalone && !value.startsWith(QLatin1Char('\n')) ? (QLatin1Char('\n') + value) : value);
                return;
            }
            clearImageSelection();
        }
    }

    if (!event->matches(QKeySequence::Copy)) activateCursor();
    refresh();
    if (event->matches(QKeySequence::Undo)) { history(false); return; }
    if (event->matches(QKeySequence::Redo)) { history(true); return; }
    if (event->matches(QKeySequence::Cut)) {
        copy(); editTextProtectingImages(qMin(position_, anchor_), qAbs(position_ - anchor_), {}); return;
    }
    if (event->matches(QKeySequence::Paste)) { insertFromMimeData(QApplication::clipboard()->mimeData()); return; }
    if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
        if (tableMove(event->key() == Qt::Key_Backtab || event->modifiers().testFlag(Qt::ShiftModifier))) return;
    }
    // Ordinary typing edits the canonical document directly; this preserves
    // Qt's native undo coalescing and avoids rebuilding unaffected paragraphs.
    if (!event->text().isEmpty() && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        && event->key() != Qt::Key_Backspace && event->key() != Qt::Key_Delete) {
        editTextProtectingImages(qMin(position_, anchor_), qAbs(position_ - anchor_), event->text()); return;
    }
    if (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete) {
        const QString raw = source_->toPlainText();
        auto cursor = source_->textCursor();
        if (anchor_ != position_) {
            editTextProtectingImages(qMin(position_, anchor_), qAbs(position_ - anchor_), {});
            return;
        }
        const bool back = event->key() == Qt::Key_Backspace;
        const bool ctrl = event->modifiers().testFlag(Qt::ControlModifier);
        // Protect adjacent images from getting merged into text lines or having raw Markdown chipped off.
        for (int i = 0; i < blocks_.size(); ++i) {
            const auto &b = blocks_[i];
            if (b.kind == MarkdownText::Kind::Image) {
                const int imgStart = b.start + b.image.start;
                const int imgEnd = b.start + int(b.text.size());
                if (back) {
                    if (position_ == imgEnd) {
                        selectImageAtSource(imgStart);
                        return;
                    }
                    if (position_ == imgEnd + 1 && imgEnd < raw.size() && raw.at(imgEnd) == QLatin1Char('\n')) {
                        const bool currentLineEmpty = (position_ == raw.size() || raw.at(position_) == QLatin1Char('\n'));
                        if (currentLineEmpty) {
                            // Remove the blank line immediately below the image cleanly.
                            if (position_ < raw.size()) replaceSource(position_, 1, {}, false);
                            else replaceSource(imgEnd, 1, {}, false);
                        } else {
                            // Never merge a text line onto the image line; select the image instead.
                            selectImageAtSource(imgStart);
                        }
                        return;
                    }
                    if (position_ == b.start && b.start > 0) {
                        const bool prevLineEmpty = (b.start == 1 || raw.at(b.start - 2) == QLatin1Char('\n'));
                        if (prevLineEmpty) {
                            replaceSource(b.start - 1, 1, {}, false);
                        } else {
                            // Step cleanly to the end of the previous paragraph without merging.
                            setSourceCursor(b.start - 1);
                        }
                        return;
                    }
                } else {
                    if (position_ == b.start) {
                        selectImageAtSource(imgStart);
                        return;
                    }
                    if (position_ + 1 == b.start && position_ < raw.size() && raw.at(position_) == QLatin1Char('\n')) {
                        const bool currentLineEmpty = (position_ == 0 || raw.at(position_ - 1) == QLatin1Char('\n'));
                        if (currentLineEmpty) {
                            // Remove the blank line immediately above the image cleanly.
                            replaceSource(position_, 1, {}, false);
                        } else {
                            // Never merge a text line onto the image line; select the image instead.
                            selectImageAtSource(imgStart);
                        }
                        return;
                    }
                    if (position_ == imgEnd && imgEnd < raw.size()) {
                        const bool nextLineEmpty = (imgEnd + 1 == raw.size() || raw.at(imgEnd + 1) == QLatin1Char('\n'));
                        if (nextLineEmpty) {
                            replaceSource(imgEnd, 1, {}, false);
                        } else {
                            // Step cleanly to the start of the next paragraph without merging.
                            setSourceCursor(imgEnd + 1);
                        }
                        return;
                    }
                }
            } else if (position_ >= b.start && position_ <= b.start + int(b.text.size())
                       && b.text.contains(QStringLiteral("record-image:"))) {
                for (const auto &tok : MarkdownText::imageTokens(b.text)) {
                    const int tokStart = b.start + tok.start;
                    const int tokEnd = tokStart + tok.length;
                    if ((back && position_ == tokEnd) || (!back && position_ == tokStart)) {
                        selectImageAtSource(tokStart);
                        return;
                    }
                }
            }
        }
        int delStart = -1;
        int delEnd = -1;
        if (ctrl) {
            const auto wordRange = MarkdownText::wordDeleteRange(raw, position_, back, true);
            if (wordRange.first >= 0) {
                delStart = wordRange.first;
                delEnd = wordRange.second;
            }
        }
        if (delStart < 0) {
            const int adjusted = MarkdownText::adjustCursorPastColorTag(raw, position_, back);
            cursor.setPosition(adjusted);
            cursor.movePosition(back
                ? (ctrl ? QTextCursor::PreviousWord : QTextCursor::PreviousCharacter)
                : (ctrl ? QTextCursor::NextWord : QTextCursor::NextCharacter),
                QTextCursor::KeepAnchor);
            delStart = cursor.selectionStart();
            delEnd = cursor.selectionEnd();
        }
        // Prevent Ctrl+Backspace / Ctrl+Delete from crossing into or chipping an image token.
        if (delEnd > delStart && raw.contains(QStringLiteral("record-image:"))) {
            for (const auto &b : blocks_) {
                if (b.kind == MarkdownText::Kind::Image) {
                    const int bEnd = b.start + int(b.text.size());
                    if (delStart < bEnd && delEnd > b.start) {
                        if (back) {
                            const int safeFloor = qMin(delEnd, bEnd + (bEnd < raw.size() && raw.at(bEnd) == QLatin1Char('\n') ? 1 : 0));
                            delStart = qMax(delStart, safeFloor);
                        } else {
                            const int safeCeil = qMax(delStart, b.start - (b.start > 0 && raw.at(b.start - 1) == QLatin1Char('\n') ? 1 : 0));
                            delEnd = qMin(delEnd, safeCeil);
                        }
                    }
                } else if (b.text.contains(QStringLiteral("record-image:"))) {
                    for (const auto &tok : MarkdownText::imageTokens(b.text)) {
                        const int tokStart = b.start + tok.start;
                        const int tokEnd = tokStart + tok.length;
                        if (delStart < tokEnd && delEnd > tokStart) {
                            if (back) delStart = qMax(delStart, tokEnd);
                            else delEnd = qMin(delEnd, tokStart);
                        }
                    }
                }
            }
        }
        if (delEnd <= delStart) {
            const int adjusted = MarkdownText::adjustCursorPastColorTag(raw, position_, back);
            if (back && adjusted > 0) { delStart = adjusted - 1; delEnd = adjusted; }
            else if (!back && adjusted < raw.size()) { delStart = adjusted; delEnd = adjusted + 1; }
        }
        if (delEnd > delStart) {
            editTextProtectingImages(delStart, delEnd - delStart, {});
        }
        return;
    }
    auto cursor = textCursor();
    if (TextNavigation::moveToDocumentEdge(event, &cursor)) {
        setTextCursor(cursor); ensureCursorVisible(); return;
    }
    QTextEdit::keyPressEvent(event);
}

void MarkdownEdit::inputMethodEvent(QInputMethodEvent *event)
{
    if (isReadOnly()) { event->ignore(); return; }
    clearImageSelection();
    activateCursor();
    if (!composing_) refresh();
    const bool commit = !event->commitString().isEmpty() || event->replacementLength() != 0;
    if (commit || event->preeditString().isEmpty()) {
        // Preedit is transient. Never put it (or its temporary removal of a
        // selection) into the source undo history. A partial commit may start
        // another preedit in the same event.
        updating_ = true;
        QInputMethodEvent clear;
        QTextEdit::inputMethodEvent(&clear);
        updating_ = false;
        composing_ = false;
        force_ = true;
        if (commit) {
            const int start = event->replacementLength() || event->replacementStart()
                ? qBound(0, position_ + event->replacementStart(), int(source_->toPlainText().size())) : qMin(position_, anchor_);
            const int count = event->replacementLength() ? qMin(event->replacementLength(), int(source_->toPlainText().size()) - start) : qAbs(position_ - anchor_);
            editTextProtectingImages(start, count, event->commitString());
        } else refresh();
    }
    if (!event->preeditString().isEmpty()) {
        composing_ = true;
        updating_ = true;
        QInputMethodEvent preedit(event->preeditString(), event->attributes());
        QTextEdit::inputMethodEvent(&preedit);
        updating_ = false;
    }
    event->accept();
}

void MarkdownEdit::insertFromMimeData(const QMimeData *data)
{
    if (isReadOnly() || !data) return;
    if (imageStore_ && shouldPasteImage(data)) {
        if (insertImagesFromMimeData(data, -1)) return;
        // If MIME data only contained an invalid image (no plain text), don't fall through silently.
        if (!data->hasText()) return;
    }
    if (!data->hasText()) return;
    clearImageSelection();
    activateCursor();
    refresh();
    editTextProtectingImages(qMin(position_, anchor_), qAbs(position_ - anchor_), data->text());
}

QMimeData *MarkdownEdit::createMimeDataFromSelection() const
{
    RenderedImageInfo info;
    if (findSelectedImage(&info) && !textCursor().hasSelection()) {
        auto *data = new QMimeData;
        const QString md = snapshot_.mid(info.sourceStart, info.sourceLength);
        data->setText(md);
        data->setData(RecordImageMimeType, md.toUtf8());
        if (imageStore_) {
            const QImage img = imageStore_->image(info.id);
            if (!img.isNull()) data->setImageData(img);
        }
        return data;
    }
    auto *data = new QMimeData;
    const auto cursor = textCursor();
    const int start = cursor.selectionStart() == 0 ? 0 : sourcePosition(cursor.selectionStart());
    const int end = cursor.selectionEnd() == document()->characterCount() - 1 ? int(snapshot_.size()) : sourcePosition(cursor.selectionEnd());
    const QString extracted = MarkdownText::extractSelectionSource(snapshot_, start, end, true);
    data->setText(extracted);
    MarkdownText::ImageToken singleImg;
    if (MarkdownText::parseStandaloneImage(extracted, &singleImg)) {
        const QString md = extracted.trimmed();
        data->setData(RecordImageMimeType, md.toUtf8());
        if (imageStore_) {
            const QImage img = imageStore_->image(singleImg.id);
            if (!img.isNull()) data->setImageData(img);
        }
    }
    return data;
}

void MarkdownEdit::dragEnterEvent(QDragEnterEvent *event)
{
    if (isReadOnly() || !imageStore_ || event->source() == this || event->source() == viewport()) {
        event->ignore();
        return;
    }
    if (RecordImageStore::hasImageMimeData(event->mimeData())) {
        externalFileDragActive_ = true;
        externalDragPos_ = event->position();
        qreal indicatorY = -1;
        if (computeBlockDropBoundary(event->position(), nullptr, nullptr, &indicatorY)) {
            externalDropIndicatorY_ = indicatorY;
        } else {
            const QTextCursor c = cursorForPosition(event->position().toPoint());
            externalDropIndicatorY_ = cursorRect(c).bottom();
        }
        updateDragAutoScroll(event->position());
        event->acceptProposedAction();
        viewport()->update();
        return;
    }
    event->ignore();
}

void MarkdownEdit::dragMoveEvent(QDragMoveEvent *event)
{
    if (!externalFileDragActive_ || isReadOnly() || !imageStore_) {
        event->ignore();
        return;
    }
    externalDragPos_ = event->position();
    qreal indicatorY = -1;
    if (computeBlockDropBoundary(event->position(), nullptr, nullptr, &indicatorY)) {
        externalDropIndicatorY_ = indicatorY;
    } else {
        const QTextCursor c = cursorForPosition(event->position().toPoint());
        externalDropIndicatorY_ = cursorRect(c).bottom();
    }
    updateDragAutoScroll(event->position());
    event->acceptProposedAction();
    viewport()->update();
}

void MarkdownEdit::dragLeaveEvent(QDragLeaveEvent *event)
{
    stopDragAutoScroll();
    if (externalFileDragActive_) {
        externalFileDragActive_ = false;
        externalDropIndicatorY_ = -1;
        viewport()->update();
    }
    event->accept();
}

void MarkdownEdit::dropEvent(QDropEvent *event)
{
    stopDragAutoScroll();
    externalFileDragActive_ = false;
    externalDropIndicatorY_ = -1;
    viewport()->update();
    if (isReadOnly() || !imageStore_ || event->source() == this || event->source() == viewport()) {
        event->ignore();
        return;
    }
    if (!RecordImageStore::hasImageMimeData(event->mimeData())) {
        event->ignore();
        return;
    }
    int blockIdx = -1;
    bool after = true;
    int targetSource = -1;
    if (computeBlockDropBoundary(event->position(), &blockIdx, &after, nullptr)
        && blockIdx >= 0 && blockIdx < blocks_.size()) {
        const auto &b = blocks_[blockIdx];
        targetSource = after ? (b.start + int(b.text.size())) : b.start;
    } else {
        const QTextCursor dropCursor = cursorForPosition(event->position().toPoint());
        targetSource = sourcePosition(dropCursor.position());
    }
    if (insertImagesFromMimeData(event->mimeData(), targetSource)) {
        event->acceptProposedAction();
        setFocus();
    } else {
        event->ignore();
    }
}

void MarkdownEdit::showEvent(QShowEvent *event)
{
    QTextEdit::showEvent(event);
    if (source_->toPlainText().contains(QStringLiteral("record-image:"))) {
        force_ = true;
    }
    refresh();
}

void MarkdownEdit::hideEvent(QHideEvent *event)
{
    stopDragAutoScroll();
    hideFloatingToolbars();
    QTextEdit::hideEvent(event);
}

void MarkdownEdit::resizeEvent(QResizeEvent *event)
{
    QTextEdit::resizeEvent(event);
    const int newWidth = viewport()->width();
    if (qAbs(newWidth - lastViewportWidth_) >= 4 && snapshot_.contains(QStringLiteral("record-image:"))) {
        refreshTimer_.start(16);
    }
    updateFloatingToolbars();
}

void MarkdownEdit::focusInEvent(QFocusEvent *event)
{
    QTextEdit::focusInEvent(event);
    updateFloatingToolbars();
    viewport()->update();
}

void MarkdownEdit::focusOutEvent(QFocusEvent *event)
{
    QTextEdit::focusOutEvent(event);
    if (event->reason() == Qt::PopupFocusReason) return;
    stopDragAutoScroll();
    if (event->reason() == Qt::ActiveWindowFocusReason) {
        if (dragMode_ == DragMode::Resizing) {
            dragMode_ = DragMode::None;
            resizeHandle_ = ResizeHandle::None;
            force_ = true;
            refresh();
        } else if (dragMode_ != DragMode::None) {
            dragMode_ = DragMode::None;
            moveTargetBlock_ = -1;
            moveIndicatorRect_ = {};
        }
        hideFloatingToolbars();
        viewport()->update();
        return;
    }
    clearImageSelection();
    cursorActivated_ = false;
    hideFloatingToolbars();
    refreshTimer_.start(0);
}

void MarkdownEdit::paintEvent(QPaintEvent *event)
{
    QTextEdit::paintEvent(event);

    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing, true);

    if (!isReadOnly() && (hasFocus() || dragMode_ != DragMode::None)) {
        RenderedImageInfo selected;
        if (findSelectedImage(&selected)) {
            const QRectF r = selected.visualViewportRect;
            p.setPen(QPen(UiTheme::Accent, 2.0));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(-1.0, -1.0, 1.0, 1.0), 6.0, 6.0);

            if (dragMode_ != DragMode::MovingImage) {
                for (const auto &[handle, box] : resizeHandles(r)) {
                    Q_UNUSED(handle);
                    p.setBrush(UiTheme::Surface);
                    p.setPen(QPen(UiTheme::Accent, 1.6));
                    p.drawRoundedRect(box, 2.0, 2.0);
                }
            }

            if (dragMode_ == DragMode::Resizing) {
                const QString badge = QStringLiteral("%1 × %2").arg(liveResizeWidth_).arg(liveResizeHeight_);
                QFont f = font();
                f.setPointSizeF(9.5);
                f.setWeight(QFont::DemiBold);
                p.setFont(f);
                const QFontMetrics fm(f);
                const QSize textSize = fm.size(Qt::TextSingleLine, badge);
                const QRectF pill(r.center().x() - (textSize.width() + 14) * 0.5,
                                  r.bottom() - textSize.height() - 12,
                                  textSize.width() + 14, textSize.height() + 6);
                QColor bg = UiTheme::Surface;
                bg.setAlpha(235);
                p.setBrush(bg);
                p.setPen(QPen(UiTheme::Accent, 1.0));
                p.drawRoundedRect(pill, 5.0, 5.0);
                p.setPen(UiTheme::Text);
                p.drawText(pill, Qt::AlignCenter, badge);
            }
        }

        if (dragMode_ == DragMode::MovingImage && moveIndicatorRect_.isValid()) {
            p.setPen(Qt::NoPen);
            p.setBrush(UiTheme::Accent);
            p.drawRoundedRect(moveIndicatorRect_, 2.0, 2.0);

            const QString hint = QStringLiteral("松开：移动到此处");
            QFont f = font();
            f.setPointSizeF(9.5);
            f.setWeight(QFont::DemiBold);
            p.setFont(f);
            const QFontMetrics fm(f);
            const QSize textSize = fm.size(Qt::TextSingleLine, hint);
            const qreal bx = qBound(8.0, dragCurrentPos_.x() + 14.0, qMax(8.0, viewport()->width() - textSize.width() - 24.0));
            const qreal by = qBound(8.0, dragCurrentPos_.y() - textSize.height() - 14.0, qMax(8.0, viewport()->height() - textSize.height() - 14.0));
            const QRectF pill(bx, by, textSize.width() + 16, textSize.height() + 8);
            QColor bg = UiTheme::Surface;
            bg.setAlpha(240);
            p.setBrush(bg);
            p.setPen(QPen(UiTheme::Accent, 1.2));
            p.drawRoundedRect(pill, 6.0, 6.0);
            p.setPen(UiTheme::Text);
            p.drawText(pill, Qt::AlignCenter, hint);
        }
    }

    if (externalFileDragActive_ && externalDropIndicatorY_ >= 0) {
        const qreal y = qBound(2.0, externalDropIndicatorY_, qreal(viewport()->height()) - 4.0);
        p.setPen(Qt::NoPen);
        p.setBrush(UiTheme::Accent);
        p.drawRoundedRect(QRectF(12.0, y, qMax(24.0, qreal(viewport()->width()) - 24.0), 3.0), 1.5, 1.5);
    }
}

void MarkdownEdit::mousePressEvent(QMouseEvent *event)
{
    if (!isReadOnly() && event->button() == Qt::LeftButton) {
        const QPointF pos = event->position();
        RenderedImageInfo selected;
        if (findSelectedImage(&selected)) {
            const ResizeHandle handle = hitResizeHandle(selected.visualViewportRect, pos);
            if (handle != ResizeHandle::None) {
                dragMode_ = DragMode::Resizing;
                resizeHandle_ = handle;
                dragStartPos_ = pos;
                resizeStartWidth_ = selected.visualViewportRect.width();
                resizeAspect_ = selected.visualViewportRect.width() > 0
                    ? selected.visualViewportRect.height() / selected.visualViewportRect.width() : 1.0;
                liveResizeWidth_ = int(std::round(resizeStartWidth_));
                liveResizeHeight_ = int(std::round(selected.visualViewportRect.height()));
                resizeMoved_ = false;
                resizeViewPos_ = selected.viewPos;
                resizeSourceStart_ = selected.sourceStart;
                resizeSourceLength_ = selected.sourceLength;
                resizeImageId_ = selected.id;
                resizeImageAlt_ = selected.alt;
                resizeAlign_ = selected.align;
                hideFloatingToolbars();
                setFocus();
                viewport()->update();
                event->accept();
                return;
            }
        }
        RenderedImageInfo hit;
        if (imageAtViewportPos(pos, &hit)) {
            selectedImageSourceStart_ = hit.sourceStart;
            dragMode_ = DragMode::PendingMove;
            dragStartPos_ = pos;
            dragCurrentPos_ = pos;
            position_ = anchor_ = qBound(0, hit.sourceStart + hit.sourceLength, int(snapshot_.size()));
            setCursorWidth(0);
            setFocus();
            // Collapse any previously active Markdown block (e.g. "## Heading") immediately.
            refresh();
            updateFloatingToolbars();
            viewport()->update();
            event->accept();
            return;
        }
        clearImageSelection();
    }

    selecting_ = event->button() == Qt::LeftButton;
    if (selecting_ && colorToolbar_) colorToolbar_->hide();
    QTextEdit::mousePressEvent(event);
    if (selecting_ && !isReadOnly()) rememberCursor();
}

void MarkdownEdit::mouseMoveEvent(QMouseEvent *event)
{
    const QPointF pos = event->position();
    if (dragMode_ == DragMode::Resizing) {
        const qreal dx = pos.x() - dragStartPos_.x();
        const qreal dy = pos.y() - dragStartPos_.y();
        const bool leftSide = resizeHandle_ == ResizeHandle::TopLeft
            || resizeHandle_ == ResizeHandle::BottomLeft || resizeHandle_ == ResizeHandle::MidLeft;
        const bool topSide = resizeHandle_ == ResizeHandle::TopLeft || resizeHandle_ == ResizeHandle::TopRight;
        const bool corner = resizeHandle_ != ResizeHandle::MidLeft && resizeHandle_ != ResizeHandle::MidRight;

        const qreal outX = leftSide ? -dx : dx;
        const qreal outY = topSide ? -dy : dy;
        qreal deltaW = 0;
        if (!corner) {
            deltaW = (resizeAlign_ == MarkdownText::ImageAlign::Center ? 2.0 : 1.0) * outX;
        } else {
            // Least-squares projection onto the corner's aspect-locked diagonal avoids
            // wild jitter or sign inversion on very wide panoramic or very tall screenshots.
            const qreal vx = (resizeAlign_ == MarkdownText::ImageAlign::Center) ? 0.5 : 1.0;
            const qreal vy = qMax(0.05, resizeAspect_);
            deltaW = (outX * vx + outY * vy) / (vx * vx + vy * vy);
        }
        const int maxW = maxAllowedImageWidth();
        const int newW = qBound(48, int(std::round(resizeStartWidth_ + deltaW)), maxW);
        const int newH = qMax(24, int(std::round(newW * resizeAspect_)));
        if (newW != liveResizeWidth_ || newH != liveResizeHeight_) {
            resizeMoved_ = true;
            liveResizeWidth_ = newW;
            liveResizeHeight_ = newH;
            if (resizeViewPos_ >= 0 && resizeViewPos_ < document()->characterCount() - 1) {
                updating_ = true;
                QTextCursor c(document());
                c.setPosition(resizeViewPos_);
                c.setPosition(resizeViewPos_ + 1, QTextCursor::KeepAnchor);
                QTextCharFormat fmt = c.charFormat();
                if (fmt.objectType() == MarkdownText::ImageObjectType) {
                    fmt.setProperty(MarkdownText::ImageWidthProperty, qreal(newW));
                    fmt.setProperty(MarkdownText::ImageHeightProperty, qreal(newH));
                    c.setCharFormat(fmt);
                    document()->markContentsDirty(resizeViewPos_, 1);
                }
                updating_ = false;
            }
            viewport()->update();
        }
        event->accept();
        return;
    }

    if (dragMode_ == DragMode::PendingMove) {
        if ((pos - dragStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
            dragMode_ = DragMode::MovingImage;
            hideFloatingToolbars();
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
    }
    if (dragMode_ == DragMode::MovingImage) {
        dragCurrentPos_ = pos;
        updateDragAutoScroll(pos);
        computeImageDropTarget(pos);
        viewport()->update();
        event->accept();
        return;
    }

    QTextEdit::mouseMoveEvent(event);
    if (!selecting_) updateHoverCursor(pos);
}

void MarkdownEdit::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!isReadOnly() && event->button() == Qt::LeftButton && imageAtViewportPos(event->position(), nullptr)) {
        event->accept();
        return;
    }
    selecting_ = event->button() == Qt::LeftButton;
    QTextEdit::mouseDoubleClickEvent(event);
    if (selecting_ && !isReadOnly()) rememberCursor();
}

void MarkdownEdit::mouseReleaseEvent(QMouseEvent *event)
{
    stopDragAutoScroll();
    if (dragMode_ == DragMode::Resizing) {
        const bool moved = resizeMoved_;
        const int finalWidth = liveResizeWidth_;
        const int srcStart = resizeSourceStart_;
        const int srcLen = resizeSourceLength_;
        const QString id = resizeImageId_;
        const QString alt = resizeImageAlt_;
        const auto align = resizeAlign_;
        dragMode_ = DragMode::None;
        resizeHandle_ = ResizeHandle::None;
        resizeMoved_ = false;
        if (moved) {
            updateImageToken(srcStart, srcLen, id, alt, finalWidth, align);
        } else {
            updateFloatingToolbars();
            viewport()->update();
        }
        updateHoverCursor(event->position());
        event->accept();
        return;
    }
    if (dragMode_ == DragMode::MovingImage) {
        dragMode_ = DragMode::None;
        commitImageMove();
        moveTargetBlock_ = -1;
        moveIndicatorRect_ = {};
        updateHoverCursor(event->position());
        viewport()->update();
        event->accept();
        return;
    }
    if (dragMode_ == DragMode::PendingMove) {
        dragMode_ = DragMode::None;
        updateFloatingToolbars();
        updateHoverCursor(event->position());
        event->accept();
        return;
    }

    QTextEdit::mouseReleaseEvent(event);
    selecting_ = false;
    refresh();
    updateFloatingToolbars();
}

int MarkdownEdit::currentTable(int *row, int *column) const
{
    for (int i = 0; i < blocks_.size(); ++i) {
        const auto &b = blocks_[i];
        if (b.kind != MarkdownText::Kind::Table || position_ < b.start || position_ > b.start + int(b.text.size())) continue;
        for (int r = 0; r < b.rows.size(); ++r) for (int c = 0; c < b.rows[r].size(); ++c) {
            const auto cell = b.rows[r][c];
            if (position_ >= b.start + cell.start && position_ <= b.start + cell.start + cell.length) {
                if (row) *row = r;
                if (column) *column = c;
                return i;
            }
        }
    }
    return -1;
}

bool MarkdownEdit::tableMove(bool backward)
{
    int row, col; const int i = currentTable(&row, &col); if (i < 0) return false;
    const auto b = blocks_[i]; const int columns = int(b.rows[0].size());
    int next = row * columns + col + (backward ? -1 : 1);
    if (next < 0) { setSourceCursor(b.start); return true; }
    if (next >= b.rows.size() * columns) { tableOperation(0); return true; }
    const auto cell = b.rows[next / columns][next % columns];
    setSourceCursor(b.start + cell.start + cell.length, b.start + cell.start); ensureCursorVisible(); return true;
}

void MarkdownEdit::tableOperation(int operation)
{
    int row, col; const int index = currentTable(&row, &col); if (index < 0) return;
    const auto b = blocks_[index];
    QVector<QStringList> rows;
    for (const auto &line : b.rows) {
        QStringList values; for (const auto &c : line) values.append(b.text.mid(c.start, c.length)); rows.append(values);
    }
    auto alignment = b.alignments;
    if (operation == 0) { QStringList values; for (int c = 0; c < rows[0].size(); ++c) values.append(QString()); rows.insert(row + 1, values); ++row; col = 0; }
    if (operation == 1) { if (row == 0) return; rows.removeAt(row); row = qMin(row, int(rows.size()) - 1); }
    if (operation == 2) { for (auto &line : rows) line.insert(col + 1, QString()); alignment.insert(col + 1, Qt::AlignLeft); ++col; }
    if (operation == 3) { if (rows[0].size() == 1) return; for (auto &line : rows) line.removeAt(col); alignment.removeAt(col); col = qMin(col, int(rows[0].size()) - 1); }
    QStringList lines;
    for (int r = 0; r < rows.size(); ++r) {
        lines.append("| " + rows[r].join(" | ") + " |");
        if (r == 0) {
            QStringList separators; for (auto a : alignment) separators.append(a == Qt::AlignRight ? "---:" : a == Qt::AlignHCenter ? ":---:" : "---");
            lines.append("| " + separators.join(" | ") + " |");
        }
    }
    replaceSource(b.start, int(b.text.size()), lines.join('\n'));
    const auto fresh = MarkdownText::parse(lines.join('\n')).first();
    setSourceCursor(b.start + fresh.rows[row][col].start);
}

void MarkdownEdit::contextMenuEvent(QContextMenuEvent *event)
{
    const QPoint viewportPos = viewport()->mapFrom(this, event->pos());
    RenderedImageInfo hit;
    if (imageAtViewportPos(viewportPos, &hit)) {
        if (!isReadOnly()) selectImageAtSource(hit.sourceStart);
        QMenu menu(this);
        menu.addAction(QStringLiteral("复制图片"), this, [this, hit] { copyImageToClipboard(hit); });
        if (imageStore_ && imageStore_->hasImage(hit.id)) {
            menu.addAction(QStringLiteral("图片另存为…"), this, [this, hit] { exportImageDialog(hit); });
        }
        if (!isReadOnly()) {
            menu.addSeparator();
            const std::pair<QString, MarkdownText::ImageAlign> alignments[] = {
                {QStringLiteral("居左"), MarkdownText::ImageAlign::Left},
                {QStringLiteral("居中"), MarkdownText::ImageAlign::Center},
                {QStringLiteral("居右"), MarkdownText::ImageAlign::Right},
            };
            for (const auto &[label, align] : alignments) {
                auto *act = menu.addAction(label, this, [this, align] { setSelectedImageAlign(align); });
                act->setCheckable(true);
                act->setChecked(hit.align == align);
            }
            menu.addSeparator();
            menu.addAction(QStringLiteral("恢复默认尺寸"), this, [this] { setSelectedImageWidth(0); });
            menu.addAction(QStringLiteral("删除图片"), this, &MarkdownEdit::deleteSelectedImage);
        }
        menu.exec(event->globalPos());
        return;
    }

    QMenu menu(this);
    auto *copyAction = menu.addAction(QStringLiteral("复制"), QKeySequence::Copy, this, &QTextEdit::copy);
    copyAction->setEnabled(textCursor().hasSelection());
    menu.addAction(QStringLiteral("全选"), QKeySequence::SelectAll, this, &QTextEdit::selectAll);
    if (!isReadOnly()) {
        menu.addSeparator();
        menu.addAction(QStringLiteral("撤销"), QKeySequence::Undo, this, [this] { history(false); })->setEnabled(source_->document()->isUndoAvailable());
        menu.addAction(QStringLiteral("重做"), QKeySequence::Redo, this, [this] { history(true); })->setEnabled(source_->document()->isRedoAvailable());
        menu.addAction(QStringLiteral("剪切"), QKeySequence::Cut, this, [this] { copy(); editTextProtectingImages(qMin(position_, anchor_), qAbs(position_ - anchor_), {}); })->setEnabled(textCursor().hasSelection());
        const auto *clip = QApplication::clipboard()->mimeData();
        const bool canPaste = clip && (clip->hasText() || (imageStore_ && (clip->hasFormat(RecordImageMimeType) || RecordImageStore::hasImageMimeData(clip))));
        menu.addAction(QStringLiteral("粘贴"), QKeySequence::Paste, this, [this] { insertFromMimeData(QApplication::clipboard()->mimeData()); })->setEnabled(canPaste);
        if (clip && imageStore_ && RecordImageStore::hasImageMimeData(clip) && !shouldPasteImage(clip)) {
            menu.addAction(QStringLiteral("粘贴为图片"), this, [this] { insertImagesFromMimeData(QApplication::clipboard()->mimeData(), -1); });
        }

        menu.addSeparator();
        TextColorToolbar::addColorMenu(&menu, this, hasColorableSelection(), [this](MarkdownText::TextColor color) {
            applyColorToSelection(color);
        });
        if (imageStore_) {
            menu.addAction(QStringLiteral("插入图片…"), this, &MarkdownEdit::pickAndInsertImages);
        }

        int row, col;
        if (currentTable(&row, &col) >= 0) {
            menu.addSeparator();
            menu.addAction(QStringLiteral("在下方插入行"), this, [this] { tableOperation(0); });
            menu.addAction(QStringLiteral("删除当前行"), this, [this] { tableOperation(1); })->setEnabled(row > 0);
            menu.addAction(QStringLiteral("在右侧插入列"), this, [this] { tableOperation(2); });
            menu.addAction(QStringLiteral("删除当前列"), this, [this] { tableOperation(3); })->setEnabled(blocks_[currentTable()].rows[0].size() > 1);
        }
        menu.addSeparator(); menu.addAction(QStringLiteral("编辑整篇 Markdown 源码"), this, &MarkdownEdit::sourceModeRequested);
    }
    menu.exec(event->globalPos());
}

void MarkdownEdit::changeEvent(QEvent *event)
{
    QTextEdit::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        // Re-render presentation only; source, undo history and selection survive.
        imageHandler_->clearCache();
        force_ = true;
        refreshTimer_.start(0);
    }
}
