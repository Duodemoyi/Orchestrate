#include "toolpackagearchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>
#include <zlib.h>
#include <algorithm>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr quint32 SigEocd = 0x06054b50U, SigCentral = 0x02014b50U, SigLocal = 0x04034b50U;

bool fail(QString *error, const QString &msg) { if (error) *error = msg; return false; }

template <typename T>
T readLe(const char *p, qsizetype off) { return qFromLittleEndian<T>(reinterpret_cast<const uchar *>(p + off)); }

bool validWinSegment(const QString &s)
{
    static const QRegularExpression reserved(
        QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9¹²³]) *(?:\.|$))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bad(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
    return !s.isEmpty() && s != QLatin1String(".") && s != QLatin1String("..") && s.size() <= 255
        && !s.endsWith(u'.') && !s.endsWith(u' ') && !bad.match(s).hasMatch() && !reserved.match(s).hasMatch();
}

bool isForbiddenEntry(const QStringList &parts)
{
    if (parts.isEmpty()) return true;
    for (const auto &p : parts) if (p.compare(QLatin1String("state"), Qt::CaseInsensitive) == 0) return true;
    const QString &leaf = parts.constLast();
    return leaf.endsWith(QLatin1String(".sqlite"), Qt::CaseInsensitive)
        || leaf.endsWith(QLatin1String(".sqlite3"), Qt::CaseInsensitive)
        || leaf.endsWith(QLatin1String(".log"), Qt::CaseInsensitive);
}

bool inflateBounded(const char *in, quint32 inSize, quint32 expectedSize, qint64 budget, QByteArray *out, QString *error)
{
    if (static_cast<qint64>(expectedSize) > budget) return fail(error, QStringLiteral("工具包解压后体积超出安全上限。"));
    z_stream strm{};
    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) return fail(error, QStringLiteral("无法初始化 ZIP 解压器。"));
    out->clear();
    out->reserve(static_cast<qsizetype>(qMin<quint32>(expectedSize, 4 * 1024 * 1024)));
    strm.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in));
    strm.avail_in = inSize;
    char chunk[32 * 1024];
    int rc = Z_OK;
    while (rc == Z_OK) {
        strm.next_out = reinterpret_cast<Bytef *>(chunk);
        strm.avail_out = sizeof(chunk);
        rc = inflate(&strm, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) { inflateEnd(&strm); return fail(error, QStringLiteral("工具包 ZIP 内容损坏，无法解压。")); }
        const qsizetype n = static_cast<qsizetype>(sizeof(chunk) - strm.avail_out);
        if (n > 0) {
            if (static_cast<qint64>(out->size()) + n > budget || static_cast<quint64>(out->size()) + static_cast<quint64>(n) > expectedSize) {
                inflateEnd(&strm);
                return fail(error, QStringLiteral("工具包解压体积异常或超过声明大小。"));
            }
            out->append(chunk, n);
        }
    }
    inflateEnd(&strm);
    return rc == Z_STREAM_END && static_cast<quint32>(out->size()) == expectedSize
        ? true : fail(error, QStringLiteral("工具包 ZIP 条目未完整解压。"));
}

bool ensureSafeDirs(const QString &base, const QString &relDir, QString *error)
{
    if (ToolPackageArchive::hasReparseOrLink(base)) return fail(error, QStringLiteral("目标暂存目录包含不安全链接。"));
    QString cur = base;
    for (const auto &part : relDir.split(u'/', Qt::SkipEmptyParts)) {
        cur = QDir(cur).filePath(part);
        const QFileInfo info(cur);
        if (ToolPackageArchive::hasReparseOrLink(cur)) return fail(error, QStringLiteral("暂存目录包含符号链接。"));
        if (info.exists()) { if (!info.isDir()) return fail(error, QStringLiteral("工具包路径与现有文件冲突。")); }
        else if (!QDir().mkdir(cur)) return fail(error, QStringLiteral("无法创建工具暂存子目录。"));
    }
    return true;
}

} // namespace

