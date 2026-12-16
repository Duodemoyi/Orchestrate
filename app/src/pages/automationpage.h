#pragma once

#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QWidget>

#include "../data/appdatabase.h"
#include "data/toolidentity.h"
#include "automation/manifestparser.h"
#include "automation/automationservice.h"

class QFrame;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;

class AutomationPage final : public QWidget
{
    Q_OBJECT

public:
    explicit AutomationPage(AppDatabase *database, QWidget *parent = nullptr,
                            AutomationService *service = nullptr, int restoredTool = 0);
    bool readingManifest() const { return !manifestReadsInFlight_.isEmpty(); }

    // Re-read every registered tool state once when the application starts.
    // This is intentionally separate from showing/restoring the tray window.
    void refreshAllStates();
    bool hasRunningCommands() const;
    void reportNotificationUnavailable();
    void importExample();
    bool showToolOverview(const ToolIdentity &identity, QString *errorMessage = nullptr);
    int currentToolId() const { return selectedToolId_; }

signals:
    void desktopNotificationRequested(const RunNotification &notification);
    void toolOpenRequested(const ToolIdentity &identity);
    void homeRequested();

protected:
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    friend class AutomationContractTest;
    friend class ConfigurableToolsTest;
    static constexpr int kGroupItem = 1;
    static constexpr int kToolItem = 2;
    static constexpr int kHasStateFileRole = Qt::UserRole + 2;
    inline static const QString kUngroupedNameKey = QStringLiteral("automation.ungrouped_name");
    using ParsedManifest = ManifestParser::Manifest;

    void loadAll(int preferredToolId = 0);
    void handleTreeSelection();
    void showTreeContextMenu(const QPoint &position);
    void updateToolIcon(int toolId);
    void updateToolIcon(QTreeWidgetItem *item);
    QString ungroupedName() const;
    bool findTool(int toolId, AppDatabase::AutomationTool *tool) const;

    void loadToolDetails(int toolId);
    void showToolInformation(int toolId);
    void showEmptyDetails(int groupId = -1);
    void createGroup();
    void renameGroup();
    void deleteGroup();
    void showCommandContextMenu(const QPoint &position);
    void updateCommandRowMetrics();
    bool saveUserCommands(int toolId, const QList<AppDatabase::ToolCommand> &commands);
    bool canEditTool(int toolId);
    bool confirmManifestUpdate(const AppDatabase::AutomationTool &current, const ParsedManifest &manifest);
    void discoverCommands(int toolId = 0);
    void finishManifestReload(const AppDatabase::AutomationTool &tool, const QByteArray &data);
    bool readManifest(const QString &sourcePath,
                      QByteArray *data,
                      QString *errorMessage) const;
    bool parseManifest(const QByteArray &manifestData,
                       const QString &sourcePath,
                       const QString &sshHost,
                       ParsedManifest *manifest,
                       QString *errorMessage,
                       const QString &wslDistribution = QString(),
                       const QString &wslUser = QString(),
                       const QString &sshUser = QString()) const;
    bool applyManifestUpdate(int toolId, ParsedManifest manifest);
    void reloadManifest();
    void deleteTool();
    void refreshState();
    void renderState(const QJsonObject &state);
    void renderStateMessage(const QString &badge, const QString &result, const QString &message);
    void clearStateItems();

    void runCommand(QListWidgetItem *item);
    void renderRunRecord();
    void showError(const QString &message);

    QSet<int> manifestReadsInFlight_;

    QTreeWidget *tree_ = nullptr;
    QLabel *groupHint_ = nullptr;

    QStackedWidget *detailsStack_ = nullptr;
    QLabel *emptyTitle_ = nullptr;
    QLabel *emptyMessage_ = nullptr;

    QLabel *toolName_ = nullptr;
    QLabel *toolSource_ = nullptr;
    QPushButton *reloadManifestButton_ = nullptr;
    QPushButton *deleteToolButton_ = nullptr;

    QLabel *stateBadge_ = nullptr;
    QWidget *stateSection_ = nullptr;
    QLabel *stateSummary_ = nullptr;
    QLabel *stateItemsTitle_ = nullptr;
    QWidget *stateItemsBox_ = nullptr;
    QVBoxLayout *stateItemsLayout_ = nullptr;

    QListWidget *commandList_ = nullptr;
    QLabel *commandHint_ = nullptr;
    QFrame *runPanel_ = nullptr;
    QLabel *runTitle_ = nullptr;
    QLabel *runStatus_ = nullptr;
    QPlainTextEdit *runOutput_ = nullptr;
    QLabel *notificationStatus_ = nullptr;
    int displayedOutputTool_ = -1;
    qint64 displayedOutputStart_ = 0;
    qint64 displayedOutputEnd_ = 0;

    AppDatabase *database_ = nullptr;
    AutomationService *service_ = nullptr;
    bool restoringTool_ = false;
    int selectedGroupId_ = 0;
    int selectedToolId_ = 0;
    bool notificationUnavailableExplained_ = false;
};
