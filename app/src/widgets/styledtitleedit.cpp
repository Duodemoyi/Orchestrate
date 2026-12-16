#include "styledtitleedit.h"
#include "textcolortoolbar.h"
#include "ui/theme.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTextLayout>
#include <algorithm>

StyledTitleEdit::StyledTitleEdit(QWidget *parent)
    : QTextEdit(parent), source_(new QPlainTextEdit(this))
{
    source_->hide();
    setAcceptRichText(false);
    setAcceptDrops(false);
    setUndoRedoEnabled(false);
    setTabChangesFocus(true);
    setLineWrapMode(QTextEdit::NoWrap);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    document()->setDocumentMargin(0);

    connect(this, &QTextEdit::cursorPositionChanged, this, &StyledTitleEdit::rememberCursor);
    connect(this, &QTextEdit::selectionChanged, this, &StyledTitleEdit::rememberCursor);
    connect(source_, &QPlainTextEdit::textChanged, this, [this] {
        if (updating_) return;
        refresh();
        emit textChanged(text());
    });
    updateFixedHeight();
    refresh();
}

StyledTitleEdit::~StyledTitleEdit()
{
    if (trackedHost_) trackedHost_->removeEventFilter(this);
    if (trackedParent_) trackedParent_->removeEventFilter(this);
    if (colorToolbar_) colorToolbar_->deleteLater();
}

QString StyledTitleEdit::sanitizeSingleLine(QString value)
{
    value.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    value.replace(QLatin1Char('\r'), QLatin1Char(' '));
    value.replace(QLatin1Char('\n'), QLatin1Char(' '));
    value.replace(QChar::ParagraphSeparator, QLatin1Char(' '));
    return value;
}

QString StyledTitleEdit::text() const
{
    return source_->toPlainText();
}

QString StyledTitleEdit::plainText() const
{
    return MarkdownText::stripColorMarkup(source_->toPlainText());
}

void StyledTitleEdit::setText(const QString &value)
{
    const QString clean = sanitizeSingleLine(value);
    if (clean == source_->toPlainText() && clean == snapshot_) return;
    updating_ = true;
    source_->setPlainText(clean);
    position_ = anchor_ = 0;
    updating_ = false;
    refresh();
    horizontalScrollBar()->setValue(0);
    emit textChanged(clean);
}

void StyledTitleEdit::insert(const QString &value)
{
    if (isReadOnly()) return;
    replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), value);
}

bool StyledTitleEdit::isUndoAvailable() const
{
    return source_->document()->isUndoAvailable();
}

void StyledTitleEdit::undo()
{
    history(false);
}

void StyledTitleEdit::redo()
{
    history(true);
}

void StyledTitleEdit::end(bool mark)
{
    position_ = int(snapshot_.size());
    if (!mark) anchor_ = position_;
    refresh();
}

QSize StyledTitleEdit::sizeHint() const
{
    const int h = fontMetrics().height() + 18;
    return QSize(260, qMax(32, h));
}

QSize StyledTitleEdit::minimumSizeHint() const
{
    const int h = fontMetrics().height() + 18;
    return QSize(120, qMax(32, h));
}

void StyledTitleEdit::updateFixedHeight()
{
    const int h = qMax(32, fontMetrics().height() + 18);
    setFixedHeight(h);
}

int StyledTitleEdit::sourcePosition(int viewPos) const
{
    if (sourcePositions_.isEmpty()) return 0;
    return sourcePositions_.at(qBound(0, viewPos, int(sourcePositions_.size()) - 1));
}

int StyledTitleEdit::viewPosition(int sourcePos) const
{
    if (sourcePositions_.isEmpty()) return 0;
    auto it = std::lower_bound(sourcePositions_.cbegin(), sourcePositions_.cend(), sourcePos);
    return qMin(int(it - sourcePositions_.cbegin()), int(sourcePositions_.size()) - 1);
}

void StyledTitleEdit::refresh()
{
    if (updating_ || composing_) return;
    const QString raw = source_->toPlainText();
    updating_ = true;
    MarkdownText::renderPlainColoredLine(*document(), raw, font(), &sourcePositions_);
    snapshot_ = raw;
    position_ = qBound(0, position_, int(snapshot_.size()));
    anchor_ = qBound(0, anchor_, int(snapshot_.size()));
    auto cursor = textCursor();
    const int maxView = qMax(0, document()->characterCount() - 1);
    cursor.setPosition(qBound(0, viewPosition(anchor_), maxView));
    cursor.setPosition(qBound(0, viewPosition(position_), maxView), QTextCursor::KeepAnchor);
    setTextCursor(cursor);
    verticalScrollBar()->setValue(0);
    if (hasFocus()) ensureCursorVisible();
    updating_ = false;
    updateColorToolbar();
}

