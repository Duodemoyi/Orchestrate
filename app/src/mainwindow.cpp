#include "ui/theme.h"
#include "mainwindow.h"
#include "startupcoordinator.h"
#include "version.h"

#include "pages/settingspage.h"
#include "pages/backupdialog.h"
#include "pages/demorecord.h"
#include "pages/automationpage.h"
#include "pages/homepage.h"
#include "pages/projectspage.h"
#include "pages/clipboardpage.h"
#include "clipboard/quickclipboard.h"
#include "clipboard/clipboardmonitor.h"
#include "ocr/screenocr.h"
#include "platform/globalshortcut.h"
#include "platform/windowactivation.h"
#include "platform/clipboardpaste.h"
#include "platform/desktopnotifications.h"
#include "ui/contentworkspace.h"
#include "ui/motion.h"
#include "ui/navigationsidebar.h"
#include "ui/pagetransition.h"
#include "ui/skinlibrary.h"
#include "ui/skinmanagerdialog.h"
#include "ui/workspacebackground.h"
#include "widgets/recordimagestore.h"
#include "update/updatewidget.h"
#include "workspacenavigator.h"
#include "data/workspacerepository.h"

#include <QAction>
#include <QPixmap>
#include <QApplication>
#include <QCloseEvent>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>
#include <QUrl>
#include <QWidget>
#include <QWindow>
#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


using namespace Preferences;

namespace {
const QString SkinManagerKey = QStringLiteral("skin-library");

std::optional<bool> systemBatteryPower()
{
#ifdef Q_OS_WIN
    SYSTEM_POWER_STATUS status{};
    if (GetSystemPowerStatus(&status)) {
        if (status.BatteryFlag == 128 || status.ACLineStatus == 1) return false;
        if (status.ACLineStatus == 0) return true;
    }
#endif
    return std::nullopt;
}

} // namespace

