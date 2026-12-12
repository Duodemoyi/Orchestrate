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
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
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

const QString manifestRelative = QStringLiteral("tools/scheduled-shutdown/orchestrate-tool.json");
const QString stateRelative = QStringLiteral("tools/scheduled-shutdown/state/current.json");
const QString databaseRelative = QStringLiteral("data/orchestrate.sqlite3");

void removeFixtureFile(const QString &relative)
{
    const QString path = fixturePath(relative);
    require(!QFileInfo::exists(path) || QFile::remove(path), QStringLiteral("Cannot remove fixture: ") + path);
}

void writeJson(const QString &path, const QJsonObject &object)
{
    QFile output(path);
    require(output.open(QIODevice::WriteOnly), QStringLiteral("Cannot write JSON fixture: ") + path);
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    require(output.write(bytes) == bytes.size(), QStringLiteral("Incomplete JSON fixture: ") + path);
}

QJsonObject readJson(const QString &path)
{
    QFile input(path);
    require(input.open(QIODevice::ReadOnly), QStringLiteral("Cannot read JSON fixture: ") + path);
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(input.readAll(), &error);
    require(error.error == QJsonParseError::NoError && document.isObject(),
            QStringLiteral("Invalid JSON fixture: ") + path);
    return document.object();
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

AppDatabase::AutomationTool onlyTool(AppDatabase &database)
{
    QString error;
    const auto tools = database.automationTools(0, &error);
    require(error.isEmpty(), error);
    require(tools.size() == 1, QStringLiteral("Expected exactly one tool (no duplicate registrations)"));
    return tools.first();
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

void checkBuiltin(MainWindow &window, AppDatabase &database, int expectedId,
                  const QString &expectedManifest = fixturePath(manifestRelative),
                  int expectedCommandCount = 4)
{
    const auto tool = onlyTool(database);
    require(tool.id == expectedId && tool.builtin && tool.externalId == QStringLiteral("scheduled-shutdown"),
            QStringLiteral("Built-in identity changed"));
    require(QDir::cleanPath(tool.registrationPath) == QDir::cleanPath(expectedManifest),
            QStringLiteral("Manifest path did not follow the selected executable-directory fixture"));
    require(QDir::cleanPath(tool.statePath) == QDir::cleanPath(fixturePath(stateRelative)),
            QStringLiteral("State path did not follow executable directory"));
    // The shipped manifest omits working_directory. Empty is intentional: the
    // command runner falls back to the manifest's directory, not the old path.
    require(tool.workingDirectory.isEmpty(), QStringLiteral("Old working-directory override survived adoption"));
    selectTool(window, tool.id);
    require(!visibleLabel(window, QStringLiteral("内置工具 ·")), QStringLiteral("Technical source hint should not be visible"));
    require(button(window, QStringLiteral("移除注册"))->isHidden(), QStringLiteral("Remove button exposed"));
    auto *toolsButton = button(window, QStringLiteral("工具"));
    if (auto *menu = toolsButton->menu()) {
        for (const auto *action : menu->actions())
            require(!action->text().contains(QStringLiteral("发现更多命令")),
                    QStringLiteral("Legacy command discovery remains in the tools menu"));
    }
    for (const auto *action : window.findChildren<QAction *>())
        require(!action->text().contains(QStringLiteral("发现更多命令")),
                QStringLiteral("Legacy command discovery action remains"));
    auto *commands = window.findChild<QListWidget *>(QStringLiteral("commandList"));
    require(commands && commands->count() == expectedCommandCount, QStringLiteral("Unexpected bundled command count"));
    QString error;
    const auto savedCommands = database.toolCommands(tool.id, &error);
    require(error.isEmpty() && savedCommands.size() == expectedCommandCount, QStringLiteral("Command replacement failed"));
    int countdownCommands = 0;
    for (const auto &command : savedCommands) {
        require(command.id > 0 && !command.stableKey.isEmpty(), QStringLiteral("Command row or stable key was lost"));
        require(!command.name.contains(QStringLiteral("演示")), QStringLiteral("Demo command remains"));
        if (command.name == QStringLiteral("设置弹窗持续时间")) ++countdownCommands;
    }
    require(countdownCommands == 1, QStringLiteral("Duplicate countdown setting"));
}

void checkReminder(AppDatabase &database, const AppDatabase::AutomationTool &tool,
                   const QString &stableKey, bool expected)
{
    bool enabled = !expected;
    QString error;
    require(database.commandNotificationPreference({ToolIdentity::fromTool(tool), stableKey}, &enabled, &error), error);
    require(enabled == expected, QStringLiteral("Command reminder was not preserved"));
}

void checkCommandIdentityPreserved(AppDatabase &database, int toolId,
                                   const QList<AppDatabase::ToolCommand> &baseline)
{
    QString error;
    const auto current = database.toolCommands(toolId, &error);
    require(error.isEmpty() && current.size() >= baseline.size(), QStringLiteral("Commands disappeared during declaration update"));
    for (const auto &old : baseline) {
        int matches = 0;
        AppDatabase::ToolCommand saved;
        for (const auto &candidate : current) {
            if (candidate.stableKey != old.stableKey) continue;
            ++matches;
            saved = candidate;
        }
        require(matches == 1 && saved.id == old.id,
                QStringLiteral("Command row id/stableKey changed: ") + old.name);
    }
}

// Only answer the exact dialogs expected by a test. Unexpected dialogs are rejected
// and reported, not silently accepted. Never automate a command/risk confirmation.
void withDialogs(const QString &file, const QString &question, const std::function<void()> &action,
                 const QString &previewTitle = {}, bool cancelDiscovery = false,
                 const QString &discoveryFailure = {})
{
    QTimer timer;
    bool fileSelected = false;
    bool fileDialogSeen = false;
    bool discoverySeen = false;
    bool discoverySubmitted = false;
    bool discoveryConfirmed = false;
    bool cancelSeen = false;
    bool failureSeen = false;
    bool questionAnswered = false;
    int previewCount = 0;
    QPointer<QFileDialog> expectedFileDialog;
    int selectionAttempts = 0;
    int discoveryAttempts = 0;
    QString usedDiscoveryPath;
    QString unexpected;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
            fileDialogSeen = true;
            if (!file.isEmpty() && !questionAnswered && (!fileSelected || expectedFileDialog == dialog)
                && ++selectionAttempts <= 150) {
                fileSelected = true;
                expectedFileDialog = dialog;
                // Enter the known absolute fixture path directly; selectFile depends
                // on the asynchronously populated QFileSystemModel selection.
                auto *fileName = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
                if (fileName) fileName->setText(QDir::toNativeSeparators(file));
                else dialog->selectFile(file);
                QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
            } else {
                unexpected = QStringLiteral("Unexpected file dialog (attempts=%1, files=%2)")
                                 .arg(selectionAttempts).arg(dialog->selectedFiles().join(QStringLiteral(", ")));
                dialog->reject();
            }
        } else if (modal && modal->objectName() == "toolDiscoveryDialog") {
            auto *dialog = qobject_cast<QDialog *>(modal);
            if (!discoverySeen) {
                discoverySeen = true;
                for (const char *name : {"toolSourceType", "discoveryEntry", "readCommandHelp",
                                       "customizeDiscovery", "addDiscoveredCommand", "discoveryHelp"}) {
                    if (modal->findChild<QWidget *>(name)) {
                        unexpected = QStringLiteral("Legacy discovery control remains: %1").arg(QString::fromLatin1(name));
                        dialog->reject();
                        return;
                    }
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
    require(file.isEmpty() || discoverySeen || fileDialogSeen, QStringLiteral("Declaration picker was not exercised"));
    require(!discoverySeen || file.isEmpty() || usedDiscoveryPath == file,
            QStringLiteral("Discovery received a directory instead of the complete declaration file path"));
    require(question.isEmpty() || questionAnswered, QStringLiteral("Confirmation was not exercised"));
    require(previewTitle.isEmpty() || previewCount > 0, QStringLiteral("Manifest update preview was not exercised"));
    require(!cancelDiscovery || cancelSeen, QStringLiteral("Discovery cancellation was not exercised"));
    require(discoveryFailure.isEmpty() || failureSeen, QStringLiteral("Declaration failure was not exercised"));
}

struct CommandMenuObservation {
    QStringList actions;
    bool firstCheckable = false;
    bool firstEnabled = false;
    bool firstChecked = false;
    QString information;
};

void driveCommandMenu(MainWindow &window, int row, int actionIndex,
                      CommandMenuObservation *observation, bool expectSelfPopupHint = false)
{
    auto *commands = window.findChild<QListWidget *>(QStringLiteral("commandList"));
    require(commands && row >= 0 && row < commands->count(), QStringLiteral("Missing command menu row"));
    auto *item = commands->item(row);
    bool opened = false;
    bool informationSeen = false;
    int attempts = 0;
    QString unexpected;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            if (expectSelfPopupHint && box->windowTitle() == QStringLiteral("任务结束时提醒")) {
                observation->information = box->text();
                informationSeen = true;
                box->accept();
            } else {
                unexpected = box->windowTitle() + QStringLiteral(": ") + box->text();
                box->reject();
            }
            return;
        }
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (menu == nullptr) {
            if (++attempts > 200) {
                unexpected = QStringLiteral("Command menu did not appear in bounded time");
                timer.stop();
            }
            return;
        }
        if (opened) return;
        opened = true;
        const auto actions = menu->actions();
        for (const auto *action : actions) observation->actions.append(action->text());
        if (!actions.isEmpty()) {
            observation->firstCheckable = actions.first()->isCheckable();
            observation->firstEnabled = actions.first()->isEnabled();
            observation->firstChecked = actions.first()->isChecked();
        }
        if (actionIndex < 0) {
            menu->close();
            return;
        }
        if (actionIndex >= actions.size()) {
            unexpected = QStringLiteral("Command menu action is missing");
            menu->close();
            return;
        }
        menu->setActiveAction(actions.at(actionIndex));
        // Keep the timer active: self_popup opens an information box from the action.
        QTest::keyClick(menu, Qt::Key_Return);
    });
    timer.start(5);
    commands->customContextMenuRequested(commands->visualItemRect(item).center());
    timer.stop();
    require(unexpected.isEmpty(), unexpected);
    require(opened, QStringLiteral("Command menu was not exercised"));
    require(!expectSelfPopupHint || informationSeen, QStringLiteral("self_popup hint was not exercised"));
}

void checkRemoveProtection(MainWindow &window, AppDatabase &database)
{
    const int id = onlyTool(database).id;
    auto *item = selectTool(window, id);
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("toolTree"));
    QStringList actions;
    bool inspected = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            auto *menu = qobject_cast<QMenu *>(widget);
            if (!menu || !menu->isVisible()) continue;
            for (auto *entry : menu->actions()) actions.append(entry->text());
            inspected = true;
            menu->close();
        }
    });
    timer.start(20);
    // Emit the same signal as a user context-menu request, avoiding native menus.
    tree->customContextMenuRequested(tree->visualItemRect(item).center());
    timer.stop();
    require(inspected && actions.contains(QStringLiteral("恢复内置默认配置…")), QStringLiteral("Menu not inspected"));
    require(!actions.contains(QStringLiteral("移除注册")), QStringLiteral("Context menu exposes removal"));
    // Invoke the hidden button's real handler too: hiding alone is not protection.
    withDialogs({}, {}, [&] { button(window, QStringLiteral("移除注册"))->click(); });
    require(onlyTool(database).id == id, QStringLiteral("Hidden remove handler deleted a built-in"));
}

