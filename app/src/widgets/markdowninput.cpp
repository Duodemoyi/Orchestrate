#include "markdownedit.h"
#include "markdownimagecontroller.h"
#include "mathtext.h"
#include "recordimagestore.h"
#include "textcolortoolbar.h"
#include "textnavigation.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QUrl>
#include <algorithm>

namespace {
const QString RecordImageMimeType = QStringLiteral("application/x-orchestrate-record-image-md");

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

} // namespace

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

void MarkdownEdit::keyPressEvent(QKeyEvent *event)
{
    if (isReadOnly()) { QTextEdit::keyPressEvent(event); return; }

    if (hasSelectedImage()) {
        RenderedImageInfo info;
        if (images_->findSelectedImage(&info)) {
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
    if (data->hasText()) pasteText(data->text(), false);
}

void MarkdownEdit::pasteText(QString text, bool restoreEscapes)
{
    if (isReadOnly() || text.isEmpty()) return;
    clearImageSelection();
    activateCursor();
    refresh();
    const int start = qMin(position_, anchor_), length = qAbs(position_ - anchor_);
    if (restoreEscapes) {
        // Include the surrounding lines so that pasting into a code block stays literal.
        text.replace("\r\n", "\n").replace('\r', '\n');
        QString draft = snapshot_;
        draft.replace(start, length, text);
        text = MarkdownText::restoreEscapes(draft, start, start + text.size());
    }
    editTextProtectingImages(start, length, text);
    if (restoreEscapes) resetCursorActivation();
}

QMimeData *MarkdownEdit::createMimeDataFromSelection() const
{
    RenderedImageInfo info;
    if (images_->findSelectedImage(&info) && !textCursor().hasSelection()) {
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
    if (images_->imageAtViewportPos(viewportPos, &hit)) {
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
        if (clip && clip->hasText() && !clip->hasFormat(RecordImageMimeType)) {
            menu.addAction(QStringLiteral("粘贴并还原 Markdown 转义"), this, [this] {
                pasteText(QApplication::clipboard()->text(), true);
            });
        }
        if (clip && imageStore_ && RecordImageStore::hasImageMimeData(clip) && !shouldPasteImage(clip)) {
            menu.addAction(QStringLiteral("粘贴为图片"), this, [this] { insertImagesFromMimeData(QApplication::clipboard()->mimeData(), -1); });
        }

        menu.addSeparator();
        if (textCursor().hasSelection()) {
            const int start = qMin(position_, anchor_), end = qMax(position_, anchor_);
            const auto restored = MarkdownText::restoreEscapes(snapshot_, start, end);
            if (restored.size() < end - start) {
                menu.addAction(QStringLiteral("还原选区的 Markdown 转义"), this,
                               [this, start, end, restored, original = snapshot_] {
                    if (isReadOnly() || source_->toPlainText() != original) return;
                    // This is a source edit. Keep even empty color tags outside the selection.
                    QString updated = original;
                    updated.replace(start, end - start, restored);
                    applyMinimalDiff(source_, original, updated);
                    auto cursor = source_->textCursor();
                    cursor.setPosition(start + restored.size());
                    source_->setTextCursor(cursor);
                    syncSource();
                    resetCursorActivation();
                    ensureCursorVisible();
                });
            }
        }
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
