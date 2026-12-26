#include "recordbodypages.h"
#include "markdowntransferdialog.h"
#include "ui/editorheader.h"
#include "ui/theme.h"
#include "widgets/headingtextedit.h"
#include "widgets/persistenttextzoom.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QShortcut>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

namespace {
constexpr int MaxNameLength = 60;
}

class RecordBodyPages::PageNameButton final : public QToolButton {
public:
    explicit PageNameButton(QWidget *parent) : QToolButton(parent) {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        setFocusPolicy(Qt::StrongFocus);
        UiTheme::setRole(this, "quiet");
    }
    void setName(const QString &name) {
        if (fullName_ == name) return;
        fullName_ = name;
        updateText();
        updateGeometry();
    }
    QSize sizeHint() const override {
        const auto minimum = minimumSizeHint();
        return {qBound(minimum.width(), labelMetrics().horizontalAdvance(fullName_) + 20,
                       isCheckable() ? 180 : 260), minimum.height()};
    }
    QSize minimumSizeHint() const override { return isCheckable() ? QSize(56, 32) : QSize(42, 34); }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QToolButton::resizeEvent(event);
        updateText();
    }
    void changeEvent(QEvent *event) override {
        QToolButton::changeEvent(event);
        if (event->type() == QEvent::FontChange) updateText();
    }
private:
    QFontMetrics labelMetrics() const {
        // Reserve the checked weight even on inactive pages so switching keeps the labels in place.
        auto labelFont = font();
        if (isCheckable()) labelFont.setWeight(QFont::DemiBold);
        return QFontMetrics(labelFont);
    }
    void updateText() {
        setText(labelMetrics().elidedText(fullName_, Qt::ElideRight, qMax(10, width() - 12)).replace('&', "&&"));
    }
    QString fullName_;
};

