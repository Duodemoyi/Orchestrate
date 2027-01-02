#pragma once

#include <QDateTime>
#include <QString>
#include <memory>

struct GitHubCredentials {
    QString login;
    QString accessToken;
    QDateTime accessExpiresAt;
    QString refreshToken;
    QDateTime refreshExpiresAt;

    bool hasAnyToken() const { return !accessToken.isEmpty() || !refreshToken.isEmpty(); }
    bool accessTokenUsable(const QDateTime &now, int skewSec = 300) const
    {
        return !accessToken.isEmpty() && (!accessExpiresAt.isValid() || now.addSecs(skewSec) < accessExpiresAt);
    }
    bool canRefresh(const QDateTime &now, int skewSec = 60) const
    {
        return !refreshToken.isEmpty() && (!refreshExpiresAt.isValid() || now.addSecs(skewSec) < refreshExpiresAt);
    }
};

class ToolLibraryCredentialStore {
public:
    enum class LoadResult { Found, NotFound, Error };
    virtual ~ToolLibraryCredentialStore() = default;
    virtual LoadResult load(GitHubCredentials *credentials, QString *error = nullptr) const = 0;
    virtual bool save(const GitHubCredentials &credentials, QString *error = nullptr) = 0;
    virtual bool clear(QString *error = nullptr) = 0;
    static std::unique_ptr<ToolLibraryCredentialStore> createDefault(const QString &repositorySlug);
};
