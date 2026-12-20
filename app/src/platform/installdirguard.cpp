#include "installdirguard.h"
#include "ui/fileoperation.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDirIterator>
#include <QFileDialog>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
bool within(const QString &root, const QString &path)
{
    if (root.isEmpty()) return false;
    const auto prefix = root.endsWith('/') ? root : root + '/';
    return path.compare(root, Qt::CaseInsensitive) == 0 || path.startsWith(prefix, Qt::CaseInsensitive);
}

QString protectedRoot(const QString &path)
{
    for (const auto *key : {"ProgramFiles", "ProgramFiles(x86)", "ProgramW6432", "SystemRoot", "WINDIR"}) {
        const auto root = QDir::cleanPath(QDir::fromNativeSeparators(qEnvironmentVariable(key)));
        if (within(root, path)) return root;
    }
    if (path.size() > 3 && path.at(1) == ':') {
        for (auto name : {"Program Files", "Program Files (x86)", "Windows"}) {
            const auto root = path.left(3) + name;
            if (within(root, path)) return root;
        }
    }
    return {};
}

bool linked(const QFileInfo &info)
{
#ifdef Q_OS_WIN
    const auto attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(info.absoluteFilePath().utf16()));
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return info.isSymbolicLink() || info.isJunction();
}

QString unusedDirectory(const QDir &parent)
{
    for (int i = 1; i <= 100; ++i) {
        const auto name = i == 1 ? QStringLiteral("Orchestrate") : QStringLiteral("Orchestrate-%1").arg(i);
        const QFileInfo candidate(parent.filePath(name));
        if (!candidate.exists() && !linked(candidate)) return candidate.absoluteFilePath();
    }
    return {};
}

QString copyPortable(const QDir &source, const QDir &stage, const std::atomic_bool &cancelled)
{
    constexpr qint64 maxBytes = 8LL << 30;
    QDeadlineTimer deadline(5 * 60 * 1000);
    int count = 0;
    qint64 total = 0;
    const auto interrupted = [&] { return cancelled.load() || deadline.hasExpired(); };
    const auto stopped = QStringLiteral("复制已取消或超时，原目录未修改。");
    QDirIterator it(source.path(), QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        if (interrupted()) return stopped;
        const auto entry = it.nextFileInfo();
        const auto relative = source.relativeFilePath(entry.absoluteFilePath());
        if (++count > 50000 || relative.count('/') >= 48 || relative.startsWith("../") || QDir::isAbsolutePath(relative))
            return QStringLiteral("目录层级过深或超过 5 万个条目，请手动迁移。");
        if (relative == "instance.lock" || entry.fileName().startsWith(".orchestrate-write-probe-")) continue;
        if (linked(entry) || !entry.isReadable() || (!entry.isFile() && !entry.isDir()))
            return QStringLiteral("无法复制链接或不可读的条目：%1。请手动迁移。").arg(relative);
        if (entry.isDir()) {
            if (!stage.mkpath(relative)) return QStringLiteral("无法创建目录：%1").arg(relative);
            continue;
        }
        const auto size = entry.size();
        if (size < 0 || size > maxBytes - total) return QStringLiteral("程序目录超过 8 GiB，请手动迁移。");
        total += size;
        QFile in(entry.absoluteFilePath()), out(stage.filePath(relative));
        if (!in.open(QIODevice::ReadOnly)) return in.errorString();
        if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return out.errorString();
        qint64 left = size;
        while (left > 0) {
            if (interrupted()) return stopped;
            const auto chunk = in.read(qMin<qint64>(left, 256 * 1024));
            if (chunk.isEmpty() || out.write(chunk) != chunk.size()) return QStringLiteral("无法复制文件：%1").arg(relative);
            left -= chunk.size();
        }
        if (in.size() != size || !out.flush()) return QStringLiteral("文件已变更或写入失败：%1").arg(relative);
    }
    return interrupted() ? stopped : QString();
}
} // namespace

