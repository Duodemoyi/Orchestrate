// Linked only into RestoreRestartFixture. Run through the real startup error
// screen, shutdown, database replacement, mutex handoff and detached restart.
#include "mainwindow.h"
#include <QApplication>
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>

namespace {
void driveRecovery()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const QDir root(QCoreApplication::applicationDirPath());
    if (qEnvironmentVariable("ORCHESTRATE_RESTORE_FIXTURE") != root.absolutePath()
        || !root.exists("saved.orbk")) qFatal("The isolated restore fixture is required.");

    QTimer::singleShot(15000, [] { qFatal("Timed out during restore/restart."); });
    auto *driver = new QTimer(QCoreApplication::instance());
    QObject::connect(driver, &QTimer::timeout, driver, [root] {
        auto *modal = QApplication::activeModalWidget();
        if (auto *message = qobject_cast<QMessageBox *>(modal)) {
            const auto title = message->windowTitle();
            if (title == QStringLiteral("恢复并重启")) message->button(QMessageBox::Yes)->click();
            else if (title == QStringLiteral("数据库初始化失败") || title == QStringLiteral("已恢复工作台"))
                message->accept();
            else qFatal("Unexpected message: %s", qPrintable(message->text()));
            return;
        }
        if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
            picker->setDirectory(root);
            auto *name = picker->findChild<QLineEdit *>("fileNameEdit");
            if (!name) qFatal("Expected a Qt file picker.");
            name->setText("saved.orbk");
            QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
            return;
        }
        if (modal) return;
        for (auto *widget : QApplication::topLevelWidgets()) {
            auto *window = qobject_cast<MainWindow *>(widget);
            if (!window || !window->mainWindowVisible() || window->startupInProgress()) continue;
            if (auto *button = window->findChild<QPushButton *>("restoreWorkspace"); button && button->isVisible()) {
                QTimer::singleShot(0, button, &QPushButton::click);
            } else if (window->ready() && window->currentPage() == WorkspacePage::Home) {
                QFile marker(root.filePath("home.ready"));
                if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) qFatal("Cannot mark home ready.");
                QCoreApplication::exit();
            }
        }
    });
    driver->start(35);
}
}
Q_COREAPP_STARTUP_FUNCTION(driveRecovery)
