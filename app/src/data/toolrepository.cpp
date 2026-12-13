#include "toolrepository.h"
#include "repositoryhelpers.h"
#include <QSqlDatabase>
#include <QSet>
#include <QUuid>

using namespace RepositoryHelpers;

namespace {
QString toolOrderKey(int groupId) { return QStringLiteral("order.tools.%1").arg(groupId); }

struct CommandLookup {
    int toolId = 0;
    bool selfPopup = false;
    bool enabled = false;
};

void bindToolIdentity(QSqlQuery &query, const ToolIdentity &identity)
{
    const auto target = identity.target.normalized();
    query.addBindValue(text(identity.declarationId));
    query.addBindValue(text(target.targetType));
    query.addBindValue(text(target.wslDistribution));
    query.addBindValue(text(target.wslUser));
    query.addBindValue(text(target.sshHost));
    query.addBindValue(text(target.sshUser));
}

QString normalizedColumn(const QString &table, const QString &column)
{
    const QString targetType = table + QStringLiteral(".target_type");
    if (column.startsWith(QStringLiteral("wsl_"))) {
        return QStringLiteral("CASE WHEN %1 = 'wsl' THEN %2.%3 ELSE '' END")
            .arg(targetType, table, column);
    }
    return QStringLiteral("CASE WHEN %1 = 'ssh' THEN %2.%3 ELSE '' END")
        .arg(targetType, table, column);
}

QString identityPredicate(const QString &table)
{
    return table + QStringLiteral(".external_id = ? AND ") + table
        + QStringLiteral(".target_type = ? AND ")
        + normalizedColumn(table, QStringLiteral("wsl_distribution")) + QStringLiteral(" = ? AND ")
        + normalizedColumn(table, QStringLiteral("wsl_user")) + QStringLiteral(" = ? AND ")
        + normalizedColumn(table, QStringLiteral("ssh_host")) + QStringLiteral(" = ? AND ")
        + normalizedColumn(table, QStringLiteral("ssh_user")) + QStringLiteral(" = ?");
}

QString sameTargetCondition(const QString &left, const QString &right)
{
    return left + QStringLiteral(".target_type = ") + right + QStringLiteral(".target_type AND ")
        + normalizedColumn(left, QStringLiteral("wsl_distribution")) + QStringLiteral(" = ")
        + normalizedColumn(right, QStringLiteral("wsl_distribution")) + QStringLiteral(" AND ")
        + normalizedColumn(left, QStringLiteral("wsl_user")) + QStringLiteral(" = ")
        + normalizedColumn(right, QStringLiteral("wsl_user")) + QStringLiteral(" AND ")
        + normalizedColumn(left, QStringLiteral("ssh_host")) + QStringLiteral(" = ")
        + normalizedColumn(right, QStringLiteral("ssh_host")) + QStringLiteral(" AND ")
        + normalizedColumn(left, QStringLiteral("ssh_user")) + QStringLiteral(" = ")
        + normalizedColumn(right, QStringLiteral("ssh_user"));
}

bool ensureIdentityAvailable(const QSqlDatabase &database, const AppDatabase::AutomationTool &tool,
                             int currentId, QString *errorMessage)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral("SELECT id FROM automation_tools WHERE ") + identityPredicate(QStringLiteral("automation_tools")));
    bindToolIdentity(query, ToolIdentity::fromTool(tool));
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    QList<int> matches;
    while (query.next()) matches.append(query.value(0).toInt());
    if (query.lastError().isValid()) {
        setError(errorMessage, query);
        return false;
    }
    for (const int match : matches) {
        if (match == currentId) continue;
        if (errorMessage) {
            *errorMessage = QStringLiteral("同一执行目标下已存在工具 id“%1”（注册行 %2），已拒绝覆盖；原工具、命令和双方提醒均保留。")
                                .arg(tool.externalId).arg(match);
        }
        return false;
    }
    if (currentId <= 0 && !matches.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("工具身份匹配不唯一或需要显式更新，已拒绝新增。");
        return false;
    }
    return true;
}

