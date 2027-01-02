#pragma once

#include "data/appdatabase.h"
#include "toollibrary.h"

#include <QHash>
#include <QList>
#include <QWidget>
#include <array>
#include <functional>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

class ToolLibraryWidget final : public QWidget
{
    Q_OBJECT
public:
    struct Callbacks {
        std::function<bool(const QString &externalId)> isRegistered, isToolBusy;
        std::function<QString(const QString &externalId)> registeredDisplayName;
        std::function<QList<AppDatabase::ToolGroup>()> listGroups;
        std::function<bool(const PreparedToolPackage &prepared, int targetGroupId, QString *error)> installPrepared;
        std::function<bool(const InstalledLibraryTool &installed, int targetGroupId, QString *error)> registerInstalled;
        std::function<bool(const QString &id, const QString &displayName, bool hasState, QString *error)> uninstallTool;
    };

    explicit ToolLibraryWidget(ToolLibrary &library, const QList<AppDatabase::ToolGroup> &groups,
                               int defaultGroupId, Callbacks callbacks, QWidget *parent = nullptr);
    ~ToolLibraryWidget() override;

    void initializeIfNeeded();
    void refreshCatalog();
    void refreshRows();
    void cancelPendingWork();
    bool isDownloadActive() const { return !downloadingId_.isEmpty() || library_.isDownloadingOrExtracting(); }
    bool handleEscape();
    void focusDefaultControl();
    void notifySwitchBlocked();

signals:
    void manualTabRequested();
    void viewToolRequested();

protected:
    bool eventFilter(QObject *object, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    enum class StatusKind { Muted, Success, Warning, Error };
    enum class EmptyAction { None, SignIn, SwitchAccount, Refresh, ManualTab };

    struct ToolRow {
        QString id, name, version, updateVer, summary, author, group, requirements;
        qint64 size = 0;
        bool installed = false, registered = false, hasState = false;
    };

    void syncView() { refreshRows(); updateAuthBar(); }
    void populateGroups(const QList<AppDatabase::ToolGroup> &groups, int preferredGroupId);
    void updateColumnWidths();
    void updateAuthBar();
    void updateEmptyState();
    void updateCountdownText();
    void startSignIn(bool switchAccount);
    void signOutAccount();
    void copyDeviceCode(bool openBrowser);
    void filterRows();
    void updateRowActions(QTreeWidgetItem *item, const ToolRow &row);
    void updateSelectedDetails();
    void runAction(QTreeWidgetItem *item, bool updateOnly = false);
    void triggerRemoveAction(QTreeWidgetItem *item);
    void showItemMenu(QTreeWidgetItem *item, const QPoint &globalPos);
    void showStatus(const QString &message, StatusKind kind = StatusKind::Muted, bool showViewTool = false);
    QTreeWidgetItem *findItem(const QString &id) const;

    ToolLibrary &library_;
    Callbacks callbacks_;
    bool initialized_ = false, accessDenied_ = false, updating_ = false;
    QString lastCatalogError_, downloadingId_, downloadingName_, pendingUserCode_;
    QUrl pendingVerifyUri_;
    QHash<QString, QString> itemErrors_;
    QHash<QString, ToolRow> rows_;
    std::array<EmptyAction, 3> emptyActions_{EmptyAction::None, EmptyAction::None, EmptyAction::None};

    QFrame *authBar_ = nullptr, *devicePanel_ = nullptr, *detailBar_ = nullptr;
    QLabel *authDot_ = nullptr, *accountLabel_ = nullptr;
    QLabel *deviceCodeLabel_ = nullptr, *deviceCountdownLabel_ = nullptr, *deviceHintLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr, *emptyIcon_ = nullptr, *emptyTitle_ = nullptr, *emptyMessage_ = nullptr;
    QLabel *detailName_ = nullptr, *detailVersionTag_ = nullptr, *detailSummary_ = nullptr, *detailMeta_ = nullptr;
    QPushButton *loginButton_ = nullptr, *cancelLoginButton_ = nullptr, *switchAccountButton_ = nullptr, *signOutButton_ = nullptr;
    QPushButton *copyAndOpenButton_ = nullptr, *refreshButton_ = nullptr, *viewToolButton_ = nullptr, *cancelActionButton_ = nullptr;
    std::array<QPushButton *, 3> emptyButtons_{};
    QTimer *countdownTimer_ = nullptr;
    QLineEdit *search_ = nullptr;
    QComboBox *groupCombo_ = nullptr;
    QWidget *statusRow_ = nullptr, *emptyPage_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QStackedWidget *contentStack_ = nullptr;
    QTreeWidget *list_ = nullptr;
    QTreeWidgetItem *installedGroup_ = nullptr, *availableGroup_ = nullptr;
};
