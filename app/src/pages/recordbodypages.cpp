#include "recordbodypages.h"
#include "ui/editorheader.h"
#include "ui/theme.h"
#include "widgets/headingtextedit.h"
#include "widgets/persistenttextzoom.h"

#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

namespace {
constexpr int MaxNameLength = 60;
}

class RecordBodyPages::PageNameButton final : public QToolButton {
public:
    using QToolButton::QToolButton;
    void setName(const QString &name) {
        fullName_ = name;
        setToolTip(QStringLiteral("<qt>%1 · 修改页名</qt>").arg(name.toHtmlEscaped()));
        setAccessibleName(QStringLiteral("修改页名，%1").arg(name));
        updateText();
        updateGeometry();
    }
    QSize sizeHint() const override {
        return {qBound(42, fontMetrics().horizontalAdvance(fullName_) + 18, 260), 34};
    }
    QSize minimumSizeHint() const override { return {42, 34}; }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QToolButton::resizeEvent(event);
        updateText();
    }
private:
    void updateText() {
        setText(fontMetrics().elidedText(fullName_, Qt::ElideRight, qMax(10, width() - 16)).replace('&', "&&"));
    }
    QString fullName_;
};

RecordBodyPages::RecordBodyPages(AppDatabase *database, RecordImageStore *images,
                                 EditorHeader *header, QWidget *parent)
    : QWidget(parent), database_(database), images_(images), stack_(new QStackedWidget(this)),
      empty_(new QWidget(stack_)), firstName_(new QLineEdit(empty_)),
      nameError_(new QLabel(QStringLiteral("请先填写页名"), empty_)), path_(new QWidget(header)),
      name_(new PageNameButton(path_))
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
    name_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    name_->setFocusPolicy(Qt::StrongFocus);
    UiTheme::setRole(name_, "quiet");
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
    menu->addSeparator();
    menu->addAction(UiTheme::icon("plus"), QStringLiteral("新建页"), this, [this] { editName(true); });

    auto button = [this, header](const char *id) {
        auto *b = new QToolButton(header);
        b->setObjectName(id);
        b->setFixedSize(32, 32);
        b->setFocusPolicy(Qt::StrongFocus);
        b->installEventFilter(this);
        UiTheme::setRole(b, "quiet");
        header->actions()->addWidget(b);
        return b;
    };
    previous_ = button("recordPreviousPage");
    previous_->setIcon(UiTheme::icon("chevron-left"));
    previous_->setAccessibleName(QStringLiteral("上一页"));
    connect(previous_, &QToolButton::clicked, this, [this] { selectPage(current_ - 1); });
    for (int i = 0; i < 4; ++i) {
        auto *b = button("recordPageNumber");
        b->setCheckable(true);
        numbers_.append(b);
        connect(b, &QToolButton::clicked, this, [this, b] { selectPage(b->property("page").toInt()); });
    }
    next_ = button("recordNextPage");
    connect(next_, &QToolButton::clicked, this, &RecordBodyPages::nextPage);
    auto shortcut = [this, parent](QKeySequence key, auto action) {
        auto *s = new QShortcut(key, parent);
        s->setContext(Qt::WidgetWithChildrenShortcut);
        s->setAutoRepeat(false);
        connect(s, &QShortcut::activated, this, action);
    };
    shortcut(Qt::CTRL | Qt::Key_PageUp, [this] { selectPage(current_ - 1); });
    shortcut(Qt::CTRL | Qt::Key_PageDown, [this] { nextPage(); });
    shortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_N, [this] { editName(true); });
}

void RecordBodyPages::load(const QList<AppDatabase::RecordPage> &pages)
{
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
    const int visible = qMin(count, width() < 620 ? 2 : 4);
    const int first = qBound(0, current_ - (visible - 1) / 2, count - visible);
    for (int i = 0; i < numbers_.size(); ++i) {
        auto *b = numbers_.at(i);
        b->setVisible(i < visible);
        if (i >= visible) continue;
        const int page = first + i;
        b->setText(QString::number(page + 1));
        b->setFixedWidth(qMax(32, b->fontMetrics().horizontalAdvance(b->text()) + 12));
        b->setProperty("page", page);
        b->setToolTip(QStringLiteral("<qt>%1</qt>").arg(pages_.at(page).name.toHtmlEscaped()));
        b->setAccessibleName(QStringLiteral("第 %1 页，%2").arg(page + 1).arg(pages_.at(page).name));
        b->setChecked(page == current_);
    }
    if (!count) return;
    name_->setName(pages_.at(current_).name);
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
    updateNavigation();
}

bool RecordBodyPages::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->modifiers() == Qt::NoModifier) {
            if (key->key() == Qt::Key_Left) { selectPage(current_ - 1); return true; }
            if (key->key() == Qt::Key_Right) { nextPage(); return true; }
        }
    }
    return QWidget::eventFilter(object, event);
}
