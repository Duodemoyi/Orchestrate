#pragma once
#include <QAbstractNativeEventFilter>
#include <QKeySequence>
#include <QObject>
#include <functional>

struct ShortcutDefinition {
    QString settingPrefix;
    QString objectPrefix;
    QString label;
    Qt::Key defaultLetter;
    bool defaultEnabled;
};

namespace Shortcuts {
inline const ShortcutDefinition Main{"global_shortcut", "globalShortcut", QStringLiteral("主窗口快捷键"), Qt::Key_X, true};
inline const ShortcutDefinition ScreenOcr{"screen_ocr", "screenOcr", QStringLiteral("截图识字快捷键"), Qt::Key_S, false};
inline const ShortcutDefinition Clipboard{"quick_clipboard", "quickClipboard", QStringLiteral("快捷剪贴板快捷键"), Qt::Key_D, false};
}

// GUI-thread ownership; no hooks, polling or input replay.
class GlobalShortcut final : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT
public:
    GlobalShortcut(bool enabled, const QString &savedBinding, QObject *parent = nullptr,
                   const ShortcutDefinition &definition = Shortcuts::Main);
    const ShortcutDefinition &definition() const { return definition_; }
    ~GlobalShortcut() override;
    bool apply(bool enabled, QKeyCombination binding, const std::function<bool(QString *)> &save = {});
    bool enabled() const { return enabled_; }
    QKeyCombination binding() const { return binding_; }
    bool isRegistered() const { return id_ != 0; }
    static QString text(QKeyCombination binding);
    // Successful changes clear the status. A non-empty status explains the latest failure.
    QString status() const { return status_; }
    bool hasError() const { return !status_.isEmpty(); }
    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;
signals:
    void activated();
    void statusChanged(const QString &status);
private:
    friend class GlobalShortcutTest; // Deliver WM_HOTKEY in tests without synthesizing keyboard input.
    void release();
    bool reportFailure(QString message);
    const ShortcutDefinition definition_;
    bool enabled_;
    QKeyCombination binding_;
    unsigned short id_ = 0;
    QString status_;
};
