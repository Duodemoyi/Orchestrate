#include "platform/installdirguard.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

class InstallDirGuardTest : public QObject {
    Q_OBJECT
private slots:
    void detectsProtectedWindowsPaths()
    {
        const InstallDirCheck pf = InstallDirGuard::checkDirectory(QStringLiteral("C:/Program Files/Orchestrate"));
        QVERIFY(!pf.writable);
        QVERIFY(pf.protectedSystemPath);
        QVERIFY(!pf.reason.isEmpty());

        const InstallDirCheck pf86 = InstallDirGuard::checkDirectory(QStringLiteral("C:\\Program Files (x86)\\Orchestrate"));
        QVERIFY(!pf86.writable);
        QVERIFY(pf86.protectedSystemPath);

        const InstallDirCheck win = InstallDirGuard::checkDirectory(QStringLiteral("C:/Windows/Temp/Orchestrate"));
        QVERIFY(!win.writable);
        QVERIFY(win.protectedSystemPath);
    }

    void writableDirectoryPassesAndCleansProbe()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const InstallDirCheck status = InstallDirGuard::checkDirectory(dir.path());
        QVERIFY2(status.writable, qPrintable(status.reason));
        QVERIFY(!status.protectedSystemPath);

        const QStringList leftover = QDir(dir.path()).entryList(
            {QStringLiteral(".orchestrate-write-probe-*")},
            QDir::Files | QDir::Hidden);
        QVERIFY(leftover.isEmpty());
    }

    void missingDirectoryFailsProbe()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString missing = dir.filePath(QStringLiteral("does-not-exist-subdir"));
        const InstallDirCheck status = InstallDirGuard::checkDirectory(missing);
        QVERIFY(!status.writable);
        QVERIFY(!status.protectedSystemPath);
        QVERIFY(!status.reason.isEmpty());
    }

    void recommendedDirectoryIsUnderLocalAppData()
    {
        const QString recommended = InstallDirGuard::recommendedPortableDirectory();
        QVERIFY(!recommended.isEmpty());
        QVERIFY(QFileInfo(recommended).fileName().startsWith("Orchestrate"));
        QVERIFY(!QFileInfo::exists(recommended));
    }

    void migratesPortableDirectoryAndRejectsInvalidTargets()
    {
        QTemporaryDir src;
        QTemporaryDir dstParent;
        QVERIFY(src.isValid());
        QVERIFY(dstParent.isValid());

        QVERIFY(QDir(src.path()).mkpath(QStringLiteral("data/sub")));
        {
            QFile exe(src.filePath(QStringLiteral("Orchestrate.exe")));
            QVERIFY(exe.open(QIODevice::WriteOnly));
            exe.write("binary-stub");
        }
        {
            QFile db(src.filePath(QStringLiteral("data/sub/workspace.db")));
            QVERIFY(db.open(QIODevice::WriteOnly));
            db.write("sqlite-stub");
        }
        {
            QFile lock(src.filePath(QStringLiteral("instance.lock")));
            QVERIFY(lock.open(QIODevice::WriteOnly));
            lock.write("lock");
        }

        std::atomic_bool cancelled = false;
        // Reject same or subdirectory target
        QVERIFY(!InstallDirGuard::migratePortableDirectory(src.path(), src.path(), cancelled).isEmpty());
        QVERIFY(!InstallDirGuard::migratePortableDirectory(src.path(), src.filePath(QStringLiteral("nested")), cancelled).isEmpty());
        // Reject protected target
        QVERIFY(!InstallDirGuard::migratePortableDirectory(src.path(), QStringLiteral("C:/Program Files/Orchestrate"), cancelled).isEmpty());

        const QString target = dstParent.filePath(QStringLiteral("MigratedOrchestrate"));
        cancelled = true;
        QVERIFY(!InstallDirGuard::migratePortableDirectory(src.path(), target, cancelled).isEmpty());
        QVERIFY(QDir(dstParent.path()).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));
        cancelled = false;
        QCOMPARE(InstallDirGuard::migratePortableDirectory(src.path(), target, cancelled), QString());
        QVERIFY(QFileInfo::exists(src.filePath("data/sub/workspace.db")));

        QVERIFY(QFileInfo::exists(QDir(target).filePath(QStringLiteral("Orchestrate.exe"))));
        QVERIFY(QFileInfo::exists(QDir(target).filePath(QStringLiteral("data/sub/workspace.db"))));
        QVERIFY(!QFileInfo::exists(QDir(target).filePath(QStringLiteral("instance.lock"))));
        QFile saved(QDir(target).filePath("data/sub/workspace.db"));
        QVERIFY(saved.open(QIODevice::WriteOnly));
        QCOMPARE(saved.write("already here"), 12);
        saved.close();
        QVERIFY(!InstallDirGuard::migratePortableDirectory(src.path(), target, cancelled).isEmpty());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), "already here");
    }
};

QTEST_MAIN(InstallDirGuardTest)
#include "test_install_dir_guard.moc"
