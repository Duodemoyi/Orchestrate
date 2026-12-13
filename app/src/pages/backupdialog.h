#pragma once

#include <memory>

class QWidget;
class WorkspaceBackup;

namespace BackupDialog {
// Only a verified and explicitly confirmed restore returns a pending job.
std::shared_ptr<WorkspaceBackup> run(QWidget *parent, bool restore);
}
