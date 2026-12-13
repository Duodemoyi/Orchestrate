#pragma once
#include "data/appdatabase.h"
#include "runcoordinator.h"
#include "commandparameters.h"
#include <QPointer>
#include <QSet>
#include <functional>

class QProcess;
class QTimer;

class AutomationService final : public QObject
{
    Q_OBJECT
public:
    explicit AutomationService(AppDatabase *database, QObject *parent = nullptr);
    ~AutomationService() override;

    // Output and outcome of the most recent command run of one tool.
    struct RunRecord {
        QString title;
        QString status;
        QString output;
        bool running = false;
        bool failed = false;
        bool indeterminate = false;
        bool outputTruncated = false;
        qint64 outputOffset = 0;
        bool outputEndedWithCr = false;
        RunOutcomeKind outcome = RunOutcomeKind::Succeeded;
    };

    bool hasRunningCommands() const;
    bool busy(int toolId) const;
    bool canRun(int toolId, const AppDatabase::ToolCommand &command) const;
    RunId activeRun(int toolId) const { return activeRuns_.value(toolId); }
    bool findTool(int toolId, AppDatabase::AutomationTool *tool) const;
    void syncBuiltinTools();
    static QString examplePath();
    using StateCallback = std::function<void(bool, const QJsonObject &, const QString &)>;
    using OptionsCallback = std::function<void(bool, const QList<CommandParameters::Option> &, const QString &)>;
    void readFormState(QObject *context, const AppDatabase::AutomationTool &tool, StateCallback callback);
    static void readOptions(QObject *context, const AppDatabase::AutomationTool &tool, const QJsonObject &source,
                            const QHash<QString, QString> &values, OptionsCallback callback);
    void readRegistration(const AppDatabase::AutomationTool &tool,
                          std::function<void(bool, const QByteArray &, const QString &)> complete);
    bool validateTarget(const AppDatabase::AutomationTool &tool);
    void run(const AppDatabase::AutomationTool &tool, AppDatabase::ToolCommand command,
             const QHash<QString, QString> &values);
    void refreshAllStates();
    void refreshStateForTool(int toolId);
    void updateCachedStateExpiry();
    void invalidate(int toolId, bool forgetRun = false);
    const auto &states() const { return stateCache_; }
    const auto &errors() const { return stateErrors_; }
    const auto &records() const { return runRecords_; }

signals:
    void desktopNotificationRequested(const RunNotification &notification);
    void errorOccurred(const QString &message);
    void runChanged(int toolId, bool reset = false);
    void stateLoading(int toolId, const QString &channel);
    void stateChanged(int toolId);

private:
    friend class AutomationContractTest;
    friend class ConfigurableToolsTest;
    void startStateReadProcess(const AppDatabase::AutomationTool &tool, QProcess *process, int timeoutMs = 30000);
    void finishStateRead(const AppDatabase::AutomationTool &tool, bool success,
                         const QJsonObject &state, const QString &error);
    void applyStateResult(int toolId, bool success, const QJsonObject &state, const QString &error);
    void handleRunConverged(const RunId &id, RunOutcomeKind outcome);
    void runControl(AppDatabase::AutomationTool tool, const AppDatabase::ToolCommand &command,
                    const QStringList &arguments);
    void appendRunOutput(int toolId, const QString &text);
    static constexpr qsizetype maxRunOutputChars = 256 * 1024;

    QTimer *stateExpiryTimer_ = nullptr;

    AppDatabase *database_ = nullptr;
    RunCoordinator *runCoordinator_ = nullptr;
    QHash<int, QJsonObject> stateCache_;
    QHash<int, QString> stateErrors_;
    QSet<int> stateReadsInFlight_;
    QHash<int, RunRecord> runRecords_;
    QHash<int, QPointer<QProcess>> runningProcesses_;
    QSet<int> controlsInFlight_;
    QHash<int, RunId> activeRuns_;
    QHash<QString, RunKind> runKinds_;
};
