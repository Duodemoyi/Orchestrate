#include "mainwindow.h"
#include "data/workspacerepository.h"
#include "version.h"
#include "test_support.h"
#include "test_skin_fixture.h"
#include "ui/motion.h"
#include "ui/theme.h"
#include "platform/fileaccess.h"
#include "pages/collaborationrecorddialog.h"
#include "pages/recordbodypages.h"
#include "update/updatewidget.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "platform/globalshortcut.h"
#include <QAbstractButton>
#include <QButtonGroup>
#include <QToolButton>
#include <QCloseEvent>
#include <QLabel>
#include <QSystemTrayIcon>
#include "pages/projectspage.h"
#include "pages/automationpage.h"
#include "pages/clipboardpage.h"
#include "widgets/headingtext.h"
#include "widgets/headingtextedit.h"
#include "widgets/markdownedit.h"
#include "widgets/mathpreview.h"
#include "widgets/persistenttextzoom.h"
#include "widgets/recordimagestore.h"
#include "widgets/siblingorderview.h"
#include "widgets/styledtitleedit.h"
#include <QPainter>

#include <QApplication>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QAccessible>
#include <QAction>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include "ui/contentworkspace.h"
#include <QDateTimeEdit>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QMenu>
#include <QMimeData>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSplitter>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QWheelEvent>
#include <QWindow>
#include <QScreen>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <QtMath>
#include <functional>
#include <memory>
#include <stdexcept>

namespace {
int countColor(const QImage &img, const QColor &color)
{
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            if (img.pixelColor(x, y) == color) ++count;
        }
    }
    return count;
}
int formulaImageCount(const QTextDocument *document)
{
    int count = 0;
    for (auto block = document->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            if (it.fragment().charFormat().isImageFormat()) ++count;
        }
    }
    return count;
}
void require(bool ok, const QString &message)
{
    if (!ok) throw std::runtime_error(message.toStdString());
}
QString fixture(const QString &path)
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(path);
}
QPushButton *button(QWidget &root, const QString &text)
{
    for (auto *candidate : root.findChildren<QPushButton *>()) {
        if (candidate->isVisible() && (candidate->text() == text
            || (candidate->text().isEmpty() && candidate->accessibleName() == text))) return candidate;
    }
    for (auto *candidate : root.findChildren<QPushButton *>()) {
        if (candidate->text() == text) return candidate;
    }
    throw std::runtime_error((QStringLiteral("Missing button: ") + text).toStdString());
}
using TestSupport::capture;
void saveDialog(QDialog &dialog)
{
    if (!qobject_cast<CollaborationRecordDialog *>(&dialog) && !dynamic_cast<DraftDialog *>(&dialog)) {
        button(dialog, QStringLiteral("保存"))->click();
        return;
    }
    dialog.window()->activateWindow(); QTest::qWait(20);
    auto *focus = dialog.focusWidget();
    if (!focus || !focus->isVisible()) focus = &dialog;
    focus->setFocus();
    QTest::keyClick(focus, Qt::Key_S, Qt::ControlModifier);
}
void interact(const QString &title, const std::function<void(QDialog &)> &handler,
              const std::function<void()> &action)
{
    QTimer timer;
    bool handled = false;
    QString error;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) {
            for (auto *widget:QApplication::allWidgets()) {
                auto *candidate=qobject_cast<QDialog*>(widget);
                if (candidate && candidate->isVisible() && candidate->windowTitle()==title) { dialog=candidate; break; }
            }
        }
        if (!dialog) return;
        if (dialog->windowTitle() != title || handled) {
            error = QStringLiteral("Unexpected dialog: ") + dialog->windowTitle();
            dialog->reject();
            return;
        }
        handled = true;
        timer.stop(); // Allow the handler to exercise a nested confirmation dialog.
        try {
            handler(*dialog);
            if (auto *draft=dynamic_cast<DraftDialog *> (dialog); draft && dialog->isVisible()
                && (!draft->dirty || !draft->dirty())) dialog->reject();
            // Hosted editors keep saved content open; finish the legacy one-shot interaction.
            if (!dialog->isWindow() && dialog->isVisible() && dialog->property("contentKey").isValid()
                && dialog->objectName()!=QStringLiteral("collaborationRecordDialog")) dialog->QDialog::reject();
        }
        catch (const std::exception &failure) {
            error = QString::fromUtf8(failure.what());
            dialog->QDialog::reject();
        }
    });
    timer.start(20);
    action();
    if (!handled) handled = QTest::qWaitFor([&] { return handled; }, 3000);
    require(handled, QStringLiteral("Expected dialog was not opened"));
    require(error.isEmpty(), error);
}
HeadingTextEdit *dialogEditor(QDialog &dialog)
{
    HeadingTextEdit *editor = nullptr;
    if (qobject_cast<CollaborationRecordDialog *>(&dialog)) {
        auto *pages = dialog.findChild<RecordBodyPages *>();
        if (pages->pages().isEmpty()) {
            dialog.findChild<QLineEdit *>("recordFirstPageName")->setText(QStringLiteral("要点"));
            dialog.findChild<QPushButton *>("recordCreateFirst")->click();
        }
        editor = pages->currentEditor();
    } else {
        editor = dialog.findChild<HeadingTextEdit *>();
    }
    require(editor != nullptr, QStringLiteral("Heading body editor missing from dialog"));
    return editor;
}
void interactMenu(const std::function<void(QMenu &)> &handler, const std::function<void()> &action)
{
    QTimer timer;
    QString error;
    bool handled = false;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        timer.stop();
        handled = true;
        try { handler(*menu); }
        catch (const std::exception &failure) { error = QString::fromUtf8(failure.what()); }
        menu->close();
    });
    timer.start(20);
    action();
    if (!handled) handled = QTest::qWaitFor([&] { return handled; }, 3000);
    require(handled && error.isEmpty(), QStringLiteral("Context menu failed: ") + error);
}
QAction *menuAction(QMenu &menu, const QString &text)
{
    for (auto *action : menu.actions()) if (action->text() == text) return action;
    throw std::runtime_error((QStringLiteral("Missing action: ") + text).toStdString());
}
void openProjectSettings(QWidget &window, QListWidgetItem *target = nullptr)
{
    auto *list = window.findChild<QListWidget *>(QStringLiteral("projectList"));
    require(list && list->currentItem(), QStringLiteral("Project selection missing"));
    if (!target) target = list->currentItem();
    interactMenu([&](QMenu &menu) {
        require(menu.actions().last()->text() == QStringLiteral("项目设置"), QStringLiteral("Settings must be last"));
        menuAction(menu, QStringLiteral("项目设置"))->trigger();
    }, [&] { list->customContextMenuRequested(list->visualItemRect(target).center()); });
}
void enterEdit(HeadingTextEdit *editor)
{
    for (auto *parent=editor->parentWidget(); parent; parent=parent->parentWidget()) {
        if (dynamic_cast<DraftDialog *>(parent)) {
            require(!editor->isPreviewMode(),QStringLiteral("Editor must open directly editable"));
            require(!editor->findChild<QTabBar *>("headingModeTabs")->isVisible(),QStringLiteral("Mode tabs still visible"));
            return;
        }
    }
    require(editor->isPreviewMode(),QStringLiteral("Existing record did not open in preview"));
    auto *preview=editor->findChild<QTextEdit *>(QStringLiteral("headingPreview"));
    require(preview && preview->isReadOnly(),QStringLiteral("Preview is editable"));
    const QString original=editor->toPlainText();
    QTest::keyClicks(preview,"unwanted edit");
    require(editor->toPlainText()==original,QStringLiteral("Typing changed preview content"));
    auto *tabs=editor->findChild<QTabBar *>(QStringLiteral("headingModeTabs"));
    require(tabs && tabs->tabRect(0).height()>=36,QStringLiteral("Mode tabs too small"));
    QTest::mouseClick(tabs,Qt::LeftButton,Qt::NoModifier,tabs->tabRect(1).center());
    require(!editor->isPreviewMode(),QStringLiteral("Edit tab did not activate"));
}
void sendWheel(QWidget *viewport, int angleDelta, Qt::KeyboardModifiers modifiers = Qt::ControlModifier,
               int pixelDelta = 0)
{
    const QPoint position = viewport->rect().center();
    QWheelEvent event(position, viewport->mapToGlobal(position), QPoint(0, pixelDelta), QPoint(0, angleDelta),
                      Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
    QApplication::sendEvent(viewport, &event);
    QCoreApplication::processEvents();
}
const QString sample = QStringLiteral("# 今日进展\n完成基础验证。\n## 下一阶段\n继续整理资料。\n### 注意事项\n保留原文 <b>不是粗体</b> 与 **星号**。");
}

class DirectoryUrlRecorder final : public QObject
{
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void record(const QUrl &url) { urls.append(url); }
};

class HeadingTextTest final : public QObject
{
    Q_OBJECT
private slots:
    void init()
    {
        for (const auto &suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm")}) {
            const QString path = fixture(QStringLiteral("data/orchestrate.sqlite3") + suffix);
            QVERIFY(!QFileInfo::exists(path) || QFile::remove(path));
        }
        database_ = std::make_unique<AppDatabase>();
        QString error;
        QVERIFY2(database_->open(&error), qPrintable(error));
    }
    void cleanup() { database_.reset(); }

