#include "mainwindow.h"
#include "platform/fileaccess.h"
#include "pages/automationpage.h"
#include "automation/commandform.h"
#include "automation/toolconfiguration.h"
#include "data/toolidentity.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTabBar>
#include <QTest>
#include <QTextStream>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <functional>
#include <memory>
#include <stdexcept>

namespace {
void require(bool condition, const QString &message)
{
    if (!condition) throw std::runtime_error(message.toStdString());
}

QString fixturePath(const QString &relative)
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(relative);
}

const QString databaseRelative = QStringLiteral("data/orchestrate.sqlite3");

void removeFixtureFile(const QString &relative)
{
    const QString path = fixturePath(relative);
    require(!QFileInfo::exists(path) || QFile::remove(path), QStringLiteral("Cannot remove fixture: ") + path);
}

void writeJson(const QString &path, const QJsonObject &object)
{
    require(QDir().mkpath(QFileInfo(path).absolutePath()), QStringLiteral("Cannot create fixture directory: ") + path);
    QFile output(path);
    require(output.open(QIODevice::WriteOnly), QStringLiteral("Cannot write JSON fixture: ") + path);
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    require(output.write(bytes) == bytes.size(), QStringLiteral("Incomplete JSON fixture: ") + path);
}

QPushButton *button(QWidget &root, const QString &text)
{
    for (auto *candidate : root.findChildren<QPushButton *>()) {
        if (candidate->text() == text) return candidate;
    }
    throw std::runtime_error((QStringLiteral("Missing button: ") + text).toStdString());
}

bool visibleLabel(QWidget &root, const QString &text)
{
    for (auto *label : root.findChildren<QLabel *>()) {
        if (label->isVisible() && label->text().contains(text)) return true;
    }
    return false;
}

QTreeWidgetItem *selectTool(MainWindow &window, int id)
{
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("toolTree"));
    require(tree != nullptr, QStringLiteral("Missing tool tree"));
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *group = tree->topLevelItem(i);
        for (int j = 0; j < group->childCount(); ++j) {
            auto *item = group->child(j);
            if (item->data(0, Qt::UserRole).toInt() != id) continue;
            group->setExpanded(true);
            tree->scrollToItem(item);
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                              tree->visualItemRect(item).center());
            require(tree->currentItem() == item, QStringLiteral("Tool row selection failed"));
            return item;
        }
    }
    throw std::runtime_error("Missing tool row");
}

std::unique_ptr<MainWindow> openWindow()
{
    auto window = std::make_unique<MainWindow>();
    window->show();
    button(*window, QStringLiteral("工具"))->click();
    QTest::qWait(30);
    require(window->findChild<AutomationPage *>()->isVisible(), QStringLiteral("Navigation failed"));
    return window;
}

void checkReminder(AppDatabase &database, const AppDatabase::AutomationTool &tool,
                   const QString &stableKey, bool expected)
{
    bool enabled = !expected;
    QString error;
    require(database.commandNotificationPreference({ToolIdentity::fromTool(tool), stableKey}, &enabled, &error), error);
    require(enabled == expected, QStringLiteral("Command reminder was not preserved"));
}

