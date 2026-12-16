#include "skinlibrary.h"
#include "gifframes.h"
#include "splashmedia.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPromise>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QVersionNumber>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <utility>

namespace {
constexpr qint64 CatalogLimit = 256 * 1024;
constexpr qint64 ManifestLimit = 32 * 1024;
constexpr qint64 ImageLimit = SplashMedia::GifLimit;
constexpr quint32 ImageAxisLimit = 4096;
constexpr quint64 ImagePixelLimit = 4 * 1024 * 1024;
constexpr int CatalogEntryLimit = 128;
constexpr int RequestTimeoutMs = 15000;
constexpr int MaxRequestDurationMs = 180000;
const auto ManifestFile = QStringLiteral("theme.json");
const auto SidebarFile = QStringLiteral("sidebar.png");
const auto PosterFile = QStringLiteral("background.png");
const auto AnimationFile = QStringLiteral("background.gif");
const auto AppIconFile = QStringLiteral("app-icon.png");
const auto SplashFile = QStringLiteral("splash.png");
const auto SplashAnimation = QStringLiteral("splash.gif");
const auto SplashVideo = QStringLiteral("splash.mp4");

qint64 assetLimit(const QString &name)
{
    return name == SplashVideo ? SplashMedia::VideoLimit : ImageLimit;
}

bool validId(const QString &id)
{
    static const QRegularExpression syntax(QStringLiteral("\\A[a-z0-9]+(?:-[a-z0-9]+)*\\z"));
    static const QRegularExpression reserved(QStringLiteral("\\A(?:mist|paper|precision|con|prn|aux|nul|com[0-9]|lpt[0-9])\\z"));
    return id.size() <= 40 && syntax.match(id).hasMatch() && !reserved.match(id).hasMatch();
}

bool validName(const QString &name)
{
    if (name.isEmpty() || name.size() > 64 || name.trimmed() != name
        || name.contains(u'<') || name.contains(u'>')) return false;
    for (const auto codePoint : name.toUcs4()) {
        const auto category = QChar::category(codePoint);
        if (category == QChar::Other_Control || category == QChar::Other_Format
            || category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
            return false;
    }
    return true;
}

QJsonObject versionedObject(const QByteArray &bytes)
{
    const auto object = QJsonDocument::fromJson(bytes).object();
    return object.value(QStringLiteral("schemaVersion")).toInt() == 1 ? object : QJsonObject{};
}

bool validVersion(const QJsonValue &version)
{
    static const QRegularExpression format(R"(\A(0|[1-9][0-9]{0,5})(\.(0|[1-9][0-9]{0,5})){2}\z)");
    return version.isUndefined() || format.match(version.toString()).hasMatch();
}

std::optional<QList<SkinCatalogEntry>> parseCatalog(const QByteArray &bytes)
{
    const auto themes = versionedObject(bytes).value(QStringLiteral("themes"));
    if (!themes.isArray()) return std::nullopt;
    const auto entries = themes.toArray();
    if (entries.size() > CatalogEntryLimit) return std::nullopt;

    QSet<QString> ids;
    QList<SkinCatalogEntry> catalog;
    for (const auto &entry : entries) {
        const auto object = entry.toObject();
        const auto id = object.value(QStringLiteral("id")).toString();
        const auto name = object.value(QStringLiteral("name")).toString();
        if (!validId(id) || !validName(name) || ids.contains(id)) return std::nullopt;
        ids.insert(id);
        if (!validVersion(object.value("version"))) return std::nullopt;
        SkinCatalogEntry item{id, name, object.value("version").toString()};
        if (object.contains("palette")) {
            static const QRegularExpression color(R"(\A#[a-fA-F0-9]{6}\z)");
            const auto values = object.value("palette").toArray();
            if (values.size() < 2 || values.size() > 3) return std::nullopt;
            for (const auto &value : values) {
                if (!color.match(value.toString()).hasMatch()) return std::nullopt;
                item.palette.append(value.toString());
            }
        }
        catalog.append(item);
    }
    return catalog;
}

std::optional<SkinTheme> parseManifest(const QByteArray &bytes, const QString &expectedId)
{
    const auto object = versionedObject(bytes);
    SkinTheme theme{
        object.value(QStringLiteral("id")).toString(),
        object.value(QStringLiteral("name")).toString(),
        object.value(QStringLiteral("base")).toString(),
        {},
        {}
    };
    if (!validVersion(object.value("version"))) return std::nullopt;
    theme.version = object.value("version").toString();
    if (theme.id != expectedId || !validName(theme.name)
        || (theme.base != QStringLiteral("light") && theme.base != QStringLiteral("dark")))
        return std::nullopt;

    static const QRegularExpression colorKey(QStringLiteral("\\A[a-z][A-Za-z0-9]{0,39}\\z"));
    static const QRegularExpression colorValue(QStringLiteral("\\A#[0-9A-Fa-f]{6}\\z"));
    const auto colors = object.value(QStringLiteral("colors"));
    if (!colors.isUndefined() && !colors.isObject()) return std::nullopt;
    const auto palette = colors.toObject();
    for (auto it = palette.begin(); it != palette.end(); ++it) {
        const auto value = it.value().toString();
        if (!colorKey.match(it.key()).hasMatch() || !colorValue.match(value).hasMatch()) return std::nullopt;
        theme.colors.insert(it.key(), value);
    }

    const auto image = object.value(QStringLiteral("sidebarImage"));
    if (!image.isUndefined()) {
        if (image.toString() != SidebarFile) return std::nullopt;
        theme.sidebarImagePath = SidebarFile;
    }
    if (object.contains("appIcon")) {
        if (object.value("appIcon").toString() != AppIconFile) return std::nullopt;
        theme.appIconPath = AppIconFile;
    }
    if (object.contains("startupSplash")) {
        if (!object.value("startupSplash").isObject()) return std::nullopt;
        const auto splash = object.value("startupSplash").toObject();
        if (splash.contains("image")) {
            if (splash.value("image").toString() != SplashFile) return std::nullopt;
            theme.splashImagePath = SplashFile;
        }
        if (splash.contains("animation")) {
            if (splash.value("animation").toString() != SplashAnimation) return std::nullopt;
            theme.splashAnimationPath = SplashAnimation;
        }
        if (splash.contains("video")) {
            if (splash.value("video").toString() != SplashVideo) return std::nullopt;
            theme.splashVideoPath = SplashVideo;
        }
        if (splash.contains("effect")) {
            const auto effect = splash.value("effect").toString();
            if (effect != "rise" && effect != "fade") return std::nullopt;
            theme.splashFade = effect == "fade";
        }
    }
    const auto background = object.value(QStringLiteral("workspaceBackground"));
    if (!background.isUndefined()) {
        const auto spec = background.toObject();
        auto &bg = theme.background;
        if (spec.value("poster").toString() != PosterFile) return std::nullopt;
        bg.poster = PosterFile;
        if (spec.contains("animation")) {
            if (spec.value("animation").toString() != AnimationFile) return std::nullopt;
            bg.animation = AnimationFile;
        }
        const auto fraction = [&spec](const QString &key, double &target) {
            if (spec.contains(key)) target = spec.value(key).toDouble(-1);
            return target >= 0 && target <= 1;
        };
        if (!fraction("anchorX", bg.anchorX) || !fraction("tintLeft", bg.tintLeft)
            || !fraction("tintRight", bg.tintRight)) return std::nullopt;
    }
    theme.background.revision = theme.version;
    return theme;
}

bool hasLink(const QFileInfo &info)
{
    return info.isSymLink() || info.isJunction();
}

bool localDirectory(const QFileInfo &info)
{
    return info.isDir() && !hasLink(info);
}

QFileInfo themeDirectory(const QDir &root, const QString &id)
{
    const auto entries = root.entryInfoList({id}, QDir::Dirs | QDir::NoSymLinks | QDir::CaseSensitive);
    if (entries.size() == 1 && entries.first().fileName() == id && localDirectory(entries.first()))
        return entries.first();
    return {};
}

bool openPackageFile(QFile &file, qint64 limit)
{
    const QFileInfo info(file);
    return info.isFile() && !hasLink(info) && file.open(QIODevice::ReadOnly)
        && file.size() > 0 && file.size() <= limit;
}

bool validPng(QIODevice &file, bool decode, bool appIcon)
{
    static const auto pngHeader = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452");
    static const auto pngEnd = QByteArray::fromHex("0000000049454e44ae426082");
    const auto header = file.peek(33);
    if (file.size() < 57 || header.size() != 33 || !header.startsWith(pngHeader)) return false;
    const quint32 width = qFromBigEndian<quint32>(header.constData() + 16);
    const quint32 height = qFromBigEndian<quint32>(header.constData() + 20);
    if (appIcon && (width != height || width < 32 || width > 1024)) return false;
    if (!width || !height || width > ImageAxisLimit || height > ImageAxisLimit
        || quint64(width) * height > ImagePixelLimit) return false;
    if (!file.seek(file.size() - pngEnd.size()) || file.read(pngEnd.size()) != pngEnd) return false;
    // Startup checks the local file envelope. Downloads also validate the complete decode.
    if (!decode) return true;
    if (!file.seek(0)) return false;
    QImageReader reader(&file, "png");
    reader.setAutoDetectImageFormat(false);
    return !reader.read().isNull();
}

bool validAsset(const QString &name, QIODevice &file, bool decode, const SplashMedia::FrameSink &sink = {})
{
    if (name == AnimationFile) return GifFrames::read(file, decode, 0, sink);
    if (name == SplashAnimation) return GifFrames::read(file, decode, SplashMedia::DurationLimitMs, sink);
    if (name == SplashVideo) {
        if (file.size() < 16 || file.peek(8).mid(4) != "ftyp") return false;
        return !decode || SplashMedia::decodeVideo(file.readAll(), sink);
    }
    return validPng(file, decode, name == AppIconFile);
}

std::optional<SkinTheme> localManifest(const QFileInfo &directory)
{
    if (!validId(directory.fileName()) || !localDirectory(directory)) return std::nullopt;
    const QDir path(directory.absoluteFilePath());
    QFile manifest(path.filePath(ManifestFile));
    if (!openPackageFile(manifest, ManifestLimit)) return std::nullopt;
    const auto bytes = manifest.read(ManifestLimit + 1);
    if (bytes.size() > ManifestLimit || manifest.error() != QFile::NoError) return std::nullopt;
    return parseManifest(bytes, directory.fileName());
}

std::optional<SkinTheme> readInstalled(const QFileInfo &directory)
{
    auto theme = localManifest(directory);
    if (!theme) return std::nullopt;
    const QDir path(directory.absoluteFilePath());
    for (auto *asset : {&theme->sidebarImagePath, &theme->background.poster, &theme->background.animation,
                        &theme->appIconPath, &theme->splashImagePath}) {
        if (asset->isEmpty()) continue;
        QFile file(path.filePath(*asset));
        if (!openPackageFile(file, ImageLimit) || !validAsset(*asset, file, false)) return std::nullopt;
        *asset = file.fileName();
    }
    // Unlike required artwork, a lost optional clip must not invalidate the theme.
    // The player rechecks and decodes local bytes off the GUI thread on demand.
    for (auto *asset : {&theme->splashAnimationPath, &theme->splashVideoPath}) {
        if (asset->isEmpty()) continue;
        QFile file(path.filePath(*asset));
        if (openPackageFile(file, assetLimit(*asset)) && validAsset(*asset, file, false))
            *asset = file.fileName();
        else
            asset->clear();
    }
    return theme;
}

bool hasOnlyPackageFiles(const QFileInfo &directory)
{
    if (!localDirectory(directory)) return false;
    // Only claim these new filenames when the existing manifest owns them.
    // Users may have saved a private clip next to a pre-media theme.
    const auto manifest = localManifest(directory);
    const auto entries = QDir(directory.absoluteFilePath()).entryInfoList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto &entry : entries) {
        if (!entry.isFile() || hasLink(entry)) return false;
        const auto name = entry.fileName();
        if (name == ManifestFile || name == SidebarFile || name == PosterFile || name == AnimationFile
            || name == AppIconFile || name == SplashFile) continue;
        if (!manifest || (name != manifest->splashAnimationPath && name != manifest->splashVideoPath)) return false;
    }
    return true;
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QUrl assetUrl(const QUrl &catalogUrl, const QString &id, const QString &filename)
{
    return catalogUrl.resolved(QUrl(QStringLiteral("themes/%1/%2").arg(id, filename)));
}

bool allowedSource(const QUrl &url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()) return false;
    if (url.scheme() == QStringLiteral("https")) return true;
    return url.scheme() == QStringLiteral("http")
        && (url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0
            || QHostAddress(url.host()).isLoopback());
}
}

