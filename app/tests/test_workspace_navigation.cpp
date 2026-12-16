#include "mainwindow.h"
#include "test_git_fixture.h"
#include "test_skin_fixture.h"
#include "version.h"
#include "test_support.h"
#include "ui/contentworkspace.h"
#include "ui/motion.h"
#include "ui/theme.h"
#include "pages/automationpage.h"
#include "pages/homepage.h"
#include "pages/projectspage.h"
#include "pages/clipboardpage.h"
#include "platform/globalshortcut.h"
#include "pages/githistorywindow.h"
#include "pages/gitcommitdialog.h"
#include "pages/collaborationrecorddialog.h"
#include "pages/recordbodypages.h"
#include <QToolButton>
#include "update/updatewidget.h"
#include "update/updatechecker.h"
#include "widgets/headingtextedit.h"
#include "widgets/styledtitleedit.h"
#include "workspacenavigator.h"
#include "clipboard/clipboardcontent.h"
#include <QAction>
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStyleOptionComboBox>
#include <QStandardPaths>
#include <QTableView>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <QTextEdit>
#include <QTabBar>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSystemTrayIcon>
#include <QProcess>
#include <QTemporaryDir>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

const auto SkinLibraryKey = QStringLiteral("skin-library");
const auto SkinRemovalPrompt = QStringLiteral("skinRemoveConfirmation");
constexpr int SkinStatusColumn = 1;
constexpr int SkinRemovalColumn = 2;

using TestSkinFixture::Network;
const auto CatalogUrl = SkinLibrary::defaultCatalogUrl();
const auto CatalogPath = CatalogUrl.path();

QString skinAssetPath(const QString &id, const QString &filename)
{
    return CatalogUrl.resolved(QUrl(QStringLiteral("themes/%1/%2").arg(id, filename))).path();
}

QTreeWidgetItem *skinRow(QTreeWidget *list, const QString &id)
{
    for (int index = 0; index < list->topLevelItemCount(); ++index) {
        const auto *group = list->topLevelItem(index);
        for (int child = 0; child < group->childCount(); ++child) {
            auto *row = group->child(child);
            if (row->data(0, Qt::UserRole).toString() == id) return row;
        }
    }
    return nullptr;
}

QPoint skinCellPoint(QTreeWidget *list, QTreeWidgetItem *row, int column = SkinStatusColumn)
{
    return list->visualRect(list->indexFromItem(row, column)).center();
}

QString skinState(QTreeWidget *list, const QString &id)
{
    const auto *row = skinRow(list, id);
    return row ? row->data(SkinStatusColumn, Qt::AccessibleTextRole).toString() : QString();
}

bool hasSidebarArtwork(QWidget &sidebar)
{
    const QPixmap pixmap = sidebar.grab();
    const QImage image = pixmap.toImage();
    for (int i = 0; i < sidebar.layout()->count(); ++i) {
        const auto *spacer = sidebar.layout()->itemAt(i)->spacerItem();
        if (!spacer) continue;
        const QRect gap = spacer->geometry();
        const qreal scale = pixmap.devicePixelRatio();
        const int x = qRound(gap.center().x() * scale);
        for (int y = qRound(gap.top() * scale); y < qRound(gap.bottom() * scale); ++y) {
            if (image.pixelColor(x, y) != QColor(UiTheme::Sidebar)) return true;
        }
    }
    return false;
}

bool hasNavigationMarker(QWidget &sidebar, const QPushButton &button)
{
    const QRect marker(button.x() - 9, button.geometry().center().y() - 2, 3, 5);
    const QImage sample = sidebar.grab(marker).toImage();
    return sample.pixelColor(sample.width() / 2, sample.height() / 2) == UiTheme::Accent;
}

} // namespace

static QString navigationRepository() {
    static QTemporaryDir fixture;
    static bool initialized = false;
    if (!fixture.isValid()) qFatal("Could not create navigation Git fixture");
    if (!initialized) {
        const auto git = [&](const QStringList &arguments) {
            QProcess process;
            process.setProcessEnvironment(TestSupport::gitFixtureEnvironment(fixture));
            process.start("git", QStringList{"-C", fixture.path()} + arguments);
            if (!process.waitForStarted() || !process.waitForFinished(15000)
                || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
                qFatal("Navigation Git fixture failed: %s", process.readAllStandardError().constData());
        };
        git({"init", "-b", "main"});
        git({"config", "user.name", "Navigation Test"});
        git({"config", "user.email", "navigation@example.invalid"});
        for (int i = 0; i < 3; ++i) {
            QFile file(fixture.filePath("record.txt"));
            if (!file.open(QIODevice::WriteOnly)) qFatal("Could not write navigation Git fixture");
            file.write("Navigation revision " + QByteArray::number(i) + '\n');
            file.close();
            git({"add", "record.txt"});
            git({"commit", "-m", QString("Navigation revision %1").arg(i)});
        }
        initialized = true;
    }
    return fixture.path();
}

static QPushButton *button(QWidget *root,const QString &text) {
    for (auto *b:root->findChildren<QPushButton*>()) if (b->text()==text && b->isVisible()) return b;
    return nullptr;
}
static void seed() {
    AppDatabase db; QString error; if (!db.open(&error)) qFatal("%s",qPrintable(error));
    db.setSetting("global_shortcut_enabled","false"); db.setSetting("clipboard.monitor","false");
    QFile cache(qApp->applicationDirPath()+"/data/update-check.json");
    if (cache.open(QIODevice::WriteOnly)) cache.write("{\"automatic_enabled\":false}");
    if (!db.projects().isEmpty()) return;
    AppDatabase::Project project; project.name=QStringLiteral("Orchestrate 导航验收（示例）");
    project.directory=navigationRepository(); int id=0;
    if (!db.addProject(project,&id,&error)) qFatal("%s",qPrintable(error));
    AppDatabase::WorkRecord record; record.projectId=id; record.title=QStringLiteral("内容导航验收");
    record.pages = {{QStringLiteral("操作要点"), {}}, {QStringLiteral("公式"), {}}};
    record.pages.first().content=QStringLiteral("# 验收要点\n\n返回时保留筛选与阅读位置。切换模块后草稿保持。\n\n给每一页取名后，可以用左右箭头在各页之间切换。");
    record.pages.last().content=QStringLiteral("# 合成验收记录\n\n这份记录仅用于独立测试目录，不属于日用数据。\n\n## 操作顺序\n\n打开、编辑、返回、切换模块，再回到同一份草稿。\n\n## 公式\n\n\\(a^2+b^2=c^2\\)");
    db.saveWorkRecord(&record,&error);
    AppDatabase::ClipboardItem item; item.title=QStringLiteral("验收文本（示例）");
    ClipboardContent::plainText(QStringLiteral("返回不会丢失草稿。"),&item,&error); db.saveClipboardItem(&item,&error);
}
static void prepareWindow(MainWindow &window) {
    window.findChild<QAbstractButton *>("closeToTrayEnabled")->setChecked(false); window.show();
    QTest::qWait(40);
}
using TestSupport::capture;
static bool answerLeave(QMessageBox::StandardButton choice, const std::function<void()> &action,
                        const QString &expectedPrompt = {}) {
    bool prompted = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        auto *answer = box->button(choice);
        prompted = expectedPrompt.isEmpty() || (box->objectName() == expectedPrompt && answer);
        timer.stop();
        if (answer) answer->click(); else box->reject();
    });
    timer.start(10); action(); return prompted;
}
static void saveEditor(QDialog *dialog) {
    dialog->window()->activateWindow(); QTest::qWait(20);
    auto *focus=dialog->focusWidget(); if (!focus || !focus->isVisible()) focus=dialog;
    focus->setFocus(); QTest::keyClick(focus,Qt::Key_S,Qt::ControlModifier);
}
class WorkspaceNavigationTest : public QObject {
    Q_OBJECT
private slots:
    void init() {
        const auto path=qApp->applicationDirPath()+"/data";
        QVERIFY(QFileInfo(qApp->applicationDirPath()).fileName()=="workspace-navigation-test");
        QVERIFY(!QFileInfo::exists(path) || QDir(path).removeRecursively()); seed();
    }

    void homeLoadsOnDemandAndReleasesAfterGracePeriod() {
        MainWindow window(nullptr, {}, nullptr, {}, MainWindow::StartMode::Home);
        window.showMainWindow();
        QVERIFY(window.findChild<HomePage *>());
        QVERIFY(!window.findChild<ProjectsPage *>());
        QVERIFY(!window.findChild<AutomationPage *>());
        QVERIFY(!window.findChild<ClipboardPage *>());
        QVERIFY(!window.findChild<UpdateWidget *>());
        auto *key = window.findChild<GlobalShortcut *>("globalShortcut");
        auto *timer = window.findChild<QTimer *>("workspaceReleaseTimer");
        QVERIFY(key && timer);
        QTRY_VERIFY(window.isActiveWindow());
        emit key->activated();
        QVERIFY(window.isHidden() && timer->isActive() && !window.lightweight());
        QTRY_VERIFY_WITH_TIMEOUT(window.lightweight(), 5500);
        emit key->activated();
        QVERIFY(window.mainWindowVisible());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        const auto nav = window.findChildren<QPushButton *>("navButton");
        for (const auto page : WorkspacePageOrder) {
            nav.at(workspacePageIndex(page))->click();
            QCOMPARE(window.currentPage(), page);
        }
        QVERIFY(window.findChild<ProjectsPage *>());
        QVERIFY(window.findChild<AutomationPage *>());
        QVERIFY(window.findChild<ClipboardPage *>());
        QVERIFY(window.findChild<UpdateWidget *>());
    }

    void lightweightRestoresPageAndKeepsServices() {
        MainWindow window;
        prepareWindow(window);
        auto *release = window.findChild<QTimer *>("workspaceReleaseTimer");
        auto *mainKey = window.findChild<GlobalShortcut *>("globalShortcut");
        auto *service = window.findChild<AutomationService *>();
        auto *checker = window.findChild<UpdateChecker *>();
        auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(release && mainKey && service && checker && tray);
        auto *filter = window.findChild<QLineEdit *>("clipboardSearch");
        filter->setText(QStringLiteral("验收"));
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        window.hide();
        QVERIFY(release->isSingleShot() && release->isActive());
        QCOMPARE(release->interval(), 4000);
        window.showMainWindow();
        QVERIFY(!release->isActive());
        QCOMPARE(window.findChild<QLineEdit *>("clipboardSearch"), filter);
        window.showMinimized();
        QVERIFY(!release->isActive());
        window.showMainWindow();
        for (int i = 0; i < TestSupport::repetitions(3, 40); ++i) {
            QPointer<QWidget> old = window.centralWidget();
            window.hide();
            release->start(0);
            QTRY_VERIFY(window.lightweight());
            QVERIFY(!old && !window.centralWidget() && !window.isVisible());
            QCOMPARE(window.findChild<AutomationService *>(), service);
            QCOMPARE(window.findChild<UpdateChecker *>(), checker);
            QCOMPARE(window.findChild<GlobalShortcut *>("globalShortcut"), mainKey);
            if (i % 2) emit tray->activated(QSystemTrayIcon::Trigger);
            else emit mainKey->activated();
            QVERIFY(window.mainWindowVisible());
            QCOMPARE(window.currentPage(), WorkspacePage::Clipboard);
            QCOMPARE(window.findChild<QLineEdit *>("clipboardSearch")->text(), QStringLiteral("验收"));
            QCOMPARE(window.findChildren<AutomationService *>().size(), 1);
            QCOMPARE(window.findChildren<GlobalShortcut *>().size(), 3);
            QCOMPARE(window.findChildren<QPushButton *>("navButton").size(), 5);
        }
        window.hide();
        release->start(0);
        QTRY_VERIFY(window.lightweight());
        window.findChild<QAction *>("viewUpdateAction")->trigger();
        QCOMPARE(window.currentPage(), WorkspacePage::Settings);
        QVERIFY(window.mainWindowVisible());
    }

    void runningToolAndNotificationSurviveUnload() {
        AppDatabase db;
        QVERIFY(db.open());
        AppDatabase::AutomationTool tool;
        tool.name = QStringLiteral("托盘测试");
        tool.externalId = "tray-worker";
        tool.targetType = "windows-local";
        tool.registrationPath = "tray-worker.json";
        tool.workingDirectory = qApp->applicationDirPath();
        AppDatabase::ToolCommand command;
        command.name = QStringLiteral("输出测试结果");
        command.executable = qApp->applicationFilePath();
        command.arguments = {"--tray-worker"};
        int id = 0;
        QString error;
        QVERIFY2(db.saveAutomationTool(tool, {command}, &id, &error), qPrintable(error));
        MainWindow window;
        prepareWindow(window);
        auto *service = window.findChild<AutomationService *>();
        QVERIFY(service && service->findTool(id, &tool));
        const auto commands = db.toolCommands(id);
        QCOMPARE(commands.size(), 1);
        const auto identity = ToolIdentity::fromTool(tool);
        QVERIFY(db.setCommandNotificationPreference({identity, commands.first().stableKey}, true));
        QSignalSpy notices(service, &AutomationService::desktopNotificationRequested);
        service->run(tool, db.toolCommands(id).first(), {});
        QVERIFY(service->hasRunningCommands());
        window.hide();
        window.findChild<QTimer *>("workspaceReleaseTimer")->start(0);
        QTRY_VERIFY(window.lightweight());
        QVERIFY(!window.findChild<AutomationPage *>());
        QTRY_COMPARE_WITH_TIMEOUT(notices.size(), 1, 10000);
        QVERIFY(window.lightweight() && !service->hasRunningCommands());
        QVERIFY(service->records().value(id).output.contains("completed-in-tray"));
        QWidget *popup = nullptr;
        for (auto *top : QApplication::topLevelWidgets())
            if (top->objectName() == "taskNotification" && top->isVisible()) popup = top;
        QVERIFY(popup);
        QTest::mouseClick(popup, Qt::LeftButton);
        QTRY_VERIFY(window.mainWindowVisible());
        QCOMPARE(window.currentPage(), WorkspacePage::Tools);
        QCOMPARE(window.findChild<AutomationPage *>()->currentToolId(), id);
        QVERIFY(window.findChild<QPlainTextEdit *>("runOutput")->toPlainText().contains("completed-in-tray"));
        QVERIFY(!window.findChild<ClipboardPage *>());
        QCOMPARE(notices.size(), 1);
    }

