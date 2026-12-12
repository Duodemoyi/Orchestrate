#include "automation/commandidentityreconciler.h"
#include "automation/toolconfiguration.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QtTest>
#include <QUuid>
#include <stdexcept>
#include <utility>

class CommandIdentityTest : public QObject
{
    Q_OBJECT

    using AutomationTool = AppDatabase::AutomationTool;
    using ToolCommand = AppDatabase::ToolCommand;

    static AutomationTool tool(const QString &id = QStringLiteral("identity-tool"))
    {
        AutomationTool tool;
        tool.externalId = id;
        tool.name = QStringLiteral("Original tool");
        tool.description = QStringLiteral("Original description");
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = QStringLiteral("D:/old/path.json");
        tool.statePath = QStringLiteral("D:/old/state.json");
        tool.workingDirectory = QStringLiteral("D:/old/work");
        tool.refreshEnabled = true;
        tool.refreshMode = QStringLiteral("daily");
        tool.refreshIntervalSeconds = 720;
        tool.dailyRefreshTime = QStringLiteral("21:30");
        tool.builtin = true;
        return tool;
    }

    static ToolCommand command(const QString &name, const QString &declarationId = {})
    {
        ToolCommand command;
        command.declarationId = declarationId;
        command.name = name;
        command.description = QStringLiteral("Original command description");
        command.executable = QStringLiteral("python");
        command.arguments = {QStringLiteral("worker.py"), QStringLiteral("--publish")};
        command.parameters = {QJsonObject{{"key", "target"}, {"type", "string"}, {"required", true}}};
        return command;
    }

    static ManifestParser::Manifest manifest(AutomationTool tool, const QList<ToolCommand> &commands)
    {
        ManifestParser::Manifest manifest;
        manifest.tool = std::move(tool);
        manifest.commands = commands;
        return manifest;
    }

    static AutomationTool findTool(AppDatabase &database, int id)
    {
        QString error;
        const auto tools = database.automationTools(0, &error);
        if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
        for (const auto &candidate : tools) if (candidate.id == id) return candidate;
        throw std::runtime_error("Tool missing");
    }

    static CommandIdentity identity(const AutomationTool &tool, const ToolCommand &command)
    {
        return {ToolIdentity::fromTool(tool), command.stableKey};
    }

    static bool preference(AppDatabase &database, const CommandIdentity &id)
    {
        bool enabled = true;
        QString error;
        if (!database.commandNotificationPreference(id, &enabled, &error)) {
            throw std::runtime_error(error.toStdString());
        }
        return enabled;
    }

    bool execute(const QString &statement, QString *errorMessage = nullptr)
    {
        const QString connection = QStringLiteral("identity-sql-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
        bool ok = false;
        QString error;
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            database.setDatabaseName(QCoreApplication::applicationDirPath()
                                     + QStringLiteral("/data/orchestrate.sqlite3"));
            if (!database.open()) {
                error = database.lastError().text();
            } else {
                QSqlQuery query(database);
                ok = query.exec(statement);
                if (!ok) error = query.lastError().text();
            }
        }
        QSqlDatabase::removeDatabase(connection);
        if (!ok && errorMessage) *errorMessage = error;
        return ok;
    }

    int preferenceCount()
    {
        const QString connection = QStringLiteral("identity-count-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
        int count = -1;
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            database.setDatabaseName(QCoreApplication::applicationDirPath()
                                     + QStringLiteral("/data/orchestrate.sqlite3"));
            if (!database.open()) throw std::runtime_error(database.lastError().text().toStdString());
            QSqlQuery query(database);
            if (!query.exec(QStringLiteral("SELECT count(*) FROM command_notification_preferences")) || !query.next()) {
                throw std::runtime_error(query.lastError().text().toStdString());
            }
            count = query.value(0).toInt();
        }
        QSqlDatabase::removeDatabase(connection);
        return count;
    }

private slots:
    void initTestCase()
    {
        QCOMPARE(QFileInfo(QCoreApplication::applicationDirPath()).fileName(),
                 QStringLiteral("command-identity-test"));
        const QString data = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
        QVERIFY(!QFileInfo::exists(data) || QDir(data).removeRecursively());
    }

    void cleanup()
    {
        const QString data = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
        QVERIFY(!QFileInfo::exists(data) || QDir(data).removeRecursively());
    }

