#include "data/appdatabase.h"
#include "data/workspacerepository.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextStream>
#include <stdexcept>

namespace {
void require(bool condition, const QString &message)
{
    if (!condition) throw std::runtime_error(message.toStdString());
}

void sql(const QString &path, const QStringList &statements)
{
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("schema-fixture"));
        database.setDatabaseName(path);
        require(database.open(), database.lastError().text());
        for (const auto &statement : statements) {
            QSqlQuery query(database);
            require(query.exec(statement), query.lastError().text());
        }
    }
    QSqlDatabase::removeDatabase(QStringLiteral("schema-fixture"));
}

int scalar(const QString &path, const QString &statement)
{
    int result = -1;
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("schema-fixture"));
        database.setDatabaseName(path);
        require(database.open(), database.lastError().text());
        QSqlQuery query(database);
        require(query.exec(statement) && query.next(), query.lastError().text());
        result = query.value(0).toInt();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("schema-fixture"));
    return result;
}

QString textScalar(const QString &path, const QString &statement)
{
    QString result;
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("schema-fixture"));
        database.setDatabaseName(path);
        require(database.open(), database.lastError().text());
        QSqlQuery query(database);
        require(query.exec(statement) && query.next(), query.lastError().text());
        result = query.value(0).toString();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("schema-fixture"));
    return result;
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (QFileInfo(app.applicationDirPath()).fileName() != QStringLiteral("database-schema-test")) return 2;
    const QString data = app.applicationDirPath() + QStringLiteral("/data");
    const QString path = data + QStringLiteral("/orchestrate.sqlite3");
    QTextStream output(stdout);
    try {
        require(!QFileInfo::exists(data) || QDir(data).removeRecursively(), QStringLiteral("Cannot reset isolated fixture"));
        require(QDir().mkpath(data), QStringLiteral("Cannot create fixture directory"));
        sql(path, {QStringLiteral("CREATE TABLE diary_entries (id INTEGER PRIMARY KEY, entry_date TEXT NOT NULL, content TEXT NOT NULL, created_at TEXT NOT NULL, updated_at TEXT NOT NULL)"),
                   QStringLiteral("INSERT INTO diary_entries VALUES(1,'2026-09-30','original diary','2026-09-30T01:00:00Z','2026-09-30T01:00:00Z')"),
                   QStringLiteral("CREATE TABLE reminders (id INTEGER PRIMARY KEY, title TEXT NOT NULL, content TEXT NOT NULL DEFAULT '', remind_at TEXT NOT NULL, repeat_mode TEXT NOT NULL DEFAULT 'none', project_id INTEGER, completed INTEGER NOT NULL DEFAULT 0, last_notified_at TEXT NOT NULL DEFAULT '', created_at TEXT NOT NULL, updated_at TEXT NOT NULL)"),
                   QStringLiteral("CREATE TABLE app_settings (key TEXT PRIMARY KEY, value TEXT NOT NULL DEFAULT '')"),
                   QStringLiteral("INSERT INTO app_settings VALUES('text_zoom.diary','16'),('text_zoom.reminder','14'),('appearance_palette','mist')")});
        QString error;
        {
            AppDatabase database;
            require(database.open(&error), error);
            require(database.setting(QStringLiteral("appearance_palette")) == QStringLiteral("mist"), QStringLiteral("App settings were lost"));
            require(database.setting(QStringLiteral("text_zoom.diary")).isEmpty()
                && database.setting(QStringLiteral("text_zoom.reminder")).isEmpty(), QStringLiteral("Legacy calendar zoom settings were not cleaned"));
            auto workspace = database.workspaceRepository();
            require(workspace.recentObjects(RecentKind::Project, &error).isEmpty() && error.isEmpty(),
                    QStringLiteral("Fresh recent projects must be empty without a SQL error"));
            require(workspace.recentObjects(RecentKind::Tool, &error).isEmpty() && error.isEmpty(),
                    QStringLiteral("Fresh recent tools must be empty without a SQL error"));
            const auto note = workspace.personalNote(&error);
            require(error.isEmpty() && note.text.isEmpty() && note.icon == NoteIcon::Plan,
                    QStringLiteral("Fresh personal note must be empty with Plan icon"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("Schema version was not recorded"));
        require(scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('diary_entries','reminders')")) == 0,
                QStringLiteral("Legacy calendar tables were not dropped during migration"));
        const QDir backups(data + QStringLiteral("/backups"));
        const auto files = backups.entryList({QStringLiteral("*.sqlite3")}, QDir::Files);
        require(files.size() == 1, QStringLiteral("Migration must create one snapshot"));
        const QString backup = backups.filePath(files.first());
        require(scalar(backup, QStringLiteral("PRAGMA user_version")) == 0
            && scalar(backup, QStringLiteral("SELECT count(*) FROM diary_entries WHERE content = 'original diary'")) == 1,
            QStringLiteral("Migration backup is not the original database"));
        {
            AppDatabase database;
            require(database.open(&error), error);
        }
        require(backups.entryList({QStringLiteral("*.sqlite3")}, QDir::Files).size() == 1, QStringLiteral("Unchanged schema was migrated again"));
        output << "PASS old schema snapshot, migration and version tracking" << Qt::endl;

        // Reconstruct the released v3 project schema with existing user content.
        sql(path, {QStringLiteral("ALTER TABLE projects ADD COLUMN outline TEXT NOT NULL DEFAULT ''"), QStringLiteral("INSERT INTO projects(id,name,directory,outline,created_at,updated_at) VALUES(1,'Existing project','D:/project','Keep outline','2026-10-01','2026-10-02')"),
                   QStringLiteral("INSERT INTO project_work_records(id,project_id,title,content,created_at,updated_at) VALUES(1,1,'Existing prompt','Keep prompt','2026-10-03','2026-10-04')"),
                   QStringLiteral("DROP TRIGGER record_folder_insert"),
                   QStringLiteral("DROP TRIGGER record_folder_update"),
                   QStringLiteral("DROP INDEX idx_work_records_folder"),
                   QStringLiteral("ALTER TABLE project_work_records DROP COLUMN folder_id"),
                   QStringLiteral("ALTER TABLE project_work_records DROP COLUMN summary"),
                   QStringLiteral("DROP TABLE project_record_folders"),
                   QStringLiteral("ALTER TABLE projects DROP COLUMN completed"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position"),
                   QStringLiteral("PRAGMA user_version = 3")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            require(database.projects().size() == 1 && !database.projects().first().completed
                && database.projects().first().targetType == QStringLiteral("local"), QStringLiteral("v3 project was changed"));
            const auto records = database.workRecords(1);
            require(records.size() == 1 && records.first().folderId == 0
                && records.first().title == QStringLiteral("Existing prompt")
                && records.first().pages.first().content == QStringLiteral("Keep prompt"), QStringLiteral("v3 record was changed"));
            require(database.recordFolders(1).isEmpty(), QStringLiteral("Migration invented folders"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v3 was not upgraded"));
        const auto v3Backups = backups.entryList({QStringLiteral("schema-3-*.sqlite3")}, QDir::Files);
        require(v3Backups.size() == 1 && scalar(backups.filePath(v3Backups.first()), QStringLiteral("PRAGMA user_version")) == 3,
                QStringLiteral("v3 backup missing"));
        require(scalar(path, QStringLiteral("SELECT count(*) FROM project_work_records WHERE created_at = '2026-10-03' AND updated_at = '2026-10-04'")) == 1,
                QStringLiteral("Record dates changed during migration"));
        output << "PASS v3 collaboration migration preserves project, record and timestamps" << Qt::endl;

        sql(path, {QStringLiteral("INSERT INTO project_record_folders(id,project_id,name) VALUES(10,1,'Prompts')"),
                   QStringLiteral("UPDATE projects SET completed=1 WHERE id=1"),
                   QStringLiteral("DROP TABLE project_record_pages"),
                   QStringLiteral("UPDATE project_work_records SET content='Keep prompt', folder_id=10 WHERE id=1"),
                   QStringLiteral("ALTER TABLE project_work_records DROP COLUMN summary"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position"),
                   QStringLiteral("PRAGMA user_version = 4")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            auto record = database.workRecords(1).first();
            require(record.pages.size() == 1 && record.pages.first().content == QStringLiteral("Keep prompt")
                && record.title == QStringLiteral("Existing prompt") && record.folderId == 10,
                QStringLiteral("v4 original record was modified"));
            require(database.projects().first().completed && database.recordFolders(1).size() == 1,
                QStringLiteral("Project status or folders lost"));
            require(scalar(path, QStringLiteral("SELECT count(*) FROM project_work_records WHERE created_at='2026-10-03' AND updated_at='2026-10-04'")) == 1,
                QStringLiteral("v4 migration changed timestamps"));
            record.pages.append({"Key points", QStringLiteral("# Key points\nKeep manual summary")});
            require(database.saveWorkRecord(&record, &error), error);
            require(database.updateWorkRecord(record.id, record.pages.first().content, &error), error);
            require(database.updateWorkRecord(record.id, record.title, record.pages.first().content, &error), error);
            require(database.workRecords(1).first().pages == record.pages, QStringLiteral("Legacy APIs erased summary"));
            auto created = record; created.id = 0;
            require(database.saveWorkRecord(&created, &error) && created.id > 1, error);
            require(database.deleteWorkRecord(created.id, &error), error);
            require(!database.saveWorkRecord(&created, &error), QStringLiteral("Deleted record silently recreated"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v4 was not upgraded"));
        const auto v4Backups = backups.entryList({QStringLiteral("schema-4-*.sqlite3")}, QDir::Files);
        require(v4Backups.size() == 1 && scalar(backups.filePath(v4Backups.first()), QStringLiteral("PRAGMA user_version")) == 4,
            QStringLiteral("v4 migration has no original backup"));
        require(scalar(backups.filePath(v4Backups.first()), QStringLiteral("SELECT count(*) FROM pragma_table_info('project_work_records') WHERE name='summary'")) == 0,
            QStringLiteral("Backup was taken after migration"));
        output << "PASS v4 summary migration, original backup, field preservation and legacy APIs" << Qt::endl;

        sql(path, {QStringLiteral("ALTER TABLE project_record_folders DROP COLUMN starred"),
                   QStringLiteral("DROP TABLE project_record_pages"),
                   QStringLiteral("UPDATE project_work_records SET content='Keep prompt', summary='Keep summary', updated_at='2026-10-04' WHERE id=1"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position"),
                   QStringLiteral("PRAGMA user_version = 5")});
        {
            AppDatabase database;
            error.clear();
            require(database.open(&error), error);
            const auto folders = database.recordFolders(1);
            const auto record = database.workRecords(1).first();
            require(folders.size() == 1 && folders.first().id == 10 && !folders.first().starred
                && folders.first().name == QStringLiteral("Prompts"), QStringLiteral("v5 folder migration changed classification"));
            require(record.folderId == 10 && record.pages.size() == 2 && record.pages.last().content == QStringLiteral("Keep summary")
                && record.title == QStringLiteral("Existing prompt") && record.pages.first().content == QStringLiteral("Keep prompt")
                && database.projects().first().completed, QStringLiteral("v5 migration modified user content"));
            require(database.setRecordFolderStarred(10, true, &error), error);
            require(database.recordFolders(1).first().starred, QStringLiteral("Star was not saved"));
            require(!database.setRecordFolderStarred(-1, true, &error) && !error.isEmpty(),
                QStringLiteral("Missing folder accepted a star"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v5 was not upgraded"));
        const auto v5Backups = backups.entryList({QStringLiteral("schema-5-*.sqlite3")}, QDir::Files);
        require(v5Backups.size() == 1, QStringLiteral("v5 migration requires an original backup"));
        const QString v5Backup = backups.filePath(v5Backups.first());
        require(scalar(v5Backup, QStringLiteral("PRAGMA user_version")) == 5
            && scalar(v5Backup, QStringLiteral("SELECT count(*) FROM pragma_table_info('project_record_folders') WHERE name='starred'")) == 0
            && scalar(v5Backup, QStringLiteral("SELECT count(*) FROM project_work_records WHERE folder_id=10 AND summary='Keep summary'")) == 1,
            QStringLiteral("v5 backup was taken after changing the schema or user content"));
        require(scalar(path, QStringLiteral("SELECT count(*) FROM project_work_records WHERE created_at='2026-10-03' AND updated_at='2026-10-04'")) == 1,
            QStringLiteral("Folder starring changed record timestamps"));
        {
            AppDatabase reopened;
            error.clear();
            require(reopened.open(&error) && reopened.recordFolders(1).first().starred, QStringLiteral("Star did not survive reopening"));
        }
        require(backups.entryList({QStringLiteral("schema-5-*.sqlite3")}, QDir::Files).size() == 1,
            QStringLiteral("Reopening starred folders repeated migration"));
        output << "PASS v5 star migration, original backup, data preservation and persistence" << Qt::endl;

        // Recreate a released v1 schema, with a real registered local tool.
        sql(path, {QStringLiteral("INSERT INTO automation_tools(external_id,name,target_type,registration_path,state_path,refresh_enabled) VALUES('legacy-tool','Legacy','windows-local','D:/tool.json','D:/state.json',1)"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN ssh_user"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN wsl_distribution"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN wsl_user"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position"),
                   QStringLiteral("PRAGMA user_version = 1")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            const auto tools = database.automationTools();
            require(tools.size() == 1 && tools.first().externalId == QStringLiteral("legacy-tool")
                && tools.first().refreshEnabled && tools.first().wslDistribution.isEmpty()
                && tools.first().wslUser.isEmpty(), QStringLiteral("v1 tool/settings were not preserved"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v1 was not upgraded"));
        const auto v1Backups = backups.entryList({QStringLiteral("schema-1-*.sqlite3")}, QDir::Files);
        require(v1Backups.size() == 1 && scalar(backups.filePath(v1Backups.first()), QStringLiteral("PRAGMA user_version")) == 1,
                QStringLiteral("v1 upgrade requires a recoverable v1 backup"));
        output << "PASS v1 WSL migration preserves registrations and creates backup" << Qt::endl;

        sql(path, {QStringLiteral("ALTER TABLE automation_tools DROP COLUMN ssh_user"), QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized"),
                   QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled"),
                   QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position"),
                   QStringLiteral("PRAGMA user_version = 2")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            require(database.automationTools().first().sshUser.isEmpty(), QStringLiteral("Legacy SSH user must remain unset"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v2 was not upgraded"));
        require(backups.entryList({QStringLiteral("schema-2-*.sqlite3")}, QDir::Files).size() == 1, QStringLiteral("v2 backup missing"));
        output << "PASS v2 SSH username migration" << Qt::endl;

        // Verify v9 -> v10 drops legacy calendar tables while backing them up and keeping projects intact.
        sql(path, {QStringLiteral("CREATE TABLE diary_entries (id INTEGER PRIMARY KEY, entry_date TEXT NOT NULL, content TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', created_at TEXT NOT NULL, updated_at TEXT NOT NULL)"),
                   QStringLiteral("INSERT INTO diary_entries VALUES(1,'2026-11-01','legacy note','t','2026-11-01','2026-11-01')"),
                   QStringLiteral("CREATE TABLE reminders (id INTEGER PRIMARY KEY, title TEXT NOT NULL, content TEXT NOT NULL DEFAULT '', remind_at TEXT NOT NULL, repeat_mode TEXT NOT NULL DEFAULT 'none', project_id INTEGER, completed INTEGER NOT NULL DEFAULT 0, last_notified_at TEXT NOT NULL DEFAULT '', created_at TEXT NOT NULL, updated_at TEXT NOT NULL)"),
                   QStringLiteral("INSERT INTO reminders VALUES(1,'legacy rem','','2026-11-01T09:00:00','none',1,0,'','2026-11-01','2026-11-01')"),
                   QStringLiteral("INSERT OR REPLACE INTO app_settings VALUES('text_zoom.diary.v2','18'),('text_zoom.reminder.v2','16')"),
                   QStringLiteral("PRAGMA user_version = 9")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            require(database.projects().size() == 1 && database.workRecords(1).size() == 1, QStringLiteral("v9 project data was lost"));
            require(database.setting(QStringLiteral("text_zoom.diary.v2")).isEmpty()
                && database.setting(QStringLiteral("text_zoom.reminder.v2")).isEmpty(), QStringLiteral("v9 calendar settings remained"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("v9 was not upgraded to v10"));
        require(scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('diary_entries','reminders')")) == 0,
                QStringLiteral("v9 calendar tables remained after v10 migration"));
        const auto v9Backups = backups.entryList({QStringLiteral("schema-9-*.sqlite3")}, QDir::Files);
        require(v9Backups.size() == 1 && scalar(backups.filePath(v9Backups.first()), QStringLiteral("SELECT count(*) FROM diary_entries")) == 1,
                QStringLiteral("v9 backup missing original calendar data"));
        output << "PASS v9 -> v11 calendar removal migration with backup" << Qt::endl;

        // Build a schema 10 snapshot with two commands whose ids, positions and
        // argument representations must survive the schema 11 migration.
        sql(path, {
            QStringLiteral("INSERT INTO automation_tools(id,external_id,name,target_type,registration_path,state_path,working_directory) "
                           "VALUES(42,'schema-10-fixture','Schema 10','windows-local','D:/old/manifest.data','D:/old/state.json','D:/old/work')"),
            QStringLiteral("INSERT INTO tool_commands(id,tool_id,name,description,executable,arguments,parameters,interactive,high_risk,arguments_json,enabled,position,stable_key,self_popup,background,background_timeout_seconds) "
                           "VALUES(101,42,'Later','keep later','python','unused','[]',0,1,'[\"\",\"a\\u001fb\",\"\"]',0,7,'old-101',0,0,900)"),
            QStringLiteral("INSERT INTO tool_commands(id,tool_id,name,description,executable,arguments,parameters,interactive,high_risk,arguments_json,enabled,position,stable_key,self_popup,background,background_timeout_seconds) "
                           "VALUES(102,42,'First','keep first','cmd','one' || char(31) || 'two','',1,0,'',1,3,'old-102',0,0,900)"),
            QStringLiteral("DROP INDEX tool_commands_tool_stable_key"),
            QStringLiteral("DROP TABLE workspace_recent_objects"),
            QStringLiteral("DROP TABLE command_notification_preferences"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN stable_key"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN self_popup"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background_timeout_seconds"),
            QStringLiteral("PRAGMA user_version = 10")
        });
        const int schema10Snapshots = backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files).size();
        {
            AppDatabase database;
            error.clear();
            require(database.open(&error), error);
            const auto commands = database.toolCommands(42, &error);
            require(error.isEmpty() && commands.size() == 2, QStringLiteral("Schema 10 commands were lost"));
            require(commands[0].id == 102 && commands[1].id == 101,
                    QStringLiteral("Schema 10 command order or row ids changed"));
            require(commands[0].stableKey == QStringLiteral("legacy-db:42:102")
                        && commands[1].stableKey == QStringLiteral("legacy-db:42:101"),
                    QStringLiteral("Legacy keys are not deterministic"));
            require(commands[0].name == QStringLiteral("First") && commands[0].description == QStringLiteral("keep first")
                        && commands[0].executable == QStringLiteral("cmd") && commands[0].interactive
                        && !commands[0].highRisk && commands[0].enabled
                        && commands[0].arguments == (QStringList{QStringLiteral("one"), QStringLiteral("two")}),
                    QStringLiteral("Legacy arguments representation changed"));
            require(commands[1].arguments == (QStringList{QString(), QStringLiteral("a") + QChar(0x1f) + QStringLiteral("b"), QString()}),
                    QStringLiteral("arguments_json empty strings or separators changed"));
            for (const auto &command : commands) {
                require(!command.selfPopup && !command.background && command.backgroundTimeoutSeconds == 900
                            && !command.notificationEnabled,
                        QStringLiteral("Migrated command defaults are incorrect"));
            }
            require(scalar(path, QStringLiteral("SELECT position FROM tool_commands WHERE id=101")) == 7
                        && scalar(path, QStringLiteral("SELECT position FROM tool_commands WHERE id=102")) == 3,
                    QStringLiteral("Command positions changed"));
            require(scalar(path, QStringLiteral("SELECT count(*) FROM command_notification_preferences")) == 0,
                    QStringLiteral("Migration invented enabled command preferences"));
            require(scalar(path, QStringLiteral("SELECT count(*) FROM workspace_recent_objects")) == 0
                        && scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE name='workspace_recent_objects'")) == 1,
                    QStringLiteral("Schema 10 migration did not create an empty recent-object table"));
            require(database.workspaceRepository().personalNote(&error).text.isEmpty() && error.isEmpty(),
                    QStringLiteral("Schema 10 migration invented a personal note"));
            require(textScalar(path, QStringLiteral("PRAGMA quick_check")) == QStringLiteral("ok"),
                    QStringLiteral("Migrated database failed quick_check"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == AppDatabase::CurrentSchemaVersion, QStringLiteral("Schema 10 was not upgraded"));
        const auto migratedSnapshots = backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files);
        require(migratedSnapshots.size() == schema10Snapshots + 1, QStringLiteral("Schema 10 snapshot missing"));
        const QString schema10Backup = backups.filePath(migratedSnapshots.last());
        require(scalar(schema10Backup, QStringLiteral("PRAGMA user_version")) == 10
                    && scalar(schema10Backup, QStringLiteral("SELECT count(*) FROM pragma_table_info('tool_commands') WHERE name='stable_key'")) == 0
                    && scalar(schema10Backup, QStringLiteral("SELECT count(*) FROM tool_commands WHERE id IN (101,102)")) == 2,
                QStringLiteral("Schema 10 snapshot was taken after migration"));
        {
            AppDatabase reopened;
            require(reopened.open(&error), error);
            require(reopened.toolCommands(42, &error).first().stableKey == QStringLiteral("legacy-db:42:102"),
                    QStringLiteral("Legacy key did not survive reopening"));
        }
        require(backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files).size() == migratedSnapshots.size(),
                QStringLiteral("Reopening schema 11 repeated migration"));
        output << "PASS schema 10 -> 11 preserves command ids, order, arguments and snapshot" << Qt::endl;

        // Force the legacy-key update to fail after ALTER TABLE statements. The
        // complete migration, including the new preference table, must roll back.
        sql(path, {
            QStringLiteral("DROP INDEX tool_commands_tool_stable_key"),
            QStringLiteral("DROP TABLE workspace_recent_objects"),
            QStringLiteral("DROP TABLE command_notification_preferences"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN stable_key"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN self_popup"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background_timeout_seconds"),
            QStringLiteral("PRAGMA user_version = 10"),
            QStringLiteral("CREATE TRIGGER reject_schema_11 BEFORE UPDATE ON tool_commands WHEN OLD.id=101 "
                           "BEGIN SELECT RAISE(ABORT, 'injected schema 11 failure'); END")
        });
        {
            AppDatabase database;
            error.clear();
            require(!database.open(&error) && error.contains(QStringLiteral("injected schema 11 failure")),
                    QStringLiteral("Injected migration failure was not reported"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == 10
                    && scalar(path, QStringLiteral("SELECT count(*) FROM pragma_table_info('tool_commands') WHERE name='stable_key'")) == 0
                    && scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE name='command_notification_preferences'")) == 0
                    && scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE name='workspace_recent_objects'")) == 0
                    && scalar(path, QStringLiteral("SELECT count(*) FROM tool_commands WHERE id=101 AND name='Later'")) == 1,
                QStringLiteral("Schema 11 failure did not fully roll back"));
        require(backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files).size() == migratedSnapshots.size() + 1,
                QStringLiteral("Failed migration did not preserve an original snapshot"));
        sql(path, {QStringLiteral("DROP TRIGGER reject_schema_11")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            require(database.toolCommands(42, &error).last().stableKey == QStringLiteral("legacy-db:42:101"),
                    QStringLiteral("Migration retry did not recover legacy keys"));
            require(textScalar(path, QStringLiteral("PRAGMA quick_check")) == QStringLiteral("ok"),
                    QStringLiteral("Migration retry failed quick_check"));
        }
        output << "PASS schema 11 migration failure rollback and retry" << Qt::endl;

        sql(path, {QStringLiteral("ALTER TABLE tool_commands DROP COLUMN control"),
                   QStringLiteral("PRAGMA user_version = 12")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            const auto commands = database.toolCommands(42, &error);
            require(!commands.isEmpty() && !commands.last().control, QStringLiteral("Legacy command became a control"));
        }
        const auto old = backups.entryList({QStringLiteral("schema-12-*.sqlite3")}, QDir::Files);
        require(old.size() == 1 && scalar(backups.filePath(old.first()), QStringLiteral("PRAGMA user_version")) == 12
                && scalar(backups.filePath(old.first()), QStringLiteral("SELECT count(*) FROM pragma_table_info('tool_commands') WHERE name='control'")) == 0,
                QStringLiteral("Missing original schema 12 snapshot"));
        output << "PASS schema 12 -> 13 preserves ordinary commands and original schema" << Qt::endl;

        sql(path, {QStringLiteral("DROP TABLE project_record_pages"),
                   QStringLiteral("DELETE FROM project_work_records"),
                   QStringLiteral("INSERT INTO project_work_records(id,project_id,title,content,summary,created_at,updated_at) VALUES "
                                  "(101,1,'both','first'||char(13,10)||'second','manual','2026-10-01','2026-10-02'),"
                                  "(102,1,'notes','','summary only','2026-10-01','2026-10-02'),"
                                  "(103,1,'empty','','','2026-10-01','2026-10-02')"),
                   QStringLiteral("PRAGMA user_version = 13")});
        for (int attempt = 0; attempt < 2; ++attempt) {
            AppDatabase database;
            require(database.open(&error), error);
            const auto records = database.workRecords(1);
            require(records.size() == 3, QStringLiteral("Missing migrated records"));
            for (const auto &r : records) {
                if (r.id == 101) require(r.pages.size() == 2 && r.pages.first().name == QStringLiteral("正文")
                    && r.pages.first().content == "first\r\nsecond" && r.pages.last().name == QStringLiteral("原摘要")
                    && r.pages.last().content == "manual", QStringLiteral("Lost body or notes"));
                if (r.id == 102) require(r.pages.size() == 1 && r.pages.first().content == "summary only",
                                         QStringLiteral("Summary-only record changed"));
                if (r.id == 103) require(r.pages.isEmpty(), QStringLiteral("Migration invented a page"));
            }
        }
        const auto beforePages = backups.entryList({QStringLiteral("schema-13-*.sqlite3")}, QDir::Files);
        require(beforePages.size() == 1 && scalar(backups.filePath(beforePages.first()), "PRAGMA user_version") == 13
            && scalar(backups.filePath(beforePages.first()), "SELECT count(*) FROM project_work_records WHERE summary='manual'") == 1
            && scalar(backups.filePath(beforePages.first()), "SELECT count(*) FROM sqlite_master WHERE name='project_record_pages'") == 0,
            QStringLiteral("Original schema 13 snapshot is not usable for rollback"));
        output << "PASS schema 13 page migration, snapshot and reopen" << Qt::endl;

        sql(path, {QStringLiteral("ALTER TABLE project_work_records DROP COLUMN file_kind"),
                   QStringLiteral("PRAGMA user_version = 14")});
        {
            AppDatabase database;
            require(database.open(&error), error);
            const auto files = database.workRecords(1, &error);
            require(files.size() == 3 && files.first().kind == AppDatabase::FileKind::Record,
                    QStringLiteral("Schema 14 files should start as records"));
            require(database.setWorkRecordKind(101, AppDatabase::FileKind::Note, &error), error);
        }
        const auto beforeKinds = backups.entryList({"schema-14-*.sqlite3"}, QDir::Files);
        require(beforeKinds.size() == 1 && scalar(backups.filePath(beforeKinds.first()), "PRAGMA user_version") == 14
            && scalar(backups.filePath(beforeKinds.first()), "SELECT count(*) FROM pragma_table_info('project_work_records') WHERE name='file_kind'") == 0
            && scalar(backups.filePath(beforeKinds.first()), "SELECT count(*) FROM project_record_pages WHERE record_id=101") == 2,
            QStringLiteral("Original schema 14 snapshot is not usable for rollback"));
        require(scalar(path, "SELECT count(*) FROM project_work_records WHERE file_kind=1 AND id=101") == 1,
                QStringLiteral("File kind not saved"));
        output << "PASS schema 14 file kind and rollback snapshot" << Qt::endl;

        sql(path, {QStringLiteral("PRAGMA user_version = 16")});
        {
            AppDatabase database;
            error.clear();
            require(!database.open(&error) && !error.isEmpty(), QStringLiteral("Future schema must be rejected"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == 16, QStringLiteral("Future schema was modified"));
        output << "PASS future schema 16 rejection" << Qt::endl;

        require(QFile::remove(path), QStringLiteral("Cannot reset database"));
        sql(path, {QStringLiteral("CREATE TABLE project_work_records (id INTEGER PRIMARY KEY)"), QStringLiteral("PRAGMA user_version = 0")});
        {
            AppDatabase database;
            error.clear();
            require(!database.open(&error) && !error.isEmpty(), QStringLiteral("Invalid schema must fail"));
        }
        require(scalar(path, QStringLiteral("PRAGMA user_version")) == 0
            && scalar(path, QStringLiteral("SELECT count(*) FROM sqlite_master WHERE name = 'clipboard_tabs'")) == 0,
            QStringLiteral("Failed migration was not rolled back"));
        output << "PASS migration failure rolls back schema and version" << Qt::endl;
        return 0;
    } catch (const std::exception &error) {
        output << "FAIL " << error.what() << Qt::endl;
        return 1;
    }
}
