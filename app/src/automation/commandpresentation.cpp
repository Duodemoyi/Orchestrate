#include "commandpresentation.h"

#include "commandparameters.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

namespace CommandPresentation {
namespace {

QString richText(const QString &text)
{
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

QString parameterTypeName(const QJsonObject &definition)
{
    const QString type = CommandParameters::type(definition);
    if (type == QStringLiteral("string")) return QStringLiteral("文本");
    if (type == QStringLiteral("integer")) return QStringLiteral("整数");
    if (type == QStringLiteral("time")) return QStringLiteral("时间");
    if (type == QStringLiteral("multichoice")) return QStringLiteral("多选");
    if (type == QStringLiteral("choice")) return QStringLiteral("选项");
    if (type == QStringLiteral("boolean")) return QStringLiteral("布尔值");
    if (type == QStringLiteral("readonly")) return QStringLiteral("只读");
    if (type == QStringLiteral("file")) return QStringLiteral("文件");
    if (type == QStringLiteral("directory")) return QStringLiteral("目录");
    if (type == QStringLiteral("number")) return QStringLiteral("数值");
    return type.isEmpty() ? QStringLiteral("未知类型") : type;
}

} // namespace

QString toolTip(const AppDatabase::ToolCommand &command)
{
    const QString title = command.name.trimmed().isEmpty() ? QStringLiteral("未命名命令") : richText(command.name);
    QString html = QStringLiteral("<qt><b>%1</b>").arg(title);

    if (!command.description.trimmed().isEmpty()) {
        html += QStringLiteral("<br>%1").arg(richText(command.description));
    }

    if (!command.parameters.isEmpty()) {
        QStringList parameters;
        for (const QJsonValue &value : command.parameters) {
            const QJsonObject definition = value.toObject();
            const QString key = definition.value(QStringLiteral("key")).toString();
            const QString label = definition.value(QStringLiteral("label")).toString();
            QString displayName = label.trimmed().isEmpty() ? key : label;
            if (displayName.trimmed().isEmpty()) displayName = QStringLiteral("未命名参数");

            QString line = QStringLiteral("%1（%2，%3）")
                .arg(richText(displayName), richText(parameterTypeName(definition)),
                     definition.value(QStringLiteral("required")).toBool() ? QStringLiteral("必填")
                                                                          : QStringLiteral("可选"));
            const QString description = definition.value(QStringLiteral("description")).toString();
            if (!description.trimmed().isEmpty()) {
                line += QStringLiteral("：%1").arg(richText(description));
            }
            parameters << line;
        }
        html += QStringLiteral("<br><br><b>参数</b><br>%1").arg(parameters.join(QStringLiteral("<br>")));
    }

    QStringList hints;
    if (command.control) hints << QStringLiteral("后台任务运行期间可用");
    if (command.highRisk) hints << QStringLiteral("高风险命令");
    if (command.interactive) hints << QStringLiteral("外部终端");
    if (command.background) {
        hints << (command.backgroundTimeoutSeconds > 0
            ? QStringLiteral("后台运行（超时时间：%1 秒）").arg(command.backgroundTimeoutSeconds)
            : QStringLiteral("后台运行"));
    }
    if (command.selfPopup) hints << QStringLiteral("自带弹窗提醒");
    if (!command.enabled) hints << QStringLiteral("已停用");
    if (!hints.isEmpty()) {
        html += QStringLiteral("<br><br><b>运行提示</b><br>%1").arg(hints.join(QStringLiteral("<br>")));
    }

    return html + QStringLiteral("</qt>");
}

QString notificationPreferenceHint(const AppDatabase::ToolCommand &command)
{
    return command.selfPopup ? QStringLiteral("该命令已自带弹窗提醒") : QString();
}

} // namespace CommandPresentation