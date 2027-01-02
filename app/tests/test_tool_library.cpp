#include "automation/automationservice.h"
#ifndef Q_MOC_RUN
#include "automation/discoverydialog.h"
#endif
#include "automation/githubdeviceauth.h"
#include "automation/toollibrary.h"
#include "automation/toollibrarycredentials.h"
#include "automation/toollibrarywidget.h"
#include "automation/toolpackagearchive.h"
#include "data/appdatabase.h"
#include "pages/automationpage.h"
#include "test_support.h"
#include "ui/skinlibrary.h"
#include "ui/theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <QtEndian>
#include <QtTest>
#include <zlib.h>
#include <cstring>
#include <functional>

namespace {

struct ZipEntrySpec {
    QString name;
    QByteArray data;
    bool deflate = true;
    quint32 externalAttr = (0100644U << 16);
    quint16 flags = 0;
    bool corruptCrc = false;
};

QByteArray deflateRaw(const QByteArray &plain)
{
    z_stream strm{};
    if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    QByteArray out(static_cast<qsizetype>(deflateBound(&strm, static_cast<uLong>(plain.size()))), Qt::Uninitialized);
    strm.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(plain.constData()));
    strm.avail_in = static_cast<uInt>(plain.size());
    strm.next_out = reinterpret_cast<Bytef *>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&strm, Z_FINISH);
    const auto produced = static_cast<qsizetype>(strm.total_out);
    deflateEnd(&strm);
    if (rc != Z_STREAM_END) return {};
    out.resize(produced);
    return out;
}

template <typename T>
void appendLe(QByteArray &out, T v)
{
    char buf[sizeof(T)];
    qToLittleEndian(v, reinterpret_cast<uchar *>(buf));
    out.append(buf, sizeof(T));
}

QByteArray buildZip(const QList<ZipEntrySpec> &entries)
{
    QByteArray archive, central;
    for (const auto &e : entries) {
        const QByteArray name = e.name.toUtf8();
        const QByteArray payload = e.deflate ? deflateRaw(e.data) : e.data;
        const quint16 method = e.deflate ? 8 : 0;
        uLong crc = e.data.isEmpty() ? crc32(0L, Z_NULL, 0)
            : crc32(crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef *>(e.data.constData()), static_cast<uInt>(e.data.size()));
        if (e.corruptCrc) crc ^= 0x12345678U;
        const quint32 locOff = static_cast<quint32>(archive.size());

        appendLe<quint32>(archive, 0x04034b50U); appendLe<quint16>(archive, 20); appendLe<quint16>(archive, e.flags);
        appendLe<quint16>(archive, method); appendLe<quint16>(archive, 0); appendLe<quint16>(archive, 0);
        appendLe<quint32>(archive, static_cast<quint32>(crc)); appendLe<quint32>(archive, static_cast<quint32>(payload.size()));
        appendLe<quint32>(archive, static_cast<quint32>(e.data.size())); appendLe<quint16>(archive, static_cast<quint16>(name.size()));
        appendLe<quint16>(archive, 0); archive.append(name); archive.append(payload);

        appendLe<quint32>(central, 0x02014b50U); appendLe<quint16>(central, (3 << 8) | 20); appendLe<quint16>(central, 20);
        appendLe<quint16>(central, e.flags); appendLe<quint16>(central, method); appendLe<quint16>(central, 0); appendLe<quint16>(central, 0);
        appendLe<quint32>(central, static_cast<quint32>(crc)); appendLe<quint32>(central, static_cast<quint32>(payload.size()));
        appendLe<quint32>(central, static_cast<quint32>(e.data.size())); appendLe<quint16>(central, static_cast<quint16>(name.size()));
        appendLe<quint16>(central, 0); appendLe<quint16>(central, 0); appendLe<quint16>(central, 0); appendLe<quint16>(central, 0);
        appendLe<quint32>(central, e.externalAttr); appendLe<quint32>(central, locOff); central.append(name);
    }
    const quint32 cdOff = static_cast<quint32>(archive.size()), cdSize = static_cast<quint32>(central.size());
    archive.append(central);
    appendLe<quint32>(archive, 0x06054b50U); appendLe<quint16>(archive, 0); appendLe<quint16>(archive, 0);
    appendLe<quint16>(archive, static_cast<quint16>(entries.size())); appendLe<quint16>(archive, static_cast<quint16>(entries.size()));
    appendLe<quint32>(archive, cdSize); appendLe<quint32>(archive, cdOff); appendLe<quint16>(archive, 0);
    return archive;
}

QByteArray jsonBytes(const QJsonObject &obj) { return QJsonDocument(obj).toJson(QJsonDocument::Compact); }

QByteArray buildToolZip(const QString &id, const QString &name, const QString &version,
                        const QString &summary = QStringLiteral("示例私有工具"),
                        const QString &group = QStringLiteral("系统工具"),
                        const QString &requirements = QStringLiteral("Windows 10/11"))
{
    const QJsonObject pkg{{"schemaVersion", 1}, {"id", id}, {"version", version}, {"summary", summary},
                          {"author", "Duodemoyi"}, {"manifest", "orchestrate-tool.json"}, {"requirements", requirements}};
    const QJsonObject manifest{
        {"schema", "orchestrate-tool/v1"}, {"id", id}, {"name", name}, {"description", summary},
        {"group", group}, {"target_type", "windows-local"}, {"state_path", "state/current.json"},
        {"commands", QJsonArray{QJsonObject{{"id", "run"}, {"name", QStringLiteral("执行 v%1").arg(version)},
                                            {"description", QStringLiteral("测试命令")}, {"executable", "powershell.exe"},
                                            {"arguments", QJsonArray{"-File", "run.ps1"}}}}}
    };
    return buildZip({{id + "/package.json", jsonBytes(pkg), true},
                     {id + "/orchestrate-tool.json", jsonBytes(manifest), true},
                     {id + "/run.ps1", "Write-Output 'ok v" + version.toUtf8() + "'\n", false}});
}