    void legacyRowsAcquireUniqueAnonymousKeysWithoutLosingPreferences()
    {
        AppDatabase database;
        QString error;
        QVERIFY2(database.open(&error), qPrintable(error));
        int toolId = 0;
        auto publish = command(QStringLiteral("Same name"));
        auto query = publish;
        query.arguments = {QStringLiteral("worker.py"), QStringLiteral("--query")};
        QVERIFY2(database.saveAutomationTool(tool(), {publish, query}, &toolId, &error), qPrintable(error));
        const auto current = findTool(database, toolId);
        const auto old = database.toolCommands(toolId, &error);
        QCOMPARE(old.size(), 2);
        for (const auto &row : old) {
            QCOMPARE(row.stableKey, CommandIdentity::legacyDatabaseKey(toolId, row.id));
            QVERIFY(database.setCommandNotificationPreference(identity(current, row), true, &error));
        }
        publish.selfPopup = true;
        query.name = QStringLiteral("Renamed query");
        const auto previous = database.toolCommands(toolId, &error);
        const auto plan = CommandIdentityReconciler().plan(current, previous, manifest(current, {query, publish}));
        QVERIFY2(database.saveManifestUpdate(plan, nullptr, &error), qPrintable(error));
        const auto saved = database.toolCommands(toolId, &error);
        QCOMPARE(saved.size(), 2);
        QCOMPARE(saved[0].id, old[1].id);
        QCOMPARE(saved[1].id, old[0].id);
        QCOMPARE(saved[0].stableKey, CommandIdentityReconciler::anonymousStableKey(query));
        QCOMPARE(saved[1].stableKey, CommandIdentityReconciler::anonymousStableKey(publish));
        QVERIFY(saved[0].notificationEnabled);
        QVERIFY(saved[1].selfPopup && !saved[1].notificationEnabled);

        auto changed = query;
        changed.arguments.append(QStringLiteral("--new-option"));
        const auto unmatched = CommandIdentityReconciler().plan(current, previous, manifest(current, {changed}));
        QCOMPARE(unmatched.commands.first().id, 0);
        QVERIFY(!unmatched.commands.first().notificationEnabled);
    }

    void explicitReloadPreservesRowsPreferencesAndToolSettings()
    {
        QString error;
        int toolId = 0;
        int groupId = 0;
        int originalCommandId = 0;
        {
            AppDatabase database;
            QVERIFY2(database.open(&error), qPrintable(error));
            QVERIFY(database.addToolGroup(QStringLiteral("Keep group"), &groupId, &error));
            auto originalTool = tool();
            originalTool.groupId = groupId;
            QVERIFY(database.saveAutomationTool(originalTool, {command(QStringLiteral("Same name"))},
                                                &toolId, &error));
            auto oldCommands = database.toolCommands(toolId, &error);
            QCOMPARE(oldCommands.size(), 1);
            originalCommandId = oldCommands.first().id;
            QVERIFY(oldCommands.first().stableKey
                    == CommandIdentity::legacyDatabaseKey(toolId, originalCommandId));
            QVERIFY(database.setCommandNotificationPreference(identity(originalTool, oldCommands.first()), true, &error));
            oldCommands = database.toolCommands(toolId, &error);
            QVERIFY(oldCommands.first().notificationEnabled);

            auto incomingTool = tool();
            incomingTool.id = toolId;
            incomingTool.name = QStringLiteral("Renamed tool");
            incomingTool.registrationPath = QStringLiteral("D:/new location/任意名称.declaration");
            incomingTool.workingDirectory = QStringLiteral("D:/another/work");
            auto incomingCommand = command(QStringLiteral("Renamed command"), QStringLiteral("publish"));
            incomingCommand.description = QStringLiteral("New description");
            const auto incoming = manifest(incomingTool, {incomingCommand});
            const auto plan = CommandIdentityReconciler().plan(findTool(database, toolId), oldCommands, incoming);
            QCOMPARE(plan.issues.size(), 0);
            QCOMPARE(plan.commands.size(), 1);
            QCOMPARE(plan.commands.first().id, originalCommandId);
            QCOMPARE(plan.commands.first().stableKey, QStringLiteral("id:publish"));
            QVERIFY(plan.commands.first().notificationEnabled);
            QVERIFY2(execute(QStringLiteral(
                "CREATE TRIGGER reject_preference_rekey BEFORE INSERT ON command_notification_preferences "
                "WHEN NEW.command_key = 'id:publish' "
                "BEGIN SELECT RAISE(ABORT, 'injected preference failure'); END")), qPrintable(error));
            QVERIFY(!database.saveManifestUpdate(plan, nullptr, &error));
            QVERIFY(error.contains(QStringLiteral("injected preference failure")));
            QCOMPARE(findTool(database, toolId).name, QStringLiteral("Original tool"));
            const auto afterPreferenceFailure = database.toolCommands(toolId, &error);
            QCOMPARE(afterPreferenceFailure.size(), 1);
            QCOMPARE(afterPreferenceFailure.first().id, originalCommandId);
            QCOMPARE(afterPreferenceFailure.first().stableKey, oldCommands.first().stableKey);
            QVERIFY(afterPreferenceFailure.first().notificationEnabled);
            QVERIFY(preference(database, identity(originalTool, afterPreferenceFailure.first())));
            QVERIFY2(execute(QStringLiteral("DROP TRIGGER reject_preference_rekey")), qPrintable(error));
            QVERIFY2(database.saveManifestUpdate(plan, nullptr, &error), qPrintable(error));

            const auto savedTool = findTool(database, toolId);
            QCOMPARE(savedTool.name, QStringLiteral("Renamed tool"));
            QCOMPARE(savedTool.registrationPath, incomingTool.registrationPath);
            QCOMPARE(savedTool.workingDirectory, incomingTool.workingDirectory);
            QCOMPARE(savedTool.groupId, groupId);
            QVERIFY(savedTool.builtin);
            QVERIFY(savedTool.refreshEnabled);
            QCOMPARE(savedTool.refreshMode, QStringLiteral("daily"));
            QCOMPARE(savedTool.refreshIntervalSeconds, 720);
            QCOMPARE(savedTool.dailyRefreshTime, QStringLiteral("21:30"));
            const auto savedCommands = database.toolCommands(toolId, &error);
            QCOMPARE(savedCommands.size(), 1);
            QCOMPARE(savedCommands.first().id, originalCommandId);
            QCOMPARE(savedCommands.first().declarationId, QStringLiteral("publish"));
            QVERIFY(savedCommands.first().notificationEnabled);
            QVERIFY(preference(database, identity(savedTool, savedCommands.first())));
        }
        {
            AppDatabase reopened;
            QVERIFY2(reopened.open(&error), qPrintable(error));
            const auto savedTool = findTool(reopened, toolId);
            const auto savedCommands = reopened.toolCommands(toolId, &error);
            QCOMPARE(savedCommands.first().id, originalCommandId);
            QVERIFY(preference(reopened, identity(savedTool, savedCommands.first())));

            auto popup = manifest(savedTool, {command(QStringLiteral("Popup"), QStringLiteral("publish"))});
            popup.commands[0].selfPopup = true;
            auto plan = CommandIdentityReconciler().plan(savedTool, savedCommands, popup);
            QVERIFY(!plan.commands.first().notificationEnabled);
            QVERIFY2(reopened.saveManifestUpdate(plan, nullptr, &error), qPrintable(error));
            auto commands = reopened.toolCommands(toolId, &error);
            QVERIFY(commands.first().selfPopup);
            QVERIFY(!commands.first().notificationEnabled);
            error = QStringLiteral("sentinel");
            QVERIFY(!reopened.setCommandNotificationPreference(identity(savedTool, commands.first()), true, &error));
            QCOMPARE(error, QStringLiteral("该命令已自带弹窗提醒"));
            QVERIFY(!preference(reopened, identity(savedTool, commands.first())));

            auto withoutPopup = popup;
            withoutPopup.commands[0].selfPopup = false;
            plan = CommandIdentityReconciler().plan(findTool(reopened, toolId), commands, withoutPopup);
            QVERIFY2(reopened.saveManifestUpdate(plan, nullptr, &error), qPrintable(error));
            commands = reopened.toolCommands(toolId, &error);
            QVERIFY(!commands.first().selfPopup);
            QVERIFY(!commands.first().notificationEnabled);
        }
    }