bool SkinCatalogEntry::newerThan(const QString &installedVersion) const
{
    return !version.isEmpty() && (installedVersion.isEmpty()
        || QVersionNumber::fromString(version) > QVersionNumber::fromString(installedVersion));
}

QUrl SkinLibrary::defaultCatalogUrl()
{
    return QUrl(QStringLiteral("https://api.atomgit.com/api/v5/repos/Duodemoyi/Orchestrate-skins/raw/catalog.json"));
}

SkinLibrary::SkinLibrary(const QString &installRoot, QObject *parent, const QUrl &catalogUrl,
                         QNetworkAccessManager *network)
    : QObject(parent),
      installRoot_(installRoot.isEmpty() ? QString() : QDir(installRoot).absolutePath()),
      catalogUrl_(catalogUrl),
      network_(network)
{
}

SkinLibrary::~SkinLibrary()
{
    ++validationGeneration_;
    closeReply(true);
    for (auto &future : pendingValidations_) {
        future.cancel();
        if (future.isRunning()) future.waitForFinished();
    }
}

QList<SkinTheme> SkinLibrary::installedThemes() const
{
    QList<SkinTheme> themes;
    if (!localDirectory(QFileInfo(installRoot_))) return themes;
    const QDir root(installRoot_);
    for (const auto &directory : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        if (auto theme = readInstalled(directory)) themes.append(std::move(*theme));
    }
    return themes;
}

