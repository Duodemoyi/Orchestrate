#include "clipboardpaste.h"
#include <QApplication>
#include <QDeadlineTimer>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <iterator>
#include <memory>
#include <optional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

namespace {
struct ExternalWindow {
    HWND handle = nullptr;
    DWORD process = 0;
    DWORD thread = 0;
};

ExternalWindow previous;
ExternalWindow shortcutOrigin;
ExternalWindow ocrOrigin;

bool isCloaked(HWND window)
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

QString processBaseName(DWORD processId)
{
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!handle) return {};
    wchar_t path[1024]{};
    DWORD length = DWORD(std::size(path));
    const bool ok = QueryFullProcessImageNameW(handle, 0, path, &length) != FALSE && length > 0;
    CloseHandle(handle);
    if (!ok) return {};
    const QString fullPath = QString::fromWCharArray(path, int(length));
    const qsizetype slash = qMax(fullPath.lastIndexOf(QLatin1Char('\\')), fullPath.lastIndexOf(QLatin1Char('/')));
    return slash >= 0 ? fullPath.mid(slash + 1) : fullPath;
}

ExternalWindow externalWindow(HWND window)
{
    if (!window || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) || isCloaked(window)) return {};
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &process);
    if (!thread || process == GetCurrentProcessId()) return {};
    // Taskbar, desktop and transient shell overlays can intervene when switching via tray or Alt+Tab.
    wchar_t name[256]{};
    const int length = GetClassNameW(window, name, int(std::size(name)));
    const QString type = length > 0 ? QString::fromWCharArray(name, length) : QString{};
    if (window == GetShellWindow() || ClipboardPaste::isIgnoredWindowClass(type)) return {};
    if (ClipboardPaste::isIgnoredTargetWindow(type, processBaseName(process))) return {};
    return {window, process, thread};
}

void CALLBACK foregroundChanged(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD)
{
    const auto target = externalWindow(window);
    if (target.handle) previous = target;
}

struct ForegroundTracker {
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        foregroundChanged, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    ForegroundTracker() { if (hook) previous = externalWindow(GetForegroundWindow()); }
    ~ForegroundTracker() { if (hook) UnhookWinEvent(hook); }
};

bool available(const ExternalWindow &target)
{
    DWORD process = 0;
    return target.handle && IsWindow(target.handle)
        && GetWindowThreadProcessId(target.handle, &process) == target.thread
        && process == target.process && IsWindowVisible(target.handle)
        && !IsIconic(target.handle) && !isCloaked(target.handle);
}

HWND activeTargetWindow(const ExternalWindow &target)
{
    const HWND popup = GetLastActivePopup(target.handle);
    if (popup && popup != target.handle && IsWindowVisible(popup) && !IsIconic(popup) && !isCloaked(popup)) {
        DWORD process = 0;
        if (GetWindowThreadProcessId(popup, &process) && process == target.process)
            return popup;
    }
    return target.handle;
}

bool matchesTarget(HWND foreground, const ExternalWindow &target)
{
    if (!foreground || !available(target)) return false;
    if (foreground == target.handle) return true;
    DWORD fgProcess = 0;
    if (!GetWindowThreadProcessId(foreground, &fgProcess) || fgProcess != target.process)
        return false;
    const HWND targetOwner = GetAncestor(target.handle, GA_ROOTOWNER);
    return foreground == GetLastActivePopup(target.handle)
        || (targetOwner && GetAncestor(foreground, GA_ROOTOWNER) == targetOwner);
}

bool anyModifierPressed()
{
    for (const int key : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(key) & 0x8000) return true;
    return false;
}

bool anyHandoffInputPressed()
{
    if (anyModifierPressed()) return true;
    if (GetAsyncKeyState(VK_RETURN) & 0x8000) return true;
    const int primaryButton = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(primaryButton) & 0x8000) != 0;
}