RecordBodyPages::RecordBodyPages(AppDatabase *database, RecordImageStore *images,
                                 EditorHeader *header, QWidget *parent)
    : QWidget(parent), database_(database), images_(images), stack_(new QStackedWidget(this)),
      empty_(new QWidget(stack_)), firstName_(new QLineEdit(empty_)),
      nameError_(new QLabel(QStringLiteral("请先填写页名"), empty_)), path_(new QWidget(header)),
      name_(new PageNameButton(path_)), scrollTimer_(new QTimer(this)), dropLine_(new QWidget(header))
{
    auto *layout = new QVBoxLayout(this);
    UiTheme::setLayoutMetrics(layout, {12, 12, 12, 12}, 0);
    layout->addWidget(stack_);
    stack_->addWidget(empty_);
    auto *column = new QVBoxLayout(empty_);
    column->setSpacing(16);
    column->addStretch();
    auto *illustration = new QToolButton(empty_);
    illustration->setIcon(UiTheme::accentIcon("new-page"));
    illustration->setIconSize({80, 64});
    illustration->setFocusPolicy(Qt::NoFocus);
    illustration->setAttribute(Qt::WA_TransparentForMouseEvents);
    UiTheme::setRole(illustration, "quiet");
    column->addWidget(illustration, 0, Qt::AlignHCenter);
    auto *prompt = new QLabel(QStringLiteral("为第一页命名"), empty_);
    prompt->setObjectName("contentTitle");
    column->addWidget(prompt, 0, Qt::AlignHCenter);
    auto *create = new QPushButton(QStringLiteral("创建"), empty_);
    create->setObjectName("recordCreateFirst");
    create->setAutoDefault(false);
    UiTheme::setRole(create, "primary");
    firstName_->setObjectName("recordFirstPageName");
    firstName_->setAccessibleName(QStringLiteral("第一页名称"));
    firstName_->setPlaceholderText(QStringLiteral("页名，例如「栈与堆」"));
    firstName_->setMaxLength(MaxNameLength);
    firstName_->setFixedWidth(246);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    row->addStretch();
    row->addWidget(firstName_);
    row->addWidget(create);
    row->addStretch();
    column->addLayout(row);
    UiTheme::setRole(nameError_, "error");
    column->addWidget(nameError_, 0, Qt::AlignHCenter);
    column->addStretch();
    connect(create, &QPushButton::clicked, this, &RecordBodyPages::createFirst);
    connect(firstName_, &QLineEdit::returnPressed, this, &RecordBodyPages::createFirst);
    connect(firstName_, &QLineEdit::textChanged, this, [this] { nameError_->hide(); emit changed(); });

    header->path()->addWidget(path_);
    auto *path = new QHBoxLayout(path_);
    path->setContentsMargins(0, 0, 0, 0);
    path->setSpacing(3);
    auto *separator = new QLabel(QStringLiteral(" › "), path_);
    UiTheme::setRole(separator, "muted");
    path->addWidget(separator);
    name_->setObjectName("recordPageName");
    path->addWidget(name_);
    connect(name_, &QToolButton::clicked, this, [this] { editName(false); });

    auto *more = new QToolButton(path_);
    more->setObjectName("recordPageMenu");
    more->setIcon(UiTheme::icon("more"));
    more->setAccessibleName(QStringLiteral("页面操作"));
    more->setToolTip(more->accessibleName());
    more->setPopupMode(QToolButton::InstantPopup);
    more->setFixedSize(30, 32);
    more->setFocusPolicy(Qt::StrongFocus);
    UiTheme::setRole(more, "quiet");
    path->addWidget(more);
    auto *menu = new QMenu(more);
    more->setMenu(menu);
    menu->addAction(UiTheme::icon("pencil"), QStringLiteral("重命名"), this, [this] { editName(false); });
    menu->addAction(UiTheme::icon("trash"), QStringLiteral("删除此页"), this, &RecordBodyPages::deletePage);
    auto *transfer = menu->addAction(QString(), this, [this] {
        if (auto *editor = currentEditor())
            MarkdownTransferDialog::runPage(this, *editor, pages_.at(current_).name);
    });
    transfer->setObjectName("pageMarkdownTransfer");
    connect(menu, &QMenu::aboutToShow, this, [this, transfer] {
        if (current_ < 0) return;
        transfer->setText(pages_.at(current_).content.trimmed().isEmpty()
            ? QStringLiteral("导入 Markdown 到此页…") : QStringLiteral("导出此页为 Markdown…"));
    });
    menu->addSeparator();
    menu->addAction(UiTheme::icon("plus"), QStringLiteral("新建页"), this, [this] { editName(true); });

    auto arrow = [this, header](const char *id) {
        auto *b = new QToolButton(header);
        b->setObjectName(id);
        b->setFixedSize(32, 32);
        b->setFocusPolicy(Qt::StrongFocus);
        b->installEventFilter(this);
        UiTheme::setRole(b, "quiet");
        header->actions()->addWidget(b);
        return b;
    };
    previous_ = arrow("recordPreviousPage");
    previous_->setIcon(UiTheme::icon("chevron-left"));
    previous_->setAccessibleName(QStringLiteral("上一页"));
    connect(previous_, &QToolButton::clicked, this, [this] { selectPage(current_ - 1); });
    for (int i = 0; i < 4; ++i) {
        auto *b = new PageNameButton(header);
        b->setObjectName("recordPageNumber");
        b->setCheckable(true);
        b->installEventFilter(this);
        header->actions()->addWidget(b);
        pageButtons_.append(b);
        connect(b, &QToolButton::clicked, this, [this, b] { selectPage(b->property("page").toInt()); });
    }
    next_ = arrow("recordNextPage");
    connect(next_, &QToolButton::clicked, this, &RecordBodyPages::nextPage);
    dropLine_->setObjectName("pageDropLine");
    dropLine_->setAttribute(Qt::WA_TransparentForMouseEvents);
    dropLine_->hide();
    scrollTimer_->setInterval(380);
    connect(scrollTimer_, &QTimer::timeout, this, [this] {
        dragFirst_ += scrollStep_;
        updateNavigation();
        dragTarget(dragPos_);
    });
    auto shortcut = [this, parent](QKeySequence key, auto action) {
        auto *s = new QShortcut(key, parent);
        s->setContext(Qt::WidgetWithChildrenShortcut);
        s->setAutoRepeat(false);
        connect(s, &QShortcut::activated, this, action);
    };
    shortcut(Qt::CTRL | Qt::Key_PageUp, [this] { selectPage(current_ - 1); });
    shortcut(Qt::CTRL | Qt::Key_PageDown, [this] { nextPage(); });
    shortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_PageUp, [this] { movePage(current_, current_ - 1); });
    shortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_PageDown, [this] { movePage(current_, current_ + 1); });
    shortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_N, [this] { editName(true); });
}

