#include "settingspage.h"
#include "data/appdatabase.h"
#include "platform/autostart.h"
#include "platform/globalshortcut.h"
#include "ui/theme.h"
#include "ui/settingsform.h"
#include "ui/skinlibrary.h"
#include "widgets/shortcutsettings.h"
#include "update/updatewidget.h"
#include <QComboBox>
#include <QDesktopServices>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QUrl>

using namespace Preferences;

UiMotion::Preference Preferences::motionPreference(const QString &value)
{
    return value == DisabledMotion ? UiMotion::Preference::Off : UiMotion::Preference::FollowSystem;
}

namespace {

constexpr int MaxSkinLabelWidth = 220;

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

SettingsPage::SettingsPage(AppDatabase &database, AutoStart &autoStart, SkinLibrary *skins,
                           QList<GlobalShortcut *> shortcuts, bool background, bool closeToTray, QWidget *parent,
                           UpdateChecker *checker)
    : QScrollArea(parent), database_(database), autoStart_(autoStart), skinLibrary_(skins),
      backgroundEnabled_(background), closeToTray_(closeToTray)
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("settingsPage"));
    auto *pageLayout = new QVBoxLayout(page);
    UiTheme::setLayoutMetrics(pageLayout, {30, 24, 30, 22}, 18);
    pageLayout->addWidget(makeAppearanceSection(page));
    pageLayout->addWidget(makeRuntimeSection(page, shortcuts));
    pageLayout->addWidget(makeBackupSection(page));

    updateWidget_ = new UpdateWidget(page, checker);
    updateWidget_->setAccessibleName(QStringLiteral("版本与更新"));
    updateWidget_->setFocusPolicy(Qt::ClickFocus);
    UiTheme::setSurface(updateWidget_, "content");
    UiTheme::setLayoutMetrics(updateWidget_->layout(), {0, 0, 0, 0}, 12);
    pageLayout->addWidget(updateWidget_);
    pageLayout->addStretch();

    setObjectName(QStringLiteral("settingsScroll"));
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setWidget(page);
}

void SettingsPage::setOnBattery(bool onBattery)
{
    backgroundPowerHint_->setVisible(onBattery && backgroundEnabled_);
}

void SettingsPage::focusUpdates()
{
    updateWidget_->setFocus();
    verticalScrollBar()->setValue(updateWidget_->mapTo(widget(), QPoint()).y());
}

QFrame *SettingsPage::makeBackupSection(QWidget *parent)
{
    auto *section = makeSection(parent);
    auto *body = new QVBoxLayout(section);
    UiTheme::setLayoutMetrics(body, {0, 0, 0, 20}, 12);
    auto *title = new QLabel(QStringLiteral("备份与恢复"), section);
    title->setObjectName(QStringLiteral("cardTitle"));
    auto *row = new QHBoxLayout;
    row->addWidget(title);
    row->addStretch();
    auto *backup = new QPushButton(QStringLiteral("完整备份…"), section);
    auto *restore = new QPushButton(QStringLiteral("从备份恢复…"), section);
    backup->setObjectName("backupWorkspace");
    restore->setObjectName("restoreWorkspace");
    UiTheme::setRole(backup, "primary");
    row->addWidget(backup);
    row->addWidget(restore);
    body->addLayout(row);
    auto *hint = new QLabel(QStringLiteral("仅备份已保存的记录、插图、剪贴板、偏好、主题和本地工具状态。请先保存草稿。备份未加密，请妥善保管。"), section);
    hint->setWordWrap(true);
    UiTheme::setRole(hint, "muted");
    body->addWidget(hint);
    connect(backup, &QPushButton::clicked, this, &SettingsPage::backupRequested);
    connect(restore, &QPushButton::clicked, this, &SettingsPage::restoreRequested);
    return section;
}

QFrame *SettingsPage::makeAppearanceSection(QWidget *parent)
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
        emit previewRequested();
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
        emit appearanceChanged(UiTheme::paletteId(), id);
    });
    SettingsForm::addRow(*options, 2, QStringLiteral("界面动效"), motion);
    SettingsForm::addRow(*options, 3, QStringLiteral("皮肤背景"), background);
    options->setAlignment(background, Qt::AlignRight);
    backgroundPowerHint_ = new QLabel(QStringLiteral("正在使用电池，接通电源后恢复背景。"), choices);
    backgroundPowerHint_->setObjectName(QStringLiteral("backgroundPowerHint"));
    backgroundPowerHint_->setWordWrap(true);
    UiTheme::setRole(backgroundPowerHint_, "muted");
    options->addWidget(backgroundPowerHint_, 4, SettingsForm::LabelColumn, 1, SettingsForm::ColumnCount);
    backgroundPowerHint_->hide();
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
        emit backgroundChanged(enabled);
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
    connect(manage, &QPushButton::clicked, this, [this, manage] { emit manageSkinsRequested(manage); });

    connect(skinLibrary_, &SkinLibrary::installedChanged, section, [this, palette] {
        const auto installed = skinLibrary_->installedThemes();
        UiTheme::setInstalledThemes(installed);
        emit appearanceChanged(UiTheme::paletteId(), UiTheme::layoutId());
        fillPaletteChoices(palette, installed);
    });
    return section;
}

bool SettingsPage::selectPalette(const QString &id, QString *error)
{
    if (id == UiTheme::paletteId()) return true;
    if (!database_.setSetting(PaletteSetting, id, error)) return false;
    emit appearanceChanged(id, UiTheme::layoutId());
    syncPaletteChoice(paletteChoice_);
    return true;
}

QFrame *SettingsPage::makeRuntimeSection(QWidget *parent, const QList<GlobalShortcut *> &bindings)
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
        autoStart_.setEnabled(enabled, &error);
        refreshAutoStartSettings(error);
    });
    connect(systemStartupButton_, &QPushButton::clicked, this, [this] {
        if (!QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:startupapps"))))
            refreshAutoStartSettings(QStringLiteral("无法打开系统设置，请手动进入 Windows 设置 → 应用 → 启动。"));
    });
    refreshAutoStartSettings();

    auto *trayToggle = SettingsForm::makeToggle(section, QStringLiteral("closeToTrayEnabled"), closeToTray_);
    trayToggle->setToolTip(QStringLiteral("关闭后自动释放空闲界面，保留快捷键和后台任务。打开的内容页会保留。"));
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
        emit closeToTrayChanged(enabled);
        trayStatus->clear();
        trayStatus->hide();
    });
    auto *shortcuts = new QVBoxLayout;
    UiTheme::setLayoutMetrics(shortcuts, {0, 4, 0, 0}, 8);
    for (auto *shortcut : bindings)
        shortcuts->addWidget(new ShortcutSettings(*shortcut, database_, section));
    body->addLayout(shortcuts);
    return section;
}

void SettingsPage::refreshAutoStartSettings(const QString &error)
{
    if (!autoStartToggle_) return;
    const auto state = autoStart_.state();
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
