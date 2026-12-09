/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "intro/intro_step.h"

namespace Ui {
class InputField;
class PasswordInput;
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
	void setupSignupLink();
	void loginSubmitDone(const MTPauth_Authorization &result);
	void loginSubmitFail(const MTP::Error &error);

	object_ptr<Ui::InputField> _username;
	object_ptr<Ui::PasswordInput> _password;
	QPointer<Ui::LinkButton> _toSignup;
	QPointer<Ui::LinkButton> _serverSettings;

	mtpRequestId _sentRequest = 0;

};

} // namespace details
} // namespace Intro
