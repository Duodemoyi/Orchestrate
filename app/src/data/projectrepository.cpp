#include "projectrepository.h"
#include "repositoryhelpers.h"
#include <QSqlDatabase>
#include <QSet>

using namespace RepositoryHelpers;

namespace {
QString folderOrderKey(int projectId, bool starred) { return QStringLiteral("order.folders.%1.%2").arg(projectId).arg(starred ? 1 : 0); }
QString recordOrderKey(int projectId, int folderId) { return QStringLiteral("order.records.%1.%2").arg(projectId).arg(folderId); }

// The demo importer already owns a transaction. Use a savepoint so updating
// the title, the page order and all bodies is atomic in either context.
template<class Write>
bool writeRecord(const QString &connection, QString *error, Write write)
{
    auto db = QSqlDatabase::database(connection);
    QSqlQuery boundary(db);
    if (!boundary.exec("SAVEPOINT record_write")) { setError(error, boundary); return false; }
    QSqlQuery query(db);
    if (write(query)) {
        if (boundary.exec("RELEASE record_write")) return true;
        setError(error, boundary);
    } else if (query.lastError().isValid()) {
        setError(error, query);
    } else if (error) {
        *error = QStringLiteral("项目文件不存在，请重新打开项目。");
    }
    boundary.exec("ROLLBACK TO record_write");
    boundary.exec("RELEASE record_write");
    return false;
}
} // namespace

QList<AppDatabase::Project> ProjectRepository::projects(QString *errorMessage) const
{
    QList<Project> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    if (!query.exec(QStringLiteral(
            "SELECT id, name, directory, target_type, created_at, updated_at, completed, target_name, target_user "
            "FROM projects ORDER BY updated_at DESC, id DESC"))) {
        setError(errorMessage, query);
        return result;
    }
    while (query.next()) {
        Project project;
        project.id = query.value(0).toInt();
        project.name = query.value(1).toString();
        project.directory = query.value(2).toString();
        project.targetType = query.value(3).toString();
        project.targetName = query.value(7).toString();
        project.targetUser = query.value(8).toString();
        project.createdAt = QDateTime::fromString(query.value(4).toString(), Qt::ISODateWithMs);
        project.updatedAt = QDateTime::fromString(query.value(5).toString(), Qt::ISODateWithMs);
        project.completed = query.value(6).toBool();
        result.append(project);
    }
    if (query.lastError().isValid()) {
        setError(errorMessage, query);
        return {};
    }
    applySiblingOrder(result, setting(QStringLiteral("order.projects")), [](const auto &) { return true; });
    return result;
}

bool ProjectRepository::addProject(const QString &name,
                             const QString &directory,
                             int *projectId,
                             QString *errorMessage)
{
    Project project;
    project.name = name;
    project.directory = directory;
    return addProject(project, projectId, errorMessage);
}

bool ProjectRepository::addProject(const Project &project, int *projectId, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "INSERT INTO projects(name, directory, target_type, target_name, target_user, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?)"));
    const QString timestamp = nowIso();
    query.addBindValue(project.name);
    query.addBindValue(text(project.directory));
    query.addBindValue(project.targetType);
    query.addBindValue(text(project.targetName));
    query.addBindValue(text(project.targetUser));
    query.addBindValue(timestamp);
    query.addBindValue(timestamp);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    if (projectId != nullptr) {
        *projectId = query.lastInsertId().toInt();
    }
    return true;
}

bool ProjectRepository::updateProject(int id,
                                const QString &name,
                                const QString &directory,
                                QString *errorMessage)
{
    for (auto project : projects(errorMessage)) {
        if (project.id != id) continue;
        project.name = name;
        project.directory = directory;
        return updateProject(project, errorMessage);
    }
    return fail(errorMessage, QStringLiteral("项目不存在。"));
}

bool ProjectRepository::updateProject(const Project &project, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "UPDATE projects SET name = ?, directory = ?, target_type = ?, target_name = ?, target_user = ?, updated_at = ? WHERE id = ?"));
    query.addBindValue(project.name);
    query.addBindValue(text(project.directory));
    query.addBindValue(project.targetType);
    query.addBindValue(text(project.targetName));
    query.addBindValue(text(project.targetUser));
    query.addBindValue(nowIso());
    query.addBindValue(project.id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ProjectRepository::deleteProject(int id, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM projects WHERE id = ?"));
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ProjectRepository::setProjectCompleted(int id, bool completed, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE projects SET completed = ?, updated_at = ? WHERE id = ?"));
    query.addBindValue(completed);
    query.addBindValue(nowIso());
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("项目不存在，请重新打开项目列表。"));
}

QList<AppDatabase::RecordFolder> ProjectRepository::recordFolders(int projectId, QString *errorMessage) const
{
    QList<RecordFolder> result;
    if (!isOpen()) { fail(errorMessage, QStringLiteral("数据库尚未打开。")); return result; }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("SELECT id, project_id, name, starred FROM project_record_folders WHERE project_id = ? ORDER BY starred DESC, name COLLATE NOCASE, id"));
    query.addBindValue(projectId);
    if (!query.exec()) { setError(errorMessage, query); return result; }
    while (query.next()) result.append({query.value(0).toInt(), query.value(1).toInt(), query.value(2).toString(), query.value(3).toBool()});
    for (bool starred : {true, false})
        applySiblingOrder(result, setting(folderOrderKey(projectId, starred)), [starred](const auto &folder) { return folder.starred == starred; });
    return result;
}