void StyledTitleEdit::replaceSource(int start, int length, const QString &replacement)
{
    const QString clean = sanitizeSingleLine(replacement);
    const QString before = source_->toPlainText();
    const int total = int(before.size());
    updating_ = true;
    auto cursor = source_->textCursor();
    if (before.contains(QStringLiteral("{color:"))) {
        const auto res = MarkdownText::replacePreservingColorTags(before, start, length, clean, false);
        if (res.replaceLength > 0 || !res.replacement.isEmpty()) {
            cursor.setPosition(qBound(0, res.replaceStart, total));
            cursor.setPosition(qBound(0, res.replaceStart + res.replaceLength, total), QTextCursor::KeepAnchor);
            cursor.insertText(res.replacement);
        }
        cursor.setPosition(qBound(0, res.cursorPosition, int(source_->toPlainText().size())));
    } else {
        cursor.setPosition(qBound(0, start, total));
        cursor.setPosition(qBound(0, start + length, total), QTextCursor::KeepAnchor);
        cursor.insertText(clean);
        int newPos = cursor.position();
        const QString current = source_->toPlainText();
        const QString cleaned = MarkdownText::cleanupEmptyColorTags(current);
        if (cleaned != current) {
            const QString prefixClean = MarkdownText::cleanupEmptyColorTags(current.left(newPos));
            cursor.beginEditBlock();
            cursor.select(QTextCursor::Document);
            cursor.insertText(cleaned);
            cursor.endEditBlock();
            newPos = int(prefixClean.size());
        }
        cursor.setPosition(qBound(0, newPos, int(source_->toPlainText().size())));
    }
    source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false;
    refresh();
    emit textChanged(text());
}

void StyledTitleEdit::applyColorToSelection(MarkdownText::TextColor color)
{
    if (isReadOnly() || position_ == anchor_) return;
    const QString current = source_->toPlainText();
    const auto edited = MarkdownText::applyTextColor(current, anchor_, position_, color, false);
    if (edited.text == current) {
        updateColorToolbar();
        return;
    }
    updating_ = true;
    int cp = 0;
    const int minLen = qMin(int(current.size()), int(edited.text.size()));
    while (cp < minLen && current.at(cp) == edited.text.at(cp)) ++cp;
    int cs = 0;
    while (cs < minLen - cp && current.at(current.size() - 1 - cs) == edited.text.at(edited.text.size() - 1 - cs)) ++cs;
    auto cursor = source_->textCursor();
    cursor.beginEditBlock();
    cursor.setPosition(cp);
    cursor.setPosition(int(current.size()) - cs, QTextCursor::KeepAnchor);
    cursor.insertText(edited.text.mid(cp, int(edited.text.size()) - cp - cs));
    cursor.endEditBlock();
    cursor.setPosition(edited.selectionStart);
    cursor.setPosition(edited.selectionEnd, QTextCursor::KeepAnchor);
    source_->setTextCursor(cursor);
    anchor_ = edited.selectionStart;
    position_ = edited.selectionEnd;
    updating_ = false;
    refresh();
    emit textChanged(text());
}

void StyledTitleEdit::history(bool redo)
{
    updating_ = true;
    auto cursor = source_->textCursor();
    if (redo) source_->document()->redo(&cursor);
    else source_->document()->undo(&cursor);
    source_->setTextCursor(cursor);
    position_ = anchor_ = cursor.position();
    updating_ = false;
    refresh();
    emit textChanged(text());
}

void StyledTitleEdit::rememberCursor()
{
    if (updating_ || composing_ || snapshot_ != source_->toPlainText()) return;
    const auto cursor = textCursor();
    position_ = sourcePosition(cursor.position());
    anchor_ = sourcePosition(cursor.anchor());
    if (cursor.hasSelection()) {
        if (cursor.position() == 0) position_ = 0;
        if (cursor.anchor() == 0) anchor_ = 0;
        if (cursor.position() == document()->characterCount() - 1) position_ = int(snapshot_.size());
        if (cursor.anchor() == document()->characterCount() - 1) anchor_ = int(snapshot_.size());
    }
    updateColorToolbar();
}

