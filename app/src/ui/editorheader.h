#pragma once

#include <QFrame>

class QHBoxLayout;
class QTimer;
class QToolButton;

// Shared by the record and clipboard editors. The title stays a real input
// so its selection, formatting, IME composition and undo stack survive edits.
class EditorHeader final : public QFrame {
    Q_OBJECT
public:
    EditorHeader(QWidget *title, const QString &icon, const QString &statusName, QWidget *parent);
    QHBoxLayout *path() const { return path_; }
    QHBoxLayout *actions() const { return actions_; }
    void setTypeIcon(const QIcon &icon, const QString &name);
    void setModified(bool modified, const QString &missing);
    void showError(const QString &error);
    void showSaved(const QString &description);

signals:
    void saveRequested();
    void closeRequested();

private:
    void indicate(const QString &symbol, const QString &hint, const char *role);
    QHBoxLayout *path_;
    QHBoxLayout *actions_;
    QToolButton *type_;
    QToolButton *status_;
    QTimer *clear_;
};