    void repeatedWorkspaceLifecycle()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        QVERIFY(database_->setSetting("clipboard.monitor", "false"));
        qsizetype warmedWidgetCount = -1;
        const int lifetimes = TestSupport::repetitions(3, 12);
        const int cycles = TestSupport::repetitions(4, 20);
        for (int generation = 0; generation < lifetimes; ++generation) {
            auto window = std::make_unique<MainWindow>();
            QPointer<QWidget> guard(window.get());
            window->show();
            const auto navigation = window->findChildren<QPushButton *>("navButton");
            auto *toggle = window->findChild<QPushButton *>("sidebarToggle");
            auto *settings = window->findChild<QPushButton *>("clipboardSettings");
            auto *listening = window->findChild<QAction *>("clipboardListening");
            QVERIFY(navigation.size() == 5 && toggle && settings && listening);
            for (int cycle = 0; cycle < cycles; ++cycle) {
                for (auto *button : navigation) {
                    button->click();
                    QCoreApplication::processEvents();
                    QVERIFY(button->isChecked());
                }
                navigation.at(workspacePageIndex(WorkspacePage::Clipboard))->click();
                settings->menu()->popup(settings->mapToGlobal(QPoint(0, 0)));
                QCoreApplication::processEvents();
                settings->menu()->hide();
                if (QApplication::platformName() == "offscreen") {
                    listening->trigger();
                    listening->trigger();
                    QVERIFY(!listening->isChecked());
                }
                toggle->click(); toggle->click();
                window->hide(); window->show();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                QCoreApplication::processEvents();
            }
            window.reset();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCoreApplication::processEvents();
            QVERIFY(guard.isNull());
            const auto remaining = QApplication::allWidgets().size();
            if (warmedWidgetCount < 0) warmedWidgetCount = remaining;
            QVERIFY2(remaining <= warmedWidgetCount + 2, "Widgets accumulated after destroying the workspace");
        }
        qInfo() << lifetimes << "window lifetimes," << lifetimes * cycles * 5
                << "page changes; no widget accumulation";
    }

    void nativeCaptionRepaint()
    {
#ifdef Q_OS_WIN
        if (QApplication::platformName() != "windows") QSKIP("Requires the Windows platform");
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        window.showMainWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(300);
        const auto hwnd = reinterpret_cast<HWND>(window.winId());
        auto checkCaption = [&](const QString &stage) {
            QCoreApplication::processEvents();
            // Closing to the tray may destroy the native surface.
            const auto current = reinterpret_cast<HWND>(window.internalWinId());
            if (!current || !IsWindowVisible(current)) return false;
            const auto frame = window.screen()->grabWindow(window.winId()).toImage();
            frame.save(fixture("artifacts/native-caption-" + stage + ".png"));
            const qreal scale = frame.devicePixelRatio();
            int sampleEnd = window.width() - 180;
            if (auto *buildName = window.findChild<QLabel *>("devBuildName"))
                sampleEnd = qMin(sampleEnd, buildName->mapTo(&window, QPoint()).x());
            int matching = 0, total = 0;
            for (int y = qRound(8*scale); y < qRound(24*scale); ++y) {
                for (int x = qRound(80*scale); x < qRound(sampleEnd*scale); ++x) {
                    ++total;
                    const QColor expected(UiTheme::Sidebar);
                    if (frame.pixelColor(x,y).rgb() == expected.rgb()) ++matching;
                }
            }
            qInfo() << stage << "clean header pixels" << matching << "/" << total
                    << "native style" << Qt::hex << GetWindowLongPtrW(current, GWL_STYLE)
                    << "Qt flags" << window.windowHandle()->flags();
            return total > 0 && matching * 100 >= total * 99;
        };
        QVERIFY(checkCaption("initial"));
        for (bool active : {false, true}) {
            SendMessageW(hwnd, WM_NCACTIVATE, active, 0);
            QVERIFY2(checkCaption(active ? "active" : "inactive"), "System caption overwrote the integrated header");
        }
        RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
        QVERIFY(checkCaption("redraw"));
        window.showMaximized(); QTest::qWait(200);
        QVERIFY(checkCaption("maximized"));
        window.showNormal(); QTest::qWait(200);
        QVERIFY(checkCaption("restored"));
        window.showMinimized(); QTest::qWait(100);
        window.showMainWindow(); QTest::qWait(200);
        QVERIFY(checkCaption("from-minimized"));
        window.close(); QTest::qWait(100);
        window.showMainWindow(); QTest::qWait(200);
        QVERIFY(checkCaption("from-tray"));
#endif
    }

    void primaryKeyboardFocus()
    {
        int project = 0;
        QVERIFY(database_->addProject(QStringLiteral("焦点验收"), QString(), &project));
        QVERIFY(database_->setSetting("projects.last_selected", QString::number(project)));
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        window.show();
        const auto navigation = window.findChildren<QPushButton *>("navButton");
        for (int page : {workspacePageIndex(WorkspacePage::Projects), workspacePageIndex(WorkspacePage::Clipboard)}) {
            navigation.at(page)->click();
            QCoreApplication::processEvents();
            auto *target = page == workspacePageIndex(WorkspacePage::Projects)
                ? button(*window.findChild<ProjectsPage *>(), QStringLiteral("添加记录"))
                : window.findChild<QPushButton *>("clipboardNewItem");
            QVERIFY(target && target->isEnabled() && target->isVisible());
            target->setFocus();
            QTest::keyClick(target, Qt::Key_Tab, Qt::ShiftModifier);
            QVERIFY(QApplication::focusWidget() != target);
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            QCOMPARE(QApplication::focusWidget(), target);
            QCoreApplication::processEvents();
            auto frame = target->grab().toImage();
            QCOMPARE(frame.pixelColor(0, frame.height()/2), QColor(UiTheme::Accent));
            capture(window, page == workspacePageIndex(WorkspacePage::Projects)
                ? QStringLiteral("seamless-primary-focus-record") : QStringLiteral("seamless-primary-focus-new"));
            target->setEnabled(false);
            QCoreApplication::processEvents();
            frame = target->grab().toImage();
            QCOMPARE(frame.pixelColor(0, frame.height()/2), QColor(UiTheme::Border));
            target->setEnabled(true);
        }
    }

    void notificationOpensItsOwnTool()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        AppDatabase::AutomationTool first;
        first.name = QStringLiteral("同名工具");
        first.externalId = "fixture-first";
        first.targetType = "windows-local";
        first.registrationPath = "first.json";
        auto second = first;
        second.externalId = "fixture-second";
        second.registrationPath = "second.json";
        QVERIFY(database_->addAutomationTool(first, &first.id));
        QVERIFY(database_->addAutomationTool(second, &second.id));
        MainWindow window;
        auto *page = window.findChild<AutomationPage *>();
        QVERIFY(page);
        auto popup = []() -> QWidget * {
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->objectName() == "taskNotification" && widget->isVisible()) return widget;
            return nullptr;
        };
        auto send = [&](const AppDatabase::AutomationTool &tool) {
            emit page->desktopNotificationRequested({RunId::create(), tool.id, RunOutcomeKind::Succeeded,
                tool.name, QStringLiteral("后台任务"), ToolIdentity::fromTool(tool).canonicalKey()});
        };
        window.showMainWindow();
        window.hide();
        window.findChild<QPushButton *>("previewTaskNotification")->click();
        QVERIFY(popup());
        QTest::mouseClick(popup(), Qt::LeftButton);
        QVERIFY(!window.isVisible());
        send(first);
        send(second);
        QVERIFY(popup() && !window.isVisible());
        QVERIFY(database_->workspaceRepository().recentObjects(RecentKind::Tool).isEmpty());
        QTest::mouseClick(popup(), Qt::LeftButton);
        QTRY_VERIFY(window.mainWindowVisible());
        QCOMPARE(window.currentPage(), WorkspacePage::Tools);
        QCOMPARE(page->currentToolId(), first.id);
        QVERIFY(popup());
        QTest::mouseClick(popup(), Qt::LeftButton);
        QVERIFY(!popup());
        QCOMPARE(page->currentToolId(), second.id);
        auto recent = database_->workspaceRepository().recentObjects(RecentKind::Tool);
        QCOMPARE(recent.size(), 2);
        QCOMPARE(recent.first().ref.stableKey, ToolIdentity::fromTool(second).canonicalKey());
        QVERIFY(window.showHome());
        send(first);
        QTest::mouseClick(popup()->findChild<QAbstractButton *>("dismissTaskNotification"), Qt::LeftButton);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        send(first);
        first.externalId = "different-target";
        QVERIFY(database_->updateAutomationTool(first));
        QTest::mouseClick(popup(), Qt::LeftButton);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        send(second);
        QVERIFY(database_->deleteAutomationTool(second.id));
        QTest::mouseClick(popup(), Qt::LeftButton);
        QCOMPARE(window.currentPage(), WorkspacePage::Home);
        QVERIFY(!page->hasRunningCommands());
    }

    void themedTaskNotifications()
    {
        for (const auto *key : {"global_shortcut_enabled", "quick_clipboard_enabled",
                                "screen_ocr_enabled", "clipboard.monitor"})
            QVERIFY(database_->setSetting(key, "false"));
        auto window = std::make_unique<MainWindow>();
        QVERIFY(window->ready());
        window->showMainWindow();
        auto *page = window->findChild<AutomationPage *>();
        auto *tray = window->findChild<QSystemTrayIcon *>();
        QVERIFY(page && tray);
        const auto originalThemes = UiTheme::installedThemes();
        const auto palette = UiTheme::paletteId();
        const auto layout = UiTheme::layoutId();
        const auto motion = UiMotion::instance().preference();
        const auto restore = qScopeGuard([&] {
            UiMotion::instance().setPreference(motion);
            UiTheme::setInstalledThemes(originalThemes);
            UiTheme::apply(*qApp, palette, layout);
        });
        UiTheme::apply(*qApp, "paper", "standard");
        QCoreApplication::processEvents();
        auto *focus = window->focusWidget();
        const auto send = [&](const QString &tool, const QString &command, RunOutcomeKind result) {
            emit page->desktopNotificationRequested({RunId::create(), 1, result, tool, command});
        };
        const auto popup = []() -> QWidget * {
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->objectName() == "taskNotification" && widget->isVisible()) return widget;
            return nullptr;
        };
        const QString exporter = QStringLiteral("实验记录导出工具");
        auto *preview = window->findChild<QPushButton *>("previewTaskNotification");
        QVERIFY(preview);
        preview->click();
        QVERIFY(popup() && popup()->accessibleName().contains(QStringLiteral("预览")));
        preview->click();
        send(exporter, QStringLiteral("导出记录"), RunOutcomeKind::Succeeded);
        QPointer<QWidget> notice = popup();
        QVERIFY(notice && !notice->parentWidget());
        QVERIFY(notice->accessibleName().contains(exporter));
        QVERIFY(notice->accessibleName().contains(QStringLiteral("导出记录")));
        QVERIFY(notice->testAttribute(Qt::WA_ShowWithoutActivating));
        QVERIFY(!notice->testAttribute(Qt::WA_QuitOnClose));
        QVERIFY(notice->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
        QTRY_COMPARE(notice->windowOpacity(), 1.0);
        QVERIFY(!notice->isActiveWindow());
        QCOMPARE(window->focusWidget(), focus);
        const QRect desktop = notice->screen()->availableGeometry();
        QVERIFY(desktop.contains(notice->frameGeometry()));
        QCOMPARE(desktop.right() - notice->geometry().right(), desktop.bottom() - notice->geometry().bottom());
        auto *dismiss = notice->findChild<QAbstractButton *>("dismissTaskNotification");
        QVERIFY(dismiss && !dismiss->accessibleName().isEmpty());
        const auto capture = [&](const QString &name, const QString &result) {
            QVERIFY(notice->accessibleName().contains(result));
            TestSupport::capture(*notice, "notice-" + name);
            const auto pixels = notice->grab().toImage();
            QVERIFY(countColor(pixels, UiTheme::Background) > pixels.width() * pixels.height() / 2);
            QVERIFY(countColor(pixels, UiTheme::Accent) > 0);
        };
        capture("paper", QStringLiteral("成功"));
        const auto paperSize = notice->size();
        UiTheme::apply(*qApp, "mist", "compact");
        QTRY_VERIFY(notice->height() < paperSize.height());
        capture("mist-compact", QStringLiteral("成功"));
        QTest::mouseClick(dismiss, Qt::LeftButton);
        QVERIFY(!popup());

        // A hidden workspace and even a missing tray must not hide the popup.
        window->hide();
        tray->hide();
        UiMotion::instance().setPreference(UiMotion::Preference::Off);
        UiTheme::apply(*qApp, "mist", "standard");
        send(QStringLiteral("文档同步工具"), QStringLiteral("同步文档"), RunOutcomeKind::Failed);
        send(exporter, QStringLiteral("批量导出"), RunOutcomeKind::PartialSuccess);
        send(exporter, QStringLiteral("导出记录"), RunOutcomeKind::Cancelled);
        send(exporter, QStringLiteral("定时导出项目记录"), RunOutcomeKind::Indeterminate);
        send(QStringLiteral("工具").repeated(60), QStringLiteral("命令").repeated(80), RunOutcomeKind::TerminalOpened);
        QCOMPARE(popup(), notice.data());
        QCOMPARE(notice->windowOpacity(), 1.0);
        QVERIFY(!window->isVisible());
        capture("mist", QStringLiteral("失败"));
        QTest::mouseClick(dismiss, Qt::LeftButton);
        capture("partial", QStringLiteral("部分成功"));
        QTest::mouseClick(dismiss, Qt::LeftButton);
        capture("cancelled", QStringLiteral("已取消"));
        QTest::mouseClick(dismiss, Qt::LeftButton);
        UiTheme::setInstalledThemes({TestSkinFixture::theme()});
        UiTheme::apply(*qApp, TestSkinFixture::Id, "standard");
        capture("night", QStringLiteral("结果未确认"));
        QTest::mouseClick(dismiss, Qt::LeftButton);
        capture("long", QStringLiteral("已打开终端"));
        QVERIFY(notice->accessibleName().contains(QStringLiteral("命令").repeated(80)));
        QVERIFY(!window->isVisible());
        QTest::mouseClick(dismiss, Qt::LeftButton);
        QVERIFY(!popup());
        send(exporter, QStringLiteral("导出记录"), RunOutcomeKind::Succeeded);
        auto *expiry = notice->findChild<QTimer *>("taskNotificationExpiry");
        QVERIFY(expiry && expiry->isSingleShot());
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(notice, &leave);
        QVERIFY(expiry->isActive());
        QCOMPARE(expiry->interval(), 8000);
        QEnterEvent enter(QPointF(1, 2), QPointF(1, 2), QPointF(1, 2));
        QCoreApplication::sendEvent(notice, &enter);
        QVERIFY(!expiry->isActive());
        QCoreApplication::sendEvent(notice, &leave);
        QVERIFY(expiry->isActive());
        expiry->setInterval(40);
        QTRY_VERIFY_WITH_TIMEOUT(!popup(), 1000);
        window.reset();
        QVERIFY(notice.isNull());
    }

    void unifiedHeaderNavigation()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        window.show();
        auto *toggle = window.findChild<QPushButton *>("sidebarToggle");
        auto *header = window.findChild<QWidget *>("windowHeader");
        auto *sidebar = window.findChild<QWidget *>("sidebar");
        const auto navigation = window.findChildren<QPushButton *>("navButton");
        QVERIFY(toggle && header && sidebar);
        QCOMPARE(navigation.size(), 5);
        QVERIFY(window.findChildren<QLabel *>("pageTitle").isEmpty());
        const QString name = QStringLiteral(ORCHESTRATE_APP_NAME);
        QCOMPARE(window.windowTitle(), name);
        const auto headerLabels = header->findChildren<QLabel *>();
        QCOMPARE(headerLabels.size(), ORCHESTRATE_DEV_BUILD ? 1 : 0);
        QVERIFY(!header->findChild<QLabel *>(QStringLiteral("windowBrand")));
        auto *replay = sidebar->findChild<QPushButton *>(QStringLiteral("replaySplash"));
        QVERIFY(replay && !replay->icon().isNull() && !replay->isCheckable());
        if (ORCHESTRATE_DEV_BUILD) {
            auto *buildName = header->findChild<QLabel *>(QStringLiteral("devBuildName"));
            QVERIFY(buildName);
            QCOMPARE(buildName->text(), name);
            QVERIFY(buildName->isVisible());
        } else {
            QVERIFY(!header->findChild<QLabel *>(QStringLiteral("devBuildName")));
        }
        const auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(tray && tray->contextMenu());
        if (QSystemTrayIcon::isSystemTrayAvailable())
            QCOMPARE(tray->toolTip(), name);
        else
            QVERIFY(!tray->isVisible());
        QVERIFY(menuAction(*tray->contextMenu(), QStringLiteral("打开 %1").arg(name)));
        QVERIFY(menuAction(*tray->contextMenu(), QStringLiteral("退出 %1").arg(name)));
        QCOMPARE(header->findChildren<QPushButton *>().size(), 1);
        for (const QSize size : {QSize(1180,760), QSize(980,640)}) {
            window.resize(size);
            QCoreApplication::processEvents();
            // Leave room for the focus ring between the window edge and the header separator.
            toggle->setFocus(Qt::TabFocusReason);
            const auto headerArea = header->contentsRect();
            QVERIFY(toggle->geometry().top() - headerArea.top() >= 3);
            QVERIFY(headerArea.bottom() - toggle->geometry().bottom() >= 3);
            QVERIFY(toggle->width() >= 32 && toggle->height() >= 30);
            const QPoint togglePosition = toggle->mapTo(&window, QPoint());
            for (int collapsed = 0; collapsed < 2; ++collapsed) {
                // Cover every page once. Projects and Settings exercise the layouts
                // with and without an index pane at the other widths and sidebar states.
                const QList<int> pages = size.width() == 1180 && !collapsed
                    ? QList<int>{0, 1, 2, 3, 4}
                    : QList<int>{workspacePageIndex(WorkspacePage::Projects), workspacePageIndex(WorkspacePage::Settings)};
                for (int i : pages) {
                    QTest::mouseClick(navigation.at(i), Qt::LeftButton);
                    QCoreApplication::processEvents();
                    QVERIFY(navigation.at(i)->isChecked());
                    QCOMPARE(toggle->mapTo(&window, QPoint()), togglePosition);
                    QTRY_COMPARE(sidebar->width(), collapsed ? 72 : 168);
                    QVERIFY(replay->isVisible());
                    const auto gearRect = navigation.last()->geometry();
                    if (collapsed) {
                        QVERIFY(replay->geometry().bottom() < gearRect.top());
                        QCOMPARE(replay->geometry().center().x(), gearRect.center().x());
                    } else {
                        QVERIFY(replay->geometry().right() < gearRect.left());
                        QCOMPARE(replay->geometry().center().y(), gearRect.center().y());
                    }
                    QVERIFY(replay->text().isEmpty());
                    QVERIFY(navigation.last()->text().isEmpty());
                    QCOMPARE(navigation.last()->accessibleName(), QStringLiteral("设置"));
                    QCOMPARE(navigation.last()->toolTip(), QStringLiteral("设置"));
                    if (i == pages.first()) {
                        const auto icon = replay->icon();
                        const auto shown = replay->grab().toImage();
                        replay->setIcon({});
                        const auto empty = replay->grab().toImage();
                        replay->setIcon(icon);
                        QCOMPARE(shown.size(), empty.size());
                        QRect ink;
                        for (int y = 0; y < shown.height(); ++y)
                            for (int x = 0; x < shown.width(); ++x)
                                if (shown.pixel(x, y) != empty.pixel(x, y))
                                    ink |= QRect(x, y, 1, 1);
                        const auto span = ink.width() / shown.devicePixelRatio();
                        QVERIFY(span >= 24 && span <= 28);
                        QVERIFY(qAbs(ink.center().x() - shown.rect().center().x()) <= 2);
                    }
                    QCOMPARE(navigation.first()->mapTo(sidebar, QPoint()).y(), 16);
                    QVERIFY(!toggle->icon().isNull());
                    auto *stack = window.findChild<QStackedWidget *>("pageStack");
                    auto *indexPane = stack->currentWidget()->findChild<QWidget *>("workspaceIndex");
                    QCOMPARE(sidebar->mapTo(&window, QPoint()).y(), header->mapTo(&window, QPoint()).y() + header->height());
                    QCOMPARE(stack->mapTo(&window, QPoint()).y(), sidebar->mapTo(&window, QPoint()).y());
                    QVERIFY(header->rect().contains(toggle->geometry()));
                    const auto headerImage = header->grab().toImage();
                    const qreal scale = headerImage.devicePixelRatio();
                    const int sampleY = qRound(header->height() / 2.0 * scale);
                    QCOMPARE(headerImage.pixelColor(qRound((sidebar->width()-8)*scale), sampleY), QColor(UiTheme::Sidebar));
                    if (indexPane) {
                        const int paneX = indexPane->mapTo(&window, QPoint()).x() - header->mapTo(&window, QPoint()).x();
                        QCOMPARE(headerImage.pixelColor(qRound((paneX+8)*scale), sampleY), QColor(UiTheme::Sidebar));
                        QCOMPARE(headerImage.pixelColor(qRound((paneX+indexPane->width()+8)*scale), sampleY), QColor(UiTheme::Sidebar));
                    }
                    QCOMPARE(headerImage.pixelColor(qRound((header->width()-8)*scale), sampleY), QColor(UiTheme::Sidebar));
                    capture(window, QStringLiteral("header-%1-%2-%3")
                        .arg(i).arg(size.width()).arg(collapsed ? "collapsed" : "expanded"));
                }
                QTest::mouseClick(toggle, Qt::LeftButton);
                QTRY_COMPARE(sidebar->width(), collapsed ? 168 : 72);
            }
        }
        QTest::mouseClick(navigation.at(workspacePageIndex(WorkspacePage::Projects)), Qt::LeftButton);
        auto *projectsSplit = window.findChild<ProjectsPage *>()->findChild<QSplitter *>("workspaceSplit");
        QVERIFY(projectsSplit);
        const auto originalSizes = projectsSplit->sizes();
        projectsSplit->setSizes({330, 400});
        QCoreApplication::processEvents();
        auto *projectPane = window.findChild<ProjectsPage *>()->findChild<QWidget *>("workspaceIndex");
        const auto splitHeader = header->grab().toImage();
        const qreal splitScale = splitHeader.devicePixelRatio();
        const int boundary = projectPane->mapTo(&window, QPoint()).x() - header->mapTo(&window, QPoint()).x() + projectPane->width();
        QCOMPARE(splitHeader.pixelColor(qRound((boundary-8)*splitScale), qRound(header->height()/2.0*splitScale)), QColor(UiTheme::Sidebar));
        QCOMPARE(splitHeader.pixelColor(qRound((boundary+8)*splitScale), qRound(header->height()/2.0*splitScale)), QColor(UiTheme::Sidebar));
        capture(window, QStringLiteral("seamless-project-splitter"));
        projectsSplit->setSizes(originalSizes);
        QTest::mouseClick(navigation.at(workspacePageIndex(WorkspacePage::Clipboard)), Qt::LeftButton);
        toggle->setFocus();
        QTest::keyClick(toggle, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), navigation.at(workspacePageIndex(WorkspacePage::Clipboard)));
        QTest::mouseClick(navigation.at(workspacePageIndex(WorkspacePage::Projects)), Qt::LeftButton);
        toggle->setFocus();
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_COMPARE(sidebar->width(), 72);
        QCOMPARE(toggle->accessibleName(), QStringLiteral("展开侧边栏"));
        QTest::keyClick(toggle, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), navigation.at(workspacePageIndex(WorkspacePage::Projects)));
    }


    void lightRunOutputAndFailure()
    {
        QString error;
        AppDatabase::AutomationTool tool;
        tool.name = QStringLiteral("界面验收工具（合成数据）");
        tool.externalId = QStringLiteral("light-review");
        tool.targetType = QStringLiteral("windows-local");
        tool.registrationPath = fixture(QStringLiteral("light-review-tool.json"));
        tool.statePath = fixture(QStringLiteral("light-review-state.json"));
        tool.workingDirectory = QCoreApplication::applicationDirPath();
        QFile state(tool.statePath);
        QVERIFY(state.open(QIODevice::WriteOnly));
        state.write(QJsonDocument(QJsonObject{
            {QStringLiteral("schema"), QStringLiteral("orchestrate-state/v1")},
            {QStringLiteral("tool_id"), tool.externalId},
            {QStringLiteral("result"), QStringLiteral("success")},
            {QStringLiteral("summary"), QStringLiteral("只读验收工具已就绪，不修改系统设置。")},
            {QStringLiteral("updated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
            {QStringLiteral("current_date"), QDate::currentDate().toString(Qt::ISODate)}
        }).toJson());
        state.close();
        AppDatabase::ToolCommand success, failure;
        const QString scriptPath = fixture(QStringLiteral("preview-output.ps1"));
        QFile script(scriptPath);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QByteArray::fromHex("efbbbf"));
        script.write(QStringLiteral("[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)\n"
            "Write-Output '界面验收工具已就绪。'\n"
            "Write-Output '中文输出显示正常，任务已完成。'\n"
            "Write-Output '本次仅输出合成文本，没有修改系统设置。'\n").toUtf8());
        script.close();
        success.name = QStringLiteral("显示示例文本（只读）");
        success.executable = QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("System32/WindowsPowerShell/v1.0/powershell.exe"));
        success.arguments = {QStringLiteral("-NoLogo"), QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                             QStringLiteral("-File"), scriptPath};
        failure.name = QStringLiteral("启动失败反馈示例");
        failure.executable = fixture(QStringLiteral("missing-review-command.exe"));
        int id = 0;
        QVERIFY2(database_->saveAutomationTool(tool, {success, failure}, &id, &error), qPrintable(error));
        MainWindow window;
        window.show();
        button(window, QStringLiteral("工具"))->click();
        auto *page = window.findChild<AutomationPage *>();
        auto *tree = page->findChild<QTreeWidget *>(QStringLiteral("toolTree"));
        QVERIFY(tree && tree->topLevelItemCount());
        QTreeWidgetItem *target = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            for (int j = 0; j < tree->topLevelItem(i)->childCount(); ++j)
                if (tree->topLevelItem(i)->child(j)->data(0, Qt::UserRole).toInt() == id)
                    target = tree->topLevelItem(i)->child(j);
        QVERIFY(target);
        tree->setCurrentItem(target->parent());
        auto *emptyMessage = page->findChild<QLabel *>("emptyStateMessage");
        QVERIFY(emptyMessage && emptyMessage->isVisible() && !emptyMessage->text().isEmpty());
        capture(window, QStringLiteral("tools-group"));
        window.resize(980,640);
        capture(window, QStringLiteral("tools-group-compact"));
        window.resize(1180,760);
        tree->setCurrentItem(target);
        auto *commands = page->findChild<QListWidget *>(QStringLiteral("commandList"));
        QCOMPARE(commands->count(), 2);
        QTRY_COMPARE(page->findChild<QLabel *>(QStringLiteral("stateSummary"))->text(),
                     QStringLiteral("只读验收工具已就绪，不修改系统设置。"));
        capture(window, QStringLiteral("automation-no-periodic-desktop"));
        window.resize(980,640);
        QCoreApplication::processEvents();
        capture(window, QStringLiteral("automation-no-periodic-compact"));
        window.resize(1180,760);
        commands->itemActivated(commands->item(0));
        QTRY_VERIFY(!page->hasRunningCommands());
        auto *output = page->findChild<QPlainTextEdit *>(QStringLiteral("runOutput"));
        auto *panel = page->findChild<QFrame *>(QStringLiteral("runPanel"));
        QVERIFY(output && panel && panel->isVisible());
        QVERIFY(output->toPlainText().contains(QStringLiteral("中文输出显示正常，任务已完成。")));
        QVERIFY(!output->toPlainText().contains(QChar::ReplacementCharacter));
        QVERIFY(countColor(panel->grab().toImage(), QColor(UiTheme::Background)) > 200);
        auto *detailScroll = page->findChild<QScrollArea *>(QStringLiteral("detailsScroll"));
        QTRY_COMPARE(page->findChild<QLabel *>(QStringLiteral("stateSummary"))->text(),
                     QStringLiteral("只读验收工具已就绪，不修改系统设置。"));
        detailScroll->ensureWidgetVisible(panel);
        capture(window, QStringLiteral("automation-light-output"));
        commands->itemActivated(commands->item(1));
        QTRY_VERIFY(!page->hasRunningCommands());
        QVERIFY(output->toPlainText().contains(QStringLiteral("missing-review-command")));
        window.resize(980, 640);
        QApplication::processEvents();
        QCOMPARE(detailScroll->widget()->width(), detailScroll->viewport()->width());
        QCOMPARE(detailScroll->horizontalScrollBar()->maximum(), 0);
        detailScroll->verticalScrollBar()->setValue(0);
        capture(window, QStringLiteral("automation-light-header-compact"));
        detailScroll->ensureWidgetVisible(panel);
        capture(window, QStringLiteral("automation-light-failure-compact"));
    }

    void siblingOrderStorage()
    {
        const auto ids = [](const auto &rows) { QList<int> result; for (const auto &row : rows) result << row.id; return result; };
        int p1=0,p2=0,p3=0,f1=0,f2=0;
        QVERIFY(database_->addProject("First", "", &p1));
        QVERIFY(database_->addProject("Second", "", &p2));
        const auto before = database_->projects();
        QVERIFY(database_->reorderProjects({p1,p2}));
        QCOMPARE(ids(database_->projects()), (QList<int>{p1,p2}));
        QString error;
        QVERIFY(!database_->reorderProjects({p1,p1}, &error)); QVERIFY(!error.isEmpty());
        QVERIFY(!database_->reorderProjects({p1}));
        QVERIFY(!database_->reorderProjects({p1,99999}));
        QCOMPARE(ids(database_->projects()), (QList<int>{p1,p2}));
        QCOMPARE(database_->projects().first().updatedAt, before.last().updatedAt);
        QVERIFY(database_->updateProject(p2,"Renamed",""));
        QCOMPARE(ids(database_->projects()), (QList<int>{p1,p2}));
        QVERIFY(database_->addProject("New", "", &p3));
        QCOMPARE(ids(database_->projects()), (QList<int>{p1,p2,p3}));
        QVERIFY(database_->addRecordFolder(p1,"Alpha",&f1));
        QVERIFY(database_->addRecordFolder(p1,"Beta",&f2));
        QVERIFY(database_->reorderRecordFolders(p1,false,{f2,f1}));
        QCOMPARE(ids(database_->recordFolders(p1)), (QList<int>{f2,f1}));
        QVERIFY(database_->setRecordFolderStarred(f1,true));
        QCOMPARE(ids(database_->recordFolders(p1)), (QList<int>{f1,f2}));
        QVERIFY(!database_->reorderRecordFolders(p1,false,{f2,f1}));
        AppDatabase::WorkRecord a,b,c;
        a.projectId=b.projectId=c.projectId=p1; a.folderId=b.folderId=f2;
        a.title="A"; b.title="B"; c.title="Root"; a.pages={{"body",sample},{"notes","Keep summary"}};
        QVERIFY(database_->saveWorkRecord(&a)); QVERIFY(database_->saveWorkRecord(&b)); QVERIFY(database_->saveWorkRecord(&c));
        QVERIFY(database_->reorderWorkRecords(p1,f2,{a.id,b.id}));
        QVERIFY(!database_->reorderWorkRecords(p1,f2,{a.id,c.id}));
        QVERIFY(!database_->reorderWorkRecords(p2,f2,{a.id,b.id}));
        const auto rows=database_->workRecords(p1);
        auto kept=std::find_if(rows.begin(),rows.end(),[&](const auto &r){return r.id==a.id;});
        QCOMPARE(kept->pages,a.pages); QCOMPARE(kept->updatedAt,a.updatedAt);
        {
            AppDatabase reopened; QVERIFY(reopened.open());
            QCOMPARE(ids(reopened.projects()), (QList<int>{p1,p2,p3}));
            QCOMPARE(ids(reopened.recordFolders(p1)), (QList<int>{f1,f2}));
        }
        QVERIFY(database_->deleteProject(p3));
        QCOMPARE(ids(database_->projects()), (QList<int>{p1,p2}));
    }

    void siblingOrderProjectUi()
    {
        int project=0,other=0,alpha=0,beta=0,star=0;
        QVERIFY(database_->addProject("排序项目", "", &project));
        QVERIFY(database_->addProject("另一项目", "", &other));
        QVERIFY(database_->addRecordFolder(project,"Alpha",&alpha));
        QVERIFY(database_->addRecordFolder(project,"Beta",&beta));
        QVERIFY(database_->addRecordFolder(project,"重点",&star));
        QVERIFY(database_->setRecordFolderStarred(star,true));
        for (const auto &title : {"A","B","C"}) QVERIFY(database_->addWorkRecord(project,title,sample,alpha));
        QVERIFY(database_->setSetting("projects.last_selected",QString::number(project)));
        MainWindow window; window.resize(1180,780); window.show();
        button(window,QStringLiteral("项目"))->click();
        auto *page=window.findChild<ProjectsPage *>();
        auto *tree=page->findChild<QTreeWidget *>("workRecordList");
        auto *list=page->findChild<QListWidget *>("projectList");
        auto *folder=tree->topLevelItem(1); folder->setExpanded(true);
        auto *first=folder->child(0); const int firstId=first->data(0,Qt::UserRole).toInt();
        tree->setCurrentItem(first);
        auto *accessible=QAccessible::queryAccessibleInterface(tree);
        for(int i=0;i<accessible->childCount();++i) accessible->child(i);
        QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(folder->child(1),first); QCOMPARE(tree->currentItem(),first);
        for(int i=0;i<accessible->childCount();++i) QCOMPARE(accessible->indexOfChild(accessible->child(i)),i);
        const auto ordered=database_->workRecords(project);
        QCOMPARE(ordered.at(1).id,firstId);
        auto *search=page->findChild<QLineEdit *>("recordSearch");
        search->setText("A");
        QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(folder->child(1),first);
        search->clear();
        tree->setCurrentItem(folder);
        QTest::keyClick(tree,Qt::Key_Up,Qt::ControlModifier); // Cannot cross the starred boundary.
        QCOMPARE(tree->topLevelItem(1),folder);
        QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(tree->topLevelItem(2),folder); QVERIFY(folder->isExpanded());
        QCOMPARE(database_->recordFolders(project).at(2).id,alpha);
        auto *selected=list->currentItem(); const int selectedId=selected->data(Qt::UserRole).toInt();
        QTest::keyClick(list,Qt::Key_Up,Qt::ControlModifier);
        QCOMPARE(list->currentItem(),selected); QCOMPARE(list->row(selected),0);
        QCOMPARE(database_->projects().first().id,selectedId);
        capture(window,"sibling-order-projects");
        window.resize(980,640); capture(window,"sibling-order-projects-compact");
        {
            AppDatabase reopened; QVERIFY(reopened.open()); ProjectsPage restored(&reopened);
            auto *restoredTree=restored.findChild<QTreeWidget *>("workRecordList");
            QCOMPARE(restoredTree->topLevelItem(2)->data(0,Qt::UserRole).toInt(),alpha);
            QCOMPARE(restoredTree->topLevelItem(2)->child(1)->data(0,Qt::UserRole).toInt(),firstId);
        }
        // Failure must leave both persistent order and visible selection unchanged.
        const QString connection="ordering-write-failure";
        {
            auto sql=QSqlDatabase::addDatabase("QSQLITE",connection); sql.setDatabaseName(database_->databasePath()); QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec("CREATE TRIGGER fail_order BEFORE INSERT ON app_settings WHEN NEW.key LIKE 'order.%' BEGIN SELECT RAISE(ABORT,'ordering blocked'); END"));
            tree->setCurrentItem(first);
            interact(QStringLiteral("数据操作失败"),[&](QDialog &dialog){
                auto *message=qobject_cast<QMessageBox *>(&dialog); require(message && message->text().contains("ordering blocked"),"Failure hidden");
                message->button(QMessageBox::Ok)->click();
            },[&]{QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);});
            QCOMPARE(folder->child(1),first); QCOMPARE(tree->currentItem(),first);
            QCOMPARE(database_->workRecords(project).at(1).id,firstId);
            QVERIFY(query.exec("DROP TRIGGER fail_order"));
        }
        QSqlDatabase::removeDatabase(connection);
    }

    void siblingOrderToolsUi()
    {
        int group=0, other=0;
        QVERIFY(database_->addToolGroup("Tools A",&group)); QVERIFY(database_->addToolGroup("Tools B",&other));
        QList<int> toolIds;
        for(const QString &name : {QStringLiteral("Alpha"),QStringLiteral("Beta"),QStringLiteral("Gamma")}) {
            AppDatabase::AutomationTool tool; tool.name=name; tool.externalId=name; tool.groupId=group;
            tool.targetType="windows-local"; tool.registrationPath=fixture(name+".json"); tool.statePath=fixture(name+"-state.json");
            int id=0; QVERIFY(database_->addAutomationTool(tool,&id)); toolIds<<id;
        }
        AutomationPage page(database_.get()); page.resize(1000,700); page.show();
        auto *tree=page.findChild<QTreeWidget *>("toolTree");
        QTreeWidgetItem *folder=nullptr;
        for(int i=0;i<tree->topLevelItemCount();++i) if(tree->topLevelItem(i)->data(0,Qt::UserRole).toInt()==group) folder=tree->topLevelItem(i);
        QVERIFY(folder); folder->setExpanded(true);
        auto *first=folder->child(0); tree->setCurrentItem(first);
        QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(folder->child(1),first); QCOMPARE(tree->currentItem(),first);
        QCOMPARE(database_->automationTools(group).at(1).id,toolIds.first());
        auto tool=database_->automationTools(group).at(1); tool.name="Renamed";
        QVERIFY(database_->updateAutomationTool(tool));
        QCOMPARE(database_->automationTools(group).at(1).id,toolIds.first());
        QVERIFY(!database_->reorderTools(other,toolIds));
        QVERIFY(database_->setToolGroup(toolIds.last(),other));
        QVERIFY(!database_->reorderTools(group,{toolIds[1],toolIds[0],toolIds[2]})); // Stale list.
        const auto saved=database_->automationTools(group);
        QCOMPARE(saved.size(),2); QCOMPARE(saved.first().id,toolIds[1]);
        {
            AppDatabase reopened; QVERIFY(reopened.open());
            QCOMPARE(reopened.automationTools(group).first().id,toolIds[1]);
            QCOMPARE(reopened.automationTools(other).first().id,toolIds[2]);
        }
        tree->setCurrentItem(folder); QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QVERIFY(folder->isExpanded()); QCOMPARE(database_->toolGroups().last().id,group);
        capture(page,"sibling-order-tools");
        auto *orderedTree=static_cast<SiblingOrderTree *>(tree);
        auto groupItem=[&](int id) -> QTreeWidgetItem * {
            for(int i=0;i<tree->topLevelItemCount();++i)
                if(tree->topLevelItem(i)->data(0,Qt::UserRole).toInt()==id) return tree->topLevelItem(i);
            return nullptr;
        };
        tree->setCurrentItem(first);
        auto *destination=groupItem(other); QVERIFY(destination); destination->setExpanded(false);
        QVERIFY(orderedTree->dropSelectionAt(tree->visualItemRect(destination).center()));
        QCOMPARE(tree->currentItem()->data(0,Qt::UserRole).toInt(),toolIds.first());
        QCOMPARE(tree->currentItem()->parent(),groupItem(other)); QVERIFY(groupItem(other)->isExpanded());
        QCOMPARE(database_->automationTools(other).size(),2);
        QVERIFY(orderedTree->dropSelectionAt(tree->visualItemRect(groupItem(0)).center()));
        QCOMPARE(tree->currentItem()->parent(),groupItem(0));
        AppDatabase reopened; QVERIFY(reopened.open());
        bool ungrouped=false;
        for(const auto &entry:reopened.automationTools()) if(entry.id==toolIds.first()) ungrouped=entry.groupId==0;
        QVERIFY(ungrouped);
        tree->setCurrentItem(groupItem(group));
        QVERIFY(!orderedTree->canTransferSelectionTo(groupItem(other)));
    }

    void virtualToolGroupOrder()
    {
        int group=0,other=0;
        QVERIFY(database_->addToolGroup("A",&group));
        QVERIFY(database_->addToolGroup("B",&other));
        QVERIFY(database_->setSetting("automation.ungrouped_name",QStringLiteral("自定义未分组")));
        AppDatabase::AutomationTool tool; tool.name="Ungrouped tool"; tool.externalId="ungrouped-test";
        tool.targetType="windows-local"; tool.registrationPath=fixture("ungrouped.json"); tool.statePath=fixture("ungrouped-state.json");
        int toolId=0; QVERIFY(database_->addAutomationTool(tool,&toolId));
        AutomationPage page(database_.get()); page.resize(1000,700); page.show();
        auto *tree=page.findChild<QTreeWidget *>("toolTree");
        auto *ungrouped=tree->topLevelItem(tree->topLevelItemCount()-1);
        QCOMPARE(ungrouped->data(0,Qt::UserRole).toInt(),0);
        QCOMPARE(ungrouped->text(0),QStringLiteral("自定义未分组"));
        QCOMPARE(ungrouped->childCount(),1);
        ungrouped->setExpanded(true); tree->setCurrentItem(ungrouped);
        for(int i=1;i<tree->topLevelItemCount();++i) QTest::keyClick(tree,Qt::Key_Up,Qt::ControlModifier);
        QCOMPARE(tree->topLevelItem(0),ungrouped); QCOMPARE(tree->currentItem(),ungrouped);
        QVERIFY(ungrouped->isExpanded()); QCOMPARE(ungrouped->child(0)->data(0,Qt::UserRole).toInt(),toolId);
        auto saved=database_->toolGroups(nullptr,true);
        QCOMPARE(saved.first().id,0); QCOMPARE(saved.size(),tree->topLevelItemCount());
        QList<int> ids; for(const auto &g:saved) ids<<g.id;
        auto missing=ids; missing.removeAll(0); QVERIFY(!database_->reorderToolGroups(missing));
        auto duplicate=ids; duplicate<<0; QVERIFY(!database_->reorderToolGroups(duplicate));
        QVERIFY(!database_->reorderProjects({0}));
        QCOMPARE(database_->toolGroups().size(),ids.size()-1);
        auto *accessible=QAccessible::queryAccessibleInterface(tree);
        for(int i=0;i<accessible->childCount();++i) QCOMPARE(accessible->indexOfChild(accessible->child(i)),i);
        QTest::keyClick(tree,Qt::Key_Down,Qt::ControlModifier);
        QCOMPARE(tree->topLevelItem(1),ungrouped);
        QCOMPARE(database_->toolGroups(nullptr,true).at(1).id,0);
        {
            AppDatabase reopened; QVERIFY(reopened.open());
            AutomationPage restored(&reopened);
            auto *restoredTree=restored.findChild<QTreeWidget *>("toolTree");
            auto *restoredGroup=restoredTree->topLevelItem(1);
            QCOMPARE(restoredGroup->data(0,Qt::UserRole).toInt(),0);
            QCOMPARE(restoredGroup->text(0),QStringLiteral("自定义未分组"));
            QCOMPARE(restoredGroup->child(0)->data(0,Qt::UserRole).toInt(),toolId);
        }
        int newId=0; QVERIFY(database_->addToolGroup("New",&newId));
        QCOMPARE(database_->toolGroups(nullptr,true).last().id,newId);
        capture(page,"sibling-order-virtual-group");
    }

    void treeAccessibilityAfterFolding_data()
    {
        QTest::addColumn<bool>("automation");
        QTest::addColumn<bool>("active");
        QTest::newRow("tools-inactive") << true << false;
        QTest::newRow("tools-active") << true << true;
        QTest::newRow("records-inactive") << false << false;
        QTest::newRow("records-active") << false << true;
    }

    void treeAccessibilityAfterFolding()
    {
        QFETCH(bool, automation);
        QFETCH(bool, active);
        const bool previousActive = QAccessible::isActive();
        QAccessible::setActive(active);
        const auto restoreAccessibility = qScopeGuard([previousActive] { QAccessible::setActive(previousActive); });
        std::unique_ptr<QWidget> page;
        if (automation) page = std::make_unique<AutomationPage>(database_.get());
        else page = std::make_unique<ProjectsPage>(database_.get());
        auto *tree = page->findChild<QTreeWidget *>(automation ? "toolTree" : "workRecordList");
        QVERIFY(tree);
        tree->clear();
        for (const QString &name : {QStringLiteral("system"), QStringLiteral("queue"), QStringLiteral("ungrouped")}) {
            auto *group = new QTreeWidgetItem(tree, {name, "1"});
            new QTreeWidgetItem(group, {name + " tool", "ok"});
        }
        tree->expandAll();
        page->resize(1000, 700); page->show();
        QCoreApplication::processEvents();
        auto *accessible = QAccessible::queryAccessibleInterface(tree);
        QVERIFY(accessible);
        const auto verify = [tree, accessible] {
            QStringList expected;
            const auto collect = [tree, &expected](const auto &self, QTreeWidgetItem *item) -> void {
                if (item->isHidden()) return;
                for (int col = 0; col < tree->columnCount(); ++col) expected.append(item->text(col));
                if (item->isExpanded()) for (int j = 0; j < item->childCount(); ++j) self(self, item->child(j));
            };
            for (int i = 0; i < tree->topLevelItemCount(); ++i) collect(collect, tree->topLevelItem(i));
            QStringList actual;
            QSet<QAccessible::Id> ids;
            for (int i = 0; i < accessible->childCount(); ++i) {
                auto *child = accessible->child(i);
                QVERIFY(child);
                QCOMPARE(accessible->indexOfChild(child), i);
                QVERIFY(!ids.contains(QAccessible::uniqueId(child)));
                ids.insert(QAccessible::uniqueId(child));
                if (child->role() == QAccessible::TreeItem) actual.append(child->text(QAccessible::Name));
            }
            QCOMPARE(actual, expected);
        };
        verify(); // Prime every accessible cell before changing visible rows.
        connect(tree, &QTreeWidget::itemCollapsed, tree, verify);
        connect(tree, &QTreeWidget::itemExpanded, tree, verify);
        const int expandedCount = accessible->childCount();
        for (int cycle = 0; cycle < 20; ++cycle) {
            for (int group : {1, 0, 2}) {
                tree->topLevelItem(group)->setExpanded(false);
                verify(); // Must already be correct before processing queued UIA requests.
                QCoreApplication::processEvents();
                verify();
            }
            QCOMPARE(accessible->childCount(), expandedCount - 3 * tree->columnCount());
            for (int group : {2, 0, 1}) {
                tree->topLevelItem(group)->setExpanded(true);
                verify();
            }
            QCOMPARE(accessible->childCount(), expandedCount);
        }
    }

    void treeAccessibilityAfterSearch()
    {
        int project = 0;
        QVERIFY(database_->addProject("Accessibility", "", &project));
        for (const QString &name : {QStringLiteral("Alpha"), QStringLiteral("Beta")}) {
            int folder = 0;
            QVERIFY(database_->addRecordFolder(project, name, &folder));
            AppDatabase::WorkRecord record;
            record.projectId = project; record.folderId = folder;
            record.title = name + " record"; record.pages = {{"Page","body"}};
            QVERIFY(database_->saveWorkRecord(&record));
        }
        ProjectsPage page(database_.get()); page.resize(1000, 700); page.show();
        QCoreApplication::processEvents();
        auto *tree = page.findChild<QTreeWidget *>("workRecordList");
        auto *search = page.findChild<QLineEdit *>("recordSearch");
        auto *accessible = QAccessible::queryAccessibleInterface(tree);
        QVERIFY(accessible);
        for (const QString &query : {QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral(""), QStringLiteral("missing")}) {
            for (int i = 0; i < accessible->childCount(); ++i) accessible->child(i);
            search->setText(query);
            for (int i = 0; i < accessible->childCount(); ++i) {
                auto *child = accessible->child(i);
                QVERIFY(child);
                QCOMPARE(accessible->indexOfChild(child), i);
                if (child->role() == QAccessible::TreeItem && !query.isEmpty())
                    QVERIFY(child->text(QAccessible::Name).contains(query));
            }
        }
    }

    static HeadingTextEdit *turnPage(QDialog &dialog, int position)
    {
        for (auto *number : dialog.findChildren<QToolButton *>("recordPageNumber")) {
            if (!number->isHidden() && number->property("page").toInt() == position) {
                number->click();
                return dialog.findChild<RecordBodyPages *>()->currentEditor();
            }
        }
        return nullptr;
    }

    void collaborationDirectEditingAndSelectionCopy()
    {
        int project = 0;
        QVERIFY(database_->addProject(QStringLiteral("提示词资料库"), QString(), &project));
        AppDatabase::WorkRecord record;
        record.projectId = project;
        record.title = QStringLiteral("项目初始化与约束检查");
        record.pages = {{QStringLiteral("要点"), {}}, {QStringLiteral("提示词"), {}}};
        record.pages.first().content = QStringLiteral("## 使用场景\n用于接手项目时梳理目标、目录和验证方式。\n\n## 关键要求\n先阅读现有约定，保留用户的改动。\n确认运行入口，列出完成标准。\n");
        for (int i = 0; i < 45; ++i) record.pages.first().content += QStringLiteral("要点 %1：记录需要保留的约束。\n").arg(i + 1);
        record.pages.last().content = QStringLiteral("## 完整提示词\r\n  原始缩进与 CRLF\r\n");
        for (int i = 0; i < 500; ++i) record.pages.last().content += QStringLiteral("第 %1 行：保持原文 $() <html> **文本**。\r\n").arg(i + 1);
        QVERIFY(database_->saveWorkRecord(&record));
        MainWindow window;
        CollaborationRecordDialog dialog(database_.get(), record, &window);
        dialog.show(); QTest::qWait(20);
        auto *summary = dialogEditor(dialog);
        QCOMPARE(dialog.findChildren<HeadingTextEdit *>().size(), 1);
        auto *title = dialog.findChild<StyledTitleEdit *>("workRecordTitle");
        QVERIFY(!summary->isPreviewMode()); QVERIFY(!title->isReadOnly());
        QVERIFY(!dialog.findChild<QPushButton *>("editRecord"));
        QVERIFY(!dialog.findChild<QPushButton *>("copyRecordBody"));
        QVERIFY(!dialog.findChild<QPushButton *>("cancelRecordEdit"));
        QVERIFY(!dialog.findChild<QPushButton *>("saveRecord"));
        for (auto *mode : dialog.findChildren<QTabBar *>("headingModeTabs")) QVERIFY(!mode->isVisible());
        auto *summaryPreview = summary->findChild<QTextEdit *>("headingPreview");
        QCOMPARE(summaryPreview->document()->firstBlock().text(), QStringLiteral("使用场景"));
        QCOMPARE(summaryPreview->verticalScrollBar()->value(), 0);
        capture(dialog, QStringLiteral("collaboration-summary-reading"));
        summaryPreview->verticalScrollBar()->setValue(summaryPreview->verticalScrollBar()->maximum() / 2);
        const int summaryScroll = summaryPreview->verticalScrollBar()->value();
        auto *body = turnPage(dialog, 1); QCoreApplication::processEvents();
        auto *bodyPreview = body->findChild<QTextEdit *>("headingPreview");
        QVERIFY(!body->isPreviewMode()); QVERIFY(bodyPreview->toPlainText().contains(QStringLiteral("第 500 行")));
        QCOMPARE(bodyPreview->document()->firstBlock().text(), QStringLiteral("完整提示词"));
        QCOMPARE(bodyPreview->verticalScrollBar()->value(), 0);
        bodyPreview->selectAll(); bodyPreview->copy();
        QCOMPARE(QApplication::clipboard()->text(), body->toPlainText());
        auto cursor = bodyPreview->textCursor(); cursor.clearSelection(); bodyPreview->setTextCursor(cursor);
        bodyPreview->verticalScrollBar()->setValue(bodyPreview->verticalScrollBar()->maximum() / 2);
        const int bodyScroll = bodyPreview->verticalScrollBar()->value();
        turnPage(dialog, 0); QCOMPARE(summaryPreview->verticalScrollBar()->value(), summaryScroll);
        turnPage(dialog, 1); QCOMPARE(bodyPreview->verticalScrollBar()->value(), bodyScroll);
        turnPage(dialog, 0); summary->setFocus();
        QVERIFY(summary->findChild<QTextEdit *>("headingPreview")->hasFocus());
        QCOMPARE(summary->findChild<QPlainTextEdit *>("headingSource")->accessibleName(), QStringLiteral("要点原文"));
        title->setText(QStringLiteral("更新后的项目初始化提示词"));
        QCOMPARE(dialog.findChild<QToolButton *>("recordSaveStatus")->text(), QStringLiteral("●"));
        auto *summarySource = summary->findChild<QPlainTextEdit *>("headingSource");
        summarySource->moveCursor(QTextCursor::End); summarySource->insertPlainText(QStringLiteral("\n新增摘要要点"));
        const auto newSummary = summary->toPlainText();
        turnPage(dialog, 1); QVERIFY(!body->isPreviewMode());
        turnPage(dialog, 0); QVERIFY(summarySource->document()->isUndoAvailable());
        QCOMPARE(summary->toPlainText(), newSummary);
        capture(dialog, QStringLiteral("collaboration-summary-editing"));
        saveDialog(dialog);
        QVERIFY(dialog.isVisible()); QVERIFY(dialog.hasSaved()); QVERIFY(!title->isReadOnly());
        auto stored = database_->workRecords(project).first();
        QCOMPARE(stored.pages.last().content, record.pages.last().content); // Summary-only edit preserves exact CRLF body.
        QCOMPARE(stored.pages.first().content, newSummary); QCOMPARE(stored.createdAt, record.createdAt);
        turnPage(dialog, 1);
        auto *bodySource = body->findChild<QPlainTextEdit *>("headingSource");
        bodySource->moveCursor(QTextCursor::End); bodySource->insertPlainText(QStringLiteral("追加的正文"));
        const auto newBody = body->toPlainText();
        turnPage(dialog, 0); turnPage(dialog, 1);
        QCOMPARE(body->toPlainText(), newBody); QVERIFY(bodySource->document()->isUndoAvailable());
        saveDialog(dialog);
        QCOMPARE(database_->workRecords(project).first().pages.last().content, newBody);
        bodyPreview->verticalScrollBar()->setValue(bodyPreview->verticalScrollBar()->maximum() / 2);
        const int savedBodyScroll = bodyPreview->verticalScrollBar()->value();
        title->setText(QStringLiteral("只取消标题"));
        interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("放弃修改"))->click(); }, [&] { QVERIFY(dialog.confirmLeave()); });
        QCOMPARE(bodyPreview->verticalScrollBar()->value(), savedBodyScroll);
        QVERIFY(bodySource->document()->isUndoAvailable());
        bodySource->insertPlainText(QStringLiteral("不保存的修改")); title->setText(QStringLiteral("不保存标题"));
        turnPage(dialog, 0); summarySource->insertPlainText(QStringLiteral("不保存摘要"));
        interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("放弃修改"))->click(); }, [&] { QVERIFY(dialog.confirmLeave()); });
        QCOMPARE(turnPage(dialog, 1)->toPlainText(), newBody);
        QCOMPARE(turnPage(dialog, 0)->toPlainText(), newSummary);
        QCOMPARE(title->text(), stored.title);
        dialog.resize(560, 400); capture(dialog, QStringLiteral("collaboration-summary-compact"));
        dialog.close(); QVERIFY(!dialog.isVisible());
        CollaborationRecordDialog reopened(database_.get(), database_->workRecords(project).first());
        QCOMPARE(dialogEditor(reopened)->toPlainText(), newSummary);
    }

    void collaborationFirstPagePreservesIdentity()
    {
        int project = 0;
        QVERIFY(database_->addProject(QStringLiteral("新建流程"), QString(), &project));
        AppDatabase::WorkRecord record; record.projectId = project;
        record.title = QStringLiteral("先建标题");
        QVERIFY(database_->saveWorkRecord(&record));
        CollaborationRecordDialog dialog(database_.get(), record);
        dialog.show(); QTest::qWait(20);
        QVERIFY(!dialog.findChild<HeadingTextEdit *>());
        capture(dialog, "collaboration-empty");
        auto *page = dialogEditor(dialog);
        page->setPlainText(sample);
        saveDialog(dialog);
        QCOMPARE(dialog.record().id, record.id);
        QVERIFY(dialog.isVisible());
        QCOMPARE(database_->workRecords(project).size(), 1);
        page->setPlainText(QStringLiteral("手写要点：用于建立工作区。"));
        auto *source = page->findChild<QTextEdit *>("headingPreview");
        source->setFocus(); QTest::keyClick(source, Qt::Key_S, Qt::ControlModifier);
        QVERIFY(!page->isPreviewMode());
        QCOMPARE(dialog.record().id, record.id);
        QCOMPARE(database_->workRecords(project).first().pages.first().content, page->toPlainText());
        dialog.close();
    }

    void collaborationTopFormulaRoundTrip()
    {
        int project = 0, folder = 0;
        QVERIFY(database_->addProject(QStringLiteral("矩阵转置回归"), QString(), &project));
        QVERIFY(database_->addRecordFolder(project, QStringLiteral("公式"), &folder));
        AppDatabase::WorkRecord record;
        record.projectId = project;
        record.folderId = folder;
        record.title = QStringLiteral("矩阵转置保存重开");
        record.pages = {{"A","existing"},{"B","body"}};
        QVERIFY(database_->saveWorkRecord(&record));

        const QString top = QStringLiteral(R"(\(A^\top A\))");
        const QString control = QStringLiteral(R"(\(A^{\mathsf{T}} A\))");
        const QString matrix = QStringLiteral(R"(\[
A^\top A=
\begin{bmatrix}
1 & 0\\
0 & 1
\end{bmatrix}
\])");
        const QString summarySource = QStringLiteral("摘要转置 ") + top
            + QStringLiteral("，对照 ") + control;
        const QString bodySource = QStringLiteral("正文矩阵：\n\n") + matrix;
        AppDatabase::WorkRecord saved;
        {
            CollaborationRecordDialog dialog(database_.get(), record);
            dialog.resize(900, 700);
            dialog.show();
            auto *summary = dialogEditor(dialog);
            summary->setPlainText(summarySource);
            auto *body = turnPage(dialog, 1);
            body->setPlainText(bodySource);
            saveDialog(dialog);
            QVERIFY(dialog.hasSaved());
            QCOMPARE(dialog.findChild<QToolButton *>(QStringLiteral("recordSaveStatus"))->text(),
                     QStringLiteral("✓"));
            saved = dialog.record();
            QCOMPARE(saved.id, record.id);
            QCOMPARE(saved.projectId, record.projectId);
            QCOMPARE(saved.folderId, record.folderId);
            QCOMPARE(saved.title, record.title);
            QCOMPARE(saved.createdAt, record.createdAt);
            QCOMPARE(saved.pages.first().content, summarySource);
            QCOMPARE(saved.pages.last().content, bodySource);
            const auto records = database_->workRecords(project);
            QCOMPARE(records.size(), 1);
            QCOMPARE(records.first().pages.first().content, summarySource);
            QCOMPARE(records.first().pages.last().content, bodySource);
        }

        database_.reset();
        database_ = std::make_unique<AppDatabase>();
        QString error;
        QVERIFY2(database_->open(&error), qPrintable(error));
        const auto records = database_->workRecords(project);
        QCOMPARE(records.size(), 1);
        const auto restored = records.first();
        QCOMPARE(restored.id, saved.id);
        QCOMPARE(restored.projectId, saved.projectId);
        QCOMPARE(restored.folderId, saved.folderId);
        QCOMPARE(restored.title, saved.title);
        QCOMPARE(restored.createdAt, saved.createdAt);
        QCOMPARE(restored.updatedAt, saved.updatedAt);
        QCOMPARE(restored.pages.first().content, summarySource);
        QCOMPARE(restored.pages.last().content, bodySource);

        {
            CollaborationRecordDialog reopened(database_.get(), restored);
            reopened.resize(900, 700);
            reopened.show();
            auto *summary = dialogEditor(reopened);
            summary->setPreviewMode(true);
            auto *summaryView = summary->findChild<MarkdownEdit *>(QStringLiteral("headingPreview"));
            QVERIFY(summaryView);
            QTRY_COMPARE_WITH_TIMEOUT(formulaImageCount(summaryView->document()), 2, 8000);
            QVERIFY(summaryView->math()->images().contains(top));
            QVERIFY(summaryView->math()->images().contains(control));
            QCOMPARE(summary->toPlainText(), summarySource);
            summaryView->selectAll();
            summaryView->copy();
            QCOMPARE(QApplication::clipboard()->text(), summarySource);

            auto *body = turnPage(reopened, 1);
            body->setPreviewMode(true);
            auto *bodyView = body->findChild<MarkdownEdit *>(QStringLiteral("headingPreview"));
            QVERIFY(bodyView);
            QTRY_COMPARE_WITH_TIMEOUT(formulaImageCount(bodyView->document()), 1, 8000);
            QVERIFY(bodyView->math()->images().contains(matrix));
            QCOMPARE(body->toPlainText(), bodySource);
            bodyView->selectAll();
            bodyView->copy();
            QCOMPARE(QApplication::clipboard()->text(), bodySource);
            QCOMPARE(reopened.record().id, saved.id);
            QCOMPARE(reopened.record().createdAt, saved.createdAt);
            QCOMPARE(reopened.record().updatedAt, saved.updatedAt);
        }
    }

    void collaborationFontDefaultsAndZoomPersistence()
    {
        int project = 0; QVERIFY(database_->addProject("Font sizes", "", &project));
        QVERIFY(database_->setSetting("text_zoom.work_record", "22"));
        QVERIFY(database_->setSetting("text_zoom.work_record_summary", "22"));
        AppDatabase::WorkRecord record; record.projectId = project;
        record.title = QStringLiteral("内存挑战");
        record.pages = {{"A",{}},{"B",{}}};
        record.pages.first().content = QStringLiteral("摘要可以直接编辑。\n\n记录关键要点、适用场景和重要约束。");
        record.pages.last().content = QStringLiteral("正文可以直接编辑，Ctrl+S 保存。\n\n标题和切换按钮位于同一行。\n\n支持 Markdown、公式和表格。");
        QVERIFY(database_->saveWorkRecord(&record));
        MainWindow window;
        CollaborationRecordDialog dialog(database_.get(), record, &window); dialog.show(); QTest::qWait(20);
        auto *first = dialogEditor(dialog);
        QCOMPARE(first->findChild<QTextEdit *>("headingPreview")->font().pointSizeF(), 20.0);
        capture(dialog, "record-first");
        auto *body = turnPage(dialog, 1);
        QCOMPARE(body->findChild<QPlainTextEdit *>("headingSource")->font().pointSizeF(), 20.0);
        QCoreApplication::processEvents(); capture(dialog, "body-desktop");
        dialog.resize(560,400); capture(dialog, "body-compact");
        turnPage(dialog, 0);
        first->setTextPointSize(25); body->setTextPointSize(21);
        QCOMPARE(first->findChild<QPlainTextEdit *>("headingSource")->font().pointSizeF(), 25.0);
        dialog.close();
        CollaborationRecordDialog reopened(database_.get(), record);
        QCOMPARE(dialogEditor(reopened)->findChild<QPlainTextEdit *>("headingSource")->font().pointSizeF(), 21.0);
        QCOMPARE(database_->setting("text_zoom.work_record"), QStringLiteral("22"));
        QCOMPARE(database_->setting("text_zoom.work_record_summary"), QStringLiteral("22"));
    }

    void collaborationCloseProtectionAndAtomicSaveFailure()
    {
        int project = 0;
        QVERIFY(database_->addProject(QStringLiteral("关闭与保存"), QString(), &project));
        AppDatabase::WorkRecord record; record.projectId = project;
        record.title = QStringLiteral("原始标题"); record.pages = {{"first",QStringLiteral("原始摘要")},{"second",sample}};
        QVERIFY(database_->saveWorkRecord(&record));
        CollaborationRecordDialog dialog(database_.get(), record);
        dialog.show(); QTest::qWait(20);
        auto *summary = dialogEditor(dialog);
        summary->setPlainText(QStringLiteral("待保存摘要"));
        interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("继续编辑"))->click(); }, [&] { dialog.close(); });
        QVERIFY(dialog.isVisible()); QCOMPARE(summary->toPlainText(), QStringLiteral("待保存摘要"));
        const QString connection = QStringLiteral("collaboration-save-failure");
        {
            auto sql = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            sql.setDatabaseName(database_->databasePath()); QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec(QStringLiteral("CREATE TRIGGER reject_record_save BEFORE UPDATE ON project_work_records BEGIN SELECT RAISE(ABORT,'injected failure'); END")));
            saveDialog(dialog);
            QVERIFY(dialog.findChild<QToolButton *>("recordSaveStatus")->toolTip().contains(QStringLiteral("保存失败")));
            QVERIFY(dialog.findChild<QToolButton *>("recordSaveStatus")->toolTip().contains(QStringLiteral("injected failure")));
            QCOMPARE(database_->workRecords(project).first().pages.first().content, record.pages.first().content);
            QCOMPARE(database_->workRecords(project).first().updatedAt, record.updatedAt);
            interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("保存"))->click(); }, [&] { dialog.close(); });
            QVERIFY(dialog.isVisible());
            QVERIFY(query.exec(QStringLiteral("DROP TRIGGER reject_record_save")));
        }
        QSqlDatabase::removeDatabase(connection);
        interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("放弃修改"))->click(); }, [&] { dialog.close(); });
        QVERIFY(!dialog.isVisible()); QCOMPARE(database_->workRecords(project).first().pages.first().content, record.pages.first().content);
        CollaborationRecordDialog saveOnClose(database_.get(), record);
        saveOnClose.show();
        dialogEditor(saveOnClose)->setPlainText(QStringLiteral("关闭时保存"));
        interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("保存"))->click(); }, [&] { QTest::keyClick(&saveOnClose, Qt::Key_Escape); });
        QVERIFY(!saveOnClose.isVisible()); QCOMPARE(database_->workRecords(project).first().pages.first().content, QStringLiteral("关闭时保存"));
    }

    void collaborationSummarySearchIncludesFolderAndRootRecords()
    {
        int project = 0, folder = 0;
        QVERIFY(database_->addProject(QStringLiteral("摘要搜索"), QString(), &project));
        QVERIFY(database_->addRecordFolder(project, QStringLiteral("初始化"), &folder));
        AppDatabase::WorkRecord nested; nested.projectId = project; nested.folderId = folder;
        nested.title = QStringLiteral("常规任务"); nested.pages = {{"body", sample}, {QStringLiteral("方案"),QStringLiteral("唯一关键词：执行约束")}};
        QVERIFY(database_->saveWorkRecord(&nested));
        auto root = nested; root.id = 0; root.folderId = 0; root.title = QStringLiteral("独立记录");
        QVERIFY(database_->saveWorkRecord(&root));
        auto unrelated = root; unrelated.id = 0; unrelated.title = QStringLiteral("无关记录"); unrelated.pages.last() = {"other", QStringLiteral("其他内容")};
        QVERIFY(database_->saveWorkRecord(&unrelated));
        ProjectsPage page(database_.get()); page.show();
        auto *tree = page.findChild<QTreeWidget *>("workRecordList");
        auto *search = page.findChild<QLineEdit *>("recordSearch");
        search->setText(QStringLiteral("方案"));
        QVERIFY(tree->topLevelItem(0)->isExpanded());
        search->setText(QStringLiteral("执行约束"));
        int visible = 0;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            auto *item = tree->topLevelItem(i);
            if (!item->isHidden()) ++visible;
            if (item->text(0) == QStringLiteral("初始化")) QVERIFY(item->isExpanded() && !item->child(0)->isHidden());
            if (item->text(0) == QStringLiteral("无关记录")) QVERIFY(item->isHidden());
        }
        QCOMPARE(visible, 2);
        search->clear();
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            if (tree->topLevelItem(i)->childCount()) QVERIFY(!tree->topLevelItem(i)->isExpanded());
    }

    void updateNoticeOpensSettings()
    {
        const QString cache = fixture(QStringLiteral("data/update-check.json"));
        const auto cleanup = qScopeGuard([&] { QFile::remove(cache); });
        const QString tag = QStringLiteral("v2.3.0");
        const QString asset = QStringLiteral("Orchestrate-v2.3.0-windows-x64.zip");
        const QString notes = QStringLiteral("更新说明");
        QJsonObject release {{"tag_name", tag}, {"body", notes}, {"assets", QJsonArray{QJsonObject{
            {"name", asset}, {"browser_download_url", "https://atomgit.com/Duodemoyi/Orchestrate/releases/download/v2.3.0/" + asset},
            {"size", 18000000}, {"digest", "sha256:" + QString(64, 'a')}}}}};
        QFile file(cache); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(QJsonObject{{"automatic_enabled", false}, {"release", release}}).toJson()); file.close();
        MainWindow window;
        auto *update = window.findChild<UpdateWidget *>(); QVERIFY(update);
        auto *settings = window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Settings));
        QVERIFY(settings->text().isEmpty());
        QVERIFY(settings->accessibleName().contains(tag));
        const auto updateIcon = settings->icon().pixmap(22).toImage();
        QVERIFY(settings->toolTip().contains(tag));
        auto *action = window.findChild<QAction *>("viewUpdateAction"); QVERIFY(action); QVERIFY(action->isVisible());
        action->trigger();
        QTRY_VERIFY(update->isVisible());
        capture(window, QStringLiteral("settings-update-available"));
        window.findChild<QPushButton *>("sidebarToggle")->click();
        QVERIFY(settings->text().isEmpty()); QVERIFY(settings->toolTip().contains(tag));
        QVERIFY(settings->accessibleName().contains(tag));
        window.findChildren<QPushButton *>("navButton").at(workspacePageIndex(WorkspacePage::Projects))->click();
        capture(window, QStringLiteral("settings-update-collapsed-indicator"));
        update->updateAvailableChanged(QString());
        QVERIFY(!action->isVisible());
        window.findChild<QPushButton *>("sidebarToggle")->click();
        QVERIFY(settings->text().isEmpty());
        QCOMPARE(settings->accessibleName(), QStringLiteral("设置"));
        QCOMPARE(settings->toolTip(), QStringLiteral("设置"));
        QVERIFY(updateIcon != settings->icon().pixmap(22).toImage());
    }

    void autoStartSettingsPersistence()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("login.ini");
        const QString approvalPath = directory.filePath("approval.ini");
        const QString startupEntry = AutoStart::entryNameForExecutable(QStringLiteral("C:/应用 目录/Orchestrate.exe"));
        const auto backend = [&] {
            return std::make_unique<AutoStart>(std::make_unique<QSettings>(path, QSettings::IniFormat),
                std::make_unique<QSettings>(approvalPath, QSettings::IniFormat), QStringLiteral("C:/应用 目录/Orchestrate.exe"));
        };
        {
            MainWindow window(nullptr, backend());
            window.show();
            button(window, QStringLiteral("设置"))->click();
            auto *toggle = window.findChild<QAbstractButton *>(QStringLiteral("autoStartEnabled"));
            auto *status = window.findChild<QLabel *>(QStringLiteral("autoStartStatus"));
            QVERIFY(toggle && status && toggle->isEnabled() && toggle->isCheckable() && !toggle->isChecked());
            QCOMPARE(toggle->text(), QStringLiteral("关闭"));
            QVERIFY(status->isHidden());
            QTest::mouseClick(toggle, Qt::LeftButton);
            QVERIFY(toggle->isChecked());
            QCOMPARE(toggle->text(), QStringLiteral("开启"));
            QVERIFY(status->isHidden());
        }
        MainWindow restored(nullptr, backend());
        restored.show();
        button(restored, QStringLiteral("设置"))->click();
        auto *toggle = restored.findChild<QAbstractButton *>(QStringLiteral("autoStartEnabled"));
        auto *status = restored.findChild<QLabel *>(QStringLiteral("autoStartStatus"));
        QVERIFY(toggle && status && toggle->isChecked());
        toggle->setFocus();
        QTest::keyClick(toggle, Qt::Key_Space);
        QVERIFY(!toggle->isChecked() && status->isHidden());
        QCOMPARE(toggle->text(), QStringLiteral("关闭"));
        QSettings actual(path, QSettings::IniFormat);
        actual.sync();
        QVERIFY(!actual.contains(startupEntry));
        // Changes from Windows settings are picked up on re-entering the page.
        actual.setValue(startupEntry, QStringLiteral("\"C:\\old\\Orchestrate.exe\""));
        actual.sync();
        button(restored, QStringLiteral("设置"))->click();
        QVERIFY(toggle->isChecked() && status->isVisible());
        QVERIFY(status->text().contains(QStringLiteral("其他位置")));
        QSettings approval(approvalPath, QSettings::IniFormat);
        approval.setValue(startupEntry, QByteArray::fromHex("030000000000000000000000"));
        approval.sync();
        button(restored, QStringLiteral("设置"))->click();
        QVERIFY(status->isVisible() && status->text().contains(QStringLiteral("已被 Windows 禁用")));
        QVERIFY(button(restored, QStringLiteral("打开 Windows 启动应用设置"))->isVisible());
        capture(restored, QStringLiteral("settings-autostart-disabled"));
    }

    void autoStartSettingsWriteFailure()
    {
        QTemporaryDir directory;
        QFile blocker(directory.filePath("file"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        auto startup = std::make_unique<AutoStart>(
            std::make_unique<QSettings>(blocker.fileName() + "/login.ini", QSettings::IniFormat),
            nullptr, QStringLiteral("C:/Orchestrate.exe"));
        MainWindow window(nullptr, std::move(startup));
        auto *toggle = window.findChild<QAbstractButton *>(QStringLiteral("autoStartEnabled"));
        auto *status = window.findChild<QLabel *>(QStringLiteral("autoStartStatus"));
        QVERIFY(toggle && status);
        toggle->click();
        QVERIFY(!toggle->isChecked() && !status->isHidden());
        QCOMPARE(toggle->text(), QStringLiteral("关闭"));
        QVERIFY(status->text().contains(QStringLiteral("保存开机启动设置失败")));
    }

    void closeToTrayPreferencePersistsAndRecoversFromWriteFailure()
    {
        const auto trackColor = [](QAbstractButton &toggle) {
            const QPixmap pixmap = toggle.grab();
            const QPoint sample = (QPointF(17, toggle.height() / 2.0) * pixmap.devicePixelRatio()).toPoint();
            return pixmap.toImage().pixelColor(sample);
        };
        {
            MainWindow window;
            window.show();
            button(window, QStringLiteral("设置"))->click();
            auto *toggle = window.findChild<QAbstractButton *>("closeToTrayEnabled");
            QVERIFY(toggle && toggle->isVisible() && toggle->isChecked());
            QTest::mouseClick(toggle, Qt::LeftButton);
            QVERIFY(!toggle->isChecked());
            QCOMPARE(toggle->text(), QStringLiteral("关闭"));
            QCOMPARE(trackColor(*toggle), UiTheme::ControlBorder);
            QCOMPARE(database_->setting("close_to_tray"), QStringLiteral("false"));
        }
        MainWindow restored;
        restored.show();
        button(restored, QStringLiteral("设置"))->click();
        auto *toggle = restored.findChild<QAbstractButton *>("closeToTrayEnabled");
        auto *status = restored.findChild<QLabel *>("closeToTrayStatus");
        QVERIFY(toggle && status && !toggle->isChecked() && status->isHidden());
        const QString connection = QStringLiteral("blocked-tray-settings");
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(connection); });
        auto sql = QSqlDatabase::addDatabase("QSQLITE", connection);
        sql.setDatabaseName(database_->databasePath());
        QVERIFY(sql.open());
        QSqlQuery query(sql);
        QVERIFY(query.exec("CREATE TRIGGER fail_tray BEFORE INSERT ON app_settings "
                           "WHEN NEW.key = 'close_to_tray' BEGIN SELECT RAISE(ABORT,'blocked tray setting'); END"));
        toggle->setFocus();
        QTest::keyClick(toggle, Qt::Key_Space);
        QVERIFY(!toggle->isChecked() && status->isVisible());
        QVERIFY(status->text().contains(QStringLiteral("blocked tray setting")));
        QCOMPARE(database_->setting("close_to_tray"), QStringLiteral("false"));
        QVERIFY(query.exec("DROP TRIGGER fail_tray"));
        QTest::keyClick(toggle, Qt::Key_Space);
        QVERIFY(toggle->isChecked() && status->isHidden());
        QCOMPARE(toggle->text(), QStringLiteral("开启"));
        QCOMPARE(trackColor(*toggle), UiTheme::Accent);
        QCOMPARE(database_->setting("close_to_tray"), QStringLiteral("true"));
    }

    void silentTrayCloseAndRestore()
    {
        MainWindow window;
        window.show();
        for (auto *label : window.findChildren<QLabel *>()) {
            QVERIFY(label->objectName() != QStringLiteral("pageSubtitle"));
            QVERIFY(label->objectName() != QStringLiteral("headingHelp"));
            QVERIFY(!label->text().contains(QStringLiteral("内容保存在本机 SQLite")));
        }
        button(window, QStringLiteral("设置"))->click();
        capture(window, QStringLiteral("settings-clean"));
        button(window, QStringLiteral("项目"))->click();
        capture(window, QStringLiteral("projects-clean"));
        auto *tray = window.findChild<QSystemTrayIcon *>();
        auto *closeCheck = window.findChild<QAbstractButton *>(QStringLiteral("closeToTrayEnabled"));
        auto *shortcut = window.findChild<GlobalShortcut *>();
        QVERIFY(tray && closeCheck && shortcut);
        tray->show();
        closeCheck->setChecked(true);
        for (int i = 0; i < 3; ++i) {
            QCloseEvent close;
            QApplication::sendEvent(&window, &close);
            QVERIFY(!close.isAccepted());
            QVERIFY(!window.isVisible());
            QVERIFY(!window.mainWindowVisible());
            QVERIFY(QApplication::activeModalWidget() == nullptr);
            // Exercise signal-to-window wiring, without sending system keystrokes.
            QVERIFY(QMetaObject::invokeMethod(shortcut, "activated", Qt::DirectConnection));
            QVERIFY(window.isVisible());
            QVERIFY(!window.isMinimized());
            QVERIFY(window.mainWindowVisible());
        }
        window.showMinimized();
        QVERIFY(QMetaObject::invokeMethod(shortcut, "activated", Qt::DirectConnection));
        QVERIFY(!window.isMinimized());
        closeCheck->setChecked(false);
        QCloseEvent close;
        QApplication::sendEvent(&window, &close);
        QVERIFY(close.isAccepted());
    }

    void shortcutTogglesWindowAndKeepsDraft()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        QVERIFY(database_->addProject(QStringLiteral("快捷键项目"), {}));
        MainWindow window;
        auto *shortcut = window.findChild<GlobalShortcut *>();
        auto *closeToTray = window.findChild<QAbstractButton *>("closeToTrayEnabled");
        auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(shortcut && closeToTray && tray && tray->contextMenu());
        closeToTray->setChecked(false);
        auto *showAction = tray->contextMenu()->actions().first();
        auto toggle = [&] { emit shortcut->activated(); };
        toggle();
        QTRY_VERIFY(window.isActiveWindow());
        button(window, QStringLiteral("添加记录"))->click();
        auto *title = window.findChild<StyledTitleEdit *>("workRecordTitle");
        QVERIFY(title && title->isVisible());
        title->setFocus();
        QTRY_VERIFY(title->hasFocus());
        QTest::keyClicks(title, "unfinished");
        auto cursor = title->textCursor();
        cursor.setPosition(3);
        title->setTextCursor(cursor);
        toggle();
        QVERIFY(!window.isVisible());
        QVERIFY(!QApplication::activeModalWidget());
        QWidget other;
        other.show();
        other.activateWindow();
        QTRY_VERIFY(other.isActiveWindow());
        toggle();
        QTRY_VERIFY(title->hasFocus());
        QCOMPARE(title->text(), QStringLiteral("unfinished"));
        QCOMPARE(title->textCursor().position(), 3);
        QVERIFY(title->isUndoAvailable());
        showAction->trigger();
        QVERIFY(window.mainWindowVisible());

        other.activateWindow();
        QTRY_VERIFY(other.isActiveWindow());
        toggle();
        QTRY_VERIFY(window.isActiveWindow());
        QVERIFY(window.mainWindowVisible());
        window.showMinimized();
        toggle();
        QTRY_VERIFY(window.isActiveWindow() && window.mainWindowVisible());

        QDialog prompt(&window);
        prompt.setModal(true);
        prompt.show();
        QTRY_COMPARE(QApplication::activeModalWidget(), &prompt);
        toggle();
        QVERIFY(prompt.isVisible() && window.isVisible());
    }

    void shortcutPreferencesAndLetterEditingRemainIsolated()
    {
        {
            MainWindow window;
            window.showMainWindow();
            button(window, QStringLiteral("设置"))->click();
            window.activateWindow();
            QTRY_VERIFY(window.isActiveWindow());
            auto *toggle = window.findChild<QAbstractButton *>("globalShortcutEnabled");
            auto *modifier = window.findChild<QButtonGroup *>("globalShortcutModifier");
            auto *letter = window.findChild<QLineEdit *>("globalShortcutLetter");
            auto *status = window.findChild<QLabel *>("globalShortcutStatus");
            auto *manage = window.findChild<QPushButton *>("manageSkinsButton");
            auto *shortcut = window.findChild<GlobalShortcut *>();
            QVERIFY(toggle && modifier && letter && status && manage && shortcut);
            QVERIFY(toggle->isChecked() && !shortcut->isRegistered() && status->isHidden());
            QVERIFY(!window.findChild<QPushButton *>("globalShortcutApply"));
            QSignalSpy activations(shortcut, &GlobalShortcut::activated);
            qintptr result = 123;
            QVERIFY(!shortcut->nativeEventFilter("windows_dispatcher_MSG", nullptr, &result));
            QCOMPARE(activations.count(), 0);
            QCOMPARE(result, qintptr(123));

            QTest::mouseClick(toggle, Qt::LeftButton);
            QVERIFY(!shortcut->enabled());
            modifier->button(int(Qt::ControlModifier))->click();
            QCOMPARE(database_->setting("global_shortcut_binding"), QStringLiteral("Ctrl+X"));
            letter->setFocus();
            QTRY_VERIFY(letter->hasFocus());
            QTest::mouseClick(letter, Qt::LeftButton);
            QCOMPARE(letter->selectedText(), QStringLiteral("X"));
            QTest::keyClicks(letter, "v");
            QVERIFY(letter->toolTip().contains(QStringLiteral("右键")) && status->isHidden());
            QTest::keyClicks(letter, "j");
            QCOMPARE(letter->text(), QStringLiteral("J"));
            QCOMPARE(database_->setting("global_shortcut_binding"), QStringLiteral("Ctrl+J"));

            QTest::keyClick(letter, Qt::Key_Backspace);
            QTest::keyClicks(letter, "1!");
            letter->insert(QStringLiteral("汉"));
            letter->insert(QStringLiteral("ab"));
            QVERIFY(letter->text().isEmpty());
            manage->setFocus();
            QTRY_VERIFY(manage->hasFocus());
            QCOMPARE(letter->text(), QStringLiteral("J"));
            QCOMPARE(database_->setting("global_shortcut_binding"), QStringLiteral("Ctrl+J"));
        }
        MainWindow restored;
        auto *toggle = restored.findChild<QAbstractButton *>("globalShortcutEnabled");
        auto *shortcut = restored.findChild<GlobalShortcut *>();
        auto *modifier = restored.findChild<QButtonGroup *>("globalShortcutModifier");
        auto *letter = restored.findChild<QLineEdit *>("globalShortcutLetter");
        QVERIFY(toggle && shortcut && modifier && letter && !toggle->isChecked());
        QCOMPARE(shortcut->binding(), QKeyCombination(Qt::ControlModifier, Qt::Key_J));
        toggle->click();
        QVERIFY(toggle->isChecked() && !shortcut->isRegistered());
        QCOMPARE(database_->setting("global_shortcut_enabled"), QStringLiteral("true"));
        modifier->button(int(Qt::AltModifier))->click();
        QCOMPARE(database_->setting("global_shortcut_binding"), QStringLiteral("Alt+J"));
        QTest::keyClicks(letter, "k");
        QCOMPARE(shortcut->binding(), QKeyCombination(Qt::AltModifier, Qt::Key_K));
        QCOMPARE(database_->setting("global_shortcut_binding"), QStringLiteral("Alt+K"));
    }

    void shortcutSettingsWriteFailure()
    {
        QVERIFY(database_->setSetting("global_shortcut_enabled", "false"));
        MainWindow window;
        auto *enable = window.findChild<QAbstractButton *>("globalShortcutEnabled");
        auto *letter = window.findChild<QLineEdit *>("globalShortcutLetter");
        auto *modifier = window.findChild<QButtonGroup *>("globalShortcutModifier");
        auto *status = window.findChild<QLabel *>("globalShortcutStatus");
        auto *shortcut = window.findChild<GlobalShortcut *>();
        QVERIFY(enable && letter && modifier && status && shortcut);
        const QString connection = QStringLiteral("blocked-shortcut-settings");
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", connection);
            db.setDatabaseName(database_->databasePath());
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec("CREATE TRIGGER fail_shortcut BEFORE INSERT ON app_settings "
                               "WHEN NEW.key IN ('global_shortcut_enabled','global_shortcut_binding') "
                               "BEGIN SELECT RAISE(ABORT,'blocked shortcut setting'); END"));
            QTest::keyClicks(letter, "j");
            QCOMPARE(GlobalShortcut::text(shortcut->binding()), QStringLiteral("Alt+X"));
            QCOMPARE(letter->text(), QStringLiteral("X"));
            QVERIFY(!status->isHidden() && status->text().contains("blocked shortcut setting"));
            QVERIFY(database_->setting("global_shortcut_binding").isEmpty());
            modifier->button(int(Qt::ControlModifier))->click();
            QCOMPARE(modifier->checkedId(), int(Qt::AltModifier));
            QCOMPARE(GlobalShortcut::text(shortcut->binding()), QStringLiteral("Alt+X"));
            QVERIFY(database_->setting("global_shortcut_binding").isEmpty());
            enable->click();
            QVERIFY(!enable->isChecked() && !shortcut->enabled());
            QCOMPARE(enable->text(), QStringLiteral("关闭"));
            QVERIFY(!status->isHidden() && status->text().contains("blocked shortcut setting"));
            QCOMPARE(database_->setting("global_shortcut_enabled"), QStringLiteral("false"));
        }
        QSqlDatabase::removeDatabase(connection);
    }

    void rules_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("rendered");
        QTest::addColumn<int>("level");
        QTest::newRow("h1") << QStringLiteral("# 标题") << QStringLiteral("标题") << 1;
        QTest::newRow("h2") << QStringLiteral("## 标题") << QStringLiteral("标题") << 2;
        QTest::newRow("h3") << QStringLiteral("### 标题") << QStringLiteral("标题") << 3;
        QTest::newRow("spaces") << QStringLiteral("##   标题  ") << QStringLiteral("标题  ") << 2;
        for (const auto &literal : {QStringLiteral("#### 四级不支持"), QStringLiteral("#无空格"),
                                    QStringLiteral("#\t制表符"), QStringLiteral(" # 缩进不是标题"),
                                    QStringLiteral("正文 # 符号"), QStringLiteral("#"), QStringLiteral("#   "),
                                    QStringLiteral("**粗体** [链接](https://example.com) ![图](file:///x)"),
                                    QStringLiteral("<h1>HTML</h1> & <img src='file:///x'>"),
                                    QStringLiteral("- 列表"), QStringLiteral("旧记录：普通文本")}) {
            QTest::newRow(qPrintable(literal)) << literal << literal << 0;
        }
        QTest::newRow("closing-hashes-literal") << QStringLiteral("# 标题 ###") << QStringLiteral("标题 ###") << 1;
    }
    void rules()
    {
        QFETCH(QString, source);
        QFETCH(QString, rendered);
        QFETCH(int, level);
        QTextDocument document;
        HeadingText::render(document, source);
        QCOMPARE(document.toPlainText(), rendered);
        QCOMPARE(document.firstBlock().blockFormat().headingLevel(), level);
        for (auto it = document.firstBlock().begin(); !it.atEnd(); ++it) {
            QVERIFY(!it.fragment().charFormat().isAnchor());
            QVERIFY(!it.fragment().charFormat().isImageFormat());
        }
        QVERIFY(document.firstBlock().textList() == nullptr);
    }
    void formattingAndWhitespace()
    {
        QTextDocument document;
        QFont base = QApplication::font();
        base.setPointSizeF(10);
        document.setDefaultFont(base);
        HeadingText::render(document, QStringLiteral("# A\r\n## B\r\n### C\r\nbody\r\n\r\n  spaces  \r\n"));
        QCOMPARE(document.toPlainText(), QStringLiteral("A\nB\nC\nbody\n\n  spaces  \n"));
        QCOMPARE(document.blockCount(), 7);
        qreal previous = 100;
        for (int i = 0; i < 3; ++i) {
            const auto block = document.findBlockByNumber(i);
            QCOMPARE(block.blockFormat().headingLevel(), i + 1);
            const auto format = block.begin().fragment().charFormat();
            QCOMPARE(format.fontWeight(), int(QFont::Bold));
            QVERIFY(format.fontPointSize() < previous);
            previous = format.fontPointSize();
        }
        QCOMPARE(document.findBlockByNumber(3).blockFormat().headingLevel(), 0);
        QCOMPARE(document.findBlockByNumber(3).begin().fragment().charFormat().fontPointSize(), 10.0);
        HeadingText::render(document, QStringLiteral("plain"));
        QCOMPARE(document.firstBlock().blockFormat().headingLevel(), 0);
        QCOMPARE(document.firstBlock().begin().fragment().charFormat().fontWeight(), base.weight());
    }
    void editorSwitchUndoAndPaste()
    {
        HeadingTextEdit editor;
        editor.resize(600, 400);
        editor.show();
        auto *source = editor.findChild<QPlainTextEdit *>(QStringLiteral("headingSource"));
        auto *preview = editor.findChild<QTextEdit *>(QStringLiteral("headingPreview"));
        QVERIFY(source && preview);
        const QString original = QStringLiteral("\n  原文\n") + sample + QStringLiteral("\n\n");
        editor.setPlainText(original);
        source->moveCursor(QTextCursor::End);
        source->insertPlainText(QStringLiteral("补充"));
        const int position = source->textCursor().position();
        for (int i = 0; i < 3; ++i) {
            editor.setPreviewMode(true);
            QCOMPARE(editor.toPlainText(), original + QStringLiteral("补充"));
            QVERIFY(!preview->toPlainText().contains(QStringLiteral("# 今日")));
            QVERIFY(preview->toPlainText().contains(QStringLiteral("<b>不是粗体</b>")));
            editor.setPreviewMode(false);
            QCOMPARE(source->textCursor().position(), position);
        }
        QVERIFY(source->document()->isUndoAvailable());
        source->undo();
        QCOMPARE(editor.toPlainText(), original);
        source->redo();
        QCOMPARE(editor.toPlainText(), original + QStringLiteral("补充"));
        auto *mime = new QMimeData;
        mime->setText(QStringLiteral("<b>粘贴原文</b>"));
        mime->setHtml(QStringLiteral("<b>粘贴原文</b>"));
        QApplication::clipboard()->setMimeData(mime);
        source->selectAll();
        source->paste();
        QCOMPARE(editor.toPlainText(), QStringLiteral("<b>粘贴原文</b>"));
        editor.setPreviewMode(true);
        editor.setPlainText(QStringLiteral("## 切换记录后"));
        QCOMPARE(preview->toPlainText(), QStringLiteral("切换记录后"));
        editor.clear();
        QVERIFY(!editor.isPreviewMode());
        QVERIFY(editor.toPlainText().isEmpty());
    }
    void previewTabIsLeftAndEditTabIsRight()
    {
        HeadingTextEdit editor;
        editor.resize(600, 400);
        editor.show();
        editor.setPlainText(sample);
        auto *tabs = editor.findChild<QTabBar *>();
        auto *source = editor.findChild<QPlainTextEdit *>();
        auto *preview = editor.findChild<QTextEdit *>();
        QCOMPARE(tabs->tabText(0), QStringLiteral("预览"));
        QCOMPARE(tabs->tabText(1), QStringLiteral("编辑"));
        QVERIFY(!editor.isPreviewMode());
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(preview->isVisible());
        QVERIFY(!preview->isReadOnly());
        QSignalSpy changes(&editor, &HeadingTextEdit::textChanged);
        QSignalSpy modes(&editor, &HeadingTextEdit::previewModeChanged);
        QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, tabs->tabRect(0).center());
        QVERIFY(editor.isPreviewMode());
        QVERIFY(preview->isVisible());
        QVERIFY(preview->isReadOnly());
        QCOMPARE(editor.focusProxy(), preview);
        QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, tabs->tabRect(1).center());
        QVERIFY(!editor.isPreviewMode());
        QVERIFY(preview->isVisible());
        QVERIFY(!preview->isReadOnly());
        QCOMPARE(editor.focusProxy(), preview);
        editor.setSourceMode(true);
        QVERIFY(source->isVisible());
        editor.setSourceMode(false);
        QCOMPARE(editor.toPlainText(), sample);
        QCOMPARE(changes.count(), 0);
        QCOMPARE(modes.count(), 2);
        QCOMPARE(modes.at(0).at(0).toBool(), true);
        QCOMPARE(modes.at(1).at(0).toBool(), false);
        editor.setPreviewMode(true);
        QCOMPARE(tabs->currentIndex(), 0);
        editor.clear();
        QCOMPARE(tabs->currentIndex(), 1);
    }
    void editorZoomPersistsAcrossReopen()
    {
        const QString key = QStringLiteral("text_zoom.work_record.test");
        {
            HeadingTextEdit editor;
            bindPersistentTextZoom(&editor, database_.get(), key);
            editor.setPlainText(sample);
            QSignalSpy changes(&editor, &HeadingTextEdit::textChanged);
            editor.setTextPointSize(19.5);
            QCOMPARE(database_->setting(key).toDouble(), 19.5);
            QCOMPARE(changes.count(), 0);
            QCOMPARE(editor.toPlainText(), sample);
        }
        database_.reset();
        database_ = std::make_unique<AppDatabase>();
        QString error;
        QVERIFY2(database_->open(&error), qPrintable(error));
        HeadingTextEdit reopened;
        QSignalSpy sizeChanges(&reopened, &HeadingTextEdit::textPointSizeChanged);
        bindPersistentTextZoom(&reopened, database_.get(), key);
        reopened.setPlainText(sample);
        QCOMPARE(reopened.findChild<QPlainTextEdit *>()->font().pointSizeF(), 19.5);
        reopened.setPreviewMode(true);
        QCOMPARE(reopened.findChild<QTextEdit *>()->document()->defaultFont().pointSizeF(), 19.5);
        reopened.setTextPointSize(21);
        QCOMPARE(database_->setting(key).toDouble(), 21.0);
        QVERIFY(database_->setting(QStringLiteral("text_zoom.other")).isEmpty());
        QCOMPARE(sizeChanges.count(), 2);
    }
    void editorZoomInvalidPreference()
    {
        for (const auto &value : {"garbage", "nan", "inf", "0", "-1", "73"}) {
            QVERIFY(database_->setSetting(QStringLiteral("text_zoom.work_record.test"), QString::fromLatin1(value)));
            HeadingTextEdit editor;
            const QFont original = editor.findChild<QPlainTextEdit *>()->font();
            bindPersistentTextZoom(&editor, database_.get(), QStringLiteral("text_zoom.work_record.test"));
            QCOMPARE(editor.findChild<QPlainTextEdit *>()->font(), original);
        }
    }
    void editorWheelZoomPreservesState_data()
    {
        QTest::addColumn<bool>("pixelFont");
        QTest::newRow("point-font") << false;
        QTest::newRow("pixel-font") << true;
    }
    void editorWheelZoomPreservesState()
    {
        QFETCH(bool, pixelFont);
        HeadingTextEdit editor, other;
        QFont font = editor.font();
        if (pixelFont) font.setPixelSize(20);
        else font.setPointSizeF(12);
        editor.setFont(font);
        editor.resize(600, 400);
        editor.show();
        editor.setPlainText(sample);
        auto *source = editor.findChild<QPlainTextEdit *>();
        auto *preview = editor.findChild<QTextEdit *>();
        auto *tabs = editor.findChild<QTabBar *>();
        const QFont tabsFont = tabs->font();
        const QFont otherFont = other.findChild<QPlainTextEdit *>()->font();
        editor.setPreviewMode(true);
        const qreal initialSize = preview->document()->defaultFont().pointSizeF();
        editor.setPreviewMode(false);
        source->moveCursor(QTextCursor::End);
        source->insertPlainText(QStringLiteral("补充"));
        QTextCursor selection = source->textCursor();
        selection.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor, 2);
        source->setTextCursor(selection);
        const int position = selection.position(), anchor = selection.anchor();
        const bool modified = source->document()->isModified();
        QSignalSpy changes(&editor, &HeadingTextEdit::textChanged);

        sendWheel(source->viewport(), 120);
        QCOMPARE(source->font().pointSizeF(), initialSize + 1);
        QCOMPARE(editor.toPlainText(), sample + QStringLiteral("补充"));
        QCOMPARE(source->textCursor().position(), position);
        QCOMPARE(source->textCursor().anchor(), anchor);
        QCOMPARE(source->document()->isModified(), modified);
        editor.setPreviewMode(true);
        selection = preview->textCursor();
        selection.setPosition(0);
        selection.setPosition(4, QTextCursor::KeepAnchor);
        preview->setTextCursor(selection);
        const QString selected = preview->textCursor().selectedText();
        sendWheel(preview->viewport(), 120);
        QCOMPARE(preview->textCursor().selectedText(), selected);
        QCOMPARE(source->font().pointSizeF(), initialSize + 2);
        QCOMPARE(preview->document()->defaultFont().pointSizeF(), initialSize + 2);
        const qreal scales[] = {1.6, 1.35, 1.15};
        for (int level = 0; level < 3; ++level) {
            const auto format = preview->document()->findBlockByNumber(level * 2).begin().fragment().charFormat();
            QCOMPARE(format.fontPointSize(), (initialSize + 2) * scales[level]);
        }
        QCOMPARE(changes.count(), 0);
        QCOMPARE(tabs->font(), tabsFont);
        QCOMPARE(other.findChild<QPlainTextEdit *>()->font(), otherFont);
        editor.setPreviewMode(false);
        QCOMPARE(source->textCursor().position(), position);
        QCOMPARE(source->textCursor().anchor(), anchor);
        source->undo();
        QCOMPARE(editor.toPlainText(), sample);
        source->redo();
        QCOMPARE(editor.toPlainText(), sample + QStringLiteral("补充"));
    }
    void editorWheelZoomScrollingAndLimits()
    {
        HeadingTextEdit editor;
        editor.resize(500, 320);
        editor.show();
        editor.setPlainText(sample.repeated(30));
        auto *source = editor.findChild<QPlainTextEdit *>();
        auto *preview = editor.findChild<QTextEdit *>();
        const qreal initialSize = source->font().pointSizeF();
        sendWheel(source->viewport(), -120, Qt::NoModifier);
        QVERIFY(source->verticalScrollBar()->value() > 0);
        QCOMPARE(source->font().pointSizeF(), initialSize);
        sendWheel(source->viewport(), 60);
        QCOMPARE(source->font().pointSizeF(), initialSize + 0.5);
        sendWheel(source->viewport(), 0, Qt::ControlModifier, -20);
        QCOMPARE(source->font().pointSizeF(), initialSize);
        editor.setPreviewMode(true);
        auto *scroll = preview->verticalScrollBar();
        scroll->setValue(scroll->maximum() / 2);
        const auto top = preview->cursorForPosition(QPoint(0, 0));
        const int topPosition = top.position();
        const int topOffset = preview->cursorRect(top).top();
        sendWheel(preview->viewport(), 120);
        QTextCursor restored(preview->document());
        restored.setPosition(topPosition);
        QVERIFY(qAbs(preview->cursorRect(restored).top() - topOffset) <= 1);
        const int beforeScroll = scroll->value();
        sendWheel(preview->viewport(), -120, Qt::NoModifier);
        QVERIFY(scroll->value() > beforeScroll);
        QCOMPARE(source->font().pointSizeF(), initialSize + 1);
        sendWheel(preview->viewport(), 12000);
        QCOMPARE(source->font().pointSizeF(), 72.0);
        sendWheel(preview->viewport(), -12000);
        QCOMPARE(source->font().pointSizeF(), 6.0);
        sendWheel(preview->viewport(), 120);
        QCOMPARE(source->font().pointSizeF(), 7.0);
        QCOMPARE(editor.toPlainText(), sample.repeated(30));
        QVERIFY(!source->document()->isModified());
    }
    void listWrappingAndSelection()
    {
        QListWidget list;
        HeadingText::configureList(&list);
        list.resize(600, 240);
        list.show();
        // QStyledItemDelegate's display text normalizes line breaks. Verify the
        // custom delegate measures the original model text, not that substitute.
        const QString multiline = QStringLiteral("\n# 标题\n正文\n## 子标题\n其他正文");
        list.addItem(multiline);
        QTest::qWait(20);
        QStyleOptionViewItem option;
        option.initFrom(&list);
        QTextDocument expected;
        expected.setDefaultFont(list.font());
        HeadingText::render(expected, multiline);
        expected.setTextWidth(list.viewport()->width() - 20);
        QCOMPARE(list.itemDelegate()->sizeHint(option, list.model()->index(0, 0)).height(),
                 qCeil(expected.size().height()) + 16);
        list.clear();
        const QString longText = QStringLiteral("# 长记录\n") + QString(600, QChar(0x4e2d));
        list.addItem(longText);
        list.addItem(QStringLiteral("## 第二条"));
        list.resize(600, 240);
        list.show();
        QTest::qWait(30);
        const int wideHeight = list.sizeHintForRow(0);
        list.resize(260, 240);
        QTest::qWait(30);
        QVERIFY(list.sizeHintForRow(0) > wideHeight);
        QVERIFY(list.verticalScrollBar()->maximum() > 0);
        QCOMPARE(list.verticalScrollMode(), QAbstractItemView::ScrollPerPixel);
        list.setCurrentRow(1);
        list.scrollToItem(list.item(1));
        QTest::qWait(20);
        QVERIFY(list.viewport()->rect().intersects(list.visualItemRect(list.item(1))));
        QCOMPARE(list.item(0)->text(), longText);
        QCOMPARE(list.currentRow(), 1);
        capture(list, QStringLiteral("list-narrow"));
    }

    void collaborationStorage()
    {
        int first=0, second=0, folder=0, other=0;
        QString error;
        QVERIFY(database_->addProject("First", "", &first));
        QVERIFY(database_->addProject("Second", "", &second));
        for (const auto &project : database_->projects()) QVERIFY(!project.completed);
        QVERIFY(database_->setProjectCompleted(first,true));
        QVERIFY(database_->updateProject(first,"Renamed","D:/project"));
        QVERIFY(database_->addRecordFolder(first,"  初始化工作区  ",&folder));
        QCOMPARE(database_->recordFolders(first).first().name,QStringLiteral("初始化工作区"));
        QVERIFY(!database_->addRecordFolder(first,"初始化工作区",nullptr,&error));
        QVERIFY(!database_->addRecordFolder(first," \t ",nullptr,&error));
        QVERIFY(database_->addRecordFolder(second,"初始化工作区",&other));
        QVERIFY(database_->addWorkRecord(first,"Prompt",sample,folder));
        const auto original = database_->workRecords(first).first();
        QCOMPARE(original.folderId,folder);
        QVERIFY(!database_->setWorkRecordFolder(original.id,other,&error));
        QVERIFY(!database_->addWorkRecord(first,"bad",sample,other,&error));
        QVERIFY(!database_->setWorkRecordFolder(original.id,999999,&error));
        QCOMPARE(database_->workRecords(first).size(),1);
        QCOMPARE(database_->workRecords(first).first().folderId,folder);
        QVERIFY(database_->setWorkRecordFolder(original.id,0));
        QCOMPARE(database_->workRecords(first).first().folderId,0);
        QVERIFY(database_->setWorkRecordFolder(original.id,folder));
        QVERIFY(database_->renameRecordFolder(folder,"工作区初始化"));
        {
            AppDatabase reopened;
            QVERIFY(reopened.open());
            bool found=false;
            for (const auto &project : reopened.projects()) if (project.id == first) {
                QVERIFY(project.completed);
                QCOMPARE(project.directory,QStringLiteral("D:/project"));
                found=true;
            }
            QVERIFY(found);
            QCOMPARE(reopened.workRecords(first).first().folderId,folder);
            QCOMPARE(reopened.recordFolders(first).first().name,QStringLiteral("工作区初始化"));
        }
        QVERIFY(database_->deleteRecordFolder(folder));
        const auto retained=database_->workRecords(first).first();
        QCOMPARE(retained.folderId,0);
        QCOMPARE(retained.pages,original.pages);
        QCOMPARE(retained.createdAt,original.createdAt);
        QCOMPARE(retained.updatedAt,original.updatedAt);
        QVERIFY(database_->setProjectCompleted(first,false));
        QVERIFY(database_->addRecordFolder(first,"Temporary",&folder));
        QVERIFY(database_->setWorkRecordFolder(retained.id,folder));
        QVERIFY(database_->deleteProject(first));
        QVERIFY(database_->recordFolders(first).isEmpty());
        QVERIFY(database_->workRecords(first).isEmpty());
        QCOMPARE(database_->recordFolders(second).size(),1);
    }

    void collaborationFoldersUi()
    {
        int project=0, second=0, optimization=0;
        QVERIFY(database_->addProject(QStringLiteral("AI 协作工作台"),"",&project));
        QVERIFY(database_->addProject(QStringLiteral("已完成的界面调研"),"",&second));
        QVERIFY(database_->setProjectCompleted(second,true));
        QVERIFY(database_->setSetting("projects.last_selected",QString::number(project)));
        QVERIFY(database_->addRecordFolder(project,QStringLiteral("界面优化"),&optimization));
        QVERIFY(database_->addWorkRecord(project,QStringLiteral("通用协作要求"),sample));
        MainWindow window;
        window.show();
        button(window,QStringLiteral("项目"))->click();
        auto *page=window.findChild<ProjectsPage *>();
        auto *tree=page->findChild<QTreeWidget *>("workRecordList");
        auto *projects=page->findChild<QListWidget *>("projectList");
        auto *search=page->findChild<QLineEdit *>("recordSearch");
        QVERIFY(tree && projects && search);
        auto *add = page->findChild<QPushButton *>("addWorkRecordButton");
        QVERIFY(add && add->isVisible());
        QCOMPARE(tree->font().pointSize(), 11);
        QCOMPARE(add->x(), tree->x());
        QVERIFY(add->y() > tree->geometry().bottom());
        QCOMPARE(search->width(), tree->width());
        auto folderByName=[&](const QString &name) -> QTreeWidgetItem * {
            for (int i=0;i<tree->topLevelItemCount();++i)
                if (tree->topLevelItem(i)->data(0,Qt::UserRole+1).toBool() && tree->topLevelItem(i)->text(0)==name) return tree->topLevelItem(i);
            return nullptr;
        };
        auto showMenu=[&] { tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center()); };
        auto *statusTabs=page->findChild<QTabBar *>("projectStatusTabs");
        QVERIFY(statusTabs && projects->currentItem()->icon().isNull());
        QVERIFY(projects->currentItem()->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("进行中")));
        QVERIFY(!projects->currentItem()->text().contains(QStringLiteral("进行中")));
        interactMenu([&](QMenu &menu) {
            require(menuAction(menu,QStringLiteral("进行中"))->isChecked(),"Default status missing");
            for (auto *a : menu.actions()) require(!a->text().contains("Markdown"), "Project transfer action");
            capture(menu,QStringLiteral("project-status-menu"));
            menuAction(menu,QStringLiteral("已完成"))->trigger();
        }, [&]{ projects->customContextMenuRequested(projects->visualItemRect(projects->currentItem()).center()); });
        QCOMPARE(projects->count(),0);
        statusTabs->setCurrentIndex(1);
        QCOMPARE(projects->currentItem()->data(Qt::UserRole).toInt(),project);
        QVERIFY(projects->currentItem()->icon().isNull());
        QVERIFY(projects->currentItem()->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("已完成")));
        capture(window,QStringLiteral("project-status-tabs"));
        interactMenu([&](QMenu &menu) { menuAction(menu,QStringLiteral("进行中"))->trigger(); },
            [&]{ projects->customContextMenuRequested(projects->visualItemRect(projects->currentItem()).center()); });
        statusTabs->setCurrentIndex(0);
        interact(QStringLiteral("新建文件夹"),[&](QDialog &dialog) {
            auto *name=dialog.findChild<QLineEdit *>("recordFolderName");
            require(!button(dialog,QStringLiteral("新建"))->isEnabled(),"Empty name accepted");
            name->setText(QStringLiteral("界面优化"));
            button(dialog,QStringLiteral("新建"))->click();
            require(dialog.isVisible() && dialog.findChild<QLabel *>("folderError")->isVisible(),"Duplicate folder accepted");
            name->setText(QStringLiteral("初始化工作区"));
            button(dialog,QStringLiteral("新建"))->click();
        },[&]{ button(window,QStringLiteral("新建文件夹"))->click(); });
        auto *initialization=folderByName(QStringLiteral("初始化工作区"));
        QVERIFY(initialization && initialization->isExpanded());
        const int folder=initialization->data(0,Qt::UserRole).toInt();
        interact(QStringLiteral("添加记录"),[&](QDialog &dialog) {
            dialog.findChild<StyledTitleEdit *>("workRecordTitle")->setText(QStringLiteral("初始化检查清单"));
            dialogEditor(dialog)->setPlainText(sample);
            saveDialog(dialog);
        },[&]{ button(window,QStringLiteral("添加记录"))->click(); });
        initialization=folderByName(QStringLiteral("初始化工作区"));
        QCOMPARE(initialization->childCount(),1);
        QCOMPARE(database_->workRecords(project).first().folderId,folder);
        QCoreApplication::processEvents();
        const auto recordImage = initialization->child(0)->icon(0).pixmap(16,16).toImage();
        QVERIFY(!recordImage.isNull());
        tree->setCurrentItem(initialization->child(0));
        interactMenu([&](QMenu &menu) {
            for (auto *a : menu.actions()) require(!a->text().contains("Markdown"), "File transfer action");
            menuAction(menu, QStringLiteral("改为笔记"))->trigger();
        }, showMenu);
        initialization = folderByName(QStringLiteral("初始化工作区"));
        const auto noteImage = initialization->child(0)->icon(0).pixmap(16,16).toImage();
        QVERIFY(!noteImage.isNull() && noteImage != recordImage);
        QCOMPARE(database_->workRecords(project).first().kind, AppDatabase::FileKind::Note);
        QVERIFY(initialization->child(0)->data(0, Qt::AccessibleTextRole).toString().contains(QStringLiteral("笔记")));
        const QRect folderRect=tree->visualItemRect(initialization);
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,
            QPoint(folderRect.left()-tree->indentation()/2,folderRect.center().y()));
        QVERIFY(!initialization->isExpanded());
        tree->setCurrentItem(initialization);
        QTest::keyClick(tree,Qt::Key_Return);
        QVERIFY(initialization->isExpanded());
        tree->setCurrentItem(initialization->child(0));
        initialization->setExpanded(false);
        for (auto *action : page->findChildren<QPushButton *>())
            QVERIFY(action->text() != QStringLiteral("删除"));
        search->setText(QStringLiteral("初始化检查"));
        QVERIFY(initialization->isExpanded() && !initialization->isHidden());
        QVERIFY(folderByName(QStringLiteral("界面优化"))->isHidden());
        capture(window,QStringLiteral("collaboration-search"));
        search->clear();
        QVERIFY(!initialization->isExpanded());
        initialization->setExpanded(true);
        tree->setCurrentItem(initialization->child(0));
        auto *orderedTree=static_cast<SiblingOrderTree *>(tree);
        QVERIFY(orderedTree->dropSelectionAt(tree->visualItemRect(folderByName(QStringLiteral("界面优化"))).center()));
        QCOMPARE(folderByName(QStringLiteral("界面优化"))->childCount(),1);
        QCOMPARE(database_->workRecords(project).first().folderId,optimization);
        QVERIFY(tree->currentItem()->parent()->isExpanded());
        QVERIFY(orderedTree->dropSelectionAt(QPoint(tree->viewport()->width()/2,tree->viewport()->height()-5)));
        QVERIFY(!tree->currentItem()->parent()); QCOMPARE(database_->workRecords(project).first().folderId,0);
        QVERIFY(orderedTree->transferSelectionTo(folderByName(QStringLiteral("界面优化"))));
        tree->setCurrentItem(folderByName(QStringLiteral("初始化工作区")));
        interactMenu([&](QMenu &menu) {
            interact(QStringLiteral("重命名文件夹"),[&](QDialog &dialog) {
                dialog.findChild<QLineEdit *>("recordFolderName")->setText(QStringLiteral("工作区初始化"));
                saveDialog(dialog);
            },[&]{
                require(menuAction(menu,QStringLiteral("批量导出 Markdown…")), "Folder export missing");
                menuAction(menu,QStringLiteral("重命名文件夹"))->trigger();
            });
        },showMenu);
        QVERIFY(folderByName(QStringLiteral("工作区初始化")));
        interact(QStringLiteral("添加笔记"),[&](QDialog &dialog) {
            dialog.findChild<StyledTitleEdit *>("workRecordTitle")->setText(QStringLiteral("建立项目约定"));
            dialogEditor(dialog)->setPlainText(sample);
            saveDialog(dialog);
        },[&]{ button(window,QStringLiteral("添加笔记"))->click(); });
        QCOMPARE(database_->workRecords(project).first().kind, AppDatabase::FileKind::Note);
        folderByName(QStringLiteral("工作区初始化"))->setExpanded(false);
        window.resize(1180,780);
        capture(window,QStringLiteral("collaboration-folders"));
        window.resize(980,640);
        capture(window,QStringLiteral("collaboration-folders-compact"));
        search->setText(QStringLiteral("没有这条记录"));
        QVERIFY(page->findChild<QLabel *>("recordHint")->isVisible());
        QVERIFY(tree->viewport()->findChild<QLabel *>("emptyViewHint")->isVisible());
        capture(window,QStringLiteral("projects-no-results"));
        search->clear();
        // Fold state survives creating a second page against the same portable store.
        folderByName(QStringLiteral("工作区初始化"))->setExpanded(false);
        ProjectsPage restored(database_.get());
        auto *restoredTree=restored.findChild<QTreeWidget *>("workRecordList");
        bool found=false;
        for (int i=0;i<restoredTree->topLevelItemCount();++i) {
            auto *item=restoredTree->topLevelItem(i);
            if (item->text(0)==QStringLiteral("工作区初始化")) { QVERIFY(!item->isExpanded()); found=true; }
        }
        QVERIFY(found);
        tree->setCurrentItem(folderByName(QStringLiteral("界面优化")));
        interactMenu([&](QMenu &menu) {
            interact(QStringLiteral("删除文件夹"),[&](QDialog &dialog) {
                auto *message=qobject_cast<QMessageBox *>(&dialog);
                require(message && message->text().contains(QStringLiteral("记录和笔记会保留")),"Record preservation not explained");
                message->button(QMessageBox::Yes)->click();
            },[&]{menuAction(menu,QStringLiteral("删除文件夹…"))->trigger();});
        },showMenu);
        QCOMPARE(database_->workRecords(project).size(),3);
        for (const auto &record : database_->workRecords(project))
            if (record.title == QStringLiteral("初始化检查清单")) QCOMPARE(record.folderId,0);
        QVERIFY(!folderByName(QStringLiteral("界面优化")));
        const auto matches = tree->findItems(QStringLiteral("初始化检查清单"), Qt::MatchExactly);
        QCOMPARE(matches.size(), 1);
        tree->setCurrentItem(folderByName(QStringLiteral("工作区初始化")));
        interactMenu([&](QMenu &menu) {
            interact(QStringLiteral("删除笔记"), [&](QDialog &dialog) {
                auto *confirmation = qobject_cast<QMessageBox *>(&dialog);
                require(confirmation, "Missing record deletion confirmation");
                confirmation->button(QMessageBox::Yes)->click();
            }, [&]{ menuAction(menu, QStringLiteral("删除笔记…"))->trigger(); });
        }, [&]{ tree->customContextMenuRequested(tree->visualItemRect(matches.first()).center()); });
        QCOMPARE(database_->workRecords(project).size(), 2);
        for (const auto &record : database_->workRecords(project))
            QVERIFY(record.title != QStringLiteral("初始化检查清单"));
        button(window,QStringLiteral("Git 历史"))->setFocus();
        QVERIFY(!page->findChild<HeadingTextEdit *>(QStringLiteral("projectOutline")));
    }

    void collaborationFolderStars()
    {
        int project=0, other=0, alpha=0, beta=0, zeta=0, otherFolder=0;
        QVERIFY(database_->addProject(QStringLiteral("重点协作资料"),"",&project));
        QVERIFY(database_->addProject(QStringLiteral("另一项目"),"",&other));
        QVERIFY(database_->addRecordFolder(project,"Alpha 常规资料",&alpha));
        QVERIFY(database_->addRecordFolder(project,"Beta 项目约定",&beta));
        QVERIFY(database_->addRecordFolder(project,"Zeta 本周重点",&zeta));
        QVERIFY(database_->addRecordFolder(other,"Other 项目资料",&otherFolder));
        QVERIFY(database_->setRecordFolderStarred(otherFolder,true));
        QVERIFY(database_->addWorkRecord(project,QStringLiteral("本周验收清单"),sample,zeta));
        const auto original=database_->workRecords(project).first();
        QVERIFY(database_->setSetting("projects.last_selected",QString::number(project)));
        const QString expandedKey=QStringLiteral("projects.%1.expanded_record_folders").arg(project);
        QVERIFY(database_->setSetting(expandedKey,QString::number(zeta)));
        MainWindow window;
        window.show();
        button(window,QStringLiteral("项目"))->click();
        auto *page=window.findChild<ProjectsPage *>();
        auto *tree=page->findChild<QTreeWidget *>("workRecordList");
        auto *search=page->findChild<QLineEdit *>("recordSearch");
        auto folderById=[&](int id) -> QTreeWidgetItem * {
            for (int i=0;i<tree->topLevelItemCount();++i) {
                auto *item=tree->topLevelItem(i);
                if (item->data(0,Qt::UserRole+1).toBool() && item->data(0,Qt::UserRole).toInt()==id) return item;
            }
            return nullptr;
        };
        auto toggle=[&](int id, bool starred) {
            tree->setCurrentItem(folderById(id));
            interactMenu([&](QMenu &menu) {
                auto *action=menuAction(menu,starred ? QStringLiteral("取消重点标记") : QStringLiteral("标记重点并置顶"));
                require(!action->icon().isNull(),"Star action icon missing");
                action->trigger();
            },[&]{tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());});
        };
        QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),alpha);
        const auto ordinaryIcon=folderById(zeta)->icon(0).pixmap(16,16).toImage();
        toggle(zeta,false);
        QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),zeta);
        QCOMPARE(tree->currentItem(),folderById(zeta));
        QVERIFY(folderById(zeta)->isExpanded());
        QCOMPARE(folderById(zeta)->text(0),QStringLiteral("Zeta 本周重点"));
        QVERIFY(folderById(zeta)->toolTip(0).contains(QStringLiteral("已置顶")));
        QVERIFY(folderById(zeta)->data(0,Qt::AccessibleTextRole).toString().contains(QStringLiteral("重点文件夹")));
        QVERIFY(folderById(zeta)->icon(0).pixmap(16,16).toImage()!=ordinaryIcon);
        toggle(beta,false);
        QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),beta);
        QCOMPARE(tree->topLevelItem(1)->data(0,Qt::UserRole).toInt(),zeta);
        QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole).toInt(),alpha);
        QVERIFY(!folderById(beta)->isExpanded());
        QVERIFY(database_->recordFolders(other).first().starred);
        const auto retained=database_->workRecords(project).first();
        QCOMPARE(retained.pages,original.pages);
        QCOMPARE(retained.folderId,original.folderId);
        QCOMPARE(retained.createdAt,original.createdAt);
        QCOMPARE(retained.updatedAt,original.updatedAt);
        window.resize(1180,780);
        capture(window,QStringLiteral("collaboration-starred-folders"));
        window.resize(980,640);
        capture(window,QStringLiteral("collaboration-starred-folders-compact"));
        tree->setCurrentItem(folderById(beta));
        interactMenu([&](QMenu &menu) {
            capture(menu,QStringLiteral("collaboration-starred-folder-menu"));
        },[&]{tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());});
        search->setText(QStringLiteral("本周验收"));
        QVERIFY(folderById(zeta)->isExpanded());
        QVERIFY(folderById(beta)->isHidden());
        toggle(zeta,true);
        QCOMPARE(search->text(),QStringLiteral("本周验收"));
        QVERIFY(folderById(zeta)->isExpanded() && !folderById(zeta)->isHidden());
        QVERIFY(folderById(beta)->isHidden());
        QCOMPARE(tree->currentItem(),folderById(zeta));
        search->clear();
        QVERIFY(folderById(zeta)->isExpanded());
        QVERIFY(!folderById(beta)->isExpanded());
        QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),beta);
        QCOMPARE(tree->topLevelItem(1)->data(0,Qt::UserRole).toInt(),alpha);
        toggle(beta,true);
        QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),alpha);
        QCOMPARE(tree->topLevelItem(1)->data(0,Qt::UserRole).toInt(),beta);
        QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole).toInt(),zeta);
        toggle(zeta,false);
        tree->setCurrentItem(folderById(zeta));
        interactMenu([&](QMenu &menu) {
            interact(QStringLiteral("重命名文件夹"),[&](QDialog &dialog) {
                auto *name=dialog.findChild<QLineEdit *>("recordFolderName");
                require(name->text()==QStringLiteral("Zeta 本周重点"),"Star leaked into folder name");
                name->setText(QStringLiteral("本周重点 & 验收"));
                saveDialog(dialog);
            },[&]{menuAction(menu,QStringLiteral("重命名文件夹"))->trigger();});
        },[&]{tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());});
        QVERIFY(database_->recordFolders(project).first().starred);
        QCOMPARE(tree->topLevelItem(0)->text(0),QStringLiteral("本周重点 & 验收"));
        {
            AppDatabase reopened;
            QVERIFY(reopened.open());
            ProjectsPage restored(&reopened);
            const auto *restoredTree=restored.findChild<QTreeWidget *>("workRecordList");
            QCOMPARE(restoredTree->topLevelItem(0)->data(0,Qt::UserRole).toInt(),zeta);
            QVERIFY(restoredTree->topLevelItem(0)->toolTip(0).contains(QStringLiteral("已置顶")));
        }
        const QString connection=QStringLiteral("folder-star-failure");
        {
            auto sql=QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),connection);
            sql.setDatabaseName(database_->databasePath());
            QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec("CREATE TRIGGER fail_folder_star BEFORE UPDATE OF starred ON project_record_folders BEGIN SELECT RAISE(ABORT,'star write blocked'); END"));
            tree->setCurrentItem(folderById(zeta));
            interactMenu([&](QMenu &menu) {
                interact(QStringLiteral("数据操作失败"),[&](QDialog &dialog) {
                    auto *message=qobject_cast<QMessageBox *>(&dialog);
                    require(message && message->text().contains("star write blocked"),"Star save failure hidden");
                    message->button(QMessageBox::Ok)->click();
                },[&]{menuAction(menu,QStringLiteral("取消重点标记"))->trigger();});
            },[&]{tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());});
            QVERIFY(query.exec("DROP TRIGGER fail_folder_star"));
        }
        QSqlDatabase::removeDatabase(connection);
        QVERIFY(database_->recordFolders(project).first().starred);
        QCOMPARE(tree->topLevelItem(0),folderById(zeta));
        QVERIFY(folderById(zeta)->toolTip(0).contains(QStringLiteral("已置顶")));
    }

    void projectStatusTabsUi()
    {
        QList<int> projectIds;
        for (const auto &name : {QStringLiteral("Orchestrate 日常工作台"), QStringLiteral("已交付的界面调研"),
                QStringLiteral("文献阅读与实验记录——长项目名称在窄栏中省略"), QStringLiteral("归档资料整理")}) {
            int id=0; QVERIFY(database_->addProject(name,"",&id)); projectIds.append(id);
        }
        const int a=projectIds[0], b=projectIds[1], c=projectIds[2], d=projectIds[3];
        QVERIFY(database_->setProjectCompleted(b,true));
        QVERIFY(database_->setProjectCompleted(d,true));
        QVERIFY(database_->reorderProjects(projectIds));
        QVERIFY(database_->setSetting("projects.last_selected",QString::number(b)));
        QVERIFY(database_->addWorkRecord(a,QStringLiteral("开发约定"),sample));
        MainWindow window; window.resize(1180,760); window.show();
        button(window,QStringLiteral("项目"))->click();
        auto *page=window.findChild<ProjectsPage *>();
        auto *tabs=page->findChild<QTabBar *>("projectStatusTabs");
        auto *list=page->findChild<QListWidget *>("projectList");
        auto *title=page->findChild<QLabel *>("objectTitle");
        auto *tree=page->findChild<QTreeWidget *>("workRecordList");
        QVERIFY(tabs && list && title && tree);
        auto visibleIds=[&] { QList<int> ids; for (int i=0;i<list->count();++i) ids.append(list->item(i)->data(Qt::UserRole).toInt()); return ids; };
        auto storedIds=[&] { QList<int> ids; for (const auto &p:database_->projects()) ids.append(p.id); return ids; };
        auto setStatus=[&](int row,const QString &status) {
            interactMenu([&](QMenu &menu) { menuAction(menu,status)->trigger(); },
                [&]{ list->customContextMenuRequested(list->visualItemRect(list->item(row)).center()); });
        };
        QCOMPARE(tabs->count(),2); QCOMPARE(tabs->currentIndex(),0);
        QCOMPARE(tabs->tabText(0),QStringLiteral("进行中"));
        QCOMPARE(tabs->tabText(1),QStringLiteral("已完成"));
        QVERIFY(!tabs->tabIcon(0).isNull() && !tabs->tabIcon(1).isNull());
        QCOMPARE(visibleIds(),(QList<int>{a,c}));
        for (int i=0;i<list->count();++i) QVERIFY(list->item(i)->icon().isNull());
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),a);
        QCOMPARE(tree->topLevelItemCount(),1);
        capture(window,"projects-active");
        list->setCurrentRow(1);
        QTest::keyClick(list,Qt::Key_Up,Qt::ControlModifier);
        QCOMPARE(visibleIds(),(QList<int>{c,a}));
        QCOMPARE(storedIds(),(QList<int>{c,b,a,d}));
        tabs->setFocus(); QTest::keyClick(tabs,Qt::Key_Right);
        QCOMPARE(tabs->currentIndex(),1); QCOMPARE(visibleIds(),(QList<int>{b,d}));
        list->setCurrentRow(1);
        // Exercise the same drop path used by native mouse dragging.
        auto *ordered=static_cast<SiblingOrderList *>(list);
        QVERIFY(ordered->dropSelectionAt(list->visualItemRect(list->item(0)).topLeft()+QPoint(12,2)));
        QCOMPARE(visibleIds(),(QList<int>{d,b}));
        QCOMPARE(storedIds(),(QList<int>{c,d,a,b}));
        capture(window,"projects-completed");
        tabs->setCurrentIndex(0);
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),c);
        window.resize(980,640); capture(window,"projects-compact");
        QVERIFY(tabs->rect().contains(tabs->tabRect(0)) && tabs->rect().contains(tabs->tabRect(1)));
        tabs->setCurrentIndex(1);
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),d);
        tabs->setCurrentIndex(0);
        // Changing an unselected project preserves the selected one and details.
        setStatus(1,QStringLiteral("已完成"));
        QCOMPARE(visibleIds(),(QList<int>{c}));
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),c);
        QCOMPARE(title->text(),list->currentItem()->text());
        setStatus(0,QStringLiteral("已完成"));
        QCOMPARE(list->count(),0); QVERIFY(!list->currentItem());
        QCOMPARE(tree->topLevelItemCount(),0); QVERIFY(title->text().isEmpty());
        QVERIFY(!button(window,QStringLiteral("新建文件夹"))->isEnabled());
        auto *hint=list->findChild<QLabel *>("emptyViewHint");
        QVERIFY(hint && hint->isVisible() && hint->text().contains(QStringLiteral("暂无进行中")));
        capture(window,"projects-empty-active");
        tabs->setCurrentIndex(1);
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),c);
        setStatus(0,QStringLiteral("进行中"));
        tabs->setCurrentIndex(0);
        QCOMPARE(visibleIds(),(QList<int>{c}));
        tabs->setCurrentIndex(1);
        interact(QStringLiteral("新建项目"),[&](QDialog &dialog) {
            dialog.findChild<QLineEdit *>("projectName")->setText(QStringLiteral("新项目默认进行中"));
            button(dialog,QStringLiteral("新建"))->click();
        },[&]{button(window,QStringLiteral("新建项目"))->click();});
        QCOMPARE(tabs->currentIndex(),0); QCOMPARE(list->count(),2);
        QCOMPARE(list->currentItem()->text(),QStringLiteral("新项目默认进行中"));
        const int created=list->currentItem()->data(Qt::UserRole).toInt();
        // Failed status and ordering writes must not move rows or change selection.
        const QString connection="project-status-tab-failure";
        {
            auto sql=QSqlDatabase::addDatabase("QSQLITE",connection); sql.setDatabaseName(database_->databasePath()); QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY(query.exec("CREATE TRIGGER fail_status BEFORE UPDATE OF completed ON projects BEGIN SELECT RAISE(ABORT,'status blocked'); END"));
            interactMenu([&](QMenu &menu) {
                interact(QStringLiteral("数据操作失败"),[&](QDialog &dialog) {
                    auto *message=qobject_cast<QMessageBox *>(&dialog); require(message && message->text().contains("status blocked"),"Status failure hidden");
                    message->button(QMessageBox::Ok)->click();
                },[&]{menuAction(menu,QStringLiteral("已完成"))->trigger();});
            },[&]{list->customContextMenuRequested(list->visualItemRect(list->currentItem()).center());});
            QCOMPARE(visibleIds(),(QList<int>{c,created}));
            QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),created);
            QVERIFY(query.exec("DROP TRIGGER fail_status"));
            QVERIFY(query.exec("CREATE TRIGGER fail_order BEFORE INSERT ON app_settings WHEN NEW.key='order.projects' BEGIN SELECT RAISE(ABORT,'order blocked'); END"));
            const auto orderBefore=storedIds();
            interact(QStringLiteral("数据操作失败"),[&](QDialog &dialog) {
                auto *message=qobject_cast<QMessageBox *>(&dialog); require(message && message->text().contains("order blocked"),"Order failure hidden");
                message->button(QMessageBox::Ok)->click();
            },[&]{QTest::keyClick(list,Qt::Key_Up,Qt::ControlModifier);});
            QCOMPARE(visibleIds(),(QList<int>{c,created})); QCOMPARE(storedIds(),orderBefore);
            QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),created);
            QVERIFY(query.exec("DROP TRIGGER fail_order"));
        }
        QSqlDatabase::removeDatabase(connection);
        tabs->setCurrentIndex(1);
        while (list->count()) setStatus(0,QStringLiteral("进行中"));
        QVERIFY(hint->isVisible()); QCOMPARE(hint->text(),QStringLiteral("暂无已完成项目"));
        capture(window,"projects-empty-completed");
        AppDatabase reopened; QVERIFY(reopened.open()); ProjectsPage restored(&reopened);
        QCOMPARE(restored.findChild<QTabBar *>("projectStatusTabs")->currentIndex(),0);
        QCOMPARE(restored.findChild<QListWidget *>("projectList")->count(),5);
        QCOMPARE(storedIds(),(QList<int>{c,d,a,b,created}));
    }

    void projectDirectoryDoubleClick()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString firstPath = folder.filePath(QStringLiteral("项目 中文 #100%"));
        const QString secondPath = folder.filePath(QStringLiteral("另一项目"));
        QVERIFY(QDir().mkpath(firstPath));
        QVERIFY(QDir().mkpath(secondPath));
        int first = 0, second = 0;
        QVERIFY(database_->addProject(QStringLiteral("项目一"), firstPath, &first));
        QVERIFY(database_->addProject(QStringLiteral("项目二"), secondPath, &second));
        QVERIFY(database_->setSetting("projects.last_selected", QString::number(first)));
        const QString logPath = folder.filePath("opened.txt");
        qputenv("ORCHESTRATE_TEST_DIRECTORY_LOG", logPath.toUtf8());
        const auto resetHandler = qScopeGuard([] { qunsetenv("ORCHESTRATE_TEST_DIRECTORY_LOG"); });
        const auto openedPaths = [logPath] {
            QFile file(logPath);
            if (!file.open(QIODevice::ReadOnly)) return QStringList();
            return QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
        };
        MainWindow window;
        window.show();
        button(window, QStringLiteral("项目"))->click();
        auto *list = window.findChild<QListWidget *>(QStringLiteral("projectList"));
        const auto findItem = [list](int id) -> QListWidgetItem * {
            for (int row = 0; row < list->count(); ++row)
                if (list->item(row)->data(Qt::UserRole).toInt() == id) return list->item(row);
            return nullptr;
        };
        for (const auto id : {second, first}) {
            auto *item = findItem(id);
            QVERIFY(item);
            const QPoint position = list->visualItemRect(item).center();
            const int count = openedPaths().size();
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
            QCOMPARE(openedPaths().size(), count);
            QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(), id);
            QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
            QTRY_COMPARE(openedPaths().size(), count + 1);
            QCOMPARE(openedPaths().last(), id == first ? firstPath : secondPath);
            QTRY_COMPARE(FileAccess::queue()->running, 0);
        }
        // Changing the directory refreshes the target used by the existing list.
        // Right-clicking another row must edit that project, not the selected one.
        list->setCurrentItem(findItem(second));
        interact(QStringLiteral("项目设置"), [&](QDialog &dialog) {
            require(dialog.findChild<QLineEdit *>(QStringLiteral("projectDirectory"))->text() == firstPath,
                    QStringLiteral("Context settings edited the wrong project"));
            dialog.findChild<QLineEdit *>(QStringLiteral("projectDirectory"))->setText(secondPath);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        }, [&] { openProjectSettings(window, findItem(first)); });
        auto *item = findItem(first);
        QVERIFY(item);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualItemRect(item).center());
        QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualItemRect(item).center());
        QTRY_COMPARE(openedPaths().size(), 3);
        QCOMPARE(openedPaths().last(), secondPath);
    }
    void longSingleLinePreservesContentAndUndo()
    {
        HeadingTextEdit editor;
        editor.resize(700, 500); editor.show();
        auto *source = editor.findChild<QPlainTextEdit *>("headingSource");
        const QString text = QStringLiteral("# Header\n") + QString(1024 * 1024, 'x') + QString::fromUtf8("中文😀");
        QElapsedTimer timer; timer.start();
        editor.setPlainText(text);
        QCoreApplication::processEvents(); qInfo() << "long-load-ms" << timer.elapsed();
        QVERIFY2(timer.elapsed() < 2000, "Loading a long line blocked the UI");
        QCOMPARE(editor.toPlainText(), text);
        timer.restart(); editor.setPreviewMode(true);
        QCoreApplication::processEvents(); qInfo() << "long-preview-ms" << timer.elapsed();
        QVERIFY2(timer.elapsed() < 2000, "Long-line preview blocked the UI");
        auto *preview = editor.findChild<QTextEdit *>("headingPreview");
        QVERIFY(preview->toPlainText().endsWith(text.mid(9)));
        editor.setPreviewMode(false); timer.restart(); editor.clear();
        QVERIFY2(timer.elapsed() < 2000, "Clearing a long document reflowed old text");
        QApplication::clipboard()->setText(text);
        timer.restart(); source->paste();
        QCoreApplication::processEvents(); qInfo() << "long-paste-ms" << timer.elapsed();
        QVERIFY2(timer.elapsed() < 2000, "Pasting a long line blocked the UI");
        QCOMPARE(editor.toPlainText(), text);
        timer.restart(); source->undo(); QCoreApplication::processEvents(); qInfo() << "long-undo-ms" << timer.elapsed(); QVERIFY(timer.elapsed()<2000); QVERIFY(editor.toPlainText().isEmpty());
        timer.restart(); source->redo(); QCoreApplication::processEvents(); qInfo() << "long-redo-ms" << timer.elapsed(); QVERIFY(timer.elapsed()<2000); QCOMPARE(editor.toPlainText(), text);
        timer.restart(); editor.setTextPointSize(12); QCoreApplication::processEvents(); qInfo() << "long-zoom-ms" << timer.elapsed(); QVERIFY(timer.elapsed()<2000);
        QCOMPARE(editor.toPlainText(), text);
        editor.setPreviewMode(true);
        timer.restart(); editor.setPlainText("short replacement"); QCoreApplication::processEvents();
        QVERIFY2(timer.elapsed()<2000,"Replacing a long preview reflowed old text");
        editor.setPreviewMode(false);
        editor.setPlainText(QString(20000, 'a') + '\n' + QString(20000, 'b'));
        auto cursor = source->textCursor(); cursor.setPosition(0); cursor.setPosition(20001, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        QCOMPARE(source->lineWrapMode(), QPlainTextEdit::NoWrap);
        editor.setPlainText("Ordinary text continues wrapping at word boundaries.");
        QCOMPARE(source->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        editor.clear();
        const QString ordinaryLines = QString("ordinary paragraph\n").repeated(1000);
        QApplication::clipboard()->setText(ordinaryLines);
        source->paste();
        QCOMPARE(editor.toPlainText(), ordinaryLines);
        QCOMPARE(source->lineWrapMode(), QPlainTextEdit::WidgetWidth);
    }
    void projectDirectoryMissingOrNotFolder()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile file(folder.filePath(QStringLiteral("普通文件.txt")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        int empty = 0, missing = 0, notFolder = 0;
        QVERIFY(database_->addProject(QStringLiteral("未设置目录"), QString(), &empty));
        QVERIFY(database_->addProject(QStringLiteral("目录已移走"), folder.filePath("missing"), &missing));
        QVERIFY(database_->addProject(QStringLiteral("路径是文件"), file.fileName(), &notFolder));
        DirectoryUrlRecorder opened;
        QDesktopServices::setUrlHandler("file", &opened, "record");
        const auto resetHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        MainWindow window;
        window.show();
        button(window, QStringLiteral("项目"))->click();
        auto *list = window.findChild<QListWidget *>(QStringLiteral("projectList"));
        for (int row = 0; row < list->count(); ++row) {
            auto *item = list->item(row);
            const QPoint position = list->visualItemRect(item).center();
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
            const auto open = [&] { QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position); };
            if (item->data(Qt::UserRole).toInt() == empty) {
                open();
                QVERIFY(!QApplication::activeModalWidget());
            } else {
                interact(QStringLiteral("无法打开项目目录"), [](QDialog &dialog) {
                    auto *message = qobject_cast<QMessageBox *>(&dialog);
                    require(message && message->text().contains(QStringLiteral("项目设置")), "Missing folder guidance");
                    message->accept();
                }, open);
            }
        }
        QVERIFY(opened.urls.isEmpty());
        QCOMPARE(database_->projects().size(), 3);
        QVERIFY(QFileInfo::exists(file.fileName()));
    }

    void projectDeletionRequiresExactConfirmation()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile source(folder.filePath(QStringLiteral("keep.txt")));
        QVERIFY(source.open(QIODevice::WriteOnly));
        source.write("real project files stay untouched");
        source.close();
        const QString name = QStringLiteral("测试项目 <b>甲</b>（研发）");
        const QString required = QStringLiteral("我确认删除（%1）").arg(name);
        int id = 0, other = 0;
        QVERIFY(database_->addProject(name, folder.path(), &id));
        QVERIFY(database_->addWorkRecord(id, QStringLiteral("随项目删除的记录")));
        QVERIFY(database_->addProject(QStringLiteral("保留项目"), QString(), &other));
        QVERIFY(database_->setSetting("projects.last_selected", QString::number(id)));
        MainWindow window;
        window.show();
        button(window, QStringLiteral("项目"))->click();
        auto *page = window.findChild<ProjectsPage *>();
        QVERIFY(!page->findChild<QPushButton *>(QStringLiteral("deleteProjectButton")));
        capture(window, QStringLiteral("projects-delete-hidden"));
        interact(QStringLiteral("项目设置"), [&](QDialog &settings) {
            auto *remove = settings.findChild<QPushButton *>(QStringLiteral("deleteProjectButton"));
            require(remove && remove->isVisible() && !remove->autoDefault() && !remove->isDefault(),
                    "Delete entry must be in settings and must not be the default action");
            capture(settings, QStringLiteral("project-settings-delete"));
            auto *nameInput = settings.findChild<QLineEdit *>(QStringLiteral("projectName"));
            nameInput->setText(QStringLiteral("尚未保存的新名称"));
            interact(QStringLiteral("确认删除项目"), [&](QDialog &dialog) {
                require(dialog.parentWidget() == &settings, "Confirmation must belong to project settings");
                auto *input = dialog.findChild<QLineEdit *>(QStringLiteral("deleteProjectConfirmation"));
                auto *buttons = dialog.findChild<QDialogButtonBox *>();
                auto *confirm = buttons->button(QDialogButtonBox::Ok);
                require(input && input->text().isEmpty() && !confirm->isEnabled(), "Initial confirmation must be empty");
                for (const auto &wrong : {QStringLiteral("我确认删除"), QStringLiteral("我确认删除（保留项目）"),
                                          required + QStringLiteral(" "), QStringLiteral("我确认删除(%1)").arg(name)}) {
                    input->setText(wrong);
                    require(!confirm->isEnabled(), "Incorrect confirmation was accepted");
                    QMetaObject::invokeMethod(buttons, "accepted", Qt::DirectConnection);
                    require(dialog.isVisible() && database_->projects().size() == 2, "Guard was bypassed");
                }
                input->setText(required);
                require(confirm->isEnabled(), "Exact project name should enable confirmation");
                capture(dialog, QStringLiteral("project-delete-confirmation"));
                buttons->button(QDialogButtonBox::Cancel)->click();
            }, [&] { QTest::mouseClick(remove, Qt::LeftButton); });
            require(settings.isVisible() && nameInput->text() == QStringLiteral("尚未保存的新名称"),
                    "Cancelling deletion must preserve unfinished settings");
            settings.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
        }, [&] { openProjectSettings(window); });
        QCOMPARE(database_->projects().size(), 2);
        QCOMPARE(database_->workRecords(id).size(), 1);
        interact(QStringLiteral("项目设置"), [&](QDialog &settings) {
            require(settings.findChild<QLineEdit *>(QStringLiteral("projectName"))->text() == name,
                    "Cancelling settings must not rename the project");
            auto *remove = settings.findChild<QPushButton *>(QStringLiteral("deleteProjectButton"));
            interact(QStringLiteral("确认删除项目"), [&](QDialog &dialog) {
                auto *input = dialog.findChild<QLineEdit *>(QStringLiteral("deleteProjectConfirmation"));
                require(input->text().isEmpty(), "Reopened dialog retained confirmation");
                input->setText(required);
                dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            }, [&] { QTest::mouseClick(remove, Qt::LeftButton); });
            require(!settings.isVisible(), "Deleting the project must also close its settings");
        }, [&] { openProjectSettings(window); });
        QCOMPARE(database_->projects().size(), 1);
        QCOMPARE(database_->projects().first().id, other);
        QVERIFY(database_->workRecords(id).isEmpty());
        QVERIFY(QFileInfo::exists(source.fileName()));
    }


    void databaseInitializationFailureDisablesEditing()
    {
        database_.reset();
        QFile corrupt(fixture(QStringLiteral("data/orchestrate.sqlite3")));
        QVERIFY(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate));
        corrupt.write("not a sqlite database");
        corrupt.close();
        std::unique_ptr<MainWindow> window;
        interact(QStringLiteral("数据库初始化失败"), [&](QDialog &dialog) { dialog.accept(); },
                 [&] { window = std::make_unique<MainWindow>(); });
        QVERIFY(window->findChild<QLabel *>(QStringLiteral("databaseUnavailable")));
        QVERIFY(window->findChildren<ProjectsPage *>().isEmpty());
        QVERIFY(window->findChildren<HeadingTextEdit *>().isEmpty());
        AppDatabase unavailable;
        QString error;
        QVERIFY(!unavailable.open(&error));
        QVERIFY(!unavailable.isOpen());
    }

    void projectAndWorkRoundTrip()
    {
        MainWindow window;
        window.show();
        button(window, QStringLiteral("项目"))->click();
        auto *page=window.findChild<ProjectsPage *>();
        QVERIFY(page);
        QVERIFY(!page->findChild<QLineEdit *>(QStringLiteral("projectName")));
        interact(QStringLiteral("新建项目"), [&](QDialog &dialog) {
            require(!dialog.findChild<QPushButton *>(QStringLiteral("deleteProjectButton")), "New projects must not offer deletion");
            require(!button(dialog,QStringLiteral("新建"))->isEnabled(),QStringLiteral("Blank project enabled"));
            dialog.findChild<QLineEdit *>(QStringLiteral("projectName"))->setText(QStringLiteral("# 项目名称仍是普通字段"));
            button(dialog,QStringLiteral("新建"))->click();
        }, [&]{ button(*page,QStringLiteral("新建项目"))->click(); });
        auto projects=database_->projects();
        QCOMPARE(projects.size(),1);
        QVERIFY(projects.first().directory.isEmpty());
        const int id=projects.first().id;
        interact(QStringLiteral("新建项目"), [&](QDialog &dialog) {
            dialog.findChild<QLineEdit *>(QStringLiteral("projectName"))->setText(QStringLiteral("取消的新项目"));
            button(dialog,QStringLiteral("取消"))->click();
        }, [&]{button(*page,QStringLiteral("新建项目"))->click();});
        QCOMPARE(database_->projects().size(),1);
        interact(QStringLiteral("项目设置"), [&](QDialog &dialog) {
            dialog.findChild<QLineEdit *>(QStringLiteral("projectDirectory"))->setText(QStringLiteral("D:/optional/nonexistent"));
            saveDialog(dialog);
        }, [&]{openProjectSettings(window);});
        QCOMPARE(database_->projects().first().directory,QStringLiteral("D:/optional/nonexistent"));
        const QString raw=QStringLiteral("  缩进原文\n")+sample+QStringLiteral("\n");
        QVERIFY(page->findChild<QPushButton *>(QStringLiteral("gitHistoryButton")));
        QVERIFY(!page->findChild<HeadingTextEdit *>(QStringLiteral("projectOutline")));
        interact(QStringLiteral("添加记录"), [&](QDialog &dialog) {
            require(!dialogEditor(dialog)->isPreviewMode(),QStringLiteral("New record must start in edit"));
            auto *title = dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"));
            auto *summary = dialogEditor(dialog);
            require(title && title->accessibleName() == QStringLiteral("标题"), QStringLiteral("Record title needs an accessible name"));
            require(summary && title->mapTo(&dialog, QPoint()).y() < summary->mapTo(&dialog, QPoint()).y(),
                    QStringLiteral("Record title must be above the page"));
            dialogEditor(dialog)->setPlainText(sample);
            saveDialog(dialog); require(!static_cast<CollaborationRecordDialog &>(dialog).hasSaved(),QStringLiteral("Missing title allowed"));
            title->setText(QStringLiteral("第一阶段总结"));
            capture(dialog,QStringLiteral("work-record-editor"));
            saveDialog(dialog);
        }, [&]{button(*page,QStringLiteral("添加记录"))->click();});
        auto records=database_->workRecords(id);
        QCOMPARE(records.size(),1);
        QCOMPARE(records.first().title,QStringLiteral("第一阶段总结"));
        QCOMPARE(records.first().pages.first().content,sample);
        auto *list=page->findChild<QTreeWidget *>(QStringLiteral("workRecordList"));
        QCOMPARE(list->topLevelItem(0)->text(0),QStringLiteral("第一阶段总结"));
        list->setCurrentItem(list->topLevelItem(0));
        interact(QStringLiteral("编辑记录"), [&](QDialog &dialog) {
            require(dialogEditor(dialog)->toPlainText()==sample,QStringLiteral("Body changed"));
            auto *title=dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"));
            require(!title->isReadOnly(),QStringLiteral("Title must be directly editable"));
            saveDialog(dialog); require(!static_cast<CollaborationRecordDialog &>(dialog).hasSaved(),QStringLiteral("Unchanged record was rewritten"));
            capture(dialog,QStringLiteral("work-record-preview"));
            enterEdit(dialogEditor(dialog));
            require(!title->isReadOnly(),QStringLiteral("Summary did not unlock"));
            dialogEditor(dialog)->setPlainText(QStringLiteral("## 不保存"));
            interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) { button(prompt, QStringLiteral("放弃修改"))->click(); }, [&] { dialog.reject(); });
        }, [&]{
            QCoreApplication::processEvents();
            const QPoint point=list->visualItemRect(list->topLevelItem(0)).center();
            QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
            QTest::mouseDClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        });
        QCOMPARE(database_->workRecords(id).first().pages.first().content,sample);
        interact(QStringLiteral("编辑记录"), [&](QDialog &dialog) {
            enterEdit(dialogEditor(dialog));
            dialogEditor(dialog)->setPlainText(raw);
            dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"))->setText(QStringLiteral("已更新简介"));
            saveDialog(dialog);
        }, [&]{list->itemDoubleClicked(list->topLevelItem(0),0);});
        QCOMPARE(database_->workRecords(id).first().pages.first().content,raw);
        QCOMPARE(list->topLevelItem(0)->text(0),QStringLiteral("已更新简介"));
        auto *search=page->findChild<QLineEdit *>(QStringLiteral("recordSearch"));
        search->setText(QStringLiteral("不存在"));
        QVERIFY(list->topLevelItem(0)->isHidden());
        search->clear();
        QVERIFY(!list->topLevelItem(0)->isHidden());
        QVERIFY(!page->findChild<QPushButton *>(QStringLiteral("detachRecords")));
        interact(QStringLiteral("添加记录"), [&](QDialog &dialog) {
            dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"))->setText(QStringLiteral("第二条记录"));
            dialogEditor(dialog)->setPlainText(sample);
            saveDialog(dialog);
        }, [&]{ button(*page,QStringLiteral("添加记录"))->click(); });
        QCOMPARE(list->topLevelItemCount(),2);
        QVERIFY(list->window()==&window);
        QCOMPARE(list->topLevelItemCount(),2);
        capture(window,QStringLiteral("project-headings"));
        window.resize(980,640);
        capture(window,QStringLiteral("project-compact"));
        auto *projectList=page->findChild<QListWidget *>(QStringLiteral("projectList"));
        QVERIFY(projectList->visualItemRect(projectList->item(0)).height()>=44);
        AppDatabase reopened;
        QString error;
        QVERIFY2(reopened.open(&error),qPrintable(error));
        QCOMPARE(reopened.projects().first().targetType,QStringLiteral("local"));
        QCOMPARE(reopened.workRecords(id).size(),2);
        MainWindow restored;
        auto *restoredPage=restored.findChild<ProjectsPage *>();
        QVERIFY(!restoredPage->findChild<HeadingTextEdit *>(QStringLiteral("projectOutline")));
    }

    void legacyWorkTitles()
    {
        int id=0;
        QString error;
        QVERIFY(database_->addProject(QStringLiteral("旧项目"),QStringLiteral(""),&id,&error));
        const QString raw=QStringLiteral("\n  旧记录简介\n## 正文保持\n内容\n");
        QVERIFY(database_->addWorkRecord(id,raw,&error));
        MainWindow window;
        auto *list=window.findChild<QTreeWidget *>(QStringLiteral("workRecordList"));
        QVERIFY(list && list->topLevelItemCount()==1);
        QCOMPARE(list->topLevelItem(0)->text(0),QStringLiteral("旧记录简介"));
        QCOMPARE(database_->workRecords(id).first().pages.first().content,raw);
        QVERIFY(database_->workRecords(id).first().title.isEmpty());
    }

    void workTitleMigrationAndProjectSwitching()
    {
        int first=0, second=0;
        QString error;
        QVERIFY(database_->addProject(QStringLiteral("旧项目"),QStringLiteral(""),&first,&error));
        QVERIFY(database_->addWorkRecord(first,QStringLiteral("旧正文\n完整保留"),&error));
        const auto before=database_->workRecords(first).first();
        // Reconstruct the prior schema only inside this test's isolated database.
        const QString connection=QStringLiteral("project-migration-fixture");
        {
            auto sql=QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),connection);
            sql.setDatabaseName(database_->databasePath());
            QVERIFY(sql.open());
            QSqlQuery query(sql);
            QVERIFY2(query.exec(QStringLiteral("ALTER TABLE project_work_records DROP COLUMN title")),qPrintable(query.lastError().text()));
            QVERIFY(query.exec(QStringLiteral("ALTER TABLE automation_tools DROP COLUMN customized")));
            QVERIFY(query.exec(QStringLiteral("ALTER TABLE automation_tools DROP COLUMN environment")));
            QVERIFY(query.exec(QStringLiteral("ALTER TABLE tool_commands DROP COLUMN enabled")));
            QVERIFY(query.exec(QStringLiteral("ALTER TABLE tool_commands DROP COLUMN position")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version = 0")));
        }
        QSqlDatabase::removeDatabase(connection);
        AppDatabase migrated;
        QVERIFY2(migrated.open(&error),qPrintable(error));
        const auto after=migrated.workRecords(first).first();
        QCOMPARE(after.id,before.id);
        QCOMPARE(after.pages,before.pages);
        QCOMPARE(after.createdAt,before.createdAt);
        QCOMPARE(after.updatedAt,before.updatedAt);
        QVERIFY(after.title.isEmpty());
        QVERIFY(migrated.updateWorkRecord(after.id,QStringLiteral("新标题"),after.pages.first().content,&error));
        QVERIFY(migrated.updateWorkRecord(after.id,QStringLiteral("兼容旧正文接口"),&error));
        QCOMPARE(migrated.workRecords(first).first().title,QStringLiteral("新标题"));
        QVERIFY(migrated.addProject(QStringLiteral("第二项目"),QStringLiteral(""),&second,&error));
        QVERIFY(migrated.setSetting(QStringLiteral("projects.last_selected"),QString::number(first),&error));
        QVERIFY(migrated.setSetting(QStringLiteral("project.%1.outline_expanded").arg(first),QStringLiteral("false"),&error));
        MainWindow window;
        window.show();
        button(window,QStringLiteral("项目"))->click();
        auto *list=window.findChild<QListWidget *>(QStringLiteral("projectList"));
        QVERIFY(!window.findChild<HeadingTextEdit *>(QStringLiteral("projectOutline")));
        for(int i=0;i<list->count();++i) {
            if(list->item(i)->data(Qt::UserRole).toInt()!=second) continue;
            const QRect rect=list->visualItemRect(list->item(i));
            QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,QPoint(rect.right()-10,rect.center().y()));
        }
        QCOMPARE(list->currentItem()->data(Qt::UserRole).toInt(),second);
        QVERIFY(window.findChild<QPushButton *>(QStringLiteral("gitHistoryButton")));
    }
    void emptyDialogCannotSave()
    {
        bool accepted = true;
        interact(QStringLiteral("测试空白正文"), [&](QDialog &dialog) {
            auto *editor = dialogEditor(dialog);
            require(!button(dialog, QStringLiteral("保存"))->isEnabled(), QStringLiteral("Empty save enabled"));
            editor->setPlainText(QStringLiteral(" \n\t"));
            require(!button(dialog, QStringLiteral("保存"))->isEnabled(), QStringLiteral("Blank save enabled"));
            button(dialog, QStringLiteral("取消"))->click();
        }, [&] { HeadingTextEdit::getText(nullptr, QStringLiteral("测试空白正文"), {}, &accepted); });
        QVERIFY(!accepted);
    }

    void projectRecordImagesColorsAndOrphanPrune()
    {
        int projectId = 0;
        QString error;
        QVERIFY(database_->addProject(QStringLiteral("图文彩色记录项目"), QString(), &projectId, &error));
        const QString imageDir = fixture(QStringLiteral("data/record-images"));
        QDir(imageDir).removeRecursively();

        auto makeSampleImage = [](const QColor &bg, const QColor &fg, const QString &text) {
            QImage img(260, 160, QImage::Format_ARGB32);
            img.fill(bg);
            QPainter p(&img);
            p.setPen(Qt::NoPen);
            p.setBrush(fg);
            p.drawRoundedRect(12, 12, 236, 136, 10, 10);
            p.setPen(Qt::white);
            p.setFont(QFont(QStringLiteral("Microsoft YaHei"), 12, QFont::Bold));
            p.drawText(img.rect(), Qt::AlignCenter, text);
            return img;
        };
        const QImage summaryImg = makeSampleImage(QColor(QStringLiteral("#1f4e5f")), QColor(QStringLiteral("#4682b4")), QStringLiteral("摘要插图"));
        const QImage bodyImg = makeSampleImage(QColor(QStringLiteral("#5c2a45")), QColor(QStringLiteral("#c05c7e")), QStringLiteral("正文插图"));

        int savedRecordId = 0;
        QString summaryImgId;
        QString bodyImgId;
        {
            MainWindow window;
            window.resize(1180, 760);
            window.show();
            QCoreApplication::processEvents();
            auto *page = window.findChild<ProjectsPage *>();
            QVERIFY(page);

            // 1. Draft with pasted image that gets discarded must leave zero files in data/record-images/.
            interact(QStringLiteral("添加记录"), [&](QDialog &dialog) {
                auto *title = dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"));
                auto *summary = dialogEditor(dialog);
                auto *summaryLive = summary ? summary->findChild<MarkdownEdit *>() : nullptr;
                require(title && summary && summaryLive, QStringLiteral("Missing record editors"));
                title->setText(QStringLiteral("将被放弃的图文草稿"));
                summaryLive->setFocus();
                QApplication::clipboard()->setImage(summaryImg);
                QTest::keyClick(summaryLive, Qt::Key_V, Qt::ControlModifier);
                QCoreApplication::processEvents();
                require(!RecordImageStore::extractIds(summary->toPlainText()).isEmpty(), QStringLiteral("Summary paste did not insert image"));
                require(QDir(imageDir).entryList(QDir::Files).isEmpty(), QStringLiteral("Uncommitted image should not write to disk before save"));
                interact(QStringLiteral("未保存的修改"), [&](QDialog &prompt) {
                    button(prompt, QStringLiteral("放弃修改"))->click();
                }, [&] { dialog.reject(); });
            }, [&] { button(*page, QStringLiteral("添加记录"))->click(); });
            QVERIFY(QDir(imageDir).entryList(QDir::Files).isEmpty());

            // 2. Create and save record with colored title, image in summary, image + colored heading in body.
            interact(QStringLiteral("添加记录"), [&](QDialog &dialog) {
                auto *title = dialog.findChild<StyledTitleEdit *>(QStringLiteral("workRecordTitle"));
                auto *summary = dialogEditor(dialog);
                require(title && summary && !dialog.findChild<QPushButton *>("insertRecordImageButton"),
                        QStringLiteral("Unexpected record header"));

                title->setText(QStringLiteral("发布计划：{color:red}紧急{/color}与{color:rainbow}彩虹重点{/color}"));

                // Paste the first image on page one.
                QCoreApplication::processEvents();
                auto *summaryLive = summary->findChild<MarkdownEdit *>();
                summaryLive->setFocus();
                QApplication::clipboard()->setImage(summaryImg);
                QTest::keyClick(summaryLive, Qt::Key_V, Qt::ControlModifier);
                QCoreApplication::processEvents();
                const auto sIds = RecordImageStore::extractIds(summary->toPlainText());
                require(sIds.size() == 1, QStringLiteral("Expected 1 image in summary"));
                summaryImgId = *sIds.begin();
                summary->setPlainText(QStringLiteral("![摘要图](record-image:%1){width=220 align=left}\n摘要正文位于插图下方，同时支持{color:yellow}黄色标注{/color}和重点说明。").arg(summaryImgId));

                // Create another page and paste a separate image there.
                QTimer::singleShot(0, [] {
                    auto *prompt = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                    if (!prompt) return;
                    prompt->findChild<QLineEdit *>("recordPageNameInput")->setText(QStringLiteral("正文"));
                    prompt->accept();
                });
                dialog.findChild<QToolButton *>("recordNextPage")->click();
                auto *body = dialogEditor(dialog);
                require(body != summary, QStringLiteral("Missing second page"));
                QCoreApplication::processEvents();
                auto *bodyLive = body->findChild<MarkdownEdit *>();
                bodyLive->setFocus();
                QApplication::clipboard()->setImage(bodyImg);
                QTest::keyClick(bodyLive, Qt::Key_V, Qt::ControlModifier);
                QCoreApplication::processEvents();
                const auto bIds = RecordImageStore::extractIds(body->toPlainText());
                require(bIds.size() == 1, QStringLiteral("Expected 1 image in body"));
                bodyImgId = *bIds.begin();
                body->setPlainText(QStringLiteral(
                    "## {color:rainbow}图文并茂协作记录{/color}\n\n"
                    "![正文图](record-image:%1){width=260}\n"
                    "正文里包含{color:red}红色警示{/color}、{color:yellow}黄色提示{/color}和居中独立插图，排版清爽稳定、图文互不遮挡。")
                    .arg(bodyImgId));
                bodyLive->setSourceCursor(body->toPlainText().size());
                QCoreApplication::processEvents();

                saveDialog(dialog);
                require(static_cast<CollaborationRecordDialog &>(dialog).hasSaved(), QStringLiteral("Record save failed"));
                capture(dialog, QStringLiteral("project-record-images-and-colors"));

                // Regression: pasting a new image, deleting it, saving, undoing deletion, and saving again must persist the file.
                const QImage undoImg = makeSampleImage(QColor(QStringLiteral("#2d6a4f")), QColor(QStringLiteral("#52b788")), QStringLiteral("撤销恢复图"));
                bodyLive->setFocus();
                bodyLive->setSourceCursor(body->toPlainText().size());
                QApplication::clipboard()->setImage(undoImg);
                QTest::keyClick(bodyLive, Qt::Key_V, Qt::ControlModifier);
                QCoreApplication::processEvents();
                const auto afterPasteIds = RecordImageStore::extractIds(body->toPlainText());
                QString undoImgId;
                for (const QString &id : afterPasteIds) if (id != bodyImgId) undoImgId = id;
                require(!undoImgId.isEmpty(), QStringLiteral("Undo regression image did not stage"));
                QTest::keyClick(bodyLive, Qt::Key_Delete);
                QCoreApplication::processEvents();
                require(!body->toPlainText().contains(undoImgId), QStringLiteral("Undo regression image not deleted"));
                saveDialog(dialog);
                require(!QFileInfo::exists(QDir(imageDir).filePath(undoImgId)), QStringLiteral("Unreferenced image should not land on disk"));
                QTest::keyClick(bodyLive, Qt::Key_Z, Qt::ControlModifier);
                QCoreApplication::processEvents();
                require(body->toPlainText().contains(undoImgId), QStringLiteral("Undo did not restore deleted image"));
                saveDialog(dialog);
                require(QFileInfo::exists(QDir(imageDir).filePath(undoImgId)), QStringLiteral("Restored image failed to persist on second save"));
                // Clean it back out so the subsequent orphan-pruning check tests only summaryImgId & bodyImgId.
                QTest::keyClick(bodyLive, Qt::Key_Y, Qt::ControlModifier);
                QCoreApplication::processEvents();
                saveDialog(dialog);
                QFile::remove(QDir(imageDir).filePath(undoImgId));
            }, [&] { button(*page, QStringLiteral("添加记录"))->click(); });

            // Both images must now be persisted under data/record-images/.
            QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(summaryImgId)));
            QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(bodyImgId)));

            const auto records = database_->workRecords(projectId);
            QCOMPARE(records.size(), 1);
            savedRecordId = records.first().id;
            QCOMPARE(records.first().title, QStringLiteral("发布计划：{color:red}紧急{/color}与{color:rainbow}彩虹重点{/color}"));

            // Verify ProjectsPage list displays stripped plain text in DisplayRole, raw markup in MarkupRole, and search matches plain text!
            auto *list = page->findChild<QTreeWidget *>(QStringLiteral("workRecordList"));
            QVERIFY(list && list->topLevelItemCount() == 1);
            auto *item = list->topLevelItem(0);
            QCOMPARE(item->text(0), QStringLiteral("发布计划：紧急与彩虹重点"));
            QCOMPARE(item->data(0, StyledTitleDelegate::MarkupRole).toString(),
                     QStringLiteral("发布计划：{color:red}紧急{/color}与{color:rainbow}彩虹重点{/color}"));
            capture(window, QStringLiteral("projects-colored-title-list"));

            auto *search = page->findChild<QLineEdit *>(QStringLiteral("recordSearch"));
            QVERIFY(search);
            search->setText(QStringLiteral("紧急与彩虹"));
            QCoreApplication::processEvents();
            QVERIFY(!item->isHidden());
            search->setText(QStringLiteral("{color:red}"));
            QCoreApplication::processEvents();
            QVERIFY(item->isHidden());
            search->clear();
        }

        // 3. Delete the record from database and restart MainWindow -> startup orphan pruning removes unused image files.
        QVERIFY(savedRecordId > 0);
        QVERIFY(database_->deleteWorkRecord(savedRecordId, &error));
        QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(summaryImgId)));
        QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(bodyImgId)));
        {
            MainWindow restarted;
            QVERIFY(restarted.ready());
            // Construction must not scan the database or remove files before first show.
            QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(summaryImgId)));
            QVERIFY(QFileInfo::exists(QDir(imageDir).filePath(bodyImgId)));
            restarted.show();
            QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(QDir(imageDir).filePath(summaryImgId)), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(QDir(imageDir).filePath(bodyImgId)), 5000);
        }
        QVERIFY(!QFileInfo::exists(QDir(imageDir).filePath(summaryImgId)));
        QVERIFY(!QFileInfo::exists(QDir(imageDir).filePath(bodyImgId)));
    }