void StyledTitleEdit::updateColorToolbar()
{
    if (isReadOnly() || selecting_ || !isVisible() || !hasFocus() || !textCursor().hasSelection()) {
        hideColorToolbar();
        return;
    }
    auto *host = window();
    if (!host) return;
    if (trackedHost_ != host) {
        if (trackedHost_) trackedHost_->removeEventFilter(this);
        trackedHost_ = host;
        if (trackedHost_) trackedHost_->installEventFilter(this);
    }
    auto *parent = parentWidget();
    if (trackedParent_ != parent) {
        if (trackedParent_) trackedParent_->removeEventFilter(this);
        trackedParent_ = parent;
        if (trackedParent_ && trackedParent_ != trackedHost_) trackedParent_->installEventFilter(this);
    }
    if (!colorToolbar_) {
        colorToolbar_ = new TextColorToolbar(host);
        connect(colorToolbar_, &TextColorToolbar::colorChosen, this, &StyledTitleEdit::applyColorToSelection);
    } else if (colorToolbar_->parentWidget() != host) {
        colorToolbar_->setParent(host);
    }
    const auto cur = textCursor();
    QTextCursor s(document());
    s.setPosition(cur.selectionStart());
    QTextCursor e(document());
    e.setPosition(cur.selectionEnd());
    QRect sel = cursorRect(s).united(cursorRect(e));
    sel = sel.intersected(viewport()->rect());
    if (sel.isEmpty()) sel = viewport()->rect();
    const QPoint tl = viewport()->mapTo(host, sel.topLeft());
    const QPoint br = viewport()->mapTo(host, sel.bottomRight());
    colorToolbar_->showNear(QRect(tl, br), {}, true);
}

void StyledTitleEdit::hideColorToolbar()
{
    if (colorToolbar_) colorToolbar_->hide();
}

void StyledTitleEdit::paintEvent(QPaintEvent *event)
{
    // NoWrap can suppress QTextEdit's native placeholder in a one-line viewport.
    // Leave the live editor in charge of selections and IME preedit.
    if (!hasFocus() && !composing_ && !textCursor().hasSelection()) {
        const bool empty = snapshot_.isEmpty();
        if (empty || (horizontalScrollBar()->maximum() > 0 && !snapshot_.contains("{color:"))) {
            QPainter painter(viewport());
            painter.setPen(empty ? UiTheme::Muted : UiTheme::Text);
            const QString label = empty ? placeholderText() : snapshot_;
            painter.drawText(viewport()->rect(), Qt::AlignLeft | Qt::AlignVCenter,
                             fontMetrics().elidedText(label, Qt::ElideRight, viewport()->width()));
            return;
        }
    }
    QTextEdit::paintEvent(event);
}

void StyledTitleEdit::keyPressEvent(QKeyEvent *event)
{
    if (isReadOnly()) { QTextEdit::keyPressEvent(event); return; }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        event->ignore();
        return;
    }
    if (event->matches(QKeySequence::Undo)) { history(false); return; }
    if (event->matches(QKeySequence::Redo)) { history(true); return; }
    if (event->matches(QKeySequence::Cut)) {
        copy();
        replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), {});
        return;
    }
    if (event->matches(QKeySequence::Paste)) {
        insertFromMimeData(QApplication::clipboard()->mimeData());
        return;
    }
    if (!event->text().isEmpty() && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        && event->key() != Qt::Key_Backspace && event->key() != Qt::Key_Delete && event->key() != Qt::Key_Escape) {
        replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), event->text());
        return;
    }
    if (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete) {
        const QString raw = source_->toPlainText();
        auto cursor = source_->textCursor();
        if (anchor_ != position_) {
            replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), {});
            return;
        }
        const bool back = event->key() == Qt::Key_Backspace;
        if (event->modifiers().testFlag(Qt::ControlModifier)) {
            const auto wordRange = MarkdownText::wordDeleteRange(raw, position_, back, false);
            if (wordRange.first >= 0) {
                replaceSource(wordRange.first, wordRange.second - wordRange.first, {});
                return;
            }
        }
        const int adjusted = MarkdownText::adjustCursorPastColorTag(raw, position_, back);
        cursor.setPosition(adjusted);
        cursor.movePosition(back
            ? (event->modifiers().testFlag(Qt::ControlModifier) ? QTextCursor::PreviousWord : QTextCursor::PreviousCharacter)
            : (event->modifiers().testFlag(Qt::ControlModifier) ? QTextCursor::NextWord : QTextCursor::NextCharacter),
            QTextCursor::KeepAnchor);
        replaceSource(cursor.selectionStart(), cursor.selectionEnd() - cursor.selectionStart(), {});
        return;
    }
    QTextEdit::keyPressEvent(event);
}

