/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "intro/intro_start.h"

#include "intro/intro_phone.h"
#include "intro/intro_qr.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"

namespace Intro {
namespace details {

StartWidget::StartWidget(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data)
: Step(parent, account, data, true)
, _brandLogo(this) {
	setMouseTracking(true);
	SetupAuthBrandLogo(_brandLogo.data(), IntroCoverLogoSize());
	updateLogoGeometry();
	_brandLogo->show();
	setTitleText(rpl::single(u"发电报"_q));
	setDescriptionText(rpl::single(u"安全、流畅的私密即时通讯\n电脑与手机多端实时同步，随时畅聊"_q));
	show();
}

void StartWidget::resizeEvent(QResizeEvent *e) {
	Step::resizeEvent(e);
	updateLogoGeometry();
}

void StartWidget::updateLogoGeometry() {
	const auto logoSize = IntroCoverLogoSize();
	_brandLogo->moveToLeft(
		(width() - logoSize) / 2,
		IntroCoverLogoTop());
}

void StartWidget::submit() {
	account().destroyStaleAuthorizationKeys();
	goNext<PhoneWidget>();
}

rpl::producer<QString> StartWidget::nextButtonText() const {
	return rpl::single(u"开始使用发电报"_q);
}

rpl::producer<> StartWidget::nextButtonFocusRequests() const {
	return _nextButtonFocusRequests.events();
}

void StartWidget::activate() {
	Step::activate();
	updateLogoGeometry();
	_brandLogo->show();
	setInnerFocus();
}

void StartWidget::setInnerFocus() {
	_nextButtonFocusRequests.fire({});
}

} // namespace details
} // namespace Intro
