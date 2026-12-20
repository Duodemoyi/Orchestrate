#include "recordimagestore.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMimeData>
#include <QMutex>
#include <QPixmap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

namespace {
QMutex editorLock;
quint64 generation = 0;
bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool validDimensions(const QSize &size)
{
    return size.isValid() && size.width() > 0 && size.height() > 0
        && size.width() <= RecordImageStore::MaximumAxis
        && size.height() <= RecordImageStore::MaximumAxis
        && qint64(size.width()) * size.height() <= RecordImageStore::MaximumPixels;
}

bool hasLink(const QFileInfo &info)
{
    return info.isSymLink() || info.isJunction();
}

QString normalizedExtension(const QByteArray &format)
{
    const QByteArray lower = format.toLower();
    if (lower == "png") return QStringLiteral("png");
    if (lower == "jpg" || lower == "jpeg") return QStringLiteral("jpg");
    if (lower == "webp") return QStringLiteral("webp");
    return {};
}

bool encodeImage(const QImage &image, const QString &preferredExtension, QByteArray *bytes, QString *extension, QString *error)
{
    if (image.isNull() || !validDimensions(image.size())) {
        return fail(error, QStringLiteral("图片无效或尺寸超出上限。"));
    }
    const bool useJpeg = preferredExtension == QStringLiteral("jpg") && !image.hasAlphaChannel();
    const char *format = useJpeg ? "JPEG" : "PNG";
    const QString outExt = useJpeg ? QStringLiteral("jpg") : QStringLiteral("png");
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, format, useJpeg ? 90 : -1) || out.isEmpty()) {
        return fail(error, QStringLiteral("无法编码图片。"));
    }
    if (out.size() > RecordImageStore::MaximumBytes) {
        return fail(error, QStringLiteral("图片编码后超过 16 MiB 上限。"));
    }
    *bytes = std::move(out);
    *extension = outExt;
    return true;
}

bool readValidatedImageFile(const QString &filePath, QByteArray *outBytes, QString *outExt, QImage *outImage, QString *error)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile() || hasLink(info)) {
        return fail(error, QStringLiteral("无法读取该图片文件。"));
    }
    if (info.size() <= 0 || info.size() > RecordImageStore::MaximumBytes) {
        return fail(error, QStringLiteral("图片文件为空或超过 16 MiB 上限。"));
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(error, QStringLiteral("无法打开图片文件：%1").arg(file.errorString()));
    }
    const QByteArray raw = file.read(RecordImageStore::MaximumBytes + 1);
    if (raw.isEmpty() || raw.size() > RecordImageStore::MaximumBytes || file.error() != QFile::NoError) {
        return fail(error, QStringLiteral("读取图片文件失败或超过 16 MiB 上限。"));
    }

    QBuffer buffer;
    buffer.setData(raw);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    const QByteArray detectedFormat = reader.format();
    const QSize declaredSize = reader.size();
    if (declaredSize.isValid() && !validDimensions(declaredSize)) {
        return fail(error, QStringLiteral("图片分辨率超出 3200 万像素或 16384 像素边长上限。"));
    }
    const auto transform = reader.transformation();
    const QImage decoded = reader.read();
    if (decoded.isNull() || !validDimensions(decoded.size())) {
        return fail(error, QStringLiteral("无法解析该图片文件，或分辨率超出上限。"));
    }

    const QString directExt = normalizedExtension(detectedFormat);
    if (!directExt.isEmpty() && transform == QImageIOHandler::TransformationNone) {
        *outBytes = raw;
        *outExt = directExt;
        *outImage = decoded;
        return true;
    }
    if (!encodeImage(decoded, directExt, outBytes, outExt, error)) return false;
    *outImage = decoded;
    return true;
}
} // namespace

RecordImageStore::RecordImageStore(const QString &directory, QObject *parent)
    : QObject(parent), directory_(directory)
{
    QMutexLocker lock(&editorLock);
    ++generation;
}

quint64 RecordImageStore::editorGeneration()
{
    QMutexLocker lock(&editorLock);
    return generation;
}

bool RecordImageStore::removeIfUnopened(const QString &directory, const QString &id, quint64 expected)
{
    // An editor can retain an image via a draft or undo even after the SQL row changes.
    QMutexLocker lock(&editorLock);
    if (generation != expected || !isValidId(id) || hasLink(QFileInfo(directory))) return false;
    const QFileInfo file(QDir(directory).filePath(id));
    if (file.isFile() && !hasLink(file)) QFile::remove(file.filePath());
    return true;
}

