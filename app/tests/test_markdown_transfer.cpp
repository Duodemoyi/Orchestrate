#include "data/appdatabase.h"
#include "data/markdowntransfer.h"
#include "pages/collaborationrecorddialog.h"
#include "pages/recordbodypages.h"
#include "test_support.h"
#include "widgets/headingtextedit.h"

#include <QFileDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

using MarkdownTransfer::Job;

namespace {
QString readText(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

void sampleImage(const QString &path)
{
    QImage img(24, 16, QImage::Format_RGB32);
    img.fill(Qt::blue);
    QVERIFY(img.save(path, "PNG"));
}
}

class MarkdownTransferTest final : public QObject {
    Q_OBJECT
    AppDatabase db;
    int project = 0;
private slots:
    void initTestCase()
    {
        QVERIFY(QDir(qApp->applicationDirPath()).dirName() == "markdown-transfer-test");
        QStandardPaths::setTestModeEnabled(true);
        if (qApp->platformName() == "offscreen") TestSupport::loadSystemFont("msyh.ttc");
        QString error;
        QVERIFY2(db.open(&error), qPrintable(error));
        QVERIFY(db.addProject("Markdown", {}, &project));
    }

    void cleanupTestCase() { if (project) QVERIFY(db.deleteProject(project)); }

    void pageMenuWorksOnOneDraftOnly()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto source = temp.filePath("source.md");
        const auto destination = temp.filePath("out.md");
        writeFile(source, QByteArray("\xef\xbb\xbf# Imported\r\n![figure](a%20b.png)\r\n$E=mc^2$"));
        sampleImage(temp.filePath("a b.png"));

