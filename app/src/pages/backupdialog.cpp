#include "backupdialog.h"
#include "data/workspacebackup.h"
#include "ui/fileoperation.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QMessageBox>
#include <QStandardPaths>

std::shared_ptr<WorkspaceBackup> BackupDialog::run(QWidget *parent, bool restore)
{
    const auto filter = QStringLiteral("Orchestrate 备份 (*.orbk)");
    const QDir folder(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    const auto suggested = folder.filePath("Orchestrate-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".orbk");
    auto path = restore ? QFileDialog::getOpenFileName(parent, QStringLiteral("选择可信的备份"), folder.path(), filter)
        : QFileDialog::getSaveFileName(parent, QStringLiteral("备份已保存的数据"), suggested, filter);
    if (path.isEmpty()) return {};
    auto job = std::make_shared<WorkspaceBackup>(QDir(QCoreApplication::applicationDirPath()));
    const auto error = FileOperation::run(parent, restore ? QStringLiteral("验证备份") : QStringLiteral("完整备份"),
        restore ? QStringLiteral("正在校验文件和数据库，当前数据保持不变…")
                : QStringLiteral("正在备份已保存的内容，请等待写入完成…"),
        [job, path, restore] { return restore ? job->prepare(path) : job->create(path); },
        [job] { job->cancel(); });
    if (!error.isEmpty()) {
        QMessageBox::warning(parent, restore ? QStringLiteral("未恢复数据") : QStringLiteral("未完成备份"), error);
        return {};
    }
    if (!restore) {
        QMessageBox::information(parent, QStringLiteral("已完成备份"), QDir::toNativeSeparators(path));
        return {};
    }
    if (QMessageBox::warning(parent, QStringLiteral("恢复并重启"),
            QStringLiteral("将用所选备份替换当前数据和工具状态，并在程序目录保留恢复前副本。\n"
                           "备份含工具命令和剪贴板内容，请确认来源可信，并先停止外部任务和关机倒计时。\n\n"
                           "是否从以下文件恢复并重启？\n%1").arg(QDir::toNativeSeparators(path)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return {};
    return job;
}
