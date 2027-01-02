#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <memory>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ToolNet {

inline void scrub(QByteArray &b)
{
    if (b.isEmpty()) return;
#ifdef Q_OS_WIN
    SecureZeroMemory(b.data(), static_cast<SIZE_T>(b.size()));
#else
    volatile char *p = b.data();
    for (qsizetype i = 0; i < b.size(); ++i) p[i] = 0;
#endif
    b.clear();
}

inline void scrub(QString &s)
{
    if (s.isEmpty()) return;
#ifdef Q_OS_WIN
    SecureZeroMemory(s.data(), static_cast<SIZE_T>(s.size()) * sizeof(QChar));
#else
    auto *p = reinterpret_cast<volatile ushort *>(s.data());
    for (qsizetype i = 0; i < s.size(); ++i) p[i] = 0;
#endif
    s.clear();
}

inline bool isLoopbackHost(const QUrl &u)
{
    return u.host().compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 || QHostAddress(u.host()).isLoopback();
}

inline bool isLoopbackHttp(const QUrl &u) { return u.scheme() == QLatin1String("http") && isLoopbackHost(u); }

inline bool allowedUrl(const QUrl &u, bool allowLoopbackHttp)
{
    if (!u.isValid() || u.host().isEmpty() || !u.userInfo().isEmpty() || u.hasFragment()) return false;
    return u.scheme() == QLatin1String("https") ? (allowLoopbackHttp || !isLoopbackHost(u))
                                                : (allowLoopbackHttp && isLoopbackHttp(u));
}

inline QUrl endpoint(QUrl base, const QString &path, const QString &query = {})
{
    QString p = base.path();
    while (p.endsWith(u'/')) p.chop(1);
    base.setPath(p + path);
    base.setQuery(query);
    base.setFragment({});
    return base;
}

inline bool isRedirect(int s) { return s == 301 || s == 302 || s == 303 || s == 307 || s == 308; }

inline QString sanitizeError(QNetworkReply::NetworkError code)
{
    switch (code) {
    case QNetworkReply::TimeoutError: return QStringLiteral("连接超时");
    case QNetworkReply::HostNotFoundError: return QStringLiteral("无法解析服务器域名");
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::RemoteHostClosedError: return QStringLiteral("连接被拒绝或中断");
    case QNetworkReply::SslHandshakeFailedError: return QStringLiteral("TLS 安全连接握手失败");
    case QNetworkReply::ProxyConnectionRefusedError:
    case QNetworkReply::ProxyConnectionClosedError:
    case QNetworkReply::ProxyNotFoundError:
    case QNetworkReply::ProxyTimeoutError:
    case QNetworkReply::ProxyAuthenticationRequiredError: return QStringLiteral("系统代理连接失败");
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError: return QStringLiteral("网络暂时不可用");
    default: return QStringLiteral("网络连接异常");
    }
}

inline void closeReply(QObject *owner, QPointer<QNetworkReply> &slot, bool abort)
{
    if (auto *reply = slot.data()) {
        slot.clear();
        QObject::disconnect(reply, nullptr, owner, nullptr);
        if (abort && !reply->isFinished()) reply->abort();
        reply->deleteLater();
    }
}

struct RequestSpec {
    QUrl url;
    QByteArray body;
    QString bearerToken;
    QByteArray accept = "application/json";
    bool isPost = false, allowLoopbackHttp = false, scrubResponse = false;
    qint64 okLimit = 64 * 1024, errLimit = 64 * 1024;
    int idleTimeoutMs = 15000, totalTimeoutMs = 45000;
};

struct Response {
    int status = 0;
    QByteArray body;
    QUrl redirectTarget;
    QString rateRemaining, error;
};

