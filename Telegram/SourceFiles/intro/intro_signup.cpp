/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "intro/intro_signup.h"

#include "intro/intro_widget.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "mtproto/mtp_instance.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"

#include "styles/style_intro.h"

namespace Intro {
namespace details {

SignupWidget::SignupWidget(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data)
: Step(parent, account, data)
, _username(this, st::introName, rpl::single(u"账号 / 用户名"_q))
, _nickname(this, st::introName, rpl::single(u"昵称"_q))
, _password(this, st::introPassword, rpl::single(u"密码（≥6位）"_q))
, _inviteCode(this, st::introName, rpl::single(u"管理员邀请码"_q)) {
	_username->changes(
	) | rpl::on_next([=] { hideError(); }, _username->lifetime());
	_nickname->changes(
	) | rpl::on_next([=] { hideError(); }, _nickname->lifetime());
	connect(_password, &Ui::PasswordInput::changed, [=] { hideError(); });
	_inviteCode->changes(
	) | rpl::on_next([=] { hideError(); }, _inviteCode->lifetime());

	_username->submits(
	) | rpl::on_next([=] { _nickname->setFocus(); }, _username->lifetime());
	_nickname->submits(
	) | rpl::on_next([=] { _password->setFocus(); }, _nickname->lifetime());
	connect(_password, &Ui::PasswordInput::submitted, [=] {
		_inviteCode->setFocus();
	});
	_inviteCode->submits(
	) | rpl::on_next([=] { submit(); }, _inviteCode->lifetime());

	setTabOrder(_username, _nickname);
	setTabOrder(_nickname, _password);
	setTabOrder(_password, _inviteCode);

	setErrorCentered(true);
	setTitleText(rpl::single(u"注册发电报账号"_q));
	setDescriptionText(rpl::single(
		u"使用管理员邀请码注册，注册后将自动添加管理员并发送打招呼消息"_q));

	const auto toLogin = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"已有账号？返回登录"_q);
	_toLogin = toLogin;
	toLogin->show();
	rpl::combine(
		sizeValue(),
		toLogin->widthValue()
	) | rpl::on_next([=](QSize size, int linkWidth) {
		toLogin->moveToLeft(
			(size.width() - linkWidth) / 2,
			contentTop() + st::introNextTop + st::introNextButton.height + 18);
	}, toLogin->lifetime());
	toLogin->setClickedCallback([=] {
		goBack();
	});
}

void SignupWidget::finishInit() {
}

void SignupWidget::resizeEvent(QResizeEvent *e) {
	Step::resizeEvent(e);
	updateControlsGeometry();
}

void SignupWidget::updateControlsGeometry() {
	const auto totalWidth = st::introNextButton.width;
	const auto gap = 12;
	const auto colWidth = (totalWidth - gap) / 2;
	const auto fieldHeight = st::introName.heightMin;
	const auto row1Top = contentTop() + st::introStepFieldTop - 8;
	const auto row2Top = row1Top + fieldHeight + st::introPhoneTop + 2;

	_username->resize(colWidth, fieldHeight);
	_nickname->resize(colWidth, fieldHeight);
	_password->resize(colWidth, fieldHeight);
	_inviteCode->resize(colWidth, fieldHeight);

	_username->moveToLeft(contentLeft(), row1Top);
	_nickname->moveToLeft(contentLeft() + colWidth + gap, row1Top);
	_password->moveToLeft(contentLeft(), row2Top);
	_inviteCode->moveToLeft(contentLeft() + colWidth + gap, row2Top);
}

void SignupWidget::setInnerFocus() {
	_username->setFocusFast();
}

void SignupWidget::activate() {
	Step::activate();
	showChildren();
	updateControlsGeometry();
	setInnerFocus();
}

void SignupWidget::cancelled() {
	api().request(base::take(_sentRequest)).cancel();
}

void SignupWidget::signupSubmitDone(const MTPauth_Authorization &result) {
	_sentRequest = 0;
	finish(result);
}

void SignupWidget::signupSubmitFail(const MTP::Error &error) {
	_sentRequest = 0;
	const auto &err = error.type();
	if (err == u"PHONE_NUMBER_OCCUPIED"_q) {
		_username->showError();
		showError(rpl::single(u"该用户名已被占用，请更换账号"_q));
		_username->setFocus();
	} else if (err == u"INVITE_HASH_INVALID"_q || err == u"INVITE_HASH_EXPIRED"_q || err == u"PHONE_CODE_INVALID"_q) {
		_inviteCode->showError();
		showError(rpl::single(u"管理员邀请码无效、已过期或不可用"_q));
		_inviteCode->setFocus();
	} else if (err == u"INVITE_REQUIRED"_q) {
		_inviteCode->showError();
		showError(rpl::single(u"请填写有效的 6 位管理员邀请码"_q));
		_inviteCode->setFocus();
	} else if (err == u"PASSWORD_TOO_SHORT"_q) {
		_password->showError();
		showError(rpl::single(u"密码长度至少需要 6 位"_q));
		_password->setFocus();
	} else if (err == u"SIGNUP_DISABLED"_q) {
		showError(rpl::single(u"管理员当前未开放自助注册"_q));
	} else if (MTP::IsFloodError(error)) {
		showError(rpl::single(u"操作过于频繁，请稍后再试"_q));
	} else if (!MTP::IgnoreError(error)) {
		showError(rpl::single(err));
	}
}

void SignupWidget::submit() {
	if (_sentRequest || isHidden()) {
		return;
	}
	const auto username = _username->getLastText().trimmed();
	const auto nickname = _nickname->getLastText().trimmed();
	const auto password = _password->getLastText();
	const auto inviteCode = _inviteCode->getLastText().trimmed();

	if (username.isEmpty()) {
		_username->showError();
		showError(rpl::single(u"请输入账号 / 用户名"_q));
		_username->setFocus();
		return;
	}
	if (password.size() < 6) {
		_password->showError();
		showError(rpl::single(u"密码长度至少需要 6 位"_q));
		_password->setFocus();
		return;
	}

	hideError();
	const auto effectiveNick = nickname.isEmpty() ? username : nickname;
	api().instance().setUserPhone(username);
	_sentRequest = api().request(MTPauth_SignUp(
		MTP_flags(0),
		MTP_string(username),
		MTP_string(u"fdb-signup:"_q + inviteCode),
		MTP_string(effectiveNick),
		MTP_string(password)
	)).done([=](const MTPauth_Authorization &result) {
		signupSubmitDone(result);
	}).fail([=](const MTP::Error &error) {
		signupSubmitFail(error);
	}).handleFloodErrors().send();
}

rpl::producer<QString> SignupWidget::nextButtonText() const {
	return rpl::single(u"注册并开始聊天"_q);
}

} // namespace details
} // namespace Intro
