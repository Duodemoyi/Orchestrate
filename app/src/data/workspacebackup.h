#pragma once

#include <QDir>
#include <QTemporaryDir>
#include <atomic>
#include <functional>
#include <memory>

// Only data/ and tools/<name>/state/ move. Never restore executable or updater files.
class WorkspaceBackup final
{
public:
    explicit WorkspaceBackup(const QDir &root);
    void cancel() { cancelled_ = true; }
    QString create(const QString &destination);
    QString prepare(const QString &archive);
    // Call after destroying all database clients, while holding the installation lock.
    QString install(const std::function<bool(QString *)> &checkOpen);
    QString previousDirectory() const { return previous_; }
    static QString pendingRestore(const QDir &root);

private:
    QString unpack(const QString &archive);
    QDir root_;
    std::atomic_bool cancelled_{false};
    std::unique_ptr<QTemporaryDir> staging_;
    QStringList incoming_;
    QString previous_;
};