bool paste(const ExternalWindow &target, DWORD sequence)
{
    if (!matchesTarget(GetForegroundWindow(), target)
        || sequence == 0 || GetClipboardSequenceNumber() != sequence || anyModifierPressed()) return false;

    INPUT keys[4]{};
    for (auto &key : keys) key.type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[3].ki.wVk = VK_CONTROL;
    keys[1].ki.wVk = keys[2].ki.wVk = 'V';
    keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    const UINT sent = SendInput(4, keys, sizeof(INPUT));
    // Release any key this call pressed if Windows accepted only part of the chord.
    if (sent == 1 || sent == 3) SendInput(1, keys + 3, sizeof(INPUT));
    else if (sent == 2) SendInput(2, keys + 2, sizeof(INPUT));
    return sent == 4;
}
}
#endif

bool ClipboardPaste::isIgnoredWindowClass(const QString &className)
{
    static const QStringList ignoredClasses = {
        QStringLiteral("Progman"),
        QStringLiteral("WorkerW"),
        QStringLiteral("Shell_TrayWnd"),
        QStringLiteral("Shell_SecondaryTrayWnd"),
        QStringLiteral("NotifyIconOverflowWindow"),
        QStringLiteral("TopLevelWindowForOverflowXamlIsland"),
        QStringLiteral("TaskListThumbnailWnd"),
        QStringLiteral("MultitaskingViewFrame"),
        QStringLiteral("XamlExplorerHostIslandWindow"),
        QStringLiteral("Shell_InputSwitchTopLevelWindow"),
        QStringLiteral("ForegroundStaging"),
        QStringLiteral("ControlCenterWindow"),
        QStringLiteral("#32768"),
    };
    for (const auto &ignored : ignoredClasses) {
        if (className.compare(ignored, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool ClipboardPaste::isIgnoredShellHostProcess(const QString &executableName)
{
    if (executableName.isEmpty()) return false;
    static const QStringList shellHosts = {
        QStringLiteral("ShellHost.exe"),
        QStringLiteral("ShellExperienceHost.exe"),
        QStringLiteral("StartMenuExperienceHost.exe"),
        QStringLiteral("SearchHost.exe"),
        QStringLiteral("SearchApp.exe"),
        QStringLiteral("SearchUI.exe"),
        QStringLiteral("TextInputHost.exe"),
        QStringLiteral("LockApp.exe"),
        QStringLiteral("ScreenClippingHost.exe"),
    };
    for (const auto &host : shellHosts) {
        if (executableName.compare(host, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool ClipboardPaste::isIgnoredTargetWindow(const QString &className, const QString &executableName)
{
    if (isIgnoredWindowClass(className) || isIgnoredShellHostProcess(executableName)) return true;
    // Explorer's own File Explorer windows (CabinetWClass) remain valid paste targets,
    // while its XAML/CoreWindow flyouts and inaccessible system CoreWindows do not.
    const bool flyoutClass = className.compare(QLatin1String("Windows.UI.Core.CoreWindow"), Qt::CaseInsensitive) == 0
        || className.compare(QLatin1String("Xaml_WindowedPopupClass"), Qt::CaseInsensitive) == 0
        || className.compare(QLatin1String("WinUIDesktopWin32WindowClass"), Qt::CaseInsensitive) == 0;
    if (flyoutClass) {
        return executableName.isEmpty()
            || executableName.compare(QLatin1String("explorer.exe"), Qt::CaseInsensitive) == 0;
    }
    return false;
}

void ClipboardPaste::setTrackingEnabled(bool enabled)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() == "windows") {
        static std::optional<ForegroundTracker> tracker;
        if (enabled && !tracker) tracker.emplace();
        if (!enabled) {
            tracker.reset();
            previous = {};
            shortcutOrigin = {};
            ocrOrigin = {};
        }
    }
#else
    Q_UNUSED(enabled)
#endif
}

void ClipboardPaste::rememberCurrentTarget(Target origin)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() == "windows") {
        const auto current = externalWindow(GetForegroundWindow());
        if (origin == Target::PreviousWindow) {
            if (current.handle) previous = current;
            return;
        }
        auto &target = origin == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        target = current;
    }
#else
    Q_UNUSED(origin)
#endif
}

void ClipboardPaste::inheritTarget(Target destination, Target source)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() == "windows") {
        auto &target = destination == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        const auto &from = source == Target::PreviousWindow ? previous
            : source == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        target = available(from) ? from : ExternalWindow{};
    }
#else
    Q_UNUSED(destination)
    Q_UNUSED(source)
#endif
}

void ClipboardPaste::request(QWidget *source, quint32 writtenSequence, Target destination, std::function<void()> onSkipped)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName() == "windows") {
        static QPointer<QTimer> pendingPaste;
        if (pendingPaste) {
            pendingPaste->stop();
            pendingPaste->deleteLater();
            pendingPaste.clear();
        }
        const auto target = destination == Target::PreviousWindow ? previous
            : destination == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        DWORD foregroundProcess = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
        const bool ready = source && writtenSequence && GetClipboardSequenceNumber() == writtenSequence
            && foregroundProcess == GetCurrentProcessId() && available(target);
        if (ready) {
            const auto handoffToTarget = [](QWidget *window, const ExternalWindow &recipient) {
                AllowSetForegroundWindow(recipient.process);
                const bool switched = SetForegroundWindow(activeTargetWindow(recipient)) != FALSE;
                window->hide();
                return switched;
            };
            // If hotkey modifiers (e.g. Alt from Alt+1..9), Enter, or the primary mouse
            // button (double-click press in ClipboardPage) are still held, keep our source
            // window in the foreground until they are released so the target app never
            // receives a stray key-up or mouse release.
            enum class Phase { WaitingInput, WaitingForeground };
            const bool deferHandoff = anyHandoffInputPressed();
            const bool switched = !deferHandoff && handoffToTarget(source, target);
            struct State {
                Phase phase;
                bool reachedTarget;
                QDeadlineTimer inputDeadline;
                QDeadlineTimer settle;
                QDeadlineTimer foregroundDeadline;
            };
            auto state = std::make_shared<State>(State{
                deferHandoff ? Phase::WaitingInput : Phase::WaitingForeground,
                false,
                QDeadlineTimer(800),
                QDeadlineTimer(0),
                QDeadlineTimer(switched ? 350 : 120),
            });
            auto *timer = new QTimer(source);
            pendingPaste = timer;
            QObject::connect(timer, &QTimer::timeout, source,
                    [timer, source, target, writtenSequence, onSkipped, state, handoffToTarget] {
                const auto finish = [&](bool skip) {
                    timer->stop();
                    timer->deleteLater();
                    if (skip && onSkipped) onSkipped();
                };
                if (state->phase == Phase::WaitingForeground && source->isVisible()) {
                    // The user re-opened Orchestrate before handoff finished; never re-hide it.
                    finish(true);
                    return;
                }
                if (!available(target) || GetClipboardSequenceNumber() != writtenSequence) {
                    if (state->phase == Phase::WaitingInput && source->isVisible()) source->hide();
                    finish(true);
                    return;
                }
                const HWND foreground = GetForegroundWindow();

                if (state->phase == Phase::WaitingInput) {
                    const HWND sourceHandle = reinterpret_cast<HWND>(source->effectiveWinId());
                    if (!source->isVisible() || QApplication::activeModalWidget()
                        || !sourceHandle || foreground != sourceHandle) {
                        finish(true);
                        return;
                    }
                    if (anyHandoffInputPressed()) {
                        if (state->inputDeadline.hasExpired()) {
                            source->hide();
                            finish(true);
                        }
                        return;
                    }
                    const bool handedOff = handoffToTarget(source, target);
                    state->phase = Phase::WaitingForeground;
                    state->reachedTarget = false;
                    state->foregroundDeadline = QDeadlineTimer(handedOff ? 350 : 120);
                    return;
                }

                if (!matchesTarget(foreground, target)) {
                    if (state->reachedTarget || state->foregroundDeadline.hasExpired()) {
                        finish(true);
                        return;
                    }
                    return;
                }
                if (!state->reachedTarget) {
                    state->reachedTarget = true;
                    state->settle = QDeadlineTimer(50);
                    return;
                }
                if (!state->settle.hasExpired()) return;
                if (anyModifierPressed()) {
                    finish(true);
                    return;
                }
                finish(!paste(target, writtenSequence));
            });
            timer->start(15);
            return;
        }
    }
#else
    Q_UNUSED(destination)
    Q_UNUSED(writtenSequence)
#endif
    if (source) source->hide();
    if (onSkipped) onSkipped();
}
