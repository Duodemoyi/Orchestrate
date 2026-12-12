#pragma once

class QIcon;
class QString;

// Maintain only the shortcut created by this portable installation.
namespace PortableLauncher {
bool sync(const QString &executable, const QIcon &icon);
}
