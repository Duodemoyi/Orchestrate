#include "workspacerepository.h"

#include "projectrepository.h"
#include "repositoryhelpers.h"
#include "toolrepository.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTextBoundaryFinder>
#include <QVariant>

using RepositoryHelpers::setError;

namespace {

int persistedKind(RecentKind kind)
{
    return static_cast<int>(kind);
}

QString noteIconName(NoteIcon icon)
{
    return icon == NoteIcon::Idea ? QStringLiteral("idea") : QStringLiteral("plan");
}

int explicitLineCount(const QString &text)
{
    int lines = 1;
    for (int index = 0; index < text.size(); ++index) {
        const QChar character = text.at(index);
        if (character == QLatin1Char('\r')) {
            if (index + 1 < text.size() && text.at(index + 1) == QLatin1Char('\n')) ++index;
            ++lines;
        } else if (character == QLatin1Char('\n') || character == QChar(0x2028) || character == QChar(0x2029)) {
            ++lines;
        }
    }
    return lines;
}

} // namespace

bool WorkspaceRepository::validReference(const RecentObjectRef &object, QString *errorMessage)
{
    if ((object.kind != RecentKind::Project && object.kind != RecentKind::Tool) || object.stableKey.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("最近访问引用无效。");
        return false;
    }
    if (object.kind == RecentKind::Project) {
        bool valid = false;
        const int id = object.stableKey.toInt(&valid);
        if (!valid || id <= 0 || QString::number(id) != object.stableKey) {
            if (errorMessage) *errorMessage = QStringLiteral("项目最近访问键必须是规范十进制数据库 id。");
            return false;
        }
    }
    return true;
}

bool WorkspaceRepository::validNote(const PersonalNote &note, QString *errorMessage)
{
    if (note.icon != NoteIcon::Plan && note.icon != NoteIcon::Idea) {
        if (errorMessage) *errorMessage = QStringLiteral("个人提醒图标无效。");
        return false;
    }
    QTextBoundaryFinder boundaries(QTextBoundaryFinder::Grapheme, note.text);
    int graphemes = 0;
    while (boundaries.toNextBoundary() != -1) ++graphemes;
    if (graphemes > NoteGraphemeLimit) {
        if (errorMessage) *errorMessage = QStringLiteral("个人提醒最多保存 300 个 Unicode 字素簇。");
        return false;
    }
    if (explicitLineCount(note.text) > NoteLineLimit) {
        if (errorMessage) *errorMessage = QStringLiteral("个人提醒最多保存 4 个显式文本行。");
        return false;
    }
    return true;
}

bool WorkspaceRepository::commit(QSqlDatabase &database, QString *errorMessage) const
{
    if (database.commit()) return true;
    const QString message = database.lastError().text();
    database.rollback();
    return fail(errorMessage, message.isEmpty() ? QStringLiteral("无法提交工作台事务。") : message);
}

bool WorkspaceRepository::removeObjectInTransaction(const RecentObjectRef &object, QString *errorMessage) const
{
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM workspace_recent_objects WHERE object_type=? AND stable_key=?"));
    query.addBindValue(persistedKind(object.kind));
    query.addBindValue(object.stableKey);
    if (query.exec()) return true;
    setError(errorMessage, query);
    return false;
}

bool WorkspaceRepository::removeObject(const RecentObjectRef &object, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!validReference(object, errorMessage)) return false;
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    if (!removeObjectInTransaction(object, errorMessage)) {
        database.rollback();
        return false;
    }
    return commit(database, errorMessage);
}

bool WorkspaceRepository::recordOpen(const RecentObjectRef &object, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!validReference(object, errorMessage)) return false;
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());

    const auto rollback = [&database] { database.rollback(); };
    if (!removeObjectInTransaction(object, errorMessage)) {
        rollback();
        return false;
    }

    QSqlQuery insert(database);
    insert.prepare(QStringLiteral(
        "INSERT INTO workspace_recent_objects(object_type,stable_key,opened_at) VALUES(?,?,?)"));
    insert.addBindValue(persistedKind(object.kind));
    insert.addBindValue(object.stableKey);
    insert.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    if (!insert.exec()) {
        setError(errorMessage, insert);
        rollback();
        return false;
    }

    QSqlQuery prune(database);
    prune.prepare(QStringLiteral(
        "DELETE FROM workspace_recent_objects WHERE object_type=? AND sequence NOT IN ("
        "SELECT sequence FROM workspace_recent_objects WHERE object_type=? "
        "ORDER BY sequence DESC LIMIT ?)"));
    prune.addBindValue(persistedKind(object.kind));
    prune.addBindValue(persistedKind(object.kind));
    prune.addBindValue(RecentLimit);
    if (!prune.exec()) {
        setError(errorMessage, prune);
        rollback();
        return false;
    }
    return commit(database, errorMessage);
}