MainWindow::MainWindow(QWidget *parent, std::unique_ptr<AutoStart> autoStart, QNetworkAccessManager *skinNetwork,
                       std::function<std::optional<bool>()> readBatteryPower)
    : QMainWindow(parent), autoStart_(autoStart ? std::move(autoStart) : std::make_unique<AutoStart>()),
      readBatteryPower_(readBatteryPower ? std::move(readBatteryPower) : systemBatteryPower)
{
    setWindowTitle(QApplication::applicationDisplayName());
    UiTheme::install(*qApp);
    setMinimumSize(980, 640);
    resize(1180, 760);

    QString databaseError;
    if (!database_.open(&databaseError)) {
        QMessageBox::critical(this, QStringLiteral("数据库初始化失败"), databaseError);
        auto *message = new QLabel(QStringLiteral("数据库初始化失败，编辑功能不可用。\n请恢复数据目录的访问权限后重新启动。\n\n") + databaseError, this);
        message->setObjectName(QStringLiteral("databaseUnavailable"));
        message->setTextFormat(Qt::PlainText);
        message->setWordWrap(true);
        message->setMargin(32);
        auto *recovery = new QWidget(this);
        auto *layout = new QVBoxLayout(recovery);
        layout->addWidget(message);
        auto *restore = new QPushButton(QStringLiteral("从备份恢复…"), recovery);
        restore->setObjectName("restoreWorkspace");
        UiTheme::setRole(restore, "primary");
        connect(restore, &QPushButton::clicked, this, [this] { transferWorkspace(true); });
        layout->addWidget(restore, 0, Qt::AlignCenter);
        layout->addStretch();
        setCentralWidget(recovery);
        closeToTray_ = false;
        return;
    }

    const QString skinDirectory = QFileInfo(database_.databasePath()).dir().filePath(QStringLiteral("skins"));
    const QString recordImagesDirectory = QFileInfo(database_.databasePath()).dir().filePath(QStringLiteral("record-images"));
    {
        QSet<QString> referencedImages;
        QString readError;
        const auto projects = database_.projects(&readError);
        bool ok = readError.isEmpty();
        if (ok) {
            for (const auto &project : projects) {
                const auto records = database_.workRecords(project.id, &readError);
                if (!readError.isEmpty()) { ok = false; break; }
                for (const auto &record : records) {
                    referencedImages.unite(RecordImageStore::extractIds(record.summary));
                    referencedImages.unite(RecordImageStore::extractIds(record.content));
                }
            }
        }
        if (ok) {
            RecordImageStore::pruneUnreferenced(recordImagesDirectory, referencedImages);
        }
    }
    skinLibrary_ = new SkinLibrary(skinDirectory, this, SkinLibrary::defaultCatalogUrl(), skinNetwork);
    UiTheme::setInstalledThemes(skinLibrary_->installedThemes());

    // Read each preference independently so a retired color retains its saved layout density.
    const QString legacyPreset = database_.setting(QStringLiteral("appearance_preset"), UiTheme::defaultPalette().id);
    const QString legacyLayout = legacyPreset == QStringLiteral("precision") ? QStringLiteral("compact") : QStringLiteral("standard");
    const QString savedPalette = database_.setting(PaletteSetting, legacyPreset);
    applyAppearance(savedPalette, database_.setting(LayoutSetting, legacyLayout));
    if (savedPalette != UiTheme::paletteId()) database_.setSetting(PaletteSetting, UiTheme::paletteId());
    UiMotion::instance().setPreference(motionPreference(database_.setting(MotionSetting, SystemMotion)));
    closeToTray_ = database_.setting(CloseToTraySetting, QStringLiteral("true")) == QStringLiteral("true");

    const auto makeShortcut = [this](const ShortcutDefinition &definition) {
        const auto enabled = database_.setting(definition.settingPrefix + "_enabled", definition.defaultEnabled ? "true" : "false");
        return new GlobalShortcut(enabled == "true", database_.setting(definition.settingPrefix + "_binding"), this, definition);
    };
    globalShortcut_ = makeShortcut(Shortcuts::Main);
    ocrShortcut_ = makeShortcut(Shortcuts::ScreenOcr);
    clipboardShortcut_ = makeShortcut(Shortcuts::Clipboard);
    connect(globalShortcut_, &GlobalShortcut::activated, this, &MainWindow::toggleMainWindow);
    screenOcr_ = new ScreenOcr(this);
    ocrCaptureTimer_ = new QTimer(this);
    ocrCaptureTimer_->setSingleShot(true);
    connect(ocrCaptureTimer_, &QTimer::timeout, this, [this] {
        if (!QApplication::activeModalWidget() && ocrShortcut_->enabled()) screenOcr_->selectRegion();
    });
    connect(ocrShortcut_, &GlobalShortcut::activated, this, [this] {
        if (ocrCaptureTimer_->isActive()) {
            ocrCaptureTimer_->stop();
            return;
        }
        if (screenOcr_->selecting()) {
            screenOcr_->selectRegion();
            return;
        }
        if (QApplication::activeModalWidget()) return;
        if (quickClipboard_ && quickClipboard_->isVisible()) {
            screenOcr_->cancel();
            ClipboardPaste::inheritTarget(ClipboardPaste::Target::OcrOrigin,
                quickClipboard_->openedFromOcr() ? ClipboardPaste::Target::OcrOrigin
                                                 : ClipboardPaste::Target::ShortcutOrigin);
            quickClipboard_->hide();
            ocrCaptureTimer_->start(40);
            return;
        }
        ClipboardPaste::rememberCurrentTarget(ClipboardPaste::Target::OcrOrigin);
        screenOcr_->selectRegion();
    });
    connect(ocrShortcut_, &GlobalShortcut::statusChanged, this, [this] {
        if (!ocrShortcut_->enabled()) {
            ocrCaptureTimer_->stop();
            screenOcr_->cancel();
        }
    });
    connect(screenOcr_, &ScreenOcr::failed, this, [this](const QString &message) {
        if (trayIcon_ && trayIcon_->isVisible() && QSystemTrayIcon::supportsMessages())
            trayIcon_->showMessage(QStringLiteral("截图识字"), message, QSystemTrayIcon::Warning, 5000);
    });
    const auto savedBackground = database_.setting(BackgroundSetting, QStringLiteral("on"));
    backgroundEnabled_ = savedBackground == "on" || savedBackground == "system" || savedBackground == "eco";
    if (savedBackground != "on" && savedBackground != "off")
        database_.setSetting(BackgroundSetting, backgroundEnabled_ ? QStringLiteral("on") : QStringLiteral("off"));
    refreshBatteryPower();
    buildUi();
    updateBackground();
    updateSidebarAppearance(database_.setting(QStringLiteral("sidebar_collapsed"), QStringLiteral("false")) == QStringLiteral("true"));
#ifdef Q_OS_WIN
    if (QApplication::platformName() == QStringLiteral("windows")) {
        // Dedicate the caption to window controls while Qt keeps the window
        // buttons, resize borders, system dragging and maximize behavior.
        setWindowFlags(windowFlags() | Qt::CustomizeWindowHint
                       | Qt::ExpandedClientAreaHint | Qt::NoTitleBarBackgroundHint);
        setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
        winId();
        // QWidget adds WindowTitleHint when window buttons are requested.
        // Clear it on QWindow so the caption does not paint an app name/icon.
        // Keep windowTitle() for taskbar / Alt+Tab identification.
        windowHandle()->setFlag(Qt::WindowTitleHint, false);
        const int captionHeight = qMax(32, windowHandle()->safeAreaMargins().top());
        auto *header = findChild<QFrame *>(QStringLiteral("windowHeader"));
        header->setFixedHeight(captionHeight);
        // Qt's Windows caption buttons are each 1.5 times the caption height.
        header->layout()->setContentsMargins(18, 0, captionHeight * 9 / 2 + 12, 0);
    }
#endif
    buildTray();
    switchToPage(WorkspacePage::Home);
}

