#pragma once

#include "data/appdatabase.h"
#include <QCache>
#include <QDialog>
#include <QFuture>
#include <QIcon>
#include <QImage>
#include <QSize>

class ClipboardMonitor;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QTimer;
class QWidget;

class QuickClipboard final : public QDialog {
    Q_OBJECT
public:
    QuickClipboard(AppDatabase &database, ClipboardMonitor &monitor);
    ~QuickClipboard() override;
    void openAtCursor(const QString &recognizedText = {}, int historyId = 0, const QString &notice = {}, bool copied = true);
    bool openedFromOcr() const { return !recognizedText_.isEmpty(); }
    QString currentTabName() const;
signals:
    void copied(quint32 clipboardSequence);
    void dismissed();
protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    struct CachedThumbnail {
        QSize pixelSize;
        QIcon icon;
    };
    void refresh(bool keepSelection = false);
    void selectTab(int index);
    void cycleTab(int step);
    void syncHeader();
    void updateOcrPaneVisibility();
    void fitAt(const QPoint &anchor, bool anchorIsCardTopLeft = false);
    void loadVisibleThumbnail();
    void copyCurrent();
    void armUnfocusedDismiss(quint64 generation);
    void checkUnfocusedDismiss();
    QRect cardRect() const;
    AppDatabase &database_;
    ClipboardMonitor &monitor_;
    QList<AppDatabase::ClipboardTab> tabs_;
    int tabIndex_ = 0;
    QWidget *header_;
    QListWidget *list_;
    QWidget *ocrPane_;
    QLabel *ocrCaption_;
    QPlainTextEdit *result_;
    QLabel *error_;
    QString recognizedText_;
    int recognizedId_ = 0;
    QString notice_;
    quint64 refreshGeneration_ = 0;
    bool loadingThumbnail_ = false;
    QFuture<QImage> thumbnailFuture_;
    QCache<int, CachedThumbnail> thumbnailCache_;
    QTimer *unfocusedWatcher_ = nullptr;
    quintptr unfocusedInitialForeground_ = 0;
    bool unfocusedPointerDown_ = false;
    bool unfocusedEscapeDown_ = false;
};
