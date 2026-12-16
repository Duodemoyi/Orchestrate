#pragma once

#include <QByteArray>
#include <QFuture>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QStringList>
#include <functional>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

struct SkinBackground {
    QString poster;
    QString animation;
    double anchorX = 0.5;
    double tintLeft = 0.70;
    double tintRight = 0.46;
    QString revision{};
    bool operator==(const SkinBackground &other) const {
        return revision == other.revision && poster == other.poster && animation == other.animation && anchorX == other.anchorX
            && tintLeft == other.tintLeft && tintRight == other.tintRight;
    }
};

struct SkinTheme {
    QString id;
    QString name;
    QString base;
    QMap<QString, QString> colors;
    QString sidebarImagePath;
    SkinBackground background{};
    QString appIconPath{};
    QString splashImagePath{};
    bool splashFade = false;
    QString version{};
    QString splashAnimationPath{};
    QString splashVideoPath{};
};

struct SkinCatalogEntry {
    QString id;
    QString name;
    QString version{};
    QStringList palette{};
    bool newerThan(const QString &installedVersion) const;
};

class SkinLibrary final : public QObject
{
    Q_OBJECT
public:
    static QUrl defaultCatalogUrl();
    explicit SkinLibrary(const QString &installRoot, QObject *parent = nullptr,
                         const QUrl &catalogUrl = defaultCatalogUrl(),
                         QNetworkAccessManager *network = nullptr);
    ~SkinLibrary() override;

    QList<SkinTheme> installedThemes() const;
    std::optional<SkinTheme> installedTheme(const QString &id) const;
    QList<SkinCatalogEntry> catalog() const;
    bool isBusy() const;

    void refreshCatalog();
    void installTheme(const QString &id);
    void cancel();
    // Persist any necessary selection change while removal can still be rolled back.
    bool removeTheme(const QString &id, QString *error = nullptr,
                     const std::function<bool(QString *)> &saveSelection = {});

signals:
    void catalogFinished(const QString &error);
    void installFinished(const QString &id, const QString &error);
    void installedChanged();

private:
    enum class Request { None, Catalog, Manifest, Asset };

    void fetch(const QUrl &url, qint64 limit);
    bool exceedsLimit(QNetworkReply *reply);
    void replyFinished(QNetworkReply *reply);
    void closeReply(bool abort);
    void failRequest(const QString &error);
    void completeRequest(const QByteArray &bytes, QString error);
    void completeInstall(const QString &error);
    void fetchNextAsset();
    QString publish();

    QString installRoot_;
    QUrl catalogUrl_;
    QList<SkinCatalogEntry> catalog_;
    QPointer<QNetworkAccessManager> network_;
    QPointer<QNetworkReply> reply_;
    Request request_ = Request::None;
    bool removing_ = false;
    qint64 responseLimit_ = 0;
    QByteArray response_;
    QString installId_;
    QString installName_;
    QString installVersion_;
    QByteArray manifest_;
    QStringList pendingAssets_;
    QMap<QString, QByteArray> assets_;
    quint64 validationGeneration_ = 0;
    QList<QFuture<bool>> pendingValidations_;
};