std::optional<SkinTheme> SkinLibrary::installedTheme(const QString &id) const
{
    if (!validId(id) || !localDirectory(QFileInfo(installRoot_))) return std::nullopt;
    return readInstalled(themeDirectory(QDir(installRoot_), id));
}

QList<SkinCatalogEntry> SkinLibrary::catalog() const
{
    return catalog_;
}

bool SkinLibrary::isBusy() const
{
    return request_ != Request::None;
}

void SkinLibrary::refreshCatalog()
{
    if (isBusy() || removing_) return;
    request_ = Request::Catalog;
    fetch(catalogUrl_, CatalogLimit);
}

void SkinLibrary::installTheme(const QString &id)
{
    if (isBusy() || removing_) return;
    const auto entry = std::find_if(catalog_.cbegin(), catalog_.cend(), [&](const auto &item) {
        return item.id == id;
    });
    if (entry == catalog_.cend()) {
        emit installFinished(id, QStringLiteral("皮肤不在已加载的目录中。"));
        return;
    }
    if (auto current = installedTheme(id); current && !entry->newerThan(current->version)) {
        emit installFinished(id, {});
        return;
    }

    installId_ = id;
    installName_ = entry->name;
    installVersion_ = entry->version;
    request_ = Request::Manifest;
    fetch(assetUrl(catalogUrl_, id, ManifestFile), ManifestLimit);
}

