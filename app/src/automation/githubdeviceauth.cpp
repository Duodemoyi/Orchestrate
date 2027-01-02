#include "githubdeviceauth.h"
#include "toollibraryhttp.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTimer>
#include <QUrlQuery>
#include <utility>

namespace {
constexpr qint64 DefaultAccessSecs = 8 * 3600, DefaultRefreshSecs = 180LL * 24 * 3600;
constexpr int MaxPollIntervalSecs = 300, MaxPollNetFailures = 5;

QString netFailMsg(const QString &d)
{
    return d.isEmpty() ? QStringLiteral("无法连接 GitHub，请检查网络或系统代理设置后重试。")
                       : QStringLiteral("无法连接 GitHub（%1），请检查网络或系统代理设置后重试。").arg(d);
}

bool isInvalidGrant(const QString &c)
{
    return c == QLatin1String("bad_refresh_token") || c == QLatin1String("invalid_grant")
        || c == QLatin1String("incorrect_client_credentials") || c == QLatin1String("expired_token")
        || c == QLatin1String("access_denied");
}

QByteArray encodeForm(std::initializer_list<std::pair<QString, QString>> items)
{
    QUrlQuery q;
    for (const auto &[k, v] : items) q.addQueryItem(k, v);
    return q.toString(QUrl::FullyEncoded).toUtf8();
}

void applyTokens(const QJsonObject &obj, const QDateTime &now, GitHubCredentials &dst)
{
    dst.accessToken = obj.value("access_token").toString();
    dst.accessExpiresAt = now.addSecs(qMax<qint64>(60, obj.value("expires_in").toInteger(DefaultAccessSecs)));
    if (const QString ref = obj.value("refresh_token").toString(); !ref.isEmpty()) {
        dst.refreshToken = ref;
        dst.refreshExpiresAt = now.addSecs(qMax<qint64>(60, obj.value("refresh_token_expires_in").toInteger(DefaultRefreshSecs)));
    }
}

ToolNet::RequestSpec makeAuthSpec(const QUrl &base, const QString &path, QByteArray body,
                                  const QString &bearer, bool allowLoopback)
{
    ToolNet::RequestSpec s;
    s.url = ToolNet::endpoint(base, path);
    s.body = std::move(body);
    s.bearerToken = bearer;
    s.isPost = bearer.isEmpty();
    s.allowLoopbackHttp = allowLoopback;
    s.scrubResponse = s.isPost;
    return s;
}
} // namespace

GitHubDeviceAuth::GitHubDeviceAuth(const QString &repositorySlug, QObject *parent, QNetworkAccessManager *network,
                                   std::unique_ptr<ToolLibraryCredentialStore> store, const QString &clientId,
                                   const QUrl &authBaseUrl, const QUrl &apiBaseUrl, std::function<QDateTime()> clock)
    : QObject(parent), clientId_(clientId), authBaseUrl_(authBaseUrl), apiBaseUrl_(apiBaseUrl),
      clock_(clock ? std::move(clock) : [] { return QDateTime::currentDateTimeUtc(); }),
      store_(store ? std::move(store) : ToolLibraryCredentialStore::createDefault(repositorySlug)),
      network_(network), pollTimer_(new QTimer(this))
{
    pollTimer_->setSingleShot(true);
    connect(pollTimer_, &QTimer::timeout, this, &GitHubDeviceAuth::pollAccessToken);
}

GitHubDeviceAuth::~GitHubDeviceAuth()
{
    ++authGeneration_;
    pollTimer_->stop();
    ToolNet::closeReply(this, flowReply_, true);
    ToolNet::closeReply(this, refreshReply_, true);
    pendingTokenCallbacks_.clear();
    ToolNet::scrub(deviceCode_);
    scrubInMemoryCredentials();
}

void GitHubDeviceAuth::ensureCredentialsLoaded() const
{
    if (credentialsLoaded_) return;
    credentialsLoaded_ = true;
    GitHubCredentials loaded;
    if (store_ && store_->load(&loaded) == ToolLibraryCredentialStore::LoadResult::Found) credentials_ = std::move(loaded);
}

