/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QString>

namespace Ui::EditPeer {

constexpr auto kMaxGroupChannelTitle = 128;
constexpr auto kMaxUserFirstLastName = 64;
constexpr auto kMaxChannelDescription = 255;
constexpr auto kMinUsernameLength = 5;
constexpr auto kMaxUsernameLength = 32;
constexpr auto kUsernameCheckTimeout = crl::time(200);

[[nodiscard]] inline bool IsValidFdbUsername(const QString &username) {
	const auto len = int(username.size());
	if (len < kMinUsernameLength || len > kMaxUsernameLength) {
		return false;
	}
	const auto first = username.at(0);
	const auto isAsciiLetter = [](QChar ch) {
		return (ch >= QChar('A') && ch <= QChar('Z'))
			|| (ch >= QChar('a') && ch <= QChar('z'));
	};
	if (!isAsciiLetter(first)) {
		return false;
	}
	for (auto i = 1; i < len; ++i) {
		const auto ch = username.at(i);
		if (!isAsciiLetter(ch)
			&& (ch < QChar('0') || ch > QChar('9'))
			&& ch != QChar('_')) {
			return false;
		}
	}
	return true;
}

} // namespace Ui::EditPeer