MainWindow::~MainWindow()
{
    quickClipboard_.reset();
    delete std::exchange(screenOcr_, nullptr);
    delete std::exchange(skinLibrary_, nullptr);
    background_ = nullptr;
    sidebar_ = nullptr;
    pageStack_ = nullptr;
    settingsWorkspace_ = nullptr;
    settingsPage_ = nullptr;
    delete takeCentralWidget();
}

WorkspaceRepository MainWindow::workspaceRepository() const
{
    return database_.workspaceRepository();
}

void MainWindow::buildUi()
{
    auto *root = background_ = new WorkspaceBackground(this);
    root->setObjectName(QStringLiteral("root"));

    auto *rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto *header = new QFrame(root);
    header->setObjectName(QStringLiteral("windowHeader"));
    header->setFixedHeight(32);
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(18, 0, 24, 0);
    headerLayout->setSpacing(12);
    sidebarToggleButton_ = new QPushButton(header);
    sidebarToggleButton_->setObjectName(QStringLiteral("sidebarToggle"));
    sidebarToggleButton_->setIconSize(QSize(18, 18));
    sidebarToggleButton_->setCursor(Qt::PointingHandCursor);
    headerLayout->addWidget(sidebarToggleButton_);
    headerLayout->addStretch(1);
#if ORCHESTRATE_DEV_BUILD
    auto *buildName = new QLabel(windowTitle(), header);
    buildName->setObjectName(QStringLiteral("devBuildName"));
    buildName->setAttribute(Qt::WA_TransparentForMouseEvents);
    UiTheme::setRole(buildName, "muted");
    headerLayout->addWidget(buildName);
#endif
    rootLayout->addWidget(header);
    connect(sidebarToggleButton_, &QPushButton::clicked, this, &MainWindow::toggleSidebar);

    auto *bodyLayout = new QHBoxLayout;
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    sidebar_ = new NavigationSidebar(root);
    buildNavigation();
    sidebar_->setArtworkPath(UiTheme::sidebarImagePath());
    bodyLayout->addWidget(sidebar_);

    pageStack_ = new QStackedWidget(root);
    pageStack_->setObjectName(QStringLiteral("pageStack"));
    bodyLayout->addWidget(pageStack_, 1);
    rootLayout->addLayout(bodyLayout, 1);

    setCentralWidget(root);
}

void MainWindow::buildNavigation()
{
    struct Entry {
        WorkspacePage page;
        const char *label;
        const char *icon;
    };
    const Entry entries[] = {
        {WorkspacePage::Home, "主页", "home"},
        {WorkspacePage::Projects, "项目", "folder"},
        {WorkspacePage::Tools, "工具", "toolbox"},
        {WorkspacePage::Clipboard, "剪贴板", "clipboard"},
        {WorkspacePage::Settings, "设置", "settings"},
    };
    for (const auto &entry : entries) {
        auto *button = sidebar_->addButton(QString::fromUtf8(entry.label), QString::fromLatin1(entry.icon));
        if (entry.page == WorkspacePage::Settings) {
            replayButton_ = sidebar_->addReplayButton(button);
            replayButton_->setIcon(windowIcon());
            connect(replayButton_, &QPushButton::clicked, this, [this] {
                StartupCoordinator::replay(*this);
            });
        }
        button->setProperty("workspacePage", workspacePageIndex(entry.page));
        navigationButtons_.append(button);
        connect(button, &QPushButton::clicked, this, [this, page = entry.page] { switchToPage(page); });
    }
}

void MainWindow::toggleSidebar()
{
    const bool collapsed = !sidebar_->isCollapsed();
    QString error;
    if (!database_.setSetting(QStringLiteral("sidebar_collapsed"), collapsed ? QStringLiteral("true") : QStringLiteral("false"), &error)) {
        QMessageBox::warning(this, QStringLiteral("无法保存侧边栏设置"), error);
        return;
    }
    updateSidebarAppearance(collapsed, true);
}

void MainWindow::updateSidebarAppearance(bool collapsed, bool animated)
{
    sidebar_->setCollapsed(collapsed, animated);
    sidebarToggleButton_->setIcon(UiTheme::icon(collapsed ? QStringLiteral("panel-left-expand") : QStringLiteral("panel-left-collapse")));
    const QString action = collapsed ? QStringLiteral("展开侧边栏") : QStringLiteral("收起侧边栏");
    sidebarToggleButton_->setAccessibleName(action);
    sidebarToggleButton_->setToolTip(action);
}

