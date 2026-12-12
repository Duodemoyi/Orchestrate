#pragma once

#include "ui/startupsplash.h"

#include <QObject>
#include <QPointer>

class MainWindow;

// Only cold start participates in the updater handoff. Explicit replay is
// transient and leaves the current workspace intact.
class StartupCoordinator final : public QObject
{
    Q_OBJECT

public:
    explicit StartupCoordinator(QObject *parent = nullptr);
    ~StartupCoordinator() override;

    void startColdStart(MainWindow &window);
    static void replay(MainWindow &window);
    bool started() const { return started_; }
    StartupSplash *splash() const { return splash_; }

signals:
    void showHomeRequested();
    void homeVisible();
    void finished(SplashFinishReason reason);

private:
    void finishSplash(SplashFinishReason reason);
    void confirmVisibleHome();

    QPointer<MainWindow> window_;
    QPointer<StartupSplash> splash_;
    bool started_ = false;
    bool finishQueued_ = false;
};
