#include "workspacebackup.h"
#include "appdatabase.h"
#include "clipboardimages.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
constexpr auto Database = "data/orchestrate.sqlite3";
constexpr auto Pending = ".orchestrate-restore-pending";
constexpr qint64 MaxBytes = 8LL << 30;
constexpr int MaxEntries = 50000;
constexpr int MaxPathBytes = 2048;
constexpr int ChunkSize = 256 * 1024;
constexpr int MaxTools = 1024;
const QByteArray Signature("Orchestrate-Backup/1\n");
const QString Invalid = QStringLiteral("备份不完整、已损坏或包含不支持的路径。");
const QString Limit = QStringLiteral("备份超出限制（8 GiB、5 万个条目或 1024 个工具）。");
const QString Cancelled = QStringLiteral("操作已取消或超时。");

bool linked(const QFileInfo &info)
{
#ifdef Q_OS_WIN
    const auto attr = GetFileAttributesW(QDir::toNativeSeparators(info.absoluteFilePath()).toStdWString().c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return info.isSymLink() || info.isJunction();
}

bool validPart(const QString &part)
{
    static const QRegularExpression reserved(
        QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9¹²³])(?:\.|$)|[\x00-\x1f<>:"/\\|?*])"),
        QRegularExpression::CaseInsensitiveOption);
    return !part.isEmpty() && part.size() <= 255 && !part.endsWith('.') && !part.endsWith(' ')
        && !reserved.match(part).hasMatch();
}

bool sqliteSidecar(const QString &name)
{
    return name.compare("data/orchestrate.sqlite3-journal", Qt::CaseInsensitive) == 0
        || name.compare("data/orchestrate.sqlite3-wal", Qt::CaseInsensitive) == 0
        || name.compare("data/orchestrate.sqlite3-shm", Qt::CaseInsensitive) == 0;
}

bool allowed(const QString &name)
{
    const auto parts = name.split('/');
    if (parts.size() > 48) return false;
    for (const auto &part : parts) if (!validPart(part)) return false;
    if (parts.first() == "tools") return parts.size() >= 3 && parts[2] == "state";
    return parts.first() == "data" && !sqliteSidecar(name);
}

bool safeDirectory(const QFileInfo &info)
{
    return !linked(info) && info.isDir() && info.isReadable();
}

