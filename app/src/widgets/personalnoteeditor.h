#pragma once

#include "data/workspacerepository.h"

#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QToolButton;

class PersonalNoteEditor final : public QWidget
{
    Q_OBJECT

public:
    explicit PersonalNoteEditor(WorkspaceRepository repository, QWidget *parent = nullptr);

    PersonalNote savedNote() const { return savedNote_; }
    PersonalNote draftNote() const;
    bool isEditing() const { return editing_; }
    bool inputMethodActive() const { return composing_; }
    QString errorText() const;

    void setSavedNote(const PersonalNote &note);
    void setReadError(const QString &message);
    void beginEdit();
    void cancelEdit();
    bool commitIfEditing(QString *errorMessage = nullptr);

signals:
    void editingChanged(bool editing);
    void saved();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    bool saveDraft(bool stayEditing, QString *errorMessage);
    void toggleIcon();
    void updateIcon();
    void updateTypography();
    void setComposing(bool composing);
    void setError(const QString &message);
    void finishEditing();

    WorkspaceRepository repository_;
    PersonalNote savedNote_;
    PersonalNote editSnapshot_;
    NoteIcon draftIcon_ = NoteIcon::Plan;
    QToolButton *iconButton_ = nullptr;
    QPlainTextEdit *text_ = nullptr;
    QLabel *error_ = nullptr;
    bool editing_ = false;
    bool composing_ = false;
    bool readValid_ = false;
};
