#include "ui/theme.h"
#include "widgets/workspacesplitter.h"
#include "automationpage.h"
#include "automation/commandarguments.h"
#include "automation/commandform.h"
#include "automation/commandidentityreconciler.h"
#include "automation/commandpresentation.h"
#include "automation/toolstate.h"
#include "automation/toolstatereader.h"
#include "data/toolidentity.h"
#include "automation/wslprocess.h"
#include "automation/sshconnection.h"
#include "automation/commandlaunch.h"
#include "automation/tooleditor.h"
#include "automation/toolconfiguration.h"
#include "automation/optionssource.h"
#include "automation/discoverydialog.h"
#include "widgets/treeaccessibility.h"
#include "widgets/textlayoutguard.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QTextCursor>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStringDecoder>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include "widgets/siblingorderview.h"
#include <QVBoxLayout>

#include <limits>
#include <memory>

namespace {

constexpr int kGroupItem = 1;
constexpr int kToolItem = 2;
constexpr int kHasStateFileRole = Qt::UserRole + 2;
const QString kUngroupedNameKey = QStringLiteral("automation.ungrouped_name");
const QString kBuiltinGroupKey = QStringLiteral("automation.builtin_group_id");
const QString kBuiltinGroupName = QStringLiteral("系统工具");

QFrame *makeSurface(QWidget *parent, const char *surface = "section")
{
    auto *card = new QFrame(parent);
    UiTheme::setSurface(card, surface);
    return card;
}

QLabel *makeCardTitle(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("cardTitle"));
    return label;
}

QLabel *makeMuted(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("muted"));
    label->setWordWrap(true);
    return label;
}

QLabel *makeTag(const QString &text, const QString &objectName, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(objectName);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return label;
}

QString jsonString(const QJsonObject &object, const QString &key, const QString &fallback = QString())
{
    const QJsonValue value = object.value(key);
    return value.isString() ? value.toString() : fallback;
}

QString displayArgument(const QString &value)
{
    return value.contains(QLatin1Char(' ')) ? QStringLiteral("\"%1\"").arg(value) : value;
}

QString resultLabel(const QString &result, const QString &toolId = QString())
{
    if (result == QStringLiteral("success")) return QStringLiteral("成功");
    if (result == QStringLiteral("already")) {
        return toolId == QStringLiteral("daily-check-in") ? QStringLiteral("今天已签到") : QStringLiteral("已处理");
    }
    if (result == QStringLiteral("failure")) return QStringLiteral("失败");
    if (result == QStringLiteral("skipped")) return QStringLiteral("跳过");
    if (result == QStringLiteral("disabled")) return QStringLiteral("已停用");
    if (result == QStringLiteral("running")) return QStringLiteral("运行中");
    if (result == QStringLiteral("partial_success")) return QStringLiteral("部分成功");
    if (result == QStringLiteral("none")) return QStringLiteral("暂无状态");
    if (result == QStringLiteral("expired")) return QStringLiteral("已过期");
    return result.isEmpty() || result == QStringLiteral("unknown") ? QStringLiteral("未知") : result;
}

struct StatusAppearance {
    const char *badgeRole;
    QColor color;
};

StatusAppearance statusAppearance(const QString &result)
{
    if (result == QStringLiteral("success") || result == QStringLiteral("already"))
        return {"badgeSuccess", UiTheme::Success};
    if (result == QStringLiteral("failure"))
        return {"badgeError", UiTheme::Danger};
    if (result == QStringLiteral("running") || result == QStringLiteral("loading"))
        return {"badgeActive", UiTheme::Accent};
    if (result == QStringLiteral("none") || result == QStringLiteral("disabled") || result == QStringLiteral("skipped"))
        return {"badgeMuted", UiTheme::Muted};
    return {"badgeWarning", UiTheme::Warning};
}

QIcon statusDot(const QColor &color)
{
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(QRectF(8, 8, 16, 16));
    return QIcon(pixmap);
}

class CommandNameLabel final : public QLabel {
public:
    CommandNameLabel(const QString &name, QWidget *parent) : QLabel(name.simplified(), parent)
    {
        setObjectName(QStringLiteral("commandName"));
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setAccessibleName(name);
        QPalette namePalette = palette();
        namePalette.setColor(QPalette::Disabled, QPalette::WindowText, UiTheme::Disabled);
        namePalette.setColor(QPalette::Disabled, QPalette::Text, UiTheme::Disabled);
        setPalette(namePalette);
        QFont nameFont = font();
        nameFont.setBold(true);
        if (nameFont.pixelSize() > 0) nameFont.setPixelSize(nameFont.pixelSize() + 2);
        else nameFont.setPointSizeF(nameFont.pointSizeF() + 1.0);
        setFont(nameFont);
    }
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        style()->drawItemText(&painter, contentsRect(), Qt::AlignLeft | Qt::AlignVCenter,
            palette(), isEnabled(), fontMetrics().elidedText(text().simplified(), Qt::ElideRight,
                contentsRect().width()), QPalette::WindowText);
    }
};

class CommandPlayIcon final : public QWidget {
public:
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        icon_.paint(&painter, rect().adjusted(2, 2, -2, -2), Qt::AlignCenter,
                    isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }
private:
    const QIcon icon_ = UiTheme::icon(QStringLiteral("play"));
};

QWidget *makeCommandRow(const AppDatabase::ToolCommand &command, QWidget *parent)
{
    auto *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("commandRow"));
    row->setAttribute(Qt::WA_TransparentForMouseEvents);
    row->setEnabled(command.enabled);
    QPalette rowPalette = row->palette();
    rowPalette.setColor(QPalette::Disabled, QPalette::WindowText, UiTheme::Disabled);
    rowPalette.setColor(QPalette::Disabled, QPalette::Text, UiTheme::Disabled);
    row->setPalette(rowPalette);
    auto *layout = new QHBoxLayout(row);
    UiTheme::setLayoutMetrics(layout, {14, 9, 14, 9}, 12);

    auto *icon = new CommandPlayIcon(row);
    icon->setFixedSize(22, 22);
    layout->addWidget(icon, 0, Qt::AlignVCenter);
    layout->addWidget(new CommandNameLabel(command.name, row), 1);
    return row;
}

} // namespace

