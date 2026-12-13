#include "shortcutsettings.h"
#include "data/appdatabase.h"
#include "platform/globalshortcut.h"
#include "ui/settingsform.h"
#include "ui/theme.h"

#include <QButtonGroup>
#include <QFocusEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QToolButton>
#include <QValidator>
#include <functional>
#include <utility>

namespace {
bool isShortcutLetter(const QString &text)
{
    if (text.size() != 1) return false;
    const auto c = text.front().unicode();
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

class LetterValidator final : public QValidator {
public:
    using QValidator::QValidator;
    State validate(QString &text, int &) const override
    {
        if (text.isEmpty()) return Intermediate;
        if (!isShortcutLetter(text)) return Invalid;
        text = text.toUpper();
        return Acceptable;
    }
};

class ShortcutLetterInput final : public QLineEdit {
public:
    ShortcutLetterInput(QWidget *parent, std::function<void()> restore)
        : QLineEdit(parent), restore_(std::move(restore))
    {
        setValidator(new LetterValidator(this));
        UiTheme::setRole(this, "shortcutLetter");
        setPlaceholderText(QStringLiteral("A–Z"));
        setAlignment(Qt::AlignCenter);
        setInputMethodHints(Qt::ImhLatinOnly | Qt::ImhPreferUppercase | Qt::ImhNoPredictiveText);
    }

protected:
    void focusOutEvent(QFocusEvent *event) override
    {
        QLineEdit::focusOutEvent(event);
        if (event->reason() != Qt::PopupFocusReason && !hasAcceptableInput()) restore_();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        const bool typing = !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
        if ((typing && isShortcutLetter(event->text())) || event->matches(QKeySequence::Paste)) {
            if (event->isAutoRepeat()) {
                event->accept();
                return;
            }
            selectAll();
        }
        QLineEdit::keyPressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QLineEdit::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton) selectAll();
    }

private:
    std::function<void()> restore_;
};

QString editingWarning(QKeyCombination binding)
{
    if (binding == QKeyCombination(Qt::AltModifier, Qt::Key_D))
        return QStringLiteral("启用 Alt+D 后，可用 Ctrl+L 定位文件资源管理器或 Edge 的地址栏。");
    if (binding.keyboardModifiers() != Qt::ControlModifier) return {};
    if (binding.key() == Qt::Key_V)
        return QStringLiteral("Ctrl+V 常用于粘贴。启用这个快捷键时，剪贴板条目仍可复制，请用目标应用的右键菜单粘贴。");
    static const QHash<Qt::Key, QString> actions {
        {Qt::Key_A, QStringLiteral("全选")}, {Qt::Key_C, QStringLiteral("复制")},
        {Qt::Key_F, QStringLiteral("查找")}, {Qt::Key_S, QStringLiteral("保存")},
        {Qt::Key_X, QStringLiteral("剪切")}, {Qt::Key_Y, QStringLiteral("重做")},
        {Qt::Key_Z, QStringLiteral("撤销")}
    };
    const auto action = actions.value(binding.key());
    if (action.isEmpty()) return {};
    return QStringLiteral("%1 常用于%2。开启后，在其他应用中按下也会触发此快捷键。")
        .arg(GlobalShortcut::text(binding), action);
}
}

