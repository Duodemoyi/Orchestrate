#include <QToolButton>
#include "mainwindow.h"
#include "imagemaintenance.h"
#include "widgets/recordimagestore.h"
#include "data/workspacebackup.h"
#include "test_support.h"
#include "clipboard/clipboardcontent.h"
#include "clipboard/clipboardmonitor.h"
#include "clipboard/quickclipboard.h"
#include "ocr/screenocr.h"
#include "platform/clipboardpaste.h"
#include "platform/globalshortcut.h"
#include "pages/clipboardpage.h"
#include "ui/theme.h"
#include "widgets/textlayoutguard.h"
#include <QApplication>
#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QProcess>
#include <QLabel>
#include <QMessageBox>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QWheelEvent>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QTabBar>
#include <QTest>
#include <QTextCursor>
#include <QTextLayout>
#include <QTimer>
#include <QTreeWidgetItemIterator>
#include <QUuid>

static void saveEditor(QDialog *dialog) {
    auto *window = dialog->window();
    QWidget activationBridge;
    // After copy-and-hide, offscreen can retain the same native focus window
    // while QApplication has no active widget. Change focus through the normal
    // activation API so the real save shortcut receives its key event.
    if (QApplication::platformName()=="offscreen" && QApplication::activeWindow()!=window) {
        activationBridge.show();
        activationBridge.activateWindow();
        QCoreApplication::processEvents();
    }
    window->activateWindow(); QTest::qWait(20);
    auto *body=dialog->findChild<QPlainTextEdit *>("clipboardItemBody"); body->setFocus();
    QTest::keyClick(body,Qt::Key_S,Qt::ControlModifier);
}
class ClipboardTest : public QObject {
    Q_OBJECT
    std::unique_ptr<AppDatabase> db;
    QString error;
    bool sql(const QString &statement) {
        bool ok=false;
        {
            auto conn=QSqlDatabase::addDatabase("QSQLITE","clipboard-test-fixture"); conn.setDatabaseName(db->databasePath());
            if (conn.open()) { QSqlQuery q(conn); ok=q.exec(statement); if (!ok) error=q.lastError().text(); }
        }
        QSqlDatabase::removeDatabase("clipboard-test-fixture"); return ok;
    }
    AppDatabase::ClipboardItem item(const QString &text, int tab=1, int folder=0) {
        AppDatabase::ClipboardItem entry; entry.tabId=tab; entry.folderId=folder;
        ClipboardContent::plainText(text,&entry,&error); return entry;
    }
    QTreeWidgetItem *node(QTreeWidget *tree,int id,bool folder=false) {
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            if ((*it)->data(0,Qt::UserRole).toInt()==id && (*it)->data(0,Qt::UserRole+1).toBool()==folder
                && !(*it)->data(0,Qt::UserRole+4).toBool()) return *it;
        return nullptr;
    }
    void select(QTreeWidget *tree,int id,bool folder=false) {
        tree->clearSelection();
        if (auto *item=node(tree,id,folder)) {
            for (auto *parent=item->parent(); parent; parent=parent->parent()) parent->setExpanded(true);
            tree->setCurrentItem(item);
        }
        QCoreApplication::processEvents();
    }
    int entryCount(QTreeWidget *tree) {
        int count=0;
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            if (!(*it)->data(0,Qt::UserRole+1).toBool() && !(*it)->data(0,Qt::UserRole+4).toBool()) ++count;
        return count;
    }
private slots:
    void initTestCase() {
        QVERIFY(QFileInfo(qApp->applicationDirPath()).fileName()=="clipboard-test");
        QVERIFY(QApplication::platformName()=="offscreen");
        QDir().mkpath(qApp->applicationDirPath()+"/artifacts");
    }
    void init() {
        const QString data=qApp->applicationDirPath()+"/data";
        QVERIFY(!QFileInfo::exists(data) || QDir(data).removeRecursively());
        db=std::make_unique<AppDatabase>(); error.clear(); QVERIFY2(db->open(&error),qPrintable(error));
    }
    void cleanup() { db.reset(); QApplication::clipboard()->clear(); }

    void legacyImagesMigrateDeduplicateAndRecover()
    {
        QMimeData mime;
        QImage image(80, 80, QImage::Format_RGB32);
        image.fill(Qt::darkBlue);
        mime.setImageData(image);
        mime.setText("caption");
        AppDatabase::ClipboardItem entry;
        entry.tabId = 1;
        QVERIFY(ClipboardContent::read(&mime, &entry));
        const auto path = db->databasePath();
        QDir data = QFileInfo(path).dir();
        QDir images(data.filePath("clipboard-images"));
        QVERIFY(sql("DROP INDEX clipboard_image_refs"));
        QVERIFY(sql("ALTER TABLE clipboard_items DROP COLUMN image_hash"));
        QVERIFY(sql("ALTER TABLE clipboard_items DROP COLUMN image_bytes"));
        QVERIFY(sql("PRAGMA user_version=11"));
        QVERIFY(sql(QString("INSERT INTO clipboard_items(tab_id,text,kind,payload,fingerprint,position,created_at,updated_at) "
                            "VALUES(1,'caption','image',X'%1',X'%2',0,'t','t')")
                    .arg(QString::fromLatin1(entry.payload.toHex()), QString::fromLatin1(entry.fingerprint.toHex()))));
        QTemporaryDir legacy;
        QVERIFY(legacy.isValid());
        WorkspaceBackup previous(QDir(qApp->applicationDirPath()));
        const auto oldArchive = legacy.filePath("v11.orbk");
        QVERIFY(previous.create(oldArchive).isEmpty());
        QVERIFY(previous.prepare(oldArchive).isEmpty());
        db.reset();
        db = std::make_unique<AppDatabase>();
        QVERIFY2(db->open(&error), qPrintable(error));
        QVERIFY(!QDir(data.filePath("backups")).entryList({"schema-11-*.sqlite3"}).isEmpty());
        QCOMPARE(db->clipboardItem(1).payload, entry.payload);
        ImageMaintenance job(path);
        job.start();
        job.wait();
        QCOMPARE(images.entryList({"*.png"}).size(), 1);
        QCOMPARE(db->clipboardItem(1).payload, entry.payload);
        QVERIFY2(db->saveClipboardItem(&entry, &error), qPrintable(error));
        QCOMPARE(images.entryList({"*.png"}).size(), 1);
        const auto file = images.filePath(images.entryList({"*.png"}).first());
        QVERIFY(db->deleteClipboardItems({1}, &error));
        ImageMaintenance shared(path);
        shared.start();
        shared.wait();
        QCOMPARE(db->clipboardItem(entry.id).payload, entry.payload);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto archive = tmp.filePath("images.orbk");
        WorkspaceBackup backup(QDir(qApp->applicationDirPath()));
        QVERIFY2(backup.create(archive).isEmpty(), "backup failed");
        QVERIFY(backup.prepare(archive).isEmpty());
        QFile corrupt(file);
        QVERIFY(corrupt.open(QIODevice::WriteOnly));
        corrupt.write("bad");
        corrupt.close();
        QVERIFY(!db->clipboardItem(entry.id, &error).id);
        QVERIFY(!backup.create(tmp.filePath("broken.orbk")).isEmpty());
        QVERIFY(db->deleteClipboardItems({entry.id}, &error));
        ImageMaintenance cleanup(path);
        cleanup.start();
        cleanup.wait();
        QVERIFY(!QFileInfo::exists(file));
        // Restore into an isolated installation, leaving the test executable and its live DB alone.
        QDir install(tmp.filePath("restored"));
        QVERIFY(install.mkpath("data"));
        WorkspaceBackup restore(install);
        QVERIFY(restore.prepare(archive).isEmpty());
        const auto relative = "data/clipboard-images/" + QFileInfo(file).fileName();
        QVERIFY(restore.install([&](QString *) { return install.exists(relative); }).isEmpty());
        QFile restored(install.filePath(relative));
        QVERIFY(restored.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(restored.readAll(), QCryptographicHash::Sha256).toHex(),
                 QFileInfo(file).baseName().toLatin1());
        restored.close();
        WorkspaceBackup rollback(install);
        QVERIFY(rollback.prepare(oldArchive).isEmpty());
        QVERIFY(!rollback.install([](QString *) { return false; }).isEmpty());
        QVERIFY(install.exists(relative));
        QVERIFY(WorkspaceBackup::pendingRestore(install).isEmpty());
    }

    void automaticByteBudgetPreservesEditedAndManualEntries()
    {
        auto oldest = item("oldest"), editing = item("editing"), manual = item("manual"), fresh = item("fresh");
        QVERIFY(db->captureClipboardItem(&oldest, 100));
        QVERIFY(db->captureClipboardItem(&editing, 100));
        QVERIFY(db->saveClipboardItem(&manual));
        // Synthetic lengths exercise the budget without allocating a gigabyte.
        QVERIFY(sql("UPDATE clipboard_items SET image_bytes=1073741824"));
        QVERIFY(db->captureClipboardItem(&fresh, 100, &error, {editing.id}));
        const auto list = db->clipboardItems(1, 0);
        QList<int> ids;
        for (const auto &entry : list) ids.append(entry.id);
        QVERIFY(!ids.contains(oldest.id));
        QVERIFY(ids.contains(editing.id) && ids.contains(manual.id) && ids.contains(fresh.id));
    }

    void backgroundPruningProtectsLiveEditorsAndReferences()
    {
        const auto path = db->databasePath();
        QDir dir(QFileInfo(path).dir().filePath("record-images"));
        QVERIFY(dir.mkpath("."));
        const QString keep = QString(32, 'a') + ".png", orphan = QString(32, 'b') + ".png";
        for (const auto &id : {keep, orphan}) {
            QFile file(dir.filePath(id));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("fixture");
        }
        QVERIFY(sql("INSERT INTO projects(name,created_at,updated_at) VALUES('demo','t','t')"));
        AppDatabase::WorkRecord note;
        note.projectId = 1;
        note.title = "note";
        note.pages = {{"first", "plain text"}, {"second", QString("![image](record-image:%1)").arg(keep)}};
        QVERIFY2(db->saveWorkRecord(&note, &error), qPrintable(error));
        ImageMaintenance cancelled(path);
        cancelled.stop();
        cancelled.start();
        QVERIFY(dir.exists(orphan));
        ImageMaintenance busy(path);
        RecordImageStore editor(dir.path());
        busy.start();
        busy.wait();
        QVERIFY(dir.exists(orphan));
        ImageMaintenance clean(path);
        clean.start();
        clean.wait();
        QVERIFY(dir.exists(keep));
        QVERIFY(!dir.exists(orphan));
    }