void RecordImageStore::setDirectory(const QString &directory)
{
    if (directory_ == directory) return;
    directory_ = directory;
    cache_.clear();
    sizeCache_.clear();
}

QString RecordImageStore::schemePrefix()
{
    return QStringLiteral("record-image:");
}

bool RecordImageStore::isValidId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{32}\\.(?:png|jpg|webp)\\z"));
    return pattern.match(id).hasMatch();
}

bool RecordImageStore::isSupportedImageFile(const QString &filePath)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile() || hasLink(info)) return false;
    static const QSet<QString> extensions {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("gif")
    };
    const QString suffix = info.suffix().toLower();
    if (extensions.contains(suffix)) return true;
    return !QImageReader::imageFormat(filePath).isEmpty();
}

bool RecordImageStore::hasImageMimeData(const QMimeData *mime)
{
    if (!mime) return false;
    if (mime->hasImage() || mime->hasFormat(QStringLiteral("image/png"))
        || mime->hasFormat(QStringLiteral("image/jpeg"))
        || mime->hasFormat(QStringLiteral("image/webp"))) {
        return true;
    }
    if (mime->hasUrls()) {
        for (const auto &url : mime->urls()) {
            if (url.isLocalFile() && isSupportedImageFile(url.toLocalFile())) return true;
        }
    }
    return false;
}

QString RecordImageStore::filePathForId(const QString &id) const
{
    if (directory_.isEmpty() || !isValidId(id)) return {};
    return QDir(directory_).filePath(id);
}

bool RecordImageStore::safeLocalFile(const QString &path) const
{
    if (path.isEmpty() || directory_.isEmpty()) return false;
    const QFileInfo dirInfo(directory_);
    if (!dirInfo.exists() || !dirInfo.isDir() || hasLink(dirInfo)) return false;
    const QFileInfo fileInfo(path);
    return fileInfo.exists() && fileInfo.isFile() && !hasLink(fileInfo);
}

QString RecordImageStore::stageEncoded(const QByteArray &bytes, const QString &extension, const QImage &decoded, QString *error)
{
    if (bytes.isEmpty() || bytes.size() > MaximumBytes || decoded.isNull() || !validDimensions(decoded.size())) {
        fail(error, QStringLiteral("图片无效或超出大小限制。"));
        return {};
    }
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(32));
    const QString id = hash + QLatin1Char('.') + extension;
    if (!isValidId(id)) {
        fail(error, QStringLiteral("图片格式不受支持。"));
        return {};
    }
    const QString existingPath = filePathForId(id);
    if (!safeLocalFile(existingPath)) {
        pending_.insert(id, {bytes, decoded, decoded.size()});
    }
    cache_.insert(id, decoded);
    sizeCache_.insert(id, decoded.size());
    return id;
}

QString RecordImageStore::stageImage(const QImage &image, QString *error)
{
    QByteArray bytes;
    QString extension;
    if (!encodeImage(image, QStringLiteral("png"), &bytes, &extension, error)) return {};
    return stageEncoded(bytes, extension, image, error);
}

QString RecordImageStore::stageFile(const QString &filePath, QString *error)
{
    QByteArray bytes;
    QString extension;
    QImage decoded;
    if (!readValidatedImageFile(filePath, &bytes, &extension, &decoded, error)) return {};
    return stageEncoded(bytes, extension, decoded, error);
}