namespace ToolPackageArchive {

bool isValidToolId(const QString &id)
{
    static const QRegularExpression syntax(QStringLiteral("\\A[a-z0-9]+(?:-[a-z0-9]+)*\\z"));
    static const QRegularExpression reserved(QStringLiteral("\\A(?:con|prn|aux|nul|conin\\$|conout\\$|(?:com|lpt)[0-9])\\z"),
                                             QRegularExpression::CaseInsensitiveOption);
    return !id.isEmpty() && id.size() <= 40 && syntax.match(id).hasMatch() && !reserved.match(id).hasMatch();
}

bool isValidSemver(const QString &v)
{
    static const QRegularExpression re(QStringLiteral("\\A(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})\\z"));
    return re.match(v).hasMatch();
}

bool isValidDisplayText(const QString &text, int maxLen, bool allowEmpty)
{
    if (text.isEmpty()) return allowEmpty;
    if (text.size() > maxLen || text.trimmed() != text || text.contains(u'<') || text.contains(u'>')) return false;
    for (const auto cp : text.toUcs4()) {
        const auto cat = QChar::category(cp);
        if (cat == QChar::Other_Control || cat == QChar::Other_Format
            || cat == QChar::Separator_Line || cat == QChar::Separator_Paragraph) return false;
    }
    return true;
}

bool isSafeRelativePath(const QString &rel)
{
    if (rel.isEmpty() || rel.size() > 240 || rel.contains(u'\\') || rel.startsWith(u'/')
        || rel.endsWith(u'/') || rel.contains(u':')) return false;
    const auto parts = rel.split(u'/');
    return !parts.isEmpty() && parts.size() <= 20 && std::all_of(parts.cbegin(), parts.cend(), validWinSegment);
}

bool hasReparseOrLink(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink() || info.isJunction()) return true;
#ifdef Q_OS_WIN
    const DWORD a = GetFileAttributesW(QDir::toNativeSeparators(path).toStdWString().c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return false;
}

bool hasReparseAlongRelativePath(const QString &base, const QString &rel)
{
    if (hasReparseOrLink(base)) return true;
    QString cur = base;
    for (const auto &part : rel.split(u'/', Qt::SkipEmptyParts)) {
        cur = QDir(cur).filePath(part);
        if (hasReparseOrLink(cur)) return true;
    }
    return false;
}

bool readPackageMetadata(const QString &toolDir, const QString &expectedId, PackageMetadata *metadata, QString *error)
{
    if (error) error->clear();
    if (!isValidToolId(expectedId)) return fail(error, QStringLiteral("工具标识无效。"));
    const QFileInfo dirInfo(toolDir);
    if (!dirInfo.exists() || !dirInfo.isDir() || hasReparseOrLink(toolDir))
        return fail(error, QStringLiteral("工具目录无效或包含符号链接。"));

    const QDir dir(toolDir);
    const QString pkgPath = dir.filePath(QStringLiteral("package.json"));
    const QFileInfo pkgInfo(pkgPath);
    if (!pkgInfo.exists() || !pkgInfo.isFile() || hasReparseOrLink(pkgPath) || pkgInfo.size() <= 0 || pkgInfo.size() > MaxMetadataBytes)
        return fail(error, QStringLiteral("缺少有效的 package.json。"));

    QFile f(pkgPath);
    if (!f.open(QIODevice::ReadOnly)) return fail(error, f.errorString());
    const QByteArray bytes = f.read(MaxMetadataBytes + 1);
    if (bytes.size() > MaxMetadataBytes || f.error() != QFile::NoError)
        return fail(error, QStringLiteral("package.json 超出大小限制或无法读取。"));

    const auto doc = QJsonDocument::fromJson(bytes);
    const auto o = doc.object();
    if (!doc.isObject() || o.value("schemaVersion").toInt() != 1)
        return fail(error, QStringLiteral("package.json 格式无效或版本不受支持。"));

    PackageMetadata p{o.value("id").toString(), {}, o.value("version").toString(), o.value("summary").toString(),
                      o.value("author").toString(), o.value("requirements").toString(), o.value("manifest").toString()};
    if (const QString n = o.value("name").toString(); !n.isEmpty() && isValidDisplayText(n, 64)) p.name = n;
    if (p.id != expectedId || !isValidSemver(p.version) || !isValidDisplayText(p.summary, 200)
        || !isValidDisplayText(p.author, 64) || !isValidDisplayText(p.requirements, 200, true)
        || !isSafeRelativePath(p.manifestRelativePath))
        return fail(error, QStringLiteral("package.json 字段无效或与工具目录不匹配。"));
    if (isForbiddenEntry(p.manifestRelativePath.split(u'/')))
        return fail(error, QStringLiteral("package.json 指向了不安全的声明路径。"));
    if (hasReparseAlongRelativePath(toolDir, p.manifestRelativePath))
        return fail(error, QStringLiteral("工具声明路径包含符号链接。"));

    const QString mPath = dir.filePath(p.manifestRelativePath);
    const QFileInfo mInfo(mPath);
    if (!mInfo.exists() || !mInfo.isFile() || hasReparseOrLink(mPath) || mInfo.size() <= 0 || mInfo.size() > MaxManifestBytes)
        return fail(error, QStringLiteral("工具包缺少声明文件：%1").arg(p.manifestRelativePath));
    if (metadata) *metadata = std::move(p);
    return true;
}

bool extractVerifiedZip(const QByteArray &zipBytes, const QString &expectedId, const QString &expectedVersion,
                        const QString &expectedManifest, const QString &destDir, PackageMetadata *metadata, QString *error)
{
    if (error) error->clear();
    if (!isValidToolId(expectedId) || !isValidSemver(expectedVersion) || !isSafeRelativePath(expectedManifest))
        return fail(error, QStringLiteral("工具包校验参数无效。"));
    if (zipBytes.size() < 22 || zipBytes.size() > MaxPackageBytes)
        return fail(error, QStringLiteral("工具包 ZIP 大小无效或超过 64 MiB 上限。"));
    if (hasReparseOrLink(destDir) || !QDir().mkpath(destDir) || hasReparseOrLink(destDir))
        return fail(error, QStringLiteral("无法准备工具解压暂存目录。"));

    const char *raw = zipBytes.constData();
    const qsizetype len = zipBytes.size();
    qsizetype eocd = -1;
    for (qsizetype pos = len - 22, minPos = qMax<qsizetype>(0, len - 22 - 65535); pos >= minPos; --pos) {
        if (readLe<quint32>(raw, pos) == SigEocd && pos + 22 + readLe<quint16>(raw, pos + 20) == len) { eocd = pos; break; }
    }
    if (eocd < 0) return fail(error, QStringLiteral("工具包不是有效的 ZIP 文件。"));

    const quint16 entries = readLe<quint16>(raw, eocd + 10);
    const quint32 cdSize = readLe<quint32>(raw, eocd + 12), cdOff = readLe<quint32>(raw, eocd + 16);
    if (readLe<quint16>(raw, eocd + 4) != 0 || readLe<quint16>(raw, eocd + 6) != 0
        || readLe<quint16>(raw, eocd + 8) != entries || entries == 0 || entries == 0xFFFFU
        || entries > MaxPackageFiles + 64 || cdSize == 0xFFFFFFFFU || cdOff == 0xFFFFFFFFU
        || static_cast<qint64>(cdOff) + static_cast<qint64>(cdSize) > eocd)
        return fail(error, QStringLiteral("工具包 ZIP 目录结构不受支持或条目数量超限。"));

    const QString prefix = expectedId + u'/';
    QSet<QString> seen;
    int fileCount = 0;
    qint64 totalUncomp = 0;
    qsizetype cur = cdOff;
    const qsizetype cdEnd = cdOff + cdSize;

    for (int i = 0; i < entries; ++i) {
        if (cur + 46 > cdEnd || readLe<quint32>(raw, cur) != SigCentral) return fail(error, QStringLiteral("工具包 ZIP 中央目录损坏。"));
        const quint16 flags = readLe<quint16>(raw, cur + 8), method = readLe<quint16>(raw, cur + 10);
        const quint32 crc = readLe<quint32>(raw, cur + 16), comp = readLe<quint32>(raw, cur + 20), uncomp = readLe<quint32>(raw, cur + 24);
        const quint16 nLen = readLe<quint16>(raw, cur + 28), eLen = readLe<quint16>(raw, cur + 30), cLen = readLe<quint16>(raw, cur + 32);
        const quint32 extAttr = readLe<quint32>(raw, cur + 38), locOff = readLe<quint32>(raw, cur + 42);
        if (cur + 46 + nLen + eLen + cLen > cdEnd) return fail(error, QStringLiteral("工具包 ZIP 条目元数据越界。"));
        if ((flags & 0x0001U) != 0) return fail(error, QStringLiteral("工具包 ZIP 不支持加密条目。"));
        if (method != 0 && method != 8) return fail(error, QStringLiteral("工具包 ZIP 包含不支持的压缩方式。"));
        if (comp == 0xFFFFFFFFU || uncomp == 0xFFFFFFFFU || locOff == 0xFFFFFFFFU) return fail(error, QStringLiteral("工具包 ZIP 不支持 ZIP64 扩展。"));
        if ((((extAttr >> 16) & 0xF000U) == 0xA000U) || (extAttr & 0x00000400U) != 0) return fail(error, QStringLiteral("工具包 ZIP 禁止包含符号链接。"));

        const QByteArray nameBytes(raw + cur + 46, nLen);
        const QString name = QString::fromUtf8(nameBytes);
        cur += 46 + nLen + eLen + cLen;
        if (name.isEmpty() || name.toUtf8() != nameBytes || name.contains(u'\\') || name.contains(QChar::Null))
            return fail(error, QStringLiteral("工具包 ZIP 包含非法的 UTF-8 路径。"));

        const bool isDir = name.endsWith(u'/');
        if (name == prefix) { if (!isDir) return fail(error, QStringLiteral("工具包根目录条目格式无效。")); continue; }
        if (!name.startsWith(prefix, Qt::CaseSensitive)) return fail(error, QStringLiteral("工具包 ZIP 必须仅包含 %1/ 下的文件。").arg(expectedId));

        QString rel = name.mid(prefix.size());
        if (isDir) rel.chop(1);
        if (!isSafeRelativePath(rel)) return fail(error, QStringLiteral("工具包 ZIP 包含不安全路径：%1").arg(name));
        const QStringList parts = rel.split(u'/');
        if (isForbiddenEntry(parts)) return fail(error, QStringLiteral("工具包 ZIP 包含禁止分发的路径：%1").arg(rel));
        if (seen.contains(rel.toCaseFolded())) return fail(error, QStringLiteral("工具包 ZIP 包含重复或仅大小写不同的路径：%1").arg(rel));
        seen.insert(rel.toCaseFolded());

        if (isDir) { if (!ensureSafeDirs(destDir, rel, error)) return false; continue; }
        if (++fileCount > MaxPackageFiles) return fail(error, QStringLiteral("工具包文件数量超过 %1 上限。").arg(MaxPackageFiles));
        if (static_cast<qint64>(locOff) + 30 > len || readLe<quint32>(raw, locOff) != SigLocal) return fail(error, QStringLiteral("工具包 ZIP 本地文件头损坏。"));

        const quint16 lNLen = readLe<quint16>(raw, locOff + 26);
        const qint64 dataOff = static_cast<qint64>(locOff) + 30 + lNLen + readLe<quint16>(raw, locOff + 28);
        if ((readLe<quint16>(raw, locOff + 6) & 0x0041U) != 0 || readLe<quint16>(raw, locOff + 8) != method
            || lNLen != nLen || dataOff + static_cast<qint64>(comp) > len || std::memcmp(raw + locOff + 30, nameBytes.constData(), nLen) != 0)
            return fail(error, QStringLiteral("工具包 ZIP 本地头与目录项不一致。"));

        const qint64 budget = MaxPackageBytes - totalUncomp;
        QByteArray content;
        if (method == 0) {
            if (comp != uncomp || static_cast<qint64>(uncomp) > budget) return fail(error, QStringLiteral("工具包 ZIP 大小校验失败或超出上限。"));
            content = QByteArray(raw + dataOff, static_cast<qsizetype>(uncomp));
        } else if (!inflateBounded(raw + dataOff, comp, uncomp, budget, &content, error)) return false;
        totalUncomp += content.size();

        const uLong computed = content.isEmpty() ? crc32(0L, Z_NULL, 0)
            : crc32(crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(content.constData()), static_cast<uInt>(content.size()));
        if (static_cast<quint32>(computed) != crc) return fail(error, QStringLiteral("工具包文件 CRC 校验失败：%1").arg(rel));

        const QString parentRel = parts.size() > 1 ? parts.mid(0, parts.size() - 1).join(u'/') : QString();
        if (!ensureSafeDirs(destDir, parentRel, error)) return false;
        const QString dstPath = QDir(destDir).filePath(rel);
        if (hasReparseOrLink(dstPath) || QFileInfo::exists(dstPath)) return fail(error, QStringLiteral("工具包解压目标冲突：%1").arg(rel));
        QSaveFile out(dstPath);
        if (!out.open(QIODevice::WriteOnly) || out.write(content) != content.size() || !out.commit())
            return fail(error, QStringLiteral("无法写入工具文件：%1").arg(rel));
    }
    if (cur != cdEnd) return fail(error, QStringLiteral("工具包 ZIP 目录长度不一致。"));

    PackageMetadata meta;
    if (!readPackageMetadata(destDir, expectedId, &meta, error)) return false;
    if (meta.version != expectedVersion || meta.manifestRelativePath != expectedManifest)
        return fail(error, QStringLiteral("工具包内 package.json 的版本或声明路径与目录不符。"));
    if (metadata) *metadata = std::move(meta);
    return true;
}

} // namespace ToolPackageArchive
