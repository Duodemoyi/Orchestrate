#pragma once
#include "data/appdatabase.h"
#include "commandline.h"
#include "commandparameters.h"
#include <QJsonDocument>

namespace ToolConfiguration {
inline bool validEnvironment(const QJsonObject &environment, QString *error)
{
    static const QRegularExpression name(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    for (auto it = environment.begin(); it != environment.end(); ++it) {
        if (!name.match(it.key()).hasMatch() || !it.value().isString() || it.value().toString().contains(QChar::Null)) {
            if (error) *error = QStringLiteral("环境变量名须为字母、数字或下划线且不能以数字开头；值须为不含 NUL 的文本。");
            return false;
        }
    }
    return true;
}
inline QJsonObject command(const AppDatabase::ToolCommand &c)
{
    return {{"id",c.declarationId},{"stable_key",c.stableKey},
        {"name",c.name},{"description",c.description},{"executable",c.executable},
        {"arguments",QJsonArray::fromStringList(c.arguments)},{"parameters",c.parameters},
        {"interactive",c.interactive},{"high_risk",c.highRisk},{"enabled",c.enabled},
        {"self_popup",c.selfPopup},{"background",c.background},{"control",c.control},
        {"background_timeout_seconds",c.backgroundTimeoutSeconds}};
}
inline QJsonObject tool(const AppDatabase::AutomationTool &t)
{
    return {{"id",t.externalId},{"group_id",t.groupId},
        {"name",t.name},{"description",t.description},{"target_type",t.targetType},
        {"registration_path",t.registrationPath},{"state_path",t.statePath},{"working_directory",t.workingDirectory},
        {"ssh_host",t.sshHost},{"ssh_user",t.sshUser},{"wsl_distribution",t.wslDistribution},
        {"wsl_user",t.wslUser},{"environment",t.environment}};
}
inline QString snapshot(const AppDatabase::AutomationTool &t, const QList<AppDatabase::ToolCommand> &commands)
{
    auto object = tool(t); QJsonArray array;
    for (const auto &c : commands) array.append(command(c));
    object["commands"] = array;
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Indented));
}
inline QString description(const AppDatabase::AutomationTool &t, const QList<AppDatabase::ToolCommand> &commands,
                           const QString &groupLabel = {})
{
    QStringList lines {QStringLiteral("工具：%1").arg(t.name), t.description,
        QStringLiteral("声明 id：%1").arg(t.externalId),
        QStringLiteral("执行环境：%1").arg(t.targetType),
        QStringLiteral("声明路径：%1").arg(t.registrationPath),
        groupLabel.isEmpty() ? QStringLiteral("分组 id：%1").arg(t.groupId) : QStringLiteral("分组：%1").arg(groupLabel),
        QStringLiteral("工作目录：%1").arg(t.workingDirectory.isEmpty() ? QStringLiteral("默认目录") : t.workingDirectory),
        QStringLiteral("状态文件：%1").arg(t.statePath.isEmpty() ? QStringLiteral("未配置") : t.statePath)};
    if (t.targetType == "ssh") lines << QStringLiteral("SSH：%1  用户：%2").arg(t.sshHost, t.sshUser);
    if (t.targetType == "wsl") lines << QStringLiteral("WSL：%1  用户：%2").arg(t.wslDistribution, t.wslUser);
    for (auto it = t.environment.begin(); it != t.environment.end(); ++it) lines << QStringLiteral("环境变量：%1=%2").arg(it.key(), it.value().toString());
    lines << QString() << QStringLiteral("命令（按运行列表顺序，共 %1 条）").arg(commands.size());
    for (const auto &c : commands) {
        lines << QString() << QStringLiteral("%1 · %2 · %3%4").arg(c.name,
            c.enabled ? QStringLiteral("启用") : QStringLiteral("停用"),
            c.interactive ? QStringLiteral("外部终端") : QStringLiteral("应用内输出"),
            c.highRisk ? QStringLiteral(" · 运行前确认") : QString());
        lines << QStringLiteral("声明 id：%1；稳定键：%2").arg(c.declarationId, c.stableKey);
        lines << QStringLiteral("自带弹窗：%1；后台任务：%2；后台超时：%3 秒")
            .arg(c.selfPopup ? QStringLiteral("是") : QStringLiteral("否"),
                 c.background ? QStringLiteral("是") : QStringLiteral("否"))
            .arg(c.backgroundTimeoutSeconds);
        if (c.control) lines << QStringLiteral("控制命令，可在后台任务运行期间执行");
        if (!c.description.isEmpty()) lines << c.description;
        lines << CommandLine::join(QStringList{c.executable} + c.arguments);
        if (c.parameters.isEmpty()) lines << QStringLiteral("运行参数：无，直接运行");
        for (const auto &value : c.parameters) {
            const auto p = value.toObject();
            lines << QStringLiteral("参数：%1 {%2} · %3 · %4 · 默认：%5").arg(
                p.value("label").toString(p.value("key").toString()), p.value("key").toString(), p.value("type").toString(),
                p.value("required").toBool() ? QStringLiteral("必填") : QStringLiteral("可选"),
                CommandParameters::scalarText(p.value("default")));
            // Include constraints and source mappings so replacement is reviewable.
            lines << QString::fromUtf8(QJsonDocument(p).toJson(QJsonDocument::Compact));
        }
    }
    return lines.join('\n');
}
}
