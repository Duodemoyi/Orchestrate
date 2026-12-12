#pragma once

#include "data/appdatabase.h"

// Manifest validation and path resolution have no QWidget dependency.
namespace ManifestParser {
struct Manifest {
    AppDatabase::AutomationTool tool;
    QList<AppDatabase::ToolCommand> commands;
    QString group;
    // Built-in adoption may explicitly assign a group. Ordinary reloads and
    // repeated imports leave the user's existing group untouched.
    bool groupOverride = false;
    bool rememberBuiltinGroup = false;
};

bool read(const QString &sourcePath, QByteArray *data, QString *errorMessage);
bool parse(const QByteArray &data, const QString &sourcePath, const QString &sshHost,
           Manifest *manifest, QString *errorMessage,
           const QString &wslDistribution = {}, const QString &wslUser = {},
           const QString &sshUser = {});
bool save(AppDatabase &database, int toolId, Manifest manifest, int *savedToolId, QString *errorMessage);
bool applyUpdate(AppDatabase &database, int toolId, Manifest manifest, QString *errorMessage);
}