    void anonymousIdentityIsSemanticAndDuplicatesAreConservative()
    {
        auto first = command(QStringLiteral("First"));
        const QString digest = CommandIdentityReconciler::anonymousStableKey(first);
        QRegularExpression format(QStringLiteral("^anon:[0-9a-f]{64}$"));
        QVERIFY(format.match(digest).hasMatch());
        first.name = QStringLiteral("Renamed");
        first.description = QStringLiteral("Changed description");
        first.selfPopup = true;
        QCOMPARE(CommandIdentityReconciler::anonymousStableKey(first), digest);
        first.arguments.append(QStringLiteral("different"));
        QVERIFY(CommandIdentityReconciler::anonymousStableKey(first) != digest);

        auto originalTool = tool();
        const auto oldIdentity = ToolIdentity::fromTool(originalTool);
        auto movedTool = originalTool;
        movedTool.name = QStringLiteral("Display only");
        movedTool.registrationPath = QStringLiteral("elsewhere.json");
        movedTool.workingDirectory = QStringLiteral("elsewhere");
        QCOMPARE(ToolIdentity::fromTool(movedTool), oldIdentity);
        movedTool.sshHost = QStringLiteral("stale-windows-field");
        movedTool.wslDistribution = QStringLiteral("stale-wsl-field");
        QCOMPARE(ToolIdentity::fromTool(movedTool), oldIdentity);
        QVERIFY(movedTool.sameExecutionTarget(originalTool));
        QCOMPARE(ToolIdentity::fromTool(movedTool).canonicalKey(), oldIdentity.canonicalKey());

        auto wsl = originalTool;
        wsl.targetType = QStringLiteral("wsl");
        wsl.wslDistribution = QStringLiteral("Ubuntu");
        wsl.wslUser = QStringLiteral("alice");
        auto sameWsl = wsl;
        sameWsl.sshHost = QStringLiteral("ignored-a");
        sameWsl.sshUser = QStringLiteral("ignored-b");
        QVERIFY(wsl.sameExecutionTarget(sameWsl));
        QCOMPARE(ToolIdentity::fromTool(wsl), ToolIdentity::fromTool(sameWsl));
        sameWsl.wslUser = QStringLiteral("bob");
        QVERIFY(!wsl.sameExecutionTarget(sameWsl));
        auto ssh = originalTool;
        ssh.targetType = QStringLiteral("ssh");
        ssh.sshHost = QStringLiteral("office");
        ssh.sshUser = QStringLiteral("alice");
        auto sameSsh = ssh;
        sameSsh.wslDistribution = QStringLiteral("ignored-a");
        sameSsh.wslUser = QStringLiteral("ignored-b");
        QVERIFY(ssh.sameExecutionTarget(sameSsh));
        QCOMPARE(ToolIdentity::fromTool(ssh), ToolIdentity::fromTool(sameSsh));
        sameSsh.sshHost = QStringLiteral("other-office");
        QVERIFY(!ssh.sameExecutionTarget(sameSsh));

        auto semantic = command(QStringLiteral("Semantic"));
        semantic.parameters = {QJsonObject{
            {"key", "mode"}, {"type", "choice"}, {"label", "显示模式"},
            {"description", "纯展示说明"}, {"default", "fast"}, {"required", true},
            {"options", QJsonArray{
                QJsonObject{{"value", "fast"}, {"label", "快速"}, {"description", "旧说明"}},
                QJsonObject{{"value", "safe"}, {"label", "安全"}, {"description", "另一说明"}}}}
        }};
        const QString semanticDigest = CommandIdentityReconciler::anonymousStableKey(semantic);
        auto displayOnly = semantic;
        auto parameter = displayOnly.parameters.first().toObject();
        parameter["label"] = QStringLiteral("新的显示文案");
        parameter["description"] = QStringLiteral("新的纯展示说明");
        auto options = parameter["options"].toArray();
        auto option = options[0].toObject();
        option["label"] = QStringLiteral("新选项名");
        option["description"] = QStringLiteral("新选项说明");
        options[0] = option;
        parameter["options"] = options;
        displayOnly.parameters[0] = parameter;
        QCOMPARE(CommandIdentityReconciler::anonymousStableKey(displayOnly), semanticDigest);
        option["value"] = QStringLiteral("changed-execution-value");
        options[0] = option;
        parameter["options"] = options;
        displayOnly.parameters[0] = parameter;
        QVERIFY(CommandIdentityReconciler::anonymousStableKey(displayOnly) != semanticDigest);
        displayOnly = semantic;
        parameter = displayOnly.parameters.first().toObject();
        parameter["required"] = false;
        displayOnly.parameters[0] = parameter;
        QVERIFY(CommandIdentityReconciler::anonymousStableKey(displayOnly) != semanticDigest);

        auto constrained = command(QStringLiteral("Constrained"));
        constrained.parameters = {QJsonObject{{"key", "count"}, {"type", "integer"},
            {"min", 1}, {"max", 8}, {"step", 2}, {"default", 4}}};
        const QString constrainedDigest = CommandIdentityReconciler::anonymousStableKey(constrained);
        auto changedConstraint = constrained;
        parameter = changedConstraint.parameters.first().toObject();
        parameter["max"] = 9;
        changedConstraint.parameters[0] = parameter;
        QVERIFY(CommandIdentityReconciler::anonymousStableKey(changedConstraint) != constrainedDigest);

        auto dynamic = command(QStringLiteral("Dynamic"));
        dynamic.parameters = {QJsonObject{{"key", "account"}, {"type", "choice"},
            {"options_source", QJsonObject{{"kind", "command"}, {"executable", "query"},
                {"arguments", QJsonArray{"accounts"}}, {"format", "delimited"},
                {"value_column", 2}, {"label_column", 1}, {"value_key", "id"}, {"label_key", "name"}}}}};
        const QString dynamicDigest = CommandIdentityReconciler::anonymousStableKey(dynamic);
        auto sourceLabels = dynamic;
        parameter = sourceLabels.parameters.first().toObject();
        auto source = parameter["options_source"].toObject();
        source["label_column"] = 3;
        source["label_key"] = QStringLiteral("display_name");
        parameter["options_source"] = source;
        sourceLabels.parameters[0] = parameter;
        QCOMPARE(CommandIdentityReconciler::anonymousStableKey(sourceLabels), dynamicDigest);
        source["value_column"] = 4;
        source["value_key"] = QStringLiteral("account_id");
        parameter["options_source"] = source;
        sourceLabels.parameters[0] = parameter;
        QVERIFY(CommandIdentityReconciler::anonymousStableKey(sourceLabels) != dynamicDigest);

        QString error;
        int toolId = 0;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        originalTool.builtin = false;
        auto duplicateA = command(QStringLiteral("Duplicate A"));
        auto duplicateB = command(QStringLiteral("Duplicate B"));
        auto incoming = manifest(originalTool, {duplicateA, duplicateB});
        auto plan = CommandIdentityReconciler().plan(AutomationTool(), {}, incoming);
        QCOMPARE(plan.commands.size(), 2);
        QVERIFY(plan.commands[0].stableKey.isEmpty() && plan.commands[1].stableKey.isEmpty());
        QCOMPARE(plan.issues.size(), 2);
        QVERIFY2(database.saveManifestUpdate(plan, &toolId, &error), qPrintable(error));
        const auto saved = database.toolCommands(toolId, &error);
        QCOMPARE(saved.size(), 2);
        QCOMPARE(saved[0].name, QStringLiteral("Duplicate A"));
        QCOMPARE(saved[1].name, QStringLiteral("Duplicate B"));
        QCOMPARE(saved[0].stableKey, CommandIdentity::legacyDatabaseKey(toolId, saved[0].id));
        QCOMPARE(saved[1].stableKey, CommandIdentity::legacyDatabaseKey(toolId, saved[1].id));
        QVERIFY(saved[0].stableKey != saved[1].stableKey);
        QVERIFY(!saved[0].notificationEnabled && !saved[1].notificationEnabled);

        const auto repeated = CommandIdentityReconciler().plan(findTool(database, toolId), saved, incoming);
        QCOMPARE(repeated.commands[0].id, 0);
        QCOMPARE(repeated.commands[1].id, 0);
        QVERIFY(!repeated.commands[0].notificationEnabled && !repeated.commands[1].notificationEnabled);

        auto oneOld = saved.first();
        oneOld.stableKey = CommandIdentity::legacyDatabaseKey(toolId, oneOld.id);
        auto explicitA = command(QStringLiteral("Same semantics A"), QStringLiteral("a"));
        auto explicitB = command(QStringLiteral("Same semantics B"), QStringLiteral("b"));
        const auto oneToMany = CommandIdentityReconciler().plan(
            findTool(database, toolId), {oneOld}, manifest(findTool(database, toolId), {explicitA, explicitB}));
        QCOMPARE(oneToMany.commands[0].id, 0);
        QCOMPARE(oneToMany.commands[1].id, 0);
        QVERIFY(!oneToMany.commands[0].notificationEnabled && !oneToMany.commands[1].notificationEnabled);
        QVERIFY(!oneToMany.issues.isEmpty());

        const auto manyToOne = CommandIdentityReconciler().plan(
            findTool(database, toolId), saved, manifest(findTool(database, toolId), {explicitA}));
        QCOMPARE(manyToOne.commands.first().id, 0);
        QVERIFY(!manyToOne.commands.first().notificationEnabled);
        QVERIFY(!manyToOne.issues.isEmpty());
    }

