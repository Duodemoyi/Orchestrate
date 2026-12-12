#include "runcoordinator.h"

#include <QJsonObject>
#include <QTimer>
#include <QUuid>
#include <limits>
#include <utility>

namespace {
int timerMilliseconds(std::chrono::milliseconds duration)
{
    const auto count = static_cast<qint64>(duration.count());
    return static_cast<int>(qBound<qint64>(qint64 {1}, count,
                                          qint64 {std::numeric_limits<int>::max()}));
}
} // namespace

RunId RunId::create()
{
    return RunId(QUuid::createUuid().toString(QUuid::WithoutBraces));
}

struct RunCoordinator::Impl {
    enum class Stage {
        Launching,
        AwaitingState
    };

    struct Context {
        RunId id;
        RunStart start;
        Stage stage = Stage::Launching;
        QTimer *retryTimer = nullptr;
        QTimer *timeoutTimer = nullptr;
        bool readPending = false;
        int retryIndex = 0;
    };

    explicit Impl(RunCoordinatorTiming value) : timing(std::move(value)) {}

    static void releaseTimers(Context &context)
    {
        QTimer *retry = context.retryTimer;
        QTimer *timeout = context.timeoutTimer;
        context.retryTimer = nullptr;
        context.timeoutTimer = nullptr;
        if (retry) {
            retry->stop();
            retry->deleteLater();
        }
        if (timeout) {
            timeout->stop();
            timeout->deleteLater();
        }
    }

    Context *find(const RunId &id)
    {
        const auto it = contexts.find(id.toString());
        return it == contexts.end() ? nullptr : &it.value();
    }

    Context *findForTool(int toolDatabaseId)
    {
        const auto active = activeByTool.constFind(toolDatabaseId);
        if (active == activeByTool.cend()) return nullptr;
        const auto it = contexts.find(active.value());
        return it == contexts.end() ? nullptr : &it.value();
    }

    RunCoordinatorTiming timing;
    QHash<QString, Context> contexts;
    QHash<int, QString> activeByTool;
};

RunCoordinator::RunCoordinator(QObject *parent)
    : RunCoordinator(RunCoordinatorTiming {}, parent)
{
}

RunCoordinator::RunCoordinator(const RunCoordinatorTiming &timing, QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>(timing))
{
}

RunCoordinator::~RunCoordinator()
{
    if (!impl_) return;
    for (auto &context : impl_->contexts) Impl::releaseTimers(context);
    impl_->contexts.clear();
    impl_->activeByTool.clear();
    impl_.reset();
}

RunId RunCoordinator::begin(RunStart start)
{
    if (start.toolDatabaseId <= 0 || start.command.stableKey.trimmed().isEmpty()
        || start.toolDisplayName.isEmpty() || start.commandDisplayName.isEmpty()
        || (start.kind == RunKind::Background && start.timeout.count() <= 0)
        || impl_->activeByTool.contains(start.toolDatabaseId)) {
        return {};
    }

    const RunId id = RunId::create();
    if (!id.isValid() || impl_->contexts.contains(id.toString())) return {};
    Impl::Context context;
    context.id = id;
    context.start = std::move(start);
    impl_->activeByTool.insert(context.start.toolDatabaseId, id.toString());
    impl_->contexts.insert(id.toString(), std::move(context));
    emit runChanged(id);
    return id;
}

void RunCoordinator::processFinished(const RunId &id, bool started, bool normalExit, int exitCode)
{
    auto *context = impl_->find(id);
    if (!context || context->stage != Impl::Stage::Launching
        || (context->start.kind != RunKind::Process && context->start.kind != RunKind::Background)) {
        return;
    }

    const bool succeeded = started && normalExit && exitCode == 0;
    if (!succeeded || context->start.kind == RunKind::Process) {
        const auto outcome = succeeded ? RunOutcomeKind::Succeeded : RunOutcomeKind::Failed;
        // Remove before emitting: reentrant callbacks must see this run as finished.
        impl_->activeByTool.remove(context->start.toolDatabaseId);
        auto removed = impl_->contexts.take(id.toString());
        emit runConverged(id, outcome);
        emit runChanged(id);
        if (removed.start.notificationEnabled) {
            emit notificationReady({id, removed.start.toolDatabaseId, outcome,
                                    removed.start.toolDisplayName, removed.start.commandDisplayName});
        }
        return;
    }

    context->stage = Impl::Stage::AwaitingState;
    context->readPending = false;
    context->retryIndex = 0;
    if (!context->retryTimer) {
        context->retryTimer = new QTimer(this);
        context->retryTimer->setSingleShot(true);
        connect(context->retryTimer, &QTimer::timeout, this, [this, id] {
            auto *current = impl_ ? impl_->find(id) : nullptr;
            if (!current || current->stage != Impl::Stage::AwaitingState) return;
            current->readPending = false;
            const int toolDatabaseId = current->start.toolDatabaseId;
            if (current->readPending) return;
            current->readPending = true;
            emit stateReadRequested(toolDatabaseId, id);
        });
    }
    if (!context->timeoutTimer) {
        context->timeoutTimer = new QTimer(this);
        context->timeoutTimer->setSingleShot(true);
        connect(context->timeoutTimer, &QTimer::timeout, this, [this, id] {
            auto *current = impl_ ? impl_->find(id) : nullptr;
            if (!current || current->stage != Impl::Stage::AwaitingState) return;
            impl_->activeByTool.remove(current->start.toolDatabaseId);
            auto removed = impl_->contexts.take(id.toString());
            Impl::releaseTimers(removed);
            emit runConverged(id, RunOutcomeKind::Indeterminate);
            emit runChanged(id);
            if (removed.start.notificationEnabled) {
                emit notificationReady({id, removed.start.toolDatabaseId, RunOutcomeKind::Indeterminate,
                                        removed.start.toolDisplayName, removed.start.commandDisplayName});
            }
        });
    }
    context->timeoutTimer->start(timerMilliseconds(context->start.timeout));
    emit runChanged(id);

    // The first state request is immediate. A transport already in flight is
    // deduplicated by AutomationPage and its completion still reaches observeState.
    // Re-fetch after the signal: a connected observer may synchronously converge it.
    context = impl_->find(id);
    if (!context || context->stage != Impl::Stage::AwaitingState) return;
    context->readPending = true;
    const int toolDatabaseId = context->start.toolDatabaseId;
    emit stateReadRequested(toolDatabaseId, id);
}

