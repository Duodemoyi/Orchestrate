#pragma once

#include <QApplication>
#include <QWidget>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace WindowActivation {
// A registered hotkey may arrive while another process owns the foreground.
inline void activate(QWidget *window)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() == "windows")
        SetForegroundWindow(reinterpret_cast<HWND>(window->winId()));
#endif
    window->raise();
    window->activateWindow();
}
}