AutomationPage::AutomationPage(AppDatabase *database, QWidget *parent)
    : QWidget(parent)
    , database_(database)
{
    runCoordinator_ = new RunCoordinator(this);
    connect(runCoordinator_, &RunCoordinator::notificationReady,
            this, &AutomationPage::desktopNotificationRequested);
    connect(runCoordinator_, &RunCoordinator::runConverged,
            this, &AutomationPage::handleRunConverged);
    connect(runCoordinator_, &RunCoordinator::stateReadRequested, this,
            [this](int toolId, const RunId &id) {
        if (activeRuns_.value(toolId) != id) return;
        AppDatabase::AutomationTool tool;
        if (!findTool(toolId, &tool) || tool.statePath.isEmpty()) {
            runCoordinator_->stateReadFailed(toolId);
            return;
        }
        // Existing reads stay single-flight; their completion enters the same
        // observe path whether this request was automatic or manually refreshed.
        refreshStateForTool(toolId, selectedToolId_ == toolId);
    });

    UiTheme::setSurface(this, "content");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);
    auto *newGroupButton = new QPushButton(QStringLiteral("新建工具组"), this);
    UiTheme::setRole(newGroupButton, "quiet");
    toolbar->addWidget(newGroupButton);
    auto *importButton = new QPushButton(QStringLiteral("接入工具"), this);
    importButton->setObjectName(QStringLiteral("registerTool"));
    UiTheme::setRole(importButton, "primary");
    importButton->setToolTip(QStringLiteral("从本地、WSL 或 SSH 的 JSON 声明接入工具与命令。"));
    connect(importButton, &QPushButton::clicked, this, [this] { discoverCommands(); });
    toolbar->addWidget(importButton);

    auto *splitter = new WorkspaceSplitter(Qt::Horizontal, this);

    // ---- Left: groups and tools ----
    auto *treeCard = makeSurface(splitter, "index");
    treeCard->setObjectName(QStringLiteral("workspaceIndex"));
    auto *treeLayout = new QVBoxLayout(treeCard);
    UiTheme::setLayoutMetrics(treeLayout, {16, 22, 16, 24}, 8);
    auto *treeTitle = makeCardTitle(QStringLiteral("工具组"), treeCard);
    treeTitle->setContentsMargins(4, 0, 0, 0);
    treeLayout->addWidget(treeTitle);
    groupHint_ = makeMuted(QStringLiteral("右键可重命名或移除。"), treeCard);
    groupHint_->setContentsMargins(4, 0, 0, 4);
    groupHint_->hide();
    auto *orderedTree = new SiblingOrderTree(treeCard);
    tree_ = orderedTree;
    orderedTree->saveOrder = [this](QTreeWidgetItem *item, const QList<int> &ids) {
        QString error;
        const bool saved = item->parent()
            ? database_->reorderTools(item->parent()->data(0, Qt::UserRole).toInt(), ids, &error)
            : database_->reorderToolGroups(ids, &error);
        if (!saved) showError(error);
        return saved;
    };
    orderedTree->isContainer = [](QTreeWidgetItem *item) { return !item->parent(); };
    orderedTree->canTransfer = [](const QList<QTreeWidgetItem *> &items, QTreeWidgetItem *group) {
        return items.size() == 1 && items.first()->parent() && group && !group->parent()
            && items.first()->parent() != group;
    };
    orderedTree->saveTransfer = [this](const QList<QTreeWidgetItem *> &items, QTreeWidgetItem *group) {
        const int toolId = items.first()->data(0,Qt::UserRole).toInt();
        QString error;
        if (!database_->setToolGroup(toolId,group->data(0,Qt::UserRole).toInt(),&error)) {
            showError(error); return false;
        }
        loadAll(toolId);
        if (tree_->currentItem()) tree_->scrollToItem(tree_->currentItem());
        return true;
    };
    synchronizeTreeAccessibility(tree_);
    tree_->setObjectName(QStringLiteral("toolTree"));
    tree_->setColumnCount(2);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setRootIsDecorated(true);
    tree_->setIndentation(18);
    tree_->setIconSize(QSize(16, 16));
    tree_->setMinimumWidth(240);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setMouseTracking(true);
    tree_->setAccessibleDescription(QStringLiteral("拖动工具组或工具排序，拖入其他工具组归类；Ctrl+上或下箭头调序。"));
    tree_->setToolTip(QStringLiteral("拖入工具组归类；拖动或 Ctrl+↑/↓ 调整同层顺序。"));
    treeLayout->addWidget(tree_, 1);
    treeLayout->addLayout(toolbar);

    // ---- Right: empty state or tool details ----
    detailsStack_ = new QStackedWidget(splitter);

    auto *emptyPage = makeSurface(detailsStack_, "content");
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(36, 36, 36, 36);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);
    emptyTitle_ = new QLabel(emptyPage);
    emptyTitle_->setObjectName(QStringLiteral("emptyStateTitle"));
    emptyTitle_->setTextFormat(Qt::PlainText);
    emptyTitle_->setWordWrap(true);
    emptyTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    emptyTitle_->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyTitle_);
    emptyMessage_ = makeMuted(QString(), emptyPage);
    emptyMessage_->setObjectName(QStringLiteral("emptyStateMessage"));
    emptyMessage_->setAlignment(Qt::AlignCenter);
    emptyMessage_->setWordWrap(true);
    emptyLayout->addWidget(emptyMessage_);
    emptyLayout->addStretch(2);
    detailsStack_->addWidget(emptyPage);

    auto *detailsScroll = new QScrollArea(detailsStack_);
    detailsScroll->setObjectName(QStringLiteral("detailsScroll"));
    detailsScroll->setFrameShape(QFrame::NoFrame);
    detailsScroll->setWidgetResizable(true);
    detailsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    detailsScroll->viewport()->setAutoFillBackground(false);
    auto *column = new QWidget(detailsScroll);
    column->setObjectName(QStringLiteral("detailsColumn"));
    column->setAutoFillBackground(false);
    auto *columnLayout = new QVBoxLayout(column);
    UiTheme::setSurface(column, "content");
    columnLayout->setContentsMargins(0, 0, 0, 0);
    columnLayout->setSpacing(0);

    // Header: identity and registration actions.
    auto *headerCard = makeSurface(column);
    auto *headerLayout = new QVBoxLayout(headerCard);
    UiTheme::setLayoutMetrics(headerLayout, {24, 22, 24, 22}, 6);
    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    auto *homeButton = new QPushButton(UiTheme::icon(QStringLiteral("home")), QStringLiteral("主页"), headerCard);
    homeButton->setObjectName(QStringLiteral("returnHomeButton"));
    UiTheme::setRole(homeButton, "quiet");
    connect(homeButton, &QPushButton::clicked, this, &AutomationPage::homeRequested);
    headerRow->addWidget(homeButton);
    toolName_ = new QLabel(headerCard);
    toolName_->setObjectName(QStringLiteral("toolName"));
    toolName_->setWordWrap(true);
    toolName_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    headerRow->addWidget(toolName_, 1);
    toolSource_ = makeTag(QString(), QStringLiteral("tagMuted"), headerCard);
    toolSource_->setToolTip(QStringLiteral("在左侧右键工具，选择“查看工具信息”查看连接与位置。"));
    toolSource_->hide();
    headerRow->addWidget(toolSource_);
    reloadManifestButton_ = new QPushButton(QStringLiteral("重新读取声明"), headerCard);
    UiTheme::setRole(reloadManifestButton_, "quiet");
    reloadManifestButton_->setToolTip(QStringLiteral("重新读取接入声明，更新命令和工具信息；保留分组。"));
    headerRow->addWidget(reloadManifestButton_);
    deleteToolButton_ = new QPushButton(QStringLiteral("移除注册"), headerCard);
    deleteToolButton_->setObjectName(QStringLiteral("dangerButton"));
    headerRow->addWidget(deleteToolButton_);
    headerLayout->addLayout(headerRow);
    columnLayout->addWidget(headerCard);

    // Current state.
    auto *stateCard = makeSurface(column);
    stateSection_ = stateCard;
    auto *stateLayout = new QVBoxLayout(stateCard);
    UiTheme::setLayoutMetrics(stateLayout, {24, 22, 24, 24}, 8);
    auto *stateHeader = new QHBoxLayout;
    stateHeader->addWidget(makeCardTitle(QStringLiteral("当前状态"), stateCard));
    stateHeader->addStretch(1);
    auto *refreshButton = new QPushButton(UiTheme::icon(QStringLiteral("refresh")),
                                          QString(), stateCard);
    refreshButton->setObjectName(QStringLiteral("refreshStateButton"));
    refreshButton->setIconSize(QSize(22,22));
    refreshButton->setFixedSize(36,36);
    refreshButton->setAccessibleName(QStringLiteral("刷新状态"));
    refreshButton->setCursor(Qt::PointingHandCursor);
    UiTheme::setRole(refreshButton, "quiet");
    refreshButton->setToolTip(QStringLiteral("刷新状态：重新读取当前状态 JSON，不会运行工具命令。"));
    stateHeader->addWidget(refreshButton);
    stateLayout->addLayout(stateHeader);
    auto *badgeRow = new QHBoxLayout;
    stateBadge_ = new QLabel(stateCard);
    stateBadge_->setObjectName(QStringLiteral("stateBadge"));
    badgeRow->addWidget(stateBadge_);
    badgeRow->addStretch(1);
    stateLayout->addLayout(badgeRow);
    stateSummary_ = new QLabel(stateCard);
    stateSummary_->setObjectName(QStringLiteral("stateSummary"));
    stateSummary_->setWordWrap(true);
    stateSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stateLayout->addWidget(stateSummary_);
    stateItemsTitle_ = makeMuted(QStringLiteral("状态明细"), stateCard);
    stateItemsTitle_->setContentsMargins(0, 6, 0, 0);
    stateLayout->addWidget(stateItemsTitle_);
    stateItemsBox_ = new QWidget(stateCard);
    stateItemsLayout_ = new QVBoxLayout(stateItemsBox_);
    stateItemsLayout_->setContentsMargins(0, 0, 0, 0);
    stateItemsLayout_->setSpacing(6);
    stateLayout->addWidget(stateItemsBox_);
    columnLayout->addWidget(stateCard);

    // Commands and the output of the latest run.
    auto *commandCard = makeSurface(column, "content");
    auto *commandLayout = new QVBoxLayout(commandCard);
    UiTheme::setLayoutMetrics(commandLayout, {24, 22, 24, 24}, 10);
    auto *commandHeader = new QHBoxLayout;
    commandHeader->addWidget(makeCardTitle(QStringLiteral("工具命令"), commandCard));
    commandHeader->addStretch(1);

    commandHint_ = new QLabel(commandCard);
    commandHint_->setObjectName(QStringLiteral("sourceText"));
    commandHeader->addWidget(commandHint_);
    commandHint_->hide();
    commandLayout->addLayout(commandHeader);
    auto *orderedCommands = new SiblingOrderList(commandCard);
    commandList_ = orderedCommands;
    orderedCommands->saveOrder = [this](QListWidgetItem *item, const QList<int> &ids) {
        const int toolId = selectedToolId_, selected = item->data(Qt::UserRole).toInt();
        const auto commands = database_->toolCommands(toolId);
        QHash<int, AppDatabase::ToolCommand> byId;
        for (const auto &command : commands) byId.insert(command.id, command);
        if (ids.size() != commands.size() || QSet<int>(ids.begin(), ids.end()).size() != commands.size()) return false;
        QList<AppDatabase::ToolCommand> ordered;
        for (int id : ids) { if (!byId.contains(id)) return false; ordered.append(byId.value(id)); }
        if (!saveUserCommands(toolId, ordered)) return false;
        // Taking a QListWidget item destroys its row widget. Rebuild after the
        // shared ordering widget has completed its move, retaining selection.
        QTimer::singleShot(0, this, [this, toolId, selected] {
            if (selectedToolId_ != toolId) return;
            loadToolDetails(toolId);
            for (int i = 0; i < commandList_->count(); ++i)
                if (commandList_->item(i)->data(Qt::UserRole).toInt() == selected) commandList_->setCurrentRow(i);
        });
        return true;
    };
    commandList_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(commandList_, &QListWidget::customContextMenuRequested, this, &AutomationPage::showCommandContextMenu);
    commandList_->setAccessibleDescription(QStringLiteral("双击运行；右键设置结束提醒或启停；拖动或 Ctrl+上/下箭头排序。"));
    commandList_->setObjectName(QStringLiteral("commandList"));
    commandList_->setSpacing(0);
    commandList_->setSelectionMode(QAbstractItemView::SingleSelection);
    commandList_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    commandList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    commandList_->setMouseTracking(true);
    commandLayout->addWidget(commandList_);

    runPanel_ = new QFrame(commandCard);
    runPanel_->setObjectName(QStringLiteral("runPanel"));
    auto *runLayout = new QVBoxLayout(runPanel_);
    runLayout->setContentsMargins(14, 10, 14, 10);
    runLayout->setSpacing(6);
    auto *runHeader = new QHBoxLayout;
    runTitle_ = new QLabel(runPanel_);
    runTitle_->setObjectName(QStringLiteral("runTitle"));
    runTitle_->setWordWrap(true);
    runHeader->addWidget(runTitle_, 1);
    runStatus_ = new QLabel(runPanel_);
    runStatus_->setObjectName(QStringLiteral("runStatus"));
    runHeader->addWidget(runStatus_);
    runLayout->addLayout(runHeader);
    runOutput_ = new QPlainTextEdit(runPanel_);
    runOutput_->setObjectName(QStringLiteral("runOutput"));
    runOutput_->setReadOnly(true);
    runOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    runOutput_->setMinimumHeight(90);
    runOutput_->setMaximumHeight(200);
    runOutput_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    TextLayoutGuard::configure(runOutput_);
    runOutput_->setUndoRedoEnabled(false);
    runLayout->addWidget(runOutput_);
    notificationStatus_ = makeMuted(QString(), runPanel_);
    notificationStatus_->setObjectName(QStringLiteral("notificationUnavailable"));
    notificationStatus_->hide();
    runLayout->addWidget(notificationStatus_);
    runPanel_->hide();
    commandLayout->addWidget(runPanel_);
    columnLayout->addWidget(commandCard);

    columnLayout->addStretch(1);

    detailsScroll->setWidget(column);
    detailsStack_->addWidget(detailsScroll);

    splitter->addWidget(treeCard);
    splitter->addWidget(detailsStack_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    splitter->setSizes({300, 900});
    layout->addWidget(splitter, 1);

    connect(newGroupButton, &QPushButton::clicked, this, &AutomationPage::createGroup);
    connect(tree_, &QTreeWidget::itemSelectionChanged, this, &AutomationPage::handleTreeSelection);
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item || item->data(0, Qt::UserRole + 1).toInt() != kToolItem) return;
        AppDatabase::AutomationTool tool;
        if (findTool(item->data(0, Qt::UserRole).toInt(), &tool))
            emit toolOpenRequested(ToolIdentity::fromTool(tool));
    });
    tree_->installEventFilter(this);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &AutomationPage::showTreeContextMenu);
    connect(refreshButton, &QPushButton::clicked, this, &AutomationPage::refreshState);
    connect(reloadManifestButton_, &QPushButton::clicked, this, &AutomationPage::reloadManifest);
    connect(deleteToolButton_, &QPushButton::clicked, this, &AutomationPage::deleteTool);
    connect(commandList_, &QListWidget::itemActivated, this, &AutomationPage::runCommand);
    // Only wake when a cached status expires; never poll tool state files.
    stateExpiryTimer_ = new QTimer(this);
    stateExpiryTimer_->setSingleShot(true);
    stateExpiryTimer_->setTimerType(Qt::PreciseTimer);
    connect(stateExpiryTimer_, &QTimer::timeout, this, &AutomationPage::updateCachedStateExpiry);

    syncBuiltinTools();
    loadAll();
    refreshAllStates();
}

