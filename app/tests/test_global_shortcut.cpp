#include "mainwindow.h"
#include "clipboard/clipboardcontent.h"
#include "clipboard/clipboardmonitor.h"
#include "pages/clipboardpage.h"
#include "pages/homepage.h"
#include <QClipboard>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSystemTrayIcon>
#include <QTabBar>
#include <QTreeWidget>
#include "clipboard/quickclipboard.h"
#include "data/appdatabase.h"
#include "platform/globalshortcut.h"
#include "ui/theme.h"
#include "widgets/shortcutsettings.h"
#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QUuid>
#include <QtTest>
#include <optional>
#include <windows.h>

namespace {
constexpr int ProbeId = 17;
constexpr int ReservationId = 18;

bool reserve(QKeyCombination key, int id)
{
    const UINT modifier = key.keyboardModifiers() == Qt::ControlModifier ? MOD_CONTROL : MOD_ALT;
    return RegisterHotKey(nullptr, id, modifier | MOD_NOREPEAT, UINT(key.key()));
}

bool available(QKeyCombination key)
{
    return reserve(key, ProbeId) && UnregisterHotKey(nullptr, ProbeId);
}

std::optional<Qt::Key> availableLetter(bool includeControl = false)
{
    for (const auto letter : {Qt::Key_J, Qt::Key_K, Qt::Key_U, Qt::Key_G, Qt::Key_B}) {
        if (available(QKeyCombination(Qt::AltModifier, letter))
            && (!includeControl || available(QKeyCombination(Qt::ControlModifier, letter))))
            return letter;
    }
    return std::nullopt;
}

bool preparePortableFixture()
{
    // AppDatabase always uses the executable's data directory. Reuse only our own fixture.
    const auto path = QFileInfo(QCoreApplication::applicationDirPath()).canonicalFilePath();
    if (path.isEmpty()) return false;
    const QDir executableDir(path);
    if (executableDir.dirName() != QStringLiteral("global-shortcut-test")) return false;
    const QDir data(executableDir.filePath(QStringLiteral("data")));
    const QFileInfo dataInfo(data.absolutePath());
    const QFileInfo database(data.filePath(QStringLiteral("orchestrate.sqlite3")));
    const QFileInfo marker(data.filePath(QStringLiteral(".global-shortcut-fixture")));
    for (const auto &entry : {dataInfo, database, marker}) {
        if (entry.isSymbolicLink() || entry.isJunction()) return false;
    }
    if (dataInfo.exists()) return dataInfo.isDir() && marker.isFile();
    if (!executableDir.mkdir(QStringLiteral("data"))) return false;
    QFile ownership(marker.absoluteFilePath());
    if (ownership.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return true;
    executableDir.rmdir(QStringLiteral("data"));
    return false;
}
}

class GlobalShortcutTest : public QObject {
    Q_OBJECT
private slots:
    void parsesSupportedBindingsAndDefaults()
    {
        GlobalShortcut shortcut(false, {});
        for (const auto key : {QKeyCombination(Qt::AltModifier, Qt::Key_A),
                               QKeyCombination(Qt::ControlModifier, Qt::Key_Z),
                               QKeyCombination(Qt::AltModifier, Qt::Key_J)}) {
            QVERIFY(shortcut.apply(false, key));
            GlobalShortcut restored(false, GlobalShortcut::text(key));
            QCOMPARE(restored.binding(), key);
        }
        QVERIFY(!shortcut.isRegistered());
        for (const auto *invalid : {"", "Ctrl+Alt+K", "Ctrl+7", "Alt+F2", "Ctrl+J, Ctrl+K", "X"}) {
            GlobalShortcut invalidShortcut(false, QString::fromLatin1(invalid));
            QCOMPARE(invalidShortcut.binding(), QKeyCombination(Qt::AltModifier, Qt::Key_X));
            QVERIFY(!invalidShortcut.enabled() && !invalidShortcut.isRegistered());
        }
    }