    void hiddenEditorKeepsUndoAndDraft() {
        MainWindow window;
        prepareWindow(window);
        auto *projects = window.findChild<ProjectsPage *>();
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *tree = projects->findChild<QTreeWidget *>("workRecordList");
        auto *item = tree->topLevelItem(0);
        QVERIFY(item);
        tree->setCurrentItem(item);
        emit tree->itemDoubleClicked(item, 0);
        QPointer<CollaborationRecordDialog> editor = window.findChild<CollaborationRecordDialog *>();
        QVERIFY(editor);
        auto *body = editor->findChild<QPlainTextEdit *>();
        QVERIFY(body);
        const auto before = body->toPlainText();
        body->insertPlainText("unsaved");
        const auto draft = body->toPlainText();
        QVERIFY(before != draft);
        window.hide();
        auto *release = window.findChild<QTimer *>("workspaceReleaseTimer");
        release->start(0);
        QTRY_VERIFY(!release->isActive());
        QVERIFY(editor && !window.lightweight());
        QVERIFY(!window.internalWinId());
        QVERIFY(!window.findChild<HomePage *>());
        QVERIFY(!window.findChild<AutomationPage *>());
        QVERIFY(!window.findChild<ClipboardPage *>());
        QVERIFY(!window.findChild<UpdateWidget *>());
        window.showMainWindow();
        QCOMPARE(window.currentPage(), WorkspacePage::Projects);
        QVERIFY(editor->isVisible());
        QCOMPARE(body->toPlainText(), draft);
        body->undo();
        QCOMPARE(body->toPlainText(), before);
    }

    void retainedEditorDoesNotPinOtherModules() {
        MainWindow window;
        prepareWindow(window);
        auto *service = window.findChild<AutomationService *>();
        auto *timer = window.findChild<QTimer *>("workspaceReleaseTimer");
        auto *key = window.findChild<GlobalShortcut *>("globalShortcut");
        QVERIFY(timer && key && service);
        const auto nav = window.findChildren<QPushButton *>("navButton");
        nav.at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        window.findChild<QPushButton *>("clipboardNewItem")->click();
        QPointer<QPlainTextEdit> editor = window.findChild<QPlainTextEdit *>("clipboardItemBody");
        QVERIFY(editor);
        nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        QCOMPARE(window.currentPage(), WorkspacePage::Projects);
        window.findChild<ProjectsPage *>()->restoreSearch(QStringLiteral("验收"));
        for (int i = 0; i < 3; ++i) {
            window.hide();
            QVERIFY(timer->isActive());
            timer->start(0);
            QTRY_VERIFY(!timer->isActive());
            QVERIFY(editor && !window.findChild<ProjectsPage *>());
            QCOMPARE(window.currentPage(), WorkspacePage::Projects);
            emit key->activated();
            QCOMPARE(window.currentPage(), WorkspacePage::Projects);
            auto *projects = window.findChild<ProjectsPage *>();
            QVERIFY(projects && projects->isVisible());
            QCOMPARE(projects->searchText(), QStringLiteral("验收"));
            QCOMPARE(window.findChild<AutomationService *>(), service);
            QVERIFY(!window.findChild<AutomationPage *>());
        }
        nav.at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        QVERIFY(editor && editor->isVisible());
        nav.at(workspacePageIndex(WorkspacePage::Settings))->click();
        QVERIFY(window.findChild<UpdateWidget *>());
    }

