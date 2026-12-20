#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>

class QMimeData;

// Manages portable images referenced by project collaboration records.
// Images inserted while editing are staged in memory and persisted atomically
// to <data>/record-images/ only when the record is saved.
class RecordImageStore final : public QObject
{
    Q_OBJECT

    struct PendingAsset {
        QByteArray bytes;
        QImage image;
        QSize size;
    };

public:
    // Implicitly shared values can cross worker threads without sharing a live store.
    class Snapshot {
        friend class RecordImageStore;
        QHash<QString, PendingAsset> pending;
    };
    Snapshot snapshot() const { Snapshot s; s.pending = pending_; return s; }
    void include(const Snapshot &s) { pending_.insert(s.pending); }

    static constexpr qint64 MaximumBytes = 16 * 1024 * 1024;
    static constexpr qint64 MaximumPixels = 32000000;
    static constexpr int MaximumAxis = 16384;

    explicit RecordImageStore(const QString &directory = {}, QObject *parent = nullptr);

    void setDirectory(const QString &directory);
    QString directory() const { return directory_; }

    static QString schemePrefix();
    static bool isValidId(const QString &id);
    static bool isSupportedImageFile(const QString &filePath);
    static bool hasImageMimeData(const QMimeData *mime);

    QString stageImage(const QImage &image, QString *error = nullptr);
    QString stageFile(const QString &filePath, QString *error = nullptr);
    QStringList stageMimeData(const QMimeData *mime, QString *error = nullptr);

    QImage image(const QString &id) const;
    QSize imageSize(const QString &id) const;
    bool hasImage(const QString &id) const;
    bool hasPending() const { return !pending_.isEmpty(); }

    bool commitReferenced(const QSet<QString> &ids, QString *error = nullptr);
    void discardPending();
    bool exportImage(const QString &id, const QString &destinationPath, QString *error = nullptr) const;

    static QSet<QString> extractIds(const QString &markdown);
    static quint64 editorGeneration();
    static bool removeIfUnopened(const QString &directory, const QString &id, quint64 generation);
    static int pruneUnreferenced(const QString &directory, const QSet<QString> &referencedIds);

private:
    QString stageEncoded(const QByteArray &bytes, const QString &extension, const QImage &decoded, QString *error);
    QString filePathForId(const QString &id) const;
    bool safeLocalFile(const QString &path) const;

    QString directory_;
    QHash<QString, PendingAsset> pending_;
    mutable QHash<QString, QImage> cache_;
    mutable QHash<QString, QSize> sizeCache_;
};
