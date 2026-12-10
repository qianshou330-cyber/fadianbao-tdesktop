/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "intro/intro_phone.h"

#include "boxes/abstract_box.h"
#include "core/application.h"
#include "intro/intro_signup.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "mtproto/mtp_instance.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"

#include "styles/style_intro.h"

#include <algorithm>

namespace Intro {
namespace details {
namespace {

constexpr auto kAuthLogoSize = 52;

[[nodiscard]] QPixmap LoadAuthLogoPixmap() {
	const auto ratio = style::DevicePixelRatio();
	auto img = QImage(u":/gui/art/logo_256.png"_q);
	if (img.isNull()) {
		return QPixmap();
	}
	const auto scaledPx = kAuthLogoSize * ratio;
	img = img.scaled(
		scaledPx,
		scaledPx,
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);
	auto pixmap = Ui::PixmapFromImage(std::move(img));
	pixmap.setDevicePixelRatio(ratio);
	return pixmap;
}

} // namespace

PhoneWidget::PhoneWidget(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data)
: Step(parent, account, data)
, _brandLogo(this)
, _username(this, st::introName, rpl::single(u"账号 / 用户名 / 手机号"_q))
, _password(this, st::introPassword, rpl::single(u"密码"_q)) {
	_brandLogo->resize(kAuthLogoSize, kAuthLogoSize);
	_brandLogo->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto logoPixmap = _brandLogo->lifetime().make_state<QPixmap>(
		LoadAuthLogoPixmap());
	_brandLogo->paintRequest(
	) | rpl::on_next([=] {
		if (logoPixmap->isNull()) {
			return;
		}
		auto p = QPainter(_brandLogo.data());
		auto hq = PainterHighQualityEnabler(p);
		p.drawPixmap(
			QRect(0, 0, kAuthLogoSize, kAuthLogoSize),
			*logoPixmap);
	}, _brandLogo->lifetime());

	_username->setAccessibleName(u"账号 / 用户名 / 手机号"_q);
	_password->setAccessibleName(u"密码"_q);

	_username->changes(
	) | rpl::on_next([=] {
		hideError();
	}, _username->lifetime());
	_username->submits(
	) | rpl::on_next([=] {
		if (_password->getLastText().isEmpty()) {
			_password->setFocus();
		} else {
			submit();
		}
	}, _username->lifetime());

	connect(_password, &Ui::PasswordInput::changed, [=] { hideError(); });
	connect(_password, &Ui::PasswordInput::submitted, [=] { submit(); });

	setTabOrder(_username, _password);

	setTitleText(rpl::single(u"登录发电报"_q));
	setDescriptionText(rpl::single(
		u"请输入您的发电报账号与密码登录"_q));
	setErrorCentered(true);
	setupSignupLink();
}

QString PhoneWidget::accessibilityName() {
	return u"登录发电报"_q;
}

rpl::producer<QString> PhoneWidget::nextButtonText() const {
	return rpl::single(u"登录"_q);
}

void PhoneWidget::setupSignupLink() {
	const auto toSignup = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"没有账号？立即注册（短信验证码 / 邀请码）"_q);
	toSignup->setAccessibleName(u"没有账号？立即注册（短信验证码 / 邀请码）"_q);
	_toSignup = toSignup;
	toSignup->show();

	rpl::combine(
		sizeValue(),
		toSignup->widthValue()
	) | rpl::on_next([=](QSize size, int linkWidth) {
		toSignup->moveToLeft(
			(size.width() - linkWidth) / 2,
			contentTop() + st::introNextTop + st::introNextButton.height + 16);
	}, toSignup->lifetime());

	toSignup->setClickedCallback([=] {
		goNext<SignupWidget>();
	});
}

void PhoneWidget::resizeEvent(QResizeEvent *e) {
	Step::resizeEvent(e);
	const auto logoTop = std::max(14, contentTop() - kAuthLogoSize - 14);
	_brandLogo->moveToLeft((width() - kAuthLogoSize) / 2, logoTop);
	const auto firstTop = contentTop() + st::introStepFieldTop - 8;
	const auto secondTop = firstTop + st::introName.heightMin + st::introPhoneTop + 2;
	_username->moveToLeft(contentLeft(), firstTop);
	_password->moveToLeft(contentLeft(), secondTop);
}

void PhoneWidget::submit() {
	if (_sentRequest || isHidden()) {
		return;
	}
	const auto username = _username->getLastText().trimmed();
	const auto password = _password->getLastText();
	if (username.isEmpty()) {
		_username->showError();
		showError(rpl::single(u"请输入账号 / 用户名 / 手机号"_q));
		_username->setFocus();
		return;
	}
	if (password.isEmpty()) {
		_password->showError();
		showError(rpl::single(u"请输入密码"_q));
		_password->setFocus();
		return;
	}

	cancelNearestDcRequest();
	hideError();

	api().instance().setUserPhone(username);
	_sentRequest = api().request(MTPauth_SignIn(
		MTP_flags(MTPauth_SignIn::Flag::f_phone_code),
		MTP_string(username),
		MTP_string(u"fdb-login"_q),
		MTP_string(password),
		MTP_emailVerificationCode(MTP_string(QString()))
	)).done([=](const MTPauth_Authorization &result) {
		loginSubmitDone(result);
	}).fail([=](const MTP::Error &error) {
		loginSubmitFail(error);
	}).handleFloodErrors().send();
}

void PhoneWidget::loginSubmitDone(const MTPauth_Authorization &result) {
	_sentRequest = 0;
	finish(result);
}

void PhoneWidget::loginSubmitFail(const MTP::Error &error) {
	_sentRequest = 0;
	const auto &err = error.type();
	if (err == u"PHONE_CODE_INVALID"_q || err == u"PASSWORD_HASH_INVALID"_q) {
		_password->showError();
		showError(rpl::single(u"账号或密码错误，请重新输入"_q));
		_password->setFocus();
	} else if (err == u"PHONE_NUMBER_BANNED"_q || err == u"USER_DEACTIVATED_BAN"_q) {
		showError(rpl::single(u"该账号已被管理员禁用"_q));
	} else if (err == u"PHONE_NUMBER_UNOCCUPIED"_q) {
		_username->showError();
		showError(rpl::single(u"账号不存在，请先注册账号"_q));
		_username->setFocus();
	} else if (MTP::IsFloodError(error)) {
		showError(rpl::single(u"请求过于频繁，请稍后再试"_q));
	} else if (!MTP::IgnoreError(error)) {
		showError(rpl::single(err));
	}
}

void PhoneWidget::selectCountry(const QString &country) {
	Q_UNUSED(country);
}

void PhoneWidget::setInnerFocus() {
	if (_username->getLastText().isEmpty()) {
		_username->setFocusFast();
	} else {
		_password->setFocusFast();
	}
}

void PhoneWidget::activate() {
	Step::activate();
	showChildren();
	setInnerFocus();
}

void PhoneWidget::finished() {
	Step::finished();
	cancelled();
	apiClear();
}

void PhoneWidget::cancelled() {
	api().request(base::take(_sentRequest)).cancel();
}

} // namespace details
} // namespace Intro
