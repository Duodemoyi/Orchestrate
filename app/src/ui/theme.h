#pragma once

#include <QColor>
#include <QIcon>
#include <QImage>
#include <QList>
#include <QMargins>
#include <QString>

class QAbstractItemModel;
class QApplication;
class QComboBox;
class QLayout;
class QModelIndex;
class QWidget;
struct SkinCatalogEntry;
struct SkinTheme;
struct SkinBackground;

namespace UiTheme {
struct LaunchArtwork {
    QImage emblem;
    QImage backdrop;
    QColor background;
    QColor text;
    bool fadeOnly = false;
    QString animationPath;
    QString videoPath;
    // Built-in artwork is decoded only for the lifetime of a splash.
    QString firstFramePath;
    QString stillFramePath;
};
const LaunchArtwork &launchArtwork();
QColor readableOnBackground(const QColor &preferred);

// Shared by the stylesheet, custom drag/image painting and status badges.
extern const QColor &Background;
extern const QColor &Sidebar;
extern const QColor &Header;
extern const QColor &IndexSurface;
extern const QColor &Surface;
extern const QColor &Text;
extern const QColor &Muted;
extern const QColor &Border;
extern const QColor &ControlBorder;
extern const QColor &Accent;
extern const QColor &Selection;
extern const QColor &SelectionText;
extern const QColor &Hover;
extern const QColor &Focus;
extern const QColor &Success;
extern const QColor &SuccessBackground;
extern const QColor &Warning;
extern const QColor &Danger;
extern const QColor &DangerBackground;
extern const QColor &Disabled;
extern const QColor &GraphSecondary;
extern const QColor &GraphTertiary;

QString paletteId();
QString layoutId();
bool isCompact();
void setInstalledThemes(const QList<SkinTheme> &themes);
QList<SkinTheme> installedThemes();
QString sidebarImagePath();
const SkinBackground &workspaceBackground();
void apply(QApplication &app, const QString &paletteId, const QString &layoutId);
void install(QApplication &app);
QIcon icon(const QString &name);
QIcon navigationIcon(const QString &name);
QIcon accentIcon(const QString &name);
const SkinCatalogEntry &defaultPalette();
const QList<SkinCatalogEntry> &builtInPalettes();
QIcon paletteSwatch(const QString &id);
QIcon previewSwatch(const QStringList &colors);
QWidget *createAppearancePreview(QWidget *parent);
void styleAppearanceChoice(QComboBox *choice);
void setRole(QWidget *widget, const char *role);
void setSurface(QWidget *widget, const char *surface);
void setLayoutMetrics(QLayout *layout, const QMargins &margins, int spacing = -1);
void setItemForeground(QAbstractItemModel *model, const QModelIndex &index, const char *colorToken);
}
