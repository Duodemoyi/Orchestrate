#pragma once
#include "ui/motion.h"
#include <QScrollArea>

class AppDatabase;
class AutoStart;
class GlobalShortcut;
class SkinLibrary;
class UpdateWidget;
class UpdateChecker;
class QComboBox;
class QLabel;
class QPushButton;

namespace Preferences {
inline const QString PaletteSetting = QStringLiteral("appearance_palette");
inline const QString LayoutSetting = QStringLiteral("appearance_layout");
inline const QString MotionSetting = QStringLiteral("appearance_motion");
inline const QString BackgroundSetting = QStringLiteral("appearance_background");
inline const QString CloseToTraySetting = QStringLiteral("close_to_tray");
inline const QString SystemMotion = QStringLiteral("system");
inline const QString DisabledMotion = QStringLiteral("off");
UiMotion::Preference motionPreference(const QString &value);
}

class SettingsPage final : public QScrollArea
{
    Q_OBJECT
public:
    SettingsPage(AppDatabase &database, AutoStart &autoStart, SkinLibrary *skins,
                 QList<GlobalShortcut *> shortcuts, bool background, bool closeToTray, QWidget *parent,
                 UpdateChecker *checker = nullptr);
    UpdateWidget *updates() const { return updateWidget_; }
    void focusUpdates();
    void refreshAutoStartSettings(const QString &error = {});
    bool selectPalette(const QString &id, QString *error);
    void setOnBattery(bool onBattery);

signals:
    void appearanceChanged(const QString &palette, const QString &layout);
    void backgroundChanged(bool enabled);
    void closeToTrayChanged(bool enabled);
    void manageSkinsRequested(QWidget *source);
    void previewRequested();
    void backupRequested();
    void restoreRequested();

private:
    QFrame *makeAppearanceSection(QWidget *parent);
    QFrame *makeRuntimeSection(QWidget *parent, const QList<GlobalShortcut *> &shortcuts);
    QFrame *makeBackupSection(QWidget *parent);

    AppDatabase &database_;
    AutoStart &autoStart_;
    SkinLibrary *skinLibrary_;
    bool backgroundEnabled_;
    bool closeToTray_;
    QLabel *backgroundPowerHint_ = nullptr;
    QComboBox *paletteChoice_ = nullptr;
    QPushButton *autoStartToggle_ = nullptr;
    QLabel *autoStartStatus_ = nullptr;
    QPushButton *systemStartupButton_ = nullptr;
    UpdateWidget *updateWidget_ = nullptr;
};