ShortcutSettings::ShortcutSettings(GlobalShortcut &shortcut, AppDatabase &database, QWidget *parent)
    : QWidget(parent), shortcut_(shortcut), database_(database)
{
    auto *form = new QGridLayout(this);
    SettingsForm::configure(*form);
    const auto &definition = shortcut_.definition();
    enabled_ = SettingsForm::makeToggle(this, definition.objectPrefix + "Enabled", shortcut_.enabled());
    SettingsForm::addRow(*form, 0, definition.label, enabled_);

    auto *bindingEditor = new QWidget(this);
    bindingEditor->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *editor = new QHBoxLayout(bindingEditor);
    editor->setContentsMargins(0, 0, 0, 0);
    editor->setSpacing(6);
    form->addWidget(bindingEditor, 0, SettingsForm::AccessoryColumn, Qt::AlignRight | Qt::AlignVCenter);

    auto *segments = new QFrame(bindingEditor);
    segments->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    segments->setObjectName(QStringLiteral("shortcutModifierSegments"));
    segments->setAccessibleName(definition.label + QStringLiteral("修饰键"));
    auto *segmentRow = new QHBoxLayout(segments);
    segmentRow->setContentsMargins(3, 3, 3, 3);
    segmentRow->setSpacing(2);
    modifier_ = new QButtonGroup(segments);
    modifier_->setObjectName(definition.objectPrefix + "Modifier");
    for (auto modifier : {Qt::AltModifier, Qt::ControlModifier}) {
        auto *segment = new QToolButton(segments);
        segment->setText(modifier == Qt::AltModifier ? QStringLiteral("Alt") : QStringLiteral("Ctrl"));
        segment->setCheckable(true);
        segment->setCursor(Qt::PointingHandCursor);
        segment->setFocusPolicy(Qt::StrongFocus);
        segment->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        modifier_->addButton(segment, int(modifier));
        segmentRow->addWidget(segment);
    }
    editor->addWidget(segments);
    auto *plus = new QLabel(QStringLiteral("+"), bindingEditor);
    plus->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    UiTheme::setRole(plus, "muted");
    editor->addWidget(plus);

    letter_ = new ShortcutLetterInput(bindingEditor, [this] { refresh(); });
    letter_->setObjectName(definition.objectPrefix + "Letter");
    letter_->setAccessibleName(definition.label + QStringLiteral("字母"));
    // Match the modifier segment frame height across fonts, DPIs and layout densities.
    letter_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Ignored);
    editor->addWidget(letter_);
    QWidget::setTabOrder(letter_, enabled_);

    status_ = SettingsForm::addStatus(*form, 1, definition.objectPrefix + "Status", this);

    refresh();
    connect(&shortcut_, &GlobalShortcut::statusChanged, this, &ShortcutSettings::refresh);
    connect(modifier_, &QButtonGroup::idClicked, this, &ShortcutSettings::applyBinding);
    connect(letter_, &QLineEdit::textChanged, this, &ShortcutSettings::applyBinding);
    connect(enabled_, &QPushButton::toggled, this, &ShortcutSettings::applyEnabled);
}

void ShortcutSettings::applyBinding()
{
    if (!letter_->hasAcceptableInput()) return;
    const auto key = Qt::Key(letter_->text().at(0).toUpper().unicode());
    const QKeyCombination binding(Qt::KeyboardModifier(modifier_->checkedId()), key);
    if (binding == shortcut_.binding()) {
        if (shortcut_.hasError()) shortcut_.apply(shortcut_.enabled(), binding);
        else refresh();
        return;
    }
    shortcut_.apply(shortcut_.enabled(), binding, [this, binding](QString *error) {
        return database_.setSetting(shortcut_.definition().settingPrefix + "_binding", GlobalShortcut::text(binding), error);
    });
}

bool ShortcutSettings::changeEnabled(GlobalShortcut &shortcut, AppDatabase &database, bool enabled)
{
    return shortcut.apply(enabled, shortcut.binding(), [&](QString *error) {
        return database.setSetting(shortcut.definition().settingPrefix + "_enabled", enabled ? "true" : "false", error);
    });
}

void ShortcutSettings::applyEnabled(bool enabled)
{
    if (enabled != shortcut_.enabled()) changeEnabled(shortcut_, database_, enabled);
}

void ShortcutSettings::refresh()
{
    SettingsForm::setToggleValue(*enabled_, shortcut_.enabled());
    const auto binding = shortcut_.binding();
    const QSignalBlocker modifierBlocker(modifier_);
    modifier_->button(int(binding.keyboardModifiers()))->setChecked(true);
    const QSignalBlocker letterBlocker(letter_);
    const QString letter(QChar(char16_t(binding.key())));
    if (letter_->text() != letter) letter_->setText(letter);

    QString hint = QStringLiteral("输入一个 A–Z 字母，自动保存。");
    const auto warning = editingWarning(binding);
    if (!warning.isEmpty()) hint += QLatin1Char('\n') + warning;
    letter_->setToolTip(hint);
    for (auto *button : modifier_->buttons()) button->setToolTip(warning);
    const auto error = shortcut_.status();
    if (!error.isEmpty()) {
        UiTheme::setRole(status_, "error");
        status_->setText(error);
        status_->show();
    } else if (shortcut_.enabled() && !warning.isEmpty()) {
        UiTheme::setRole(status_, binding.keyboardModifiers() == Qt::ControlModifier ? "warning" : "muted");
        status_->setText(warning);
        status_->show();
    } else {
        status_->clear();
        status_->hide();
    }
}