// Enumerate only immediate tool directories. Never descend through a junction.
QString roots(const QDir &root, QStringList &result)
{
    if (!safeDirectory(QFileInfo(root.filePath("data")))) return Invalid;
    result = {"data"};
    const QFileInfo tools(root.filePath("tools"));
    if (linked(tools)) return Invalid;
    if (!tools.exists()) return {};
    if (!safeDirectory(tools)) return Invalid;
    QDirIterator it(tools.absoluteFilePath(), QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    int count = 0;
    while (it.hasNext()) {
        if (++count > MaxTools) return Limit;
        const auto tool = it.nextFileInfo();
        if (!safeDirectory(tool) || !validPart(tool.fileName())) return Invalid;
        const auto name = "tools/" + tool.fileName() + "/state";
        const QFileInfo state(root.filePath(name));
        if (linked(state)) return Invalid;
        if (state.exists()) {
            if (!safeDirectory(state)) return Invalid;
            result.append(name);
        }
    }
    return {};
}

QString inspectDatabase(const QString &path, const QString &root, const std::atomic_bool &cancelled, const QString &snapshot = {})
{
    const QString name = QUuid::createUuid().toString();
    const auto inspect = [&]() -> QString {
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setConnectOptions("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=3000");
        db.setDatabaseName(path);
        if (!db.open()) return db.lastError().text();
        QSqlQuery query(db);
        if (!query.exec("PRAGMA user_version") || !query.next()
            || query.value(0).toInt() < 11 || query.value(0).toInt() > AppDatabase::CurrentSchemaVersion)
            return QStringLiteral("数据库版本不匹配，请使用与备份配套的程序。");
        const int schema = query.value(0).toInt();
        query.finish();
        if (!snapshot.isEmpty()) {
            query.prepare("VACUUM INTO ?");
            query.addBindValue(snapshot);
            if (!query.exec()) return query.lastError().text();
            return {};
        }
        if (schema >= 12 && !ClipboardImages::verify(db, root, cancelled))
            return cancelled ? Cancelled : QStringLiteral("剪贴板图片缺失或校验失败。");
        const auto tables = db.tables(QSql::Tables);
        if (schema >= 14 && !tables.contains("project_record_pages")) return Invalid;
        if (schema >= 15 && (!query.exec("SELECT 1 FROM project_work_records "
                                         "WHERE file_kind IS NULL OR file_kind NOT IN (0,1) LIMIT 1")
                             || query.next())) return Invalid;
        for (auto table : {"projects", "project_work_records", "project_record_folders", "app_settings",
                           "automation_tools", "tool_groups", "tool_commands", "command_notification_preferences",
                           "clipboard_tabs", "clipboard_items", "clipboard_folders", "workspace_recent_objects"})
            if (!tables.contains(table)) return Invalid;
        if (!query.exec("PRAGMA quick_check(1)") || !query.next() || query.value(0) != "ok"
            || !query.exec("PRAGMA foreign_key_check") || query.next()) return Invalid;
        return {};
    };
    const auto result = inspect();
    QSqlDatabase::removeDatabase(name);
    return result;
}

// Each entry has a little-endian path length, UTF-8 path and signed size (-1 for
// directories). A zero path length terminates the stream. The digest covers the
// header, metadata and payloads so corruption cannot redirect a valid file.
class Archive
{
public:
    Archive(QFileDevice &file, const std::atomic_bool &cancelled)
        : file_(file), cancelled_(cancelled), writing_(file.isWritable()) {}

    QString transfer(QByteArray &bytes)
    {
        if (cancelled_ || deadline_.hasExpired()) return Cancelled;
        if (writing_) {
            if (file_.write(bytes) != bytes.size()) return file_.errorString();
        } else if (file_.read(bytes.data(), bytes.size()) != bytes.size()) return Invalid;
        hash_.addData(bytes);
        return {};
    }

    QString header()
    {
        auto bytes = Signature;
        if (auto error = transfer(bytes); !error.isEmpty()) return error;
        return bytes == Signature ? QString() : Invalid;
    }

    QString entry(QString &name, qint64 &size)
    {
        auto bytes = name.toUtf8();
        if (bytes.size() > MaxPathBytes) return Invalid;
        QByteArray length(4, Qt::Uninitialized);
        qToLittleEndian<quint32>(bytes.size(), length.data());
        if (auto error = transfer(length); !error.isEmpty()) return error;
        auto n = qFromLittleEndian<quint32>(length.data());
        if (n > MaxPathBytes) return Invalid;
        if (!n) { name.clear(); return {}; }
        if (++count_ > MaxEntries) return Limit;
        bytes.resize(n);
        if (auto error = transfer(bytes); !error.isEmpty()) return error;
        name = QString::fromUtf8(bytes);
        if (name.toUtf8() != bytes || !allowed(name)) return Invalid;
        QByteArray value(8, Qt::Uninitialized);
        qToLittleEndian<qint64>(size, value.data());
        if (auto error = transfer(value); !error.isEmpty()) return error;
        size = qFromLittleEndian<qint64>(value.data());
        if (size < -1 || size > MaxBytes - total_) return Limit;
        if (size >= 0) total_ += size;
        return {};
    }

    QString payload(QFile &file, qint64 size)
    {
        QByteArray buffer;
        while (size > 0) {
            buffer.resize(qMin<qint64>(size, ChunkSize));
            if (writing_ && file.read(buffer.data(), buffer.size()) != buffer.size()) return Invalid;
            if (auto error = transfer(buffer); !error.isEmpty()) return error;
            if (!writing_ && file.write(buffer) != buffer.size()) return file.errorString();
            size -= buffer.size();
        }
        if (writing_ && !file.atEnd()) return QStringLiteral("备份期间文件已变化，请重试。");
        if (!writing_ && !file.flush()) return file.errorString();
        return {};
    }

    QString finish()
    {
        const auto digest = hash_.result();
        if (writing_) return file_.write(digest) == digest.size() ? QString() : file_.errorString();
        return file_.read(digest.size()) == digest && file_.atEnd() ? QString() : Invalid;
    }

private:
    QFileDevice &file_;
    const std::atomic_bool &cancelled_;
    bool writing_;
    QDeadlineTimer deadline_{10 * 60 * 1000};
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    qint64 total_ = 0;
    int count_ = 0;
};
}