bool GitHubDeviceAuth::reloadNewerFromStore(const QString &staleRefreshToken)
{
    GitHubCredentials disk;
    if (!store_ || store_->load(&disk) != ToolLibraryCredentialStore::LoadResult::Found) return false;
    if (disk.refreshToken.isEmpty() || disk.refreshToken == staleRefreshToken) return false;
    credentials_ = std::move(disk);
    credentialsDirty_ = false;
    return true;
}

bool GitHubDeviceAuth::isAuthenticated() const
{
    ensureCredentialsLoaded();
    const auto t = now();
    return credentials_.accessTokenUsable(t, 0) || credentials_.canRefresh(t, 0);
}

int GitHubDeviceAuth::remainingCodeSeconds() const
{
    return (flowStage_ == FlowStage::Idle || !deviceExpiresAt_.isValid()) ? 0
        : static_cast<int>(qMax<qint64>(0, now().secsTo(deviceExpiresAt_)));
}

void GitHubDeviceAuth::startDeviceFlow(bool switchAccount)
{
    if (isSigningIn()) return;
    ensureCredentialsLoaded();
    if (clientId_.trimmed().isEmpty()) { emit loginFailed(QStringLiteral("未配置 GitHub App Client ID。")); return; }

    // Abort stale refresh while preserving stored credentials until the new login succeeds.
    const quint64 flowGen = ++authGeneration_;
    if (refreshing_) {
        const QPointer<GitHubDeviceAuth> self(this);
        ToolNet::closeReply(this, refreshReply_, true);
        finishTokenRefresh(false, {}, QStringLiteral("正在重新进行 GitHub 登录。"), false);
        if (!self || flowGen != authGeneration_) return;
    }

    resetDeviceFlowState();
    switchingAccount_ = switchAccount;
    flowStage_ = FlowStage::RequestingCode;
    const bool loopback = ToolNet::isLoopbackHttp(authBaseUrl_);
    ToolNet::send(this, network_, flowReply_,
                  makeAuthSpec(authBaseUrl_, QStringLiteral("/login/device/code"),
                               encodeForm({{QStringLiteral("client_id"), clientId_}}), {}, loopback),
                  [this, flowGen, loopback](const ToolNet::Response &r) {
        if (flowGen != authGeneration_ || flowStage_ != FlowStage::RequestingCode) return;
        if (!r.error.isEmpty()) { failDeviceFlow(netFailMsg(r.error)); return; }
        const auto obj = QJsonDocument::fromJson(r.body).object();
        if (r.status != 200 || obj.isEmpty()) {
            const QString desc = obj.value("error_description").toString();
            failDeviceFlow(!desc.isEmpty() ? desc : QStringLiteral("请求 GitHub 设备码失败（HTTP %1）。").arg(r.status));
            return;
        }
        const QString devCode = obj.value("device_code").toString().trimmed();
        const QString uCode = obj.value("user_code").toString().trimmed();
        const QUrl verifyUri(obj.value("verification_uri").toString().trimmed());
        const int expiresIn = obj.value("expires_in").toInt(900), interval = obj.value("interval").toInt(5);
        if (devCode.isEmpty() || uCode.isEmpty() || uCode.size() > 32 || !ToolNet::allowedUrl(verifyUri, loopback)) {
            failDeviceFlow(QStringLiteral("GitHub 返回的设备授权数据无效。"));
            return;
        }
        deviceCode_ = devCode; userCode_ = uCode; verificationUri_ = verifyUri;
        deviceExpiresAt_ = now().addSecs(qBound(60, expiresIn, 3600));
        pollIntervalSeconds_ = loopback ? qBound(0, interval, 60) : qBound(5, interval, MaxPollIntervalSecs);
        pollNetworkFailures_ = 0;
        flowStage_ = FlowStage::WaitingUser;
        emit deviceFlowStarted(userCode_, verificationUri_, expiresIn);
        scheduleNextPoll();
    });
}

void GitHubDeviceAuth::cancelDeviceFlow()
{
    if (!isSigningIn()) return;
    ++authGeneration_;
    resetDeviceFlowState();
    emit loginCancelled();
}