QString AutomationPage::ungroupedName() const
{
    const QString name = database_ != nullptr ? database_->setting(kUngroupedNameKey).trimmed() : QString();
    return name.isEmpty() ? QStringLiteral("未分组") : name;
}

bool AutomationPage::hasRunningCommands() const
{
    if (!activeRuns_.isEmpty()) return true;
    for (const auto &process : runningProcesses_) {
        if (process && process->state() != QProcess::NotRunning) return true;
    }
    return false;
}

void AutomationPage::reportNotificationUnavailable()
{
    if (notificationUnavailableExplained_) return;
    notificationUnavailableExplained_ = true;
    if (notificationStatus_) {
        notificationStatus_->setText(
            QStringLiteral("暂时无法显示任务提醒，真实运行结果已保留在此页面。"));
        notificationStatus_->show();
    }
}

void AutomationPage::handleRunConverged(const RunId &id, RunOutcomeKind outcome)
{
    const auto kindIt = runKinds_.find(id.toString());
    if (kindIt == runKinds_.end()) return;
    const RunKind kind = kindIt.value();
    runKinds_.erase(kindIt);

    int toolId = 0;
    for (auto it = activeRuns_.begin(); it != activeRuns_.end(); ++it) {
        if (it.value() == id) {
            toolId = it.key();
            activeRuns_.erase(it);
            break;
        }
    }
    if (toolId <= 0 || !runRecords_.contains(toolId)) return;
    auto &record = runRecords_[toolId];
    const bool wasAwaitingState = kind == RunKind::Background && record.running;
    record.running = false;
    if (wasAwaitingState) {
        record.failed = outcome == RunOutcomeKind::Failed;
        record.indeterminate = outcome == RunOutcomeKind::Indeterminate;
        if (outcome == RunOutcomeKind::Succeeded) {
            record.status = QStringLiteral("已完成 · %1")
                .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
            appendRunOutput(toolId, QStringLiteral("已取得本次后台运行的最终结果：成功。\n"));
        } else if (outcome == RunOutcomeKind::Failed) {
            record.status = QStringLiteral("失败（后台任务最终结果）");
            appendRunOutput(toolId, QStringLiteral("已取得本次后台运行的最终结果：失败。\n"));
        } else {
            record.status = QStringLiteral("结果未确认");
            appendRunOutput(toolId,
                QStringLiteral("等待已结束：结果未确认，未获得本次运行的最终状态。\n"));
        }
    }
    updateToolIcon(toolId);
    if (selectedToolId_ == toolId) renderRunRecord();
}

int AutomationPage::builtinToolGroupId()
{
    // The group is created once, on first start. If the user later deletes it,
    // new built-in tools go to the ungrouped section instead of recreating it.
    QString error;
    const QList<AppDatabase::ToolGroup> groups = database_->toolGroups(&error);
    const QString stored = database_->setting(kBuiltinGroupKey);
    if (!stored.isEmpty()) {
        for (const AppDatabase::ToolGroup &group : groups) {
            if (group.id == stored.toInt()) {
                return group.id;
            }
        }
        return 0;
    }
    int groupId = 0;
    for (const AppDatabase::ToolGroup &group : groups) {
        if (group.name == kBuiltinGroupName) {
            groupId = group.id;
        }
    }
    if (groupId == 0 && !database_->addToolGroup(kBuiltinGroupName, &groupId, &error)) {
        return 0;
    }
    database_->setSetting(kBuiltinGroupKey, QString::number(groupId), &error);
    return groupId;
}

void AutomationPage::syncBuiltinTools()
{
    // Bundled declarations follow the portable application directory. Every
    // insert, update and path migration uses the same identity/transaction path
    // as an explicit import, while the page is refreshed once after syncing.
    if (database_ == nullptr) return;
    const QDir toolsDirectory(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tools")));
    const QStringList folders = toolsDirectory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    if (folders.isEmpty()) return;

    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    QStringList problems;
    for (const QString &folder : folders) {
        error.clear();
        const QString manifestPath = QDir(toolsDirectory.filePath(folder)).filePath(
            QStringLiteral("orchestrate-tool.json"));
        if (!QFileInfo::exists(manifestPath)) continue;
        QByteArray data;
        ParsedManifest manifest;
        if (!readManifest(manifestPath, &data, &error)
            || !parseManifest(data, manifestPath, QString(), &manifest, &error)) {
            problems.append(QStringLiteral("%1：%2").arg(folder, error));
            continue;
        }
        manifest.tool.builtin = true;

        const AppDatabase::AutomationTool *existing = nullptr;
        int identityMatches = 0;
        for (const auto &candidate : tools) {
            if (!(ToolIdentity::fromTool(candidate) == ToolIdentity::fromTool(manifest.tool))) continue;
            existing = &candidate;
            ++identityMatches;
        }
        if (identityMatches > 1) {
            problems.append(QStringLiteral("%1：工具身份无法唯一匹配，未选择任意注册行。").arg(folder));
            continue;
        }

        bool saved = false;
        int savedId = existing ? existing->id : 0;
        const bool assignBuiltinGroup = existing == nullptr || (!existing->builtin && existing->groupId == 0);
        if (existing != nullptr && existing->customized) {
            auto commands = database_->toolCommands(existing->id, &error);
            ParsedManifest snapshot;
            snapshot.tool = *existing;
            snapshot.commands = commands;
            auto plan = CommandIdentityReconciler().plan(*existing, commands, snapshot);
            const QString oldRoot = QFileInfo(existing->registrationPath).absolutePath();
            const QString newRoot = QFileInfo(manifestPath).absolutePath();
            const auto relocate = [&](QString value) {
                const QString normalized = QDir::fromNativeSeparators(value);
                if (normalized.compare(oldRoot, Qt::CaseInsensitive) == 0) return newRoot;
                if (normalized.startsWith(oldRoot + '/', Qt::CaseInsensitive))
                    return newRoot + normalized.mid(oldRoot.size());
                return value;
            };
            plan.tool.registrationPath = manifestPath;
            plan.tool.builtin = true;
            plan.tool.customized = true;
            if (plan.tool.targetType == QStringLiteral("windows-local")) {
                plan.tool.workingDirectory = relocate(plan.tool.workingDirectory);
                plan.tool.statePath = relocate(plan.tool.statePath);
                for (auto &command : plan.commands) {
                    command.executable = relocate(command.executable);
                    for (auto &argument : command.arguments) argument = relocate(argument);
                }
            }
            plan.groupOverride = assignBuiltinGroup;
            plan.rememberBuiltinGroup = assignBuiltinGroup;
            plan.groupName = assignBuiltinGroup ? kBuiltinGroupName : QString();
            saved = error.isEmpty() && database_->saveManifestUpdate(plan, nullptr, &error);
        } else if (existing != nullptr) {
            manifest.tool.id = existing->id;
            manifest.groupOverride = assignBuiltinGroup;
            manifest.rememberBuiltinGroup = assignBuiltinGroup;
            manifest.group = assignBuiltinGroup ? kBuiltinGroupName : QString();
            saved = ManifestParser::save(*database_, existing->id, manifest, &savedId, &error);
        } else {
            manifest.groupOverride = true;
            manifest.rememberBuiltinGroup = true;
            manifest.group = kBuiltinGroupName;
            manifest.tool.groupId = 0;
            saved = ManifestParser::save(*database_, 0, manifest, &savedId, &error);
        }
        if (!saved) problems.append(QStringLiteral("%1：%2").arg(folder, error));
    }
    if (!problems.isEmpty())
        showError(QStringLiteral("内置工具加载失败：\n%1").arg(problems.join(QLatin1Char('\n'))));
}


AutomationPage::~AutomationPage()
{
    // QProcess can emit finished while being destroyed. Disconnect callbacks
    // before C++ members (state caches and run records) have been destroyed.
    for (auto *process : findChildren<QProcess *>()) {
        process->blockSignals(true);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
        delete process;
    }
    // Stop background retry/deadline timers before member snapshots disappear.
    delete runCoordinator_;
    runCoordinator_ = nullptr;
}

bool AutomationPage::showToolOverview(const ToolIdentity &identity, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    QString readError;
    const auto tools = database_->automationTools(0, &readError);
    if (!readError.isEmpty()) {
        if (errorMessage) *errorMessage = readError;
        return false;
    }
    AppDatabase::AutomationTool requested;
    int matches = 0;
    for (const auto &tool : tools) {
        if (ToolIdentity::fromTool(tool) == identity) {
            requested = tool;
            ++matches;
        }
    }
    if (matches != 1) {
        if (errorMessage) {
            *errorMessage = matches == 0 ? QStringLiteral("工具不存在，无法打开概览。")
                                         : QStringLiteral("工具身份不唯一，无法打开概览。");
        }
        return false;
    }
    if (selectedToolId_ != requested.id || detailsStack_->currentIndex() != 1) loadAll(requested.id);
    if (selectedToolId_ != requested.id || detailsStack_->currentIndex() != 1) {
        if (errorMessage) *errorMessage = QStringLiteral("工具概览加载失败，请重试。");
        return false;
    }
    return true;
}

bool AutomationPage::findTool(int toolId, AppDatabase::AutomationTool *tool) const
{
    if (database_ == nullptr || toolId <= 0) {
        return false;
    }
    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    for (const AppDatabase::AutomationTool &candidate : tools) {
        if (candidate.id == toolId) {
            if (tool != nullptr) {
                *tool = candidate;
            }
            return true;
        }
    }
    return false;
}

void AutomationPage::loadAll(int preferredToolId)
{
    // Keep the current selection and collapsed groups across rebuilds.
    int selectType = 0;
    int selectId = 0;
    if (preferredToolId > 0) {
        selectType = kToolItem;
        selectId = preferredToolId;
    } else if (QTreeWidgetItem *current = tree_->currentItem()) {
        selectType = current->data(0, Qt::UserRole + 1).toInt();
        selectId = current->data(0, Qt::UserRole).toInt();
    }
    QSet<int> collapsedGroups;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        if (!tree_->topLevelItem(i)->isExpanded()) {
            collapsedGroups.insert(tree_->topLevelItem(i)->data(0, Qt::UserRole).toInt());
        }
    }
    const bool preferredShownBefore = preferredToolId > 0 && preferredToolId == selectedToolId_
        && detailsStack_->currentIndex() == 1;

    {
        const QSignalBlocker blocker(tree_);
        tree_->clear();
    }

    if (database_ == nullptr) {
        showError(QStringLiteral("数据库未连接。"));
        return;
    }

    QString error;
    const QList<AppDatabase::ToolGroup> groups = database_->toolGroups(&error, true);
    if (!error.isEmpty()) {
        showError(error);
        return;
    }
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    if (!error.isEmpty()) {
        showError(error);
        return;
    }

    QHash<int, QTreeWidgetItem *> groupItems;
    const auto addGroupItem = [this, &groupItems](int id, const QString &name, const QString &tooltip) {
        auto *item = new QTreeWidgetItem(tree_);
        item->setText(0, name);
        item->setData(0, Qt::UserRole, id);
        item->setData(0, Qt::UserRole + 1, kGroupItem);
        item->setData(0, SiblingOrderScopeRole, QStringLiteral("tool-groups"));
        item->setIcon(0, UiTheme::icon(QStringLiteral("folder")));
        item->setToolTip(0, tooltip);
        QFont font = item->font(0);
        font.setWeight(QFont::DemiBold);
        item->setFont(0, font);
        item->setForeground(1, QColor(UiTheme::Muted));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        groupItems.insert(id, item);
    };
    for (const AppDatabase::ToolGroup &group : groups) {
        const QString name = group.id == 0 ? ungroupedName() : group.name;
        addGroupItem(group.id, name, QStringLiteral("工具组：%1；拖动调整组间顺序").arg(name));
    }

    QHash<int, int> toolCounts;
    for (const AppDatabase::AutomationTool &tool : tools) {
        QTreeWidgetItem *parent = groupItems.value(tool.groupId, groupItems.value(0));
        auto *item = new QTreeWidgetItem(parent);
        item->setText(0, tool.name);
        item->setData(0, Qt::UserRole, tool.id);
        item->setData(0, Qt::UserRole + 1, kToolItem);
        item->setData(0, kHasStateFileRole, !tool.statePath.isEmpty());
        item->setData(0, SiblingOrderScopeRole, QStringLiteral("tools.%1").arg(tool.groupId));
        item->setToolTip(0, tool.description.isEmpty() ? QString()
            : QStringLiteral("<qt>%1</qt>").arg(tool.description.toHtmlEscaped().replace(
                QLatin1Char('\n'), QStringLiteral("<br>"))));
        item->setData(0, Qt::AccessibleDescriptionRole, tool.description);
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        updateToolIcon(item);
        toolCounts[parent->data(0, Qt::UserRole).toInt()] += 1;
    }
    for (auto it = groupItems.cbegin(); it != groupItems.cend(); ++it) {
        const int count = toolCounts.value(it.key());
        it.value()->setText(1, count > 0 ? QString::number(count) : QString());
        it.value()->setExpanded(!collapsedGroups.contains(it.key()));
    }

    QTreeWidgetItem *target = nullptr;
    if (selectType == kGroupItem) {
        target = groupItems.value(selectId);
    } else if (selectType == kToolItem) {
        for (auto it = groupItems.cbegin(); it != groupItems.cend() && target == nullptr; ++it) {
            for (int i = 0; i < it.value()->childCount(); ++i) {
                if (it.value()->child(i)->data(0, Qt::UserRole).toInt() == selectId) {
                    target = it.value()->child(i);
                    it.value()->setExpanded(true);
                    break;
                }
            }
        }
    }
    if (target != nullptr) {
        tree_->setCurrentItem(target);
    }
    handleTreeSelection();
    // An explicitly requested tool may have new commands even if it stayed selected,
    // in which case the selection handler skipped reloading its details.
    if (preferredShownBefore && selectedToolId_ == preferredToolId) {
        loadToolDetails(preferredToolId);
    }
}

