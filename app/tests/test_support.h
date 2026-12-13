#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFontDatabase>
#include <QStandardPaths>
#include <QPixmap>
#include <QWidget>

namespace TestSupport {
inline void loadSystemFont(const QString &file)
{
    const auto path = QStandardPaths::locate(QStandardPaths::FontsLocation, file);
    if (!path.isEmpty()) QFontDatabase::addApplicationFont(path);
}

// Screenshots are review artifacts, not assertions. Pixel checks stay in tests.
inline void capture(QWidget &widget, const QString &name)
{
    QCoreApplication::processEvents();
    if (qEnvironmentVariableIntValue("ORCHESTRATE_TEST_ARTIFACTS") != 1) return;
    const QDir directory(QCoreApplication::applicationDirPath() + "/artifacts");
    if (!directory.mkpath(".") || !widget.grab().save(directory.filePath(name + ".png")))
        qFatal("Could not save test screenshot: %s", qPrintable(name));
}

inline int repetitions(int regular, int extended)
{
    return qEnvironmentVariableIntValue("ORCHESTRATE_TEST_STRESS") == 1 ? extended : regular;
}
}
