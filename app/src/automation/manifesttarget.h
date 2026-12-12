#pragma once
#include "commandlaunch.h"
#include "posixregistration.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QStringDecoder>
#include <QTimer>
#include <functional>
#include <utility>

// Resolve only the user-supplied declaration location. The remote script does
// not enumerate directories, inspect commands, or read the declaration itself.
namespace ManifestTarget {
inline QString script()
{
    return QString::fromLatin1(R"SH(set -eu
p=$1
case "$p" in
  '~') p="$HOME" ;;
  '~/'*) p="$HOME/${p#\~/}" ;;
  /*) ;;
  *) printf '%s\n' 'Use an absolute Linux file or ~/.' >&2; exit 2 ;;
esac
case "$p" in
  /*) ;;
  *) printf '%s\n' 'The declaration path must be absolute.' >&2; exit 2 ;;
esac
if [ -d "$p" ]; then
  printf '%s\n' 'Select a JSON declaration file, not a tool directory.' >&2
  exit 2
fi
parent=${p%/*}
if [ "$parent" = "$p" ]; then
  printf '%s\n' 'The declaration parent is invalid.' >&2
  exit 2
fi
[ -n "$parent" ] || parent=/
CDPATH= cd -P -- "$parent"
directory=$(pwd -P)
base=${p##*/}
case "$directory" in
  /) path=/$base ;;
  *) path=$directory/$base ;;
esac
user=$(id -un)
printf 'orchestrate-manifest-target-v1\000P\000%s\000D\000%s\000U\000%s\000' \
  "$path" "$directory" "$user"
)SH");
}

inline bool decode(const QByteArray &bytes, QJsonObject *target, QString *error)
{
    const auto fail = [&] {
        if (target) *target = QJsonObject();
        if (error) *error = QStringLiteral("声明目标返回的数据不完整或格式无效。");
        return false;
    };
    if (!target || bytes.size() > 1024 * 1024 || !bytes.endsWith('\0')) return fail();
    const auto fields = bytes.split('\0');
    if (fields.size() != 8 || fields[0] != "orchestrate-manifest-target-v1"
        || fields[1] != "P" || fields[3] != "D" || fields[5] != "U"
        || !fields[7].isEmpty()) return fail();
    const auto utf8 = [&](int index, QString *value) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        *value = decoder(fields[index]);
        return !decoder.hasError();
    };
    QString path, directory, user;
    if (!utf8(2, &path) || !utf8(4, &directory) || !utf8(6, &user)) return fail();
    if (!PosixRegistration::validUser(user)
        || !PosixRegistration::validPath(path) || !path.startsWith('/')
        || !PosixRegistration::validPath(directory) || !directory.startsWith('/')
        || QDir::cleanPath(path) != path || QDir::cleanPath(directory) != directory) return fail();
    const int slash = path.lastIndexOf('/');
    const QString parent = slash <= 0 ? QStringLiteral("/") : path.left(slash);
    if (parent != directory) return fail();
    *target = {{"path", path}, {"directory", directory}, {"user", user}};
    if (error) error->clear();
    return true;
}

inline CommandLaunch::Spec launch(const AppDatabase::AutomationTool &tool)
{
    auto target = tool;
    target.workingDirectory.clear();
    target.environment = {};
    AppDatabase::ToolCommand command;
    command.executable = QStringLiteral("sh");
    const QStringList arguments {QStringLiteral("-c"), script(),
        QStringLiteral("orchestrate-manifest-target"), tool.registrationPath};
    return CommandLaunch::build(target, command, arguments);
}

using Callback = std::function<void(bool, const QJsonObject &, const QString &)>;
inline void prepare(QObject *context, const AppDatabase::AutomationTool &tool, Callback callback)
{
    if (tool.targetType == "windows-local") {
        QJsonObject prepared;
        QString error;
        const QString supplied = tool.registrationPath;
        if (supplied.trimmed().isEmpty() || !QDir::isAbsolutePath(supplied)) {
            error = QStringLiteral("本地声明须使用 Windows 绝对路径。");
        } else if (QFileInfo(supplied).isDir()) {
            error = QStringLiteral("请选择 JSON 声明文件，而不是工具目录。");
        } else {
            const QString path = QDir::cleanPath(
                QDir::fromNativeSeparators(QFileInfo(supplied).absoluteFilePath()));
            const QString directory = QDir::cleanPath(
                QDir::fromNativeSeparators(QFileInfo(path).absolutePath()));
            prepared = {{"path", path}, {"directory", directory}, {"user", QString()}};
        }
        const bool ok = error.isEmpty();
        QTimer::singleShot(0, context, [callback = std::move(callback), prepared, error, ok] {
            callback(ok, ok ? prepared : QJsonObject(), error);
        });
        return;
    }
    QString error;
    if (tool.targetType == "wsl") {
        if (!WslProcess::validDistribution(tool.wslDistribution)
            || (!tool.wslUser.isEmpty() && !PosixRegistration::validUser(tool.wslUser)))
            error = QStringLiteral("请填写有效的 WSL 发行版及用户。");
    } else if (tool.targetType == "ssh") {
        if (!SshConnection::validHost(tool.sshHost)
            || (!tool.sshUser.isEmpty() && !PosixRegistration::validUser(tool.sshUser)))
            error = QStringLiteral("请填写有效的 SSH 主机及用户。");
    } else error = QStringLiteral("不支持的工具执行目标。");
    const QString &path = tool.registrationPath;
    if (error.isEmpty() && (!PosixRegistration::validPath(path)
        || !(path.startsWith('/') || path == "~" || path.startsWith("~/"))))
        error = QStringLiteral("声明路径须为 Linux 绝对路径或 ~/ 开头的路径。");
    if (!error.isEmpty()) {
        QTimer::singleShot(0, context, [callback = std::move(callback), error] {
            callback(false, {}, error);
        });
        return;
    }
    auto *process = new QProcess;
    CommandLaunch::configure(process, launch(tool));
    ProcessCapture::capture(context, process, [callback = std::move(callback)](bool ok,
        const QByteArray &bytes, const QString &failure) {
        QJsonObject prepared;
        QString error = failure;
        if (ok) ok = decode(bytes, &prepared, &error);
        callback(ok, prepared, error);
    }, QStringLiteral("声明目标"), 30000);
}
}