void AutomationPage::handleTreeSelection()
{
    QTreeWidgetItem *item = tree_->currentItem();
    if (item == nullptr || !item->isSelected()) {
        selectedGroupId_ = 0;
        showEmptyDetails();
        return;
    }
    const int itemType = item->data(0, Qt::UserRole + 1).toInt();
    if (itemType == kGroupItem) {
        selectedGroupId_ = item->data(0, Qt::UserRole).toInt();
        showEmptyDetails(selectedGroupId_);
    } else if (itemType == kToolItem) {
        selectedGroupId_ = item->parent() ? item->parent()->data(0, Qt::UserRole).toInt() : 0;
        const int toolId = item->data(0, Qt::UserRole).toInt();
        if (toolId != selectedToolId_ || detailsStack_->currentIndex() != 1) {
            loadToolDetails(toolId);
        }
    }
}

void AutomationPage::showTreeContextMenu(const QPoint &position)
{
    QTreeWidgetItem *item = tree_->itemAt(position);
    QMenu menu(this);
    if (item == nullptr) {
        menu.addAction(QStringLiteral("新建工具组"), this, &AutomationPage::createGroup);
        menu.exec(tree_->viewport()->mapToGlobal(position));
        return;
    }

    tree_->setCurrentItem(item);
    const int itemType = item->data(0, Qt::UserRole + 1).toInt();
    const int id = item->data(0, Qt::UserRole).toInt();
    if (itemType == kGroupItem) {
        menu.addAction(QStringLiteral("重命名工具组"), this, &AutomationPage::renameGroup);
        QAction *deleteAction = menu.addAction(QStringLiteral("删除工具组"), this, &AutomationPage::deleteGroup);
        deleteAction->setEnabled(id > 0);
        menu.addSeparator();
        menu.addAction(QStringLiteral("新建工具组"), this, &AutomationPage::createGroup);
    } else {
        menu.addAction(QStringLiteral("查看工具信息"), this, [this, id] { showToolInformation(id); });
        menu.addSeparator();
        AppDatabase::AutomationTool tool;
        if (!findTool(id, &tool)) return;
        if (!tool.statePath.isEmpty()) menu.addAction(QStringLiteral("刷新状态"), this, &AutomationPage::refreshState);
        if (tool.registrationPath.isEmpty()) {
            if (!tool.builtin) menu.addAction(QStringLiteral("选择 JSON 声明…"), this, [this, id] { discoverCommands(id); });
        } else {
            menu.addAction(tool.builtin ? QStringLiteral("恢复内置默认配置…")
                : QStringLiteral("重新读取声明…"), this, &AutomationPage::reloadManifest);
        }
        if (!tool.builtin) {
            menu.addSeparator();
            menu.addAction(QStringLiteral("移除注册"), this, &AutomationPage::deleteTool);
        }
    }
    menu.exec(tree_->viewport()->mapToGlobal(position));
}

void AutomationPage::showToolInformation(int toolId)
{
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool)) return;

    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("toolInformationDialog"));
    dialog.setWindowTitle(QStringLiteral("工具信息"));
    dialog.setMinimumWidth(520);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(16);
    layout->addWidget(makeCardTitle(tool.name, &dialog));
    auto *form = new QFormLayout;
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(12);
    const auto addField = [&](const QString &name, const QString &value) {
        auto *label = new QLabel(value, &dialog);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        form->addRow(name, label);
    };
    const bool wsl = tool.targetType == QStringLiteral("wsl");
    const bool ssh = tool.targetType == QStringLiteral("ssh");
    addField(QStringLiteral("类型"), wsl ? QStringLiteral("WSL") : ssh ? QStringLiteral("SSH")
        : tool.builtin ? QStringLiteral("内置工具") : QStringLiteral("本地工具"));
    if (wsl) {
        addField(QStringLiteral("发行版"), tool.wslDistribution);
        addField(QStringLiteral("用户"), tool.wslUser);
    } else if (ssh) {
        addField(QStringLiteral("主机"), tool.sshHost);
        addField(QStringLiteral("用户"), tool.sshUser.isEmpty()
            ? QStringLiteral("SSH 配置默认用户") : tool.sshUser);
    }
    const auto displayPath = [&](const QString &path) {
        return wsl || ssh ? path : QDir::toNativeSeparators(path);
    };
    addField(QStringLiteral("接入声明"), displayPath(tool.registrationPath));
    addField(QStringLiteral("工作目录"), displayPath(tool.workingDirectory));
    addField(QStringLiteral("状态文件"), displayPath(tool.statePath));
    layout->addLayout(form);
    auto *close = new QPushButton(QStringLiteral("关闭"), &dialog);
    close->setDefault(true);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addWidget(close, 0, Qt::AlignRight);
    dialog.exec();
}

void AutomationPage::updateToolIcon(int toolId)
{
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *group = tree_->topLevelItem(i);
        for (int j = 0; j < group->childCount(); ++j) {
            QTreeWidgetItem *item = group->child(j);
            if (item->data(0, Qt::UserRole).toInt() == toolId) {
                updateToolIcon(item);
                return;
            }
        }
    }
}

void AutomationPage::updateToolIcon(QTreeWidgetItem *item)
{
    const int toolId = item->data(0, Qt::UserRole).toInt();
    QString result = QStringLiteral("none");
    QString text;
    const auto record = runRecords_.value(toolId);
    if (!item->data(0, kHasStateFileRole).toBool()) {
        if (record.running) {
            result = QStringLiteral("running");
            text = resultLabel(result);
        } else if (record.failed) {
            result = QStringLiteral("failure");
        } else if (record.indeterminate) {
            result = QStringLiteral("unknown");
            text = QStringLiteral("结果未确认");
        }
    } else if (stateErrors_.contains(toolId)) {
        // Current transport/status evidence overrides the previous run's history.
        result = QStringLiteral("failure");
        text = QStringLiteral("读取失败");
    } else if (const auto state = stateCache_.constFind(toolId); state != stateCache_.cend()) {
        result = ToolState::displayResult(state.value());
        text = resultLabel(result, jsonString(state.value(), QStringLiteral("tool_id")));
    } else if (record.indeterminate) {
        result = QStringLiteral("unknown");
        text = QStringLiteral("结果未确认");
    } else if (record.running) {
        result = QStringLiteral("running");
        text = resultLabel(result);
    } else {
        text = QStringLiteral("未读取");
    }
    const QColor color(statusAppearance(result).color);
    item->setIcon(0, statusDot(color));
    item->setText(1, text);
    item->setForeground(1, color);
}

void AutomationPage::showEmptyDetails(int groupId)
{
    selectedToolId_ = 0;
    detailsStack_->setCurrentIndex(0);
    if (groupId < 0) {
        emptyTitle_->setText(QStringLiteral("选择一个工具"));
        emptyMessage_->setText(QStringLiteral("在左侧选择工具后，这里会显示它的当前状态和可运行的命令。\n"
                                              "还没有工具时，点击左下方“接入工具”选择工具所在环境。"));
        return;
    }
    QTreeWidgetItem *item = tree_->currentItem();
    const int count = item != nullptr ? item->childCount() : 0;
    emptyTitle_->setText(item != nullptr ? item->text(0) : ungroupedName());
    emptyMessage_->setText(count > 0
                               ? QStringLiteral("该组有 %1 个工具，在左侧选择一个工具查看详情。").arg(count)
                               : QStringLiteral("该组还没有工具。选中它后点击“接入工具”，新工具会直接放入这个组。"));
}