    void replacementKeepsOldRegistrationUntilSaved()
    {
        const auto letter = availableLetter(true);
        if (!letter) QSKIP("Test combinations are already registered in this Windows session.");
        const QKeyCombination oldKey(Qt::AltModifier, *letter);
        const QKeyCombination newKey(Qt::ControlModifier, *letter);
        const auto oldBinding = GlobalShortcut::text(oldKey);

        QVERIFY2(preparePortableFixture(), "Refusing an unowned database outside the dedicated shortcut test fixture.");
        AppDatabase database;
        QString error;
        QVERIFY2(database.open(&error), qPrintable(error));
        QVERIFY(database.setSetting("global_shortcut_binding", oldBinding));
        QVERIFY(database.setSetting("global_shortcut_enabled", "true"));

        GlobalShortcut shortcut(true, oldBinding);
        QVERIFY(shortcut.isRegistered());
        {
            QVERIFY(reserve(newKey, ReservationId));
            const auto release = qScopeGuard([] { UnregisterHotKey(nullptr, ReservationId); });
            bool saved = false;
            QVERIFY(!shortcut.apply(true, newKey, [&](QString *) { saved = true; return true; }));
            QVERIFY(!saved && !available(oldKey));
        }
        QCOMPARE(shortcut.binding(), oldKey);

        bool bothHeldDuringSave = false;
        const auto failSave = [](QString *message) { *message = QStringLiteral("Test write failed"); return false; };
        QVERIFY(!shortcut.apply(true, newKey, [&](QString *message) {
            bothHeldDuringSave = !available(oldKey) && !available(newKey);
            return failSave(message);
        }));
        QVERIFY(bothHeldDuringSave);
        QCOMPARE(shortcut.binding(), oldKey);
        QVERIFY(!available(oldKey) && available(newKey));
        QVERIFY(!shortcut.apply(false, oldKey, failSave));
        QVERIFY(shortcut.enabled() && !available(oldKey));

        // One real settings gesture must move the system registration to the new combination.
        ShortcutSettings settings(shortcut, database, nullptr);
        settings.show();
        QCoreApplication::processEvents();
        auto *segments = settings.findChild<QFrame *>("shortcutModifierSegments");
        auto *letterInput = settings.findChild<QLineEdit *>("globalShortcutLetter");
        QVERIFY(segments && letterInput);
        QCOMPARE(letterInput->height(), segments->height());
        auto *modifiers = settings.findChild<QButtonGroup *>("globalShortcutModifier");
        QVERIFY(modifiers && modifiers->button(int(Qt::ControlModifier)));
        QTest::mouseClick(modifiers->button(int(Qt::ControlModifier)), Qt::LeftButton);
        QCOMPARE(shortcut.binding(), newKey);
        QVERIFY(available(oldKey) && !available(newKey));

        MSG event{};
        event.message = WM_HOTKEY;
        event.wParam = shortcut.id_;
        QSignalSpy spy(&shortcut, &GlobalShortcut::activated);
        qintptr result = 1;
        event.lParam = MAKELPARAM(MOD_ALT, oldKey.key());
        QVERIFY(!shortcut.nativeEventFilter("windows_dispatcher_MSG", &event, &result));
        event.lParam = MAKELPARAM(MOD_CONTROL, newKey.key());
        QVERIFY(shortcut.nativeEventFilter("windows_dispatcher_MSG", &event, &result));
        QCOMPARE(result, qintptr(0));
        ++event.wParam;
        QVERIFY(!shortcut.nativeEventFilter("windows_dispatcher_MSG", &event, &result));
        QCOMPARE(spy.count(), 1);
        QVERIFY(shortcut.apply(false, newKey));
        QVERIFY(!shortcut.isRegistered() && available(newKey));
    }

    void retriesWhenStartupConflictIsReleased()
    {
        const auto letter = availableLetter();
        if (!letter) QSKIP("Test combinations are already registered in this Windows session.");
        const QKeyCombination key(Qt::AltModifier, *letter);
        QVERIFY(reserve(key, ReservationId));
        {
            GlobalShortcut shortcut(true, GlobalShortcut::text(key));
            const bool registered = shortcut.isRegistered();
            QVERIFY(UnregisterHotKey(nullptr, ReservationId));
            QVERIFY(shortcut.enabled() && !registered);
            QCOMPARE(shortcut.binding(), key);
            QVERIFY(shortcut.apply(true, key));
            QVERIFY(shortcut.isRegistered() && !available(key));
        }
        QVERIFY(available(key));
    }

