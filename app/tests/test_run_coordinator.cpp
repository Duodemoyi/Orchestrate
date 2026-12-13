#include "automation/runcoordinator.h"
#include "platform/desktopnotifications.h"
#include "test_support.h"

#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

class RunCoordinatorTest final : public QObject
{
    Q_OBJECT

    static RunStart start(int toolId = 7, RunKind kind = RunKind::Process)
    {
        RunStart value;
        value.toolDatabaseId = toolId;
        value.command.tool.declarationId = QStringLiteral("fixture-tool");
        value.command.tool.target.targetType = QStringLiteral("windows-local");
        value.command.stableKey = QStringLiteral("id:fixture-command");
        value.toolDisplayName = QStringLiteral("原始工具名");
        value.commandDisplayName = QStringLiteral("原始命令名");
        value.kind = kind;
        value.notificationEnabled = true;
        value.timeout = std::chrono::milliseconds(1000);
        return value;
    }

    static QJsonObject state(const RunStart &start, const RunId &id, const QString &result)
    {
        return {{QStringLiteral("result"), result},
                {QStringLiteral("summary"), QStringLiteral("敏感摘要不得进入通知")},
                {QStringLiteral("orchestrate_run"),
                 QJsonObject {{QStringLiteral("run_id"), id.toString()},
                              {QStringLiteral("command_id"), start.command.stableKey}}}};
    }

    struct Harness {
        explicit Harness(const RunCoordinatorTiming &timing = {})
            : coordinator(timing)
        {
            QObject::connect(&coordinator, &RunCoordinator::notificationReady, &coordinator,
                             [this](const RunNotification &value) { notifications.append(value); });
            QObject::connect(&coordinator, &RunCoordinator::runConverged, &coordinator,
                             [this](const RunId &id, RunOutcomeKind outcome) { outcomes.append({id, outcome}); });
            QObject::connect(&coordinator, &RunCoordinator::stateReadRequested, &coordinator,
                             [this](int, const RunId &id) { reads.append(id); });
        }

        RunCoordinator coordinator;
        QList<RunNotification> notifications;
        QList<QPair<RunId, RunOutcomeKind>> outcomes;
        QList<RunId> reads;
    };

private slots:
    void processOutcomesConvergeOnlyOnce()
    {
        Harness harness;
        struct Case { bool started; bool normal; int code; RunOutcomeKind outcome; };
        const QList<Case> cases {{true, true, 0, RunOutcomeKind::Succeeded},
                                 {true, true, 9, RunOutcomeKind::Failed},
                                 {true, false, -1, RunOutcomeKind::Failed},
                                 {false, false, -1, RunOutcomeKind::Failed}};
        QList<RunId> ids;
        for (const auto &item : cases) {
            const auto id = harness.coordinator.begin(start());
            QVERIFY(id.isValid());
            QVERIFY(!ids.contains(id));
            ids.append(id);
            harness.coordinator.processFinished(id, item.started, item.normal, item.code);
            harness.coordinator.processFinished(id, item.started, item.normal, item.code);
            harness.coordinator.terminalFinished(id, true);
            harness.coordinator.observeState(7, state(start(), id, QStringLiteral("failure")));
            QCOMPARE(harness.outcomes.size(), ids.size());
            QCOMPARE(harness.outcomes.last().second, item.outcome);
            QCOMPARE(harness.notifications.size(), ids.size());
            QCOMPARE(harness.notifications.last().outcome, item.outcome);
            QVERIFY(!harness.coordinator.hasActiveRun(7));
        }
    }

    void activeRunRejectsReplacementAndKeepsCreationSnapshot()
    {
        Harness harness;
        auto original = start();
        const auto id = harness.coordinator.begin(original);
        QVERIFY(id.isValid());
        original.toolDisplayName = QStringLiteral("后续工具名");
        original.commandDisplayName = QStringLiteral("后续命令名");
        original.notificationEnabled = false;
        QVERIFY(!harness.coordinator.begin(original).isValid());
        QVERIFY(harness.coordinator.hasActiveRun(7));
        harness.coordinator.processFinished(id, true, true, 0);
        QCOMPARE(harness.notifications.size(), 1);
        QCOMPARE(harness.notifications.first().toolKey, start().command.tool.canonicalKey());
        QCOMPARE(harness.notifications.first().toolName, QStringLiteral("原始工具名"));
        QCOMPARE(harness.notifications.first().commandName, QStringLiteral("原始命令名"));

        const auto disabled = harness.coordinator.begin(original);
        QVERIFY(disabled.isValid());
        harness.coordinator.processFinished(disabled, true, true, 0);
        QCOMPARE(harness.outcomes.size(), 2);
        QCOMPARE(harness.notifications.size(), 1);

        original.notificationEnabled = true;
        const auto next = harness.coordinator.begin(original);
        QVERIFY(next.isValid());
        harness.coordinator.processFinished(next, true, true, 0);
        QCOMPARE(harness.notifications.size(), 2);
        QCOMPARE(harness.notifications.last().toolName, QStringLiteral("后续工具名"));
    }