void AutomationPage::loadToolDetails(int toolId)
{
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool)) {
        showEmptyDetails();
        return;
    }
    selectedToolId_ = tool.id;
    detailsStack_->setCurrentIndex(1);

    toolName_->setText(tool.name);
    toolName_->setToolTip(tool.description.isEmpty() ? QString()
        : QStringLiteral("<qt>%1</qt>").arg(tool.description.toHtmlEscaped().replace(
            QLatin1Char('\n'), QStringLiteral("<br>"))));
    toolName_->setAccessibleDescription(tool.description);
    toolSource_->setText(tool.targetType == QStringLiteral("wsl") ? QStringLiteral("WSL")
                                                               : QStringLiteral("SSH"));
    toolSource_->setVisible(tool.targetType == QStringLiteral("wsl") || tool.targetType == QStringLiteral("ssh"));
    deleteToolButton_->setVisible(!tool.builtin);
    reloadManifestButton_->setVisible(true);
    reloadManifestButton_->setText(tool.registrationPath.isEmpty() ? QStringLiteral("选择 JSON 声明…")
        : tool.builtin ? QStringLiteral("恢复默认…") : QStringLiteral("重新读取声明…"));
    stateSection_->setVisible(!tool.statePath.isEmpty());

    commandList_->clear();
    QString error;
    const QList<AppDatabase::ToolCommand> commands = database_->toolCommands(tool.id, &error);
    if (!error.isEmpty()) {
        showError(error);
    }
    for (const AppDatabase::ToolCommand &command : commands) {
        auto *item = new QListWidgetItem(commandList_);
        item->setData(Qt::UserRole, command.id);
        item->setData(SiblingOrderScopeRole, QStringLiteral("commands.%1").arg(tool.id));
        item->setData(Qt::AccessibleTextRole, command.name);
        item->setData(Qt::AccessibleDescriptionRole, command.description);
        item->setToolTip(CommandPresentation::toolTip(command));
        QWidget *row = makeCommandRow(command, commandList_);
        commandList_->setItemWidget(item, row);
    }
    if (commands.isEmpty()) {
        auto *item = new QListWidgetItem(QStringLiteral("尚无命令，请接入或重新读取有效 JSON 声明。"), commandList_);
        item->setFlags(Qt::NoItemFlags);
        item->setSizeHint(QSize(0, 44));
    }
    updateCommandRowMetrics();
    commandHint_->setText(commands.isEmpty() ? QString() : QStringLiteral("双击命令即可运行"));
    renderRunRecord();

    if (tool.statePath.isEmpty()) {
        stateCache_.remove(tool.id); stateErrors_.remove(tool.id); updateToolIcon(tool.id);
        return;
    } else if (stateCache_.contains(tool.id)) {
        renderState(stateCache_.value(tool.id));
    } else if (stateErrors_.contains(tool.id)) {
        renderStateMessage(QStringLiteral("读取失败"), QStringLiteral("failure"), stateErrors_.value(tool.id));
    } else {
        renderStateMessage(QStringLiteral("读取中"), QStringLiteral("loading"), QStringLiteral("正在读取当前状态…"));
    }
    refreshStateForTool(tool.id, true);
}

void AutomationPage::updateCommandRowMetrics()
{
    int listHeight = 0;
    for (int i = 0; i < commandList_->count(); ++i) {
        auto *item = commandList_->item(i);
        if (QWidget *row = commandList_->itemWidget(item)) {
            row->ensurePolished();
            item->setSizeHint(QSize(0, row->sizeHint().height()));
        }
        listHeight += commandList_->sizeHintForRow(i) + 2 * commandList_->spacing();
    }
    commandList_->setFixedHeight(listHeight + 2 * commandList_->frameWidth());
}

bool AutomationPage::canEditTool(int toolId)
{
    if (manifestReadsInFlight_.contains(toolId)) { showError(QStringLiteral("正在读取工具声明，请等待完成后再修改配置。")); return false; }
    if (runCoordinator_->hasActiveRun(toolId) || !runningProcesses_.value(toolId).isNull()) {
        showError(QStringLiteral("此工具的命令正在运行或等待最终结果，结束后才能修改配置或移除工具。"));
        return false;
    }
    return true;
}

void AutomationPage::discoverCommands(int toolId)
{
    AppDatabase::AutomationTool tool;
    if (toolId && (!findTool(toolId, &tool) || !canEditTool(toolId))) return;
    if (!toolId) {
        tool.targetType = QStringLiteral("windows-local");
        tool.groupId = qMax(0, selectedGroupId_);
    }
    QString declaredGroup;
    const auto parse = [this, &declaredGroup](const QByteArray &bytes, const QString &path,
        const AppDatabase::AutomationTool &source, AppDatabase::AutomationTool *parsedTool,
        QList<AppDatabase::ToolCommand> *commands, QString *error) {
        ParsedManifest manifest;
        if (!parseManifest(bytes, path, source.sshHost, &manifest, error,
                           source.wslDistribution, source.wslUser, source.sshUser)) return false;
        declaredGroup = manifest.group;
        manifest.tool.id = source.id;
        manifest.tool.groupId = source.groupId;
        manifest.tool.builtin = source.builtin;
        if (!source.id && !source.groupId && !manifest.group.isEmpty()) {
            for (const auto &group : database_->toolGroups()) {
                if (group.name == manifest.group) {
                    manifest.tool.groupId = group.id;
                    break;
                }
            }
        }
        *parsedTool = manifest.tool;
        *commands = manifest.commands;
        return true;
    };
    QString error;
    const auto groups = database_->toolGroups(&error, true);
    if (!error.isEmpty()) {
        showError(error);
        return;
    }
    DiscoveryDialog dialog(tool, this, parse, ManifestTarget::prepare, {}, groups);
    if (dialog.exec() != QDialog::Accepted) return;

    ParsedManifest manifest;
    manifest.tool = dialog.configuredTool();
    manifest.commands = dialog.selected();
    manifest.group = dialog.groupSelectionExplicit() ? QString() : declaredGroup;
    int targetId = toolId;
    AppDatabase::AutomationTool current = tool;
    if (targetId == 0) {
        const auto tools = database_->automationTools(0, &error);
        if (!error.isEmpty()) {
            showError(error);
            return;
        }
        const ToolIdentity incomingIdentity = ToolIdentity::fromTool(manifest.tool);
        int identityMatches = 0;
        for (const auto &candidate : tools) {
            if (!(ToolIdentity::fromTool(candidate) == incomingIdentity)) continue;
            targetId = candidate.id;
            current = candidate;
            ++identityMatches;
        }
        if (identityMatches > 1) {
            showError(QStringLiteral("同一执行目标下的工具身份无法唯一匹配，未选择任意注册行。"));
            return;
        }
    }

    if (targetId > 0 && (!findTool(targetId, &current) || !canEditTool(targetId))) return;
    if (targetId > 0 && manifest.tool.externalId != current.externalId
        && QMessageBox::question(this, QStringLiteral("工具标识已变化"),
               QStringLiteral("声明中的工具 id 从“%1”变成了“%2”。仍然用它更新当前工具吗？")
                   .arg(current.externalId, manifest.tool.externalId),
               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    // First import and repeat update both require an explicit, full preview.
    if (!confirmManifestUpdate(current, manifest)) return;

    if (targetId > 0) {
        AppDatabase::AutomationTool latest;
        if (!findTool(targetId, &latest) || latest.externalId != current.externalId
            || !latest.sameExecutionTarget(current)
            || latest.registrationPath != current.registrationPath || !canEditTool(targetId)) {
            showError(QStringLiteral("工具注册已变化，请重新选择声明。"));
            return;
        }
    }

    int savedId = 0;
    if (!ManifestParser::save(*database_, targetId, std::move(manifest), &savedId, &error)) {
        showError(error);
        return;
    }
    stateCache_.remove(savedId);
    stateErrors_.remove(savedId);
    updateCachedStateExpiry();
    loadAll(savedId);
}

bool AutomationPage::saveUserCommands(int toolId, const QList<AppDatabase::ToolCommand> &commands)
{
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool) || !canEditTool(toolId)) return false;
    tool.customized = true;
    QString error;
    if (!database_->saveAutomationTool(tool, commands, nullptr, &error)) {
        showError(error);
        return false;
    }
    return true;
}

void AutomationPage::showCommandContextMenu(const QPoint &position)
{
    auto *item = commandList_->itemAt(position);
    if (!item || item->data(Qt::UserRole).toInt() <= 0) return;
    const int toolId = selectedToolId_;
    const int id = item->data(Qt::UserRole).toInt();
    commandList_->setCurrentItem(item);
    QString readError;
    auto commands = database_->toolCommands(toolId, &readError);
    if (!readError.isEmpty()) {
        showError(readError);
        return;
    }
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool)) return;
    int index = -1;
    for (int i = 0; i < commands.size(); ++i) if (commands[i].id == id) index = i;
    if (index < 0) return;

    QMenu menu(this);
    auto *notify = menu.addAction(QStringLiteral("任务结束时提醒"));
    notify->setCheckable(true);
    notify->setChecked(!commands[index].selfPopup && commands[index].notificationEnabled);
    auto *enabled = menu.addAction(commands[index].enabled
        ? QStringLiteral("停用命令") : QStringLiteral("启用命令"));
    auto *chosen = menu.exec(commandList_->viewport()->mapToGlobal(position));
    if (chosen == notify) {
        if (commands[index].selfPopup) {
            notify->setChecked(false);
            QMessageBox::information(this, QStringLiteral("任务结束时提醒"),
                CommandPresentation::notificationPreferenceHint(commands[index]));
            return;
        }
        const CommandIdentity identity {ToolIdentity::fromTool(tool), commands[index].stableKey};
        QString error;
        if (!database_->setCommandNotificationPreference(identity, notify->isChecked(), &error))
            showError(error);
        return;
    }
    if (chosen != enabled) return;
    commands[index].enabled = !commands[index].enabled;
    if (saveUserCommands(toolId, commands)) loadToolDetails(toolId);
}

