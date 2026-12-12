#include "clipboardpaste.h"
#include <QApplication>
#include <QDeadlineTimer>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <memory>
#include <optional>

#ifdef Q_OS_WIN
#include <windows.h>

namespace {
struct ExternalWindow {
    HWND handle = nullptr;
    DWORD process = 0;
    DWORD thread = 0;
};

ExternalWindow previous;
ExternalWindow shortcutOrigin;
ExternalWindow ocrOrigin;

ExternalWindow externalWindow(HWND window)
{
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(window,&process);
    if (!thread || process==GetCurrentProcessId()) return {};
    // Taskbar and desktop activation can intervene when opening the tray menu.
    wchar_t name[64]{};
    GetClassNameW(window,name,64);
    const QString type = QString::fromWCharArray(name);
    if (window==GetShellWindow() || type=="Shell_TrayWnd" || type=="Shell_SecondaryTrayWnd"
        || type=="NotifyIconOverflowWindow" || type=="TopLevelWindowForOverflowXamlIsland" || type=="WorkerW") return {};
    return {window,process,thread};
}

void CALLBACK foregroundChanged(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD)
{
    const auto target = externalWindow(window);
    if (target.handle) previous = target;
}

struct ForegroundTracker {
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,
        foregroundChanged,0,0,WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    ForegroundTracker() { if (hook) previous = externalWindow(GetForegroundWindow()); }
    ~ForegroundTracker() { if (hook) UnhookWinEvent(hook); }
};

bool available(const ExternalWindow &target)
{
    DWORD process = 0;
    return target.handle && GetWindowThreadProcessId(target.handle,&process)==target.thread
        && process==target.process && IsWindowVisible(target.handle) && !IsIconic(target.handle);
}

bool anyModifierPressed()
{
    for (const int key : {VK_CONTROL,VK_MENU,VK_SHIFT,VK_LWIN,VK_RWIN})
        if (GetAsyncKeyState(key) & 0x8000) return true;
    return false;
}

bool paste(const ExternalWindow &target, DWORD sequence)
{
    if (!available(target) || GetForegroundWindow()!=target.handle
        || sequence==0 || GetClipboardSequenceNumber()!=sequence || anyModifierPressed()) return false;

    INPUT keys[4]{};
    for (auto &key : keys) key.type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[3].ki.wVk = VK_CONTROL;
    keys[1].ki.wVk = keys[2].ki.wVk = 'V';
    keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    const UINT sent = SendInput(4,keys,sizeof(INPUT));
    // Release any key this call pressed if Windows accepted only part of the chord.
    if (sent==1 || sent==3) SendInput(1,keys+3,sizeof(INPUT));
    else if (sent==2) SendInput(2,keys+2,sizeof(INPUT));
    return sent==4;
}
}
#endif

void ClipboardPaste::setTrackingEnabled(bool enabled)
{
#ifdef Q_OS_WIN
    if (QApplication::platformName()=="windows") {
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
        auto &target = origin == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        target = externalWindow(GetForegroundWindow());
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
    if (QApplication::platformName()=="windows") {
        static QPointer<QTimer> pendingPaste;
        if (pendingPaste) {
            pendingPaste->stop();
            pendingPaste->deleteLater();
            pendingPaste.clear();
        }
        const auto target = destination == Target::PreviousWindow ? previous
            : destination == Target::OcrOrigin ? ocrOrigin : shortcutOrigin;
        DWORD foregroundProcess = 0;
        GetWindowThreadProcessId(GetForegroundWindow(),&foregroundProcess);
        const bool ready = source && writtenSequence && GetClipboardSequenceNumber()==writtenSequence
            && foregroundProcess==GetCurrentProcessId() && available(target);
        if (ready) {
            // If hotkey modifiers (e.g. Alt from Alt+1..9) are still held, keep our source window
            // in the foreground until they are released so the target app never receives a stray
            // Alt key-up that would focus its menu bar instead of its editor.
            enum class Phase { WaitingModifiers, WaitingForeground };
            const bool deferHandoff = anyModifierPressed();
            if (!deferHandoff) {
                const bool switched = SetForegroundWindow(target.handle) != FALSE;
                source->hide();
                if (!switched) {
                    onSkipped();
                    return;
                }
            }
            struct State {
                Phase phase;
                QDeadlineTimer modifierDeadline;
                QDeadlineTimer settle;
                QDeadlineTimer foregroundDeadline;
            };
            auto state = std::make_shared<State>(State{
                deferHandoff ? Phase::WaitingModifiers : Phase::WaitingForeground,
                QDeadlineTimer(800),
                QDeadlineTimer(50),
                QDeadlineTimer(250),
            });
            auto *timer = new QTimer(source);
            pendingPaste = timer;
            QObject::connect(timer, &QTimer::timeout, source,
                    [timer, source, target, writtenSequence, onSkipped, state] {
                const auto finish = [&](bool skip) {
                    timer->stop();
                    timer->deleteLater();
                    if (skip) onSkipped();
                };
                if (!available(target) || GetClipboardSequenceNumber() != writtenSequence) {
                    if (source->isVisible()) source->hide();
                    finish(true);
                    return;
                }
                const HWND foreground = GetForegroundWindow();
                DWORD fgProcess = 0;
                if (foreground) GetWindowThreadProcessId(foreground, &fgProcess);

                if (state->phase == Phase::WaitingModifiers) {
                    if (!source->isVisible() || fgProcess != GetCurrentProcessId()) {
                        if (source->isVisible()) source->hide();
                        finish(true);
                        return;
                    }
                    if (anyModifierPressed()) {
                        if (state->modifierDeadline.hasExpired()) {
                            source->hide();
                            finish(true);
                        }
                        return;
                    }
                    const bool switched = SetForegroundWindow(target.handle) != FALSE;
                    source->hide();
                    if (!switched) {
                        finish(true);
                        return;
                    }
                    state->phase = Phase::WaitingForeground;
                    state->settle = QDeadlineTimer(50);
                    state->foregroundDeadline = QDeadlineTimer(250);
                    return;
                }

                if (source->isVisible()) {
                    finish(true);
                    return;
                }
                if (foreground != target.handle) {
                    const bool stillTransitioning = !foreground || fgProcess == GetCurrentProcessId();
                    if (stillTransitioning && !state->foregroundDeadline.hasExpired()) return;
                    finish(true);
                    return;
                }
                if (!state->settle.hasExpired()) return;
                if (anyModifierPressed()) {
                    finish(true);
                    return;
                }
                finish(!paste(target, writtenSequence));
            });
            timer->start(20);
            return;
        }
    }
#else
    Q_UNUSED(destination)
    Q_UNUSED(writtenSequence)
#endif
    if (source) source->hide();
    onSkipped();
}
