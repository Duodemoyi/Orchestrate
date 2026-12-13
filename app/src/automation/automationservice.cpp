#include "automationservice.h"
#include "commandarguments.h"
#include "commandidentityreconciler.h"
#include "commandlaunch.h"
#include "manifestparser.h"
#include "toolstatereader.h"
#include "optionssource.h"
#include "processcapture.h"
#include <QDateTime>
#include <limits>

namespace {
using ParsedManifest = ManifestParser::Manifest;
const QString kBuiltinGroupName = QStringLiteral("系统工具");
QString displayArgument(const QString &value)
{
    return value.contains(QLatin1Char(' ')) ? QStringLiteral("\"%1\"").arg(value) : value;
}

} // namespace

AutomationService::AutomationService(AppDatabase *database, QObject *parent)
    : QObject(parent), database_(database)
{
    runCoordinator_ = new RunCoordinator(this);
    connect(runCoordinator_, &RunCoordinator::notificationReady,
            this, &AutomationService::desktopNotificationRequested);
    connect(runCoordinator_, &RunCoordinator::runConverged,
            this, &AutomationService::handleRunConverged);
    connect(runCoordinator_, &RunCoordinator::stateReadRequested, this,
            [this](int toolId, const RunId &id) {
        if (activeRuns_.value(toolId) != id) return;
        AppDatabase::AutomationTool tool;
        if (!findTool(toolId, &tool) || tool.statePath.isEmpty()) {
            runCoordinator_->stateReadFailed(toolId);
            return;
        }
        // Existing reads stay single-flight; their completion enters the same
        // observe path whether this request was automatic or manually refreshed.
        refreshStateForTool(toolId);
    });

    // Only wake when a cached status expires; never poll tool state files.
    stateExpiryTimer_ = new QTimer(this);
    stateExpiryTimer_->setSingleShot(true);
    stateExpiryTimer_->setTimerType(Qt::PreciseTimer);
    connect(stateExpiryTimer_, &QTimer::timeout, this, &AutomationService::updateCachedStateExpiry);
}

bool AutomationService::busy(int toolId) const
{
    return controlsInFlight_.contains(toolId) || runCoordinator_->hasActiveRun(toolId)
        || !runningProcesses_.value(toolId).isNull();
}

bool AutomationService::canRun(int toolId, const AppDatabase::ToolCommand &command) const
{
    if (!command.control) return !busy(toolId);
    if (command.background || command.interactive || controlsInFlight_.contains(toolId)
        || !runningProcesses_.value(toolId).isNull()) return false;
    return !runCoordinator_->hasActiveRun(toolId)
        || runKinds_.value(activeRun(toolId).toString()) == RunKind::Background;
}

void AutomationService::runControl(AppDatabase::AutomationTool tool, const AppDatabase::ToolCommand &command,
                                   const QStringList &arguments)
{
    const int toolId = tool.id;
    const RunId target = activeRun(toolId);
    tool.environment.insert(QStringLiteral("ORCHESTRATE_TARGET_RUN_ID"), target.toString());
    auto *process = new QProcess;
    CommandLaunch::configure(process, CommandLaunch::build(tool, command, arguments));
    controlsInFlight_.insert(toolId);
    // A control can outlive the background result. It never owns the main run or its timers.
    if (!target.isValid()) {
        RunRecord record;
        record.title = command.name;
        record.running = true;
        record.status = QStringLiteral("运行中…");
        runRecords_.insert(toolId, record);
    }
    appendRunOutput(toolId, QStringLiteral("\n› %1\n").arg(command.name));
    emit runChanged(toolId, !target.isValid());
    ProcessCapture::capture(this, process, [this, toolId, tool, command, target](
            bool ok, const QByteArray &output, const QString &error) {
        if (!target.isValid()) {
            auto &record = runRecords_[toolId];
            record.running = false;
            record.failed = !ok;
            record.status = ok ? QStringLiteral("已完成") : QStringLiteral("控制命令失败");
        }
        appendRunOutput(toolId, (ok ? QString::fromUtf8(output).trimmed() : error) + '\n');
        controlsInFlight_.remove(toolId);
        emit runChanged(toolId);
        refreshStateForTool(toolId);
        if (command.notificationEnabled && !command.selfPopup) {
            emit desktopNotificationRequested({RunId::create(), toolId,
                ok ? RunOutcomeKind::Succeeded : RunOutcomeKind::Failed,
                tool.name, command.name, ToolIdentity::fromTool(tool).canonicalKey()});
        }
    }, command.name, 15000);
}