bool AutomationPage::confirmManifestUpdate(const AppDatabase::AutomationTool &current, const ParsedManifest &manifest)
{
    if (!canEditTool(current.id)) return false;
    QList<AppDatabase::ToolCommand> currentCommands;
    if (current.id > 0) {
        QString error;
        currentCommands = database_->toolCommands(current.id, &error);
        if (!error.isEmpty()) {
            showError(error);
            return false;
        }
    }
    const auto plan = CommandIdentityReconciler().plan(current, currentCommands, manifest);
    QDialog dialog(this);
    dialog.setObjectName("manifestUpdatePreview");
    dialog.setWindowTitle(current.id == 0 ? QStringLiteral("确认导入工具")
        : current.builtin ? QStringLiteral("恢复默认配置") : QStringLiteral("核对声明更新"));
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(ToolEditor::hint(current.id == 0
        ? QStringLiteral("首次导入也必须核对完整声明与身份诊断；确认后才会保存。")
        : QStringLiteral("核对当前配置与声明内容。普通重复导入保留用户分组，身份歧义会默认关闭相关提醒。")));
    auto *split = new QSplitter(&dialog);
    QString incoming = ToolConfiguration::description(plan.tool, plan.commands);
    if (!manifest.group.isEmpty()) incoming += QStringLiteral("\n声明分组：%1").arg(manifest.group);
    const QStringList contents {current.id == 0 ? QStringLiteral("尚未接入工具（首次导入）")
        : ToolConfiguration::description(current, currentCommands), incoming};
    int i = 0;
    for (const auto &title : {QStringLiteral("当前配置"), QStringLiteral("声明配置")}) {
        auto *column = new QWidget(split);
        auto *rows = new QVBoxLayout(column);
        rows->addWidget(new QLabel(title));
        auto *text = new QPlainTextEdit(contents[i++]);
        text->setReadOnly(true);
        rows->addWidget(text);
        split->addWidget(column);
    }
    layout->addWidget(split, 1);
    QStringList issueMessages;
    for (const auto &issue : plan.issues) issueMessages.append(issue.message);
    auto *issues = new QLabel(issueMessages.join(QLatin1Char('\n')), &dialog);
    issues->setObjectName(QStringLiteral("manifestIdentityIssues"));
    issues->setWordWrap(true);
    UiTheme::setRole(issues, "error");
    issues->setVisible(!issueMessages.isEmpty());
    layout->addWidget(issues);
    auto *buttons = new QDialogButtonBox(&dialog);
    auto *cancel = buttons->addButton(QStringLiteral("保留当前配置"), QDialogButtonBox::RejectRole);
    auto *apply = buttons->addButton(current.id == 0 ? QStringLiteral("确认导入")
        : QStringLiteral("替换为声明配置"), QDialogButtonBox::AcceptRole);
    cancel->setDefault(true);
    apply->setAutoDefault(false);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(940, 620);
    return dialog.exec() == QDialog::Accepted;
}

void AutomationPage::createGroup()
{
    bool accepted = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("新建工具组"), QStringLiteral("组名称："),
                                                QLineEdit::Normal, QString(), &accepted).trimmed();
    if (!accepted || name.isEmpty() || database_ == nullptr) {
        return;
    }
    if (name == ungroupedName()) {
        showError(QStringLiteral("“%1”已用作未分组工具的名称。").arg(name));
        return;
    }
    QString error;
    int groupId = 0;
    if (!database_->addToolGroup(name, &groupId, &error)) {
        showError(error);
        return;
    }
    loadAll();
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        if (tree_->topLevelItem(i)->data(0, Qt::UserRole).toInt() == groupId) {
            tree_->setCurrentItem(tree_->topLevelItem(i));
            break;
        }
    }
}

void AutomationPage::renameGroup()
{
    QTreeWidgetItem *item = tree_->currentItem();
    if (database_ == nullptr || item == nullptr || item->data(0, Qt::UserRole + 1).toInt() != kGroupItem) {
        return;
    }
    const int groupId = item->data(0, Qt::UserRole).toInt();
    bool accepted = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("重命名工具组"), QStringLiteral("组名称："),
                                                QLineEdit::Normal, item->text(0), &accepted).trimmed();
    if (!accepted || name.isEmpty() || name == item->text(0)) {
        return;
    }

    QString error;
    for (const AppDatabase::ToolGroup &group : database_->toolGroups(&error)) {
        if (group.id != groupId && group.name == name) {
            showError(QStringLiteral("已经存在名为“%1”的工具组。").arg(name));
            return;
        }
    }
    if (groupId > 0 && name == ungroupedName()) {
        showError(QStringLiteral("“%1”已用作未分组工具的名称。").arg(name));
        return;
    }

    // The ungrouped bucket is not a stored group; its display name is a local setting.
    const bool saved = groupId > 0 ? database_->renameToolGroup(groupId, name, &error)
                                   : database_->setSetting(kUngroupedNameKey, name, &error);
    if (!saved) {
        showError(error);
        return;
    }
    loadAll();
}