QList<RecentObject> WorkspaceRepository::recentObjects(RecentKind kind, QString *errorMessage) const
{
    QList<RecentObject> result;
    if (errorMessage) errorMessage->clear();
    if (kind != RecentKind::Project && kind != RecentKind::Tool) {
        fail(errorMessage, QStringLiteral("最近访问类型无效。"));
        return result;
    }
    if (!isOpen()) {
        fail(errorMessage, QStringLiteral("数据库尚未打开。"));
        return result;
    }

    auto database = QSqlDatabase::database(connectionName_);
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "SELECT sequence,stable_key,opened_at FROM workspace_recent_objects "
        "WHERE object_type=? ORDER BY sequence DESC LIMIT ?"));
    query.addBindValue(persistedKind(kind));
    query.addBindValue(RecentLimit);
    if (!query.exec()) {
        setError(errorMessage, query);
        return {};
    }
    while (query.next()) {
        RecentObject object;
        object.ref = {kind, query.value(1).toString()};
        object.sequence = query.value(0).toLongLong();
        object.openedAt = QDateTime::fromString(query.value(2).toString(), Qt::ISODateWithMs);
        result.append(object);
    }
    if (query.lastError().isValid()) {
        setError(errorMessage, query);
        return {};
    }
    if (result.isEmpty()) return result;

    QHash<QString, QString> currentNames;
    if (kind == RecentKind::Project) {
        QStringList placeholders;
        for (int index = 0; index < result.size(); ++index) placeholders.append(QStringLiteral("?"));
        QSqlQuery objects(database);
        objects.prepare(QStringLiteral("SELECT id,name FROM projects WHERE id IN (%1)").arg(placeholders.join(',')));
        for (const auto &object : result) {
            bool valid = false;
            const int id = object.ref.stableKey.toInt(&valid);
            if (!valid || id <= 0 || QString::number(id) != object.ref.stableKey) {
                fail(errorMessage, QStringLiteral("最近项目包含无效的项目引用，未自动清理。"));
                return {};
            }
            objects.addBindValue(id);
        }
        if (!objects.exec()) {
            setError(errorMessage, objects);
            return {};
        }
        while (objects.next()) currentNames.insert(QString::number(objects.value(0).toInt()), objects.value(1).toString());
        if (objects.lastError().isValid()) {
            setError(errorMessage, objects);
            return {};
        }
    } else {
        // Resolve every tool in one local database read. No state or remote
        // target is touched, so a temporary remote failure cannot erase recents.
        QSqlQuery objects(database);
        if (!objects.exec(QStringLiteral(
                "SELECT external_id,name,target_type,wsl_distribution,wsl_user,ssh_host,ssh_user FROM automation_tools"))) {
            setError(errorMessage, objects);
            return {};
        }
        QSet<QString> duplicateIdentities;
        while (objects.next()) {
            AppDatabase::AutomationTool tool;
            tool.externalId = objects.value(0).toString();
            tool.name = objects.value(1).toString();
            tool.targetType = objects.value(2).toString();
            tool.wslDistribution = objects.value(3).toString();
            tool.wslUser = objects.value(4).toString();
            tool.sshHost = objects.value(5).toString();
            tool.sshUser = objects.value(6).toString();
            const QString key = ToolIdentity::fromTool(tool).canonicalKey();
            if (currentNames.contains(key)) duplicateIdentities.insert(key);
            else currentNames.insert(key, tool.name);
        }
        if (objects.lastError().isValid()) {
            setError(errorMessage, objects);
            return {};
        }
        for (const auto &object : result) {
            if (duplicateIdentities.contains(object.ref.stableKey)) {
                fail(errorMessage, QStringLiteral("最近工具对应到多个相同身份，未自动清理或重排。"));
                return {};
            }
        }
    }

    QList<RecentObjectRef> stale;
    QList<RecentObject> resolved;
    for (const auto &object : result) {
        const auto name = currentNames.constFind(object.ref.stableKey);
        if (name == currentNames.cend()) stale.append(object.ref);
        else {
            auto current = object;
            current.displayName = name.value();
            resolved.append(current);
        }
    }
    if (stale.isEmpty()) return resolved;

    if (!database.transaction()) {
        fail(errorMessage, database.lastError().text());
        return {};
    }
    for (const auto &object : stale) {
        if (!removeObjectInTransaction(object, errorMessage)) {
            database.rollback();
            return {};
        }
    }
    if (!commit(database, errorMessage)) return {};
    return resolved;
}

