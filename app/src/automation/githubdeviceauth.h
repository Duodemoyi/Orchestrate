#pragma once

#include "toollibrarycredentials.h"

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <functional>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

class GitHubDeviceAuth final : public QObject
{
    Q_OBJECT
public:
    using TokenCallback = std::function<void(bool ok, const QString &accessToken, const QString &error, bool authInvalid)>;

    static QString defaultClientId() { return QStringLiteral("Iv23li0aVLrzOQ5dMb70"); }
    static QUrl defaultAuthBaseUrl() { return QUrl(QStringLiteral("https://github.com")); }
    static QUrl defaultApiBaseUrl() { return QUrl(QStringLiteral("https://api.github.com")); }

    explicit GitHubDeviceAuth(const QString &repositorySlug, QObject *parent = nullptr,
                              QNetworkAccessManager *network = nullptr,
                              std::unique_ptr<ToolLibraryCredentialStore> store = nullptr,
                              const QString &clientId = defaultClientId(),
                              const QUrl &authBaseUrl = defaultAuthBaseUrl(),
                              const QUrl &apiBaseUrl = defaultApiBaseUrl(),
                              std::function<QDateTime()> clock = {});
    ~GitHubDeviceAuth() override;

    bool isAuthenticated() const;
    QString accountLogin() const { ensureCredentialsLoaded(); return credentials_.login; }
    bool isSigningIn() const { return flowStage_ != FlowStage::Idle; }
    bool isRefreshing() const { return refreshing_; }
    bool isSwitchingAccount() const { return switchingAccount_; }
    QString pendingUserCode() const { return userCode_; }
    QUrl pendingVerificationUri() const { return verificationUri_; }
    int remainingCodeSeconds() const;

    void startDeviceFlow(bool switchAccount = false);
    void cancelDeviceFlow();
    bool signOut(QString *error = nullptr);
    void ensureValidToken(TokenCallback callback) { acquireToken({}, std::move(callback)); }
    void invalidateAndRefresh(const QString &failedAccessToken, TokenCallback callback) { acquireToken(failedAccessToken, std::move(callback)); }

signals:
    void authenticatedChanged();
    void deviceFlowStarted(const QString &userCode, const QUrl &verificationUri, int expiresInSeconds);
    void pollWarning(const QString &message);
    void loginSucceeded(const QString &login);
    void loginFailed(const QString &error);
    void loginCancelled();

private:
    enum class FlowStage { Idle, RequestingCode, WaitingUser, PollingToken, FetchingUser };

    QDateTime now() const { return clock_().toUTC(); }
    void ensureCredentialsLoaded() const;
    bool reloadNewerFromStore(const QString &staleRefreshToken);
    void acquireToken(const QString &rejectedAccessToken, TokenCallback callback);
    void scheduleNextPoll(int extraBackoffSeconds = 0);
    void pollAccessToken();
    void fetchUserAndComplete(GitHubCredentials pending, quint64 flowGen);
    void failDeviceFlow(const QString &error);
    void resetDeviceFlowState();
    void startTokenRefresh();
    void finishTokenRefresh(bool ok, const QString &accessToken, const QString &error, bool authInvalid);
    void scrubInMemoryCredentials();
    void clearCredentialsAndStore(const QString &failedRefreshToken);

    QString clientId_;
    QUrl authBaseUrl_, apiBaseUrl_;
    std::function<QDateTime()> clock_;
    std::unique_ptr<ToolLibraryCredentialStore> store_;
    QPointer<QNetworkAccessManager> network_;
    mutable bool credentialsLoaded_ = false;
    mutable GitHubCredentials credentials_;
    bool credentialsDirty_ = false, switchingAccount_ = false, refreshing_ = false;
    quint64 authGeneration_ = 0;
    FlowStage flowStage_ = FlowStage::Idle;
    QPointer<QNetworkReply> flowReply_, refreshReply_;
    QTimer *pollTimer_ = nullptr;
    QString deviceCode_, userCode_;
    QUrl verificationUri_;
    QDateTime deviceExpiresAt_;
    int pollIntervalSeconds_ = 5, pollNetworkFailures_ = 0;
    QList<TokenCallback> pendingTokenCallbacks_;
};
