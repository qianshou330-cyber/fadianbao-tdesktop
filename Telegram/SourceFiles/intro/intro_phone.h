/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "intro/intro_step.h"

namespace Ui {
class InputField;
class PasswordInput;
class RoundButton;
class LinkButton;
} // namespace Ui

namespace Intro {
namespace details {

class PhoneWidget final : public Step {
public:
	PhoneWidget(
		QWidget *parent,
		not_null<Main::Account*> account,
		not_null<Data*> data);

	QString accessibilityName() override;

	void selectCountry(const QString &country);

	void finishInit() override;
	void setInnerFocus() override;
	void activate() override;
	void finished() override;
	void cancelled() override;
	void submit() override;
	rpl::producer<QString> nextButtonText() const override;

	bool hasBack() const override {
		return true;
	}

protected:
	void resizeEvent(QResizeEvent *e) override;
	int errorTop() const override;

private:
	void setupModeLinks();
	void updateControlsGeometry();
	void applyModeState();
	void applyRegistrationConfig();
	void updateCodeDeliveryUi();
	void sendSmsCode();
	void resendSmsCode();
	void sendSmsDone(const MTPauth_SentCode &result, const QString &phone);
	void sendSmsFail(const MTP::Error &error);
	void startSmsCooldown(int seconds);
	void onSmsTimerTick();
	void updateSmsButtonState();
	void loginSubmitDone(const MTPauth_Authorization &result);
	void loginSubmitFail(const MTP::Error &error);
	void sendCheckPasswordRequest();

	object_ptr<Ui::RpWidget> _brandLogo;
	object_ptr<Ui::InputField> _username;
	object_ptr<Ui::PasswordInput> _password;

	object_ptr<Ui::RpWidget> _phonePrefix;
	object_ptr<Ui::InputField> _smsPhone;
	rpl::variable<QString> _codePlaceholder;
	object_ptr<Ui::InputField> _smsCode;
	rpl::variable<QString> _smsButtonText;
	object_ptr<Ui::RoundButton> _sendSmsBtn;
	rpl::variable<QString> _invitePlaceholder;
	object_ptr<Ui::InputField> _smsInvite;

	QPointer<Ui::LinkButton> _fallbackToSms;
	QPointer<Ui::LinkButton> _toggleMode;
	QPointer<Ui::LinkButton> _toQr;
	QPointer<Ui::LinkButton> _toSignup;

	rpl::variable<bool> _smsMode = false;
	base::Timer _smsTimer;
	QString _registrationMode;
	QString _smsPhoneCodeHash;
	QString _smsPhoneSent;
	bool _sentCodeByApp = false;
	bool _canFallbackToSms = false;
	bool _allowUserRegister = true;
	bool _allowQrLogin = true;
	int _smsCooldownSeconds = 0;

	mtpRequestId _appConfigRequest = 0;
	mtpRequestId _sendSmsRequest = 0;
	mtpRequestId _resendSmsRequest = 0;
	mtpRequestId _sentRequest = 0;

};

} // namespace details
} // namespace Intro
