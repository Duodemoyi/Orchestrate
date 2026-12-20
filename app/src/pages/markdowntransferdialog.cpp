#include "markdowntransferdialog.h"
#include "data/markdowntransfer.h"
#include "data/appdatabase.h"
#include "ui/fileoperation.h"
#include "widgets/headingtextedit.h"

#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QStandardPaths>

namespace {
QString documents()
{
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
}

bool completed(QWidget *parent, const MarkdownTransfer::Job &job, const QString &error)
{
    if (error.isEmpty()) return true;
    if (!job.wasCancelled()) QMessageBox::warning(parent, QStringLiteral("未完成 Markdown 操作"), error);
    return false;
}

void showMissing(QWidget *parent, int missing)
{
    if (missing) QMessageBox::warning(parent, QStringLiteral("部分插图未复制"),
        QStringLiteral("有 %1 处插图缺失、无法读取或位于导入目录之外，已保留原链接。").arg(missing));
}
}

void MarkdownTransferDialog::runPage(QWidget *parent, HeadingTextEdit &editor, const QString &name)
{
    auto *store = editor.imageStore();
    if (!store) return;
    MarkdownTransfer::Job job;
    const auto body = editor.toPlainText();
    const auto cancel = [&job] { job.cancel(); };
    if (body.trimmed().isEmpty()) {
        const auto path = QFileDialog::getOpenFileName(parent, QStringLiteral("导入 Markdown 到此页"), documents(),
                                                        QStringLiteral("Markdown 文件 (*.md *.markdown)"));
        if (path.isEmpty()) return;
        const auto error = FileOperation::run(parent, QStringLiteral("导入 Markdown"), QStringLiteral("正在读取正文和本地插图…"),
            [&job, path] { return job.importPage(path); }, cancel);
        if (!completed(parent, job, error)) return;
        if (editor.toPlainText() != body) {
            QMessageBox::warning(parent, QStringLiteral("未导入"), QStringLiteral("页面内容已变化，请在空页重试。"));
            return;
        }
        store->include(job.images);
        editor.replaceAsEdit(job.markdown);
        editor.setFocus();
    } else {
        QFileDialog picker(parent, QStringLiteral("导出此页为 Markdown"), documents());
        picker.setAcceptMode(QFileDialog::AcceptSave);
        picker.setDefaultSuffix("md");
        const auto styled = QStringLiteral("Markdown，保留颜色与图片布局（HTML） (*.md)");
        picker.setNameFilters({QStringLiteral("标准 Markdown (*.md)"), styled});
        picker.selectFile(MarkdownTransfer::filename(name) + ".md");
        if (picker.exec() != QDialog::Accepted || picker.selectedFiles().isEmpty()) return;
        const auto error = FileOperation::run(parent, QStringLiteral("导出此页"), QStringLiteral("正在写入正文和插图…"),
            [&job, path = picker.selectedFiles().first(), body, dir = store->directory(),
             pending = store->snapshot(), style = picker.selectedNameFilter() == styled] {
                return job.exportPage(path, body, dir, pending, style);
            }, cancel);
        if (!completed(parent, job, error)) return;
    }
    showMissing(parent, job.missing);
}

void MarkdownTransferDialog::runExportFolder(QWidget *parent, AppDatabase &database, int projectId,
                                             int folderId, const QString &folderName)
{
    if (folderId <= 0) return;
    const auto path = QFileDialog::getExistingDirectory(parent,
        QStringLiteral("批量导出「%1」中已保存的页面到…").arg(folderName), documents());
    if (path.isEmpty()) return;
    MarkdownTransfer::Job job;
    const auto error = FileOperation::run(parent, QStringLiteral("批量导出 Markdown"), QStringLiteral("正在按文件和页序导出…"),
        [&job, path, folderName, databasePath = database.databasePath(), projectId, folderId] {
            return job.exportFolder(path, folderName, databasePath, projectId, folderId);
        }, [&job] { job.cancel(); });
    if (!completed(parent, job, error)) return;
    showMissing(parent, job.missing);
    QMessageBox::information(parent, QStringLiteral("已批量导出"),
        QStringLiteral("已导出 %1 个文件，共 %2 页。\n%3").arg(job.files).arg(job.pages).arg(QDir::toNativeSeparators(job.output)));
}
