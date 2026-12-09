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

#include <QtCore/QUrl>
#include <algorithm>

namespace Intro {
namespace details {
namespace {

constexpr auto kDefaultSmsCooldownSeconds = 60;

[[nodiscard]] QString NormalizePhone(const QString &raw) {
	auto out = QString();
	out.reserve(raw.size());
	for (const auto ch : raw) {
		if (!ch.isSpace() && ch != QChar('-')) {
			out.append(ch);
		}
	}
	if (out.startsWith(u"+86"_q) && out.size() == 14) {
		out = out.mid(3);
	}
	return out;
}

[[nodiscard]] bool IsValidChinaMobile(const QString &phone) {
	if (phone.size() != 11
		|| phone[0] != QChar('1')
		|| phone[1] < QChar('3')
		|| phone[1] > QChar('9')) {
		return false;
	}
	for (const auto ch : phone) {
		if (ch < QChar('0') || ch > QChar('9')) {
			return false;
		}
	}
	return true;
}

} // namespace

SignupWidget::SignupWidget(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data)
: Step(parent, account, data)
, _phone(this, st::introSignupField, rpl::single(u"手机号（11位）"_q))
, _smsCode(this, st::introSignupField, rpl::single(u"6位短信验证码"_q))
, _smsButtonText(u"获取验证码"_q)
, _sendSmsBtn(this, _smsButtonText.value(), st::introSignupSmsButton)
, _username(this, st::introSignupField, rpl::single(u"用户名（选填，默认手机号）"_q))
, _nickname(this, st::introSignupField, rpl::single(u"昵称（选填）"_q))
, _password(this, st::introSignupField, rpl::single(u"密码（≥6位）"_q))
, _inviteCode(this, st::introSignupField, rpl::single(u"管理员邀请码（选填）"_q))
, _smsTimer([=] { onSmsTimerTick(); }) {
	_phone->setMaxLength(16);
	_smsCode->setMaxLength(6);

	_phone->setAccessibleName(u"手机号（11位）"_q);
	_smsCode->setAccessibleName(u"6位短信验证码"_q);
	_sendSmsBtn->setAccessibleName(u"获取验证码"_q);
	_username->setAccessibleName(u"用户名（选填，默认手机号）"_q);
	_nickname->setAccessibleName(u"昵称（选填）"_q);
	_password->setAccessibleName(u"密码（≥6位）"_q);
	_inviteCode->setAccessibleName(u"管理员邀请码（选填）"_q);

	_phone->changes(
	) | rpl::on_next([=] { hideError(); }, _phone->lifetime());
	_smsCode->changes(
	) | rpl::on_next([=] { hideError(); }, _smsCode->lifetime());
	_username->changes(
	) | rpl::on_next([=] { hideError(); }, _username->lifetime());
	_nickname->changes(
	) | rpl::on_next([=] { hideError(); }, _nickname->lifetime());
	connect(_password, &Ui::PasswordInput::changed, [=] { hideError(); });
	_inviteCode->changes(
	) | rpl::on_next([=] { hideError(); }, _inviteCode->lifetime());

	_phone->submits(
	) | rpl::on_next([=] { _smsCode->setFocus(); }, _phone->lifetime());
	_smsCode->submits(
	) | rpl::on_next([=] { _username->setFocus(); }, _smsCode->lifetime());
	_username->submits(
	) | rpl::on_next([=] { _nickname->setFocus(); }, _username->lifetime());
	_nickname->submits(
	) | rpl::on_next([=] { _password->setFocus(); }, _nickname->lifetime());
	connect(_password, &Ui::PasswordInput::submitted, [=] {
		_inviteCode->setFocus();
	});
	_inviteCode->submits(
	) | rpl::on_next([=] { submit(); }, _inviteCode->lifetime());

	_sendSmsBtn->setClickedCallback([=] {
		sendSmsCode();
	});

	setTabOrder(_phone, _smsCode);
	setTabOrder(_smsCode, _sendSmsBtn);
	setTabOrder(_sendSmsBtn, _username);
	setTabOrder(_username, _nickname);
	setTabOrder(_nickname, _password);
	setTabOrder(_password, _inviteCode);

	setErrorCentered(true);
	setTitleText(rpl::single(u"注册发电报账号"_q));
	setDescriptionText(rpl::single(
		u"支持手机号短信验证码或管理员邀请码注册"_q));

	const auto toLogin = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"已有账号？返回登录"_q);
	toLogin->setAccessibleName(u"已有账号？返回登录"_q);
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
	// Geometry budget relative to contentTop():
	// Title [1..24], Description [34..54], Row1 [76..122], Row2 [129..175],
	// Row3 [182..228], Error [235..255], NextButton [266..308], ToLogin [326..346].
	const auto totalWidth = std::clamp(
		width() - 20,
		st::introNextButton.width,
		360);
	const auto formLeft = (width() - totalWidth) / 2;
	const auto colGap = 12;
	const auto colWidth = (totalWidth - colGap) / 2;
	const auto row1Gap = 8;
	const auto btnWidth = st::introSignupSmsButton.width;
	const auto btnHeight = st::introSignupSmsButton.height;
	const auto row1FieldsWidth = totalWidth - btnWidth - row1Gap * 2;
	const auto phoneWidth = (row1FieldsWidth * 53) / 100;
	const auto smsCodeWidth = row1FieldsWidth - phoneWidth;

