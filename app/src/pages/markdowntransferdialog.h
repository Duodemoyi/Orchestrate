#pragma once

#include <QString>

class AppDatabase;
class HeadingTextEdit;
class QWidget;

namespace MarkdownTransferDialog {
void runPage(QWidget *parent, HeadingTextEdit &editor, const QString &name);
void runExportFolder(QWidget *parent, AppDatabase &database, int projectId, int folderId, const QString &folderName);
}
