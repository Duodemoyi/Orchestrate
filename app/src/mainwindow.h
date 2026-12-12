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
class DesktopNotificationService;
class QuickClipboard;
class ScreenOcr;
class GlobalShortcut;
class HomePage;
class NavigationSidebar;
class QCloseEvent;
class QComboBox;
class QFrame;
class QLabel;
class QNetworkAccessManager;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;
class SkinLibrary;
class UpdateWidget;
class WorkspaceBackground;
class WorkspaceNavigator;
class WorkspaceRepository;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr, std::unique_ptr<AutoStart> autoStart = nullptr,
                        QNetworkAccessManager *skinNetwork = nullptr,
                        std::function<std::optional<bool>()> readBatteryPower = {});
    ~MainWindow() override;
    bool ready() const { return database_.isOpen(); }
    bool mainWindowVisible() const;
    void showMainWindow();
    bool showHome(QString *errorMessage = nullptr);
    WorkspacePage currentPage() const;
    WorkspaceNavigator &workspaceNavigator() const { return *navigator_; }
    WorkspaceRepository workspaceRepository() const;
    bool startupInProgress() const { return startupInProgress_; }

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif

private:
    void toggleMainWindow();
    void presentWindow();
    bool savePendingChanges();
    void buildUi();
    void buildNavigation();
    QScrollArea *makeSettingsPage();
    QFrame *makeAppearanceSection(QWidget *parent);
    QFrame *makeRuntimeSection(QWidget *parent);
    void applyAppearance(const QString &palette, const QString &layout);
    void updateBackground();
    void refreshBatteryPower();
    bool selectPalette(const QString &id, QString *error);
    void openSkinManager(QWidget *source);
    void buildTray();
    QuickClipboard &quickClipboard(ClipboardPage *page);
    void finishClipboardUse(QWidget *source, ClipboardPage *page, bool paste, quint32 sequence);
    bool switchToPage(WorkspacePage page, bool confirmLeave = true, QString *errorMessage = nullptr);
    bool commitHomeNote(QString *errorMessage = nullptr);
    void toggleSidebar();
    void updateSidebarAppearance(bool collapsed, bool animated = false);
    void quitApplication();
    void installUpdate();
    void refreshAutoStartSettings(const QString &error = QString());
    void setAvailableUpdate(const QString &tag);
    void openUpdatesPage();
    void setStartupInProgress(bool active);

    AppDatabase database_;
    std::unique_ptr<AutoStart> autoStart_;
    QPushButton *autoStartToggle_ = nullptr;
    QLabel *autoStartStatus_ = nullptr;
    QPushButton *systemStartupButton_ = nullptr;
    NavigationSidebar *sidebar_ = nullptr;
    WorkspaceBackground *background_ = nullptr;
    std::function<std::optional<bool>()> readBatteryPower_;
    bool onBattery_ = false;
    bool backgroundEnabled_ = true;
    QLabel *backgroundPowerHint_ = nullptr;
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
    QScrollArea *settingsScroll_ = nullptr;
    QComboBox *paletteChoice_ = nullptr;
    UpdateWidget *updateWidget_ = nullptr;
    QSystemTrayIcon *trayIcon_ = nullptr;
    std::unique_ptr<DesktopNotificationService> desktopNotifications_;
    QAction *updateAction_ = nullptr;
    QList<QPushButton *> navigationButtons_;
    bool closeToTray_ = true;
    bool allowQuit_ = false;
    bool startupInProgress_ = false;

    friend class StartupCoordinator;
};
