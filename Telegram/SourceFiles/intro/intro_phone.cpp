/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "intro/intro_phone.h"

#include "base/random.h"
#include "boxes/abstract_box.h"
#include "core/application.h"
#include "core/core_cloud_password.h"
#include "core/update_checker.h"
#include "intro/intro_password_check.h"
#include "intro/intro_qr.h"
#include "intro/intro_signup.h"
#include "intro/intro_widget.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "mtproto/mtp_instance.h"
#include "ui/boxes/confirm_box.h"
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

[[nodiscard]] int AuthLogoSize() {
	return style::ConvertScale(52);
}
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
	} else if (out.startsWith(u"0086"_q) && out.size() == 15) {
		out = out.mid(4);
	} else if (out.startsWith(u"86"_q) && out.size() == 13) {
		out = out.mid(2);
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

PhoneWidget::PhoneWidget(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data)
: Step(parent, account, data)
, _brandLogo(this)
, _username(this, st::introName, rpl::single(u"账号 / 用户名 / 手机号"_q))
, _password(this, st::introPassword, rpl::single(u"密码"_q))
, _phonePrefix(this)
, _smsPhone(this, st::introSignupField, rpl::single(u"请输入 11 位手机号"_q))
, _codePlaceholder(u"6 位验证码"_q)
, _smsCode(this, st::introSignupField, _codePlaceholder.value())
, _smsButtonText(u"获取验证码"_q)
, _sendSmsBtn(this, _smsButtonText.value(), st::introSignupSmsButton)
, _invitePlaceholder(u"邀请码（选填）"_q)
, _smsInvite(this, st::introSignupField, _invitePlaceholder.value())
, _smsTimer([=] { onSmsTimerTick(); }) {
	SetupAuthBrandLogo(_brandLogo.data(), AuthLogoSize());

	_phonePrefix->resize(style::ConvertScale(48), style::ConvertScale(32));
	_phonePrefix->setAttribute(Qt::WA_TransparentForMouseEvents);
	_phonePrefix->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(_phonePrefix.data());
		auto hq = PainterHighQualityEnabler(p);
		const auto half = style::ConvertScale(0.5);
		const auto penW = style::ConvertScale(1.);
		const auto radius = style::ConvertScale(6.);
		const auto rect = QRectF(
			half,
			half,
			_phonePrefix->width() - penW,
			_phonePrefix->height() - penW);
		auto border = st::windowSubTextFg->c;
		border.setAlpha(64);
		p.setPen(QPen(border, penW));
		p.setBrush(st::windowBgOver->c);
		p.drawRoundedRect(rect, radius, radius);
		p.setPen(st::windowFg->c);
		p.setFont(st::semiboldFont->f);
		p.drawText(_phonePrefix->rect(), Qt::AlignCenter, u"+86"_q);
	}, _phonePrefix->lifetime());

	_smsPhone->setMaxLength(18);
	_smsCode->setMaxLength(6);

	_username->setInputMethodHints(
		Qt::ImhPreferLatin | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);
	_smsPhone->setInputMethodHints(
		Qt::ImhDigitsOnly | Qt::ImhNoPredictiveText);
	_smsCode->setInputMethodHints(
		Qt::ImhDigitsOnly | Qt::ImhNoPredictiveText);
	_smsInvite->setInputMethodHints(
		Qt::ImhPreferLatin | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);

	_username->setAccessibleName(u"账号 / 用户名 / 手机号"_q);
	_password->setAccessibleName(u"密码"_q);
	_smsPhone->setAccessibleName(u"+86 手机号"_q);
	_smsCode->setAccessibleName(u"6 位验证码"_q);
	_sendSmsBtn->setAccessibleName(u"获取验证码"_q);
	_smsInvite->setAccessibleName(u"邀请码（选填）"_q);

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

	_smsPhone->changes(
	) | rpl::on_next([=] {
		hideError();
		if ((_sentCodeByApp || _canFallbackToSms)
			&& (NormalizePhone(_smsPhone->getLastText()) != _smsPhoneSent)) {
			_sentCodeByApp = false;
			_canFallbackToSms = false;
			updateCodeDeliveryUi();
		}
	}, _smsPhone->lifetime());
	_smsPhone->submits(
	) | rpl::on_next([=] {
		_smsCode->setFocus();
	}, _smsPhone->lifetime());

	_smsCode->changes(
	) | rpl::on_next([=] {
		hideError();
	}, _smsCode->lifetime());
	_smsCode->submits(
	) | rpl::on_next([=] {
		submit();
	}, _smsCode->lifetime());

	_smsInvite->changes(
	) | rpl::on_next([=] {
		hideError();
	}, _smsInvite->lifetime());
	_smsInvite->submits(
	) | rpl::on_next([=] {
		submit();
	}, _smsInvite->lifetime());

	_sendSmsBtn->setClickedCallback([=] {
		sendSmsCode();
	});

	setTabOrder(_username, _password);
	setTabOrder(_smsPhone, _smsCode);
	setTabOrder(_smsCode, _sendSmsBtn);
	setTabOrder(_sendSmsBtn, _smsInvite);

	style::PaletteChanged(
	) | rpl::on_next([=] {
		updateSmsButtonState();
	}, _sendSmsBtn->lifetime());

	setTitleText(rpl::single(u"登录发电报"_q));
	setErrorCentered(true);
	_allowQrLogin = account->appConfig().get<bool>(u"fdb_allow_qr_login"_q, true);
	setupModeLinks();
	updateSmsButtonState();
	applyModeState();

	account->appConfig().value(
	) | rpl::on_next([=] {
		_allowQrLogin = account->appConfig().get<bool>(
			u"fdb_allow_qr_login"_q,
			true);
		applyRegistrationConfig();
	}, lifetime());
}