void withDialogs(const QString &file, const QString &question, const std::function<void()> &action,
                 const QString &previewTitle = {}, bool cancelDiscovery = false,
                 const QString &discoveryFailure = {})
{
    QTimer timer;
    bool fileSelected = false;
    bool discoverySeen = false;
    bool discoverySubmitted = false;
    bool discoveryConfirmed = false;
    bool cancelSeen = false;
    bool failureSeen = false;
    bool questionAnswered = false;
    int previewCount = 0;
    int discoveryAttempts = 0;
    QString usedDiscoveryPath;
    QString unexpected;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (modal && modal->objectName() == "toolDiscoveryDialog") {
            auto *dialog = qobject_cast<QDialog *>(modal);
            if (!discoverySeen) {
                discoverySeen = true;
                if (auto *tabs = modal->findChild<QTabBar *>(QStringLiteral("discoveryModeTabs"))) {
                    tabs->setCurrentIndex(1);
                }
            }
            if (++discoveryAttempts > 150) {
                unexpected = QStringLiteral("Explicit declaration dialog did not finish in bounded time");
                dialog->reject();
                return;
            }
            auto *path = modal->findChild<QLineEdit *>("directoryPath");
            if (path == nullptr) {
                unexpected = QStringLiteral("Explicit declaration path input is missing");
                dialog->reject();
                return;
            }
            if (cancelDiscovery) {
                if (!file.isEmpty()) path->setText(file);
                usedDiscoveryPath = path->text();
                fileSelected = true;
                cancelSeen = true;
                dialog->reject();
                return;
            }
            if (!discoverySubmitted) {
                path->setText(file);
                usedDiscoveryPath = path->text();
                fileSelected = true;
                discoverySubmitted = true;
                auto *save = modal->findChild<QPushButton *>("saveConfiguration");
                if (save == nullptr) {
                    unexpected = QStringLiteral("Declaration save action is missing");
                    dialog->reject();
                    return;
                }
                save->click();
                return;
            }
            if (!discoveryFailure.isEmpty()) {
                for (auto *label : modal->findChildren<QLabel *>()) {
                    if (!label->isVisible() || !label->text().contains(discoveryFailure)) continue;
                    failureSeen = true;
                    dialog->reject();
                    return;
                }
            } else if (!discoveryConfirmed) {
                auto *commands = modal->findChild<QTreeWidget *>("discoveredCommands");
                if (commands && commands->topLevelItemCount() > 0) {
                    discoveryConfirmed = true;
                    auto *save = modal->findChild<QPushButton *>("saveConfiguration");
                    if (save) save->click();
                    return;
                }
            }
        } else if (modal && modal->objectName() == "manifestUpdatePreview") {
            auto *dialog = qobject_cast<QDialog *>(modal);
            if (previewTitle.isEmpty() || dialog->windowTitle() != previewTitle) {
                unexpected = QStringLiteral("Unexpected manifest preview: ") + dialog->windowTitle();
                dialog->reject();
                return;
            }
            ++previewCount;
            dialog->accept();
        } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
            if (!question.isEmpty() && box->windowTitle() == question && !questionAnswered) {
                questionAnswered = true;
                auto *yes = box->button(QMessageBox::Yes);
                if (yes) yes->click();
                else {
                    unexpected = box->windowTitle() + QStringLiteral(": confirmation has no Yes button");
                    box->reject();
                }
            } else {
                unexpected = box->windowTitle() + QStringLiteral(": ") + box->text();
                box->reject();
            }
        }
    });
    timer.start(20);
    action();
    const auto complete = [&] {
        return (file.isEmpty() || fileSelected) && (question.isEmpty() || questionAnswered)
            && (previewTitle.isEmpty() || previewCount > 0) && (!cancelDiscovery || cancelSeen)
            && (discoveryFailure.isEmpty() || failureSeen);
    };
    if (!complete() && unexpected.isEmpty()) (void)QTest::qWaitFor([&] { return complete() || !unexpected.isEmpty(); }, 3000);
    timer.stop();
    require(unexpected.isEmpty(), unexpected);
    require(file.isEmpty() || fileSelected, QStringLiteral("Explicit declaration selection was not exercised"));
    require(question.isEmpty() || questionAnswered, QStringLiteral("Confirmation was not exercised"));
    require(previewTitle.isEmpty() || previewCount > 0, QStringLiteral("Manifest update preview was not exercised"));
    require(!cancelDiscovery || cancelSeen, QStringLiteral("Discovery cancellation was not exercised"));
    require(discoveryFailure.isEmpty() || failureSeen, QStringLiteral("Declaration failure was not exercised"));
}

void screenshot(MainWindow &window, const QString &name)
{
    QCoreApplication::processEvents();
    require(window.grab().save(fixturePath(QStringLiteral("artifacts/") + name + QStringLiteral(".png"))),
            QStringLiteral("Could not save screenshot"));
}

