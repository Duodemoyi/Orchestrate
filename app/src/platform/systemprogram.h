#pragma once

#include <QDir>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

inline QString systemProgram(const QString &relativePath)
{
#ifdef Q_OS_WIN
    wchar_t path[MAX_PATH + 1];
    const auto length = GetSystemDirectoryW(path, MAX_PATH + 1);
    if (!length || length > MAX_PATH) return {};
    return QDir(QString::fromWCharArray(path, int(length))).filePath(relativePath);
#else
    return relativePath;
#endif
}