void SkinLibrary::cancel()
{
    if (isBusy()) failRequest(QStringLiteral("已取消皮肤库请求。"));
}

bool SkinLibrary::removeTheme(const QString &id, QString *error,
                              const std::function<bool(QString *)> &saveSelection)
{
    if (error) error->clear();
    const auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (request_ == Request::Manifest || request_ == Request::Asset || removing_)
        return fail(QStringLiteral("请等当前皮肤操作完成后重试。"));
    if (!validId(id) || !localDirectory(QFileInfo(installRoot_)))
        return fail(QStringLiteral("未找到要删除的已安装皮肤。"));

    QDir root(installRoot_);
    const auto directory = themeDirectory(root, id);
    if (!hasOnlyPackageFiles(directory) || !readInstalled(directory))
        return fail(QStringLiteral("无法删除皮肤目录，请检查本地文件。"));

    {
        QScopedValueRollback<bool> removing(removing_, true);
        QTemporaryDir stage(root.filePath(QStringLiteral(".remove-XXXXXX")));
        if (!stage.isValid()) return fail(QStringLiteral("无法暂存要移除的皮肤。"));
        const auto previous = stage.filePath(id);
        if (!root.rename(directory.absoluteFilePath(), previous))
            return fail(QStringLiteral("无法移除皮肤，请检查文件是否正被使用。"));

        QString saveError;
        if (saveSelection && !saveSelection(&saveError)) {
            if (!root.rename(previous, directory.absoluteFilePath())) {
                stage.setAutoRemove(false);
                return fail(QStringLiteral("无法恢复皮肤目录，文件保存在 %1。").arg(previous));
            }
            return fail(saveError.isEmpty() ? QStringLiteral("无法保存选中的皮肤。") : saveError);
        }
    }
    emit installedChanged();
    return true;
}