	const auto fieldHeight = st::introSignupField.heightMin;
	const auto rowGap = 7;
	const auto row1Top = contentTop() + st::introStepFieldTop - 20;
	const auto row2Top = row1Top + fieldHeight + rowGap;
	const auto row3Top = row2Top + fieldHeight + rowGap;

	_phone->resize(phoneWidth, fieldHeight);
	_smsCode->resize(smsCodeWidth, fieldHeight);
	_sendSmsBtn->resize(btnWidth, btnHeight);
	_username->resize(colWidth, fieldHeight);
	_nickname->resize(colWidth, fieldHeight);
	_password->resize(colWidth, fieldHeight);
	_inviteCode->resize(colWidth, fieldHeight);

	_phone->moveToLeft(formLeft, row1Top);
	_smsCode->moveToLeft(formLeft + phoneWidth + row1Gap, row1Top);
	_sendSmsBtn->moveToLeft(
		formLeft + phoneWidth + row1Gap + smsCodeWidth + row1Gap,
		row1Top + fieldHeight - btnHeight - 2);

	_username->moveToLeft(formLeft, row2Top);
	_nickname->moveToLeft(formLeft + colWidth + colGap, row2Top);

	_password->moveToLeft(formLeft, row3Top);
	_inviteCode->moveToLeft(formLeft + colWidth + colGap, row3Top);
}

void SignupWidget::setInnerFocus() {
	_phone->setFocusFast();
}

void SignupWidget::activate() {
	Step::activate();
	showChildren();
	updateControlsGeometry();
	setInnerFocus();
}

void SignupWidget::finished() {
	Step::finished();
	cancelled();
	apiClear();
}

void SignupWidget::cancelled() {
	if (_sentRequest) {
		api().request(base::take(_sentRequest)).cancel();
	}
	if (_sendSmsRequest) {
		api().request(base::take(_sendSmsRequest)).cancel();
	}
	_smsTimer.cancel();
	_smsCooldownSeconds = 0;
	updateSmsButtonState();
}

void SignupWidget::sendSmsCode() {
	if (_sendSmsRequest || _smsCooldownSeconds > 0 || isHidden()) {
		return;
	}
	const auto phone = NormalizePhone(_phone->getLastText());
	if (!IsValidChinaMobile(phone)) {
		_phone->showError();
		showError(rpl::single(u"请输入正确的 11 位中国大陆手机号"_q));
		_phone->setFocus();
		return;
	}

	cancelNearestDcRequest();
	hideError();
	_sendSmsRequest = api().request(MTPauth_SendCode(
		MTP_string(u"sms:"_q + phone),
		MTP_int(ApiId),
		MTP_string(ApiHash),
		MTP_codeSettings(
			MTP_flags(0),
			MTPVector<MTPbytes>(),
			MTPstring(),
			MTPBool())
	)).done([=](const MTPauth_SentCode &result) {
		sendSmsDone(result);
	}).fail([=](const MTP::Error &error) {
		sendSmsFail(error);
	}).handleFloodErrors().send();
	updateSmsButtonState();
}

void SignupWidget::sendSmsDone(const MTPauth_SentCode &result) {
	_sendSmsRequest = 0;
	auto cooldown = kDefaultSmsCooldownSeconds;
	result.match([&](const MTPDauth_sentCode &data) {
		const auto timeout = data.vtimeout().value_or(kDefaultSmsCooldownSeconds);
		if (timeout > 0) {
			cooldown = timeout;
		}
	}, [](const MTPDauth_sentCodeSuccess &) {
	}, [](const MTPDauth_sentCodePaymentRequired &) {
	});
	hideError();
	startSmsCooldown(cooldown);
	_smsCode->setFocus();
}

void SignupWidget::sendSmsFail(const MTP::Error &error) {
	_sendSmsRequest = 0;
	const auto &err = error.type();
	if (err == u"PHONE_NUMBER_INVALID"_q) {
		_phone->showError();
		showError(rpl::single(u"手机号格式不正确，请输入 11 位中国大陆手机号"_q));
		_phone->setFocus();
	} else if (err == u"PHONE_NUMBER_OCCUPIED"_q) {
		_phone->showError();
		showError(rpl::single(u"该手机号已被注册，请直接登录或更换手机号"_q));
		_phone->setFocus();
	} else if (err == u"SMS_DISABLED"_q) {
		showError(rpl::single(u"管理员当前未开启短信注册，请使用管理员邀请码"_q));
	} else if (err == u"SMS_SEND_FAILED"_q) {
		showError(rpl::single(u"短信验证码发送失败，请稍后重试"_q));
	} else if (err.startsWith(u"FLOOD_WAIT_"_q)) {
		const auto seconds = err.mid(u"FLOOD_WAIT_"_q.size()).toInt();
		if (seconds > 0) {
			startSmsCooldown(seconds);
			showError(rpl::single(u"发送过于频繁，请 %1 秒后再试"_q.arg(seconds)));
		} else {
			showError(rpl::single(u"发送过于频繁，请稍后再试"_q));
		}
	} else if (MTP::IsFloodError(error)) {
		showError(rpl::single(u"发送过于频繁，请稍后再试"_q));
	} else if (!MTP::IgnoreError(error)) {
		showError(rpl::single(err));
	}
	updateSmsButtonState();
}

void SignupWidget::startSmsCooldown(int seconds) {
	_smsCooldownSeconds = std::max(seconds, 1);
	updateSmsButtonState();
	_smsTimer.callEach(1000);
}

void SignupWidget::onSmsTimerTick() {
	if (_smsCooldownSeconds > 0) {
		--_smsCooldownSeconds;
	}
	if (_smsCooldownSeconds <= 0) {
		_smsCooldownSeconds = 0;
		_smsTimer.cancel();
	}
	updateSmsButtonState();
}

void SignupWidget::updateSmsButtonState() {
	const auto busy = (_sendSmsRequest != 0);
	const auto cooling = (_smsCooldownSeconds > 0);
	const auto disabled = busy || cooling;
	if (busy) {
		_smsButtonText = u"发送中..."_q;
	} else if (cooling) {
		_smsButtonText = u"%1s后重发"_q.arg(_smsCooldownSeconds);
	} else {
		_smsButtonText = u"获取验证码"_q;
	}
	_sendSmsBtn->setDisabled(disabled);
	_sendSmsBtn->setAttribute(Qt::WA_TransparentForMouseEvents, disabled);
	_sendSmsBtn->setTextFgOverride(disabled
		? std::make_optional(st::windowSubTextFg->c)
		: std::nullopt);
}

void SignupWidget::signupSubmitDone(const MTPauth_Authorization &result) {
	_sentRequest = 0;
	finish(result);
}

void SignupWidget::signupSubmitFail(const MTP::Error &error) {
	_sentRequest = 0;
	const auto &err = error.type();
	if (err == u"SMS_REQUIRED"_q) {
		_smsCode->showError();
		showError(rpl::single(u"请先获取并填写 6 位短信验证码"_q));
		if (_phone->getLastText().trimmed().isEmpty()) {
			_phone->setFocus();
		} else {
			_smsCode->setFocus();
		}
	} else if (err == u"PHONE_CODE_INVALID"_q) {
		_smsCode->showError();
		showError(rpl::single(u"短信验证码错误，请重新核对"_q));
		_smsCode->setFocus();
	} else if (err == u"PHONE_CODE_EXPIRED"_q) {
		_smsCode->showError();
		showError(rpl::single(u"短信验证码已过期，请重新获取"_q));
		_smsCode->setFocus();
	} else if (err == u"PHONE_NUMBER_INVALID"_q) {
		_phone->showError();
		showError(rpl::single(u"手机号格式不正确，请输入 11 位中国大陆手机号"_q));
		_phone->setFocus();
	} else if (err == u"PHONE_NUMBER_OCCUPIED"_q) {
		if (_username->getLastText().trimmed().isEmpty()
			&& !_phone->getLastText().trimmed().isEmpty()) {
			_phone->showError();
			showError(rpl::single(u"该手机号已被注册，请更换手机号或直接登录"_q));
			_phone->setFocus();
		} else {
			_username->showError();
			showError(rpl::single(u"该手机号或用户名已被占用，请更换"_q));
			_username->setFocus();
		}
	} else if (err == u"INVITE_REQUIRED"_q) {
		_inviteCode->showError();
		showError(rpl::single(u"请填写有效的 6 位管理员邀请码"_q));
		_inviteCode->setFocus();
	} else if (err == u"INVITE_HASH_INVALID"_q || err == u"INVITE_HASH_EXPIRED"_q) {
		_inviteCode->showError();
		showError(rpl::single(u"管理员邀请码无效、已过期或不可用"_q));
		_inviteCode->setFocus();
	} else if (err == u"SMS_DISABLED"_q) {
		showError(rpl::single(u"管理员当前未开启短信注册，请使用管理员邀请码"_q));
	} else if (err == u"SMS_SEND_FAILED"_q) {
		showError(rpl::single(u"短信验证码服务暂不可用，请稍后重试"_q));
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
	const auto phone = NormalizePhone(_phone->getLastText());
	const auto smsCode = _smsCode->getLastText().trimmed();
	const auto username = _username->getLastText().trimmed();
	const auto nickname = _nickname->getLastText().trimmed();
	const auto password = _password->getLastText();
	const auto inviteCode = _inviteCode->getLastText().trimmed();

	const auto effectiveUsername = username.isEmpty() ? phone : username;
	if (effectiveUsername.isEmpty()) {
		_phone->showError();
		showError(rpl::single(u"请输入手机号或用户名"_q));
		_phone->setFocus();
		return;
	}
	if (!phone.isEmpty() && !IsValidChinaMobile(phone)) {
		_phone->showError();
		showError(rpl::single(u"请输入正确的 11 位中国大陆手机号"_q));
		_phone->setFocus();
		return;
	}
	if (!smsCode.isEmpty() && phone.isEmpty()) {
		_phone->showError();
		showError(rpl::single(u"请填写接收短信验证码的 11 位手机号"_q));
		_phone->setFocus();
		return;
	}
	if (password.size() < 6) {
		_password->showError();
		showError(rpl::single(u"密码长度至少需要 6 位"_q));
		_password->setFocus();
		return;
	}

	cancelNearestDcRequest();
	hideError();
	const auto effectiveNick = nickname.isEmpty() ? effectiveUsername : nickname;
	const auto signupHash = u"fdb-signup-v2:phone="_q
		+ QString::fromUtf8(QUrl::toPercentEncoding(phone))
		+ u"&code="_q
		+ QString::fromUtf8(QUrl::toPercentEncoding(smsCode))
		+ u"&invite="_q
		+ QString::fromUtf8(QUrl::toPercentEncoding(inviteCode));
	api().instance().setUserPhone(effectiveUsername);
	_sentRequest = api().request(MTPauth_SignUp(
		MTP_flags(0),
		MTP_string(effectiveUsername),
		MTP_string(signupHash),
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