void screenshot(MainWindow &window, const QString &name)
{
    QCoreApplication::processEvents();
    require(window.grab().save(fixturePath(QStringLiteral("artifacts/") + name + QStringLiteral(".png"))),
            QStringLiteral("Could not save screenshot"));
}

void freshInstall()
{
    require(!QFileInfo::exists(fixturePath(databaseRelative)), QStringLiteral("Fresh fixture is not empty"));
    auto window = openWindow();
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    const auto tool = onlyTool(database);
    const auto groups = database.toolGroups(&error);
    require(error.isEmpty() && groups.size() == 1 && groups.first().name == QStringLiteral("系统工具")
                && tool.groupId == groups.first().id, QStringLiteral("Default group was not assigned"));
    require(!tool.refreshEnabled, QStringLiteral("Fresh install enabled periodic refresh"));
    checkBuiltin(*window, database, tool.id);
    require(QTest::qWaitFor([&] { return visibleLabel(*window, QStringLiteral("暂无状态")); }, 3000), QStringLiteral("Missing-state badge incorrect"));
    require(visibleLabel(*window, QStringLiteral("还没有状态文件")), QStringLiteral("Missing-state summary incorrect"));
    checkRemoveProtection(*window, database);
    screenshot(*window, QStringLiteral("fresh-install"));
    const int groupId = tool.groupId;
    window.reset();
    window = openWindow();
    checkBuiltin(*window, database, tool.id);
    require(onlyTool(database).groupId == groupId && database.toolGroups().size() == 1,
            QStringLiteral("Second startup changed group or duplicated it"));
}

