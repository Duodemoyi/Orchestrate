#include "homepage.h"

#include "ui/theme.h"
#include "clipboard/clipboardmonitor.h"
#include "platform/globalshortcut.h"
#include "widgets/shortcutsettings.h"
#include "widgets/personalnoteeditor.h"

#include <algorithm>
#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace {

class RecentTitle final : public QLabel
{
    static constexpr int IconSize = 24;

public:
    RecentTitle(const QString &text, const QString &icon, QWidget *parent)
        : QLabel(text, parent), icon_(UiTheme::accentIcon(icon))
    {
        setObjectName(QStringLiteral("cardTitle"));
        setContentsMargins(IconSize + 8, 0, 0, 0);
        setMinimumHeight(IconSize + 4);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QLabel::paintEvent(event);
        QPainter painter(this);
        icon_.paint(&painter, QRect(0, 0, IconSize, height()));
    }

private:
    QIcon icon_;
};

} // namespace

HomePage::HomePage(AppDatabase *database, QWidget *parent)
    : QWidget(parent), database_(database)
{
    setObjectName(QStringLiteral("homePage"));
    UiTheme::setSurface(this, "content");
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("homeScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);

    auto *content = new QWidget(scroll);
    auto *layout = new QVBoxLayout(content);
    UiTheme::setLayoutMetrics(layout, {24, 24, 24, 24}, 16);
    auto *columns = new QHBoxLayout;
    columns->setSpacing(16);
    projects_ = makeSection(RecentKind::Project, QStringLiteral("最近项目"),
                            QStringLiteral("打开过的项目会显示在这里"), QStringLiteral("进入项目"), content);
    tools_ = makeSection(RecentKind::Tool, QStringLiteral("最近工具"),
                         QStringLiteral("用过的工具会显示在这里"), QStringLiteral("进入工具"), content);
    columns->addWidget(projects_.stack->parentWidget(), 1);
    columns->addWidget(tools_.stack->parentWidget(), 1);
    layout->addLayout(columns);
    quickActions_ = new QWidget(content);
    quickActions_->setObjectName("homeQuickActions");
    quickActions_->hide();
    layout->addWidget(quickActions_);

    auto *noteCard = new QFrame(content);
    noteCard->setObjectName(QStringLiteral("personalNoteCard"));
    UiTheme::setSurface(noteCard, "index");
    noteLayout_ = new QVBoxLayout(noteCard);
    noteLayout_->setContentsMargins(0, 0, 0, 0);
    noteLayout_->setSpacing(4);
    noteEditor_ = new PersonalNoteEditor(database_->workspaceRepository(), noteCard);
    noteLayout_->addWidget(noteEditor_);
    noteRetry_ = new QPushButton(QStringLiteral("重试读取提醒"), noteCard);
    noteRetry_->setObjectName(QStringLiteral("personalNoteRetry"));
    UiTheme::setRole(noteRetry_, "quiet");
    noteRetry_->hide();
    noteLayout_->addWidget(noteRetry_, 0, Qt::AlignLeft);
    layout->addWidget(noteCard);

    navigationError_ = new QLabel(content);
    navigationError_->setObjectName(QStringLiteral("homeNavigationError"));
    navigationError_->setWordWrap(true);
    UiTheme::setRole(navigationError_, "error");
    navigationError_->hide();
    layout->addWidget(navigationError_);
    layout->addStretch(1);
    scroll->setWidget(content);

    connect(noteRetry_, &QPushButton::clicked, this, &HomePage::reload);
    if (qApp) qApp->installEventFilter(this);
    reload();
}

HomePage::~HomePage()
{
    if (qApp) qApp->removeEventFilter(this);
}

QString HomePage::sectionObjectSuffix(RecentKind kind)
{
    return kind == RecentKind::Project ? QStringLiteral("Projects") : QStringLiteral("Tools");
}

HomePage::Section HomePage::makeSection(RecentKind kind, const QString &title, const QString &emptyText,
                                        const QString &actionText, QWidget *parent)
{
    Section section;
    const QString suffix = sectionObjectSuffix(kind);
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("recent%1Card").arg(suffix));
    UiTheme::setSurface(card, "index");
    auto *layout = new QVBoxLayout(card);
    UiTheme::setLayoutMetrics(layout, {18, 18, 18, 18}, 10);
    const bool project = kind == RecentKind::Project;
    layout->addWidget(new RecentTitle(title, project ? QStringLiteral("folder") : QStringLiteral("toolbox"), card));

    section.stack = new QStackedWidget(card);
    section.stack->setObjectName(QStringLiteral("recent%1Stack").arg(suffix));
    section.list = new QListWidget(section.stack);
    section.list->setObjectName(QStringLiteral("recent%1").arg(suffix));
    section.list->setTextElideMode(Qt::ElideRight);
    section.list->setWordWrap(false);

    section.list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    section.list->setSelectionMode(QAbstractItemView::SingleSelection);
    section.list->installEventFilter(this);
    section.stack->addWidget(section.list);

    auto *statePage = new QWidget(section.stack);
    auto *stateLayout = new QVBoxLayout(statePage);
    stateLayout->setContentsMargins(0, 12, 0, 12);
    stateLayout->setSpacing(8);
    section.state = new QLabel(statePage);
    section.state->setObjectName(QStringLiteral("recent%1State").arg(suffix));
    section.state->setWordWrap(true);
    section.state->setIndent(7);
    UiTheme::setRole(section.state, "muted");
    stateLayout->addWidget(section.state);
    section.action = new QPushButton(actionText, statePage);
    section.action->setObjectName(QStringLiteral("open%1Module").arg(suffix));
    section.action->setIcon(UiTheme::accentIcon(QStringLiteral("chevron-right")));
    section.action->setLayoutDirection(Qt::RightToLeft);
    UiTheme::setRole(section.action, "quiet");
    auto *actions = new QHBoxLayout;
    actions->addWidget(section.action);
    section.example = new QPushButton(project ? QStringLiteral("导入演示记录") : QStringLiteral("导入示例工具"), statePage);
    section.example->setObjectName(project ? "importDemoRecord" : "importExampleTool");
    section.example->setToolTip(project ? QStringLiteral("新建示例项目，查看公式、插图和文字着色。")
        : QStringLiteral("先预览再导入。运行示例需 Python 3.9 或更高版本，导入时不会运行命令。"));
    UiTheme::setRole(section.example, "quiet");
    connect(section.example, &QPushButton::clicked, this, [this, project] {
        QString error;
        if (!commitIfEditing(&error)) { showNavigationError(error); return; }
        showNavigationError({});
        if (project) emit demoRecordRequested();
        else emit exampleToolRequested();
    });
    actions->addWidget(section.example);
    actions->addStretch();
    stateLayout->addLayout(actions);
    section.retry = new QPushButton(QStringLiteral("重试"), statePage);
    section.retry->setObjectName(QStringLiteral("retryRecent%1").arg(suffix));
    UiTheme::setRole(section.retry, "quiet");
    stateLayout->addWidget(section.retry, 0, Qt::AlignLeft);
    stateLayout->addStretch(1);
    section.stack->addWidget(statePage);
    layout->addWidget(section.stack);
    card->setMinimumHeight(260);

    section.state->setProperty("emptyText", emptyText);
    connect(section.action, &QPushButton::clicked, this, [this, kind] {
        emit moduleRequested(kind == RecentKind::Project ? WorkspacePage::Projects : WorkspacePage::Tools);
    });
    connect(section.retry, &QPushButton::clicked, this, &HomePage::reload);
    connect(section.list, &QListWidget::itemClicked, this, [this, kind](QListWidgetItem *item) {
        if (!item) return;
        activateRecent(kind, item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
    });
    return section;
}

void HomePage::reloadSection(const Section &section, RecentKind kind)
{
    QString error;
    const auto objects = database_->workspaceRepository().recentObjects(kind, &error);
    section.list->clear();
    section.example->hide();
    if (!error.isEmpty()) {
        section.state->setText(QStringLiteral("读取失败：%1").arg(error));
        section.action->hide();
        section.retry->show();
        section.stack->setCurrentWidget(section.state->parentWidget());
        return;
    }
    section.retry->hide();
    if (objects.isEmpty()) {
        section.state->setText(section.state->property("emptyText").toString());
        section.action->show();
        if (kind == RecentKind::Project) {
            const auto projects = database_->projects(&error);
            section.example->setVisible(error.isEmpty() && projects.isEmpty());
        } else {
            const auto tools = database_->automationTools(0, &error);
            const bool exists = std::any_of(tools.cbegin(), tools.cend(), [](const auto &tool) {
                return tool.targetType == "windows-local" && tool.externalId == "example-adapter";
            });
            section.example->setVisible(error.isEmpty() && !exists);
        }
        section.stack->setCurrentWidget(section.state->parentWidget());
        return;
    }
    for (const auto &object : objects) {
        auto *item = new QListWidgetItem(object.displayName, section.list);
        item->setData(Qt::UserRole, object.ref.stableKey);
        item->setData(Qt::UserRole + 1, object.displayName);
        item->setToolTip(object.displayName);
        item->setData(Qt::AccessibleTextRole, object.displayName);
    }
    section.action->hide();
    section.stack->setCurrentWidget(section.list);
}

void HomePage::bindQuickActions(GlobalShortcut *clipboard, GlobalShortcut *ocr, ClipboardMonitor *monitor)
{
    auto *row = new QHBoxLayout(quickActions_);
    row->setContentsMargins(0, 0, 0, 0);
    auto *label = new QLabel(QStringLiteral("按需开启"), quickActions_);
    UiTheme::setRole(label, "muted");
    row->addWidget(label);
    const auto button = [&](const QString &name) {
        auto *action = new QPushButton(quickActions_);
        action->setObjectName(name);
        UiTheme::setRole(action, "quiet");
        row->addWidget(action);
        return action;
    };
    for (auto *shortcut : {clipboard, ocr}) {
        auto *action = button(shortcut->definition().objectPrefix + "HomeEnable");
        const auto update = [action, shortcut, clipboard] {
            const QString name = shortcut == clipboard ? QStringLiteral("快捷剪贴板") : QStringLiteral("截图识字");
            action->setText(name + "  " + GlobalShortcut::text(shortcut->binding()));
            const bool enabled = shortcut->enabled() && !shortcut->hasError();
            action->setDisabled(enabled);
            if (enabled) action->setText(name + QStringLiteral("已开启"));
        };
        update();
        connect(shortcut, &GlobalShortcut::statusChanged, action, update);
        connect(action, &QPushButton::clicked, this, [this, shortcut] {
            const bool ok = ShortcutSettings::changeEnabled(*shortcut, *database_, true);
            showNavigationError(ok ? QString() : shortcut->status());
        });
    }
    auto *listen = button("clipboardMonitorHomeEnable");
    listen->setToolTip(QStringLiteral("自动保存之后复制的内容，可在剪贴板设置中关闭。"));
    const auto refresh = [listen](bool enabled) {
        listen->setText(enabled ? QStringLiteral("已监听剪贴板") : QStringLiteral("监听剪贴板并保存历史"));
        listen->setDisabled(enabled);
    };
    refresh(monitor->enabled());
    connect(monitor, &ClipboardMonitor::enabledChanged, listen, refresh);
    connect(listen, &QPushButton::clicked, this, [this, monitor] {
        QString error;
        monitor->setEnabled(true, &error);
        showNavigationError(error);
    });
    row->addStretch();
    auto *dismiss = button("dismissHomeTips");
    dismiss->setText(QStringLiteral("不再提示"));
    connect(dismiss, &QPushButton::clicked, this, [this] {
        QString error;
        if (database_->setSetting("home.quick_actions_hidden", "true", &error)) quickActions_->hide();
        showNavigationError(error);
    });
    reload();
}

void HomePage::reload()
{
    reloadSection(projects_, RecentKind::Project);
    reloadSection(tools_, RecentKind::Tool);
    quickActions_->setVisible(quickActions_->layout()
        && (!projects_.example->isHidden() || !tools_.example->isHidden())
        && database_->setting("home.quick_actions_hidden") != "true");

    QString error;
    const PersonalNote note = database_->workspaceRepository().personalNote(&error);
    // A fallback produced by a failed read is display-only, never a saved value.
    // Keep the last known good note visible and locked until a successful reread.
    if (error.isEmpty()) noteEditor_->setSavedNote(note);
    noteEditor_->setReadError(error.isEmpty() ? QString()
        : QStringLiteral("个人提醒读取失败：%1").arg(error));
    noteRetry_->setVisible(!error.isEmpty());
}

bool HomePage::commitIfEditing(QString *errorMessage)
{
    return noteEditor_->commitIfEditing(errorMessage);
}

void HomePage::showNavigationError(const QString &message)
{
    navigationError_->setText(message);
    navigationError_->setVisible(!message.isEmpty());
}

void HomePage::activateRecent(RecentKind kind, const QString &stableKey, const QString &displayName)
{
    pendingNavigationTarget_ = displayName;
    QString error;
    if (!commitIfEditing(&error)) {
        showNavigationError(QStringLiteral("尚未打开“%1”：请先成功保存个人提醒。草稿和点击目标均已保留。\n%2")
                                .arg(displayName, error));
        return;
    }
    pendingNavigationTarget_.clear();
    showNavigationError(QString());
    if (kind == RecentKind::Project) emit projectOpenRequested(stableKey.toInt());
    else emit toolOpenRequested(stableKey);
}

bool HomePage::eventFilter(QObject *watched, QEvent *event)
{
    for (const auto &section : {projects_, tools_}) {
        if (watched == section.list && event->type() == QEvent::KeyPress) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter) continue;
            if (auto *item = section.list->currentItem()) {
                const RecentKind kind = section.list == projects_.list ? RecentKind::Project : RecentKind::Tool;
                activateRecent(kind, item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
            }
            return true;
        }
    }

    if (event->type() == QEvent::MouseButtonPress) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        for (const auto &section : {projects_, tools_}) {
            if (watched != section.list->viewport()) continue;
            if (auto *item = section.list->itemAt(mouse->position().toPoint()))
                pendingNavigationTarget_ = item->data(Qt::UserRole + 1).toString();
        }
    }
    if (event->type() != QEvent::MouseButtonPress || !noteEditor_->isEditing())
        return QWidget::eventFilter(watched, event);
    auto *widget = qobject_cast<QWidget *>(watched);
    if (!widget || widget->window() != window()) return QWidget::eventFilter(watched, event);
    if (widget == noteEditor_ || noteEditor_->isAncestorOf(widget)) return QWidget::eventFilter(watched, event);
    // Consume an in-window outside press while composing so its later clicked
    // signal cannot commit and navigate through a second, non-pointer path.
    if (noteEditor_->inputMethodActive()) return true;

    QString error;
    if (!commitIfEditing(&error)) {
        const QString target = pendingNavigationTarget_.isEmpty() ? QString()
            : QStringLiteral("尚未打开“%1”。").arg(pendingNavigationTarget_);
        showNavigationError(QStringLiteral("%1个人提醒尚未保存，已保留目标和草稿。%2").arg(target, error));
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void HomePage::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    const int gap = qBound(0, (height() - 500) / 5, 80);
    noteLayout_->setContentsMargins(0, gap, 0, 0);
}

void HomePage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    reload();
}
