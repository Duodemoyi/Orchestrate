#pragma once
#include "markdownedit.h"

class MarkdownImageController final
{
    using RenderedImageInfo = MarkdownEdit::RenderedImageInfo;
    enum class DragMode { None, Resizing, PendingMove, MovingImage };
    enum class ResizeHandle { None, TopLeft, TopRight, BottomLeft, BottomRight, MidLeft, MidRight, Top, Bottom };

public:
    explicit MarkdownImageController(MarkdownEdit &editor);
    bool resizing() const { return dragMode_ == DragMode::Resizing; }
    bool dragging() const { return resizing() || dragMode_ == DragMode::MovingImage; }
    void cancelDrag();
    void stopDragAutoScroll();
    void paint() const;
    bool mousePressEvent(QMouseEvent *event);
    bool mouseMoveEvent(QMouseEvent *event);
    bool mouseReleaseEvent(QMouseEvent *event);
    void updateHoverCursor(const QPointF &pos);
    bool hasSelectedImage() const { return selectedImageSourceStart_ >= 0; }
    void validateSelection();
    bool selectImageAtSource(int sourceStart);
    void clearImageSelection();
    bool setSelectedImageAlign(MarkdownText::ImageAlign align);
    bool setSelectedImageWidth(int width);
    void deleteSelectedImage();
    QRectF imageRectInViewport(int sourceStart) const;
    bool findSelectedImage(RenderedImageInfo *out) const;
    bool imageAtViewportPos(const QPointF &pos, RenderedImageInfo *out) const;
    void dragEnterEvent(QDragEnterEvent *event);
    void dragMoveEvent(QDragMoveEvent *event);
    void dragLeaveEvent(QDragLeaveEvent *event);
    void dropEvent(QDropEvent *event);

private:
    MarkdownEdit &editor_;
    QTimer autoScrollTimer_;
    int autoScrollDelta_ = 0;
    QVector<RenderedImageInfo> renderedImages() const;
    void updateDragAutoScroll(const QPointF &viewportPos);
    void onDragAutoScroll();
    ResizeHandle hitResizeHandle(const QRectF &visualRect, const QPointF &pos) const;
    QVector<QPair<ResizeHandle, QRectF>> resizeHandles(const QRectF &visualRect) const;
    bool updateImageToken(int sourceStart, int sourceLength, const QString &id,
                          const QString &alt, int width, MarkdownText::ImageAlign align);
    QRectF blockDocRect(int blockIndex) const;
    bool computeBlockDropBoundary(const QPointF &viewportPos, int *blockIndex,
                                  bool *after, qreal *indicatorY, int skipBlock = -1) const;
    void computeImageDropTarget(const QPointF &viewportPos);
    void commitImageMove();
    int maxAllowedImageWidth() const;

    int selectedImageSourceStart_ = -1;
    DragMode dragMode_ = DragMode::None;
    ResizeHandle resizeHandle_ = ResizeHandle::None;
    QPointF dragStartPos_;
    QPointF dragCurrentPos_;
    qreal resizeStartWidth_ = 0;
    qreal resizeAspect_ = 1.0;
    int liveResizeWidth_ = 0;
    int liveResizeHeight_ = 0;
    bool resizeMoved_ = false;
    int resizeViewPos_ = -1;
    int resizeSourceStart_ = -1;
    int resizeSourceLength_ = 0;
    QString resizeImageId_;
    QString resizeImageAlt_;
    MarkdownText::ImageAlign resizeAlign_ = MarkdownText::ImageAlign::Center;

    int moveTargetBlock_ = -1;
    bool moveAfterBlock_ = false;
    QRectF moveIndicatorRect_;

    bool externalFileDragActive_ = false;
    QPointF externalDragPos_;
    qreal externalDropIndicatorY_ = -1;
};