bool GitHubDeviceAuth::signOut(QString *error)
{
    if (error) error->clear();
    ensureCredentialsLoaded();
    ++authGeneration_;
    const bool wasSigning = isSigningIn(), wasAuth = isAuthenticated();
    resetDeviceFlowState();
    ToolNet::closeReply(this, refreshReply_, true);
    refreshing_ = false;
    auto callbacks = std::exchange(pendingTokenCallbacks_, {});

    QString clearErr;
    const bool cleared = !store_ || store_->clear(&clearErr);
    scrubInMemoryCredentials();
    credentialsDirty_ = false;
    if (network_) network_->clearConnectionCache();

    const QPointer<GitHubDeviceAuth> self(this);
    if (wasSigning && self) emit loginCancelled();
    if (wasAuth && self) emit authenticatedChanged();
    for (auto &cb : callbacks) if (cb) cb(false, {}, QStringLiteral("已退出 GitHub 登录。"), true);
    if (!cleared && error) *error = clearErr;
    return cleared;
}

void GitHubDeviceAuth::acquireToken(const QString &rejectedAccessToken, TokenCallback callback)
{
    if (!callback) return;
    ensureCredentialsLoaded();
    if (rejectedAccessToken.isEmpty() && credentialsDirty_ && store_ && credentials_.hasAnyToken()
        && store_->save(credentials_)) {
        credentialsDirty_ = false;
    }
    const auto t = now();
    auto usableNow = [&] {
        return !refreshing_ && credentials_.accessTokenUsable(t)
            && (rejectedAccessToken.isEmpty() || credentials_.accessToken != rejectedAccessToken);
    };
    if (usableNow()) { callback(true, credentials_.accessToken, {}, false); return; }
    if (!rejectedAccessToken.isEmpty() && credentials_.accessToken == rejectedAccessToken) {
        ToolNet::scrub(credentials_.accessToken);
        credentials_.accessExpiresAt = {};
    }
    if ((!rejectedAccessToken.isEmpty() || !credentials_.canRefresh(t))
        && reloadNewerFromStore(credentials_.refreshToken) && usableNow()) {
        callback(true, credentials_.accessToken, {}, false);
        return;
    }
    if (!credentials_.canRefresh(t)) {
        if (credentials_.hasAnyToken() || !rejectedAccessToken.isEmpty()) clearCredentialsAndStore(credentials_.refreshToken);
        callback(false, {}, rejectedAccessToken.isEmpty()
            ? QStringLiteral("请先登录 GitHub 以访问私有工具库。")
            : QStringLiteral("GitHub 登录状态已失效，请重新登录。"), true);
        return;
    }
    pendingTokenCallbacks_.append(std::move(callback));
    if (!refreshing_) startTokenRefresh();
}

void GitHubDeviceAuth::scheduleNextPoll(int extraBackoffSeconds)
{
    if (flowStage_ != FlowStage::WaitingUser) return;
    if (now() >= deviceExpiresAt_) { failDeviceFlow(QStringLiteral("设备验证码已过期，请重新获取。")); return; }
    const qint64 secs = qBound(qint64(0), static_cast<qint64>(pollIntervalSeconds_) + extraBackoffSeconds, qint64(MaxPollIntervalSecs));
    pollTimer_->start(int(ToolNet::isLoopbackHttp(authBaseUrl_) ? qMax<qint64>(10, secs * 1000) : qMax<qint64>(5000, secs * 1000)));
}