void MainWindow::applyAppearance(const QString &palette, const QString &layout)
{
    UiTheme::apply(*qApp, palette, layout);
    const auto icon = QApplication::windowIcon();
    setWindowIcon(icon);
    if (trayIcon_) trayIcon_->setIcon(icon);
    if (replayButton_) replayButton_->setIcon(icon);
    updateBackground();
    if (sidebar_) sidebar_->setArtworkPath(UiTheme::sidebarImagePath());
    if (settingsWorkspace_) {
        if (auto *dialog = static_cast<SkinManagerDialog *>(settingsWorkspace_->content(SkinManagerKey)))
            dialog->updateActiveSkin();
    }
}

void MainWindow::updateBackground()
{
    if (settingsPage_) settingsPage_->setOnBattery(onBattery_);
    if (background_) background_->setBackground(backgroundEnabled_ && !onBattery_
        ? UiTheme::workspaceBackground() : SkinBackground{});
}

void MainWindow::refreshBatteryPower()
{
    const auto battery = readBatteryPower_();
    if (!battery || *battery == onBattery_) return;
    onBattery_ = *battery;
    updateBackground();
    if (settingsWorkspace_) {
        if (auto *dialog = static_cast<SkinManagerDialog *>(settingsWorkspace_->content(SkinManagerKey)))
            dialog->updateActiveSkin();
    }
}

void MainWindow::showEvent(QShowEvent *event)
{
    refreshBatteryPower();
    QMainWindow::showEvent(event);
}

void MainWindow::openSkinManager(QWidget *source)
{
    if (settingsWorkspace_->activate(SkinManagerKey, source)) return;
    const auto activate = [this](const QString &id, QString *error) { return settingsPage_->selectPalette(id, error); };
    const auto remove = [this](const QString &id, QString *error) {
        if (id != UiTheme::paletteId()) return skinLibrary_->removeTheme(id, error);
        return skinLibrary_->removeTheme(id, error, [this](QString *saveError) {
            return database_.setSetting(PaletteSetting, UiTheme::defaultPalette().id, saveError);
        });
    };
    const auto backgroundNotice = [this]() -> QString {
        if (UiTheme::workspaceBackground().poster.isEmpty()) return {};
        if (!backgroundEnabled_)
            return QStringLiteral("主题已启用。当前已关闭“皮肤背景”，可在设置页开启。");
        if (onBattery_)
            return QStringLiteral("主题已启用。当前正在使用电池，接通电源后将显示皮肤背景。");
        return {};
    };
    auto *dialog = new SkinManagerDialog(*skinLibrary_, activate, remove, settingsWorkspace_, backgroundNotice);
    settingsWorkspace_->present(SkinManagerKey, dialog, source);
    dialog->refreshCatalog();
}

void MainWindow::buildTray()
{
    const QString appName = QApplication::applicationDisplayName();
    trayIcon_ = new QSystemTrayIcon(QApplication::windowIcon(), this);
    desktopNotifications_ = std::make_unique<DesktopNotificationService>(this, [this](const RunNotification &notice) {
        if (!navigator_ || startupInProgress_) return;
        showMainWindow();
        QString error;
        const auto tools = database_.automationTools(0, &error);
        if (error.isEmpty()) {
            const auto it = std::find_if(tools.cbegin(), tools.cend(), [&](const auto &tool) {
                return tool.id == notice.toolDatabaseId
                    && (notice.toolKey.isEmpty() || ToolIdentity::fromTool(tool).canonicalKey() == notice.toolKey);
            });
            if (it == tools.cend()) error = QStringLiteral("原工具已移除或执行目标已变更，无法打开。");
            else navigator_->openTool(ToolIdentity::fromTool(*it), AccessOrigin::UserOpen, &error);
        }
        if (!error.isEmpty()) statusBar()->showMessage(error, 10000);
    });
    trayIcon_->setToolTip(appName);

    auto *trayMenu = new QMenu(this);
    auto *showAction = trayMenu->addAction(QStringLiteral("打开 %1").arg(appName));
    updateAction_ = trayMenu->addAction(QStringLiteral("查看更新"));
    updateAction_->setObjectName(QStringLiteral("viewUpdateAction"));
    updateAction_->setVisible(false);
    connect(updateAction_, &QAction::triggered, this, &MainWindow::openUpdatesPage);
    trayMenu->addSeparator();
    auto *quitAction = trayMenu->addAction(QStringLiteral("退出 %1").arg(appName));
    trayIcon_->setContextMenu(trayMenu);

    connect(showAction, &QAction::triggered, this, &MainWindow::showMainWindow);
    connect(trayIcon_, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                    showMainWindow();
                }
            });
    connect(quitAction, &QAction::triggered, this, &MainWindow::quitApplication);

    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        trayIcon_->show();
    } else {
        trayIcon_->setVisible(false);
        trayIcon_->setToolTip(QStringLiteral("系统托盘不可用，关闭窗口将直接退出。"));
    }
}

