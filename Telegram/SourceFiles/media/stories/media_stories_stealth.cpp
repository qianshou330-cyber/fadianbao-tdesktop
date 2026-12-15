/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/stories/media_stories_stealth.h"

namespace Media::Stories {

void SetupStealthMode(
		std::shared_ptr<ChatHelpers::Show> show,
		StealthModeDescriptor descriptor) {
	Q_UNUSED(show);
	if (descriptor.onActivated) {
		descriptor.onActivated();
	}
}

void AddStealthModeMenu(
		const Ui::Menu::MenuCallback &add,
		not_null<PeerData*> peer,
		not_null<Window::SessionController*> controller,
		Fn<void()> onActivated) {
	// Hidden under D7: Stealth Mode is a paywall feature not used in FaDianBao.
	Q_UNUSED(add);
	Q_UNUSED(peer);
	Q_UNUSED(controller);
	Q_UNUSED(onActivated);
}

QString TimeLeftText(int left) {
	Expects(left >= 0);

	const auto hours = left / 3600;
	const auto minutes = (left % 3600) / 60;
	const auto seconds = left % 60;
	const auto zero = QChar('0');
	if (hours) {
		return u"%1:%2:%3"_q
			.arg(hours)
			.arg(minutes, 2, 10, zero)
			.arg(seconds, 2, 10, zero);
	} else if (minutes) {
		return u"%1:%2"_q.arg(minutes).arg(seconds, 2, 10, zero);
	}
	return u"0:%1"_q.arg(left, 2, 10, zero);
}

} // namespace Media::Stories
