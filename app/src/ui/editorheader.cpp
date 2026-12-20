#include "editorheader.h"
#include "theme.h"

#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>

EditorHeader::EditorHeader(QWidget *title, const QString &icon, const QString &statusName, QWidget *parent)
    : QFrame(parent), path_(new QHBoxLayout), actions_(new QHBoxLayout),
      type_(new QToolButton(this)), status_(new QToolButton(this)), clear_(new QTimer(this))
{
    setObjectName("contentHeader");
    auto *row = new QHBoxLayout(this);
    UiTheme::setLayoutMetrics(row, {16, 8, 14, 8}, 4);
    type_->setIcon(UiTheme::accentIcon(icon));
    type_->setIconSize({20, 20});
    type_->setFixedSize(24, 30);
    type_->setFocusPolicy(Qt::NoFocus);
    type_->setAttribute(Qt::WA_TransparentForMouseEvents);
    UiTheme::setRole(type_, "quiet");
    row->addWidget(type_);
    title->setMinimumWidth(64);
    title->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    row->addWidget(title);
    auto *pencil = new QToolButton(this);
    pencil->setObjectName("editTitle");
    pencil->setToolTip(QStringLiteral("修改标题"));
    pencil->setAccessibleName(pencil->toolTip());
    pencil->setIcon(UiTheme::icon("pencil"));
    pencil->setFixedSize(26, 30);
    pencil->setFocusPolicy(Qt::StrongFocus);
    UiTheme::setRole(pencil, "quiet");
    row->addWidget(pencil);
    const auto fit = [title](const QString &text, const QString &placeholder) {
        title->setToolTip(text.isEmpty() ? placeholder : QStringLiteral("<qt>%1</qt>").arg(text.toHtmlEscaped()));
        title->setMaximumWidth(qBound(64, title->fontMetrics().horizontalAdvance(
            text.isEmpty() ? placeholder : text) + 16, 560));
    };
    if (auto *line = qobject_cast<QLineEdit *>(title)) {
        auto resize = [line, fit] { fit(line->text(), line->placeholderText()); };
        connect(line, &QLineEdit::textChanged, this, resize);
        connect(pencil, &QToolButton::clicked, line, [line] { line->setFocus(); line->selectAll(); });
        resize();
    } else if (auto *edit = qobject_cast<QTextEdit *>(title)) {
        auto resize = [edit, fit] { fit(edit->toPlainText(), edit->placeholderText()); };
        connect(edit, &QTextEdit::textChanged, this, resize);
        connect(pencil, &QToolButton::clicked, edit, [edit] { edit->setFocus(); edit->selectAll(); });
        resize();
    }
    path_->setSpacing(3);
    row->addLayout(path_);
    row->addStretch();

    status_->setObjectName(statusName);
    status_->setFixedSize(32, 32);
    status_->setIconSize({20, 20});
    status_->setCursor(Qt::PointingHandCursor);
    row->addWidget(status_);
    clear_->setSingleShot(true);
    connect(clear_, &QTimer::timeout, this, [this] { status_->hide(); });
    connect(status_, &QToolButton::clicked, this, &EditorHeader::saveRequested);
    status_->hide();
    actions_->setSpacing(2);
    row->addLayout(actions_);

    auto *separator = new QFrame(this);
    separator->setObjectName("editorDivider");
    separator->setFixedSize(1, 18);
    row->addSpacing(6);
    row->addWidget(separator);
    row->addSpacing(4);
    auto *close = new QPushButton(QStringLiteral("关闭"), this);
    close->setObjectName("contentClose");
    close->setAutoDefault(false);
    close->setToolTip(QStringLiteral("关闭当前内容（Esc）"));
    UiTheme::setRole(close, "quiet");
    connect(close, &QPushButton::clicked, this, &EditorHeader::closeRequested);
    row->addWidget(close);
}

void EditorHeader::setTypeIcon(const QIcon &icon, const QString &name)
{
    type_->setIcon(icon);
    type_->setAccessibleName(name);
}

void EditorHeader::indicate(const QString &symbol, const QString &hint, const char *role)
{
    clear_->stop();
    const bool saved = symbol == QStringLiteral("✓");
    status_->setAttribute(Qt::WA_TransparentForMouseEvents, saved);
    status_->setFocusPolicy(saved ? Qt::NoFocus : Qt::StrongFocus);
    status_->setIcon(saved ? UiTheme::icon("saved") : QIcon());
    status_->setToolButtonStyle(status_->icon().isNull() ? Qt::ToolButtonTextOnly : Qt::ToolButtonIconOnly);
    status_->setText(symbol);
    status_->setAccessibleName(hint);
    status_->setToolTip(hint);
    UiTheme::setRole(status_, role);
    status_->show();
}

void EditorHeader::setModified(bool modified, const QString &missing)
{
    clear_->stop();
    if (!modified) { status_->hide(); return; }
    indicate(QStringLiteral("●"), missing.isEmpty() ? QStringLiteral("保存修改（Ctrl+S）") : missing, "saveDot");
}

void EditorHeader::showError(const QString &error)
{
    indicate(QStringLiteral("!"), QStringLiteral("保存失败，点击重试\n") + error, "saveError");
    if (isVisible()) QToolTip::showText(status_->mapToGlobal(status_->rect().bottomLeft()),
                                        status_->toolTip(), status_, {}, 4500);
}

void EditorHeader::showSaved(const QString &description)
{
    indicate(QStringLiteral("✓"), description, "saveCheck");
    clear_->start(1250);
}
