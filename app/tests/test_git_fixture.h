#pragma once

#include <QProcess>
#include <QTemporaryDir>

namespace TestSupport {
// Fixture commands write to temporary repositories. Never inherit a caller's
// index, repository, signing settings or partial GIT_CONFIG_KEY/VALUE pairs.
inline QProcessEnvironment gitFixtureEnvironment(const QTemporaryDir &fixture)
{
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto &key : env.keys()) {
        if (key.startsWith(QStringLiteral("GIT_"), Qt::CaseInsensitive))
            env.remove(key);
    }
    env.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    env.insert(QStringLiteral("GIT_CONFIG_GLOBAL"), fixture.filePath(QStringLiteral("empty.gitconfig")));
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    return env;
}
}