void seedLegacy(bool grouped)
{
    QString error;
    {
        AppDatabase database;
        require(database.open(&error), error);
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("scheduled-shutdown");
        tool.name = QStringLiteral("旧手动注册");
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = fixturePath(QStringLiteral("old-location/orchestrate-tool.json"));
        tool.statePath = fixturePath(QStringLiteral("old-location/state/current.json"));
        tool.workingDirectory = fixturePath(QStringLiteral("old-location"));
        tool.refreshEnabled = true;
        tool.refreshMode = QStringLiteral("daily");
        tool.refreshIntervalSeconds = 900;
        tool.dailyRefreshTime = QStringLiteral("21:30");
        if (grouped) require(database.addToolGroup(QStringLiteral("我的分组"), &tool.groupId, &error), error);
        int id = 0;
        require(database.addAutomationTool(tool, &id, &error), error);
        AppDatabase::ToolCommand obsolete;
        obsolete.toolId = id;
        obsolete.name = QStringLiteral("旧演示命令");
        obsolete.executable = QStringLiteral("DO-NOT-EXECUTE");
        require(database.addToolCommand(obsolete, nullptr, &error), error);
    }
    // Model an actual pre-builtin SQLite schema, not merely a false flag.
    const QString connection = QStringLiteral("legacy-fixture");
    {
        auto sql = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        sql.setDatabaseName(fixturePath(databaseRelative));
        require(sql.open(), sql.lastError().text());
        QSqlQuery query(sql);
        require(query.exec(QStringLiteral("ALTER TABLE automation_tools DROP COLUMN builtin")), query.lastError().text());
        for (const auto &statement : {"ALTER TABLE automation_tools DROP COLUMN customized", "ALTER TABLE automation_tools DROP COLUMN environment", "ALTER TABLE tool_commands DROP COLUMN enabled", "ALTER TABLE tool_commands DROP COLUMN position"})
            require(query.exec(QString::fromLatin1(statement)), query.lastError().text());
        require(query.exec(QStringLiteral("PRAGMA user_version = 0")), query.lastError().text());
        sql.close();
    }
    QSqlDatabase::removeDatabase(connection);
}

