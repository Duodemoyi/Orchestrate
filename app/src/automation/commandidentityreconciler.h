#pragma once

#include "data/toolidentity.h"
#include "automation/manifestparser.h"

class CommandIdentityReconciler
{
public:
    ManifestUpdatePlan plan(const AppDatabase::AutomationTool &currentTool,
                            const QList<AppDatabase::ToolCommand> &currentCommands,
                            const ManifestParser::Manifest &incoming) const;

    static QString explicitStableKey(const QString &declarationId);
    static QString anonymousStableKey(const AppDatabase::ToolCommand &command);
};