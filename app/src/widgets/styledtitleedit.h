#pragma once

#include "markdowntext.h"
#include <QPointer>
#include <QStyledItemDelegate>
#include <QTextEdit>

class QPlainTextEdit;
class TextColorToolbar;

// Single-line record title editor supporting selection text colors (default/red/yellow/rainbow)
// while keeping canonical {color:...} markup and native undo/redo history.
class StyledTitleEdit final : public QTextEdit
{
    Q_OBJECT

public:
    explicit StyledTitleEdit(QWidget *parent = nullptr);
    ~StyledTitleEdit() override;

    QString text() const;
    QString plainText() const;
    void setText(const QString &text);
    void insert(const QString &text);
    bool isUndoAvailable() const;
    void undo();
    void redo();
    void applyColorToSelection(MarkdownText::TextColor color);
    void end(bool mark);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void textChanged(const QString &text);

protected:
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void insertFromMimeData(const QMimeData *data) override;
    QMimeData *createMimeDataFromSelection() const override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    int sourcePosition(int viewPos) const;
    int viewPosition(int sourcePos) const;
    void refresh();
    void replaceSource(int start, int length, const QString &replacement);
    void history(bool redo);
    void rememberCursor();
    void updateColorToolbar();
    void hideColorToolbar();
    void updateFixedHeight();
    static QString sanitizeSingleLine(QString value);

    QPlainTextEdit *source_;
    QPointer<TextColorToolbar> colorToolbar_;
    QPointer<QWidget> trackedHost_;
    QPointer<QWidget> trackedParent_;
    QVector<int> sourcePositions_;
    QString snapshot_;
    int position_ = 0;
    int anchor_ = 0;
    bool updating_ = false;
    bool composing_ = false;
    bool selecting_ = false;
};

// Paints colored record titles inside QTreeWidget items while preserving icons,
// selection foreground fallback, and right-edge elision.
class StyledTitleDelegate final : public QStyledItemDelegate
{
    Q_OBJECT

public:
    static constexpr int MarkupRole = Qt::UserRole + 10;
    explicit StyledTitleDelegate(QObject *parent = nullptr);

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};
