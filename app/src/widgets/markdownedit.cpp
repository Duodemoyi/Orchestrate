#include "markdownedit.h"
#include "markdownimagecontroller.h"
#include "mathpreview.h"
#include "recordimagestore.h"
#include "textcolortoolbar.h"
#include "textlayoutguard.h"
#include "ui/theme.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QHideEvent>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTextLayout>
#include <QTextTable>
#include <algorithm>
#include <cmath>

void MarkdownEdit::applyMinimalDiff(QPlainTextEdit *source, const QString &before, const QString &after)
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

MarkdownEdit::MarkdownEdit(QPlainTextEdit *source, QWidget *parent)
    : QTextEdit(parent), images_(std::make_unique<MarkdownImageController>(*this)),
      source_(source), math_(new MathPreview(this)),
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
    if (updating_ || composing_ || selecting_ || images_->resizing()) return;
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

    images_->validateSelection();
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
        || images_->dragging()) {
        hideFloatingToolbars();
        return;
    }
    auto *host = window();
    if (!host) return;
    const QRect editorBounds(viewport()->mapTo(host, viewport()->rect().topLeft()),
                             viewport()->mapTo(host, viewport()->rect().bottomRight()));

    RenderedImageInfo selected;
    if (images_->findSelectedImage(&selected)) {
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

bool MarkdownEdit::hasSelectedImage() const { return images_->hasSelectedImage(); }
bool MarkdownEdit::selectImageAtSource(int start) { return images_->selectImageAtSource(start); }
void MarkdownEdit::clearImageSelection() { images_->clearImageSelection(); }
bool MarkdownEdit::setSelectedImageAlign(MarkdownText::ImageAlign align) { return images_->setSelectedImageAlign(align); }
bool MarkdownEdit::setSelectedImageWidth(int width) { return images_->setSelectedImageWidth(width); }
void MarkdownEdit::deleteSelectedImage() { images_->deleteSelectedImage(); }
QRectF MarkdownEdit::imageRectInViewport(int start) const { return images_->imageRectInViewport(start); }

void MarkdownEdit::dragEnterEvent(QDragEnterEvent *event) { images_->dragEnterEvent(event); }
void MarkdownEdit::dragMoveEvent(QDragMoveEvent *event) { images_->dragMoveEvent(event); }
void MarkdownEdit::dragLeaveEvent(QDragLeaveEvent *event) { images_->dragLeaveEvent(event); }
void MarkdownEdit::dropEvent(QDropEvent *event) { images_->dropEvent(event); }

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
    images_->stopDragAutoScroll();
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
    images_->stopDragAutoScroll();
    if (event->reason() == Qt::ActiveWindowFocusReason) {
        images_->cancelDrag();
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
    images_->paint();
}

void MarkdownEdit::mousePressEvent(QMouseEvent *event)
{
    if (images_->mousePressEvent(event)) return;
    selecting_ = event->button() == Qt::LeftButton;
    if (selecting_ && colorToolbar_) colorToolbar_->hide();
    QTextEdit::mousePressEvent(event);
    if (selecting_ && !isReadOnly()) rememberCursor();
}

void MarkdownEdit::mouseMoveEvent(QMouseEvent *event)
{
    if (images_->mouseMoveEvent(event)) return;
    QTextEdit::mouseMoveEvent(event);
    if (!selecting_) images_->updateHoverCursor(event->position());
}

void MarkdownEdit::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!isReadOnly() && event->button() == Qt::LeftButton && images_->imageAtViewportPos(event->position(), nullptr)) {
        event->accept();
        return;
    }
    selecting_ = event->button() == Qt::LeftButton;
    QTextEdit::mouseDoubleClickEvent(event);
    if (selecting_ && !isReadOnly()) rememberCursor();
}

void MarkdownEdit::mouseReleaseEvent(QMouseEvent *event)
{
    if (images_->mouseReleaseEvent(event)) return;
    QTextEdit::mouseReleaseEvent(event);
    selecting_ = false;
    refresh();
    updateFloatingToolbars();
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