void freshInstallHasNoBundledTools()
{
    require(!QFileInfo::exists(fixturePath(databaseRelative)), QStringLiteral("Fresh fixture is not empty"));
    auto window = openWindow();
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    require(database.automationTools(0, &error).isEmpty() && error.isEmpty(),
            QStringLiteral("Fresh install unexpectedly auto-registered bundled tools"));
    require(database.toolGroups(&error).isEmpty() && error.isEmpty(),
            QStringLiteral("Fresh install unexpectedly created a default builtin group"));
    require(visibleLabel(*window, QStringLiteral("还没有接入工具")), QStringLiteral("Empty tool detail state missing"));

    bool sawTwoTabs = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            modal && modal->objectName() == QStringLiteral("toolDiscoveryDialog")) {
            auto *tabs = modal->findChild<QTabBar *>(QStringLiteral("discoveryModeTabs"));
            if (tabs && tabs->count() == 2 && tabs->tabText(0) == QStringLiteral("工具库")
                && tabs->tabText(1) == QStringLiteral("手动接入")) {
                sawTwoTabs = true;
            }
            timer.stop();
            modal->reject();
        }
    });
    timer.start(15);
    window->findChild<QPushButton *>(QStringLiteral("registerTool"))->click();
    timer.stop();
    require(sawTwoTabs, QStringLiteral("Register dialog did not expose Tool Library + Manual tabs"));
    screenshot(*window, QStringLiteral("fresh-install-empty"));
}

void legacyBuiltinToolIsUnlockedAndRemovable()
{
    const QString manifestPath = fixturePath(QStringLiteral("artifacts/legacy-shutdown.json"));
    const auto removeManifest = qScopeGuard([&] { QFile::remove(manifestPath); });
    writeJson(manifestPath, QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orchestrate-tool/v1")},
        {QStringLiteral("id"), QStringLiteral("scheduled-shutdown")},
        {QStringLiteral("name"), QStringLiteral("定时关机（旧版遗留）")},
        {QStringLiteral("target_type"), QStringLiteral("windows-local")},
        {QStringLiteral("commands"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("disable")},
                {QStringLiteral("name"), QStringLiteral("关闭定时关机")},
                {QStringLiteral("executable"), QStringLiteral("DO-NOT-EXECUTE")}
            }
        }}
    });

    int toolId = 0;
    int groupId = 0;
    QString error;
    {
        AppDatabase database;
        require(database.open(&error), error);
        require(database.addToolGroup(QStringLiteral("系统工具"), &groupId, &error), error);
        AppDatabase::AutomationTool legacy;
        legacy.externalId = QStringLiteral("scheduled-shutdown");
        legacy.name = QStringLiteral("定时关机");
        legacy.targetType = QStringLiteral("windows-local");
        legacy.registrationPath = manifestPath;
        legacy.workingDirectory = QFileInfo(manifestPath).absolutePath();
        legacy.groupId = groupId;
        legacy.builtin = true;
        require(database.addAutomationTool(legacy, &toolId, &error), error);
        AppDatabase::ToolCommand cmd;
        cmd.toolId = toolId;
        cmd.declarationId = QStringLiteral("disable");
        cmd.stableKey = QStringLiteral("id:disable");
        cmd.name = QStringLiteral("关闭定时关机");
        cmd.executable = QStringLiteral("DO-NOT-EXECUTE");
        require(database.addToolCommand(cmd, nullptr, &error), error);
        require(database.setCommandNotificationPreference({ToolIdentity::fromTool(legacy), cmd.stableKey}, true, &error), error);
    }

    auto window = openWindow();
    AppDatabase database;
    require(database.open(&error), error);
    auto *item = selectTool(*window, toolId);
    require(button(*window, QStringLiteral("移除注册"))->isVisible(),
            QStringLiteral("Legacy builtin tool must be removable in v1.7.0"));
    require(button(*window, QStringLiteral("重新读取声明…"))->isVisible(),
            QStringLiteral("Legacy builtin tool must show standard reload label"));

    // Context menu must expose standard reload and removal, never legacy builtin restore.
    auto *tree = window->findChild<QTreeWidget *>(QStringLiteral("toolTree"));
    QStringList actions;
    QTimer menuTimer;
    QObject::connect(&menuTimer, &QTimer::timeout, [&] {
        for (QWidget *w : QApplication::topLevelWidgets()) {
            auto *menu = qobject_cast<QMenu *>(w);
            if (!menu || !menu->isVisible()) continue;
            for (auto *a : menu->actions()) actions.append(a->text());
            menu->close();
        }
    });
    menuTimer.start(15);
    tree->customContextMenuRequested(tree->visualItemRect(item).center());
    menuTimer.stop();
    require(actions.contains(QStringLiteral("重新读取声明…")), QStringLiteral("Missing reload action"));
    require(actions.contains(QStringLiteral("移除注册")), QStringLiteral("Missing remove action for legacy builtin tool"));
    require(!actions.contains(QStringLiteral("恢复内置默认配置…")), QStringLiteral("Legacy builtin menu label remains"));

    // Reload unlocks builtin=1 -> false while preserving group & reminder.
    withDialogs({}, {}, [&] { button(*window, QStringLiteral("重新读取声明…"))->click(); },
                QStringLiteral("核对声明更新"));
    require(QTest::qWaitFor([&] {
        return visibleLabel(*window, QStringLiteral("已重新读取声明，共 1 条命令"));
    }, 3000), QStringLiteral("Reload did not complete"));
    const auto reloaded = database.automationTools(0, &error);
    require(error.isEmpty() && reloaded.size() == 1 && !reloaded.first().builtin
                && reloaded.first().groupId == groupId,
            QStringLiteral("Legacy builtin tool was not cleanly unlocked while keeping group"));
    checkReminder(database, reloaded.first(), QStringLiteral("id:disable"), true);

    // User can remove the unlocked tool normally.
    withDialogs({}, QStringLiteral("移除工具注册"), [&] { button(*window, QStringLiteral("移除注册"))->click(); });
    require(database.automationTools(0, &error).isEmpty() && error.isEmpty(),
            QStringLiteral("Unlocked legacy builtin tool could not be removed"));
}