bool MainWindow::switchToPage(WorkspacePage page, bool confirmLeave, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    if (!pageStack_) return false;

    if (pageStack_->count() == 0) {
        const auto addWorkspace = [this](QWidget *root, WorkspacePage page) {
            auto *workspace = new ContentWorkspace(root, pageStack_);
            pageStack_->addWidget(workspace);
            workspace->setActivationGuard([this, workspace] {
                auto *current = qobject_cast<ContentWorkspace *>(pageStack_->currentWidget());
                return !current || current == workspace || current->confirmLeaveCurrent();
            });
            connect(workspace, &ContentWorkspace::activationRequested, this,
                    [this, page] { switchToPage(page, false); });
            return workspace;
        };

        homePage_ = new HomePage(&database_, pageStack_);
        pageStack_->addWidget(homePage_);

        auto *projectsPage = new ProjectsPage(&database_, pageStack_);
        addWorkspace(projectsPage, WorkspacePage::Projects);

        auto *automationPage = new AutomationPage(&database_, pageStack_);
        connect(automationPage, &AutomationPage::desktopNotificationRequested, this,
                [this, automationPage](const RunNotification &notification) {
            if (!desktopNotifications_
                || desktopNotifications_->dispatch(notification) == NotificationDispatchStatus::Unavailable) {
                automationPage->reportNotificationUnavailable();
            }
        });
        pageStack_->addWidget(automationPage);

        auto *clipboardPage = new ClipboardPage(&database_, pageStack_);
        addWorkspace(clipboardPage, WorkspacePage::Clipboard);
        ClipboardPaste::setTrackingEnabled(clipboardPage->pasteOnUse());
        connect(clipboardPage, &ClipboardPage::pasteOnUseChanged, this, &ClipboardPaste::setTrackingEnabled);
        connect(clipboardPage, &ClipboardPage::hideRequested, this,
                [this, clipboardPage](bool paste, quint32 sequence) {
            finishClipboardUse(this, clipboardPage, paste, sequence);
        });
        connect(screenOcr_, &ScreenOcr::recognized, this, [this, clipboardPage](const QString &text) {
            int historyId = 0;
            QString message;
            const bool copied = clipboardPage->monitor().copyText(text, &message, nullptr, &historyId);
            quickClipboard(clipboardPage).openAtCursor(text, historyId, message, copied);
        });
        connect(clipboardShortcut_, &GlobalShortcut::activated, this, [this, clipboardPage] {
            if (QApplication::activeModalWidget() || screenOcr_->selecting() || ocrCaptureTimer_->isActive()) return;
            auto &picker = quickClipboard(clipboardPage);
            if (picker.isVisible()) picker.hide();
            else {
                if (screenOcr_->recognizing()) screenOcr_->cancel();
                ClipboardPaste::rememberCurrentTarget(ClipboardPaste::Target::ShortcutOrigin);
                picker.openAtCursor();
            }
        });
        connect(clipboardShortcut_, &GlobalShortcut::statusChanged, this, [this] {
            if (!clipboardShortcut_->enabled() && quickClipboard_ && !quickClipboard_->openedFromOcr())
                quickClipboard_->hide();
        });

        settingsPage_ = new SettingsPage(database_, *autoStart_, skinLibrary_,
            {globalShortcut_, ocrShortcut_, clipboardShortcut_}, backgroundEnabled_, closeToTray_, pageStack_);
        settingsPage_->setOnBattery(onBattery_);
        connect(settingsPage_, &SettingsPage::backupRequested, this, [this] { transferWorkspace(false); });
        connect(settingsPage_, &SettingsPage::restoreRequested, this, [this] { transferWorkspace(true); });
        connect(settingsPage_, &SettingsPage::appearanceChanged, this, &MainWindow::applyAppearance);
        connect(settingsPage_, &SettingsPage::manageSkinsRequested, this, &MainWindow::openSkinManager);
        connect(settingsPage_, &SettingsPage::previewRequested, this, [this] {
            if (desktopNotifications_) desktopNotifications_->preview();
        });
        connect(settingsPage_, &SettingsPage::backgroundChanged, this, [this](bool enabled) {
            backgroundEnabled_ = enabled;
            updateBackground();
        });
        connect(settingsPage_, &SettingsPage::closeToTrayChanged, this, [this](bool enabled) { closeToTray_ = enabled; });
        connect(settingsPage_->updates(), &UpdateWidget::installRequested, this, &MainWindow::installUpdate);
        connect(settingsPage_->updates(), &UpdateWidget::updateAvailableChanged, this, &MainWindow::setAvailableUpdate);
        connect(settingsPage_->updates(), &UpdateWidget::updateNotificationRequested, this, [this](const QString &tag) {
            if (trayIcon_ && trayIcon_->isVisible() && QSystemTrayIcon::supportsMessages())
                trayIcon_->showMessage(QStringLiteral("%1 有新版本").arg(QApplication::applicationDisplayName()),
                    QStringLiteral("%1 已发布。打开“设置 → 版本与更新”查看说明并下载。").arg(tag),
                    QSystemTrayIcon::Information, 8000);
        });
        settingsWorkspace_ = addWorkspace(settingsPage_, WorkspacePage::Settings);
        settingsWorkspace_->setObjectName(QStringLiteral("settingsWorkspace"));

        navigator_ = std::make_unique<WorkspaceNavigator>(
            &database_, projectsPage, automationPage,
            [this](WorkspacePage target, QString *error) { return switchToPage(target, true, error); });
        homePage_->bindQuickActions(clipboardShortcut_, ocrShortcut_, &clipboardPage->monitor());
        connect(homePage_, &HomePage::exampleToolRequested, automationPage, &AutomationPage::importExample);
        connect(homePage_, &HomePage::demoRecordRequested, this, [this, projectsPage] {
            AppDatabase::WorkRecord record;
            QString error;
            if (!DemoRecord::importRecord(database_, &record, &error)
                || !navigator_->openProject(record.projectId, AccessOrigin::UserOpen, &error)) {
                homePage_->showNavigationError(error);
                return;
            }
            projectsPage->openRecord(record.id);
        });
        connect(homePage_, &HomePage::projectOpenRequested, this, [this](int projectId) {
            QString error;
            const bool opened = navigator_->openProject(projectId, AccessOrigin::UserOpen, &error);
            if (!opened && currentPage() == WorkspacePage::Home) homePage_->showNavigationError(error);
            else if (!error.isEmpty()) statusBar()->showMessage(error, 10000);
        });
        connect(homePage_, &HomePage::toolOpenRequested, this, [this](const QString &key) {
            QString error;
            const bool opened = navigator_->openToolKey(key, AccessOrigin::UserOpen, &error);
            if (!opened && currentPage() == WorkspacePage::Home) homePage_->showNavigationError(error);
            else if (!error.isEmpty()) statusBar()->showMessage(error, 10000);
        });
        connect(homePage_, &HomePage::moduleRequested, this, [this](WorkspacePage target) {
            QString error;
            if (!switchToPage(target, true, &error)) homePage_->showNavigationError(error);
        });
        connect(projectsPage, &ProjectsPage::projectOpenRequested, this, [this](int projectId) {
            QString error;
            navigator_->openProject(projectId, AccessOrigin::UserOpen, &error);
            if (!error.isEmpty()) statusBar()->showMessage(error, 10000);
        });
        connect(automationPage, &AutomationPage::toolOpenRequested, this,
                [this](const ToolIdentity &identity) {
            QString error;
            navigator_->openTool(identity, AccessOrigin::UserOpen, &error);
            if (!error.isEmpty()) statusBar()->showMessage(error, 10000);
        });
        connect(projectsPage, &ProjectsPage::homeRequested, this, [this] { showHome(); });
        connect(automationPage, &AutomationPage::homeRequested, this, [this] { showHome(); });

        QWidget::setTabOrder(sidebarToggleButton_, navigationButtons_.first());
        settingsPage_->updates()->startAutomaticChecks();
    }

    const int index = workspacePageIndex(page);
    if (index < 0 || index >= pageStack_->count()) {
        if (errorMessage) *errorMessage = QStringLiteral("目标工作页无效。");
        return false;
    }
    if (index != pageStack_->currentIndex()) {
        if (currentPage() == WorkspacePage::Home && !commitHomeNote(errorMessage)) return false;
        if (confirmLeave) {
            auto *workspace = qobject_cast<ContentWorkspace *>(pageStack_->currentWidget());
            if (workspace && !workspace->confirmLeaveCurrent()) {
                if (errorMessage) *errorMessage = QStringLiteral("当前内容尚未保存，已取消切换。");
                return false;
            }
        }
    }
    PageTransition::setCurrent(pageStack_, pageStack_->widget(index),
                               confirmLeave ? PageTransition::Direction::Module : PageTransition::Direction::Instant);
    if (page == WorkspacePage::Settings) settingsPage_->refreshAutoStartSettings();
    sidebar_->setActiveButton(navigationButtons_.at(index), confirmLeave);
    return true;
}

