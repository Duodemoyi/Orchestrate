#pragma once
#include "data/appdatabase.h"

namespace DemoRecord {
bool importRecord(AppDatabase &database, AppDatabase::WorkRecord *record, QString *error);
}
