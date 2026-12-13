#include "imagemaintenance.h"
#include "data/clipboardimages.h"
#include "widgets/recordimagestore.h"

#include <QDirIterator>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <limits>
#include <QtConcurrentRun>

namespace {
int revision(const QSqlDatabase &db)
{
    QSqlQuery query(db);
    return query.exec("PRAGMA data_version") && query.next() ? query.value(0).toInt() : -1;
}

void pruneRecords(const QSqlDatabase &db, quint64 generation, const std::atomic_bool &stop)
{
    const auto dir = QFileInfo(db.databaseName()).dir().filePath("record-images");
    const QFileInfo root(dir);
    if (!root.isDir() || root.isSymLink() || root.isJunction()) return;
    QDeadlineTimer deadline(10000);
    auto aborted = [&] {
        return stop || deadline.hasExpired() || RecordImageStore::editorGeneration() != generation;
    };
    const auto version = revision(db);
    if (version < 0 || aborted()) return;
    QSet<QString> candidates;
    QDirIterator files(dir, QDir::Files | QDir::NoSymLinks);
    int count = 0;
    while (files.hasNext()) {
        if (aborted() || ++count > 50000) return;
        const auto name = files.nextFileInfo().fileName();
        if (RecordImageStore::isValidId(name)) candidates.insert(name);
    }
    if (candidates.isEmpty()) return;

    // Release the reader between batches. Incomplete scans must never authorize deletion.
    QSqlQuery rows(db);
    rows.setForwardOnly(true);
    rows.prepare("SELECT id,summary,content FROM project_work_records WHERE id>? ORDER BY id LIMIT 64");
    qint64 cursor = std::numeric_limits<qint64>::min();
    qint64 budget = 256 * 1024 * 1024;
    for (int batch = 0; ; ++batch) {
        if (batch >= 4096 || aborted() || revision(db) != version) return;
        rows.bindValue(0, cursor);
        if (!rows.exec()) return;
        int read = 0;
        while (rows.next()) {
            ++read;
            cursor = rows.value(0).toLongLong();
            for (int i : {1, 2}) {
                const auto text = rows.value(i).toString();
                budget -= text.size() * 2;
                if (aborted() || budget < 0 || text.size() > 8 * 1024 * 1024) return;
                if (text.contains("record-image:")) candidates.subtract(RecordImageStore::extractIds(text));
                if (candidates.isEmpty()) return;
            }
        }
        if (rows.lastError().isValid()) return;
        rows.finish();
        if (read < 64) break;
    }
    for (const auto &file : candidates) {
        if (aborted() || revision(db) != version
            || !RecordImageStore::removeIfUnopened(dir, file, generation)) return;
    }
}
}

ImageMaintenance::ImageMaintenance(const QString &path)
    : path_(path), generation_(RecordImageStore::editorGeneration()) {}

ImageMaintenance::~ImageMaintenance() { stop(); }

void ImageMaintenance::stop()
{
    cancelled_ = true;
    wait();
}

void ImageMaintenance::start()
{
    if (cancelled_ || started_) return;
    started_ = true;
    task_ = QtConcurrent::run([this] {
        const auto name = QUuid::createUuid().toString();
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", name);
            db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=100");
            db.setDatabaseName(path_);
            if (!cancelled_ && QFileInfo(path_).isFile() && db.open()) {
                pruneRecords(db, generation_, cancelled_);
                if (!cancelled_) ClipboardImages::maintain(db, cancelled_, QDeadlineTimer(10000));
            }
        }
        QSqlDatabase::removeDatabase(name);
    });
}