AppDatabase::AutomationTool toolByExternalId(AppDatabase &database, const QString &externalId)
{
    QString error;
    const auto tools = database.automationTools(0, &error);
    require(error.isEmpty(), error);
    AppDatabase::AutomationTool result;
    int matches = 0;
    for (const auto &tool : tools) {
        if (tool.externalId != externalId) continue;
        ++matches;
        result = tool;
    }
    require(matches == 1, QStringLiteral("Expected one legacy tool identity: ") + externalId);
    return result;
}

void checkConfigurationUnchanged(AppDatabase &database,
                                 const AppDatabase::AutomationTool &before,
                                 const QList<AppDatabase::ToolCommand> &beforeCommands)
{
    const auto current = toolByExternalId(database, before.externalId);
    const auto currentCommands = database.toolCommands(current.id);
    require(ToolConfiguration::snapshot(current, currentCommands)
                == ToolConfiguration::snapshot(before, beforeCommands),
            QStringLiteral("Cancelled/failed declaration selection changed the saved configuration"));
    require(current.id == before.id && current.groupId == before.groupId
                && current.customized == before.customized
                && current.refreshEnabled == before.refreshEnabled && current.refreshMode == before.refreshMode
                && current.refreshIntervalSeconds == before.refreshIntervalSeconds
                && current.dailyRefreshTime == before.dailyRefreshTime,
            QStringLiteral("Cancelled/failed declaration selection changed local preferences"));
    require(currentCommands.size() == beforeCommands.size(), QStringLiteral("Saved commands changed"));
    for (int index = 0; index < currentCommands.size(); ++index) {
        const auto &actual = currentCommands.at(index);
        const auto &expected = beforeCommands.at(index);
        require(actual.id == expected.id && actual.stableKey == expected.stableKey
                    && actual.declarationId == expected.declarationId
                    && actual.notificationEnabled == expected.notificationEnabled
                    && actual.selfPopup == expected.selfPopup && actual.background == expected.background
                    && actual.backgroundTimeoutSeconds == expected.backgroundTimeoutSeconds,
                QStringLiteral("Saved command identity/reminder changed"));
    }
}

