#include "personalnoteeditor.h"

#include "ui/theme.h"

#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QTextOption>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

class NotePlainTextEdit final : public QPlainTextEdit
{
public:
    using QPlainTextEdit::QPlainTextEdit;
    QSize sizeHint() const override { return QSize(256, 124); }
};

} // namespace

PersonalNoteEditor::PersonalNoteEditor(WorkspaceRepository repository, QWidget *parent)
    : QWidget(parent), repository_(std::move(repository))
{
    setObjectName(QStringLiteral("personalNoteEditor"));
    setFocusPolicy(Qt::StrongFocus);
    auto *layout = new QVBoxLayout(this);
    UiTheme::setLayoutMetrics(layout, {22, 20, 22, 20}, 6);

    auto *content = new QHBoxLayout;
    content->setSpacing(10);
    iconButton_ = new QToolButton(this);
    iconButton_->setObjectName(QStringLiteral("personalNoteIcon"));
    iconButton_->setCursor(Qt::PointingHandCursor);
    iconButton_->setToolTip(QStringLiteral("切换计划安排或想法"));
    content->addWidget(iconButton_, 0, Qt::AlignTop);

    text_ = new NotePlainTextEdit(this);
    text_->setObjectName(QStringLiteral("personalNoteText"));
    text_->setFrameShape(QFrame::NoFrame);
    text_->setReadOnly(true);
    text_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    text_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    text_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    text_->setMinimumHeight(108);
    text_->setMaximumHeight(190);
    setComposing(false);
    text_->setAccessibleName(QStringLiteral("个人提醒"));
    text_->setToolTip(QStringLiteral("双击，或聚焦后按 Enter/F2 编辑"));
    text_->viewport()->setCursor(Qt::IBeamCursor);
    content->addWidget(text_, 1);
    layout->addLayout(content);

    error_ = new QLabel(this);
    error_->setObjectName(QStringLiteral("personalNoteError"));
    error_->setWordWrap(true);
    UiTheme::setRole(error_, "error");
    error_->hide();
    layout->addWidget(error_);

    text_->installEventFilter(this);
    text_->viewport()->installEventFilter(this);
    connect(iconButton_, &QToolButton::clicked, this, &PersonalNoteEditor::toggleIcon);
    updateIcon();
    updateTypography();
}

PersonalNote PersonalNoteEditor::draftNote() const
{
    return {editing_ ? text_->toPlainText() : savedNote_.text, editing_ ? draftIcon_ : savedNote_.icon};
}

QString PersonalNoteEditor::errorText() const
{
    return error_->text();
}

void PersonalNoteEditor::setSavedNote(const PersonalNote &note)
{
    readValid_ = true;
    iconButton_->setEnabled(true);
    if (editing_) return;
    savedNote_ = note;
    editSnapshot_ = note;
    draftIcon_ = note.icon;
    text_->setPlainText(note.text);
    text_->setReadOnly(true);
    updateIcon();
}

void PersonalNoteEditor::setReadError(const QString &message)
{
    if (!message.isEmpty()) {
        readValid_ = false;
        iconButton_->setEnabled(false);
    }
    setError(message);
}

void PersonalNoteEditor::setError(const QString &message)
{
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
}

void PersonalNoteEditor::updateIcon()
{
    const NoteIcon icon = editing_ ? draftIcon_ : savedNote_.icon;
    const auto glyph = icon == NoteIcon::Idea ? QStringLiteral("idea") : QStringLiteral("calendar-check");
    iconButton_->setIcon(UiTheme::accentIcon(glyph));
    iconButton_->setAccessibleName(icon == NoteIcon::Idea ? QStringLiteral("想法") : QStringLiteral("计划安排"));
    iconButton_->setProperty("noteIcon", icon == NoteIcon::Idea ? QStringLiteral("idea") : QStringLiteral("plan"));
}

void PersonalNoteEditor::updateTypography()
{
    const bool narrow = window()->width() < 1100;
    const int iconSize = narrow ? 36 : 40;
    iconButton_->setFixedSize(iconSize + 4, iconSize + 4);
    iconButton_->setIconSize(QSize(iconSize, iconSize));
    QFont font = text_->font();
    font.setPixelSize(narrow ? 19 : 22);
    text_->setFont(font);
}

void PersonalNoteEditor::beginEdit()
{
    if (editing_ || !readValid_) return;
    editSnapshot_ = savedNote_;
    draftIcon_ = savedNote_.icon;
    text_->setPlainText(savedNote_.text);
    editing_ = true;
    setComposing(false);
    text_->setReadOnly(false);
    updateIcon();
    setError(QString());
    QTextCursor cursor = text_->textCursor();
    cursor.movePosition(QTextCursor::End);
    text_->setTextCursor(cursor);
    text_->setFocus(Qt::OtherFocusReason);
    emit editingChanged(true);
}