void RecordBodyPages::load(const QList<AppDatabase::RecordPage> &pages)
{
    endDrag();
    // Destruction may move focus and commit input into another editor.
    const auto previous = std::exchange(opened_, {});
    qDeleteAll(previous);
    pages_ = pages;
    opened_.resize(pages.size());
    firstName_->clear();
    nameError_->hide();
    current_ = -1;
    if (pages.isEmpty()) {
        stack_->setCurrentWidget(empty_);
        updateNavigation();
    } else selectPage(0, false);
}

HeadingTextEdit *RecordBodyPages::currentEditor() const
{
    return opened_.value(current_);
}

bool RecordBodyPages::hasPendingName() const
{
    return pages_.isEmpty() && !firstName_->text().trimmed().isEmpty();
}

void RecordBodyPages::createFirst()
{
    if (!pages_.isEmpty()) return;
    const auto name = firstName_->text().trimmed();
    if (name.isEmpty()) {
        nameError_->show();
        firstName_->setFocus();
        return;
    }
    appendPage(name);
    firstName_->clear();
}

void RecordBodyPages::appendPage(const QString &name)
{
    pages_.append({name, {}});
    opened_.append(nullptr);
    selectPage(int(pages_.size()) - 1);
    emit changed();
}

void RecordBodyPages::nextPage()
{
    if (pages_.isEmpty()) { firstName_->setFocus(); return; }
    if (current_ + 1 == pages_.size()) editName(true);
    else selectPage(current_ + 1);
}

void RecordBodyPages::editName(bool creating)
{
    if (pages_.isEmpty()) { firstName_->setFocus(); return; }
    QDialog dialog(this);
    dialog.setObjectName("recordPageDialog");
    dialog.setWindowTitle(creating ? QStringLiteral("新建页") : QStringLiteral("修改页名"));
    dialog.setMinimumWidth(360);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(14);
    auto *input = new QLineEdit(&dialog);
    input->setObjectName("recordPageNameInput");
    input->setAccessibleName(QStringLiteral("页名"));
    input->setPlaceholderText(QStringLiteral("填写页名"));
    input->setMaxLength(MaxNameLength);
    if (!creating) { input->setText(pages_.at(current_).name); input->selectAll(); }
    layout->addWidget(input);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    ok->setText(creating ? QStringLiteral("创建") : QStringLiteral("确定"));
    ok->setDefault(true);
    ok->setEnabled(!input->text().trimmed().isEmpty());
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    layout->addWidget(buttons);
    connect(input, &QLineEdit::textChanged, ok, [ok](const QString &s) { ok->setEnabled(!s.trimmed().isEmpty()); });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const auto name = input->text().trimmed();
    if (name.isEmpty()) return;
    if (creating) appendPage(name);
    else {
        pages_[current_].name = name;
        currentEditor()->setContentLabel(name);
        updateNavigation();
        emit changed();
    }
}

