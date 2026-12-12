#include "ui/theme.h"
#include "mainwindow.h"
#include "startupcoordinator.h"
#include "version.h"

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
#include "ui/settingsform.h"
#include "ui/skinlibrary.h"
#include "ui/skinmanagerdialog.h"
#include "ui/workspacebackground.h"
#include "widgets/recordimagestore.h"
#include "widgets/shortcutsettings.h"
#include "update/updatewidget.h"
#include "workspacenavigator.h"
#include "data/workspacerepository.h"

#include <QAction>
#include <QPixmap>
#include <QApplication>
#include <QComboBox>
#include <QCloseEvent>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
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
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


namespace {

constexpr int MaxSkinLabelWidth = 220;

const QString PaletteSetting = QStringLiteral("appearance_palette");
const QString LayoutSetting = QStringLiteral("appearance_layout");
const QString MotionSetting = QStringLiteral("appearance_motion");
const QString BackgroundSetting = QStringLiteral("appearance_background");
const QString CloseToTraySetting = QStringLiteral("close_to_tray");
const QString SkinManagerKey = QStringLiteral("skin-library");
const QString SystemMotion = QStringLiteral("system");
const QString DisabledMotion = QStringLiteral("off");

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

UiMotion::Preference motionPreference(const QString &value)
{
    return value == DisabledMotion ? UiMotion::Preference::Off : UiMotion::Preference::FollowSystem;
}

QString currentMotionValue()
{
    return UiMotion::instance().preference() == UiMotion::Preference::Off ? DisabledMotion : SystemMotion;
}

QFrame *makeSection(QWidget *parent)
{
    auto *card = new QFrame(parent);
    UiTheme::setSurface(card, "section");
    return card;
}

void syncPaletteChoice(QComboBox *choice)
{
    const QSignalBlocker blocker(choice);
    choice->setCurrentIndex(choice->findData(UiTheme::paletteId()));
    choice->setToolTip(choice->currentData(Qt::ToolTipRole).toString());
}

void fillPaletteChoices(QComboBox *choice, const QList<SkinTheme> &installed)
{
    const QSignalBlocker blocker(choice);
    choice->clear();
    for (const auto &palette : UiTheme::builtInPalettes())
        choice->addItem(UiTheme::paletteSwatch(palette.id), palette.name, palette.id);
    for (const SkinTheme &skin : installed) {
        const QString label = choice->fontMetrics().elidedText(skin.name, Qt::ElideRight, MaxSkinLabelWidth);
        choice->addItem(UiTheme::paletteSwatch(skin.id), label, skin.id);
        const int row = choice->count() - 1;
        choice->setItemData(row, QStringLiteral("<qt>%1</qt>").arg(skin.name.toHtmlEscaped()), Qt::ToolTipRole);
        choice->setItemData(row, skin.name, Qt::AccessibleTextRole);
    }
    syncPaletteChoice(choice);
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
        setCentralWidget(message);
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
    backgroundPowerHint_ = nullptr;
    sidebar_ = nullptr;
    pageStack_ = nullptr;
    settingsWorkspace_ = nullptr;
    settingsScroll_ = nullptr;
    paletteChoice_ = nullptr;
    updateWidget_ = nullptr;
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

QFrame *MainWindow::makeAppearanceSection(QWidget *parent)
{
    auto *section = makeSection(parent);
    section->setObjectName(QStringLiteral("settingsAppearanceSection"));
    auto *body = new QVBoxLayout(section);
    UiTheme::setLayoutMetrics(body, {0, 0, 0, 20}, 12);
    auto *heading = new QHBoxLayout;
    UiTheme::setLayoutMetrics(heading, {0, 0, 0, 0}, 16);
    auto *title = new QLabel(QStringLiteral("风格与布局"), section);
    title->setObjectName(QStringLiteral("cardTitle"));
    heading->addWidget(title);
    auto *manage = new QPushButton(UiTheme::icon(QStringLiteral("theme-library")), QStringLiteral("浏览主题库"), section);
    manage->setObjectName(QStringLiteral("manageSkinsButton"));
    UiTheme::setRole(manage, "primary");
    manage->setIconSize(QSize(20, 20));
    manage->setCursor(Qt::PointingHandCursor);
    heading->addWidget(manage);
    auto *previewNotice = new QPushButton(QStringLiteral("预览任务提醒"), section);
    previewNotice->setObjectName(QStringLiteral("previewTaskNotification"));
    previewNotice->setCursor(Qt::PointingHandCursor);
    UiTheme::setRole(previewNotice, "quiet");
    heading->addWidget(previewNotice);
    connect(previewNotice, &QPushButton::clicked, this, [this] {
        if (desktopNotifications_) desktopNotifications_->preview();
    });
    heading->addStretch();
    body->addLayout(heading);
    auto *samplesAndChoices = new QHBoxLayout;
    UiTheme::setLayoutMetrics(samplesAndChoices, {0, 0, 0, 0}, 28);
    samplesAndChoices->addWidget(UiTheme::createAppearancePreview(section), 3, Qt::AlignTop);
    auto *choices = new QWidget(section);
    choices->setMaximumWidth(400);
    auto *options = new QGridLayout(choices);
    SettingsForm::configure(*options, SettingsForm::ControlColumn);
    options->setVerticalSpacing(12);
    samplesAndChoices->addWidget(choices, 2, Qt::AlignVCenter);
    body->addLayout(samplesAndChoices);

    auto *palette = new QComboBox(choices);
    paletteChoice_ = palette;
    palette->setObjectName(QStringLiteral("appearancePalette"));
    auto *layout = new QComboBox(choices);
    layout->setObjectName(QStringLiteral("appearanceLayout"));
    layout->addItem(UiTheme::icon("layout-standard"), QStringLiteral("标准"), QStringLiteral("standard"));
    layout->addItem(UiTheme::icon("layout-compact"), QStringLiteral("紧凑"), QStringLiteral("compact"));
    auto *motion = new QComboBox(choices);
    motion->setObjectName(QStringLiteral("appearanceMotion"));
    motion->addItem(QStringLiteral("跟随系统"), SystemMotion);
    motion->addItem(QStringLiteral("关闭"), DisabledMotion);
    motion->setCurrentIndex(motion->findData(currentMotionValue()));

    auto *background = SettingsForm::makeToggle(choices, QStringLiteral("appearanceBackground"), backgroundEnabled_);
    background->setToolTip(QStringLiteral("使用电池时自动关闭背景，接通电源后恢复。"));
    background->setAccessibleDescription(background->toolTip());
    for (auto *choice : {palette, layout, motion}) {
        UiTheme::styleAppearanceChoice(choice);
        choice->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        choice->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }
    layout->setCurrentIndex(layout->findData(UiTheme::layoutId()));
    SettingsForm::addRow(*options, 0, QStringLiteral("风格"), palette);
    SettingsForm::addRow(*options, 1, QStringLiteral("布局"), layout);
    connect(palette, &QComboBox::currentIndexChanged, this, [this, palette](int index) {
        if (index < 0) return;
        QString error;
        if (!selectPalette(palette->currentData().toString(), &error)) {
            syncPaletteChoice(palette);
            QMessageBox::warning(this, QStringLiteral("无法保存外观设置"), error);
        }
    });
    connect(layout, &QComboBox::currentIndexChanged, this, [this, layout](int index) {
        if (index < 0) return;
        const QString id = layout->currentData().toString();
        QString error;
        if (!database_.setSetting(LayoutSetting, id, &error)) {
            const QSignalBlocker blocker(layout);
            layout->setCurrentIndex(layout->findData(UiTheme::layoutId()));
            QMessageBox::warning(this, QStringLiteral("无法保存外观设置"), error);
            return;
        }
        applyAppearance(UiTheme::paletteId(), id);
    });
    SettingsForm::addRow(*options, 2, QStringLiteral("界面动效"), motion);
    SettingsForm::addRow(*options, 3, QStringLiteral("皮肤背景"), background);
    options->setAlignment(background, Qt::AlignRight);
    backgroundPowerHint_ = new QLabel(QStringLiteral("正在使用电池，接通电源后恢复背景。"), choices);
    backgroundPowerHint_->setObjectName(QStringLiteral("backgroundPowerHint"));
    backgroundPowerHint_->setWordWrap(true);
    UiTheme::setRole(backgroundPowerHint_, "muted");
    options->addWidget(backgroundPowerHint_, 4, SettingsForm::LabelColumn, 1, SettingsForm::ColumnCount);
    backgroundPowerHint_->setVisible(onBattery_ && backgroundEnabled_);
    auto *motionStatus = SettingsForm::addStatus(*options, 5, QStringLiteral("appearanceMotionStatus"), choices);
    connect(background, &QPushButton::toggled, this, [this, background, motionStatus](bool enabled) {
        QString error;
        if (!database_.setSetting(BackgroundSetting, enabled ? QStringLiteral("on") : QStringLiteral("off"), &error)) {
            SettingsForm::setToggleValue(*background, backgroundEnabled_);
            motionStatus->setText(QStringLiteral("无法保存皮肤背景设置，请检查数据目录的写入权限后重试。"));
            motionStatus->show();
            return;
        }
        backgroundEnabled_ = enabled;
        updateBackground();
        motionStatus->hide();
    });
    connect(motion, &QComboBox::currentIndexChanged, this, [this, motion, motionStatus](int index) {
        if (index < 0) return;
        const QString value = motion->currentData().toString();
        QString error;
        if (!database_.setSetting(MotionSetting, value, &error)) {
            const QSignalBlocker blocker(motion);
            motion->setCurrentIndex(motion->findData(currentMotionValue()));
            motionStatus->setText(QStringLiteral("无法保存界面动效设置，请检查数据目录的写入权限后重试。"));
            motionStatus->show();
            qWarning().noquote() << QStringLiteral("保存界面动效设置失败") << error;
            return;
        }
        UiMotion::instance().setPreference(motionPreference(value));
        motionStatus->clear();
        motionStatus->hide();
    });
    palette->ensurePolished();
    fillPaletteChoices(palette, UiTheme::installedThemes());

    QWidget::setTabOrder(manage, previewNotice);
    QWidget::setTabOrder(previewNotice, palette);
    QWidget::setTabOrder(palette, layout);
    QWidget::setTabOrder(layout, motion);
    QWidget::setTabOrder(motion, background);
    connect(manage, &QPushButton::clicked, this, [this, manage] { openSkinManager(manage); });

    connect(skinLibrary_, &SkinLibrary::installedChanged, section, [this, palette] {
        const auto installed = skinLibrary_->installedThemes();
        UiTheme::setInstalledThemes(installed);
        applyAppearance(UiTheme::paletteId(), UiTheme::layoutId());
        fillPaletteChoices(palette, installed);
    });
    return section;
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
    if (backgroundPowerHint_) backgroundPowerHint_->setVisible(onBattery_ && backgroundEnabled_);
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
    const auto activate = [this](const QString &id, QString *error) { return selectPalette(id, error); };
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

bool MainWindow::selectPalette(const QString &id, QString *error)
{
    if (id == UiTheme::paletteId()) return true;
    if (!database_.setSetting(PaletteSetting, id, error)) return false;
    applyAppearance(id, UiTheme::layoutId());
    syncPaletteChoice(paletteChoice_);
    return true;
}

QFrame *MainWindow::makeRuntimeSection(QWidget *parent)
{
    auto *section = makeSection(parent);
    section->setObjectName(QStringLiteral("settingsRuntimeSection"));
    auto *body = new QVBoxLayout(section);
    UiTheme::setLayoutMetrics(body, {0, 0, 0, 20}, 12);
    auto *title = new QLabel(QStringLiteral("运行与托盘"), section);
    title->setObjectName(QStringLiteral("cardTitle"));
    body->addWidget(title);

    auto *options = new QGridLayout;
    SettingsForm::configure(*options);
    body->addLayout(options);
    autoStartToggle_ = SettingsForm::makeToggle(section, QStringLiteral("autoStartEnabled"), false);
    SettingsForm::addRow(*options, 0, QStringLiteral("开机自动启动"), autoStartToggle_);
    autoStartStatus_ = SettingsForm::addStatus(*options, 1, QStringLiteral("autoStartStatus"), section);
    systemStartupButton_ = new QPushButton(QStringLiteral("打开 Windows 启动应用设置"), section);
    systemStartupButton_->setObjectName(QStringLiteral("openWindowsStartupSettings"));
    options->addWidget(systemStartupButton_, 2, SettingsForm::LabelColumn, 1, SettingsForm::ColumnCount, Qt::AlignLeft);
    connect(autoStartToggle_, &QPushButton::toggled, this, [this](bool enabled) {
        QString error;
        autoStart_->setEnabled(enabled, &error);
        refreshAutoStartSettings(error);
    });
    connect(systemStartupButton_, &QPushButton::clicked, this, [this] {
        if (!QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:startupapps"))))
            refreshAutoStartSettings(QStringLiteral("无法打开系统设置，请手动进入 Windows 设置 → 应用 → 启动。"));
    });
    refreshAutoStartSettings();

    auto *trayToggle = SettingsForm::makeToggle(section, QStringLiteral("closeToTrayEnabled"), closeToTray_);
    SettingsForm::addRow(*options, 3, QStringLiteral("关闭窗口时驻留托盘"), trayToggle);
    auto *trayStatus = SettingsForm::addStatus(*options, 4, QStringLiteral("closeToTrayStatus"), section);
    connect(trayToggle, &QPushButton::toggled, this, [this, trayToggle, trayStatus](bool enabled) {
        QString error;
        if (!database_.setSetting(CloseToTraySetting, enabled ? QStringLiteral("true") : QStringLiteral("false"), &error)) {
            SettingsForm::setToggleValue(*trayToggle, closeToTray_);
            trayStatus->setText(QStringLiteral("无法保存托盘设置。\n") + error);
            trayStatus->show();
            return;
        }
        closeToTray_ = enabled;
        trayStatus->clear();
        trayStatus->hide();
    });
    auto *shortcuts = new QVBoxLayout;
    UiTheme::setLayoutMetrics(shortcuts, {0, 4, 0, 0}, 8);
    shortcuts->addWidget(new ShortcutSettings(*globalShortcut_, database_, section));
    shortcuts->addWidget(new ShortcutSettings(*ocrShortcut_, database_, section));
    shortcuts->addWidget(new ShortcutSettings(*clipboardShortcut_, database_, section));
    body->addLayout(shortcuts);
    return section;
}

QScrollArea *MainWindow::makeSettingsPage()
{
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("settingsPage"));
    auto *pageLayout = new QVBoxLayout(page);
    UiTheme::setLayoutMetrics(pageLayout, {30, 24, 30, 22}, 18);
    pageLayout->addWidget(makeAppearanceSection(page));
    pageLayout->addWidget(makeRuntimeSection(page));

    updateWidget_ = new UpdateWidget(page);
    updateWidget_->setAccessibleName(QStringLiteral("版本与更新"));
    updateWidget_->setFocusPolicy(Qt::ClickFocus);
    UiTheme::setSurface(updateWidget_, "content");
    UiTheme::setLayoutMetrics(updateWidget_->layout(), {0, 0, 0, 0}, 12);
    connect(updateWidget_, &UpdateWidget::installRequested, this, &MainWindow::installUpdate);
    connect(updateWidget_, &UpdateWidget::updateAvailableChanged, this, &MainWindow::setAvailableUpdate);
    connect(updateWidget_, &UpdateWidget::updateNotificationRequested, this, [this](const QString &tag) {
        if (trayIcon_ && trayIcon_->isVisible() && QSystemTrayIcon::supportsMessages())
            trayIcon_->showMessage(QStringLiteral("%1 有新版本").arg(QApplication::applicationDisplayName()),
                QStringLiteral("%1 已发布。打开“设置 → 版本与更新”查看说明并下载。").arg(tag),
                QSystemTrayIcon::Information, 8000);
    });
    pageLayout->addWidget(updateWidget_);
    pageLayout->addStretch();

    auto *scroll = new QScrollArea(pageStack_);
    scroll->setObjectName(QStringLiteral("settingsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(page);
    return scroll;
}

void MainWindow::buildTray()
{
    const QString appName = QApplication::applicationDisplayName();
    trayIcon_ = new QSystemTrayIcon(QApplication::windowIcon(), this);
    desktopNotifications_ = std::make_unique<DesktopNotificationService>(this);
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

        settingsScroll_ = makeSettingsPage();
        settingsWorkspace_ = addWorkspace(settingsScroll_, WorkspacePage::Settings);
        settingsWorkspace_->setObjectName(QStringLiteral("settingsWorkspace"));

        navigator_ = std::make_unique<WorkspaceNavigator>(
            &database_, projectsPage, automationPage,
            [this](WorkspacePage target, QString *error) { return switchToPage(target, true, error); });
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
        updateWidget_->startAutomaticChecks();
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
    if (page == WorkspacePage::Settings) refreshAutoStartSettings();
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
        updateWidget_->setFocus();
        const int top = updateWidget_->mapTo(settingsScroll_->widget(), QPoint()).y();
        settingsScroll_->verticalScrollBar()->setValue(top);
    });
}

void MainWindow::refreshAutoStartSettings(const QString &error)
{
    if (!autoStartToggle_) return;
    const auto state = autoStart_->state();
    SettingsForm::setToggleValue(*autoStartToggle_, state.enabled);
    autoStartToggle_->setEnabled(state.error.isEmpty());
    systemStartupButton_->setVisible(state.disabledByWindows);
    QStringList notices;
    if (!error.isEmpty()) notices.append(error);
    if (!state.error.isEmpty() && state.error != error) notices.append(state.error);
    if (!state.message.isEmpty()) notices.append(state.message);
    UiTheme::setRole(autoStartStatus_, error.isEmpty() && state.error.isEmpty() ? "warning" : "error");
    autoStartStatus_->setText(notices.join(QLatin1Char('\n')));
    autoStartStatus_->setVisible(!notices.isEmpty());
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
    if (!updateWidget_->startInstaller(&error)) {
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