void legacyAdoption(bool grouped)
{
    seedLegacy(grouped);
    auto window = openWindow();
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    const auto tool = onlyTool(database);
    require(tool.id == 1, QStringLiteral("Legacy row was replaced instead of adopted"));
    checkBuiltin(*window, database, tool.id);
    const auto groups = database.toolGroups(&error);
    require(error.isEmpty() && groups.size() == 1 && tool.groupId == groups.first().id
                && groups.first().name == (grouped ? QStringLiteral("我的分组") : QStringLiteral("系统工具")),
            QStringLiteral("Legacy grouping was not preserved/assigned correctly"));
    require(tool.refreshEnabled && tool.refreshMode == QStringLiteral("daily")
                && tool.refreshIntervalSeconds == 900 && tool.dailyRefreshTime == QStringLiteral("21:30"),
            QStringLiteral("Legacy refresh settings changed"));
    require(QTest::qWaitFor([&] { return visibleLabel(*window, QStringLiteral("暂无状态")); }, 3000), QStringLiteral("Legacy missing-state display incorrect"));
    checkRemoveProtection(*window, database);
    screenshot(*window, grouped ? QStringLiteral("legacy-grouped") : QStringLiteral("legacy-ungrouped"));
    window.reset();
    window = openWindow();
    checkBuiltin(*window, database, tool.id);
    require(onlyTool(database).groupId == tool.groupId, QStringLiteral("Restart changed legacy group"));
}

