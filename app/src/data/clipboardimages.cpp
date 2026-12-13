#include "clipboardimages.h"
#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

namespace ClipboardImages {
namespace {
constexpr qint64 MaxPng = 16 * 1024 * 1024;
constexpr qint64 MaxPayload = 24 * 1024 * 1024;
constexpr int MaxEntries = 50000;

QString directory(const QSqlDatabase &db)
{
    return QFileInfo(db.databaseName()).dir().filePath("clipboard-images");
}

bool linked(const QFileInfo &file)
{
    return file.isSymLink() || file.isJunction();
}

bool validHash(const QString &hash)
{
    static const QRegularExpression re("\\A[0-9a-f]{64}\\z");
    return re.match(hash).hasMatch();
}

QString digest(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QByteArray readImage(const QDir &dir, const QString &hash, qint64 size)
{
    if (!validHash(hash) || size <= 0 || size > MaxPng || linked(QFileInfo(dir.path()))) return {};
    const QFileInfo info(dir.filePath(hash + ".png"));
    if (!info.isFile() || linked(info) || info.size() != size) return {};
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto bytes = file.read(size + 1);
    if (bytes.size() != size || digest(bytes) != hash) return {};
    return bytes;
}

bool fail(QString *error)
{
    if (error) *error = QStringLiteral("剪贴板图片缺失、损坏或无法写入，请检查目录权限或从完整备份恢复。");
    return false;
}
}

QRecursiveMutex &publicationLock()
{
    static QRecursiveMutex lock;
    return lock;
}

bool store(const QSqlDatabase &db, const QByteArray &payload, Stored &result, QString *error)
{
    result = {payload, {}, 0};
    if (payload.size() > MaxPayload) return fail(error);
    if (!payload.contains("\"png\":")) return true;
    auto object = QJsonDocument::fromJson(payload).object();
    if (!object.contains("png")) return true;
    const auto png = QByteArray::fromBase64(object.take("png").toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!png.startsWith("\x89PNG\r\n\x1a\n") || png.size() > MaxPng) return fail(error);
    const QDir dir(directory(db));
    if (linked(QFileInfo(dir.path())) || !dir.mkpath(".")) return fail(error);
    const auto hash = digest(png);
    const QFileInfo target(dir.filePath(hash + ".png"));
    if (linked(target)) return fail(error);
    if (target.exists()) {
        if (readImage(dir, hash, png.size()) != png) return fail(error);
    } else {
        QSaveFile file(target.filePath());
        if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size() || !file.commit()) return fail(error);
    }
    result = {QJsonDocument(object).toJson(QJsonDocument::Compact), hash, png.size()};
    return true;
}

bool expand(const QSqlDatabase &db, const QString &hash, qint64 size, QByteArray &payload, QString *error)
{
    if (hash.isEmpty() && size == 0) return true;
    const auto png = readImage(QDir(directory(db)), hash, size);
    auto object = QJsonDocument::fromJson(payload).object();
    if (png.isEmpty() || object.isEmpty()) return fail(error);
    object.insert("png", QString::fromLatin1(png.toBase64()));
    payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return payload.size() <= MaxPayload || fail(error);
}

bool verify(const QSqlDatabase &db, const QString &dataRoot, const std::atomic_bool &cancelled)
{
    QSqlQuery rows(db);
    rows.setForwardOnly(true);
    if (!rows.exec("SELECT DISTINCT image_hash,image_bytes FROM clipboard_items WHERE image_hash IS NOT NULL OR image_bytes<>0"))
        return false;
    const QDir dir(QDir(dataRoot).filePath("clipboard-images"));
    QDeadlineTimer deadline(120000);
    qint64 bytes = 0;
    int count = 0;
    while (rows.next()) {
        const auto size = rows.value(1).toLongLong();
        if (cancelled || deadline.hasExpired() || ++count > MaxEntries || size < 1 || size > MaxPng
            || (bytes += size) > (8LL << 30) || readImage(dir, rows.value(0).toString(), size).isEmpty()) return false;
    }
    return !rows.lastError().isValid();
}

void maintain(const QSqlDatabase &db, const std::atomic_bool &cancelled, QDeadlineTimer deadline)
{
    // Each legacy row is committed independently. A changed row or interrupted copy stays readable.
    QSqlQuery next(db);
    next.prepare("SELECT id,payload FROM clipboard_items WHERE id>? AND image_hash IS NULL "
                 "AND kind IN ('image','files') AND instr(payload,cast('\"png\":' as blob))>0 AND length(payload)<=25165824 ORDER BY id LIMIT 1");
    qint64 cursor = 0;
    qint64 budget = 128 * 1024 * 1024;
    for (int i = 0; i < 512 && budget > 0 && !cancelled && !deadline.hasExpired(); ++i) {
        next.bindValue(0, cursor);
        if (!next.exec() || !next.next()) break;
        cursor = next.value(0).toLongLong();
        const auto payload = next.value(1).toByteArray();
        next.finish();
        budget -= payload.size();
        Stored stored;
        if (!store(db, payload, stored, nullptr) || stored.hash.isEmpty() || cancelled) continue;
        QSqlQuery update(db);
        update.prepare("UPDATE clipboard_items SET payload=?, image_hash=?, image_bytes=? "
                       "WHERE id=? AND image_hash IS NULL AND payload=?");
        update.addBindValue(stored.payload);
        update.addBindValue(stored.hash);
        update.addBindValue(stored.size);
        update.addBindValue(cursor);
        update.addBindValue(payload);
        if (!update.exec()) break;
    }
    const QDir dir(directory(db));
    if (linked(QFileInfo(dir.path()))) return;
    QDirIterator files(dir.path(), QDir::Files | QDir::NoSymLinks);
    int count = 0;
    while (!cancelled && !deadline.hasExpired() && ++count <= MaxEntries && files.hasNext()) {
        const auto info = files.nextFileInfo();
        const auto hash = info.completeBaseName();
        if (!validHash(hash) || info.suffix() != "png" || linked(info)) continue;
        QMutexLocker lock(&publicationLock());
        QSqlQuery refs(db);
        refs.prepare("SELECT EXISTS(SELECT 1 FROM clipboard_items WHERE image_hash=?)");
        refs.addBindValue(hash);
        if (!refs.exec() || !refs.next()) return;
        if (!refs.value(0).toBool() && !cancelled && !linked(QFileInfo(dir.path()))) QFile::remove(info.filePath());
    }
}
}