void AutomationPage::deleteGroup()
{
    if (selectedGroupId_ <= 0 || database_ == nullptr) {
        return;
    }
    if (QMessageBox::question(this, QStringLiteral("删除工具组"),
                              QStringLiteral("删除工具组不会删除工具，组内工具会移到“%1”。确定继续吗？")
                                  .arg(ungroupedName()),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!database_->deleteToolGroup(selectedGroupId_, &error)) {
        showError(error);
        return;
    }
    tree_->setCurrentItem(nullptr);
    loadAll();
}

bool AutomationPage::readManifest(const QString &sourcePath,
                                  QByteArray *data,
                                  QString *errorMessage) const
{
    return ManifestParser::read(sourcePath, data, errorMessage);
}

bool AutomationPage::parseManifest(const QByteArray &manifestData,
                                   const QString &sourcePath,
                                   const QString &sshHost,
                                   ParsedManifest *manifest,
                                   QString *errorMessage,
                                   const QString &wslDistribution,
                                   const QString &wslUser,
                                   const QString &sshUser) const
{
    return ManifestParser::parse(manifestData, sourcePath, sshHost, manifest, errorMessage,
                                 wslDistribution, wslUser, sshUser);
}

bool AutomationPage::applyManifestUpdate(int toolId, ParsedManifest manifest)
{
    if (!canEditTool(toolId)) return false;
    QString error;
    if (!ManifestParser::applyUpdate(*database_, toolId, std::move(manifest), &error)) {
        showError(error);
        return false;
    }
    stateCache_.remove(toolId);
    stateErrors_.remove(toolId);
    updateCachedStateExpiry();
    return true;
}

void AutomationPage::reloadManifest()
{
    AppDatabase::AutomationTool tool;
    if (!findTool(selectedToolId_, &tool) || !canEditTool(tool.id)
        || manifestReadsInFlight_.contains(tool.id)) return;
    if (tool.registrationPath.isEmpty()) {
        discoverCommands(tool.id);
        return;
    }
    manifestReadsInFlight_.insert(tool.id);
    commandHint_->setText(QStringLiteral("正在重新读取声明…"));
    commandHint_->show();
    const auto complete = [this, tool](bool ok, const QByteArray &data, const QString &error) {
        manifestReadsInFlight_.remove(tool.id);
        AppDatabase::AutomationTool current;
        if (!findTool(tool.id, &current) || !current.sameExecutionTarget(tool)
            || current.externalId != tool.externalId || current.registrationPath != tool.registrationPath) return;
        if (!ok) {
            if (selectedToolId_ == tool.id) {
                commandHint_->setText(QStringLiteral("声明读取失败，可重试。"));
                commandHint_->show();
            }
            showError(error);
            return;
        }
        finishManifestReload(tool, data);
    };
    if (tool.targetType == QStringLiteral("wsl"))
        WslProcess::capture(this, WslProcess::arguments(tool.wslDistribution, tool.wslUser,
            QStringLiteral("cat"), {QStringLiteral("--"), tool.registrationPath}), complete);
    else if (tool.targetType == QStringLiteral("ssh"))
        SshConnection::capture(this, tool.sshHost, tool.sshUser,
            QStringLiteral("cat -- %1").arg(CommandLaunch::posixQuote(tool.registrationPath)), complete);
    else
        FileAccess::request(this, QStringLiteral("read"), tool.registrationPath, complete);
}

void AutomationPage::finishManifestReload(const AppDatabase::AutomationTool &tool, const QByteArray &data)
{
    const auto restoreHint = [this, toolId = tool.id](const QString &message = QString()) {
        if (selectedToolId_ != toolId) return;
        const QString restored = message.isEmpty() && commandList_->count() > 0
            ? QStringLiteral("双击命令即可运行") : message;
        commandHint_->setText(restored);
        commandHint_->setVisible(!restored.isEmpty());
    };
    QString error;
    ParsedManifest manifest;
    if (!parseManifest(data, tool.registrationPath, tool.sshHost, &manifest, &error,
                       tool.wslDistribution, tool.wslUser, tool.sshUser)) {
        restoreHint(QStringLiteral("声明校验失败，保留原有工具信息。"));
        showError(error);
        return;
    }
    const auto unchanged = [&tool](const AppDatabase::AutomationTool &candidate) {
        return candidate.id == tool.id && candidate.externalId == tool.externalId
            && candidate.registrationPath == tool.registrationPath && candidate.sameExecutionTarget(tool);
    };
    AppDatabase::AutomationTool current;
    if (!findTool(tool.id, &current) || !unchanged(current)) return;
    if (manifest.tool.externalId != tool.externalId
        && QMessageBox::question(this, QStringLiteral("工具标识已变化"),
                                 QStringLiteral("声明中的工具 id 从“%1”变成了“%2”。仍然用它更新当前工具吗？")
                                     .arg(tool.externalId, manifest.tool.externalId),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        restoreHint();
        return;
    }
    if (!findTool(tool.id, &current) || !unchanged(current)) {
        restoreHint();
        return;
    }
    if (!confirmManifestUpdate(current, manifest)) {
        restoreHint();
        return;
    }
    if (!findTool(tool.id, &current) || !unchanged(current)) {
        restoreHint();
        showError(QStringLiteral("工具注册已变化，请重新读取声明。"));
        return;
    }
    const int commandCount = manifest.commands.size();
    if (!applyManifestUpdate(tool.id, manifest)) {
        restoreHint(QStringLiteral("声明保存失败，已保留原有工具信息，可重试。"));
        return;
    }
    const bool stillSelected = selectedToolId_ == tool.id;
    loadAll(stillSelected ? tool.id : selectedToolId_);
    if (!stillSelected) return;
    commandHint_->setText(QStringLiteral("已重新读取声明，共 %1 条命令").arg(commandCount));
    commandHint_->show();
    QTimer::singleShot(4000, this, [this] {
        if (selectedToolId_ > 0 && commandList_->count() > 0) commandHint_->hide();
    });
}

void AutomationPage::deleteTool()
{
    AppDatabase::AutomationTool tool;
    if (database_ == nullptr || !findTool(selectedToolId_, &tool) || tool.builtin) {
        return;
    }
    if (!canEditTool(tool.id)) return;
    if (QMessageBox::question(this, QStringLiteral("移除工具注册"),
                              QStringLiteral("只会移除 Orchestrate 中的注册关系，不会删除工具文件。确定继续吗？"),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        return;
    }
    const int toolId = selectedToolId_;
    QString error;
    if (!database_->deleteAutomationTool(toolId, &error)) {
        showError(error);
        return;
    }
    stateCache_.remove(toolId);
    stateErrors_.remove(toolId);
    updateCachedStateExpiry();
    runRecords_.remove(toolId);
    tree_->setCurrentItem(nullptr);
    loadAll();
}

void AutomationPage::clearStateItems()
{
    while (QLayoutItem *item = stateItemsLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    stateItemsTitle_->hide();
    stateItemsBox_->hide();
}

void AutomationPage::renderState(const QJsonObject &state)
{
    const QString result = ToolState::displayResult(state);
    const QString toolId = jsonString(state, QStringLiteral("tool_id"));
    const QString summary = jsonString(state, QStringLiteral("summary"));

    stateBadge_->setText(QStringLiteral("● %1").arg(resultLabel(result, toolId)));
    UiTheme::setRole(stateBadge_, statusAppearance(result).badgeRole);
    stateSummary_->setText(summary.isEmpty() ? QStringLiteral("状态文件没有提供摘要。") : summary);
    if (ToolState::expired(state))
        stateSummary_->setText(QStringLiteral("这份状态已超过工具声明的有效期，请刷新或检查工具。上次摘要：") + summary);

    clearStateItems();
    const QJsonArray items = state.value(QStringLiteral("items")).toArray();
    for (const QJsonValue &value : items) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject itemObject = value.toObject();
        const QString itemResult = jsonString(itemObject, QStringLiteral("result"));
        auto *row = new QFrame(stateItemsBox_);
        row->setObjectName(QStringLiteral("stateRow"));
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(12, 8, 12, 8);
        rowLayout->setSpacing(10);
        auto *name = new QLabel(jsonString(itemObject, QStringLiteral("name"), QStringLiteral("未命名")), row);
        name->setObjectName(QStringLiteral("stateRowName"));
        name->setMinimumWidth(96);
        rowLayout->addWidget(name);
        auto *itemBadge = new QLabel(resultLabel(itemResult, toolId), row);
        itemBadge->setObjectName(QStringLiteral("stateItemBadge"));
        UiTheme::setRole(itemBadge, statusAppearance(itemResult).badgeRole);
        itemBadge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        rowLayout->addWidget(itemBadge);
        auto *itemSummary = makeMuted(jsonString(itemObject, QStringLiteral("summary")), row);
        itemSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rowLayout->addWidget(itemSummary, 1);
        stateItemsLayout_->addWidget(row);
    }
    stateItemsTitle_->setVisible(stateItemsLayout_->count() > 0);
    stateItemsBox_->setVisible(stateItemsLayout_->count() > 0);
}

void AutomationPage::renderStateMessage(const QString &badge, const QString &result, const QString &message)
{
    stateBadge_->setText(QStringLiteral("● %1").arg(badge));
    UiTheme::setRole(stateBadge_, statusAppearance(result).badgeRole);
    stateSummary_->setText(message);
    clearStateItems();
}

void AutomationPage::applyStateResult(int toolId,
                                      bool success,
                                      const QJsonObject &state,
                                      const QString &error)
{
    if (success) {
        stateCache_.insert(toolId, state);
        stateErrors_.remove(toolId);
    } else {
        stateCache_.remove(toolId);
        stateErrors_.insert(toolId, error);
    }
    updateToolIcon(toolId);
    // Selection may change while a deduplicated background read is in flight.
    // Render for the current selection, not the selection when the read began.
    if (selectedToolId_ == toolId) {
        if (success) {
            renderState(state);
        } else {
            renderStateMessage(QStringLiteral("读取失败"), QStringLiteral("failure"), error);
        }
    }
    updateCachedStateExpiry();
}

void AutomationPage::startAsyncWslStateRead(const AppDatabase::AutomationTool &tool, bool updateVisibleState)
{
    if (stateReadsInFlight_.contains(tool.id)) return;
    startStateReadProcess(tool, updateVisibleState, ToolStateReader::createProcess(this, tool));
}

void AutomationPage::startAsyncSshStateRead(const AppDatabase::AutomationTool &tool, bool updateVisibleState)
{
    if (stateReadsInFlight_.contains(tool.id)) return;
    startStateReadProcess(tool, updateVisibleState, ToolStateReader::createProcess(this, tool));
}

void AutomationPage::startStateReadProcess(const AppDatabase::AutomationTool &tool,
                                            bool updateVisibleState, QProcess *process, int timeoutMs)
{
    process->setParent(this);
    if (stateReadsInFlight_.contains(tool.id)) {
        process->deleteLater();
        return;
    }
    stateReadsInFlight_.insert(tool.id);
    const QString channelName = tool.targetType == QStringLiteral("wsl") ? QStringLiteral("WSL") : QStringLiteral("SSH");
    if (updateVisibleState && selectedToolId_ == tool.id && !stateCache_.contains(tool.id))
        renderStateMessage(QStringLiteral("读取中"), QStringLiteral("loading"), QStringLiteral("正在通过 %1 读取工具状态…").arg(channelName));

    ToolStateReader::readProcess(this, tool, process,
        [this, tool, updateVisibleState](bool success, const QJsonObject &state, const QString &error) {
            finishStateRead(tool, updateVisibleState, success, state, error);
        }, timeoutMs);
}

void AutomationPage::finishStateRead(const AppDatabase::AutomationTool &tool, bool updateVisibleState,
                                      bool success, const QJsonObject &state, const QString &error)
{
    stateReadsInFlight_.remove(tool.id);
    // A removed or reconfigured registration must not receive an old request's result.
    AppDatabase::AutomationTool current;
    if (findTool(tool.id, &current) && current.externalId == tool.externalId
        && current.statePath == tool.statePath && current.sameExecutionTarget(tool)) {
        applyStateResult(tool.id, success, state, error);
        if (success) runCoordinator_->observeState(tool.id, state);
        else runCoordinator_->stateReadFailed(tool.id);
    } else {
        runCoordinator_->stateReadFailed(tool.id);
        if (current.id > 0) refreshStateForTool(current.id, updateVisibleState);
    }
}

void AutomationPage::refreshStateForTool(int toolId, bool updateVisibleState)
{
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool) || tool.statePath.isEmpty()) {
        return;
    }
    if (tool.targetType == QStringLiteral("wsl")) {
        startAsyncWslStateRead(tool, updateVisibleState);
        return;
    }
    if (!tool.sshHost.isEmpty()) {
        startAsyncSshStateRead(tool, updateVisibleState);
        return;
    }
    if (stateReadsInFlight_.contains(tool.id)) return;
    stateReadsInFlight_.insert(tool.id);
    ToolStateReader::readLocal(this, tool, [this, tool, updateVisibleState](bool success, const QJsonObject &state, const QString &error) {
        finishStateRead(tool, updateVisibleState, success, state, error);
    });
}

void AutomationPage::refreshState()
{
    if (selectedToolId_ > 0) {
        refreshStateForTool(selectedToolId_, true);
    }
}

void AutomationPage::refreshAllStates()
{
    if (database_ == nullptr) {
        return;
    }
    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    if (!error.isEmpty()) {
        return;
    }
    for (const AppDatabase::AutomationTool &tool : tools) {
        refreshStateForTool(tool.id, tool.id == selectedToolId_);
    }
}

void AutomationPage::updateCachedStateExpiry()
{
    stateExpiryTimer_->stop();
    const QDateTime now = QDateTime::currentDateTime();
    QDateTime nextExpiry;
    for (auto it = stateCache_.cbegin(); it != stateCache_.cend(); ++it) {
        const auto deadline = ToolState::timestamp(it.value().value(QStringLiteral("expires_at")).toString());
        if (!deadline.isValid()) continue;
        if (deadline <= now) {
            updateToolIcon(it.key());
            if (it.key() == selectedToolId_ && isVisible()) renderState(it.value());
        } else if (!nextExpiry.isValid() || deadline < nextExpiry) {
            nextExpiry = deadline;
        }
    }
    if (nextExpiry.isValid()) {
        const qint64 delay = qMax<qint64>(1, now.msecsTo(nextExpiry));
        stateExpiryTimer_->start(int(qMin<qint64>(delay, std::numeric_limits<int>::max())));
    }
}

void AutomationPage::renderRunRecord()
{
    // The bounded record is still captured while hidden. Lay it out on show.
    if (!isVisible()) { displayedOutputTool_ = -1; return; }
    if (!runRecords_.contains(selectedToolId_)) {
        runPanel_->hide();
        return;
    }
    const RunRecord &record = runRecords_[selectedToolId_];
    runTitle_->setText(QStringLiteral("最近运行：%1").arg(record.title)
        + (record.outputTruncated ? QStringLiteral("（仅保留最近 256 Ki 字符）") : QString()));
    runStatus_->setText(record.status);
    UiTheme::setRole(runStatus_, record.running || record.indeterminate ? "accent"
        : record.failed ? "error" : "success");
    const qint64 start = record.outputOffset;
    const qint64 end = start + record.output.size();
    auto *scroll = runOutput_->verticalScrollBar();
    const bool reset = displayedOutputTool_ != selectedToolId_ || displayedOutputEnd_ < start
        || displayedOutputEnd_ > end || displayedOutputStart_ > start;
    const bool follow = reset || scroll->value() >= scroll->maximum() - 2;
    if (reset) TextLayoutGuard::setPlainText(runOutput_, record.output);
    else if (start != displayedOutputStart_ || end != displayedOutputEnd_) {
        QTextCursor cursor(runOutput_->document());
        cursor.beginEditBlock();
        if (start > displayedOutputStart_) {
            cursor.setPosition(0);
            cursor.setPosition(int(start - displayedOutputStart_), QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        }
        cursor.movePosition(QTextCursor::End);
        const QString appended = record.output.mid(displayedOutputEnd_ - start);
        TextLayoutGuard::prepareInsertion(runOutput_, cursor, appended);
        cursor.insertText(appended);
        cursor.endEditBlock();
    }
    displayedOutputTool_ = selectedToolId_;
    displayedOutputStart_ = start;
    displayedOutputEnd_ = end;
    if (follow) scroll->setValue(scroll->maximum());
    runPanel_->show();
}

bool AutomationPage::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == tree_ && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            auto *item = tree_->currentItem();
            if (item && item->data(0, Qt::UserRole + 1).toInt() == kToolItem) {
                AppDatabase::AutomationTool tool;
                if (findTool(item->data(0, Qt::UserRole).toInt(), &tool))
                    emit toolOpenRequested(ToolIdentity::fromTool(tool));
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AutomationPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateCachedStateExpiry();
    renderRunRecord();
}

void AutomationPage::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() != QEvent::StyleChange || !tree_) return;
    // Status dots are cached pixmaps; redraw them from the existing state.
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto *group = tree_->topLevelItem(i);
        group->setForeground(1, QColor(UiTheme::Muted));
        for (int j = 0; j < group->childCount(); ++j)
            updateToolIcon(group->child(j));
    }
    QTimer::singleShot(0, this, [this] { updateCommandRowMetrics(); });
}

void AutomationPage::appendRunOutput(int toolId, const QString &text)
{
    if (text.isEmpty()) return;
    auto &record = runRecords_[toolId];
    // Keep offsets in the same normalized UTF-16 space as QTextDocument,
    // including CRLF pairs split across process reads.
    QString normalized = text;
    if (record.outputEndedWithCr && normalized.startsWith(QLatin1Char('\n'))) normalized.remove(0, 1);
    record.outputEndedWithCr = text.endsWith(QLatin1Char('\r'));
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    record.output += normalized;
    if (record.output.size() > maxRunOutputChars) {
        const auto previousSize = record.output.size();
        record.output = record.output.right(maxRunOutputChars);
        if (!record.output.isEmpty() && record.output.front().isLowSurrogate()) record.output.remove(0, 1);
        record.outputTruncated = true;
        record.outputOffset += previousSize - record.output.size();
    }
}

