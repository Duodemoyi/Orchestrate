#include "ui/theme.h"
#include "mainwindow.h"
#include "data/workspacebackup.h"
#include "startupcoordinator.h"
#include "version.h"
#include "platform/instancelock.h"
#include "platform/installdirguard.h"
#include "platform/portablelauncher.h"
#include "platform/fileaccess.h"
#include "update/updatewidget.h"

#include <QApplication>
#include <QDebug>
#include <QIcon>
#include <QStyleFactory>
#include <QMessageBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>

static int runWorkspace(QApplication &app, std::shared_ptr<WorkspaceBackup> &restore);

int main(int argc, char *argv[])
{
    if (FileAccess::isHelper(argc, argv)) {
        QCoreApplication helper(argc, argv);
        return FileAccess::runHelper(helper.arguments());
    }
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Orchestrate"));
    QApplication::setApplicationDisplayName(QStringLiteral(ORCHESTRATE_APP_NAME));
    QApplication::setApplicationVersion(QStringLiteral(ORCHESTRATE_VERSION));
    QApplication::setOrganizationName(QStringLiteral("Orchestrate"));

    const QDir root(app.applicationDirPath());
    auto instance = std::make_unique<InstanceLock>(root.path());
    if (!instance->acquired()) {
        QMessageBox::information(nullptr, app.applicationDisplayName(),
            QStringLiteral("此目录的 %1 已在运行或正在更新。请从系统托盘打开。").arg(app.applicationDisplayName()));
        return 1;
    }

    if (const auto pending = WorkspaceBackup::pendingRestore(root); !pending.isEmpty()) {
        QMessageBox::critical(nullptr, app.applicationDisplayName(), pending);
        return 1;
    }
    if (!InstallDirGuard::ensureWritableOrMigrate(root.path(), app.applicationFilePath())) {
        return 0;
    }

    std::shared_ptr<WorkspaceBackup> restore;
    const int result = runWorkspace(app, restore);
    if (!restore) return result;

    // The window, worker owners and SQLite connection are gone. Keep the
    // installation mutex until the complete replacement or rollback is done.
    const auto error = restore->install([](QString *message) {
        AppDatabase probe;
        return probe.open(message);
    });
    if (!error.isEmpty()) {
        QMessageBox::critical(nullptr, QStringLiteral("未完成恢复"), error);
        if (!WorkspaceBackup::pendingRestore(root).isEmpty()) return 1;
    } else {
        QMessageBox::information(nullptr, QStringLiteral("已恢复工作台"),
            QStringLiteral("恢复前的数据保存在以下目录，确认无误后可自行移除。\n%1")
                .arg(QDir::toNativeSeparators(restore->previousDirectory())));
    }
    instance.reset();
    if (!QProcess::startDetached(app.applicationFilePath(), {}, root.path())) {
        QMessageBox::warning(nullptr, app.applicationDisplayName(), QStringLiteral("无法自动重启，请手动打开工作台。"));
        return 1;
    }
    return error.isEmpty() ? 0 : 1;
}

static int runWorkspace(QApplication &app, std::shared_ptr<WorkspaceBackup> &restore)
{
    // Keep the first skeleton predictable across Windows themes.
    if (QStyleFactory::keys().contains(QStringLiteral("Fusion"))) {
        app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }

    UiTheme::install(app);

    const auto arguments = app.arguments();
    const int healthArgument = arguments.indexOf(QStringLiteral("--update-health-file"));
    // An updater must observe a visible home page, even if --tray is also supplied.
    const bool trayOnly = healthArgument < 0 && arguments.contains(QStringLiteral("--tray"));
    MainWindow window(nullptr, {}, nullptr, {}, trayOnly ? MainWindow::StartMode::Tray : MainWindow::StartMode::Home);
    StartupCoordinator startup;
    QFileInfo healthFile;
    if (window.ready() && healthArgument > 0 && healthArgument + 1 < arguments.size()) {
        const QFileInfo candidate(arguments.at(healthArgument + 1));
        const QFileInfo workspace(candidate.absolutePath());
        if (candidate.fileName() == QStringLiteral("startup.json")
            && workspace.fileName().startsWith(QStringLiteral(".Orchestrate-update-"))
            && workspace.dir().absolutePath() == QFileInfo(app.applicationDirPath()).dir().absolutePath()) {
            healthFile = candidate;
        }
    }
    QObject::connect(&startup, &StartupCoordinator::homeVisible, &window,
                     [&window, healthFile] {
        if (healthFile.absoluteFilePath().isEmpty() || !window.mainWindowVisible()
            || window.currentPage() != WorkspacePage::Home) return;
        // The coordinator emits only after the home window is visible and the
        // splash has closed. QSaveFile retains the updater's atomic contract.
        QSaveFile file(healthFile.absoluteFilePath());
        const QJsonObject health {{QStringLiteral("version"), QCoreApplication::applicationVersion()},
                                  {QStringLiteral("process_id"), QCoreApplication::applicationPid()},
                                  {QStringLiteral("window_visible"), true}};
        if (!file.open(QIODevice::WriteOnly)) {
            qWarning() << "Could not open startup health file:" << file.errorString();
            return;
        }
        file.write(QJsonDocument(health).toJson());
        if (!file.commit()) qWarning() << "Could not commit startup health file:" << file.errorString();
    });

    if (window.ready()) {
#ifdef Q_OS_WIN
        const auto syncLauncher = [&window] {
            if (!PortableLauncher::sync(QCoreApplication::applicationFilePath(), window.windowIcon()))
                qWarning() << "Portable shortcut unavailable or customized; leaving it alone.";
        };
        QObject::connect(&startup, &StartupCoordinator::homeVisible, &window, syncLauncher);
        QObject::connect(&window, &QWidget::windowIconChanged, &window, syncLauncher);
#endif
        // The first frame and the home page share the same native window.
        if (!window.lightweight()) startup.startColdStart(window);
        scheduleCompletedUpdateCleanup();
    } else {
        // Preserve the original database-error window and do not play branding.
        window.showMainWindow();
    }

    const int result = app.exec();
    restore = window.pendingRestore();
    return result;
}
