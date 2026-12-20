#include "test_support.h"
#include "pages/automationpage.h"
#include "automation/commandarguments.h"
#include "automation/commandform.h"
#include "automation/toolstate.h"
#ifndef Q_MOC_RUN
#include "automation/toolstatereader.h"
#include "automation/wslprocess.h"
#include "automation/sshconnection.h"
#include "automation/discoverydialog.h"
#include "data/toolidentity.h"
#include "platform/desktopnotifications.h"
#endif
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QScopeGuard>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QComboBox>
#include <QLineEdit>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QTimer>
#include <QFontDatabase>
#include <QInputDialog>
#include <QListWidget>
#include <QTreeWidget>
#include <QProcess>
#include <QThread>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <cstdlib>
#include <memory>

class AutomationContractTest : public QObject
{
    Q_OBJECT
    AppDatabase database_;
    enum class ManifestImportAction {
        Accept,
        CancelBeforeRead,
        CancelPreview,
        CancelUpdate,
        ExpectInvalidJson,
        ExpectReadFailure,
        ExpectSaveFailure
    };
    bool registerFromManifest(AutomationPage &page, const QString &target, const QString &host,
                              const QString &user, const QString &path, bool expectUpdate = false,
                              int groupId = -1, ManifestImportAction action = ManifestImportAction::Accept,
                              QString *diagnostic = nullptr)
    {
        Q_UNUSED(expectUpdate) // Every import now uses the same full confirmation preview.
        auto *button = page.findChild<QPushButton *>("registerTool");
        if (!button) return false;
        bool configured = false, submitted = false, previewSeen = false, confirmed = false;
        bool cancelled = false, failed = false, expired = false, failureObserved = false, saveFailed = false;
        QString failureText;
        QElapsedTimer elapsed;
        QTimer drive;
        connect(&drive, &QTimer::timeout, &page, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (elapsed.elapsed() > 35000) {
                expired = true;
                dialog->reject();
                return;
            }
            if (auto *box = qobject_cast<QMessageBox *>(dialog)) {
                if (action == ManifestImportAction::ExpectSaveFailure
                    && box->windowTitle() == QStringLiteral("自动化工具操作失败")) {
                    saveFailed = true;
                    failureText = box->text();
                    box->accept();
                } else {
                    failed = true;
                    failureText = box->text();
                    box->reject();
                }
                return;
            }
            if (dialog->objectName() == "manifestUpdatePreview") {
                const auto texts = dialog->findChildren<QPlainTextEdit *>();
                if (texts.size() != 2
                    || std::any_of(texts.cbegin(), texts.cend(), [](const QPlainTextEdit *text) {
                        return !text->isReadOnly();
                    })) {
                    failed = true;
                    dialog->reject();
                    return;
                }
                if (action == ManifestImportAction::CancelUpdate) {
                    cancelled = true;
                    dialog->reject();
                } else {
                    confirmed = true;
                    dialog->accept();
                }
                return;
            }
            if (dialog->objectName() != "toolDiscoveryDialog") return;
            auto *discovery = dynamic_cast<DiscoveryDialog *>(dialog);
            if (!discovery) {
                failed = true;
                dialog->reject();
                return;
            }
            if (!configured) {
                auto *environment = dialog->findChild<QComboBox *>("directoryTarget");
                auto *location = dialog->findChild<QComboBox *>("directoryHost");
                auto *login = dialog->findChild<QLineEdit *>("directoryUser");
                auto *directory = dialog->findChild<QLineEdit *>("directoryPath");
                auto *group = dialog->findChild<QComboBox *>("toolGroup");
                auto *read = dialog->findChild<QPushButton *>("readToolDirectory");
                if (!environment || !location || !login || !directory || !group || !read
                    || environment->findData(target) < 0 || (groupId >= 0 && group->findData(groupId) < 0)) {
                    failed = true;
                    dialog->reject();
                    return;
                }
                environment->setCurrentIndex(environment->findData(target));
                location->setCurrentText(host);
                login->setText(user);
                directory->setText(path);
                if (groupId >= 0) group->setCurrentIndex(group->findData(groupId));
                configured = true;
                if (action == ManifestImportAction::CancelBeforeRead) {
                    cancelled = true;
                    dialog->reject();
                    return;
                }
                submitted = true;
                read->click();
                return;
            }
            if (action == ManifestImportAction::ExpectInvalidJson
                || action == ManifestImportAction::ExpectReadFailure) {
                if (discovery->error->isHidden()) return;
                const QString expected = action == ManifestImportAction::ExpectInvalidJson
                    ? QStringLiteral("声明解析失败") : QStringLiteral("声明读取失败");
                auto *list = dialog->findChild<QTreeWidget *>("discoveredCommands");
                auto *save = dialog->findChild<QPushButton *>("saveConfiguration");
                failureObserved = list && save && list->topLevelItemCount() == 0
                    && discovery->selected().isEmpty()
                    && discovery->findChild<QLabel *>("discoveryRecommendation")->text().contains(expected)
                    && (action == ManifestImportAction::ExpectReadFailure || !save->isEnabled());
                failureText = discovery->error->text();
                failed = failed || !failureObserved;
                dialog->reject();
                return;
            }
            if (previewSeen) return;
            auto *list = dialog->findChild<QTreeWidget *>("discoveredCommands");
            auto *recommendation = dialog->findChild<QLabel *>("discoveryRecommendation");
            auto *save = dialog->findChild<QPushButton *>("saveConfiguration");
            if (!list || !recommendation || !save) {
                failed = true;
                dialog->reject();
                return;
            }
            if (list->topLevelItemCount() == 0 || !recommendation->text().contains(QStringLiteral("已读取"))) {
                if (!discovery->error->isHidden()) {
                    failed = true;
                    failureText = discovery->error->text();
                    dialog->reject();
                }
                return;
            }
            previewSeen = list->editTriggers() == QAbstractItemView::NoEditTriggers
                && list->selectionMode() == QAbstractItemView::NoSelection
                && !(list->topLevelItem(0)->flags() & Qt::ItemIsEditable);
            if (!previewSeen) {
                failed = true;
                dialog->reject();
                return;
            }
            if (action == ManifestImportAction::CancelPreview) {
                cancelled = true;
                dialog->reject();
                return;
            }
            save->click();
        });
        elapsed.start();
        drive.start(10);
        button->click();
        drive.stop();
        if (diagnostic) *diagnostic = failureText;
        const bool common = configured && !expired && !failed;
        switch (action) {
        case ManifestImportAction::CancelBeforeRead:
            return common && cancelled && !submitted;
        case ManifestImportAction::CancelPreview:
            return common && cancelled && previewSeen;
        case ManifestImportAction::CancelUpdate:
            return common && cancelled && previewSeen && !confirmed;
        case ManifestImportAction::ExpectInvalidJson:
        case ManifestImportAction::ExpectReadFailure:
            return common && failureObserved && !previewSeen;
        case ManifestImportAction::ExpectSaveFailure:
            return common && saveFailed && previewSeen && confirmed;
        case ManifestImportAction::Accept:
            return common && submitted && previewSeen && confirmed && !saveFailed;
        }
        return false;
    }
    static bool writeFile(const QString &path, const QByteArray &bytes)
    {
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    }
    static DiscoveryDialog::ManifestParser manifestParser()
    {
        return [](const QByteArray &bytes, const QString &path, const AppDatabase::AutomationTool &source,
                  AppDatabase::AutomationTool *tool, QList<AppDatabase::ToolCommand> *commands, QString *error) {
            ManifestParser::Manifest parsed;
            if (!ManifestParser::parse(bytes, path, source.sshHost, &parsed, error,
                                       source.wslDistribution, source.wslUser, source.sshUser)) return false;
            *tool = parsed.tool;
            *commands = parsed.commands;
            return true;
        };
    }
    bool execSql(const QString &statement)
    {
        const QString name = QUuid::createUuid().toString();
        bool success = false;
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", name);
            sql.setDatabaseName(database_.databasePath());
            if (sql.open()) {
                QSqlQuery query(sql);
                success = query.exec(statement);
                if (!success) qWarning() << query.lastError();
            }
        }
        QSqlDatabase::removeDatabase(name);
        return success;
    }
    QJsonObject validState(const QString &id = "example-adapter") const
    {
        return {{"schema", "orchestrate-state/v1"}, {"tool_id", id}, {"result", "success"},
                {"summary", "中文状态"}, {"updated_at", "2026-09-29T10:00:00+08:00"}, {"current_date", "2026-09-29"}};
    }
    QJsonObject basic() const
    {
        return {{"schema", "orchestrate-tool/v1"}, {"id", "example-adapter"}, {"name", "Example"},
                {"target_type", "windows-local"}, {"state_path", "state/current.json"}, {"commands", QJsonArray()}};
    }
    AppDatabase::ToolCommand accountCommand() const
    {
        AppDatabase::ToolCommand command;
        command.name = QStringLiteral("切换账号");
        command.description = QStringLiteral("选择已登记账号，恢复其绑定的环境。");
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {"--helper-arguments", "--account={account}"};
        command.parameters = {
            QJsonObject{{"key", "current"}, {"label", QStringLiteral("当前账号")}, {"type", "readonly"}, {"state_key", "active_account"}},
            QJsonObject{{"key", "environment"}, {"label", QStringLiteral("绑定环境")}, {"type", "readonly"}, {"state_key", "environment.name"}},
            QJsonObject{{"key", "account"}, {"label", QStringLiteral("目标账号")}, {"type", "choice"}, {"required", true},
                {"options_state_key", "accounts"}, {"state_key", "active_account"}},
            QJsonObject{{"key", "note"}, {"label", QStringLiteral("备注")}, {"type", "string"}, {"state_key", "note"}}
        };
        return command;
    }
    QJsonObject accountState(const QString &active = "beta") const
    {
        auto state = validState();
        state["active_account"] = active;
        state["environment"] = QJsonObject{{"name", QStringLiteral("开发环境")}};
        state["note"] = "from state";
        state["accounts"] = QJsonArray{
            QJsonObject{{"value", "alpha"}, {"label", QStringLiteral("Alpha · 开发账号")}, {"description", QStringLiteral("绑定开发环境")}},
            QJsonObject{{"value", "beta"}, {"label", QStringLiteral("Beta · 测试账号")}, {"description", QStringLiteral("绑定测试环境")}}
        };
        return state;
    }
    bool parse(const QJsonObject &object, const QString &host = {})
    {
        AutomationPage page(&database_);
        AutomationPage::ParsedManifest manifest;
        QString error;
        const auto result = page.parseManifest(QJsonDocument(object).toJson(),
                                              host.isEmpty() ? QStringLiteral("D:/tools/example/orchestrate-tool.json")
                                                             : QStringLiteral("/orchestrate-tool.json"),
                                              host, &manifest, &error);
        if (!result) Q_ASSERT(!error.isEmpty());
        return result;
    }