void AutomationPage::runCommand(QListWidgetItem *item)
{
    if (database_ == nullptr || item == nullptr || selectedToolId_ <= 0
        || !(item->flags() & Qt::ItemIsEnabled)) {
        return;
    }
    const int toolId = selectedToolId_;
    if (runCoordinator_->hasActiveRun(toolId) || !runningProcesses_.value(toolId).isNull()) {
        QMessageBox::information(this, QStringLiteral("命令正在运行"),
                                 QStringLiteral("这个工具还有命令在运行，请等它结束后再运行其他命令。"));
        return;
    }

    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool)) {
        showError(QStringLiteral("找不到当前工具注册信息。"));
        return;
    }
    const QString expectedTarget = !tool.wslDistribution.isEmpty() ? QStringLiteral("wsl")
        : tool.sshHost.isEmpty() ? QStringLiteral("windows-local") : QStringLiteral("ssh");
    if (tool.targetType != expectedTarget || (expectedTarget == QStringLiteral("wsl")
        && (!tool.sshHost.isEmpty() || !WslProcess::validDistribution(tool.wslDistribution)
            || (!tool.wslUser.isEmpty() && !WslProcess::validName(tool.wslUser))))) {
        showError(QStringLiteral("当前注册的执行目标不受支持，请修正 target_type 后重新读取声明。"));
        return;
    }
    const int commandId = item->data(Qt::UserRole).toInt();
    QString error;
    AppDatabase::ToolCommand command;
    for (const AppDatabase::ToolCommand &candidate : database_->toolCommands(toolId, &error)) {
        if (candidate.id == commandId) {
            command = candidate;
            break;
        }
    }
    if (command.id == 0) {
        showError(error.isEmpty() ? QStringLiteral("找不到这条命令，请重新读取声明。") : error);
        return;
    }
    if (!command.enabled) return;

    QHash<QString, QString> values;
    if (!command.parameters.isEmpty()) {
        // The parameter dialog doubles as the confirmation for high-risk commands.
        CommandForm form(command, [this, tool](QObject *context, CommandForm::StateCallback callback) {
            ToolStateReader::read(context, tool,
                [this, tool, callback](bool success, const QJsonObject &state, const QString &error) {
                    AppDatabase::AutomationTool current;
                    if (!findTool(tool.id, &current) || current.externalId != tool.externalId
                        || current.statePath != tool.statePath || !current.sameExecutionTarget(tool)) {
                        callback(false, {}, QStringLiteral("工具注册已变化，请关闭表单后重新打开。"));
                        return;
                    }
                    callback(success, state, error);
                });
        }, this, tool.targetType == "windows-local", [tool](QObject *context, const QJsonObject &source,
            const QHash<QString, QString> &values, CommandForm::OptionsCallback callback) {
            OptionsSource::read(context, tool, source, values, std::move(callback));
        });
        if (form.exec() != QDialog::Accepted) return;
        values = form.values();
    } else if (command.highRisk
               && QMessageBox::question(this, QStringLiteral("高风险命令"),
                                        QStringLiteral("“%1”被工具声明为高风险，确定运行吗？").arg(command.name),
                                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                      != QMessageBox::Yes) {
        return;
    }

    // Modal dialogs process events: revalidate both snapshots after every
    // confirmation, then snapshot the latest persisted reminder preference.
    AppDatabase::AutomationTool current;
    bool commandUnchanged = false;
    for (const auto &candidate : database_->toolCommands(toolId)) {
        if (candidate.id == command.id && candidate.stableKey == command.stableKey
            && candidate.declarationId == command.declarationId && candidate.name == command.name
            && candidate.description == command.description && candidate.executable == command.executable
            && candidate.arguments == command.arguments && candidate.parameters == command.parameters
            && candidate.highRisk == command.highRisk && candidate.interactive == command.interactive
            && candidate.selfPopup == command.selfPopup && candidate.background == command.background
            && candidate.backgroundTimeoutSeconds == command.backgroundTimeoutSeconds
            && candidate.enabled) {
            command = candidate;
            commandUnchanged = true;
            break;
        }
    }
    if (!findTool(toolId, &current) || !current.sameExecutionTarget(tool)
        || current.externalId != tool.externalId || current.statePath != tool.statePath
        || current.registrationPath != tool.registrationPath
        || current.workingDirectory != tool.workingDirectory || current.environment != tool.environment
        || !commandUnchanged) {
        showError(QStringLiteral("工具或命令已更新，请重新打开表单确认后运行。"));
        return;
    }
    if (runCoordinator_->hasActiveRun(toolId) || !runningProcesses_.value(toolId).isNull()) {
        showError(QStringLiteral("这个工具已有命令在运行，请等它结束后再试。"));
        return;
    }
    const QStringList arguments = CommandArguments::expand(command.arguments, values, command.parameters);
    if (command.background && command.interactive) {
        showError(QStringLiteral("后台命令不能同时使用外部终端。"));
        return;
    }
    if (current.targetType == QStringLiteral("wsl")) {
        for (const auto &argument : arguments) {
            if (argument.contains(QChar::Null)) {
                showError(QStringLiteral("WSL 参数不能包含 NUL。"));
                return;
            }
        }
    }

    RunStart start;
    start.toolDatabaseId = toolId;
    start.command = {ToolIdentity::fromTool(current), command.stableKey};
    start.toolDisplayName = current.name;
    start.commandDisplayName = command.name;
    start.kind = command.interactive ? RunKind::ExternalTerminal
        : command.background ? RunKind::Background : RunKind::Process;
    start.notificationEnabled = command.notificationEnabled && !command.selfPopup;
    start.timeout = std::chrono::milliseconds(command.backgroundTimeoutSeconds * 1000);
    const RunId runId = runCoordinator_->begin(start);
    if (!runId.isValid()) {
        QMessageBox::information(this, QStringLiteral("命令正在运行"),
                                 QStringLiteral("这个工具已有命令在运行，请等它结束后再试。"));
        return;
    }
    activeRuns_.insert(toolId, runId);
    runKinds_.insert(runId.toString(), start.kind);
    const CommandLaunch::RunIdentity association {runId.toString(), command.stableKey};
    const auto launch = CommandLaunch::build(current, command, arguments,
                                              command.background ? &association : nullptr);
    if (command.interactive) {
        RunRecord record;
        record.title = command.name;
        record.failed = !CommandLaunch::openTerminal(launch, &error);
        record.status = record.failed ? QStringLiteral("终端启动失败") : QStringLiteral("已打开终端");
        record.output = record.failed ? error
            : QStringLiteral("在终端查看输出与退出结果，按 Ctrl+C 可请求中止。关闭连接不代表远端任务已停止。");
        runRecords_.insert(toolId, record);
        displayedOutputTool_ = -1;
        renderRunRecord();
        updateToolIcon(toolId);
        runCoordinator_->terminalFinished(runId, !record.failed, error);
        return;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    CommandLaunch::configure(process, launch);
    QStringList displayed {command.executable};
    for (const auto &argument : arguments) displayed << displayArgument(argument);
    const QString commandLine = displayed.join(QLatin1Char(' '));

    RunRecord record;
    record.title = command.name;
    record.running = true;
    record.status = command.background ? QStringLiteral("后台启动器运行中…") : QStringLiteral("运行中…");
    runRecords_.insert(toolId, record);
    updateToolIcon(toolId);
    displayedOutputTool_ = -1;
    appendRunOutput(toolId, QStringLiteral("$ %1\n").arg(commandLine));
    runningProcesses_.insert(toolId, process);
    renderRunRecord();

    const auto decoder = std::make_shared<QStringDecoder>(QStringDecoder::Utf8);
    const auto callbackDone = std::make_shared<bool>(false);
    auto *outputTimer = new QTimer(process);
    outputTimer->setSingleShot(true);
    outputTimer->setInterval(100);
    connect(outputTimer, &QTimer::timeout, this, [this, toolId, runId] {
        if (activeRuns_.value(toolId) == runId && selectedToolId_ == toolId) renderRunRecord();
    });
    const auto drain = [this, process, toolId, runId, decoder, callbackDone] {
        if (*callbackDone || activeRuns_.value(toolId) != runId) return;
        while (process->bytesAvailable() > 0) {
            appendRunOutput(toolId, (*decoder)(process->read(64 * 1024)));
        }
    };
    connect(process, &QProcess::readyRead, this, [drain, outputTimer, callbackDone] {
        if (*callbackDone) return;
        drain();
        if (!outputTimer->isActive()) outputTimer->start();
    });
    connect(process, &QProcess::errorOccurred, this,
            [this, process, toolId, runId, outputTimer, callbackDone](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || *callbackDone
            || activeRuns_.value(toolId) != runId) {
            return;
        }
        *callbackDone = true;
        RunRecord &failed = runRecords_[toolId];
        failed.running = false;
        failed.failed = true;
        failed.status = QStringLiteral("启动失败");
        appendRunOutput(toolId, process->errorString());
        outputTimer->stop();
        runningProcesses_.remove(toolId);
        updateToolIcon(toolId);
        if (selectedToolId_ == toolId) renderRunRecord();
        runCoordinator_->processFinished(runId, false, false, -1);
        process->deleteLater();
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, process, toolId, runId, command, decoder, drain,
                   outputTimer, callbackDone](int exitCode, QProcess::ExitStatus status) {
        if (*callbackDone || activeRuns_.value(toolId) != runId) {
            process->deleteLater();
            return;
        }
        drain();
        QChar tail[8];
        const auto final = decoder->finalize(tail, 8);
        appendRunOutput(toolId, QString(tail, final.next - tail));
        *callbackDone = true;
        outputTimer->stop();
        RunRecord &finished = runRecords_[toolId];
        const bool awaitingState = command.background
            && status == QProcess::NormalExit && exitCode == 0;
        finished.running = awaitingState;
        finished.failed = !awaitingState && (status != QProcess::NormalExit || exitCode != 0);
        finished.indeterminate = false;
        finished.status = awaitingState ? QStringLiteral("启动器已完成，等待本次任务结果…")
            : finished.failed ? QStringLiteral("失败（退出码 %1）").arg(exitCode)
            : QStringLiteral("已完成 · %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
        runningProcesses_.remove(toolId);
        updateToolIcon(toolId);
        if (selectedToolId_ == toolId) renderRunRecord();
        runCoordinator_->processFinished(runId, true, status == QProcess::NormalExit, exitCode);
        if (!awaitingState) refreshStateForTool(toolId, true);
        process->deleteLater();
    });
    process->start();
    process->closeWriteChannel();
}

void AutomationPage::showError(const QString &message)
{
    QMessageBox::critical(this, QStringLiteral("自动化工具操作失败"), message);
}
