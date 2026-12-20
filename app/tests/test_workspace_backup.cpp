#include "data/appdatabase.h"
#include "data/workspacebackup.h"
#include <QCryptographicHash>
#include <QProcess>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTest>

namespace {
void put(const QString &path, QByteArray bytes)
{
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray get(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}
}

class WorkspaceBackupTest : public QObject
{
    Q_OBJECT
    QTemporaryDir work;
    QDir root{work.filePath("隔离工作台")};
    QString archive = work.filePath("完整.orbk");
    QString dbPath = root.filePath("data/orchestrate.sqlite3");

private slots:
    void initTestCase()
    {
        QVERIFY(work.isValid());
        QStandardPaths::setTestModeEnabled(true);
        AppDatabase db;
        QString error;
        QVERIFY2(db.open(&error), qPrintable(error));
        QVERIFY(db.setSetting("test.name", "before"));
        QVERIFY(db.setSetting("global_shortcut_enabled", "false"));
        AppDatabase::WorkRecord record;
        record.pages = {{"notes", "first\nline"}, {QStringLiteral("空页"), {}}, {"third", "last"}};
        record.title = "backup record";
        record.kind = AppDatabase::FileKind::Note;
        QVERIFY(db.createProjectWithRecord("backup project", &record, &error));
        const int sampleId = record.projectId;
        QVERIFY(root.mkpath("data"));
        QVERIFY(QFile::copy(db.databasePath(), dbPath));
        QVERIFY(db.deleteProject(sampleId));
        put(root.filePath("data/record-images/sample.png"), QByteArray(400000, 'a'));
        put(root.filePath("data/skins/天空/theme.json"), "theme");
        put(root.filePath("data/backups/old.sqlite3"), "old");
        put(root.filePath("data/update-check.json"), "prefs");
        put(root.filePath("data/orchestrate.sqlite3-old"), "manual copy");
        put(root.filePath("tools/demo/state/current.json"), "state");
        put(root.filePath("tools/demo/script.py"), "old script");
        WorkspaceBackup backup(root);
        auto connection = QSqlDatabase::addDatabase("QSQLITE", "live");
        connection.setDatabaseName(dbPath);
        QVERIFY(connection.open());
        QSqlQuery query(connection);
        QVERIFY(query.exec("PRAGMA journal_mode=WAL"));
        query.finish();
        QVERIFY(query.exec("UPDATE app_settings SET value='snapshot' WHERE key='test.name'"));
        error = backup.create(archive);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(query.exec("UPDATE app_settings SET value='later' WHERE key='test.name'"));
    }

    void previousSchemaCanStillBeRestored()
    {
        const QDir previous(work.filePath("previous-schema"));
        const auto path = previous.filePath("data/orchestrate.sqlite3");
        QVERIFY(previous.mkpath("data"));
        QVERIFY(QFile::copy(dbPath, path));
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "previous");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec("DROP TABLE project_record_pages"));
            QVERIFY(query.exec("ALTER TABLE tool_commands DROP COLUMN control"));
            QVERIFY(query.exec("PRAGMA user_version=12"));
        }
        QSqlDatabase::removeDatabase("previous");
        const auto oldBackup = work.filePath("previous.orbk");
        WorkspaceBackup backup(previous);
        QVERIFY(backup.create(oldBackup).isEmpty());
        QVERIFY(backup.prepare(oldBackup).isEmpty());
    }

    void rejectInvalid()
    {
        WorkspaceBackup backup(root);
        QVERIFY(!backup.create(root.filePath("data/test.orbk")).isEmpty());
        const auto bytes = get(archive);
        const auto bad = work.filePath("bad.orbk");
        put(bad, bytes.left(bytes.size() - 3));
        QVERIFY(!backup.prepare(bad).isEmpty());
        QVERIFY(!backup.install([](QString *) { return true; }).isEmpty());
        QByteArray corrupt = bytes;
        corrupt[corrupt.size() - 1] ^= 1;
        put(bad, corrupt);
        QVERIFY(!backup.prepare(bad).isEmpty());
        QByteArray incompatible = bytes.chopped(32);
        const auto header = incompatible.indexOf("SQLite format 3");
        QVERIFY(header > 0);
        incompatible[header + 60] = 1; // PRAGMA user_version is a big-endian integer.
        put(bad, incompatible + QCryptographicHash::hash(incompatible, QCryptographicHash::Sha256));
        QVERIFY(backup.prepare(bad).contains(QStringLiteral("版本不匹配")));
        for (auto path : {"data/../unsafeX", "data/xx:streamX", "data/../a/b/c/d", "data/NUL/abc.de"}) {
            QByteArray unsafe = bytes.chopped(32);
            const auto pos = unsafe.indexOf("data/update-check.json");
            QVERIFY(pos > 0);
            unsafe.replace(pos, 22, QByteArray(path).leftJustified(22, 'x'));
            put(bad, unsafe + QCryptographicHash::hash(unsafe, QCryptographicHash::Sha256));
            QVERIFY(!backup.prepare(bad).isEmpty());
        }
        backup.cancel();
        QVERIFY(!backup.create(archive).isEmpty());
        QCOMPARE(get(archive), bytes);
        QVERIFY(!backup.prepare(archive).isEmpty());
    }