void GitHubDeviceAuth::pollAccessToken()
{
    if (flowStage_ != FlowStage::WaitingUser) return;
    if (now() >= deviceExpiresAt_) { failDeviceFlow(QStringLiteral("设备验证码已过期，请重新获取。")); return; }
    flowStage_ = FlowStage::PollingToken;
    const quint64 flowGen = authGeneration_;
    const bool loopback = ToolNet::isLoopbackHttp(authBaseUrl_);
    ToolNet::send(this, network_, flowReply_,
                  makeAuthSpec(authBaseUrl_, QStringLiteral("/login/oauth/access_token"),
                               encodeForm({{QStringLiteral("client_id"), clientId_},
                                           {QStringLiteral("device_code"), deviceCode_},
                                           {QStringLiteral("grant_type"), QStringLiteral("urn:ietf:params:oauth:grant-type:device_code")}}),
                               {}, loopback),
                  [this, flowGen, loopback](const ToolNet::Response &r) {
        if (flowGen != authGeneration_ || flowStage_ != FlowStage::PollingToken) return;
        if (!r.error.isEmpty() || (r.status >= 500 && r.status <= 599)) {
            if (++pollNetworkFailures_ < MaxPollNetFailures && now() < deviceExpiresAt_) {
                flowStage_ = FlowStage::WaitingUser;
                emit pollWarning(QStringLiteral("网络波动，正在自动重试检查 GitHub 授权状态…"));
                scheduleNextPoll((loopback && pollIntervalSeconds_ == 0) ? 0 : pollNetworkFailures_ * 2);
                return;
            }
            failDeviceFlow(r.error.isEmpty()
                ? QStringLiteral("GitHub 授权服务暂时不可用（HTTP %1），请稍后重试。").arg(r.status) : netFailMsg(r.error));
            return;
        }
        pollNetworkFailures_ = 0;
        const auto obj = QJsonDocument::fromJson(r.body).object();
        if (r.status != 200 || obj.isEmpty()) { failDeviceFlow(QStringLiteral("GitHub 授权状态检查失败（HTTP %1）。").arg(r.status)); return; }
        const QString err = obj.value("error").toString();
        if (err == QLatin1String("authorization_pending") || err == QLatin1String("slow_down")) {
            if (err == QLatin1String("slow_down")) {
                const int adv = obj.value("interval").toInt(0);
                pollIntervalSeconds_ = loopback ? qBound(0, adv, 60) : qBound(5, qMax(pollIntervalSeconds_ + 5, adv), MaxPollIntervalSecs);
            }
            flowStage_ = FlowStage::WaitingUser;
            scheduleNextPoll();
            return;
        }
        if (!err.isEmpty()) {
            const QString desc = obj.value("error_description").toString();
            failDeviceFlow(err == QLatin1String("expired_token") ? QStringLiteral("设备验证码已过期，请重新获取。")
                : err == QLatin1String("access_denied") ? QStringLiteral("已在浏览器取消 GitHub 授权。")
                : !desc.isEmpty() ? desc : QStringLiteral("GitHub 授权失败：%1").arg(err));
            return;
        }
        if (obj.value("access_token").toString().isEmpty()) { failDeviceFlow(QStringLiteral("GitHub 未返回有效的访问令牌。")); return; }
        GitHubCredentials pending;
        applyTokens(obj, now(), pending);
        fetchUserAndComplete(std::move(pending), flowGen);
    });
}

void GitHubDeviceAuth::fetchUserAndComplete(GitHubCredentials pending, quint64 flowGen)
{
    flowStage_ = FlowStage::FetchingUser;
    ToolNet::send(this, network_, flowReply_,
                  makeAuthSpec(apiBaseUrl_, QStringLiteral("/user"), {}, pending.accessToken, ToolNet::isLoopbackHttp(apiBaseUrl_)),
                  [this, flowGen, pending = std::move(pending)](const ToolNet::Response &r) mutable {
        if (flowGen != authGeneration_ || flowStage_ != FlowStage::FetchingUser) {
            ToolNet::scrub(pending.accessToken); ToolNet::scrub(pending.refreshToken);
            return;
        }
        if (r.error.isEmpty() && r.status == 200) {
            const QString login = QJsonDocument::fromJson(r.body).object().value("login").toString().trimmed();
            if (!login.isEmpty() && login.size() <= 64) pending.login = login;
        }
        QString saveErr;
        if (store_ && !store_->save(pending, &saveErr)) {
            ToolNet::scrub(pending.accessToken); ToolNet::scrub(pending.refreshToken);
            failDeviceFlow(saveErr.isEmpty() ? QStringLiteral("无法保存 GitHub 登录凭据。") : saveErr);
            return;
        }
        const quint64 committedGen = ++authGeneration_;
        scrubInMemoryCredentials();
        credentials_ = std::move(pending);
        credentialsLoaded_ = true;
        credentialsDirty_ = false;
        const QString loginCopy = credentials_.login;
        resetDeviceFlowState();
        if (network_) network_->clearConnectionCache();

        const QPointer<GitHubDeviceAuth> self(this);
        emit authenticatedChanged();
        if (self && authGeneration_ == committedGen) emit loginSucceeded(loginCopy);
    });
}

void GitHubDeviceAuth::failDeviceFlow(const QString &error) { resetDeviceFlowState(); emit loginFailed(error); }