private:
    std::unique_ptr<AppDatabase> database_;
};

int main(int argc, char **argv)
{
    if (FileAccess::isHelper(argc, argv)) {
        QCoreApplication helper(argc, argv);
        auto args = helper.arguments();
        if (args.value(2) == "open-directory") {
            args[2] = "check-directory";
            const int code = FileAccess::runHelper(args, false);
            if (code == 0) {
                QFile log(qEnvironmentVariable("ORCHESTRATE_TEST_DIRECTORY_LOG"));
                if (!log.open(QIODevice::WriteOnly | QIODevice::Append)) return 2;
                log.write(args.value(3).toUtf8() + '\n');
            }
            return code;
        }
        return FileAccess::runHelper(args, false);
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName(QStringLiteral("OrchestrateHeadingTests"));
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    app.setApplicationDisplayName(QStringLiteral(ORCHESTRATE_APP_NAME));
    QStandardPaths::setTestModeEnabled(true);
    if (QFileInfo(QCoreApplication::applicationDirPath()).fileName() != QStringLiteral("heading-text-test")) return 2;
    // This fixture has no automation tools; startup cannot execute/read real tools.
    if (QDir(fixture(QStringLiteral("tools"))).exists()) return 2;
    QDir().mkpath(fixture(QStringLiteral("artifacts")));
#ifdef Q_OS_WIN
    for (const auto &name : {QStringLiteral("msyh.ttc"), QStringLiteral("msyhbd.ttc"), QStringLiteral("segoeui.ttf")})
        TestSupport::loadSystemFont(name);
    app.setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
#endif
    app.setStyle(QStringLiteral("Fusion"));
    app.setWindowIcon(QIcon(QStringLiteral(":/app-icon/32.png")));
    HeadingTextTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_heading_text.moc"
