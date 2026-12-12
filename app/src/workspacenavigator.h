#pragma once

#include "data/workspacerepository.h"
#include "workspacepage.h"

#include <functional>

class AppDatabase;
class AutomationPage;
class ProjectsPage;

class WorkspaceNavigator final
{
public:
    using NavigatePage = std::function<bool(WorkspacePage, QString *)>;

    WorkspaceNavigator(AppDatabase *database, ProjectsPage *projects, AutomationPage *tools,
                       NavigatePage navigatePage);

    bool openProject(int projectId, AccessOrigin origin, QString *errorMessage = nullptr);
    bool openTool(const ToolIdentity &identity, AccessOrigin origin, QString *errorMessage = nullptr);
    bool openToolKey(const QString &canonicalKey, AccessOrigin origin, QString *errorMessage = nullptr);

private:
    bool recordIfUserOpen(const RecentObjectRef &ref, AccessOrigin origin, QString *errorMessage);
    bool removeConfirmedMissing(const RecentObjectRef &ref, const QString &description, QString *errorMessage);

    AppDatabase *database_ = nullptr;
    ProjectsPage *projects_ = nullptr;
    AutomationPage *tools_ = nullptr;
    NavigatePage navigatePage_;
};