WorkspacePage MainWindow::currentPage() const
{
    if (!pageStack_) return WorkspacePage::Home;
    const int index = pageStack_->currentIndex();
    if (index < 0 || index >= static_cast<int>(WorkspacePageOrder.size())) return WorkspacePage::Home;
    return WorkspacePageOrder[static_cast<std::size_t>(index)];
}

bool MainWindow::showHome(QString *errorMessage)
{
    return switchToPage(WorkspacePage::Home, true, errorMessage);
}

bool MainWindow::commitHomeNote(QString *errorMessage)
{
    if (!homePage_) return true;
    if (homePage_->commitIfEditing(errorMessage)) return true;
    QString message = errorMessage ? *errorMessage : QString();
    homePage_->showNavigationError(QStringLiteral("个人提醒保存失败，草稿已保留。%1").arg(message));
    return false;
}

QuickClipboard &MainWindow::quickClipboard(ClipboardPage *page)
{
    if (!quickClipboard_) {
        quickClipboard_ = std::make_unique<QuickClipboard>(database_, page->monitor());
        connect(quickClipboard_.get(), &QuickClipboard::copied, this, [this, page](quint32 sequence) {
            page->invalidateItems();
            finishClipboardUse(quickClipboard_.get(), page, page->pasteOnUse(), sequence);
        });
    }
    return *quickClipboard_;
}