void AutomationService::invalidate(int toolId, bool forgetRun)
{
    stateCache_.remove(toolId);
    stateErrors_.remove(toolId);
    if (forgetRun) runRecords_.remove(toolId);
    updateCachedStateExpiry();
}

void AutomationService::readOptions(QObject *context, const AppDatabase::AutomationTool &tool,
                                    const QJsonObject &source, const QHash<QString, QString> &values,
                                    OptionsCallback callback)
{
    OptionsSource::read(context, tool, source, values, std::move(callback));
}

void AutomationService::readFormState(QObject *context, const AppDatabase::AutomationTool &tool,
                                      StateCallback callback)
{
    ToolStateReader::read(context, tool,
        [this, tool, callback](bool success, const QJsonObject &state, const QString &error) {
            AppDatabase::AutomationTool current;
            if (!findTool(tool.id, &current) || current.externalId != tool.externalId
                || current.statePath != tool.statePath || !current.sameExecutionTarget(tool)) {
                callback(false, {}, QStringLiteral("工具注册已变化，请关闭表单后重新打开。"));
                return;
            }
            callback(success, state, error);
        });
}

void AutomationService::readRegistration(const AppDatabase::AutomationTool &tool,
    std::function<void(bool, const QByteArray &, const QString &)> complete)
{
    if (tool.targetType == QStringLiteral("wsl"))
        WslProcess::capture(this, WslProcess::arguments(tool.wslDistribution, tool.wslUser,
            QStringLiteral("cat"), {QStringLiteral("--"), tool.registrationPath}), complete);
    else if (tool.targetType == QStringLiteral("ssh"))
        SshConnection::capture(this, tool.sshHost, tool.sshUser,
            QStringLiteral("cat -- %1").arg(CommandLaunch::posixQuote(tool.registrationPath)), complete);
    else
        FileAccess::request(this, QStringLiteral("read"), tool.registrationPath, complete);
}

bool AutomationService::hasRunningCommands() const
{
    if (!activeRuns_.isEmpty() || !controlsInFlight_.isEmpty()) return true;
    for (const auto &process : runningProcesses_) {
        if (process && process->state() != QProcess::NotRunning) return true;
    }
    return false;
}

void AutomationService::handleRunConverged(const RunId &id, RunOutcomeKind outcome)
{
    const auto kindIt = runKinds_.find(id.toString());
    if (kindIt == runKinds_.end()) return;
    const RunKind kind = kindIt.value();
    runKinds_.erase(kindIt);

    int toolId = 0;
    for (auto it = activeRuns_.begin(); it != activeRuns_.end(); ++it) {
        if (it.value() == id) {
            toolId = it.key();
            activeRuns_.erase(it);
            break;
        }
    }
    if (toolId <= 0 || !runRecords_.contains(toolId)) return;
    auto &record = runRecords_[toolId];
    const bool wasAwaitingState = kind == RunKind::Background && record.running;
    record.running = false;
    record.outcome = outcome;
    if (wasAwaitingState) {
        record.failed = outcome == RunOutcomeKind::Failed;
        record.indeterminate = outcome == RunOutcomeKind::Indeterminate;
        if (outcome == RunOutcomeKind::Succeeded) {
            record.status = QStringLiteral("已完成 · %1")
                .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
            appendRunOutput(toolId, QStringLiteral("已取得本次后台运行的最终结果：成功。\n"));
        } else if (outcome == RunOutcomeKind::Cancelled || outcome == RunOutcomeKind::PartialSuccess) {
            record.status = outcome == RunOutcomeKind::Cancelled ? QStringLiteral("已取消") : QStringLiteral("部分成功");
            appendRunOutput(toolId, QStringLiteral("后台任务%1。\n").arg(record.status));
        } else if (outcome == RunOutcomeKind::Failed) {
            record.status = QStringLiteral("失败（后台任务最终结果）");
            appendRunOutput(toolId, QStringLiteral("已取得本次后台运行的最终结果：失败。\n"));
        } else {
            record.status = QStringLiteral("结果未确认");
            appendRunOutput(toolId,
                QStringLiteral("等待已结束：结果未确认，未获得本次运行的最终状态。\n"));
        }
    }
    emit runChanged(toolId);
}