void reloadAndReimport()
{
    auto window = openWindow();
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    const int id = onlyTool(database).id;
    int groupId = 0;
    require(database.addToolGroup(QStringLiteral("自选分组"), &groupId, &error), error);
    require(database.setToolGroup(id, groupId, &error), error);
    require(database.updateToolRefreshSettings(id, true, QStringLiteral("daily"), 900,
                                               QStringLiteral("21:30"), &error), error);
    window.reset();
    window = openWindow();
    checkBuiltin(*window, database, id);
    const auto originalCommands = database.toolCommands(id, &error);
    require(error.isEmpty() && originalCommands.size() == 4, QStringLiteral("Missing original command identity baseline"));
    require(originalCommands.first().selfPopup && !originalCommands.at(1).selfPopup,
            QStringLiteral("Only the scheduled countdown owns its popup"));
    const QString reminderKey = originalCommands.at(1).stableKey;
    require(database.setCommandNotificationPreference(
                {ToolIdentity::fromTool(onlyTool(database)), reminderKey}, true, &error), error);
    checkReminder(database, onlyTool(database), reminderKey, true);

    // A declaration is an explicitly selected file, not a directory scan and not
    // a file whose name/extension must be orchestrate-tool.json.
    const QString arbitraryManifest = fixturePath(
        QStringLiteral("tools/scheduled-shutdown/中文 任意声明.not-json"));
    require(!QFileInfo::exists(arbitraryManifest) || QFile::remove(arbitraryManifest),
            QStringLiteral("Cannot clear arbitrary-name manifest fixture"));
    const auto removeArbitrary = qScopeGuard([&] { QFile::remove(arbitraryManifest); });
    require(QFile::copy(fixturePath(manifestRelative), arbitraryManifest),
            QStringLiteral("Could not copy manifest to arbitrary file name"));

    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            // Enable the exact last command before adding self_popup. Otherwise
            // the later false assertion would also pass if reload did nothing.
            require(database.setCommandNotificationPreference(
                        {ToolIdentity::fromTool(onlyTool(database)), originalCommands.last().stableKey},
                        true, &error), error);
            checkReminder(database, onlyTool(database), originalCommands.last().stableKey, true);
            auto object = readJson(arbitraryManifest);
            auto commands = object.value(QStringLiteral("commands")).toArray();
            require(commands.size() == 4, QStringLiteral("Unexpected fixture command count"));
            auto popup = commands.at(3).toObject();
            popup[QStringLiteral("self_popup")] = true;
            commands[3] = popup;
            commands.append(QJsonObject{
                {QStringLiteral("id"), QStringLiteral("acceptance-added")},
                {QStringLiteral("name"), QStringLiteral("验收新增命令")},
                {QStringLiteral("description"), QStringLiteral("只验证新增命令身份，不执行。")},
                {QStringLiteral("executable"), QStringLiteral("DO-NOT-EXECUTE")},
                {QStringLiteral("arguments"), QJsonArray{QStringLiteral("do-not-run")}}});
            object[QStringLiteral("commands")] = commands;
            writeJson(arbitraryManifest, object);
        }
        const QString currentManifest = pass == 0 ? fixturePath(manifestRelative) : arbitraryManifest;
        const int expectedCount = pass == 0 ? 4 : 5;
        selectTool(*window, id);
        withDialogs({}, {}, [&] { button(*window, QStringLiteral("恢复默认…"))->click(); },
                    QStringLiteral("恢复默认配置"));
        require(QTest::qWaitFor([&] {
            return visibleLabel(*window, QStringLiteral("已重新读取声明，共 %1 条命令").arg(expectedCount));
        }, 3000), QStringLiteral("Reload not exercised"));
        checkBuiltin(*window, database, id, currentManifest, expectedCount);
        checkCommandIdentityPreserved(database, id, originalCommands);
        checkReminder(database, onlyTool(database), reminderKey, true);
        if (pass == 1) {
            checkReminder(database, onlyTool(database), originalCommands.last().stableKey, false);
        }
        checkRemoveProtection(*window, database);

        const auto beforeReimport = database.toolCommands(id, &error);
        require(error.isEmpty(), error);
        withDialogs(arbitraryManifest, {}, [&] {
            auto *registration = window->findChild<QPushButton *>("registerTool");
            require(registration != nullptr, QStringLiteral("Explicit declaration registration action missing"));
            registration->click();
        }, QStringLiteral("恢复默认配置"));
        checkBuiltin(*window, database, id, arbitraryManifest, expectedCount);
        checkCommandIdentityPreserved(database, id, beforeReimport);
        checkCommandIdentityPreserved(database, id, originalCommands);
        const auto tool = onlyTool(database);
        require(tool.groupId == groupId && tool.refreshEnabled && tool.refreshMode == QStringLiteral("daily")
                    && tool.refreshIntervalSeconds == 900 && tool.dailyRefreshTime == QStringLiteral("21:30"),
                QStringLiteral("Reload/re-import overwrote local preferences"));
        checkReminder(database, tool, reminderKey, true);

        if (pass == 1) {
            const auto updated = database.toolCommands(id, &error);
            require(error.isEmpty() && updated.size() == 5, error);
            int addedCount = 0;
            AppDatabase::ToolCommand added;
            int popupRow = -1;
            int reminderRow = -1;
            for (int index = 0; index < updated.size(); ++index) {
                const auto &command = updated.at(index);
                if (command.declarationId == QStringLiteral("acceptance-added")) {
                    ++addedCount;
                    added = command;
                }
                if (command.stableKey == originalCommands.last().stableKey) popupRow = index;
                if (command.stableKey == reminderKey) reminderRow = index;
            }
            require(addedCount == 1 && added.id > 0 && added.stableKey == QStringLiteral("id:acceptance-added"),
                    QStringLiteral("New command was duplicated or has an unstable identity"));
            require(!added.notificationEnabled, QStringLiteral("New command reminder was not off by default"));
            checkReminder(database, tool, added.stableKey, false);
            require(popupRow >= 0 && updated.at(popupRow).selfPopup && !updated.at(popupRow).notificationEnabled,
                    QStringLiteral("self_popup did not disable the app reminder"));
            checkReminder(database, tool, originalCommands.last().stableKey, false);

            CommandMenuObservation reminderMenu;
            require(reminderRow >= 0, QStringLiteral("Configured reminder command disappeared"));
            driveCommandMenu(*window, reminderRow, -1, &reminderMenu);
            require(reminderMenu.actions == QStringList({QStringLiteral("任务结束时提醒"), QStringLiteral("停用命令")})
                        && reminderMenu.firstCheckable && reminderMenu.firstEnabled && reminderMenu.firstChecked,
                    QStringLiteral("Reminder must be the first checked command-menu action"));
            CommandMenuObservation popupMenu;
            driveCommandMenu(*window, popupRow, 0, &popupMenu, true);
            require(popupMenu.actions == QStringList({QStringLiteral("任务结束时提醒"), QStringLiteral("停用命令")})
                        && popupMenu.firstCheckable && popupMenu.firstEnabled && !popupMenu.firstChecked
                        && popupMenu.information == QStringLiteral("该命令已自带弹窗提醒"),
                    QStringLiteral("self_popup command-menu reminder is not mutually exclusive"));
            require(!database.setCommandNotificationPreference(
                        {ToolIdentity::fromTool(tool), originalCommands.last().stableKey}, true, &error)
                        && error == QStringLiteral("该命令已自带弹窗提醒"),
                    QStringLiteral("self_popup accepted an application reminder preference"));
            checkReminder(database, tool, originalCommands.last().stableKey, false);
        }
        checkRemoveProtection(*window, database);
    }
    screenshot(*window, QStringLiteral("reimport-protected"));
    window.reset();
    window = openWindow();
    checkBuiltin(*window, database, id);
    checkCommandIdentityPreserved(database, id, originalCommands);
    checkReminder(database, onlyTool(database), reminderKey, true);
    require(onlyTool(database).groupId == groupId, QStringLiteral("Preferences not persistent"));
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
                && current.builtin == before.builtin && current.customized == before.customized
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
    require(database.automationTools().size() == 2, QStringLiteral("Legacy fixture or built-in registration is missing"));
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
    require(error.isEmpty() && database.automationTools().size() == 2 && imported.id == old.id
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

void deletedGroupStaysDeleted()
{
    auto window = openWindow();
    AppDatabase database;
    QString error;
    require(database.open(&error), error);
    const auto original = onlyTool(database);
    auto *item = selectTool(*window, original.id);
    auto *tree = window->findChild<QTreeWidget *>(QStringLiteral("toolTree"));
    tree->setCurrentItem(item->parent());
    bool deleteActionFound = false;
    withDialogs({}, QStringLiteral("删除工具组"), [&] {
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            QAction *groupDelete = nullptr;
            for (auto *action : menu->actions())
                if (action->text() == QStringLiteral("删除工具组")) groupDelete = action;
            menu->close();
            deleteActionFound = groupDelete && groupDelete->isEnabled();
            if (deleteActionFound) groupDelete->trigger();
        });
        tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());
    });
    require(deleteActionFound, QStringLiteral("Missing accessible delete-group action"));
    require(database.toolGroups().isEmpty() && onlyTool(database).groupId == 0,
            QStringLiteral("Deleting group did not ungroup the tool"));
    require(!database.setting(QStringLiteral("automation.builtin_group_id")).isEmpty(),
            QStringLiteral("Deleted group marker lost"));
    window.reset();
    window = openWindow();
    checkBuiltin(*window, database, original.id);
    require(database.toolGroups().isEmpty() && onlyTool(database).groupId == 0,
            QStringLiteral("Startup recreated a user-deleted group"));
    screenshot(*window, QStringLiteral("deleted-group-restart"));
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
    // Use the real widget tree with Qt's offscreen backend; never show a native
    // window/tray icon, read real AppData, or launch any bundled tool command.
    // The only child command is this test executable's harmless --echo-args mode.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName(QStringLiteral("OrchestrateAcceptanceTests"));
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_WIN
    // The offscreen platform has no native font discovery on Windows. Load
    // already-installed fonts for legible screenshots; do not install anything.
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
    const QDir bundled(fixturePath(QStringLiteral("tools/scheduled-shutdown")));
    if (!QFileInfo::exists(fixturePath(manifestRelative)) || !bundled.entryList({QStringLiteral("*.ps1")}, QDir::Files).isEmpty()) {
        output << "Fixture must contain a manifest but NO PowerShell scripts." << Qt::endl;
        return 2;
    }
    QDir().mkpath(fixturePath(QStringLiteral("artifacts")));
    const QList<QPair<QString, std::function<void()>>> cases {
        {QStringLiteral("fresh-install"), freshInstall},
        {QStringLiteral("legacy-ungrouped"), [] { legacyAdoption(false); }},
        {QStringLiteral("legacy-grouped"), [] { legacyAdoption(true); }},
        {QStringLiteral("reload-and-reimport"), reloadAndReimport},
        {QStringLiteral("legacy-no-declaration"), legacyWithoutDeclaration},
        {QStringLiteral("deleted-group-restart"), deletedGroupStaysDeleted},
        {QStringLiteral("dynamic-command-forms"), dynamicCommandForms}
    };
    int failures = 0;
    for (const auto &test : cases) {
        try {
            removeFixtureFile(databaseRelative);
            removeFixtureFile(databaseRelative + QStringLiteral("-wal"));
            removeFixtureFile(databaseRelative + QStringLiteral("-shm"));
            removeFixtureFile(stateRelative);
            test.second();
            require(!QFileInfo::exists(fixturePath(stateRelative)), QStringLiteral("Test unexpectedly generated tool state"));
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