PersonalNote WorkspaceRepository::personalNote(QString *errorMessage) const
{
    const PersonalNote fallback;
    if (errorMessage) errorMessage->clear();
    if (!isOpen()) {
        fail(errorMessage, QStringLiteral("数据库尚未打开。"));
        return fallback;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("SELECT value FROM app_settings WHERE key=?"));
    query.addBindValue(PersonalNoteSettingKey);
    if (!query.exec()) {
        setError(errorMessage, query);
        return fallback;
    }
    if (!query.next()) {
        if (query.lastError().isValid()) setError(errorMessage, query);
        return fallback;
    }

    const QByteArray json = query.value(0).toString().toUtf8();
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        fail(errorMessage, QStringLiteral("个人提醒数据损坏，已使用安全默认显示；原值未改写。"));
        return fallback;
    }
    const QJsonObject value = document.object();
    if (!value.value(QStringLiteral("version")).isDouble()
        || value.value(QStringLiteral("version")).toDouble(-1) != 1.0
        || !value.value(QStringLiteral("text")).isString()
        || !value.value(QStringLiteral("icon")).isString()) {
        fail(errorMessage, QStringLiteral("个人提醒版本或字段无效，已使用安全默认显示；原值未改写。"));
        return fallback;
    }
    PersonalNote note;
    note.text = value.value(QStringLiteral("text")).toString();
    const QString icon = value.value(QStringLiteral("icon")).toString();
    if (icon == QStringLiteral("plan")) note.icon = NoteIcon::Plan;
    else if (icon == QStringLiteral("idea")) note.icon = NoteIcon::Idea;
    else {
        fail(errorMessage, QStringLiteral("个人提醒图标未知，已使用安全默认显示；原值未改写。"));
        return fallback;
    }
    if (!validNote(note, errorMessage)) return fallback;
    return note;
}

bool WorkspaceRepository::savePersonalNote(const PersonalNote &note, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!validNote(note, errorMessage)) return false;
    const QJsonObject value {
        {QStringLiteral("version"), 1},
        {QStringLiteral("text"), note.text},
        {QStringLiteral("icon"), noteIconName(note.icon)}
    };
    return setSetting(PersonalNoteSettingKey,
                      QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact)), errorMessage);
}

bool WorkspaceRepository::deleteProjectAndRecent(int projectId, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());
    if (!ProjectRepository(connectionName_).deleteProject(projectId, errorMessage)
        || !removeObjectInTransaction({RecentKind::Project, QString::number(projectId)}, errorMessage)) {
        database.rollback();
        return false;
    }
    return commit(database, errorMessage);
}

bool WorkspaceRepository::deleteToolAndRecent(int toolId, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    auto database = QSqlDatabase::database(connectionName_);
    if (!database.transaction()) return fail(errorMessage, database.lastError().text());

    QString readError;
    const auto tools = ToolRepository(connectionName_).automationTools(0, &readError);
    if (!readError.isEmpty()) {
        database.rollback();
        return fail(errorMessage, readError);
    }
    QString stableKey;
    for (const auto &tool : tools) {
        if (tool.id == toolId) {
            stableKey = ToolIdentity::fromTool(tool).canonicalKey();
            break;
        }
    }
    if (!ToolRepository(connectionName_).deleteAutomationTool(toolId, errorMessage)) {
        database.rollback();
        return false;
    }
    if (!stableKey.isEmpty()) {
        readError.clear();
        const auto remainingTools = ToolRepository(connectionName_).automationTools(0, &readError);
        if (!readError.isEmpty()) {
            database.rollback();
            return fail(errorMessage, readError);
        }
        bool identityRemains = false;
        for (const auto &tool : remainingTools)
            identityRemains |= ToolIdentity::fromTool(tool).canonicalKey() == stableKey;
        if (!identityRemains && !removeObjectInTransaction({RecentKind::Tool, stableKey}, errorMessage)) {
            database.rollback();
            return false;
        }
    }
    return commit(database, errorMessage);
}