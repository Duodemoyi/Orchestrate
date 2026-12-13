#include "markdownimagecontroller.h"
#include "recordimagestore.h"
#include "ui/theme.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QDragEnterEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTextLayout>
#include <QTextBlock>
#include <cmath>

namespace {
constexpr qreal HandleVisualSize = 8.0;
constexpr qreal HandleHitHalf = 7.0;
}

MarkdownImageController::MarkdownImageController(MarkdownEdit &editor) : editor_(editor)
{
    autoScrollTimer_.setInterval(30);
    QObject::connect(&autoScrollTimer_, &QTimer::timeout, &autoScrollTimer_, [this] { onDragAutoScroll(); });
}

void MarkdownImageController::updateDragAutoScroll(const QPointF &viewportPos)
{
    constexpr qreal EdgeZone = 28.0;
    const qreal h = qreal(editor_.viewport()->height());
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

void MarkdownImageController::stopDragAutoScroll()
{
    autoScrollDelta_ = 0;
    if (autoScrollTimer_.isActive()) autoScrollTimer_.stop();
}

void MarkdownImageController::onDragAutoScroll()
{
    if (autoScrollDelta_ == 0 || (dragMode_ != DragMode::MovingImage && !externalFileDragActive_)) {
        stopDragAutoScroll();
        return;
    }
    auto *sb = editor_.verticalScrollBar();
    const int before = sb->value();
    sb->setValue(before + autoScrollDelta_);
    if (sb->value() == before) return;
    if (dragMode_ == DragMode::MovingImage) {
        computeImageDropTarget(dragCurrentPos_);
        editor_.viewport()->update();
    } else if (externalFileDragActive_) {
        qreal indicatorY = -1;
        if (computeBlockDropBoundary(externalDragPos_, nullptr, nullptr, &indicatorY)) {
            externalDropIndicatorY_ = indicatorY;
        }
        editor_.viewport()->update();
    }
}

QVector<MarkdownImageController::RenderedImageInfo> MarkdownImageController::renderedImages() const
{
    QVector<RenderedImageInfo> list;
    auto *layout = editor_.document()->documentLayout();
    if (!layout) return list;
    // Ensure editor_.document layout has computed positions before querying rects.
    layout->documentSize();
    const QPointF scrollOffset(editor_.horizontalScrollBar()->value(), editor_.verticalScrollBar()->value());

    for (QTextBlock block = editor_.document()->begin(); block.isValid(); block = block.next()) {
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
            if (!editor_.blocks_.isEmpty() && !editor_.offsets_.isEmpty()) {
                auto it = std::upper_bound(editor_.offsets_.begin(), editor_.offsets_.end(), viewPos);
                const int blockIdx = qMax(0, int(it - editor_.offsets_.begin()) - 1);
                if (blockIdx < editor_.blocks_.size()) {
                    const auto &b = editor_.blocks_[blockIdx];
                    if (b.kind == MarkdownText::Kind::Image) {
                        srcStart = b.start + b.image.start;
                        srcLen = b.image.length;
                    } else {
                        const int mappedStart = editor_.sourcePosition(viewPos);
                        const int storedLen = fmt.intProperty(MarkdownText::ImageSourceLengthProperty);
                        if (mappedStart >= 0 && storedLen > 0 && mappedStart + storedLen <= editor_.snapshot_.size()
                            && editor_.snapshot_.mid(mappedStart, storedLen).contains(id)) {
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
            if (srcStart < 0 || srcLen <= 0 || srcStart + srcLen > editor_.snapshot_.size()) continue;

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

bool MarkdownImageController::findSelectedImage(RenderedImageInfo *out) const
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

bool MarkdownImageController::imageAtViewportPos(const QPointF &pos, RenderedImageInfo *out) const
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

QRectF MarkdownImageController::imageRectInViewport(int sourceStart) const
{
    for (const auto &info : renderedImages()) {
        if (info.sourceStart == sourceStart) return info.visualViewportRect;
    }
    return {};
}

bool MarkdownImageController::selectImageAtSource(int sourceStart)
{
    if (editor_.isReadOnly()) return false;
    selectedImageSourceStart_ = sourceStart;
    RenderedImageInfo info;
    if (!findSelectedImage(&info)) {
        selectedImageSourceStart_ = -1;
        editor_.setCursorWidth(1);
        editor_.hideFloatingToolbars();
        editor_.viewport()->update();
        return false;
    }
    editor_.setCursorWidth(0);
    editor_.updateFloatingToolbars();
    editor_.viewport()->update();
    return true;
}

void MarkdownImageController::clearImageSelection()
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
    editor_.setCursorWidth(1);
    if (editor_.imageToolbar_) editor_.imageToolbar_->hide();
    if (wasResizing) {
        editor_.force_ = true;
        editor_.refresh();
    }
    if (wasResizing || wasMoving) {
        editor_.viewport()->setCursor(Qt::IBeamCursor);
    }
    editor_.viewport()->update();
}

QVector<QPair<MarkdownImageController::ResizeHandle, QRectF>> MarkdownImageController::resizeHandles(const QRectF &r) const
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
        {ResizeHandle::Top, box(QPointF(r.center().x(), r.top()))},
        {ResizeHandle::Bottom, box(QPointF(r.center().x(), r.bottom()))},
        {ResizeHandle::MidLeft, box(QPointF(r.left(), r.center().y()))},
        {ResizeHandle::MidRight, box(QPointF(r.right(), r.center().y()))},
    };
}

MarkdownImageController::ResizeHandle MarkdownImageController::hitResizeHandle(const QRectF &visualRect, const QPointF &pos) const
{
    for (const auto &[handle, box] : resizeHandles(visualRect)) {
        const QRectF hit(box.center().x() - HandleHitHalf, box.center().y() - HandleHitHalf,
                         HandleHitHalf * 2.0, HandleHitHalf * 2.0);
        if (hit.contains(pos)) return handle;
    }
    return ResizeHandle::None;
}

void MarkdownImageController::updateHoverCursor(const QPointF &pos)
{
    if (editor_.isReadOnly()) {
        editor_.viewport()->setCursor(Qt::IBeamCursor);
        return;
    }
    RenderedImageInfo selected;
    if (findSelectedImage(&selected)) {
        const ResizeHandle h = hitResizeHandle(selected.visualViewportRect, pos);
        if (h == ResizeHandle::TopLeft || h == ResizeHandle::BottomRight) {
            editor_.viewport()->setCursor(Qt::SizeFDiagCursor);
            return;
        }
        if (h == ResizeHandle::TopRight || h == ResizeHandle::BottomLeft) {
            editor_.viewport()->setCursor(Qt::SizeBDiagCursor);
            return;
        }
        if (h == ResizeHandle::Top || h == ResizeHandle::Bottom) {
            editor_.viewport()->setCursor(Qt::SizeVerCursor);
            return;
        }
        if (h == ResizeHandle::MidLeft || h == ResizeHandle::MidRight) {
            editor_.viewport()->setCursor(Qt::SizeHorCursor);
            return;
        }
    }
    if (imageAtViewportPos(pos, nullptr)) {
        editor_.viewport()->setCursor(Qt::OpenHandCursor);
        return;
    }
    editor_.viewport()->setCursor(Qt::IBeamCursor);
}

int MarkdownImageController::maxAllowedImageWidth() const
{
    const qreal vw = editor_.viewport()->width() > 60 ? qreal(editor_.viewport()->width()) : 640.0;
    return int(std::round(qMax(120.0, vw - 32.0)));
}

bool MarkdownImageController::updateImageToken(int sourceStart, int sourceLength, const QString &id,
                                    const QString &alt, int width, MarkdownText::ImageAlign align)
{
    const QString text = editor_.source_->toPlainText();
    if (sourceStart < 0 || sourceLength <= 0 || sourceStart + sourceLength > text.size()) return false;
    if (!text.mid(sourceStart, sourceLength).contains(id)) return false;
    const QString replacement = MarkdownText::formatImageMarkdown(id, alt, width, align);
    if (text.mid(sourceStart, sourceLength) == replacement) {
        selectedImageSourceStart_ = sourceStart;
        editor_.updateFloatingToolbars();
        editor_.viewport()->update();
        return true;
    }
    editor_.updating_ = true;
    auto cursor = editor_.source_->textCursor();
    cursor.beginEditBlock();
    cursor.setPosition(sourceStart);
    cursor.setPosition(sourceStart + sourceLength, QTextCursor::KeepAnchor);
    cursor.insertText(replacement);
    cursor.endEditBlock();
    editor_.source_->setTextCursor(cursor);
    editor_.position_ = editor_.anchor_ = cursor.position();
    editor_.updating_ = false;
    selectedImageSourceStart_ = sourceStart;
    editor_.force_ = true;
    editor_.refresh();
    return true;
}

bool MarkdownImageController::setSelectedImageAlign(MarkdownText::ImageAlign align)
{
    RenderedImageInfo info;
    if (editor_.isReadOnly() || !findSelectedImage(&info)) return false;
    int width = info.requestedWidth;
    if (width > 0) width = qBound(48, width, maxAllowedImageWidth());
    return updateImageToken(info.sourceStart, info.sourceLength, info.id, info.alt, width, align);
}

bool MarkdownImageController::setSelectedImageWidth(int width)
{
    RenderedImageInfo info;
    if (editor_.isReadOnly() || !findSelectedImage(&info)) return false;
    const int clamped = width > 0 ? qBound(48, width, maxAllowedImageWidth()) : 0;
    return updateImageToken(info.sourceStart, info.sourceLength, info.id, info.alt, clamped, info.align);
}

void MarkdownImageController::deleteSelectedImage()
{
    RenderedImageInfo info;
    if (editor_.isReadOnly() || !findSelectedImage(&info)) return;
    const QString raw = editor_.source_->toPlainText();
    int removeStart = info.sourceStart;
    int removeLen = info.sourceLength;

    // If the image sits alone on its line, remove its line break cleanly too.
    for (const auto &b : editor_.blocks_) {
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
    editor_.replaceSource(removeStart, removeLen, {});
}

QRectF MarkdownImageController::blockDocRect(int blockIndex) const
{
    if (blockIndex < 0 || blockIndex >= editor_.blocks_.size() || blockIndex >= editor_.offsets_.size()) return {};
    const auto &b = editor_.blocks_[blockIndex];
    if (b.kind == MarkdownText::Kind::Image) {
        const QRectF vis = imageRectInViewport(b.start + b.image.start);
        if (vis.isValid()) return vis.translated(editor_.horizontalScrollBar()->value(), editor_.verticalScrollBar()->value());
    }
    auto *layout = editor_.document()->documentLayout();
    if (!layout) return {};
    const int startPos = editor_.offsets_[blockIndex];
    const int endPos = qMin(editor_.document()->characterCount() - 1, startPos + editor_.rendered_[blockIndex].length());
    QTextBlock tb = editor_.document()->findBlock(startPos);
    if (!tb.isValid()) return {};
    QRectF rect = layout->blockBoundingRect(tb);
    for (QTextBlock cur = tb.next(); cur.isValid() && cur.position() <= endPos; cur = cur.next()) {
        rect = rect.united(layout->blockBoundingRect(cur));
    }
    return rect;
}

bool MarkdownImageController::computeBlockDropBoundary(const QPointF &viewportPos, int *blockIndex,
                                            bool *after, qreal *indicatorY, int skipBlock) const
{
    if (editor_.blocks_.isEmpty()) return false;
    const qreal scrollY = editor_.verticalScrollBar()->value();
    const qreal docY = viewportPos.y() + scrollY;

    int best = -1;
    QRectF bestRect;
    for (int i = 0; i < editor_.blocks_.size(); ++i) {
        if (i == skipBlock && editor_.blocks_.size() > 1) continue;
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

void MarkdownImageController::computeImageDropTarget(const QPointF &viewportPos)
{
    moveTargetBlock_ = -1;
    moveIndicatorRect_ = {};
    if (editor_.blocks_.isEmpty()) return;

    int draggedBlock = -1;
    for (int i = 0; i < editor_.blocks_.size(); ++i) {
        if (editor_.blocks_[i].kind == MarkdownText::Kind::Image
            && editor_.blocks_[i].start + editor_.blocks_[i].image.start == selectedImageSourceStart_) {
            draggedBlock = i;
            break;
        }
    }

    int bestBlock = -1;
    bool after = false;
    qreal lineY = -1;
    if (!computeBlockDropBoundary(viewportPos, &bestBlock, &after, &lineY, draggedBlock)) return;

    const qreal vw = qMax(1.0, qreal(editor_.viewport()->width()));
    moveTargetBlock_ = bestBlock;
    moveAfterBlock_ = after;
    moveIndicatorRect_ = QRectF(12.0, qBound(2.0, lineY, qreal(editor_.viewport()->height()) - 4.0), vw - 24.0, 3.0);
}

void MarkdownImageController::commitImageMove()
{
    if (moveTargetBlock_ < 0 || moveTargetBlock_ >= editor_.blocks_.size()) return;
    RenderedImageInfo info;
    if (!findSelectedImage(&info)) return;

    const QString raw = editor_.source_->toPlainText();
    int removeStart = info.sourceStart;
    int removeLen = info.sourceLength;
    int sourceBlock = -1;
    for (int i = 0; i < editor_.blocks_.size(); ++i) {
        if (editor_.blocks_[i].kind == MarkdownText::Kind::Image
            && editor_.blocks_[i].start + editor_.blocks_[i].image.start == info.sourceStart) {
            sourceBlock = i;
            removeStart = editor_.blocks_[i].start;
            removeLen = int(editor_.blocks_[i].text.size());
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
        editor_.updateFloatingToolbars();
        editor_.viewport()->update();
        return;
    }

    const auto &target = editor_.blocks_[moveTargetBlock_];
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
        editor_.updateFloatingToolbars();
        editor_.viewport()->update();
        return;
    }

    editor_.updating_ = true;
    editor_.applyMinimalDiff(editor_.source_, raw, updated);
    auto cursor = editor_.source_->textCursor();
    cursor.setPosition(newTokenStart + int(tokenMd.size()));
    editor_.source_->setTextCursor(cursor);
    editor_.position_ = editor_.anchor_ = cursor.position();
    editor_.updating_ = false;

    selectedImageSourceStart_ = newTokenStart;
    editor_.setCursorWidth(0);
    editor_.force_ = true;
    editor_.refresh();
}

void MarkdownImageController::dragEnterEvent(QDragEnterEvent *event)
{
    if (editor_.isReadOnly() || !editor_.imageStore_ || event->source() == &editor_ || event->source() == editor_.viewport()) {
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
            const QTextCursor c = editor_.cursorForPosition(event->position().toPoint());
            externalDropIndicatorY_ = editor_.cursorRect(c).bottom();
        }
        updateDragAutoScroll(event->position());
        event->acceptProposedAction();
        editor_.viewport()->update();
        return;
    }
    event->ignore();
}

void MarkdownImageController::dragMoveEvent(QDragMoveEvent *event)
{
    if (!externalFileDragActive_ || editor_.isReadOnly() || !editor_.imageStore_) {
        event->ignore();
        return;
    }
    externalDragPos_ = event->position();
    qreal indicatorY = -1;
    if (computeBlockDropBoundary(event->position(), nullptr, nullptr, &indicatorY)) {
        externalDropIndicatorY_ = indicatorY;
    } else {
        const QTextCursor c = editor_.cursorForPosition(event->position().toPoint());
        externalDropIndicatorY_ = editor_.cursorRect(c).bottom();
    }
    updateDragAutoScroll(event->position());
    event->acceptProposedAction();
    editor_.viewport()->update();
}

void MarkdownImageController::dragLeaveEvent(QDragLeaveEvent *event)
{
    stopDragAutoScroll();
    if (externalFileDragActive_) {
        externalFileDragActive_ = false;
        externalDropIndicatorY_ = -1;
        editor_.viewport()->update();
    }
    event->accept();
}

void MarkdownImageController::dropEvent(QDropEvent *event)
{
    stopDragAutoScroll();
    externalFileDragActive_ = false;
    externalDropIndicatorY_ = -1;
    editor_.viewport()->update();
    if (editor_.isReadOnly() || !editor_.imageStore_ || event->source() == &editor_ || event->source() == editor_.viewport()) {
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
        && blockIdx >= 0 && blockIdx < editor_.blocks_.size()) {
        const auto &b = editor_.blocks_[blockIdx];
        targetSource = after ? (b.start + int(b.text.size())) : b.start;
    } else {
        const QTextCursor dropCursor = editor_.cursorForPosition(event->position().toPoint());
        targetSource = editor_.sourcePosition(dropCursor.position());
    }
    if (editor_.insertImagesFromMimeData(event->mimeData(), targetSource)) {
        event->acceptProposedAction();
        editor_.setFocus();
    } else {
        event->ignore();
    }
}

void MarkdownImageController::cancelDrag()
{
    if (dragMode_ == DragMode::Resizing) {
        dragMode_ = DragMode::None;
        resizeHandle_ = ResizeHandle::None;
        editor_.force_ = true;
        editor_.refresh();
    } else if (dragMode_ != DragMode::None) {
        dragMode_ = DragMode::None;
        moveTargetBlock_ = -1;
        moveIndicatorRect_ = {};
    }
}

void MarkdownImageController::validateSelection()
{
    if (hasSelectedImage() && !findSelectedImage(nullptr)) {
        selectedImageSourceStart_ = -1;
        editor_.setCursorWidth(1);
    }
}

void MarkdownImageController::paint() const
{
    QPainter p(editor_.viewport());
    p.setRenderHint(QPainter::Antialiasing, true);

    if (!editor_.isReadOnly() && (editor_.hasFocus() || dragMode_ != DragMode::None)) {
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
                QFont f = editor_.font();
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
            QFont f = editor_.font();
            f.setPointSizeF(9.5);
            f.setWeight(QFont::DemiBold);
            p.setFont(f);
            const QFontMetrics fm(f);
            const QSize textSize = fm.size(Qt::TextSingleLine, hint);
            const qreal bx = qBound(8.0, dragCurrentPos_.x() + 14.0, qMax(8.0, editor_.viewport()->width() - textSize.width() - 24.0));
            const qreal by = qBound(8.0, dragCurrentPos_.y() - textSize.height() - 14.0, qMax(8.0, editor_.viewport()->height() - textSize.height() - 14.0));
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
        const qreal y = qBound(2.0, externalDropIndicatorY_, qreal(editor_.viewport()->height()) - 4.0);
        p.setPen(Qt::NoPen);
        p.setBrush(UiTheme::Accent);
        p.drawRoundedRect(QRectF(12.0, y, qMax(24.0, qreal(editor_.viewport()->width()) - 24.0), 3.0), 1.5, 1.5);
    }
}

bool MarkdownImageController::mousePressEvent(QMouseEvent *event)
{
    if (!editor_.isReadOnly() && event->button() == Qt::LeftButton) {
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
                editor_.hideFloatingToolbars();
                editor_.setFocus();
                editor_.viewport()->update();
                event->accept();
                return true;
            }
        }
        RenderedImageInfo hit;
        if (imageAtViewportPos(pos, &hit)) {
            selectedImageSourceStart_ = hit.sourceStart;
            dragMode_ = DragMode::PendingMove;
            dragStartPos_ = pos;
            dragCurrentPos_ = pos;
            editor_.position_ = editor_.anchor_ = qBound(0, hit.sourceStart + hit.sourceLength, int(editor_.snapshot_.size()));
            editor_.setCursorWidth(0);
            editor_.setFocus();
            // Collapse any previously active Markdown block (e.g. "## Heading") immediately.
            editor_.refresh();
            editor_.updateFloatingToolbars();
            editor_.viewport()->update();
            event->accept();
            return true;
        }
        clearImageSelection();
    }
    return false;
}

bool MarkdownImageController::mouseMoveEvent(QMouseEvent *event)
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
        if (resizeHandle_ == ResizeHandle::Top || resizeHandle_ == ResizeHandle::Bottom) {
            deltaW = (resizeHandle_ == ResizeHandle::Top ? -dy : dy) / qMax(0.05, resizeAspect_);
        } else if (!corner) {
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
            if (resizeViewPos_ >= 0 && resizeViewPos_ < editor_.document()->characterCount() - 1) {
                editor_.updating_ = true;
                QTextCursor c(editor_.document());
                c.setPosition(resizeViewPos_);
                c.setPosition(resizeViewPos_ + 1, QTextCursor::KeepAnchor);
                QTextCharFormat fmt = c.charFormat();
                if (fmt.objectType() == MarkdownText::ImageObjectType) {
                    fmt.setProperty(MarkdownText::ImageWidthProperty, qreal(newW));
                    fmt.setProperty(MarkdownText::ImageHeightProperty, qreal(newH));
                    c.setCharFormat(fmt);
                    editor_.document()->markContentsDirty(resizeViewPos_, 1);
                }
                editor_.updating_ = false;
            }
            editor_.viewport()->update();
        }
        event->accept();
        return true;
    }

    if (dragMode_ == DragMode::PendingMove) {
        if ((pos - dragStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
            dragMode_ = DragMode::MovingImage;
            editor_.hideFloatingToolbars();
            editor_.viewport()->setCursor(Qt::ClosedHandCursor);
        }
    }
    if (dragMode_ == DragMode::MovingImage) {
        dragCurrentPos_ = pos;
        updateDragAutoScroll(pos);
        computeImageDropTarget(pos);
        editor_.viewport()->update();
        event->accept();
        return true;
    }
    return false;
}

bool MarkdownImageController::mouseReleaseEvent(QMouseEvent *event)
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
            editor_.updateFloatingToolbars();
            editor_.viewport()->update();
        }
        updateHoverCursor(event->position());
        event->accept();
        return true;
    }
    if (dragMode_ == DragMode::MovingImage) {
        dragMode_ = DragMode::None;
        commitImageMove();
        moveTargetBlock_ = -1;
        moveIndicatorRect_ = {};
        updateHoverCursor(event->position());
        editor_.viewport()->update();
        event->accept();
        return true;
    }
    if (dragMode_ == DragMode::PendingMove) {
        dragMode_ = DragMode::None;
        editor_.updateFloatingToolbars();
        updateHoverCursor(event->position());
        event->accept();
        return true;
    }
    return false;
}