    void trayOnlyStartupAndHotkeysSurviveNativeWindowDestruction()
    {
        if (!QSystemTrayIcon::isSystemTrayAvailable()) QSKIP("No native tray on this desktop.");
        const auto letter = availableLetter(true);
        if (!letter) QSKIP("No free shortcut pair on this desktop.");
        QVERIFY(preparePortableFixture());
        AppDatabase db;
        QString error;
        QVERIFY2(db.open(&error), qPrintable(error));
        QVERIFY(db.setSetting("clipboard.monitor", "false"));
        QVERIFY(db.setSetting("global_shortcut_enabled", "true"));
        QVERIFY(db.setSetting("global_shortcut_binding", GlobalShortcut::text(QKeyCombination(Qt::AltModifier, *letter))));
        QVERIFY(db.setSetting("quick_clipboard_enabled", "true"));
        QVERIFY(db.setSetting("quick_clipboard_binding", GlobalShortcut::text(QKeyCombination(Qt::ControlModifier, *letter))));
        AppDatabase::ClipboardItem entry;
        QVERIFY(ClipboardContent::plainText("tray sample", &entry));
        QVERIFY(db.captureClipboardItem(&entry, 100));

        MainWindow window(nullptr, std::make_unique<AutoStart>(nullptr, nullptr, "test.exe"),
                          nullptr, {}, MainWindow::StartMode::Tray);
        QVERIFY(window.lightweight() && !window.internalWinId());
        auto *main = window.findChild<GlobalShortcut *>("globalShortcut");
        auto *quick = window.findChild<GlobalShortcut *>("quickClipboard");
        QVERIFY(main && quick && main->isRegistered() && quick->isRegistered());
        auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(tray && tray->isVisible());
        QSize restoredSize;
        for (int i = 0; i < 3; ++i) {
            QSignalSpy opened(quick, &GlobalShortcut::activated);
            QVERIFY(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, quick->id_, MAKELPARAM(MOD_CONTROL, *letter)));
            QTRY_COMPARE(opened.count(), 1);
            QuickClipboard *picker = nullptr;
            for (auto *top : QApplication::topLevelWidgets())
                if ((picker = qobject_cast<QuickClipboard *>(top))) break;
            QVERIFY(picker && window.lightweight());
            QVERIFY(picker->findChild<QListWidget *>()->count() > 0);
            picker->hide();
            QVERIFY(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, main->id_, MAKELPARAM(MOD_ALT, *letter)));
            QTRY_VERIFY(window.mainWindowVisible());
            if (i == 0) {
                window.resize(1150, 750);
                QCoreApplication::processEvents();
                restoredSize = window.size();
            } else {
                QCOMPARE(window.size(), restoredSize);
            }
            QVERIFY(window.findChild<HomePage *>());
            const auto hwnd = reinterpret_cast<HWND>(window.winId());
            QVERIFY(!window.close());
            QTRY_VERIFY(window.lightweight());
            QVERIFY(!IsWindow(hwnd));
            QVERIFY(tray->isVisible() && main->isRegistered() && quick->isRegistered());
        }
    }

    void maximizedWindowRestoresNormalSizeAfterTrayRelease()
    {
        QVERIFY(preparePortableFixture());
        MainWindow window(nullptr, std::make_unique<AutoStart>(nullptr, nullptr, "test.exe"),
                          nullptr, {}, MainWindow::StartMode::Home);
        window.showMainWindow();
        QTRY_VERIFY(window.mainWindowVisible());
        auto *release = window.findChild<QTimer *>("workspaceReleaseTimer");
        auto *tray = window.findChild<QSystemTrayIcon *>();
        QVERIFY(release && tray);
        const auto hwnd = [&] { return reinterpret_cast<HWND>(window.internalWinId()); };

        for (const QSize size : {QSize(1180, 760), QSize(1100, 700), QSize(980, 640)}) {
            window.setGeometry(QRect(QPoint(80, 80), size));
            QCoreApplication::processEvents();
            // Use a native round trip as the baseline. Windows may enforce
            // a slightly taller minimum when restoring the expanded caption.
            const QRect requested = window.geometry();
            SendMessageW(hwnd(), WM_SYSCOMMAND, SC_MAXIMIZE, 0);
            QTRY_VERIFY(window.isMaximized() && IsZoomed(hwnd()));
            SendMessageW(hwnd(), WM_SYSCOMMAND, SC_RESTORE, 0);
            QTRY_VERIFY(!window.isMaximized() && !IsZoomed(hwnd()));
            const QRect normal = window.geometry();
            if (size != window.minimumSize()) QCOMPARE(normal, requested);
            window.setGeometry(requested);
            QCoreApplication::processEvents();
            SendMessageW(hwnd(), WM_SYSCOMMAND, SC_MAXIMIZE, 0);
            QTRY_VERIFY(window.isMaximized() && IsZoomed(hwnd()));
            const QSize maximized = window.size();

            // Both paths destroy the HWND. Repeating before restore catches
            // accumulation of the expanded caption's frame margins.
            for (int i = 0; i < 3; ++i) {
                if (i == 1 && tray->isVisible()) {
                    QVERIFY(!window.close());
                } else {
                    window.hide();
                    QVERIFY(release->isActive());
                    release->start(0);
                }
                QTRY_VERIFY(!window.internalWinId());
                if (i == 1) emit tray->activated(QSystemTrayIcon::Trigger);
                else window.showMainWindow();
                QTRY_VERIFY(window.mainWindowVisible());
                QTRY_VERIFY(window.isMaximized() && IsZoomed(hwnd()));
                QTRY_COMPARE(window.size(), maximized);
            }
            SendMessageW(hwnd(), WM_SYSCOMMAND, SC_RESTORE, 0);
            QTRY_VERIFY(!window.isMaximized() && !IsZoomed(hwnd()));
            QTRY_COMPARE(window.geometry(), normal);
        }
    }

    void clipboardDefaultRegistersAndDispatches()
    {
        const QKeyCombination key(Qt::AltModifier, Qt::Key_D);
        GlobalShortcut picker(false, {}, nullptr, Shortcuts::Clipboard);
        QCOMPARE(picker.binding(), key);
        if (!available(key)) QSKIP("Alt+D already registered in this Windows session.");
        QVERIFY(picker.apply(true, key));
        QVERIFY(picker.isRegistered() && !available(key));
        QSignalSpy open(&picker, &GlobalShortcut::activated);
        QVERIFY(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, picker.id_, MAKELPARAM(MOD_ALT, 'D')));
        QTRY_COMPARE(open.count(), 1);
        QVERIFY(picker.apply(false, key));
        QVERIFY(available(key));
    }

    void ocrShortcutPreviewFitsShortTextAndScrollsLongText_data()
    {
        QTest::addColumn<QString>("density");
        QTest::newRow("standard") << QStringLiteral("standard");
        QTest::newRow("compact") << QStringLiteral("compact");
    }

    void ocrShortcutPreviewFitsShortTextAndScrollsLongText()
    {
        QFETCH(QString, density);
        QVERIFY(preparePortableFixture());
        AppDatabase database;
        QString error;
        QVERIFY2(database.open(&error), qPrintable(error));
        const QString previousLayout = UiTheme::layoutId();
        const auto restore = qScopeGuard([&] { UiTheme::apply(*qApp, UiTheme::paletteId(), previousLayout); });
        UiTheme::apply(*qApp, UiTheme::paletteId(), density);
        ClipboardMonitor monitor(&database);
        QuickClipboard picker(database, monitor);
        picker.openAtCursor(QStringLiteral("Line 1\nLine 2\nLine 3\nLine 4\nLine 5\nLine 6"));
        auto *preview = picker.findChild<QPlainTextEdit *>("quickClipboardResult");
        // Deliver layout work only. The private desktop can send a native
        // deactivation here, which intentionally dismisses an open picker.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(preview && preview->isVisible());
        QCOMPARE(preview->document()->blockCount(), 6);
        QCOMPARE(preview->verticalScrollBar()->maximum(), 0);
        QCOMPARE(preview->verticalScrollBar()->pageStep(), 6);
        const int shortHeight = preview->height();
        picker.openAtCursor(QStringList(30, QStringLiteral("一行")).join('\n'));
        QTRY_VERIFY(preview->verticalScrollBar()->maximum() > 0);
        QVERIFY(preview->height() > shortHeight);
    }

    void moduleShortcutsCoexistAndDispatchIndependently()
    {
        const auto letter = availableLetter(true);
        if (!letter) QSKIP("No free shortcut pair on this desktop.");
        const QKeyCombination first(Qt::AltModifier, *letter), second(Qt::ControlModifier, *letter);
        GlobalShortcut ocr(false, "invalid", nullptr, Shortcuts::ScreenOcr);
        GlobalShortcut picker(false, {}, nullptr, Shortcuts::Clipboard);
        QCOMPARE(GlobalShortcut::text(ocr.binding()), QString("Alt+S"));
        QCOMPARE(GlobalShortcut::text(picker.binding()), QString("Alt+D"));
        QVERIFY(ocr.apply(true, first));
        QVERIFY(!picker.apply(true, first));
        QVERIFY(!picker.enabled() && picker.hasError());
        QVERIFY(picker.status().contains(Shortcuts::ScreenOcr.label));
        QVERIFY(picker.apply(true, second));
        QSignalSpy capture(&ocr, &GlobalShortcut::activated), open(&picker, &GlobalShortcut::activated);
        QVERIFY(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, picker.id_, MAKELPARAM(MOD_CONTROL, *letter)));
        QTRY_COMPARE(open.count(), 1);
        QCOMPARE(capture.count(), 0);
        QVERIFY(picker.apply(false, second));
        QVERIFY(available(second) && !available(first));
        QVERIFY(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, ocr.id_, MAKELPARAM(MOD_ALT, *letter)));
        QTRY_COMPARE(capture.count(), 1);
        QCOMPARE(open.count(), 1);
    }

    void clipboardDoubleClickFallbackHidesSilentlyOnNativeDesktop()
    {
        QVERIFY(preparePortableFixture());
        AppDatabase database;
        QString error;
        QVERIFY2(database.open(&error), qPrintable(error));
        const QString savedPasteOnUse = database.setting("clipboard.paste_on_use", "false");
        const QString savedShortcutEnabled = database.setting("global_shortcut_enabled", "true");
        int tab = 0;
        AppDatabase::ClipboardItem entry;
        const auto cleanup = qScopeGuard([&] {
            if (entry.id) database.deleteClipboardItems({entry.id});
            if (tab > 1) database.deleteClipboardTab(tab);
            database.setSetting("clipboard.paste_on_use", savedPasteOnUse);
            database.setSetting("global_shortcut_enabled", savedShortcutEnabled);
        });
        QVERIFY(database.setSetting("clipboard.paste_on_use", "true"));
        QVERIFY(database.setSetting("global_shortcut_enabled", "false"));
        const QString tabName = QStringLiteral("原生验证-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        QVERIFY2(database.addClipboardTab(tabName, &tab, &error), qPrintable(error));
        entry.tabId = tab;
        entry.title = QStringLiteral("无感复制项");
        QVERIFY2(ClipboardContent::plainText(QStringLiteral("native-silent-copy-payload"), &entry, &error), qPrintable(error));
        QVERIFY2(database.saveClipboardItem(&entry, &error), qPrintable(error));

        MainWindow window(nullptr, std::make_unique<AutoStart>(nullptr, nullptr, "test.exe"),
                          nullptr, {}, MainWindow::StartMode::Preload);
        window.showMainWindow();
        QTRY_VERIFY(window.mainWindowVisible());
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
        QTRY_VERIFY(items->topLevelItemCount() >= 1);
        auto *row = items->topLevelItem(0);
        items->setCurrentItem(row);
        row->setSelected(true);
        items->scrollToItem(row);
        QCoreApplication::processEvents();

        QSignalSpy hidden(page, &ClipboardPage::hideRequested);
        const QPoint center = items->visualItemRect(row).center();
        QTest::mouseClick(items->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseDClick(items->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE(hidden.size(), 1);
        QTRY_VERIFY(!window.isVisible());
        QCOMPARE(QApplication::clipboard()->text(), entry.text);
        QVERIFY2(!status->isVisible() && status->text().isEmpty(), qPrintable(status->text()));
        QVERIFY(!QApplication::activeModalWidget());
    }
};

int main(int argc, char **argv)
{
    // Keep test windows on a private desktop. Registrations can still conflict across desktops.
    const HDESK previous = GetThreadDesktop(GetCurrentThreadId());
    const auto name = QUuid::createUuid().toString(QUuid::Id128).toStdWString();
    const HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) { qCritical() << "CreateDesktop failed" << GetLastError(); return 1; }
    const auto cleanup = qScopeGuard([&] { SetThreadDesktop(previous); CloseDesktop(desktop); });
    if (!SetThreadDesktop(desktop)) { qCritical() << "SetThreadDesktop failed" << GetLastError(); return 1; }
    qputenv("QT_QPA_PLATFORM", "windows");
    QApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName(QString::fromStdWString(name));
    UiTheme::install(app);
    GlobalShortcutTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_global_shortcut.moc"