namespace InstallDirGuard {
InstallDirCheck checkDirectory(const QString &directory)
{
    InstallDirCheck status;
    const QFileInfo info(directory);
    status.directory = info.absoluteFilePath();
    if (!protectedRoot(status.directory).isEmpty() || !protectedRoot(info.canonicalFilePath()).isEmpty()) {
        status.protectedSystemPath = true;
        status.reason = QStringLiteral("程序位于受保护的系统目录，可能影响数据保存和自动更新。");
        return status;
    }
    if (!info.isDir()) {
        status.reason = QStringLiteral("目录不存在。");
        return status;
    }
    QTemporaryFile probe(QDir(directory).filePath(".orchestrate-write-probe-XXXXXX"));
    status.writable = probe.open() && probe.write("ok") == 2 && probe.flush() && probe.remove();
    if (!status.writable)
        status.reason = QStringLiteral("无法在程序目录创建、写入或删除文件。%1").arg(probe.errorString());
    return status;
}

QString recommendedPortableDirectory()
{
    const auto base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return unusedDirectory(QDir(base.isEmpty() ? QDir::homePath() : base));
}

QString migratePortableDirectory(const QString &source, const QString &target, const std::atomic_bool &cancelled)
{
    if (source.isEmpty() || target.isEmpty()) return QStringLiteral("请指定有效的目录。");
    const QFileInfo src(source), dest(target);
    const auto from = src.canonicalFilePath();
    const auto parent = dest.dir().canonicalPath();
    const auto path = QDir(parent).filePath(dest.fileName());
    if (from.isEmpty() || !src.isDir() || QDir(from).isRoot()
        || from.compare(protectedRoot(from), Qt::CaseInsensitive) == 0)
        return QStringLiteral("请将便携版单独放在一个文件夹中。");
    if (parent.isEmpty() || dest.exists() || linked(dest) || within(from, path) || within(from, dest.absoluteFilePath())
        || !protectedRoot(path).isEmpty() || !protectedRoot(dest.absoluteFilePath()).isEmpty())
        return QStringLiteral("请使用程序目录之外、尚不存在且不受保护的新目录。");
    QTemporaryDir stage(QDir(parent).filePath(".orchestrate-copy-XXXXXX"));
    if (!stage.isValid()) return stage.errorString();
    auto error = copyPortable(QDir(from), QDir(stage.path()), cancelled);
    if (!error.isEmpty()) return error;
    if (cancelled || !QDir().rename(stage.path(), path))
        return QStringLiteral("复制取消或目标已被占用，未替换已有目录。");
    stage.setAutoRemove(false);
    return {};
}

bool ensureWritableOrMigrate(const QString &appDir, const QString &executable, QWidget *parent)
{
    const auto status = checkDirectory(appDir);
    if (status.writable) return true;
    // During update verification the updater owns rollback. Never start a copy in another location.
    if (QCoreApplication::arguments().contains("--update-health-file")) return false;
    for (;;) {
        const auto recommended = recommendedPortableDirectory();
        QMessageBox box(QMessageBox::Warning, QStringLiteral("请选择可写的程序目录"), status.reason,
                        QMessageBox::NoButton, parent);
        box.setTextFormat(Qt::PlainText);
        box.setInformativeText(QStringLiteral("将复制整个程序目录（包括数据），从新位置启动并保留原件。"
                                              "请先停止外部任务。\n\n当前目录：%1\n推荐目录：%2")
                                   .arg(QDir::toNativeSeparators(status.directory), QDir::toNativeSeparators(recommended)));
        auto *copy = box.addButton(QStringLiteral("复制到推荐目录"), QMessageBox::AcceptRole);
        copy->setEnabled(!recommended.isEmpty());
        auto *choose = box.addButton(QStringLiteral("选择其他位置…"), QMessageBox::ActionRole);
        auto *quit = box.addButton(QStringLiteral("退出"), QMessageBox::RejectRole);
        box.setDefaultButton(quit);
        box.exec();
        QString target;
        if (box.clickedButton() == copy) target = recommended;
        else if (box.clickedButton() == choose) {
            auto base = QFileDialog::getExistingDirectory(parent, QStringLiteral("选择保存位置，将新建 Orchestrate 文件夹"));
            if (base.isEmpty()) continue;
            target = unusedDirectory(QDir(base));
        } else return false;
        std::atomic_bool cancelled = false;
        const auto error = FileOperation::run(parent, QStringLiteral("迁移便携版"), QStringLiteral("正在复制程序和数据…"),
            [&] { return migratePortableDirectory(status.directory, target, cancelled); },
            [&] { cancelled = true; });
        if (cancelled && !error.isEmpty()) continue;
        if (!error.isEmpty()) {
            QMessageBox::warning(parent, QStringLiteral("未完成迁移"), error);
            continue;
        }
        if (!QProcess::startDetached(QDir(target).filePath(QFileInfo(executable).fileName()), {}, target))
            QMessageBox::information(parent, QStringLiteral("已复制"), QStringLiteral("请从新目录手动启动：\n%1").arg(QDir::toNativeSeparators(target)));
        return false;
    }
}
} // namespace InstallDirGuard