void legacyWithoutDeclaration()
{
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    const QString externalId = QStringLiteral("legacy-no-declaration");
    AppDatabase::AutomationTool old;
    old.externalId = externalId;
    old.name = QStringLiteral("旧工具（无声明）");
    old.description = QStringLiteral("取消或读取失败时，已有配置和命令必须保留。");
    old.targetType = QStringLiteral("windows-local");
    old.workingDirectory = QCoreApplication::applicationDirPath();
    old.customized = true;
    old.refreshEnabled = true;
    old.refreshMode = QStringLiteral("daily");
    old.refreshIntervalSeconds = 901;
    old.dailyRefreshTime = QStringLiteral("21:31");
    int oldGroup = 0;
    require(database.addToolGroup(QStringLiteral("旧工具分组"), &oldGroup, &error), error);
    old.groupId = oldGroup;
    require(database.addAutomationTool(old, &old.id, &error), error);

    const QString marker = QStringLiteral("旧命令已按保存参数运行 中文 空格");
    AppDatabase::ToolCommand saved;
    saved.toolId = old.id;
    saved.declarationId = QStringLiteral("saved-command");
    saved.stableKey = QStringLiteral("id:") + saved.declarationId;
    saved.name = QStringLiteral("已保存的无害命令");
    saved.executable = QCoreApplication::applicationFilePath();
    saved.arguments = {QStringLiteral("--echo-args"), marker};
    require(database.addToolCommand(saved, &saved.id, &error), error);
    old = toolByExternalId(database, externalId);
    auto oldCommands = database.toolCommands(old.id, &error);
    require(error.isEmpty() && oldCommands.size() == 1 && !oldCommands.first().stableKey.isEmpty(), error);
    require(database.setCommandNotificationPreference(
                {ToolIdentity::fromTool(old), oldCommands.first().stableKey}, true, &error), error);
    oldCommands = database.toolCommands(old.id, &error);
    require(error.isEmpty() && oldCommands.first().notificationEnabled, error);

    const QString validManifest = fixturePath(QStringLiteral("artifacts/旧工具 声明.任意扩展"));
    const QString invalidManifest = fixturePath(QStringLiteral("artifacts/无效 声明.另一扩展"));
    const auto cleanup = qScopeGuard([&] {
        QFile::remove(validManifest);
        QFile::remove(invalidManifest);
    });
    writeJson(validManifest, QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orchestrate-tool/v1")},
        {QStringLiteral("id"), externalId},
        {QStringLiteral("name"), old.name},
        {QStringLiteral("target_type"), QStringLiteral("windows-local")},
        {QStringLiteral("working_directory"), QStringLiteral(".")},
        {QStringLiteral("commands"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), saved.declarationId},
            {QStringLiteral("name"), saved.name},
            {QStringLiteral("executable"), saved.executable},
            {QStringLiteral("arguments"), QJsonArray::fromStringList(saved.arguments)}}}}});
    QFile invalid(invalidManifest);
    require(invalid.open(QIODevice::WriteOnly), QStringLiteral("Cannot create invalid declaration fixture"));
    const QByteArray invalidJson("{ invalid JSON");
    require(invalid.write(invalidJson) == invalidJson.size(), QStringLiteral("Cannot fill invalid declaration fixture"));
    invalid.close();

    auto window = openWindow();
    require(database.automationTools().size() == 1, QStringLiteral("Expected only the seeded legacy tool"));
    selectTool(*window, old.id);
    require(button(*window, QStringLiteral("选择 JSON 声明…"))->isVisible(),
            QStringLiteral("Legacy tool without a declaration did not offer explicit JSON selection"));

    withDialogs(validManifest, {}, [&] { button(*window, QStringLiteral("选择 JSON 声明…"))->click(); },
                {}, true);
    checkConfigurationUnchanged(database, old, oldCommands);
    require(toolByExternalId(database, externalId).registrationPath.isEmpty(),
            QStringLiteral("Cancellation silently attached a declaration"));

    withDialogs(invalidManifest, {}, [&] { button(*window, QStringLiteral("选择 JSON 声明…"))->click(); },
                {}, false, QStringLiteral("JSON"));
    checkConfigurationUnchanged(database, old, oldCommands);
    require(toolByExternalId(database, externalId).registrationPath.isEmpty(),
            QStringLiteral("Invalid JSON silently attached a declaration"));

    selectTool(*window, old.id);
    auto *commands = window->findChild<QListWidget *>(QStringLiteral("commandList"));
    auto *output = window->findChild<QPlainTextEdit *>(QStringLiteral("runOutput"));
    auto *status = window->findChild<QLabel *>(QStringLiteral("runStatus"));
    require(commands && commands->count() == 1
                && commands->item(0)->data(Qt::UserRole).toInt() == oldCommands.first().id
                && output && status,
            QStringLiteral("Saved command row is no longer runnable"));
    commands->itemActivated(commands->item(0));
    require(QTest::qWaitFor([&] {
        return output->toPlainText().contains(QStringLiteral("EXECUTED:"))
            && output->toPlainText().contains(marker) && status->text().startsWith(QStringLiteral("已完成"));
    }, 5000), QStringLiteral("Saved command did not run successfully without declaration discovery"));
    require(QApplication::activeModalWidget() == nullptr, QStringLiteral("Running a saved command fell back to discovery"));
    checkConfigurationUnchanged(database, old, oldCommands);
    screenshot(*window, QStringLiteral("legacy-no-declaration-preserved"));

    withDialogs(validManifest, {}, [&] { button(*window, QStringLiteral("选择 JSON 声明…"))->click(); },
                QStringLiteral("核对声明更新"));
    const auto imported = toolByExternalId(database, externalId);
    const auto importedCommands = database.toolCommands(imported.id, &error);
    require(error.isEmpty() && database.automationTools().size() == 1 && imported.id == old.id
                && !imported.builtin && imported.groupId == oldGroup
                && QDir::cleanPath(imported.registrationPath) == QDir::cleanPath(validManifest),
            QStringLiteral("Explicit JSON selection duplicated or replaced the legacy tool"));
    require(importedCommands.size() == 1 && importedCommands.first().id == oldCommands.first().id
                && importedCommands.first().stableKey == oldCommands.first().stableKey
                && importedCommands.first().notificationEnabled,
            QStringLiteral("Explicit JSON selection lost saved command identity or reminder"));
    checkReminder(database, imported, importedCommands.first().stableKey, true);
}

