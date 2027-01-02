#include "toollibrarycredentials.h"
#include "toollibraryhttp.h"
#include "version.h"

#include <QJsonDocument>
#include <QJsonObject>

#ifdef Q_OS_WIN
#include <wincred.h>
#endif

namespace {

QByteArray serializeCredentials(const GitHubCredentials &c)
{
    QJsonObject o{{"version", 1}, {"login", c.login}, {"access_token", c.accessToken}, {"refresh_token", c.refreshToken}};
    if (c.accessExpiresAt.isValid()) o.insert("access_expires_at", c.accessExpiresAt.toUTC().toString(Qt::ISODate));
    if (c.refreshExpiresAt.isValid()) o.insert("refresh_expires_at", c.refreshExpiresAt.toUTC().toString(Qt::ISODate));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

bool deserializeCredentials(const QByteArray &bytes, GitHubCredentials *out)
{
    const auto doc = QJsonDocument::fromJson(bytes);
    const auto o = doc.object();
    if (!doc.isObject() || o.value("version").toInt() != 1) return false;
    auto parseTime = [&](QLatin1StringView k, QDateTime &dst) {
        const QString s = o.value(k).toString();
        return s.isEmpty() || (dst = QDateTime::fromString(s, Qt::ISODate).toUTC()).isValid();
    };
    GitHubCredentials c{o.value("login").toString(), o.value("access_token").toString(), {},
                        o.value("refresh_token").toString(), {}};
    if (!parseTime(QLatin1String("access_expires_at"), c.accessExpiresAt)
        || !parseTime(QLatin1String("refresh_expires_at"), c.refreshExpiresAt) || !c.hasAnyToken()) return false;
    if (out) *out = std::move(c);
    return true;
}

#ifdef Q_OS_WIN
class WindowsCredentialStore final : public ToolLibraryCredentialStore {
public:
    explicit WindowsCredentialStore(const QString &repo)
        : target_((ORCHESTRATE_DEV_BUILD ? QStringLiteral("Orchestrate-dev:ToolLibrary:GitHub:")
                                         : QStringLiteral("Orchestrate:ToolLibrary:GitHub:")) + repo) {}

    LoadResult load(GitHubCredentials *credentials, QString *error) const override
    {
        if (error) error->clear();
        PCREDENTIALW cred = nullptr;
        if (!CredReadW(target_.toStdWString().c_str(), CRED_TYPE_GENERIC, 0, &cred)) {
            const DWORD code = GetLastError();
            if (code == ERROR_NOT_FOUND) return LoadResult::NotFound;
            if (error) *error = QStringLiteral("无法读取 Windows 凭据管理器中的登录状态（错误码 %1）。").arg(code);
            return LoadResult::Error;
        }
        QByteArray blob;
        if (cred && cred->CredentialBlob && cred->CredentialBlobSize > 0
            && cred->CredentialBlobSize <= CRED_MAX_CREDENTIAL_BLOB_SIZE) {
            blob = QByteArray(reinterpret_cast<const char *>(cred->CredentialBlob), static_cast<qsizetype>(cred->CredentialBlobSize));
            SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
        }
        if (cred) CredFree(cred);
        const bool ok = deserializeCredentials(blob, credentials);
        ToolNet::scrub(blob);
        if (!ok && error) *error = QStringLiteral("已保存的 GitHub 登录凭据格式无效，请重新登录。");
        return ok ? LoadResult::Found : LoadResult::Error;
    }

    bool save(const GitHubCredentials &credentials, QString *error) override
    {
        if (error) error->clear();
        QByteArray blob = serializeCredentials(credentials);
        if (blob.isEmpty() || blob.size() > static_cast<qsizetype>(CRED_MAX_CREDENTIAL_BLOB_SIZE)) {
            ToolNet::scrub(blob);
            if (error) *error = QStringLiteral("GitHub 登录凭据超出系统凭据存储大小上限。");
            return false;
        }
        const std::wstring name = target_.toStdWString();
        const std::wstring user = (credentials.login.isEmpty() ? QStringLiteral("GitHub") : credentials.login).toStdWString();
        const std::wstring comment = QStringLiteral("Orchestrate 私有工具库只读访问凭据").toStdWString();
        CREDENTIALW cred{};
        cred.Type = CRED_TYPE_GENERIC;
        cred.TargetName = const_cast<LPWSTR>(name.c_str());
        cred.Comment = const_cast<LPWSTR>(comment.c_str());
        cred.CredentialBlobSize = static_cast<DWORD>(blob.size());
        cred.CredentialBlob = reinterpret_cast<LPBYTE>(blob.data());
        cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
        cred.UserName = const_cast<LPWSTR>(user.c_str());
        const BOOL ok = CredWriteW(&cred, 0);
        const DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        ToolNet::scrub(blob);
        if (!ok && error) *error = QStringLiteral("无法将登录状态保存到 Windows 凭据管理器（错误码 %1）。").arg(code);
        return ok != FALSE;
    }

    bool clear(QString *error) override
    {
        if (error) error->clear();
        if (CredDeleteW(target_.toStdWString().c_str(), CRED_TYPE_GENERIC, 0)) return true;
        const DWORD code = GetLastError();
        if (code == ERROR_NOT_FOUND) return true;
        if (error) *error = QStringLiteral("无法从 Windows 凭据管理器移除登录状态（错误码 %1）。").arg(code);
        return false;
    }

private:
    QString target_;
};
#endif

} // namespace

std::unique_ptr<ToolLibraryCredentialStore> ToolLibraryCredentialStore::createDefault(const QString &repositorySlug)
{
#ifdef Q_OS_WIN
    return std::make_unique<WindowsCredentialStore>(repositorySlug);
#else
    Q_UNUSED(repositorySlug)
    return nullptr;
#endif
}
