#pragma once

#include <QString>
#include <atomic>

class QWidget;

struct InstallDirCheck {
    bool writable = false;
    bool protectedSystemPath = false;
    QString directory;
    QString reason;
};

namespace InstallDirGuard {
InstallDirCheck checkDirectory(const QString &directory);
QString recommendedPortableDirectory();

// The destination must not exist. A successful copy leaves the original intact.
QString migratePortableDirectory(const QString &source, const QString &target, const std::atomic_bool &cancelled);
bool ensureWritableOrMigrate(const QString &appDir, const QString &executable, QWidget *parent = nullptr);
}