void PhoneWidget::finishInit() {
	if (_appConfigRequest) {
		api().request(base::take(_appConfigRequest)).cancel();
	}
	_appConfigRequest = api().request(MTPhelp_GetAppConfig(
		MTP_int(0)
	)).done([=](const MTPhelp_AppConfig &result) {
		_appConfigRequest = 0;
		result.match([&](const MTPDhelp_appConfig &data) {
			const auto &config = data.vconfig();
			if (config.type() != mtpc_jsonObject) {
				return;
			}
			auto loginLogoTgsUrl = QString();
			auto hasLoginLogoTgsUrl = false;
			for (const auto &element : config.c_jsonObject().vvalue().v) {
				element.match([&](const MTPDjsonObjectValue &entry) {
					const auto key = qs(entry.vkey());
					const auto &val = entry.vvalue();
					if (key == u"fdb_registration_mode"_q
						&& val.type() == mtpc_jsonString) {
						_registrationMode = qs(val.c_jsonString().vvalue())
							.trimmed()
							.toLower();
					} else if (key == u"fdb_allow_user_register"_q
						&& val.type() == mtpc_jsonBool) {
						_allowUserRegister = mtpIsTrue(
							val.c_jsonBool().vvalue());
					} else if (key == u"fdb_allow_qr_login"_q
						&& val.type() == mtpc_jsonBool) {
						_allowQrLogin = mtpIsTrue(
							val.c_jsonBool().vvalue());
					} else if (key == u"fdb_login_logo_tgs_url"_q) {
						hasLoginLogoTgsUrl = true;
						if (val.type() == mtpc_jsonString) {
							loginLogoTgsUrl = qs(val.c_jsonString().vvalue());
						}
					}
				});
			}
			if (hasLoginLogoTgsUrl) {
				SyncCloudLoginLogoTgs(loginLogoTgsUrl);
			}
			applyRegistrationConfig();
		}, [](const MTPDhelp_appConfigNotModified &) {
		});
	}).fail([=] {
		_appConfigRequest = 0;
	}).send();
}

void PhoneWidget::applyRegistrationConfig() {
	const auto requireInvite = (_registrationMode == u"sms_and_invite"_q)
		|| (_registrationMode == u"invite_only"_q);
	const auto ph = requireInvite
		? u"邀请码（新用户必填）"_q
		: u"邀请码（选填）"_q;
	_invitePlaceholder = ph;
	_smsInvite->setAccessibleName(ph);
	if (_toQr) {
		_toQr->setVisible(_allowQrLogin);
	}
	if (_toSignup) {
		_toSignup->setVisible(_allowUserRegister);
	}
	if (_toggleMode && !_smsMode.current()) {
		const auto label = _allowUserRegister
			? u"使用 +86 手机号验证码登录 / 注册"_q
			: u"使用 +86 手机号验证码登录"_q;
		_toggleMode->setText(label);
		_toggleMode->setAccessibleName(label);
	}
	updateControlsGeometry();
}

QString PhoneWidget::accessibilityName() {
	return u"登录发电报"_q;
}

