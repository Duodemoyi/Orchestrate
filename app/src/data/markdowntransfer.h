#pragma once

#include "widgets/recordimagestore.h"

#include <QDeadlineTimer>
#include <atomic>

namespace MarkdownTransfer {
QString filename(QString name);

// One attempt per job. No database, widget or live image store crosses threads.
class Job {
public:
    void cancel() { cancelled_ = true; }
    bool wasCancelled() const { return cancelled_; }
    QString importPage(const QString &source);
    QString exportPage(const QString &destination, const QString &text, const QString &imageDirectory,
                       const RecordImageStore::Snapshot &pending, bool preserveStyle);
    QString exportFolder(const QString &parent, const QString &name,
                         const QString &databasePath, int projectId, int folderId);

    QString markdown;
    RecordImageStore::Snapshot images;
    QString output;
    int files = 0;
    int pages = 0;
    int missing = 0;

private:
    QString preparePage(const QString &text, const QString &directory, const QString &assets,
                        const RecordImageStore &store, bool preserveStyle, QByteArray *result);
    QString check() const;
    std::atomic_bool cancelled_{false};
    QDeadlineTimer deadline_;
    qint64 total_ = 0;
    int links_ = 0;
};
}
