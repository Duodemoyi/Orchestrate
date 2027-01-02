#include "ui/theme.h"
#include "widgets/workspacesplitter.h"
#include "automationpage.h"
#include "automation/commandpresentation.h"
#include "automation/githubdeviceauth.h"
#include "automation/toollibrary.h"
#include "automation/toolstate.h"
#include "data/toolidentity.h"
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
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QTextCursor>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include "widgets/siblingorderview.h"
#include <QVBoxLayout>

#include <memory>

namespace {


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

QString resultLabel(const QString &result)
{
    if (result == QStringLiteral("success")) return QStringLiteral("成功");
    if (result == QStringLiteral("already")) {
        return QStringLiteral("已处理");
    }
    if (result == QStringLiteral("failure")) return QStringLiteral("失败");
    if (result == QStringLiteral("cancelled")) return QStringLiteral("已取消");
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
    if (result == QStringLiteral("none") || result == QStringLiteral("disabled") || result == QStringLiteral("skipped")
        || result == QStringLiteral("cancelled"))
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

AutomationPage::AutomationPage(AppDatabase *database, QWidget *parent, AutomationService *service,
                               int restoredTool, ToolLibrary *toolLibrary)
    : QWidget(parent)
    , database_(database)
{
    service_ = service ? service : new AutomationService(database, this);
    if (toolLibrary) {
        toolLibrary_ = toolLibrary;
    } else {
        auto *auth = new GitHubDeviceAuth(ToolLibrary::defaultRepository(), this);
        toolLibrary_ = new ToolLibrary(
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tools")),
            auth, this);
    }
    connect(service_, &AutomationService::desktopNotificationRequested, this, &AutomationPage::desktopNotificationRequested);
    connect(service_, &AutomationService::errorOccurred, this, &AutomationPage::showError);
    connect(service_, &AutomationService::stateLoading, this, [this](int id, const QString &channel) {
        if (id == selectedToolId_)
            renderStateMessage(QStringLiteral("读取中"), QStringLiteral("loading"), QStringLiteral("正在通过 %1 读取工具状态…").arg(channel));
    });
    connect(service_, &AutomationService::stateChanged, this, [this](int id) {
        updateToolIcon(id);
        if (id != selectedToolId_) return;
        if (service_->states().contains(id)) renderState(service_->states().value(id));
        else renderStateMessage(QStringLiteral("读取失败"), QStringLiteral("failure"), service_->errors().value(id));
    });
    connect(service_, &AutomationService::runChanged, this, [this](int id, bool reset) {
        updateToolIcon(id);
        if (id != selectedToolId_) return;
        if (reset) displayedOutputTool_ = -1;
        renderRunRecord();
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
    importButton->setToolTip(QStringLiteral("从工具库下载工具，或通过本地、WSL、SSH 的 JSON 声明接入。"));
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
    missingDeclarationBanner_ = new QLabel(headerCard);
    missingDeclarationBanner_->setObjectName(QStringLiteral("missingDeclarationBanner"));
    missingDeclarationBanner_->setTextFormat(Qt::PlainText);
    missingDeclarationBanner_->setWordWrap(true);
    missingDeclarationBanner_->hide();
    headerLayout->addWidget(missingDeclarationBanner_);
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

    // A resident service has already relocated portable tools and started state reads.
    if (!service) service_->relocatePortableTools();
    restoringTool_ = restoredTool > 0;
    loadAll(restoredTool);
    restoringTool_ = false;
    if (!service) refreshAllStates();
}

QString AutomationPage::ungroupedName() const
{
    const QString name = database_ != nullptr ? database_->setting(kUngroupedNameKey).trimmed() : QString();
    return name.isEmpty() ? QStringLiteral("未分组") : name;
}

QString AutomationPage::groupLabelForId(int groupId) const
{
    if (groupId <= 0) return ungroupedName();
    if (!database_) return QString::number(groupId);
    for (const auto &group : database_->toolGroups()) {
        if (group.id == groupId) return group.name;
    }
    return QString::number(groupId);
}

bool AutomationPage::isLibraryToolRegistration(const AppDatabase::AutomationTool &tool,
                                               InstalledLibraryTool *installed) const
{
    if (!toolLibrary_ || tool.targetType != QStringLiteral("windows-local")
        || tool.externalId.isEmpty() || tool.registrationPath.isEmpty()) {
        return false;
    }
    const auto found = toolLibrary_->installedTool(tool.externalId);
    if (!found) return false;
    if (QDir::cleanPath(found->manifestAbsolutePath).compare(
            QDir::cleanPath(tool.registrationPath), Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (installed) *installed = *found;
    return true;
}

bool AutomationPage::hasRunningCommands() const
{
    return service_->hasRunningCommands();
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
    return service_->findTool(toolId, tool);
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
            menu.addAction(QStringLiteral("选择 JSON 声明…"), this, [this, id] { discoverCommands(id); });
        } else {
            menu.addAction(QStringLiteral("重新读取声明…"), this, &AutomationPage::reloadManifest);
        }
        menu.addSeparator();
        menu.addAction(QStringLiteral("移除注册"), this, &AutomationPage::deleteTool);
        InstalledLibraryTool installed;
        if (isLibraryToolRegistration(tool, &installed)) {
            const QString toolExtId = installed.id;
            const QString toolTitle = tool.name;
            const bool hasState = installed.hasStateDirectory;
            menu.addAction(QStringLiteral("卸载工具…"), this, [this, toolExtId, toolTitle, hasState] {
                QString err;
                if (!uninstallLibraryTool(toolExtId, toolTitle, hasState, &err) && !err.isEmpty()) {
                    showError(err);
                }
            });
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
    QString typeLabel = wsl ? QStringLiteral("WSL") : ssh ? QStringLiteral("SSH") : QStringLiteral("本地工具");
    InstalledLibraryTool installed;
    if (!wsl && !ssh && isLibraryToolRegistration(tool, &installed)) {
        typeLabel = QStringLiteral("本地工具（工具库 v%1）").arg(installed.version);
    }
    addField(QStringLiteral("类型"), typeLabel);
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
    const auto record = service_->records().value(toolId);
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
    } else if (service_->errors().contains(toolId)) {
        // Current transport/status evidence overrides the previous run's history.
        result = QStringLiteral("failure");
        text = QStringLiteral("读取失败");
    } else if (const auto state = service_->states().constFind(toolId); state != service_->states().cend()) {
        result = ToolState::displayResult(state.value());
        text = resultLabel(result);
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
    int totalTools = 0;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        totalTools += tree_->topLevelItem(i)->childCount();
    }
    if (groupId < 0) {
        if (totalTools == 0) {
            emptyTitle_->setText(QStringLiteral("还没有接入工具"));
            emptyMessage_->setText(QStringLiteral("点击左下方“接入工具”，可从私有工具库浏览下载，或通过 JSON 声明手动接入本地、WSL 与 SSH 工具。"));
        } else {
            emptyTitle_->setText(QStringLiteral("选择一个工具"));
            emptyMessage_->setText(QStringLiteral("在左侧选择工具后，这里会显示它的当前状态和可运行的命令。\n"
                                                  "需要更多工具时，点击左下方“接入工具”从工具库下载或手动接入。"));
        }
        return;
    }
    QTreeWidgetItem *item = tree_->currentItem();
    const int count = item != nullptr ? item->childCount() : 0;
    emptyTitle_->setText(item != nullptr ? item->text(0) : ungroupedName());
    emptyMessage_->setText(count > 0
                               ? QStringLiteral("该组有 %1 个工具，在左侧选择一个工具查看详情。").arg(count)
                               : QStringLiteral("该组还没有工具。选中它后点击左下方“接入工具”，新工具会直接放入这个组。"));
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
    InstalledLibraryTool installed;
    if (tool.targetType == QStringLiteral("wsl")) {
        toolSource_->setText(QStringLiteral("WSL"));
        toolSource_->setVisible(true);
    } else if (tool.targetType == QStringLiteral("ssh")) {
        toolSource_->setText(QStringLiteral("SSH"));
        toolSource_->setVisible(true);
    } else if (isLibraryToolRegistration(tool, &installed)) {
        toolSource_->setText(QStringLiteral("工具库 v%1").arg(installed.version));
        toolSource_->setVisible(true);
    } else {
        toolSource_->hide();
    }
    const bool missingLocalDeclaration = tool.targetType == QStringLiteral("windows-local")
        && !tool.registrationPath.isEmpty() && !QFileInfo::exists(tool.registrationPath);
    if (missingLocalDeclaration) {
        missingDeclarationBanner_->setText(
            QStringLiteral("未找到该工具的声明文件（可能已在升级时移除或被移动）。如需继续使用可前往「接入工具 → 工具库」重新下载，或点击「移除注册」清理记录。"));
    }
    missingDeclarationBanner_->setVisible(missingLocalDeclaration);
    deleteToolButton_->setVisible(true);
    reloadManifestButton_->setVisible(true);
    reloadManifestButton_->setText(tool.registrationPath.isEmpty() ? QStringLiteral("选择 JSON 声明…")
        : QStringLiteral("重新读取声明…"));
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
        service_->invalidate(tool.id); updateToolIcon(tool.id);
        return;
    } else if (service_->states().contains(tool.id)) {
        renderState(service_->states().value(tool.id));
    } else if (service_->errors().contains(tool.id)) {
        renderStateMessage(QStringLiteral("读取失败"), QStringLiteral("failure"), service_->errors().value(tool.id));
    } else {
        renderStateMessage(QStringLiteral("读取中"), QStringLiteral("loading"), QStringLiteral("正在读取当前状态…"));
    }
    if (!restoringTool_) service_->refreshStateForTool(tool.id);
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
    const QString summary = jsonString(state, QStringLiteral("summary"));

    stateBadge_->setText(QStringLiteral("● %1").arg(resultLabel(result)));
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
        auto *itemBadge = new QLabel(resultLabel(itemResult), row);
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

void AutomationPage::refreshState()
{
    if (selectedToolId_ > 0) {
        service_->refreshStateForTool(selectedToolId_);
    }
}

void AutomationPage::refreshAllStates()
{
    service_->refreshAllStates();
}

void AutomationPage::renderRunRecord()
{
    // The bounded record is still captured while hidden. Lay it out on show.
    if (!isVisible()) { displayedOutputTool_ = -1; return; }
    const auto it = service_->records().constFind(selectedToolId_);
    if (it == service_->records().cend()) {
        runPanel_->hide();
        return;
    }
    const auto &record = it.value();
    runTitle_->setText(QStringLiteral("最近运行：%1").arg(record.title)
        + (record.outputTruncated ? QStringLiteral("（仅保留最近 256 Ki 字符）") : QString()));
    runStatus_->setText(record.status);
    UiTheme::setRole(runStatus_, record.running || record.indeterminate ? "accent"
        : record.outcome == RunOutcomeKind::Cancelled ? "muted"
        : record.outcome == RunOutcomeKind::PartialSuccess ? "warning"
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
    service_->updateCachedStateExpiry();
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

void AutomationPage::showError(const QString &message)
{
    QMessageBox::critical(this, QStringLiteral("自动化工具操作失败"), message);
}