void MainWindow::finishClipboardUse(QWidget *source, ClipboardPage *page, bool paste, quint32 sequence)
{
    if (!paste) {
        source->hide();
        return;
    }
    const auto report = [this, page](const QString &message) {
        page->report(message);
        if (trayIcon_ && trayIcon_->isVisible() && QSystemTrayIcon::supportsMessages())
            trayIcon_->showMessage(QStringLiteral("剪贴板"), message, QSystemTrayIcon::Information, 4000);
    };
    const auto usesPasteKey = [](const GlobalShortcut *shortcut) {
        return shortcut->isRegistered() && shortcut->binding() == QKeyCombination(Qt::ControlModifier, Qt::Key_V);
    };
    if (usesPasteKey(globalShortcut_) || usesPasteKey(ocrShortcut_) || usesPasteKey(clipboardShortcut_)) {
        report(QStringLiteral("已复制。Ctrl+V 已设为全局快捷键，请用目标应用的右键菜单粘贴。"));
        source->hide();
        return;
    }
    const auto target = source == this ? ClipboardPaste::Target::PreviousWindow
        : quickClipboard_->openedFromOcr() ? ClipboardPaste::Target::OcrOrigin : ClipboardPaste::Target::ShortcutOrigin;
    ClipboardPaste::request(source, sequence, target,
        [report] { report(QStringLiteral("已复制。请在目标窗口手动粘贴。")); });
}

void MainWindow::setAvailableUpdate(const QString &tag)
{
    const int settingsIndex = workspacePageIndex(WorkspacePage::Settings);
    if (navigationButtons_.size() <= settingsIndex) return;
    auto *settings = navigationButtons_.at(settingsIndex);
    settings->setToolTip(tag.isEmpty() ? QStringLiteral("设置") : QStringLiteral("设置：有新版本 %1").arg(tag));
    settings->setAccessibleName(settings->toolTip());
    settings->setIcon(UiTheme::navigationIcon(tag.isEmpty() ? QStringLiteral("settings")
                                                           : QStringLiteral("update-available")));
    if (updateAction_) {
        updateAction_->setText(QStringLiteral("查看更新（%1）").arg(tag));
        updateAction_->setVisible(!tag.isEmpty());
    }
}

void MainWindow::openUpdatesPage()
{
    if (startupInProgress_) return;
    showMainWindow();
    if (!switchToPage(WorkspacePage::Settings)) return;
    if (!settingsWorkspace_ || pageStack_->currentWidget() != settingsWorkspace_) return;
    settingsWorkspace_->back();
    QTimer::singleShot(0, this, [this] {
        if (pageStack_->currentWidget() != settingsWorkspace_ || !settingsWorkspace_->currentKey().isEmpty()) return;
        settingsPage_->focusUpdates();
    });
}

void MainWindow::setStartupInProgress(bool active)
{
    startupInProgress_ = active;
    centralWidget()->setVisible(!active);
#ifdef Q_OS_WIN
    if (QApplication::platformName() == QStringLiteral("windows")) {
        // Package verification observes the native title. With the expanded
        // caption Qt may append the application name to a different title.
        const auto title = active ? windowTitle() + QStringLiteral(" — Startup") : windowTitle();
        SetWindowTextW(reinterpret_cast<HWND>(winId()), reinterpret_cast<LPCWSTR>(title.utf16()));
    }
#endif
}

void MainWindow::toggleMainWindow()
{
    if (startupInProgress_) return;
    if (auto *dialog = QApplication::activeModalWidget()) {
        dialog->raise();
        dialog->activateWindow();
        return;
    }

    auto *popup = QApplication::activePopupWidget();
    const bool ownsPopup = popup && popup->parentWidget() && popup->parentWidget()->window() == this;
    bool inForeground = isActiveWindow() || ownsPopup;
#ifdef Q_OS_WIN
    if (QApplication::platformName() == QStringLiteral("windows")) {
        if (const auto foreground = GetForegroundWindow()) {
            inForeground = foreground == reinterpret_cast<HWND>(effectiveWinId())
                || (ownsPopup && foreground == reinterpret_cast<HWND>(popup->effectiveWinId()));
        }
    }
#endif
    if (mainWindowVisible() && inForeground) {
        if (ownsPopup) popup->hide();
        if (!commitHomeNote()) return;
        hide();
    } else {
        showMainWindow();
    }
}