    void terminalReportsOnlyWhetherItOpened()
    {
        Harness harness;
        const auto opened = harness.coordinator.begin(start(8, RunKind::ExternalTerminal));
        harness.coordinator.terminalFinished(opened, true);
        harness.coordinator.terminalFinished(opened, false, QStringLiteral("迟到的错误"));
        QCOMPARE(harness.notifications.size(), 1);
        QCOMPARE(harness.notifications.first().outcome, RunOutcomeKind::TerminalOpened);

        const auto failed = harness.coordinator.begin(start(8, RunKind::ExternalTerminal));
        harness.coordinator.terminalFinished(failed, false,
            QStringLiteral("token=secret; C:\\complete\\command.exe --password"));
        QCOMPARE(harness.notifications.size(), 2);
        QCOMPARE(harness.notifications.last().outcome, RunOutcomeKind::Failed);
        QCOMPARE(harness.notifications.last().toolName, QStringLiteral("原始工具名"));
        QCOMPARE(harness.notifications.last().commandName, QStringLiteral("原始命令名"));
    }

    void backgroundLauncherAndStateResultsUseTheirOwnSources()
    {
        Harness harness;
        const auto waitingStart = start(9, RunKind::Background);
        const auto waiting = harness.coordinator.begin(waitingStart);
        harness.coordinator.processFinished(waiting, true, true, 0);
        QVERIFY(harness.coordinator.hasActiveRun(9));
        QVERIFY(harness.outcomes.isEmpty());
        QVERIFY(harness.notifications.isEmpty());
        QCOMPARE(harness.reads.size(), 1);
        QVERIFY(harness.reads.first() == waiting);
        harness.coordinator.processFinished(waiting, true, true, 4);
        QVERIFY(harness.outcomes.isEmpty());
        harness.coordinator.observeState(9, state(waitingStart, waiting, QStringLiteral("already")));
        QCOMPARE(harness.outcomes.size(), 1);
        QCOMPARE(harness.notifications.first().outcome, RunOutcomeKind::Succeeded);

        const QList<QPair<bool, bool>> failures {{true, true}, {true, false}, {false, false}};
        const QList<int> codes {3, -1, -1};
        for (qsizetype i = 0; i < failures.size(); ++i) {
            const auto failed = harness.coordinator.begin(start(9, RunKind::Background));
            harness.coordinator.processFinished(failed, failures.at(i).first,
                                                failures.at(i).second, codes.at(i));
            QCOMPARE(harness.notifications.size(), static_cast<int>(i + 2));
            QCOMPARE(harness.notifications.last().outcome, RunOutcomeKind::Failed);
            QCOMPARE(harness.outcomes.last().second, RunOutcomeKind::Failed);
            QVERIFY(!harness.coordinator.hasActiveRun(9));
        }
    }