void SkinLibrary::fetch(const QUrl &url, qint64 limit)
{
    if (!allowedSource(url)) {
        failRequest(QStringLiteral("皮肤库地址无效。"));
        return;
    }
    if (!network_) network_ = new QNetworkAccessManager(this);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Orchestrate/") + QCoreApplication::applicationVersion());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::AutoDeleteReplyOnFinishAttribute, false);
    auto *reply = network_->get(request);
    reply_ = reply;
    responseLimit_ = limit;
    reply->setReadBufferSize(64 * 1024);
    auto *idleTimeout = new QTimer(reply);
    idleTimeout->setSingleShot(true);
    auto *totalTimeout = new QTimer(reply);
    totalTimeout->setSingleShot(true);
    const auto onTimeout = [this, reply] {
        if (reply_ == reply) failRequest(QStringLiteral("连接皮肤库超时，请重试。"));
    };
    connect(idleTimeout, &QTimer::timeout, this, onTimeout);
    connect(totalTimeout, &QTimer::timeout, this, onTimeout);
    const auto checkSize = [this, reply, idleTimeout] {
        if (reply_ != reply) return;
        if (reply->bytesAvailable() > 0 && idleTimeout->isActive()) idleTimeout->start(RequestTimeoutMs);
        if (exceedsLimit(reply)) failRequest(QStringLiteral("皮肤库文件过大。"));
    };
    connect(reply, &QNetworkReply::metaDataChanged, this, checkSize);
    connect(reply, &QNetworkReply::readyRead, this, checkSize);
    connect(reply, &QNetworkReply::finished, this, [this, reply] { replyFinished(reply); });
    connect(reply, &QObject::destroyed, this, [this] {
        failRequest(QStringLiteral("皮肤库连接已关闭。"));
    });
    idleTimeout->start(RequestTimeoutMs);
    totalTimeout->start(MaxRequestDurationMs);
    if (reply->isFinished()) replyFinished(reply);
}

bool SkinLibrary::exceedsLimit(QNetworkReply *reply)
{
    if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > responseLimit_) return true;
    const auto available = qMin(reply->bytesAvailable(), responseLimit_ - response_.size() + 1);
    if (available > 0) response_.append(reply->read(available));
    return response_.size() > responseLimit_;
}

void SkinLibrary::replyFinished(QNetworkReply *reply)
{
    if (reply_ != reply) return;
    const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 || reply->error() != QNetworkReply::NoError) {
        failRequest(status != 0 && status != 200
            ? QStringLiteral("皮肤库请求失败（HTTP %1）。").arg(status)
            : QStringLiteral("皮肤库请求失败：%1").arg(reply->errorString()));
        return;
    }
    if (exceedsLimit(reply)) {
        failRequest(QStringLiteral("皮肤库文件过大。"));
        return;
    }
    closeReply(false);
    completeRequest(std::exchange(response_, {}), {});
}

void SkinLibrary::closeReply(bool abort)
{
    auto *reply = reply_.data();
    if (!reply) return;
    reply_.clear();
    disconnect(reply, nullptr, this, nullptr);
    if (abort && !reply->isFinished()) reply->abort();
    reply->deleteLater();
}

void SkinLibrary::failRequest(const QString &error)
{
    closeReply(true);
    response_.clear();
    completeRequest({}, error);
}