void RunCoordinator::terminalFinished(const RunId &id, bool opened, const QString &error)
{
    Q_UNUSED(error)
    auto *context = impl_->find(id);
    if (!context || context->stage != Impl::Stage::Launching
        || context->start.kind != RunKind::ExternalTerminal) {
        return;
    }
    const auto outcome = opened ? RunOutcomeKind::TerminalOpened : RunOutcomeKind::Failed;
    impl_->activeByTool.remove(context->start.toolDatabaseId);
    auto removed = impl_->contexts.take(id.toString());
    emit runConverged(id, outcome);
    emit runChanged(id);
    if (removed.start.notificationEnabled) {
        emit notificationReady({id, removed.start.toolDatabaseId, outcome,
                                removed.start.toolDisplayName, removed.start.commandDisplayName});
    }
}

void RunCoordinator::observeState(int toolDatabaseId, const QJsonObject &state)
{
    auto *context = impl_->findForTool(toolDatabaseId);
    if (!context || context->stage != Impl::Stage::AwaitingState) return;

    bool associated = false;
    const auto association = state.value(QStringLiteral("orchestrate_run"));
    if (association.isObject()) {
        const auto object = association.toObject();
        const auto run = object.value(QStringLiteral("run_id"));
        const auto command = object.value(QStringLiteral("command_id"));
        associated = run.isString() && command.isString()
            && !run.toString().trimmed().isEmpty() && !command.toString().trimmed().isEmpty()
            && run.toString() == context->id.toString()
            && command.toString() == context->start.command.stableKey;
    }

    RunOutcomeKind outcome;
    bool converged = false;
    if (associated && state.value(QStringLiteral("result")).isString()) {
        const QString result = state.value(QStringLiteral("result")).toString();
        if (result == QStringLiteral("success") || result == QStringLiteral("already")) {
            outcome = RunOutcomeKind::Succeeded;
            converged = true;
        } else if (result == QStringLiteral("failure") || result == QStringLiteral("partial_success")) {
            outcome = RunOutcomeKind::Failed;
            converged = true;
        }
    }
    if (converged) {
        impl_->activeByTool.remove(toolDatabaseId);
        auto removed = impl_->contexts.take(context->id.toString());
        Impl::releaseTimers(removed);
        emit runConverged(removed.id, outcome);
        emit runChanged(removed.id);
        if (removed.start.notificationEnabled) {
            emit notificationReady({removed.id, toolDatabaseId, outcome,
                                    removed.start.toolDisplayName, removed.start.commandDisplayName});
        }
        return;
    }

    stateReadFailed(toolDatabaseId);
}

void RunCoordinator::stateReadFailed(int toolDatabaseId)
{
    auto *context = impl_->findForTool(toolDatabaseId);
    if (!context || context->stage != Impl::Stage::AwaitingState) return;
    context->readPending = false;
    if (!context->retryTimer || context->retryTimer->isActive()) return;

    const auto delay = context->retryIndex == 0 ? impl_->timing.firstRetry
        : context->retryIndex == 1 ? impl_->timing.secondRetry : impl_->timing.maximumRetry;
    ++context->retryIndex;
    context->retryTimer->start(timerMilliseconds(delay));
}

bool RunCoordinator::hasActiveRun(int toolDatabaseId) const
{
    return impl_->activeByTool.contains(toolDatabaseId);
}