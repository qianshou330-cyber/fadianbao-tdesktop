/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/const_string.h"

#define TDESKTOP_REQUESTED_ALPHA_VERSION (0ULL)

#ifdef TDESKTOP_ALLOW_CLOSED_ALPHA
#define TDESKTOP_ALPHA_VERSION TDESKTOP_REQUESTED_ALPHA_VERSION
#else // TDESKTOP_ALLOW_CLOSED_ALPHA
#define TDESKTOP_ALPHA_VERSION (0ULL)
#endif // TDESKTOP_ALLOW_CLOSED_ALPHA

// used in Updater.cpp and Setup.iss for Windows
constexpr auto AppId = "{8F4E2D91-7B3A-4C62-9A1E-FDB400000001}"_cs;
constexpr auto AppNameOld = "FaDianBao Win (Unofficial)"_cs;
constexpr auto AppName = "FaDianBao"_cs;
constexpr auto AppFile = "FaDianBao"_cs;
// Mutable version constants live in core/version_values.cpp so bumping
// release versions preserves MSVC PCH & ccache hits across 250+ .cpp files.
extern const int AppVersion;
extern const char * const AppVersionStr;
constexpr auto AppBetaVersion = false;
constexpr auto AppAlphaVersion = TDESKTOP_ALPHA_VERSION;
