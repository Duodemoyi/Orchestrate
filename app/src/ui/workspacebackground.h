#pragma once

#include "skinlibrary.h"
#include <QBuffer>
#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QPointer>
#include <QRegion>
#include <QTimer>
#include <QWidget>
#include <memory>

class QImageReader;
class QWindow;

// One canvas behind the main window's ordinary Widgets. Pages never own a decoder.
class WorkspaceBackground final : public QWidget
{
public:
    explicit WorkspaceBackground(QWidget *parent);
    ~WorkspaceBackground() override;
    void setBackground(const SkinBackground &skin);
    static int nextFrameDelay(int declaredDelay, qint64 decodeMs, qint64 paintMs);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *source, QEvent *event) override;

private:
    void syncPlayback();
    void releaseDecoder();
    void invalidateBackdrop(bool releasePixmap = false);
    bool ensureBackdrop();
    void advance();
    void displayFrame(QImage image);
    QRectF imageRect(const QSize &source) const;

    SkinBackground skin_;
    bool finished_ = false;
    QImage poster_, frame_;
    QPixmap backdrop_;
    QColor backdropSurface_;
    QRegion pendingBackdrop_;
    bool backdropFullDirty_ = true;
    qint64 lastPaintMs_ = 0;
    QTimer timer_;
    QList<int> frameDelays_;
    QBuffer encoded_;
    std::unique_ptr<QImageReader> reader_;
    QPointer<QWindow> host_;
};
