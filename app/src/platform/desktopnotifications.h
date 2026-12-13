#pragma once

#include "automation/runcoordinator.h"

#include <QPointer>
#include <functional>
#include <memory>

class QWidget;

enum class NotificationDispatchStatus {
    Requested,
    Unavailable
};

// The main window supplies screen placement and lifetime, never visibility.
// Requested means the in-process presenter accepted this result.
class DesktopNotificationService final
{
public:
    using Sink = std::function<NotificationDispatchStatus(const RunNotification &)>;

    using Activation = std::function<void(const RunNotification &)>;
    explicit DesktopNotificationService(QWidget *window = nullptr, Activation activate = {});
    explicit DesktopNotificationService(Sink sink);
    ~DesktopNotificationService();

    NotificationDispatchStatus dispatch(const RunNotification &notification);
    void preview();
    static QString resultPhrase(RunOutcomeKind outcome);

private:
    class Popup;
    QPointer<QWidget> window_;
    std::unique_ptr<Popup> popup_;
    Sink sink_;
    Activation activate_;
};