void MainWindow::showMainWindow()
{
    // Tray and global shortcuts share this entry; cold start stays bounded by
    // StartupSplash's own timer and cannot be bypassed before the home handoff.
    if (startupInProgress_) return;
    presentWindow();
}

void MainWindow::presentWindow()
{
    show();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
#ifdef Q_OS_WIN
    if (QApplication::platformName() == QStringLiteral("windows")) {
        // STARTUPINFO/SW_HIDE from an older updater can hide the native window
        // while QWidget already considers it visible, making show() a no-op.
        const auto hwnd = reinterpret_cast<HWND>(winId());
        ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    }
#endif
    WindowActivation::activate(this);
}

bool MainWindow::mainWindowVisible() const
{
    if (!isVisible() || isMinimized()) return false;
#ifdef Q_OS_WIN
    if (QApplication::platformName() == QStringLiteral("windows")) {
        const auto hwnd = reinterpret_cast<HWND>(effectiveWinId());
        return hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd);
    }
#endif
    return true;
}

#ifdef Q_OS_WIN
bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    const auto *nativeMessage = static_cast<const MSG *>(message);
    if (eventType == "windows_generic_MSG" && nativeMessage->message == WM_POWERBROADCAST
        && (nativeMessage->wParam == PBT_APMPOWERSTATUSCHANGE || nativeMessage->wParam == PBT_APMRESUMEAUTOMATIC
            || nativeMessage->wParam == PBT_APMRESUMESUSPEND))
        refreshBatteryPower();
    if (eventType == "windows_generic_MSG" && nativeMessage->message == WM_NCACTIVATE
        && windowHandle() && windowHandle()->flags().testFlag(Qt::ExpandedClientAreaHint)) {
        // Qt already draws the expanded caption. DefWindowProc would paint a
        // second, classic caption over it when the window's activation changes.
        // Only suppress non-client painting; WM_ACTIVATE still reaches Qt.
        *result = TRUE;
        return true;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void MainWindow::quitApplication()
{
    if (!savePendingChanges()) return;
    allowQuit_ = true;
    if (trayIcon_) {
        trayIcon_->hide();
    }
    qApp->quit();
}

void MainWindow::transferWorkspace(bool restore)
{
    for (auto *page : findChildren<AutomationPage *>()) {
        if (page->hasRunningCommands()) {
            QMessageBox::warning(this, QStringLiteral("工具正在运行"), QStringLiteral("请等待运行中的命令结束后再备份或恢复。"));
            return;
        }
    }
    auto job = BackupDialog::run(this, restore);
    if (!job || !savePendingChanges()) return;
    pendingRestore_ = std::move(job);
    allowQuit_ = true;
    if (trayIcon_) trayIcon_->hide();
    qApp->quit();
}

void MainWindow::installUpdate()
{
    for (auto *page : findChildren<AutomationPage *>()) {
        if (page->hasRunningCommands()) {
            QMessageBox::warning(this, QStringLiteral("暂时无法更新"), QStringLiteral("请等待运行中的工具命令结束后再安装更新。"));
            return;
        }
    }
    if (QMessageBox::question(this, QStringLiteral("安装更新"),
            QStringLiteral("安装更新将退出并重启 %1。引用本目录的计划任务会临时暂停，结束后恢复原状态。个人数据会保留；新版启动确认且任务恢复后，自动清理本次旧版备份及临时文件。失败或恢复未完成则保留恢复材料。\n\n是否继续？").arg(QApplication::applicationDisplayName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    if (!savePendingChanges()) return;
    QString error;
    if (!settingsPage_->updates()->startInstaller(&error)) {
        QMessageBox::warning(this, QStringLiteral("无法安装更新"), error);
        return;
    }
    allowQuit_ = true;
    if (trayIcon_) trayIcon_->hide();
    qApp->quit();
}

bool MainWindow::savePendingChanges()
{
    if (!commitHomeNote()) return false;
    for (auto *workspace : findChildren<ContentWorkspace *>()) {
        if (!workspace->closeAll()) return false;
    }
    return true;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (closeToTray_ && trayIcon_ && trayIcon_->isVisible() && !allowQuit_) {
        event->ignore();
        if (!commitHomeNote()) return;
        auto *workspace = qobject_cast<ContentWorkspace *>(pageStack_->currentWidget());
        if (workspace && !workspace->confirmLeaveCurrent()) return;
        hide();
        return;
    }

    if (!allowQuit_ && !savePendingChanges()) {
        event->ignore();
        return;
    }
    event->accept();
}
