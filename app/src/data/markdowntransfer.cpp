#include "markdowntransfer.h"
#include "widgets/markdowntext.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QUrl>

namespace {
constexpr qint64 MaxPage = 8 * 1024 * 1024;
constexpr qint64 MaxOutput = 512 * 1024 * 1024;
constexpr int MaxPages = 2000;
constexpr int TimeoutMs = 120000;
const auto limit = QStringLiteral("超过 Markdown 导入或导出的大小、页数或图片数量上限。请拆分后重试。");

QString freshName(const QDir &dir, const QString &base, int *next = nullptr)
{
    for (int n = next ? qMax(1, *next) : 1; n <= MaxPages + 1; ++n) {
        const auto name = n == 1 ? base : base + QStringLiteral("-%1").arg(n);
        const QFileInfo info(dir.filePath(name));
        if (!info.exists() && !info.isSymbolicLink() && !info.isJunction()) {
            if (next) *next = n + 1;
            return name;
        }
    }
    return {};
}

// Reject absolute paths, alternate streams and links before probing a referenced file.
QString relativeImage(const QDir &root, const QString &target)
{
    const auto name = QDir::fromNativeSeparators(QUrl::fromPercentEncoding(target.toUtf8()));
    if (name.contains(':') || name.contains(QChar::Null) || name.startsWith('/') || name.size() > 1024) return {};
    QString path = root.absolutePath();
    for (const auto &part : name.split('/', Qt::SkipEmptyParts)) {
        if (part == ".") continue;
        if (part == ".." || part.endsWith('.') || part.endsWith(' ') || part.contains('\\')) return {};
        path += '/' + part;
        const QFileInfo info(path);
        if (info.isSymLink() || info.isJunction() || !info.exists()) return {};
    }
    const QFileInfo info(path);
    auto prefix = root.canonicalPath();
    if (prefix.isEmpty() || !info.isFile()) return {};
    if (!prefix.endsWith('/')) prefix += '/';
    return info.canonicalFilePath().startsWith(prefix) ? path : QString();
}

QString attribute(const QString &tag, const QString &name)
{
    const QRegularExpression re(QStringLiteral(R"(\s%1\s*=\s*(["'])(.*?)\1)").arg(name),
                                QRegularExpression::CaseInsensitiveOption);
    auto value = re.match(tag).captured(2);
    return value.replace("&quot;", "\"").replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&");
}

// Preserve code samples verbatim, including examples of image links or private color syntax.
template<class Transform>
QString transform(const QString &text, QString *result, Transform convert)
{
    static const QRegularExpression fence(QStringLiteral(R"(^ {0,3}(\x60{3,}|~{3,}))"));
    static const QRegularExpression code(QStringLiteral(R"((\x60+)[^\x60]*?\1)"));
    QString marker;
    bool displayMath = false;
    result->clear();
    result->reserve(text.size());
    for (qsizetype at = 0; at < text.size();) {
        auto end = text.indexOf('\n', at);
        if (end < 0) end = text.size();
        const auto line = text.mid(at, end - at);
        const auto match = fence.match(line);
        if (!marker.isEmpty()) {
            const auto closing = match.captured(1);
            if (closing.startsWith(marker) && line.mid(match.capturedEnd()).trimmed().isEmpty()) marker.clear();
            *result += line;
        } else if (line.trimmed() == "$$" || displayMath) {
            if (line.trimmed() == "$$") displayMath = !displayMath;
            *result += line;
        } else if (match.hasMatch()) {
            marker = match.captured(1);
            *result += line;
        } else {
            qsizetype last = 0;
            auto parts = code.globalMatch(line);
            while (parts.hasNext()) {
                const auto span = parts.next();
                if (auto error = convert(line.mid(last, span.capturedStart() - last)); !error.isEmpty()) return error;
                *result += span.captured();
                last = span.capturedEnd();
            }
            if (auto error = convert(line.mid(last)); !error.isEmpty()) return error;
        }
        if (end < text.size()) *result += '\n';
        at = end + 1;
    }
    return {};
}

QString coloredText(const QString &text, bool style)
{
    if (!text.contains("{color:")) return text;
    if (!style) return MarkdownText::stripColorMarkup(text);
    QString result;
    for (const auto &run : MarkdownText::parseColorRuns(text)) {
        if (run.color == MarkdownText::TextColor::Default) result += run.text;
        else {
            const auto ink = run.color == MarkdownText::TextColor::Red ? "#C62828"
                           : run.color == MarkdownText::TextColor::Yellow ? "#B26A00" : "#6A1B9A";
            result += QStringLiteral("<span style=\"color:%1\">%2</span>").arg(ink, run.text);
        }
    }
    return result;
}
} // namespace

namespace MarkdownTransfer {
QString filename(QString name)
{
    static const QRegularExpression invalid(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
    static const QRegularExpression device(QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:LPT|COM)[0-9¹²³])(?:\.|$))"),
                                            QRegularExpression::CaseInsensitiveOption);
    name = MarkdownText::stripColorMarkup(name).trimmed().left(80);
    name.replace(invalid, "_");
    while (!name.isEmpty() && (name.back() == '.' || name.back() == ' ' || name.back().isHighSurrogate())) name.chop(1);
    if (device.match(name).hasMatch()) name.prepend('_');
    return name.isEmpty() ? QStringLiteral("未命名") : name;
}

