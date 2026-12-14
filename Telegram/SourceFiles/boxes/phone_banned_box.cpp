/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/phone_banned_box.h"

#include "base/platform/base_platform_info.h"
#include "base/qthelp_url.h" // qthelp::url_encode
#include "core/click_handler_types.h" // UrlClickHandler
#include "core/version.h"
#include "lang/lang_keys.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_controller.h"

namespace Ui {

void ShowPhoneBannedError(
		not_null<Window::Controller*> controller,
		const QString &phone) {
	(void)phone;
	controller->show(
		Ui::MakeInformBox(
			u"该账号或手机号已被禁用，如需帮助请联系系统管理员。"_q),
		Ui::LayerOption::CloseOther);
}

} // namespace Ui
