#pragma once

#include "data/toolidentity.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <chrono>
#include <memory>
#include <utility>

class RunId final
{
public:
    RunId() = default;

    static RunId create();
    bool isValid() const { return !value_.isEmpty(); }
    QString toString() const { return value_; }

    bool operator==(const RunId &other) const { return value_ == other.value_; }
    bool operator!=(const RunId &other) const { return !(*this == other); }

private:
    explicit RunId(QString value) : value_(std::move(value)) {}
    QString value_;
};

enum class RunKind {
    Process,
    Background,
    ExternalTerminal
};

enum class RunOutcomeKind {
    Succeeded,
    Failed,
    Cancelled,
    PartialSuccess,
    TerminalOpened,
    Indeterminate
};

struct RunStart {
    int toolDatabaseId = 0;
    CommandIdentity command;
    QString toolDisplayName;
    QString commandDisplayName;
    RunKind kind = RunKind::Process;
    bool notificationEnabled = false;
    std::chrono::milliseconds timeout {900000};
};

// Only display snapshots, result and routing identity. Never carry command
// arguments, credentials, state summaries or process output in a notification.
struct RunNotification {
    RunId id;
    int toolDatabaseId = 0;
    RunOutcomeKind outcome = RunOutcomeKind::Failed;
    QString toolName;
    QString commandName;
    QString toolKey = {}; // Local navigation only. Never rendered or announced.
};

struct RunCoordinatorTiming {
    std::chrono::milliseconds firstRetry {1000};
    std::chrono::milliseconds secondRetry {2000};
    std::chrono::milliseconds maximumRetry {5000};
};

class RunCoordinator final : public QObject
{
    Q_OBJECT

public:
    explicit RunCoordinator(QObject *parent = nullptr);
    explicit RunCoordinator(const RunCoordinatorTiming &timing, QObject *parent = nullptr);
    ~RunCoordinator() override;

    RunCoordinator(const RunCoordinator &) = delete;
    RunCoordinator &operator=(const RunCoordinator &) = delete;

    // Call only after parameter and high-risk confirmation and final revalidation.
    // An invalid RunId means that validation failed or the tool is still active.
    RunId begin(RunStart start);
    void processFinished(const RunId &id, bool started, bool normalExit, int exitCode);
    void terminalFinished(const RunId &id, bool opened, const QString &error = {});
    void observeState(int toolDatabaseId, const QJsonObject &state);
    void stateReadFailed(int toolDatabaseId);
    bool hasActiveRun(int toolDatabaseId) const;

signals:
    void stateReadRequested(int toolDatabaseId, const RunId &id);
    void notificationReady(const RunNotification &notification);
    void runChanged(const RunId &id);
    void runConverged(const RunId &id, RunOutcomeKind outcome);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

Q_DECLARE_METATYPE(RunId)
Q_DECLARE_METATYPE(RunOutcomeKind)
Q_DECLARE_METATYPE(RunNotification)