    void preferencesAreIsolatedByCommandAndCompleteTarget()
    {
        QString error;
        int localId = 0;
        int sshId = 0;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        auto local = tool(QStringLiteral("shared-tool"));
        local.builtin = false;
        auto left = command(QStringLiteral("Same display name"), QStringLiteral("left"));
        auto right = command(QStringLiteral("Same display name"), QStringLiteral("right"));
        QVERIFY2(database.saveAutomationTool(local, {left, right}, &localId, &error), qPrintable(error));
        const auto localCommands = database.toolCommands(localId, &error);
        QCOMPARE(localCommands.size(), 2);
        const auto localLeft = identity(local, localCommands[0]);
        const auto localRight = identity(local, localCommands[1]);
        QVERIFY(database.setCommandNotificationPreference(localLeft, true, &error));
        QVERIFY(preference(database, localLeft));
        QVERIFY(!preference(database, localRight));

        auto ssh = local;
        ssh.targetType = QStringLiteral("ssh");
        ssh.sshHost = QStringLiteral("office");
        ssh.sshUser = QStringLiteral("alice");
        ssh.registrationPath = QStringLiteral("/srv/tools/manifest.json");
        ssh.workingDirectory = QStringLiteral("/srv/tools");
        QVERIFY2(database.saveAutomationTool(ssh, {left}, &sshId, &error), qPrintable(error));
        const auto sshCommands = database.toolCommands(sshId, &error);
        const auto sshLeft = identity(ssh, sshCommands.first());
        QCOMPARE(localLeft.stableKey, sshLeft.stableKey);
        QVERIFY(!(localLeft.tool == sshLeft.tool));
        QVERIFY(!preference(database, sshLeft));
        QVERIFY(database.setCommandNotificationPreference(sshLeft, true, &error));
        QVERIFY(database.setCommandNotificationPreference(localLeft, false, &error));
        QVERIFY(!preference(database, localLeft));
        QVERIFY(!preference(database, localRight));
        QVERIFY(preference(database, sshLeft));
    }