bool lookupCommand(const QSqlDatabase &database, const CommandIdentity &identity,
                   CommandLookup *result, QString *errorMessage)
{
    if (identity.stableKey.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("命令身份不完整。");
        return false;
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "SELECT t.id, c.self_popup, COALESCE(p.enabled, 0) "
        "FROM automation_tools t JOIN tool_commands c ON c.tool_id = t.id "
        "LEFT JOIN command_notification_preferences p ON p.tool_id = t.id AND p.command_key = c.stable_key "
        "AND p.tool_external_id = t.external_id AND ")
        + sameTargetCondition(QStringLiteral("p"), QStringLiteral("t"))
        + QStringLiteral(" WHERE ") + identityPredicate(QStringLiteral("t"))
        + QStringLiteral(" AND c.stable_key = ?"));
    bindToolIdentity(query, identity.tool);
    query.addBindValue(identity.stableKey);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    if (!query.next()) {
        if (errorMessage) *errorMessage = QStringLiteral("命令身份不存在或无法唯一匹配。");
        return false;
    }
    result->toolId = query.value(0).toInt();
    result->selfPopup = query.value(1).toBool();
    result->enabled = result->selfPopup ? false : query.value(2).toBool();
    if (query.next()) {
        if (errorMessage) *errorMessage = QStringLiteral("命令身份不存在或无法唯一匹配。");
        return false;
    }
    return true;
}

bool deletePreference(const QSqlDatabase &database, const CommandIdentity &identity,
                      QString *errorMessage)
{
    const auto target = identity.tool.target.normalized();
    QSqlQuery query(database);
    if (target.targetType == QStringLiteral("wsl")) {
        query.prepare(QStringLiteral(
            "DELETE FROM command_notification_preferences WHERE tool_external_id = ? "
            "AND target_type = ? AND wsl_distribution = ? AND wsl_user = ? AND command_key = ?"));
        query.addBindValue(text(identity.tool.declarationId));
        query.addBindValue(text(target.targetType));
        query.addBindValue(text(target.wslDistribution));
        query.addBindValue(text(target.wslUser));
    } else if (target.targetType == QStringLiteral("ssh")) {
        query.prepare(QStringLiteral(
            "DELETE FROM command_notification_preferences WHERE tool_external_id = ? "
            "AND target_type = ? AND ssh_host = ? AND ssh_user = ? AND command_key = ?"));
        query.addBindValue(text(identity.tool.declarationId));
        query.addBindValue(text(target.targetType));
        query.addBindValue(text(target.sshHost));
        query.addBindValue(text(target.sshUser));
    } else {
        query.prepare(QStringLiteral(
            "DELETE FROM command_notification_preferences WHERE tool_external_id = ? "
            "AND target_type = ? AND command_key = ?"));
        query.addBindValue(text(identity.tool.declarationId));
        query.addBindValue(text(target.targetType));
    }
    query.addBindValue(identity.stableKey);
    if (query.exec()) return true;
    setError(errorMessage, query);
    return false;
}

bool upsertPreference(const QSqlDatabase &database, int toolId, const CommandIdentity &identity,
                      bool enabled, QString *errorMessage)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO command_notification_preferences(tool_id, tool_external_id, target_type, "
        "wsl_distribution, wsl_user, ssh_host, ssh_user, command_key, enabled) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(tool_external_id, target_type, wsl_distribution, wsl_user, "
        "ssh_host, ssh_user, command_key) DO UPDATE SET tool_id = excluded.tool_id, enabled = excluded.enabled"));
    query.addBindValue(toolId);
    bindToolIdentity(query, identity.tool);
    query.addBindValue(identity.stableKey);
    query.addBindValue(enabled ? 1 : 0);
    if (query.exec()) return true;
    setError(errorMessage, query);
    return false;
}
} // namespace

QList<AppDatabase::ToolGroup> ToolRepository::toolGroups(QString *errorMessage, bool includeUngrouped) const
{
    QList<ToolGroup> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    if (!query.exec(QStringLiteral("SELECT id, name, sort_order FROM tool_groups ORDER BY sort_order, name"))) {
        setError(errorMessage, query);
        return result;
    }
    while (query.next()) {
        ToolGroup group;
        group.id = query.value(0).toInt();
        group.name = query.value(1).toString();
        group.sortOrder = query.value(2).toInt();
        result.append(group);
    }
    if (includeUngrouped) result.append(ToolGroup{});
    applySiblingOrder(result, setting(QStringLiteral("order.tool_groups")), [](const auto &) { return true; });
    return result;
}

