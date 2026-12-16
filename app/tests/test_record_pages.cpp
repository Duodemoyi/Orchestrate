#include "pages/collaborationrecorddialog.h"
#include "pages/recordbodypages.h"
#include "test_support.h"
#include "ui/contentworkspace.h"
#include "ui/theme.h"
#include "widgets/headingtextedit.h"
#include "widgets/styledtitleedit.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTest>
#include <QTimer>
#include <QToolButton>

class RecordPagesTest final : public QObject {
    Q_OBJECT
    AppDatabase db_;
    int project_ = 0;

    static void namePrompt(const QString &name, bool accept = true)
    {
        QTimer::singleShot(0, [name, accept] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto *field = dialog->findChild<QLineEdit *>("recordPageNameInput");
            QVERIFY(field);
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            auto *ok = buttons->button(QDialogButtonBox::Ok);
            field->setText("   ");
            QVERIFY(!ok->isEnabled());
            field->setText(name);
            QVERIFY(ok->isEnabled());
            buttons->button(accept ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
        });
    }

    static void answer(QMessageBox::StandardButton choice)
    {
        QTimer::singleShot(0, [choice] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(box);
            QCOMPARE(box->defaultButton(), box->button(QMessageBox::Cancel));
            box->button(choice)->click();
        });
    }