    void failedManifestSaveRollsBackAndRemovedCommandsDoNotRestorePreferences()
    {
        QString error;
        int toolId = 0;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        auto originalTool = tool();
        QVERIFY(database.saveAutomationTool(originalTool, {command(QStringLiteral("Original"), QStringLiteral("stable"))},
                                            &toolId, &error));
        auto originalCommands = database.toolCommands(toolId, &error);
        const auto originalId = originalCommands.first().id;
        QVERIFY(database.setCommandNotificationPreference(identity(originalTool, originalCommands.first()), true, &error));
        originalCommands = database.toolCommands(toolId, &error);
        QVERIFY(originalCommands.first().notificationEnabled);
        QCOMPARE(preferenceCount(), 1);

        auto updatedTool = tool();
        updatedTool.id = toolId;
        updatedTool.name = QStringLiteral("Must roll back");
        updatedTool.statePath = QStringLiteral("D:/new/state.json");
        auto kept = command(QStringLiteral("Updated"), QStringLiteral("stable"));
        kept.arguments.append(QStringLiteral("new-argument"));
        auto added = command(QStringLiteral("Added"), QStringLiteral("added"));
        auto rejected = command(QStringLiteral("reject"), QStringLiteral("rejected"));
        const auto incoming = manifest(updatedTool, {kept, added, rejected});
        const auto oldTool = findTool(database, toolId);
        const auto plan = CommandIdentityReconciler().plan(oldTool, originalCommands, incoming);
        // The execution change makes this a new identity; an exact id match still
        // takes precedence and therefore preserves the row and its preference.
        QCOMPARE(plan.commands.first().id, originalId);
        QVERIFY(plan.commands.first().notificationEnabled);
        QVERIFY2(execute(QStringLiteral(
            "CREATE TRIGGER reject_identity_command BEFORE INSERT ON tool_commands "
            "WHEN NEW.name = 'reject' BEGIN SELECT RAISE(ABORT, 'injected identity failure'); END")),
            qPrintable(error));
        int unpublished = -1;
        QVERIFY(!database.saveManifestUpdate(plan, &unpublished, &error));
        QCOMPARE(unpublished, -1);
        QVERIFY(error.contains(QStringLiteral("injected identity failure")));
        QCOMPARE(findTool(database, toolId).name, QStringLiteral("Original tool"));
        QCOMPARE(findTool(database, toolId).statePath, QStringLiteral("D:/old/state.json"));
        const auto afterFailure = database.toolCommands(toolId, &error);
        QCOMPARE(afterFailure.size(), 1);
        QCOMPARE(afterFailure.first().id, originalId);
        QCOMPARE(afterFailure.first().stableKey, originalCommands.first().stableKey);
        QCOMPARE(afterFailure.first().arguments, originalCommands.first().arguments);
        QCOMPARE(afterFailure.first().parameters, originalCommands.first().parameters);
        QVERIFY(afterFailure.first().notificationEnabled);
        QCOMPARE(preferenceCount(), 1);
        QVERIFY2(execute(QStringLiteral("DROP TRIGGER reject_identity_command")), qPrintable(error));

        const auto withoutRejected = manifest(updatedTool, {kept, added});
        const auto successful = CommandIdentityReconciler().plan(oldTool, originalCommands, withoutRejected);
        QVERIFY2(database.saveManifestUpdate(successful, nullptr, &error), qPrintable(error));
        auto commands = database.toolCommands(toolId, &error);
        QCOMPARE(commands.size(), 2);
        QCOMPARE(commands[0].id, originalId);
        QVERIFY(commands[0].notificationEnabled);
        QVERIFY(!commands[1].notificationEnabled);

        auto addedOnly = manifest(findTool(database, toolId), {added});
        auto removal = CommandIdentityReconciler().plan(findTool(database, toolId), commands, addedOnly);
        QVERIFY2(database.saveManifestUpdate(removal, nullptr, &error), qPrintable(error));
        commands = database.toolCommands(toolId, &error);
        QCOMPARE(commands.size(), 1);
        QCOMPARE(commands.first().declarationId, QStringLiteral("added"));

        auto readded = manifest(findTool(database, toolId), {added, kept});
        auto readdition = CommandIdentityReconciler().plan(findTool(database, toolId), commands, readded);
        QVERIFY(!readdition.commands[1].notificationEnabled);
        QVERIFY2(database.saveManifestUpdate(readdition, nullptr, &error), qPrintable(error));
        commands = database.toolCommands(toolId, &error);
        QCOMPARE(commands.size(), 2);
        QVERIFY(!commands[1].notificationEnabled);

        QVERIFY(database.setCommandNotificationPreference(
                    identity(findTool(database, toolId), commands.first()), true, &error));
        QVERIFY(preferenceCount() > 0);
        QVERIFY(database.deleteAutomationTool(toolId, &error));
        QCOMPARE(preferenceCount(), 0);
    }