bool ToolRepository::addToolGroup(const QString &name, int *groupId, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("INSERT INTO tool_groups(name, sort_order) VALUES (?, COALESCE((SELECT MAX(sort_order) + 1 FROM tool_groups), 0))"));
    query.addBindValue(name);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    if (groupId != nullptr) {
        *groupId = query.lastInsertId().toInt();
    }
    return true;
}

bool ToolRepository::renameToolGroup(int id, const QString &name, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE tool_groups SET name = ? WHERE id = ?"));
    query.addBindValue(name);
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ToolRepository::deleteToolGroup(int id, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM tool_groups WHERE id = ?"));
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

QList<AppDatabase::AutomationTool> ToolRepository::automationTools(int groupId, QString *errorMessage) const
{
    QList<AutomationTool> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    if (groupId > 0) {
        query.prepare(QStringLiteral(
            "SELECT id, external_id, COALESCE(group_id, 0), name, description, target_type, registration_path, state_path, "
            "ssh_host, working_directory, refresh_enabled, refresh_mode, refresh_interval_seconds, daily_refresh_time, builtin, wsl_distribution, wsl_user, ssh_user, customized, environment "
            "FROM automation_tools WHERE group_id = ? ORDER BY name"));
        query.addBindValue(groupId);
    } else {
        query.prepare(QStringLiteral(
            "SELECT id, external_id, COALESCE(group_id, 0), name, description, target_type, registration_path, state_path, "
            "ssh_host, working_directory, refresh_enabled, refresh_mode, refresh_interval_seconds, daily_refresh_time, builtin, wsl_distribution, wsl_user, ssh_user, customized, environment "
            "FROM automation_tools ORDER BY name"));
    }
    if (!query.exec()) {
        setError(errorMessage, query);
        return result;
    }
    while (query.next()) {
        AutomationTool tool;
        tool.id = query.value(0).toInt();
        tool.externalId = query.value(1).toString();
        tool.groupId = query.value(2).toInt();
        tool.name = query.value(3).toString();
        tool.description = query.value(4).toString();
        tool.targetType = query.value(5).toString();
        tool.registrationPath = query.value(6).toString();
        tool.statePath = query.value(7).toString();
        tool.sshHost = query.value(8).toString();
        tool.workingDirectory = query.value(9).toString();
        tool.refreshEnabled = query.value(10).toInt() != 0;
        tool.refreshMode = query.value(11).toString();
        if (tool.refreshMode.isEmpty()) {
            tool.refreshMode = QStringLiteral("interval");
        }
        tool.refreshIntervalSeconds = qMax(60, query.value(12).toInt());
        tool.dailyRefreshTime = query.value(13).toString();
        if (tool.dailyRefreshTime.isEmpty()) {
            tool.dailyRefreshTime = QStringLiteral("08:00");
        }
        tool.builtin = query.value(14).toInt() != 0;
        tool.wslDistribution = query.value(15).toString();
        tool.wslUser = query.value(16).toString();
        tool.sshUser = query.value(17).toString();
        tool.customized = query.value(18).toBool();
        tool.environment = QJsonDocument::fromJson(query.value(19).toString().toUtf8()).object();
        result.append(tool);
    }
    if (query.lastError().isValid()) {
        setError(errorMessage, query);
        return {};
    }
    QSet<int> groups;
    for (const auto &tool : result) groups.insert(tool.groupId);
    for (int id : groups)
        applySiblingOrder(result, setting(toolOrderKey(id)), [id](const auto &tool) { return tool.groupId == id; });
    return result;
}

bool ToolRepository::addAutomationTool(AutomationTool tool,
                                       int *toolId,
                                       QString *errorMessage)
{
    tool = ToolIdentity::normalizedTool(tool);
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "INSERT INTO automation_tools(external_id, group_id, name, description, target_type, registration_path, state_path, "
        "ssh_host, working_directory, refresh_enabled, refresh_mode, refresh_interval_seconds, daily_refresh_time, builtin, wsl_distribution, wsl_user, ssh_user, customized, environment) "
        "VALUES (?, NULLIF(?, 0), ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
    query.addBindValue(text(tool.externalId));
    query.addBindValue(tool.groupId);
    query.addBindValue(text(tool.name));
    query.addBindValue(text(tool.description));
    query.addBindValue(text(tool.targetType));
    query.addBindValue(text(tool.registrationPath));
    query.addBindValue(text(tool.statePath));
    query.addBindValue(text(tool.sshHost));
    query.addBindValue(text(tool.workingDirectory));
    query.addBindValue(tool.refreshEnabled ? 1 : 0);
    query.addBindValue(tool.refreshMode.isEmpty() ? QStringLiteral("interval") : tool.refreshMode);
    query.addBindValue(qMax(60, tool.refreshIntervalSeconds));
    query.addBindValue(tool.dailyRefreshTime.isEmpty() ? QStringLiteral("08:00") : tool.dailyRefreshTime);
    query.addBindValue(tool.builtin ? 1 : 0);
    query.addBindValue(text(tool.wslDistribution));
    query.addBindValue(text(tool.wslUser));
    query.addBindValue(text(tool.sshUser));
    query.addBindValue(tool.customized ? 1 : 0);
    query.addBindValue(QString::fromUtf8(QJsonDocument(tool.environment).toJson(QJsonDocument::Compact)));
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    if (toolId != nullptr) {
        *toolId = query.lastInsertId().toInt();
    }
    return true;
}

bool ToolRepository::updateAutomationTool(AutomationTool tool, QString *errorMessage)
{
    tool = ToolIdentity::normalizedTool(tool);
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    // Built-in ownership is app-managed, not part of the manifest. Startup sync
    // may promote a registration, but reload/re-import must never demote one.
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "UPDATE automation_tools SET external_id = ?, name = ?, description = ?, target_type = ?, "
        "registration_path = ?, state_path = ?, ssh_host = ?, working_directory = ?, "
        "builtin = MAX(builtin, ?), wsl_distribution = ?, wsl_user = ?, ssh_user = ?, customized = ?, environment = ? WHERE id = ?"));
    query.addBindValue(text(tool.externalId));
    query.addBindValue(text(tool.name));
    query.addBindValue(text(tool.description));
    query.addBindValue(text(tool.targetType));
    query.addBindValue(text(tool.registrationPath));
    query.addBindValue(text(tool.statePath));
    query.addBindValue(text(tool.sshHost));
    query.addBindValue(text(tool.workingDirectory));
    query.addBindValue(tool.builtin ? 1 : 0);
    query.addBindValue(text(tool.wslDistribution));
    query.addBindValue(text(tool.wslUser));
    query.addBindValue(text(tool.sshUser));
    query.addBindValue(tool.customized ? 1 : 0);
    query.addBindValue(QString::fromUtf8(QJsonDocument(tool.environment).toJson(QJsonDocument::Compact)));
    query.addBindValue(tool.id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ToolRepository::setToolGroup(int toolId, int groupId, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE automation_tools SET group_id = NULLIF(?, 0) WHERE id = ?"));
    query.addBindValue(groupId);
    query.addBindValue(toolId);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ToolRepository::deleteAutomationTool(int id, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM automation_tools WHERE id = ?"));
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}


bool ToolRepository::updateToolRefreshSettings(int id,
                                               bool enabled,
                                               const QString &mode,
                                               int intervalSeconds,
                                               const QString &dailyTime,
                                               QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "UPDATE automation_tools SET refresh_enabled = ?, refresh_mode = ?, "
        "refresh_interval_seconds = ?, daily_refresh_time = ? WHERE id = ?"));
    query.addBindValue(enabled ? 1 : 0);
    query.addBindValue(mode.isEmpty() ? QStringLiteral("interval") : mode);
    query.addBindValue(qMax(60, intervalSeconds));
    query.addBindValue(dailyTime.isEmpty() ? QStringLiteral("08:00") : dailyTime);
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}


QList<AppDatabase::ToolCommand> ToolRepository::toolCommands(int toolId, QString *errorMessage) const
{
    QList<ToolCommand> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "SELECT c.id, c.tool_id, c.name, c.description, c.executable, c.arguments, c.parameters, "
        "c.interactive, c.high_risk, c.arguments_json, c.enabled, c.stable_key, c.self_popup, "
        "c.background, c.background_timeout_seconds, COALESCE(p.enabled, 0), c.control "
        "FROM tool_commands c JOIN automation_tools t ON t.id = c.tool_id "
        "LEFT JOIN command_notification_preferences p ON p.tool_id = c.tool_id AND p.command_key = c.stable_key "
        "AND p.tool_external_id = t.external_id AND ")
        + sameTargetCondition(QStringLiteral("p"), QStringLiteral("t"))
        + QStringLiteral(" WHERE c.tool_id = ? ORDER BY c.position, c.id"));
    query.addBindValue(toolId);
    if (!query.exec()) {
        setError(errorMessage, query);
        return result;
    }
    while (query.next()) {
        ToolCommand command;
        command.id = query.value(0).toInt();
        command.toolId = query.value(1).toInt();
        command.name = query.value(2).toString();
        command.description = query.value(3).toString();
        command.executable = query.value(4).toString();
        command.arguments = query.value(5).toString().split(QChar('\x1f'), Qt::SkipEmptyParts);
        // New registrations preserve empty strings and separator characters. Old
        // rows retain the legacy representation until their manifest is reloaded.
        const auto argumentsJson = QJsonDocument::fromJson(query.value(9).toString().toUtf8());
        if (argumentsJson.isArray()) {
            command.arguments.clear();
            for (const auto &argument : argumentsJson.array()) command.arguments.append(argument.toString());
        }
        command.parameters = QJsonDocument::fromJson(query.value(6).toString().toUtf8()).array();
        command.interactive = query.value(7).toInt() != 0;
        command.highRisk = query.value(8).toInt() != 0;
        command.enabled = query.value(10).toBool();
        command.stableKey = query.value(11).toString();
        if (command.stableKey.startsWith(QStringLiteral("id:"))) {
            command.declarationId = command.stableKey.mid(3);
        }
        command.selfPopup = query.value(12).toBool();
        command.background = query.value(13).toBool();
        command.backgroundTimeoutSeconds = query.value(14).toInt();
        command.notificationEnabled = !command.selfPopup && query.value(15).toBool();
        command.control = query.value(16).toBool();
        result.append(command);
    }
    return result;
}