bool ProjectRepository::addRecordFolder(int projectId, const QString &name, int *folderId, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    if (name.trimmed().isEmpty()) return fail(errorMessage, QStringLiteral("请输入文件夹名称。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("INSERT INTO project_record_folders(project_id, name) VALUES (?, ?)"));
    query.addBindValue(projectId);
    query.addBindValue(name.trimmed());
    if (!query.exec()) { setError(errorMessage, query); return false; }
    if (folderId) *folderId = query.lastInsertId().toInt();
    return true;
}

bool ProjectRepository::renameRecordFolder(int id, const QString &name, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    if (name.trimmed().isEmpty()) return fail(errorMessage, QStringLiteral("请输入文件夹名称。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE project_record_folders SET name = ? WHERE id = ?"));
    query.addBindValue(name.trimmed());
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("文件夹不存在，请重新打开项目。"));
}

bool ProjectRepository::setRecordFolderStarred(int id, bool starred, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE project_record_folders SET starred = ? WHERE id = ?"));
    query.addBindValue(starred);
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("文件夹不存在，请重新打开项目。"));
}

bool ProjectRepository::deleteRecordFolder(int id, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM project_record_folders WHERE id = ?"));
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("文件夹不存在，请重新打开项目。"));
}

bool ProjectRepository::setWorkRecordFolder(int id, int folderId, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("UPDATE project_work_records SET folder_id = ? WHERE id = ?"));
    query.addBindValue(folderId > 0 ? QVariant(folderId) : QVariant());
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("项目文件不存在，请重新打开项目。"));
}

bool ProjectRepository::setWorkRecordKind(int id, AppDatabase::FileKind kind, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    // Like a folder move, this must not touch a file's open editor or overwrite its pages.
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare("UPDATE project_work_records SET file_kind=? WHERE id=?");
    query.addBindValue(static_cast<int>(kind));
    query.addBindValue(id);
    if (!query.exec()) { setError(errorMessage, query); return false; }
    return query.numRowsAffected() == 1 || fail(errorMessage, QStringLiteral("项目文件不存在，请重新打开项目。"));
}

QList<AppDatabase::WorkRecord> ProjectRepository::workRecords(int projectId, QString *errorMessage) const
{
    QList<WorkRecord> result;
    if (!isOpen()) {
        return result;
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral(
        "SELECT r.id, r.project_id, r.created_at, r.updated_at, r.title, r.folder_id, p.name, p.content, r.file_kind "
        "FROM project_work_records r LEFT JOIN project_record_pages p ON p.record_id=r.id "
        "WHERE r.project_id=? ORDER BY r.created_at DESC, r.id DESC, p.position"));
    query.addBindValue(projectId);
    if (!query.exec()) {
        setError(errorMessage, query);
        return {};
    }
    while (query.next()) {
        const int id = query.value(0).toInt();
        if (result.isEmpty() || result.last().id != id) {
            WorkRecord record;
            record.id = id;
            record.projectId = query.value(1).toInt();
            record.createdAt = QDateTime::fromString(query.value(2).toString(), Qt::ISODateWithMs);
            record.updatedAt = QDateTime::fromString(query.value(3).toString(), Qt::ISODateWithMs);
            record.title = query.value(4).toString();
            record.folderId = query.value(5).toInt();
            record.kind = static_cast<AppDatabase::FileKind>(query.value(8).toInt());
            result.append(record);
        }
        if (!query.isNull(6))
            result.last().pages.append({query.value(6).toString(), query.value(7).toString()});
    }
    if (query.lastError().isValid()) { setError(errorMessage, query); return {}; }
    QSet<int> folders;
    for (const auto &record : result) folders.insert(record.folderId);
    for (int folderId : folders)
        applySiblingOrder(result, setting(recordOrderKey(projectId, folderId)), [folderId](const auto &record) { return record.folderId == folderId; });
    return result;
}

bool ProjectRepository::addWorkRecord(int projectId, const QString &content, QString *errorMessage)
{
    return addWorkRecord(projectId, QStringLiteral(""), content, errorMessage);
}

bool ProjectRepository::addWorkRecord(int projectId, const QString &title, const QString &content, QString *errorMessage)
{
    return addWorkRecord(projectId, title, content, 0, errorMessage);
}

bool ProjectRepository::addWorkRecord(int projectId, const QString &title, const QString &content, int folderId, QString *errorMessage)
{
    WorkRecord record;
    record.projectId = projectId;
    record.title = title;
    if (!content.isEmpty()) record.pages.append({QStringLiteral("正文"), content});
    record.folderId = folderId;
    return saveWorkRecord(&record, errorMessage);
}

