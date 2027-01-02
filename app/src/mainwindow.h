#pragma once

#include <QMainWindow>
#include <functional>
#include <optional>

#include "data/appdatabase.h"
#include "platform/autostart.h"
#include "workspacepage.h"

class QAction;
class ContentWorkspace;
class ClipboardPage;
class ClipboardMonitor;
class AutomationPage;
class AutomationService;
class GitHubDeviceAuth;
class ToolLibrary;
class UpdateChecker;
class ProjectsPage;
class DesktopNotificationService;
class QuickClipboard;
class ScreenOcr;
class GlobalShortcut;
class HomePage;
class ImageMaintenance;
class NavigationSidebar;
class QCloseEvent;
class QFrame;
class QLabel;
class QNetworkAccessManager;
class QPushButton;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;
class SkinLibrary;
class SettingsPage;
class WorkspaceBackground;
class WorkspaceBackup;
class WorkspaceNavigator;
class WorkspaceRepository;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    enum class StartMode { Home, Tray, Preload };
    explicit MainWindow(QWidget *parent = nullptr, std::unique_ptr<AutoStart> autoStart = nullptr,
                        QNetworkAccessManager *skinNetwork = nullptr,
                        std::function<std::optional<bool>()> readBatteryPower = {},
                        StartMode mode = StartMode::Preload);
    ~MainWindow() override;
    bool ready() const { return database_.isOpen(); }
    bool mainWindowVisible() const;
    bool lightweight() const { return ready() && !pageStack_; }
    std::shared_ptr<WorkspaceBackup> pendingRestore() const { return pendingRestore_; }
    void showMainWindow();
    void setVisible(bool visible) override;
    bool showHome(QString *errorMessage = nullptr);
    WorkspacePage currentPage() const;
    WorkspaceNavigator &workspaceNavigator();
    WorkspaceRepository workspaceRepository() const;
    bool startupInProgress() const { return startupInProgress_; }

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif

private:
    void toggleMainWindow();
    void presentWindow();
    bool savePendingChanges();
    void ensureWorkspace(bool preload = false);
    void ensurePage(WorkspacePage page);
    void prepareNativeWindow();
    void clearWorkspace();
    void releaseIdlePages();
    void releaseCaches();
    void releaseHiddenWorkspace();
    void buildUi();
    void buildNavigation();
    void applyAppearance(const QString &palette, const QString &layout);
    void updateBackground();
    void refreshBatteryPower();
    void openSkinManager(QWidget *source);
    void buildTray();
    void setupClipboard();
    QuickClipboard &quickClipboard();
    void finishClipboardUse(QWidget *source, bool paste, quint32 sequence);
    bool switchToPage(WorkspacePage page, bool confirmLeave = true, QString *errorMessage = nullptr);
    bool commitHomeNote(QString *errorMessage = nullptr);
    void toggleSidebar();
    void updateSidebarAppearance(bool collapsed, bool animated = false);
    void quitApplication();
    void installUpdate();
    void transferWorkspace(bool restore);
    std::shared_ptr<WorkspaceBackup> pendingRestore_;
    void setAvailableUpdate(const QString &tag);
    void openUpdatesPage();
    void setStartupInProgress(bool active);

    void scheduleMaintenance();
    void ensureToolLibrary();
    bool maintenanceScheduled_ = false;
    AppDatabase database_;
    // These services outlive the widget tree, including in tray-only startup.
    ClipboardMonitor *clipboardMonitor_ = nullptr;
    AutomationService *automationService_ = nullptr;
    QNetworkAccessManager *toolNetwork_ = nullptr;
    GitHubDeviceAuth *githubAuth_ = nullptr;
    ToolLibrary *toolLibrary_ = nullptr;
    UpdateChecker *updateChecker_ = nullptr;
    QTimer *releaseTimer_ = nullptr;
    QTimer *pickerReleaseTimer_ = nullptr;
    bool pasteOnUse_ = false;
    std::array<QWidget *, WorkspacePageOrder.size()> modules_{};
    QByteArray resumeGeometry_;
#ifdef Q_OS_WIN
    struct RestorePlacement {
        QRect frame;
        QRect workArea;
        qreal scale;
    };
    std::optional<RestorePlacement> resumePlacement_;
#endif
    WorkspacePage resumePage_ = WorkspacePage::Home;
    int resumeProject_ = 0;
    int resumeTool_ = 0;
    int settingsScroll_ = 0;
    QString projectSearch_;
    QString clipboardSearch_;
    QString availableUpdate_;
    ProjectsPage *projectsPage_ = nullptr;
    AutomationPage *automationPage_ = nullptr;
    ClipboardPage *clipboardPage_ = nullptr;
    std::unique_ptr<ImageMaintenance> imageMaintenance_;
    std::unique_ptr<AutoStart> autoStart_;
    NavigationSidebar *sidebar_ = nullptr;
    WorkspaceBackground *background_ = nullptr;
    std::function<std::optional<bool>()> readBatteryPower_;
    bool onBattery_ = false;
    bool backgroundEnabled_ = true;
    SkinLibrary *skinLibrary_ = nullptr;
    GlobalShortcut *globalShortcut_ = nullptr;
    GlobalShortcut *ocrShortcut_ = nullptr;
    GlobalShortcut *clipboardShortcut_ = nullptr;
    ScreenOcr *screenOcr_ = nullptr;
    QTimer *ocrCaptureTimer_ = nullptr;
    std::unique_ptr<QuickClipboard> quickClipboard_;
    QPushButton *sidebarToggleButton_ = nullptr;
    QPushButton *replayButton_ = nullptr;
    HomePage *homePage_ = nullptr;
    std::unique_ptr<WorkspaceNavigator> navigator_;
    QStackedWidget *pageStack_ = nullptr;
    ContentWorkspace *settingsWorkspace_ = nullptr;
    SettingsPage *settingsPage_ = nullptr;
    QSystemTrayIcon *trayIcon_ = nullptr;
    std::unique_ptr<DesktopNotificationService> desktopNotifications_;
    QAction *updateAction_ = nullptr;
    QList<QPushButton *> navigationButtons_;
    bool closeToTray_ = true;
    bool allowQuit_ = false;
    bool startupInProgress_ = false;

    friend class StartupCoordinator;
};