private slots:
    void initTestCase()
    {
        QVERIFY(QDir(qApp->applicationDirPath()).dirName() == "record-pages-test");
        QStandardPaths::setTestModeEnabled(true);
        qApp->setStyle("Fusion");
        if (qApp->platformName() == "offscreen") {
            TestSupport::loadSystemFont("msyh.ttc");
            TestSupport::loadSystemFont("msyhbd.ttc");
        }
        UiTheme::install(*qApp);
        QString error;
        QVERIFY2(db_.open(&error), qPrintable(error));
        QVERIFY(db_.addProject(QStringLiteral("分页交互测试"), {}, &project_));
    }

    void namedPagesAndUndo()
    {
        AppDatabase::WorkRecord draft;
        draft.projectId = project_;
        ContentWorkspace workspace(new QWidget);
        workspace.resize(900, 510);
        auto *dialog = new CollaborationRecordDialog(&db_, draft);
        workspace.present("record", dialog);
        workspace.show();
        workspace.activateWindow();
        QTRY_VERIFY(workspace.isActiveWindow());
        auto *pages = dialog->findChild<RecordBodyPages *>();
        auto *title = dialog->findChild<StyledTitleEdit *>("workRecordTitle");
        auto *first = dialog->findChild<QLineEdit *>("recordFirstPageName");
        auto *next = dialog->findChild<QToolButton *>("recordNextPage");
        auto *prev = dialog->findChild<QToolButton *>("recordPreviousPage");
        auto *name = dialog->findChild<QToolButton *>("recordPageName");
        auto *more = dialog->findChild<QToolButton *>("recordPageMenu");
        auto *status = dialog->findChild<QToolButton *>("recordSaveStatus");
        auto *close = dialog->findChild<QPushButton *>("contentClose");
        QVERIFY(title && pages && first && next && prev && name && more && status && close);
        QVERIFY(!workspace.findChild<QPushButton *>("contentBack"));
        QVERIFY(!workspace.findChild<QPushButton *>("contentDetach"));
        QVERIFY(!dialog->findChild<QWidget *>("recordSectionTabs"));
        QVERIFY(!dialog->findChild<QPushButton *>("insertRecordImageButton"));
        QVERIFY(first->isVisible() && !next->isVisible() && !pages->currentEditor());
        QVERIFY(status->isHidden());
        first->setFocus();
        TestSupport::capture(workspace, "empty");

        title->setText(QStringLiteral("1、C++ 底层与并发"));
        first->setText("  ");
        dialog->findChild<QPushButton *>("recordCreateFirst")->click();
        QVERIFY(pages->pages().isEmpty());
        first->setText(QStringLiteral("  栈与堆  "));
        QTest::keyClick(first, Qt::Key_Return);
        QCOMPARE(pages->pages().size(), 1);
        QCOMPARE(pages->pages().first().name, QStringLiteral("栈与堆"));
        QVERIFY(!prev->isEnabled() && next->isEnabled());
        auto *one = pages->currentEditor();
        auto *source = one->findChild<QPlainTextEdit *>("headingSource");
        source->insertPlainText(QStringLiteral("# 修改首行\n不应修改页名"));
        QCOMPARE(pages->pages().first().name, QStringLiteral("栈与堆"));
        QCOMPARE(status->text(), QStringLiteral("●"));
        namePrompt("cancel", false);
        next->click();
        QCOMPARE(pages->pages().size(), 1);
        namePrompt(QStringLiteral("内存对齐"));
        next->click();
        QCOMPARE(pages->pages().size(), 2);
        auto *two = pages->currentEditor();
        QVERIFY(two && two != one);
        two->setPlainText("second");
        prev->click();
        QCOMPARE(pages->currentEditor(), one);
        QVERIFY(source->document()->isUndoAvailable());
        source->undo();
        QVERIFY(one->toPlainText().isEmpty());
        source->redo();
        QVERIFY(one->toPlainText().startsWith("# "));
        namePrompt(QStringLiteral("栈和堆"));
        name->click();
        QCOMPARE(pages->pages().first().name, QStringLiteral("栈和堆"));
        auto entries = more->menu()->actions();
        QCOMPARE(entries.last()->text(), QStringLiteral("新建页"));
        namePrompt(QStringLiteral("多线程"));
        entries.last()->trigger();
        QCOMPARE(pages->pages().size(), 3);
        status->click();
        QVERIFY(dialog->hasSaved());
        QCOMPARE(status->text(), QStringLiteral("✓"));
        TestSupport::capture(workspace, "saved");
        QTRY_VERIFY_WITH_TIMEOUT(status->isHidden(), 2200);
        const auto stored = db_.workRecords(project_).first();
        QCOMPARE(stored.pages, pages->pages());
        QCOMPARE(stored.pages.at(1).content, QString("second"));
        QVERIFY(stored.pages.last().content.isEmpty());
        prev->click();
        QCOMPARE(pages->currentEditor(), two);
        answer(QMessageBox::Cancel);
        entries.at(1)->trigger();
        QCOMPARE(pages->currentEditor(), two);
        answer(QMessageBox::Yes);
        entries.at(1)->trigger();
        QCOMPARE(pages->pages().size(), 2);
        pages->currentEditor()->setPlainText("edited after removal");
        QCOMPARE(pages->pages().last().content, QString("edited after removal"));
        QCOMPARE(pages->pages().first(), stored.pages.first());
        answer(QMessageBox::Cancel);
        close->click();
        QVERIFY(dialog->isVisible());
        answer(QMessageBox::Discard);
        QVERIFY(workspace.confirmLeaveCurrent());
        QCOMPARE(pages->pages(), stored.pages);
        QVERIFY(!dialog->dirty());
        for (int i = 0; i < 3; ++i) {
            answer(QMessageBox::Yes);
            entries.at(1)->trigger();
        }
        QVERIFY(first->isVisible() && !pages->currentEditor() && !next->isVisible());
        answer(QMessageBox::Save);
        close->click();
        QVERIFY(workspace.currentKey().isEmpty());
        const auto reopened = db_.workRecords(project_).first();
        QCOMPARE(reopened.id, stored.id);
        QCOMPARE(reopened.title, stored.title);
        QVERIFY(reopened.pages.isEmpty());
        QVERIFY(db_.deleteWorkRecord(stored.id));
    }

    void compactLayoutAndKeyboard()
    {
        AppDatabase::WorkRecord draft;
        draft.projectId = project_;
        draft.title = QStringLiteral("1、C++ 底层与并发");
        draft.pages = {{QStringLiteral("栈与堆"), QStringLiteral(
            "# 一、栈和堆和结构体对齐\n\n| 维度 | 栈（Stack） | 堆（Heap） |\n"
            "| --- | --- | --- |\n| 分配方式 | 移动栈顶指针 | 分配器寻找空块 |\n"
            "| 生命周期 | 离开作用域自动销毁 | 手动申请与释放 |\n"
            "| 空间上限 | 较小 | 受可用内存限制 |\n\n## 二、结构体对齐")},
            {QStringLiteral("内存对齐"), "second"}, {QStringLiteral("原子操作"), "third"},
            {QStringLiteral("多线程"), "fourth"}, {QString(60, u'页'), "fifth"}};
        QVERIFY(db_.saveWorkRecord(&draft));
        CollaborationRecordDialog dialog(&db_, draft);
        auto *pages = dialog.findChild<RecordBodyPages *>();
        auto *status = dialog.findChild<QToolButton *>("recordSaveStatus");
        dialog.resize(960, 550);
        dialog.show();
        dialog.activateWindow();
        QTRY_VERIFY(dialog.isActiveWindow());
        pages->currentEditor()->setFocus();
        QTest::qWait(40);
        TestSupport::capture(dialog, "record");
        QCOMPARE(dialog.findChildren<HeadingTextEdit *>().size(), 1);
        for (int i = 1; i < 5; ++i) {
            QTest::keyClick(pages->currentEditor(), Qt::Key_PageDown, Qt::ControlModifier);
            QCOMPARE(pages->currentEditor()->toPlainText(), draft.pages.at(i).content);
        }
        QVERIFY(!dialog.dirty());
        auto *title = dialog.findChild<StyledTitleEdit *>("workRecordTitle");
        title->setText(QString(150, u'长'));
        dialog.resize(560, 400);
        QCoreApplication::processEvents();
        auto *close = dialog.findChild<QPushButton *>("contentClose");
        auto *name = dialog.findChild<QToolButton *>("recordPageName");
        QVERIFY(name->toolTip().contains(draft.pages.last().name));
        QVERIFY(close->mapTo(&dialog, close->rect().topRight()).x() < dialog.width());
        QVERIFY(title->mapTo(&dialog, title->rect().topRight()).x() < name->mapTo(&dialog, QPoint()).x());
        TestSupport::capture(dialog, "narrow");
        QTest::keyClick(pages->currentEditor(), Qt::Key_PageUp, Qt::ControlModifier);
        QCOMPARE(pages->currentEditor()->toPlainText(), QString("fourth"));
        QTest::keyClick(pages->currentEditor(), Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(status->text(), QStringLiteral("✓"));
        pages->currentEditor()->setPlainText("after save");
        QTest::qWait(1350);
        QVERIFY(status->isVisible());
        QCOMPARE(status->text(), QStringLiteral("●"));
        QVERIFY(db_.deleteWorkRecord(draft.id));
    }

    void failedPageWriteRollsBackWholeRecord()
    {
        AppDatabase::WorkRecord record;
        record.projectId = project_;
        record.title = "original";
        record.pages = {{"First", "keep\r\nline"}, {"Second", "old"}};
        QVERIFY(db_.saveWorkRecord(&record));
        CollaborationRecordDialog dialog(&db_, record);
        dialog.show();
        auto *pages = dialog.findChild<RecordBodyPages *>();
        dialog.findChild<StyledTitleEdit *>("workRecordTitle")->setText("new title");
        dialog.findChild<QToolButton *>("recordNextPage")->click();
        pages->currentEditor()->setPlainText("new version");
        {
            auto connection = QSqlDatabase::addDatabase("QSQLITE", "page-failure");
            connection.setDatabaseName(db_.databasePath());
            QVERIFY(connection.open());
            QSqlQuery sql(connection);
            QVERIFY(sql.exec("CREATE TRIGGER reject_page BEFORE INSERT ON project_record_pages "
                             "WHEN NEW.position=1 BEGIN SELECT RAISE(ABORT,'page write failed'); END"));
            answer(QMessageBox::Save);
            QVERIFY(!dialog.confirmLeave());
            QVERIFY(dialog.isVisible() && dialog.dirty());
            QVERIFY(dialog.findChild<QToolButton *>("recordSaveStatus")->toolTip().contains("page write failed"));
            const auto stored = db_.workRecords(project_).first();
            QCOMPARE(stored.title, record.title);
            QCOMPARE(stored.updatedAt, record.updatedAt);
            QCOMPARE(stored.pages, record.pages);
            QCOMPARE(pages->currentEditor()->toPlainText(), QString("new version"));
            QVERIFY(sql.exec("DROP TRIGGER reject_page"));
        }
        QSqlDatabase::removeDatabase("page-failure");
        QVERIFY(dialog.saveDraft());
        const auto saved = db_.workRecords(project_).first();
        QCOMPARE(saved.pages.first().content, record.pages.first().content);
        QCOMPARE(saved.pages.last().content, QString("new version"));
        QCOMPARE(saved.title, QString("new title"));
        QVERIFY(db_.deleteWorkRecord(record.id));
    }

    void cleanupTestCase()
    {
        if (project_) QVERIFY(db_.deleteProject(project_));
    }
};

QTEST_MAIN(RecordPagesTest)
#include "test_record_pages.moc"