void GitHubDeviceAuth::resetDeviceFlowState()
{
    pollTimer_->stop();
    ToolNet::closeReply(this, flowReply_, true);
    flowStage_ = FlowStage::Idle;
    switchingAccount_ = false;
    ToolNet::scrub(deviceCode_);
    userCode_.clear(); verificationUri_.clear(); deviceExpiresAt_ = {}; pollNetworkFailures_ = 0;
}

void GitHubDeviceAuth::startTokenRefresh()
{
    refreshing_ = true;
    const quint64 gen = authGeneration_;
    QString usedRefresh = credentials_.refreshToken;
    ToolNet::send(this, network_, refreshReply_,
                  makeAuthSpec(authBaseUrl_, QStringLiteral("/login/oauth/access_token"),
                               encodeForm({{QStringLiteral("client_id"), clientId_},
                                           {QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
                                           {QStringLiteral("refresh_token"), usedRefresh}}),
                               {}, ToolNet::isLoopbackHttp(authBaseUrl_)),
                  [this, gen, usedRefresh = std::move(usedRefresh)](const ToolNet::Response &r) mutable {
        const auto scrubUsed = qScopeGuard([&] { ToolNet::scrub(usedRefresh); });
        if (gen != authGeneration_ || !refreshing_) return;
        if (!r.error.isEmpty()) { finishTokenRefresh(false, {}, netFailMsg(r.error), false); return; }
        const auto obj = QJsonDocument::fromJson(r.body).object();
        const QString err = obj.value("error").toString();
        if (r.status == 400 || r.status == 401 || isInvalidGrant(err)) {
            if (reloadNewerFromStore(usedRefresh)) {
                if (credentials_.accessTokenUsable(now())) finishTokenRefresh(true, credentials_.accessToken, {}, false);
                else finishTokenRefresh(false, {}, QStringLiteral("登录凭据已在另一窗口更新，请重试当前操作。"), false);
                return;
            }
            refreshing_ = false;
            auto callbacks = std::exchange(pendingTokenCallbacks_, {});
            clearCredentialsAndStore(usedRefresh);
            for (auto &cb : callbacks) if (cb) cb(false, {}, QStringLiteral("GitHub 登录凭据已过期或失效，请重新登录。"), true);
            return;
        }
        if (r.status != 200 || obj.isEmpty()) {
            finishTokenRefresh(false, {}, QStringLiteral("刷新 GitHub 登录凭据失败（HTTP %1）。").arg(r.status), false);
            return;
        }
        if (obj.value("access_token").toString().isEmpty()) {
            finishTokenRefresh(false, {}, !err.isEmpty()
                ? QStringLiteral("GitHub 暂无法刷新登录凭据（%1），请稍后重试。").arg(err)
                : QStringLiteral("GitHub 刷新响应无效，请稍后重试。"), false);
            return;
        }
        GitHubCredentials updated = credentials_;
        applyTokens(obj, now(), updated);
        const bool saved = !store_ || store_->save(updated);
        scrubInMemoryCredentials();
        credentials_ = std::move(updated);
        credentialsDirty_ = !saved;
        finishTokenRefresh(true, credentials_.accessToken, {}, false);
    });
}

void GitHubDeviceAuth::finishTokenRefresh(bool ok, const QString &accessToken, const QString &error, bool authInvalid)
{
    refreshing_ = false;
    auto callbacks = std::exchange(pendingTokenCallbacks_, {});
    for (auto &cb : callbacks) if (cb) cb(ok, accessToken, error, authInvalid);
}

void GitHubDeviceAuth::scrubInMemoryCredentials()
{
    ToolNet::scrub(credentials_.accessToken);
    ToolNet::scrub(credentials_.refreshToken);
    credentials_.login.clear(); credentials_.accessExpiresAt = {}; credentials_.refreshExpiresAt = {};
}

void GitHubDeviceAuth::clearCredentialsAndStore(const QString &failedRefreshToken)
{
    if (reloadNewerFromStore(failedRefreshToken)) return;
    ++authGeneration_;
    const bool wasAuth = isAuthenticated();
    if (store_) store_->clear();
    scrubInMemoryCredentials();
    credentialsDirty_ = false;
    if (wasAuth) emit authenticatedChanged();
}
