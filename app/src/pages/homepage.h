#pragma once

#include "data/workspacerepository.h"
#include "workspacepage.h"

#include <QWidget>

class ClipboardMonitor;
class GlobalShortcut;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QVBoxLayout;
class PersonalNoteEditor;

class HomePage final : public QWidget
{
    Q_OBJECT

public:
    explicit HomePage(AppDatabase *database, QWidget *parent = nullptr);
    ~HomePage() override;

    void reload();
    void bindQuickActions(GlobalShortcut *clipboard, GlobalShortcut *ocr, ClipboardMonitor *monitor);
    bool commitIfEditing(QString *errorMessage = nullptr);
    void showNavigationError(const QString &message);
    QString pendingNavigationTarget() const { return pendingNavigationTarget_; }
    PersonalNoteEditor *noteEditor() const { return noteEditor_; }

signals:
    void demoRecordRequested();
    void exampleToolRequested();
    void projectOpenRequested(int projectId);
    void toolOpenRequested(const QString &canonicalKey);
    void moduleRequested(WorkspacePage page);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct Section {
        QListWidget *list = nullptr;
        QStackedWidget *stack = nullptr;
        QLabel *state = nullptr;
        QPushButton *action = nullptr;
        QPushButton *example = nullptr;
        QPushButton *retry = nullptr;
    };

    Section makeSection(RecentKind kind, const QString &title, const QString &emptyText,
                        const QString &actionText, QWidget *parent);
    void reloadSection(const Section &section, RecentKind kind);
    void activateRecent(RecentKind kind, const QString &stableKey, const QString &displayName);
    static QString sectionObjectSuffix(RecentKind kind);

    AppDatabase *database_ = nullptr;
    Section projects_;
    Section tools_;
    PersonalNoteEditor *noteEditor_ = nullptr;
    QVBoxLayout *noteLayout_ = nullptr;
    QWidget *quickActions_ = nullptr;
    QLabel *navigationError_ = nullptr;
    QPushButton *noteRetry_ = nullptr;
    QString pendingNavigationTarget_;
};
