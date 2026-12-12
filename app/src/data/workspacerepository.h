#pragma once

#include "repositorybase.h"
#include "toolidentity.h"

#include <QDateTime>
#include <QList>
#include <QString>

class QSqlDatabase;

// These values are persisted in schema 11; do not renumber them.
enum class RecentKind {
    Project = 1,
    Tool = 2
};

enum class NoteIcon {
    Plan,
    Idea
};

enum class AccessOrigin {
    UserOpen,
    Restore,
    Background
};

struct RecentObjectRef {
    RecentKind kind = RecentKind::Project;
    QString stableKey;
};

struct RecentObject {
    RecentObjectRef ref;
    QString displayName;
    QDateTime openedAt;
    qint64 sequence = 0;
};

struct PersonalNote {
    QString text;
    NoteIcon icon = NoteIcon::Plan;
};

// A view over AppDatabase's existing named connection. It never opens or owns
// a second connection, which also lets object deletion and recent-item cleanup
// participate in one transaction.
class WorkspaceRepository final : public RepositoryBase
{
public:
    using RepositoryBase::RepositoryBase;

    static constexpr int RecentLimit = 10;
    static constexpr int NoteGraphemeLimit = 300;
    static constexpr int NoteLineLimit = 4;
    static inline const QString PersonalNoteSettingKey = QStringLiteral("workspace.personal_note.v1");

    QList<RecentObject> recentObjects(RecentKind kind, QString *errorMessage = nullptr) const;
    bool recordOpen(const RecentObjectRef &object, QString *errorMessage = nullptr);
    // Public removal is for references whose object is confirmed absent. Actual
    // object deletion must use the two coordinated methods below.
    bool removeObject(const RecentObjectRef &object, QString *errorMessage = nullptr);

    PersonalNote personalNote(QString *errorMessage = nullptr) const;
    bool savePersonalNote(const PersonalNote &note, QString *errorMessage = nullptr);

    bool deleteProjectAndRecent(int projectId, QString *errorMessage = nullptr);
    bool deleteToolAndRecent(int toolId, QString *errorMessage = nullptr);

private:
    bool removeObjectInTransaction(const RecentObjectRef &object, QString *errorMessage) const;
    bool commit(QSqlDatabase &database, QString *errorMessage) const;
    static bool validReference(const RecentObjectRef &object, QString *errorMessage);
    static bool validNote(const PersonalNote &note, QString *errorMessage);
};