bool ToolRepository::insertToolCommand(const ToolCommand &command, int *commandId, QString *errorMessage)
{
    auto database = QSqlDatabase::database(connectionName_);
    const bool allocateLegacyKey = command.stableKey.isEmpty() && command.id <= 0;
    const QString initialKey = !command.stableKey.isEmpty() ? command.stableKey
        : command.id > 0 ? CommandIdentity::legacyDatabaseKey(command.toolId, command.id)
        : QStringLiteral("pending:") + QUuid::createUuid().toString(QUuid::Id128);
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO tool_commands(tool_id, name, description, executable, arguments, parameters, "
        "interactive, high_risk, arguments_json, enabled, id, position, stable_key, self_popup, "
        "background, background_timeout_seconds, control) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, NULLIF(?,0), "
        "(SELECT COALESCE(MAX(position),-1)+1 FROM tool_commands WHERE tool_id = ?), ?, ?, ?, ?, ?)"));
    query.addBindValue(command.toolId);
    query.addBindValue(text(command.name));
    query.addBindValue(text(command.description));
    query.addBindValue(text(command.executable));
    query.addBindValue(text(command.arguments.join(QChar('\x1f'))));
    query.addBindValue(command.parameters.isEmpty()
                           ? QStringLiteral("")
                           : QString::fromUtf8(QJsonDocument(command.parameters).toJson(QJsonDocument::Compact)));
    query.addBindValue(command.interactive ? 1 : 0);
    query.addBindValue(command.highRisk ? 1 : 0);
    query.addBindValue(QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(command.arguments)).toJson(QJsonDocument::Compact)));
    query.addBindValue(command.enabled ? 1 : 0);
    query.addBindValue(command.id);
    query.addBindValue(command.toolId);
    query.addBindValue(initialKey);
    query.addBindValue(command.selfPopup ? 1 : 0);
    query.addBindValue(command.background ? 1 : 0);
    query.addBindValue(command.backgroundTimeoutSeconds);
    query.addBindValue(command.control ? 1 : 0);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    const int id = command.id > 0 ? command.id : query.lastInsertId().toInt();
    if (allocateLegacyKey) {
        QSqlQuery backfill(database);
        backfill.prepare(QStringLiteral("UPDATE tool_commands SET stable_key = ? WHERE id = ? AND tool_id = ?"));
        backfill.addBindValue(CommandIdentity::legacyDatabaseKey(command.toolId, id));
        backfill.addBindValue(id);
        backfill.addBindValue(command.toolId);
        if (!backfill.exec()) {
            setError(errorMessage, backfill);
            return false;
        }
    }
    if (commandId) *commandId = id;
    return true;
}

