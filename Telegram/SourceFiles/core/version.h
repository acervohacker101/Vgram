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
constexpr auto AppId = "{53F49750-6209-4FBF-9CA8-7A333C87D666}"_cs;
constexpr auto AppNameOld = "AyuGram for Windows"_cs;
// Vgram: also the %APPDATA% fallback folder when the exe dir is read-only,
// the tray tooltip and the notification title. AppNameOld is kept as-is on
// purpose: logs.cpp moves data from the "old" folder into the new one, and
// it must never pick up a real AyuGram Desktop installation.
constexpr auto AppName = "Vgram Desktop"_cs;
constexpr auto AppFile = "Vgram"_cs; // Startup-folder shortcut name
constexpr auto AppVersion = 7002010;
constexpr auto AppVersionStr = "7.2.10";
constexpr auto AppBetaVersion = false;
constexpr auto AppAlphaVersion = TDESKTOP_ALPHA_VERSION;
