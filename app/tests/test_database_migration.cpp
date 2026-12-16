#include "data/appdatabase.h"
#include "data/toolidentity.h"
#include "data/workspacerepository.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUuid>
#include <stdexcept>

namespace {
void require(bool ok, const QString &message)
{
    if (!ok) throw std::runtime_error(message.toStdString());
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), file.errorString());
    return file.readAll();
}

void makeSchema10Copy(const QString &path)
{
    const QString connection = QStringLiteral("schema-10-copy");
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        database.setDatabaseName(path);
        require(database.open(), database.lastError().text());
        const QStringList statements {
            QStringLiteral("UPDATE project_work_records SET content=(SELECT content FROM project_record_pages WHERE record_id=project_work_records.id AND position=0)"),
            QStringLiteral("DROP TABLE project_record_pages"),
            QStringLiteral("DROP INDEX tool_commands_tool_stable_key"),
            QStringLiteral("DROP TABLE workspace_recent_objects"),
            QStringLiteral("DROP TABLE command_notification_preferences"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN stable_key"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN self_popup"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background"),
            QStringLiteral("ALTER TABLE tool_commands DROP COLUMN background_timeout_seconds"),
            QStringLiteral("PRAGMA user_version = 10")
        };
        for (const auto &statement : statements) {
            QSqlQuery query(database);
            require(query.exec(statement), query.lastError().text());
        }
    }
    QSqlDatabase::removeDatabase(connection);
}