bool ToolRepository::addToolCommand(const ToolCommand &command, int *commandId, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    int id = 0;
    if (!insertToolCommand(command, &id, errorMessage)) {
        database.rollback();
        return false;
    }
    if (!synchronizeCommandPreferencesInTransaction(command.toolId, AutomationTool(), errorMessage)) {
        database.rollback();
        return false;
    }
    if (!database.commit()) {
        const QString error = database.lastError().text();
        database.rollback();
        return fail(errorMessage, error);
    }
    if (commandId) *commandId = id;
    return true;
}

bool ToolRepository::replaceToolCommands(int toolId, const QList<ToolCommand> &commands, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    QSqlDatabase database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    AutomationTool tool;
    bool found = false;
    QString readError;
    const auto tools = automationTools(0, &readError);
    for (const auto &candidate : tools) {
        if (candidate.id == toolId) {
            tool = candidate;
            found = true;
            break;
        }
    }
    if (!readError.isEmpty() || !found) {
        database.rollback();
        return fail(errorMessage, !readError.isEmpty() ? readError : QStringLiteral("工具注册已不存在。"));
    }
    if (!replaceToolCommandsInTransaction(toolId, commands, errorMessage)
        || !synchronizeCommandPreferencesInTransaction(toolId, tool, errorMessage)) {
        database.rollback();
        return false;
    }
    if (!database.commit()) {
        const QString error = database.lastError().text();
        database.rollback();
        return fail(errorMessage, error);
    }
    return true;
}

