#pragma once

#include "data/appdatabase.h"
#include "ui/contentworkspace.h"

class RecordImageStore;
class RecordBodyPages;
class StyledTitleEdit;

class CollaborationRecordDialog final : public DraftDialog {
    Q_OBJECT
public:
    CollaborationRecordDialog(AppDatabase *database, AppDatabase::WorkRecord record, QWidget *parent = nullptr);
    bool hasSaved() const { return saved_; }
    const AppDatabase::WorkRecord &record() const { return record_; }
    static QString displayTitle(const AppDatabase::WorkRecord &record);
    static QString kindName(AppDatabase::FileKind kind);
    static QIcon kindIcon(AppDatabase::FileKind kind);
    void setFileKind(AppDatabase::FileKind kind);
signals:
    void savedRecord(int id);

private:
    bool save();
    AppDatabase *database_;
    AppDatabase::WorkRecord record_;
    RecordImageStore *imageStore_;
    QString savedTitle_;
    bool saved_ = false;
    StyledTitleEdit *title_;
    RecordBodyPages *body_;
};