    void clipboardSurvivesWorkspaceUnload()
    {
        QVERIFY(db->setSetting("clipboard.monitor", "true"));
        QVERIFY(db->setSetting("quick_clipboard_enabled", "true"));
        MainWindow window;
        window.showMainWindow();
        auto *monitor = window.findChild<ClipboardMonitor *>();
        auto *shortcut = window.findChild<GlobalShortcut *>("quickClipboard");
        auto *release = window.findChild<QTimer *>("workspaceReleaseTimer");
        QVERIFY(monitor && monitor->enabled() && shortcut && release);
        QSignalSpy recorded(monitor, &ClipboardMonitor::recorded);
        window.hide();
        QVERIFY(release->isActive());
        release->start(0);
        QTRY_VERIFY(window.lightweight());
        QVERIFY(!window.findChild<ClipboardPage *>());
        QApplication::clipboard()->setText("tray-history");
        QTRY_COMPARE(recorded.count(), 1);
        QApplication::clipboard()->setText("next-history");
        QTRY_COMPARE(recorded.count(), 2);
        emit shortcut->activated();
        QPointer<QuickClipboard> popup;
        for (auto *top : QApplication::topLevelWidgets())
            if ((popup = qobject_cast<QuickClipboard *>(top))) break;
        QVERIFY(popup && popup->isVisible() && window.lightweight());
        auto *list = popup->findChild<QListWidget *>();
        QVERIFY(list);
        QCOMPARE(list->count(), 2);
        list->setCurrentRow(1);
        emit list->itemClicked(list->currentItem());
        QCOMPARE(QApplication::clipboard()->text(), QString("tray-history"));
        QVERIFY(!popup->isVisible() && window.lightweight());
        auto *expire = window.findChild<QTimer *>("pickerReleaseTimer");
        QVERIFY(expire && expire->isActive());
        emit shortcut->activated();
        QVERIFY(popup->isVisible() && !expire->isActive());
        emit shortcut->activated();
        expire->start(0);
        QTRY_VERIFY(!popup);
        emit window.findChild<ScreenOcr *>()->recognized(QStringLiteral("托盘识字"));
        QVERIFY(window.lightweight());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("托盘识字"));
        window.showMainWindow();
        QVERIFY(!window.findChild<ClipboardPage *>());
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        QVERIFY(window.findChild<ClipboardPage *>());
        QCOMPARE(&window.findChild<ClipboardPage *>()->monitor(), monitor);
        QCOMPARE(window.findChildren<ClipboardMonitor *>().size(), 1);
    }

    void quickClipboardCyclesTabsAndCopiesFromTray()
    {
        auto older = item("上一条历史"), recent = item("最近复制");
        QVERIFY(db->captureClipboardItem(&older, 100));
        QVERIFY(db->captureClipboardItem(&recent, 100));
        int tab = 0;
        QVERIFY(db->addClipboardTab("常用", &tab));
        auto simple = item("常用文本", tab);
        QVERIFY(db->saveClipboardItem(&simple));
        QMimeData rich;
        rich.setHtml("<b>OCR sample</b>");
        rich.setText("OCR sample");
        AppDatabase::ClipboardItem entry;
        entry.tabId = tab;
        QVERIFY(ClipboardContent::read(&rich, &entry));
        QVERIFY(db->saveClipboardItem(&entry));
        QVERIFY(db->addClipboardTab(QStringLiteral("待整理")));
        {
            MainWindow window;
            auto *enable = window.findChild<QPushButton *>("quickClipboardEnabled");
            auto *letter = window.findChild<QLineEdit *>("quickClipboardLetter");
            auto *ocrEnable = window.findChild<QPushButton *>("screenOcrEnabled");
            auto *ocrLetter = window.findChild<QLineEdit *>("screenOcrLetter");
            auto *shortcut = window.findChild<GlobalShortcut *>("quickClipboard");
            QVERIFY(enable && ocrEnable && letter && ocrLetter && shortcut);
            QVERIFY(!enable->isChecked() && !ocrEnable->isChecked());
            QCOMPARE(letter->text(), QString("D"));
            QVERIFY(letter->toolTip().contains(QStringLiteral("Ctrl+L")));
            QCOMPARE(ocrLetter->text(), QString("S"));
            enable->click();
            QVERIFY(db->setting("quick_clipboard_binding").isEmpty());
            QVERIFY(!ocrEnable->isChecked());
            QCOMPARE(db->setting("clipboard.monitor", "false"), QString("false"));
            QTest::keyClicks(ocrLetter, "r");
            ocrEnable->click();

            emit shortcut->activated();
            QuickClipboard *picker = nullptr;
            for (auto *top : QApplication::topLevelWidgets())
                if ((picker = qobject_cast<QuickClipboard *>(top))) break;
            QVERIFY(picker && picker->isVisible() && !window.isVisible());
            auto *list = picker->findChild<QListWidget *>();
            QVERIFY(list);
            QVERIFY(!picker->findChild<QLineEdit *>() && !picker->findChild<QTabBar *>());
            QTRY_VERIFY(list->hasFocus());
            for (auto *label : picker->findChildren<QLabel *>()) QVERIFY(!label->isVisible());
            QCOMPARE(list->count(), 2);
            QCOMPARE(list->item(0)->data(Qt::UserRole).toInt(), recent.id);
            QTest::keyClick(list, Qt::Key_Tab);
            QVERIFY(picker->windowTitle().contains(QStringLiteral("常用")));
            QCOMPARE(list->item(0)->data(Qt::UserRole).toInt(), simple.id);
            QCOMPARE(list->count(), 2);
            QTest::keyClick(list, Qt::Key_Tab);
            QVERIFY(picker->windowTitle().contains(QStringLiteral("待整理")));
            QCOMPARE(list->count(), 0);
            auto *empty = list->findChild<QLabel *>("emptyViewHint");
            QVERIFY(empty && empty->isVisible());
            QTest::keyClick(list, Qt::Key_Return);
            QVERIFY(picker->isVisible());
            QTest::keyClick(list, Qt::Key_Tab);
            QVERIFY(picker->windowTitle().contains(QStringLiteral("历史")));
            QCOMPARE(list->item(0)->data(Qt::UserRole).toInt(), recent.id);
            QVERIFY(!empty->isVisible());
            QTest::keyClick(list, Qt::Key_Tab, Qt::ShiftModifier);
            QVERIFY(picker->windowTitle().contains(QStringLiteral("待整理")));
            QTest::keyClick(list, Qt::Key_Tab, Qt::ShiftModifier);
            QVERIFY(picker->windowTitle().contains(QStringLiteral("常用")));
            QCOMPARE(picker->currentTabName(), QStringLiteral("常用"));
            QVERIFY(list->hasFocus());
            QVERIFY(list->accessibleName().contains(QStringLiteral("常用")));
            QTest::keyClick(list, Qt::Key_Down);
            QCOMPARE(list->currentRow(), 1);
            TestSupport::capture(*picker, "quick-clipboard");
            QTest::keyClick(list, Qt::Key_Return);
            QTRY_VERIFY(!picker->isVisible());
            QCOMPARE(QApplication::clipboard()->mimeData()->html(), rich.html());
            QVERIFY(!window.isVisible());
            emit shortcut->activated();
            QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(), recent.id);
            QCOMPARE(picker->currentTabName(), QStringLiteral("历史"));
            QTest::keyClick(picker, Qt::Key_Escape);
            QVERIFY(!picker->isVisible());
            emit shortcut->activated();
            enable->click();
            QVERIFY(!picker->isVisible());
            QTest::keyClicks(letter, "v");
            QVERIFY(!letter->toolTip().contains(QStringLiteral("Ctrl+L")));
        }
        MainWindow restored;
        auto *picker = restored.findChild<GlobalShortcut *>("quickClipboard");
        auto *ocr = restored.findChild<GlobalShortcut *>("screenOcr");
        QVERIFY(picker && ocr && !picker->enabled() && ocr->enabled());
        QCOMPARE(GlobalShortcut::text(picker->binding()), QString("Alt+V"));
        QCOMPARE(GlobalShortcut::text(ocr->binding()), QString("Alt+R"));
    }

    void quickClipboardThumbnailsAndNumberSelection()
    {
        QMimeData mime;
        QImage icon(60, 36, QImage::Format_RGB32);
        icon.fill(Qt::red);
        mime.setImageData(icon);
        AppDatabase::ClipboardItem picture;
        QVERIFY(ClipboardContent::read(&mime, &picture));
        QVERIFY(db->captureClipboardItem(&picture, 100));
        auto caption = item("先选对图片");
        QVERIFY(db->captureClipboardItem(&caption, 100));
        ClipboardMonitor monitor(db.get());
        QuickClipboard picker(*db, monitor);
        QSignalSpy taken(&picker, &QuickClipboard::copied);
        picker.openAtCursor();
        auto *list = picker.findChild<QListWidget *>();
        QCOMPARE(list->count(), 2);
        const auto thumbnailColor = [&] {
            const auto image = list->item(1)->icon().pixmap(list->iconSize()).toImage();
            return image.pixelColor(image.rect().center());
        };
        QTRY_COMPARE(thumbnailColor(), QColor(Qt::red));
        TestSupport::capture(picker, "quick-clipboard-thumbnail");
        list->setCurrentRow(1);
        QTest::keyClick(list, Qt::Key_Tab);
        QCOMPARE(list->currentRow(), 1);
        QCOMPARE(picker.currentTabName(), QStringLiteral("历史"));
        QTest::keyClick(list, Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(list->currentRow(), 1);
        list->setCurrentRow(0);
        QTest::keyClick(list, Qt::Key_2, Qt::AltModifier);
        QCOMPARE(taken.count(), 1);
        QCOMPARE(qvariant_cast<QImage>(QApplication::clipboard()->mimeData()->imageData()).pixelColor(0, 0), QColor(Qt::red));
    }

    void ocrOpensTextOnlyPicker_data()
    {
        QTest::addColumn<bool>("listening");
        QTest::newRow("temporary") << false;
        QTest::newRow("shared-history") << true;
    }

    void ocrOpensTextOnlyPicker()
    {
        QFETCH(bool, listening);
        MainWindow window;
        auto *ocr = window.findChild<ScreenOcr *>();
        auto *page = window.findChild<ClipboardPage *>();
        auto *shortcut = window.findChild<GlobalShortcut *>("quickClipboard");
        QVERIFY(ocr && page && shortcut && !shortcut->enabled());
        QVERIFY(page->monitor().setEnabled(listening));
        const auto text = QStringLiteral("截图识字\nERR_0x10AF");
        emit ocr->recognized(text);
        QuickClipboard *picker = nullptr;
        QTRY_VERIFY((picker = qobject_cast<QuickClipboard *>(QApplication::activeWindow())));
        auto *list = picker->findChild<QListWidget *>();
        auto *result = picker->findChild<QPlainTextEdit *>();
        QVERIFY(list && result && result->isVisible());
        QCOMPARE(result->toPlainText(), text);
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->currentRow(), 0);
        QSignalSpy taken(picker, &QuickClipboard::copied);
        emit ocr->recognized(text);
        QTest::qWait(80); // Include the normal clipboard monitor's delayed notification.
        QCOMPARE(taken.count(), 0);
        QCOMPARE(list->count(), 1);
        const auto history = db->clipboardItems(1, 0);
        QCOMPARE(history.size(), listening ? 1 : 0);
        if (listening) {
            QCOMPARE(history.first().kind, QString("text"));
            QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(), history.first().id);
        }
        QCOMPARE(QApplication::clipboard()->text(), text);
        QVERIFY(!QApplication::clipboard()->mimeData()->hasImage());
        TestSupport::capture(*picker, "quick-clipboard-ocr");
        QTest::keyClick(list, Qt::Key_Return);
        QCOMPARE(taken.count(), 1);
        QVERIFY(!picker->isVisible());
        QVERIFY(result->toPlainText().isEmpty() && !picker->openedFromOcr());
        QCOMPARE(QApplication::clipboard()->text(), text);
        window.findChild<QPushButton *>("quickClipboardEnabled")->click();
        emit shortcut->activated();
        QCOMPARE(list->count(), listening ? 1 : 0);
        QVERIFY(result->isHidden());
    }

    void ocrTakesPlainTextWhenHistoryKeepsRichFormat()
    {
        QMimeData rich;
        rich.setText("same text");
        rich.setHtml("<b>same text</b>");
        AppDatabase::ClipboardItem entry;
        QVERIFY(ClipboardContent::read(&rich, &entry));
        QVERIFY(db->captureClipboardItem(&entry, 100));
        MainWindow window;
        auto *monitor = &window.findChild<ClipboardPage *>()->monitor();
        QVERIFY(monitor->setEnabled(true));
        emit window.findChild<ScreenOcr *>()->recognized(rich.text());
        QuickClipboard *picker = nullptr;
        QTRY_VERIFY((picker = qobject_cast<QuickClipboard *>(QApplication::activeWindow())));
        auto *list = picker->findChild<QListWidget *>();
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(), entry.id);
        QTest::keyClick(picker, Qt::Key_Return);
        QVERIFY(!picker->isVisible());
        QCOMPARE(QApplication::clipboard()->text(), rich.text());
        QVERIFY(!QApplication::clipboard()->mimeData()->hasHtml());
        QCOMPARE(db->clipboardItem(entry.id).kind, QString("html"));
    }

    void ocrKeepsResultIfHistorySaveFails()
    {
        MainWindow window;
        auto *monitor = &window.findChild<ClipboardPage *>()->monitor();
        QVERIFY(monitor->setEnabled(true));
        QVERIFY(sql("CREATE TRIGGER block_ocr BEFORE INSERT ON clipboard_items "
                    "BEGIN SELECT RAISE(ABORT,'cannot save history'); END"));
        QSignalSpy warning(monitor, &ClipboardMonitor::captureError);
        const QString text = QStringLiteral("仍可核对这次识字结果");
        emit window.findChild<ScreenOcr *>()->recognized(text);
        QuickClipboard *picker = nullptr;
        QTRY_VERIFY((picker = qobject_cast<QuickClipboard *>(QApplication::activeWindow())));
        QCOMPARE(warning.count(), 1);
        QCOMPARE(picker->findChild<QPlainTextEdit *>()->toPlainText(), text);
        QCOMPARE(QApplication::clipboard()->text(), text);
        QVERIFY(db->clipboardItems(1, 0).isEmpty());
        QVERIFY(sql("DROP TRIGGER block_ocr"));
        QTest::keyClick(picker, Qt::Key_Return);
        QCOMPARE(db->clipboardItems(1, 0).size(), 1);
    }

    void quickClipboardFolderOrderFocusToggleErrorFitAndOcrHandoff()
    {
        int tab = 0, firstFolder = 0, secondFolder = 0;
        QVERIFY(db->addClipboardTab(QStringLiteral("工作"), &tab));
        QVERIFY(db->addClipboardFolder(tab, QStringLiteral("旧文件夹"), &firstFolder));
        QVERIFY(db->addClipboardFolder(tab, QStringLiteral("优先文件夹"), &secondFolder));
        QVERIFY(db->reorderClipboardFolders(tab, {secondFolder, firstFolder}));
        auto rootItem = item(QStringLiteral("顶层条目"), tab);
        auto oldFolderItem = item(QStringLiteral("旧目录条目"), tab, firstFolder);
        auto priorityFolderItem = item(QStringLiteral("优先目录条目"), tab, secondFolder);
        QVERIFY(db->saveClipboardItem(&rootItem));
        QVERIFY(db->saveClipboardItem(&oldFolderItem));
        QVERIFY(db->saveClipboardItem(&priorityFolderItem));

        MainWindow window;
        auto *pickerShortcut = window.findChild<GlobalShortcut *>("quickClipboard");
        auto *ocrShortcut = window.findChild<GlobalShortcut *>("screenOcr");
        auto *ocr = window.findChild<ScreenOcr *>();
        QVERIFY(pickerShortcut && ocrShortcut && ocr);
        window.findChild<QPushButton *>("quickClipboardEnabled")->click();
        window.findChild<QPushButton *>("screenOcrEnabled")->click();

        emit pickerShortcut->activated();
        QuickClipboard *picker = nullptr;
        for (auto *top : QApplication::topLevelWidgets())
            if ((picker = qobject_cast<QuickClipboard *>(top))) break;
        QVERIFY(picker && picker->isVisible());
        auto *list = picker->findChild<QListWidget *>();
        QVERIFY(list);
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_Tab);
        QCOMPARE(list->count(), 3);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toInt(), rootItem.id);
        QCOMPARE(list->item(1)->data(Qt::UserRole).toInt(), priorityFolderItem.id);
        QCOMPARE(list->item(2)->data(Qt::UserRole).toInt(), oldFolderItem.id);

        // Showing an error expands the picker height instead of crushing the list.
        const int heightBeforeError = picker->height();
        QVERIFY(db->deleteClipboardItems({rootItem.id}));
        QTest::keyClick(list, Qt::Key_Return);
        QVERIFY(picker->isVisible());
        QVERIFY(picker->height() > heightBeforeError);

        // Triggering screen OCR while the picker is open cancels any in-flight OCR and hides the picker first.
        QImage pending(160, 48, QImage::Format_RGB32);
        pending.fill(Qt::white);
        ocr->recognize(pending);
        QVERIFY(ocr->recognizing());
        emit ocrShortcut->activated();
        QVERIFY(!ocr->recognizing());
        QVERIFY(!picker->isVisible());
        QTRY_VERIFY(ocr->selecting());
        ocr->cancel();
        QVERIFY(!ocr->selecting());

        // F6 toggles keyboard focus between the list and the OCR result pane.
        emit ocr->recognized(QStringLiteral("第一行\n第二行\n第三行"));
        QTRY_VERIFY(picker->isVisible());
        auto *result = picker->findChild<QPlainTextEdit *>();
        QVERIFY(result && result->isVisible());
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_F6);
        QTRY_VERIFY(result->hasFocus());
        QTest::keyClick(result, Qt::Key_F6);
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(picker, Qt::Key_Escape);
        QVERIFY(!picker->isVisible());
    }

    void quickClipboardWheelAccumulationCopyStatusWrappedHeightAndOcrCancelExit()
    {
        QVERIFY(db->addClipboardTab(QStringLiteral("常用")));
        QVERIFY(db->addClipboardTab(QStringLiteral("备忘")));
        ClipboardMonitor monitor(db.get());
        QuickClipboard picker(*db, monitor);

        // 1. Copy failure must not claim "已自动复制".
        picker.openAtCursor(QStringLiteral("这是这一次的识字结果"), 0, QStringLiteral("写入系统剪贴板未成功，请重试。"), false);
        auto *caption = picker.findChild<QLabel *>("quickClipboardOcrCaption");
        auto *errorLabel = picker.findChild<QLabel *>("quickClipboardError");
        QVERIFY(caption && errorLabel && errorLabel->isVisible());
        QVERIFY(!caption->text().contains(QStringLiteral("已自动复制")));
        QVERIFY(caption->text().contains(QStringLiteral("未复制")));

        // 2. High-resolution wheel increments (-15 x 8 == -120) must cycle exactly one tab.
        auto *header = picker.findChild<QWidget *>("quickClipboardHeader");
        QVERIFY(header);
        QCOMPARE(picker.currentTabName(), QStringLiteral("历史"));
        const QPointF localPos(header->width() / 2.0, header->height() / 2.0);
        const QPointF globalPos = header->mapToGlobal(localPos);
        for (int i = 0; i < 7; ++i) {
            QWheelEvent step(localPos, globalPos, QPoint(), QPoint(0, -15), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(header, &step);
            QCOMPARE(picker.currentTabName(), QStringLiteral("历史"));
        }
        {
            QWheelEvent eighth(localPos, globalPos, QPoint(), QPoint(0, -15), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(header, &eighth);
            QCOMPARE(picker.currentTabName(), QStringLiteral("常用"));
        }
        {
            QWheelEvent back(localPos, globalPos, QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(header, &back);
            QCOMPARE(picker.currentTabName(), QStringLiteral("历史"));
        }

        // 3. Long English identifiers wrapping at word boundaries must not clip the last line.
        const QString wrapped = QStringLiteral(
            "configurationManagementService configurationManagementService configurationManagementService");
        picker.openAtCursor(wrapped, 0, {}, true);
        QVERIFY(caption->text().contains(QStringLiteral("已自动复制")));
        auto *result = picker.findChild<QPlainTextEdit *>("quickClipboardResult");
        QVERIFY(result && result->isVisible());
        QCoreApplication::processEvents();
        QCOMPARE(result->verticalScrollBar()->maximum(), 0);
        QVERIFY(result->height() >= 3 * QFontMetrics(result->font()).lineSpacing());
        picker.hide();

        // 4. Destroying ScreenOcr immediately after cancel() must cleanly reap the child QProcess.
        {
            ScreenOcr transient;
            QImage sample(120, 40, QImage::Format_RGB32);
            sample.fill(Qt::white);
            transient.recognize(sample);
            QVERIFY(transient.recognizing());
            transient.cancel();
            QVERIFY(!transient.recognizing());
        }
    }

    void quickClipboardWrapsMultiStepWheelAndFitsCurrentPage()
    {
        int tab = 0;
        QVERIFY(db->addClipboardTab(QStringLiteral("工作"), &tab));
        auto workItem = item(QStringLiteral("工作条目"), tab);
        QVERIFY(db->saveClipboardItem(&workItem));
        for (int i = 0; i < 8; ++i) {
            auto entry = item(QString::number(i));
            QVERIFY(db->captureClipboardItem(&entry, 100));
        }
        ClipboardMonitor monitor(db.get());
        QuickClipboard picker(*db, monitor);
        picker.openAtCursor();
        auto *list = picker.findChild<QListWidget *>();
        auto *header = picker.findChild<QWidget *>("quickClipboardHeader");
        QVERIFY(list && header);
        QTRY_VERIFY(list->hasFocus());
        const int historyHeight = picker.height();
        const int headerTop = header->y();
        const auto wheel = [header](int delta) {
            const QPointF pos = header->rect().center();
            QWheelEvent event(pos, header->mapToGlobal(pos), {}, QPoint(0, delta),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(header, &event);
        };
        wheel(360);
        QCOMPARE(picker.currentTabName(), QStringLiteral("工作"));
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(), workItem.id);
        QTRY_COMPARE(picker.height(), picker.sizeHint().height());
        QVERIFY(picker.height() < historyHeight);
        QCOMPARE(header->y(), headerTop);
        wheel(-360);
        QCOMPARE(picker.currentTabName(), QStringLiteral("历史"));
        QCOMPARE(list->count(), 8);
        QCOMPARE(picker.height(), historyHeight);

        picker.openAtCursor(QStringLiteral("识字结果"));
        QVERIFY(picker.height() > historyHeight);
        QTest::keyClick(list, Qt::Key_Down);
        QTRY_COMPARE(picker.height(), historyHeight);
        QCOMPARE(header->y(), headerTop);
    }

    void quickClipboardRemeasuresWrappedErrorsAfterReopening()
    {
        ClipboardMonitor monitor(db.get());
        QuickClipboard picker(*db, monitor);
        const QString shortError = QStringLiteral("请重试。");
        picker.openAtCursor({}, 0, shortError);
        auto *label = picker.findChild<QLabel *>("quickClipboardError");
        QVERIFY(label && label->isVisible());
        const int singleLine = label->height();
        const int shortWindow = picker.height();
        picker.hide();
        picker.openAtCursor({}, 0, QStringLiteral("本次写入未成功。").repeated(30));
        QVERIFY(label->height() > singleLine);
        QVERIFY(picker.height() > shortWindow);
        picker.hide();
        picker.openAtCursor({}, 0, shortError);
        QTRY_COMPARE(label->height(), singleLine);
        QCOMPARE(picker.height(), shortWindow);
    }

    void nativeWorkerRejectsIncompletePixels()
    {
        QProcess worker;
        worker.start(QDir(qApp->applicationDirPath()).filePath("OrchestrateOcr.exe"), {});
        QVERIFY(worker.waitForStarted(5000));
        worker.write(QByteArray::fromHex("2000000020000000ff"));
        worker.closeWriteChannel();
        QVERIFY(worker.waitForFinished(5000));
        QCOMPARE(worker.exitStatus(), QProcess::NormalExit);
        QCOMPARE(worker.exitCode(), 3);
        QVERIFY(worker.readAllStandardOutput().isEmpty());
    }

    void nativeWorkerReadsSyntheticText()
    {
        QImage image(500, 132, QImage::Format_RGB32);
        image.fill(Qt::white);
        QPainter painter(&image);
        QFont font("Microsoft YaHei");
        font.setPixelSize(36);
        painter.setFont(font);
        painter.drawText(20, 65, "Orchestrate ABC 123");
        painter.end();
        QProcess worker;
        worker.start(QDir(qApp->applicationDirPath()).filePath("OrchestrateOcr.exe"), {});
        QVERIFY(worker.waitForStarted(5000));
        QDataStream header(&worker);
        header.setByteOrder(QDataStream::LittleEndian);
        header << qint32(image.width()) << qint32(image.height());
        worker.write(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes());
        worker.closeWriteChannel();
        QVERIFY(worker.waitForFinished(30000));
        QCOMPARE(worker.exitStatus(), QProcess::NormalExit);
        if (worker.exitCode() == 2) QSKIP("No Windows recognizer language installed");
        QCOMPARE(worker.exitCode(), 0);
        const auto text = worker.readAllStandardOutput();
        QVERIFY2(text.contains("123"), text.constData());
    }

    void screenSelectionCopiesChineseAndEnglish()
    {
        if (!qEnvironmentVariableIntValue("ORCHESTRATE_TEST_WINDOWS_OCR"))
            QSKIP("Requires an installed Windows Chinese OCR language.");
        QVERIFY(db->setSetting("screen_ocr_enabled", "true"));
        MainWindow window;
        auto *shortcut = window.findChild<GlobalShortcut *>("screenOcr");
        auto *ocr = window.findChild<ScreenOcr *>();
        QVERIFY(shortcut && ocr);
        QImage sample(520, 210, QImage::Format_RGB32);
        sample.fill(Qt::white);
        QPainter painter(&sample);
        QFont font("Microsoft YaHei");
        font.setPixelSize(32);
        painter.setFont(font);
        painter.drawText(16, 46, QStringLiteral("截图识字，测试（2026年）！"));
        painter.drawText(16, 100, "Orchestrate ABC");
        painter.drawText(16, 180, "OUTSIDE");
        painter.end();
        QLabel fixture(nullptr, Qt::FramelessWindowHint);
        fixture.setPixmap(QPixmap::fromImage(sample));
        fixture.setGeometry(32, 32, sample.width(), sample.height());
        fixture.show();
        QVERIFY(QTest::qWaitForWindowExposed(&fixture));
        QApplication::clipboard()->setText("before");
        QSignalSpy recognized(ocr, &ScreenOcr::recognized);
        QSignalSpy failed(ocr, &ScreenOcr::failed);
        emit shortcut->activated();
        QTRY_VERIFY(ocr->selecting());
        QTRY_VERIFY(QApplication::activeWindow() && QApplication::activeWindow()->windowTitle() == QStringLiteral("截图识字"));
        QTest::keyClick(QApplication::activeWindow(), Qt::Key_Escape);
        QVERIFY(!ocr->selecting());
        QCOMPARE(QApplication::clipboard()->text(), QString("before"));
        emit shortcut->activated();
        QTRY_VERIFY(ocr->selecting());
        QTRY_VERIFY(QApplication::activeWindow() && QApplication::activeWindow()->windowTitle() == QStringLiteral("截图识字"));
        auto *overlay = QApplication::activeWindow();
        QVERIFY(overlay && overlay != &fixture);
        const QRect area(fixture.geometry().topLeft(), QSize(sample.width(), 124));
        QTest::mousePress(overlay, Qt::LeftButton, {}, overlay->mapFromGlobal(area.bottomRight()));
        QTest::mouseRelease(overlay, Qt::LeftButton, {}, overlay->mapFromGlobal(area.topLeft()));
        QTRY_VERIFY_WITH_TIMEOUT(!recognized.isEmpty() || !failed.isEmpty(), 15000);
        QVERIFY2(failed.isEmpty(), qPrintable(failed.value(0).value(0).toString()));
        const auto text = QApplication::clipboard()->text();
        QCOMPARE(text, QStringLiteral("截图识字，测试（2026年）！\nOrchestrate ABC"));
        QVERIFY(!ocr->selecting());
        QuickClipboard *picker = nullptr;
        QTRY_VERIFY((picker = qobject_cast<QuickClipboard *>(QApplication::activeWindow())));
        QCOMPARE(picker->findChild<QPlainTextEdit *>()->toPlainText(), text);
        QTest::keyClick(picker, Qt::Key_Escape);
        QVERIFY(!picker->isVisible());
        QVERIFY(db->clipboardItems(1, 0).isEmpty());
        sample.fill(Qt::white);
        ocr->recognize(sample);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 15000);
        QCOMPARE(recognized.count(), 1);
        QVERIFY(!picker->isVisible());
        QCOMPARE(QApplication::clipboard()->text(), text);
    }

    void screenOcrDismissesOverlayOnFocusLossAndScalesLargeCaptures()
    {
        const QImage fourK(3840, 2160, QImage::Format_ARGB32);
        const QImage scaledFourK = ScreenOcr::prepareForOcr(fourK);
        QCOMPARE(scaledFourK.format(), QImage::Format_RGB32);
        QCOMPARE(scaledFourK.width(), 2600);
        QVERIFY(scaledFourK.height() <= 2600 && scaledFourK.height() >= 1460);

        const QImage tall(1200, 4000, QImage::Format_RGB32);
        const QImage scaledTall = ScreenOcr::prepareForOcr(tall);
        QCOMPARE(scaledTall.height(), 2600);
        QVERIFY(scaledTall.width() <= 2600);

        const QImage smallLine(400, 40, QImage::Format_RGB32);
        const QImage doubled = ScreenOcr::prepareForOcr(smallLine);
        QCOMPARE(doubled.size(), QSize(800, 80));

        const QImage wideLine(3000, 60, QImage::Format_RGB32);
        const QImage scaledWide = ScreenOcr::prepareForOcr(wideLine);
        QCOMPARE(scaledWide.width(), 2600);
        QVERIFY(scaledWide.height() > 0 && scaledWide.height() <= 60);

        ScreenOcr ocr;
        ocr.selectRegion();
        QTRY_VERIFY(ocr.selecting());
        QTRY_VERIFY(QApplication::activeWindow() && QApplication::activeWindow()->windowTitle() == QStringLiteral("截图识字"));
        auto *overlay = QApplication::activeWindow();
        // A tiny stray click (< 3x3 px) resets the drag instead of dismissing the frozen overlay.
        QTest::mouseClick(overlay, Qt::LeftButton, Qt::NoModifier, overlay->rect().center());
        QCoreApplication::processEvents();
        QVERIFY(ocr.selecting());
        QWidget intruder;
        intruder.resize(120, 80);
        intruder.show();
        intruder.activateWindow();
        QTRY_VERIFY(!ocr.selecting());

        // OCR failures display a non-blocking floating notice pill without stealing focus.
        QSignalSpy failure(&ocr, &ScreenOcr::failed);
        ocr.recognize(QImage{});
        QCOMPARE(failure.count(), 1);
        QWidget *notice = nullptr;
        for (auto *top : QApplication::topLevelWidgets())
            if (top->objectName() == QStringLiteral("screenOcrNotice") && top->isVisible()) notice = top;
        QVERIFY(notice);
        ocr.cancel();
        QTRY_VERIFY(!notice->isVisible());
    }

    void quickClipboardPartialOcrCopyCancelsPendingOcrAndShortcutWarningsShowWhenEnabled()
    {
        MainWindow window;
        auto *ocrEnable = window.findChild<QPushButton *>("screenOcrEnabled");
        auto *ocrModifier = window.findChild<QButtonGroup *>("screenOcrModifier");
        auto *ocrStatus = window.findChild<QLabel *>("screenOcrStatus");
        auto *pickerEnable = window.findChild<QPushButton *>("quickClipboardEnabled");
        auto *pickerStatus = window.findChild<QLabel *>("quickClipboardStatus");
        auto *pickerShortcut = window.findChild<GlobalShortcut *>("quickClipboard");
        auto *ocr = window.findChild<ScreenOcr *>();
        QVERIFY(ocrEnable && ocrModifier && ocrStatus && pickerEnable && pickerStatus && pickerShortcut && ocr);

        // High-risk conflict hints stay quiet while disabled, and appear visibly once enabled.
        QVERIFY(ocrStatus->isHidden() && pickerStatus->isHidden());
        pickerEnable->click();
        QVERIFY(!pickerStatus->isHidden() && pickerStatus->text().contains(QStringLiteral("Ctrl+L")));
        ocrEnable->click();
        QVERIFY(ocrStatus->isHidden());
        ocrModifier->button(int(Qt::ControlModifier))->click();
        QVERIFY(!ocrStatus->isHidden() && ocrStatus->text().contains(QStringLiteral("Ctrl+S")));
        ocrEnable->click();
        QVERIFY(ocrStatus->isHidden());

        // Opening QuickClipboard via hotkey cancels an in-flight OCR so it cannot hijack the picker.
        QImage pending(120, 40, QImage::Format_RGB32);
        pending.fill(Qt::white);
        ocr->recognize(pending);
        QVERIFY(ocr->recognizing());
        emit pickerShortcut->activated();
        QVERIFY(!ocr->recognizing());
        QuickClipboard *picker = nullptr;
        for (auto *top : QApplication::topLevelWidgets())
            if ((picker = qobject_cast<QuickClipboard *>(top))) break;
        QVERIFY(picker && picker->isVisible());
        picker->hide();

        // Selecting part of the OCR result and pressing Enter copies only the selected substring.
        emit ocr->recognized(QStringLiteral("前缀-验证码8492-后缀"));
        QTRY_VERIFY(picker->isVisible());
        auto *result = picker->findChild<QPlainTextEdit *>("quickClipboardResult");
        QVERIFY(result && result->isVisible());
        result->setFocus();
        QTRY_VERIFY(result->hasFocus());
        auto cursor = result->textCursor();
        cursor.setPosition(3);
        cursor.setPosition(10, QTextCursor::KeepAnchor);
        result->setTextCursor(cursor);
        QTest::keyClick(result, Qt::Key_Return);
        QTRY_VERIFY(!picker->isVisible());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("验证码8492"));
    }

    void quickClipboardCachesThumbnailsAndQueriesWithIndex()
    {
        // Confirm the top-N per-tab hot path uses the composite index without a full table scan.
        QString plan;
        {
            auto conn = QSqlDatabase::addDatabase("QSQLITE", "clipboard-plan-check");
            conn.setDatabaseName(db->databasePath());
            QVERIFY(conn.open());
            QSqlQuery query(conn);
            QVERIFY(query.prepare(
                "EXPLAIN QUERY PLAN SELECT id,tab_id,0,title,substr(text,1,240),kind,automatic,created_at "
                "FROM clipboard_items WHERE tab_id=? AND folder_id IS NULL ORDER BY position,id DESC LIMIT ?"));
            query.addBindValue(1);
            query.addBindValue(80);
            QVERIFY(query.exec());
            while (query.next()) plan += query.value(3).toString() + '\n';
        }
        QSqlDatabase::removeDatabase("clipboard-plan-check");
        QVERIFY2(plan.contains("clipboard_items_order"), qPrintable(plan));
        QVERIFY2(!plan.contains("TEMP B-TREE"), qPrintable(plan));

        // Verify limit stops cleanly across top-level and ordered folder buckets.
        int tab = 0, firstFolder = 0, secondFolder = 0;
        QVERIFY(db->addClipboardTab(QStringLiteral("索引验证"), &tab));
        QVERIFY(db->addClipboardFolder(tab, QStringLiteral("后排"), &firstFolder));
        QVERIFY(db->addClipboardFolder(tab, QStringLiteral("前排"), &secondFolder));
        QVERIFY(db->reorderClipboardFolders(tab, {secondFolder, firstFolder}));
        auto topEntry = item(QStringLiteral("顶层"), tab);
        auto secondEntry = item(QStringLiteral("前排条目"), tab, secondFolder);
        auto firstEntry = item(QStringLiteral("后排条目"), tab, firstFolder);
        QVERIFY(db->saveClipboardItem(&topEntry));
        QVERIFY(db->saveClipboardItem(&secondEntry));
        QVERIFY(db->saveClipboardItem(&firstEntry));
        const auto limited = db->clipboardItems(tab, -1, {}, &error, 2);
        QCOMPARE(limited.size(), 2);
        QCOMPARE(limited.at(0).id, topEntry.id);
        QCOMPARE(limited.at(1).id, secondEntry.id);

        // Reopening QuickClipboard reuses cached image thumbnails immediately and destroys safely.
        QMimeData mime;
        QImage picture(80, 48, QImage::Format_RGB32);
        picture.fill(Qt::blue);
        mime.setImageData(picture);
        AppDatabase::ClipboardItem imageEntry;
        QVERIFY(ClipboardContent::read(&mime, &imageEntry));
        QVERIFY(db->captureClipboardItem(&imageEntry, 100));
        ClipboardMonitor monitor(db.get());
        {
            QuickClipboard picker(*db, monitor);
            picker.openAtCursor();
            auto *list = picker.findChild<QListWidget *>();
            QVERIFY(list && list->count() == 1);
            QTRY_VERIFY(list->item(0)->data(Qt::UserRole + 3).toBool());
            picker.hide();
            picker.openAtCursor();
            QVERIFY(list->count() == 1);
            QVERIFY(list->item(0)->data(Qt::UserRole + 3).toBool());
            picker.hide();
        }
        // Destroy immediately after starting an uncached thumbnail decode (must wait cleanly without crashing).
        {
            QuickClipboard transient(*db, monitor);
            transient.openAtCursor();
            QCoreApplication::processEvents();
        }
    }

    void v6MigrationPreservesExistingData() {
        int projectId = 0;
        QVERIFY(db->addProject(QStringLiteral("保留项目"), {}, &projectId, &error));
        QVERIFY(db->addWorkRecord(projectId, QStringLiteral("保留标题"), QStringLiteral("原来的记录"), &error));
        QVERIFY(sql("DROP TABLE clipboard_items")); QVERIFY(sql("DROP TABLE clipboard_folders")); QVERIFY(sql("DROP TABLE clipboard_tabs"));
        QVERIFY(sql("ALTER TABLE automation_tools DROP COLUMN customized")); QVERIFY(sql("ALTER TABLE automation_tools DROP COLUMN environment")); QVERIFY(sql("ALTER TABLE tool_commands DROP COLUMN enabled")); QVERIFY(sql("ALTER TABLE tool_commands DROP COLUMN position"));
        QVERIFY(sql("PRAGMA user_version=6")); db.reset(); db=std::make_unique<AppDatabase>(); QVERIFY2(db->open(&error),qPrintable(error));
        QCOMPARE(db->clipboardTabs().size(),1); QCOMPARE(db->clipboardTabs().first().name,QString("历史"));
        QCOMPARE(db->workRecords(projectId).first().pages.first().content,QStringLiteral("原来的记录"));
        const QDir backup(qApp->applicationDirPath()+"/data/backups"); QCOMPARE(backup.entryList({"schema-6-*.sqlite3"},QDir::Files).size(),1);
        const auto count=backup.entryList(QDir::Files).size(); db.reset(); db=std::make_unique<AppDatabase>(); QVERIFY(db->open(&error));
        QCOMPARE(backup.entryList(QDir::Files).size(),count);
    }

    void formatsRoundTrip() {
        const QString text="中文\r\n  spaces\t<&>\n";
        QMimeData plain; plain.setText(text);
        QMimeData html; html.setText("粗体与链接"); html.setHtml("<p><b>粗体</b>与<a href='https://example.invalid'>链接</a><img src='https://example.invalid/remote.png'></p>");
        QMimeData image; QImage pixel(64,32,QImage::Format_ARGB32); pixel.fill(QColor(20,80,140,100)); image.setImageData(pixel);
        QMimeData files; files.setUrls({QUrl::fromLocalFile("C:/测试 文件/one #.txt"),QUrl::fromLocalFile("D:/不存在/two.txt")});
        for (const auto *mime : {&plain,&html,&image,&files}) {
            AppDatabase::ClipboardItem entry; QVERIFY2(ClipboardContent::read(mime,&entry,&error),qPrintable(error));
            QVERIFY(db->saveClipboardItem(&entry,&error)); const auto saved=db->clipboardItem(entry.id);
            auto restored=ClipboardContent::restore(saved.payload,&error); QVERIFY2(restored!=nullptr,qPrintable(error));
            AppDatabase::ClipboardItem reread; QVERIFY(ClipboardContent::read(restored.get(),&reread,&error));
            QCOMPARE(reread.fingerprint,entry.fingerprint); QCOMPARE(reread.text,entry.text);
            if (entry.kind=="image") QCOMPARE(qvariant_cast<QImage>(restored->imageData()),pixel);
            if (entry.kind=="files") QCOMPARE(restored->urls(),files.urls());
            if (entry.kind=="html") QCOMPARE(restored->html(),html.html());
        }
        QMimeData huge; huge.setText(QString(ClipboardContent::MaximumBytes+1,QLatin1Char('a')));
        AppDatabase::ClipboardItem rejected; QVERIFY(!ClipboardContent::read(&huge,&rejected,&error)); QVERIFY(!error.isEmpty());
        QVERIFY(!ClipboardContent::restore("{}",&error));
    }

    void organizeAndReorderAcrossRestart() {
        int a=0,b=0,fa=0,fb=0,fa2=0;
        QVERIFY(db->addClipboardTab("开发",&a,&error)); QVERIFY(db->addClipboardTab("论文",&b,&error));
        QVERIFY(!db->addClipboardTab("开发",nullptr,&error)); QVERIFY(!db->renameClipboardTab(1,"别名",&error)); QVERIFY(!db->deleteClipboardTab(1,&error));
        QVERIFY(db->addClipboardFolder(a,"提示词",&fa,&error)); QVERIFY(db->addClipboardFolder(a,"命令",&fa2,&error)); QVERIFY(db->addClipboardFolder(b,"摘录",&fb,&error));
        auto first=item("first",a,fa),second=item("second",a,fa),third=item("third",a,fa);
        QVERIFY(db->saveClipboardItem(&first,&error)); QVERIFY(db->saveClipboardItem(&second,&error)); QVERIFY(db->saveClipboardItem(&third,&error));
        QVERIFY(db->reorderClipboardTabs({b,1,a},&error)); QVERIFY(db->reorderClipboardFolders(a,{fa2,fa},&error));
        QVERIFY(db->reorderClipboardItems(a,fa,{third.id,first.id,second.id},&error));
        QVERIFY(!db->reorderClipboardItems(a,fa,{third.id,first.id},&error));
        QVERIFY(!db->moveClipboardItems({first.id},a,fb,&error)); QCOMPARE(db->clipboardItem(first.id).folderId,fa);
        QVERIFY(!db->moveClipboardItems({first.id,99999},b,fb,&error)); QCOMPARE(db->clipboardItem(first.id).tabId,a);
        QVERIFY(db->moveClipboardItems({first.id,second.id},b,fb,&error));
        QCOMPARE(db->clipboardItems(b,fb).at(0).id,first.id); QCOMPARE(db->clipboardItems(b,fb).at(1).id,second.id);
        db.reset(); db=std::make_unique<AppDatabase>(); QVERIFY(db->open(&error));
        QCOMPARE(db->clipboardTabs().at(0).id,b); QCOMPARE(db->clipboardFolders(a).at(0).id,fa2);
        QCOMPARE(db->clipboardItems(a,fa).first().id,third.id);
        QVERIFY(db->deleteClipboardFolder(fb,&error)); QCOMPARE(db->clipboardItems(b,0).size(),2);
        QVERIFY(db->deleteClipboardTab(b,&error)); QCOMPARE(db->clipboardItems(1,0).size(),2);
        QCOMPARE(db->clipboardItem(first.id).text,QString("first")); QVERIFY(!db->clipboardItem(first.id).automatic);
    }

    void repeatedCopiesMoveTheSameHistoryRowsToTheTop() {
        ClipboardPage page(db.get());
        page.show();
        auto *monitor = page.findChild<ClipboardMonitor *>();
        auto *tree = page.findChild<QTreeWidget *>("clipboardItems");
        QVERIFY(monitor && tree && monitor->setEnabled(true, &error));
        QApplication::clipboard()->setText("A");
        QTRY_COMPARE(tree->topLevelItemCount(), 1);
        const int a = tree->topLevelItem(0)->data(0, Qt::UserRole).toInt();
        QApplication::clipboard()->setText("B");
        QTRY_COMPARE(tree->topLevelItemCount(), 2);
        const int b = tree->topLevelItem(0)->data(0, Qt::UserRole).toInt();
        QVERIFY(a != b);
        const auto original = db->clipboardItem(a);
        QApplication::clipboard()->setText("A");
        QTRY_COMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toInt(), a);
        QCOMPARE(tree->topLevelItemCount(), 2);
        QCOMPARE(db->clipboardItem(a).createdAt, original.createdAt);
        QApplication::clipboard()->setText("B");
        QTRY_COMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toInt(), b);
        QCOMPARE(tree->topLevelItem(1)->data(0, Qt::UserRole).toInt(), a);
        QCOMPARE(tree->topLevelItemCount(), 2);
    }

    void consecutiveTextCopies_data() {
        QTest::addColumn<QString>("firstHtml");
        QTest::addColumn<QString>("secondHtml");
        QTest::newRow("plain-plain") << QString() << QString();
        QTest::newRow("rich-plain") << QString("<b>A</b>") << QString();
        QTest::newRow("plain-rich") << QString() << QString("<i>A</i>");
        QTest::newRow("rich-rich") << QString("<b>A</b>") << QString("<i>A</i>");
    }

    void consecutiveTextCopies() {
        QFETCH(QString, firstHtml);
        QFETCH(QString, secondHtml);
        ClipboardMonitor monitor(db.get());
        QVERIFY(monitor.setEnabled(true, &error));
        QSignalSpy recorded(&monitor, &ClipboardMonitor::recorded);
        auto copy = [](const QString &html) {
            auto *mime = new QMimeData;
            mime->setText("A");
            if (!html.isEmpty()) mime->setHtml(html);
            QApplication::clipboard()->setMimeData(mime);
        };
        copy(firstHtml);
        QTRY_COMPARE(recorded.size(), 1);
        const auto initial = db->clipboardItems(1, 0);
        QCOMPARE(initial.size(), 1);
        const auto original = initial.first();
        copy(secondHtml);
        QTRY_COMPARE(recorded.size(), 2);
        const auto history = db->clipboardItems(1, 0);
        QCOMPARE(history.size(), 1);
        QCOMPARE(history.first().id, original.id);
        const auto saved = db->clipboardItem(original.id);
        QVERIFY(saved.automatic);
        QCOMPARE(saved.createdAt, original.createdAt);
        QVERIFY2(monitor.copyItem(saved.id, &error), qPrintable(error));
        QCOMPARE(QApplication::clipboard()->text(), QString("A"));
        QCOMPARE(QApplication::clipboard()->mimeData()->html(), secondHtml.isEmpty() ? firstHtml : secondHtml);
    }

    void existingHistoryReusesFirstMatchingRowAfterRestart() {
        auto first = item("A"), otherA = item("A"), b = item("B");
        QVERIFY(db->captureClipboardItem(&first, 100, &error));
        otherA.automatic = true;
        QVERIFY(db->saveClipboardItem(&otherA, &error)); // A duplicate from an older history.
        QVERIFY(db->captureClipboardItem(&b, 100, &error));
        QVERIFY(sql("DROP INDEX clipboard_history_fingerprint"));
        QVERIFY(sql("CREATE INDEX clipboard_auto_fingerprint ON clipboard_items(fingerprint,position,id DESC) "
                    "WHERE tab_id=1 AND folder_id IS NULL AND automatic=1"));
        db.reset();
        db = std::make_unique<AppDatabase>();
        QVERIFY2(db->open(&error), qPrintable(error));
        QVERIFY2(sql("SELECT id FROM clipboard_items INDEXED BY clipboard_history_fingerprint "
                     "WHERE tab_id=1 AND folder_id IS NULL LIMIT 0"), qPrintable(error));

        auto repeat = item("A");
        QVERIFY(sql("CREATE TRIGGER block_promotion BEFORE UPDATE OF position ON clipboard_items "
                    "BEGIN SELECT RAISE(ABORT,'test failure'); END"));
        QVERIFY(!db->captureClipboardItem(&repeat, 100, &error));
        QCOMPARE(repeat.id, 0);
        QCOMPARE(db->clipboardItems(1, 0).first().id, b.id);
        QVERIFY(sql("DROP TRIGGER block_promotion"));
        QVERIFY(db->captureClipboardItem(&repeat, 100, &error));
        QCOMPARE(repeat.id, first.id);
        QCOMPARE(repeat.createdAt, first.createdAt);
        const auto history = db->clipboardItems(1, 0);
        QCOMPARE(history.size(), 3);
        QCOMPARE(history.at(0).id, first.id);
        QCOMPARE(history.at(1).id, b.id);
        QCOMPARE(history.at(2).id, otherA.id);
    }

    void textMergeOnlyUsesTheTopAfterAnExactMiss() {
        QMimeData mime;
        mime.setText("A");
        mime.setHtml("<b>A</b>");
        AppDatabase::ClipboardItem rich;
        QVERIFY(ClipboardContent::read(&mime, &rich, &error));
        auto plain = item("A"), other = item("B");
        QVERIFY(db->captureClipboardItem(&plain, 100, &error));
        QVERIFY(db->captureClipboardItem(&other, 100, &error));
        QVERIFY(db->captureClipboardItem(&rich, 100, &error));
        QCOMPARE(db->clipboardItems(1, 0).size(), 3);
        auto repeat = item("A");
        QVERIFY(db->captureClipboardItem(&repeat, 100, &error));
        QCOMPARE(repeat.id, plain.id);
        QCOMPARE(db->clipboardItems(1, 0).first().id, plain.id);
        QCOMPARE(db->clipboardItem(rich.id).payload, rich.payload);
    }

    void textMergeProtectsDraftsAndRollsBackOnFailure() {
        auto plain = item("A");
        QVERIFY(db->captureClipboardItem(&plain, 100, &error));
        QMimeData mime;
        mime.setText("A");
        mime.setHtml("<b>A</b>");
        AppDatabase::ClipboardItem rich;
        QVERIFY(ClipboardContent::read(&mime, &rich, &error));
        QVERIFY(sql("CREATE TRIGGER fail_merge BEFORE UPDATE OF payload ON clipboard_items "
                    "BEGIN SELECT RAISE(ABORT,'test merge failure'); END"));
        QVERIFY(!db->captureClipboardItem(&rich, 100, &error));
        QCOMPARE(rich.id, 0);
        QCOMPARE(db->clipboardItems(1, 0).size(), 1);
        QCOMPARE(db->clipboardItem(plain.id).payload, plain.payload);

        QVERIFY2(db->captureClipboardItem(&rich, 100, &error, {plain.id}), qPrintable(error));
        QVERIFY(rich.id != plain.id);
        QCOMPARE(db->clipboardItems(1, 0).size(), 2);
        QCOMPARE(db->clipboardItem(plain.id).payload, plain.payload);
    }

    void automaticRetentionProtectsCuratedContent() {
        auto curated=item("手动保留"); QVERIFY(db->saveClipboardItem(&curated,&error));
        int customTab=0; QVERIFY(db->addClipboardTab("长期保留",&customTab,&error));
        auto custom=item("其他标签页的内容",customTab); QVERIFY(db->saveClipboardItem(&custom,&error));
        auto transferred=item("从历史整理到其他页"); QVERIFY(db->captureClipboardItem(&transferred,100,&error));
        QVERIFY(db->moveClipboardItems({transferred.id},customTab,0,&error));
        auto moved=item("已整理"); QVERIFY(db->captureClipboardItem(&moved,100,&error));
        int folder=0; QVERIFY(db->addClipboardFolder(1,"保留",&folder,&error)); QVERIFY(db->moveClipboardItems({moved.id},1,folder,&error));
        for (int i=0;i<106;++i) { auto entry=item(QString("自动 %1").arg(i)); QVERIFY2(db->captureClipboardItem(&entry,100,&error),qPrintable(error)); }
        QCOMPARE(db->clipboardItems(1,0).size(),101); QCOMPARE(db->clipboardItems(1,folder).size(),1);
        QVERIFY(db->clipboardItem(curated.id).id); QVERIFY(db->clipboardItem(moved.id).id);
        QCOMPARE(db->clipboardItems(customTab,0).size(),2);
        QCOMPARE(db->clipboardItem(custom.id).text,custom.text); QCOMPARE(db->clipboardItem(transferred.id).text,transferred.text);
        auto same=item("自动 105"); QVERIFY(db->captureClipboardItem(&same,100,&error)); QCOMPARE(db->clipboardItems(1,0).size(),101);
        auto manualCopy = item(curated.text);
        QVERIFY(db->captureClipboardItem(&manualCopy, 100, &error));
        QCOMPARE(manualCopy.id, curated.id);
        QVERIFY(!manualCopy.automatic);
        QCOMPARE(db->clipboardItems(1,0).last().id, curated.id);
        for (const auto &archived : {moved, transferred}) {
            auto recopy = item(archived.text);
            QVERIFY(db->captureClipboardItem(&recopy, 100, &error));
            QVERIFY(recopy.id != archived.id);
            QCOMPARE(db->clipboardItems(1, 0).first().id, recopy.id);
            QVERIFY(!db->clipboardItem(archived.id).automatic);
        }
        auto failed=item("失败应回滚");
        QVERIFY(sql("CREATE TRIGGER fail_clipboard BEFORE INSERT ON clipboard_items BEGIN SELECT RAISE(ABORT,'test failure'); END"));
        QVERIFY(!db->captureClipboardItem(&failed,100,&error)); QCOMPARE(failed.id,0); QCOMPARE(db->clipboardItems(1,0).size(),101);
    }

    void retentionFollowsVisibleOrderAndRollsBack() {
        QList<int> created;
        for (int i=0;i<100;++i) { auto entry=item(QString("ordered %1").arg(i)); QVERIFY(db->captureClipboardItem(&entry,100,&error)); created.append(entry.id); }
        QList<int> order{created.first()};
        for (const auto &entry:db->clipboardItems(1,0)) if (entry.id!=created.first()) order.append(entry.id);
        QVERIFY(db->reorderClipboardItems(1,0,order,&error));
        db.reset(); db=std::make_unique<AppDatabase>(); QVERIFY(db->open(&error));
        auto next=item("after moving oldest to top"); QVERIFY(db->captureClipboardItem(&next,100,&error));
        QVERIFY(db->clipboardItem(created.first()).id); QVERIFY(!db->clipboardItem(created.at(1)).id);
        order.clear(); for (const auto &entry:db->clipboardItems(1,0)) if (entry.id!=next.id) order.append(entry.id);
        order.append(next.id); QVERIFY(db->reorderClipboardItems(1,0,order,&error));
        auto later=item("after moving newest to bottom"); QVERIFY(db->captureClipboardItem(&later,100,&error));
        QVERIFY(!db->clipboardItem(next.id).id); QVERIFY(db->clipboardItem(created.first()).id);
        const auto before=db->clipboardItems(1,0); order.clear(); for(const auto &entry:before) order.append(entry.id);
        QVERIFY(sql("CREATE TRIGGER fail_trim BEFORE DELETE ON clipboard_items BEGIN SELECT RAISE(ABORT,'cleanup failure'); END"));
        auto failed=item("must roll back insertion too"); QVERIFY(!db->captureClipboardItem(&failed,100,&error)); QCOMPARE(failed.id,0);
        QList<int> after; for(const auto &entry:db->clipboardItems(1,0)) after.append(entry.id); QCOMPARE(after,order);
    }

    void captureSurvivesWhenAllOlderRowsAreBeingEdited() {
        QList<int> editing;
        for (int i = 0; i < 100; ++i) {
            auto entry = item(QStringLiteral("draft %1").arg(i));
            QVERIFY(db->captureClipboardItem(&entry, 100, &error));
            editing.append(entry.id);
        }
        QVERIFY(sql("CREATE TRIGGER reject_extra_move BEFORE UPDATE OF position ON clipboard_items "
                    "BEGIN SELECT RAISE(ABORT,'new items should already be at the front'); END"));
        auto newest = item("new while all older items are protected");
        QVERIFY2(db->captureClipboardItem(&newest, 100, &error, editing), qPrintable(error));
        const auto history = db->clipboardItems(1, 0);
        QCOMPARE(history.size(), 101);
        QCOMPARE(history.first().id, newest.id);

        const int released = editing.takeFirst();
        auto next = item("new after one editor closes");
        QVERIFY2(db->captureClipboardItem(&next, 100, &error, editing), qPrintable(error));
        QCOMPARE(db->clipboardItems(1, 0).size(), 100);
        QCOMPARE(db->clipboardItems(1, 0).first().id, next.id);
        QVERIFY(!db->clipboardItem(released).id);
        QVERIFY(!db->clipboardItem(newest.id).id);
    }

    void editorSurvivesRetentionAndReleasesProtection() {
        QList<int> ids;
        for(int i=0;i<100;++i) { auto entry=item(QString("editing history %1").arg(i)); QVERIFY(db->captureClipboardItem(&entry,100,&error)); ids.append(entry.id); }
        ClipboardPage page(db.get()); page.resize(900,650); page.show();
        auto *monitor=page.findChild<ClipboardMonitor *>(); QVERIFY(monitor->setHistoryLimit(100,&error)); QVERIFY(monitor->setEnabled(true,&error));
        auto *tree=page.findChild<QTreeWidget *>("clipboardItems"); select(tree,ids.first());
        bool survived=false,failedSaveProtected=false,saved=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=page.findChild<QDialog *>("clipboardEditor"); if(!dialog) return;
            auto *body=dialog->findChild<QPlainTextEdit *>("clipboardItemBody"); body->setPlainText("edited and retained");
            QApplication::clipboard()->setText("copy during edit one"); QTest::qWait(180);
            survived=db->clipboardItem(ids.first()).id && !db->clipboardItem(ids.at(1)).id && db->clipboardItems(1,0).size()==100;
            QApplication::clipboard()->setText("editing history 0"); QTest::qWait(180);
            survived = survived && db->clipboardItems(1,0).first().id == ids.first()
                && body->toPlainText() == QStringLiteral("edited and retained");
            sql("CREATE TRIGGER fail_edit_capacity BEFORE UPDATE ON clipboard_items WHEN OLD.id="+QString::number(ids.first())+" BEGIN SELECT RAISE(ABORT,'save failure'); END");
            saveEditor(dialog);
            QApplication::clipboard()->setText("copy during failed edit"); QTest::qWait(180);
            failedSaveProtected=dialog->isVisible() && body->toPlainText()=="edited and retained" && db->clipboardItem(ids.first()).id
                && dialog->findChild<QToolButton *>("clipboardEditorError")->text()==QStringLiteral("!");
            sql("DROP TRIGGER fail_edit_capacity"); saveEditor(dialog);
            saved=dialog->isVisible() && dialog->findChild<QToolButton *>("clipboardEditorError")->text()==QStringLiteral("✓");
            if(dialog->isVisible()) dialog->done(QDialog::Rejected);
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click(); QVERIFY(survived); QVERIFY(failedSaveProtected); QVERIFY(saved);
        QCOMPARE(db->clipboardItem(ids.first()).text,QString("edited and retained")); QVERIFY(!db->clipboardItem(ids.first()).automatic);
        // Fill the free automatic slot created by saving the edited item.
        QApplication::clipboard()->setText("fill after save"); QTest::qWait(180);
        int cancelled=0; for(const auto &entry:db->clipboardItems(1,0)) if(entry.automatic) cancelled=entry.id;
        QVERIFY(cancelled); select(tree,cancelled); bool cancelProtected=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=page.findChild<QDialog *>("clipboardEditor"); if(!dialog) return;
            QApplication::clipboard()->setText("copy during unchanged edit"); QTest::qWait(180);
            cancelProtected=db->clipboardItem(cancelled).id!=0; dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click(); QVERIFY(cancelProtected); QVERIFY(db->clipboardItem(cancelled).automatic);
        QApplication::clipboard()->setText("copy after cancelling edit"); QTest::qWait(180);
        QVERIFY(!db->clipboardItem(cancelled).id); QCOMPARE(db->clipboardItem(ids.first()).text,QString("edited and retained"));
    }

    void bitmapAndPlainTextShareOneItemWithoutLosingDifferentImages() {
        AppDatabase::ClipboardItem red, blue;
        for (auto *imageItem : {&red, &blue}) {
            QImage image(8, 8, QImage::Format_RGB32);
            image.fill(imageItem==&red ? Qt::red : Qt::blue);
            QMimeData mime; mime.setImageData(image); mime.setText("same caption");
            QVERIFY(ClipboardContent::read(&mime,imageItem,&error));
        }
        auto plain = item("same caption");
        QVERIFY(db->captureClipboardItem(&plain,100,&error));
        QVERIFY(db->captureClipboardItem(&red,100,&error));
        QCOMPARE(red.id,plain.id);
        auto repeat = item("same caption");
        QVERIFY(db->captureClipboardItem(&repeat,100,&error));
        QCOMPARE(repeat.id,red.id);
        QCOMPARE(repeat.fingerprint,red.fingerprint);
        QCOMPARE(db->clipboardItems(1,0).size(),1);
        ClipboardMonitor monitor(db.get());
        QVERIFY(monitor.copyItem(red.id,&error));
        QCOMPARE(QApplication::clipboard()->text(),plain.text);
        QCOMPARE(qvariant_cast<QImage>(QApplication::clipboard()->mimeData()->imageData()).pixelColor(0,0),QColor(Qt::red));
        QVERIFY(db->captureClipboardItem(&blue,100,&error));
        QVERIFY(blue.id!=red.id);
        QCOMPARE(db->clipboardItems(1,0).size(),2);
        QCOMPARE(db->clipboardItem(red.id).fingerprint,red.fingerprint);
    }

    void automaticCaptureFiltersPrivateAndBlankButCanRecopyAfterDeletion() {
        ClipboardMonitor monitor(db.get());
        QVERIFY(monitor.setEnabled(true,&error));
        QSignalSpy recorded(&monitor,&ClipboardMonitor::recorded);
        const QString history = QStringLiteral("application/x-qt-windows-mime;value=\"CanIncludeInClipboardHistory\"");
        auto copy = [&](const QString &text, const QString &format = {}, QByteArray value = {}) {
            auto *mime = new QMimeData;
            mime->setText(text);
            if (!format.isEmpty()) mime->setData(format,value);
            QApplication::clipboard()->setMimeData(mime);
        };
        copy("synthetic test",history,QByteArray(4,'\0'));
        QTest::qWait(90);
        copy("synthetic test","Clipboard Viewer Ignore");
        QTest::qWait(90);
        copy(" \n\t ");
        QTest::qWait(90);
        QCOMPARE(recorded.size(),0);
        QCOMPARE(db->clipboardItems(1,0).size(),0);
        const QString code = "  x()\n";
        copy(code,history,QByteArray::fromHex("01000000"));
        QTRY_COMPARE(recorded.size(),1);
        const int old = db->clipboardItems(1,0).first().id;
        QCOMPARE(db->clipboardItem(old).text,code);
        QVERIFY(db->deleteClipboardItems({old},&error));
        copy(code,history,QByteArray::fromHex("01000000"));
        QTRY_COMPARE(recorded.size(),2);
        QCOMPARE(db->clipboardItems(1,0).size(),1);
        QVERIFY(db->clipboardItems(1,0).first().id!=old);
    }

    void takeHistoryItemRespectsSelectionOrderAndPastePreference() {
        auto a=item("A"), b=item("B"), manual=item("M");
        QVERIFY(db->saveClipboardItem(&manual,&error));
        QVERIFY(db->captureClipboardItem(&a,100,&error));
        QVERIFY(db->captureClipboardItem(&b,100,&error));
        ClipboardPage page(db.get()); page.show();
        auto *tree=page.findChild<QTreeWidget *>("clipboardItems");
        auto *paste=page.findChild<QAction *>("clipboardPasteOnUse");
        QVERIFY(tree && paste && !paste->isChecked());
        QSignalSpy hidden(&page,&ClipboardPage::hideRequested);
        select(tree,a.id); node(tree,b.id)->setSelected(true);
        tree->setFocus(); QTest::keyClick(tree,Qt::Key_Return);
        QCOMPARE(hidden.size(),0);
        QCOMPARE(db->clipboardItems(1,0).first().id,b.id);
        select(tree,a.id); QTest::keyClick(tree,Qt::Key_Return);
        QCOMPARE(hidden.size(),1); QCOMPARE(hidden.takeFirst().first().toBool(),false);
        QCOMPARE(db->clipboardItems(1,0).first().id,a.id);
        QCOMPARE(QApplication::clipboard()->text(),a.text);
        paste->trigger();
        QVERIFY(ClipboardPage(db.get()).findChild<QAction *>("clipboardPasteOnUse")->isChecked());
        select(tree,manual.id); QTest::keyClick(tree,Qt::Key_Return);
        QCOMPARE(hidden.size(),1); QCOMPARE(hidden.takeFirst().first().toBool(),true);
        QCOMPARE(db->clipboardItems(1,0).last().id,manual.id);
        QCOMPARE(QApplication::clipboard()->text(),manual.text);
    }

    void monitorToggleSelfCopyAndFailure() {
        ClipboardMonitor monitor(db.get()); QSignalSpy recorded(&monitor,&ClipboardMonitor::recorded); QSignalSpy failures(&monitor,&ClipboardMonitor::captureError);
        QCOMPARE(monitor.historyLimit(),500);
        QVERIFY(!monitor.enabled()); QApplication::clipboard()->setText("暂停时不记录"); QTest::qWait(60); QCOMPARE(recorded.size(),0);
        QVERIFY(monitor.setEnabled(true,&error)); QApplication::clipboard()->setText("监听正常"); QTRY_COMPARE(recorded.size(),1);
        auto entry=db->clipboardItems(1,0).first(); QVERIFY(monitor.copyItem(entry.id,&error)); QTest::qWait(80); QCOMPARE(recorded.size(),1);
        QCOMPARE(QApplication::clipboard()->text(),QString("监听正常")); QCOMPARE(db->clipboardItems(1,0).size(),1);
        QVERIFY(monitor.setEnabled(false,&error)); QApplication::clipboard()->setText("不进入历史"); QTest::qWait(60); QCOMPARE(recorded.size(),1);
        QVERIFY(monitor.setEnabled(true,&error));
        auto *secret=new QMimeData; secret->setText("excluded synthetic test"); secret->setData("application/x-qt-windows-mime;value=\"ExcludeClipboardContentFromMonitorProcessing\"","1");
        QApplication::clipboard()->setMimeData(secret); QTest::qWait(70); QCOMPARE(recorded.size(),1);
        QVERIFY(sql("CREATE TRIGGER fail_monitor BEFORE INSERT ON clipboard_items BEGIN SELECT RAISE(ABORT,'test write failure'); END"));
        QApplication::clipboard()->setText("保存失败反馈"); QTRY_COMPARE(failures.size(),1); QCOMPARE(db->clipboardItems(1,0).size(),1);
        QVERIFY(!monitor.copyItem(99999,&error));
        QVERIFY(monitor.setEnabled(false,&error)); ClipboardMonitor reopened(db.get()); QVERIFY(!reopened.enabled());
    }

    void settingsMenuPersistsMonitoringAndLimit() {
        ClipboardPage page(db.get());
        page.resize(900, 650); page.show();
        auto *settings = page.findChild<QPushButton *>("clipboardSettings");
        auto *listening = page.findChild<QAction *>("clipboardListening");
        auto *create = page.findChild<QPushButton *>("clipboardNewItem");
        QVERIFY(settings && listening && create);
        QVERIFY(settings->isVisible());
        QCOMPARE(settings->geometry().top(), create->geometry().top());
        QCOMPARE(settings->parentWidget()->width() - settings->geometry().right() - 1, 24);
        for (auto *button : settings->parentWidget()->findChildren<QPushButton *>())
            QVERIFY(button->text() != QStringLiteral("复制并收起"));
        auto *menu = settings->menu();
        QVERIFY(menu && menu->actions().first() == listening);
        QVERIFY(!listening->isChecked());
        QTimer::singleShot(0, menu, [=] {
            menu->setActiveAction(listening);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        settings->setFocus(); QTest::keyClick(settings, Qt::Key_Space);
        QTRY_COMPARE(db->setting("clipboard.monitor"), "true");
        {
            ClipboardPage restored(db.get());
            QVERIFY(restored.findChild<QAction *>("clipboardListening")->isChecked());
        }
        QTimer::singleShot(0, menu, [=] {
            QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(listening).center());
        });
        settings->click();
        QTRY_COMPARE(db->setting("clipboard.monitor"), "false");
        QTimer::singleShot(0, menu, [&] {
            menu->setActiveAction(menu->actions().last());
            QTimer::singleShot(0, &page, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                auto *limit = dialog->findChild<QSpinBox *>();
                auto *buttons = dialog->findChild<QDialogButtonBox *>();
                if (!limit || !buttons) { dialog->reject(); return; }
                limit->setValue(700);
                buttons->button(QDialogButtonBox::Save)->click();
            });
            QTest::keyClick(menu, Qt::Key_Return);
        });
        settings->click();
        QTRY_COMPARE(db->setting("clipboard.limit"), "700");
    }

    void editorPreservesContentAndProtectsDrafts_data() {
        QTest::addColumn<bool>("withHtml");
        QTest::newRow("plain") << false;
        QTest::newRow("html-wrapped-text") << true;
    }

    void editorPreservesContentAndProtectsDrafts() {
        QFETCH(bool, withHtml);
        auto entry=item("line one\r\nline two\r\n");
        if (withHtml) {
            QMimeData mime; mime.setText(entry.text); mime.setHtml("<div>line one<br>line two<br></div>");
            QVERIFY(ClipboardContent::read(&mime,&entry,&error));
        }
        QVERIFY(db->saveClipboardItem(&entry,&error));
        ClipboardPage page(db.get()); page.resize(900,650); page.show();
        auto *items=page.findChild<QTreeWidget *>("clipboardItems"); select(items,entry.id);
        bool saved=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=page.findChild<QDialog *>("clipboardEditor"); if (!dialog) return;
            dialog->findChild<QLineEdit *>("clipboardItemTitle")->setText("只改标题");
            saveEditor(dialog); saved=dialog->isVisible(); dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click(); QVERIFY(saved);
        QCOMPARE(db->clipboardItem(entry.id).payload,entry.payload); QCOMPARE(db->clipboardItem(entry.id).text,entry.text);
        bool protectedDraft=false, failedSavePreserved=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=page.findChild<QDialog *>("clipboardEditor"); if (!dialog) return;
            auto *body=dialog->findChild<QPlainTextEdit *>("clipboardItemBody"); body->setPlainText("draft to preserve");
            QTimer::singleShot(0,[&] { auto *message=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); if (message) message->button(QMessageBox::Cancel)->click(); });
            dialog->reject(); protectedDraft=dialog->isVisible() && body->toPlainText()=="draft to preserve";
            sql("CREATE TRIGGER fail_edit BEFORE UPDATE ON clipboard_items BEGIN SELECT RAISE(ABORT,'test save failure'); END");
            saveEditor(dialog);
            failedSavePreserved=dialog->isVisible() && body->toPlainText()=="draft to preserve" && dialog->findChild<QToolButton *>("clipboardEditorError")->text()==QStringLiteral("!");
            sql("DROP TRIGGER fail_edit");
            QTimer::singleShot(0,[&] { auto *message=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); if (message) message->button(QMessageBox::Discard)->click(); });
            dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click(); QVERIFY(protectedDraft); QVERIFY(failedSavePreserved);
        QCOMPARE(db->clipboardItem(entry.id).payload,entry.payload);

        bool writable=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=page.findChild<QDialog *>("clipboardEditor");
            auto *body=dialog->findChild<QPlainTextEdit *>("clipboardItemBody");
            writable=!body->isReadOnly();
            body->setPlainText("  edited\nline two"); saveEditor(dialog); dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click(); QVERIFY(writable);
        QCOMPARE(db->clipboardItems(1,0).size(),1);
        const auto updated=db->clipboardItem(entry.id);
        QCOMPARE(updated.createdAt,entry.createdAt);
        QCOMPARE(updated.title,QString("只改标题"));
        QCOMPARE(updated.kind,QString("text"));
        ClipboardMonitor monitor(db.get()); QVERIFY(monitor.copyItem(entry.id,&error));
        QCOMPARE(QApplication::clipboard()->text(),QString("  edited\nline two"));
        QVERIFY(!QApplication::clipboard()->mimeData()->hasHtml());
    }

    void attachmentEditorKeepsOriginalPayload() {
        QMimeData imageMime, fileMime;
        QImage image(8,8,QImage::Format_RGB32); image.fill(Qt::green);
        imageMime.setImageData(image); imageMime.setText("caption");
        fileMime.setUrls({QUrl::fromLocalFile("C:/fixture.txt")});
        for (const auto *mime : {&imageMime,&fileMime}) {
            AppDatabase::ClipboardItem entry;
            QVERIFY(ClipboardContent::read(mime,&entry,&error));
            QVERIFY(db->saveClipboardItem(&entry,&error));
            ClipboardPage page(db.get()); page.show();
            select(page.findChild<QTreeWidget *>("clipboardItems"),entry.id);
            auto *picture = page.findChild<QLabel *>("clipboardImage");
            QVERIFY(picture);
            QCOMPARE(picture->isVisible(), entry.kind == "image");
            if (entry.kind == "image") QCOMPARE(picture->pixmap().size(), image.size());
            bool readOnly=false;
            QTimer::singleShot(0,&page,[&] {
                auto *dialog=page.findChild<QDialog *>("clipboardEditor");
                readOnly=dialog->findChild<QPlainTextEdit *>("clipboardItemBody")->isReadOnly();
                dialog->findChild<QLineEdit *>("clipboardItemTitle")->setText("retained");
                saveEditor(dialog); dialog->reject();
            });
            page.findChild<QPushButton *>("clipboardEditItem")->click();
            QVERIFY(readOnly);
            const auto saved=db->clipboardItem(entry.id);
            QCOMPARE(saved.title,QString("retained"));
            QCOMPARE(saved.payload,entry.payload);
        }
    }

    void dragTransfersAndRollback() {
        int folder=0,other=0,tab=0,target=0;
        QVERIFY(db->addClipboardFolder(1,"A",&folder,&error));
        QVERIFY(db->addClipboardFolder(1,"B",&other,&error));
        QVERIFY(db->addClipboardTab("第二页",&tab,&error));
        QVERIFY(db->addClipboardFolder(tab,"跨页文件夹",&target,&error));
        auto a=item("Alpha",1,folder),b=item("Beta",1,folder),c=item("Gamma",1,other);
        QVERIFY(db->saveClipboardItem(&a,&error)); QVERIFY(db->saveClipboardItem(&b,&error)); QVERIFY(db->saveClipboardItem(&c,&error));
        ClipboardPage page(db.get()); page.resize(900,650); page.show();
        auto *tree=static_cast<SiblingOrderTree *>(page.findChild<QTreeWidget *>("clipboardItems"));
        QCoreApplication::processEvents();
        select(tree,a.id); node(tree,b.id)->setSelected(true); node(tree,other,true)->setExpanded(false);
        QVERIFY(sql("CREATE TRIGGER fail_move BEFORE UPDATE OF folder_id ON clipboard_items WHEN OLD.text='Beta' BEGIN SELECT RAISE(ABORT,'move blocked'); END"));
        QVERIFY(!tree->dropSelectionAt(tree->visualItemRect(node(tree,other,true)).center()));
        QCOMPARE(db->clipboardItem(a.id).folderId,folder); QCOMPARE(db->clipboardItem(b.id).folderId,folder);
        QCOMPARE(node(tree,a.id)->parent(),node(tree,folder,true)); QCOMPARE(tree->selectedItems().size(),2);
        QVERIFY(sql("DROP TRIGGER fail_move"));
        QVERIFY(tree->dropSelectionAt(tree->visualItemRect(node(tree,other,true)).center()));
        QCOMPARE(db->clipboardItem(a.id).folderId,other); QCOMPARE(db->clipboardItem(b.id).folderId,other);
        QVERIFY(node(tree,other,true)->isExpanded()); QCOMPARE(tree->selectedItems().size(),2);
        const auto moved=db->clipboardItems(1,other); QCOMPARE(moved.at(1).id,a.id); QCOMPARE(moved.at(2).id,b.id);
        QVERIFY(tree->dropSelectionAt(QPoint(tree->viewport()->width()/2,tree->viewport()->height()-4)));
        QCOMPARE(db->clipboardItems(1,0).size(),2); QVERIFY(!node(tree,a.id)->parent());
        select(tree,a.id);
        node(tree,other,true)->setExpanded(true);
        QCoreApplication::processEvents();
        QCOMPARE(tree->itemAt(tree->visualItemRect(node(tree,c.id)).center()),node(tree,c.id));
        QVERIFY(tree->dropSelectionAt(tree->visualItemRect(node(tree,c.id)).center()));
        QCOMPARE(db->clipboardItem(a.id).folderId,other);
        // Same-container leaf drops retain the existing sorting semantics.
        QVERIFY(tree->dropSelectionAt(tree->visualItemRect(node(tree,c.id)).topLeft()+QPoint(30,2)));
        QCOMPARE(db->clipboardItems(1,other).first().id,a.id);
        select(tree,folder,true); QVERIFY(!tree->canTransferSelectionTo(node(tree,other,true)));
        select(tree,a.id);
        QTreeWidgetItem destination;
        destination.setData(0,Qt::UserRole+4,true); destination.setData(0,Qt::UserRole+2,tab);
        QVERIFY(tree->transferSelectionTo(&destination));
        QCOMPARE(db->clipboardItem(a.id).tabId,tab); QCOMPARE(db->clipboardItem(a.id).folderId,0);
        QCoreApplication::processEvents();
        QVERIFY(tree->dropSelectionAt(tree->visualItemRect(node(tree,target,true)).center()));
        QCOMPARE(db->clipboardItem(a.id).tabId,tab); QCOMPARE(db->clipboardItem(a.id).folderId,target);
        QCOMPARE(node(tree,a.id)->parent(),node(tree,target,true));
        auto *search=page.findChild<QLineEdit *>("clipboardSearch"); search->setText("Alpha");
        QTRY_VERIFY(!tree->dragEnabled()); QVERIFY(!tree->canTransferSelectionTo(node(tree,target,true)));
        AppDatabase reopened; QVERIFY(reopened.open(&error)); QCOMPARE(reopened.clipboardItem(a.id).folderId,target);
    }

    void deletionConfirmationByTab_data() {
        QTest::addColumn<bool>("history");
        QTest::addColumn<bool>("inFolder");
        QTest::addColumn<bool>("filtered");
        QTest::addColumn<bool>("contextMenu");
        // 0: approve, 1: cancel, 2: Esc, 3: close, 4: Enter (default cancel).
        QTest::addColumn<int>("response");
        QTest::newRow("history-manual-and-automatic") << true << false << false << false << 0;
        QTest::newRow("history-folder-filtered-menu") << true << true << true << true << 0;
        QTest::newRow("custom-single-confirm") << false << false << false << false << 0;
        QTest::newRow("custom-folder-filtered-menu") << false << true << true << true << 0;
        QTest::newRow("custom-cancel") << false << false << false << false << 1;
        QTest::newRow("custom-folder-cancel") << false << true << false << false << 1;
        QTest::newRow("custom-escape") << false << false << true << true << 2;
        QTest::newRow("custom-close") << false << false << false << false << 3;
        QTest::newRow("custom-enter-default-cancels") << false << false << false << false << 4;
    }

    void deletionConfirmationByTab() {
        QFETCH(bool,history); QFETCH(bool,inFolder); QFETCH(bool,filtered);
        QFETCH(bool,contextMenu); QFETCH(int,response);
        const QString customName=QStringLiteral("<b>保存的命令 & 提示词 %2</b>");
        int custom=0,folder=0; QVERIFY(db->addClipboardTab(customName,&custom,&error));
        // History can be dragged away from index zero; policy must follow identity.
        QVERIFY(db->reorderClipboardTabs({custom,1},&error));
        const int target=history ? 1 : custom;
        if (inFolder) QVERIFY(db->addClipboardFolder(target,"文件夹",&folder,&error));
        auto a=item("待删除 alpha",target,folder),b=item("待删除 beta",target,folder);
        auto keep=item("同页保留",target,folder),elsewhere=item("其他页保留",history ? custom : 1);
        QVERIFY(db->saveClipboardItem(&a,&error));
        if (history && !inFolder) QVERIFY(db->captureClipboardItem(&b,500,&error));
        else QVERIFY(db->saveClipboardItem(&b,&error));
        QVERIFY(db->saveClipboardItem(&keep,&error)); QVERIFY(db->saveClipboardItem(&elsewhere,&error));
        QVERIFY(db->setSetting("clipboard.tab",QString::number(target),&error));
        ClipboardPage page(db.get()); page.resize(980,640); page.show();
        auto *tree=page.findChild<QTreeWidget *>("clipboardItems");
        if (filtered) {
            page.findChild<QLineEdit *>("clipboardSearch")->setText("待删除");
            QTRY_COMPARE(entryCount(tree),2);
        }
        select(tree,a.id); node(tree,b.id)->setSelected(true);
        QCOMPARE(tree->selectedItems().size(),2);
        int confirmations=0; bool menuSeen=false,labelsOk=true,defaultsOk=true,unchangedBeforeConfirm=true;
        int incomingId=0;
        QTimer responder; responder.setInterval(10);
        connect(&responder,&QTimer::timeout,&page,[&] {
            if (auto *menu=qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                menuSeen=true;
                labelsOk &= menu->actions().last()->text()==(history ? QStringLiteral("删除") : QStringLiteral("删除…"));
                QTest::keyClick(menu,Qt::Key_End); QTest::keyClick(menu,Qt::Key_Return); return;
            }
            auto *message=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); if (!message) return;
            responder.stop();
            ++confirmations;
            unchangedBeforeConfirm &= db->clipboardItem(a.id).id==a.id && db->clipboardItem(b.id).id==b.id;
            defaultsOk &= message->defaultButton()==message->button(QMessageBox::No)
                && message->escapeButton()==message->button(QMessageBox::No) && message->textFormat()==Qt::PlainText;
            labelsOk &= message->text().contains(customName) && message->text().contains("2 条")
                && message->button(QMessageBox::No)->text()=="取消"
                && message->button(QMessageBox::Yes)->text()=="确认删除";
            if (!history && response==0 && !inFolder && !contextMenu) {
                TestSupport::capture(*message, "delete-single-confirm");
                // A real monitoring event during the modal must not broaden deletion.
                if (confirmations==1) {
                    auto *monitor=page.findChild<ClipboardMonitor *>(); monitor->setEnabled(true,&error);
                    QApplication::clipboard()->setText("确认期间新复制的内容"); QTest::qWait(250);
                    const auto arrivals=db->clipboardItems(1,0);
                    for (const auto &entry:arrivals) if (entry.text=="确认期间新复制的内容") incomingId=entry.id;
                }
            }
            responder.start();
            if (history || confirmations>1 || response==1)
                message->button(QMessageBox::No)->click();
            else if (response==2) QTest::keyClick(message,Qt::Key_Escape);
            else if (response==3) message->close();
            else if (response==4) QTest::keyClick(message,Qt::Key_Return);
            else message->button(QMessageBox::Yes)->click();
        });
        responder.start();
        if (contextMenu) {
            const auto point=tree->visualItemRect(node(tree,a.id)).center();
            QVERIFY(QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,point)));
        } else page.findChild<QPushButton *>("clipboardDeleteItems")->click();
        responder.stop();
        QCOMPARE(confirmations,history ? 0 : 1);
        QCOMPARE(menuSeen,contextMenu); QVERIFY(labelsOk); QVERIFY(defaultsOk); QVERIFY(unchangedBeforeConfirm);
        const bool deleted=history || response==0;
        QCOMPARE(db->clipboardItem(a.id).id,deleted ? 0 : a.id); QCOMPARE(db->clipboardItem(b.id).id,deleted ? 0 : b.id);
        QCOMPARE(db->clipboardItem(keep.id).text,keep.text); QCOMPARE(db->clipboardItem(elsewhere.id).text,elsewhere.text);
        if (!history && response==0 && !inFolder && !contextMenu) {
            QVERIFY(incomingId>0); QCOMPARE(db->clipboardItem(incomingId).text,QString("确认期间新复制的内容"));
        }
        if (inFolder) QCOMPARE(db->clipboardFolders(target).size(),1);
        AppDatabase reopened; QVERIFY(reopened.open(&error)); QCOMPARE(reopened.clipboardItem(a.id).id,deleted ? 0 : a.id);
    }

    void deletionFailureRollsBackWholeSelection() {
        auto a=item("删除失败 alpha"),b=item("删除失败 beta");
        QVERIFY(db->saveClipboardItem(&a,&error)); QVERIFY(db->saveClipboardItem(&b,&error));
        ClipboardPage page(db.get()); page.show(); auto *tree=page.findChild<QTreeWidget *>("clipboardItems");
        select(tree,a.id); node(tree,b.id)->setSelected(true);
        QVERIFY(sql(QString("CREATE TRIGGER fail_delete BEFORE DELETE ON clipboard_items WHEN OLD.id=%1 BEGIN SELECT RAISE(ABORT,'test delete failure'); END").arg(b.id)));
        page.findChild<QPushButton *>("clipboardDeleteItems")->click();
        QCOMPARE(db->clipboardItem(a.id).text,a.text); QCOMPARE(db->clipboardItem(b.id).text,b.text);
        QCOMPARE(entryCount(tree),2); QVERIFY(page.findChild<QLabel *>("clipboardStatus")->isVisible());
        QVERIFY(page.findChild<QLabel *>("clipboardStatus")->text().contains("test delete failure"));
        tree->clearSelection(); QVERIFY(!page.findChild<QPushButton *>("clipboardDeleteItems")->isEnabled());
    }

    void clipboardTextLayoutAndScrolling() {
        QVERIFY(db->setSetting("global_shortcut_enabled", "false"));
        QString text = QStringLiteral(
            "Ordinary English words with spaces wrap at the available widget width "
            "without changing the source. ").repeated(10);
        for (int i = 0; i < 70; ++i) {
            text += QStringLiteral("\n第 %1 行：中英文混排 English text，验证二十点正文的换行与滚动。").arg(i + 1);
        }
        auto entry = item(text);
        QVERIFY(db->saveClipboardItem(&entry, &error));
        MainWindow window;
        QVERIFY(window.ready());
        window.resize(1180, 760);
        window.show();
        auto *page = window.findChild<ClipboardPage *>();
        QVERIFY(page);
        QPushButton *nav = nullptr;
        for (auto *candidate : window.findChildren<QPushButton *>("navButton")) {
            if (candidate->text() == QStringLiteral("剪贴板")) nav = candidate;
        }
        QVERIFY(nav);
        nav->click();
        auto *items = page->findChild<QTreeWidget *>("clipboardItems");
        select(items, entry.id);
        auto *split = page->findChild<QSplitter *>("workspaceSplit");
        auto *preview = page->findChild<QPlainTextEdit *>("clipboardPreview");
        QVERIFY(items && split && preview);
        QCOMPARE(window.size(), QSize(1180, 760));
        QTRY_VERIFY(page->width() >= 900);
        QTRY_COMPARE(split->orientation(), Qt::Horizontal);
        QCOMPARE(node(items, entry.id)->text(0), entry.text.simplified().left(100));
        QVERIFY(!items->wordWrap());
        QCOMPARE(items->textElideMode(), Qt::ElideRight);
        QCOMPARE(preview->font().pointSizeF(), 20.0);
        QCOMPARE(preview->toPlainText(), text);
        QCOMPARE(preview->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QTRY_VERIFY(preview->document()->firstBlock().layout()->lineCount() > 1);
        QTRY_VERIFY(preview->verticalScrollBar()->maximum() > 0);
        QTRY_COMPARE(preview->horizontalScrollBar()->maximum(), 0);
        preview->verticalScrollBar()->setValue(preview->verticalScrollBar()->maximum());
        QCOMPARE(preview->verticalScrollBar()->value(), preview->verticalScrollBar()->maximum());

        window.resize(980, 640);
        QTRY_VERIFY(page->width() < 900);
        QTRY_COMPARE(split->orientation(), Qt::Vertical);
        QCOMPARE(items->currentItem(), node(items, entry.id));
        QCOMPARE(preview->font().pointSizeF(), 20.0);
        QCOMPARE(preview->toPlainText(), text);
        // QPlainTextDocumentLayout builds block layouts lazily in offscreen resize tests.
        QCOMPARE(preview->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QTRY_VERIFY(preview->verticalScrollBar()->maximum() > 0);
        QTRY_COMPARE(preview->horizontalScrollBar()->maximum(), 0);
        preview->verticalScrollBar()->setValue(preview->verticalScrollBar()->maximum());
        QCOMPARE(preview->verticalScrollBar()->value(), preview->verticalScrollBar()->maximum());
    }

    void clipboardEditorRoundTripAndLongLineFallback() {
        UiTheme::install(*qApp);
        QString text = QStringLiteral(
            "A normal long English paragraph contains spaces and wraps "
            "instead of requiring horizontal scrolling. ").repeated(9);
        for (int i = 0; i < 64; ++i) text += QStringLiteral("\n编辑往返 %1：中文与 English 正文保持一致。").arg(i + 1);
        const auto ordinaryLayout = [](QPlainTextEdit *editor, const QString &expected) {
            return QTest::qWaitFor([editor, &expected] {
                return editor->font().pointSizeF() == 20.0 && editor->toPlainText() == expected
                    && editor->lineWrapMode() == QPlainTextEdit::WidgetWidth
                    && editor->document()->firstBlock().layout()->lineCount() > 1
                    && editor->verticalScrollBar()->maximum() > 0
                    && editor->horizontalScrollBar()->maximum() == 0;
            }, 3000);
        };
        ClipboardPage page(db.get());
        page.resize(900, 650);
        page.show();
        auto *items = page.findChild<QTreeWidget *>("clipboardItems");
        QVERIFY(items);
        bool createSeen = false, createLayoutOk = false;
        int createdId = 0;
        QTimer::singleShot(0, &page, [&] {
            auto *dialog = page.findChild<QDialog *>("clipboardEditor");
            if (!dialog) return;
            auto *body = dialog->findChild<QPlainTextEdit *>("clipboardItemBody");
            if (!body) { dialog->reject(); return; }
            body->setPlainText(text);
            dialog->resize(dialog->minimumSize());
            createLayoutOk = ordinaryLayout(body, text);
            saveEditor(dialog);
            const auto entries = db->clipboardItems(1, 0);
            if (entries.size() == 1) createdId = entries.first().id;
            createSeen = createdId > 0 && db->clipboardItem(createdId).text == text
                && dialog->findChild<QToolButton *>("clipboardEditorError")->text() == QStringLiteral("✓");
            dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardNewItem")->click();
        QVERIFY(createSeen);
        QVERIFY(createLayoutOk);
        QVERIFY(createdId > 0);
        QCOMPARE(db->clipboardItem(createdId).text, text);
        select(items, createdId);
        QCOMPARE(page.findChild<QPlainTextEdit *>("clipboardPreview")->toPlainText(), text);
        QCOMPARE(page.findChild<QPlainTextEdit *>("clipboardPreview")->font().pointSizeF(), 20.0);

        const QString editedText = text + QStringLiteral("\n保存后的追加内容。");
        bool editSeen = false, editLayoutOk = false;
        QTimer::singleShot(0, &page, [&] {
            auto *dialog = page.findChild<QDialog *>("clipboardEditor");
            if (!dialog) return;
            auto *body = dialog->findChild<QPlainTextEdit *>("clipboardItemBody");
            if (!body) { dialog->reject(); return; }
            editLayoutOk = ordinaryLayout(body, text);
            body->setPlainText(editedText);
            editLayoutOk = editLayoutOk && ordinaryLayout(body, editedText);
            saveEditor(dialog);
            editSeen = dialog->findChild<QToolButton *>("clipboardEditorError")->text() == QStringLiteral("✓")
                && db->clipboardItem(createdId).text == editedText;
            dialog->reject();
        });
        page.findChild<QPushButton *>("clipboardEditItem")->click();
        QVERIFY(editSeen);
        QVERIFY(editLayoutOk);
        QCOMPARE(db->clipboardItem(createdId).text, editedText);

        const QString extremeText(TextLayoutGuard::longLine + 1, QLatin1Char('x'));
        auto extreme = item(extremeText);
        QVERIFY(db->saveClipboardItem(&extreme, &error));
        ClipboardPage rebuilt(db.get());
        rebuilt.resize(560, 500);
        rebuilt.show();
        auto *rebuiltItems = rebuilt.findChild<QTreeWidget *>("clipboardItems");
        select(rebuiltItems, createdId);
        auto *rebuiltPreview = rebuilt.findChild<QPlainTextEdit *>("clipboardPreview");
        QCOMPARE(rebuiltPreview->font().pointSizeF(), 20.0);
        QCOMPARE(rebuiltPreview->toPlainText(), editedText);
        QCOMPARE(rebuiltPreview->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QTRY_VERIFY(rebuiltPreview->document()->firstBlock().layout()->lineCount() > 1);
        QTRY_VERIFY(rebuiltPreview->verticalScrollBar()->maximum() > 0);
        QTRY_COMPARE(rebuiltPreview->horizontalScrollBar()->maximum(), 0);
        rebuiltPreview->verticalScrollBar()->setValue(rebuiltPreview->verticalScrollBar()->maximum());
        QCOMPARE(rebuiltPreview->verticalScrollBar()->value(), rebuiltPreview->verticalScrollBar()->maximum());

        bool reopenedEditorOk = false;
        QTimer::singleShot(0, &rebuilt, [&] {
            auto *dialog = rebuilt.findChild<QDialog *>("clipboardEditor");
            if (!dialog) return;
            auto *body = dialog->findChild<QPlainTextEdit *>("clipboardItemBody");
            reopenedEditorOk = body && ordinaryLayout(body, editedText);
            dialog->reject();
        });
        rebuilt.findChild<QPushButton *>("clipboardEditItem")->click();
        QVERIFY(reopenedEditorOk);

        select(rebuiltItems, extreme.id);
        QCOMPARE(rebuiltPreview->font().pointSizeF(), 20.0);
        QCOMPARE(rebuiltPreview->toPlainText(), extremeText);
        QCOMPARE(rebuiltPreview->document()->blockCount(), 1);
        QCOMPARE(rebuiltPreview->lineWrapMode(), QPlainTextEdit::NoWrap);
        QTRY_VERIFY(rebuiltPreview->horizontalScrollBar()->maximum() > 0);
        rebuiltPreview->horizontalScrollBar()->setValue(rebuiltPreview->horizontalScrollBar()->maximum());
        QCOMPARE(rebuiltPreview->horizontalScrollBar()->value(), rebuiltPreview->horizontalScrollBar()->maximum());

        bool extremeEditorOk = false;
        QTimer::singleShot(0, &rebuilt, [&] {
            auto *dialog = rebuilt.findChild<QDialog *>("clipboardEditor");
            if (!dialog) return;
            auto *body = dialog->findChild<QPlainTextEdit *>("clipboardItemBody");
            extremeEditorOk = body && QTest::qWaitFor([body, &extremeText] {
                return body->font().pointSizeF() == 20.0 && body->toPlainText() == extremeText
                    && body->document()->blockCount() == 1
                    && body->lineWrapMode() == QPlainTextEdit::NoWrap
                    && body->horizontalScrollBar()->maximum() > 0;
            }, 3000);
            dialog->reject();
        });
        rebuilt.findChild<QPushButton *>("clipboardEditItem")->click();
        QVERIFY(extremeEditorOk);
        QCOMPARE(db->clipboardItem(extreme.id).text, extremeText);
    }

    void pageAndMainWindowIntegration() {
        QVERIFY(db->setSetting("global_shortcut_enabled","false"));
        int tab=0,folder=0,folder2=0; QVERIFY(db->addClipboardTab("开发素材",&tab,&error)); QVERIFY(db->addClipboardFolder(tab,"提示词",&folder,&error)); QVERIFY(db->addClipboardFolder(tab,"命令",&folder2,&error));
        auto a=item("请梳理这个模块的职责与交互边界。\n保留已有数据，给出清晰的验证步骤。",tab,folder);
        auto b=item("git status --short",tab,folder); auto c=item("复制后在目标应用中手动粘贴。",tab,folder);
        auto root=item("临时复制的内容直接显示在标签页顶层",tab);
        a.title="模块开发提示词"; b.title="检查工作区"; c.title="操作说明";
        QVERIFY(db->saveClipboardItem(&a,&error)); QVERIFY(db->saveClipboardItem(&b,&error)); QVERIFY(db->saveClipboardItem(&c,&error));
        QVERIFY(db->saveClipboardItem(&root,&error));
        MainWindow window; QVERIFY(window.ready()); window.show();
        auto *page=window.findChild<ClipboardPage *>(); QVERIFY(page);
        auto *stack=window.findChild<QStackedWidget *>("pageStack"); QCOMPARE(stack->count(),5);
        QVERIFY(stack->widget(workspacePageIndex(WorkspacePage::Clipboard))->isAncestorOf(page));
        QPushButton *nav=nullptr;
        for (auto *button : window.findChildren<QPushButton *>("navButton")) if (button->text()=="剪贴板") nav=button;
        QVERIFY(nav); QTest::mouseClick(nav,Qt::LeftButton); QVERIFY(stack->currentWidget()->isAncestorOf(page));
        auto *emptyHint=page->findChild<QLabel *>(QStringLiteral("emptyViewHint"));
        QVERIFY(emptyHint && emptyHint->isVisibleTo(page));
        QVERIFY(emptyHint->text().contains(QStringLiteral("开启监听")));
        QVERIFY(emptyHint->testAttribute(Qt::WA_TransparentForMouseEvents));
        QVERIFY(!page->findChild<QLabel *>("clipboardStatus")->isVisible());
        QVERIFY(!page->findChild<QWidget *>("clipboardFolders"));
        TestSupport::capture(window, "clipboard-empty");
        auto *tabs=page->findChild<QTabBar *>("clipboardTabs");
        QVERIFY(!tabs->tabIcon(0).isNull()); QVERIFY(tabs->tabIcon(1).isNull());
        QVERIFY(tabs->tabToolTip(0).contains(QStringLiteral("自动收纳")));
        QVERIFY(!page->findChild<QPushButton *>("clipboardMoveItems"));
        QVERIFY(!page->findChild<QWidget *>("clipboardSearchScope"));
        tabs->setCurrentIndex(1);
        auto *items=page->findChild<QTreeWidget *>("clipboardItems"); QVERIFY(items);
        QCOMPARE(entryCount(items),4); QCOMPARE(items->topLevelItemCount(),3);
        QCOMPARE(node(items,a.id)->parent(),node(items,folder,true)); QVERIFY(!node(items,root.id)->parent());
        QCOMPARE(node(items,a.id)->text(0),a.title); QCOMPARE(node(items,root.id)->text(0),root.text);
        select(items,a.id);
        QCOMPARE(page->findChild<QPlainTextEdit *>("clipboardPreview")->toPlainText(),a.text);
        items->setFocus(); QTest::keyClick(items,Qt::Key_Down,Qt::ControlModifier); QCOMPARE(db->clipboardItems(tab,folder).at(1).id,a.id);
        select(items,folder,true); QTest::keyClick(items,Qt::Key_Down,Qt::ControlModifier); QCOMPARE(db->clipboardFolders(tab).at(1).id,folder);
        tabs->moveTab(1,0); QCOMPARE(db->clipboardTabs().first().id,tab); QCOMPARE(tabs->tabData(tabs->currentIndex()).toInt(),tab);
        auto *search=page->findChild<QLineEdit *>("clipboardSearch"); search->setText("git status"); QTRY_COMPARE(entryCount(items),1);
        const auto before=db->clipboardItems(tab,folder); items->setFocus(); QTest::keyClick(items,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(db->clipboardItems(tab,folder).first().id,before.first().id);
        search->clear(); QTRY_COMPARE(entryCount(items),4);
        node(items,folder,true)->setExpanded(false);
        search->setText("提示词"); QTRY_COMPARE(entryCount(items),3); QVERIFY(node(items,folder,true)->isExpanded());
        search->clear(); QTRY_COMPARE(entryCount(items),4); QVERIFY(!node(items,folder,true)->isExpanded());
        ClipboardPage restored(db.get());
        auto *restoredTree=restored.findChild<QTreeWidget *>("clipboardItems");
        QVERIFY(node(restoredTree,folder,true)); QVERIFY(!node(restoredTree,folder,true)->isExpanded());
        select(items,folder,true); items->setFocus(); QSignalSpy folderCopy(page,&ClipboardPage::hideRequested);
        QTest::keyClick(items,Qt::Key_Return); QVERIFY(node(items,folder,true)->isExpanded()); QCOMPARE(folderCopy.size(),0);
        select(items,a.id);
        // Sorting failure preserves the displayed sibling order and data.
        const int originalFirst=node(items,folder,true)->child(0)->data(0,Qt::UserRole).toInt();
        QVERIFY(sql("CREATE TRIGGER fail_tree_order BEFORE UPDATE OF position ON clipboard_items BEGIN SELECT RAISE(ABORT,'test ordering failure'); END"));
        QTest::keyClick(items,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(node(items,folder,true)->child(0)->data(0,Qt::UserRole).toInt(),originalFirst);
        QCOMPARE(db->clipboardItems(tab,folder).first().id,originalFirst);
        QVERIFY(sql("DROP TRIGGER fail_tree_order"));
        // A successful monitoring toggle clears the transient error, without status copy.
        auto *listening=window.findChild<QAction *>("clipboardListening"); QVERIFY(listening); listening->setChecked(true); listening->setChecked(false);
        QVERIFY(!page->findChild<QLabel *>("clipboardStatus")->isVisible());
        auto *split = page->findChild<QSplitter *>("workspaceSplit");
        auto *preview = page->findChild<QPlainTextEdit *>("clipboardPreview");
        auto *density = window.findChild<QComboBox *>("appearanceLayout");
        auto *sidebarToggle = window.findChild<QPushButton *>("sidebarToggle");
        QVERIFY(split && preview && density && sidebarToggle);
        QCOMPARE(split->orientation(), Qt::Horizontal);
        QVERIFY(split->sizes().at(1) > split->width() / 4);
        QCOMPARE(items->font().pointSizeF(), 11.0);
        QCOMPARE(preview->font().pointSizeF(), 20.0);
        const auto *current = items->currentItem();
        QVERIFY(current);
        const int standardHeight = items->visualItemRect(current).height();
        QVERIFY(standardHeight >= QFontMetrics(items->font()).lineSpacing());
        TestSupport::capture(window, "clipboard-desktop");
        window.resize(1020, 640);
        QTRY_COMPARE(split->orientation(), Qt::Vertical);
        TestSupport::capture(window, "clipboard-compact");

        // The same window width straddles the preview breakpoint when the sidebar changes width.
        const int navHeight = nav->height();
        QTest::mouseClick(sidebarToggle, Qt::LeftButton);
        QTRY_COMPARE(split->orientation(), Qt::Horizontal);
        QCOMPARE(items->currentItem(), current);
        QCOMPARE(preview->toPlainText(), a.text);
        QVERIFY(nav->isChecked() && nav->text().isEmpty());
        QCOMPARE(nav->height(), navHeight);
        QCOMPARE(nav->accessibleName(), QStringLiteral("剪贴板"));
        QCOMPARE(sidebarToggle->accessibleName(), QStringLiteral("展开侧边栏"));

        QTest::mouseClick(sidebarToggle, Qt::LeftButton);
        QTRY_COMPARE(split->orientation(), Qt::Vertical);
        QCOMPARE(nav->height(), navHeight);
        QCOMPARE(nav->text(), QStringLiteral("剪贴板"));
        QCOMPARE(sidebarToggle->accessibleName(), QStringLiteral("收起侧边栏"));
        density->setCurrentIndex(density->findData("compact"));
        QTRY_VERIFY(items->visualItemRect(current).height() < standardHeight);
        const int compactHeight = items->visualItemRect(current).height();
        QVERIFY(compactHeight >= QFontMetrics(items->font()).lineSpacing());
        QCOMPARE(items->font().pointSizeF(), 10.0);
        QCOMPARE(preview->font().pointSizeF(), 20.0);
        QVERIFY(preview->isVisible());
        QCOMPARE(preview->toPlainText(), a.text);
        QCOMPARE(items->currentItem(), current);
        if (qEnvironmentVariableIsSet("ORCHESTRATE_CLIPBOARD_LAYOUT_REVIEW")) {
            qInfo() << "Clipboard layout: list point size" << items->font().pointSizeF()
                << "preview point size" << page->findChild<QPlainTextEdit *>("clipboardPreview")->font().pointSizeF()
                << "row height" << items->visualItemRect(items->currentItem()).height()
                << "tab height" << tabs->tabRect(tabs->currentIndex()).height();
        }
        QSignalSpy hidden(page,&ClipboardPage::hideRequested);
        items->scrollToItem(items->currentItem()); QCoreApplication::processEvents();
        QTest::mouseClick(items->viewport(),Qt::LeftButton,Qt::NoModifier,items->visualItemRect(items->currentItem()).center());
        QTest::mouseDClick(items->viewport(),Qt::LeftButton,Qt::NoModifier,items->visualItemRect(items->currentItem()).center());
        QTRY_COMPARE(hidden.size(),1); QVERIFY(!window.isVisible()); QCOMPARE(QApplication::clipboard()->text(),a.text);
        window.showMainWindow();
        // New entry through the actual dialog and save handler.
        bool editorSeen=false;
        QTimer::singleShot(0,[&] {
            auto *dialog=window.findChild<QDialog *>("clipboardEditor"); if (!dialog) return;
            editorSeen=true; dialog->findChild<QLineEdit *>("clipboardItemTitle")->setText("手动创建");
            dialog->findChild<QPlainTextEdit *>("clipboardItemBody")->setPlainText("手动新建正文");
            saveEditor(dialog);
        });
        page->findChild<QPushButton *>("clipboardNewItem")->click(); QTRY_VERIFY(editorSeen);
        QCOMPARE(window.findChild<QPlainTextEdit *>("clipboardItemBody")->font().pointSizeF(), 20.0);
        QCOMPARE(window.findChild<QDialog *>("clipboardEditor")->findChild<QToolButton *>("clipboardEditorError")->text(),QStringLiteral("✓"));
        if (qEnvironmentVariableIsSet("ORCHESTRATE_CLIPBOARD_LAYOUT_REVIEW")) {
            QTest::qWait(30); window.grab().save(qApp->applicationDirPath()+"/artifacts/clipboard-editor.png");
            qInfo() << "Clipboard editor point size" << window.findChild<QPlainTextEdit *>("clipboardItemBody")->font().pointSizeF();
        }
        window.findChild<QDialog *>("clipboardEditor")->reject(); QCOMPARE(db->clipboardItems(tab,folder).size(),4);
        // Multi-selection uses the same destination handler as tab-header drops.
        select(items,a.id); node(items,b.id)->setSelected(true);
        QTreeWidgetItem history;
        history.setData(0,Qt::UserRole+4,true); history.setData(0,Qt::UserRole+2,1);
        auto *orderedTree=static_cast<SiblingOrderTree *>(items);
        QVERIFY(orderedTree->transferSelectionTo(&history)); QCOMPARE(db->clipboardItems(1,0).size(),2);
        QCOMPARE(tabs->tabData(tabs->currentIndex()).toInt(),1);
        for(int i=0;i<tabs->count();++i) if(tabs->tabData(i).toInt()==tab) tabs->setCurrentIndex(i);
        QCOMPARE(db->clipboardItem(a.id).text,a.text);
        QCOMPARE(entryCount(items),3);
        search->setText("git status"); QTRY_COMPARE(entryCount(items),0);
        for(int i=0;i<tabs->count();++i) if(tabs->tabData(i).toInt()==1) tabs->setCurrentIndex(i);
        QCOMPARE(entryCount(items),1); QVERIFY(node(items,b.id)); QVERIFY(!node(items,b.id)->parent());
        for(int i=0;i<tabs->count();++i) if(tabs->tabData(i).toInt()==tab) tabs->setCurrentIndex(i);
        QCOMPARE(entryCount(items),0);
        search->clear(); QTRY_COMPARE(entryCount(items),3); QVERIFY(items->dragEnabled());
        if (qEnvironmentVariableIsSet("ORCHESTRATE_CLIPBOARD_LAYOUT_REVIEW")) {
            for (const auto &name : {"常用命令", "待整理", "参考资料", "写作素材", "项目协作", "一个很长的中文标签页名称用于检查窄窗口省略与滚动"})
                QVERIFY(db->addClipboardTab(QString::fromUtf8(name),nullptr,&error));
            ClipboardPage overflow(db.get()); overflow.resize(764,608); overflow.show();
            auto *overflowTabs=overflow.findChild<QTabBar *>("clipboardTabs");
            overflowTabs->setCurrentIndex(0); overflowTabs->setFocus(); QTest::qWait(30);
            overflow.grab().save(qApp->applicationDirPath()+"/artifacts/clipboard-tabs-overflow-first.png");
            overflowTabs->setCurrentIndex(overflowTabs->count()-1); QTest::qWait(30);
            overflow.grab().save(qApp->applicationDirPath()+"/artifacts/clipboard-tabs-overflow-last.png");
            qInfo() << "Clipboard overflow tabs" << overflowTabs->count() << "last tab rectangle" << overflowTabs->tabRect(overflowTabs->currentIndex());
        }
    }

    void pasteOnUseFallbackStaysSilentOnDoubleClickAndQuickPicker() {
        QVERIFY(db->setSetting("global_shortcut_enabled", "false"));
        QVERIFY(db->setSetting("clipboard.paste_on_use", "true"));
        QVERIFY(db->setSetting("quick_clipboard_enabled", "true"));
        int tab = 0;
        QVERIFY(db->addClipboardTab(QStringLiteral("常用命令"), &tab, &error));
        auto entry = item(QStringLiteral("git status --short"), tab);
        entry.title = QStringLiteral("检查状态");
        QVERIFY(db->saveClipboardItem(&entry, &error));

        MainWindow window;
        QVERIFY(window.ready());
        window.show();
        auto *page = window.findChild<ClipboardPage *>();
        QVERIFY(page && page->pasteOnUse());
        QPushButton *nav = nullptr;
        for (auto *button : window.findChildren<QPushButton *>("navButton"))
            if (button->text() == QStringLiteral("剪贴板")) nav = button;
        QVERIFY(nav);
        nav->click();

        auto *tabs = page->findChild<QTabBar *>("clipboardTabs");
        auto *items = page->findChild<QTreeWidget *>("clipboardItems");
        auto *status = page->findChild<QLabel *>("clipboardStatus");
        QVERIFY(tabs && items && status);
        for (int i = 0; i < tabs->count(); ++i)
            if (tabs->tabData(i).toInt() == tab) { tabs->setCurrentIndex(i); break; }
        select(items, entry.id);
        QVERIFY(items->currentItem());
        items->scrollToItem(items->currentItem());
        QCoreApplication::processEvents();

        QSignalSpy hidden(page, &ClipboardPage::hideRequested);
        const QPoint center = items->visualItemRect(items->currentItem()).center();
        QTest::mouseClick(items->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseDClick(items->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(hidden.size(), 1);
        QCOMPARE(hidden.first().first().toBool(), true);
        QTRY_VERIFY(!window.isVisible());
        QCOMPARE(QApplication::clipboard()->text(), entry.text);
        QVERIFY2(!status->isVisible() && status->text().isEmpty(), qPrintable(status->text()));
        QVERIFY(!QApplication::activeModalWidget());

        // Numpad Enter in ClipboardPage also copies silently and hides.
        QApplication::clipboard()->setText(QStringLiteral("before-numpad-enter"));
        window.showMainWindow();
        if (QApplication::platformName() == "offscreen" && QApplication::activeWindow() != &window) {
            QWidget activationBridge;
            activationBridge.show();
            activationBridge.activateWindow();
            QCoreApplication::processEvents();
            window.activateWindow();
        }
        QTRY_VERIFY(window.isVisible());
        items->setFocus();
        QTRY_VERIFY(items->hasFocus());
        QTest::keyClick(items, Qt::Key_Enter);
        QTRY_COMPARE(hidden.size(), 2);
        QTRY_VERIFY(!window.isVisible());
        QCOMPARE(QApplication::clipboard()->text(), entry.text);
        QVERIFY2(!status->isVisible() && status->text().isEmpty(), qPrintable(status->text()));

        // Quick clipboard shares finishClipboardUse and must also fall back silently.
        QApplication::clipboard()->setText(QStringLiteral("stale"));
        auto *shortcut = window.findChild<GlobalShortcut *>("quickClipboard");
        QVERIFY(shortcut);
        emit shortcut->activated();
        QuickClipboard *picker = nullptr;
        for (auto *top : QApplication::topLevelWidgets())
            if ((picker = qobject_cast<QuickClipboard *>(top))) break;
        QVERIFY(picker && picker->isVisible());
        auto *list = picker->findChild<QListWidget *>();
        QVERIFY(list);
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_Tab);
        QCOMPARE(picker->currentTabName(), QStringLiteral("常用命令"));
        QCOMPARE(list->count(), 1);
        emit list->itemClicked(list->item(0));
        QTRY_VERIFY(!picker->isVisible());
        QCOMPARE(QApplication::clipboard()->text(), entry.text);
        QVERIFY2(!status->isVisible() && status->text().isEmpty(), qPrintable(status->text()));

        // Shell overlays, Win11 24H2 shell hosts and popup menus must not replace external paste targets.
        for (const auto *ignored : {"Progman", "WorkerW", "Shell_TrayWnd", "Shell_SecondaryTrayWnd",
                                    "NotifyIconOverflowWindow", "TopLevelWindowForOverflowXamlIsland",
                                    "TaskListThumbnailWnd", "MultitaskingViewFrame",
                                    "XamlExplorerHostIslandWindow", "Shell_InputSwitchTopLevelWindow",
                                    "ForegroundStaging", "ControlCenterWindow", "#32768"}) {
            QVERIFY2(ClipboardPaste::isIgnoredWindowClass(QString::fromLatin1(ignored)), ignored);
            QVERIFY2(ClipboardPaste::isIgnoredTargetWindow(QString::fromLatin1(ignored), QStringLiteral("explorer.exe")), ignored);
        }
        for (const auto *realApp : {"Chrome_WidgetWin_1", "Notepad", "ApplicationFrameWindow",
                                    "CASCADIA_HOSTING_WINDOW_CLASS", "CabinetWClass"}) {
            QVERIFY2(!ClipboardPaste::isIgnoredWindowClass(QString::fromLatin1(realApp)), realApp);
        }
        for (const auto *shellHost : {"ShellHost.exe", "ShellExperienceHost.exe", "StartMenuExperienceHost.exe",
                                      "SearchHost.exe", "SearchApp.exe", "SearchUI.exe",
                                      "TextInputHost.exe", "LockApp.exe", "ScreenClippingHost.exe"}) {
            QVERIFY2(ClipboardPaste::isIgnoredShellHostProcess(QString::fromLatin1(shellHost)), shellHost);
            QVERIFY2(ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("WinUIDesktopWin32WindowClass"),
                                                           QString::fromLatin1(shellHost)), shellHost);
        }
        QVERIFY(!ClipboardPaste::isIgnoredShellHostProcess(QString()));
        QVERIFY(!ClipboardPaste::isIgnoredShellHostProcess(QStringLiteral("explorer.exe")));
        QVERIFY(!ClipboardPaste::isIgnoredShellHostProcess(QStringLiteral("MyEditor.exe")));
        // File Explorer, normal WinUI 3 apps, and inaccessible elevated normal windows stay valid targets.
        QVERIFY(!ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("CabinetWClass"), QStringLiteral("explorer.exe")));
        QVERIFY(!ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("WinUIDesktopWin32WindowClass"), QStringLiteral("MyWinUIApp.exe")));
        QVERIFY(!ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("Notepad"), QString()));
        // Explorer flyouts and inaccessible system CoreWindows are ignored.
        QVERIFY(ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("Windows.UI.Core.CoreWindow"), QStringLiteral("explorer.exe")));
        QVERIFY(ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("Xaml_WindowedPopupClass"), QStringLiteral("explorer.exe")));
        QVERIFY(ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("WinUIDesktopWin32WindowClass"), QStringLiteral("explorer.exe")));
        QVERIFY(ClipboardPaste::isIgnoredTargetWindow(QStringLiteral("Windows.UI.Core.CoreWindow"), QString()));
    }
};

int main(int argc,char **argv) {
    QApplication app(argc,argv); app.setQuitOnLastWindowClosed(false); QStandardPaths::setTestModeEnabled(true);
    TestSupport::loadSystemFont("msyh.ttc");
    TestSupport::loadSystemFont("msyhbd.ttc");
    app.setFont(QFont(QStringLiteral("Microsoft YaHei"),9)); app.setStyle(QStyleFactory::create("Fusion"));
    app.setOrganizationName("OrchestrateClipboardTest-"+QUuid::createUuid().toString(QUuid::Id128)); app.setApplicationName("ClipboardTest");
    ClipboardTest test; return QTest::qExec(&test,argc,argv);
}
#include "test_clipboard.moc"