    void explicitIdentityChangesNeverCrossInheritRowsOrPreferences()
    {
        auto currentTool = tool();
        currentTool.id = 42;
        auto oldA = command(QStringLiteral("Old A"), QStringLiteral("old-a"));
        oldA.id = 1;
        oldA.toolId = 42;
        oldA.stableKey = QStringLiteral("id:old-a");
        oldA.arguments = {QStringLiteral("worker.py"), QStringLiteral("A")};
        oldA.notificationEnabled = true;
        auto oldB = command(QStringLiteral("Old B"), QStringLiteral("old-b"));
        oldB.id = 2;
        oldB.toolId = 42;
        oldB.stableKey = QStringLiteral("id:old-b");
        oldB.arguments = {QStringLiteral("worker.py"), QStringLiteral("B")};
        oldB.notificationEnabled = true;

        auto renamedA = command(QStringLiteral("New A"), QStringLiteral("new-a"));
        renamedA.arguments = oldB.arguments;
        auto renamedB = command(QStringLiteral("New B"), QStringLiteral("new-b"));
        renamedB.arguments = oldA.arguments;
        auto incoming = manifest(currentTool, {renamedA, renamedB});
        const auto changed = CommandIdentityReconciler().plan(currentTool, {oldA, oldB}, incoming);
        QCOMPARE(changed.commands.size(), 2);
        for (const auto &command : changed.commands) {
            QCOMPARE(command.id, 0);
            QVERIFY(!command.notificationEnabled);
        }
        QCOMPARE(changed.preferenceChanges.size(), 2);
        for (const auto &change : changed.preferenceChanges)
            QVERIFY(change.action == CommandPreferenceAction::Delete);

        auto anonymous = command(QStringLiteral("Anonymous"));
        anonymous.arguments = oldA.arguments;
        const auto explicitToAnonymous = CommandIdentityReconciler().plan(
            currentTool, {oldA}, manifest(currentTool, {anonymous}));
        QCOMPARE(explicitToAnonymous.commands.first().id, 0);
        QVERIFY(!explicitToAnonymous.commands.first().notificationEnabled);
        QCOMPARE(explicitToAnonymous.preferenceChanges.size(), 1);
        QVERIFY(explicitToAnonymous.preferenceChanges.first().action == CommandPreferenceAction::Delete);

        auto legacy = command(QStringLiteral("Legacy"));
        legacy.id = 3;
        legacy.toolId = 42;
        legacy.stableKey = CommandIdentity::legacyDatabaseKey(42, 3);
        legacy.arguments = {QStringLiteral("worker.py"), QStringLiteral("legacy")};
        legacy.notificationEnabled = true;
        auto oldAnonymous = command(QStringLiteral("Old anonymous"));
        oldAnonymous.id = 4;
        oldAnonymous.toolId = 42;
        oldAnonymous.arguments = {QStringLiteral("worker.py"), QStringLiteral("anonymous")};
        oldAnonymous.stableKey = CommandIdentityReconciler::anonymousStableKey(oldAnonymous);
        oldAnonymous.notificationEnabled = true;
        auto firstExplicit = command(QStringLiteral("First explicit"), QStringLiteral("first-explicit"));
        firstExplicit.arguments = legacy.arguments;
        auto secondExplicit = command(QStringLiteral("Second explicit"), QStringLiteral("second-explicit"));
        secondExplicit.arguments = oldAnonymous.arguments;
        const auto compatible = CommandIdentityReconciler().plan(
            currentTool, {legacy, oldAnonymous}, manifest(currentTool, {firstExplicit, secondExplicit}));
        QCOMPARE(compatible.commands[0].id, legacy.id);
        QCOMPARE(compatible.commands[1].id, oldAnonymous.id);
        QVERIFY(compatible.commands[0].notificationEnabled);
        QVERIFY(compatible.commands[1].notificationEnabled);
        QCOMPARE(compatible.commands[0].stableKey, QStringLiteral("id:first-explicit"));
        QCOMPARE(compatible.commands[1].stableKey, QStringLiteral("id:second-explicit"));
    }