QString AutomationService::examplePath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath("tools/example-adapter/example.json");
}

void AutomationService::syncBuiltinTools()
{
    // Bundled declarations follow the portable application directory. Every
    // insert, update and path migration uses the same identity/transaction path
    // as an explicit import, while the page is refreshed once after syncing.
    if (database_ == nullptr) return;
    const QDir toolsDirectory(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tools")));
    const QStringList folders = toolsDirectory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    if (folders.isEmpty()) return;

    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    QStringList problems;
    // Only relocate an already imported, bundled adapter. An unrelated
    // registration with the same id belongs to its owner.
    for (const auto &tool : tools) {
        if (tool.externalId != "example-adapter" || tool.targetType != "windows-local"
            || !QDir::fromNativeSeparators(tool.registrationPath).endsWith("/tools/example-adapter/example.json")
            || tool.registrationPath == examplePath()) continue;
        const auto oldDir = QFileInfo(tool.registrationPath).absolutePath();
        if (tool.workingDirectory != oldDir || tool.statePath != oldDir + "/state/current.json") continue;
        auto relocated = tool;
        relocated.registrationPath = examplePath();
        relocated.workingDirectory = QFileInfo(examplePath()).absolutePath();
        relocated.statePath = relocated.workingDirectory + "/state/current.json";
        if (!database_->updateAutomationTool(relocated, &error)) problems.append(error);
    }
    for (const QString &folder : folders) {
        error.clear();
        const QString manifestPath = QDir(toolsDirectory.filePath(folder)).filePath(
            QStringLiteral("orchestrate-tool.json"));
        if (!QFileInfo::exists(manifestPath)) continue;
        QByteArray data;
        ParsedManifest manifest;
        if (!ManifestParser::read(manifestPath, &data, &error)
            || !ManifestParser::parse(data, manifestPath, QString(), &manifest, &error)) {
            problems.append(QStringLiteral("%1：%2").arg(folder, error));
            continue;
        }
        manifest.tool.builtin = true;

        const AppDatabase::AutomationTool *existing = nullptr;
        int identityMatches = 0;
        for (const auto &candidate : tools) {
            if (!(ToolIdentity::fromTool(candidate) == ToolIdentity::fromTool(manifest.tool))) continue;
            existing = &candidate;
            ++identityMatches;
        }
        if (identityMatches > 1) {
            problems.append(QStringLiteral("%1：工具身份无法唯一匹配，未选择任意注册行。").arg(folder));
            continue;
        }

        bool saved = false;
        int savedId = existing ? existing->id : 0;
        const bool assignBuiltinGroup = existing == nullptr || (!existing->builtin && existing->groupId == 0);
        if (existing != nullptr && existing->customized) {
            auto commands = database_->toolCommands(existing->id, &error);
            ParsedManifest snapshot;
            snapshot.tool = *existing;
            snapshot.commands = commands;
            auto plan = CommandIdentityReconciler().plan(*existing, commands, snapshot);
            const QString oldRoot = QFileInfo(existing->registrationPath).absolutePath();
            const QString newRoot = QFileInfo(manifestPath).absolutePath();
            const auto relocate = [&](QString value) {
                const QString normalized = QDir::fromNativeSeparators(value);
                if (normalized.compare(oldRoot, Qt::CaseInsensitive) == 0) return newRoot;
                if (normalized.startsWith(oldRoot + '/', Qt::CaseInsensitive))
                    return newRoot + normalized.mid(oldRoot.size());
                return value;
            };
            plan.tool.registrationPath = manifestPath;
            plan.tool.builtin = true;
            plan.tool.customized = true;
            if (plan.tool.targetType == QStringLiteral("windows-local")) {
                plan.tool.workingDirectory = relocate(plan.tool.workingDirectory);
                plan.tool.statePath = relocate(plan.tool.statePath);
                for (auto &command : plan.commands) {
                    command.executable = relocate(command.executable);
                    for (auto &argument : command.arguments) argument = relocate(argument);
                }
            }
            plan.groupOverride = assignBuiltinGroup;
            plan.rememberBuiltinGroup = assignBuiltinGroup;
            plan.groupName = assignBuiltinGroup ? kBuiltinGroupName : QString();
            saved = error.isEmpty() && database_->saveManifestUpdate(plan, nullptr, &error);
        } else if (existing != nullptr) {
            manifest.tool.id = existing->id;
            manifest.groupOverride = assignBuiltinGroup;
            manifest.rememberBuiltinGroup = assignBuiltinGroup;
            manifest.group = assignBuiltinGroup ? kBuiltinGroupName : QString();
            saved = ManifestParser::save(*database_, existing->id, manifest, &savedId, &error);
        } else {
            manifest.groupOverride = true;
            manifest.rememberBuiltinGroup = true;
            manifest.group = kBuiltinGroupName;
            manifest.tool.groupId = 0;
            saved = ManifestParser::save(*database_, 0, manifest, &savedId, &error);
        }
        if (!saved) problems.append(QStringLiteral("%1：%2").arg(folder, error));
    }
    if (!problems.isEmpty())
        emit errorOccurred(QStringLiteral("内置工具加载失败：\n%1").arg(problems.join(QLatin1Char('\n'))));
}

AutomationService::~AutomationService()
{
    // QProcess can emit finished while being destroyed. Disconnect callbacks
    // before C++ members (state caches and run records) have been destroyed.
    for (auto *process : findChildren<QProcess *>()) {
        process->blockSignals(true);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
        delete process;
    }
    // Stop background retry/deadline timers before member snapshots disappear.
    delete runCoordinator_;
    runCoordinator_ = nullptr;
}

bool AutomationService::findTool(int toolId, AppDatabase::AutomationTool *tool) const
{
    if (database_ == nullptr || toolId <= 0) {
        return false;
    }
    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    for (const AppDatabase::AutomationTool &candidate : tools) {
        if (candidate.id == toolId) {
            if (tool != nullptr) {
                *tool = candidate;
            }
            return true;
        }
    }
    return false;
}

void AutomationService::applyStateResult(int toolId,
                                      bool success,
                                      const QJsonObject &state,
                                      const QString &error)
{
    if (success) {
        stateCache_.insert(toolId, state);
        stateErrors_.remove(toolId);
    } else {
        stateCache_.remove(toolId);
        stateErrors_.insert(toolId, error);
    }
    emit stateChanged(toolId);
    updateCachedStateExpiry();
}

void AutomationService::startStateReadProcess(const AppDatabase::AutomationTool &tool,
                                            QProcess *process, int timeoutMs)
{
    process->setParent(this);
    if (stateReadsInFlight_.contains(tool.id)) {
        process->deleteLater();
        return;
    }
    stateReadsInFlight_.insert(tool.id);
    const QString channelName = tool.targetType == QStringLiteral("wsl") ? QStringLiteral("WSL") : QStringLiteral("SSH");
    if (!stateCache_.contains(tool.id)) emit stateLoading(tool.id, channelName);

    ToolStateReader::readProcess(this, tool, process,
        [this, tool](bool success, const QJsonObject &state, const QString &error) {
            finishStateRead(tool, success, state, error);
        }, timeoutMs);
}

void AutomationService::finishStateRead(const AppDatabase::AutomationTool &tool,
                                      bool success, const QJsonObject &state, const QString &error)
{
    stateReadsInFlight_.remove(tool.id);
    // A removed or reconfigured registration must not receive an old request's result.
    AppDatabase::AutomationTool current;
    if (findTool(tool.id, &current) && current.externalId == tool.externalId
        && current.statePath == tool.statePath && current.sameExecutionTarget(tool)) {
        applyStateResult(tool.id, success, state, error);
        if (success) runCoordinator_->observeState(tool.id, state);
        else runCoordinator_->stateReadFailed(tool.id);
    } else {
        runCoordinator_->stateReadFailed(tool.id);
        if (current.id > 0) refreshStateForTool(current.id);
    }
}

void AutomationService::refreshStateForTool(int toolId)
{
    AppDatabase::AutomationTool tool;
    if (!findTool(toolId, &tool) || tool.statePath.isEmpty()) {
        return;
    }
    if (tool.targetType == QStringLiteral("wsl") || !tool.sshHost.isEmpty()) {
        if (!stateReadsInFlight_.contains(tool.id))
            startStateReadProcess(tool, ToolStateReader::createProcess(this, tool));
        return;
    }
    if (stateReadsInFlight_.contains(tool.id)) return;
    stateReadsInFlight_.insert(tool.id);
    ToolStateReader::readLocal(this, tool, [this, tool](bool success, const QJsonObject &state, const QString &error) {
        finishStateRead(tool, success, state, error);
    });
}

void AutomationService::refreshAllStates()
{
    if (database_ == nullptr) {
        return;
    }
    QString error;
    const QList<AppDatabase::AutomationTool> tools = database_->automationTools(0, &error);
    if (!error.isEmpty()) {
        return;
    }
    for (const AppDatabase::AutomationTool &tool : tools) {
        refreshStateForTool(tool.id);
    }
}

void AutomationService::updateCachedStateExpiry()
{
    stateExpiryTimer_->stop();
    const QDateTime now = QDateTime::currentDateTime();
    QDateTime nextExpiry;
    for (auto it = stateCache_.cbegin(); it != stateCache_.cend(); ++it) {
        const auto deadline = ToolState::timestamp(it.value().value(QStringLiteral("expires_at")).toString());
        if (!deadline.isValid()) continue;
        if (deadline <= now) {
            emit stateChanged(it.key());
        } else if (!nextExpiry.isValid() || deadline < nextExpiry) {
            nextExpiry = deadline;
        }
    }
    if (nextExpiry.isValid()) {
        const qint64 delay = qMax<qint64>(1, now.msecsTo(nextExpiry));
        stateExpiryTimer_->start(int(qMin<qint64>(delay, std::numeric_limits<int>::max())));
    }
}

void AutomationService::appendRunOutput(int toolId, const QString &text)
{
    if (text.isEmpty()) return;
    auto &record = runRecords_[toolId];
    // Keep offsets in the same normalized UTF-16 space as QTextDocument,
    // including CRLF pairs split across process reads.
    QString normalized = text;
    if (record.outputEndedWithCr && normalized.startsWith(QLatin1Char('\n'))) normalized.remove(0, 1);
    record.outputEndedWithCr = text.endsWith(QLatin1Char('\r'));
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    record.output += normalized;
    if (record.output.size() > maxRunOutputChars) {
        const auto previousSize = record.output.size();
        record.output = record.output.right(maxRunOutputChars);
        if (!record.output.isEmpty() && record.output.front().isLowSurrogate()) record.output.remove(0, 1);
        record.outputTruncated = true;
        record.outputOffset += previousSize - record.output.size();
    }
}

bool AutomationService::validateTarget(const AppDatabase::AutomationTool &tool)
{
    const QString expectedTarget = !tool.wslDistribution.isEmpty() ? QStringLiteral("wsl")
        : tool.sshHost.isEmpty() ? QStringLiteral("windows-local") : QStringLiteral("ssh");
    if (tool.targetType != expectedTarget || (expectedTarget == QStringLiteral("wsl")
        && (!tool.sshHost.isEmpty() || !WslProcess::validDistribution(tool.wslDistribution)
            || (!tool.wslUser.isEmpty() && !WslProcess::validName(tool.wslUser))))) {
        emit errorOccurred(QStringLiteral("当前注册的执行目标不受支持，请修正 target_type 后重新读取声明。"));
        return false;
    }
    return true;
}

void AutomationService::run(const AppDatabase::AutomationTool &tool, AppDatabase::ToolCommand command,
                            const QHash<QString, QString> &values)
{
    const int toolId = tool.id;
    QString error;
    if (!validateTarget(tool)) return;
    // Modal dialogs process events: revalidate both snapshots after every
    // confirmation, then snapshot the latest persisted reminder preference.
    AppDatabase::AutomationTool current;
    bool commandUnchanged = false;
    for (const auto &candidate : database_->toolCommands(toolId)) {
        if (candidate.id == command.id && candidate.stableKey == command.stableKey
            && candidate.declarationId == command.declarationId && candidate.name == command.name
            && candidate.description == command.description && candidate.executable == command.executable
            && candidate.arguments == command.arguments && candidate.parameters == command.parameters
            && candidate.highRisk == command.highRisk && candidate.interactive == command.interactive
            && candidate.selfPopup == command.selfPopup && candidate.background == command.background
            && candidate.control == command.control
            && candidate.backgroundTimeoutSeconds == command.backgroundTimeoutSeconds
            && candidate.enabled) {
            command = candidate;
            commandUnchanged = true;
            break;
        }
    }
    if (!findTool(toolId, &current) || !current.sameExecutionTarget(tool)
        || current.externalId != tool.externalId || current.statePath != tool.statePath
        || current.registrationPath != tool.registrationPath
        || current.workingDirectory != tool.workingDirectory || current.environment != tool.environment
        || !commandUnchanged) {
        emit errorOccurred(QStringLiteral("工具或命令已更新，请重新打开表单确认后运行。"));
        return;
    }
    if (!canRun(toolId, command)) {
        emit errorOccurred(QStringLiteral("这个工具已有命令在运行，请等它结束后再试。"));
        return;
    }
    const QStringList arguments = CommandArguments::expand(command.arguments, values, command.parameters);
    if (command.background && command.interactive) {
        emit errorOccurred(QStringLiteral("后台命令不能同时使用外部终端。"));
        return;
    }
    if (current.targetType == QStringLiteral("wsl")) {
        for (const auto &argument : arguments) {
            if (argument.contains(QChar::Null)) {
                emit errorOccurred(QStringLiteral("WSL 参数不能包含 NUL。"));
                return;
            }
        }
    }

    if (command.control) {
        runControl(current, command, arguments);
        return;
    }
    RunStart start;
    start.toolDatabaseId = toolId;
    start.command = {ToolIdentity::fromTool(current), command.stableKey};
    start.toolDisplayName = current.name;
    start.commandDisplayName = command.name;
    start.kind = command.interactive ? RunKind::ExternalTerminal
        : command.background ? RunKind::Background : RunKind::Process;
    start.notificationEnabled = command.notificationEnabled && !command.selfPopup;
    start.timeout = std::chrono::milliseconds(command.backgroundTimeoutSeconds * 1000);
    const RunId runId = runCoordinator_->begin(start);
    if (!runId.isValid()) {
        emit errorOccurred(QStringLiteral("这个工具已有命令在运行，请等它结束后再试。"));
        return;
    }
    activeRuns_.insert(toolId, runId);
    runKinds_.insert(runId.toString(), start.kind);
    const CommandLaunch::RunIdentity association {runId.toString(), command.stableKey};
    const auto launch = CommandLaunch::build(current, command, arguments,
                                              command.background ? &association : nullptr);
    if (command.interactive) {
        RunRecord record;
        record.title = command.name;
        record.failed = !CommandLaunch::openTerminal(launch, &error);
        record.status = record.failed ? QStringLiteral("终端启动失败") : QStringLiteral("已打开终端");
        record.output = record.failed ? error
            : QStringLiteral("在终端查看输出与退出结果，按 Ctrl+C 可请求中止。关闭连接不代表远端任务已停止。");
        runRecords_.insert(toolId, record);
        emit runChanged(toolId, true);
        runCoordinator_->terminalFinished(runId, !record.failed, error);
        return;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    CommandLaunch::configure(process, launch);
    QStringList displayed {command.executable};
    for (const auto &argument : arguments) displayed << displayArgument(argument);
    const QString commandLine = displayed.join(QLatin1Char(' '));

    RunRecord record;
    record.title = command.name;
    record.running = true;
    record.status = command.background ? QStringLiteral("后台启动器运行中…") : QStringLiteral("运行中…");
    runRecords_.insert(toolId, record);
    appendRunOutput(toolId, QStringLiteral("$ %1\n").arg(commandLine));
    runningProcesses_.insert(toolId, process);
    emit runChanged(toolId, true);

    const auto decoder = std::make_shared<QStringDecoder>(QStringDecoder::Utf8);
    const auto callbackDone = std::make_shared<bool>(false);
    auto *outputTimer = new QTimer(process);
    outputTimer->setSingleShot(true);
    outputTimer->setInterval(100);
    connect(outputTimer, &QTimer::timeout, this, [this, toolId, runId] {
        if (activeRuns_.value(toolId) == runId) emit runChanged(toolId);
    });
    const auto drain = [this, process, toolId, runId, decoder, callbackDone] {
        if (*callbackDone || activeRuns_.value(toolId) != runId) return;
        while (process->bytesAvailable() > 0) {
            appendRunOutput(toolId, (*decoder)(process->read(64 * 1024)));
        }
    };
    connect(process, &QProcess::readyRead, this, [drain, outputTimer, callbackDone] {
        if (*callbackDone) return;
        drain();
        if (!outputTimer->isActive()) outputTimer->start();
    });
    connect(process, &QProcess::errorOccurred, this,
            [this, process, toolId, runId, outputTimer, callbackDone](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || *callbackDone
            || activeRuns_.value(toolId) != runId) {
            return;
        }
        *callbackDone = true;
        RunRecord &failed = runRecords_[toolId];
        failed.running = false;
        failed.failed = true;
        failed.status = QStringLiteral("启动失败");
        appendRunOutput(toolId, process->errorString());
        outputTimer->stop();
        runningProcesses_.remove(toolId);
        emit runChanged(toolId);
        runCoordinator_->processFinished(runId, false, false, -1);
        process->deleteLater();
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, process, toolId, runId, command, decoder, drain,
                   outputTimer, callbackDone](int exitCode, QProcess::ExitStatus status) {
        if (*callbackDone || activeRuns_.value(toolId) != runId) {
            process->deleteLater();
            return;
        }
        drain();
        QChar tail[8];
        const auto final = decoder->finalize(tail, 8);
        appendRunOutput(toolId, QString(tail, final.next - tail));
        *callbackDone = true;
        outputTimer->stop();
        RunRecord &finished = runRecords_[toolId];
        const bool awaitingState = command.background
            && status == QProcess::NormalExit && exitCode == 0;
        finished.running = awaitingState;
        finished.failed = !awaitingState && (status != QProcess::NormalExit || exitCode != 0);
        finished.indeterminate = false;
        finished.status = awaitingState ? QStringLiteral("启动器已完成，等待本次任务结果…")
            : finished.failed ? QStringLiteral("失败（退出码 %1）").arg(exitCode)
            : QStringLiteral("已完成 · %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
        runningProcesses_.remove(toolId);
        emit runChanged(toolId);
        runCoordinator_->processFinished(runId, true, status == QProcess::NormalExit, exitCode);
        if (!awaitingState) refreshStateForTool(toolId);
        process->deleteLater();
    });
    process->start();
    process->closeWriteChannel();
}
