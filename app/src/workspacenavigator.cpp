#include "workspacenavigator.h"

#include "pages/automationpage.h"
#include "pages/projectspage.h"

WorkspaceNavigator::WorkspaceNavigator(AppDatabase *database, std::function<ProjectsPage *()> projects,
                                       std::function<AutomationPage *()> tools, NavigatePage navigatePage)
    : database_(database), projects_(std::move(projects)), tools_(std::move(tools)), navigatePage_(std::move(navigatePage))
{
}

bool WorkspaceNavigator::recordIfUserOpen(const RecentObjectRef &ref, AccessOrigin origin, QString *errorMessage)
{
    if (origin != AccessOrigin::UserOpen) return true;
    if (database_->workspaceRepository().recordOpen(ref, errorMessage)) return true;
    if (errorMessage) {
        *errorMessage = QStringLiteral("对象概览已打开，但最近访问保存失败：%1").arg(*errorMessage);
    }
    return false;
}

bool WorkspaceNavigator::removeConfirmedMissing(const RecentObjectRef &ref, const QString &description,
                                                QString *errorMessage)
{
    QString cleanupError;
    if (!database_->workspaceRepository().removeObject(ref, &cleanupError)) {
        if (errorMessage) *errorMessage = QStringLiteral("%1，且陈旧最近项清理失败：%2").arg(description, cleanupError);
        return false;
    }
    if (errorMessage) *errorMessage = description + QStringLiteral("，已移除失效的最近项。");
    return false;
}

bool WorkspaceNavigator::openProject(int projectId, AccessOrigin origin, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    const RecentObjectRef ref {RecentKind::Project, QString::number(projectId)};
    QString readError;
    const auto projects = database_->projects(&readError);
    if (!readError.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("暂时无法读取项目，当前页面和最近访问均未改变：%1").arg(readError);
        return false;
    }
    bool exists = false;
    for (const auto &project : projects) exists |= project.id == projectId;
    if (!exists) return removeConfirmedMissing(ref, QStringLiteral("项目不存在"), errorMessage);
    if (!projects_()->showProjectOverview(projectId, errorMessage)) return false;
    if (!navigatePage_(WorkspacePage::Projects, errorMessage)) return false;
    return recordIfUserOpen(ref, origin, errorMessage);
}

bool WorkspaceNavigator::openTool(const ToolIdentity &identity, AccessOrigin origin, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    const RecentObjectRef ref {RecentKind::Tool, identity.canonicalKey()};
    QString readError;
    const auto tools = database_->automationTools(0, &readError);
    if (!readError.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("暂时无法读取工具，当前页面和最近访问均未改变：%1").arg(readError);
        return false;
    }
    int matches = 0;
    for (const auto &tool : tools) {
        if (ToolIdentity::fromTool(tool) == identity) ++matches;
    }
    if (matches == 0) return removeConfirmedMissing(ref, QStringLiteral("工具不存在"), errorMessage);
    if (matches > 1) {
        if (errorMessage) *errorMessage = QStringLiteral("工具身份不唯一，未改变当前页面或最近访问。");
        return false;
    }
    if (!tools_()->showToolOverview(identity, errorMessage)) return false;
    if (!navigatePage_(WorkspacePage::Tools, errorMessage)) return false;
    return recordIfUserOpen(ref, origin, errorMessage);
}

bool WorkspaceNavigator::openToolKey(const QString &canonicalKey, AccessOrigin origin, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    const RecentObjectRef ref {RecentKind::Tool, canonicalKey};
    QString readError;
    const auto tools = database_->automationTools(0, &readError);
    if (!readError.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("暂时无法读取工具，当前页面和最近访问均未改变：%1").arg(readError);
        return false;
    }
    ToolIdentity resolved;
    int matches = 0;
    for (const auto &tool : tools) {
        const ToolIdentity identity = ToolIdentity::fromTool(tool);
        if (identity.canonicalKey() == canonicalKey) {
            resolved = identity;
            ++matches;
        }
    }
    if (matches == 0) return removeConfirmedMissing(ref, QStringLiteral("工具不存在"), errorMessage);
    if (matches > 1) {
        if (errorMessage) *errorMessage = QStringLiteral("工具身份不唯一，未改变当前页面或最近访问。");
        return false;
    }
    return openTool(resolved, origin, errorMessage);
}