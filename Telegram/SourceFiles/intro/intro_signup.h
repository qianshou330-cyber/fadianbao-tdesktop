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

class SignupWidget final : public Step {
public:
	SignupWidget(
		QWidget *parent,
		not_null<Main::Account*> account,
		not_null<Data*> data);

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

private:
	void updateControlsGeometry();
	void applyRegistrationConfig();
	void sendSmsCode();
	void sendSmsDone(const MTPauth_SentCode &result);
	void sendSmsFail(const MTP::Error &error);
	void startSmsCooldown(int seconds);
	void onSmsTimerTick();
	void updateSmsButtonState();
	void signupSubmitDone(const MTPauth_Authorization &result);
	void signupSubmitFail(const MTP::Error &error);

	object_ptr<Ui::RpWidget> _brandLogo;
	object_ptr<Ui::InputField> _phone;
	object_ptr<Ui::InputField> _smsCode;
	rpl::variable<QString> _smsButtonText;
	object_ptr<Ui::RoundButton> _sendSmsBtn;
	rpl::variable<QString> _usernamePlaceholder;
	object_ptr<Ui::InputField> _username;
	object_ptr<Ui::InputField> _nickname;
	object_ptr<Ui::PasswordInput> _password;
	rpl::variable<QString> _invitePlaceholder;
	object_ptr<Ui::InputField> _inviteCode;
	QPointer<Ui::LinkButton> _toLogin;
	base::Timer _smsTimer;
	QString _registrationMode;
	bool _allowUserRegister = true;
	bool _smsRegisterEnabled = true;
	bool _showSmsRow = true;
	int _smsCooldownSeconds = 0;
	mtpRequestId _appConfigRequest = 0;
	mtpRequestId _sendSmsRequest = 0;
	mtpRequestId _sentRequest = 0;

};

} // namespace details
} // namespace Intro