bool ToolRepository::saveAutomationTool(const AutomationTool &tool, const QList<ToolCommand> &commands,
                                        int *toolId, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    const AutomationTool normalized = ToolIdentity::normalizedTool(tool);
    int id = normalized.id;
    if (id > 0) {
        QSqlQuery exists(database);
        exists.prepare(QStringLiteral("SELECT id FROM automation_tools WHERE id = ?"));
        exists.addBindValue(id);
        if (!exists.exec() || !exists.next() || exists.next()) {
            const QString error = exists.lastError().isValid() ? exists.lastError().text()
                                                              : QStringLiteral("工具注册已不存在或无法唯一匹配。");
            database.rollback();
            return fail(errorMessage, error);
        }
    }
    if (!ensureIdentityAvailable(database, normalized, id, errorMessage)) {
        database.rollback();
        return false;
    }
    QList<ToolCommand> prepared = commands;
    for (auto &command : prepared) {
        if (command.stableKey.isEmpty() && !command.declarationId.trimmed().isEmpty()) {
            command.stableKey = QStringLiteral("id:") + command.declarationId;
        }
    }
    const bool saved = id > 0 ? updateAutomationTool(normalized, errorMessage)
                              : addAutomationTool(normalized, &id, errorMessage);
    AutomationTool savedTool = normalized;
    savedTool.id = id;
    if (!saved || !replaceToolCommandsInTransaction(id, prepared, errorMessage)
        || !synchronizeCommandPreferencesInTransaction(id, savedTool, errorMessage)) {
        database.rollback();
        return false;
    }
    if (!database.commit()) {
        const QString error = database.lastError().text();
        database.rollback();
        return fail(errorMessage, error);
    }
    if (toolId) *toolId = id;
    return true;
}