void SkinLibrary::completeRequest(const QByteArray &bytes, QString error)
{
    if (request_ == Request::Catalog) {
        if (error.isEmpty()) {
            if (auto next = parseCatalog(bytes)) catalog_ = std::move(*next);
            else error = QStringLiteral("皮肤目录格式无效。");
        }
        request_ = Request::None;
        emit catalogFinished(error);
        return;
    }
    if (request_ == Request::None) return;
    if (!error.isEmpty()) {
        completeInstall(error);
        return;
    }
    if (request_ == Request::Manifest) {
        const auto theme = parseManifest(bytes, installId_);
        if (!theme || theme->name != installName_ || theme->version != installVersion_) {
            completeInstall(QStringLiteral("皮肤配置无效或与目录不符。"));
            return;
        }
        manifest_ = bytes;
        pendingAssets_ = {theme->sidebarImagePath, theme->background.poster, theme->background.animation,
                          theme->appIconPath, theme->splashImagePath,
                          theme->splashAnimationPath, theme->splashVideoPath};
        pendingAssets_.removeAll(QString());
        fetchNextAsset();
        return;
    }

    QBuffer image;
    image.setData(bytes);
    image.open(QIODevice::ReadOnly);
    const auto name = pendingAssets_.takeFirst();
    if (!validAsset(name, image, false)) {
        completeInstall(QStringLiteral("皮肤素材无效：%1").arg(name));
        return;
    }
    pendingValidations_.erase(
        std::remove_if(pendingValidations_.begin(), pendingValidations_.end(),
                       [](const QFuture<bool> &future) { return future.isFinished(); }),
        pendingValidations_.end());
    const quint64 generation = ++validationGeneration_;
    auto future = QtConcurrent::run([name, bytes](QPromise<bool> &promise) {
        try {
            QBuffer buffer;
            buffer.setData(bytes);
            buffer.open(QIODevice::ReadOnly);
            promise.addResult(validAsset(name, buffer, true, [&promise](const QImage &, int, int) {
                return !promise.isCanceled();
            }));
        } catch (...) {
            promise.addResult(false);
        }
    });
    pendingValidations_.append(future);
    future.then(this, [this, generation, name, bytes](bool valid) {
        if (generation != validationGeneration_ || request_ != Request::Asset) return;
        if (!valid) {
            completeInstall(QStringLiteral("皮肤素材无效：%1").arg(name));
            return;
        }
        assets_.insert(name, bytes);
        fetchNextAsset();
    });
}

void SkinLibrary::fetchNextAsset()
{
    if (pendingAssets_.isEmpty()) {
        completeInstall(publish());
        return;
    }
    request_ = Request::Asset;
    const auto &name = pendingAssets_.first();
    fetch(assetUrl(catalogUrl_, installId_, name), assetLimit(name));
}

void SkinLibrary::completeInstall(const QString &error)
{
    ++validationGeneration_;
    if (!error.isEmpty()) {
        for (auto &future : pendingValidations_) future.cancel();
    }
    const auto id = std::exchange(installId_, {});
    installName_.clear();
    installVersion_.clear();
    manifest_.clear();
    assets_.clear();
    pendingAssets_.clear();
    request_ = Request::None;
    const QPointer<SkinLibrary> self(this);
    if (error.isEmpty()) emit installedChanged();
    if (self) emit installFinished(id, error);
}

QString SkinLibrary::publish()
{
    if (installRoot_.isEmpty() || hasLink(QFileInfo(installRoot_)) || !QDir().mkpath(installRoot_)
        || !localDirectory(QFileInfo(installRoot_))) return QStringLiteral("无法创建本地皮肤目录。");

    QDir root(installRoot_);
    const auto target = root.filePath(installId_);
    const auto existing = themeDirectory(root, installId_);
    if (const auto current = readInstalled(existing)) {
        const SkinCatalogEntry entry{installId_, installName_, installVersion_};
        if (!entry.newerThan(current->version)) return QStringLiteral("本地主题已变化，请刷新目录。");
    }
    const QFileInfo targetInfo(target);
    const bool needsReplacement = targetInfo.exists() || hasLink(targetInfo);
    if (needsReplacement && !hasOnlyPackageFiles(existing))
        return QStringLiteral("本地皮肤目录存在冲突。");

    QTemporaryDir stage(root.filePath(QStringLiteral(".install-XXXXXX")));
    if (!stage.isValid()) return QStringLiteral("无法暂存要安装的皮肤。");
    const auto package = stage.filePath(QStringLiteral("package"));
    const QDir files(package);
    if (!QDir().mkpath(package) || !writeFile(files.filePath(ManifestFile), manifest_))
        return QStringLiteral("无法写入本地皮肤文件。");
    for (auto it = assets_.cbegin(); it != assets_.cend(); ++it) {
        if (!writeFile(files.filePath(it.key()), it.value())) return QStringLiteral("无法写入皮肤素材：%1").arg(it.key());
    }

    // Retain the previous directory until the complete replacement has been published.
    const auto previous = stage.filePath(QStringLiteral("previous"));
    if (needsReplacement && !root.rename(target, previous))
        return QStringLiteral("无法替换主题目录，原主题已保留。");
    if (root.rename(package, target)) return {};
    if (needsReplacement && !root.rename(previous, target)) {
        stage.setAutoRemove(false);
        return QStringLiteral("无法恢复皮肤目录，文件保存在 %1。").arg(previous);
    }
    return QStringLiteral("无法安装皮肤文件。");
}