WorkspaceBackup::WorkspaceBackup(const QDir &root) : root_(root) {}

QString WorkspaceBackup::create(const QString &destination)
{
    if (cancelled_) return Cancelled;
    QStringList paths;
    if (auto error = roots(root_, paths); !error.isEmpty()) return error;
    const QFileInfo target(destination);
    const auto parent = target.dir().canonicalPath();
    const auto root = root_.canonicalPath();
    if (target.suffix().compare("orbk", Qt::CaseInsensitive) || parent.isEmpty() || root.isEmpty()
        || linked(target) || (parent + '/').startsWith(root + "/data/", Qt::CaseInsensitive)
        || (parent + '/').startsWith(root + "/tools/", Qt::CaseInsensitive))
        return QStringLiteral("请将 .orbk 备份保存到 data 和 tools 目录之外。");
    QTemporaryDir temp;
    if (!temp.isValid()) return temp.errorString();
    const auto snapshot = temp.filePath("snapshot.sqlite3");
    const QFileInfo db(root_.filePath(Database));
    if (!db.isFile() || linked(db) || db.size() > MaxBytes) return Invalid;
    if (auto error = inspectDatabase(db.absoluteFilePath(), db.absolutePath(), cancelled_, snapshot); !error.isEmpty()) return error;
    if (auto error = inspectDatabase(snapshot, db.absolutePath(), cancelled_); !error.isEmpty()) return error;

    QSaveFile output(destination);
    if (!output.open(QIODevice::WriteOnly)) return output.errorString();
    Archive stream(output, cancelled_);
    if (auto error = stream.header(); !error.isEmpty()) return error;
    bool captured = false;
    std::function<QString(QString)> add = [&](QString path) -> QString {
        if (sqliteSidecar(path)) return {};
        const bool database = path == Database;
        const QFileInfo info(database ? snapshot : root_.filePath(path));
        if (linked(info) || !info.isReadable() || (!info.isFile() && !info.isDir())) return Invalid;
        qint64 size = info.isDir() ? -1 : info.size();
        if (auto error = stream.entry(path, size); !error.isEmpty()) return error;
        if (info.isDir()) {
            QDirIterator it(info.absoluteFilePath(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            while (it.hasNext()) {
                it.next();
                if (auto error = add(path + '/' + it.fileName()); !error.isEmpty()) return error;
            }
            return {};
        }
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) return file.errorString();
        if (database) captured = true;
        return stream.payload(file, size);
    };
    for (const auto &path : paths)
        if (auto error = add(path); !error.isEmpty()) return error;
    if (!captured) return Invalid;
    QString end;
    qint64 zero = 0;
    if (auto error = stream.entry(end, zero); !error.isEmpty()) return error;
    if (auto error = stream.finish(); !error.isEmpty()) return error;
    if (cancelled_) return Cancelled;
    return output.commit() ? QString() : output.errorString();
}

QString WorkspaceBackup::prepare(const QString &archive)
{
    incoming_.clear();
    staging_ = std::make_unique<QTemporaryDir>(root_.filePath(".restore-XXXXXX"));
    if (!staging_->isValid()) return staging_->errorString();
    const auto error = unpack(archive);
    if (!error.isEmpty()) staging_.reset();
    return error;
}

QString WorkspaceBackup::unpack(const QString &archive)
{
    QFile input(archive);
    if (!input.open(QIODevice::ReadOnly)) return input.errorString();
    Archive stream(input, cancelled_);
    if (auto error = stream.header(); !error.isEmpty()) return error;
    QSet<QString> directories;
    QSet<QString> seen;
    for (;;) {
        QString name;
        qint64 size = 0;
        if (auto error = stream.entry(name, size); !error.isEmpty()) return error;
        if (name.isEmpty()) break;
        const auto key = name.toCaseFolded();
        if (seen.contains(key)) return Invalid;
        seen.insert(key);
        const bool top = name == "data" || (name.startsWith("tools/") && name.count('/') == 2);
        if (top) {
            if (size != -1 || incoming_.size() > MaxTools) return Invalid;
            incoming_.append(name);
        } else if (!directories.contains(name.left(name.lastIndexOf('/')))) return Invalid;
        const auto path = staging_->filePath(name);
        if (QFileInfo::exists(path)) return Invalid;
        if (size == -1) {
            if (!QDir().mkpath(path)) return QStringLiteral("无法创建恢复目录。");
            directories.insert(name);
        } else {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return file.errorString();
            if (auto error = stream.payload(file, size); !error.isEmpty()) return error;
        }
    }
    if (auto error = stream.finish(); !error.isEmpty()) return error;
    if (cancelled_) return Cancelled;
    if (!QFileInfo(staging_->filePath(Database)).isFile()) return Invalid;
    if (auto error = inspectDatabase(staging_->filePath(Database), staging_->filePath("data"), cancelled_); !error.isEmpty()) return error;
    return cancelled_ ? Cancelled : QString();
}

QString WorkspaceBackup::pendingRestore(const QDir &root)
{
    if (!QFileInfo::exists(root.filePath(Pending))) return {};
    return QStringLiteral("上次恢复意外中断。请先检查程序目录中的 .orchestrate-restore-pending 和恢复前副本，"
                          "确认数据完整后再移除该标记。");
}

QString WorkspaceBackup::install(const std::function<bool(QString *)> &checkOpen)
{
    if (!staging_ || !staging_->isValid() || !incoming_.contains("data") || cancelled_) return Invalid;
    if (auto error = pendingRestore(root_); !error.isEmpty()) return error;
    const QFileInfo database(staging_->filePath(Database));
    if (!database.isFile() || linked(database) || database.size() <= 0) return Invalid;
    for (const auto &path : incoming_)
        if (!safeDirectory(QFileInfo(staging_->filePath(path)))) return Invalid;
    QStringList current;
    if (auto error = roots(root_, current); !error.isEmpty()) return error;
    QTemporaryDir previous(root_.filePath("Orchestrate-before-restore-XXXXXX"));
    if (!previous.isValid()) return previous.errorString();
    previous_ = previous.path();
    QFile marker(root_.filePath(Pending));
    const QByteArray locations = (previous_ + '\n' + staging_->path() + '\n').toUtf8();
    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return marker.errorString();
    if (marker.write(locations) != locations.size() || !marker.flush()) {
        marker.remove();
        return QStringLiteral("无法写入恢复标记。");
    }
    marker.close();
    previous.setAutoRemove(false);
    QList<QPair<QString, QString>> moved;
    auto move = [&](const QString &from, const QString &to) {
        if (!QDir().mkpath(QFileInfo(to).absolutePath()) || !QDir().rename(from, to)) return false;
        moved.append({from, to});
        return true;
    };
    const auto rollback = [&](const QString &reason) -> QString {
        bool complete = true;
        for (auto it = moved.crbegin(); it != moved.crend(); ++it)
            if (!QDir().rename(it->second, it->first)) complete = false;
        if (complete && marker.remove()) return reason + QStringLiteral(" 已回退到原数据。");
        staging_->setAutoRemove(false);
        return reason + QStringLiteral(" 回退未完成。请保留并检查 %1 和 %2。").arg(previous_, staging_->path());
    };
    for (const auto &path : current)
        if (!move(root_.filePath(path), previous.filePath(path)))
            return rollback(QStringLiteral("无法移出 %1，请关闭占用程序。").arg(path));
    for (const auto &path : incoming_)
        if (!move(staging_->filePath(path), root_.filePath(path)))
            return rollback(QStringLiteral("无法恢复 %1。").arg(path));
    QString error;
    if (!checkOpen(&error)) return rollback(QStringLiteral("恢复后数据库打开失败。") + error);
    if (!marker.remove()) return rollback(QStringLiteral("无法移除恢复标记。"));
    staging_.reset();
    return {};
}