private slots:
    void initTestCase()
    {
        TestSupport::loadSystemFont("msyh.ttc");
        TestSupport::loadSystemFont("msyhbd.ttc");
        QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
        QString error;
        QVERIFY2(database_.open(&error), qPrintable(error));
        QVERIFY(execSql("DELETE FROM automation_tools WHERE external_id IN ('wsl-identity-fixture', 'wsl-live-fixture', 'ssh-ui-fixture')"));
    }
    void documentedManifests()
    {
        AutomationPage page(&database_);
        const QDir root(QStringLiteral(ORCHESTRATE_SOURCE_DIR));
        for (const QString &relative : {QStringLiteral("docs/examples/tool-adapter/orchestrate-tool.json"),
                                       QStringLiteral("docs/examples/tool-adapter/orchestrate-tool.monitor.json"),
                                       QStringLiteral("docs/examples/tool-adapter/orchestrate-tool.ssh.json"),
                                       QStringLiteral("app/tools/scheduled-shutdown/orchestrate-tool.json")}) {
            QFile file(root.filePath(relative));
            QVERIFY(file.open(QIODevice::ReadOnly));
            AutomationPage::ParsedManifest manifest;
            QString error;
            const bool remote = relative.endsWith(QStringLiteral(".ssh.json"));
            const bool wsl = relative.endsWith(QStringLiteral(".monitor.json"));
            const QString sourcePath = remote || wsl ? QStringLiteral("/opt/orchestrate-example/tool.json")
                                                     : file.fileName();
            QVERIFY2(page.parseManifest(file.readAll(), sourcePath,
                                        remote ? QStringLiteral("example-host") : QString(), &manifest, &error,
                                        wsl ? QStringLiteral("Ubuntu") : QString(),
                                        wsl ? QStringLiteral("example-user") : QString(),
                                        remote ? QStringLiteral("example-user") : QString()), qPrintable(error));
            QVERIFY(!manifest.tool.externalId.isEmpty());
            if (relative.startsWith(QStringLiteral("docs/examples/tool-adapter/"))) {
                for (const auto &command : manifest.commands)
                    QVERIFY(!command.declarationId.isEmpty());
            }
        }
    }
    void registrationOpensManifestDialog()
    {
        AutomationPage page(&database_);
        auto *button = page.findChild<QPushButton *>("registerTool");
        QVERIFY(button);
        QCOMPARE(button->text(), QStringLiteral("接入工具"));
        QVERIFY(!button->menu());
        bool opened = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QCOMPARE(dialog->objectName(), QStringLiteral("toolDiscoveryDialog"));
            auto *target = dialog->findChild<QComboBox *>("directoryTarget");
            auto *path = dialog->findChild<QLineEdit *>("directoryPath");
            auto *group = dialog->findChild<QComboBox *>("toolGroup");
            auto *preview = dialog->findChild<QTreeWidget *>("discoveredCommands");
            auto *recommendation = dialog->findChild<QLabel *>("discoveryRecommendation");
            QVERIFY(target && path && group && preview && recommendation);
            QCOMPARE(target->count(), 3);
            for (int i = 0; i < 3; ++i)
                QCOMPARE(target->itemData(i).toString(),
                         QStringList({QStringLiteral("windows-local"), QStringLiteral("wsl"), QStringLiteral("ssh")}).at(i));
            QVERIFY(path->placeholderText().contains(QStringLiteral("声明")));
            QVERIFY(group->count() >= 1);
            QCOMPARE(group->itemData(0).toInt(), 0);
            QCOMPARE(preview->editTriggers(), QAbstractItemView::NoEditTriggers);
            QCOMPARE(preview->selectionMode(), QAbstractItemView::NoSelection);
            for (const char *name : {"toolSourceType", "discoveryEntry", "readCommandHelp",
                                     "customizeDiscovery", "addDiscoveredCommand", "discoveryHelp"})
                QVERIFY2(!dialog->findChild<QWidget *>(name), name);
            target->setCurrentIndex(target->findData(QStringLiteral("ssh")));
            auto *host = dialog->findChild<QComboBox *>("directoryHost");
            QVERIFY(host && host->isVisible());
            opened = true;
            dialog->reject();
        });
        button->click();
        QVERIFY(opened);
    }
    void sshConfigAndUsers()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkpath("conf.d"));
        const auto put = [&](const QString &name, const QByteArray &data) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(put("config", "# mock config only\nHost office other\n User alice\nInclude conf.d/*.conf\nHost * !blocked\n User fallback\nMatch exec \"DO-NOT-EXECUTE\"\n User unwanted\n"));
        QVERIFY(put("conf.d/01.conf", "Host gpu\n User=bob\nHost local-* !local-bad\n User carol\nHost blocked\n User david\nInclude config\n"));
        const auto config = SshConnection::Config::load(directory.filePath("config"));
        QCOMPARE(config.aliases, QStringList({"office", "other"}));
        // Included directives still supply user hints, but never picker entries.
        QCOMPARE(config.userHint("office"), QStringLiteral("alice"));
        QCOMPARE(config.userHint("gpu"), QStringLiteral("bob"));
        QCOMPARE(config.userHint("local-one"), QStringLiteral("carol"));
        QCOMPARE(config.userHint("local-bad"), QStringLiteral("fallback"));
        QCOMPARE(config.userHint("blocked"), QStringLiteral("david"));
        QVERIFY(!config.warnings.isEmpty()); // recursive include was bounded
        QCOMPARE(SshConnection::Config::words(QStringLiteral("\"C:\\Users\\Some Name\\.ssh\\parts.conf\" # comment")),
                 QStringList({QStringLiteral("C:\\Users\\Some Name\\.ssh\\parts.conf")}));
        QCOMPARE(SshConnection::Config::words(QStringLiteral("Host a b # comment")), QStringList({"Host", "a", "b"}));
        const auto args = SshConnection::arguments("office", "alice", "cat -- '/tool a' ");
        QCOMPARE(args[args.indexOf("-l") + 1], QStringLiteral("alice"));
        QCOMPARE(args.last(), QStringLiteral("cat -- '/tool a' "));
        QVERIFY(args.contains("StrictHostKeyChecking=yes"));
        QVERIFY(!SshConnection::arguments("office", {}, "true").contains("-l"));
        QVERIFY(!SshConnection::validHost("--help"));
        QVERIFY(!PosixRegistration::validUser("alice@host"));
        QCOMPARE(WslProcess::users("alice\nroot:x:0:0:root:/root:/bin/bash\nalice:x:1000:1000::/home/alice:/bin/bash\nbob:x:1001:1001::/home/bob:/bin/sh\nsvc:x:999:999::/:/usr/sbin/nologin\nnobody:x:65534:65534::/:/bin/sh\n"),
                 QStringList({"alice", "root", "bob"}));
    }
    void sshPickerOnlyListsDefaultConfigHosts()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto put = [&](const QString &name, const QByteArray &data) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(put("managed.conf", "Host gpu short\n User managed\n"));
        QVERIFY(put("config", "Include managed.conf\nHost jdcloud\n User alice\nHost bohrium\n User bob\nHost local-wsl\n User linux\nHost personal-host-with-a-long-name\n User owner\nHost * !excluded\n User fallback\n"));
        const auto config = SshConnection::Config::load(directory.filePath("config"));
        QCOMPARE(config.aliases, QStringList({"jdcloud", "bohrium", "local-wsl", "personal-host-with-a-long-name"}));
        QVERIFY(!config.aliases.contains("gpu")); // source, not name length, decides
        QVERIFY(!config.aliases.contains("short"));
        QCOMPARE(config.userHint("local-wsl"), QStringLiteral("linux"));
        QCOMPARE(config.userHint("gpu"), QStringLiteral("managed"));
        QCOMPARE(SshConnection::Config::load(directory.filePath("managed.conf")).aliases, QStringList({"gpu", "short"}));
    }
    void sshUserPersistence()
    {
        AutomationPage page(&database_);
        auto object = basic();
        object["target_type"] = "ssh";
        AutomationPage::ParsedManifest parsed;
        QString error;
        QVERIFY(page.parseManifest(QJsonDocument(object).toJson(), "/tool.json", "office", &parsed, &error, {}, {}, "alice"));
        QCOMPARE(parsed.tool.sshUser, QStringLiteral("alice"));
        QVERIFY(database_.saveAutomationTool(parsed.tool, {}, &parsed.tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(parsed.tool.id); });
        AppDatabase::AutomationTool saved;
        QVERIFY(page.findTool(parsed.tool.id, &saved));
        QCOMPARE(saved.sshUser, QStringLiteral("alice"));
        auto other = saved;
        other.sshUser = "bob";
        QVERIFY(!saved.sameExecutionTarget(other));
        QVERIFY(database_.updateAutomationTool(other));
        QVERIFY(page.findTool(other.id, &saved));
        QCOMPARE(saved.sshUser, QStringLiteral("bob"));
        page.service_->stateReadsInFlight_.insert(saved.id);
        page.loadToolDetails(saved.id);
        QCOMPARE(page.toolSource_->text(), QStringLiteral("SSH"));
        QVERIFY(!page.toolSource_->toolTip().contains("office"));
        QVERIFY(!page.toolSource_->toolTip().contains("/tool.json"));
        QVERIFY(!page.toolSource_->isHidden());
        TestSupport::loadSystemFont("msyh.ttc");
        QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
        page.resize(1100, 820);
        page.show();
        QVERIFY(page.grab().save(QCoreApplication::applicationDirPath() + "/compact-ssh-details.png"));
        bool informationVisible = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            QStringList values;
            for (auto *label : dialog->findChildren<QLabel *>()) values << label->text();
            informationVisible = dialog->objectName() == QStringLiteral("toolInformationDialog")
                && values.contains("office") && values.contains("bob") && values.contains("/tool.json");
            informationVisible = informationVisible && dialog->grab().save(
                QCoreApplication::applicationDirPath() + "/tool-information.png");
            dialog->accept();
        });
        page.showToolInformation(saved.id);
        QVERIFY(informationVisible);
        QVERIFY(!page.parseManifest(QJsonDocument(object).toJson(), "/tool.json", "office", &parsed, &error, {}, {}, "--root"));
    }
    void sshRegistrationRoundTrip()
    {
        TestSupport::loadSystemFont("msyh.ttc");
        QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString mock = directory.filePath("ssh.exe");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), mock));
        const QByteArray oldPath = qgetenv("PATH");
        const QByteArray oldLog = qgetenv("ORCHESTRATE_TEST_SSH_ARGV_LOG");
        const QString argvLog = directory.filePath("ssh-argv.jsonl");
        qputenv("PATH", QDir::toNativeSeparators(directory.path()).toUtf8() + ";" + oldPath);
        qputenv("ORCHESTRATE_TEST_SSH_ARGV_LOG", argvLog.toUtf8());
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", oldPath); });
        const auto restoreLog = qScopeGuard([&] { qputenv("ORCHESTRATE_TEST_SSH_ARGV_LOG", oldLog); });

        const QString initialRequest = QStringLiteral("~/声明 目录/工具 配置.任意扩展");
        const QString initialPath = QStringLiteral("/home/alice/声明 目录/工具 配置.任意扩展");
        const QString initialDirectory = QStringLiteral("/home/alice/声明 目录");
        const QString movedRequest = QStringLiteral("~/迁移 配置/另一 名称.declaration");
        const QString movedPath = QStringLiteral("/srv/迁移 配置/另一 名称.declaration");
        const QString movedDirectory = QStringLiteral("/srv/迁移 配置");
        const QString initialState = initialDirectory + QStringLiteral("/状态/current.json");
        const QString movedState = movedDirectory + QStringLiteral("/状态/current.json");

        int groupId = 0;
        QString error;
        QVERIFY(database_.addToolGroup(QStringLiteral("SSH 声明 分组"), &groupId, &error));
        const auto cleanupGroup = qScopeGuard([&] { database_.deleteToolGroup(groupId); });
        // The helper EXE below replaces SSH for this test; no server connection.
        AutomationPage page(&database_);
        QVERIFY(registerFromManifest(page, "ssh", "fixture.invalid", "alice", initialRequest, false, groupId));
        AppDatabase::AutomationTool tool;
        for (const auto &candidate : database_.automationTools())
            if (candidate.externalId == "ssh-ui-fixture") tool = candidate;
        QVERIFY(tool.id > 0);
        const auto cleanup = qScopeGuard([this, id = tool.id] { database_.deleteAutomationTool(id); });
        QCOMPARE(tool.sshHost, QStringLiteral("fixture.invalid"));
        QCOMPARE(tool.sshUser, QStringLiteral("alice"));
        QCOMPARE(tool.groupId, groupId);
        QCOMPARE(tool.registrationPath, initialPath);
        QCOMPARE(tool.workingDirectory, initialDirectory);
        QCOMPARE(tool.statePath, initialState);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 5000);
        QCOMPARE(page.service_->stateCache_.value(tool.id).value("summary").toString(), QStringLiteral("alice"));

        const auto originalCommands = database_.toolCommands(tool.id);
        QCOMPARE(originalCommands.size(), 1);
        const int commandRowId = originalCommands.first().id;
        const QString stableKey = originalCommands.first().stableKey;
        QCOMPARE(stableKey, QStringLiteral("id:probe"));
        QVERIFY(database_.setCommandNotificationPreference({ToolIdentity::fromTool(tool), stableKey}, true));
        const int toolCount = database_.automationTools().size();

        page.runCommand(page.commandList_->item(0));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
        QVERIFY(!page.service_->runRecords_.value(tool.id).failed);
        QVERIFY(page.service_->runRecords_.value(tool.id).output.contains("MOCK USER=alice"));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 5000);

        QVERIFY(registerFromManifest(page, "ssh", "fixture.invalid", "alice", movedRequest, true));
        QCOMPARE(database_.automationTools().size(), toolCount);
        QList<int> matchingTools;
        for (const auto &saved : database_.automationTools())
            if (saved.externalId == tool.externalId && saved.sameExecutionTarget(tool)) matchingTools.append(saved.id);
        QCOMPARE(matchingTools, QList<int>{tool.id});
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 5000);
        const auto verifyPreserved = [&](const QString &expectedPath, const QString &expectedState) {
            AppDatabase::AutomationTool current;
            QVERIFY(page.findTool(tool.id, &current));
            QCOMPARE(current.groupId, groupId);
            QCOMPARE(current.registrationPath, expectedPath);
            QCOMPARE(current.statePath, expectedState);
            QCOMPARE(current.sshUser, QStringLiteral("alice"));
            const auto commands = database_.toolCommands(tool.id);
            QCOMPARE(commands.size(), 1);
            QCOMPARE(commands.first().id, commandRowId);
            QCOMPARE(commands.first().stableKey, stableKey);
            QVERIFY(commands.first().notificationEnabled);
            bool reminder = false;
            QVERIFY(database_.commandNotificationPreference({ToolIdentity::fromTool(current), stableKey}, &reminder));
            QVERIFY(reminder);
        };
        verifyPreserved(movedPath, movedState);

        QTimer previewTimer;
        connect(&previewTimer, &QTimer::timeout, &page, [&] {
            if (auto *preview = page.findChild<QDialog *>("manifestUpdatePreview")) preview->accept();
        });
        previewTimer.start(10);
        page.reloadManifest();
        QTRY_VERIFY_WITH_TIMEOUT(!page.manifestReadsInFlight_.contains(tool.id), 5000);
        previewTimer.stop();
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 5000);
        QCOMPARE(page.commandList_->count(), 1);
        QVERIFY(page.commandHint_->text().contains(QStringLiteral("已重新读取")));
        verifyPreserved(movedPath, movedState);

        const auto target = [](const QString &path, const QString &workingDirectory) {
            AppDatabase::AutomationTool result;
            result.targetType = QStringLiteral("ssh");
            result.sshHost = QStringLiteral("fixture.invalid");
            result.sshUser = QStringLiteral("alice");
            result.registrationPath = path;
            result.workingDirectory = workingDirectory;
            return result;
        };
        const auto wrappedCat = [&](const QString &path, const QString &workingDirectory) {
            AppDatabase::ToolCommand command;
            command.executable = QStringLiteral("cat");
            command.arguments = {QStringLiteral("--"), path};
            return CommandLaunch::build(target(path, workingDirectory), command, command.arguments).arguments;
        };
        const auto plainCat = [](const QString &path) {
            return SshConnection::arguments(QStringLiteral("fixture.invalid"), QStringLiteral("alice"),
                QStringLiteral("cat -- %1").arg(CommandLaunch::posixQuote(path)));
        };
        AppDatabase::ToolCommand probe;
        probe.executable = QStringLiteral("probe");
        const QList<QStringList> preparations {
            ManifestTarget::launch(target(initialRequest, {})).arguments,
            ManifestTarget::launch(target(movedRequest, {})).arguments
        };
        const QList<QStringList> manifestReads {
            wrappedCat(initialPath, initialDirectory), wrappedCat(movedPath, movedDirectory),
            plainCat(initialPath), plainCat(movedPath)
        };
        const QList<QStringList> stateReads {plainCat(initialState), plainCat(movedState)};
        const QList<QStringList> commandRuns {
            CommandLaunch::build(target(initialPath, initialDirectory), probe, probe.arguments).arguments
        };
        QFile log(argvLog);
        QVERIFY(log.open(QIODevice::ReadOnly));
        int preparationCount = 0, manifestReadCount = 0, stateReadCount = 0, commandRunCount = 0;
        while (!log.atEnd()) {
            const QByteArray line = log.readLine().trimmed();
            if (line.isEmpty()) continue;
            const auto document = QJsonDocument::fromJson(line);
            QVERIFY(document.isArray());
            QStringList invocation;
            for (const auto &value : document.array()) invocation.append(value.toString());
            QVERIFY(!invocation.isEmpty());
            const auto arguments = invocation.mid(1);
            QVERIFY(!arguments.contains(QStringLiteral("--help")));
            QVERIFY(!arguments.join(QLatin1Char('\n')).contains(QStringLiteral("orchestrate-directory-v1")));
            if (preparations.contains(arguments)) ++preparationCount;
            else if (manifestReads.contains(arguments)) ++manifestReadCount;
            else if (stateReads.contains(arguments)) ++stateReadCount;
            else if (commandRuns.contains(arguments)) ++commandRunCount;
            else QFAIL(qPrintable(QStringLiteral("未允许的 SSH 进程：%1").arg(invocation.join(QStringLiteral(" | ")))));
        }
        QCOMPARE(preparationCount, 2);
        QCOMPARE(manifestReadCount, 3);
        QVERIFY(stateReadCount >= 4);
        QCOMPARE(commandRunCount, 1);
    }
    void manifestImportCancellationFailuresAndRollback()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("中文 声明.any-extension"));
        const QString invalidPath = directory.filePath(QStringLiteral("无效 声明.data"));
        const QString missingPath = directory.filePath(QStringLiteral("不存在 声明.json"));
        auto object = basic();
        object["id"] = "local-manifest-contract";
        object["name"] = QStringLiteral("原始工具");
        object["state_path"] = "";
        object["commands"] = QJsonArray{QJsonObject{{"id", "stable"}, {"name", QStringLiteral("原始命令")},
            {"executable", "fixture"}, {"arguments", QJsonArray{"original"}}}};
        QVERIFY(writeFile(path, QJsonDocument(object).toJson()));
        QVERIFY(writeFile(invalidPath, "{ definitely invalid JSON"));

        AutomationPage page(&database_);
        const int baseline = database_.automationTools().size();
        QString diagnostic;
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, path, false, -1,
                                      ManifestImportAction::CancelBeforeRead, &diagnostic), qPrintable(diagnostic));
        QCOMPARE(database_.automationTools().size(), baseline);
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, path, false, -1,
                                      ManifestImportAction::CancelPreview, &diagnostic), qPrintable(diagnostic));
        QCOMPARE(database_.automationTools().size(), baseline);
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, invalidPath, false, -1,
                                      ManifestImportAction::ExpectInvalidJson, &diagnostic), qPrintable(diagnostic));
        QVERIFY(diagnostic.contains(QStringLiteral("JSON")));
        QCOMPARE(database_.automationTools().size(), baseline);
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, missingPath, false, -1,
                                      ManifestImportAction::ExpectReadFailure, &diagnostic), qPrintable(diagnostic));
        QVERIFY(!diagnostic.isEmpty());
        QCOMPARE(database_.automationTools().size(), baseline);
        for (const auto &candidate : database_.automationTools())
            QVERIFY(candidate.externalId != QStringLiteral("local-manifest-contract"));

        QVERIFY(registerFromManifest(page, "windows-local", {}, {}, path));
        AppDatabase::AutomationTool originalTool;
        for (const auto &candidate : database_.automationTools())
            if (candidate.externalId == QStringLiteral("local-manifest-contract")) originalTool = candidate;
        QVERIFY(originalTool.id > 0);
        const auto cleanup = qScopeGuard([this, id = originalTool.id] { database_.deleteAutomationTool(id); });
        const auto originalCommands = database_.toolCommands(originalTool.id);
        QCOMPARE(originalCommands.size(), 1);
        const int afterFirstImport = database_.automationTools().size();
        const auto verifyOriginal = [&] {
            AppDatabase::AutomationTool current;
            QVERIFY(page.findTool(originalTool.id, &current));
            QCOMPARE(current.id, originalTool.id);
            QCOMPARE(current.externalId, originalTool.externalId);
            QCOMPARE(current.name, originalTool.name);
            QCOMPARE(current.description, originalTool.description);
            QCOMPARE(current.targetType, originalTool.targetType);
            QCOMPARE(current.registrationPath, originalTool.registrationPath);
            QCOMPARE(current.workingDirectory, originalTool.workingDirectory);
            QCOMPARE(current.statePath, originalTool.statePath);
            QCOMPARE(current.groupId, originalTool.groupId);
            QCOMPARE(current.customized, originalTool.customized);
            QCOMPARE(current.builtin, originalTool.builtin);
            const auto commands = database_.toolCommands(originalTool.id);
            QCOMPARE(commands.size(), originalCommands.size());
            for (int i = 0; i < commands.size(); ++i) {
                QCOMPARE(commands.at(i).id, originalCommands.at(i).id);
                QCOMPARE(commands.at(i).declarationId, originalCommands.at(i).declarationId);
                QCOMPARE(commands.at(i).stableKey, originalCommands.at(i).stableKey);
                QCOMPARE(commands.at(i).name, originalCommands.at(i).name);
                QCOMPARE(commands.at(i).executable, originalCommands.at(i).executable);
                QCOMPARE(commands.at(i).arguments, originalCommands.at(i).arguments);
                QCOMPARE(commands.at(i).enabled, originalCommands.at(i).enabled);
                QCOMPARE(commands.at(i).notificationEnabled, originalCommands.at(i).notificationEnabled);
            }
            QCOMPARE(database_.automationTools().size(), afterFirstImport);
        };

        auto updated = object;
        updated["name"] = QStringLiteral("不得落库的更新");
        auto commands = updated["commands"].toArray();
        auto first = commands.first().toObject();
        first["name"] = QStringLiteral("不得落库的命令名");
        commands[0] = first;
        commands.append(QJsonObject{{"id", "reject"}, {"name", "reject-contract"},
            {"executable", "fixture"}, {"arguments", QJsonArray{"rejected"}}});
        updated["commands"] = commands;
        QVERIFY(writeFile(path, QJsonDocument(updated).toJson()));
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, path, true, -1,
                                      ManifestImportAction::CancelUpdate, &diagnostic), qPrintable(diagnostic));
        verifyOriginal();

        QVERIFY(execSql("CREATE TRIGGER reject_manifest_contract BEFORE INSERT ON tool_commands "
                        "WHEN NEW.name = 'reject-contract' BEGIN "
                        "SELECT RAISE(ABORT, 'injected manifest write failure'); END"));
        const auto dropTrigger = qScopeGuard([&] { execSql("DROP TRIGGER IF EXISTS reject_manifest_contract"); });
        QVERIFY2(registerFromManifest(page, "windows-local", {}, {}, path, true, -1,
                                      ManifestImportAction::ExpectSaveFailure, &diagnostic), qPrintable(diagnostic));
        QVERIFY(diagnostic.contains(QStringLiteral("injected manifest write failure")));
        verifyOriginal();
        QCOMPARE(page.commandList_->count(), 1);
    }
    void manifestImportIgnoresStaleAsynchronousResults()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = [&](const QString &id) { return directory.filePath(id + QStringLiteral(".declaration")); };
        const auto manifest = [](const QString &id) {
            return QJsonObject{{"schema", "orchestrate-tool/v1"}, {"id", id}, {"name", id},
                {"target_type", "windows-local"}, {"state_path", ""},
                {"commands", QJsonArray{QJsonObject{{"id", "command"}, {"name", id + QStringLiteral(" 命令")},
                    {"executable", "fixture"}, {"arguments", QJsonArray{id}}}}}};
        };
        AppDatabase::AutomationTool initial;
        initial.targetType = QStringLiteral("windows-local");
        QList<QString> preparePaths;
        QList<ManifestTarget::Callback> prepareCallbacks;
        QList<QPair<QString, OptionsSource::RawCallback>> readCallbacks;
        const auto preparer = [&](QObject *, const AppDatabase::AutomationTool &request,
                                  ManifestTarget::Callback callback) {
            preparePaths.append(request.registrationPath);
            prepareCallbacks.append(std::move(callback));
        };
        const auto reader = [&](QObject *, const AppDatabase::AutomationTool &, const QString &path,
                                OptionsSource::RawCallback callback) {
            readCallbacks.append({path, std::move(callback)});
        };
        DiscoveryDialog dialog(initial, nullptr, manifestParser(), preparer, reader);
        dialog.show();
        auto *input = dialog.findChild<QLineEdit *>("directoryPath");
        auto *read = dialog.findChild<QPushButton *>("readToolDirectory");
        auto *preview = dialog.findChild<QTreeWidget *>("discoveredCommands");
        QVERIFY(input && read && preview);
        const auto prepared = [](const QString &path) {
            return QJsonObject{{"path", QDir::cleanPath(path)}, {"directory", QFileInfo(path).absolutePath()},
                               {"user", QString()}};
        };

        input->setText(path("old"));
        read->click();
        QCOMPARE(prepareCallbacks.size(), 1);
        input->setText(path("middle"));
        read->click();
        QCOMPARE(prepareCallbacks.size(), 2);
        prepareCallbacks.at(0)(true, prepared(path("old")), {});
        QCOMPARE(readCallbacks.size(), 0);
        QCOMPARE(input->text(), path("middle"));
        prepareCallbacks.at(1)(true, prepared(path("middle")), {});
        QCOMPARE(readCallbacks.size(), 1);
        QCOMPARE(readCallbacks.at(0).first, QDir::cleanPath(path("middle")));

        input->setText(path("newest"));
        read->click();
        QCOMPARE(prepareCallbacks.size(), 3);
        prepareCallbacks.at(2)(true, prepared(path("newest")), {});
        QCOMPARE(readCallbacks.size(), 2);
        QCOMPARE(readCallbacks.at(1).first, QDir::cleanPath(path("newest")));
        readCallbacks.at(1).second(true, QJsonDocument(manifest(QStringLiteral("newest"))).toJson(), {});
        QCOMPARE(preview->topLevelItemCount(), 1);
        QCOMPARE(dialog.configuredTool().externalId, QStringLiteral("newest"));
        readCallbacks.at(0).second(true, QJsonDocument(manifest(QStringLiteral("middle"))).toJson(), {});

        QCOMPARE(dialog.configuredTool().externalId, QStringLiteral("newest"));
        QCOMPARE(dialog.configuredTool().registrationPath, QDir::cleanPath(path("newest")));
        QCOMPARE(dialog.selected().size(), 1);
        QCOMPARE(dialog.selected().first().name, QStringLiteral("newest 命令"));
        QCOMPARE(dialog.selected().first().arguments, QStringList({QStringLiteral("newest")}));
        QCOMPARE(preview->topLevelItemCount(), 1);
        QCOMPARE(preview->topLevelItem(0)->text(0), QStringLiteral("newest 命令"));
        QCOMPARE(readCallbacks.size(), 2);
        QCOMPARE(preparePaths, QStringList({path("old"), path("middle"), path("newest")}));
        QVERIFY(dialog.error->isHidden());
        dialog.save->click();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(dialog.configuredTool().externalId, QStringLiteral("newest"));
    }
    void shutdownHasOnlyFourCommands()
    {
        QFile file(QStringLiteral(ORCHESTRATE_SOURCE_DIR) + "/app/tools/scheduled-shutdown/orchestrate-tool.json");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto commands = QJsonDocument::fromJson(file.readAll()).object().value("commands").toArray();
        QStringList names, actions, ownPopupActions;
        for (auto value : commands) {
            const auto command = value.toObject();
            names << command.value("name").toString();
            const auto args = command.value("arguments").toArray().toVariantList();
            actions << args.value(args.indexOf("-Action") + 1).toString();
            if (command.value("self_popup").toBool()) ownPopupActions << actions.last();
        }
        QCOMPARE(ownPopupActions, QStringList{"enable"});
        QCOMPARE(names, QStringList({QStringLiteral("开启定时关机"), QStringLiteral("关闭定时关机"),
                 QStringLiteral("设置弹窗时间"), QStringLiteral("设置弹窗持续时间")}));
        QCOMPARE(actions, QStringList({"enable", "disable", "set-time", "set-countdown"}));
    }
    void wslArgumentsAndDiscovery()
    {
        const QStringList payload {"", "中文 空格", "a\"b", "a'b", "$HOME", "$(touch x); & |", "line\nnext", "\\"};
        const auto args = WslProcess::arguments("Ubuntu", "alice", "/tmp/tool name", payload, "/tmp/工作 dir");
        QCOMPARE(args.mid(0, 8), QStringList({"--distribution", "Ubuntu", "--user", "alice", "--cd", "/tmp/工作 dir", "--exec", "/tmp/tool name"}));
        QCOMPARE(args.mid(8), payload);
        QCOMPARE(WslProcess::arguments("Ubuntu", {}, "cat").mid(0, 6),
                 QStringList({"--distribution", "Ubuntu", "--cd", "/", "--exec", "cat"}));
        QByteArray utf16 = QByteArray::fromHex("fffe");
        for (const auto c : QStringLiteral("Ubuntu-24.04\r\ndocker-desktop\r\n")) {
            utf16.append(char(c.unicode() & 255)); utf16.append(char(c.unicode() >> 8));
        }
        QCOMPARE(WslProcess::distributions(utf16), QStringList({"Ubuntu-24.04", "docker-desktop"}));
        QCOMPARE(WslProcess::distributions("Ubuntu\nUbuntu\n\n"), QStringList({"Ubuntu"}));
        QVERIFY(!WslProcess::validName("--exec"));
        QVERIFY(WslProcess::validDistribution("My Ubuntu 中文"));
        QCOMPARE(WslProcess::distributions(QStringLiteral("My Ubuntu 中文\r\n").toUtf8()), QStringList({QStringLiteral("My Ubuntu 中文")}));
    }
    void wslRegistrationIdentityAndPersistence()
    {
        AutomationPage page(&database_);
        auto object = basic();
        object["id"] = "wsl-identity-fixture";
        object["target_type"] = "wsl";
        const auto bytes = QJsonDocument(object).toJson();
        QList<AppDatabase::AutomationTool> fixtures;
        for (const auto &target : QList<QStringList>{{"Ubuntu", "alice"}, {"Ubuntu", "bob"}, {"Debian", "alice"}, {"", ""}}) {
            object["target_type"] = target.first().isEmpty() ? "windows-local" : "wsl";
            AutomationPage::ParsedManifest parsed;
            QString error;
            QVERIFY2(page.parseManifest(QJsonDocument(object).toJson(),
                target.first().isEmpty() ? "D:/tool/tool.json" : "/tool/tool.json", {}, &parsed, &error,
                target.first(), target.last()), qPrintable(error));
            QVERIFY(database_.saveAutomationTool(parsed.tool, {}, &parsed.tool.id));
            // Suppress external state I/O: this test only exercises registration identity.
            page.service_->stateReadsInFlight_.insert(parsed.tool.id);
            fixtures << parsed.tool;
        }
        const auto cleanup = qScopeGuard([&] { for (const auto &tool : fixtures) database_.deleteAutomationTool(tool.id); });
        for (int i = 0; i < fixtures.size(); ++i)
            for (int j = 0; j < fixtures.size(); ++j)
                QCOMPARE(fixtures[i].sameExecutionTarget(fixtures[j]), i == j);
        int aliceId = 0;
        for (const auto &tool : fixtures) {
            if (tool.wslDistribution == "Ubuntu" && tool.wslUser == "alice") {
                aliceId = tool.id;
                QVERIFY(database_.updateToolRefreshSettings(tool.id, true, "interval", 600, "09:00"));
            }
        }
        QVERIFY(aliceId > 0);
        // Reload the selected identity and preserve its stored settings.
        QTimer::singleShot(0, [] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (box) box->button(QMessageBox::Yes)->click();
            else if (auto *preview = qobject_cast<QDialog *>(QApplication::activeModalWidget()); preview && preview->objectName() == "manifestUpdatePreview") preview->accept();
        });
        AppDatabase::AutomationTool current;
        QVERIFY(page.findTool(aliceId, &current));
        page.finishManifestReload(current, bytes);
        AppDatabase::AutomationTool updated;
        QVERIFY(page.findTool(aliceId, &updated));
        QCOMPARE(updated.registrationPath, QStringLiteral("/tool/tool.json"));
        QCOMPARE(updated.wslUser, QStringLiteral("alice"));
        QVERIFY(updated.refreshEnabled);
        QCOMPARE(updated.refreshIntervalSeconds, 600);
        page.loadToolDetails(aliceId);
        QCOMPARE(page.toolSource_->text(), QStringLiteral("WSL"));
        QVERIFY(!page.toolSource_->toolTip().contains("/tool/tool.json"));
        QVERIFY(!page.toolSource_->isHidden());
        bool informationVisible = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            QStringList values;
            for (auto *label : dialog->findChildren<QLabel *>()) values << label->text();
            informationVisible = values.contains("Ubuntu") && values.contains("alice")
                && values.contains("/tool/tool.json");
            dialog->accept();
        });
        page.showToolInformation(aliceId);
        QVERIFY(informationVisible);

    }
    void wslAsyncCaptureIsBounded()
    {
        for (const auto &mode : {"--helper-state", "--helper-hang", "--helper-flood", "missing"}) {
            QObject context;
            auto *process = new QProcess;
            QPointer<QProcess> guard(process);
            process->setProgram(QString(mode) == "missing" ? "Z:/missing-wsl-fixture.exe" : QCoreApplication::applicationFilePath());
            process->setArguments({mode});
            int callbacks = 0;
            bool success = false;
            QString error;
            QByteArray bytes;
            WslProcess::capture(&context, {}, [&](bool ok, const QByteArray &output, const QString &message) {
                ++callbacks; success = ok; bytes = output; error = message;
            }, QString(mode) == "--helper-hang" ? 100 : 4000, process);
            QTRY_COMPARE_WITH_TIMEOUT(callbacks, 1, 5000);
            QTRY_VERIFY(guard.isNull());
            QTRY_VERIFY(context.children().isEmpty());
            QCOMPARE(success, QString(mode) == "--helper-state");
            if (success) QVERIFY(bytes.contains("orchestrate-state/v1"));
            else QVERIFY2(!error.isEmpty(), mode);
        }
    }
    void processCaptureCancelsWhenOwnerIsDestroyed_data()
    {
        QTest::addColumn<int>("ownerType");
        QTest::newRow("object") << 0;
        QTest::newRow("widget") << 1;
        QTest::newRow("dialog") << 2;
    }
    void processCaptureCancelsWhenOwnerIsDestroyed()
    {
        QFETCH(int, ownerType);
        QObject *owner = ownerType == 0 ? new QObject
            : ownerType == 1 ? static_cast<QObject *>(new QWidget) : new QDialog;
        auto *process = new QProcess;
        QPointer<QProcess> guard(process);
        process->setProgram(QCoreApplication::applicationFilePath());
        process->setArguments({"--helper-hang"});
        int callbacks = 0;
        ProcessCapture::capture(owner, process,
            [&](bool, const QByteArray &, const QString &) { ++callbacks; }, "fixture");
        QTRY_COMPARE(process->state(), QProcess::Running);
        delete owner;
        QVERIFY(guard.isNull());
        QCOMPARE(callbacks, 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(callbacks, 0);
    }
    void closeFormDuringRemoteStateRead()
    {
        QPointer<QProcess> process;
        int callbacks = 0;
        auto *form = new CommandForm(accountCommand(), [&](QObject *context, CommandForm::StateCallback callback) {
            process = new QProcess;
            process->setProgram(QCoreApplication::applicationFilePath());
            process->setArguments({"--helper-hang"});
            ProcessCapture::capture(context, process,
                [&, callback](bool success, const QByteArray &, const QString &error) {
                    ++callbacks;
                    callback(success, {}, error);
                }, "fixture");
        });
        form->show();
        QTRY_VERIFY(!process.isNull());
        QTRY_COMPARE(process->state(), QProcess::Running);
        form->reject();
        delete form;
        QVERIFY(process.isNull());
        QCOMPARE(callbacks, 0);
    }
    void closePageDuringStateRead()
    {
        auto *page = new AutomationPage(&database_);
        AppDatabase::AutomationTool tool;
        tool.id = 987654;
        tool.targetType = "wsl";
        auto *process = new QProcess;
        QPointer<QProcess> guard(process);
        process->setProgram(QCoreApplication::applicationFilePath());
        process->setArguments({"--helper-hang"});
        page->service_->startStateReadProcess(tool, process, 3000);
        QTRY_COMPARE(process->state(), QProcess::Running);
        delete page;
        QVERIFY(guard.isNull());
    }
    void wslLiveRoundTrip()
    {
        const QString distro = qEnvironmentVariable("ORCHESTRATE_TEST_WSL");
        if (distro.isEmpty()) QSKIP("Set ORCHESTRATE_TEST_WSL to the distribution name; only synthetic temporary files are touched.");
        TestSupport::loadSystemFont("msyh.ttc");
        TestSupport::loadSystemFont("segoeui.ttf");
        QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
        QByteArray output;
        QString error;
        const auto call = [&](const QString &executable, const QStringList &args, const QString &cwd = "/") {
            QEventLoop loop;
            bool success = false;
            WslProcess::capture(&loop, WslProcess::arguments(distro, {}, executable, args, cwd),
                [&](bool ok, const QByteArray &bytes, const QString &message) {
                    success = ok; output = bytes; error = message; loop.quit();
                });
            loop.exec();
            return success;
        };
        QVERIFY2(call("sh", {"-c", "mktemp -d \"$HOME/.orchestrate-wsl-test-XXXXXX\""}), qPrintable(error));
        const QString base = QString::fromUtf8(output).trimmed();
        QVERIFY(QRegularExpression(QStringLiteral("^/[^\r\n]+/\\.orchestrate-wsl-test-[A-Za-z0-9]{6}$")).match(base).hasMatch());
        // Exact freshly-created target is validated before any recursive cleanup.
        const auto cleanupFiles = qScopeGuard([&] { call("rm", {"-rf", "--", base}); });
        const QString directory = base + QStringLiteral("/中文 tool ' $;(test)");
        const QStringList payload {"", "中文 空格", "a\"b", "a'b", "$HOME", "$(touch nope); & |", "line\nnext", "\\", "--user"};
        auto object = basic();
        object["id"] = "wsl-live-fixture";
        object["target_type"] = "wsl";
        object["working_directory"] = "worker";
        QJsonArray arguments {"../run.py"};
        for (const auto &value : payload) arguments.append(value);
        object["commands"] = QJsonArray{QJsonObject{{"name", "Probe"}, {"executable", "python3"}, {"arguments", arguments}}};
        const QString declarationName = QStringLiteral("任意 声明.declaration");
        const QString writer = QString::fromLatin1(R"PY(import pathlib, sys
p = pathlib.Path(sys.argv[1])
(p / 'worker').mkdir(parents=True)
(p / 'state').mkdir()
(p / sys.argv[4]).write_text(sys.argv[2], encoding='utf-8')
(p / 'state' / 'current.json').write_text(sys.argv[3], encoding='utf-8')
(p / 'run.py').write_text("import os,sys,json\nprint(json.dumps({'cwd':os.getcwd(),'args':sys.argv[1:]},ensure_ascii=False))\n", encoding='utf-8')
)PY");
        auto liveState = accountState();
        liveState["tool_id"] = "wsl-live-fixture";
        QVERIFY2(call("python3", {"-c", writer, directory, QString::fromUtf8(QJsonDocument(object).toJson()),
                                  QString::fromUtf8(QJsonDocument(liveState).toJson()), declarationName}), qPrintable(error));
        const QString tildePath = QStringLiteral("~/") + base.section(QLatin1Char('/'), -1)
            + QStringLiteral("/中文 tool ' $;(test)/") + declarationName;
        QVERIFY2(call("id", {"-un"}), qPrintable(error));
        const auto user = QString::fromUtf8(output).trimmed();
        AutomationPage page(&database_);
        QVERIFY(registerFromManifest(page, "wsl", distro, {}, tildePath));
        AppDatabase::AutomationTool tool;
        for (const auto &candidate : database_.automationTools())
            if (candidate.externalId == "wsl-live-fixture") tool = candidate;
        QVERIFY(tool.id > 0);
        const auto cleanupTool = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        QCOMPARE(tool.wslDistribution, distro);
        QCOMPARE(tool.wslUser, user);
        QCOMPARE(tool.registrationPath, directory + "/" + declarationName);
        QCOMPARE(tool.workingDirectory, directory + "/worker");
        QCOMPARE(tool.statePath, directory + "/state/current.json");
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 35000);
        QVERIFY2(page.service_->stateErrors_.value(tool.id).isEmpty(), qPrintable(page.service_->stateErrors_.value(tool.id)));
        QCOMPARE(page.service_->stateCache_.value(tool.id).value("summary").toString(), QStringLiteral("中文状态"));
        {
            CommandForm form(accountCommand(), [tool](QObject *context, CommandForm::StateCallback callback) {
                ToolStateReader::read(context, tool, std::move(callback));
            });
            form.show();
            QTRY_VERIFY_WITH_TIMEOUT(form.findChild<QPushButton *>("primaryButton")->isEnabled(), 35000);
            QCOMPARE(form.values().value("account"), QStringLiteral("beta"));
            QCOMPARE(form.findChild<QLabel *>("contextValue_current")->text(), QStringLiteral("beta"));
            form.reject();
        }
        QCOMPARE(page.commandList_->count(), 1);
        page.resize(1100, 820);
        page.show();
        page.grab().save(QCoreApplication::applicationDirPath() + "/wsl-tool-details.png");
        page.runCommand(page.commandList_->item(0));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 35000);
        QVERIFY2(!page.service_->runRecords_.value(tool.id).failed, qPrintable(page.service_->runRecords_.value(tool.id).output));
        const auto probe = QJsonDocument::fromJson(page.service_->runRecords_.value(tool.id).output.trimmed().section(QLatin1Char('\n'), -1).toUtf8()).object();
        QCOMPARE(probe.value("cwd").toString(), directory + "/worker");
        QCOMPARE(probe.value("args").toArray(), QJsonArray::fromStringList(payload));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 35000);
        QTimer previewTimer;
        connect(&previewTimer, &QTimer::timeout, &page, [&] {
            if (auto *preview = page.findChild<QDialog *>("manifestUpdatePreview")) preview->accept();
        });
        previewTimer.start(10);
        page.reloadManifest();
        QTRY_VERIFY_WITH_TIMEOUT(!page.manifestReadsInFlight_.contains(tool.id), 35000);
        QCOMPARE(page.commandList_->count(), 1);
        QVERIFY(page.commandHint_->text().contains(QStringLiteral("已重新读取")));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 35000);
        // Missing files surface a failure; restoring the file allows a clean retry.
        QVERIFY2(call("mv", {"--", tool.statePath, tool.statePath + ".bak"}), qPrintable(error));
        page.service_->refreshStateForTool(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 35000);
        QVERIFY(!page.service_->stateErrors_.value(tool.id).isEmpty());
        QVERIFY2(call("mv", {"--", tool.statePath + ".bak", tool.statePath}), qPrintable(error));
        page.service_->refreshStateForTool(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 35000);
        QVERIFY(page.service_->stateErrors_.value(tool.id).isEmpty());
        QVERIFY2(call("python3", {"-c", "import pathlib,sys; assert not (pathlib.Path(sys.argv[1]) / 'worker' / 'nope').exists()", directory}), qPrintable(error));
    }
    void scalarIntegersKeepPrecision()
    {
        const auto state = QJsonDocument::fromJson(R"({"id":9007199254740993,"max":9223372036854775807,"min":-9223372036854775808})").object();
        QCOMPARE(CommandParameters::scalarText(state["id"]), QStringLiteral("9007199254740993"));
        QCOMPARE(CommandParameters::scalarText(state["max"]), QStringLiteral("9223372036854775807"));
        QCOMPARE(CommandParameters::scalarText(state["min"]), QStringLiteral("-9223372036854775808"));
        QCOMPARE(CommandParameters::scalarText(QJsonValue(1.25)), QStringLiteral("1.25"));
    }
    void staticStateChoiceKeepsValidSelectionOnRefresh()
    {
        AppDatabase::ToolCommand command;
        command.name = "State-backed static choice";
        command.parameters = QJsonArray{QJsonObject{{"key", "target"}, {"type", "choice"},
            {"state_key", "active"}, {"required", true}, {"options", QJsonArray{"alpha", "beta"}}}};
        CommandForm::StateCallback pending;
        CommandForm form(command, [&](QObject *, CommandForm::StateCallback callback) { pending = std::move(callback); });
        form.show();
        QTRY_VERIFY(bool(pending));
        pending(true, {{"active", "alpha"}}, {});
        QCOMPARE(form.values().value("target"), QStringLiteral("alpha"));
        form.findChild<QPushButton *>("commandStateRefresh")->click();
        pending(true, {{"active", "beta"}}, {});
        QCOMPARE(form.values().value("target"), QStringLiteral("alpha"));
    }
    void dynamicParameterContract()
    {
        auto object = basic();
        const auto command = accountCommand();
        object["commands"] = QJsonArray{QJsonObject{{"name", command.name}, {"executable", command.executable},
            {"arguments", QJsonArray::fromStringList(command.arguments)}, {"parameters", command.parameters}}};
        QVERIFY(parse(object));
        auto definition = command.parameters[2].toObject();
        const auto check = [&](const QJsonObject &parameter, bool expected) {
            auto candidate = object;
            auto item = candidate["commands"].toArray()[0].toObject();
            item["parameters"] = QJsonArray{parameter};
            candidate["commands"] = QJsonArray{item};
            return parse(candidate) == expected;
        };
        auto invalid = definition;
        invalid["options"] = QJsonArray{"static"};
        QVERIFY(check(invalid, false));
        for (const auto &path : QJsonArray{"", "accounts..all", ".accounts", "accounts.", true, 3}) {
            invalid = definition;
            invalid["options_state_key"] = path;
            QVERIFY(check(invalid, false));
        }
        invalid = definition;
        invalid["type"] = "string";
        QVERIFY(check(invalid, false));
        invalid = command.parameters[0].toObject();
        invalid.remove("state_key");
        QVERIFY(check(invalid, false));
        invalid = command.parameters[0].toObject();
        invalid["key"] = "account"; // readonly values cannot be interpolated into argv
        QVERIFY(check(invalid, false));
        invalid = {{"key", "static"}, {"type", "choice"}, {"options", QJsonArray{"safe", QJsonObject{{"value", true}, {"label", "yes"}}, 3}}};
        QVERIFY(check(invalid, true));
        QList<CommandParameters::Option> options;
        QString error;
        for (const auto &source : QJsonArray{QJsonValue(), "wrong", QJsonArray{"alpha"},
            QJsonArray{QJsonObject{{"value", "a"}}},
            QJsonArray{QJsonObject{{"value", "a"}, {"label", "A"}, {"description", true}}},
            QJsonArray{QJsonObject{{"value", "a"}, {"label", "A"}}, QJsonObject{{"value", "a"}, {"label", "Other"}}}}) {
            QVERIFY(!CommandParameters::readOptions(source, true, &options, &error));
            QVERIFY(options.isEmpty());
            QVERIFY(!error.isEmpty());
        }
        QJsonArray tooMany;
        for (int i = 0; i < 501; ++i) tooMany.append(QJsonObject{{"value", QString::number(i)}, {"label", "item"}});
        QVERIFY(!CommandParameters::readOptions(tooMany, true, &options, &error));
        QVERIFY(CommandParameters::readOptions(QJsonArray{}, true, &options, &error));
        QVERIFY(CommandParameters::readOptions(accountState()["accounts"], true, &options, &error));
        QCOMPARE(options.size(), 2);
        definition["default"] = "alpha";
        QVERIFY(CommandParameters::initialValue(definition, {}, true).isUndefined());
        QCOMPARE(CommandParameters::initialValue(definition, {{"active_account", QJsonValue()}}, true).type(), QJsonValue::Null);
    }
    void dynamicFormSnapshotAndValidation()
    {
        AutomationPage page(&database_); // inherit the real page's form styles
        CommandForm::StateCallback pending;
        int reads = 0;
        CommandForm form(accountCommand(), [&](QObject *, CommandForm::StateCallback callback) {
            ++reads;
            pending = std::move(callback);
        }, &page);
        form.show();
        auto *run = form.findChild<QPushButton *>("primaryButton");
        auto *refresh = form.findChild<QPushButton *>("commandStateRefresh");
        auto *combo = form.findChild<QComboBox *>("parameter_account");
        auto *note = form.findChild<QLineEdit *>("parameter_note");
        QVERIFY(run && refresh && combo && note);
        QTRY_COMPARE(reads, 1);
        QVERIFY(!run->isEnabled());
        QVERIFY(!combo->isEnabled());
        QVERIFY(!refresh->isEnabled());
        form.grab().save(QCoreApplication::applicationDirPath() + "/dynamic-loading.png");
        pending(true, accountState(), {});
        QCOMPARE(combo->currentData().toString(), QStringLiteral("beta"));
        QCOMPARE(note->text(), QStringLiteral("from state"));
        QCOMPARE(form.findChild<QLabel *>("contextValue_current")->text(), QStringLiteral("beta"));
        QCOMPARE(form.findChild<QLabel *>("contextValue_environment")->text(), QStringLiteral("开发环境"));
        QVERIFY(form.findChild<QLabel *>("choiceHint_account")->text().contains(QStringLiteral("测试环境")));
        QVERIFY(!form.values().contains("current"));
        QVERIFY(run->isEnabled());
        form.grab().save(QCoreApplication::applicationDirPath() + "/dynamic-ready.png");

        combo->setCurrentIndex(combo->findData("alpha"));
        note->selectAll();
        QTest::keyClicks(note, "my note");
        refresh->click();
        QCOMPARE(reads, 2);
        QVERIFY(!run->isEnabled());
        auto state = accountState();
        auto reordered = state["accounts"].toArray();
        reordered.prepend(QJsonObject{{"value", "gamma"}, {"label", "Gamma"}});
        state["accounts"] = reordered;
        state["note"] = "new state note";
        pending(true, state, {});
        QCOMPARE(combo->currentData().toString(), QStringLiteral("alpha"));
        QCOMPARE(note->text(), QStringLiteral("my note"));

        // Removing the selected option cannot silently switch to the first row.
        state["accounts"] = QJsonArray{QJsonObject{{"value", "gamma"}, {"label", "Gamma"}}};
        refresh->click();
        pending(true, state, {});
        QCOMPARE(combo->currentIndex(), -1);
        QVERIFY(form.findChild<QLabel *>("choiceHint_account")->text().contains(QStringLiteral("已失效")));
        form.grab().save(QCoreApplication::applicationDirPath() + "/dynamic-invalidated.png");
        run->click();
        QVERIFY(form.result() != QDialog::Accepted);
        QVERIFY(!form.findChild<QLabel *>("commandParameterError")->isHidden());
        combo->addItem("Injected", "not-in-snapshot");
        combo->setCurrentIndex(combo->count() - 1);
        run->click();
        QVERIFY(form.result() != QDialog::Accepted);
        combo->setCurrentIndex(combo->findData("gamma"));
        run->click();
        QCOMPARE(form.result(), int(QDialog::Accepted));
        QCOMPARE(form.values().value("account"), QStringLiteral("gamma"));
    }
    void dynamicFormFailureEmptyAndRecovery()
    {
        AutomationPage page(&database_);
        CommandForm::StateCallback pending;
        CommandForm form(accountCommand(), [&](QObject *, CommandForm::StateCallback callback) {
            pending = std::move(callback);
        }, &page);
        form.show();
        auto *run = form.findChild<QPushButton *>("primaryButton");
        auto *refresh = form.findChild<QPushButton *>("commandStateRefresh");
        auto *combo = form.findChild<QComboBox *>("parameter_account");
        QTRY_VERIFY(bool(pending));
        pending(true, accountState("gone"), {});
        QCOMPARE(combo->currentIndex(), -1);
        run->click();
        QVERIFY(form.result() != QDialog::Accepted);
        combo->setCurrentIndex(combo->findData("alpha"));
        refresh->click();
        pending(false, {}, QStringLiteral("连接失败，请重试"));
        QVERIFY(!run->isEnabled());
        QCOMPARE(combo->count(), 0);
        QCOMPARE(refresh->text(), QStringLiteral("重试"));
        form.grab().save(QCoreApplication::applicationDirPath() + "/dynamic-read-failed.png");
        refresh->click();
        pending(true, accountState(), {});
        QCOMPARE(combo->currentData().toString(), QStringLiteral("alpha"));
        QVERIFY(run->isEnabled());
        auto state = accountState();
        state["accounts"] = QJsonArray{};
        refresh->click();
        pending(true, state, {});
        QCOMPARE(combo->currentIndex(), -1);
        QVERIFY(!run->isEnabled());
        QCOMPARE(combo->placeholderText(), QStringLiteral("暂无可选项"));
        form.grab().save(QCoreApplication::applicationDirPath() + "/dynamic-empty.png");
        state["accounts"] = QJsonArray{QJsonObject{{"value", "a"}}};
        refresh->click();
        pending(true, state, {});
        QVERIFY(!run->isEnabled());
        QCOMPARE(combo->count(), 0);
        state = accountState();
        state["expires_at"] = "2026-09-29T10:00:01+08:00";
        refresh->click();
        pending(true, state, {});
        QVERIFY(!run->isEnabled());
        QVERIFY(form.findChild<QLabel *>("commandStateStatus")->text().contains(QStringLiteral("已过期")));
        refresh->click();
        pending(true, accountState(), {});
        QCOMPARE(combo->currentIndex(), -1); // the previously removed selection stays unset
        QVERIFY(run->isEnabled());
    }
    void staticChoiceAndRequiredFieldsStayCompatible()
    {
        AppDatabase::ToolCommand command;
        command.name = "Static";
        command.parameters = {
            QJsonObject{{"key", "mode"}, {"type", "choice"}, {"options", QJsonArray{"safe", "fast"}}},
            QJsonObject{{"key", "name"}, {"type", "string"}, {"required", true}},
            QJsonObject{{"key", "count"}, {"type", "integer"}, {"default", 3}},
            QJsonObject{{"key", "enabled"}, {"type", "boolean"}, {"default", true}, {"true_value", "--enabled"}}
        };
        bool read = false;
        CommandForm form(command, [&](QObject *, CommandForm::StateCallback) { read = true; });
        form.show();
        auto *run = form.findChild<QPushButton *>("primaryButton");
        QCOMPARE(form.values().value("mode"), QStringLiteral("safe"));
        run->click();
        QVERIFY(form.result() != QDialog::Accepted);
        form.findChild<QLineEdit *>("parameter_name")->setText(QStringLiteral(" 中文 "));
        run->click();
        QCOMPARE(form.result(), int(QDialog::Accepted));
        QCOMPARE(form.values().value("name"), QStringLiteral("中文"));
        QCOMPARE(form.values().value("count"), QStringLiteral("3"));
        QCOMPARE(form.values().value("enabled"), QStringLiteral("--enabled"));
        QVERIFY(!read);

        command.parameters = QJsonArray{QJsonObject{{"key", "mode"}, {"type", "choice"}, {"state_key", "selected"},
            {"options", QJsonArray{"safe", "fast"}}, {"required", true}, {"default", "safe"}}};
        CommandForm fromState(command, [](QObject *, CommandForm::StateCallback callback) {
            QTimer::singleShot(0, [callback] { callback(true, {{"selected", "missing"}}, {}); });
        });
        fromState.show();
        auto *combo = fromState.findChild<QComboBox *>("parameter_mode");
        QTRY_VERIFY(fromState.findChild<QPushButton *>("primaryButton")->isEnabled());
        QCOMPARE(combo->currentIndex(), -1);
        fromState.findChild<QPushButton *>("primaryButton")->click();
        QVERIFY(fromState.result() != QDialog::Accepted);

        // Optional dynamic choices can be cleared after selecting a real value.
        command.parameters = QJsonArray{QJsonObject{{"key", "account"}, {"type", "choice"},
            {"options_state_key", "accounts"}}};
        CommandForm optional(command, [this](QObject *, CommandForm::StateCallback callback) {
            callback(true, accountState(), {});
        });
        optional.show();
        auto *optionalCombo = optional.findChild<QComboBox *>("parameter_account");
        QTRY_VERIFY(optional.findChild<QPushButton *>("primaryButton")->isEnabled());
        optionalCombo->setCurrentIndex(optionalCombo->findData("alpha"));
        QCOMPARE(optional.values().value("account"), QStringLiteral("alpha"));
        optionalCombo->setCurrentIndex(optionalCombo->findData(QString()));
        optional.findChild<QPushButton *>("primaryButton")->click();
        QCOMPARE(optional.result(), int(QDialog::Accepted));
        QVERIFY(optional.values().value("account").isEmpty());
    }
    void sshFormReaderUsesRegisteredTarget()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), directory.filePath("ssh.exe")));
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", QDir::toNativeSeparators(directory.path()).toUtf8() + ";" + oldPath);
        const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); });
        AppDatabase::AutomationTool tool;
        tool.externalId = "ssh-ui-fixture";
        tool.targetType = "ssh";
        tool.sshHost = "fixture-only";
        tool.sshUser = "form-owner";
        tool.statePath = "/srv/tool's folder/current.json";
        CommandForm form(accountCommand(), [tool](QObject *context, CommandForm::StateCallback callback) {
            ToolStateReader::read(context, tool, std::move(callback));
        });
        form.show();
        auto *run = form.findChild<QPushButton *>("primaryButton");
        QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled(), 5000);
        QCOMPARE(form.values().value("account"), QStringLiteral("alpha"));
        form.reject();
        bool completed = false;
        QJsonObject received;
        ToolStateReader::read(&form, tool, [&](bool ok, const QJsonObject &state, const QString &) {
            completed = ok;
            received = state;
        });
        QTRY_VERIFY_WITH_TIMEOUT(completed, 5000);
        QCOMPARE(received["summary"].toString(), tool.sshUser);
        QCOMPARE(received["reader_command"].toString(), QStringLiteral("cat -- '/srv/tool'\"'\"'s folder/current.json'"));
    }
    void localFormRefreshAndCommandExecution()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("state.json");
        const auto write = [&](const QJsonObject &state) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
                && file.write(QJsonDocument(state).toJson()) > 0;
        };
        AppDatabase::AutomationTool tool;
        tool.externalId = "example-adapter";
        tool.name = "Form execution fixture";
        tool.targetType = "windows-local";
        tool.workingDirectory = directory.path();
        tool.statePath = path;
        const auto command = accountCommand();
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        const auto savedCommand = database_.toolCommands(tool.id).first();
        QCOMPARE(savedCommand.parameters, command.parameters);
        QVERIFY(database_.setCommandNotificationPreference(
            {ToolIdentity::fromTool(tool), savedCommand.stableKey}, true));
        QVERIFY(write(accountState("alpha")));
        AutomationPage page(&database_);
        QList<RunNotification> notifications;
        connect(page.service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                [&](const RunNotification &notification) { notifications.append(notification); });
        page.loadAll(tool.id);
        QTRY_COMPARE(page.service_->stateCache_.value(tool.id)["active_account"].toString(), QStringLiteral("alpha"));
        QVERIFY(write(accountState("beta")));
        bool cancelled = false, submitted = false, wrongDefault = false;
        QTimer drive;
        connect(&drive, &QTimer::timeout, &page, [&] {
            auto *form = dynamic_cast<CommandForm *>(page.findChild<QDialog *>("commandParametersDialog"));
            if (!form) return;
            auto *combo = form->findChild<QComboBox *>("parameter_account");
            auto *run = form->findChild<QPushButton *>("primaryButton");
            if (!run->isEnabled()) return;
            wrongDefault |= combo->currentData().toString() != QStringLiteral("beta");
            if (!cancelled) { cancelled = true; form->reject(); }
            else if (!submitted) { submitted = true; run->click(); }
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, &page, [&] {
            if (auto *dialog = page.findChild<QDialog *>("commandParametersDialog")) dialog->reject();
        });
        drive.start(10);
        deadline.start(5000);
        page.runCommand(page.commandList_->item(0));
        QVERIFY(cancelled);
        QVERIFY(!page.service_->runRecords_.contains(tool.id));
        QVERIFY(!page.service_->runCoordinator_->hasActiveRun(tool.id));
        QVERIFY(notifications.isEmpty());
        page.runCommand(page.commandList_->item(0));
        drive.stop();
        deadline.stop();
        QVERIFY(submitted);
        QVERIFY(!wrongDefault);
        // The confirmed run retains its creation-time reminder snapshot even
        // though the persisted preference changes before process completion.
        QVERIFY(database_.setCommandNotificationPreference(
            {ToolIdentity::fromTool(tool), savedCommand.stableKey}, false));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(notifications.size(), 1, 5000);
        QCOMPARE(notifications.first().outcome, RunOutcomeKind::Succeeded);
        QVERIFY2(!page.service_->runRecords_.value(tool.id).failed, qPrintable(page.service_->runRecords_.value(tool.id).output));
        const auto output = QString(page.service_->runRecords_.value(tool.id).output).replace("\r\n", "\n");
        QCOMPARE(QJsonDocument::fromJson(output.trimmed().section(QLatin1Char('\n'), -1).toUtf8()).array(), QJsonArray{"--account=beta"});

        // The local reader dispatches asynchronously, validates ownership and
        // ignores completions after its owning form/request has been closed.
        bool returned = false, ok = false;
        ToolStateReader::readLocal(&page, tool, [&](bool success, const QJsonObject &, const QString &) {
            returned = true; ok = success;
        });
        QVERIFY(!returned);
        QTRY_VERIFY(returned);
        QVERIFY(ok);
        QVERIFY(write(validState("wrong-tool")));
        returned = false;
        ToolStateReader::readLocal(&page, tool, [&](bool success, const QJsonObject &, const QString &) {
            returned = true; ok = success;
        });
        QTRY_VERIFY(returned);
        QVERIFY(!ok);
        auto *owner = new QObject;
        bool afterClose = false;
        ToolStateReader::readLocal(owner, tool, [&](bool, const QJsonObject &, const QString &) { afterClose = true; });
        delete owner;
        QTest::qWait(50);
        QVERIFY(!afterClose);
    }
    void highRiskCancellationCreatesNoRunOrNotification()
    {
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("high-risk-cancel-fixture");
        tool.name = QStringLiteral("High risk cancellation");
        tool.targetType = QStringLiteral("windows-local");
        tool.workingDirectory = QCoreApplication::applicationDirPath();
        AppDatabase::ToolCommand command;
        command.declarationId = QStringLiteral("risk");
        command.name = QStringLiteral("危险操作");
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {QStringLiteral("--helper-success")};
        command.highRisk = true;
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        command = database_.toolCommands(tool.id).first();
        QVERIFY(database_.setCommandNotificationPreference(
            {ToolIdentity::fromTool(tool), command.stableKey}, true));
        QList<RunNotification> notifications;
        connect(page.service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                [&](const RunNotification &value) { notifications.append(value); });
        page.loadAll(tool.id);

        bool declined = false;
        QTimer drive;
        connect(&drive, &QTimer::timeout, &page, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box || box->windowTitle() != QStringLiteral("高风险命令")) return;
            declined = true;
            drive.stop();
            box->button(QMessageBox::No)->click();
        });
        drive.start(5);
        page.runCommand(page.commandList_->item(0));
        drive.stop();
        QVERIFY(declined);
        QVERIFY(!page.service_->runCoordinator_->hasActiveRun(tool.id));
        QVERIFY(page.service_->activeRuns_.isEmpty());
        QVERIFY(page.service_->runningProcesses_.isEmpty());
        QVERIFY(!page.service_->runRecords_.contains(tool.id));
        QVERIFY(notifications.isEmpty());
    }

    void commandNotificationsUseActualProcessResultsAndUnavailableFallback()
    {
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("process-result-fixture");
        tool.name = QStringLiteral("Process result fixture");
        tool.targetType = QStringLiteral("windows-local");
        tool.workingDirectory = QCoreApplication::applicationDirPath();
        AppDatabase::ToolCommand command;
        command.declarationId = QStringLiteral("result");
        command.name = QStringLiteral("实际结果");
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {QStringLiteral("--helper-success")};
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        command = database_.toolCommands(tool.id).first();
        QVERIFY(database_.setCommandNotificationPreference(
            {ToolIdentity::fromTool(tool), command.stableKey}, true));

        QList<RunNotification> notifications;
        connect(page.service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                [&](const RunNotification &value) { notifications.append(value); });
        DesktopNotificationService unavailable;
        connect(&page, &AutomationPage::desktopNotificationRequested, this,
                [&](const RunNotification &value) {
            if (unavailable.dispatch(value) == NotificationDispatchStatus::Unavailable)
                page.reportNotificationUnavailable();
        });

        const auto runCurrent = [&](RunOutcomeKind expected) {
            const int previous = notifications.size();
            page.loadAll(tool.id);
            page.runCommand(page.commandList_->item(0));
            QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
            QTRY_COMPARE_WITH_TIMEOUT(notifications.size(), previous + 1, 5000);
            QCOMPARE(notifications.last().outcome, expected);
            QCOMPARE(notifications.last().toolName, tool.name);
            QCOMPARE(notifications.last().commandName, command.name);
            QVERIFY(!page.service_->runCoordinator_->hasActiveRun(tool.id));
            QVERIFY(!page.hasRunningCommands());
        };
        runCurrent(RunOutcomeKind::Succeeded);
        QVERIFY(!page.notificationStatus_->isHidden());
        QVERIFY(page.notificationStatus_->text().contains(QStringLiteral("真实运行结果")));
        page.reportNotificationUnavailable();
        page.reportNotificationUnavailable();
        QVERIFY(page.notificationUnavailableExplained_);

        command = database_.toolCommands(tool.id).first();
        command.arguments = {QStringLiteral("--helper-exit-7")};
        QVERIFY(database_.saveAutomationTool(tool, {command}, nullptr));
        runCurrent(RunOutcomeKind::Failed);
        QVERIFY(page.service_->runRecords_.value(tool.id).failed);
        QVERIFY(page.service_->runRecords_.value(tool.id).status.contains(QStringLiteral("7")));

        command = database_.toolCommands(tool.id).first();
        command.arguments = {QStringLiteral("--helper-crash")};
        QVERIFY(database_.saveAutomationTool(tool, {command}, nullptr));
        runCurrent(RunOutcomeKind::Failed);
        QVERIFY(page.service_->runRecords_.value(tool.id).failed);

        command = database_.toolCommands(tool.id).first();
        command.executable = QStringLiteral("Z:/missing-orchestrate-process.exe");
        QVERIFY(database_.saveAutomationTool(tool, {command}, nullptr));
        runCurrent(RunOutcomeKind::Failed);
        QCOMPARE(page.service_->runRecords_.value(tool.id).status, QStringLiteral("启动失败"));

        command = database_.toolCommands(tool.id).first();
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {QStringLiteral("--helper-success")};
        command.selfPopup = true;
        QVERIFY(database_.saveAutomationTool(tool, {command}, nullptr));
        page.loadAll(tool.id);
        const int beforePopup = notifications.size();
        page.runCommand(page.commandList_->item(0));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
        QTest::qWait(40);
        QCOMPARE(notifications.size(), beforePopup);
        QVERIFY(!page.service_->runRecords_.value(tool.id).failed);
        QVERIFY(!database_.toolCommands(tool.id).first().notificationEnabled);
    }

    void controlDuringBackgroundDoesNotReplaceRun()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QJsonObject control{{"id", "cancel"}, {"control", true}, {"name", "Cancel"},
                            {"executable", QCoreApplication::applicationFilePath()},
                            {"arguments", QJsonArray{"--helper-control"}}};
        ManifestParser::Manifest manifest;
        QString error;
        auto parse = [&] {
            QJsonObject data{{"schema", "orchestrate-tool/v1"}, {"id", "control-fixture"},
                             {"name", "Controls"}, {"target_type", "windows-local"},
                             {"state_path", "state.json"}, {"commands", QJsonArray{control}}};
            return ManifestParser::parse(QJsonDocument(data).toJson(), directory.filePath("tool.json"), {},
                                         &manifest, &error);
        };
        QVERIFY2(parse(), qPrintable(error));
        auto task = manifest.commands.first();
        task.control = false;
        task.background = true;
        task.declarationId = "work";
        task.name = "Work";
        task.arguments = {"--helper-success"};
        auto tool = manifest.tool;
        auto rejected = manifest.commands.first();
        rejected.name = "Rejected";
        rejected.declarationId = "rejected";
        rejected.arguments = {"--helper-exit-7"};
        QVERIFY(database_.saveAutomationTool(tool, {task, manifest.commands.first(), rejected}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        const auto commands = database_.toolCommands(tool.id);
        QCOMPARE(commands.size(), 3);
        QVERIFY(commands.at(1).control && commands.last().control);
        for (const QString key : {"interactive", "background"}) {
            control[key] = true;
            QVERIFY(!parse());
            control.remove(key);
        }
        control["control"] = "true";
        QVERIFY(!parse());
        AutomationPage page(&database_);
        page.loadAll(tool.id);
        auto *service = page.service_;
        page.runCommand(page.commandList_->item(0));
        const RunId first = service->activeRuns_.value(tool.id);
        QVERIFY(first.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(!service->runningProcesses_.contains(tool.id), 5000);
        QVERIFY(!service->canRun(tool.id, commands.first()));
        QVERIFY(service->canRun(tool.id, commands.last()));
        page.runCommand(page.commandList_->item(2));
        QTRY_VERIFY_WITH_TIMEOUT(service->canRun(tool.id, commands.at(1)), 5000);
        QVERIFY(service->records().value(tool.id).output.contains(QStringLiteral("退出码 7")));
        QVERIFY(service->records().value(tool.id).running);
        QCOMPARE(service->activeRun(tool.id), first);
        page.runCommand(page.commandList_->item(1));
        QVERIFY(!service->canRun(tool.id, commands.last()));
        QTRY_VERIFY_WITH_TIMEOUT(service->canRun(tool.id, commands.last()), 5000);
        QCOMPARE(service->activeRuns_.value(tool.id), first);
        QCOMPARE(service->records().value(tool.id).title, task.name);
        QVERIFY(service->records().value(tool.id).output.contains("controlled " + first.toString()));
        QVERIFY(service->records().value(tool.id).running);
        auto state = validState(tool.externalId);
        state["orchestrate_run"] = QJsonObject{{"run_id", first.toString()}, {"command_id", commands.first().stableKey}};
        state["result"] = "failure";
        state["cancelled"] = true;
        QVERIFY(writeFile(tool.statePath, QJsonDocument(state).toJson()));
        service->refreshStateForTool(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(!service->busy(tool.id), 6000);
        QVERIFY(!service->records().value(tool.id).failed);
        QCOMPARE(service->records().value(tool.id).status, QStringLiteral("已取消"));
        QCOMPARE(ToolState::displayResult(state), QStringLiteral("cancelled"));
    }

    void backgroundPageUsesMatchingStateAndStopsAtDestruction()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString statePath = directory.filePath(QStringLiteral("state.json"));
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("background-page-fixture");
        tool.name = QStringLiteral("Background page fixture");
        tool.targetType = QStringLiteral("windows-local");
        tool.workingDirectory = directory.path();
        tool.statePath = statePath;
        AppDatabase::ToolCommand command;
        command.declarationId = QStringLiteral("work");
        command.name = QStringLiteral("后台工作");
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {QStringLiteral("--helper-success")};
        command.background = true;
        command.backgroundTimeoutSeconds = 10;
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        command = database_.toolCommands(tool.id).first();
        const CommandIdentity identity {ToolIdentity::fromTool(tool), command.stableKey};
        QVERIFY(database_.setCommandNotificationPreference(identity, true));

        QList<RunNotification> notifications;
        const auto observeNotifications = [this, &notifications](AutomationPage *page) {
            connect(page->service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                    [&](const RunNotification &value) { notifications.append(value); });
        };
        auto page = std::make_unique<AutomationPage>(&database_);
        observeNotifications(page.get());
        page->loadAll(tool.id);
        page->runCommand(page->commandList_->item(0));
        QVERIFY(page->service_->activeRuns_.contains(tool.id));
        const RunId first = page->service_->activeRuns_.value(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(
            page->service_->runRecords_.value(tool.id).status.contains(QStringLiteral("等待本次任务结果")), 5000);
        QVERIFY(page->service_->runCoordinator_->hasActiveRun(tool.id));
        QVERIFY(page->hasRunningCommands());

        auto observed = validState(tool.externalId);
        observed["result"] = QStringLiteral("running");
        observed["orchestrate_run"] = QJsonObject{{"run_id", "another-run"},
                                                  {"command_id", command.stableKey}};
        QVERIFY(writeFile(statePath, QJsonDocument(observed).toJson()));
        page->service_->refreshStateForTool(tool.id);
        QTRY_COMPARE_WITH_TIMEOUT(page->service_->stateCache_.value(tool.id)
            .value("orchestrate_run").toObject().value("run_id").toString(),
            QStringLiteral("another-run"), 5000);
        QVERIFY(notifications.isEmpty());
        QVERIFY(page->service_->runCoordinator_->hasActiveRun(tool.id));
        QVERIFY(database_.setCommandNotificationPreference(identity, false));

        bool editWarning = false;
        QTimer::singleShot(0, this, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            editWarning = box->text().contains(QStringLiteral("等待最终结果"));
            box->accept();
        });
        QVERIFY(!page->canEditTool(tool.id));
        QVERIFY(editWarning);

        observed["orchestrate_run"] = QJsonObject{{"run_id", first.toString()},
                                                  {"command_id", command.stableKey}};
        observed["result"] = QStringLiteral("running");
        QVERIFY(writeFile(statePath, QJsonDocument(observed).toJson()));
        page->service_->refreshStateForTool(tool.id);
        QTRY_COMPARE_WITH_TIMEOUT(page->service_->stateCache_.value(tool.id).value("result").toString(),
                                  QStringLiteral("running"), 5000);
        QVERIFY(notifications.isEmpty());
        QVERIFY(page->service_->runCoordinator_->hasActiveRun(tool.id));

        // Hiding the page (the tray path uses the same retained page object)
        // does not cancel observation or change the notification snapshot.
        page->hide();
        observed["result"] = QStringLiteral("success");
        observed["summary"] = QStringLiteral("敏感摘要不得进入通知");
        QVERIFY(writeFile(statePath, QJsonDocument(observed).toJson()));
        page->service_->refreshStateForTool(tool.id);
        QTRY_COMPARE_WITH_TIMEOUT(notifications.size(), 1, 5000);
        QCOMPARE(notifications.first().outcome, RunOutcomeKind::Succeeded);
        QCOMPARE(notifications.first().id, first);
        QVERIFY(!page->service_->runCoordinator_->hasActiveRun(tool.id));
        QVERIFY(!page->service_->runRecords_.value(tool.id).running);
        QVERIFY(!page->service_->runRecords_.value(tool.id).failed);

        page->service_->refreshStateForTool(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(!page->service_->stateReadsInFlight_.contains(tool.id), 5000);
        QTest::qWait(40);
        QCOMPARE(notifications.size(), 1);

        QVERIFY(database_.setCommandNotificationPreference(identity, true));
        page->loadAll(tool.id);
        page->runCommand(page->commandList_->item(0));
        const RunId second = page->service_->activeRuns_.value(tool.id);
        QVERIFY(second.isValid() && second != first);
        QTRY_VERIFY_WITH_TIMEOUT(
            page->service_->runRecords_.value(tool.id).status.contains(QStringLiteral("等待本次任务结果")), 5000);
        observed["result"] = QStringLiteral("failure");
        observed["orchestrate_run"] = QJsonObject{{"run_id", second.toString()},
                                                  {"command_id", command.stableKey}};
        QVERIFY(writeFile(statePath, QJsonDocument(observed).toJson()));
        page->service_->refreshStateForTool(tool.id);
        QTRY_COMPARE_WITH_TIMEOUT(notifications.size(), 2, 5000);
        QCOMPARE(notifications.last().outcome, RunOutcomeKind::Failed);
        QVERIFY(page->service_->runRecords_.value(tool.id).failed);
        QVERIFY(!page->hasRunningCommands());

        page->loadAll(tool.id);
        page->runCommand(page->commandList_->item(0));
        const RunId abandoned = page->service_->activeRuns_.value(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(
            page->service_->runRecords_.value(tool.id).status.contains(QStringLiteral("等待本次任务结果")), 5000);
        page.reset();
        observed["result"] = QStringLiteral("success");
        observed["orchestrate_run"] = QJsonObject{{"run_id", abandoned.toString()},
                                                  {"command_id", command.stableKey}};
        QVERIFY(writeFile(statePath, QJsonDocument(observed).toJson()));

        auto replacement = std::make_unique<AutomationPage>(&database_);
        observeNotifications(replacement.get());
        replacement->loadAll(tool.id);
        QTRY_VERIFY_WITH_TIMEOUT(!replacement->service_->stateReadsInFlight_.contains(tool.id), 5000);
        QTest::qWait(50);
        QVERIFY(!replacement->hasRunningCommands());
        QCOMPARE(notifications.size(), 2);
    }

    void windowsAdapterBackgroundEndToEnd()
    {
#ifndef Q_OS_WIN
        QSKIP("The documented Windows adapter end-to-end run requires Windows.");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString sourceRoot = QStringLiteral(ORCHESTRATE_SOURCE_DIR);
        const QString adapter = directory.filePath(QStringLiteral("adapter.py"));
        QVERIFY(QFile::copy(sourceRoot + QStringLiteral("/docs/examples/tool-adapter/adapter.py"), adapter));
        QFile declaration(sourceRoot + QStringLiteral("/docs/examples/tool-adapter/orchestrate-tool.json"));
        QVERIFY(declaration.open(QIODevice::ReadOnly));
        auto object = QJsonDocument::fromJson(declaration.readAll()).object();
        object["environment"] = QJsonObject{
            {"ORCHESTRATE_RUN_ID", "declaration-must-not-win"},
            {"ORCHESTRATE_COMMAND_ID", "declaration-must-not-win"},
            {"ORCHESTRATE_TEST_SECRET", "must-not-appear-in-state"},
        };
        auto declaredCommands = object["commands"].toArray();
        for (int index = 0; index < declaredCommands.size(); ++index) {
            auto command = declaredCommands.at(index).toObject();
            command["executable"] = QStringLiteral(ORCHESTRATE_PYTHON_EXECUTABLE);
            declaredCommands[index] = command;
        }
        object["commands"] = declaredCommands;
        const QString declarationPath = directory.filePath(QStringLiteral("中文 任意名称.fixture"));
        QVERIFY(writeFile(declarationPath, QJsonDocument(object).toJson()));

        ManifestParser::Manifest manifest;
        QString error;
        QVERIFY2(ManifestParser::parse(QJsonDocument(object).toJson(), declarationPath, {},
                                       &manifest, &error), qPrintable(error));
        int toolId = 0;
        QVERIFY2(ManifestParser::save(database_, 0, manifest, &toolId, &error), qPrintable(error));
        QVERIFY(toolId > 0);
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(toolId); });
        AppDatabase::AutomationTool tool;
        for (const auto &candidate : database_.automationTools())
            if (candidate.id == toolId) tool = candidate;
        QCOMPARE(tool.id, toolId);

        AutomationPage page(&database_);
        QList<RunNotification> notifications;
        connect(page.service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                [&](const RunNotification &value) { notifications.append(value); });
        struct Case {
            QString declarationId;
            QString result;
            RunOutcomeKind outcome;
        };
        const QList<Case> cases {
            {QStringLiteral("background-success"), QStringLiteral("success"), RunOutcomeKind::Succeeded},
            {QStringLiteral("background-failure"), QStringLiteral("failure"), RunOutcomeKind::Failed},
        };
        for (const auto &item : cases) {
            const auto commands = database_.toolCommands(toolId);
            int commandIndex = -1;
            for (int index = 0; index < commands.size(); ++index)
                if (commands.at(index).declarationId == item.declarationId) commandIndex = index;
            QVERIFY(commandIndex >= 0);
            const auto command = commands.at(commandIndex);
            QCOMPARE(command.stableKey, QStringLiteral("id:") + item.declarationId);
            QVERIFY(command.background);
            QVERIFY(database_.setCommandNotificationPreference(
                {ToolIdentity::fromTool(tool), command.stableKey}, true));

            page.loadAll(toolId);
            QCOMPARE(page.commandList_->count(), commands.size());
            const int previousNotifications = notifications.size();
            page.runCommand(page.commandList_->item(commandIndex));
            const RunId runId = page.service_->activeRuns_.value(toolId);
            QVERIFY(runId.isValid());
            QTRY_COMPARE_WITH_TIMEOUT(notifications.size(), previousNotifications + 1, 15000);
            QCOMPARE(notifications.last().id, runId);
            QCOMPARE(notifications.last().outcome, item.outcome);
            QCOMPARE(notifications.last().toolName, tool.name);
            QCOMPARE(notifications.last().commandName, command.name);

            const auto state = page.service_->stateCache_.value(toolId);
            const auto association = state.value("orchestrate_run").toObject();
            if (association.value("run_id").toString() != runId.toString())
                qWarning().noquote() << command.stableKey << page.service_->runRecords_.value(toolId).output;
            QCOMPARE(association.value("run_id").toString(), runId.toString());
            QCOMPARE(association.value("command_id").toString(), command.stableKey);
            QCOMPARE(state.value("result").toString(), item.result);
            QVERIFY(!QString::fromUtf8(QJsonDocument(state).toJson()).contains("must-not-appear-in-state"));
            QVERIFY(!page.service_->runRecords_.value(toolId).running);
            QCOMPARE(page.service_->runRecords_.value(toolId).failed, item.outcome == RunOutcomeKind::Failed);
            QVERIFY(!page.service_->runCoordinator_->hasActiveRun(toolId));

            // Re-reading the same terminal snapshot must not emit a second notification.
            page.service_->refreshStateForTool(toolId);
            QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(toolId), 5000);
            QCOMPARE(notifications.size(), previousNotifications + 1);
        }
#endif
    }

    void reloadCancellationAndSaveFailureRestoreTheCommandHint()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("reload.json"));
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("reload-hint-fixture");
        tool.name = QStringLiteral("Reload hint fixture");
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = path;
        AppDatabase::ToolCommand original;
        original.declarationId = QStringLiteral("original");
        original.name = QStringLiteral("Original");
        original.executable = QStringLiteral("fixture");
        QVERIFY(database_.saveAutomationTool(tool, {original}, &tool.id));
        const auto cleanupTool = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        AutomationPage page(&database_);
        page.loadAll(tool.id);
        QJsonObject object{{"schema", "orchestrate-tool/v1"}, {"id", tool.externalId},
            {"name", tool.name}, {"target_type", "windows-local"},
            {"commands", QJsonArray{QJsonObject{{"id", "original"}, {"name", "Canceled"},
                {"executable", "fixture"}}}}};
        const QByteArray bytes = QJsonDocument(object).toJson();
        QTimer::singleShot(0, &page, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        page.finishManifestReload(tool, bytes);
        QCOMPARE(page.commandHint_->text(), QStringLiteral("双击命令即可运行"));
        QVERIFY(!page.commandHint_->text().contains(QStringLiteral("正在重新读取")));

        object["commands"] = QJsonArray{QJsonObject{{"id", "original"}, {"name", "reject-reload"},
            {"executable", "fixture"}}};
        QVERIFY(execSql("CREATE TRIGGER reject_reload_hint BEFORE INSERT ON tool_commands "
                        "WHEN NEW.name = 'reject-reload' BEGIN "
                        "SELECT RAISE(ABORT, 'injected reload save failure'); END"));
        const auto dropTrigger = qScopeGuard([&] { execSql("DROP TRIGGER IF EXISTS reject_reload_hint"); });
        QTimer::singleShot(0, &page, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->accept();
        });
        QTimer::singleShot(20, &page, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) box->accept();
        });
        page.finishManifestReload(tool, QJsonDocument(object).toJson());
        QVERIFY(page.commandHint_->text().contains(QStringLiteral("保存失败")));
        QVERIFY(page.commandHint_->text().contains(QStringLiteral("保留原有工具信息")));
        QCOMPARE(database_.toolCommands(tool.id).first().name, QStringLiteral("Original"));
    }

    void firstImportRequiresConfirmationAndUsesDeclaredGroup()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("first-import.json"));
        int declaredGroup = 0;
        int userGroup = 0;
        QString error;
        QVERIFY(database_.addToolGroup(QStringLiteral("声明分组"), &declaredGroup, &error));
        QVERIFY(database_.addToolGroup(QStringLiteral("用户显式分组"), &userGroup, &error));
        const auto cleanupGroups = qScopeGuard([&] {
            database_.deleteToolGroup(declaredGroup);
            database_.deleteToolGroup(userGroup);
        });
        QJsonObject object{{"schema", "orchestrate-tool/v1"}, {"id", "first-full-preview"},
            {"name", "First full preview"}, {"target_type", "windows-local"},
            {"group", "声明分组"}, {"commands", QJsonArray{QJsonObject{
                {"id", "run"}, {"name", "Run"}, {"executable", "fixture"}}}}};
        QVERIFY(writeFile(path, QJsonDocument(object).toJson()));
        AutomationPage page(&database_);
        const int baseline = database_.automationTools().size();
        QVERIFY(registerFromManifest(page, "windows-local", {}, {}, path, false, -1,
                                     ManifestImportAction::CancelUpdate));
        QCOMPARE(database_.automationTools().size(), baseline);
        QVERIFY(registerFromManifest(page, "windows-local", {}, {}, path));
        AppDatabase::AutomationTool imported;
        for (const auto &tool : database_.automationTools())
            if (tool.externalId == QStringLiteral("first-full-preview")) imported = tool;
        QVERIFY(imported.id > 0);
        QCOMPARE(imported.groupId, declaredGroup);
        const auto cleanupImported = qScopeGuard([&] { database_.deleteAutomationTool(imported.id); });

        object["id"] = QStringLiteral("explicit-group-preview");
        QVERIFY(writeFile(path, QJsonDocument(object).toJson()));
        QVERIFY(registerFromManifest(page, "windows-local", {}, {}, path, false, userGroup));
        AppDatabase::AutomationTool explicitChoice;
        for (const auto &tool : database_.automationTools())
            if (tool.externalId == QStringLiteral("explicit-group-preview")) explicitChoice = tool;
        QVERIFY(explicitChoice.id > 0);
        QCOMPARE(explicitChoice.groupId, userGroup);
        QVERIFY(database_.deleteAutomationTool(explicitChoice.id));
    }

    void manifestPreviewIncludesExecutionFieldsAndIdentityIssues()
    {
        AutomationPage page(&database_);
        AutomationPage::ParsedManifest manifest;
        manifest.tool.externalId = QStringLiteral("preview-semantics");
        manifest.tool.name = QStringLiteral("Preview semantics");
        manifest.tool.targetType = QStringLiteral("windows-local");
        manifest.tool.registrationPath = QStringLiteral("D:/preview.json");
        AppDatabase::ToolCommand semantic;
        semantic.declarationId = QStringLiteral("semantic-id");
        semantic.name = QStringLiteral("Semantic command");
        semantic.executable = QStringLiteral("fixture");
        semantic.selfPopup = true;
        semantic.background = true;
        semantic.backgroundTimeoutSeconds = 321;
        AppDatabase::ToolCommand duplicateA;
        duplicateA.name = QStringLiteral("Duplicate A");
        duplicateA.executable = QStringLiteral("same-fixture");
        auto duplicateB = duplicateA;
        duplicateB.name = QStringLiteral("Duplicate B");
        manifest.commands = {semantic, duplicateA, duplicateB};
        bool seen = false;
        QTimer::singleShot(0, &page, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog && dialog->objectName() == QStringLiteral("manifestUpdatePreview"));
            const auto texts = dialog->findChildren<QPlainTextEdit *>();
            QCOMPARE(texts.size(), 2);
            QString all;
            for (const auto *text : texts) {
                QVERIFY(text->isReadOnly());
                all += text->toPlainText();
            }
            QVERIFY(all.contains(QStringLiteral("semantic-id")));
            QVERIFY(all.contains(QStringLiteral("id:semantic-id")));
            QVERIFY(all.contains(QStringLiteral("自带弹窗：是")));
            QVERIFY(all.contains(QStringLiteral("后台任务：是")));
            QVERIFY(all.contains(QStringLiteral("321 秒")));
            auto *issues = dialog->findChild<QLabel *>(QStringLiteral("manifestIdentityIssues"));
            QVERIFY(issues && issues->isVisible());
            QVERIFY(issues->text().contains(QStringLiteral("匿名执行语义重复")));
            seen = true;
            dialog->accept();
        });
        QVERIFY(page.confirmManifestUpdate(AppDatabase::AutomationTool(), manifest));
        QVERIFY(seen);
    }

    void lateStateOverridesIndeterminateIconWithoutAnotherNotification()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString statePath = directory.filePath(QStringLiteral("late-state.json"));
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("late-state-fixture");
        tool.name = QStringLiteral("Late state fixture");
        tool.targetType = QStringLiteral("windows-local");
        tool.workingDirectory = directory.path();
        tool.statePath = statePath;
        AppDatabase::ToolCommand command;
        command.declarationId = QStringLiteral("work");
        command.name = QStringLiteral("超时工作");
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {QStringLiteral("--helper-success")};
        command.background = true;
        command.backgroundTimeoutSeconds = 1;
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        command = database_.toolCommands(tool.id).first();
        QVERIFY(database_.setCommandNotificationPreference(
            {ToolIdentity::fromTool(tool), command.stableKey}, true));

        AutomationPage page(&database_);
        QList<RunNotification> notifications;
        connect(page.service_->runCoordinator_, &RunCoordinator::notificationReady, this,
                [&](const RunNotification &value) { notifications.append(value); });
        page.loadAll(tool.id);
        page.runCommand(page.commandList_->item(0));
        const RunId finished = page.service_->activeRuns_.value(tool.id);
        QVERIFY(finished.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(page.service_->runRecords_.value(tool.id).indeterminate, 5000);
        QCOMPARE(notifications.size(), 1);
        QCOMPARE(notifications.first().outcome, RunOutcomeKind::Indeterminate);
        QTreeWidgetItem *toolItem = nullptr;
        for (int group = 0; group < page.tree_->topLevelItemCount(); ++group) {
            const auto parent = page.tree_->topLevelItem(group);
            for (int child = 0; child < parent->childCount(); ++child) {
                auto *candidate = parent->child(child);
                if (candidate->data(0, Qt::UserRole).toInt() == tool.id) toolItem = candidate;
            }
        }
        QVERIFY(toolItem);
        // Isolate the history-only baseline; any real current state is allowed
        // to supersede it. The late success below must do the same without notifying.
        page.service_->stateCache_.remove(tool.id);
        page.service_->stateErrors_.remove(tool.id);
        page.updateToolIcon(toolItem);
        QCOMPARE(toolItem->text(1), QStringLiteral("结果未确认"));

        auto late = validState(tool.externalId);
        late["result"] = QStringLiteral("success");
        late["orchestrate_run"] = QJsonObject{{"run_id", finished.toString()},
                                              {"command_id", command.stableKey}};
        QVERIFY(writeFile(statePath, QJsonDocument(late).toJson()));
        page.service_->refreshStateForTool(tool.id);
        QTRY_COMPARE_WITH_TIMEOUT(page.service_->stateCache_.value(tool.id).value("result").toString(),
                                  QStringLiteral("success"), 5000);
        QTest::qWait(60);
        QCOMPARE(notifications.size(), 1);
        QCOMPARE(toolItem->text(1), QStringLiteral("成功"));
        QVERIFY(page.service_->runRecords_.value(tool.id).indeterminate);
        QCOMPARE(page.service_->runRecords_.value(tool.id).status, QStringLiteral("结果未确认"));
    }

    void argumentsAreExpandedOnce()
    {
        const QHash<QString, QString> values{{"name", "中文 {other} $() ' spaced"}, {"other", "must-not-expand"}, {"flag", ""}};
        const QStringList arguments{"{name}", "--name={name}", "{flag}", "--flag={flag}", "{undefined}", ""};
        const QStringList expected{values.value("name"), "--name=" + values.value("name"), "--flag=", "{undefined}", ""};
        QCOMPARE(CommandArguments::expand(arguments, values), expected);
    }
    void argumentsRoundTrip()
    {
        QString error;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        AppDatabase::AutomationTool tool;
        tool.externalId = "contract-test";
        tool.name = "Contract";
        tool.targetType = "windows-local";
        tool.registrationPath = "fixture.json";
        tool.statePath = "state.json";
        int id = 0;
        QVERIFY(database.addAutomationTool(tool, &id, &error));
        AppDatabase::ToolCommand command;
        command.name = "Round trip";
        command.executable = "not-executed";
        command.arguments = QStringList{"", "plain", "two words", "中文", QString(QChar(0x1f)), ""};
        QVERIFY(database.replaceToolCommands(id, {command}, &error));
        QCOMPARE(database.toolCommands(id).first().arguments, command.arguments);
        // Simulate an old row with no JSON representation. Its old format remains readable.
        const QString connection = "contract-legacy-fixture";
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
            sql.setDatabaseName(database.databasePath());
            QVERIFY(sql.open());
            QSqlQuery query(sql);
            query.prepare("UPDATE tool_commands SET arguments_json='', arguments=? WHERE tool_id=?");
            query.addBindValue(QStringLiteral("one") + QChar(0x1f) + QStringLiteral("two"));
            query.addBindValue(id);
            QVERIFY(query.exec());
        }
        QSqlDatabase::removeDatabase(connection);
        QCOMPARE(database.toolCommands(id).first().arguments, (QStringList{"one", "two"}));
        QVERIFY(database.deleteAutomationTool(id, &error));
    }
    void atomicRegistrationRollsBack()
    {
        QString error;
        AppDatabase::AutomationTool tool;
        tool.externalId = "atomic-test";
        tool.name = "Original";
        tool.targetType = "windows-local";
        tool.statePath = "old-state.json";
        tool.refreshEnabled = true;
        AppDatabase::ToolCommand original;
        original.name = "original";
        original.executable = "original-executable";
        int id = 0;
        QVERIFY(database_.saveAutomationTool(tool, {original}, &id, &error));
        const auto originalCommands = database_.toolCommands(id);
        const auto count = database_.automationTools().size();
        QVERIFY(execSql("CREATE TRIGGER reject_test_command BEFORE INSERT ON tool_commands "
                        "WHEN NEW.name = 'reject' BEGIN SELECT RAISE(ABORT, 'injected write failure'); END"));
        const auto cleanup = qScopeGuard([&] { execSql("DROP TRIGGER IF EXISTS reject_test_command"); });
        tool.id = id;
        tool.name = "Changed";
        tool.targetType = "ssh";
        tool.statePath = "/new-state.json";
        tool.builtin = true;
        AppDatabase::ToolCommand bad = original;
        bad.name = "reject";
        QVERIFY(!database_.saveAutomationTool(tool, {original, bad}, nullptr, &error));
        QVERIFY(error.contains("injected write failure"));
        for (const auto &stored : database_.automationTools()) if (stored.id == id) {
            QCOMPARE(stored.name, QString("Original"));
            QCOMPARE(stored.statePath, QString("old-state.json"));
            QCOMPARE(stored.targetType, QString("windows-local"));
            QVERIFY(!stored.builtin);
            QVERIFY(stored.refreshEnabled);
        }
        QCOMPARE(database_.toolCommands(id).size(), 1);
        QCOMPARE(database_.toolCommands(id).first().id, originalCommands.first().id);
        tool.id = 0;
        int unpublished = -1;
        QVERIFY(!database_.saveAutomationTool(tool, {bad}, &unpublished, &error));
        QCOMPARE(unpublished, -1);
        QCOMPARE(database_.automationTools().size(), count);
        tool.id = id;
        QVERIFY(database_.saveAutomationTool(tool, {}, nullptr, &error));
        QVERIFY(database_.toolCommands(id).isEmpty());
        QVERIFY(database_.deleteAutomationTool(id, &error));
    }
    void stateValidationAndExpiry()
    {
        QJsonObject result;
        QString error;
        const auto check = [&](const QJsonObject &state) {
            return ToolState::parse(QJsonDocument(state).toJson(), "example-adapter", &result, &error);
        };
        auto state = validState();
        QVERIFY(check(state));
        for (const QString &key : {QString("schema"), QString("tool_id"), QString("result"),
                                   QString("summary"), QString("updated_at"), QString("current_date")}) {
            auto invalid = state;
            invalid.remove(key);
            QVERIFY(!check(invalid));
            QVERIFY(!error.isEmpty());
            QVERIFY(result.isEmpty());
        }
        auto invalid = state;
        invalid["tool_id"] = "different-tool";
        QVERIFY(!check(invalid));
        invalid = state;
        invalid["updated_at"] = "2026-09-29T10:00:00";
        QVERIFY(!check(invalid));
        invalid = state;
        invalid["current_date"] = "2026-02-30";
        QVERIFY(!check(invalid));
        invalid = state;
        invalid["items"] = QJsonArray{7};
        QVERIFY(!check(invalid));

        // The optional association is strict when present, while the legacy
        // state above (without the object) remains valid and displayable.
        auto associated = state;
        associated["orchestrate_run"] = QJsonObject{{"run_id", "run-other-2"},
                                                     {"command_id", "id:other-command"}};
        QVERIFY(check(associated));
        for (const auto &value : {QJsonValue(), QJsonValue(QJsonArray{}), QJsonValue("run-other-2")}) {
            auto malformed = associated;
            malformed["orchestrate_run"] = value;
            QVERIFY(!check(malformed));
            QVERIFY(error.contains(QStringLiteral("orchestrate_run")));
            QVERIFY(result.isEmpty());
        }
        for (const auto &association : {QJsonObject{{"run_id", "run-other-2"}},
                                        QJsonObject{{"command_id", "id:other-command"}},
                                        QJsonObject{{"run_id", " "}, {"command_id", "id:other-command"}},
                                        QJsonObject{{"run_id", "run-other-2"}, {"command_id", " \t"}},
                                        QJsonObject{{"run_id", 7}, {"command_id", "id:other-command"}},
                                        QJsonObject{{"run_id", "run-other-2"}, {"command_id", false}}}) {
            auto malformed = associated;
            malformed["orchestrate_run"] = association;
            QVERIFY(!check(malformed));
            QVERIFY(error.contains(QStringLiteral("orchestrate_run")));
            QVERIFY(result.isEmpty());
        }

        state["expires_at"] = "2026-09-29T11:00:00+08:00";
        QVERIFY(check(state));
        QVERIFY(!ToolState::expired(state, ToolState::timestamp("2026-09-29T10:59:59+08:00")));
        QVERIFY(ToolState::expired(state, ToolState::timestamp("2026-09-29T11:00:00+08:00")));
        state["expires_at"] = "2026-09-29T09:00:00+08:00";
        QVERIFY(!check(state));
        QVERIFY(!ToolState::parse(QByteArray(ToolState::maxBytes + 1, ' '), "example-adapter", &result, &error));
        AutomationPage page(&database_);
        state = validState();
        state["updated_at"] = QDateTime::currentDateTimeUtc().addSecs(-60).toString(Qt::ISODate);
        state["expires_at"] = QDateTime::currentDateTimeUtc().addSecs(-1).toString(Qt::ISODate);
        page.renderState(state);
        QVERIFY(page.stateBadge_->text().contains(QStringLiteral("已过期")));
        page.service_->stateCache_.insert(9999, state);
        page.selectedToolId_ = 9999;
        page.stateBadge_->setText(QStringLiteral("成功"));
        page.show();
        page.service_->updateCachedStateExpiry();
        QVERIFY(page.stateBadge_->text().contains(QStringLiteral("已过期")));
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());

        // A cached state still expires without a poll or another state-file read.
        state["summary"] = QStringLiteral("缓存快照");
        state["expires_at"] = QDateTime::currentDateTimeUtc().addMSecs(300).toString(Qt::ISODateWithMs);
        page.service_->applyStateResult(9999, true, state, {});
        QVERIFY(page.service_->stateExpiryTimer_->isActive());
        QVERIFY(page.service_->stateExpiryTimer_->isSingleShot());
        QTRY_VERIFY(page.stateBadge_->text().contains(QStringLiteral("已过期")));
        QVERIFY(page.stateSummary_->text().endsWith(QStringLiteral("上次摘要：缓存快照")));
        QCOMPARE(page.service_->stateCache_.value(9999), state);
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());

        state["expires_at"] = QDateTime::currentDateTimeUtc().addSecs(60).toString(Qt::ISODate);
        page.service_->applyStateResult(9999, true, state, {});
        QVERIFY(page.service_->stateExpiryTimer_->isActive());
        page.service_->applyStateResult(9999, false, {}, QStringLiteral("读取失败"));
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());

        state.remove("expires_at");
        page.service_->applyStateResult(9999, true, state, {});
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());
    }
    void stateReaderValidatesLocalFiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("current.json");
        QJsonObject state;
        QString error;
        const auto read = [&](const QString &id) {
            AppDatabase::AutomationTool tool; tool.externalId=id; tool.statePath=path;
            QEventLoop loop; bool done=false, success=false;
            ToolStateReader::readLocal(&loop, tool, [&](bool ok,const QJsonObject &value,const QString &message) {
                done=true; success=ok; state=value; error=message; loop.quit();
            });
            QTimer::singleShot(5000,&loop,&QEventLoop::quit); loop.exec();
            return done && success;
        };
        QVERIFY(read("example-adapter"));
        QCOMPARE(state.value("result").toString(), QStringLiteral("none"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{}");
        file.close();
        QVERIFY(!read("example-adapter"));
        QVERIFY(state.isEmpty());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("{broken");
        file.close();
        QVERIFY(!read("example-adapter"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(validState()).toJson());
        file.close();
        QVERIFY(read("example-adapter"));
        QVERIFY(!read("another-tool"));
    }
    void selectionDuringBackgroundReadUsesCurrentSelection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.externalId = "selection-fixture";
        tool.name = "Selection fixture";
        tool.targetType = "windows-local";
        tool.statePath = directory.filePath("absent.json");
        tool.refreshEnabled = true; // An old preference must not restart periodic reads.
        QVERIFY(database_.saveAutomationTool(tool, {}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });

        page.service_->refreshStateForTool(tool.id);
        QVERIFY(page.service_->stateReadsInFlight_.contains(tool.id));
        page.loadToolDetails(tool.id);
        QVERIFY(page.stateBadge_->text().contains(QStringLiteral("读取中")));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QVERIFY(page.stateBadge_->text().contains(QStringLiteral("暂无状态")));
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());
        QFile stateFile(tool.statePath);
        QVERIFY(stateFile.open(QIODevice::WriteOnly));
        stateFile.write(QJsonDocument(validState(tool.externalId)).toJson());
        stateFile.close();
        auto *refreshButton = page.findChild<QPushButton *>(QStringLiteral("refreshStateButton"));
        QVERIFY(refreshButton);
        refreshButton->click();
        QTRY_COMPARE(page.stateSummary_->text(), QStringLiteral("中文状态"));
        QVERIFY(!page.service_->stateExpiryTimer_->isActive());

        page.service_->refreshStateForTool(tool.id);
        page.showEmptyDetails();
        page.stateBadge_->setText("selection changed");
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QCOMPARE(page.stateBadge_->text(), QStringLiteral("selection changed"));
    }
    void sshReadTimeoutAndRetry()
    {
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.externalId = "ssh-fixture";
        tool.name = "SSH fixture";
        tool.targetType = "ssh";
        tool.sshHost = "not-a-real-host";
        tool.statePath = "/fixture.json";
        QVERIFY(database_.saveAutomationTool(tool, {}, &tool.id));
        auto *hanging = new QProcess;
        QPointer<QProcess> hangingGuard(hanging);
        hanging->setProgram(QCoreApplication::applicationFilePath());
        hanging->setArguments({"--helper-hang"});
        page.service_->startStateReadProcess(tool, hanging, 100);
        QVERIFY(page.service_->stateReadsInFlight_.contains(tool.id));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 3000);
        QVERIFY(page.service_->stateErrors_.value(tool.id).contains(QStringLiteral("超时")));
        QTRY_VERIFY(hangingGuard.isNull());
        auto *retry = new QProcess;
        retry->setProgram(QCoreApplication::applicationFilePath());
        retry->setArguments({"--helper-state"});
        page.service_->startStateReadProcess(tool, retry, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QVERIFY(!page.service_->stateErrors_.contains(tool.id));
        QCOMPARE(page.service_->stateCache_.value(tool.id).value("tool_id").toString(), tool.externalId);
        auto *wrongOwner = new QProcess;
        wrongOwner->setProgram(QCoreApplication::applicationFilePath());
        wrongOwner->setArguments({"--helper-other-state"});
        page.service_->startStateReadProcess(tool, wrongOwner, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QVERIFY(page.service_->stateErrors_.value(tool.id).contains("tool_id"));
        QVERIFY(!page.service_->stateCache_.contains(tool.id));
        auto *missing = new QProcess;
        missing->setProgram("Z:/nonexistent-orchestrate-test.exe");
        page.service_->startStateReadProcess(tool, missing, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QVERIFY(page.service_->stateErrors_.contains(tool.id));
        QVERIFY(database_.deleteAutomationTool(tool.id));
    }
    void commandOutputIsBoundedAndDecodedAcrossChunks()
    {
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.externalId = "output-fixture";
        tool.name = "Output fixture";
        tool.targetType = "windows-local";
        tool.statePath = "absent-fixture.json";
        tool.workingDirectory = QCoreApplication::applicationDirPath();
        AppDatabase::ToolCommand command;
        command.name = "Output";
        command.executable = QCoreApplication::applicationFilePath();
        command.arguments = {"--helper-output"};
        QVERIFY(database_.saveAutomationTool(tool, {command}, &tool.id));
        page.loadAll(tool.id);
        page.runCommand(page.commandList_->item(0));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
        const auto output = QString(page.service_->runRecords_.value(tool.id).output).replace("\r\n", "\n");
        QVERIFY2(output.contains(QString::fromUtf8("中文跨块😀\n")), qPrintable(output));
        QVERIFY(!output.contains(QChar::ReplacementCharacter));
        command.arguments = {"--helper-flood"};
        QVERIFY(database_.saveAutomationTool(tool, {command}, nullptr));
        page.loadAll(tool.id);
        page.runCommand(page.commandList_->item(0));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->runRecords_.value(tool.id).running, 5000);
        const auto record = page.service_->runRecords_.value(tool.id);
        QVERIFY(record.outputTruncated);
        QVERIFY(record.output.size() <= AutomationService::maxRunOutputChars);
        QVERIFY(QString(record.output).replace("\r\n", "\n").endsWith(QStringLiteral("末尾\n")));
        QVERIFY(database_.deleteAutomationTool(tool.id));
    }
    void manifestUpdateInvalidatesOldState()
    {
        AutomationPage page(&database_);
        AppDatabase::AutomationTool tool;
        tool.name = "Cache fixture";
        tool.externalId = "old-id";
        tool.targetType = "windows-local";
        tool.statePath = "D:/old-state.json";
        QVERIFY(database_.saveAutomationTool(tool, {}, &tool.id));
        const auto cleanup = qScopeGuard([&] { database_.deleteAutomationTool(tool.id); });
        page.service_->stateCache_.insert(tool.id, validState(tool.externalId));

        // Start a valid old-registration success response and prove it is in
        // flight before the manifest update. The external id/target stay identical.
        auto *oldRequest = new QProcess;
        oldRequest->setProgram(QCoreApplication::applicationFilePath());
        oldRequest->setArguments({"--helper-state-for", tool.externalId, "250"});
        page.service_->startStateReadProcess(tool, oldRequest, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(page.service_->stateReadsInFlight_.contains(tool.id), 500);
        AutomationPage::ParsedManifest manifest;
        manifest.tool = tool;
        manifest.tool.statePath.clear();
        QVERIFY(page.applyManifestUpdate(tool.id, manifest));
        QVERIFY(!page.service_->stateCache_.contains(tool.id));

        auto current = validState(tool.externalId);
        current["summary"] = QStringLiteral("new-cache");
        page.service_->stateCache_.insert(tool.id, current);
        page.stateBadge_->setText(QStringLiteral("new-page"));
        QTRY_VERIFY_WITH_TIMEOUT(!page.service_->stateReadsInFlight_.contains(tool.id), 4000);
        QCOMPARE(page.service_->stateCache_.value(tool.id).value("summary").toString(), QStringLiteral("new-cache"));
        QCOMPARE(page.service_->stateCache_.value(tool.id).value("result").toString(), QStringLiteral("success"));
        QCOMPARE(page.stateBadge_->text(), QStringLiteral("new-page"));
    }
    void logUpdatesAreIncrementalBoundedAndIdleWhenHidden()
    {
        AutomationPage page(&database_); page.resize(1100,800); page.show();
        page.selectedToolId_ = 999;
        page.service_->runRecords_[999] = {};
        page.service_->appendRunOutput(999, "Command heading\n");
        page.renderRunRecord();
        page.service_->appendRunOutput(999, QString(250*1024, 'x'));
        QElapsedTimer timer; timer.start(); page.renderRunRecord();
        QCoreApplication::processEvents();
        QVERIFY2(timer.elapsed() < 1000, "Appending a long log line blocked the UI");
        QCOMPARE(page.runOutput_->lineWrapMode(), QPlainTextEdit::NoWrap);
        page.service_->appendRunOutput(999, QString(6*1024, 'x'));
        page.renderRunRecord();
        timer.restart();
        for(int i=0;i<20;++i) {
            page.service_->appendRunOutput(999, QString::fromUtf8("中文😀 tail\r"));
            page.service_->appendRunOutput(999, "\n");
            page.renderRunRecord();
            QCOMPARE(page.runOutput_->toPlainText(),page.service_->runRecords_[999].output);
        }
        QVERIFY2(timer.elapsed() < 1500, "Incremental log updates blocked the UI");
        QVERIFY(page.service_->runRecords_[999].output.size()<=256*1024);
        page.hide();
        const auto previous=page.runOutput_->toPlainText();
        page.service_->appendRunOutput(999,"hidden output"); page.renderRunRecord();
        QCOMPARE(page.runOutput_->toPlainText(),previous);
        page.show(); QCOMPARE(page.runOutput_->toPlainText(),page.service_->runRecords_[999].output);
    }
    void fileRequestsBoundConcurrencyTimeoutAndCancellation()
    {
        QTRY_COMPARE(FileAccess::queue()->running,0);
        QObject context;
        int callbacks=0, beats=0;
        QTimer heartbeat; connect(&heartbeat,&QTimer::timeout,this,[&]{++beats;}); heartbeat.start(10);
        for(int i=0;i<40;++i) FileAccess::request(&context,"read",QString("__test_slow_file__%1").arg(i),
            [&](bool ok,const QByteArray &,const QString &error){QVERIFY(!ok); QVERIFY(!error.isEmpty()); ++callbacks;},150);
        QVERIFY(FileAccess::queue()->running<=2);
        QVERIFY(FileAccess::queue()->pending.size()<=32);
        QTRY_COMPARE_WITH_TIMEOUT(callbacks,40,3000);
        QTRY_COMPARE(FileAccess::queue()->running,0);
        QTRY_VERIFY(FileAccess::queue()->pending.isEmpty());
        QVERIFY(beats>=3);
        int cancelledCallbacks=0;
        auto *dialog=new QDialog;
        FileAccess::request(dialog,"read","__test_slow_file__cancel",[&](bool,const QByteArray &,const QString &){++cancelledCallbacks;});
        delete dialog;
        QTRY_COMPARE(FileAccess::queue()->running,0);
        QTest::qWait(50); QCOMPARE(cancelledCallbacks,0);
    }
    void fileRequestsKeepExactLimitAndReturnResources()
    {
        QTemporaryDir dir;
        const QString path=dir.filePath(QStringLiteral("中文 #100% ' file.json"));
        QByteArray expected(1024*1024,'x'); expected[99]='\n';
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); QCOMPARE(file.write(expected),expected.size()); file.close();
        int callbacks=0; bool success=false; QByteArray result;
        FileAccess::request(this,"read",path,[&](bool ok,const QByteArray &bytes,const QString &){++callbacks;success=ok;result=bytes;});
        QTRY_COMPARE(callbacks,1); QVERIFY(success); QCOMPARE(result,expected);
        QVERIFY(file.open(QIODevice::Append)); file.write("x"); file.close();
        FileAccess::request(this,"read",path,[&](bool ok,const QByteArray &,const QString &error){++callbacks;success=ok;QVERIFY(error.contains("1 MiB"));});
        QTRY_COMPARE(callbacks,2); QVERIFY(!success);
        QTRY_COMPARE(FileAccess::queue()->running,0);
        QTRY_VERIFY(FileAccess::queue()->pending.isEmpty());
    }
};

