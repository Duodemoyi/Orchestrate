#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QList>
#include <QPointF>
#include <QWidget>

#include <memory>

namespace SplashMedia { class Player; }
class QCloseEvent;
class QPropertyAnimation;
class QTextLayout;
class QTimer;
class QVariantAnimation;

// Personal notes stay in StartupCoordinator. Media is taken from the active theme.
enum class SplashFinishReason { Completed, Skipped };
enum class SplashState { Showing, Finishing, Closed };

struct SplashTiming {
    int revealMs = 0;
    int readingMs = 0;
    int totalMs = 0;
};

class StartupSplash : public QWidget
{
    Q_OBJECT

public:
    explicit StartupSplash(const QString &text, const QImage &brand, QWidget *parent = nullptr);
    ~StartupSplash() override;

    QString text() const { return text_; }
    bool brandAvailable() const { return !brand_.isNull(); }
    bool isStatic() const { return started_ && !animated_; }
    SplashState state() const { return state_; }

    static QStringList graphemeClusters(const QString &text);
    static SplashTiming timingFor(const QString &text);

    void start();
    void requestFinish(SplashFinishReason reason);

signals:
    void finishRequested(SplashFinishReason reason);
    void revealWorkspaceRequested();

protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    struct GraphemeLayout {
        QString text;
        QPointF position;
        std::shared_ptr<QTextLayout> layout;
    };

    void start(const SplashTiming &timing, bool animated);
    void stopAnimationAndTimer();
    void startMedia(const QString &video, const QString &animation);
    void useStaticArtwork();
    void loadStillFrame();
    QRect introRect(const QSize &frameSize) const;
    int noteTop() const;
    void fadeToWorkspace();
    void drawText(QPainter &painter);
    void rebuildTextLayout();
    void closeForStartup();
    QRect brandRect() const;

    const bool hasNote_;
    QString text_;
    QImage brand_;
    QImage introFrame_;
    SplashState state_ = SplashState::Showing;
    SplashTiming timing_;
    QVariantAnimation *animation_ = nullptr;
    QTimer *finishTimer_ = nullptr;
    SplashMedia::Player *media_ = nullptr;
    QPropertyAnimation *handoff_ = nullptr;
    QElapsedTimer elapsed_;
    std::unique_ptr<QTextLayout> textLayout_;
    QList<GraphemeLayout> graphemes_;
    QRect brandRect_;
    QSize layoutSize_;
    QPointF textOrigin_;
    qreal progress_ = 1.0;
    bool animated_ = false;
    bool started_ = false;

    friend class StartupCoordinator;
    friend class StartupSplashTest;
};