QStringList RecordImageStore::stageMimeData(const QMimeData *mime, QString *error)
{
    QStringList ids;
    if (!mime) return ids;

    if (mime->hasUrls()) {
        QString firstError;
        bool hadImageUrl = false;
        for (const auto &url : mime->urls()) {
            if (!url.isLocalFile()) continue;
            const QString path = url.toLocalFile();
            if (!isSupportedImageFile(path)) continue;
            hadImageUrl = true;
            QString itemError;
            const QString id = stageFile(path, &itemError);
            if (!id.isEmpty()) ids.append(id);
            else if (firstError.isEmpty()) firstError = itemError;
        }
        if (!ids.isEmpty()) return ids;
        if (hadImageUrl) {
            if (error) *error = firstError.isEmpty() ? QStringLiteral("无法导入拖入的图片文件。") : firstError;
            return {};
        }
    }

    for (const auto &[mimeType, ext] : {
             std::pair{QStringLiteral("image/png"), QStringLiteral("png")},
             std::pair{QStringLiteral("image/jpeg"), QStringLiteral("jpg")},
             std::pair{QStringLiteral("image/webp"), QStringLiteral("webp")}
         }) {
        if (!mime->hasFormat(mimeType)) continue;
        const QByteArray raw = mime->data(mimeType);
        if (raw.isEmpty()) continue;
        if (raw.size() > MaximumBytes) {
            fail(error, QStringLiteral("剪贴板图片超过 16 MiB 上限。"));
            return {};
        }
        QBuffer buffer;
        buffer.setData(raw);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        reader.setDecideFormatFromContent(true);
        reader.setAutoTransform(true);
        const QSize declared = reader.size();
        if (declared.isValid() && !validDimensions(declared)) {
            fail(error, QStringLiteral("剪贴板图片分辨率超出上限。"));
            return {};
        }
        const auto transform = reader.transformation();
        const QImage decoded = reader.read();
        if (!decoded.isNull() && validDimensions(decoded.size())) {
            const QString detected = normalizedExtension(reader.format());
            QString id;
            if (!detected.isEmpty() && transform == QImageIOHandler::TransformationNone) {
                id = stageEncoded(raw, detected, decoded, error);
            } else {
                id = stageImage(decoded, error);
            }
            if (!id.isEmpty()) return {id};
            return {};
        }
    }

    if (mime->hasImage()) {
        const QVariant variant = mime->imageData();
        QImage img = qvariant_cast<QImage>(variant);
        if (img.isNull() && variant.canConvert<QPixmap>()) img = qvariant_cast<QPixmap>(variant).toImage();
        const QString id = stageImage(img, error);
        if (!id.isEmpty()) return {id};
    }
    return {};
}

QImage RecordImageStore::image(const QString &id) const
{
    if (!isValidId(id)) return {};
    if (const auto it = pending_.constFind(id); it != pending_.cend()) return it->image;
    if (const auto it = cache_.constFind(id); it != cache_.cend()) return it.value();

    const QString path = filePathForId(id);
    if (!safeLocalFile(path)) return {};
    const QFileInfo info(path);
    if (info.size() <= 0 || info.size() > MaximumBytes) return {};

    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    const QSize declared = reader.size();
    if (declared.isValid() && !validDimensions(declared)) return {};
    const QImage decoded = reader.read();
    if (decoded.isNull() || !validDimensions(decoded.size())) return {};

    cache_.insert(id, decoded);
    sizeCache_.insert(id, decoded.size());
    return decoded;
}

QSize RecordImageStore::imageSize(const QString &id) const
{
    if (!isValidId(id)) return {};
    if (const auto it = pending_.constFind(id); it != pending_.cend()) return it->size;
    if (const auto it = sizeCache_.constFind(id); it != sizeCache_.cend()) return it.value();
    if (const auto it = cache_.constFind(id); it != cache_.cend()) return it->size();

    const QString path = filePathForId(id);
    if (!safeLocalFile(path)) return {};
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);
    const QSize declared = reader.size();
    if (declared.isValid() && validDimensions(declared)) {
        sizeCache_.insert(id, declared);
        return declared;
    }
    const QImage decoded = image(id);
    return decoded.isNull() ? QSize{} : decoded.size();
}

bool RecordImageStore::hasImage(const QString &id) const
{
    if (!isValidId(id)) return false;
    if (pending_.contains(id) || cache_.contains(id)) return true;
    return safeLocalFile(filePathForId(id));
}

bool RecordImageStore::commitReferenced(const QSet<QString> &ids, QString *error)
{
    bool needsWrite = false;
    for (const QString &id : ids) {
        if (pending_.contains(id)) { needsWrite = true; break; }
    }
    if (!needsWrite) {
        return true;
    }
    if (directory_.isEmpty()) {
        return fail(error, QStringLiteral("未配置图片存储目录。"));
    }
    if (!QDir().mkpath(directory_)) {
        return fail(error, QStringLiteral("无法创建图片目录：%1").arg(directory_));
    }
    const QFileInfo dirInfo(directory_);
    if (!dirInfo.isDir() || hasLink(dirInfo)) {
        return fail(error, QStringLiteral("图片目录不可用。"));
    }

    QStringList committed;
    for (const QString &id : ids) {
        const auto it = pending_.constFind(id);
        if (it == pending_.cend()) continue;
        const QString target = filePathForId(id);
        if (safeLocalFile(target)) {
            cache_.insert(id, it->image);
            sizeCache_.insert(id, it->size);
            committed.append(id);
            continue;
        }
        QSaveFile file(target);
        if (!file.open(QIODevice::WriteOnly) || file.write(it->bytes) != it->bytes.size() || !file.commit()) {
            return fail(error, QStringLiteral("无法保存图片文件：%1").arg(file.errorString()));
        }
        cache_.insert(id, it->image);
        sizeCache_.insert(id, it->size);
        committed.append(id);
    }
    // Only remove committed entries so images still reachable via the editor's undo stack
    // can still be persisted if the user undoes a deletion and saves again.
    for (const QString &id : committed) pending_.remove(id);
    return true;
}

