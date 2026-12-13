#include "commandidentityreconciler.h"
#include "commandparameters.h"

#include <QCryptographicHash>
#include <QHash>

namespace {
using ToolCommand = AppDatabase::ToolCommand;

QJsonObject executionParameter(const QJsonValue &value)
{
    const QJsonObject definition = value.toObject();
    QJsonObject result {
        {QStringLiteral("key"), definition.value(QStringLiteral("key"))},
        {QStringLiteral("type"), CommandParameters::type(definition)},
        {QStringLiteral("default"), definition.value(QStringLiteral("default"))},
        {QStringLiteral("required"), definition.value(QStringLiteral("required")).toBool(false)}
    };
    // These fields change substitution, state-derived values, constraints or
    // dynamic execution inputs. Labels, help text, units and placeholders do not.
    for (const auto &key : {QStringLiteral("state_key"), QStringLiteral("options_state_key"),
                            QStringLiteral("options_source"), QStringLiteral("min"),
                            QStringLiteral("max"), QStringLiteral("step"), QStringLiteral("true_value"),
                            QStringLiteral("false_value"), QStringLiteral("omit_empty"),
                            QStringLiteral("flag"), QStringLiteral("exclusive_group"),
                            QStringLiteral("exclusive_required")}) {
        if (!definition.contains(key)) continue;
        if (key == QStringLiteral("options_source")) {
            auto source = definition.value(key).toObject();
            // These select only display labels; value keys/columns and every
            // transport/constraint field remain part of execution semantics.
            source.remove(QStringLiteral("label_key"));
            source.remove(QStringLiteral("label_column"));
            result.insert(key, source);
        } else {
            result.insert(key, definition.value(key));
        }
    }
    if (definition.contains(QStringLiteral("options"))) {
        QJsonArray options;
        for (const auto &option : definition.value(QStringLiteral("options")).toArray()) {
            options.append(option.isObject() ? option.toObject().value(QStringLiteral("value")) : option);
        }
        result.insert(QStringLiteral("options"), options);
    }
    return result;
}

QString executionDigest(const ToolCommand &command)
{
    QJsonArray parameters;
    for (const auto &parameter : command.parameters) parameters.append(executionParameter(parameter));
    // QJson provides deterministic, unambiguous encoding for ordered arguments
    // and canonical execution parameters. Display text and self_popup are absent.
    QJsonArray semantics {
        QStringLiteral("orchestrate-command-execution/v2"),
        command.executable,
        QJsonArray::fromStringList(command.arguments),
        parameters,
        command.interactive,
        command.highRisk,
        command.enabled,
        command.background,
        command.background ? command.backgroundTimeoutSeconds : 0
    };
    if (command.control) semantics.append(QStringLiteral("control"));
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(semantics).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

QString storedStableKey(const AppDatabase::AutomationTool &tool, const ToolCommand &command)
{
    if (!command.stableKey.isEmpty()) return command.stableKey;
    if (!command.declarationId.trimmed().isEmpty()) {
        return CommandIdentityReconciler::explicitStableKey(command.declarationId);
    }
    if (tool.id > 0 && command.id > 0) {
        return CommandIdentity::legacyDatabaseKey(tool.id, command.id);
    }
    return {};
}
} // namespace

QString CommandIdentityReconciler::explicitStableKey(const QString &declarationId)
{
    return QStringLiteral("id:") + declarationId;
}

QString CommandIdentityReconciler::anonymousStableKey(const ToolCommand &command)
{
    return QStringLiteral("anon:") + executionDigest(command);
}

ManifestUpdatePlan CommandIdentityReconciler::plan(
    const AppDatabase::AutomationTool &currentTool,
    const QList<AppDatabase::ToolCommand> &currentCommands,
    const ManifestParser::Manifest &incoming) const
{
    ManifestUpdatePlan result;
    result.tool = incoming.tool;
    result.tool.id = currentTool.id;
    result.commands = incoming.commands;

    const int oldCount = currentCommands.size();
    const int newCount = result.commands.size();
    QList<int> oldToNew(oldCount, -1);
    QList<int> newToOld(newCount, -1);
    QList<QString> oldKeys;
    QList<QString> oldDigests;
    QList<QString> candidates;
    QList<QString> newDigests;
    QList<bool> eligible;
    oldKeys.reserve(oldCount);
    oldDigests.reserve(oldCount);
    candidates.reserve(newCount);
    newDigests.reserve(newCount);
    eligible.reserve(newCount);

    QHash<QString, int> oldKeyCounts;
    QHash<QString, int> oldDigestCounts;
    for (const auto &command : currentCommands) {
        const QString key = storedStableKey(currentTool, command);
        const QString digest = executionDigest(command);
        oldKeys.append(key);
        oldDigests.append(digest);
        if (!key.isEmpty()) ++oldKeyCounts[key];
        ++oldDigestCounts[digest];
    }

    QHash<QString, int> candidateCounts;
    QHash<QString, int> newDigestCounts;
    for (int i = 0; i < newCount; ++i) {
        const auto &command = result.commands.at(i);
        const bool explicitId = !command.declarationId.trimmed().isEmpty();
        const QString candidate = explicitId ? explicitStableKey(command.declarationId)
                                             : anonymousStableKey(command);
        const QString digest = executionDigest(command);
        candidates.append(candidate);
        newDigests.append(digest);
        eligible.append(true);
        ++candidateCounts[candidate];
        ++newDigestCounts[digest];
    }

    // Duplicate identities cannot be matched safely. They remain runnable and
    // receive database-generated legacy keys when the plan is saved.
    for (int i = 0; i < newCount; ++i) {
        if (candidateCounts.value(candidates.at(i)) <= 1) continue;
        eligible[i] = false;
        const bool explicitId = candidates.at(i).startsWith(QStringLiteral("id:"));
        result.issues.append({
            explicitId ? CommandIdentityIssueKind::DuplicateDeclarationId
                       : CommandIdentityIssueKind::DuplicateAnonymousSemantics,
            i,
            explicitId
                ? QStringLiteral("命令“%1”的声明 id 重复，提醒已默认关闭。").arg(result.commands.at(i).name)
                : QStringLiteral("命令“%1”的匿名执行语义重复，提醒已默认关闭。").arg(result.commands.at(i).name)
        });
    }

    const ToolIdentity oldIdentity = ToolIdentity::fromTool(currentTool);
    const ToolIdentity newIdentity = ToolIdentity::fromTool(incoming.tool);
    const bool sameToolIdentity = oldIdentity == newIdentity;

    // Explicit ids and already-established anonymous keys take precedence over
    // semantic compatibility matching.
    if (sameToolIdentity) {
        for (int i = 0; i < newCount; ++i) {
            if (!eligible.at(i) || candidateCounts.value(candidates.at(i)) != 1
                || oldKeyCounts.value(candidates.at(i)) != 1) continue;
            for (int oldIndex = 0; oldIndex < oldCount; ++oldIndex) {
                if (oldToNew.at(oldIndex) < 0 && oldKeys.at(oldIndex) == candidates.at(i)) {
                    oldToNew[oldIndex] = i;
                    newToOld[i] = oldIndex;
                    break;
                }
            }
        }

        // A legacy row has no manifest key yet. Its first reload may assign
        // either a unique anonymous key or an explicit id. Established anonymous
        // keys may upgrade to explicit ids, but never infer a lost/changed id.
        for (int i = 0; i < newCount; ++i) {
            if (!eligible.at(i) || newToOld.at(i) >= 0) continue;
            const bool explicitId = candidates.at(i).startsWith(QStringLiteral("id:"));
            const QString digest = newDigests.at(i);
            if (newDigestCounts.value(digest) != 1 || oldDigestCounts.value(digest) != 1) continue;
            for (int oldIndex = 0; oldIndex < oldCount; ++oldIndex) {
                const QString &oldKey = oldKeys.at(oldIndex);
                const bool compatible = oldKey.startsWith(QStringLiteral("legacy-db:"))
                    || (explicitId && oldKey.startsWith(QStringLiteral("anon:")));
                if (compatible && oldToNew.at(oldIndex) < 0 && oldDigests.at(oldIndex) == digest) {
                    oldToNew[oldIndex] = i;
                    newToOld[i] = oldIndex;
                    break;
                }
            }
        }
    }

    for (int i = 0; i < newCount; ++i) {
        auto &command = result.commands[i];
        command.toolId = currentTool.id;
        command.stableKey = eligible.at(i) ? candidates.at(i) : QString();
        const int oldIndex = newToOld.at(i);
        if (oldIndex >= 0) {
            const auto &old = currentCommands.at(oldIndex);
            command.id = old.id;
            command.notificationEnabled = old.notificationEnabled && !old.selfPopup && !command.selfPopup;
        } else {
            command.id = 0;
            command.notificationEnabled = false;
            if (eligible.at(i)
                && (newDigestCounts.value(newDigests.at(i)) > 1 || oldDigestCounts.value(newDigests.at(i)) > 1)) {
                result.issues.append({
                    CommandIdentityIssueKind::AmbiguousCompatibilityMatch,
                    i,
                    QStringLiteral("命令“%1”无法唯一匹配旧命令，提醒已默认关闭。").arg(command.name)
                });
            }
        }
    }

    for (int oldIndex = 0; oldIndex < oldCount; ++oldIndex) {
        if (oldKeys.at(oldIndex).isEmpty()) continue;
        CommandPreferenceChange change;
        change.previous = {oldIdentity, oldKeys.at(oldIndex)};
        const int newIndex = oldToNew.at(oldIndex);
        if (newIndex < 0) {
            change.action = CommandPreferenceAction::Delete;
        } else {
            change.action = CommandPreferenceAction::Upsert;
            change.current = {newIdentity, result.commands.at(newIndex).stableKey};
            change.enabled = result.commands.at(newIndex).notificationEnabled;
        }
        result.preferenceChanges.append(change);
    }
    return result;
}