void PersonalNoteEditor::cancelEdit()
{
    if (!editing_) return;
    savedNote_ = editSnapshot_;
    draftIcon_ = savedNote_.icon;
    text_->setPlainText(savedNote_.text);
    finishEditing();
}

void PersonalNoteEditor::setComposing(bool composing)
{
    // Preedit text is painted before it becomes part of the document.
    composing_ = composing;
    text_->setPlaceholderText(composing ? QString()
        : editing_ ? QStringLiteral("下次打开时，想提醒自己什么？")
                   : QStringLiteral("双击写下提醒，下次打开时再看"));
}

void PersonalNoteEditor::finishEditing()
{
    editing_ = false;
    setComposing(false);

    text_->setReadOnly(true);
    updateIcon();
    setError(QString());
    emit editingChanged(false);
}

bool PersonalNoteEditor::saveDraft(bool stayEditing, QString *errorMessage)
{
    if (!readValid_) {
        if (errorMessage) *errorMessage = QStringLiteral("个人提醒尚未成功重读，安全显示值不能保存。");
        return false;
    }
    const PersonalNote draft {text_->toPlainText(), draftIcon_};
    if (!repository_.savePersonalNote(draft, errorMessage)) {
        QString message = errorMessage ? *errorMessage : QString();
        if (message.isEmpty()) message = error_->text();
        if (message.isEmpty()) message = QStringLiteral("无法保存个人提醒。");
        setError(QStringLiteral("保存失败：%1\n草稿和当前图标已保留，可继续编辑或重试。").arg(message));
        text_->setFocus(Qt::OtherFocusReason);
        return false;
    }
    savedNote_ = draft;
    editSnapshot_ = draft;
    setError(QString());
    if (stayEditing) {
        editing_ = true;
        text_->setReadOnly(false);
        updateIcon();
        text_->setFocus(Qt::OtherFocusReason);
    } else {
        finishEditing();
    }
    emit saved();
    return true;
}

bool PersonalNoteEditor::commitIfEditing(QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!editing_) return true;
    return saveDraft(false, errorMessage);
}

void PersonalNoteEditor::toggleIcon()
{
    if (!readValid_) return;
    const NoteIcon current = editing_ ? draftIcon_ : savedNote_.icon;
    const NoteIcon toggled = current == NoteIcon::Plan ? NoteIcon::Idea : NoteIcon::Plan;
    if (editing_) {
        draftIcon_ = toggled;
        updateIcon();
        text_->setFocus(Qt::OtherFocusReason);
        return;
    }

    PersonalNote updated = savedNote_;
    updated.icon = toggled;
    QString error;
    if (!repository_.savePersonalNote(updated, &error)) {
        updateIcon();
        setError(QStringLiteral("图标保存失败：%1\n已恢复原图标。").arg(error));
        return;
    }
    savedNote_ = updated;
    editSnapshot_ = updated;
    draftIcon_ = updated.icon;
    updateIcon();
    setError(QString());
    emit saved();
}

bool PersonalNoteEditor::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != text_ && watched != text_->viewport()) return QWidget::eventFilter(watched, event);
    if (event->type() == QEvent::InputMethod) {
        const auto *input = static_cast<QInputMethodEvent *>(event);
        setComposing(!input->preeditString().isEmpty());
        // commitString already belongs to the draft. A zero-delay confirmation
        // grace period must not swallow the user's first real outside click.
        return false;
    }
    if (event->type() == QEvent::MouseButtonDblClick && !editing_) {
        beginEdit();
        return true;
    }
    if (event->type() != QEvent::KeyPress) return QWidget::eventFilter(watched, event);
    const auto *key = static_cast<QKeyEvent *>(event);
    if (!editing_ && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_F2)) {
        beginEdit();
        return true;
    }
    if (!editing_) return QWidget::eventFilter(watched, event);
    if (key->key() == Qt::Key_Escape) {
        // Esc first belongs to an active IME composition. Only a non-composing
        // Esc cancels the whole edit and restores the current saved baseline.
        if (composing_) return false;
        cancelEdit();
        return true;
    }
    if ((key->modifiers() & Qt::ControlModifier) && key->key() == Qt::Key_S) {
        // Keep the existing safe semantics: a successful Ctrl+S establishes a
        // new saved undo baseline while remaining in the editor.
        QString error;
        saveDraft(true, &error);
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void PersonalNoteEditor::keyPressEvent(QKeyEvent *event)
{
    if (!editing_ && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_F2)) {
        beginEdit();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void PersonalNoteEditor::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!editing_) {
        beginEdit();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void PersonalNoteEditor::resizeEvent(QResizeEvent *event)
{
    updateTypography();
    QWidget::resizeEvent(event);
}
