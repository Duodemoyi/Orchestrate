#pragma once

#include <functional>
#include <QtTypes>

class QWidget;

namespace ClipboardPaste {
enum class Target { PreviousWindow, ShortcutOrigin, OcrOrigin };
void setTrackingEnabled(bool enabled);
// Pin the foreground window before the picker takes focus.
void rememberCurrentTarget(Target origin);
// Carry an existing external target when chaining from the quick picker into OCR.
void inheritTarget(Target destination, Target source);
// Called while the source still has focus. Hides the source once any held hotkey
// modifiers have been released so the target window never receives a stray Alt key-up.
void request(QWidget *source, quint32 writtenSequence, Target target, std::function<void()> onSkipped);
}
