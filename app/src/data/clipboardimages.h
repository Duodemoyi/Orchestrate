#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QMutex>
#include <QString>
#include <atomic>

class QSqlDatabase;

namespace ClipboardImages {
struct Stored {
    QByteArray payload;
    QString hash;
    qint64 size = 0;
};

// Keep publication and the referencing SQL statement together with respect to collection.
QRecursiveMutex &publicationLock();
bool store(const QSqlDatabase &db, const QByteArray &payload, Stored &result, QString *error);
bool expand(const QSqlDatabase &db, const QString &hash, qint64 size, QByteArray &payload, QString *error);
bool verify(const QSqlDatabase &db, const QString &dataRoot, const std::atomic_bool &cancelled);
void maintain(const QSqlDatabase &db, const std::atomic_bool &cancelled, QDeadlineTimer deadline);
}