QJsonObject catalogItem(const QString &id, const QString &name, const QString &ver, const QByteArray &zip,
                        qint64 assetId, const QString &summary = QStringLiteral("示例私有工具"),
                        const QString &req = QStringLiteral("Windows 10/11"))
{
    return {{"id", id}, {"name", name}, {"version", ver}, {"summary", summary}, {"group", QStringLiteral("系统工具")},
            {"target_type", "windows-local"}, {"author", "Duodemoyi"}, {"manifest", "orchestrate-tool.json"},
            {"requirements", req}, {"release_tag", QStringLiteral("tool-%1-v%2").arg(id, ver)}, {"asset_id", assetId},
            {"asset_name", QStringLiteral("%1-v%2.zip").arg(id, ver)}, {"size", zip.size()},
            {"sha256", QString::fromLatin1(QCryptographicHash::hash(zip, QCryptographicHash::Sha256).toHex()).toLower()}};
}

QByteArray deviceCodeJson(const QString &dev, const QString &user, int interval = 0)
{
    return jsonBytes({{"device_code", dev}, {"user_code", user}, {"verification_uri", "http://127.0.0.1/login/device"},
                      {"expires_in", 900}, {"interval", interval}});
}

QByteArray tokenJson(const QString &access, const QString &refresh)
{
    return jsonBytes({{"access_token", access}, {"expires_in", 28800},
                      {"refresh_token", refresh}, {"refresh_token_expires_in", 15897600}});
}

class MemoryStore final : public ToolLibraryCredentialStore {
public:
    struct Shared { bool hasValue = false; GitHubCredentials creds; int saveCount = 0, clearCount = 0; };
    explicit MemoryStore(std::shared_ptr<Shared> s) : s_(std::move(s)) {}
    LoadResult load(GitHubCredentials *c, QString *e) const override
    {
        if (e) e->clear();
        if (!s_->hasValue) return LoadResult::NotFound;
        if (c) *c = s_->creds;
        return LoadResult::Found;
    }
    bool save(const GitHubCredentials &c, QString *e) override
    {
        if (e) e->clear();
        s_->creds = c; s_->hasValue = true; ++s_->saveCount;
        return true;
    }
    bool clear(QString *e) override
    {
        if (e) e->clear();
        s_->creds = {}; s_->hasValue = false; ++s_->clearCount;
        return true;
    }
private:
    std::shared_ptr<Shared> s_;
};

std::shared_ptr<MemoryStore::Shared> makeAuthedStore(const QString &login = QStringLiteral("Duodemoyi"),
                                                     const QString &token = QStringLiteral("ghu_live_token"))
{
    auto s = std::make_shared<MemoryStore::Shared>();
    s->hasValue = true;
    s->creds = {login, token, QDateTime::currentDateTimeUtc().addSecs(3600),
                QStringLiteral("ghr_live_refresh"), QDateTime::currentDateTimeUtc().addDays(30)};
    return s;
}

struct MockHttpResponse {
    int status = 200;
    QByteArray body;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    QHash<QByteArray, QByteArray> headers;
    MockHttpResponse(int s = 200, QByteArray b = {}, QNetworkReply::NetworkError e = QNetworkReply::NoError,
                     QHash<QByteArray, QByteArray> h = {})
        : status(s), body(std::move(b)), error(e), headers(std::move(h)) {}
};
struct RecordedRequest { QNetworkAccessManager::Operation op; QUrl url; QByteArray body; QHash<QByteArray, QByteArray> headers; };

class MockReply final : public QNetworkReply {
public:
    MockReply(const QNetworkRequest &req, const MockHttpResponse &resp, QObject *parent) : QNetworkReply(parent), resp_(resp)
    {
        setRequest(req); setUrl(req.url()); setAttribute(QNetworkRequest::HttpStatusCodeAttribute, resp_.status);
        for (auto it = resp_.headers.cbegin(); it != resp_.headers.cend(); ++it) {
            setRawHeader(it.key(), it.value());
            if (it.key().compare("Location", Qt::CaseInsensitive) == 0)
                setAttribute(QNetworkRequest::RedirectionTargetAttribute, QUrl(QString::fromUtf8(it.value())));
        }
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(0, this, [this] {
            if (isFinished()) return;
            emit metaDataChanged();
            if (isFinished()) return;
            ready_ = true;
            if (!resp_.body.isEmpty()) emit readyRead();
            if (!isFinished()) finishNow(resp_.error);
        });
    }
    void abort() override { if (!isFinished()) finishNow(OperationCanceledError); }
    qint64 bytesAvailable() const override { return (ready_ ? resp_.body.size() - pos_ : 0) + QIODevice::bytesAvailable(); }
protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 n = ready_ ? qMin<qint64>(maxSize, resp_.body.size() - pos_) : 0;
        if (n <= 0) return isFinished() ? -1 : 0;
        std::memcpy(data, resp_.body.constData() + pos_, static_cast<size_t>(n));
        pos_ += n;
        return n;
    }
private:
    void finishNow(NetworkError err) { if (err != NoError) setError(err, QStringLiteral("模拟网络错误")); setFinished(true); emit finished(); }
    MockHttpResponse resp_; bool ready_ = false; qint64 pos_ = 0;
};