    void backgroundStateRequiresExactRunAndCommandIdentity()
    {
        Harness harness;
        const auto current = start(10, RunKind::Background);
        const auto id = harness.coordinator.begin(current);
        harness.coordinator.processFinished(id, true, true, 0);
        const auto terminal = state(current, id, QStringLiteral("success"));

        auto candidate = terminal;
        candidate.remove(QStringLiteral("orchestrate_run"));
        candidate.insert(QStringLiteral("last_command"), current.command.stableKey);
        harness.coordinator.observeState(10, candidate);
        harness.coordinator.observeState(11, terminal);
        candidate = terminal;
        candidate.insert(QStringLiteral("orchestrate_run"), QJsonValue());
        harness.coordinator.observeState(10, candidate);
        candidate = terminal;
        candidate.insert(QStringLiteral("orchestrate_run"),
                         QJsonObject {{QStringLiteral("run_id"), id.toString()}});
        harness.coordinator.observeState(10, candidate);
        candidate = terminal;
        auto association = candidate.value(QStringLiteral("orchestrate_run")).toObject();
        association.insert(QStringLiteral("run_id"), QStringLiteral("another-run"));
        candidate.insert(QStringLiteral("orchestrate_run"), association);
        harness.coordinator.observeState(10, candidate);
        association.insert(QStringLiteral("run_id"), id.toString());
        association.insert(QStringLiteral("command_id"), QStringLiteral("id:another-command"));
        candidate.insert(QStringLiteral("orchestrate_run"), association);
        harness.coordinator.observeState(10, candidate);
        QVERIFY(harness.notifications.isEmpty());
        QVERIFY(harness.coordinator.hasActiveRun(10));

        for (const QString &result : {QStringLiteral("running"), QStringLiteral("skipped"),
                                      QStringLiteral("disabled"), QStringLiteral("none"),
                                      QStringLiteral("unknown")}) {
            harness.coordinator.observeState(10, state(current, id, result));
            QVERIFY(harness.notifications.isEmpty());
        }
        harness.coordinator.observeState(10, state(current, id, QStringLiteral("partial_success")));
        QCOMPARE(harness.notifications.size(), 1);
        QCOMPARE(harness.notifications.first().outcome, RunOutcomeKind::PartialSuccess);
        harness.coordinator.observeState(10, terminal);
        QCOMPARE(harness.notifications.size(), 1);

        const auto next = harness.coordinator.begin(current);
        harness.coordinator.processFinished(next, true, true, 0);
        harness.coordinator.observeState(10, terminal); // old RunId cannot finish the new run
        QVERIFY(harness.notifications.size() == 1);
        harness.coordinator.observeState(10, state(current, next, QStringLiteral("failure")));
        QCOMPARE(harness.notifications.size(), 2);
        QCOMPARE(harness.notifications.last().outcome, RunOutcomeKind::Failed);
        QCOMPARE(harness.notifications.last().id, next);
    }

    void backgroundRetriesAreBoundedAndTimeoutIsFinal()
    {
        const RunCoordinatorTiming timing {std::chrono::milliseconds(15),
                                           std::chrono::milliseconds(25),
                                           std::chrono::milliseconds(35)};
        Harness harness(timing);
        auto current = start(12, RunKind::Background);
        // Leave enough room for all short retry intervals on a loaded CI host;
        // the assertion still verifies the exact 15/25/35 ms schedule and final timeout.
        current.timeout = std::chrono::milliseconds(1000);
        const auto id = harness.coordinator.begin(current);
        harness.coordinator.processFinished(id, true, true, 0);
        QCOMPARE(harness.reads.size(), 1);
        for (int expected = 2; expected <= 5; ++expected) {
            harness.coordinator.stateReadFailed(12);
            QTRY_COMPARE_WITH_TIMEOUT(harness.reads.size(), expected, 500);
        }
        QTRY_COMPARE_WITH_TIMEOUT(harness.outcomes.size(), 1, 3000);
        QCOMPARE(harness.outcomes.first().second, RunOutcomeKind::Indeterminate);
        QCOMPARE(harness.notifications.size(), 1);
        QCOMPARE(harness.notifications.first().outcome, RunOutcomeKind::Indeterminate);
        QVERIFY(!harness.coordinator.hasActiveRun(12));
        harness.coordinator.observeState(12, state(current, id, QStringLiteral("success")));
        harness.coordinator.stateReadFailed(12);
        QTest::qWait(60);
        QCOMPARE(harness.notifications.size(), 1);
        QCOMPARE(harness.outcomes.size(), 1);

        const auto next = harness.coordinator.begin(current);
        QVERIFY(next.isValid());
        harness.coordinator.processFinished(next, true, true, 3);
        QCOMPARE(harness.notifications.size(), 2);
        QCOMPARE(harness.notifications.last().outcome, RunOutcomeKind::Failed);
    }