rpl::producer<QString> PhoneWidget::nextButtonText() const {
	return _smsMode.value(
	) | rpl::map([this](bool smsMode) {
		return smsMode
			? (_allowUserRegister ? u"验证码登录 / 注册"_q : u"验证码登录"_q)
			: u"登录"_q;
	});
}

void PhoneWidget::setupModeLinks() {
	const auto fallbackToSms = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"未收到？改用手机短信接收验证码"_q);
	fallbackToSms->setAccessibleName(u"未收到？改用手机短信接收验证码"_q);
	_fallbackToSms = fallbackToSms;
	fallbackToSms->hide();

	fallbackToSms->widthValue(
	) | rpl::on_next([=] {
		updateControlsGeometry();
	}, fallbackToSms->lifetime());

	fallbackToSms->setClickedCallback([=] {
		resendSmsCode();
	});

	const auto toggleMode = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"使用 +86 手机号验证码登录 / 注册"_q);
	toggleMode->setAccessibleName(u"使用 +86 手机号验证码登录 / 注册"_q);
	_toggleMode = toggleMode;
	toggleMode->show();

	toggleMode->widthValue(
	) | rpl::on_next([=] {
		updateControlsGeometry();
	}, toggleMode->lifetime());

	toggleMode->setClickedCallback([=] {
		hideError();
		_smsMode = !_smsMode.current();
		applyModeState();
		setInnerFocus();
	});

	const auto toQr = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"使用手机扫码登录"_q);
	toQr->setAccessibleName(u"使用手机扫码登录"_q);
	_toQr = toQr;
	toQr->setVisible(_allowQrLogin);

	toQr->widthValue(
	) | rpl::on_next([=] {
		updateControlsGeometry();
	}, toQr->lifetime());

	toQr->setClickedCallback([=] {
		if (!_allowQrLogin) {
			showError(rpl::single(u"管理员已关闭扫码登录功能"_q));
			return;
		}
		hideError();
		goNextOrBack<QrWidget>();
	});

	const auto toSignup = Ui::CreateChild<Ui::LinkButton>(
		this,
		u"没有账号？立即注册"_q);
	toSignup->setAccessibleName(u"没有账号？立即注册"_q);
	_toSignup = toSignup;
	toSignup->setVisible(_allowUserRegister);

	toSignup->widthValue(
	) | rpl::on_next([=] {
		updateControlsGeometry();
	}, toSignup->lifetime());

	toSignup->setClickedCallback([=] {
		if (!_allowUserRegister) {
			showError(rpl::single(u"管理员已关闭用户注册功能，请联系管理员"_q));
			return;
		}
		goNext<SignupWidget>();
	});
}

void PhoneWidget::applyModeState() {
	const auto sms = _smsMode.current();
	if (_toggleMode) {
		const auto label = sms
			? u"使用账号密码登录"_q
			: (_allowUserRegister
				? u"使用 +86 手机号验证码登录 / 注册"_q
				: u"使用 +86 手机号验证码登录"_q);
		_toggleMode->setText(label);
		_toggleMode->setAccessibleName(label);
	}
	updateCodeDeliveryUi();
}

void PhoneWidget::updateCodeDeliveryUi() {
	const auto sms = _smsMode.current();
	if (!sms) {
		setDescriptionText(rpl::single(u"请输入您的发电报账号与密码登录"_q));
	} else if (_sentCodeByApp) {
		setDescriptionText(rpl::single(
			u"验证码已发至已登录设备的「发电报」服务通知"_q));
		const auto ph = u"6 位应用内验证码"_q;
		_codePlaceholder = ph;
		_smsCode->setAccessibleName(ph);
	} else if (!_smsPhoneCodeHash.isEmpty() && !_smsPhoneSent.isEmpty()) {
		setDescriptionText(rpl::single(
			u"短信验证码已发送至 +86 %1，请注意查收"_q.arg(_smsPhoneSent)));
		const auto ph = u"6 位短信验证码"_q;
		_codePlaceholder = ph;
		_smsCode->setAccessibleName(ph);
	} else {
		setDescriptionText(rpl::single(
			u"输入 +86 手机号与验证码，未注册将自动创建账号"_q));
		const auto ph = u"6 位验证码"_q;
		_codePlaceholder = ph;
		_smsCode->setAccessibleName(ph);
	}

	if (_fallbackToSms) {
		const auto label = (_resendSmsRequest != 0)
			? u"正在发送短信验证码..."_q
			: u"未收到？改用手机短信接收验证码"_q;
		_fallbackToSms->setText(label);
		_fallbackToSms->setAccessibleName(label);
		_fallbackToSms->setDisabled(_resendSmsRequest != 0);
	}
	updateControlsGeometry();
}

