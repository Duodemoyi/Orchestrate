#pragma once
#include "markdowntext.h"
#include <QFrame>
#include <memory>
#include <QHash>
#include <QPixmap>
#include <QPointer>
#include <QTextEdit>
#include <QTextObjectInterface>
#include <QTimer>

class QPlainTextEdit;
class QToolButton;
class MathPreview;
class MarkdownImageController;
class RecordImageStore;
class TextColorToolbar;

class RecordImageHandler final : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)
public:
    explicit RecordImageHandler(QObject *parent = nullptr);
    void setStore(RecordImageStore *store);
    void clearCache();
    QSizeF intrinsicSize(QTextDocument *doc, int posInDocument, const QTextFormat &format) override;
    void drawObject(QPainter *painter, const QRectF &rect, QTextDocument *doc,
                    int posInDocument, const QTextFormat &format) override;
private:
    QPointer<RecordImageStore> store_;
    mutable QHash<QString, QPixmap> scaledCache_;
};

class ImageActionToolbar final : public QFrame {
    Q_OBJECT
public:
    explicit ImageActionToolbar(QWidget *hostWindow = nullptr);
    void setCurrentAlign(MarkdownText::ImageAlign align);
    void showNear(const QRect &anchorInHost, const QRect &boundsInHost = {});
signals:
    void alignChosen(MarkdownText::ImageAlign align);
    void resetSizeRequested();
    void deleteRequested();
private:
    QToolButton *alignLeft_ = nullptr;
    QToolButton *alignCenter_ = nullptr;
    QToolButton *alignRight_ = nullptr;
};

class MarkdownEdit final : public QTextEdit {
    Q_OBJECT
public:
    struct RenderedImageInfo {
        int viewPos = 0;
        int sourceStart = 0;
        int sourceLength = 0;
        QString id;
        QString alt;
        int requestedWidth = 0;
        MarkdownText::ImageAlign align = MarkdownText::ImageAlign::Center;
        QRectF objectDocRect;
        QRectF visualViewportRect;
    };

    explicit MarkdownEdit(QPlainTextEdit *source, QWidget *parent = nullptr);
    ~MarkdownEdit() override;

    void setReading(bool reading);
    void setImageStore(RecordImageStore *store);
    RecordImageStore *imageStore() const;
    void syncSource();
    void setBaseFont(const QFont &font);
    void setSourceCursor(int position, int anchor = -1);
    // Loading content does not activate the default caret at the first block.
    void resetCursorActivation();
    int sourcePosition(int viewPosition) const;
    int viewPosition(int sourcePosition) const;
    void refresh();
    MathPreview *math() const { return math_; }
    int renderedBlockCount() const { return renderedCount_; }

    void applyColorToSelection(MarkdownText::TextColor color);
    bool insertImageFiles(const QStringList &paths, int targetSourcePos = -1);
    void pickAndInsertImages();
    bool hasSelectedImage() const;
    bool selectImageAtSource(int sourceStart);
    void clearImageSelection();
    bool setSelectedImageAlign(MarkdownText::ImageAlign align);
    bool setSelectedImageWidth(int width);
    void deleteSelectedImage();
    QRectF imageRectInViewport(int sourceStart) const;

signals:
    void mathStatusChanged(const QString &status);
    void imageStatusChanged(const QString &status);
    void sourceModeRequested();

protected:
    void changeEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void insertFromMimeData(const QMimeData *data) override;
    QMimeData *createMimeDataFromSelection() const override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    friend class MarkdownImageController;
    std::unique_ptr<MarkdownImageController> images_;
    static void applyMinimalDiff(QPlainTextEdit *source, const QString &before, const QString &after);
    void changed(int position, int removed, int added);
    void rememberCursor();
    void activateCursor();
    void replaceSource(int start, int length, const QString &text, bool preserveColorTags = false, bool stepBackOne = false);
    void editTextProtectingImages(int start, int length, QString text);
    void pasteText(QString text, bool restoreEscapes);
    void history(bool redo);
    bool tableMove(bool backward);
    void tableOperation(int operation);
    int currentTable(int *row = nullptr, int *column = nullptr) const;
    void updateMathStatus();
    void showImageStatus(const QString &message);
    bool hasColorableSelection() const;
    void updateFloatingToolbars();
    void hideFloatingToolbars();
    bool insertImagesFromMimeData(const QMimeData *data, int targetSourcePos);
    bool insertImageMarkdownList(const QStringList &tokens, int targetSourcePos);
    void copyImageToClipboard(const RenderedImageInfo &info) const;
    void exportImageDialog(const RenderedImageInfo &info);
    QPlainTextEdit *source_;
    MathPreview *math_;
    RecordImageHandler *imageHandler_;
    QPointer<RecordImageStore> imageStore_;
    QPointer<TextColorToolbar> colorToolbar_;
    QPointer<ImageActionToolbar> imageToolbar_;
    QTimer refreshTimer_;
    QTimer imageStatusTimer_;
    QVector<MarkdownText::Block> blocks_;
    QVector<MarkdownText::Rendered> rendered_;
    QVector<int> offsets_;
    QString snapshot_;
    int position_ = 0, anchor_ = 0;
    bool updating_ = false, composing_ = false, selecting_ = false, force_ = true;
    bool cursorActivated_ = false;
    int renderedCount_ = 0;
    int lastViewportWidth_ = 0;
};