inline void send(QObject *owner, QPointer<QNetworkAccessManager> &network, QPointer<QNetworkReply> &slot,
                 RequestSpec spec, std::function<void(const Response &)> done,
                 std::function<void(qint64, qint64)> progress = {})
{
    if (!allowedUrl(spec.url, spec.allowLoopbackHttp)) {
        scrub(spec.body);
        scrub(spec.bearerToken);
        if (done) done({0, {}, {}, {}, QStringLiteral("接口地址不安全或无效")});
        return;
    }
    closeReply(owner, slot, true);
    if (!network) network = new QNetworkAccessManager(owner);

    QNetworkRequest req(spec.url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Orchestrate/") + QCoreApplication::applicationVersion());
    req.setRawHeader("Accept", spec.accept);
    if (spec.isPost) req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    if (!spec.bearerToken.isEmpty()) {
        QByteArray auth = "Bearer " + spec.bearerToken.toUtf8();
        req.setRawHeader("Authorization", auth);
        scrub(auth);
        scrub(spec.bearerToken);
        req.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    }
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::AutoDeleteReplyOnFinishAttribute, false);

    QNetworkReply *reply = spec.isPost ? network->post(req, spec.body) : network->get(req);
    scrub(spec.body);
    slot = reply;
    reply->setReadBufferSize(spec.okLimit > 256 * 1024 ? 128 * 1024 : 32 * 1024);

    struct State {
        QByteArray buf;
        bool timedOut = false, oversized = false;
        std::function<void(const Response &)> done;
        std::function<void(qint64, qint64)> progress;
    };
    auto st = std::make_shared<State>();
    st->done = std::move(done);
    st->progress = std::move(progress);

    auto *idle = new QTimer(reply), *total = new QTimer(reply);
    for (auto *t : {idle, total}) {
        t->setSingleShot(true);
        QObject::connect(t, &QTimer::timeout, reply, [reply, st] { st->timedOut = true; reply->abort(); });
    }

    auto readBounded = [reply, st, okLim = spec.okLimit, errLim = spec.errLimit](int status) {
        const qint64 lim = (status == 0 || status == 200) ? okLim : errLim;
        if (reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > lim) return st->oversized = true;
        if (const qint64 avail = reply->bytesAvailable(); avail > 0) {
            const qint64 allow = lim - st->buf.size() + 1;
            if (allow > 0) st->buf.append(reply->read(qMin(avail, allow)));
        }
        return st->oversized = (st->buf.size() > lim);
    };
    auto drain = [reply, st, idle, readBounded, idleMs = spec.idleTimeoutMs, okLim = spec.okLimit] {
        const int s = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->bytesAvailable() > 0 && idle->isActive()) idle->start(idleMs);
        if (isRedirect(s)) { if (reply->bytesAvailable() > 0) (void)reply->read(qMin<qint64>(reply->bytesAvailable(), 8192)); return; }
        if (readBounded(s)) { reply->abort(); return; }
        if (st->progress && s == 200) {
            const qint64 decl = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
            st->progress(st->buf.size(), decl > 0 ? decl : okLim);
        }
    };
    QObject::connect(reply, &QNetworkReply::metaDataChanged, reply, drain);
    QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
    QObject::connect(reply, &QNetworkReply::finished, owner,
                     [owner, reply, &slot, st, idle, total, readBounded, scrubResp = spec.scrubResponse] {
        if (slot != reply) return;
        idle->stop(); total->stop();
        const int s = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!st->oversized && !st->timedOut && !isRedirect(s)) readBounded(s);
        const QUrl locAttr = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        const QUrl rawLoc = locAttr.isValid() ? locAttr : QUrl(QString::fromUtf8(reply->rawHeader("Location")));
        Response r{s, {}, rawLoc.isValid() ? reply->url().resolved(rawLoc) : QUrl(),
                   QString::fromLatin1(reply->rawHeader("X-RateLimit-Remaining")), {}};
        const auto netErr = reply->error();
        closeReply(owner, slot, false);
        auto cb = std::exchange(st->done, {});
        if (!cb) { scrub(st->buf); return; }
        if (st->timedOut) r.error = QStringLiteral("连接超时");
        else if (st->oversized) r.error = QStringLiteral("服务器响应超出大小限制");
        else if (s == 0 && netErr != QNetworkReply::NoError) r.error = sanitizeError(netErr);
        else r.body = std::exchange(st->buf, {});
        scrub(st->buf);
        cb(r);
        if (scrubResp) scrub(r.body);
    });
    QObject::connect(reply, &QObject::destroyed, owner, [&slot, reply, st] {
        if (slot != reply) return;
        slot.clear();
        scrub(st->buf);
        if (auto cb = std::exchange(st->done, {})) cb({0, {}, {}, {}, QStringLiteral("网络连接已关闭")});
    });
    idle->start(spec.idleTimeoutMs);
    total->start(spec.totalTimeoutMs);
    if (reply->isFinished()) {
        QMetaObject::invokeMethod(owner, [r = QPointer<QNetworkReply>(reply)] { if (r) emit r->finished(); }, Qt::QueuedConnection);
    }
}

} // namespace ToolNet