void PhoneWidget::updateControlsGeometry() {
	const auto logoSize = AuthLogoSize();
	const auto logoPad = style::ConvertScale(14);
	const auto logoTop = std::max(logoPad, contentTop() - logoSize - logoPad);
	_brandLogo->moveToLeft((width() - logoSize) / 2, logoTop);

	const auto sms = _smsMode.current();
	_username->setVisible(!sms);
	_password->setVisible(!sms);
	_phonePrefix->setVisible(sms);
	_smsPhone->setVisible(sms);
	_smsCode->setVisible(sms);
	_sendSmsBtn->setVisible(sms);
	_smsInvite->setVisible(sms);

	const auto firstTop = contentTop()
		+ st::introStepFieldTop
		- style::ConvertScale(8);
	const auto secondTop = firstTop
		+ st::introName.heightMin
		+ st::introPhoneTop
		+ style::ConvertScale(2);
	_username->moveToLeft(contentLeft(), firstTop);
	_password->moveToLeft(contentLeft(), secondTop);

	const auto totalWidth = st::introNextButton.width;
	const auto formLeft = contentLeft();
	const auto fieldHeight = st::introSignupField.heightMin;
	const auto defaultRow1Top = contentTop()
		+ st::introStepFieldTop
		- style::ConvertScale(22);
	const auto compactRowGap = style::ConvertScale(4);
	const auto nextButtonTop = contentTop() + st::introNextTop;
	const auto errorReserve = st::introError.style.font->height
		+ style::ConvertScale(8);
	const auto maxRow1Top = std::max(
		defaultRow1Top,
		nextButtonTop - errorReserve - fieldHeight * 3 - compactRowGap * 2);
	const auto row1Top = std::clamp(
		descriptionBottom() + style::ConvertScale(10),
		defaultRow1Top,
		maxRow1Top);
	const auto rowGap = (row1Top > defaultRow1Top)
		? compactRowGap
		: style::ConvertScale(7);
	const auto colGap = style::ConvertScale(8);
	const auto row2Top = row1Top + fieldHeight + rowGap;
	const auto row3Top = row2Top + fieldHeight + rowGap;

	const auto prefixW = _phonePrefix->width();
	const auto phoneW = totalWidth - prefixW - colGap;
	const auto btnW = st::introSignupSmsButton.width;
	const auto btnH = st::introSignupSmsButton.height;
	const auto codeW = totalWidth - btnW - colGap;

	_phonePrefix->moveToLeft(
		formLeft,
		row1Top + fieldHeight - _phonePrefix->height() - style::ConvertScale(2));
	_smsPhone->resize(phoneW, fieldHeight);
	_smsPhone->moveToLeft(formLeft + prefixW + colGap, row1Top);

	_smsCode->resize(codeW, fieldHeight);
	_smsCode->moveToLeft(formLeft, row2Top);
	_sendSmsBtn->resize(btnW, btnH);
	_sendSmsBtn->moveToLeft(
		formLeft + codeW + colGap,
		row2Top + fieldHeight - btnH - style::ConvertScale(2));

	_smsInvite->resize(totalWidth, fieldHeight);
	_smsInvite->moveToLeft(formLeft, row3Top);

	const auto linksBaseTop = contentTop()
		+ st::introNextTop
		+ st::introNextButton.height;
	const auto showFallback = sms && _sentCodeByApp && _canFallbackToSms;
	auto linkTop = linksBaseTop + style::ConvertScale(showFallback ? 10 : 12);
	const auto linkStep = style::ConvertScale(showFallback ? 23 : 25);
	if (_fallbackToSms) {
		_fallbackToSms->setVisible(showFallback);
		if (showFallback) {
			_fallbackToSms->moveToLeft(
				(width() - _fallbackToSms->width()) / 2,
				linkTop);
			linkTop += linkStep;
		}
	}
	if (_toggleMode) {
		_toggleMode->moveToLeft(
			(width() - _toggleMode->width()) / 2,
			linkTop);
		linkTop += linkStep;
	}
	if (_toQr) {
		_toQr->setVisible(_allowQrLogin);
		if (_allowQrLogin) {
			_toQr->moveToLeft(
				(width() - _toQr->width()) / 2,
				linkTop);
			linkTop += linkStep;
		}
	}
	if (_toSignup) {
		_toSignup->setVisible(_allowUserRegister);
		if (_allowUserRegister) {
			_toSignup->moveToLeft(
				(width() - _toSignup->width()) / 2,
				linkTop);
		}
	}
}

