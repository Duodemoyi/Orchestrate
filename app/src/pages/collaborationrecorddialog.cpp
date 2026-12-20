#include "collaborationrecorddialog.h"
#include "recordbodypages.h"
#include "ui/editorheader.h"
#include "ui/theme.h"
#include "widgets/markdowntext.h"
#include "widgets/recordimagestore.h"
#include "widgets/styledtitleedit.h"

#include <QDir>
#include <QFileInfo>
#include <QVBoxLayout>

QString CollaborationRecordDialog::displayTitle(const AppDatabase::WorkRecord &record)
{
    if (!MarkdownText::stripColorMarkup(record.title).trimmed().isEmpty()) return record.title.trimmed();
    for (QString line : record.pages.value(0).content.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty()) continue;
        MarkdownText::ImageToken image;
        if (MarkdownText::parseStandaloneImage(line, &image))
            return image.alt.isEmpty() ? QStringLiteral("[图片]") : QStringLiteral("[图片] %1").arg(image.alt);
        return line.left(120);
    }
    return QStringLiteral("未命名") + kindName(record.kind);
}

QString CollaborationRecordDialog::kindName(AppDatabase::FileKind kind)
{
    return kind == AppDatabase::FileKind::Note ? QStringLiteral("笔记") : QStringLiteral("记录");
}

QIcon CollaborationRecordDialog::kindIcon(AppDatabase::FileKind kind)
{
    return UiTheme::icon(kind == AppDatabase::FileKind::Note ? "note-book" : "record-clock");
}

void CollaborationRecordDialog::setFileKind(AppDatabase::FileKind kind)
{
    record_.kind = kind;
    const auto label = kindName(kind);
    editorHeader()->setTypeIcon(kindIcon(kind), label);
    setWindowTitle((record_.id > 0 ? QStringLiteral("编辑") : QStringLiteral("添加")) + label);
}

CollaborationRecordDialog::CollaborationRecordDialog(AppDatabase *database,
    AppDatabase::WorkRecord record, QWidget *parent)
    : DraftDialog(parent), database_(database), record_(std::move(record))
{
    setObjectName("collaborationRecordDialog");
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    resize(880, 660);
    setMinimumSize(560, 400);

    const QString imageDirectory = database_ && !database_->databasePath().isEmpty()
        ? QFileInfo(database_->databasePath()).dir().filePath(QStringLiteral("record-images"))
        : QString();
    imageStore_ = new RecordImageStore(imageDirectory, this);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    title_ = new StyledTitleEdit(this);
    title_->setObjectName("workRecordTitle");
    title_->setAccessibleName(QStringLiteral("标题"));
    title_->setPlaceholderText(QStringLiteral("填写标题"));
    title_->setText(record_.id > 0 ? displayTitle(record_) : record_.title);
    savedTitle_ = title_->text().trimmed();
    layout->addWidget(createEditorHeader(title_, "note", "recordSaveStatus"));
    setFileKind(record_.kind);
    body_ = new RecordBodyPages(database_, imageStore_, editorHeader(), this);
    body_->load(record_.pages);
    layout->addWidget(body_, 1);

    dirty = [this] {
        return title_->text().trimmed() != savedTitle_ || body_->hasPendingName() || body_->pages() != record_.pages;
    };
    resetDraft = [this] {
        imageStore_->discardPending();
        title_->setText(savedTitle_);
        if (body_->hasPendingName() || body_->pages() != record_.pages) body_->load(record_.pages);
        updateSaveStatus();
    };
    saveDraft = [this] { return save(); };
    const auto changed = [this] { updateSaveStatus(); };
    connect(title_, &StyledTitleEdit::textChanged, this, changed);
    connect(body_, &RecordBodyPages::changed, this, changed);
    if (record_.id <= 0) title_->setFocus();
}

bool CollaborationRecordDialog::save()
{
    if (MarkdownText::stripColorMarkup(title_->text()).trimmed().isEmpty()) {
        showSaveError(QStringLiteral("请填写%1标题。").arg(kindName(record_.kind)));
        title_->setFocus();
        return false;
    }
    if (body_->hasPendingName()) body_->createFirst();
    if (!dirty() && record_.id > 0) return true;
    auto draft = record_;
    draft.title = title_->text().trimmed();
    draft.pages = body_->pages();

    QString error;
    QSet<QString> referenced;
    for (const auto &page : std::as_const(draft.pages))
        referenced.unite(RecordImageStore::extractIds(page.content));
    if (!imageStore_->commitReferenced(referenced, &error) || !database_->saveWorkRecord(&draft, &error)) {
        showSaveError(error);
        return false;
    }
    record_ = draft;
    saved_ = true;
    savedTitle_ = draft.title;
    setFileKind(record_.kind);
    showSavedStatus();
    emit savedRecord(record_.id);
    return true;
}
