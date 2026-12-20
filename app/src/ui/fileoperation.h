#pragma once

#include <QString>
#include <functional>

class QWidget;

// Cancelling keeps the modal owner and worker inputs alive through cleanup.
namespace FileOperation {
QString run(QWidget *parent, const QString &title, const QString &message,
            std::function<QString()> work, std::function<void()> cancel);
}