        AppDatabase::WorkRecord file;
        file.title = "draft";
        file.pages = {{"blank", {}}, {"other", "do not export"}};
        CollaborationRecordDialog dialog(&db, file);
        dialog.show();
        auto *pages = dialog.findChild<RecordBodyPages *>();
        auto *menu = dialog.findChild<QToolButton *>("recordPageMenu")->menu();
        auto *transfer = menu->findChild<QAction *>("pageMarkdownTransfer");
        QVERIFY(transfer);
        auto checkMenu = [&](const QString &expected) {
            menu->aboutToShow();
            int entries = 0;
            for (auto *action : menu->actions()) if (action->text().contains("Markdown")) ++entries;
            QCOMPARE(entries, 1);
            QVERIFY(transfer->text().startsWith(expected));
        };
        auto choose = [&](const QString &path) {
            QTimer driver;
            QElapsedTimer elapsed;
            elapsed.start();
            bool selected = false;
            QString warning;
            connect(&driver, &QTimer::timeout, &dialog, [&] {
                auto *modal = QApplication::activeModalWidget();
                if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                    warning = box->text();
                    box->reject();
                } else if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                    if (elapsed.elapsed() > 4000 || path.isEmpty()) { picker->reject(); return; }
                    if (selected) return;
                    selected = true;
                    picker->setDirectory(temp.path());
                    auto *name = picker->findChild<QLineEdit *>("fileNameEdit");
                    if (!name) { picker->reject(); return; }
                    name->setText(QFileInfo(path).fileName());
                    QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
                }
            });
            driver.start(15);
            transfer->trigger();
            QVERIFY2(warning.isEmpty(), qPrintable(warning));
            QCOMPARE(selected, !path.isEmpty());
        };
        checkMenu(QStringLiteral("导入"));
        choose({});
        QVERIFY(!dialog.dirty());
        choose(source);
        QVERIFY(dialog.dirty());
        auto *editor = pages->currentEditor();
        auto *edit = editor->findChild<QPlainTextEdit *>("headingSource");
        const auto imported = editor->toPlainText();
        QVERIFY(imported.startsWith("# Imported\n![figure](record-image:"));
        QVERIFY(editor->imageStore()->hasPending());
        QCOMPARE(pages->pages().first().name, "blank");
        QCOMPARE(pages->pages().last(), file.pages.last());
        edit->undo();
        QVERIFY(!dialog.dirty());
        edit->redo();
        checkMenu(QStringLiteral("导出"));
        choose(destination);
        const auto exported = readText(destination);
        QVERIFY(exported.startsWith("# Imported\n![figure](./assets/"));
        QVERIFY(exported.endsWith("$E=mc^2$"));
        QVERIFY(!exported.contains("do not export"));
        QCOMPARE(editor->toPlainText(), imported);
        QVERIFY(dialog.dirty() && !dialog.hasSaved());
        dialog.resetDraft();
        QVERIFY(!pages->currentEditor()->imageStore()->hasPending());
    }

    void stylesBoundariesAndBatchOrder()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVERIFY(QDir(temp.path()).mkdir("doc"));
        const QDir dir(temp.filePath("doc"));
        sampleImage(temp.filePath("outside.png"));
        sampleImage(dir.filePath("image.png"));
        const auto code = QStringLiteral("\n~~~md\n![sample](image.png)\n~~~\n");
        const auto text = QStringLiteral("{color:red}重点{/color}\n<img alt=\"a\" src=\"image.png\" width=\"420\" align=\"right\">"
            "\n![outside](../outside.png)\n![web](https://example.org/test.png)") + code;
        writeFile(dir.filePath("source.md"), text.toUtf8());
        Job import;
        QCOMPARE(import.importPage(dir.filePath("source.md")), QString());
        QCOMPARE(import.missing, 1);
        QVERIFY(import.markdown.endsWith(code));
        QVERIFY(import.markdown.contains("![outside](../outside.png)"));
        QVERIFY(import.markdown.contains("![web](https://example.org/test.png)"));
        QVERIFY(import.markdown.contains("{width=420 align=right}"));
        QVERIFY(dir.mkdir("assets"));
        Job styled;
        QCOMPARE(styled.exportPage(dir.filePath("style.md"), import.markdown, {}, import.images, true), QString());
        const auto html = readText(styled.output);
        QVERIFY(html.contains("<span style=\"color:#C62828\">"));
        QVERIFY(html.contains("<img src=\"./assets-2/"));
        QVERIFY(html.contains("width=\"420\" align=\"right\""));
        QVERIFY(QDir(dir.filePath("assets")).isEmpty());

        RecordImageStore store(QFileInfo(db.databasePath()).dir().filePath("record-images"));
        store.include(import.images);
        QVERIFY(store.commitReferenced(RecordImageStore::extractIds(import.markdown)));
        AppDatabase::WorkRecord one;
        one.title = "{color:red}CON.txt{/color}";
        one.pages = {{"same?", import.markdown}, {"same?", {}}, {"last", "end"}};
        AppDatabase::WorkRecord two;
        two.title = "CON.txt";
        two.pages = {{"intro", "second"}};
        int folder = 0;
        QVERIFY(db.addRecordFolder(project, "doc", &folder));
        one.projectId = two.projectId = project;
        one.folderId = two.folderId = folder;
        two.kind = AppDatabase::FileKind::Note;
        QVERIFY(db.saveWorkRecord(&one));
        QVERIFY(db.saveWorkRecord(&two));
        QVERIFY(db.addWorkRecord(project, "outside", "not in folder"));
        Job batch;
        QCOMPARE(batch.exportFolder(temp.path(), "doc", db.databasePath(), project, folder), QString());
        QCOMPARE(batch.files, 2);
        QCOMPARE(batch.pages, 4);
        QCOMPARE(batch.output, temp.filePath("doc-2"));
        const QDir result(batch.output);
        const auto first = readText(result.filePath("_CON.txt/01-same_.md"));
        QVERIFY(first.startsWith(QStringLiteral("重点\n![a](./assets/")));
        QVERIFY(first.endsWith(code));
        QCOMPARE(QFileInfo(result.filePath("_CON.txt/02-same_.md")).size(), 0);
        QVERIFY(result.exists("_CON.txt/02-same_.md"));
        QCOMPARE(readText(result.filePath("_CON.txt-2/01-intro.md")), "second");
    }

    void rejectedInputLeavesNoFiles()
    {
        QTemporaryDir temp;
        const auto path = temp.filePath("bad.md");
        writeFile(path, QByteArray("bad\xff"));
        Job invalid;
        QVERIFY(!invalid.importPage(path).isEmpty());
        Job cancelled;
        cancelled.cancel();
        QVERIFY(!cancelled.exportPage(path, "replace", {}, {}, false).isEmpty());
        QCOMPARE(QFileInfo(path).size(), 4);
        int folder = 0;
        QVERIFY(db.addRecordFolder(project, "large", &folder));
        QVERIFY(db.addWorkRecord(project, "ok", "first page", folder));
        QVERIFY(db.addWorkRecord(project, "limit", QString(8 * 1024 * 1024 + 1, 'x'), folder));
        Job oversized;
        QVERIFY(!oversized.exportFolder(temp.path(), "target", db.databasePath(), project, folder).isEmpty());
        QCOMPARE(oversized.pages, 2);
        QCOMPARE(QDir(temp.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden), QStringList{"bad.md"});
    }
};

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    MarkdownTransferTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_markdown_transfer.moc"