bool ToolRepository::saveManifestUpdate(const ManifestUpdatePlan &plan,
                                        int *toolId, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    AutomationTool tool = ToolIdentity::normalizedTool(plan.tool);
    int id = tool.id;
    if (id > 0) {
        QSqlQuery exists(database);
        exists.prepare(QStringLiteral("SELECT id FROM automation_tools WHERE id = ?"));
        exists.addBindValue(id);
        if (!exists.exec() || !exists.next() || exists.next()) {
            const QString error = exists.lastError().isValid() ? exists.lastError().text()
                                                              : QStringLiteral("工具注册已不存在或无法唯一匹配。");
            database.rollback();
            return fail(errorMessage, error);
        }
    }
    if (!ensureIdentityAvailable(database, tool, id, errorMessage)) {
        database.rollback();
        return false;
    }

    int resolvedGroup = tool.groupId;
    if (plan.groupOverride) {
        resolvedGroup = plan.groupId;
        if (resolvedGroup > 0) {
            QSqlQuery group(database);
            group.prepare(QStringLiteral("SELECT id FROM tool_groups WHERE id = ?"));
            group.addBindValue(resolvedGroup);
            if (!group.exec() || !group.next() || group.next()) {
                const QString error = group.lastError().isValid() ? group.lastError().text()
                                                                  : QStringLiteral("目标工具分组不存在或无法唯一匹配。");
                database.rollback();
                return fail(errorMessage, error);
            }
        } else if (!plan.groupName.trimmed().isEmpty()) {
            const QString name = plan.groupName.trimmed();
            QSqlQuery groups(database);
            groups.prepare(QStringLiteral("SELECT id FROM tool_groups WHERE name = ?"));
            groups.addBindValue(name);
            if (!groups.exec()) {
                setError(errorMessage, groups);
                database.rollback();
                return false;
            }
            QList<int> matches;
            while (groups.next()) matches.append(groups.value(0).toInt());
            if (matches.size() > 1) {
                database.rollback();
                return fail(errorMessage, QStringLiteral("目标工具分组名称无法唯一匹配。"));
            }
            if (matches.isEmpty() && !addToolGroup(name, &resolvedGroup, errorMessage)) {
                database.rollback();
                return false;
            }
            if (!matches.isEmpty()) resolvedGroup = matches.first();
        }
        tool.groupId = resolvedGroup;
    }

    const bool saved = id > 0 ? updateAutomationTool(tool, errorMessage)
                              : addAutomationTool(tool, &id, errorMessage);
    if (!saved || (plan.groupOverride && !setToolGroup(id, resolvedGroup, errorMessage))
        || !replaceToolCommandsInTransaction(id, plan.commands, errorMessage)) {
        database.rollback();
        return false;
    }
    for (const auto &change : plan.preferenceChanges) {
        if (!change.previous.stableKey.isEmpty()
            && !deletePreference(database, change.previous, errorMessage)) {
            database.rollback();
            return false;
        }
        if (change.action == CommandPreferenceAction::Delete) continue;
        if (change.current.stableKey.isEmpty()) {
            database.rollback();
            return fail(errorMessage, QStringLiteral("命令提醒计划包含空稳定键。"));
        }
        bool enabled = change.enabled;
        for (const auto &command : plan.commands) {
            if (command.stableKey == change.current.stableKey && command.selfPopup) enabled = false;
        }
        if (!upsertPreference(database, id, change.current, enabled, errorMessage)) {
            database.rollback();
            return false;
        }
    }
    tool.id = id;
    if (!synchronizeCommandPreferencesInTransaction(id, tool, errorMessage)) {
        database.rollback();
        return false;
    }
    if (plan.rememberBuiltinGroup
        && (!plan.groupOverride || resolvedGroup <= 0
            || !setSetting(QStringLiteral("automation.builtin_group_id"),
                           QString::number(resolvedGroup), errorMessage))) {
        database.rollback();
        return fail(errorMessage, errorMessage && !errorMessage->isEmpty()
            ? *errorMessage : QStringLiteral("内置工具分组标记无效。"));
    }
    if (!database.commit()) {
        const QString error = database.lastError().text();
        database.rollback();
        return fail(errorMessage, error);
    }
    if (toolId) *toolId = id;
    return true;
}

bool ToolRepository::commandNotificationPreference(const CommandIdentity &identity,
                                                   bool *enabled, QString *errorMessage) const
{
    if (enabled == nullptr) return fail(errorMessage, QStringLiteral("提醒状态输出不能为空。"));
    *enabled = false;
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    CommandLookup lookup;
    if (!lookupCommand(QSqlDatabase::database(connectionName_), identity, &lookup, errorMessage)) return false;
    *enabled = lookup.enabled;
    return true;
}