int PhoneWidget::errorTop() const {
	if (_smsMode.current()) {
		const auto fieldHeight = st::introSignupField.heightMin;
		const auto defaultRow1Top = contentTop()
			+ st::introStepFieldTop
			- style::ConvertScale(22);
		const auto compactRowGap = style::ConvertScale(4);
		const auto nextButtonTop = contentTop() + st::introNextTop;
		const auto errorReserve = st::introError.style.font->height
			+ style::ConvertScale(8);
		const auto maxRow1Top = std::max(
			defaultRow1Top,
			nextButtonTop - errorReserve - fieldHeight * 3 - compactRowGap * 2);
		const auto row1Top = std::clamp(
			descriptionBottom() + style::ConvertScale(10),
			defaultRow1Top,
			maxRow1Top);
		const auto rowGap = (row1Top > defaultRow1Top)
			? compactRowGap
			: style::ConvertScale(7);
		const auto row3Bottom = row1Top + (fieldHeight + rowGap) * 2 + fieldHeight;
		const auto desired = std::max(
			Step::errorTop(),
			row3Bottom + style::ConvertScale(4));
		const auto maxErrorTop = nextButtonTop
			- st::introError.style.font->height
			- style::ConvertScale(4);
		return std::min(desired, std::max(Step::errorTop(), maxErrorTop));
	}
	return Step::errorTop();
}

void PhoneWidget::resizeEvent(QResizeEvent *e) {
	Step::resizeEvent(e);
	updateControlsGeometry();
}

void PhoneWidget::sendSmsCode() {
	if (_sendSmsRequest || _resendSmsRequest || _smsCooldownSeconds > 0 || isHidden()) {
		return;
	}
	const auto phone = NormalizePhone(_smsPhone->getLastText());
	if (!IsValidChinaMobile(phone)) {
		_smsPhone->showError();
		showError(rpl::single(u"请输入正确的 11 位中国大陆手机号"_q));
		_smsPhone->setFocus();
		return;
	}

	cancelNearestDcRequest();
	hideError();
	const auto invite = _smsInvite->getLastText().trimmed();
	const auto target = u"sms-auth:"_q + phone + u"|"_q + invite;
	_sendSmsRequest = api().request(MTPauth_SendCode(
		MTP_string(target),
		MTP_int(ApiId),
		MTP_string(ApiHash),
		MTP_codeSettings(
			MTP_flags(0),
			MTPVector<MTPbytes>(),
			MTPstring(),
			MTPBool())
	)).done([=](const MTPauth_SentCode &result) {
		sendSmsDone(result, phone);
	}).fail([=](const MTP::Error &error) {
		sendSmsFail(error);
	}).handleFloodErrors().send();
	updateSmsButtonState();
}

void PhoneWidget::resendSmsCode() {
	if (_resendSmsRequest
		|| _sendSmsRequest
		|| _smsPhoneSent.isEmpty()
		|| _smsPhoneCodeHash.isEmpty()
		|| isHidden()) {
		return;
	}
	cancelNearestDcRequest();
	hideError();
	const auto phone = _smsPhoneSent;
	_resendSmsRequest = api().request(MTPauth_ResendCode(
		MTP_flags(0),
		MTP_string(phone),
		MTP_string(_smsPhoneCodeHash),
		MTPstring() // reason
	)).done([=](const MTPauth_SentCode &result) {
		_resendSmsRequest = 0;
		sendSmsDone(result, phone);
	}).fail([=](const MTP::Error &error) {
		_resendSmsRequest = 0;
		sendSmsFail(error);
	}).handleFloodErrors().send();
	updateCodeDeliveryUi();
	updateSmsButtonState();
}