int schemaVersion(const QString &path)
{
    const QString connection = QStringLiteral("schema-version-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
    int version = -1;
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        database.setDatabaseName(path);
        require(database.open(), database.lastError().text());
        QSqlQuery query(database);
        require(query.exec(QStringLiteral("PRAGMA user_version")) && query.next(), query.lastError().text());
        version = query.value(0).toInt();
    }
    QSqlDatabase::removeDatabase(connection);
    return version;
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (QFileInfo(app.applicationDirPath()).fileName() != QStringLiteral("database-migration-test")) return 2;
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName(QStringLiteral("OrchestrateMigrationTests-%1").arg(QUuid::createUuid().toString(QUuid::Id128)));
    app.setApplicationName(QStringLiteral("Orchestrate"));
    const QString currentDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString organizationDirectory = QFileInfo(currentDirectory).dir().absolutePath();
    const QString portablePath = QDir(app.applicationDirPath()).filePath(QStringLiteral("data/orchestrate.sqlite3"));
    QTextStream output(stdout);
    int result = 0;
    {
        QDir().mkpath(organizationDirectory);
        QTemporaryDir previousApp(QDir(organizationDirectory).filePath(QStringLiteral("previous-name-XXXXXX")));
        QTemporaryDir otherApp(QDir(organizationDirectory).filePath(QStringLiteral("another-name-XXXXXX")));
        try {
            require(previousApp.isValid() && otherApp.isValid(), QStringLiteral("Cannot create isolated legacy directories"));
            const QString portableData = QFileInfo(portablePath).absolutePath();
            require(!QFileInfo::exists(portableData) || QDir(portableData).removeRecursively(),
                    QStringLiteral("Cannot reset isolated fixture including old snapshots"));
            QString error;
            AppDatabase::WorkRecord original;
            AppDatabase::ToolCommand originalCommand;
            int projectId = 0;
            int toolId = 0;
            {
                AppDatabase seed;
                require(seed.open(&error), error);
                require(seed.addProject(QStringLiteral("Migration Project"), {}, &projectId, &error), error);
                require(seed.addWorkRecord(projectId, QStringLiteral("Original summary"), QStringLiteral("Original body\n  keep spacing"), &error), error);
                original = seed.workRecords(projectId).first();
                AppDatabase::AutomationTool legacyTool;
                legacyTool.externalId = QStringLiteral("schema-10-tool");
                legacyTool.name = QStringLiteral("Schema 10 tool");
                legacyTool.targetType = QStringLiteral("windows-local");
                legacyTool.registrationPath = QStringLiteral("D:/旧 工具/custom.anything");
                legacyTool.statePath = QStringLiteral("D:/旧 工具/state.json");
                legacyTool.workingDirectory = QStringLiteral("D:/旧 工具/work");
                require(seed.addAutomationTool(legacyTool, &toolId, &error), error);
                originalCommand.toolId = toolId;
                originalCommand.name = QStringLiteral("Legacy command");
                originalCommand.description = QStringLiteral("Keep description");
                originalCommand.executable = QStringLiteral("python");
                originalCommand.arguments = {QString(), QStringLiteral("a b"), QString(QChar(0x1f)), QString()};
                originalCommand.highRisk = true;
                int commandId = 0;
                require(seed.addToolCommand(originalCommand, &commandId, &error), error);
                originalCommand = seed.toolCommands(toolId, &error).first();
                require(originalCommand.id == commandId, QStringLiteral("Could not read seeded command"));
            }
            const QString legacyPath = previousApp.filePath(QStringLiteral("orchestrate.sqlite3"));
            require(QFile::copy(portablePath, legacyPath), QStringLiteral("Cannot seed old application data"));
            makeSchema10Copy(legacyPath);
            require(schemaVersion(legacyPath) == 10, QStringLiteral("Fixture is not schema 10"));
            const auto legacyBytes = readFile(legacyPath);
            require(QFile::remove(portablePath), QStringLiteral("Cannot remove seed"));
            {
                AppDatabase migrated;
                require(migrated.open(&error), error);
                const auto restored = migrated.workRecords(projectId).first();
                require(restored.id == original.id && restored.title == original.title && restored.pages == original.pages
                            && restored.createdAt == original.createdAt && restored.updatedAt == original.updatedAt,
                        QStringLiteral("Renamed application failed to recover the complete record"));
                const auto commands = migrated.toolCommands(toolId, &error);
                require(error.isEmpty() && commands.size() == 1, error);
                const auto &command = commands.first();
                require(command.id == originalCommand.id && command.name == originalCommand.name
                            && command.description == originalCommand.description
                            && command.executable == originalCommand.executable
                            && command.arguments == originalCommand.arguments && command.highRisk
                            && command.stableKey == CommandIdentity::legacyDatabaseKey(toolId, command.id)
                            && !command.selfPopup && !command.background
                            && command.backgroundTimeoutSeconds == 900 && !command.notificationEnabled,
                        QStringLiteral("Schema 10 command content, arguments or identity changed"));
                require(migrated.workspaceRepository().recentObjects(RecentKind::Project, &error).isEmpty() && error.isEmpty(),
                        QStringLiteral("Schema 10 upgrade must start with empty recent projects"));
                require(migrated.workspaceRepository().recentObjects(RecentKind::Tool, &error).isEmpty() && error.isEmpty(),
                        QStringLiteral("Schema 10 upgrade must start with empty recent tools"));
                const auto note = migrated.workspaceRepository().personalNote(&error);
                require(error.isEmpty() && note.text.isEmpty() && note.icon == NoteIcon::Plan,
                        QStringLiteral("Schema 10 upgrade must use the safe default note"));
                require(readFile(legacyPath) == legacyBytes, QStringLiteral("Migration modified its source"));
                require(migrated.addWorkRecord(projectId, QStringLiteral("Portable-only entry"), QStringLiteral("Body"), &error), error);
            }
            const QDir backups(QFileInfo(portablePath).dir().filePath(QStringLiteral("backups")));
            const auto snapshots = backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files);
            require(snapshots.size() == 1, QStringLiteral("Schema 10 migration did not create one snapshot"));
            require(schemaVersion(backups.filePath(snapshots.first())) == 10,
                    QStringLiteral("Schema 10 snapshot is not the original version"));
            {
                AppDatabase reopened;
                require(reopened.open(&error), error);
                require(reopened.workRecords(projectId).size() == 2, QStringLiteral("Existing portable data was overwritten"));
                require(reopened.toolCommands(toolId, &error).first().stableKey == originalCommand.stableKey,
                        QStringLiteral("Legacy key was not stable after reopening"));
            }
            require(backups.entryList({QStringLiteral("schema-10-*.sqlite3")}, QDir::Files).size() == 1,
                    QStringLiteral("Reopening schema 11 repeated the migration"));
            output << "PASS schema 10 snapshot, command identity, arguments and reopen persistence" << Qt::endl;
            output << "PASS previous-name recovery and portable-data precedence" << Qt::endl;

            const QString secondPath = otherApp.filePath(QStringLiteral("orchestrate.sqlite3"));
            require(QFile::copy(legacyPath, secondPath), QStringLiteral("Cannot seed ambiguous history"));
            require(QFile::remove(portablePath), QStringLiteral("Cannot reset portable fixture"));
            {
                AppDatabase ambiguous;
                error.clear();
                require(!ambiguous.open(&error) && !error.isEmpty() && !QFileInfo::exists(portablePath),
                        QStringLiteral("Ambiguous databases must not be chosen silently"));
            }
            output << "PASS ambiguous history leaves sources untouched" << Qt::endl;

            QDir().mkpath(currentDirectory);
            const QString currentPath = QDir(currentDirectory).filePath(QStringLiteral("orchestrate.sqlite3"));
            require(QFile::copy(legacyPath, currentPath), QStringLiteral("Cannot seed current-name data"));
            {
                AppDatabase current;
                require(current.open(&error), error);
                require(current.workRecords(projectId).first().pages == original.pages, QStringLiteral("Current-name source did not take precedence"));
            }
            require(readFile(legacyPath) == legacyBytes && readFile(secondPath) == legacyBytes,
                    QStringLiteral("Legacy source was modified"));
            require(QFile::remove(currentPath), QStringLiteral("Cannot clean current-name fixture"));
            output << "PASS current-name data takes precedence" << Qt::endl;
        } catch (const std::exception &error) {
            output << "FAIL " << error.what() << Qt::endl;
            result = 1;
        }
    }
    QDir().rmdir(currentDirectory);
    QDir().rmdir(organizationDirectory);
    return result;
}