    void appearanceControlsAlignAndPopupAppliesOnlyConfirmedChoice() {
        MainWindow window; prepareWindow(window);
        window.resize(window.minimumSize());
        const auto navigation = window.findChildren<QPushButton *>("navButton");
        auto *palette = window.findChild<QComboBox *>("appearancePalette");
        auto *layout = window.findChild<QComboBox *>("appearanceLayout");
        auto *motion = window.findChild<QComboBox *>("appearanceMotion");
        auto *manage = window.findChild<QPushButton *>("manageSkinsButton");
        auto *previewNotice = window.findChild<QPushButton *>("previewTaskNotification");
        auto *scroll = window.findChild<QScrollArea *>("settingsScroll");
        auto *sidebar = window.findChild<QWidget *>("sidebar");
        auto *sidebarToggle = window.findChild<QPushButton *>("sidebarToggle");
        auto *projectList = window.findChild<QListWidget *>("projectList");
        QVERIFY(palette && layout && motion && manage && previewNotice && scroll && sidebar && sidebarToggle && projectList);
        QCOMPARE(navigation.size(), 5);
        const int standardRowHeight = projectList->visualRect(projectList->model()->index(0, 0)).height();
        navigation.at(workspacePageIndex(WorkspacePage::Settings))->click();
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        QCOMPARE(palette->accessibleName(), QStringLiteral("风格"));
        QCOMPARE(palette->count(), 2);
        QCOMPARE(palette->currentData().toString(), QStringLiteral("paper"));
        QCOMPARE(palette->currentText(), QStringLiteral("暖白 × 陶褐"));
        QCOMPARE(layout->currentData().toString(), QStringLiteral("standard"));
        QCOMPARE(motion->accessibleName(), QStringLiteral("界面动效"));
        QCOMPARE(motion->currentText(), QStringLiteral("跟随系统"));

        manage->setFocus();
        QTest::keyClick(manage, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), previewNotice);
        QTest::keyClick(previewNotice, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), palette);
        QTest::keyClick(palette, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), layout);
        QTest::keyClick(layout, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), motion);
        capture(window, "appearance-paper-standard");

        QTest::keyClick(palette, Qt::Key_Down, Qt::AltModifier);
        auto *options = palette->view();
        QTRY_VERIFY(options->isVisible());
        const QRect field(palette->mapToGlobal(QPoint()), palette->size());
        const QRect popup(options->mapToGlobal(QPoint()), options->size());
        QVERIFY(!field.intersects(popup));
        for (int row = 0; row < palette->count(); ++row)
            QVERIFY(options->viewport()->rect().contains(options->visualRect(palette->model()->index(row, 0))));
        QTest::keyClick(options, Qt::Key_End);
        QCOMPARE(options->currentIndex().row(), 1);
        QCOMPARE(palette->currentIndex(), 0);
        QTest::keyClick(options, Qt::Key_Escape);
        QCOMPARE(palette->currentIndex(), 0);
        QTest::keyClick(palette, Qt::Key_Down, Qt::AltModifier);
        QTRY_VERIFY(options->isVisible());
        QTest::keyClick(options, Qt::Key_End);
        QTest::keyClick(options, Qt::Key_Return);
        QTRY_VERIFY(!options->isVisible());
        QCOMPARE(UiTheme::paletteId(), QStringLiteral("mist"));
        QCOMPARE(UiTheme::layoutId(), QStringLiteral("standard"));
        QTest::keyClick(layout, Qt::Key_End);
        QCOMPARE(UiTheme::layoutId(), QStringLiteral("compact"));
        QCOMPARE(UiTheme::paletteId(), QStringLiteral("mist"));
        QVERIFY(!qApp->styleSheet().contains(QLatin1Char('@')));
        QTRY_VERIFY(hasNavigationMarker(*sidebar, *navigation.last()));
        const auto *settingsButton = navigation.last();
        const QImage gear = settingsButton->icon().pixmap(settingsButton->iconSize(), QIcon::Normal, QIcon::On).toImage();
        QVERIFY(!gear.isNull());
        QCOMPARE(gear.pixelColor(gear.rect().center()).alpha(), 0);
        bool hasAccent = false;
        for (int y = 0; y < gear.height(); ++y)
            for (int x = 0; x < gear.width(); ++x)
                hasAccent |= gear.pixelColor(x, y) == UiTheme::Accent;
        QVERIFY(hasAccent);
        capture(window, "appearance-mist-compact-minimum");

        const auto pageRect = [scroll](QWidget *control) {
            return QRect(control->mapTo(scroll->widget(), QPoint()), control->size());
        };
        const QRect paletteRect = pageRect(palette);
        const QRect layoutRect = pageRect(layout);
        const QRect motionRect = pageRect(motion);
        const QRect manageRect = pageRect(manage);
        QVERIFY(paletteRect.bottom() < layoutRect.top());
        QVERIFY(layoutRect.bottom() < motionRect.top());
        QCOMPARE(paletteRect.left(), layoutRect.left());
        QCOMPARE(paletteRect.right(), layoutRect.right());
        QCOMPARE(motionRect.left(), layoutRect.left());
        QCOMPARE(motionRect.right(), layoutRect.right());
        auto *preview = window.findChild<QWidget *>("appearancePreview");
        QVERIFY(preview && manageRect.bottom() < pageRect(preview).top());
        QVERIFY(pageRect(preview).right() < paletteRect.left());
        QVERIFY(pageRect(preview).top() <= paletteRect.top());
        QVERIFY(layoutRect.bottom() <= pageRect(preview).bottom());
        auto *appearanceTitle = window.findChild<QFrame *>("settingsAppearanceSection")->findChild<QLabel *>("cardTitle");
        QVERIFY(appearanceTitle && !manage->icon().isNull());
        const auto titleRect = pageRect(appearanceTitle);
        QVERIFY(manageRect.left() > titleRect.right() && manageRect.left() - titleRect.right() <= 24);
        QVERIFY(titleRect.contains(QPoint(titleRect.center().x(), manageRect.center().y())));
        for (auto *choice : {palette, layout, motion}) {
            QVERIFY(scroll->viewport()->rect().contains(QRect(choice->mapTo(scroll->viewport(), QPoint()), choice->size())));
            QStyleOptionComboBox option;
            option.initFrom(choice);
            const QRect textRect = choice->style()->subControlRect(
                QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, choice);
            QVERIFY(textRect.width() >= choice->iconSize().width() + 4
                                         + choice->fontMetrics().horizontalAdvance(choice->currentText()));
        }
        for (const auto *name : {"appearanceBackground", "autoStartEnabled", "closeToTrayEnabled", "globalShortcutEnabled",
                                 "screenOcrEnabled", "quickClipboardEnabled", "automaticUpdatesEnabled"}) {
            auto *toggle = window.findChild<QAbstractButton *>(QLatin1String(name));
            QVERIFY(toggle && toggle->isCheckable() && !toggle->accessibleName().isEmpty());
            QCOMPARE(toggle->text(), toggle->isChecked() ? QStringLiteral("开启") : QStringLiteral("关闭"));
            QCOMPARE(pageRect(toggle).right(), paletteRect.right());
        }

        auto *appearance = window.findChild<QFrame *>("settingsAppearanceSection");
        auto *runtime = window.findChild<QFrame *>("settingsRuntimeSection");
        auto *updates = window.findChild<QWidget *>("updateWidget");
        QVERIFY(appearance && runtime && updates);
        QVERIFY(pageRect(runtime).top() > pageRect(appearance).bottom());
        QVERIFY(pageRect(updates).top() > pageRect(runtime).bottom());
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        layout->setFocus();
        QTRY_VERIFY(layout->hasFocus());
        const int minimumWindowSectionWidth = appearance->width();
        window.resize(1180, 760);
        QTRY_VERIFY(appearance->width() > minimumWindowSectionWidth);
        QCOMPARE(pageRect(runtime).left(), pageRect(appearance).left());
        QCOMPARE(pageRect(updates).right(), pageRect(appearance).right());
        QVERIFY(pageRect(runtime).top() > pageRect(appearance).bottom());
        QVERIFY(pageRect(updates).top() > pageRect(runtime).bottom());
        QVERIFY(pageRect(preview).right() < pageRect(palette).left());
        QVERIFY(pageRect(manage).left() - pageRect(appearanceTitle).right() <= 24);
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(QApplication::focusWidget(), layout);
        capture(window, "settings-wide");
        window.resize(window.minimumSize());
        QTRY_VERIFY(pageRect(runtime).top() > pageRect(appearance).bottom());
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);

        const auto expandedIcon = sidebarToggle->icon().pixmap(24, 24).toImage();
        const int expandedHeight = navigation.at(workspacePageIndex(WorkspacePage::Settings))->height();
        sidebarToggle->click();
        QCoreApplication::processEvents();
        QCOMPARE(navigation.at(workspacePageIndex(WorkspacePage::Settings))->height(), expandedHeight);
        QVERIFY(expandedIcon != sidebarToggle->icon().pixmap(24, 24).toImage());
        navigation.at(workspacePageIndex(WorkspacePage::Projects))->click();
        QCoreApplication::processEvents();
        const int compactRowHeight = projectList->visualRect(projectList->model()->index(0, 0)).height();
        QVERIFY(compactRowHeight >= 24 && compactRowHeight < standardRowHeight);
    }

    void sidebarIconsStaySeparateThroughoutExpansion() {
        MainWindow window;
        prepareWindow(window);
        auto *sidebar = window.findChild<QWidget *>("sidebar");
        auto *star = window.findChild<QPushButton *>("replaySplash");
        auto *gear = window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Settings));
        QVERIFY(sidebar && star && gear);
        gear->click();
        QTRY_VERIFY(hasNavigationMarker(*sidebar, *gear));
        sidebar->setFixedWidth(72);
        const int starX = star->x();
        const int gearY = gear->y();
        int previousY = star->y();
        QCOMPARE(starX, gear->x());
        QVERIFY(star->geometry().bottom() < gearY);
        for (int width = 72; width <= 168; ++width) {
            sidebar->setFixedWidth(width);
            QCOMPARE(star->x(), starX);
            QCOMPARE(gear->y(), gearY);
            QCOMPARE(gear->x(), starX + width - 72);
            QVERIFY(star->y() >= previousY && star->y() - previousY <= 1);
            QVERIFY(!star->geometry().intersects(gear->geometry()));
            QVERIFY(star->text().isEmpty() && gear->text().isEmpty());
            QVERIFY(sidebar->rect().contains(gear->geometry()) && sidebar->rect().contains(star->geometry()));
            previousY = star->y();
        }
        QCOMPARE(star->y(), gearY);
        QVERIFY(hasNavigationMarker(*sidebar, *gear));
        QVERIFY(!hasNavigationMarker(*sidebar, *star));
    }

    void migratedAppearanceAndSidebarPreferencesRestore() {
        AppDatabase db;
        QVERIFY(db.open());
        QVERIFY(db.setSetting("appearance_preset", "precision"));
        {
            MainWindow window;
            QCOMPARE(UiTheme::paletteId(), QStringLiteral("mist"));
            QCOMPARE(UiTheme::layoutId(), QStringLiteral("compact"));
            auto *palette = window.findChild<QComboBox *>("appearancePalette");
            auto *layout = window.findChild<QComboBox *>("appearanceLayout");
            palette->setCurrentIndex(palette->findData("paper"));
            layout->setCurrentIndex(layout->findData("standard"));
            window.findChild<QPushButton *>("sidebarToggle")->click();
        }
        MainWindow restored;
        QVERIFY(restored.ready());
        QCOMPARE(UiTheme::paletteId(), QStringLiteral("paper"));
        QCOMPARE(UiTheme::layoutId(), QStringLiteral("standard"));
        QCOMPARE(restored.findChild<QWidget *>("sidebar")->width(), 72);
        auto *toggle = restored.findChild<QPushButton *>("sidebarToggle");
        QCOMPARE(toggle->toolTip(), QStringLiteral("展开侧边栏"));
        QCOMPARE(toggle->accessibleName(), toggle->toolTip());
    }

    void legacyAppearanceDefaults_data() {
        QTest::addColumn<QString>("legacy");
        QTest::addColumn<QString>("savedPalette");
        QTest::addColumn<QString>("savedLayout");
        QTest::addColumn<QString>("expectedPalette");
        QTest::addColumn<QString>("expectedLayout");
        QTest::newRow("paper") << QStringLiteral("paper") << QString() << QString()
                               << QStringLiteral("paper") << QStringLiteral("standard");
        QTest::newRow("mist") << QStringLiteral("mist") << QString() << QString()
                              << QStringLiteral("mist") << QStringLiteral("standard");
        QTest::newRow("saved-mist") << QStringLiteral("paper") << QStringLiteral("mist") << QStringLiteral("compact")
                                    << QStringLiteral("mist") << QStringLiteral("compact");
        QTest::newRow("unknown") << QStringLiteral("retired-preset") << QString() << QString()
                                 << QStringLiteral("paper") << QStringLiteral("standard");
        QTest::newRow("explicit-preferences") << QStringLiteral("precision") << QStringLiteral("paper")
                                             << QStringLiteral("standard") << QStringLiteral("paper") << QStringLiteral("standard");
        QTest::newRow("missing-installed-palette") << QStringLiteral("paper") << TestSkinFixture::Id << QStringLiteral("compact")
                                                    << QStringLiteral("paper") << QStringLiteral("compact");
    }

    void legacyAppearanceDefaults() {
        QFETCH(QString, legacy);
        QFETCH(QString, savedPalette);
        QFETCH(QString, savedLayout);
        QFETCH(QString, expectedPalette);
        QFETCH(QString, expectedLayout);
        AppDatabase db;
        QVERIFY(db.open());
        QVERIFY(db.setSetting("appearance_preset", legacy));
        if (!savedPalette.isNull()) QVERIFY(db.setSetting("appearance_palette", savedPalette));
        if (!savedLayout.isNull()) QVERIFY(db.setSetting("appearance_layout", savedLayout));
        MainWindow window;
        QCOMPARE(UiTheme::paletteId(), expectedPalette);
        QCOMPARE(UiTheme::layoutId(), expectedLayout);
        if ((savedPalette.isNull() ? legacy : savedPalette) != expectedPalette)
            QCOMPARE(db.setting("appearance_palette"), expectedPalette);
    }
    void appearanceSaveFailureRestoresSelection() {
        AppDatabase db;
        QVERIFY(db.open());
        MainWindow window;
        auto *palette = window.findChild<QComboBox *>("appearancePalette");
        auto *layout = window.findChild<QComboBox *>("appearanceLayout");
        QVERIFY(palette && layout);
        palette->setCurrentIndex(palette->findData("mist"));
        const QString connection = QStringLiteral("appearance-save-failure");
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
            sql.setDatabaseName(db.databasePath());
            QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec("CREATE TRIGGER reject_layout BEFORE INSERT ON app_settings "
                               "WHEN NEW.key = 'appearance_layout' BEGIN SELECT RAISE(ABORT, 'test failure'); END"));
            QVERIFY(answerLeave(QMessageBox::Ok, [&] { layout->setCurrentIndex(layout->findData("compact")); }));
            QCOMPARE(layout->currentData().toString(), QStringLiteral("standard"));
            QCOMPARE(UiTheme::layoutId(), QStringLiteral("standard"));
            QCOMPARE(palette->currentData().toString(), QStringLiteral("mist"));
            QCOMPARE(db.setting("appearance_palette"), QStringLiteral("mist"));
            QVERIFY(query.exec("DROP TRIGGER reject_layout"));
        }
        QSqlDatabase::removeDatabase(connection);
        layout->setCurrentIndex(layout->findData("compact"));
        QCOMPARE(db.setting("appearance_layout"), QStringLiteral("compact"));
    }

    void motionPreferencePersistsAndRecoversFromWriteFailure() {
        const auto key = QStringLiteral("appearance_motion");
        AppDatabase db;
        QVERIFY(db.open());
        {
            MainWindow window;
            QVERIFY(window.ready());
            prepareWindow(window);
            window.findChildren<QPushButton *>("navButton").last()->click();
            auto *motion = window.findChild<QComboBox *>("appearanceMotion");
            QVERIFY(motion && motion->isVisible());
            QCOMPARE(UiMotion::instance().preference(), UiMotion::Preference::FollowSystem);
            if (QGuiApplication::platformName() == QStringLiteral("offscreen")) QVERIFY(!UiMotion::enabled());
            QTest::keyClick(motion, Qt::Key_End);
            QCOMPARE(motion->currentText(), QStringLiteral("关闭"));
            QCOMPARE(db.setting(key), QStringLiteral("off"));
            QCOMPARE(UiMotion::instance().preference(), UiMotion::Preference::Off);
        }

        UiMotion::instance().setPreference(UiMotion::Preference::FollowSystem);
        MainWindow restored;
        QVERIFY(restored.ready());
        prepareWindow(restored);
        restored.findChildren<QPushButton *>("navButton").last()->click();
        auto *motion = restored.findChild<QComboBox *>("appearanceMotion");
        auto *status = restored.findChild<QLabel *>("appearanceMotionStatus");
        QVERIFY(motion && motion->isVisible() && status && !status->isVisible());
        QCOMPARE(motion->currentData().toString(), QStringLiteral("off"));
        QCOMPARE(UiMotion::instance().preference(), UiMotion::Preference::Off);

        const auto connection = QStringLiteral("blocked-motion-settings");
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(connection); });
        auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
        sql.setDatabaseName(db.databasePath());
        QVERIFY(sql.open());
        QSqlQuery query(sql);
        QVERIFY(query.exec("CREATE TRIGGER reject_motion BEFORE INSERT ON app_settings "
                           "WHEN NEW.key = 'appearance_motion' BEGIN SELECT RAISE(ABORT, 'blocked motion'); END"));
        const int followSystem = motion->findData(QStringLiteral("system"));
        QVERIFY(followSystem >= 0);
        motion->setCurrentIndex(followSystem);
        QCOMPARE(motion->currentData().toString(), QStringLiteral("off"));
        QCOMPARE(db.setting(key), QStringLiteral("off"));
        QCOMPARE(UiMotion::instance().preference(), UiMotion::Preference::Off);
        QVERIFY(status->isVisible() && status->text().contains(QStringLiteral("无法保存界面动效设置")));

        QVERIFY(query.exec("DROP TRIGGER reject_motion"));
        motion->setCurrentIndex(followSystem);
        QCOMPARE(db.setting(key), QStringLiteral("system"));
        QCOMPARE(UiMotion::instance().preference(), UiMotion::Preference::FollowSystem);
        QVERIFY(!status->isVisible());
    }

    void skinLibraryKeepsItsWorkspaceAndDownloadsTheActivatedRow() {
        Network network;
        const QString targetId = QStringLiteral("sample-23");
        const QString targetName = QStringLiteral("配色样本 23");
        QJsonArray entries{TestSkinFixture::catalogEntry()};
        for (int number = 1; number <= 32; ++number) {
            const auto suffix = QStringLiteral("%1").arg(number, 2, 10, QLatin1Char('0'));
            entries.append(TestSkinFixture::catalogEntry(QStringLiteral("sample-") + suffix,
                                                         QStringLiteral("配色样本 ") + suffix));
        }
        network.responses[CatalogPath] = {TestSkinFixture::catalog(entries)};
        const auto targetManifest = skinAssetPath(targetId, "theme.json");
        network.responses[targetManifest] = {TestSkinFixture::json(TestSkinFixture::manifest(false, targetId, targetName))};

        MainWindow window(nullptr, nullptr, &network);
        prepareWindow(window);
        window.resize(window.minimumSize());
        const auto nav = window.findChildren<QPushButton *>("navButton");
        auto *settings = window.findChild<QWidget *>("settingsPage");
        auto *workspace = window.findChild<ContentWorkspace *>("settingsWorkspace");
        auto *manage = window.findChild<QPushButton *>("manageSkinsButton");
        QVERIFY(settings && workspace && manage);
        QCOMPARE(manage->text(), QStringLiteral("浏览主题库"));
        nav.at(workspacePageIndex(WorkspacePage::Settings))->click();
        QVERIFY(network.requests.isEmpty());
        manage->setFocus();
        QTest::keyClick(manage, Qt::Key_Space);
        QTRY_COMPARE(workspace->currentKey(), SkinLibraryKey);
        auto *page = workspace->content(SkinLibraryKey);
        QVERIFY(page && page->isVisible() && !page->isWindow() && !page->isModal());
        QCOMPARE(page->windowTitle(), QStringLiteral("主题库"));
        auto *hint = page->findChild<QLabel *>("skinArtworkHint");
        QVERIFY(hint && hint->isVisible() && hint->text().contains("应用图标")
                && hint->text().contains("开场动画"));
        auto *list = page->findChild<QTreeWidget *>("skinManagerList");
        auto *search = page->findChild<QLineEdit *>("skinSearch");
        auto *refresh = page->findChild<QPushButton *>("skinCatalogRefresh");
        auto *back = page->parentWidget()->findChild<QPushButton *>("contentBack");
        auto *detach = page->parentWidget()->findChild<QPushButton *>("contentDetach");
        QVERIFY(list && search && refresh && back && detach);
        QVERIFY(refresh->text().isEmpty() && !refresh->icon().isNull());
        QCOMPARE(list->topLevelItemCount(), 2);
        auto *builtIn = list->topLevelItem(0);
        auto *extensions = list->topLevelItem(1);
        QCOMPARE(builtIn->text(0), QStringLiteral("内置主题"));
        QCOMPARE(builtIn->childCount(), 2);
        QCOMPARE(extensions->text(0), QStringLiteral("扩展主题"));
        QTRY_COMPARE(extensions->childCount(), entries.size());
        QCOMPARE(skinState(list, QStringLiteral("paper")), QStringLiteral("使用中"));
        auto *target = skinRow(list, targetId);
        QVERIFY(target);
        capture(window, "skin-library-many-minimum");

        list->setCurrentItem(target);
        list->scrollToItem(target, QAbstractItemView::PositionAtCenter);
        const int savedScroll = list->verticalScrollBar()->value();
        QVERIFY(savedScroll > 0);
        back->click();
        QTRY_VERIFY(settings->isVisible() && manage->hasFocus());
        manage->click();
        QCOMPARE(workspace->content(SkinLibraryKey), page);
        QCOMPARE(list->currentItem(), target);
        QCOMPARE(list->verticalScrollBar()->value(), savedScroll);
        nav.at(workspacePageIndex(WorkspacePage::Tools))->click();
        QVERIFY(!page->isVisible());
        nav.at(workspacePageIndex(WorkspacePage::Settings))->click();
        QVERIFY(page->isVisible());

        detach->click();
        QPointer<QDialog> host = window.findChild<QDialog *>("contentWindow");
        QVERIFY(host && host->isVisible() && host->isAncestorOf(page) && settings->isVisible());
        manage->click();
        QCOMPARE(window.findChildren<QDialog *>("skinManagerDialog").size(), 1);
        QCOMPARE(window.findChildren<QDialog *>("contentWindow").size(), 1);
        detach->click();
        QTRY_VERIFY(host.isNull());
        QCOMPARE(workspace->currentKey(), SkinLibraryKey);
        QCOMPARE(workspace->content(SkinLibraryKey), page);
        QCOMPARE(network.requests, QList<QUrl>{CatalogUrl});

        const auto visibleRows = [list] {
            int count = 0;
            for (int i = 0; i < list->topLevelItemCount(); ++i) {
                const auto *group = list->topLevelItem(i);
                if (group->isHidden()) continue;
                for (int j = 0; j < group->childCount(); ++j)
                    if (!group->child(j)->isHidden()) ++count;
            }
            return count;
        };
        QTest::keyClicks(search, "missing-skin");
        QCOMPARE(visibleRows(), 0);
        auto *empty = page->findChild<QLabel *>("emptyViewHint");
        QVERIFY(empty && empty->isVisible());
        QCOMPARE(empty->text(), QStringLiteral("没有匹配的主题"));
        search->selectAll();
        QTest::keyClicks(search, " 2 ");
        QVERIFY(visibleRows() > 1 && visibleRows() < entries.size());
        QVERIFY(!target->isHidden());
        auto *another = skinRow(list, QStringLiteral("sample-21"));
        QVERIFY(another && !another->isHidden());
        list->setCurrentItem(another);
        list->scrollToItem(target, QAbstractItemView::PositionAtCenter);
        const QPoint point = skinCellPoint(list, target);
        QVERIFY(list->viewport()->rect().contains(point));
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTRY_COMPARE(skinState(list, targetId), QStringLiteral("已安装，可启用"));
        QCOMPARE(skinState(list, QStringLiteral("sample-21")), QStringLiteral("可下载"));
        QCOMPARE(network.requests.size(), 2);
        QCOMPARE(network.requests.last().path(), targetManifest);
        search->clear();
        QCOMPARE(visibleRows(), entries.size() + 2);
        refresh->click();
        QTRY_VERIFY(refresh->isEnabled());
        QCOMPARE(network.requests.size(), 3);
        QCOMPARE(network.requests.last(), CatalogUrl);

        auto *update = window.findChild<UpdateWidget *>();
        auto *updateAction = window.findChild<QAction *>("viewUpdateAction");
        auto *scroll = window.findChild<QScrollArea *>("settingsScroll");
        QVERIFY(update && updateAction && scroll);
        auto *heading = update->findChild<QLabel *>("cardTitle");
        QVERIFY(heading);
        update->updateAvailableChanged(QStringLiteral("v99.0.0"));
        window.hide();
        updateAction->trigger();
        QTRY_VERIFY(window.isVisible() && settings->isVisible());
        QTRY_VERIFY(scroll->viewport()->rect().contains(QRect(heading->mapTo(scroll->viewport(), QPoint()), heading->size())));
        QCOMPARE(workspace->content(SkinLibraryKey), page);
    }

    void workspaceBackgroundDownloadsAppliesAndRestoresOffline() {
        const QString package = QDir(QStringLiteral(ORCHESTRATE_SOURCE_DIR)).filePath(
            QStringLiteral("docs/examples/skins/themes/tidal-lighthouse/theme.json"));
        QVERIFY2(QFileInfo(package).isFile(), qPrintable(package));
        const auto read = [&](const QString &name) {
            QFile file(QFileInfo(package).dir().filePath(name));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
        };
        const QString id = "tidal-lighthouse";
        Network network;
        network.responses[CatalogPath] = {read("../../catalog.json")};
        for (const auto &file : {"theme.json", "background.png", "background.gif"})
            network.responses[skinAssetPath(id, file)] = {read(file)};
        // Older packages can still contain a frame rate hint; playback must ignore it.
        auto manifest = QJsonDocument::fromJson(read("theme.json")).object();
        auto bg = manifest.value("workspaceBackground").toObject();
        bg.insert("maxFps", 1);
        manifest.insert("workspaceBackground", bg);
        network.responses[skinAssetPath(id, "theme.json")] = {QJsonDocument(manifest).toJson()};
        AppDatabase db;
        QVERIFY(db.open());
        QVERIFY(db.setSetting("appearance_background", "eco"));
        QVERIFY(db.setSetting("appearance_motion", "off"));
        std::optional<bool> battery = true;
        const auto readBattery = [&] { return battery; };
        const auto powerChange = [&](MainWindow &window, std::optional<bool> value) {
            battery = value;
#ifdef Q_OS_WIN
            if (QApplication::platformName() == "windows") {
                SendMessageW(reinterpret_cast<HWND>(window.winId()), WM_POWERBROADCAST, PBT_APMPOWERSTATUSCHANGE, 0);
                return;
            }
#endif
            window.hide();
            window.show();
        };
        {
            MainWindow window(nullptr, nullptr, &network, readBattery);
            prepareWindow(window);
            auto *library = window.findChild<SkinLibrary *>();
            QVERIFY(library);
            QSignalSpy catalog(library, &SkinLibrary::catalogFinished), installed(library, &SkinLibrary::installFinished);
            library->refreshCatalog();
            QTRY_COMPARE(catalog.count(), 1);
            const auto gifPath = skinAssetPath(id, "background.gif");
            network.responses[gifPath] = {"GIF89a"};
            library->installTheme(id);
            QTRY_COMPARE(installed.count(), 1);
            QVERIFY(!installed.takeFirst().at(1).toString().isEmpty());
            QVERIFY(!library->installedTheme(id));
            network.responses[gifPath] = {read("background.gif")};
            library->installTheme(id);
            QTRY_COMPARE(installed.count(), 1);
            QVERIFY2(installed.first().at(1).toString().isEmpty(), qPrintable(installed.first().at(1).toString()));
            const auto skin = library->installedTheme(id);
            QVERIFY(skin && QFileInfo::exists(skin->background.poster) && QFileInfo::exists(skin->background.animation));
            auto *palette = window.findChild<QComboBox *>("appearancePalette");
            auto *toggle = window.findChild<QPushButton *>("appearanceBackground");
            auto *hint = window.findChild<QLabel *>("backgroundPowerHint");
            auto *timer = window.centralWidget()->findChild<QTimer *>(Qt::FindDirectChildrenOnly);
            QVERIFY(palette && toggle && hint && timer);
            QVERIFY(toggle->isChecked());
            QCOMPARE(db.setting("appearance_background"), QStringLiteral("on"));
            window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Settings))->click();
            window.findChild<QPushButton *>("manageSkinsButton")->click();
            auto *settingsWorkspace = window.findChild<ContentWorkspace *>("settingsWorkspace");
            QVERIFY(settingsWorkspace);
            auto *skinPage = settingsWorkspace->content(SkinLibraryKey);
            QVERIFY(skinPage);
            auto *skinList = skinPage->findChild<QTreeWidget *>("skinManagerList");
            auto *skinStatus = skinPage->findChild<QLabel *>("skinManagerStatus");
            QVERIFY(skinList && skinStatus);
            QTRY_VERIFY(skinRow(skinList, id) != nullptr);
            skinList->setCurrentItem(skinRow(skinList, id));
            QTest::keyClick(skinList, Qt::Key_Return);
            QCOMPARE(UiTheme::paletteId(), id);
            QVERIFY(skinStatus->isVisible() && skinStatus->text().contains(QStringLiteral("电池")));
            QVERIFY(!window.property("workspaceBackgroundActive").toBool() && !timer->isActive());
            QVERIFY(!hint->isHidden());
            powerChange(window, false);
            QVERIFY(window.property("workspaceBackgroundActive").toBool());
            QVERIFY(skinStatus->isHidden());
            QVERIFY(hint->isHidden());
            settingsWorkspace->back();
            window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
            QTRY_VERIFY(timer->isActive() && timer->interval() <= 120);
            capture(window, "tidal-projects");
            auto *list = window.findChild<QListWidget *>("projectList");
            QVERIFY(list && list->isVisible());
            const auto area = list->viewport()->rect().adjusted(8, 70, -8, -8);
            QVERIFY(!area.isEmpty());
            const QRect sample(list->viewport()->mapTo(&window, area.topLeft()), area.size());
            const auto illustrated = window.grab(sample).toImage();
            QTRY_VERIFY_WITH_TIMEOUT(window.grab(sample).toImage() != illustrated, 2500);
            powerChange(window, true);
            QVERIFY(!window.property("workspaceBackgroundActive").toBool() && !timer->isActive());
            QVERIFY(toggle->isChecked() && !hint->isHidden());
            const auto plain = window.grab(sample).toImage();
            QVERIFY(illustrated != plain);
            powerChange(window, std::nullopt);
            QVERIFY(!window.property("workspaceBackgroundActive").toBool());
            powerChange(window, false);
            QTRY_VERIFY(window.property("workspaceBackgroundActive").toBool() && timer->isActive());
            powerChange(window, true);
            toggle->click();
            powerChange(window, false);
            QVERIFY(!window.property("workspaceBackgroundActive").toBool() && !timer->isActive());
            QCOMPARE(db.setting("appearance_background"), QStringLiteral("off"));
        }
        Network offline;
        battery = true;
        MainWindow restored(nullptr, nullptr, &offline, readBattery);
        prepareWindow(restored);
        QCOMPARE(UiTheme::paletteId(), id);
        QVERIFY(!restored.property("workspaceBackgroundActive").toBool());
        auto *toggle = restored.findChild<QPushButton *>("appearanceBackground");
        QVERIFY(toggle && !toggle->isChecked());
        toggle->click();
        QVERIFY(!restored.property("workspaceBackgroundActive").toBool());
        powerChange(restored, false);
        QVERIFY(restored.property("workspaceBackgroundActive").toBool());
        QCOMPARE(db.setting("appearance_background"), QStringLiteral("on"));
        QVERIFY(offline.requests.isEmpty());
    }

    void legacyStaticBackgroundStaysOffAfterUpgrade() {
        AppDatabase db;
        QVERIFY(db.open());
        QVERIFY(db.setSetting("appearance_background", "static"));
        MainWindow window;
        auto *toggle = window.findChild<QPushButton *>("appearanceBackground");
        QVERIFY(toggle && !toggle->isChecked());
        QCOMPARE(db.setting("appearance_background"), QStringLiteral("off"));
    }

    void skinManagementDownloadsAndRemovesActiveSkinOffline() {
        AppDatabase db;
        QVERIFY(db.open());
        const QString id = TestSkinFixture::Id;
        const QDir skinDir(QFileInfo(db.databasePath()).dir().filePath(QStringLiteral("skins/") + id));
        const auto manifestPath = skinDir.filePath("theme.json");
        const auto imagePath = skinDir.filePath("sidebar.png");
        const auto imageAsset = skinAssetPath(id, "sidebar.png");
        Network network;
        auto preview = TestSkinFixture::catalogEntry();
        preview["palette"] = QJsonArray{"#203040", "#eeddcc", "#222333"};
        network.responses[CatalogPath] = {TestSkinFixture::catalog({preview})};
        network.responses[skinAssetPath(id, "theme.json")] = {TestSkinFixture::json(TestSkinFixture::manifest(true))};
        network.responses[imageAsset] = {{}, QNetworkReply::ConnectionRefusedError};
        {
            MainWindow window(nullptr, nullptr, &network);
            prepareWindow(window);
            window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Settings))->click();
            auto *palette = window.findChild<QComboBox *>("appearancePalette");
            auto *layout = window.findChild<QComboBox *>("appearanceLayout");
            auto *manage = window.findChild<QPushButton *>("manageSkinsButton");
            auto *workspace = window.findChild<ContentWorkspace *>("settingsWorkspace");
            QVERIFY(palette && layout && manage && workspace);
            palette->setCurrentIndex(palette->findData("paper"));
            layout->setCurrentIndex(layout->findData("compact"));
            manage->click();
            auto *page = workspace->content(SkinLibraryKey);
            QVERIFY(page);
            auto *list = page->findChild<QTreeWidget *>("skinManagerList");
            auto *back = page->parentWidget()->findChild<QPushButton *>("contentBack");
            QVERIFY(list && back);
            QTRY_COMPARE(skinState(list, id), QStringLiteral("可下载"));
            QVERIFY(!skinRow(list, id)->icon(0).isNull());

            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, skinCellPoint(list, skinRow(list, id)));
            QTRY_VERIFY(skinState(list, id).contains(QStringLiteral("重试")));
            auto *managerStatus = page->findChild<QLabel *>("skinManagerStatus");
            QVERIFY(managerStatus && managerStatus->isVisible()
                    && managerStatus->text().contains(QStringLiteral("下载失败")));
            QVERIFY(skinRow(list, id)->toolTip(SkinStatusColumn).contains(QStringLiteral("模拟网络连接失败")));
            QVERIFY(!QFileInfo::exists(manifestPath));
            network.responses[imageAsset] = {TestSkinFixture::sidebarImage()};
            network.delay = 60;
            list->setCurrentItem(skinRow(list, id));
            QTest::keyClick(list, Qt::Key_Space);
            QVERIFY(skinState(list, id).contains(QStringLiteral("正在下载")));
            back->click();
            QTRY_VERIFY(QFileInfo::exists(imagePath));
            QCOMPARE(UiTheme::paletteId(), QStringLiteral("paper"));
            manage->click();
            QCOMPARE(workspace->content(SkinLibraryKey), page);
            auto *installed = skinRow(list, id);
            QVERIFY(installed);
            QCOMPARE(installed->text(SkinStatusColumn), QStringLiteral("启用"));
            list->setCurrentItem(installed);
            QTest::keyClick(list, Qt::Key_Return);
            QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
            QCOMPARE(UiTheme::paletteId(), id);
            QCOMPARE(palette->currentData().toString(), id);
            QCOMPARE(db.setting("appearance_palette"), id);
            preview["version"] = "1.0.0";
            auto upgraded = TestSkinFixture::manifest(true);
            upgraded["version"] = "1.0.0";
            network.responses[CatalogPath] = {TestSkinFixture::catalog({preview})};
            network.responses[skinAssetPath(id, "theme.json")] = {TestSkinFixture::json(upgraded)};
            page->findChild<QPushButton *>("skinCatalogRefresh")->click();
            QTRY_COMPARE(installed->text(3), QStringLiteral("更新"));
            QTest::keyClick(list, Qt::Key_U, Qt::ControlModifier);
            QTRY_VERIFY(installed->text(3).isEmpty());
            QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
            QCOMPARE(UiTheme::installedThemes().first().version, QStringLiteral("1.0.0"));
            const auto checkIcon = UiTheme::icon(QStringLiteral("check")).pixmap(24, 24);
            QVERIFY(!checkIcon.isNull());
            QCOMPARE(installed->icon(SkinStatusColumn).pixmap(24, 24).toImage(), checkIcon.toImage());
            QVERIFY(!answerLeave(QMessageBox::Cancel, [&] {
                QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, skinCellPoint(list, installed));
                QTest::keyClick(list, Qt::Key_Return);
            }));
            QCOMPARE(network.requests.size(), 8); // initial load, retry, then catalog + manifest + artwork
            back->click();
            QCOMPARE(qApp->palette().color(QPalette::Link), QColor(TestSkinFixture::Accent));
            auto *sidebar = window.findChild<QWidget *>("sidebar");
            auto *sidebarToggle = window.findChild<QPushButton *>("sidebarToggle");
            QVERIFY(sidebar && sidebarToggle);
            QCOMPARE(sidebar->width(), 168);
            QVERIFY(hasSidebarArtwork(*sidebar));
            capture(window, "skin-settings-installed");
            sidebarToggle->click();
            QTRY_COMPARE(sidebar->width(), 72);
            QTRY_VERIFY(!hasSidebarArtwork(*sidebar));
            sidebarToggle->click();
            QTRY_COMPARE(sidebar->width(), 168);
            QTRY_VERIFY(hasSidebarArtwork(*sidebar));
        }

        network.requests.clear();
        network.delay = 250;
        network.responses[CatalogPath] = {{}, QNetworkReply::ConnectionRefusedError, 0};
        MainWindow restored(nullptr, nullptr, &network);
        prepareWindow(restored);
        restored.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Settings))->click();
        auto *palette = restored.findChild<QComboBox *>("appearancePalette");
        auto *workspace = restored.findChild<ContentWorkspace *>("settingsWorkspace");
        QVERIFY(palette && workspace && network.requests.isEmpty());
        QCOMPARE(palette->currentData().toString(), id);
        restored.findChild<QPushButton *>("manageSkinsButton")->click();
        auto *page = workspace->content(SkinLibraryKey);
        QVERIFY(page);
        auto *list = page->findChild<QTreeWidget *>("skinManagerList");
        auto *status = page->findChild<QLabel *>("skinManagerStatus");
        auto *refresh = page->findChild<QPushButton *>("skinCatalogRefresh");
        QVERIFY(list && status && refresh);
        QTRY_COMPARE(refresh->toolTip(), QStringLiteral("重试目录"));
        QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
        capture(restored, "skin-manager-offline");
        auto *installed = skinRow(list, id);
        QVERIFY(installed);
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] {
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                              skinCellPoint(list, installed, SkinRemovalColumn));
        }, SkinRemovalPrompt));
        const auto requestRemoval = [&] {
            list->setCurrentItem(skinRow(list, id));
            QTest::keyClick(list, Qt::Key_Delete);
        };

        const QString connection = QStringLiteral("skin-removal-save-failure");
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(connection); });
        auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
        sql.setDatabaseName(db.databasePath());
        QVERIFY(sql.open());
        QSqlQuery query(sql);
        auto *paper = skinRow(list, QStringLiteral("paper"));
        QVERIFY(paper && !paper->icon(0).isNull() && paper->icon(SkinRemovalColumn).isNull());
        auto *mist = skinRow(list, QStringLiteral("mist"));
        QVERIFY(mist && !mist->icon(0).isNull() && mist->icon(SkinRemovalColumn).isNull());
        QVERIFY(query.exec("CREATE TRIGGER reject_theme_activation BEFORE INSERT ON app_settings "
                           "WHEN NEW.key = 'appearance_palette' AND NEW.value = 'paper' "
                           "BEGIN SELECT RAISE(ABORT, 'test failure'); END"));
        const auto enablePaper = [&] {
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, skinCellPoint(list, paper));
        };
        enablePaper();
        QVERIFY(status->text().contains(QStringLiteral("无法启用主题")));
        QCOMPARE(db.setting("appearance_palette"), id);
        QCOMPARE(palette->currentData().toString(), id);
        QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
        QVERIFY(query.exec("DROP TRIGGER reject_theme_activation"));

        enablePaper();
        QCOMPARE(db.setting("appearance_palette"), QStringLiteral("paper"));
        QCOMPARE(palette->currentData().toString(), QStringLiteral("paper"));
        QCOMPARE(skinState(list, QStringLiteral("paper")), QStringLiteral("使用中"));
        QCOMPARE(UiTheme::layoutId(), QStringLiteral("compact"));
        QVERIFY(status->isHidden());
        list->setCurrentItem(installed);
        QTest::keyClick(list, Qt::Key_Return);
        QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
        QCOMPARE(network.requests.size(), 1);

        QVERIFY(query.exec("CREATE TRIGGER reject_skin_fallback BEFORE INSERT ON app_settings "
                           "WHEN NEW.key = 'appearance_palette' AND NEW.value = 'paper' "
                           "BEGIN SELECT RAISE(ABORT, 'test failure'); END"));
        network.responses[CatalogPath].pause = true;
        refresh->click();
        QVERIFY(!refresh->isEnabled());
        QVERIFY(answerLeave(QMessageBox::Yes, requestRemoval, SkinRemovalPrompt));
        QVERIFY(status->text().contains(QStringLiteral("无法删除主题")));
        QCOMPARE(db.setting("appearance_palette"), id);
        QCOMPARE(skinState(list, id), QStringLiteral("使用中"));
        QVERIFY(QFileInfo::exists(manifestPath) && QFileInfo::exists(imagePath));
        QVERIFY(query.exec("DROP TRIGGER reject_skin_fallback"));

        QVERIFY(answerLeave(QMessageBox::Yes, requestRemoval, SkinRemovalPrompt));
        QVERIFY(!skinRow(list, id));
        QCOMPARE(skinState(list, QStringLiteral("paper")), QStringLiteral("使用中"));
        QCOMPARE(palette->currentData().toString(), QStringLiteral("paper"));
        QCOMPARE(db.setting("appearance_palette"), QStringLiteral("paper"));
        QCOMPARE(UiTheme::layoutId(), QStringLiteral("compact"));
        QVERIFY(!QFileInfo::exists(manifestPath) && !QFileInfo::exists(imagePath));
        QCOMPARE(network.requests.size(), 2);
        QTest::keyClick(page, Qt::Key_Escape);
        QVERIFY(!workspace->content(SkinLibraryKey));
    }

    void themeDensityPreservesWorkspaceState() {
        AppDatabase db;
        QString error;
        QVERIFY2(db.open(&error), qPrintable(error));
        const int projectId = db.projects().first().id;
        for (const auto &name : {QStringLiteral("展开文件夹"), QStringLiteral("收起文件夹")}) {
            int folderId = 0;
            QVERIFY2(db.addRecordFolder(projectId, name, &folderId, &error), qPrintable(error));
            QVERIFY2(db.addWorkRecord(projectId, name + QStringLiteral("中的记录"),
                                     QStringLiteral("保留记录内容。"), folderId, &error), qPrintable(error));
        }
        // Create the views under a saved compact preference, then cycle their styles.
        QVERIFY(TestSkinFixture::writeInstalled(qApp->applicationDirPath() + "/data/skins"));
        QVERIFY(db.setSetting("appearance_palette", TestSkinFixture::Id));
        QVERIFY(db.setSetting("appearance_layout", "compact"));
        MainWindow window; prepareWindow(window);
        QVERIFY(window.ready());
        auto *palette = window.findChild<QComboBox *>("appearancePalette");
        auto *layout = window.findChild<QComboBox *>("appearanceLayout");
        auto *projects = window.findChild<ProjectsPage *>();
        QVERIFY(palette && layout && projects);
        auto *projectList = projects->findChild<QListWidget *>("projectList");
        auto *workList = projects->findChild<QTreeWidget *>("workRecordList");
        QVERIFY(projectList && workList);
        QCOMPARE(workList->topLevelItemCount(), 3);
        auto *expanded = workList->topLevelItem(0);
        auto *collapsed = workList->topLevelItem(1);
        QCOMPARE(expanded->childCount(), 1);
        QCOMPARE(collapsed->childCount(), 1);
        expanded->setExpanded(true);
        collapsed->setExpanded(false);
        auto *selectedRecord = workList->topLevelItem(2);
        workList->setCurrentItem(selectedRecord);
        auto *selectedProject = projectList->currentItem();
        const QColor customColor(UiTheme::Muted);
        selectedProject->setForeground(customColor);
        const auto folderIndex = workList->model()->index(0, 0);
        struct Row {
            QAbstractItemView *view;
            QPersistentModelIndex index;
            int normalHeight;
        };
        const QList<Row> rows {
            {projectList, projectList->model()->index(0, 0), 44},
            {workList, folderIndex, 44},
            {workList, workList->model()->index(0, 0, folderIndex), 44},
            {workList, workList->model()->index(2, 0), 44}
        };
        auto *indexPane = projects->findChild<QWidget *>("workspaceIndex");
        QVERIFY(indexPane);
        auto *navButton = window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Projects));
        int normalButtonHeight = 0, normalSpacing = 0;
        QMargins normalMargins;
        const QList<QPair<QString, QString>> appearances {
            {TestSkinFixture::Id, "compact"}, {TestSkinFixture::Id, "standard"}, {"paper", "standard"}, {"paper", "compact"}
        };
        for (const auto &[paletteId, layoutId] : appearances) {
            const auto previousLayout = layout->currentData().toString();
            palette->setCurrentIndex(palette->findData(paletteId));
            QCOMPARE(layout->currentData().toString(), previousLayout);
            QCOMPARE(UiTheme::layoutId(), previousLayout);
            layout->setCurrentIndex(layout->findData(layoutId));
            QCOMPARE(UiTheme::paletteId(), paletteId);
            QCoreApplication::processEvents();
            QCOMPARE(selectedProject->foreground().color(), customColor);
            for (const auto &row : rows) {
                QVERIFY(row.index.isValid());
                const int height = row.view->visualRect(row.index).height();
                if (layoutId == QStringLiteral("compact"))
                    QVERIFY(height >= 24 && height < row.normalHeight);
                else
                    QCOMPARE(height, row.normalHeight);
            }
            if (layoutId == QStringLiteral("standard") && normalButtonHeight == 0) {
                normalButtonHeight = navButton->height();
                normalMargins = indexPane->layout()->contentsMargins();
                normalSpacing = indexPane->layout()->spacing();
            } else if (layoutId == QStringLiteral("standard")) {
                QCOMPARE(navButton->height(), normalButtonHeight);
                QCOMPARE(indexPane->layout()->contentsMargins(), normalMargins);
                QCOMPARE(indexPane->layout()->spacing(), normalSpacing);
            } else if (normalButtonHeight > 0) {
                QVERIFY(navButton->height() < normalButtonHeight);
                QVERIFY(indexPane->layout()->contentsMargins().top() < normalMargins.top());
                QVERIFY(indexPane->layout()->spacing() < normalSpacing);
            }
            QCOMPARE(projectList->currentItem(), selectedProject);
            QCOMPARE(workList->currentItem(), selectedRecord);
            QVERIFY(expanded->isExpanded());
            QVERIFY(!collapsed->isExpanded());
        }
    }
    void reopeningEditorPreservesDraftAndUndo() {
        MainWindow window; prepareWindow(window);
        window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *projects=window.findChild<ProjectsPage*>(); auto *workspace=ContentWorkspace::find(projects);
        auto *tree=projects->findChild<QTreeWidget*>(); QVERIFY(tree); tree->setCurrentItem(tree->topLevelItem(0));
        capture(window,"projects-clean");
        window.resize(980,640); QTest::qWait(30); capture(window,"projects-clean-compact"); window.resize(1180,760);
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,tree->visualItemRect(tree->currentItem()).center());
        QTest::mouseDClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,tree->visualItemRect(tree->currentItem()).center());
        auto *record=window.findChild<CollaborationRecordDialog*>(); QVERIFY(record); QVERIFY(!record->isWindow());
        const auto key=workspace->currentKey(); QVERIFY(!key.isEmpty());
        auto *title=record->findChild<StyledTitleEdit*>("workRecordTitle"); title->setFocus(); title->end(false);
        title->insert(QStringLiteral(" · 未保存")); const QString draft=title->text(); QVERIFY(title->isUndoAvailable());
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] { workspace->back(); }));
        QVERIFY(record->isVisible()); QCOMPARE(title->text(),draft);
        QVERIFY(answerLeave(QMessageBox::Save, [&] { workspace->back(); }));
        QVERIFY(projects->isVisible());
        window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Tools))->click();
        window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        tree->setFocus(); QTest::keyClick(tree,Qt::Key_Return);
        QCOMPARE(window.findChildren<CollaborationRecordDialog*>().size(),1); QCOMPARE(title->text(),draft);
        QVERIFY(!record->parentWidget()->findChild<QPushButton *>("contentDetach"));
        QVERIFY(!record->parentWidget()->findChild<QPushButton *>("contentBack"));
        window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Tools))->click();
        window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        QCOMPARE(workspace->currentKey(),key); QVERIFY(record->isVisible()); QCOMPARE(title->text(),draft);
        QVERIFY(title->isUndoAvailable()); title->undo(); QVERIFY(title->text()!=draft); title->redo(); QCOMPARE(title->text(),draft);
        title->insert(QStringLiteral(" · 新草稿"));
        const auto pending = title->text();
        capture(window,"record-draft");
        bool prompted=false;
        QTimer::singleShot(0,[&]{auto *box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); if(box){prompted=true;box->button(QMessageBox::Cancel)->click();}});
        QVERIFY(!workspace->closeAll()); QVERIFY(prompted); QCOMPARE(title->text(),pending);
        window.activateWindow(); QTest::qWait(30); title->setFocus();
        QTest::keyClick(title, Qt::Key_S, Qt::ControlModifier); QVERIFY(record->isVisible());
        QVERIFY(workspace->closeAll()); QVERIFY(projects->isVisible());
    }
    void titleOnlyCollaborationRecords() {
        AppDatabase db; QString error; QVERIFY2(db.open(&error), qPrintable(error));
        const int projectId = db.projects().first().id;
        int folderId = 0;
        QVERIFY2(db.addRecordFolder(projectId, QStringLiteral("仅标题记录"), &folderId, &error), qPrintable(error));
        const int initialCount = db.workRecords(projectId).size();
        AppDatabase::WorkRecord draft; draft.projectId = projectId; draft.folderId = folderId;
        CollaborationRecordDialog editor(&db, draft); editor.show(); QTest::qWait(30);
        auto *title = editor.findChild<StyledTitleEdit *>("workRecordTitle");
        auto *status = editor.findChild<QToolButton *>("recordSaveStatus");
        QVERIFY(!editor.findChild<HeadingTextEdit *>());
        QVERIFY(status->isHidden());
        title->setText(QStringLiteral(" \t　")); saveEditor(&editor);
        QCOMPARE(db.workRecords(projectId).size(), initialCount);
        QVERIFY(!editor.hasSaved()); QVERIFY(title->hasFocus());
        title->setText(QStringLiteral("  先记录一个标题  "));
        QCOMPARE(status->text(), QStringLiteral("●"));
        saveEditor(&editor);
        QVERIFY(editor.hasSaved()); QVERIFY(editor.record().id > 0);
        QCOMPARE(editor.record().title, QStringLiteral("先记录一个标题"));
        QCOMPARE(editor.record().folderId, folderId);
        QVERIFY(editor.record().pages.isEmpty());
        QCOMPARE(status->text(), QStringLiteral("✓"));
        const int recordId = editor.record().id;
        const auto createdAt = editor.record().createdAt;
        const auto updatedAt = editor.record().updatedAt;
        saveEditor(&editor);
        QCOMPARE(editor.record().updatedAt, updatedAt);
        QCOMPARE(db.workRecords(projectId).size(), initialCount + 1);
        QVERIFY(editor.confirmLeave()); editor.hide();

        AppDatabase reopened; QVERIFY(reopened.open());
        AppDatabase::WorkRecord persisted;
        for (const auto &record : reopened.workRecords(projectId)) if (record.id == recordId) persisted = record;
        QCOMPARE(persisted.id, recordId); QCOMPARE(persisted.title, QStringLiteral("先记录一个标题"));
        QVERIFY(persisted.pages.isEmpty());
        QCOMPARE(persisted.folderId, folderId); QCOMPARE(persisted.createdAt, createdAt);
        CollaborationRecordDialog editAgain(&reopened, persisted); editAgain.show(); QTest::qWait(30);
        title = editAgain.findChild<StyledTitleEdit *>("workRecordTitle");
        status = editAgain.findChild<QToolButton *>("recordSaveStatus");
        QVERIFY(status->isHidden());
        editAgain.findChild<QLineEdit *>("recordFirstPageName")->setText(QStringLiteral("笔记"));
        editAgain.findChild<QPushButton *>("recordCreateFirst")->click();
        auto *body = editAgain.findChild<RecordBodyPages *>()->currentEditor();
        QVERIFY(body);
        body->setPlainText(QStringLiteral("稍后补充正文")); saveEditor(&editAgain);
        QCOMPARE(editAgain.record().pages.first().content, QStringLiteral("稍后补充正文"));
        body->clear(); saveEditor(&editAgain);
        QCOMPARE(editAgain.record().pages.size(), 1);
        QVERIFY(editAgain.record().pages.first().content.isEmpty());
        QCOMPARE(editAgain.record().id, recordId); QCOMPARE(editAgain.record().createdAt, createdAt);
        title->setText(QStringLiteral("　 \t")); saveEditor(&editAgain);
        QCOMPARE(editAgain.record().title, persisted.title); QCOMPARE(status->text(), QStringLiteral("!"));
        title->setText(QStringLiteral("离开时保存的标题"));
        bool canLeave = false;
        QVERIFY(answerLeave(QMessageBox::Save, [&] { canLeave = editAgain.confirmLeave(); }));
        QVERIFY(canLeave); QCOMPARE(editAgain.record().title, QStringLiteral("离开时保存的标题"));
        editAgain.hide();

        MainWindow window; prepareWindow(window);
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *projects = window.findChild<ProjectsPage *>();
        auto *tree = projects->findChild<QTreeWidget *>("workRecordList");
        QTreeWidgetItem *savedItem = nullptr;
        for (auto *item : tree->findItems(QStringLiteral("离开时保存的标题"), Qt::MatchExactly | Qt::MatchRecursive)) savedItem = item;
        QVERIFY(savedItem); tree->setCurrentItem(savedItem); tree->itemDoubleClicked(savedItem, 0);
        auto *record = window.findChild<CollaborationRecordDialog *>(); QVERIFY(record);
        QVERIFY(record->findChild<QToolButton *>("recordSaveStatus")->isHidden());
        capture(window, "title-only-saved");
        window.resize(980, 640); QCoreApplication::processEvents(); capture(window, "title-only-saved-compact");
        QVERIFY(ContentWorkspace::find(projects)->closeAll());
    }
    void collaborationLeaveGuards() {
        MainWindow window; prepareWindow(window);
        const auto nav = window.findChildren<QPushButton *>("navButton");
        auto *stack = window.findChild<QStackedWidget *>("pageStack");
        auto *sidebar = window.findChild<QWidget *>("sidebar");
        QVERIFY(stack && sidebar);
        nav.at(workspacePageIndex(WorkspacePage::Tools))->click();
        const auto *tools = stack->currentWidget();
        nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *projects = window.findChild<ProjectsPage *>();
        QVERIFY(projects && projects->isVisible());
        auto *workspace = ContentWorkspace::find(projects);
        QVERIFY(workspace);
        QCOMPARE(stack->currentWidget(), workspace);
        if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
            QVERIFY(!stack->findChild<QWidget *>("pageTransition", Qt::FindDirectChildrenOnly));
        QTRY_VERIFY(hasNavigationMarker(*sidebar, *nav.at(workspacePageIndex(WorkspacePage::Projects))));
        auto *tree = projects->findChild<QTreeWidget *>("workRecordList");
        tree->setCurrentItem(tree->topLevelItem(0)); tree->itemDoubleClicked(tree->currentItem(), 0);
        auto *record = qobject_cast<CollaborationRecordDialog *>(workspace->content(workspace->currentKey()));
        QVERIFY(record);
        auto *title = record->findChild<StyledTitleEdit *>("workRecordTitle");
        const auto verifyFonts = [&] {
            auto *pages = record->findChild<RecordBodyPages *>();
            auto *first = pages->currentEditor();
            QVERIFY(first);
            QCOMPARE(first->findChild<QTextEdit *>("headingPreview")->font().pointSizeF(), 20.0);
            QCOMPARE(first->findChild<QPlainTextEdit *>("headingSource")->font().pointSizeF(), 20.0);
            if (pages->pages().size() > 1) {
                record->findChild<QToolButton *>("recordNextPage")->click();
                QCoreApplication::processEvents();
                QCOMPARE(pages->currentEditor()->findChild<QTextEdit *>("headingPreview")->font().pointSizeF(), 20.0);
                record->findChild<QToolButton *>("recordPreviousPage")->click();
                QCOMPARE(first, pages->currentEditor());
            }
        };
        verifyFonts();
        const auto original = title->text();
        title->setText(original + " unsaved");
        for (int target : {workspacePageIndex(WorkspacePage::Home), workspacePageIndex(WorkspacePage::Tools),
                           workspacePageIndex(WorkspacePage::Clipboard), workspacePageIndex(WorkspacePage::Settings)}) {
            QSignalSpy rejectedSelection(nav.at(target), &QPushButton::toggled);
            QVERIFY(answerLeave(QMessageBox::Cancel, [&] { nav.at(target)->click(); }));
            QCOMPARE(rejectedSelection.size(), 0);
            QVERIFY(record->isVisible()); QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Projects))->isChecked()); QVERIFY(!nav.at(target)->isChecked());
            QCOMPARE(title->text(), original + " unsaved");
        }
        QCOMPARE(stack->currentWidget(), workspace);
        QVERIFY(hasNavigationMarker(*sidebar, *nav.at(workspacePageIndex(WorkspacePage::Projects))));
        // Both the single close button and the workspace shortcut use the guard.
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] { button(workspace, QStringLiteral("关闭"))->click(); }));
        window.activateWindow(); QTest::qWait(30); title->setFocus();
        QVERIFY(answerLeave(QMessageBox::Discard, [&] { QTest::keyClick(title, Qt::Key_Left, Qt::AltModifier); }));
        QVERIFY(projects->isVisible()); QCOMPARE(title->text(), original);
        QVERIFY(workspace->activate(record->property("contentKey").toString()));
        title->setText(original + " saved on switch");
        QVERIFY(answerLeave(QMessageBox::Save, [&] { nav.at(workspacePageIndex(WorkspacePage::Tools))->click(); }));
        QCOMPARE(stack->currentWidget(), tools);
        QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Tools))->isChecked() && !nav.at(workspacePageIndex(WorkspacePage::Projects))->isChecked());
        QTRY_VERIFY(hasNavigationMarker(*sidebar, *nav.at(workspacePageIndex(WorkspacePage::Tools))));
        QVERIFY(!hasNavigationMarker(*sidebar, *nav.at(workspacePageIndex(WorkspacePage::Projects))));
        nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        QVERIFY(record->isVisible()); QCOMPARE(record->record().title, title->text());
        QVERIFY(!title->isReadOnly());

        // Failed saves block navigation and preserve all draft fields.
        title->setText(original + " save failure");
        const QString connection = "leave-guard-failure";
        {
            AppDatabase db; QVERIFY(db.open());
            auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
            sql.setDatabaseName(db.databasePath()); QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec("CREATE TRIGGER reject_leave_save BEFORE UPDATE ON project_work_records BEGIN SELECT RAISE(ABORT,'injected'); END"));
            QVERIFY(answerLeave(QMessageBox::Save, [&] { workspace->back(); }));
            QVERIFY(record->isVisible());
            QVERIFY(answerLeave(QMessageBox::Save, [&] { nav.at(workspacePageIndex(WorkspacePage::Clipboard))->click(); }));
            QVERIFY(record->isVisible()); QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Projects))->isChecked());
            QCOMPARE(title->text(), original + " save failure");
            QVERIFY(query.exec("DROP TRIGGER reject_leave_save"));
        }
        QSqlDatabase::removeDatabase(connection);
        QVERIFY(answerLeave(QMessageBox::Discard, [&] { nav.at(workspacePageIndex(WorkspacePage::Tools))->click(); })); nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        QCOMPARE(title->text(), record->record().title);

        // Ctrl+S works while embedded, including in the title, without leaving edit mode.
        title->setText(original + " keyboard save"); window.activateWindow(); QTest::qWait(30); title->setFocus();
        QTest::keyClick(title, Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(record->record().title, title->text()); QVERIFY(!title->isReadOnly());
        const auto aligned = [&] {
            auto *next = record->findChild<QToolButton *>("recordNextPage");
            auto *close = record->findChild<QPushButton *>("contentClose");
            QVERIFY(next->isVisible() && close->isVisible());
            QCOMPARE(title->mapTo(record, title->rect().center()).y(), next->mapTo(record, next->rect().center()).y());
            QVERIFY(next->mapTo(record, next->rect().topRight()).x() < close->mapTo(record, QPoint()).x());
        };
        aligned(); capture(window, "record-summary");
        window.resize(980,640); QCoreApplication::processEvents(); aligned(); capture(window, "record-summary-compact");
        title->setText(original + " close draft");
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] { window.close(); })); QVERIFY(window.isVisible());
        window.findChild<QAbstractButton *>("closeToTrayEnabled")->setChecked(true);
        auto *tray = window.findChild<QSystemTrayIcon *>(); tray->show(); QVERIFY(tray->isVisible());
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] { window.close(); })); QVERIFY(window.isVisible());
        QVERIFY(answerLeave(QMessageBox::Discard, [&] { window.close(); })); QVERIFY(!window.isVisible());
        window.showMainWindow(); QCOMPARE(title->text(), record->record().title);
        title->setText(original + " close draft");
        QVERIFY(answerLeave(QMessageBox::Cancel, [&] { button(workspace, QStringLiteral("关闭"))->click(); }));
        QVERIFY(record->isVisible());

        verifyFonts();
        QVERIFY(answerLeave(QMessageBox::Save, [&] { button(workspace, QStringLiteral("关闭"))->click(); }));
        QVERIFY(workspace->currentKey().isEmpty());
        QVERIFY(workspace->closeAll());
    }
    void gitDetailsStayInTheSameSurface() {
        MainWindow window; prepareWindow(window); window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *page=window.findChild<ProjectsPage*>(); auto *workspace=ContentWorkspace::find(page);
        QTRY_VERIFY(page->findChild<QPushButton*>("gitHistoryButton")->isEnabled());
        capture(window,"project-git-entry");
        window.resize(980,640);capture(window,"project-git-entry-compact");window.resize(1180,760);
        page->findChild<QPushButton*>("gitHistoryButton")->click();
        auto *history=window.findChild<GitHistoryWindow*>(); QVERIFY(history); QVERIFY(!history->isWindow());
        auto *table=history->findChild<QTableView*>("gitCommits");
        QTRY_VERIFY_WITH_TIMEOUT(table->model()->rowCount()>2,15000);
        table->setCurrentIndex(table->model()->index(2,1)); const auto selected=table->currentIndex();
        capture(window,"git-history"); window.resize(980,640); QTest::qWait(30); capture(window,"git-history-compact");
        table->setFocus(); QTest::keyClick(table,Qt::Key_Return);
        auto *detail=window.findChild<GitCommitDialog*>(); QVERIFY(detail); QVERIFY(!detail->isWindow());
        QTRY_VERIFY_WITH_TIMEOUT(detail->findChild<QListWidget*>("gitFiles")->count()>0,15000);
        QTRY_VERIFY_WITH_TIMEOUT(!detail->findChild<QPlainTextEdit*>("gitDiff")->toPlainText().contains(QStringLiteral("正在读取")),15000);
        capture(window,"git-detail-compact"); workspace->back(); QVERIFY(history->isVisible()); QCOMPARE(table->currentIndex(),selected);
        button(workspace,QStringLiteral("独立打开"))->click(); auto *host=window.findChild<QDialog*>("contentWindow"); QVERIFY(host);
        host->activateWindow(); QTest::qWait(50); table->setFocus(); QTest::keyClick(table,Qt::Key_Return); QTRY_VERIFY(detail->isVisible());
        QCOMPARE(window.findChildren<QDialog*>("contentWindow").size(),1);
        button(host,QStringLiteral("返回"))->click(); QVERIFY(history->isVisible());
        button(host,QStringLiteral("收回主窗口"))->click(); QVERIFY(history->isVisible());
        QPointer<GitCommitDialog> guard=detail; QVERIFY(workspace->closeAll());
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete); QVERIFY(!guard);
    }
    void mainBackDoesNotNavigateDetachedContent() {
        auto *root=new QWidget;
        ContentWorkspace workspace(root); workspace.resize(980,640); workspace.show();
        auto *detached=new QDialog; detached->setWindowTitle(QStringLiteral("独立内容"));
        workspace.present("detached",detached);
        button(&workspace,QStringLiteral("独立打开"))->click();
        auto *host=workspace.findChild<QDialog*>("contentWindow"); QVERIFY(host && host->isVisible());
        QVERIFY(root->isVisible()); QVERIFY(workspace.currentKey().isEmpty());
        workspace.activateWindow(); root->setFocus(); QTest::qWait(40);
        QTest::keyClick(root,Qt::Key_Left,Qt::AltModifier); QTest::qWait(20);
        QVERIFY(root->isVisible()); QVERIFY(workspace.currentKey().isEmpty());
        QVERIFY(host->isVisible()); QVERIFY(host->isAncestorOf(detached));
        auto *parent=new QDialog; workspace.present("parent",parent);
        auto *child=new QDialog; workspace.present("child",child,parent);
        workspace.activateWindow(); child->setFocus(); QTest::qWait(40);
        QTest::keyClick(child,Qt::Key_Left,Qt::AltModifier); QTest::qWait(20);
        QCOMPARE(workspace.currentKey(),QStringLiteral("parent"));
        QVERIFY(parent->isVisible()); QVERIFY(host->isVisible()); QVERIFY(host->isAncestorOf(detached));
        workspace.back(); QVERIFY(root->isVisible()); QVERIFY(host->isVisible());
        QVERIFY(workspace.closeAll());
    }
    void closingMainWindowProtectsDraft() {
        MainWindow window; prepareWindow(window);
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Clipboard))->click();
        auto *page = window.findChild<ClipboardPage *>();
        page->findChild<QPushButton *>("clipboardNewItem")->click();
        auto *workspace = ContentWorkspace::find(page);
        auto *editor = workspace->content(workspace->currentKey());
        auto *body = editor->findChild<QPlainTextEdit *>("clipboardItemBody");
        body->setPlainText(QStringLiteral("保留草稿"));
        auto *toTray = window.findChild<QAbstractButton *>("closeToTrayEnabled");
        window.findChild<QSystemTrayIcon *>()->show();
        for (bool closeToTray : {false, true}) {
            toTray->setChecked(closeToTray);
            QVERIFY(answerLeave(QMessageBox::Cancel, [&]{ window.close(); }));
            QVERIFY(window.isVisible());
            QCOMPARE(body->toPlainText(), QStringLiteral("保留草稿"));
        }
        saveEditor(editor);
        toTray->setChecked(false);
        QVERIFY(window.close());
    }
    void unifiedDraftLeaveGuards() {
        MainWindow window; prepareWindow(window);
        const auto nav=window.findChildren<QPushButton *>("navButton");
        auto *page=window.findChild<ClipboardPage *>();
        const int module=workspacePageIndex(WorkspacePage::Clipboard); nav.at(module)->click();
        auto *workspace=ContentWorkspace::find(page);
        button(page,QStringLiteral("新建"))->click();
        auto *editor=workspace->content(workspace->currentKey()); auto *draft=dynamic_cast<DraftDialog *>(editor); QVERIFY(draft);
        auto *title=editor->findChild<QLineEdit *>("clipboardItemTitle"); QVERIFY(title);
        auto *plain=editor->findChild<QPlainTextEdit *>("clipboardItemBody"); QVERIFY(plain);
        auto *status=editor->findChild<QToolButton *>("clipboardEditorError"); QVERIFY(status);
        QVERIFY(!editor->findChild<RecordBodyPages *>());
        QVERIFY(!editor->parentWidget()->findChild<QPushButton *>("contentDetach"));
        QVERIFY(!editor->parentWidget()->findChild<QPushButton *>("contentBack"));
        QVERIFY(!editor->findChild<QDialogButtonBox *>()); QVERIFY(!title->isReadOnly());
        title->setText(QStringLiteral("统一编辑测试")); plain->setPlainText(QStringLiteral("保存后继续编辑\n第二行正文"));
        QCOMPARE(status->text(),QStringLiteral("●"));
        capture(window, "clipboard-editor");
        QVERIFY(status->mapTo(editor,QPoint(0,0)).y()< plain->y());
        saveEditor(editor); QVERIFY(editor->isVisible()); QVERIFY(!draft->dirty());
        QCOMPARE(status->text(),QStringLiteral("✓"));
        const auto key=workspace->currentKey(); QVERIFY(!key.contains("new"));
        const auto savedBody=plain->toPlainText(); const auto savedTitle=title->text();
        title->setText(savedTitle+" draft"); plain->setPlainText("changed body");
        QVERIFY(answerLeave(QMessageBox::Cancel,[&]{workspace->back();}));
        QVERIFY(answerLeave(QMessageBox::Cancel,[&]{nav.at(workspacePageIndex(WorkspacePage::Projects))->click();})); QVERIFY(nav.at(module)->isChecked());
        QVERIFY(answerLeave(QMessageBox::Discard,[&]{workspace->back();})); QVERIFY(page->isVisible());
        QVERIFY(workspace->activate(key)); QCOMPARE(plain->toPlainText(),savedBody); QCOMPARE(title->text(),savedTitle); QVERIFY(!draft->dirty());
        plain->setPlainText("saved while leaving");
        QVERIFY(answerLeave(QMessageBox::Save,[&]{nav.at(workspacePageIndex(WorkspacePage::Projects))->click();})); QVERIFY(!draft->dirty()); nav.at(module)->click();
        QCOMPARE(workspace->currentKey(),key); QCOMPARE(plain->toPlainText(),QString("saved while leaving"));
        plain->setPlainText("embedded draft");
        auto *close = editor->findChild<QPushButton *>("contentClose");
        QVERIFY(answerLeave(QMessageBox::Cancel,[&]{close->click();})); QCOMPARE(plain->toPlainText(),QString("embedded draft"));
        saveEditor(editor); QVERIFY(!draft->dirty()); QVERIFY(editor->isVisible());
        plain->setPlainText("discard on close");
        QVERIFY(answerLeave(QMessageBox::Discard,[&]{close->click();})); QVERIFY(!editor->isVisible());
        QVERIFY(workspace->closeAll());
    }
    void attachingProtectsOtherModuleDraft() {
        MainWindow window; prepareWindow(window); const auto nav=window.findChildren<QPushButton *>("navButton");
        auto *projects=window.findChild<ProjectsPage *>(); auto *pw=ContentWorkspace::find(projects);
        nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        // A detachable content page still has to protect a clipboard draft when returning.
        auto *record = new QDialog;
        record->setWindowTitle("Project details");
        pw->present("project/test", record, projects);
        button(pw,QStringLiteral("独立打开"))->click(); auto *host=window.findChild<QDialog *>("contentWindow"); QVERIFY(host);
        nav.at(workspacePageIndex(WorkspacePage::Clipboard))->click(); auto *clipboard=window.findChild<ClipboardPage *>(); auto *bw=ContentWorkspace::find(clipboard);
        clipboard->findChild<QPushButton *>("clipboardNewItem")->click();
        auto *clip=bw->content(bw->currentKey()); clip->findChild<QPlainTextEdit *>("clipboardItemBody")->setPlainText("clipboard draft");
        QVERIFY(answerLeave(QMessageBox::Cancel,[&]{button(host,QStringLiteral("收回主窗口"))->click();}));
        QVERIFY(host->isVisible()); QVERIFY(clip->isVisible()); QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Clipboard))->isChecked());
        QCOMPARE(clip->findChild<QPlainTextEdit *>("clipboardItemBody")->toPlainText(),QString("clipboard draft"));
        QVERIFY(answerLeave(QMessageBox::Discard,[&]{button(host,QStringLiteral("收回主窗口"))->click();}));
        QVERIFY(!host->isVisible()); QVERIFY(record->isVisible()); QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Projects))->isChecked());
        QVERIFY(!dynamic_cast<DraftDialog *>(clip)->dirty());
        QVERIFY(pw->closeAll()); QVERIFY(bw->closeAll());
    }
    void repeatedContentLifecycle() {
        MainWindow window; prepareWindow(window);
        const auto nav=window.findChildren<QPushButton*>("navButton");
        auto *projects=window.findChild<ProjectsPage*>(); auto *pw=ContentWorkspace::find(projects);
        auto *clipboard=window.findChild<ClipboardPage*>(); auto *bw=ContentWorkspace::find(clipboard);
        qsizetype warmedWidgets=-1;
        const int cycles = TestSupport::repetitions(8, 40);
        for (int cycle=0;cycle<cycles;++cycle) {
            nav.at(workspacePageIndex(WorkspacePage::Projects))->click(); auto *tree=projects->findChild<QTreeWidget*>("workRecordList");
            tree->setCurrentItem(tree->topLevelItem(0)); tree->itemDoubleClicked(tree->currentItem(),0);
            QPointer<QDialog> record=pw->content(pw->currentKey()); QVERIFY(record);
            button(pw,QStringLiteral("关闭"))->click();
            QVERIFY(pw->currentKey().isEmpty());
            QTRY_VERIFY(projects->findChild<QPushButton*>("gitHistoryButton")->isEnabled());
            projects->findChild<QPushButton*>("gitHistoryButton")->click();
            auto *history=qobject_cast<GitHistoryWindow*>(pw->content(pw->currentKey())); QVERIFY(history);
            if (cycle%4==0) {
                auto *table=history->findChild<QTableView*>("gitCommits");
                QTRY_VERIFY_WITH_TIMEOUT(table->model()->rowCount()>0,15000);
                table->setCurrentIndex(table->model()->index(0,1)); table->doubleClicked(table->currentIndex());
                QVERIFY(pw->content(pw->currentKey())->findChild<QListWidget*>("gitFiles"));
            }
            QVERIFY(pw->closeAll()); QVERIFY(pw->closeAll());
            nav.at(workspacePageIndex(WorkspacePage::Clipboard))->click(); clipboard->findChild<QPushButton*>("clipboardNewItem")->click();
            QPointer<QDialog> draft=bw->content(bw->currentKey()); QVERIFY(draft);
            draft->setFocus(); QTest::keyClick(draft,Qt::Key_Escape);
            QVERIFY(bw->currentKey().isEmpty());
            window.findChild<QAbstractButton *>("closeToTrayEnabled")->setChecked(true);
            auto *tray=window.findChild<QSystemTrayIcon*>();
            if(tray && tray->isVisible())QVERIFY(!window.close()); else window.hide();
            QVERIFY(!window.isVisible()); window.showMainWindow();
            window.showMinimized(); window.showMainWindow(); QVERIFY(!window.isMinimized());
            QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete); QTest::qWait(25);
            QVERIFY(!record); QVERIFY(!draft);
            QCOMPARE(window.findChildren<QWidget*>("contentFrame").size(),0);
            QCOMPARE(window.findChildren<QDialog*>("contentWindow").size(),0);
            const auto count=QApplication::allWidgets().size();
            if(cycle==3)warmedWidgets=count;
            if(cycle>3)QVERIFY2(count<=warmedWidgets+2,"Content widgets accumulated between completed cycles");
        }
        window.findChild<QAbstractButton *>("closeToTrayEnabled")->setChecked(false); QVERIFY(window.close());
        qInfo()<<cycles<<"content cycles, detach/attach/host-close/Escape, Git cancellation and tray restore; no retained content widgets";
    }

    void homeDefaultLegacyEntriesUpdateAndTrayRestore() {
        MainWindow window;
        prepareWindow(window);
        const auto nav = window.findChildren<QPushButton *>("navButton");
        auto *stack = window.findChild<QStackedWidget *>("pageStack");
        auto *home = window.findChild<HomePage *>();
        auto *projects = window.findChild<ProjectsPage *>();
        auto *tools = window.findChild<AutomationPage *>();
        auto *clipboard = window.findChild<ClipboardPage *>();
        auto *settings = window.findChild<QScrollArea *>("settingsScroll");
        QVERIFY(stack && home && projects && tools && clipboard && settings);
        QCOMPARE(nav.size(), 5);
        QCOMPARE(stack->count(), 5);
        QCOMPARE(nav.at(0)->text(), QStringLiteral("主页"));
        QVERIFY(!nav.at(0)->icon().isNull());
        auto *replay = window.findChild<QPushButton *>("replaySplash");
        QVERIFY(replay && replay->isVisible());
        QVERIFY(replay->text().isEmpty());
        QCOMPARE(replay->accessibleName(), QStringLiteral("重播开场"));
        QCOMPARE(replay->icon().cacheKey(), window.windowIcon().cacheKey());
        QVERIFY(nav.at(3)->geometry().bottom() < replay->geometry().top());
        QVERIFY(replay->geometry().right() < nav.at(4)->geometry().left());
        QVERIFY(nav.at(4)->text().isEmpty());
        QCOMPARE(replay->geometry().center().y(), nav.at(4)->geometry().center().y());
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QVERIFY(home->isVisible() && nav.at(0)->isChecked());
        QVERIFY(nav.at(workspacePageIndex(WorkspacePage::Settings))->geometry().top()
                > nav.at(workspacePageIndex(WorkspacePage::Clipboard))->geometry().top());

        const auto verify = [&](WorkspacePage page, QWidget *target) {
            const int index = workspacePageIndex(page);
            nav.at(index)->click();
            QCoreApplication::processEvents();
            QCOMPARE(window.currentPage(), page);
            QCOMPARE(stack->currentIndex(), index);
            QVERIFY(nav.at(index)->isChecked());
            QVERIFY(target->isVisible());
        };
        verify(WorkspacePage::Projects, projects);
        projects->findChild<QPushButton *>("returnHomeButton")->click();
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        verify(WorkspacePage::Tools, tools);
        tools->findChild<QPushButton *>("returnHomeButton")->click();
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        verify(WorkspacePage::Clipboard, clipboard);
        verify(WorkspacePage::Settings, settings);
        verify(WorkspacePage::Home, home);
        QCOMPARE(window.findChild<ProjectsPage *>(), projects);
        QCOMPARE(window.findChild<AutomationPage *>(), tools);
        QCOMPARE(window.findChild<ClipboardPage *>(), clipboard);

        auto *update = window.findChild<UpdateWidget *>();
        auto *updateAction = window.findChild<QAction *>("viewUpdateAction");
        QVERIFY(update && updateAction);
        update->updateAvailableChanged(QStringLiteral("v99.0.0"));
        updateAction->trigger();
        QCOMPARE(window.currentPage(), WorkspacePage::Settings);
        QVERIFY(settings->isVisible());

        verify(WorkspacePage::Clipboard, clipboard);
        window.hide();
        window.showMainWindow();
        QCOMPARE(window.currentPage(), WorkspacePage::Clipboard);
        QVERIFY(clipboard->isVisible());
        window.showMinimized();
        window.showMainWindow();
        QCOMPARE(window.currentPage(), WorkspacePage::Clipboard);
        QVERIFY(!window.isMinimized());
    }

    void objectOpenOriginsAndLocalToolFailureIsolation() {
        AppDatabase db;
        QVERIFY(db.open());
        const int first = db.projects().first().id;
        int second = 0;
        QVERIFY(db.addProject(QStringLiteral("主动打开项目"), QString(), &second));
        AppDatabase::AutomationTool tool;
        tool.externalId = QStringLiteral("local-with-unavailable-state");
        tool.name = QStringLiteral("本地工具概览");
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = QStringLiteral("manifest.json");
        tool.statePath = QStringLiteral("Z:/not-available/state.json");
        int toolId = 0;
        QVERIFY(db.addAutomationTool(tool, &toolId));
        ToolIdentity identity;
        for (const auto &candidate : db.automationTools())
            if (candidate.id == toolId) identity = ToolIdentity::fromTool(candidate);
        auto otherTool = tool;
        otherTool.externalId = QStringLiteral("programmatic-other-tool");
        otherTool.name = QStringLiteral("程序选择的另一工具");
        int otherToolId = 0;
        QVERIFY(db.addAutomationTool(otherTool, &otherToolId));
        ToolIdentity otherIdentity;
        for (const auto &candidate : db.automationTools())
            if (candidate.id == otherToolId) otherIdentity = ToolIdentity::fromTool(candidate);

        MainWindow window;
        prepareWindow(window);
        auto workspace = db.workspaceRepository();
        QString error;
        QVERIFY(window.workspaceNavigator().openProject(second, AccessOrigin::Restore, &error));
        QCOMPARE(window.currentPage(), WorkspacePage::Projects);
        QVERIFY(workspace.recentObjects(RecentKind::Project).isEmpty());
        QVERIFY(window.workspaceNavigator().openTool(identity, AccessOrigin::Background, &error));
        QCOMPARE(window.currentPage(), WorkspacePage::Tools);
        QVERIFY(workspace.recentObjects(RecentKind::Tool).isEmpty());

        QVERIFY(!window.workspaceNavigator().openProject(999999, AccessOrigin::UserOpen, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(window.currentPage(), WorkspacePage::Tools);

        QVERIFY(window.workspaceNavigator().openProject(second, AccessOrigin::UserOpen, &error));
        auto recentProjects = workspace.recentObjects(RecentKind::Project);
        QCOMPARE(recentProjects.size(), 1);
        QCOMPARE(recentProjects.first().ref.stableKey, QString::number(second));

        auto *projectList = window.findChild<QListWidget *>("projectList");
        QListWidgetItem *firstItem = nullptr;
        QListWidgetItem *secondItem = nullptr;
        for (int row = 0; row < projectList->count(); ++row) {
            auto *item = projectList->item(row);
            if (item->data(Qt::UserRole).toInt() == first) firstItem = item;
            if (item->data(Qt::UserRole).toInt() == second) secondItem = item;
        }
        QVERIFY(firstItem && secondItem);
        projectList->setCurrentItem(firstItem); // Programmatic selection is not UserOpen.
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().ref.stableKey, QString::number(second));
        projectList->setFocus();
        QTest::keyClick(projectList, Qt::Key_Return);
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().ref.stableKey, QString::number(first));
        QTest::mouseClick(projectList->viewport(), Qt::LeftButton, Qt::NoModifier,
                          projectList->visualItemRect(secondItem).center());
        QCOMPARE(workspace.recentObjects(RecentKind::Project).first().ref.stableKey, QString::number(second));

        // A missing/unreachable state file is shown as state failure, but the
        // locally registered tool overview itself opens and is recorded.
        QVERIFY(window.workspaceNavigator().openTool(identity, AccessOrigin::UserOpen, &error));
        QCOMPARE(window.currentPage(), WorkspacePage::Tools);
        QCOMPARE(window.findChild<AutomationPage *>()->currentToolId(), toolId);
        QCOMPARE(workspace.recentObjects(RecentKind::Tool).size(), 1);
        QVERIFY(window.showHome());
        auto *recentTools = window.findChild<QListWidget *>("recentTools");
        QVERIFY(recentTools && recentTools->count() == 1);
        QTest::mouseClick(recentTools->viewport(), Qt::LeftButton, Qt::NoModifier,
                          recentTools->visualItemRect(recentTools->item(0)).center());
        QTRY_COMPARE(window.currentPage(), WorkspacePage::Tools);
        QCOMPARE(window.findChild<AutomationPage *>()->currentToolId(), toolId);

        auto *tree = window.findChild<QTreeWidget *>("toolTree");
        QTreeWidgetItem *toolItem = nullptr;
        QTreeWidgetItem *otherItem = nullptr;
        for (int group = 0; group < tree->topLevelItemCount(); ++group) {
            auto *parent = tree->topLevelItem(group);
            for (int child = 0; child < parent->childCount(); ++child) {
                auto *candidate = parent->child(child);
                const int id = candidate->data(0, Qt::UserRole).toInt();
                if (id == toolId) toolItem = candidate;
                if (id == otherToolId) otherItem = candidate;
            }
        }
        QVERIFY(toolItem && otherItem && toolItem != otherItem);
        const auto beforeProgrammatic = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(beforeProgrammatic.size(), 1);
        QCOMPARE(window.findChild<AutomationPage *>()->currentToolId(), toolId);
        tree->setCurrentItem(otherItem); // A real non-current programmatic selection.
        const auto afterProgrammatic = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(afterProgrammatic.size(), beforeProgrammatic.size());
        QCOMPARE(afterProgrammatic.first().ref.stableKey, beforeProgrammatic.first().ref.stableKey);
        QCOMPARE(afterProgrammatic.first().sequence, beforeProgrammatic.first().sequence);
        const auto beforeKeyboard = afterProgrammatic.first();
        tree->setFocus();
        QTest::keyClick(tree, Qt::Key_Return);
        const auto afterKeyboard = workspace.recentObjects(RecentKind::Tool);
        QCOMPARE(afterKeyboard.first().ref.stableKey, otherIdentity.canonicalKey());
        QVERIFY(afterKeyboard.first().sequence > beforeKeyboard.sequence);
    }
};
static int runResourceProbe(QApplication &app) {
    seed();
    if(app.arguments().contains("--probe-listener")){
        if(QApplication::platformName()!="offscreen")qFatal("listener probe must use isolated offscreen clipboard");
        AppDatabase db;QString error;if(!db.open(&error))qFatal("probe db");db.setSetting("clipboard.monitor","true");
    }
    MainWindow window; prepareWindow(window);
    window.setWindowTitle(QStringLiteral("Orchestrate v%1 隔离资源测试").arg(QStringLiteral(ORCHESTRATE_VERSION)));
    auto mark=[&](const QString &phase) {
        QSaveFile file(app.applicationDirPath()+"/probe-state.json");
        if(!file.open(QIODevice::WriteOnly))qFatal("probe state unavailable");
        file.write(QJsonDocument(QJsonObject{{"phase",phase},{"pid",double(app.applicationPid())},
            {"visible",window.isVisible()},{"minimized",window.isMinimized()},
            {"content_frames",window.findChildren<QWidget*>("contentFrame").size()},
            {"widgets",QApplication::allWidgets().size()}}).toJson()); file.commit();
    };
    auto hide=[&] {
        if (auto *toggle = window.findChild<QAbstractButton *>("closeToTrayEnabled")) toggle->setChecked(true);
        auto *tray=window.findChild<QSystemTrayIcon*>();
        if(tray && tray->isVisible())window.close(); else window.hide();
        if(window.isVisible())qFatal("probe did not hide");
    };
    QTimer::singleShot(5000,&window,[&]{hide();mark("baseline_hidden");});
    QTimer::singleShot(50000,&window,[&]{
        mark("opening_contents"); window.showMainWindow();
        auto nav=window.findChildren<QPushButton*>("navButton"); nav.at(workspacePageIndex(WorkspacePage::Projects))->click();
        auto *projects=window.findChild<ProjectsPage*>();auto *pw=ContentWorkspace::find(projects);
        auto *tree=projects->findChild<QTreeWidget*>("workRecordList");tree->setCurrentItem(tree->topLevelItem(0));tree->itemDoubleClicked(tree->currentItem(),0);pw->back();
        QTRY_VERIFY(projects->findChild<QPushButton*>("gitHistoryButton")->isEnabled());
        projects->findChild<QPushButton*>("gitHistoryButton")->click();
        QTimer::singleShot(1800,&window,[&,projects]{
            if(auto *history=window.findChild<GitHistoryWindow*>()){
                auto *table=history->findChild<QTableView*>("gitCommits");
                if(table->model()->rowCount()>0){table->setCurrentIndex(table->model()->index(0,1));table->doubleClicked(table->currentIndex());}
            }
        });
        QTimer::singleShot(7000,&window,[&]{
            window.findChildren<QPushButton*>("navButton").at(workspacePageIndex(WorkspacePage::Clipboard))->click();
            window.findChild<ClipboardPage*>()->findChild<QPushButton*>("clipboardNewItem")->click();
            for(int i=0;i<20;++i){window.hide();window.showMainWindow();window.showMinimized();window.showMainWindow();}
            hide();mark("retained_hidden");
        });
    });
    QTimer::singleShot(180000,&window,[&]{
        mark("closing_contents");window.showMainWindow();
        for(auto *workspace:window.findChildren<ContentWorkspace*>())if(!workspace->closeAll())qFatal("unexpected dirty probe");
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);hide();
        QTimer::singleShot(3000,&window,[&]{mark("released_hidden");});
    });
    QTimer::singleShot(305000,&window,[&]{mark("complete");app.quit();});
    return app.exec();
}
int main(int argc,char **argv) {
    if (argc == 2 && QByteArray(argv[1]) == "--tray-worker") {
        QThread::msleep(450);
        QTextStream(stdout) << "completed-in-tray" << Qt::endl;
        return 0;
    }
    QApplication app(argc,argv); app.setApplicationName("WorkspaceNavigationTest"); app.setOrganizationName("OrchestrateTests");
    app.setApplicationDisplayName(QStringLiteral(ORCHESTRATE_APP_NAME));
    QStandardPaths::setTestModeEnabled(true); app.setStyle("Fusion");
    for (const auto &font:{"msyh.ttc","msyhbd.ttc","segoeui.ttf","consola.ttf"}) TestSupport::loadSystemFont(font);
    UiTheme::install(app); QDir().mkpath(app.applicationDirPath()+"/artifacts");
    if (QFileInfo(app.applicationDirPath()).fileName()!="workspace-navigation-test") return 2;
    if (app.arguments().contains("--resource-probe")) return runResourceProbe(app);
    if (app.arguments().contains("--ui-preview")) {
        seed();
        MainWindow window;
        prepareWindow(window);
        window.setWindowTitle(QStringLiteral("Orchestrate v%1 · 隔离验收").arg(QStringLiteral(ORCHESTRATE_VERSION)));
        return app.exec();
    }
    app.setQuitOnLastWindowClosed(false); WorkspaceNavigationTest test; return QTest::qExec(&test,argc,argv);
}
#include "test_workspace_navigation.moc"