void PhoneWidget::sendSmsDone(
		const MTPauth_SentCode &result,
		const QString &phone) {
	_sendSmsRequest = 0;
	_resendSmsRequest = 0;
	auto cooldown = kDefaultSmsCooldownSeconds;
	auto finishedAuth = false;
	result.match([&](const MTPDauth_sentCode &data) {
		_smsPhoneCodeHash = qs(data.vphone_code_hash());
		_smsPhoneSent = phone;
		const auto sentType = data.vtype().type();
		_sentCodeByApp = (sentType == mtpc_auth_sentCodeTypeApp);
		const auto nextType = data.vnext_type();
		_canFallbackToSms = _sentCodeByApp
			&& nextType
			&& (nextType->type() == mtpc_auth_codeTypeSms);
		const auto codeLength = data.vtype().match([](
				const MTPDauth_sentCodeTypeApp &d) {
			return d.vlength().v;
		}, [](const MTPDauth_sentCodeTypeSms &d) {
			return d.vlength().v;
		}, [](const auto &) {
			return 6;
		});
		if (codeLength > 0) {
			_smsCode->setMaxLength(std::max(codeLength, 6));
		}
		const auto timeout = data.vtimeout().value_or(kDefaultSmsCooldownSeconds);
		if (timeout > 0) {
			cooldown = timeout;
		}
	}, [&](const MTPDauth_sentCodeSuccess &data) {
		finishedAuth = true;
		finish(data.vauthorization());
	}, [](const MTPDauth_sentCodePaymentRequired &) {
	});
	if (finishedAuth) {
		return;
	}
	hideError();
	updateCodeDeliveryUi();
	startSmsCooldown(cooldown);
	_smsCode->setFocus();
}

void PhoneWidget::sendSmsFail(const MTP::Error &error) {
	_sendSmsRequest = 0;
	_resendSmsRequest = 0;
	const auto &err = error.type();
	if (err == u"PHONE_NUMBER_INVALID"_q) {
		_smsPhone->showError();
		showError(rpl::single(u"手机号格式不正确，请输入 11 位中国大陆手机号"_q));
		_smsPhone->setFocus();
	} else if (err == u"INVITE_REQUIRED"_q) {
		_smsInvite->showError();
		showError(rpl::single(u"新用户注册需要填写有效的邀请码"_q));
		_smsInvite->setFocus();
	} else if (err == u"INVITE_HASH_INVALID"_q || err == u"INVITE_HASH_EXPIRED"_q) {
		_smsInvite->showError();
		showError(rpl::single(u"邀请码无效或已过期，请重新核对"_q));
		_smsInvite->setFocus();
	} else if (err == u"SMS_DISABLED"_q) {
		showError(rpl::single(u"当前未开启短信登录，请使用账号密码登录"_q));
	} else if (err == u"SIGNUP_DISABLED"_q) {
		showError(rpl::single(u"当前暂未开放新用户注册，请联系管理员"_q));
	} else if (err == u"USER_DEACTIVATED_BAN"_q || err == u"ACCOUNT_FROZEN"_q) {
		showError(rpl::single(u"账号已冻结，请联系客服解冻"_q));
	} else if (err == u"PHONE_NUMBER_BANNED"_q) {
		showError(rpl::single(u"该账号已被管理员禁用"_q));
	} else if (err == u"SMS_SEND_FAILED"_q || err == u"SEND_CODE_UNAVAILABLE"_q) {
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
		showError(rpl::single(u"短信验证码发送失败，请稍后重试"_q));
	}
	updateCodeDeliveryUi();
	updateSmsButtonState();
}

void PhoneWidget::startSmsCooldown(int seconds) {
	_smsCooldownSeconds = std::max(seconds, 1);
	updateSmsButtonState();
	_smsTimer.callEach(1000);
}

void PhoneWidget::onSmsTimerTick() {
	if (_smsCooldownSeconds > 0) {
		--_smsCooldownSeconds;
	}
	if (_smsCooldownSeconds <= 0) {
		_smsCooldownSeconds = 0;
		_smsTimer.cancel();
	}
	updateSmsButtonState();
}

void PhoneWidget::updateSmsButtonState() {
	const auto busy = (_sendSmsRequest != 0) || (_resendSmsRequest != 0);
	const auto cooling = (_smsCooldownSeconds > 0);
	const auto disabled = busy || cooling;
	if (busy) {
		_smsButtonText = u"发送中..."_q;
	} else if (cooling) {
		if (_smsCooldownSeconds >= 100) {
			const auto mins = _smsCooldownSeconds / 60;
			const auto secs = _smsCooldownSeconds % 60;
			_smsButtonText = u"%1:%2后重发"_q
				.arg(mins, 2, 10, QChar('0'))
				.arg(secs, 2, 10, QChar('0'));
		} else {
			_smsButtonText = u"%1s后重发"_q.arg(_smsCooldownSeconds);
		}
	} else {
		_smsButtonText = u"获取验证码"_q;
	}
	_sendSmsBtn->setDisabled(disabled);
	_sendSmsBtn->setAttribute(Qt::WA_TransparentForMouseEvents, disabled);
	if (disabled) {
		_sendSmsBtn->setBrushOverride(std::nullopt);
		_sendSmsBtn->setRippleOverride(std::nullopt);
		_sendSmsBtn->setTextFgOverride(st::windowSubTextFg->c);
	} else {
		const auto isDark = (st::windowBg->c.lightness() < 128);
		_sendSmsBtn->setBrushOverride(QBrush(isDark
			? QColor(0x2F, 0x46, 0x63)
			: QColor(0x18, 0x1A, 0x1F)));
		_sendSmsBtn->setRippleOverride(isDark
			? QColor(0x48, 0x68, 0x8E)
			: QColor(0x26, 0x29, 0x30));
		_sendSmsBtn->setTextFgOverride(QColor(0xFF, 0xFF, 0xFF));
	}
}