void RecordBodyPages::deletePage()
{
    if (current_ < 0) return;
    QMessageBox box(QMessageBox::Warning, QStringLiteral("删除此页"),
        QStringLiteral("删除「%1」及本页全部内容？").arg(pages_.at(current_).name),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    box.setTextFormat(Qt::PlainText);
    box.button(QMessageBox::Yes)->setText(QStringLiteral("删除"));
    box.button(QMessageBox::Cancel)->setText(QStringLiteral("取消"));
    box.setDefaultButton(QMessageBox::Cancel);
    if (box.exec() != QMessageBox::Yes) return;
    const int removed = current_;
    current_ = -1;
    delete opened_.takeAt(removed);
    pages_.removeAt(removed);
    if (pages_.isEmpty()) {
        stack_->setCurrentWidget(empty_);
        updateNavigation();
        firstName_->setFocus();
    } else selectPage(qMin(removed, int(pages_.size()) - 1));
    emit changed();
}

void RecordBodyPages::selectPage(int index, bool focus)
{
    if (index < 0 || index >= pages_.size()) return;
    current_ = index;
    auto *&editor = opened_[index];
    if (!editor) {
        editor = new HeadingTextEdit(stack_);
        editor->setObjectName("recordBodyEditor");
        editor->setContentLabel(pages_.at(index).name);
        editor->setPlaceholderText(QStringLiteral("写下这一页的内容，支持粘贴或拖入图片……"));
        editor->setModeControlsVisible(false);
        editor->setImageStore(images_);
        editor->setTextPointSize(20);
        bindPersistentTextZoom(editor, database_, QStringLiteral("text_zoom.work_record.v2"));
        const QString original = pages_.at(index).content;
        editor->setPlainText(original);
        const QString normalized = editor->toPlainText();
        stack_->addWidget(editor);
        // Editor instances stay alive across switches. Positions may change on deletion.
        connect(editor, &HeadingTextEdit::textChanged, this, [this, editor, original, normalized] {
            const int position = opened_.indexOf(editor);
            if (position < 0) return;
            const QString value = editor->toPlainText();
            pages_[position].content = value == normalized ? original : value;
            emit changed();
        });
    }
    stack_->setCurrentWidget(editor);
    updateNavigation();
    if (focus) editor->setFocus(Qt::ShortcutFocusReason);
}

void RecordBodyPages::updateNavigation()
{
    const int count = int(pages_.size());
    path_->setVisible(count > 0);
    previous_->setVisible(count > 0);
    next_->setVisible(count > 0);
    // At the editor minimum two names fit alongside the title, page menu and save status.
    const int capacity = qBound(2, 2 + (width() - 560) / 80, int(pageButtons_.size()));
    const int visible = qMin(count, capacity);
    const int first = qBound(0, dragFrom_ >= 0 ? dragFirst_ : current_ - (visible - 1) / 2, count - visible);
    for (int i = 0; i < pageButtons_.size(); ++i) {
        auto *b = pageButtons_.at(i);
        b->setVisible(i < visible);
        if (i >= visible) continue;
        const int page = first + i;
        const auto &label = pages_.at(page).name;
        b->setName(label);
        b->setProperty("page", page);
        b->setToolTip(QStringLiteral("<qt>第 %1 页 · %2<br>拖动页名调整顺序，停在箭头上可滚动<br>"
                                     "Ctrl+Shift+PageUp / PageDown 移动当前页</qt>")
                          .arg(page + 1).arg(label.toHtmlEscaped()));
        b->setAccessibleName(QStringLiteral("第 %1 页，%2").arg(page + 1).arg(label));
        b->setChecked(page == current_);
    }
    if (!count) return;
    const auto &currentName = pages_.at(current_).name;
    name_->setName(currentName);
    name_->setToolTip(QStringLiteral("<qt>%1 · 修改页名</qt>").arg(currentName.toHtmlEscaped()));
    name_->setAccessibleName(QStringLiteral("修改页名，%1").arg(currentName));
    previous_->setEnabled(current_ > 0);
    previous_->setToolTip(current_ ? QStringLiteral("上一页（Ctrl+PageUp）") : QStringLiteral("已经是第一页"));
    const bool last = current_ == count - 1;
    next_->setIcon(last ? UiTheme::accentIcon("chevron-right") : UiTheme::icon("chevron-right"));
    next_->setAccessibleName(last ? QStringLiteral("向右新建页") : QStringLiteral("下一页"));
    next_->setToolTip((last ? QStringLiteral("在末尾新建页") : QStringLiteral("下一页")) + QStringLiteral("（Ctrl+PageDown）"));
}

void RecordBodyPages::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    endDrag();
    updateNavigation();
}

void RecordBodyPages::movePage(int from, int to)
{
    if (pressed_ || from < 0 || from >= pages_.size() || to < 0 || to >= pages_.size() || from == to) return;
    // Keep the same document, selection and undo history visible, even if a different page crosses it.
    auto *editor = currentEditor();
    pages_.move(from, to);
    opened_.move(from, to);
    current_ = int(opened_.indexOf(editor));
    updateNavigation();
    emit changed();
}