void dynamicCommandForms()
{
    auto window = openWindow();
    auto *page = window->findChild<AutomationPage *>();
    AppDatabase::ToolCommand command;
    command.name = QStringLiteral("切换账号");
    command.description = QStringLiteral("选择已登记账号，恢复其绑定的环境。");
    command.parameters = {
        QJsonObject{{"key", "current"}, {"label", QStringLiteral("当前账号")}, {"type", "readonly"}, {"state_key", "active_account"}},
        QJsonObject{{"key", "environment"}, {"label", QStringLiteral("绑定环境")}, {"type", "readonly"}, {"state_key", "environment"}},
        QJsonObject{{"key", "verified"}, {"label", QStringLiteral("最近核验时间")}, {"type", "readonly"}, {"state_key", "verified_at"}},
        QJsonObject{{"key", "account"}, {"label", QStringLiteral("目标账号")}, {"type", "choice"}, {"required", true},
            {"state_key", "active_account"}, {"options_state_key", "accounts"}}
    };
    CommandForm::StateCallback pending;
    CommandForm form(command, [&](QObject *, CommandForm::StateCallback callback) { pending = std::move(callback); }, page);
    form.show();
    QTest::qWait(20);
    require(bool(pending), QStringLiteral("Form did not request a fresh state"));
    const auto capture = [&](const QString &name) {
        QApplication::processEvents();
        require(form.grab().save(fixturePath("artifacts/command-form-" + name + ".png")), QStringLiteral("Could not capture form"));
    };
    capture("loading");
    QJsonObject state{{"active_account", "team-dev"}, {"environment", QStringLiteral("开发环境")},
        {"verified_at", "2026-10-15 09:30:00"}, {"updated_at", "2026-10-15T09:30:00+08:00"},
        {"accounts", QJsonArray{QJsonObject{{"value", "team-dev"}, {"label", QStringLiteral("开发账号 · 开发环境")},
            {"description", QStringLiteral("切换后使用此账号原有的环境绑定。")}},
            QJsonObject{{"value", "team-test"}, {"label", QStringLiteral("测试账号 · 测试环境")}}}}};
    pending(true, state, {});
    require(form.findChild<QPushButton *>("primaryButton")->isEnabled(), QStringLiteral("Loaded form is disabled"));
    capture("ready");
    auto *refresh = form.findChild<QPushButton *>("commandStateRefresh");
    refresh->click();
    pending(false, {}, QStringLiteral("无法读取状态文件，请检查连接后重试。"));
    capture("failed");
    refresh->click();
    state["accounts"] = QJsonArray{};
    pending(true, state, {});
    capture("empty");
    refresh->click();
    state["accounts"] = QJsonArray{QJsonObject{{"value", "team-test"}, {"label", QStringLiteral("测试账号 · 测试环境")}}};
    pending(true, state, {});
    form.findChild<QPushButton *>("primaryButton")->click();
    capture("required");
    form.resize(460, 450);
    capture("compact");
    require(form.findChild<QPushButton *>("primaryButton")->isVisible(), QStringLiteral("Run action is not reachable"));
    form.reject();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--echo-args")) {
        QCoreApplication app(argc, argv);
        QFile output;
        if (!output.open(stdout, QIODevice::WriteOnly)) return 2;
        const QByteArray bytes = QByteArray("EXECUTED:")
            + QJsonDocument(QJsonArray::fromStringList(app.arguments().mid(2))).toJson(QJsonDocument::Compact) + "\n";
        return output.write(bytes) == bytes.size() ? 0 : 2;
    }
    if (FileAccess::isHelper(argc, argv)) {
        QCoreApplication helper(argc, argv);
        return FileAccess::runHelper(helper.arguments(), false);
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName(QStringLiteral("OrchestrateAcceptanceTests"));
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_WIN
    const QDir fonts(QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("Fonts")));
    for (const auto &name : {QStringLiteral("msyh.ttc"), QStringLiteral("msyhbd.ttc"),
                             QStringLiteral("segoeui.ttf")}) {
        QFontDatabase::addApplicationFont(fonts.filePath(name));
    }
    app.setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