void StyledTitleEdit::inputMethodEvent(QInputMethodEvent *event)
{
    if (isReadOnly()) { event->ignore(); return; }
    const bool commit = !event->commitString().isEmpty() || event->replacementLength() != 0;
    if (commit || event->preeditString().isEmpty()) {
        updating_ = true;
        QInputMethodEvent clear;
        QTextEdit::inputMethodEvent(&clear);
        updating_ = false;
        composing_ = false;
        if (commit) {
            const int size = int(source_->toPlainText().size());
            const int start = event->replacementLength() || event->replacementStart()
                ? qBound(0, position_ + event->replacementStart(), size) : qMin(position_, anchor_);
            const int count = event->replacementLength() ? qMin(event->replacementLength(), size - start)
                                                         : qAbs(position_ - anchor_);
            replaceSource(start, count, event->commitString());
        } else {
            refresh();
        }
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

void StyledTitleEdit::insertFromMimeData(const QMimeData *data)
{
    if (isReadOnly() || !data || !data->hasText()) return;
    replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), data->text());
}

QMimeData *StyledTitleEdit::createMimeDataFromSelection() const
{
    auto *data = new QMimeData;
    const auto cursor = textCursor();
    const int start = cursor.selectionStart() == 0 ? 0 : sourcePosition(cursor.selectionStart());
    const int end = cursor.selectionEnd() == document()->characterCount() - 1 ? int(snapshot_.size()) : sourcePosition(cursor.selectionEnd());
    data->setText(MarkdownText::extractSelectionSource(snapshot_, start, end, false));
    return data;
}

void StyledTitleEdit::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    const bool hasSelection = textCursor().hasSelection();
    menu.addAction(QStringLiteral("复制"), QKeySequence::Copy, this, &QTextEdit::copy)->setEnabled(hasSelection);
    menu.addAction(QStringLiteral("全选"), QKeySequence::SelectAll, this, &QTextEdit::selectAll);
    if (!isReadOnly()) {
        menu.addSeparator();
        menu.addAction(QStringLiteral("撤销"), QKeySequence::Undo, this, [this] { history(false); })
            ->setEnabled(source_->document()->isUndoAvailable());
        menu.addAction(QStringLiteral("重做"), QKeySequence::Redo, this, [this] { history(true); })
            ->setEnabled(source_->document()->isRedoAvailable());
        menu.addAction(QStringLiteral("剪切"), QKeySequence::Cut, this, [this] {
            copy();
            replaceSource(qMin(position_, anchor_), qAbs(position_ - anchor_), {});
        })->setEnabled(hasSelection);
        menu.addAction(QStringLiteral("粘贴"), QKeySequence::Paste, this, [this] {
            insertFromMimeData(QApplication::clipboard()->mimeData());
        })->setEnabled(QApplication::clipboard()->mimeData()->hasText());
        menu.addSeparator();
        TextColorToolbar::addColorMenu(&menu, this, hasSelection, [this](MarkdownText::TextColor color) {
            applyColorToSelection(color);
        });
    }
    menu.exec(event->globalPos());
}

void StyledTitleEdit::focusOutEvent(QFocusEvent *event)
{
    QTextEdit::focusOutEvent(event);
    if (event->reason() != Qt::PopupFocusReason) hideColorToolbar();
}

void StyledTitleEdit::hideEvent(QHideEvent *event)
{
    hideColorToolbar();
    QTextEdit::hideEvent(event);
}

void StyledTitleEdit::resizeEvent(QResizeEvent *event)
{
    QTextEdit::resizeEvent(event);
    if (colorToolbar_ && colorToolbar_->isVisible()) updateColorToolbar();
}

void StyledTitleEdit::moveEvent(QMoveEvent *event)
{
    QTextEdit::moveEvent(event);
    if (colorToolbar_ && colorToolbar_->isVisible()) updateColorToolbar();
}