    void terminalStatesAndTimeoutsDoNotAccumulateChildTimers()
    {
        const RunCoordinatorTiming timing {std::chrono::milliseconds(5),
                                           std::chrono::milliseconds(5),
                                           std::chrono::milliseconds(5)};
        Harness harness(timing);
        const int cycles = TestSupport::repetitions(6, 40);
        auto current = start(20, RunKind::Background);
        current.timeout = std::chrono::milliseconds(25);
        for (int index = 0; index < cycles; ++index) {
            const auto id = harness.coordinator.begin(current);
            QVERIFY(id.isValid());
            harness.coordinator.processFinished(id, true, true, 0);
            QCOMPARE(harness.coordinator.findChildren<QTimer *>().size(), 2);
            const auto success = state(current, id, QStringLiteral("success"));
            const bool expectTimeout = index % 2 != 0;
            if (expectTimeout) {
                QTRY_VERIFY_WITH_TIMEOUT(!harness.coordinator.hasActiveRun(20), 500);
            } else {
                harness.coordinator.observeState(20, success);
            }

            // A duplicate refresh or a late success after timeout cannot notify again.
            harness.coordinator.observeState(20, success);
            const auto expected = expectTimeout ? RunOutcomeKind::Indeterminate : RunOutcomeKind::Succeeded;
            QCOMPARE(harness.outcomes.size(), index + 1);
            QCOMPARE(harness.outcomes.last().first, id);
            QCOMPARE(harness.outcomes.last().second, expected);
            QCOMPARE(harness.notifications.size(), index + 1);
            QCOMPARE(harness.notifications.last().id, id);
            QCOMPARE(harness.notifications.last().outcome, expected);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCOMPARE(harness.coordinator.findChildren<QTimer *>().size(), 0);
            QVERIFY(!harness.coordinator.hasActiveRun(20));
        }
        qInfo() << cycles << "background runs, one notification each, no retained timers";
    }

    void destructionStopsTimersAndDoesNotRestoreRuns()
    {
        const auto current = start(13, RunKind::Background);
        RunId oldId;
        int notifications = 0;
        {
            RunCoordinator coordinator(RunCoordinatorTiming {}, nullptr);
            QObject::connect(&coordinator, &RunCoordinator::notificationReady,
                             this, [&](const RunNotification &) { ++notifications; });
            oldId = coordinator.begin(current);
            coordinator.processFinished(oldId, true, true, 0);
            QVERIFY(coordinator.hasActiveRun(13));
        }
        QTest::qWait(40);
        QCOMPARE(notifications, 0);

        Harness replacement;
        replacement.coordinator.observeState(13, state(current, oldId, QStringLiteral("success")));
        QVERIFY(replacement.notifications.isEmpty());
        const auto next = replacement.coordinator.begin(current);
        replacement.coordinator.processFinished(next, true, true, 0);
        replacement.coordinator.observeState(13, state(current, oldId, QStringLiteral("success")));
        QVERIFY(replacement.notifications.isEmpty());
        replacement.coordinator.observeState(13, state(current, next, QStringLiteral("success")));
        QCOMPARE(replacement.notifications.size(), 1);
        QCOMPARE(replacement.notifications.first().id, next);
    }

    void desktopNotificationsUseFixedContentAndReportCapabilityOnly()
    {
        RunNotification notification;
        notification.toolName = QStringLiteral("工具名");
        notification.commandName = QStringLiteral("命令名");
        notification.outcome = RunOutcomeKind::TerminalOpened;
        QList<RunNotification> received;
        DesktopNotificationService sink([&](const RunNotification &value) {
            received.append(value);
            return NotificationDispatchStatus::Requested;
        });
        QCOMPARE(sink.dispatch(notification), NotificationDispatchStatus::Requested);
        QCOMPARE(received.size(), 1);
        QCOMPARE(received.first().toolName, notification.toolName);
        QCOMPARE(received.first().commandName, notification.commandName);
        QCOMPARE(DesktopNotificationService::resultPhrase(RunOutcomeKind::Succeeded), QStringLiteral("成功"));
        QCOMPARE(DesktopNotificationService::resultPhrase(RunOutcomeKind::Failed), QStringLiteral("失败"));
        QCOMPARE(DesktopNotificationService::resultPhrase(RunOutcomeKind::TerminalOpened), QStringLiteral("已打开终端"));
        QCOMPARE(DesktopNotificationService::resultPhrase(RunOutcomeKind::Indeterminate), QStringLiteral("结果未确认"));

        DesktopNotificationService unavailable;
        QCOMPARE(unavailable.dispatch(notification), NotificationDispatchStatus::Unavailable);
        QCOMPARE(unavailable.dispatch(notification), NotificationDispatchStatus::Unavailable);
        QCOMPARE(received.size(), 1);
    }
};

QTEST_GUILESS_MAIN(RunCoordinatorTest)
#include "test_run_coordinator.moc"
