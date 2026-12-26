#pragma once

#include "data/appdatabase.h"
#include <QWidget>

class EditorHeader;
class HeadingTextEdit;
class QLabel;
class QLineEdit;
class QStackedWidget;
class QTimer;
class QToolButton;
class RecordImageStore;

class RecordBodyPages final : public QWidget {
    Q_OBJECT
public:
    RecordBodyPages(AppDatabase *database, RecordImageStore *images, EditorHeader *header, QWidget *parent);
    void load(const QList<AppDatabase::RecordPage> &pages);
    const QList<AppDatabase::RecordPage> &pages() const { return pages_; }
    HeadingTextEdit *currentEditor() const;
    bool hasPendingName() const;
    void createFirst();

signals:
    void changed();

protected:
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    void selectPage(int index, bool focus = true);
    void appendPage(const QString &name);
    void nextPage();
    void editName(bool creating);
    void deletePage();
    void updateNavigation();
    void movePage(int from, int to);
    int dragTarget(const QPoint &global);
    void endDrag();

    AppDatabase *database_;
    RecordImageStore *images_;
    QStackedWidget *stack_;
    QWidget *empty_;
    QLineEdit *firstName_;
    QLabel *nameError_;
    QList<AppDatabase::RecordPage> pages_;
    QList<HeadingTextEdit *> opened_;
    int current_ = -1;
    QWidget *path_;
    class PageNameButton;
    PageNameButton *name_;
    QToolButton *previous_;
    QToolButton *next_;
    QList<PageNameButton *> pageButtons_;
    QToolButton *pressed_ = nullptr;
    QPoint pressPos_;
    QPoint dragPos_;
    int dragFrom_ = -1;
    int dragFirst_ = 0;
    int scrollStep_ = 0;
    QTimer *scrollTimer_;
    QWidget *dropLine_;
};
