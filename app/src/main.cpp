#include "ui/theme.h"
#include "mainwindow.h"
#include "startupcoordinator.h"
#include "version.h"
#include "platform/instancelock.h"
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
#include <QSaveFile>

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

    InstanceLock instance(QCoreApplication::applicationDirPath());
    if (!instance.acquired()) {
        QMessageBox::information(nullptr, app.applicationDisplayName(),
            QStringLiteral("此目录的 %1 已在运行或正在更新。请从系统托盘打开。").arg(app.applicationDisplayName()));
        return 1;
    }

    // Keep the first skeleton predictable across Windows themes.
    if (QStyleFactory::keys().contains(QStringLiteral("Fusion"))) {
        app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }

    UiTheme::install(app);

    MainWindow window;
    StartupCoordinator startup;

    const auto arguments = app.arguments();
    const int healthArgument = arguments.indexOf(QStringLiteral("--update-health-file"));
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
        startup.startColdStart(window);
        scheduleCompletedUpdateCleanup();
    } else {
        // Preserve the original database-error window and do not play branding.
        window.showMainWindow();
    }

    return app.exec();
}
