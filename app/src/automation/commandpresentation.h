#pragma once

#include <QString>
#include "../data/appdatabase.h"

namespace CommandPresentation {
QString toolTip(const AppDatabase::ToolCommand &command);
QString notificationPreferenceHint(const AppDatabase::ToolCommand &command);
}