#pragma once

#include "markdowntext.h"
#include <QFrame>
#include <functional>

class QMenu;
class QToolButton;

// Compact floating pill shown near selected text for choosing default/red/yellow/rainbow ink.
class TextColorToolbar final : public QFrame
{
    Q_OBJECT

public:
    explicit TextColorToolbar(QWidget *hostWindow = nullptr);

    void showNear(const QRect &anchorInHost, const QRect &boundsInHost = {}, bool preferBelow = false);
    static void addColorMenu(QMenu *menu, QObject *context, bool enabled,
                             const std::function<void(MarkdownText::TextColor)> &apply);

signals:
    void colorChosen(MarkdownText::TextColor color);

protected:
    void changeEvent(QEvent *event) override;

private:
    void refreshIcons();
    QToolButton *defaultButton_ = nullptr;
    QToolButton *redButton_ = nullptr;
    QToolButton *yellowButton_ = nullptr;
    QToolButton *rainbowButton_ = nullptr;
};