class MockNetwork final : public QNetworkAccessManager {
public:
    std::function<MockHttpResponse(const RecordedRequest &)> handler;
    QList<RecordedRequest> requests;
protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &req, QIODevice *out) override
    {
        RecordedRequest rec{op, req.url(), out ? out->readAll() : QByteArray{}, {}};
        for (const auto &h : req.rawHeaderList()) rec.headers.insert(h.toLower(), req.rawHeader(h));
        requests.append(rec);
        return new MockReply(req, handler ? handler(rec)
            : MockHttpResponse{404, R"({"message":"Not Found"})", QNetworkReply::ContentNotFoundError, {}}, this);
    }
};

const QUrl Loopback(QStringLiteral("http://127.0.0.1"));

void clickCell(QTreeWidget *list, QTreeWidgetItem *row, int col)
{
    list->setCurrentItem(row);
    const QRect r = list->visualItemRect(row);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(list->columnViewportPosition(col) + list->columnWidth(col) / 2, r.center().y()));
}

bool withModal(QObject *parent, const QString &objName, std::function<void(QWidget *)> handle, std::function<void()> trigger)
{
    bool handled = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, parent, [&] {
        if (auto *m = QApplication::activeModalWidget(); m && m->objectName() == objName) {
            handled = true; timer.stop(); handle(m);
        }
    });
    timer.start(15);
    trigger();
    return QTest::qWaitFor([&] { return handled; }, 4000);
}

} // namespace

class ToolLibraryTest : public QObject
{
    Q_OBJECT

    static ToolLibraryWidget::Callbacks makePageCallbacks(AppDatabase &db, AutomationPage &page)
    {
        ToolLibraryWidget::Callbacks cbs;
        cbs.isRegistered = [&](const QString &id) {
            for (const auto &t : db.automationTools(0))
                if (t.targetType == QLatin1String("windows-local") && t.externalId == id) return true;
            return false;
        };
        cbs.installPrepared = [&](const PreparedToolPackage &p, int g, QString *e) { return page.installLibraryPackage(p, g, e); };
        cbs.registerInstalled = [&](const InstalledLibraryTool &i, int g, QString *e) { return page.registerLocalLibraryTool(i, g, e); };
        cbs.uninstallTool = [&](const QString &id, const QString &n, bool s, QString *e) { return page.uninstallLibraryTool(id, n, s, e); };
        return cbs;
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
            const QDir fonts(QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("Fonts")));
            for (const auto &name : {QStringLiteral("msyh.ttc"), QStringLiteral("msyhbd.ttc"),
                                     QStringLiteral("segoeui.ttf"), QStringLiteral("consola.ttf")})
                QFontDatabase::addApplicationFont(fonts.filePath(name));
            qApp->setFont(QFont(QStringLiteral("Microsoft YaHei"), 9));
        }