QString Job::check() const
{
    if (cancelled_) return QStringLiteral("操作已取消。");
    if (deadline_.hasExpired()) return QStringLiteral("操作超时，请选择本地目录或减少文件数量。");
    return {};
}

QString Job::importPage(const QString &source)
{
    deadline_.setRemainingTime(TimeoutMs);
    if (auto error = check(); !error.isEmpty()) return error;
    const QFileInfo info(source);
    if (!info.isFile() || info.isSymLink() || !QStringList{"md", "markdown"}.contains(info.suffix().toLower()))
        return QStringLiteral("请选择本地 Markdown 文件。");
    QFile file(source);
    if (!file.open(QIODevice::ReadOnly)) return file.errorString();
    const auto bytes = file.read(MaxPage + 1);
    if (file.error() != QFile::NoError) return file.errorString();
    if (bytes.size() > MaxPage) return QStringLiteral("单页导入最多支持 8 MiB。");
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString text = decode(bytes);
    if (decode.hasError() || text.contains(QChar::Null)) return QStringLiteral("请选择 UTF-8 编码的 Markdown 文本。");
    text.replace("\r\n", "\n").replace('\r', '\n');
    if (text.trimmed().isEmpty()) return QStringLiteral("所选文件没有正文。");
    if (text.count('\n') > 100000) return limit;
    RecordImageStore staged;
    QHash<QString, QString> ids;
    qint64 pixels = 0;
    static const QRegularExpression links(QStringLiteral(
        R"((?<!\\)!\[([^\]]*)\]\((<[^>]+>|[^)\r\n]+)\)|<img\s+[^>]*>)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression title(QStringLiteral(R"(\s+["'][^"']*["']\s*$)"));
    const auto error = transform(text, &markdown, [&](const QString &part) -> QString {
        if (auto stop = check(); !stop.isEmpty()) return stop;
        if (part.count("{color:") > 128) return limit;
        qsizetype last = 0;
        auto matches = links.globalMatch(part);
        while (matches.hasNext()) {
            if (++links_ > 1024) return limit;
            if (auto stop = check(); !stop.isEmpty()) return stop;
            const auto m = matches.next();
            const bool html = m.capturedStart(2) < 0;
            auto link = html ? attribute(m.captured(), "src") : m.captured(2).trimmed().remove(title);
            if (link.startsWith('<') && link.endsWith('>')) link = link.mid(1, link.size() - 2);
            if (link.isEmpty() || link.startsWith("//") || !QUrl(link).scheme().isEmpty()) continue;
            const auto path = relativeImage(info.dir(), link);
            if (path.isEmpty()) { ++missing; continue; }
            if (!ids.contains(path)) {
                if (ids.size() >= 128 || (total_ += QFileInfo(path).size()) > 64 * 1024 * 1024) return limit;
                const auto id = staged.stageFile(path);
                if (!id.isEmpty()) {
                    const auto size = staged.imageSize(id);
                    pixels += qint64(size.width()) * size.height();
                    if (pixels > RecordImageStore::MaximumPixels) return limit;
                }
                ids.insert(path, id);
            }
            const auto id = ids.value(path);
            if (id.isEmpty()) { ++missing; continue; }
            markdown += part.mid(last, m.capturedStart() - last);
            const auto alt = html ? attribute(m.captured(), "alt") : m.captured(1);
            const auto width = html ? attribute(m.captured(), "width").toInt() : 0;
            const auto align = html ? MarkdownText::parseAlignName(attribute(m.captured(), "align"))
                                    : MarkdownText::ImageAlign::Center;
            markdown += MarkdownText::formatImageMarkdown(id, alt, width, align);
            last = m.capturedEnd();
        }
        markdown += part.mid(last);
        return {};
    });
    if (!error.isEmpty()) return error;
    images = staged.snapshot();
    return check();
}

QString Job::preparePage(const QString &text, const QString &directory, const QString &assets,
                         const RecordImageStore &store, bool preserveStyle, QByteArray *result)
{
    if (auto error = check(); !error.isEmpty()) return error;
    if (++pages > MaxPages || text.size() > MaxPage || text.toUtf8().size() > MaxPage) return limit;
    const QDir dir(directory);
    QString converted;
    const auto error = transform(text, &converted, [&](const QString &part) -> QString {
        if (auto stop = check(); !stop.isEmpty()) return stop;
        if (part.count("{color:") > 128) return limit;
        const auto body = coloredText(part, preserveStyle);
        qsizetype last = 0;
        for (const auto &image : MarkdownText::imageTokens(body)) {
            if (++links_ > 5000) return limit;
            if (auto stop = check(); !stop.isEmpty()) return stop;
            const auto relative = assets + '/' + image.id;
            const auto path = dir.filePath(relative);
            if (!QFileInfo::exists(path)) {
                if (!store.hasImage(image.id)) { ++missing; continue; }
                if (!dir.mkpath(assets)) return QStringLiteral("无法创建插图目录。");
                QString message;
                if (!store.exportImage(image.id, path, &message)) return message;
                if ((total_ += QFileInfo(path).size()) > MaxOutput) return limit;
            }
            converted += body.mid(last, image.start - last);
            if (preserveStyle && (image.width || image.align != MarkdownText::ImageAlign::Center)) {
                converted += QStringLiteral("<img src=\"./%1\" alt=\"%2\"").arg(relative, image.alt.toHtmlEscaped());
                if (image.width) converted += QStringLiteral(" width=\"%1\"").arg(image.width);
                converted += QStringLiteral(" align=\"%1\" />").arg(MarkdownText::alignName(image.align));
            } else converted += QStringLiteral("![%1](./%2)").arg(image.alt, relative);
            last = image.start + image.length;
        }
        converted += body.mid(last);
        return {};
    });
    if (!error.isEmpty()) return error;
    *result = converted.toUtf8();
    if ((total_ += result->size()) > MaxOutput) return limit;
    return check();
}

QString Job::exportPage(const QString &destination, const QString &text, const QString &imageDirectory,
                        const RecordImageStore::Snapshot &pending, bool preserveStyle)
{
    deadline_.setRemainingTime(TimeoutMs);
    if (auto stop = check(); !stop.isEmpty()) return stop;
    const QFileInfo info(destination);
    if (info.isSymLink() || !QStringList{"md", "markdown"}.contains(info.suffix().toLower()))
        return QStringLiteral("请选择以 .md 或 .markdown 结尾的文件名。");
    const auto dir = info.dir();
    const auto assets = freshName(dir, "assets");
    if (assets.isEmpty()) return QStringLiteral("请另选导出目录。");
    QTemporaryDir stage(dir.filePath(".orchestrate-export-XXXXXX"));
    if (!stage.isValid()) return stage.errorString();
    RecordImageStore store(imageDirectory);
    store.include(pending);
    QByteArray bytes;
    const auto error = preparePage(text, stage.path(), assets, store, preserveStyle, &bytes);
    if (!error.isEmpty()) return error;
    QSaveFile file(destination);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return file.errorString();
    if (auto stop = check(); !stop.isEmpty()) return stop;
    // Only install new resources. Never follow or replace an existing assets directory.
    const auto staged = stage.filePath(assets);
    const auto installed = dir.filePath(assets);
    const bool hasImages = QFileInfo::exists(staged);
    if (hasImages && !QDir().rename(staged, installed)) return QStringLiteral("无法保存插图目录。");
    if (!file.commit()) {
        if (hasImages) QDir().rename(installed, staged);
        return file.errorString();
    }
    output = destination;
    return {};
}

QString Job::exportFolder(const QString &parent, const QString &name,
                          const QString &databasePath, int projectId, int folderId)
{
    deadline_.setRemainingTime(TimeoutMs);
    if (auto stop = check(); !stop.isEmpty()) return stop;
    if (folderId <= 0 || projectId <= 0 || databasePath.isEmpty()) return QStringLiteral("请选择项目中的文件夹。");

    // Keep one read-only snapshot for the entire export, never a second copy of every page in the project.
    const auto connection = QUuid::createUuid().toString();
    const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(connection); });
    auto db = QSqlDatabase::addDatabase("QSQLITE", connection);
    db.setConnectOptions("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=3000");
    db.setDatabaseName(databasePath);
    if (!db.open()) return db.lastError().text();
    QSqlQuery query(db);
    query.setForwardOnly(true);
    query.prepare("SELECT r.id,r.title,p.name,p.content,"
                  "(SELECT MAX(position) FROM project_record_pages WHERE record_id=r.id) "
                  "FROM project_work_records r LEFT JOIN project_record_pages p ON p.record_id=r.id "
                  "WHERE r.project_id=? AND r.folder_id=? ORDER BY r.id,p.position");
    query.addBindValue(projectId);
    query.addBindValue(folderId);
    if (!query.exec()) return query.lastError().text();

    const QDir dir(parent);
    QTemporaryDir stage(dir.filePath(".orchestrate-export-XXXXXX"));
    if (!stage.isValid()) return stage.errorString();
    RecordImageStore store(QFileInfo(databasePath).dir().filePath("record-images"));
    const QDir root(stage.path());
    QHash<QString, int> suffixes;
    int record = -1, digits = 2, index = 0;
    QDir folder;
    while (query.next()) {
        if (auto stop = check(); !stop.isEmpty()) return stop;
        const int id = query.value(0).toInt();
        if (record != id) {
            if (++files > MaxPages) return limit;
            record = id;
            const auto base = filename(query.value(1).toString());
            const auto title = freshName(root, base, &suffixes[base.toCaseFolded()]);
            if (title.isEmpty() || !root.mkdir(title)) return QStringLiteral("无法创建文件目录，请选择较短的导出路径。");
            folder.setPath(root.filePath(title));
            const auto last = query.isNull(4) ? -1LL : query.value(4).toLongLong();
            if (last >= MaxPages - pages) return limit;
            digits = qMax(2, int(QString::number(last + 1).size()));
            index = 0;
        }
        if (query.isNull(2)) continue; // A file with no pages still has a directory.
        QByteArray bytes;
        const auto error = preparePage(query.value(3).toString(), folder.path(), "assets", store, false, &bytes);
        if (!error.isEmpty()) return error;
        const auto prefix = QString::number(++index).rightJustified(digits, '0') + '-';
        QFile out(folder.filePath(prefix + filename(query.value(2).toString()) + ".md"));
        if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)
            || out.write(bytes) != bytes.size() || !out.flush()) return out.errorString();
    }
    if (query.lastError().isValid()) return query.lastError().text();
    if (!files) return QStringLiteral("所选文件夹中没有可导出的文件。");
    if (auto stop = check(); !stop.isEmpty()) return stop;
    const auto finalName = freshName(dir, filename(name));
    if (finalName.isEmpty() || !QDir().rename(stage.path(), dir.filePath(finalName)))
        return QStringLiteral("无法保存导出目录，请另选位置。");
    stage.setAutoRemove(false);
    output = dir.filePath(finalName);
    return {};
}
} // namespace MarkdownTransfer
