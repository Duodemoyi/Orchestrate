#include "automationpage.h"
#include "automation/commandform.h"
#include "automation/commandidentityreconciler.h"
#include "automation/commandpresentation.h"
#include "automation/discoverydialog.h"
#include "automation/toolconfiguration.h"
#include "automation/tooleditor.h"
#include "automation/toollibrary.h"
#include "ui/theme.h"
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

bool AutomationPage::canEditTool(int toolId)
{
    if (manifestReadsInFlight_.contains(toolId)) { showError(QStringLiteral("正在读取工具声明，请等待完成后再修改配置。")); return false; }
    if (service_->busy(toolId)) {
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
        manifest.tool.builtin = false;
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
    const auto loadNormalizedGroups = [this](QString *err) {
        auto list = database_->toolGroups(err, true);
        for (auto &g : list) {
            if (g.id == 0) g.name = ungroupedName();
        }
        return list;
    };
    const auto groups = loadNormalizedGroups(&error);
    if (!error.isEmpty()) {
        showError(error);
        return;
    }
    ToolLibraryWidget::Callbacks libraryCallbacks;
    if (toolId == 0 && toolLibrary_) {
        auto findLibRow = [this](const QString &externalId) -> std::optional<AppDatabase::AutomationTool> {
            QString readErr;
            for (const auto &c : database_->automationTools(0, &readErr)) {
                if (c.externalId == externalId && isLibraryToolRegistration(c)) return c;
            }
            return std::nullopt;
        };
        libraryCallbacks.isRegistered = [findLibRow](const QString &id) { return findLibRow(id).has_value(); };
        libraryCallbacks.isToolBusy = [this, findLibRow](const QString &id) {
            const auto row = findLibRow(id);
            return row && (manifestReadsInFlight_.contains(row->id) || service_->busy(row->id));
        };
        libraryCallbacks.registeredDisplayName = [findLibRow](const QString &id) {
            const auto row = findLibRow(id);
            return row ? row->name : QString();
        };
        libraryCallbacks.listGroups = [loadNormalizedGroups] { QString err; return loadNormalizedGroups(&err); };
        libraryCallbacks.installPrepared = [this](const PreparedToolPackage &p, int g, QString *e) { return installLibraryPackage(p, g, e); };
        libraryCallbacks.registerInstalled = [this](const InstalledLibraryTool &i, int g, QString *e) { return registerLocalLibraryTool(i, g, e); };
        libraryCallbacks.uninstallTool = [this](const QString &id, const QString &n, bool s, QString *e) { return uninstallLibraryTool(id, n, s, e); };
    }
    DiscoveryDialog dialog(tool, this, parse, ManifestTarget::prepare, {}, groups,
                           toolId == 0 ? toolLibrary_ : nullptr, std::move(libraryCallbacks));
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
    service_->invalidate(savedId);
    loadAll(savedId);
}

bool AutomationPage::commitLibraryManifest(
    ParsedManifest manifest, int targetGroupId,
    const std::function<bool(int targetId, const ParsedManifest &manifest, int *savedId, QString *error)> &commit,
    QString *error)
{
    if (error) error->clear();
    if (!database_) { if (error) *error = QStringLiteral("数据库未连接。"); return false; }
    manifest.tool.builtin = false;
    manifest.tool.id = 0;

    const ToolIdentity identity = ToolIdentity::fromTool(manifest.tool);
    auto matchIdentity = [&](AppDatabase::AutomationTool *matched, int *count, QString *err) {
        *matched = {};
        *count = 0;
        const auto tools = database_->automationTools(0, err);
        if (err && !err->isEmpty()) return false;
        for (const auto &c : tools) {
            if (ToolIdentity::fromTool(c) == identity) { *matched = c; ++(*count); }
        }
        return true;
    };

    QString readErr;
    AppDatabase::AutomationTool current;
    int matches = 0;
    if (!matchIdentity(&current, &matches, &readErr)) { if (error) *error = readErr; return false; }
    if (matches > 1) { if (error) *error = QStringLiteral("本地存在多个同标识工具注册，无法自动匹配。"); return false; }
    const int targetId = current.id;
    if (targetId > 0) {
        if (manifestReadsInFlight_.contains(targetId) || service_->busy(targetId)) {
            if (error) *error = QStringLiteral("此工具正在运行或读取声明，请结束后再操作。");
            return false;
        }
    } else {
        manifest.tool.groupId = qMax(0, targetGroupId);
        if (targetGroupId >= 0) manifest.group.clear();
    }

    if (!confirmManifestUpdate(current, manifest)) return false;

    AppDatabase::AutomationTool latest;
    int latestMatches = 0;
    if (!matchIdentity(&latest, &latestMatches, &readErr)) { if (error) *error = readErr; return false; }
    if (latestMatches > 1 || latest.id != targetId
        || (targetId > 0 && (manifestReadsInFlight_.contains(targetId) || service_->busy(targetId)))) {
        if (error) *error = QStringLiteral("工具状态或注册已变化，已取消本次操作。");
        return false;
    }

    int savedId = 0;
    if (!commit(targetId, manifest, &savedId, error)) return false;
    service_->invalidate(savedId);
    loadAll(savedId);
    service_->refreshStateForTool(savedId);
    return true;
}

bool AutomationPage::installLibraryPackage(const PreparedToolPackage &prepared,
                                           int targetGroupId, QString *error)
{
    if (!toolLibrary_) { if (error) *error = QStringLiteral("工具库未初始化。"); return false; }
    return commitLibraryManifest(prepared.manifest, targetGroupId,
        [this, &prepared](int targetId, const ParsedManifest &manifest, int *savedId, QString *err) {
            return toolLibrary_->commitPrepared(prepared, err, [&](QString *saveErr) {
                return ManifestParser::save(*database_, targetId, manifest, savedId, saveErr);
            });
        }, error);
}

bool AutomationPage::registerLocalLibraryTool(const InstalledLibraryTool &installed,
                                              int targetGroupId, QString *error)
{
    QByteArray data;
    ParsedManifest manifest;
    if (!readManifest(installed.manifestAbsolutePath, &data, error)
        || !parseManifest(data, installed.manifestAbsolutePath, {}, &manifest, error)) return false;
    if (manifest.tool.externalId != installed.id || manifest.tool.targetType != QLatin1String("windows-local")) {
        if (error) *error = QStringLiteral("本地工具声明与工具包标识不一致。");
        return false;
    }
    return commitLibraryManifest(std::move(manifest), targetGroupId,
        [this](int targetId, const ParsedManifest &m, int *savedId, QString *err) {
            return ManifestParser::save(*database_, targetId, m, savedId, err);
        }, error);
}

bool AutomationPage::uninstallLibraryTool(const QString &id, const QString &displayName,
                                          bool hasState, QString *error)
{
    if (error) error->clear();
    if (!toolLibrary_ || !database_) {
        if (error) *error = QStringLiteral("工具库未初始化。");
        return false;
    }

    const auto findLibraryRegistration = [&](AppDatabase::AutomationTool *out, int *matchCount, QString *err) -> bool {
        *out = {};
        *matchCount = 0;
        const auto tools = database_->automationTools(0, err);
        if (err && !err->isEmpty()) return false;
        for (const auto &candidate : tools) {
            if (candidate.externalId == id && isLibraryToolRegistration(candidate)) {
                *out = candidate;
                ++(*matchCount);
            }
        }
        return true;
    };

    QString readError;
    AppDatabase::AutomationTool registered;
    int matchCount = 0;
    if (!findLibraryRegistration(&registered, &matchCount, &readError)) {
        if (error) *error = readError;
        return false;
    }
    if (matchCount > 1) {
        if (error) *error = QStringLiteral("存在多个指向同一工具库目录的注册记录，请先手动整理后再卸载。");
        return false;
    }
    if (registered.id > 0 && (manifestReadsInFlight_.contains(registered.id) || service_->busy(registered.id))) {
        if (error) *error = QStringLiteral("此工具的命令正在运行或等待最终结果，请结束后再卸载。");
        return false;
    }

    QMessageBox prompt(QMessageBox::Question, QStringLiteral("卸载工具"),
                       QStringLiteral("确定卸载「%1」吗？\n将移除工作台中的注册信息，并删除程序目录中的工具文件。").arg(displayName),
                       QMessageBox::Yes | QMessageBox::Cancel, this);
    prompt.setObjectName(QStringLiteral("toolUninstallConfirmation"));
    prompt.setTextFormat(Qt::PlainText);
    auto *confirm = prompt.button(QMessageBox::Yes);
    confirm->setText(QStringLiteral("卸载"));
    confirm->setObjectName(QStringLiteral("toolUninstallConfirm"));
    UiTheme::setRole(confirm, "danger");
    auto *cancel = prompt.button(QMessageBox::Cancel);
    cancel->setText(QStringLiteral("取消"));
    prompt.setDefaultButton(QMessageBox::Cancel);
    prompt.setEscapeButton(QMessageBox::Cancel);

    QCheckBox *removeStateCheck = nullptr;
    if (hasState) {
        removeStateCheck = new QCheckBox(QStringLiteral("同时删除该工具保存的状态数据（state）"), &prompt);
        removeStateCheck->setObjectName(QStringLiteral("toolUninstallRemoveState"));
        removeStateCheck->setChecked(false);
        prompt.setCheckBox(removeStateCheck);
    }
    if (prompt.exec() != QMessageBox::Yes) return false;
    const bool removeState = removeStateCheck && removeStateCheck->isChecked();

    AppDatabase::AutomationTool latestRegistered;
    int latestMatchCount = 0;
    if (!findLibraryRegistration(&latestRegistered, &latestMatchCount, &readError)) {
        if (error) *error = readError;
        return false;
    }
    if (latestMatchCount > 1 || latestRegistered.id != registered.id
        || (registered.id > 0 && (manifestReadsInFlight_.contains(registered.id) || service_->busy(registered.id)))) {
        if (error) *error = QStringLiteral("工具状态或注册已变化，已取消卸载。");
        return false;
    }

    const bool removed = toolLibrary_->removeTool(id, removeState, error, [&](QString *regErr) {
        if (registered.id <= 0) return true;
        if (!database_->deleteAutomationTool(registered.id, regErr)) return false;
        service_->invalidate(registered.id, true);
        return true;
    });
    if (!removed) return false;

    if (selectedToolId_ == registered.id) tree_->setCurrentItem(nullptr);
    loadAll();
    return true;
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
        : QStringLiteral("核对声明更新"));
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(ToolEditor::hint(current.id == 0
        ? QStringLiteral("首次导入也必须核对完整声明与身份诊断；确认后才会保存。")
        : QStringLiteral("核对当前配置与声明内容。普通重复导入保留用户分组，身份歧义会默认关闭相关提醒。")));
    auto *split = new QSplitter(&dialog);
    const QString currentGroupLabel = current.id > 0 ? groupLabelForId(current.groupId) : QString();
    const QString incomingGroupLabel = plan.tool.groupId > 0
        ? groupLabelForId(plan.tool.groupId)
        : (!manifest.group.isEmpty() ? QStringLiteral("%1（自动匹配或新建）").arg(manifest.group) : ungroupedName());
    QString incoming = ToolConfiguration::description(plan.tool, plan.commands, incomingGroupLabel);
    if (!manifest.group.isEmpty()) incoming += QStringLiteral("\n声明分组：%1").arg(manifest.group);
    const QStringList contents {current.id == 0 ? QStringLiteral("尚未接入工具（首次导入）")
        : ToolConfiguration::description(current, currentCommands, currentGroupLabel), incoming};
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
    auto *cancel = buttons->addButton(current.id == 0 ? QStringLiteral("取消导入")
        : QStringLiteral("保留当前配置"), QDialogButtonBox::RejectRole);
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
    service_->invalidate(toolId);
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
    service_->readRegistration(tool, complete);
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
    if (database_ == nullptr || !findTool(selectedToolId_, &tool)) {
        return;
    }
    if (!canEditTool(tool.id)) return;
    QString message = QStringLiteral("只会移除 Orchestrate 中的注册关系，不会删除工具文件。确定继续吗？");
    if (isLibraryToolRegistration(tool)) {
        message = QStringLiteral("只会移除 Orchestrate 中的注册关系，程序目录中的工具文件会保留。\n如需彻底删除文件，请在左侧右键选择「卸载工具…」，或在「接入工具 → 工具库」中卸载。确定继续吗？");
    }
    if (QMessageBox::question(this, QStringLiteral("移除工具注册"), message,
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
    service_->invalidate(toolId, true);
    tree_->setCurrentItem(nullptr);
    loadAll();
}

void AutomationPage::runCommand(QListWidgetItem *item)
{
    if (database_ == nullptr || item == nullptr || selectedToolId_ <= 0
        || !(item->flags() & Qt::ItemIsEnabled)) {
        return;
    }
    const int toolId = selectedToolId_;
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool)) {
        showError(QStringLiteral("找不到当前工具注册信息。"));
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
    if (!command.enabled || !service_->validateTarget(tool)) return;
    if (!service_->canRun(toolId, command)) {
        QMessageBox::information(this, QStringLiteral("命令正在运行"), command.control
            ? QStringLiteral("启动器或其他命令尚未退出，请稍后再试。")
            : QStringLiteral("这个工具还有命令在运行，请等它结束后再运行其他命令。"));
        return;
    }
    const auto targetRun = service_->activeRun(toolId);

    QHash<QString, QString> values;
    if (!command.parameters.isEmpty()) {
        // The parameter dialog doubles as the confirmation for high-risk commands.
        CommandForm form(command, [this, tool](QObject *context, CommandForm::StateCallback callback) {
            service_->readFormState(context, tool, std::move(callback));
        }, this, tool.targetType == "windows-local", [tool](QObject *context, const QJsonObject &source,
            const QHash<QString, QString> &values, CommandForm::OptionsCallback callback) {
            AutomationService::readOptions(context, tool, source, values, std::move(callback));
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

    if (command.control && service_->activeRun(toolId) != targetRun) {
        showError(QStringLiteral("当前任务已变化，请重新确认要控制的任务。"));
        return;
    }
    service_->run(tool, command, values);
}