void PhoneWidget::submit() {
	if (_sentRequest || isHidden()) {
		return;
	}
	if (_smsMode.current()) {
		const auto phone = NormalizePhone(_smsPhone->getLastText());
		const auto code = _smsCode->getLastText().trimmed();
		if (!IsValidChinaMobile(phone)) {
			_smsPhone->showError();
			showError(rpl::single(u"请输入正确的 11 位中国大陆手机号"_q));
			_smsPhone->setFocus();
			return;
		}
		if (code.isEmpty()) {
			_smsCode->showError();
			showError(rpl::single(_sentCodeByApp
				? u"请输入原设备「发电报」服务通知中的验证码"_q
				: u"请输入 6 位短信验证码"_q));
			_smsCode->setFocus();
			return;
		}
		if (_smsPhoneCodeHash.isEmpty() || _smsPhoneSent != phone) {
			_smsCode->showError();
			showError(rpl::single(u"请先点击“获取验证码”获取登录验证码"_q));
			_smsPhone->setFocus();
			return;
		}

		cancelNearestDcRequest();
		hideError();
		auto phoneCodeHash = _smsPhoneCodeHash;
		const auto invite = _smsInvite->getLastText().trimmed();
		if (!invite.isEmpty()
			&& phoneCodeHash.startsWith(u"fdb-sms-auth:"_q)) {
			const auto sep = phoneCodeHash.indexOf(QChar('|'));
			if (sep >= 0) {
				phoneCodeHash = phoneCodeHash.left(sep + 1) + invite;
			} else {
				phoneCodeHash += QChar('|') + invite;
			}
			_smsPhoneCodeHash = phoneCodeHash;
		}
		api().instance().setUserPhone(phone);
		getData()->pwdState = Core::CloudPasswordState();
		_sentRequest = api().request(MTPauth_SignIn(
			MTP_flags(MTPauth_SignIn::Flag::f_phone_code),
			MTP_string(phone),
			MTP_string(phoneCodeHash),
			MTP_string(code),
			MTP_emailVerificationCode(MTP_string(QString()))
		)).done([=](const MTPauth_Authorization &result) {
			loginSubmitDone(result);
		}).fail([=](const MTP::Error &error) {
			loginSubmitFail(error);
		}).handleFloodErrors().send();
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
	getData()->pwdState = Core::CloudPasswordState();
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
	if (err == u"SESSION_PASSWORD_NEEDED"_q) {
		sendCheckPasswordRequest();
		return;
	}
	const auto sms = _smsMode.current();
	if (err == u"PHONE_CODE_INVALID"_q || err == u"PASSWORD_HASH_INVALID"_q) {
		if (sms) {
			_smsCode->showError();
			showError(rpl::single(u"验证码错误，请重新核对"_q));
			_smsCode->setFocus();
		} else {
			_password->showError();
			showError(rpl::single(u"账号或密码错误，请重新输入"_q));
			_password->setFocus();
		}
	} else if (err == u"PHONE_CODE_EXPIRED"_q) {
		_smsCode->showError();
		showError(rpl::single(u"验证码已过期，请重新获取"_q));
		_smsCode->setFocus();
	} else if (err == u"PHONE_CODE_EMPTY"_q) {
		_smsCode->showError();
		showError(rpl::single(_sentCodeByApp
			? u"请输入原设备「发电报」服务通知中的验证码"_q
			: u"请输入 6 位短信验证码"_q));
		_smsCode->setFocus();
	} else if (err == u"PHONE_NUMBER_INVALID"_q) {
		_smsPhone->showError();
		showError(rpl::single(u"手机号格式不正确，请输入 11 位中国大陆手机号"_q));
		_smsPhone->setFocus();
	} else if (err == u"INVITE_REQUIRED"_q) {
		_smsInvite->showError();
		showError(rpl::single(u"新用户注册需要填写有效的邀请码"_q));
		_smsInvite->setFocus();
	} else if (err == u"INVITE_HASH_INVALID"_q || err == u"INVITE_HASH_EXPIRED"_q) {
		_smsInvite->showError();
		showError(rpl::single(u"邀请码无效或已过期，请重新核对"_q));
		_smsInvite->setFocus();
	} else if (err == u"SMS_DISABLED"_q) {
		showError(rpl::single(u"当前未开启短信登录，请使用账号密码登录"_q));
	} else if (err == u"SIGNUP_DISABLED"_q) {
		showError(rpl::single(u"当前暂未开放新用户注册，请联系管理员"_q));
	} else if (err == u"USER_DEACTIVATED_BAN"_q || err == u"ACCOUNT_FROZEN"_q) {
		showError(rpl::single(u"账号已冻结，请联系客服解冻"_q));
	} else if (err == u"PHONE_NUMBER_BANNED"_q) {
		showError(rpl::single(u"该账号已被管理员禁用"_q));
	} else if (err == u"PHONE_NUMBER_UNOCCUPIED"_q) {
		_username->showError();
		showError(rpl::single(u"账号不存在，请先注册或使用手机号验证码登录"_q));
		_username->setFocus();
	} else if (MTP::IsFloodError(error)) {
		showError(rpl::single(u"请求过于频繁，请稍后再试"_q));
	} else if (!MTP::IgnoreError(error)) {
		showError(rpl::single(u"登录失败，请检查网络连接后重试"_q));
	}
}

void PhoneWidget::sendCheckPasswordRequest() {
	_sentRequest = api().request(MTPaccount_GetPassword(
	)).done([=](const MTPaccount_Password &result) {
		_sentRequest = 0;
		result.match([&](const MTPDaccount_password &data) {
			base::RandomAddSeed(bytes::make_span(data.vsecure_random().v));
			getData()->pwdState = Core::ParseCloudPasswordState(data);
			if (!data.vcurrent_algo() || !data.vsrp_id() || !data.vsrp_B()) {
				LOG(("API Error: No current password received on login."));
				showError(rpl::single(u"获取两步验证状态失败，请重试"_q));
				return;
			} else if (!getData()->pwdState.hasPassword
				|| getData()->pwdState.mtp.unknownAlgorithm) {
				const auto callback = [=](Fn<void()> &&close) {
					Core::UpdateApplication();
					close();
				};
				Ui::show(Ui::MakeConfirmBox({
					.text = tr::lng_passport_app_out_of_date(),
					.confirmed = callback,
					.confirmText = tr::lng_menu_update(),
				}));
				return;
			}
			goNext<PasswordCheckWidget>();
		});
	}).fail([=](const MTP::Error &error) {
		_sentRequest = 0;
		if (MTP::IsFloodError(error)) {
			showError(rpl::single(u"请求过于频繁，请稍后再试"_q));
		} else if (!MTP::IgnoreError(error)) {
			showError(rpl::single(u"获取两步验证状态失败，请重试"_q));
		}
	}).handleFloodErrors().send();
}

void PhoneWidget::selectCountry(const QString &country) {
	Q_UNUSED(country);
}

void PhoneWidget::setInnerFocus() {
	if (_smsMode.current()) {
		if (_smsPhone->getLastText().isEmpty()) {
			_smsPhone->setFocusFast();
		} else {
			_smsCode->setFocusFast();
		}
	} else if (_username->getLastText().isEmpty()) {
		_username->setFocusFast();
	} else {
		_password->setFocusFast();
	}
}

void PhoneWidget::activate() {
	Step::activate();
	showChildren();
	updateControlsGeometry();
	setInnerFocus();
}

void PhoneWidget::finished() {
	Step::finished();
	cancelled();
	apiClear();
}

void PhoneWidget::cancelled() {
	if (_appConfigRequest) {
		api().request(base::take(_appConfigRequest)).cancel();
	}
	if (_sendSmsRequest) {
		api().request(base::take(_sendSmsRequest)).cancel();
	}
	if (_resendSmsRequest) {
		api().request(base::take(_resendSmsRequest)).cancel();
	}
	if (_sentRequest) {
		api().request(base::take(_sentRequest)).cancel();
	}
	_smsTimer.cancel();
	_smsCooldownSeconds = 0;
	updateCodeDeliveryUi();
	updateSmsButtonState();
}

} // namespace details
} // namespace Intro
