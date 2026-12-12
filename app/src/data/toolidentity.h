#pragma once

#include "appdatabase.h"

#include <QJsonArray>
#include <QJsonDocument>

// The complete execution target is part of a tool identity. Paths, working
// directories and display text deliberately do not participate in it.
struct ExecutionTarget {
    QString targetType;
    QString wslDistribution;
    QString wslUser;
    QString sshHost;
    QString sshUser;

    ExecutionTarget normalized() const
    {
        ExecutionTarget result = *this;
        if (targetType == QStringLiteral("wsl")) {
            result.sshHost.clear();
            result.sshUser.clear();
        } else if (targetType == QStringLiteral("ssh")) {
            result.wslDistribution.clear();
            result.wslUser.clear();
        } else {
            // A local Windows target has no remote identity. Stale fields left by
            // an earlier editor must not split preferences, recents or async guards.
            result.wslDistribution.clear();
            result.wslUser.clear();
            result.sshHost.clear();
            result.sshUser.clear();
        }
        return result;
    }

    bool operator==(const ExecutionTarget &other) const
    {
        return normalized().targetType == other.normalized().targetType
            && normalized().wslDistribution == other.normalized().wslDistribution
            && normalized().wslUser == other.normalized().wslUser
            && normalized().sshHost == other.normalized().sshHost
            && normalized().sshUser == other.normalized().sshUser;
    }
};

struct ToolIdentity {
    QString declarationId;
    ExecutionTarget target;

    static ToolIdentity fromTool(const AppDatabase::AutomationTool &tool)
    {
        return {tool.externalId,
                ExecutionTarget{tool.targetType, tool.wslDistribution, tool.wslUser,
                                tool.sshHost, tool.sshUser}.normalized()};
    }

    static AppDatabase::AutomationTool normalizedTool(AppDatabase::AutomationTool tool)
    {
        const auto target = ExecutionTarget{tool.targetType, tool.wslDistribution, tool.wslUser,
                                            tool.sshHost, tool.sshUser}.normalized();
        tool.wslDistribution = target.wslDistribution;
        tool.wslUser = target.wslUser;
        tool.sshHost = target.sshHost;
        tool.sshUser = target.sshUser;
        return tool;
    }

    QString canonicalKey() const
    {
        const auto normalizedTarget = target.normalized();
        const QJsonArray fields {declarationId, normalizedTarget.targetType,
                                 normalizedTarget.wslDistribution, normalizedTarget.wslUser,
                                 normalizedTarget.sshHost, normalizedTarget.sshUser};
        return QString::fromUtf8(QJsonDocument(fields).toJson(QJsonDocument::Compact));
    }

    bool operator==(const ToolIdentity &other) const
    {
        return declarationId == other.declarationId && target == other.target;
    }
};

struct CommandIdentity {
    ToolIdentity tool;
    QString stableKey;

    static QString legacyDatabaseKey(int toolRowId, int commandRowId)
    {
        return QStringLiteral("legacy-db:%1:%2").arg(toolRowId).arg(commandRowId);
    }

    bool operator==(const CommandIdentity &other) const
    {
        return tool == other.tool && stableKey == other.stableKey;
    }
};

enum class CommandPreferenceAction {
    Upsert,
    Delete
};

struct CommandPreferenceChange {
    CommandPreferenceAction action = CommandPreferenceAction::Delete;
    CommandIdentity previous;
    CommandIdentity current;
    bool enabled = false;
};

enum class CommandIdentityIssueKind {
    DuplicateDeclarationId,
    DuplicateAnonymousSemantics,
    AmbiguousCompatibilityMatch
};

struct CommandIdentityIssue {
    CommandIdentityIssueKind kind = CommandIdentityIssueKind::AmbiguousCompatibilityMatch;
    int commandIndex = -1;
    QString message;
};

// This data-layer plan is consumed by ToolRepository. The automation-layer
// reconciler creates it, so the data layer never depends on automation.
struct ManifestUpdatePlan {
    AppDatabase::AutomationTool tool;
    QList<AppDatabase::ToolCommand> commands;
    QList<CommandPreferenceChange> preferenceChanges;
    QList<CommandIdentityIssue> issues;
    // Only an explicit first-import/built-in-adoption decision may override a
    // group. A positive id selects an existing group; otherwise groupName is
    // resolved or created in the same transaction as the declaration.
    bool groupOverride = false;
    int groupId = 0;
    QString groupName;
    bool rememberBuiltinGroup = false;
};