#endif
        UiTheme::install(*qApp);
        qApp->setOrganizationName(QStringLiteral("OrchestrateToolLib-%1").arg(QUuid::createUuid().toString(QUuid::Id128)));
        qApp->setApplicationName(QStringLiteral("OrchestrateToolLibTests"));
        qApp->setApplicationVersion(QStringLiteral("1.7.0"));
    }

    void deviceFlowAndSingleFlightSilentRefresh()
    {
        auto store = std::make_shared<MemoryStore::Shared>();
        QDateTime now(QDate(2027, 1, 2), QTime(12, 0, 0), QTimeZone::utc());
        MockNetwork net;
        int polls = 0, refreshes = 0;
        net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
            if (req.url.path() == "/login/device/code") return {200, deviceCodeJson("dev-1", "ABCD-1234", 0)};
            if (req.url.path() == "/login/oauth/access_token") {
                if (req.body.contains("grant_type=refresh_token")) {
                    ++refreshes;
                    return {200, tokenJson(QStringLiteral("ghu_rotated_%1").arg(refreshes), QStringLiteral("ghr_rotated_%1").arg(refreshes))};
                }
                if (++polls == 1) return {200, R"({"error":"authorization_pending"})"};
                if (polls == 2) return {200, R"({"error":"slow_down","interval":0})"};
                return {200, tokenJson("ghu_initial", "ghr_initial")};
            }
            if (req.url.path() == "/user") { Q_ASSERT(req.headers.value("authorization") == "Bearer ghu_initial"); return {200, R"({"login":"Duodemoyi"})"}; }
            return {404, {}, QNetworkReply::ContentNotFoundError, {}};
        };

        GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store),
                              QStringLiteral("Iv23liTest"), Loopback, Loopback, [&] { return now; });
        QVERIFY(!auth.isAuthenticated());
        QSignalSpy started(&auth, &GitHubDeviceAuth::deviceFlowStarted), okSpy(&auth, &GitHubDeviceAuth::loginSucceeded);
        auth.startDeviceFlow();
        QTRY_COMPARE(started.count(), 1); QCOMPARE(started.first().at(0).toString(), QStringLiteral("ABCD-1234"));
        QTRY_COMPARE(okSpy.count(), 1); QCOMPARE(auth.accountLogin(), QStringLiteral("Duodemoyi"));
        QCOMPARE(polls, 3); QCOMPARE(store->saveCount, 1);

        // Single-flight silent refresh: 2 concurrent callers -> 1 refresh POST.
        now = now.addSecs(28700);
        QStringList got;
        for (int i = 0; i < 2; ++i) auth.ensureValidToken([&](bool ok, const QString &tok, const QString &, bool) { if (ok) got << tok; });
        QTRY_COMPARE(got.size(), 2); QCOMPARE(refreshes, 1);
        QCOMPARE(got, QStringList({"ghu_rotated_1", "ghu_rotated_1"}));
        QCOMPARE(store->creds.refreshToken, QStringLiteral("ghr_rotated_1"));

        // Transient network error preserves stored credentials; revoked refresh token clears them.
        now = now.addSecs(28700);
        net.handler = [](const RecordedRequest &) { return MockHttpResponse{0, {}, QNetworkReply::TemporaryNetworkFailureError, {}}; };
        bool ok = true, invalid = true, done = false;
        auth.ensureValidToken([&](bool a, const QString &, const QString &, bool b) { ok = a; invalid = b; done = true; });
        QTRY_VERIFY(done); QVERIFY(!ok && !invalid && store->hasValue);

        net.handler = [](const RecordedRequest &) { return MockHttpResponse{200, R"({"error":"bad_refresh_token"})"}; };
        done = false;
        auth.ensureValidToken([&](bool a, const QString &, const QString &, bool b) { ok = a; invalid = b; done = true; });
        QTRY_VERIFY(done); QVERIFY(!ok && invalid && !store->hasValue && !auth.isAuthenticated());
    }

    void zipArchiveSecurityValidation()
    {
        QTemporaryDir root; QVERIFY(root.isValid());
        QString err;
        QVERIFY(!ToolPackageArchive::extractVerifiedZip(buildZip({{"demo/../escape.txt", "bad"}, {"demo/package.json", "{}"}}),
            "demo", "1.0.0", "orchestrate-tool.json", root.filePath("c1"), nullptr, &err));
        QVERIFY(!ToolPackageArchive::extractVerifiedZip(buildZip({{"demo/link.ps1", "t", false, (0120777U << 16)}}),
            "demo", "1.0.0", "orchestrate-tool.json", root.filePath("c2"), nullptr, &err));
        QVERIFY(err.contains(QStringLiteral("符号链接")));
        QVERIFY(!ToolPackageArchive::extractVerifiedZip(buildZip({{"demo/state/current.json", "{}"}}),
            "demo", "1.0.0", "orchestrate-tool.json", root.filePath("c3"), nullptr, &err));
        QVERIFY(!ToolPackageArchive::extractVerifiedZip(buildZip({{"other/package.json", "{}"}}),
            "demo", "1.0.0", "orchestrate-tool.json", root.filePath("c4"), nullptr, &err));
        QVERIFY(!ToolPackageArchive::extractVerifiedZip(buildZip({{"demo/file.txt", "hello", true, (0100644U << 16), 0, true}}),
            "demo", "1.0.0", "orchestrate-tool.json", root.filePath("c5"), nullptr, &err));
        QVERIFY(err.contains(QStringLiteral("CRC")));

        ToolPackageArchive::PackageMetadata meta;
        QVERIFY2(ToolPackageArchive::extractVerifiedZip(buildToolZip("demo-tool", QStringLiteral("演示工具"), "1.0.0"),
            "demo-tool", "1.0.0", "orchestrate-tool.json", root.filePath("c6"), &meta, &err), qPrintable(err));
        QCOMPARE(meta.id, QStringLiteral("demo-tool")); QCOMPARE(meta.version, QStringLiteral("1.0.0"));
        QVERIFY(QFileInfo::exists(root.filePath("c6/run.ps1")));
    }

    void redirectStripsAuthorizationAndAtomicCommitRollbackAndUninstall()
    {
        QTemporaryDir temp; QVERIFY(temp.isValid());
        const QString toolsRoot = temp.filePath("tools");
        auto store = makeAuthedStore();
        const QByteArray zipV1 = buildToolZip("scheduled-shutdown", QStringLiteral("定时关机"), "1.0.0");
        const QByteArray zipV2 = buildToolZip("scheduled-shutdown", QStringLiteral("定时关机"), "1.1.0");
        QByteArray curZip = zipV1; QString curVer = "1.0.0"; qint64 curAsset = 1001;
        bool tamper = false, deny = false;

        MockNetwork net;
        net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
            if (req.url.path().endsWith("/contents/catalog.json")) {
                if (deny) return {404, R"({"message":"Not Found"})", QNetworkReply::ContentNotFoundError, {}};
                return {200, jsonBytes({{"schemaVersion", 1}, {"tools", QJsonArray{catalogItem("scheduled-shutdown", QStringLiteral("定时关机"), curVer, curZip, curAsset)}}})};
            }
            if (req.url.path().contains("/releases/assets/")) {
                Q_ASSERT(req.headers.value("authorization") == "Bearer ghu_live_token");
                return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/s3/asset.zip?sig=secret"}}};
            }
            if (req.url.path() == "/s3/asset.zip") {
                if (req.headers.contains("authorization")) return {400, "leaked", QNetworkReply::ProtocolInvalidOperationError, {}};
                QByteArray body = curZip;
                if (tamper && !body.isEmpty()) body[0] = char(body[0] ^ 0xFF);
                return {200, body};
            }
            return {404, {}, QNetworkReply::ContentNotFoundError, {}};
        };

        GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback);
        ToolLibrary lib(toolsRoot, &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
        QSignalSpy catSpy(&lib, &ToolLibrary::catalogFinished), failSpy(&lib, &ToolLibrary::installFailed);

        deny = true; lib.refreshCatalog(); QTRY_COMPARE(catSpy.count(), 1);
        QVERIFY(!catSpy.last().at(0).toString().isEmpty() && catSpy.last().at(1).toBool() && !catSpy.last().at(2).toBool());
        deny = false; lib.refreshCatalog(); QTRY_COMPARE(catSpy.count(), 2); QCOMPARE(lib.catalog().size(), 1);

        tamper = true; lib.prepareInstall("scheduled-shutdown"); QTRY_COMPARE(failSpy.count(), 1);
        QVERIFY(failSpy.last().at(1).toString().contains("SHA-256") && !failSpy.last().at(2).toBool());

        tamper = false;
        PreparedToolPackage pkg; bool got = false;
        connect(&lib, &ToolLibrary::packagePrepared, this, [&](const PreparedToolPackage &p) { pkg = p; got = true; });
        lib.prepareInstall("scheduled-shutdown"); QTRY_VERIFY(got);
        QCOMPARE(pkg.entry.version, QStringLiteral("1.0.0"));
        bool sawS3 = false;
        for (const auto &r : net.requests) if (r.url.path() == "/s3/asset.zip") { sawS3 = true; QVERIFY(!r.headers.contains("authorization")); }
        QVERIFY(sawS3);

        // DB failure rolls back disk; retry commits; update preserves state/; uninstall preserves or deletes state/.
        QString err;
        QVERIFY(!lib.commitPrepared(pkg, &err, [](QString *e) { *e = QStringLiteral("模拟失败"); return false; }));
        QVERIFY(!QFileInfo::exists(QDir(toolsRoot).filePath("scheduled-shutdown")));

        got = false; lib.prepareInstall("scheduled-shutdown"); QTRY_VERIFY(got);
        QVERIFY2(lib.commitPrepared(pkg, &err), qPrintable(err));
        const QString stateFile = QDir(toolsRoot).filePath("scheduled-shutdown/state/current.json");
        QVERIFY(QDir().mkpath(QFileInfo(stateFile).absolutePath()));
        { QFile f(stateFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(R"({"result":"success","summary":"preserved"})"); }

        curZip = zipV2; curVer = "1.1.0"; curAsset = 1002;
        lib.refreshCatalog(); QTRY_COMPARE(catSpy.count(), 3);
        got = false; lib.prepareInstall("scheduled-shutdown"); QTRY_VERIFY(got); QVERIFY(pkg.isUpdate);
        QVERIFY2(lib.commitPrepared(pkg, &err), qPrintable(err));
        QCOMPARE(lib.installedTool("scheduled-shutdown")->version, QStringLiteral("1.1.0"));
        { QFile f(stateFile); QVERIFY(f.open(QIODevice::ReadOnly)); QVERIFY(f.readAll().contains("preserved")); }

        QVERIFY2(lib.removeTool("scheduled-shutdown", false, &err), qPrintable(err));
        QVERIFY(!lib.installedTool("scheduled-shutdown").has_value() && QFileInfo::exists(stateFile));
        got = false; lib.prepareInstall("scheduled-shutdown"); QTRY_VERIFY(got);
        QVERIFY2(lib.commitPrepared(pkg, &err), qPrintable(err)); QVERIFY(QFileInfo::exists(stateFile));
        QVERIFY2(lib.removeTool("scheduled-shutdown", true, &err), qPrintable(err));
        QVERIFY(!QFileInfo::exists(QDir(toolsRoot).filePath("scheduled-shutdown")));
    }

    void endToEndUiWorkflowAndVisualCaptures()
    {
        const QString dataDir = QDir(qApp->applicationDirPath()).filePath("data");
        QVERIFY(!QFileInfo::exists(dataDir) || QDir(dataDir).removeRecursively());
        QTemporaryDir tempTools; QVERIFY(tempTools.isValid());
        AppDatabase db; QString err; QVERIFY2(db.open(&err), qPrintable(err));

        const QByteArray sV1 = buildToolZip("scheduled-shutdown", QStringLiteral("定时关机"), "1.0.0",
            QStringLiteral("每天定时弹出置顶的关机倒计时窗口，无人取消就自动关机。只控制本机，不联网。"),
            QStringLiteral("系统工具"), QStringLiteral("Windows 10/11（内置 PowerShell 5.1）"));
        const QByteArray sV2 = buildToolZip("scheduled-shutdown", QStringLiteral("定时关机"), "1.1.0",
            QStringLiteral("每天定时弹出置顶的关机倒计时窗口，支持自定义提醒文案与延迟推迟。只控制本机，不联网。"),
            QStringLiteral("系统工具"), QStringLiteral("Windows 10/11（内置 PowerShell 5.1）"));
        const QByteArray cleaner = buildToolZip("log-archive-cleaner", QStringLiteral("构建产物与长名称缓存清理助手"), "2.3.1",
            QStringLiteral("扫描指定构建目录并清理超期临时文件、日志与编译缓存，支持先干跑预览再执行删除操作。"),
            QStringLiteral("研发维护"), QStringLiteral("Windows 10/11，需要 Python 3.10+"));

        bool offerUpdate = false, denyAccess = false;
        MockNetwork net;
        net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
            if (req.url.path() == "/login/device/code") return {200, deviceCodeJson("dev-ui", "K9P4-7X2M", 60)};
            if (req.url.path() == "/login/oauth/access_token") return {200, R"({"error":"authorization_pending"})"};
            if (req.url.path().endsWith("/contents/catalog.json")) {
                if (denyAccess) return {404, R"({"message":"Not Found"})", QNetworkReply::ContentNotFoundError, {}};
                return {200, jsonBytes({{"schemaVersion", 1}, {"tools", QJsonArray{
                    catalogItem("scheduled-shutdown", QStringLiteral("定时关机"), offerUpdate ? "1.1.0" : "1.0.0",
                                offerUpdate ? sV2 : sV1, offerUpdate ? 2002 : 2001,
                                QStringLiteral("每天定时弹出置顶的关机倒计时窗口，无人取消就自动关机。只控制本机，不联网。"),
                                QStringLiteral("Windows 10/11（内置 PowerShell 5.1）")),
                    catalogItem("log-archive-cleaner", QStringLiteral("构建产物与长名称缓存清理助手"), "2.3.1", cleaner, 2003,
                                QStringLiteral("扫描指定构建目录并清理超期临时文件、日志与编译缓存，支持先干跑预览再执行删除操作。"),
                                QStringLiteral("Windows 10/11，需要 Python 3.10+"))}}})};
            }
            if (req.url.path().endsWith("/assets/2001")) return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/blob/s1.zip"}}};
            if (req.url.path().endsWith("/assets/2002")) return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/blob/s2.zip"}}};
            if (req.url.path().endsWith("/assets/2003")) return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/blob/c.zip"}}};
            if (req.url.path() == "/blob/s1.zip") return {200, sV1};
            if (req.url.path() == "/blob/s2.zip") return {200, sV2};
            if (req.url.path() == "/blob/c.zip") return {200, cleaner};
            return {404, {}, QNetworkReply::ContentNotFoundError, {}};
        };

        AppDatabase::AutomationTool initial; initial.targetType = "windows-local";
        UiTheme::apply(*qApp, "paper", "standard");

        // 1-2) Signed-out & Device Flow captures
        {
            auto store = std::make_shared<MemoryStore::Shared>();
            GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback);
            ToolLibrary lib(tempTools.path(), &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
            AutomationPage page(&db, nullptr, nullptr, 0, &lib);
            DiscoveryDialog dlg(initial, &page, {}, ManifestTarget::prepare, {}, db.toolGroups(nullptr, true), &lib, makePageCallbacks(db, page));
            dlg.show(); QTest::qWait(30);
            auto *topLogin = dlg.findChild<QPushButton *>("toolLibraryLoginButton");
            auto *emptyPri = dlg.findChild<QPushButton *>("toolLibraryEmptyPrimary");
            QVERIFY(topLogin && !topLogin->isVisible() && emptyPri && emptyPri->isVisible());
            TestSupport::capture(dlg, "tool-library-signed-out-paper");

            emptyPri->click();
            auto *codeLbl = dlg.findChild<QLabel *>("toolLibraryDeviceCode");
            QTRY_VERIFY(codeLbl && codeLbl->isVisible() && codeLbl->text() == "K9P4-7X2M");
            TestSupport::capture(dlg, "tool-library-device-flow-paper");
            auth.cancelDeviceFlow();
        }

        // 3) Access denied (404) capture
        {
            denyAccess = true;
            auto store = makeAuthedStore("GuestUser", "ghu_ui_token");
            GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback);
            ToolLibrary lib(tempTools.path(), &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
            AutomationPage page(&db, nullptr, nullptr, 0, &lib);
            DiscoveryDialog dlg(initial, &page, {}, ManifestTarget::prepare, {}, db.toolGroups(nullptr, true), &lib, makePageCallbacks(db, page));
            dlg.show();
            QTRY_VERIFY(dlg.findChild<QLabel *>("emptyStateTitle")->text().contains(QStringLiteral("无权访问")));
            TestSupport::capture(dlg, "tool-library-access-denied-paper");
        }

        // 4) Authorized catalog -> preview cancel/accept -> update -> themes/min-size/manual captures -> uninstall
        denyAccess = false;
        auto store = makeAuthedStore("Duodemoyi", "ghu_ui_token");
        GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback);
        ToolLibrary lib(tempTools.path(), &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
        AutomationPage page(&db, nullptr, nullptr, 0, &lib);
        DiscoveryDialog dlg(initial, &page, {}, ManifestTarget::prepare, {}, db.toolGroups(nullptr, true), &lib, makePageCallbacks(db, page));
        dlg.show();
        auto *list = dlg.findChild<QTreeWidget *>("toolLibraryList");
        QVERIFY(list); QTRY_COMPARE(list->topLevelItem(1)->childCount(), 2);

        QVERIFY(withModal(&dlg, "manifestUpdatePreview", [](QWidget *m) { qobject_cast<QDialog *>(m)->reject(); },
                          [&] { clickCell(list, list->topLevelItem(1)->child(0), 2); }));
        QVERIFY(db.automationTools(0).isEmpty() && !lib.installedTool("scheduled-shutdown").has_value());

        QVERIFY(withModal(&dlg, "manifestUpdatePreview", [](QWidget *m) { qobject_cast<QDialog *>(m)->accept(); },
                          [&] { clickCell(list, list->topLevelItem(1)->child(0), 2); }));
        QTRY_COMPARE(db.automationTools(0).size(), 1); QVERIFY(lib.installedTool("scheduled-shutdown").has_value());

        offerUpdate = true;
        auto *refreshBtn = dlg.findChild<QPushButton *>("toolLibraryRefreshButton");
        QVERIFY(refreshBtn); refreshBtn->click();
        QTRY_VERIFY(list->topLevelItem(0)->childCount() == 1 && list->topLevelItem(0)->child(0)->text(1) == QStringLiteral("v1.0.0 → v1.1.0"));
        QCOMPARE(list->headerItem()->text(2), QStringLiteral("操作"));
        list->setCurrentItem(list->topLevelItem(0)->child(0)); QTest::qWait(30);
        TestSupport::capture(dlg, "tool-library-catalog-paper");

        UiTheme::apply(*qApp, "mist", "compact"); QTest::qWait(30);
        TestSupport::capture(dlg, "tool-library-catalog-mist-compact");

        SkinTheme dark; dark.id = "test-dark"; dark.name = QStringLiteral("暗夜测试"); dark.base = "dark";
        UiTheme::setInstalledThemes({dark}); UiTheme::apply(*qApp, "test-dark", "standard"); QTest::qWait(30);
        TestSupport::capture(dlg, "tool-library-catalog-dark");

        UiTheme::apply(*qApp, "paper", "standard");
        list->setCurrentItem(list->topLevelItem(1)->child(0)); dlg.resize(680, 500); QTest::qWait(30);
        TestSupport::capture(dlg, "tool-library-min-size");

        dlg.resize(780, 580); dlg.showManualTab(); QTest::qWait(30);
        TestSupport::capture(dlg, "tool-library-manual-tab");

        dlg.showLibraryTab();
        const QString stateFile = tempTools.filePath("scheduled-shutdown/state/current.json");
        QVERIFY(QDir().mkpath(QFileInfo(stateFile).absolutePath()));
        { QFile f(stateFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(R"({"result":"success"})"); }
        refreshBtn->click(); QTest::qWait(40);
        QVERIFY(withModal(&dlg, "toolUninstallConfirmation", [](QWidget *m) {
            auto *box = qobject_cast<QMessageBox *>(m);
            auto *chk = box->findChild<QCheckBox *>("toolUninstallRemoveState");
            QVERIFY(chk && !chk->isChecked());
            box->button(QMessageBox::Yes)->click();
        }, [&] { clickCell(list, list->topLevelItem(0)->child(0), 3); }));
        QTRY_VERIFY(db.automationTools(0).isEmpty()); QVERIFY(QFileInfo::exists(stateFile));
        UiTheme::setInstalledThemes({}); UiTheme::apply(*qApp, "paper", "standard");
    }

    void deviceFlowTransientJitterAndSwitchAccountCancelPreserveSession()
    {
        auto store = std::make_shared<MemoryStore::Shared>();
        QDateTime now(QDate(2027, 1, 2), QTime(12, 0, 0), QTimeZone::utc());
        MockNetwork net; int attempts = 0;
        net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
            if (req.url.path() == "/login/device/code") return {200, deviceCodeJson("dev-j", "JITR-5678", 0)};
            if (req.url.path() == "/login/oauth/access_token") {
                return ++attempts <= 2 ? MockHttpResponse{0, {}, QNetworkReply::TemporaryNetworkFailureError, {}}
                                       : MockHttpResponse{200, tokenJson("ghu_after_jitter", "ghr_after_jitter")};
            }
            if (req.url.path() == "/user") return {200, R"({"login":"Duodemoyi"})"};
            return {404, {}, QNetworkReply::ContentNotFoundError, {}};
        };

        GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback, [&] { return now; });
        QSignalSpy warnSpy(&auth, &GitHubDeviceAuth::pollWarning), okSpy(&auth, &GitHubDeviceAuth::loginSucceeded);
        auth.startDeviceFlow(false);
        QTRY_COMPARE_WITH_TIMEOUT(okSpy.count(), 1, 10000);
        QVERIFY(warnSpy.count() >= 2); QCOMPARE(auth.accountLogin(), QStringLiteral("Duodemoyi"));

        // Switch account then cancel -> prior credentials stay intact!
        net.handler = [](const RecordedRequest &req) -> MockHttpResponse {
            return req.url.path() == "/login/device/code" ? MockHttpResponse{200, deviceCodeJson("dev-s", "SWCH-9999", 60)}
                                                          : MockHttpResponse{200, R"({"error":"authorization_pending"})"};
        };
        QSignalSpy started(&auth, &GitHubDeviceAuth::deviceFlowStarted);
        auth.startDeviceFlow(true);
        QTRY_COMPARE(started.count(), 1); QVERIFY(auth.isSwitchingAccount() && auth.isAuthenticated() && store->hasValue);
        auth.cancelDeviceFlow();
        QVERIFY(!auth.isSigningIn() && auth.isAuthenticated() && store->creds.accessToken == "ghu_after_jitter");
    }

    void destructorDuringExtractionAndHttpsRedirectEnforcement()
    {
        QTemporaryDir temp; QVERIFY(temp.isValid());
        auto store = makeAuthedStore();
        const QByteArray zip = buildToolZip("demo-fast", QStringLiteral("演示工具"), "1.0.0");

        // 1) Deleting ToolLibrary synchronously on extracting() must not deadlock or UAF.
        {
            MockNetwork net;
            net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
                if (req.url.path().endsWith("/contents/catalog.json"))
                    return {200, jsonBytes({{"schemaVersion", 1}, {"tools", QJsonArray{catalogItem("demo-fast", QStringLiteral("演示工具"), "1.0.0", zip, 3001)}}})};
                if (req.url.path().endsWith("/assets/3001")) return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/blob/d.zip"}}};
                if (req.url.path() == "/blob/d.zip") return {200, zip};
                return {404, {}, QNetworkReply::ContentNotFoundError, {}};
            };
            GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store), "Iv23liTest", Loopback, Loopback);
            auto *lib = new ToolLibrary(temp.filePath("tools-dtor"), &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
            QSignalSpy catSpy(lib, &ToolLibrary::catalogFinished);
            lib->refreshCatalog(); QTRY_COMPARE(catSpy.count(), 1);
            bool deleted = false;
            connect(lib, &ToolLibrary::extracting, this, [&] { delete lib; lib = nullptr; deleted = true; });
            lib->prepareInstall("demo-fast"); QTRY_VERIFY_WITH_TIMEOUT(deleted, 4000);
            QCoreApplication::processEvents();
        }

        // 2) Production HTTPS endpoint must reject http://127.0.0.1 redirect.
        {
            MockNetwork net;
            net.handler = [&](const RecordedRequest &req) -> MockHttpResponse {
                if (req.url.path().endsWith("/contents/catalog.json"))
                    return {200, jsonBytes({{"schemaVersion", 1}, {"tools", QJsonArray{catalogItem("demo-fast", QStringLiteral("演示工具"), "1.0.0", zip, 3002)}}})};
                if (req.url.path().endsWith("/assets/3002")) return {302, {}, QNetworkReply::NoError, {{"Location", "http://127.0.0.1/ssrf.zip"}}};
                return {200, zip};
            };
            GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(store));
            ToolLibrary lib(temp.filePath("tools-prod"), &auth, nullptr, ToolLibrary::defaultRepository(), &net);
            QSignalSpy catSpy(&lib, &ToolLibrary::catalogFinished), failSpy(&lib, &ToolLibrary::installFailed);
            lib.refreshCatalog(); QTRY_COMPARE(catSpy.count(), 1);
            lib.prepareInstall("demo-fast"); QTRY_COMPARE(failSpy.count(), 1);
            QVERIFY(failSpy.last().at(1).toString().contains(QStringLiteral("不安全")));
            for (const auto &r : net.requests) QVERIFY(r.url.host() != "127.0.0.1");
        }
    }

    void manualSameIdToolProtectedAndMissingDeclarationBannerShown()
    {
        const QString dataDir = QDir(qApp->applicationDirPath()).filePath("data");
        QVERIFY(!QFileInfo::exists(dataDir) || QDir(dataDir).removeRecursively());
        QTemporaryDir temp; QVERIFY(temp.isValid());
        AppDatabase db; QString err; QVERIFY2(db.open(&err), qPrintable(err));

        const QString toolsRoot = temp.filePath("tools");
        QVERIFY2(ToolPackageArchive::extractVerifiedZip(buildToolZip("same-id", QStringLiteral("库内工具"), "1.0.0"),
            "same-id", "1.0.0", "orchestrate-tool.json", QDir(toolsRoot).filePath("same-id"), nullptr, &err), qPrintable(err));

        const QString extDir = temp.filePath("external-manual"); QVERIFY(QDir().mkpath(extDir));
        const QString extManifest = QDir(extDir).filePath("orchestrate-tool.json");
        { QFile f(extManifest); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(R"({"schema":"orchestrate-tool/v1","id":"same-id","name":"手工外部工具","target_type":"windows-local","commands":[]})"); }
        AppDatabase::AutomationTool manual; manual.externalId = "same-id"; manual.name = QStringLiteral("手工外部工具");
        manual.targetType = "windows-local"; manual.registrationPath = extManifest; manual.workingDirectory = extDir;
        int manualId = 0; QVERIFY2(db.addAutomationTool(manual, &manualId, &err), qPrintable(err));

        AppDatabase::AutomationTool missing; missing.externalId = "legacy-missing"; missing.name = QStringLiteral("已移除声明的旧工具");
        missing.targetType = "windows-local"; missing.registrationPath = temp.filePath("gone/orchestrate-tool.json"); missing.workingDirectory = temp.filePath("gone");
        int missingId = 0; QVERIFY2(db.addAutomationTool(missing, &missingId, &err), qPrintable(err));

        MockNetwork net;
        GitHubDeviceAuth auth(ToolLibrary::defaultRepository(), nullptr, &net, std::make_unique<MemoryStore>(std::make_shared<MemoryStore::Shared>()), "Iv23liTest", Loopback, Loopback);
        ToolLibrary lib(toolsRoot, &auth, nullptr, ToolLibrary::defaultRepository(), &net, Loopback);
        AutomationPage page(&db, nullptr, nullptr, 0, &lib); page.show(); QTest::qWait(20);

        QVERIFY(page.showToolOverview(ToolIdentity::fromTool(missing)));
        auto *banner = page.findChild<QLabel *>("missingDeclarationBanner");
        QVERIFY(banner && banner->isVisible() && banner->text().contains(QStringLiteral("未找到该工具的声明文件")));

        AppDatabase::AutomationTool loaded;
        QVERIFY(page.findTool(manualId, &loaded) && !page.isLibraryToolRegistration(loaded));
        bool uninstallOk = false;
        QVERIFY(withModal(&page, "toolUninstallConfirmation",
                          [](QWidget *m) { qobject_cast<QMessageBox *>(m)->button(QMessageBox::Yes)->click(); },
                          [&] { uninstallOk = page.uninstallLibraryTool("same-id", QStringLiteral("库内工具"), false, &err); }));
        QVERIFY2(uninstallOk, qPrintable(err));
        QVERIFY(!lib.installedTool("same-id").has_value() && page.findTool(manualId, &loaded) && loaded.registrationPath == extManifest);
    }

    void intermediateJunctionRejectedByPackageMetadataAndRelocation()
    {
#ifdef Q_OS_WIN
        QTemporaryDir temp; QVERIFY(temp.isValid());
        const QString outside = temp.filePath("outside"), toolDir = temp.filePath("tools/junc-tool");
        QVERIFY(QDir().mkpath(outside) && QDir().mkpath(toolDir));
        { QFile m(QDir(outside).filePath("orchestrate-tool.json")); QVERIFY(m.open(QIODevice::WriteOnly)); m.write(R"({"schema":"orchestrate-tool/v1","id":"junc-tool","name":"J","target_type":"windows-local","commands":[]})"); }
        { QFile p(QDir(toolDir).filePath("package.json")); QVERIFY(p.open(QIODevice::WriteOnly)); p.write(R"({"schemaVersion":1,"id":"junc-tool","version":"1.0.0","summary":"J","author":"T","manifest":"sub/orchestrate-tool.json"})"); }
        const QString junction = QDir(toolDir).filePath("sub");
        QProcess mk; mk.start("cmd.exe", {"/c", "mklink", "/J", QDir::toNativeSeparators(junction), QDir::toNativeSeparators(outside)});
        QVERIFY(mk.waitForFinished(5000));
        if (mk.exitCode() != 0) QSKIP("Could not create NTFS junction in this environment.");
        const auto cleanup = qScopeGuard([&] { QProcess::execute("cmd.exe", {"/c", "rmdir", QDir::toNativeSeparators(junction)}); });

        QVERIFY(ToolPackageArchive::hasReparseAlongRelativePath(toolDir, "sub/orchestrate-tool.json"));
        ToolPackageArchive::PackageMetadata meta; QString err;
        QVERIFY(!ToolPackageArchive::readPackageMetadata(toolDir, "junc-tool", &meta, &err));
        QVERIFY(err.contains(QStringLiteral("链接")));
#else
        QSKIP("Windows-only junction test.");
#endif
    }
};

QTEST_MAIN(ToolLibraryTest)
#include "test_tool_library.moc"