#endif
    app.setStyle(QStringLiteral("Fusion"));
    app.setWindowIcon(QIcon(QStringLiteral(":/app-icon/32.png")));
    QTextStream output(stdout);
    if (QFileInfo(QCoreApplication::applicationDirPath()).fileName() != QStringLiteral("builtin-acceptance-test")) {
        output << "Refusing to run outside the dedicated acceptance-test directory." << Qt::endl;
        return 2;
    }
    QDir().mkpath(fixturePath(QStringLiteral("artifacts")));
    const QList<QPair<QString, std::function<void()>>> cases {
        {QStringLiteral("fresh-install-no-bundled-tools"), freshInstallHasNoBundledTools},
        {QStringLiteral("legacy-builtin-unlocked"), legacyBuiltinToolIsUnlockedAndRemovable},
        {QStringLiteral("legacy-no-declaration"), legacyWithoutDeclaration},
        {QStringLiteral("dynamic-command-forms"), dynamicCommandForms}
    };
    int failures = 0;
    for (const auto &test : cases) {
        try {
            removeFixtureFile(databaseRelative);
            removeFixtureFile(databaseRelative + QStringLiteral("-wal"));
            removeFixtureFile(databaseRelative + QStringLiteral("-shm"));
            test.second();
            const QString saved = QStringLiteral("artifacts/") + test.first + QStringLiteral(".sqlite3");
            removeFixtureFile(saved);
            require(QFile::copy(fixturePath(databaseRelative), fixturePath(saved)), QStringLiteral("Could not archive test database"));
            output << "PASS " << test.first << Qt::endl;
        } catch (const std::exception &error) {
            ++failures;
            output << "FAIL " << test.first << ": " << error.what() << Qt::endl;
        }
    }
    output << "Passed: " << cases.size() - failures << " / " << cases.size() << Qt::endl;
    output << "Artifacts: " << fixturePath(QStringLiteral("artifacts")) << Qt::endl;
    return failures == 0 ? 0 : 1;
}