int main(int argc, char **argv)
{
    if (FileAccess::isHelper(argc, argv)) {
        QCoreApplication helper(argc, argv);
        if (helper.arguments().value(3).startsWith("__test_slow_file__")) QThread::msleep(10000);
        return FileAccess::runHelper(helper.arguments(), false);
    }
    QApplication app(argc, argv);
    if (QFileInfo(app.applicationFilePath()).baseName() == "ssh") {
        const auto args = app.arguments();
        const auto arguments = args.mid(1);
        const QString argvLog = qEnvironmentVariable("ORCHESTRATE_TEST_SSH_ARGV_LOG");
        if (!argvLog.isEmpty()) {
            QFile log(argvLog);
            if (!log.open(QIODevice::WriteOnly | QIODevice::Append)) return 90;
            log.write(QJsonDocument(QJsonArray::fromStringList(args)).toJson(QJsonDocument::Compact));
            log.write("\n");
        }
        const QString user = args.contains("-l") ? args.value(args.indexOf("-l") + 1) : QString();
        const QString effectiveUser = user.isEmpty() ? QStringLiteral("fixture-default") : user;
        const QString host = args.value(args.size() - 2);
        QFile output;
        if (!output.open(stdout, QIODevice::WriteOnly)) return 2;
        const auto target = [&](const QString &path, const QString &workingDirectory = QString()) {
            AppDatabase::AutomationTool result;
            result.targetType = QStringLiteral("ssh");
            result.sshHost = host;
            result.sshUser = user;
            result.registrationPath = path;
            result.workingDirectory = workingDirectory;
            return result;
        };
        const QString initialRequest = QStringLiteral("~/声明 目录/工具 配置.任意扩展");
        const QString initialPath = QStringLiteral("/home/alice/声明 目录/工具 配置.任意扩展");
        const QString initialDirectory = QStringLiteral("/home/alice/声明 目录");
        const QString movedRequest = QStringLiteral("~/迁移 配置/另一 名称.declaration");
        const QString movedPath = QStringLiteral("/srv/迁移 配置/另一 名称.declaration");
        const QString movedDirectory = QStringLiteral("/srv/迁移 配置");
        const QStringList requests {initialRequest, movedRequest};
        const QStringList paths {initialPath, movedPath};
        const QStringList directories {initialDirectory, movedDirectory};
        for (int i = 0; i < requests.size(); ++i) {
            if (arguments != ManifestTarget::launch(target(requests.at(i))).arguments) continue;
            const QList<QByteArray> fields {"orchestrate-manifest-target-v1", "P", paths.at(i).toUtf8(),
                                            "D", directories.at(i).toUtf8(), "U", effectiveUser.toUtf8()};
            for (const auto &field : fields) { output.write(field); output.putChar('\0'); }
            output.flush();
            return 0;
        }

        const auto manifest = QJsonObject{{"schema", "orchestrate-tool/v1"}, {"id", "ssh-ui-fixture"},
            {"name", "SSH fixture"}, {"target_type", "ssh"}, {"state_path", QStringLiteral("状态/current.json")},
            {"commands", QJsonArray{QJsonObject{{"id", "probe"}, {"name", "Probe"},
                {"description", QStringLiteral("明确运行的测试命令")}, {"executable", "probe"}}}}};
        const auto state = QJsonObject{{"schema", "orchestrate-state/v1"}, {"tool_id", "ssh-ui-fixture"},
            {"result", "success"}, {"summary", effectiveUser}, {"updated_at", "2026-10-02T10:00:00+08:00"},
            {"current_date", "2026-10-02"}, {"active_account", "alpha"},
            {"accounts", QJsonArray{QJsonObject{{"value", "alpha"}, {"label", "Alpha"}}}},
            {"reader_command", args.last()}};
        const auto isCat = [&](const QString &path, const QString &directory) {
            const auto plain = SshConnection::arguments(host, user,
                QStringLiteral("cat -- %1").arg(CommandLaunch::posixQuote(path)));
            AppDatabase::ToolCommand cat;
            cat.executable = QStringLiteral("cat");
            cat.arguments = {QStringLiteral("--"), path};
            const auto wrapped = CommandLaunch::build(target(path, directory), cat, cat.arguments).arguments;
            return arguments == plain || arguments == wrapped;
        };
        if (isCat(initialPath, initialDirectory) || isCat(movedPath, movedDirectory)) {
            output.write(QJsonDocument(manifest).toJson());
            output.flush();
            return 0;
        }
        const QString initialState = initialDirectory + QStringLiteral("/状态/current.json");
        const QString movedState = movedDirectory + QStringLiteral("/状态/current.json");
        const QString formState = QStringLiteral("/srv/tool's folder/current.json");
        if (isCat(initialState, initialDirectory) || isCat(movedState, movedDirectory)
            || isCat(formState, QFileInfo(formState).path())) {
            output.write(QJsonDocument(state).toJson());
            output.flush();
            return 0;
        }
        AppDatabase::ToolCommand probe;
        probe.executable = QStringLiteral("probe");
        if (arguments == CommandLaunch::build(target(initialPath, initialDirectory), probe, probe.arguments).arguments) {
            output.write(QStringLiteral("MOCK USER=%1\n").arg(effectiveUser).toUtf8());
            output.flush();
            return 0;
        }
        return 64;
    }
    if (app.arguments().contains("--helper-hang")) { QThread::msleep(10000); return 0; }
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]).startsWith("--helper-")) {
        QFile output;
        if (!output.open(stdout, QIODevice::WriteOnly)) return 3;
        const QString mode = app.arguments().at(1);
        if (mode == "--helper-control") {
            output.write("controlled " + qgetenv("ORCHESTRATE_TARGET_RUN_ID"));
        } else if (mode == "--helper-arguments") {
            output.write(QJsonDocument(QJsonArray::fromStringList(app.arguments().mid(2))).toJson(QJsonDocument::Compact));
        } else if (mode == "--helper-state" || mode == "--helper-other-state" || mode == "--helper-state-for") {
            if (mode == "--helper-state-for" && app.arguments().size() > 3) {
                QThread::msleep(app.arguments().at(3).toUInt());
            }
            QByteArray state(R"({"schema":"orchestrate-state/v1","tool_id":"ssh-fixture","result":"success","summary":"ok","updated_at":"2026-09-29T10:00:00+08:00","current_date":"2026-09-29"})");
            if (mode == "--helper-other-state") state.replace("ssh-fixture", "wrong-owner");
            if (mode == "--helper-state-for") state.replace("ssh-fixture", app.arguments().at(2).toUtf8());
            output.write(state);
        } else if (mode == "--helper-output") {
            for (const char byte : QString::fromUtf8("中文跨块😀\n").toUtf8()) {
                output.write(&byte, 1);
                output.flush();
                QThread::msleep(15);
            }
        } else if (mode == "--helper-flood") {
            for (int i = 0; i < 128; ++i) output.write(QByteArray(8192, 'x'));
            output.write(QStringLiteral("末尾\n").toUtf8());
        } else if (mode == "--helper-exit-7") {
            return 7;
        } else if (mode == "--helper-crash") {
            std::abort();
        }
        output.flush();
        return 0;
    }
    if (QFileInfo(app.applicationDirPath()).fileName() != QStringLiteral("automation-contract-test")) return 2;
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("OrchestrateContractTests");
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    AutomationContractTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_automation_contract.moc"
