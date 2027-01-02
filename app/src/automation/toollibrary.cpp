#include "toollibrary.h"
#include "toollibraryhttp.h"
#include "toolpackagearchive.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSet>
#include <QVersionNumber>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

namespace {
constexpr qint64 CatalogLimit = 1024 * 1024, ErrorBodyLimit = 64 * 1024;
constexpr int CatalogEntryLimit = 256, MaxRedirects = 3, IdleTimeoutMs = 20000, MaxDownloadMs = 300000;

std::optional<QList<ToolCatalogEntry>> parseCatalog(const QByteArray &bytes)
{
    static const QRegularExpression hex64(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    const auto doc = QJsonDocument::fromJson(bytes);
    const auto root = doc.object();
    if (!doc.isObject() || root.value("schemaVersion").toInt() != 1 || !root.value("tools").isArray()) return std::nullopt;
    const auto arr = root.value("tools").toArray();
    if (arr.size() > CatalogEntryLimit) return std::nullopt;

    QSet<QString> seen;
    QList<ToolCatalogEntry> out;
    out.reserve(arr.size());
    for (const auto &item : arr) {
        if (!item.isObject()) return std::nullopt;
        const auto o = item.toObject();
        ToolCatalogEntry e{o.value("id").toString(), o.value("name").toString(), o.value("version").toString(),
                           o.value("summary").toString(), o.value("group").toString(), o.value("target_type").toString(),
                           o.value("author").toString(), o.value("manifest").toString(), o.value("requirements").toString(),
                           o.value("release_tag").toString(), o.value("asset_name").toString(), o.value("sha256").toString(),
                           o.value("asset_id").toInteger(-1), o.value("size").toInteger(-1)};
        if (!ToolPackageArchive::isValidToolId(e.id) || seen.contains(e.id)
            || !ToolPackageArchive::isValidDisplayText(e.name, 64) || !ToolPackageArchive::isValidSemver(e.version)
            || !ToolPackageArchive::isValidDisplayText(e.summary, 200) || !ToolPackageArchive::isValidDisplayText(e.group, 64, true)
            || e.targetType != QLatin1String("windows-local") || !ToolPackageArchive::isValidDisplayText(e.author, 64)
            || !ToolPackageArchive::isSafeRelativePath(e.manifest) || !ToolPackageArchive::isValidDisplayText(e.requirements, 200, true)
            || e.releaseTag.trimmed().isEmpty() || e.assetId <= 0 || e.assetName.trimmed().isEmpty()
            || e.size <= 0 || e.size > ToolPackageArchive::MaxPackageBytes || !hex64.match(e.sha256).hasMatch())
            return std::nullopt;
        seen.insert(e.id);
        out.append(std::move(e));
    }
    return out;
}

bool isLocalNonLinkDir(const QString &p)
{
    const QFileInfo i(p);
    return i.exists() && i.isDir() && !ToolPackageArchive::hasReparseOrLink(p);
}

QFileInfo exactToolSubdir(const QDir &root, const QString &id)
{
    const auto e = root.entryInfoList({id}, QDir::Dirs | QDir::NoSymLinks | QDir::CaseSensitive);
    return e.size() == 1 && e.first().fileName() == id && isLocalNonLinkDir(e.first().absoluteFilePath()) ? e.first() : QFileInfo{};
}

bool isSafeExistingTarget(const QString &target, const QString &id, const ToolLibrary &lib)
{
    if (lib.installedTool(id).has_value()) return true;
    for (const auto &e : QDir(target).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        if (e.fileName().compare(QLatin1String("state"), Qt::CaseInsensitive) != 0 || !isLocalNonLinkDir(e.absoluteFilePath()))
            return false;
    }
    return true;
}
} // namespace

bool ToolCatalogEntry::newerThan(const QString &installed) const
{
    return !version.isEmpty() && (installed.isEmpty() || QVersionNumber::fromString(version) > QVersionNumber::fromString(installed));
}

ToolLibrary::ToolLibrary(const QString &installRoot, GitHubDeviceAuth *auth, QObject *parent,
                         const QString &repositorySlug, QNetworkAccessManager *network, const QUrl &apiBaseUrl)
    : QObject(parent), installRoot_(installRoot.isEmpty() ? QString() : QDir(installRoot).absolutePath()),
      repository_(repositorySlug), apiBaseUrl_(apiBaseUrl), auth_(auth), network_(network)
{
    if (auth_) {
        connect(auth_, &GitHubDeviceAuth::authenticatedChanged, this, [this] {
            if (!auth_ || !auth_->isAuthenticated()) { catalog_.clear(); lastCatalogFetchedAt_ = {}; }
        });
    }
}

ToolLibrary::~ToolLibrary()
{
    ++generation_;
    ToolNet::closeReply(this, reply_, true);
    ToolNet::scrub(lastBearerToken_);
    waitForPendingExtractions();
}

void ToolLibrary::pruneFinishedExtractions()
{
    pendingExtractions_.erase(std::remove_if(pendingExtractions_.begin(), pendingExtractions_.end(),
                                             [](const QFuture<void> &f) { return f.isFinished(); }),
                              pendingExtractions_.end());
}

void ToolLibrary::waitForPendingExtractions()
{
    for (auto &f : pendingExtractions_) if (f.isRunning()) f.waitForFinished();
    pendingExtractions_.clear();
}

bool ToolLibrary::isCatalogStale(int maxAgeSeconds) const
{
    return !lastCatalogFetchedAt_.isValid() || lastCatalogFetchedAt_.secsTo(QDateTime::currentDateTimeUtc()) >= maxAgeSeconds;
}

bool ToolLibrary::hasPendingWork() const
{
    return isBusy() || std::any_of(pendingExtractions_.cbegin(), pendingExtractions_.cend(),
                                   [](const QFuture<void> &f) { return f.isRunning(); });
}

QList<InstalledLibraryTool> ToolLibrary::installedTools() const
{
    QList<InstalledLibraryTool> out;
    if (installRoot_.isEmpty() || !isLocalNonLinkDir(installRoot_)) return out;
    for (const auto &e : QDir(installRoot_).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        if (auto tool = installedTool(e.fileName())) out.append(std::move(*tool));
    }
    return out;
}

std::optional<InstalledLibraryTool> ToolLibrary::installedTool(const QString &id) const
{
    if (!ToolPackageArchive::isValidToolId(id) || installRoot_.isEmpty() || !isLocalNonLinkDir(installRoot_)) return std::nullopt;
    const QFileInfo dirInfo = exactToolSubdir(QDir(installRoot_), id);
    ToolPackageArchive::PackageMetadata m;
    if (!dirInfo.exists() || !ToolPackageArchive::readPackageMetadata(dirInfo.absoluteFilePath(), id, &m)) return std::nullopt;
    const QDir d(dirInfo.absoluteFilePath());
    return InstalledLibraryTool{m.id, m.name, m.version, m.summary, m.author, m.requirements,
                                m.manifestRelativePath, d.filePath(m.manifestRelativePath), d.absolutePath(),
                                isLocalNonLinkDir(d.filePath(QStringLiteral("state")))};
}

void ToolLibrary::withToken(RequestKind kind, bool forceRefresh, std::function<void(const QString &)> run)
{
    const quint64 gen = ++generation_;
    const QPointer<ToolLibrary> guard(this);
    auto onToken = [guard, gen, kind, run = std::move(run)](bool ok, const QString &tok, const QString &err, bool authInvalid) {
        if (!guard || gen != guard->generation_ || guard->request_ != kind) return;
        if (ok) { run(tok); return; }
        if (kind == RequestKind::Catalog) {
            if (authInvalid) { guard->catalog_.clear(); guard->lastCatalogFetchedAt_ = {}; }
            guard->finishCatalog(err, authInvalid, false);
        } else {
            guard->finishInstallFailure(err, false);
        }
    };
    if (forceRefresh) auth_->invalidateAndRefresh(lastBearerToken_, std::move(onToken));
    else auth_->ensureValidToken(std::move(onToken));
}

void ToolLibrary::sendGet(const QUrl &url, const QString &token, const QByteArray &accept, qint64 okLimit,
                          bool trackProgress, RequestKind expectedKind, std::function<void(const ToolNet::Response &)> onDone)
{
    ToolNet::RequestSpec req;
    req.url = url; req.bearerToken = token; req.accept = accept;
    req.allowLoopbackHttp = ToolNet::isLoopbackHttp(apiBaseUrl_);
    req.okLimit = okLimit; req.errLimit = ErrorBodyLimit;
    req.idleTimeoutMs = IdleTimeoutMs; req.totalTimeoutMs = MaxDownloadMs;
    const quint64 gen = generation_;
    ToolNet::send(this, network_, reply_, std::move(req),
                  [this, gen, expectedKind, onDone = std::move(onDone)](const ToolNet::Response &r) {
        if (gen == generation_ && request_ == expectedKind) onDone(r);
    }, trackProgress ? std::function<void(qint64, qint64)>([this](qint64 rec, qint64 tot) {
        if (!activeDownloadId_.isEmpty()) emit downloadProgress(activeDownloadId_, rec, tot);
    }) : std::function<void(qint64, qint64)>{});
}

void ToolLibrary::refreshCatalog()
{
    if (isBusy()) return;
    if (!auth_) { emit catalogFinished(QStringLiteral("未初始化 GitHub 认证模块。"), false, false); return; }
    request_ = RequestKind::Catalog;
    retriedAfter401_ = false;
    withToken(RequestKind::Catalog, false, [this](const QString &tok) { fetchCatalogWithToken(tok, false); });
}

void ToolLibrary::prepareInstall(const QString &id)
{
    if (isBusy()) return;
    const auto it = std::find_if(catalog_.cbegin(), catalog_.cend(), [&](const auto &e) { return e.id == id; });
    if (it == catalog_.cend()) { emit installFailed(id, QStringLiteral("工具不在当前目录中，请先刷新工具库目录。"), false); return; }
    if (!auth_) { emit installFailed(id, QStringLiteral("未初始化 GitHub 认证模块。"), false); return; }
    pendingEntry_ = *it; activeDownloadId_ = id; request_ = RequestKind::AssetApi;
    retriedAfter401_ = false; redirectDepth_ = 0;
    withToken(RequestKind::AssetApi, false, [this](const QString &tok) {
        fetchAsset(ToolNet::endpoint(apiBaseUrl_, QStringLiteral("/repos/%1/releases/assets/%2").arg(repository_).arg(pendingEntry_.assetId)),
                   tok, RequestKind::AssetApi, 0, false);
    });
}

void ToolLibrary::cancel()
{
    if (request_ == RequestKind::None) return;
    const RequestKind active = request_;
    const QString dlId = activeDownloadId_;
    ++generation_;
    ToolNet::closeReply(this, reply_, true);
    clearRequestState();
    if (active == RequestKind::Catalog) emit catalogFinished(QStringLiteral("已取消目录刷新。"), false, true);
    else if (!dlId.isEmpty()) emit installFailed(dlId, QStringLiteral("已取消工具下载。"), true);
}

void ToolLibrary::fetchCatalogWithToken(const QString &token, bool retriedAfter401)
{
    retriedAfter401_ = retriedAfter401;
    lastBearerToken_ = token;
    sendGet(ToolNet::endpoint(apiBaseUrl_, QStringLiteral("/repos/%1/contents/catalog.json").arg(repository_), QStringLiteral("ref=main")),
            token, "application/vnd.github.raw+json", CatalogLimit, false, RequestKind::Catalog,
            [this](const ToolNet::Response &r) {
        if (!r.error.isEmpty()) { finishCatalog(r.error); return; }
        if (r.status == 401 && !retriedAfter401_ && auth_) {
            withToken(RequestKind::Catalog, true, [this](const QString &t) { fetchCatalogWithToken(t, true); });
            return;
        }
        if (r.status == 401 || r.status == 404 || (r.status == 403 && r.rateRemaining != QLatin1String("0"))) {
            catalog_.clear(); lastCatalogFetchedAt_ = {};
            finishCatalog(r.status == 401 ? QStringLiteral("GitHub 登录凭据已失效，请重新登录。")
                : r.status == 404 ? QStringLiteral("当前 GitHub 账号无权访问私有工具库（%1）。请联系仓库管理员添加读取权限，或切换已授权账号。").arg(repository_)
                : QStringLiteral("当前 GitHub 账号无权访问工具库（HTTP 403），请确认权限或切换账号。"), true);
            return;
        }
        if (r.status == 403 || r.status == 429) { finishCatalog(QStringLiteral("GitHub 接口请求过于频繁，请稍后重试。")); return; }
        if (r.status != 200) { finishCatalog(QStringLiteral("获取工具库目录失败（HTTP %1）。").arg(r.status)); return; }
        if (auto parsed = parseCatalog(r.body)) {
            catalog_ = std::move(*parsed);
            lastCatalogFetchedAt_ = QDateTime::currentDateTimeUtc();
            finishCatalog({});
        } else {
            finishCatalog(QStringLiteral("工具库 catalog.json 格式无效。"));
        }
    });
}

void ToolLibrary::fetchAsset(const QUrl &url, const QString &token, RequestKind kind, int redirectDepth, bool retriedAfter401)
{
    if (redirectDepth > MaxRedirects) { finishInstallFailure(QStringLiteral("工具下载重定向次数过多。")); return; }
    if (!ToolNet::allowedUrl(url, ToolNet::isLoopbackHttp(apiBaseUrl_))) {
        finishInstallFailure(QStringLiteral("工具下载重定向地址不安全。"));
        return;
    }
    request_ = kind; redirectDepth_ = redirectDepth; retriedAfter401_ = retriedAfter401;
    if (kind == RequestKind::AssetApi) lastBearerToken_ = token;

    // AssetBlob deliberately passes empty token so Authorization is stripped on redirected storage URLs (e.g. S3).
    sendGet(url, kind == RequestKind::AssetApi ? token : QString(), "application/octet-stream",
            pendingEntry_.size, true, kind, [this, kind](const ToolNet::Response &r) {
        if (!r.error.isEmpty()) { finishInstallFailure(r.error); return; }
        if (kind == RequestKind::AssetApi && r.status == 401 && !retriedAfter401_ && auth_) {
            withToken(RequestKind::AssetApi, true, [this](const QString &t) {
                fetchAsset(ToolNet::endpoint(apiBaseUrl_, QStringLiteral("/repos/%1/releases/assets/%2").arg(repository_).arg(pendingEntry_.assetId)),
                           t, RequestKind::AssetApi, 0, true);
            });
            return;
        }
        if (ToolNet::isRedirect(r.status)) {
            if (!r.redirectTarget.isValid()) finishInstallFailure(QStringLiteral("工具下载重定向地址无效。"));
            else fetchAsset(r.redirectTarget, {}, RequestKind::AssetBlob, redirectDepth_ + 1, retriedAfter401_);
            return;
        }
        if (r.status == 200) { extractDownloadedArchive(r.body); return; }
        if (kind == RequestKind::AssetBlob) {
            finishInstallFailure(QStringLiteral("下载工具压缩包失败（HTTP %1）。").arg(r.status));
            return;
        }
        finishInstallFailure(r.status == 401 ? QStringLiteral("GitHub 登录凭据已失效，请重新登录。")
            : r.status == 404 ? QStringLiteral("找不到该工具发布包，或当前账号已失去工具库访问权限。请刷新目录重试。")
            : (r.status == 429 || (r.status == 403 && r.rateRemaining == QLatin1String("0")))
                ? QStringLiteral("GitHub 下载请求过于频繁，请稍后重试。")
            : r.status == 403 ? QStringLiteral("无权下载该工具包（HTTP 403）。")
            : QStringLiteral("下载工具包失败（HTTP %1）。").arg(r.status));
    });
}

void ToolLibrary::extractDownloadedArchive(const QByteArray &zipBytes)
{
    if (zipBytes.size() != pendingEntry_.size) {
        finishInstallFailure(QStringLiteral("工具包大小与目录声明不符（期望 %1 字节，实际 %2 字节）。").arg(pendingEntry_.size).arg(zipBytes.size()));
        return;
    }
    if (QString::fromLatin1(QCryptographicHash::hash(zipBytes, QCryptographicHash::Sha256).toHex()).toLower() != pendingEntry_.sha256) {
        finishInstallFailure(QStringLiteral("工具包 SHA-256 校验失败，已中止安装。"));
        return;
    }
    if (installRoot_.isEmpty() || ToolPackageArchive::hasReparseOrLink(installRoot_)
        || !QDir().mkpath(installRoot_) || !isLocalNonLinkDir(installRoot_)) {
        finishInstallFailure(QStringLiteral("无法准备本地工具目录。"));
        return;
    }
    auto staging = std::make_shared<QTemporaryDir>(QDir(installRoot_).filePath(QStringLiteral(".stage-XXXXXX")));
    if (!staging->isValid()) { finishInstallFailure(QStringLiteral("无法创建工具解压暂存目录。")); return; }

    const QString pkgDir = staging->filePath(QStringLiteral("package"));
    const ToolCatalogEntry entry = pendingEntry_;
    const quint64 gen = ++generation_;
    request_ = RequestKind::Extracting;
    pruneFinishedExtractions();

    struct Outcome { bool ok = false; QString error; QByteArray manifestBytes; };
    auto worker = QtConcurrent::run([zipBytes, entry, staging, pkgDir]() -> Outcome {
        Outcome out;
        if (ToolPackageArchive::extractVerifiedZip(zipBytes, entry.id, entry.version, entry.manifest, pkgDir, nullptr, &out.error)
            && ManifestParser::read(QDir(pkgDir).filePath(entry.manifest), &out.manifestBytes, &out.error)) out.ok = true;
        return out;
    });
    pendingExtractions_.append(QFuture<void>(worker)); // Track ONLY worker future so ~ToolLibrary() cannot deadlock.
    worker.then(this, [this, gen, entry, staging, pkgDir](Outcome out) {
        pruneFinishedExtractions();
        if (gen != generation_ || request_ != RequestKind::Extracting) return;
        if (!out.ok) { finishInstallFailure(out.error.isEmpty() ? QStringLiteral("工具包解压失败。") : out.error); return; }
        const QString finalManifest = QDir(QDir(installRoot_).filePath(entry.id)).filePath(entry.manifest);
        ManifestParser::Manifest parsed;
        QString err;
        if (!ManifestParser::parse(out.manifestBytes, finalManifest, {}, &parsed, &err)) {
            finishInstallFailure(QStringLiteral("工具声明校验失败：%1").arg(err));
            return;
        }
        if (parsed.tool.externalId != entry.id || parsed.tool.targetType != QLatin1String("windows-local")) {
            finishInstallFailure(QStringLiteral("工具声明中的 id 或 target_type 与工具库目录不一致。"));
            return;
        }
        PreparedToolPackage prepared{entry, std::move(parsed), staging, pkgDir, finalManifest, installedTool(entry.id).has_value()};
        clearRequestState();
        emit packagePrepared(prepared);
    });
    emit extracting(entry.id);
}

bool ToolLibrary::commitPrepared(const PreparedToolPackage &prepared, QString *error,
                                 const std::function<bool(QString *)> &saveRegistration)
{
    if (error) error->clear();
    auto fail = [error](const QString &m) { if (error) *error = m; return false; };
    if (isBusy()) return fail(QStringLiteral("请等待当前工具库操作完成。"));
    if (!prepared.stagingDir || !prepared.stagingDir->isValid()
        || !ToolPackageArchive::isValidToolId(prepared.entry.id) || !isLocalNonLinkDir(prepared.stagedPackageDir))
        return fail(QStringLiteral("工具暂存包无效或已失效，请重新下载。"));
    if (installRoot_.isEmpty() || ToolPackageArchive::hasReparseOrLink(installRoot_)
        || !QDir().mkpath(installRoot_) || !isLocalNonLinkDir(installRoot_))
        return fail(QStringLiteral("无法访问本地工具目录。"));

    QScopedValueRollback<bool> guard(modifyingDisk_, true);
    QDir root(installRoot_);
    const QString target = root.filePath(prepared.entry.id);
    if (ToolPackageArchive::hasReparseOrLink(target)) return fail(QStringLiteral("本地工具目录包含符号链接，已拒绝覆盖。"));
    const QFileInfo info(target);
    const bool hadExisting = info.exists();
    if (hadExisting && (!info.isDir() || !isSafeExistingTarget(target, prepared.entry.id, *this))) {
        return fail(QStringLiteral("本地目录 tools/%1 包含非工具库文件，为避免覆盖现有内容已中止安装。若为旧版自带工具残留，请保留其中的 state 目录并清理其余旧文件后重试。")
                        .arg(prepared.entry.id));
    }

    const QString prev = prepared.stagingDir->filePath(QStringLiteral("previous"));
    const QString existingState = QDir(target).filePath(QStringLiteral("state"));
    const QString prevState = QDir(prev).filePath(QStringLiteral("state"));
    const QString stagedState = QDir(prepared.stagedPackageDir).filePath(QStringLiteral("state"));
    const bool hasState = hadExisting && QFileInfo::exists(existingState);
    if (hasState && !isLocalNonLinkDir(existingState))
        return fail(QStringLiteral("现有工具的 state 路径异常或为符号链接，已保留原目录。"));
    if (hadExisting && !root.rename(target, prev))
        return fail(QStringLiteral("无法替换本地工具目录，请确认没有进程占用该目录后重试。"));

    auto rollback = [&](bool movedState, bool published, const QString &primaryErr) {
        bool ok = true;
        if (published) {
            const QString failed = prepared.stagingDir->filePath(QStringLiteral("failed"));
            ok = root.rename(target, failed)
                && (!movedState || QDir().rename(QDir(failed).filePath(QStringLiteral("state")), prevState));
        } else if (movedState) ok = QDir().rename(stagedState, prevState);
        if (ok && hadExisting) ok = root.rename(prev, target);
        if (!ok) {
            prepared.stagingDir->setAutoRemove(false);
            return fail(QStringLiteral("%1 且回滚不完整，暂存备份位于：%2").arg(primaryErr, prepared.stagingDir->path()));
        }
        return fail(primaryErr);
    };

    if (hasState && !QDir().rename(prevState, stagedState))
        return rollback(false, false, QStringLiteral("无法保留现有工具的状态目录（state），原目录已保留。"));
    if (!root.rename(prepared.stagedPackageDir, target))
        return rollback(hasState, false, QStringLiteral("无法发布工具文件，原目录已保留。"));
    QString saveErr;
    if (saveRegistration && !saveRegistration(&saveErr))
        return rollback(hasState, true, saveErr.isEmpty() ? QStringLiteral("无法保存工具注册信息，已回滚安装。") : saveErr);

    emit installedChanged();
    return true;
}

bool ToolLibrary::removeTool(const QString &id, bool removeState, QString *error,
                             const std::function<bool(QString *)> &removeRegistration)
{
    if (error) error->clear();
    auto fail = [error](const QString &m) { if (error) *error = m; return false; };
    if (isBusy()) return fail(QStringLiteral("请等待当前工具库操作完成。"));
    if (!ToolPackageArchive::isValidToolId(id) || installRoot_.isEmpty() || !isLocalNonLinkDir(installRoot_))
        return fail(QStringLiteral("未找到要卸载的工具目录。"));

    QDir root(installRoot_);
    const QFileInfo dirInfo = exactToolSubdir(root, id);
    if (!dirInfo.exists() || !installedTool(id).has_value()) return fail(QStringLiteral("未找到有效的工具库安装目录。"));

    QScopedValueRollback<bool> guard(modifyingDisk_, true);
    QTemporaryDir stage(root.filePath(QStringLiteral(".remove-XXXXXX")));
    if (!stage.isValid()) return fail(QStringLiteral("无法暂存待卸载的工具。"));
    const QString target = dirInfo.absoluteFilePath(), prev = stage.filePath(id);
    if (!root.rename(target, prev)) return fail(QStringLiteral("无法移除工具目录，请确认没有进程正在使用其中的文件。"));

    const QString prevState = QDir(prev).filePath(QStringLiteral("state")), keptState = QDir(target).filePath(QStringLiteral("state"));
    auto rollback = [&](bool kept, const QString &primaryErr) {
        const bool ok = (!kept || (QDir().rename(keptState, prevState) && QDir().rmdir(target))) && root.rename(prev, target);
        if (!ok) { stage.setAutoRemove(false); return fail(QStringLiteral("%1 且回滚失败，原文件保存在：%2").arg(primaryErr, prev)); }
        return fail(primaryErr);
    };

    bool preservedState = false;
    if (!removeState && QFileInfo::exists(prevState)) {
        if (!isLocalNonLinkDir(prevState)) return rollback(false, QStringLiteral("工具状态目录包含符号链接，已取消卸载。"));
        if (!QDir().mkpath(target) || !QDir().rename(prevState, keptState)) {
            QDir(target).removeRecursively();
            return rollback(false, QStringLiteral("无法保留工具状态目录（state），已取消卸载。"));
        }
        preservedState = true;
    }
    QString regErr;
    if (removeRegistration && !removeRegistration(&regErr))
        return rollback(preservedState, regErr.isEmpty() ? QStringLiteral("无法移除工具注册记录，原工具已恢复。") : regErr);

    emit installedChanged();
    return true;
}

void ToolLibrary::finishCatalog(const QString &error, bool accessDenied, bool cancelled)
{
    clearRequestState();
    emit catalogFinished(error, accessDenied, cancelled);
}

void ToolLibrary::finishInstallFailure(const QString &error, bool cancelled)
{
    const QString id = activeDownloadId_;
    clearRequestState();
    if (!id.isEmpty()) emit installFailed(id, error, cancelled);
}

void ToolLibrary::clearRequestState()
{
    ToolNet::closeReply(this, reply_, false);
    request_ = RequestKind::None;
    activeDownloadId_.clear();
    pendingEntry_ = {};
    ToolNet::scrub(lastBearerToken_);
    retriedAfter401_ = false;
    redirectDepth_ = 0;
}
