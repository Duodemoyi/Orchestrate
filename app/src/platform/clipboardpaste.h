#pragma once

#include <functional>
#include <QString>
#include <QtTypes>

class QWidget;

namespace ClipboardPaste {
enum class Target { PreviousWindow, ShortcutOrigin, OcrOrigin };
void setTrackingEnabled(bool enabled);
// Pin the foreground window before Orchestrate takes focus.
// PreviousWindow only records valid external windows and never clears an existing one.
void rememberCurrentTarget(Target origin);
// Carry an existing external target when chaining from the quick picker into OCR.
void inheritTarget(Target destination, Target source);
// Called while the source still has focus. Hides the source once any held hotkey
// modifiers, Enter key, or primary mouse button have been released so the target
// window never receives a stray key-up or mouse release.
void request(QWidget *source, quint32 writtenSequence, Target target, std::function<void()> onSkipped = {});
bool isIgnoredWindowClass(const QString &className);
bool isIgnoredShellHostProcess(const QString &executableName);
bool isIgnoredTargetWindow(const QString &className, const QString &executableName);
}