#ifdef Q_OS_WIN
    void recoverDamagedInstallationAndRestart()
    {
        const QDir isolated(work.filePath("恢复测试"));
        const auto exe = isolated.filePath("RestoreRestartFixture.exe");
        const auto fixture = QDir(QCoreApplication::applicationDirPath()).filePath("RestoreRestartFixture.exe");
        put(isolated.filePath("data/orchestrate.sqlite3"), "damaged");
        QVERIFY(QFile::copy(archive, isolated.filePath("saved.orbk")));
        QVERIFY(QFile::copy(fixture, exe));
        QProcess child;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("ORCHESTRATE_RESTORE_FIXTURE", isolated.absolutePath());
        child.setProcessEnvironment(env);
        child.setWorkingDirectory(isolated.absolutePath());
        child.start(exe, QStringList{});
        QVERIFY2(child.waitForFinished(20000), qPrintable(child.errorString()));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QVERIFY2(child.exitCode() == 0, child.readAllStandardError().constData());
        QTRY_VERIFY_WITH_TIMEOUT(isolated.exists("home.ready"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::remove(exe) || !QFileInfo::exists(exe), 5000);
        QVERIFY(WorkspaceBackup::pendingRestore(isolated).isEmpty());
        QCOMPARE(get(isolated.filePath("tools/demo/state/current.json")), "state");
        const auto previous = isolated.entryList({"Orchestrate-before-restore-*"}, QDir::Dirs);
        QCOMPARE(previous.size(), 1);
        QCOMPARE(get(isolated.filePath(previous.first() + "/data/orchestrate.sqlite3")), "damaged");
    }
#endif

    void rollbackAndReopen()
    {
        QSqlDatabase::removeDatabase("live");
        put(root.filePath("tools/demo/state/current.json"), "later");
        put(root.filePath("tools/demo/script.py"), "keep this");
        put(root.filePath("data/later.txt"), "later");
        put(root.filePath("tools/later/state/new.json"), "new");
        WorkspaceBackup failed(root);
        QCOMPARE(failed.prepare(archive), QString());
        QVERIFY(failed.install([](QString *error) { *error = "injected"; return false; }).contains("injected"));
        QVERIFY(WorkspaceBackup::pendingRestore(root).isEmpty());
        QCOMPARE(get(root.filePath("data/later.txt")), "later");
        QCOMPARE(get(root.filePath("tools/demo/state/current.json")), "later");
        QCOMPARE(get(root.filePath("tools/later/state/new.json")), "new");
        WorkspaceBackup ok(root);
        QCOMPARE(ok.prepare(archive), QString());
        QCOMPARE(ok.install([&](QString *) {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "after");
            db.setDatabaseName(dbPath);
            if (!db.open()) return false;
            QSqlQuery q(db);
            return q.exec("SELECT value FROM app_settings WHERE key='test.name'") && q.next()
                && q.value(0).toString() == "snapshot"
                && q.exec("SELECT name,content FROM project_record_pages WHERE record_id IN "
                          "(SELECT id FROM project_work_records WHERE title='backup record' AND file_kind=1) ORDER BY record_id DESC, position")
                && q.next() && q.value(0) == "notes" && q.value(1) == "first\nline"
                && q.next() && q.value(0) == QStringLiteral("空页") && q.value(1).toString().isEmpty()
                && q.next() && q.value(0) == "third" && q.value(1) == "last";
        }), QString());
        QSqlDatabase::removeDatabase("after");
        QCOMPARE(get(root.filePath("tools/demo/state/current.json")), "state");
        QCOMPARE(get(root.filePath("tools/demo/script.py")), "keep this");
        QCOMPARE(get(root.filePath("data/record-images/sample.png")).size(), 400000);
        QCOMPARE(get(root.filePath("data/skins/天空/theme.json")), "theme");
        QCOMPARE(get(root.filePath("data/backups/old.sqlite3")), "old");
        QCOMPARE(get(root.filePath("data/update-check.json")), "prefs");
        QCOMPARE(get(root.filePath("data/orchestrate.sqlite3-old")), "manual copy");
        QVERIFY(!QFile::exists(root.filePath("data/later.txt")));
        QCOMPARE(get(QDir(ok.previousDirectory()).filePath("data/later.txt")), "later");
        QCOMPARE(get(QDir(ok.previousDirectory()).filePath("tools/later/state/new.json")), "new");
        QVERIFY(WorkspaceBackup::pendingRestore(root).isEmpty());
    }
};

QTEST_GUILESS_MAIN(WorkspaceBackupTest)
#include "test_workspace_backup.moc"