bool ToolRepository::setCommandNotificationPreference(const CommandIdentity &identity,
                                                      bool enabled, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    CommandLookup lookup;
    if (!lookupCommand(database, identity, &lookup, errorMessage)) {
        database.rollback();
        return false;
    }
    if (lookup.selfPopup && enabled) {
        database.rollback();
        return fail(errorMessage, QStringLiteral("该命令已自带弹窗提醒"));
    }
    if (!upsertPreference(database, lookup.toolId, identity, lookup.selfPopup ? false : enabled, errorMessage)) {
        database.rollback();
        return false;
    }
    if (!database.commit()) {
        const QString error = database.lastError().text();
        database.rollback();
        return fail(errorMessage, error);
    }
    return true;
}

bool ToolRepository::replaceToolCommandsInTransaction(int toolId, const QList<ToolCommand> &commands,
                                                      QString *errorMessage)
{
    auto database = QSqlDatabase::database(connectionName_);
    QSqlQuery clear(database);
    clear.prepare(QStringLiteral("DELETE FROM tool_commands WHERE tool_id = ?"));
    clear.addBindValue(toolId);
    if (!clear.exec()) {
        setError(errorMessage, clear);
        return false;
    }
    for (ToolCommand command : commands) {
        command.toolId = toolId;
        if (!insertToolCommand(command, nullptr, errorMessage)) return false;
    }
    return true;
}

bool ToolRepository::synchronizeCommandPreferencesInTransaction(
    int toolId, const AutomationTool &tool, QString *errorMessage)
{
    auto database = QSqlDatabase::database(connectionName_);
    // A blank tool is used only by standalone addToolCommand. In that case the
    // command is new, so only self-popup cleanup is needed.
    if (!tool.externalId.isNull()) {
        QSqlQuery cleanup(database);
        const QString preference = QStringLiteral("command_notification_preferences");
        cleanup.prepare(QStringLiteral(
            "DELETE FROM command_notification_preferences WHERE tool_id = ? AND ("
            "tool_external_id <> ? OR target_type <> ? OR ")
            + normalizedColumn(preference, QStringLiteral("wsl_distribution")) + QStringLiteral(" <> ? OR ")
            + normalizedColumn(preference, QStringLiteral("wsl_user")) + QStringLiteral(" <> ? OR ")
            + normalizedColumn(preference, QStringLiteral("ssh_host")) + QStringLiteral(" <> ? OR ")
            + normalizedColumn(preference, QStringLiteral("ssh_user")) + QStringLiteral(" <> ? OR ")
            + QStringLiteral("command_key NOT IN (SELECT stable_key FROM tool_commands WHERE tool_id = ?))"));
        cleanup.addBindValue(toolId);
        bindToolIdentity(cleanup, ToolIdentity::fromTool(tool));
        cleanup.addBindValue(toolId);
        if (!cleanup.exec()) {
            setError(errorMessage, cleanup);
            return false;
        }
    }
    QSqlQuery selfPopup(database);
    selfPopup.prepare(QStringLiteral(
        "UPDATE command_notification_preferences SET enabled = 0 WHERE tool_id = ? AND enabled <> 0 "
        "AND command_key IN (SELECT stable_key FROM tool_commands WHERE tool_id = ? AND self_popup = 1)"));
    selfPopup.addBindValue(toolId);
    selfPopup.addBindValue(toolId);
    if (!selfPopup.exec()) {
        setError(errorMessage, selfPopup);
        return false;
    }
    return true;
}

bool ToolRepository::reorderToolGroups(const QList<int> &ids, QString *errorMessage)
{
    return saveSiblingOrder(QStringLiteral("order.tool_groups"), QStringLiteral("SELECT id FROM tool_groups UNION ALL SELECT 0"), {}, ids, errorMessage);
}

bool ToolRepository::reorderTools(int groupId, const QList<int> &ids, QString *errorMessage)
{
    return saveSiblingOrder(toolOrderKey(groupId), QStringLiteral("SELECT id FROM automation_tools WHERE COALESCE(group_id, 0) = ?"),
                            {groupId}, ids, errorMessage);
}
