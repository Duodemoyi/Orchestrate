#include "startupcoordinator.h"

#include "mainwindow.h"
#include "data/workspacerepository.h"
#include "ui/theme.h"

#include <QDebug>
#include <QTimer>
#include <QWindow>

namespace {
StartupSplash *makeSplash(MainWindow &window)
{
    QString error;
    const auto note = window.workspaceRepository().personalNote(&error);
    if (!error.isEmpty())
        qWarning() << "Could not read the personal note for startup; using the welcome text:" << error;
    return new StartupSplash(note.text, UiTheme::launchArtwork().emblem, &window);
}

void present(StartupSplash *splash)
{
    splash->show();
    splash->raise();
    splash->setFocus();
    splash->start();
}
}

StartupCoordinator::StartupCoordinator(QObject *parent)
    : QObject(parent)
{
}

StartupCoordinator::~StartupCoordinator()
{
    if (splash_) {
        splash_->closeForStartup();
        delete splash_;
        if (window_) window_->setStartupInProgress(false);
    }
}

void StartupCoordinator::startColdStart(MainWindow &window)
{
    if (started_ || !window.ready()) return;
    started_ = true;
    window_ = &window;
    window.setStartupInProgress(true);

    // Install the opaque layer before the frame can be exposed.
    splash_ = makeSplash(window);
    // Prepare the real page under the fading overlay. Startup confirmation and
    // navigation stay in finishSplash, and explicit replay never changes pages.
    connect(splash_, &StartupSplash::revealWorkspaceRequested, window.centralWidget(), &QWidget::show);
    connect(splash_, &StartupSplash::finishRequested,
            this, &StartupCoordinator::finishSplash);
    present(splash_);
    window.presentWindow();
}

void StartupCoordinator::replay(MainWindow &window)
{
    if (!window.ready() || window.startupInProgress() || !window.isVisible()
        || window.findChild<StartupSplash *>() || !window.commitHomeNote()) return;
    const QPointer<QWidget> focus = window.focusWidget();
    auto *splash = makeSplash(window);
    connect(splash, &StartupSplash::finishRequested, splash, [splash, focus] {
        // Consume the initial click or Escape before exposing the workspace again.
        QTimer::singleShot(0, splash, [splash, focus] {
            splash->closeForStartup();
            if (focus && focus->isVisible()) focus->setFocus(Qt::OtherFocusReason);
            splash->deleteLater();
        });
    });
    present(splash);
}

void StartupCoordinator::finishSplash(SplashFinishReason reason)
{
    if (finishQueued_) return;
    finishQueued_ = true;

    const QPointer<MainWindow> window = window_;
    const QPointer<StartupSplash> splash = splash_;
    // requestFinish has already consumed the source event. Defer presentation so
    // its release/key delivery cannot reach a newly exposed home-page control.
    QTimer::singleShot(0, this, [this, window, splash, reason] {
        if (window) {
            emit showHomeRequested();
            QString error;
            if (!window->showHome(&error))
                qWarning() << "Could not select the home page after startup:" << error;
            window->setStartupInProgress(false);
        }
        if (splash) {
            splash->closeForStartup();
            splash->deleteLater();
        }
        splash_.clear();
        // If the user minimized the frame or sent it to the tray, leave it
        // there. Confirm startup only on the first actual view of home.
        if (window && !window->mainWindowVisible() && window->windowHandle()) {
            connect(window->windowHandle(), &QWindow::visibilityChanged,
                    this, &StartupCoordinator::confirmVisibleHome, Qt::QueuedConnection);
        }
        confirmVisibleHome();
        emit finished(reason);
    });
}

void StartupCoordinator::confirmVisibleHome()
{
    if (!window_ || !window_->mainWindowVisible() || window_->currentPage() != WorkspacePage::Home)
        return;
    if (auto *handle = window_->windowHandle())
        disconnect(handle, &QWindow::visibilityChanged, this, &StartupCoordinator::confirmVisibleHome);
    window_.clear();
    emit homeVisible();
}
