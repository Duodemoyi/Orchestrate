#include "mainwindow.h"
#include "pages/homepage.h"
#include "pages/automationpage.h"
#include "pages/demorecord.h"
#include "pages/collaborationrecorddialog.h"
#include "pages/settingspage.h"
#include "widgets/mathpreview.h"
#include "widgets/markdownedit.h"
#include "pages/backupdialog.h"
#include <QFileDialog>
#include <QTemporaryDir>
#include <QMessageBox>
#include "platform/fileaccess.h"
#include "widgets/recordimagestore.h"
#include <QDialogButtonBox>
#include <QAction>
#include <QTimer>
#include "pages/projectspage.h"
#include "test_support.h"
#include "ui/theme.h"
#include "widgets/personalnoteeditor.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QInputMethodEvent>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTest>
#include <QTextBlock>
#include <QTextLayout>
#include <QToolButton>
#include <QUuid>

namespace {

bool sql(const QString &path, const QStringList &statements, QString *error = nullptr)
{
    const QString name = QStringLiteral("home-sql-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
    bool ok = true;
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        database.setDatabaseName(path);
        ok = database.open();
        if (!ok && error) *error = database.lastError().text();
        for (const auto &statement : statements) {
            QSqlQuery query(database);
            if (ok && !query.exec(statement)) {
                ok = false;
                if (error) *error = query.lastError().text();
            }
        }
    }
    QSqlDatabase::removeDatabase(name);
    return ok;
}

qint64 scalar(const QString &path, const QString &statement)
{
    const QString name = QStringLiteral("home-scalar-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
    qint64 result = -1;
    {
        auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        database.setDatabaseName(path);
        if (database.open()) {
            QSqlQuery query(database);
            if (query.exec(statement) && query.next()) result = query.value(0).toLongLong();
        }
    }
    QSqlDatabase::removeDatabase(name);
    return result;
}

void mousePress(QWidget *widget)
{
    const QPointF point(3, 3);
    QMouseEvent event(QEvent::MouseButtonPress, point, widget->mapToGlobal(point.toPoint()),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

} // namespace

class HomePageTest : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<AppDatabase> database_;

    int addProject(const QString &name)
    {
        int id = 0;
        QString error;
        const bool saved = database_->addProject(name, QString(), &id, &error);
        return saved ? id : (qFatal("%s", qPrintable(error)), 0);
    }

    int addTool(const QString &externalId, const QString &name)
    {
        AppDatabase::AutomationTool tool;
        tool.externalId = externalId;
        tool.name = name;
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = QStringLiteral("tool.json");
        int id = 0;
        QString error;
        const bool saved = database_->addAutomationTool(tool, &id, &error);
        return saved ? id : (qFatal("%s", qPrintable(error)), 0);
    }

    HomePage *showHomePage()
    {
        auto *home = new HomePage(database_.get());
        home->resize(1000, 700);
        home->show();
        QTest::qWait(20);
        return home;
    }

    void sendInputMethod(QPlainTextEdit *text, const QString &preedit, const QString &commit)
    {
        QInputMethodEvent event(preedit, {});
        event.setCommitString(commit);
        QApplication::sendEvent(text, &event);
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        UiTheme::install(*qApp);
        qApp->setOrganizationName(QStringLiteral("OrchestrateHome-%1").arg(QUuid::createUuid().toString(QUuid::Id128)));
        qApp->setApplicationName(QStringLiteral("OrchestrateHomeTests"));
    }

    void init()
    {
        const QString data = QDir(qApp->applicationDirPath()).filePath(QStringLiteral("data"));
        QVERIFY(!QFileInfo::exists(data) || QDir(data).removeRecursively());
        database_ = std::make_unique<AppDatabase>();
        QString error;
        QVERIFY2(database_->open(&error), qPrintable(error));
    }

    void cleanup()
    {
        database_.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void optionalFirstRun()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        window.resize(980, 640);
        window.show();
        QTest::qWait(40);
        auto *home = window.findChild<HomePage *>();
        QVERIFY(home && home->isVisible());
        const auto button = [&](const char *name) { return window.findChild<QPushButton *>(name); };
        for (auto name : {"importDemoRecord", "importExampleTool", "quickClipboardHomeEnable",
                          "screenOcrHomeEnable", "clipboardMonitorHomeEnable", "dismissHomeTips"}) {
            auto *action = button(name);
            QVERIFY(action && action->isVisible());
            QVERIFY(home->rect().contains(action->mapTo(home, action->rect().topRight())));
        }
        QVERIFY(button("backupWorkspace") && button("restoreWorkspace"));
        QVERIFY(button("quickClipboardHomeEnable")->text().contains("Alt+D"));
        QVERIFY(button("screenOcrHomeEnable")->text().contains("Alt+S"));
        QVERIFY(!button("quickClipboardEnabled")->isChecked());
        QVERIFY(!button("screenOcrEnabled")->isChecked());
        QVERIFY(database_->projects().isEmpty());
        QVERIFY(database_->automationTools(0).isEmpty());
        auto *listening = window.findChild<QAction *>("clipboardListening");
        QVERIFY(listening && !listening->isChecked());
        TestSupport::capture(window, "first-run");
        if (QGuiApplication::platformName() == "offscreen") {
            button("quickClipboardHomeEnable")->click();
            QVERIFY(button("quickClipboardEnabled")->isChecked());
            QVERIFY(!listening->isChecked());
            QVERIFY(!button("screenOcrEnabled")->isChecked());
            button("screenOcrHomeEnable")->click();
            QVERIFY(button("screenOcrEnabled")->isChecked());
            QCOMPARE(database_->setting("screen_ocr_enabled"), "true");
            QCOMPARE(database_->setting("quick_clipboard_enabled"), "true");
        }
        button("clipboardMonitorHomeEnable")->click();
        QVERIFY(listening->isChecked());
        QCOMPARE(database_->setting("clipboard.monitor"), "true");
        listening->setChecked(false);
        QVERIFY(button("clipboardMonitorHomeEnable")->isEnabled());
        button("dismissHomeTips")->click();
        home->reload();
        QVERIFY(!button("dismissHomeTips")->isVisible());
        button("importDemoRecord")->click();
        QTRY_COMPARE(window.currentPage(), WorkspacePage::Projects);
        QVERIFY(window.findChild<CollaborationRecordDialog *>());
        QTRY_VERIFY(window.findChild<QWidget *>("recordBodyEditor")->isVisible());
        const auto projects = database_->projects();
        QCOMPARE(projects.size(), 1);
        const auto records = database_->workRecords(projects.first().id);
        QCOMPARE(records.size(), 1);
        const auto content = records.first().pages.first().content;
        QVERIFY(content.contains("{color:rainbow}") && content.contains("\\sqrt"));
        const auto ids = RecordImageStore::extractIds(content);
        QCOMPARE(ids.size(), 1);
        RecordImageStore images(QFileInfo(database_->databasePath()).dir().filePath("record-images"));
        QVERIFY(!images.image(*ids.begin()).isNull());
        auto *body = window.findChild<QWidget *>("recordBodyEditor")->findChild<MarkdownEdit *>();
        QVERIFY(body);
        QTRY_VERIFY_WITH_TIMEOUT(body->math()->images().size() >= 3, 6000);
        QTest::qWait(80);
        TestSupport::capture(window, "demo-record");
        QVERIFY(window.showHome());
        QTRY_VERIFY(home->isVisible());
        QVERIFY(!button("importDemoRecord")->isVisible());
        QVERIFY(button("importExampleTool")->isVisible());
        QCOMPARE(database_->workspaceRepository().recentObjects(RecentKind::Project).size(), 1);
        for (bool accept : {false, true}) {
            bool previewed = false;
            QTimer::singleShot(0, &window, [&] {
                auto *preview = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!preview) return;
                previewed = preview->objectName() == "manifestUpdatePreview";
                if (previewed && accept) preview->accept();
                else preview->reject();
            });
            button("importExampleTool")->click();
            QVERIFY(previewed);
            QCOMPARE(database_->automationTools(0).size(), accept ? 1 : 0);
        }
        QTRY_COMPARE(window.currentPage(), WorkspacePage::Tools);
        const auto tool = database_->automationTools(0).first();
        QCOMPARE(tool.externalId, "example-adapter");
        QVERIFY(!tool.builtin && QFileInfo::exists(tool.registrationPath));
        QVERIFY(QFileInfo::exists(QDir(tool.workingDirectory).filePath("adapter.py")));
        QCOMPARE(database_->toolCommands(tool.id).size(), 4);
        QVERIFY(!window.findChild<AutomationPage *>()->hasRunningCommands());
        QVERIFY(window.showHome());
        QTRY_VERIFY(home->isVisible());
        QVERIFY(!button("importExampleTool")->isVisible());
    }

    void backupAndRestoreDialogs()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("workbench.orbk");
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        window.resize(980, 640);
        window.show();
        const auto navigation = window.findChildren<QPushButton *>("navButton");
        navigation.at(workspacePageIndex(WorkspacePage::Settings))->click();
        auto *settings = window.findChild<SettingsPage *>();
        auto *backup = window.findChild<QPushButton *>("backupWorkspace");
        QVERIFY(settings && backup);
        QTest::qWait(280);
        settings->ensureWidgetVisible(backup, 0, 100);
        TestSupport::capture(window, "backup-settings");
        QTimer driver;
        QElapsedTimer elapsed;
        elapsed.start();
        bool selected = false;
        bool confirmed = false;
        bool accept = false;
        connect(&driver, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                if (elapsed.elapsed() > 10000) {
                    picker->reject();
                    return;
                }
                if (selected) return;
                selected = true;
                picker->setDirectory(temp.path());
                auto *name = picker->findChild<QLineEdit *>("fileNameEdit");
                if (!name) {
                    picker->reject();
                    return;
                }
                name->setText(QFileInfo(path).fileName());
                QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
            } else if (auto *message = qobject_cast<QMessageBox *>(modal)) {
                confirmed = message->windowTitle() == QStringLiteral("恢复并重启");
                if (confirmed) message->button(accept ? QMessageBox::Yes : QMessageBox::No)->click();
                else message->accept();
            }
        });
        driver.start(30);
        backup->click();
        QVERIFY(selected && QFileInfo(path).size() > 0);
        selected = false;
        window.findChild<QPushButton *>("restoreWorkspace")->click();
        QVERIFY(confirmed && !window.pendingRestore());
        selected = confirmed = false;
        accept = true;
        auto verified = BackupDialog::run(&window, true);
        QVERIFY(confirmed && verified);
        QVERIFY(database_->isOpen());
    }

    void demoFailureDoesNotLeaveProjectOrImage()
    {
        QVERIFY(sql(database_->databasePath(), {"CREATE TRIGGER demo_fail BEFORE INSERT ON project_work_records "
            "BEGIN SELECT RAISE(ABORT, 'demo failure'); END"}));
        QString error;
        AppDatabase::WorkRecord record;
        QVERIFY(!DemoRecord::importRecord(*database_, &record, &error));
        QVERIFY(error.contains("demo failure"));
        QVERIFY(database_->projects().isEmpty());
        QVERIFY(QDir(QFileInfo(database_->databasePath()).dir().filePath("record-images")).entryList(QDir::Files).isEmpty());
    }

    void recentCapacityOrderingRenameDeleteAndFailure()
    {
        auto workspace = database_->workspaceRepository();
        for (const auto &invalid : {QStringLiteral("abc"), QStringLiteral("01"),
                                    QStringLiteral("0"), QStringLiteral("-1")}) {
            QString error;
            QVERIFY(!workspace.recordOpen({RecentKind::Project, invalid}, &error));
            QVERIFY(!error.isEmpty());
        }
        QCOMPARE(scalar(database_->databasePath(),
                        QStringLiteral("SELECT count(*) FROM workspace_recent_objects")), 0);
        QList<int> ids;
        for (int index = 0; index < 12; ++index)
            ids.append(addProject(index == 2 || index == 5 ? QStringLiteral("同名项目")
                                                           : QStringLiteral("项目 %1").arg(index)));
        for (int id : ids) QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(id)}));
        auto recent = workspace.recentObjects(RecentKind::Project);
        QCOMPARE(recent.size(), WorkspaceRepository::RecentLimit);
        QCOMPARE(recent.first().ref.stableKey, QString::number(ids.last()));
        QCOMPARE(recent.last().ref.stableKey, QString::number(ids.at(2)));
        for (int index = 1; index < recent.size(); ++index)
            QVERIFY(recent.at(index - 1).sequence > recent.at(index).sequence);
        QVERIFY(recent.at(0).openedAt.isValid());

        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(ids.at(5))}));
        recent = workspace.recentObjects(RecentKind::Project);
        QCOMPARE(recent.size(), WorkspaceRepository::RecentLimit);
        QCOMPARE(recent.first().ref.stableKey, QString::number(ids.at(5)));
        QCOMPARE(recent.first().displayName, QStringLiteral("同名项目"));

        auto renamed = database_->projects().at(0);
        renamed.id = ids.at(5);
        renamed.name = QStringLiteral("重命名后的当前名称");
        QVERIFY(database_->updateProject(renamed));
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().displayName,
                 QStringLiteral("重命名后的当前名称"));

        database_.reset();
        database_ = std::make_unique<AppDatabase>();
        QVERIFY(database_->open());
        workspace = database_->workspaceRepository();
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().ref.stableKey, QString::number(ids.at(5)));

        QVERIFY2(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_recent_project_delete BEFORE DELETE ON workspace_recent_objects "
            "WHEN OLD.object_type=1 BEGIN SELECT RAISE(ABORT,'recent delete failed'); END")}), "trigger");
        QVERIFY(!database_->deleteProject(ids.at(5)));
        bool stillThere = false;
        for (const auto &project : database_->projects()) stillThere |= project.id == ids.at(5);
        QVERIFY(stillThere);
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().ref.stableKey, QString::number(ids.at(5)));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_recent_project_delete")}));
        QVERIFY(database_->deleteProject(ids.at(5)));
        for (const auto &object : workspace.recentObjects(RecentKind::Project))
            QVERIFY(object.ref.stableKey != QString::number(ids.at(5)));

        const QList<RecentObject> before = workspace.recentObjects(RecentKind::Project);
        const qint64 beforeCount = scalar(database_->databasePath(),
                                          QStringLiteral("SELECT count(*) FROM workspace_recent_objects"));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE projects RENAME TO projects_unavailable")}));
        QString error;
        QVERIFY(workspace.recentObjects(RecentKind::Project, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QCOMPARE(scalar(database_->databasePath(),
                        QStringLiteral("SELECT count(*) FROM workspace_recent_objects")), beforeCount);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE projects_unavailable RENAME TO projects")}));
        const auto after = workspace.recentObjects(RecentKind::Project, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(after.size(), before.size());
        for (int index = 0; index < after.size(); ++index)
            QCOMPARE(after.at(index).ref.stableKey, before.at(index).ref.stableKey);

        // A successful lookup that proves absence may clean only that stale ref.
        const int stale = ids.last();
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DELETE FROM projects WHERE id=%1").arg(stale)}));
        const auto cleaned = workspace.recentObjects(RecentKind::Project);
        for (const auto &object : cleaned) QVERIFY(object.ref.stableKey != QString::number(stale));
    }

    void toolIdentityLifecycleAndRollback()
    {
        const int first = addTool(QStringLiteral("same-name-a"), QStringLiteral("同名工具"));
        const int second = addTool(QStringLiteral("same-name-b"), QStringLiteral("同名工具"));
        auto workspace = database_->workspaceRepository();
        ToolIdentity firstIdentity;
        ToolIdentity secondIdentity;
        for (const auto &tool : database_->automationTools()) {
            if (tool.id == first) firstIdentity = ToolIdentity::fromTool(tool);
            if (tool.id == second) secondIdentity = ToolIdentity::fromTool(tool);
        }
        QVERIFY(firstIdentity.canonicalKey() != secondIdentity.canonicalKey());
        QVERIFY(workspace.recordOpen({RecentKind::Tool, firstIdentity.canonicalKey()}));
        QVERIFY(workspace.recordOpen({RecentKind::Tool, secondIdentity.canonicalKey()}));
        auto recent = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), 2);
        QVERIFY(recent.at(0).ref.stableKey != recent.at(1).ref.stableKey);

        auto renamed = database_->automationTools().at(0);
        renamed.id = first;
        renamed.externalId = firstIdentity.declarationId;
        renamed.targetType = firstIdentity.target.targetType;
        renamed.name = QStringLiteral("工具的新名字");
        QVERIFY(database_->updateAutomationTool(renamed));
        for (const auto &object : workspace.recentObjects(RecentKind::Tool)) {
            if (object.ref.stableKey == firstIdentity.canonicalKey())
                QCOMPARE(object.displayName, QStringLiteral("工具的新名字"));
        }

        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_recent_tool_delete BEFORE DELETE ON workspace_recent_objects "
            "WHEN OLD.object_type=2 BEGIN SELECT RAISE(ABORT,'tool recent delete failed'); END")}));
        QVERIFY(!database_->deleteAutomationTool(first));
        QVERIFY(database_->automationTools().size() == 2);
        QCOMPARE(workspace.recentObjects(RecentKind::Tool).size(), 2);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_recent_tool_delete")}));
        QVERIFY(database_->deleteAutomationTool(first));
        recent = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), 1);
        QCOMPARE(recent.first().ref.stableKey, secondIdentity.canonicalKey());

        const int duplicateA = addTool(QStringLiteral("duplicate-identity"), QStringLiteral("旧副本"));
        const int duplicateB = addTool(QStringLiteral("duplicate-identity"), QStringLiteral("幸存副本"));
        ToolIdentity duplicateIdentity;
        for (const auto &tool : database_->automationTools())
            if (tool.id == duplicateA) duplicateIdentity = ToolIdentity::fromTool(tool);
        QVERIFY(workspace.recordOpen({RecentKind::Tool, duplicateIdentity.canonicalKey()}));
        QCOMPARE(scalar(database_->databasePath(), QStringLiteral(
            "SELECT count(*) FROM workspace_recent_objects WHERE object_type=2")), 2);
        QVERIFY(database_->deleteAutomationTool(duplicateA));
        recent = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), 2);
        QCOMPARE(recent.first().displayName, QStringLiteral("幸存副本"));
        QVERIFY(database_->deleteAutomationTool(duplicateB));
        QCOMPARE(workspace.recentObjects(RecentKind::Tool).size(), 1);

        QList<QString> capacityKeys;
        for (int index = 0; index <= WorkspaceRepository::RecentLimit; ++index) {
            const int id = addTool(QStringLiteral("capacity-%1").arg(index), QStringLiteral("容量 %1").arg(index));
            for (const auto &tool : database_->automationTools()) {
                if (tool.id == id) capacityKeys.append(ToolIdentity::fromTool(tool).canonicalKey());
            }
        }
        for (int index = 0; index < WorkspaceRepository::RecentLimit; ++index)
            QVERIFY(workspace.recordOpen({RecentKind::Tool, capacityKeys.at(index)}));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_capacity_prune BEFORE DELETE ON workspace_recent_objects "
            "WHEN OLD.object_type=2 AND OLD.stable_key='%1' "
            "BEGIN SELECT RAISE(ABORT,'capacity prune failed'); END").arg(capacityKeys.first())}));
        QString error;
        QVERIFY(!workspace.recordOpen({RecentKind::Tool, capacityKeys.last()}, &error));
        recent = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), WorkspaceRepository::RecentLimit);
        QCOMPARE(recent.first().ref.stableKey, capacityKeys.at(WorkspaceRepository::RecentLimit - 1));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_capacity_prune")}));
        QVERIFY(workspace.recordOpen({RecentKind::Tool, capacityKeys.last()}));
        recent = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), WorkspaceRepository::RecentLimit);
        QCOMPARE(recent.first().ref.stableKey, capacityKeys.last());

        const auto beforeFailedMove = recent;
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_recent_reinsert BEFORE INSERT ON workspace_recent_objects "
            "WHEN NEW.object_type=2 BEGIN SELECT RAISE(ABORT,'recent reinsert failed'); END")}));
        QVERIFY(!workspace.recordOpen({RecentKind::Tool, capacityKeys.at(4)}, &error));
        const auto afterFailedMove = workspace.recentObjects(RecentKind::Tool, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(afterFailedMove.size(), beforeFailedMove.size());
        for (int index = 0; index < afterFailedMove.size(); ++index) {
            QCOMPARE(afterFailedMove.at(index).ref.stableKey, beforeFailedMove.at(index).ref.stableKey);
            QCOMPARE(afterFailedMove.at(index).sequence, beforeFailedMove.at(index).sequence);
            QCOMPARE(afterFailedMove.at(index).openedAt, beforeFailedMove.at(index).openedAt);
        }
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_recent_reinsert")}));
    }

    void personalNoteAtomicPersistenceAndUnicodeBoundaries()
    {
        auto workspace = database_->workspaceRepository();
        QString error;
        const auto initial = workspace.personalNote(&error);
        QVERIFY(error.isEmpty() && initial.text.isEmpty() && initial.icon == NoteIcon::Plan);

        const QString combined = QStringLiteral("e\u0301");
        const char32_t familyCodepoints[] = {0x1f468, 0x200d, 0x1f469, 0x200d, 0x1f467, 0x200d, 0x1f466, 0};
        const QString family = QString::fromUcs4(familyCodepoints);
        const PersonalNote note {family + combined + QStringLiteral("\n第二行"), NoteIcon::Idea};
        QVERIFY2(workspace.savePersonalNote(note, &error), qPrintable(error));
        auto restored = workspace.personalNote(&error);
        QCOMPARE(restored.text, note.text);
        QVERIFY(restored.icon == NoteIcon::Idea);
        QVERIFY(workspace.savePersonalNote({QString(), NoteIcon::Idea}, &error));
        restored = workspace.personalNote(&error);
        QVERIFY(restored.text.isEmpty() && restored.icon == NoteIcon::Idea);

        QVERIFY(workspace.savePersonalNote({combined.repeated(300), NoteIcon::Plan}, &error));
        QVERIFY(!workspace.savePersonalNote({combined.repeated(301), NoteIcon::Plan}, &error));
        QVERIFY(error.contains(QStringLiteral("300")));
        QVERIFY(workspace.savePersonalNote({QStringLiteral("1\n2\n3\n4"), NoteIcon::Plan}, &error));
        QVERIFY(!workspace.savePersonalNote({QStringLiteral("1\n2\n3\n4\n5"), NoteIcon::Plan}, &error));
        QVERIFY(error.contains(QStringLiteral("4")));
        QVERIFY(!workspace.savePersonalNote({QStringLiteral("bad icon"), static_cast<NoteIcon>(99)}, &error));

        const PersonalNote persisted = workspace.personalNote();
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_note_update BEFORE UPDATE ON app_settings "
            "WHEN OLD.key='workspace.personal_note.v1' BEGIN SELECT RAISE(ABORT,'note read only'); END")}));
        QVERIFY(!workspace.savePersonalNote({QStringLiteral("不能覆盖"), NoteIcon::Idea}, &error));
        QCOMPARE(workspace.personalNote().text, persisted.text);
        QVERIFY(workspace.personalNote().icon == persisted.icon);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_note_update")}));

        const QByteArray damaged = QStringLiteral("{\"version\":1,\"text\":\"原句\",\"icon\":\"unknown\"}").toUtf8();
        QVERIFY(database_->setSetting(WorkspaceRepository::PersonalNoteSettingKey, QString::fromUtf8(damaged)));
        const auto safe = workspace.personalNote(&error);
        QVERIFY(!error.isEmpty() && safe.text.isEmpty() && safe.icon == NoteIcon::Plan);
        QCOMPARE(database_->setting(WorkspaceRepository::PersonalNoteSettingKey).toUtf8(), damaged);
        QVERIFY(database_->setSetting(WorkspaceRepository::PersonalNoteSettingKey, QStringLiteral("not json")));
        QVERIFY(!workspace.personalNote(&error).text.size());
        QVERIFY(!error.isEmpty());
        QCOMPARE(database_->setting(WorkspaceRepository::PersonalNoteSettingKey), QStringLiteral("not json"));
    }

    void personalNoteFailedReadCannotBecomeSaveableSnapshot()
    {
        const QByteArray damaged = QStringLiteral("{\"version\":1,\"text\":\"不能覆盖的原句\",\"icon\":\"unknown\"}").toUtf8();
        QVERIFY(database_->setSetting(WorkspaceRepository::PersonalNoteSettingKey, QString::fromUtf8(damaged)));
        std::unique_ptr<HomePage> home(showHomePage());
        auto *editor = home->noteEditor();
        auto *text = editor->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        auto *icon = editor->findChild<QToolButton *>(QStringLiteral("personalNoteIcon"));
        QVERIFY(text && icon && text->isReadOnly() && !icon->isEnabled());
        editor->beginEdit();
        QTest::mouseDClick(text->viewport(), Qt::LeftButton);
        QTest::keyClick(text, Qt::Key_F2);
        icon->click();
        QVERIFY(!editor->isEditing());
        QCOMPARE(database_->setting(WorkspaceRepository::PersonalNoteSettingKey).toUtf8(), damaged);

        auto workspace = database_->workspaceRepository();
        QVERIFY(workspace.savePersonalNote({QStringLiteral("最后已知良好值"), NoteIcon::Idea}));
        home->reload();
        QCOMPARE(text->toPlainText(), QStringLiteral("最后已知良好值"));
        QVERIFY(icon->isEnabled());
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE app_settings RENAME TO settings_unavailable")}));
        home->reload();
        QCOMPARE(text->toPlainText(), QStringLiteral("最后已知良好值"));
        QVERIFY(!icon->isEnabled());
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE settings_unavailable RENAME TO app_settings")}));
        // The database has recovered with a different valid value, but the page
        // has not reread it. Neither an icon click nor editing may save fallback data.
        QVERIFY(workspace.savePersonalNote({QStringLiteral("恢复后的原文"), NoteIcon::Plan}));
        icon->click();
        editor->beginEdit();
        QVERIFY(!editor->isEditing());
        QCOMPARE(workspace.personalNote().text, QStringLiteral("恢复后的原文"));
        QCOMPARE(editor->savedNote().text, QStringLiteral("最后已知良好值"));

        home->findChild<QPushButton *>(QStringLiteral("personalNoteRetry"))->click();
        QCOMPARE(text->toPlainText(), QStringLiteral("恢复后的原文"));
        QVERIFY(icon->isEnabled());
        editor->beginEdit();
        QVERIFY(editor->isEditing());
        QTest::keyClick(text, Qt::Key_Escape);
        QCOMPARE(workspace.personalNote().text, QStringLiteral("恢复后的原文"));
    }

    void homeDualEmptyStatesAndIndependentRetry()
    {
        std::unique_ptr<HomePage> home(showHomePage());
        auto *projects = home->findChild<QListWidget *>(QStringLiteral("recentProjects"));
        auto *tools = home->findChild<QListWidget *>(QStringLiteral("recentTools"));
        auto *projectAction = home->findChild<QPushButton *>(QStringLiteral("openProjectsModule"));
        auto *toolAction = home->findChild<QPushButton *>(QStringLiteral("openToolsModule"));
        QVERIFY(projects && tools && projectAction && toolAction);
        QVERIFY(projectAction->isVisible() && toolAction->isVisible());
        QSignalSpy modules(home.get(), &HomePage::moduleRequested);
        projectAction->click();
        toolAction->click();
        QCOMPARE(modules.size(), 2);
        QCOMPARE(modules.at(0).first().toInt(), static_cast<int>(WorkspacePage::Projects));
        QCOMPARE(modules.at(1).first().toInt(), static_cast<int>(WorkspacePage::Tools));
        for (auto *label : home->findChildren<QLabel *>()) QVERIFY(label->text() != QStringLiteral("最近使用"));

        const int id = addProject(QStringLiteral("一个非常非常非常非常非常长的项目名称"));
        QVERIFY(database_->workspaceRepository().recordOpen({RecentKind::Project, QString::number(id)}));
        home->reload();
        QCOMPARE(projects->count(), 1);
        QVERIFY(!projectAction->isVisible());
        QVERIFY(toolAction->isVisible());
        QCOMPARE(projects->item(0)->toolTip(), QStringLiteral("一个非常非常非常非常非常长的项目名称"));

        const int toolId = addTool(QStringLiteral("retry-tool"), QStringLiteral("可重试工具"));
        ToolIdentity identity;
        for (const auto &tool : database_->automationTools()) {
            if (tool.id == toolId) identity = ToolIdentity::fromTool(tool);
        }
        QVERIFY(database_->workspaceRepository().recordOpen({RecentKind::Tool, identity.canonicalKey()}));
        home->reload();
        QCOMPARE(tools->count(), 1);
        QVERIFY(!toolAction->isVisible());

        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE automation_tools RENAME TO tools_unavailable")}));
        home->reload();
        QCOMPARE(projects->count(), 1);
        QVERIFY(home->findChild<QPushButton *>(QStringLiteral("retryRecentTools"))->isVisible());
        QVERIFY(!home->findChild<QPushButton *>(QStringLiteral("retryRecentProjects"))->isVisible());
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("ALTER TABLE tools_unavailable RENAME TO automation_tools")}));
        home->findChild<QPushButton *>(QStringLiteral("retryRecentTools"))->click();
        QCOMPARE(tools->count(), 1);
        QVERIFY(!toolAction->isVisible());
    }

    void editorKeyboardIconDraftEscapeAndSaveFailure()
    {
        QVERIFY(database_->workspaceRepository().savePersonalNote({QStringLiteral("原文"), NoteIcon::Plan}));
        std::unique_ptr<HomePage> home(showHomePage());
        auto *editor = home->noteEditor();
        auto *text = editor->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        auto *icon = editor->findChild<QToolButton *>(QStringLiteral("personalNoteIcon"));
        QVERIFY(text && icon && text->isReadOnly());
        QTest::mouseDClick(text->viewport(), Qt::LeftButton);
        QVERIFY(editor->isEditing() && !text->isReadOnly());
        text->setPlainText(QStringLiteral("草稿\n第二行"));
        icon->click();
        QCOMPARE(editor->draftNote().text, QStringLiteral("草稿\n第二行"));
        QVERIFY(editor->draftNote().icon == NoteIcon::Idea);
        QTest::keyClick(text, Qt::Key_Escape);
        QVERIFY(!editor->isEditing());
        QCOMPARE(editor->savedNote().text, QStringLiteral("原文"));
        QVERIFY(editor->savedNote().icon == NoteIcon::Plan);
        QCOMPARE(text->toPlainText(), QStringLiteral("原文"));

        text->setFocus();
        QTest::keyClick(text, Qt::Key_F2);
        QVERIFY(editor->isEditing());
        QTest::keyClick(text, Qt::Key_Escape);
        QTest::keyClick(text, Qt::Key_Return);
        QVERIFY(editor->isEditing());
        text->setPlainText(QStringLiteral("Ctrl 保存"));
        icon->click();
        QTest::keyClick(text, Qt::Key_S, Qt::ControlModifier);
        QVERIFY(editor->isEditing());
        QCOMPARE(database_->workspaceRepository().personalNote().text, QStringLiteral("Ctrl 保存"));
        QVERIFY(database_->workspaceRepository().personalNote().icon == NoteIcon::Idea);
        text->setPlainText(QStringLiteral("Ctrl 保存之后的未保存草稿"));
        icon->click(); // Also move the icon away from the new saved baseline.
        // Ctrl+S intentionally creates a new saved undo baseline. Esc discards
        // only changes after that save, not the saved text/icon themselves.
        QTest::keyClick(text, Qt::Key_Escape);
        QCOMPARE(text->toPlainText(), QStringLiteral("Ctrl 保存"));
        QVERIFY(editor->savedNote().icon == NoteIcon::Idea);

        icon->click();
        QVERIFY(database_->workspaceRepository().personalNote().icon == NoteIcon::Plan);
        editor->beginEdit();
        text->setPlainText(QStringLiteral("保留这份失败草稿"));
        icon->click();
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_editor_save BEFORE UPDATE ON app_settings "
            "WHEN OLD.key='workspace.personal_note.v1' BEGIN SELECT RAISE(ABORT,'editor save failed'); END")}));
        QString error;
        QVERIFY(!editor->commitIfEditing(&error));
        QVERIFY(editor->isEditing() && text->hasFocus());
        QCOMPARE(text->toPlainText(), QStringLiteral("保留这份失败草稿"));
        QVERIFY(editor->draftNote().icon == NoteIcon::Idea);
        QVERIFY(editor->errorText().contains(QStringLiteral("保存失败")));
        QTest::keyClick(text, Qt::Key_Escape);
        QCOMPARE(editor->savedNote().text, QStringLiteral("Ctrl 保存"));
        QVERIFY(editor->savedNote().icon == NoteIcon::Plan);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_editor_save")}));

        icon->click();
        QVERIFY(database_->workspaceRepository().personalNote().icon == NoteIcon::Idea);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_readonly_icon BEFORE UPDATE ON app_settings "
            "WHEN OLD.key='workspace.personal_note.v1' BEGIN SELECT RAISE(ABORT,'readonly icon failed'); END")}));
        icon->click();
        QVERIFY(editor->savedNote().icon == NoteIcon::Idea);
        QCOMPARE(icon->property("noteIcon").toString(), QStringLiteral("idea"));
        QVERIFY(editor->errorText().contains(QStringLiteral("已恢复原图标")));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_readonly_icon")}));
    }

    void emptyNotePlaceholderDuringComposition()
    {
        std::unique_ptr<HomePage> home(showHomePage());
        auto *editor = home->noteEditor();
        auto *text = editor->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        QVERIFY(text);
        const QString readHint = text->placeholderText();
        QVERIFY(readHint.contains(QStringLiteral("双击")));
        editor->beginEdit();
        const QString hint = text->placeholderText();
        QVERIFY(!hint.isEmpty() && !hint.contains(QStringLiteral("双击")));
        sendInputMethod(text, QStringLiteral("ni"), {});
        TestSupport::capture(*editor, "home-preedit");
        QVERIFY(editor->inputMethodActive() && text->placeholderText().isEmpty());
        sendInputMethod(text, {}, {}); // IME cancelled the candidate, editor stays open.
        QCOMPARE(text->placeholderText(), hint);
        QVERIFY(text->toPlainText().isEmpty() && editor->isEditing());
        sendInputMethod(text, QStringLiteral("ni"), {});
        sendInputMethod(text, {}, QStringLiteral("你"));
        QCOMPARE(text->toPlainText(), QStringLiteral("你"));
        QVERIFY(editor->isEditing() && !editor->inputMethodActive());
        text->clear();
        QCOMPARE(text->placeholderText(), hint);
        sendInputMethod(text, QStringLiteral("hao"), {});
        editor->cancelEdit();
        QVERIFY(!editor->inputMethodActive() && text->isReadOnly());
        QCOMPARE(text->placeholderText(), readHint);
    }

    void inputMethodAndRealOutsidePress()
    {
        QVERIFY(database_->workspaceRepository().savePersonalNote({QStringLiteral("原文"), NoteIcon::Plan}));
        std::unique_ptr<HomePage> home(showHomePage());
        auto *editor = home->noteEditor();
        auto *text = editor->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        editor->beginEdit();
        sendInputMethod(text, QStringLiteral("ni"), QString());
        QTest::keyClick(text, Qt::Key_Escape);
        QVERIFY(editor->isEditing()); // Composition Esc is left to the IME.
        QCOMPARE(database_->workspaceRepository().personalNote().text, QStringLiteral("原文"));
        sendInputMethod(text, QStringLiteral("ni"), QString());
        mousePress(home.get());
        QVERIFY(editor->isEditing());
        QCOMPARE(database_->workspaceRepository().personalNote().text, QStringLiteral("原文"));

        sendInputMethod(text, QString(), QStringLiteral("你"));
        // No processEvents and no zero-delay wait: the first outside press must
        // save immediately instead of being mistaken for an IME candidate click.
        mousePress(home.get());
        QVERIFY(!editor->isEditing());
        QCOMPARE(database_->workspaceRepository().personalNote().text, QStringLiteral("原文你"));
    }

    void oneClickCommitsThenNavigatesAndFailureStaysHome()
    {
        const int first = addProject(QStringLiteral("第一个项目"));
        const int second = addProject(QStringLiteral("第二个项目"));
        auto workspace = database_->workspaceRepository();
        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(first)}));
        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(second)}));
        QVERIFY(workspace.savePersonalNote({QStringLiteral("原文"), NoteIcon::Plan}));
        QVERIFY(database_->setSetting(QStringLiteral("global_shortcut_enabled"), QStringLiteral("false")));
        QVERIFY(database_->setSetting(QStringLiteral("clipboard.monitor"), QStringLiteral("false")));
        QVERIFY(database_->setSetting(QStringLiteral("close_to_tray"), QStringLiteral("false")));

        MainWindow window;
        window.show();
        QTest::qWait(30);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        auto *home = window.findChild<HomePage *>();
        auto *editor = home->noteEditor();
        auto *text = editor->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        auto *icon = editor->findChild<QToolButton *>(QStringLiteral("personalNoteIcon"));
        auto *recent = home->findChild<QListWidget *>(QStringLiteral("recentProjects"));
        QCOMPARE(recent->count(), 2);
        editor->beginEdit();
        text->setPlainText(QStringLiteral("一次点击保存"));
        icon->click();
        const auto navigation = window.findChildren<QPushButton *>(QStringLiteral("navButton"));
        sendInputMethod(text, QStringLiteral("n"), QString());
        QTest::mouseClick(navigation.at(workspacePageIndex(WorkspacePage::Projects)), Qt::LeftButton);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QVERIFY(editor->isEditing());
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, Qt::NoModifier,
                          recent->visualItemRect(recent->item(0)).center());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QCOMPARE(workspace.personalNote().text, QStringLiteral("原文"));
        sendInputMethod(text, QString(), QStringLiteral("你"));
        const QString committedDraft = text->toPlainText();
        QVERIFY(committedDraft.contains(QStringLiteral("你")));
        // Do not pump the zero-delay queue: one click commits and navigates.
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, Qt::NoModifier,
                          recent->visualItemRect(recent->item(0)).center());
        QTRY_COMPARE(window.currentPage(), WorkspacePage::Projects);
        auto *projects = window.findChild<ProjectsPage *>();
        QVERIFY(projects && projects->currentProjectId() == second);
        QCOMPARE(workspace.personalNote().text, committedDraft);
        QVERIFY(workspace.personalNote().icon == NoteIcon::Idea);
        QVERIFY(!editor->isEditing());

        QVERIFY(window.showHome());
        editor->beginEdit();
        text->setPlainText(QStringLiteral("保存失败也不能丢"));
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_navigation_note BEFORE UPDATE ON app_settings "
            "WHEN OLD.key='workspace.personal_note.v1' BEGIN SELECT RAISE(ABORT,'navigation save failed'); END")}));
        const int targetRow = recent->item(0)->data(Qt::UserRole).toString().toInt() == second ? 1 : 0;
        const QString targetName = recent->item(targetRow)->text();
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, Qt::NoModifier,
                          recent->visualItemRect(recent->item(targetRow)).center());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QVERIFY(editor->isEditing());
        QCOMPARE(text->toPlainText(), QStringLiteral("保存失败也不能丢"));
        QCOMPARE(home->pendingNavigationTarget(), targetName);
        QVERIFY(home->findChild<QLabel *>(QStringLiteral("homeNavigationError"))->isVisible());
        QCOMPARE(workspace.personalNote().text, committedDraft);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_navigation_note")}));
        QTest::keyClick(text, Qt::Key_Escape);
    }

    void recentRecordFailureKeepsOverviewAndShowsNotice()
    {
        const int project = addProject(QStringLiteral("记录失败仍可用"));
        auto workspace = database_->workspaceRepository();
        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(project)}));
        QVERIFY(database_->setSetting(QStringLiteral("global_shortcut_enabled"), QStringLiteral("false")));
        QVERIFY(database_->setSetting(QStringLiteral("clipboard.monitor"), QStringLiteral("false")));
        MainWindow window;
        window.show();
        QTest::qWait(30);
        auto *recent = window.findChild<QListWidget *>(QStringLiteral("recentProjects"));
        QVERIFY(recent && recent->count() == 1);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral(
            "CREATE TRIGGER reject_visible_recent_write BEFORE INSERT ON workspace_recent_objects "
            "BEGIN SELECT RAISE(ABORT,'visible recent write failure'); END")}));
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, Qt::NoModifier,
                          recent->visualItemRect(recent->item(0)).center());
        QTRY_COMPARE(window.currentPage(), WorkspacePage::Projects);
        QVERIFY(window.findChild<ProjectsPage *>()->currentProjectId() == project);
        QTRY_VERIFY(window.statusBar()->isVisible());
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("对象概览已打开")));
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("最近访问保存失败")));
        QCOMPARE(workspace.recentObjects(RecentKind::Project).size(), 1);
        QVERIFY(sql(database_->databasePath(), {QStringLiteral("DROP TRIGGER reject_visible_recent_write")}));
    }

    void homeReadingSizes_data()
    {
        QTest::addColumn<QString>("layout");
        QTest::addColumn<int>("width");
        QTest::newRow("standard") << QStringLiteral("standard") << 1160;
        QTest::newRow("compact") << QStringLiteral("compact") << 740;
    }

    void homeReadingSizes()
    {
        QFETCH(QString, layout);
        QFETCH(int, width);
        const auto restore = qScopeGuard([previous = UiTheme::layoutId()] {
            UiTheme::apply(*qApp, UiTheme::paletteId(), previous);
        });
        UiTheme::apply(*qApp, UiTheme::paletteId(), layout);
        auto workspace = database_->workspaceRepository();
        const int project = addProject(QStringLiteral("星盘验收项目"));
        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(project)}));
        QVERIFY(workspace.savePersonalNote({QStringLiteral("你好，明天先核对星盘的颜色。"), NoteIcon::Idea}));
        std::unique_ptr<HomePage> home(showHomePage());
        home->resize(width, 580);
        auto *icon = home->findChild<QToolButton *>(QStringLiteral("personalNoteIcon"));
        QVERIFY(icon);
        // Compact padding and text reflow are applied by queued layout requests.
        QTest::qWait(20);
        const int shortY = icon->mapTo(home.get(), QPoint()).y();
        home->resize(width, 800);
        QTRY_VERIFY(icon->mapTo(home.get(), QPoint()).y() >= shortY + 30);
        home->resize(width, 580);
        QTRY_COMPARE(icon->mapTo(home.get(), QPoint()).y(), shortY);
        for (const auto &name : {QStringLiteral("idea"), QStringLiteral("plan")}) {
            QCOMPARE(icon->property("noteIcon").toString(), name);
            TestSupport::capture(*home, "home-" + layout + "-" + name);
            // QSS padding can shrink the rendered glyph even when iconSize() is correct.
            const QIcon glyph = icon->icon();
            const QImage painted = icon->grab().toImage();
            icon->setIcon(QIcon());
            const QImage blank = icon->grab().toImage();
            icon->setIcon(glyph);
            QCOMPARE(painted.size(), blank.size());
            QRect bounds;
            for (int y = 0; y < painted.height(); ++y)
                for (int x = 0; x < painted.width(); ++x)
                    if (painted.pixel(x, y) != blank.pixel(x, y))
                        bounds |= QRect(x, y, 1, 1);
            const qreal height = bounds.height() / painted.devicePixelRatio();
            qInfo() << layout << name << "glyph height (logical px)" << height;
            QVERIFY(height >= (width < 1100 ? 26 : 30));
            icon->click();
        }
        const auto titles = home->findChildren<QLabel *>(QStringLiteral("cardTitle"));
        QCOMPARE(titles.size(), 2);
        const bool compact = layout == QStringLiteral("compact");
        for (auto *title : titles) {
            QCOMPARE(title->font().pixelSize(), compact ? 18 : 20);
            QVERIFY(title->contentsRect().width() >= title->fontMetrics().horizontalAdvance(title->text()));
        }
        for (auto *list : home->findChildren<QListWidget *>()) {
            QCOMPARE(list->font().pixelSize(), compact ? 16 : 17);
            if (list->count()) QVERIFY(list->sizeHintForRow(0) >= (compact ? 40 : 46));
        }
        auto *state = home->findChild<QLabel *>(QStringLiteral("recentToolsState"));
        auto *action = home->findChild<QPushButton *>(QStringLiteral("openToolsModule"));
        QVERIFY(state && action && !action->icon().isNull());
        QCOMPARE(state->font().pixelSize(), compact ? 14 : 15);
        QCOMPARE(action->font().pixelSize(), state->font().pixelSize());

        const QString longTitle = QStringLiteral("中文项目与工具的长名称在窄窗口中仍可通过悬停查看完整内容").repeated(2);
        QVERIFY(workspace.recordOpen({RecentKind::Project, QString::number(addProject(longTitle))}));
        const QString note = QStringLiteral("明天先确认星盘的颜色，再检查最近项目和最近工具的显示效果。").repeated(2);
        QVERIFY(workspace.savePersonalNote({note, NoteIcon::Idea}));
        home->reload();
        TestSupport::capture(*home, "home-" + layout + "-long");
        auto *list = home->findChild<QListWidget *>(QStringLiteral("recentProjects"));
        auto *text = home->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        QVERIFY(list && list->count() == 2 && text);
        QCOMPARE(list->item(0)->toolTip(), longTitle);
        QVERIFY(!list->wordWrap() && list->textElideMode() == Qt::ElideRight);
        QCOMPARE(text->toPlainText(), note);
        QVERIFY(text->document()->firstBlock().layout()->lineCount() > 1);
    }

    void typographyResourcesAndVisibleSwitchTiming()
    {
        std::unique_ptr<HomePage> home(showHomePage());
        auto *text = home->noteEditor()->findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));

        QCOMPARE(text->wordWrapMode(), QTextOption::WrapAtWordBoundaryOrAnywhere);
        for (const auto &name : {QStringLiteral("home"), QStringLiteral("calendar-check"), QStringLiteral("idea")})
            QVERIFY(!UiTheme::icon(name).isNull());
        home.reset();

        QVERIFY(database_->setSetting(QStringLiteral("global_shortcut_enabled"), QStringLiteral("false")));
        QVERIFY(database_->setSetting(QStringLiteral("clipboard.monitor"), QStringLiteral("false")));
        MainWindow window;
        window.show();
        QTest::qWait(30);
        auto *windowText = window.findChild<QPlainTextEdit *>(QStringLiteral("personalNoteText"));
        QVERIFY(windowText);
        window.resize(980, 640);
        QCoreApplication::processEvents();
        QCOMPARE(windowText->font().pixelSize(), 19);
        window.resize(1180, 760);
        QCoreApplication::processEvents();
        QCOMPARE(windowText->font().pixelSize(), 22);
        const auto navigation = window.findChildren<QPushButton *>(QStringLiteral("navButton"));
        QVERIFY(navigation.size() == 5);
        QElapsedTimer timer;
        timer.start();
        navigation.at(workspacePageIndex(WorkspacePage::Projects))->click();
        QCoreApplication::processEvents();
        QVERIFY(window.findChild<ProjectsPage *>()->isVisible());
        const qint64 toProjects = timer.elapsed();
        timer.restart();
        navigation.at(workspacePageIndex(WorkspacePage::Home))->click();
        QCoreApplication::processEvents();
        QVERIFY(window.findChild<HomePage *>()->isVisible());
        const qint64 toHome = timer.elapsed();
        qInfo() << "Visible workspace switch (offscreen, ms): Home->Projects" << toProjects
                << "Projects->Home" << toHome;
        QVERIFY2(toProjects <= 300 && toHome <= 300,
                 qPrintable(QStringLiteral("Visible switch exceeded 300 ms: %1 / %2").arg(toProjects).arg(toHome)));
    }
};

int main(int argc, char **argv)
{
    if (FileAccess::isHelper(argc, argv)) {
        QCoreApplication helper(argc, argv);
        return FileAccess::runHelper(helper.arguments(), false);
    }
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    HomePageTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_home_page.moc"