bool StyledTitleEdit::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == trackedHost_ || watched == trackedParent_)
        && (event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::LayoutRequest)) {
        if (colorToolbar_ && colorToolbar_->isVisible()) updateColorToolbar();
    }
    return QTextEdit::eventFilter(watched, event);
}

void StyledTitleEdit::changeEvent(QEvent *event)
{
    QTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
        updateFixedHeight();
    }
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange) {
        refresh();
    }
}

void StyledTitleEdit::mousePressEvent(QMouseEvent *event)
{
    selecting_ = event->button() == Qt::LeftButton;
    if (selecting_) hideColorToolbar();
    QTextEdit::mousePressEvent(event);
}

void StyledTitleEdit::mouseDoubleClickEvent(QMouseEvent *event)
{
    selecting_ = event->button() == Qt::LeftButton;
    QTextEdit::mouseDoubleClickEvent(event);
}

void StyledTitleEdit::mouseReleaseEvent(QMouseEvent *event)
{
    QTextEdit::mouseReleaseEvent(event);
    selecting_ = false;
    updateColorToolbar();
}

StyledTitleDelegate::StyledTitleDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

void StyledTitleDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                                const QModelIndex &index) const
{
    const QString markup = index.data(MarkupRole).toString();
    if (markup.isEmpty() || !markup.contains(QStringLiteral("{color:"))) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();

    // Paint background, focus rect and icon without default text.
    const QString fullPlain = opt.text;
    opt.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

    const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
    if (!textRect.isValid() || textRect.width() <= 0) return;

    const QFontMetrics fm(opt.font);
    const QString elided = fm.elidedText(fullPlain, opt.textElideMode, textRect.width());
    const bool wasElided = elided != fullPlain;
    const int keepPlainChars = wasElided ? qMax(0, int(elided.size()) - 1) : int(elided.size());

    const bool selected = opt.state.testFlag(QStyle::State_Selected);
    const QColor defaultInk = selected ? opt.palette.color(QPalette::HighlightedText)
                                       : opt.palette.color(QPalette::Text);

    QList<QTextLayout::FormatRange> formats;
    const auto runs = MarkdownText::parseColorRuns(markup);
    int plainOffset = 0;
    for (const auto &run : runs) {
        if (plainOffset >= keepPlainChars) break;
        const int take = qMin(int(run.text.size()), keepPlainChars - plainOffset);
        if (take <= 0) continue;
        if (run.color == MarkdownText::TextColor::Rainbow) {
            int total = 0;
            for (int i = 0; i < run.text.size(); ++i) {
                const QChar ch = run.text.at(i);
                if (ch.isHighSurrogate() && i + 1 < run.text.size() && run.text.at(i + 1).isLowSurrogate()) ++i;
                if (!ch.isSpace()) ++total;
            }
            total = qMax(1, total);
            int visIdx = 0;
            for (int i = 0; i < take;) {
                int step = 1;
                const QChar ch = run.text.at(i);
                if (ch.isHighSurrogate() && i + 1 < take && run.text.at(i + 1).isLowSurrogate()) step = 2;
                QTextLayout::FormatRange r;
                r.start = plainOffset + i;
                r.length = step;
                r.format.setForeground(ch.isSpace() ? defaultInk
                                                    : MarkdownText::resolvedColor(MarkdownText::TextColor::Rainbow, visIdx++, total));
                formats.append(r);
                i += step;
            }
        } else {
            QTextLayout::FormatRange r;
            r.start = plainOffset;
            r.length = take;
            r.format.setForeground(run.color == MarkdownText::TextColor::Default
                                       ? defaultInk
                                       : MarkdownText::resolvedColor(run.color));
            formats.append(r);
        }
        plainOffset += take;
    }
    if (wasElided && elided.size() > plainOffset) {
        QTextLayout::FormatRange r;
        r.start = plainOffset;
        r.length = int(elided.size()) - plainOffset;
        r.format.setForeground(defaultInk);
        formats.append(r);
    }

    QTextLayout layout(elided, opt.font);
    layout.setFormats(formats);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (line.isValid()) {
        line.setLineWidth(textRect.width());
        line.setPosition(QPointF(0, (textRect.height() - line.height()) * 0.5));
    }
    layout.endLayout();

    painter->save();
    painter->setClipRect(textRect);
    layout.draw(painter, textRect.topLeft());
    painter->restore();
}