    void identityConflictAndAmbiguityPreserveEveryRegistrationAndPreference()
    {
        QString error;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        int groupA = 0;
        int groupB = 0;
        QVERIFY(database.addToolGroup(QStringLiteral("A group"), &groupA, &error));
        QVERIFY(database.addToolGroup(QStringLiteral("B group"), &groupB, &error));
        auto toolA = tool(QStringLiteral("tool-a"));
        toolA.groupId = groupA;
        toolA.builtin = false;
        auto toolB = tool(QStringLiteral("tool-b"));
        toolB.groupId = groupB;
        toolB.builtin = false;
        int idA = 0;
        int idB = 0;
        QVERIFY2(database.saveAutomationTool(toolA, {command(QStringLiteral("A command"), QStringLiteral("a"))},
                                             &idA, &error), qPrintable(error));
        QVERIFY2(database.saveAutomationTool(toolB, {command(QStringLiteral("B command"), QStringLiteral("b"))},
                                             &idB, &error), qPrintable(error));
        const auto commandsA = database.toolCommands(idA, &error);
        const auto commandsB = database.toolCommands(idB, &error);
        QVERIFY(database.setCommandNotificationPreference(identity(toolA, commandsA.first()), true, &error));
        QVERIFY(database.setCommandNotificationPreference(identity(toolB, commandsB.first()), true, &error));
        const QString snapshotA = ToolConfiguration::snapshot(findTool(database, idA), commandsA);
        const QString snapshotB = ToolConfiguration::snapshot(findTool(database, idB), commandsB);

        auto conflicting = manifest(findTool(database, idA),
                                    {command(QStringLiteral("Replacement"), QStringLiteral("replacement"))});
        conflicting.tool.externalId = QStringLiteral("tool-b");
        conflicting.tool.name = QStringLiteral("Must not overwrite B");
        int unpublished = -1;
        QVERIFY(!ManifestParser::save(database, idA, conflicting, &unpublished, &error));
        QCOMPARE(unpublished, -1);
        QVERIFY(error.contains(QStringLiteral("已拒绝覆盖")));
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idA), database.toolCommands(idA)), snapshotA);
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idB), database.toolCommands(idB)), snapshotB);
        QCOMPARE(findTool(database, idA).groupId, groupA);
        QCOMPARE(findTool(database, idB).groupId, groupB);
        QVERIFY(preference(database, identity(findTool(database, idA), commandsA.first())));
        QVERIFY(preference(database, identity(findTool(database, idB), commandsB.first())));
        QCOMPARE(preferenceCount(), 2);

        auto directConflict = findTool(database, idA);
        directConflict.externalId = QStringLiteral("tool-b");
        directConflict.name = QStringLiteral("Direct conflict");
        QVERIFY(!database.saveAutomationTool(directConflict, commandsA, nullptr, &error));
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idA), database.toolCommands(idA)), snapshotA);
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idB), database.toolCommands(idB)), snapshotB);

        auto duplicateB = findTool(database, idB);
        duplicateB.id = 0;
        duplicateB.name = QStringLiteral("Ambiguous duplicate");
        int duplicateId = 0;
        QVERIFY(database.addAutomationTool(duplicateB, &duplicateId, &error));
        QVERIFY(!ManifestParser::save(database, 0, conflicting, &unpublished, &error));
        QVERIFY(error.contains(QStringLiteral("无法唯一匹配")));
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idA), database.toolCommands(idA)), snapshotA);
        QCOMPARE(ToolConfiguration::snapshot(findTool(database, idB), database.toolCommands(idB)), snapshotB);
        QVERIFY(preference(database, identity(findTool(database, idA), commandsA.first())));
        QVERIFY(preference(database, identity(findTool(database, idB), commandsB.first())));
        QCOMPARE(preferenceCount(), 2);
    }

    void normalizedTargetDeletesResidualPreferenceFields()
    {
        QString error;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        auto original = tool(QStringLiteral("residual-preference"));
        original.builtin = false;
        int toolId = 0;
        QVERIFY(database.saveAutomationTool(original, {command(QStringLiteral("Stable"), QStringLiteral("stable"))},
                                            &toolId, &error));
        const auto commands = database.toolCommands(toolId, &error);
        QVERIFY2(execute(QStringLiteral(
            "INSERT INTO command_notification_preferences(tool_id, tool_external_id, target_type, "
            "wsl_distribution, wsl_user, ssh_host, ssh_user, command_key, enabled) "
            "VALUES (%1, 'residual-preference', 'windows-local', 'stale-wsl', 'stale-user', "
            "'stale-host', 'stale-ssh-user', '%2', 1)").arg(toolId).arg(commands.first().stableKey)),
            qPrintable(error));
        QCOMPARE(preferenceCount(), 1);
        ManifestUpdatePlan deletion;
        deletion.tool = findTool(database, toolId);
        deletion.commands = commands;
        CommandPreferenceChange change;
        change.action = CommandPreferenceAction::Delete;
        change.previous = identity(deletion.tool, commands.first());
        deletion.preferenceChanges = {change};
        QVERIFY2(database.saveManifestUpdate(deletion, nullptr, &error), qPrintable(error));
        QCOMPARE(preferenceCount(), 0);
        bool enabled = true;
        QVERIFY(database.commandNotificationPreference(change.previous, &enabled, &error));
        QVERIFY(!enabled);
    }

    void groupOverrideIsAtomicAndOrdinaryRepeatKeepsUserGroup()
    {
        QString error;
        AppDatabase database;
        QVERIFY2(database.open(&error), qPrintable(error));
        auto original = tool(QStringLiteral("adopt-me"));
        original.builtin = false;
        int toolId = 0;
        QVERIFY(database.saveAutomationTool(original, {command(QStringLiteral("Work"), QStringLiteral("work"))},
                                            &toolId, &error));
        auto oldCommands = database.toolCommands(toolId, &error);
        QVERIFY(database.setCommandNotificationPreference(identity(original, oldCommands.first()), true, &error));
        oldCommands = database.toolCommands(toolId, &error);
        QVERIFY(oldCommands.first().notificationEnabled);
        int builtinGroup = 0;
        QVERIFY(database.addToolGroup(QStringLiteral("系统工具"), &builtinGroup, &error));
        auto incoming = manifest(findTool(database, toolId), oldCommands);
        incoming.tool.name = QStringLiteral("Adopted declaration");
        incoming.tool.builtin = true;
        auto plan = CommandIdentityReconciler().plan(findTool(database, toolId), oldCommands, incoming);
        plan.groupOverride = true;
        plan.groupId = builtinGroup;
        QVERIFY2(execute(QStringLiteral(
            "CREATE TRIGGER reject_group_assignment BEFORE UPDATE OF group_id ON automation_tools "
            "WHEN NEW.id = %1 BEGIN SELECT RAISE(ABORT, 'injected group failure'); END").arg(toolId)),
            qPrintable(error));
        QVERIFY(!database.saveManifestUpdate(plan, nullptr, &error));
        QVERIFY(error.contains(QStringLiteral("injected group failure")));
        auto preserved = findTool(database, toolId);
        QCOMPARE(preserved.name, QStringLiteral("Original tool"));
        QCOMPARE(preserved.groupId, 0);
        QVERIFY(!preserved.builtin);
        QCOMPARE(database.toolCommands(toolId).first().stableKey, oldCommands.first().stableKey);
        QVERIFY(preference(database, identity(preserved, oldCommands.first())));
        QVERIFY2(execute(QStringLiteral("DROP TRIGGER reject_group_assignment")), qPrintable(error));
        QVERIFY2(database.saveManifestUpdate(plan, nullptr, &error), qPrintable(error));
        auto adopted = findTool(database, toolId);
        QCOMPARE(adopted.groupId, builtinGroup);
        QVERIFY(adopted.builtin);
        QVERIFY(preference(database, identity(adopted, database.toolCommands(toolId).first())));

        int userGroup = 0;
        QVERIFY(database.addToolGroup(QStringLiteral("用户分组"), &userGroup, &error));
        QVERIFY(database.setToolGroup(toolId, userGroup, &error));
        auto repeat = manifest(adopted, database.toolCommands(toolId));
        repeat.tool.groupId = 0;
        repeat.group = QStringLiteral("系统工具");
        int repeatedId = 0;
        QVERIFY2(ManifestParser::save(database, 0, repeat, &repeatedId, &error), qPrintable(error));
        QCOMPARE(repeatedId, toolId);
        QCOMPARE(findTool(database, toolId).groupId, userGroup);

        auto declared = manifest(tool(QStringLiteral("declared-group-tool")),
                                 {command(QStringLiteral("Declared"), QStringLiteral("declared"))});
        declared.group = QStringLiteral("事务内新建分组");
        int declaredId = 0;
        QVERIFY2(ManifestParser::save(database, 0, declared, &declaredId, &error), qPrintable(error));
        const auto savedDeclared = findTool(database, declaredId);
        QVERIFY(savedDeclared.groupId > 0);
        bool groupFound = false;
        for (const auto &group : database.toolGroups())
            if (group.id == savedDeclared.groupId && group.name == declared.group) groupFound = true;
        QVERIFY(groupFound);
    }
};

QTEST_GUILESS_MAIN(CommandIdentityTest)
#include "test_command_identity.moc"