int RecordBodyPages::dragTarget(const QPoint &global)
{
    QToolButton *target = nullptr;
    const auto over = [&global](QToolButton *button) {
        return !button->isHidden() && button->rect().adjusted(-1, -4, 1, 4).contains(button->mapFromGlobal(global));
    };
    int step = 0;
    if (over(previous_)) {
        target = pageButtons_.first();
        if (dragFirst_ > 0) step = -1;
    } else if (over(next_)) {
        for (auto *b : pageButtons_) if (!b->isHidden()) target = b;
        if (target && target->property("page").toInt() + 1 < pages_.size()) step = 1;
    } else {
        for (auto *b : pageButtons_) if (over(b)) { target = b; break; }
    }
    if (step != scrollStep_) {
        scrollStep_ = step;
        if (step) scrollTimer_->start();
        else scrollTimer_->stop();
    }
    const int to = target ? target->property("page").toInt() : -1;
    if (to < 0 || to == dragFrom_) {
        dropLine_->hide();
        return -1;
    }
    const QRect slot = target->geometry();
    dropLine_->setGeometry(to < dragFrom_ ? slot.left() - 2 : slot.right() + 1, slot.top() + 4, 2, slot.height() - 8);
    dropLine_->show();
    dropLine_->raise();
    return to;
}

void RecordBodyPages::endDrag()
{
    if (!pressed_) return;
    auto *button = std::exchange(pressed_, nullptr);
    button->setDown(false);
    button->unsetCursor();
    scrollTimer_->stop();
    scrollStep_ = 0;
    dropLine_->hide();
    if (std::exchange(dragFrom_, -1) >= 0) {
        for (auto *b : pageButtons_) {
            b->setMinimumWidth(0);
            b->setMaximumWidth(QWIDGETSIZE_MAX);
        }
        updateNavigation();
    }
}

bool RecordBodyPages::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress && pages_.size() > 1) {
        auto *button = qobject_cast<QToolButton *>(object);
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (button && button->isCheckable() && mouse->button() == Qt::LeftButton) {
            pressed_ = button;
            pressPos_ = mouse->globalPosition().toPoint();
            button->setFocus(Qt::MouseFocusReason);
            button->setDown(true);
            return true;
        }
    }
    if (pressed_ && object == pressed_) {
        if (event->type() == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            const auto pos = mouse->globalPosition().toPoint();
            if (!(mouse->buttons() & Qt::LeftButton)) { endDrag(); return true; }
            if (dragFrom_ < 0 && (pos - pressPos_).manhattanLength() >= QApplication::startDragDistance()) {
                dragFrom_ = pressed_->property("page").toInt();
                dragFirst_ = pageButtons_.first()->property("page").toInt();
                // Keep the hovered arrow and drop positions stationary as different names scroll past.
                for (auto *b : pageButtons_) if (!b->isHidden()) b->setFixedWidth(b->width());
                pressed_->setDown(false);
                pressed_->setCursor(Qt::ClosedHandCursor);
            }
            if (dragFrom_ >= 0) {
                dragPos_ = pos;
                dragTarget(dragPos_);
            }
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() != Qt::LeftButton) return true;
            const auto pos = mouse->globalPosition().toPoint();
            const int from = dragFrom_;
            const int to = from >= 0 ? dragTarget(pos) : pressed_->property("page").toInt();
            const bool click = from < 0 && pressed_->rect().contains(pressed_->mapFromGlobal(pos));
            endDrag();
            if (click) selectPage(to);
            else movePage(from, to);
            return true;
        }
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            endDrag();
            return true;
        }
        if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide
            || event->type() == QEvent::UngrabMouse || event->type() == QEvent::FocusOut) endDrag();
    }
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->modifiers() == Qt::NoModifier) {
            if (key->key() == Qt::Key_Left) { selectPage(current_ - 1); return true; }
            if (key->key() == Qt::Key_Right) { nextPage(); return true; }
        }
    }
    return QWidget::eventFilter(object, event);
}
