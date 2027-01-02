#pragma once

#include <QByteArray>
#include <QString>

namespace ToolPackageArchive {

constexpr qint64 MaxPackageBytes = 64LL * 1024 * 1024;
constexpr int MaxPackageFiles = 2000;
constexpr qint64 MaxMetadataBytes = 64 * 1024;
constexpr qint64 MaxManifestBytes = 1024 * 1024;

struct PackageMetadata {
    QString id, name, version, summary, author, requirements, manifestRelativePath;
};

bool isValidToolId(const QString &id);
bool isValidSemver(const QString &version);
bool isValidDisplayText(const QString &text, int maxLength, bool allowEmpty = false);
bool isSafeRelativePath(const QString &relativePath);
bool hasReparseOrLink(const QString &path);
bool hasReparseAlongRelativePath(const QString &baseDirectory, const QString &relativePath);

bool readPackageMetadata(const QString &toolDirectory, const QString &expectedId,
                         PackageMetadata *metadata, QString *error = nullptr);
bool extractVerifiedZip(const QByteArray &zipBytes, const QString &expectedToolId,
                        const QString &expectedVersion, const QString &expectedManifest,
                        const QString &destinationDirectory, PackageMetadata *metadata = nullptr,
                        QString *error = nullptr);

} // namespace ToolPackageArchive