void RecordImageStore::discardPending()
{
    for (auto it = pending_.cbegin(); it != pending_.cend(); ++it) {
        if (!safeLocalFile(filePathForId(it.key()))) {
            cache_.remove(it.key());
            sizeCache_.remove(it.key());
        }
    }
    pending_.clear();
}

bool RecordImageStore::exportImage(const QString &id, const QString &destinationPath, QString *error) const
{
    if (!isValidId(id) || destinationPath.isEmpty()) {
        return fail(error, QStringLiteral("图片无效或目标路径为空。"));
    }
    const QFileInfo destInfo(destinationPath);
    const QString destSuffix = destInfo.suffix().toLower();
    const QString idSuffix = QFileInfo(id).suffix().toLower();

    if (destSuffix.isEmpty() || destSuffix == idSuffix || (destSuffix == QStringLiteral("jpeg") && idSuffix == QStringLiteral("jpg"))) {
        if (const auto it = pending_.constFind(id); it != pending_.cend()) {
            QSaveFile out(destinationPath);
            if (!out.open(QIODevice::WriteOnly) || out.write(it->bytes) != it->bytes.size() || !out.commit()) {
                return fail(error, QStringLiteral("导出图片失败：%1").arg(out.errorString()));
            }
            return true;
        }
        const QString sourcePath = filePathForId(id);
        if (safeLocalFile(sourcePath)) {
            QFile src(sourcePath);
            if (!src.open(QIODevice::ReadOnly)) {
                return fail(error, QStringLiteral("无法读取图片文件：%1").arg(src.errorString()));
            }
            const QByteArray bytes = src.read(MaximumBytes + 1);
            if (bytes.isEmpty() || bytes.size() > MaximumBytes || src.error() != QFile::NoError)
                return fail(error, QStringLiteral("图片读取失败或超过 16 MiB。"));
            QSaveFile out(destinationPath);
            if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
                return fail(error, QStringLiteral("导出图片失败：%1").arg(out.errorString()));
            }
            return true;
        }
    }

    const QImage img = image(id);
    if (img.isNull()) return fail(error, QStringLiteral("找不到该图片数据。"));
    const char *format = destSuffix == QStringLiteral("jpg") || destSuffix == QStringLiteral("jpeg") ? "JPEG"
        : destSuffix == QStringLiteral("webp") ? "WEBP"
        : destSuffix == QStringLiteral("bmp") ? "BMP" : "PNG";
    QSaveFile out(destinationPath);
    if (!out.open(QIODevice::WriteOnly) || !img.save(&out, format) || !out.commit()) {
        return fail(error, QStringLiteral("导出图片失败：%1").arg(out.errorString()));
    }
    return true;
}

QSet<QString> RecordImageStore::extractIds(const QString &markdown)
{
    QSet<QString> ids;
    static const QRegularExpression pattern(QStringLiteral("!\\[[^\\]\\r\\n]*\\]\\(record-image:([0-9a-f]{32}\\.(?:png|jpg|webp))\\)"));
    auto it = pattern.globalMatch(markdown);
    while (it.hasNext()) {
        const auto match = it.next();
        const QString id = match.captured(1);
        if (isValidId(id)) ids.insert(id);
    }
    return ids;
}

int RecordImageStore::pruneUnreferenced(const QString &directory, const QSet<QString> &referencedIds)
{
    if (directory.isEmpty()) return 0;
    const QFileInfo dirInfo(directory);
    if (!dirInfo.exists() || !dirInfo.isDir() || hasLink(dirInfo)) return 0;
    QDir dir(directory);
    int removed = 0;
    const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto &entry : entries) {
        if (hasLink(entry)) continue;
        const QString name = entry.fileName();
        if (!isValidId(name) || referencedIds.contains(name)) continue;
        if (QFile::remove(entry.absoluteFilePath())) ++removed;
    }
    return removed;
}
