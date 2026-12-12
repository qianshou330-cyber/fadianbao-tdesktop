/*
This file is part of FaDianBao Desktop (based on Telegram Desktop).
Keeping mutable version constants in a single .cpp unit prevents bumping
AppVersion / AppVersionStr from invalidating core/version.h, MSVC PCH,
and 250+ downstream translation units in ccache.
*/
#include "core/version.h"

const int AppVersion = 4000010;
const char * const AppVersionStr = "4.0.10";
