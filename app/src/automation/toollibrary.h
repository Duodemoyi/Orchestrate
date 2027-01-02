#pragma once

#include "githubdeviceauth.h"
#include "manifestparser.h"

#include <QDateTime>
#include <QFuture>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
namespace ToolNet { struct Response; }

struct ToolCatalogEntry {
    QString id, name, version, summary, group, targetType, author, manifest, requirements, releaseTag, assetName, sha256;
    qint64 assetId = 0, size = 0;
    bool newerThan(const QString &installedVersion) const;
};

struct InstalledLibraryTool {
    QString id, name, version, summary, author, requirements, manifestRelativePath, manifestAbsolutePath, toolDirectory;
    bool hasStateDirectory = false;
};

struct PreparedToolPackage {
    ToolCatalogEntry entry;
    ManifestParser::Manifest manifest;
    std::shared_ptr<QTemporaryDir> stagingDir;
    QString stagedPackageDir, finalManifestPath;
    bool isUpdate = false;
};

class ToolLibrary final : public QObject
{
    Q_OBJECT
public:
    static QString defaultRepository() { return QStringLiteral("Orchestrate-hub/tools"); }

    explicit ToolLibrary(const QString &installRoot, GitHubDeviceAuth *auth, QObject *parent = nullptr,
                         const QString &repositorySlug = defaultRepository(),
                         QNetworkAccessManager *network = nullptr,
                         const QUrl &apiBaseUrl = GitHubDeviceAuth::defaultApiBaseUrl());
    ~ToolLibrary() override;

    QString installRoot() const { return installRoot_; }
    QString repository() const { return repository_; }
    GitHubDeviceAuth *auth() const { return auth_; }
    QList<InstalledLibraryTool> installedTools() const;
    std::optional<InstalledLibraryTool> installedTool(const QString &id) const;
    QList<ToolCatalogEntry> catalog() const { return catalog_; }
    bool isCatalogStale(int maxAgeSeconds = 600) const;

    bool isBusy() const { return request_ != RequestKind::None || modifyingDisk_; }
    bool isRefreshingCatalog() const { return request_ == RequestKind::Catalog; }
    bool isDownloadingOrExtracting() const {
        return request_ == RequestKind::AssetApi || request_ == RequestKind::AssetBlob || request_ == RequestKind::Extracting;
    }
    bool hasPendingWork() const;
    void waitForPendingExtractions();
    QString activeDownloadId() const { return activeDownloadId_; }

    void refreshCatalog();
    void prepareInstall(const QString &id);
    void cancel();
    void cancelCatalogRefresh() { if (request_ == RequestKind::Catalog) cancel(); }

    bool commitPrepared(const PreparedToolPackage &prepared, QString *error = nullptr,
                        const std::function<bool(QString *)> &saveRegistration = {});
    bool removeTool(const QString &id, bool removeState, QString *error = nullptr,
                    const std::function<bool(QString *)> &removeRegistration = {});

signals:
    void catalogFinished(const QString &error, bool accessDenied, bool cancelled);
    void downloadProgress(const QString &id, qint64 receivedBytes, qint64 totalBytes);
    void extracting(const QString &id);
    void packagePrepared(const PreparedToolPackage &prepared);
    void installFailed(const QString &id, const QString &error, bool cancelled);
    void installedChanged();

private:
    enum class RequestKind { None, Catalog, AssetApi, AssetBlob, Extracting };

    void pruneFinishedExtractions();
    void withToken(RequestKind kind, bool forceRefresh, std::function<void(const QString &)> run);
    void sendGet(const QUrl &url, const QString &token, const QByteArray &accept, qint64 okLimit,
                 bool trackProgress, RequestKind expectedKind, std::function<void(const ToolNet::Response &)> onDone);
    void fetchCatalogWithToken(const QString &token, bool retriedAfter401);
    void fetchAsset(const QUrl &url, const QString &token, RequestKind kind, int redirectDepth, bool retriedAfter401);
    void extractDownloadedArchive(const QByteArray &zipBytes);
    void finishCatalog(const QString &error, bool accessDenied = false, bool cancelled = false);
    void finishInstallFailure(const QString &error, bool cancelled = false);
    void clearRequestState();

    QString installRoot_, repository_, lastBearerToken_, activeDownloadId_;
    QUrl apiBaseUrl_;
    QPointer<GitHubDeviceAuth> auth_;
    QPointer<QNetworkAccessManager> network_;
    QPointer<QNetworkReply> reply_;
    QList<ToolCatalogEntry> catalog_;
    QDateTime lastCatalogFetchedAt_;
    RequestKind request_ = RequestKind::None;
    bool modifyingDisk_ = false, retriedAfter401_ = false;
    int redirectDepth_ = 0;
    ToolCatalogEntry pendingEntry_;
    quint64 generation_ = 0;
    QList<QFuture<void>> pendingExtractions_;
};
