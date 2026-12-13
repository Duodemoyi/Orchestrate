#include "backupdialog.h"
#include "data/workspacebackup.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {
class TransferDialog final : public QDialog
{
public:
    TransferDialog(QWidget *parent, WorkspaceBackup &job, bool restore)
        : QDialog(parent), job_(job)
    {
        setWindowTitle(restore ? QStringLiteral("验证备份") : QStringLiteral("完整备份"));
        auto *layout = new QVBoxLayout(this);
        label_ = new QLabel(restore ? QStringLiteral("正在校验文件和数据库，当前数据保持不变…")
                                   : QStringLiteral("正在备份已保存的内容，请等待写入完成…"), this);
        layout->addWidget(label_);
        auto *progress = new QProgressBar(this);
        progress->setRange(0, 0);
        layout->addWidget(progress);
        cancel_ = new QPushButton(QStringLiteral("取消"), this);
        layout->addWidget(cancel_, 0, Qt::AlignRight);
        connect(cancel_, &QPushButton::clicked, this, &TransferDialog::reject);
    }
    void reject() override
    {
        job_.cancel();
        cancel_->setEnabled(false);
        label_->setText(QStringLiteral("正在取消，请稍候…"));
    }
private:
    WorkspaceBackup &job_;
    QLabel *label_;
    QPushButton *cancel_;
};
}

std::shared_ptr<WorkspaceBackup> BackupDialog::run(QWidget *parent, bool restore)
{
    const auto filter = QStringLiteral("Orchestrate 备份 (*.orbk)");
    const QDir folder(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    const auto suggested = folder.filePath("Orchestrate-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".orbk");
    auto path = restore ? QFileDialog::getOpenFileName(parent, QStringLiteral("选择可信的备份"), folder.path(), filter)
        : QFileDialog::getSaveFileName(parent, QStringLiteral("备份已保存的数据"), suggested, filter);
    if (path.isEmpty()) return {};
    auto job = std::make_shared<WorkspaceBackup>(QDir(QCoreApplication::applicationDirPath()));
    TransferDialog progress(parent, *job, restore);
    QFutureWatcher<QString> watcher;
    QObject::connect(&watcher, &QFutureWatcher<QString>::finished, &progress, &QDialog::accept);
    watcher.setFuture(QtConcurrent::run([job, path, restore] {
        return restore ? job->prepare(path) : job->create(path);
    }));
    progress.exec();
    const auto error = watcher.result();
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