bool ProjectRepository::saveWorkRecord(WorkRecord *record, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    if (!record) return fail(errorMessage, QStringLiteral("项目文件无效。"));
    for (const auto &page : std::as_const(record->pages))
        if (page.name.trimmed().isEmpty()) return fail(errorMessage, QStringLiteral("请填写页名。"));
    const QString timestamp = nowIso();
    const bool creating = record->id <= 0;
    int id = record->id;
    const bool ok = writeRecord(connectionName_, errorMessage, [&](QSqlQuery &query) {
        if (creating) {
            query.prepare("INSERT INTO project_work_records(project_id,title,content,created_at,updated_at,folder_id,file_kind) "
                          "VALUES(?,?,'',?,?,?,?)");
            query.addBindValue(record->projectId);
            query.addBindValue(text(record->title));
            query.addBindValue(timestamp);
            query.addBindValue(timestamp);
            query.addBindValue(record->folderId > 0 ? QVariant(record->folderId) : QVariant());
            query.addBindValue(static_cast<int>(record->kind));
            if (!query.exec()) return false;
            id = query.lastInsertId().toInt();
        } else {
            query.prepare("UPDATE project_work_records SET title=?,updated_at=? WHERE id=? AND project_id=?");
            query.addBindValue(text(record->title));
            query.addBindValue(timestamp);
            query.addBindValue(id);
            query.addBindValue(record->projectId);
            if (!query.exec() || query.numRowsAffected() != 1) return false;
            query.prepare("DELETE FROM project_record_pages WHERE record_id=? AND position>=?");
            query.addBindValue(id);
            query.addBindValue(record->pages.size());
            if (!query.exec()) return false;
        }
        // A title-only edit must not rewrite the Markdown of every page.
        query.prepare("INSERT INTO project_record_pages(record_id,position,name,content) VALUES(?,?,?,?) "
                      "ON CONFLICT(record_id,position) DO UPDATE SET name=excluded.name,content=excluded.content "
                      "WHERE name<>excluded.name OR content<>excluded.content");
        int position = 0;
        for (const auto &page : std::as_const(record->pages)) {
            query.bindValue(0, id);
            query.bindValue(1, position++);
            query.bindValue(2, page.name);
            query.bindValue(3, text(page.content));
            if (!query.exec()) return false;
        }
        return true;
    });
    if (!ok) return false;
    record->id = id;
    record->updatedAt = QDateTime::fromString(timestamp, Qt::ISODateWithMs);
    if (creating) record->createdAt = record->updatedAt;
    return true;
}

bool ProjectRepository::updateWorkRecord(int id, const QString &content, QString *errorMessage)
{
    return updateWorkRecord(id, QString(), content, errorMessage);
}

// Legacy single-body callers edit only the first page, preserving its name and siblings.
bool ProjectRepository::updateWorkRecord(int id, const QString &title, const QString &content, QString *errorMessage)
{
    if (!isOpen()) return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    return writeRecord(connectionName_, errorMessage, [&](QSqlQuery &query) {
        query.prepare("UPDATE project_work_records SET title=COALESCE(?,title),updated_at=? WHERE id=?");
        query.addBindValue(title);
        query.addBindValue(nowIso());
        query.addBindValue(id);
        if (!query.exec() || query.numRowsAffected() != 1) return false;
        query.prepare(QStringLiteral(
            "INSERT INTO project_record_pages(record_id,position,name,content) VALUES(?,0,'正文',?) "
            "ON CONFLICT(record_id,position) DO UPDATE SET content=excluded.content"));
        query.addBindValue(id);
        query.addBindValue(text(content));
        return query.exec();
    });
}

bool ProjectRepository::deleteWorkRecord(int id, QString *errorMessage)
{
    if (!isOpen()) {
        return fail(errorMessage, QStringLiteral("数据库尚未打开。"));
    }
    QSqlQuery query(QSqlDatabase::database(connectionName_));
    query.prepare(QStringLiteral("DELETE FROM project_work_records WHERE id = ?"));
    query.addBindValue(id);
    if (!query.exec()) {
        setError(errorMessage, query);
        return false;
    }
    return true;
}

bool ProjectRepository::reorderProjects(const QList<int> &ids, QString *errorMessage)
{
    return saveSiblingOrder(QStringLiteral("order.projects"), QStringLiteral("SELECT id FROM projects"), {}, ids, errorMessage);
}

bool ProjectRepository::reorderRecordFolders(int projectId, bool starred, const QList<int> &ids, QString *errorMessage)
{
    return saveSiblingOrder(folderOrderKey(projectId, starred),
                            QStringLiteral("SELECT id FROM project_record_folders WHERE project_id = ? AND starred = ?"),
                            {projectId, starred ? 1 : 0}, ids, errorMessage);
}

bool ProjectRepository::reorderWorkRecords(int projectId, int folderId, const QList<int> &ids, QString *errorMessage)
{
    return saveSiblingOrder(recordOrderKey(projectId, folderId),
                            QStringLiteral("SELECT id FROM project_work_records WHERE project_id = ? AND COALESCE(folder_id, 0) = ?"),
                            {projectId, folderId}, ids, errorMessage);
}
