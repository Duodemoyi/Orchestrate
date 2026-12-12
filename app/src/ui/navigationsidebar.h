#pragma once

#include <QFrame>
#include <QPixmap>
#include <QVariantAnimation>

class QPainter;
class QPushButton;

class NavigationSidebar final : public QFrame
{
public:
    explicit NavigationSidebar(QWidget *parent);

    QPushButton *addButton(const QString &label, const QString &iconName);
    QPushButton *addReplayButton(QPushButton *settings);
    bool isCollapsed() const;
    void setCollapsed(bool collapsed, bool animated);
    void setActiveButton(QPushButton *button, bool animated);
    void setArtworkPath(const QString &path);

protected:
    bool event(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void finishMotion();
    void positionFooter();
    QPointF indicatorCenter() const;
    void paintArtwork(QPainter &painter) const;

    QVariantAnimation widthMotion_;
    QVariantAnimation indicatorMotion_;
    QPushButton *settings_ = nullptr;
    QPushButton *replay_ = nullptr;
    QPushButton *activeButton_ = nullptr;
    QPointF indicatorStart_;
    int targetWidth_;
    QString artworkPath_;
    QPixmap artwork_;
};
