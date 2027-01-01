/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/peers/channel_ownership_transfer.h"

#include "api/api_cloud_password.h"
#include "apiwrap.h"
#include "boxes/passcode_box.h"
#include "core/core_cloud_password.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/show.h"

ChannelOwnershipTransfer::ChannelOwnershipTransfer(
	not_null<PeerData*> peer,
	not_null<UserData*> selectedUser,
	std::shared_ptr<Ui::Show> show,
	Fn<void(std::shared_ptr<Ui::Show>)> onSuccess,
	Fn<void()> onFinish)
: _peer(peer)
, _selectedUser(selectedUser)
, _show(std::move(show))
, _onSuccess(std::move(onSuccess))
, _onFinish(std::move(onFinish))
, _api(&_peer->session().mtp()) {
}

void ChannelOwnershipTransfer::finish() {
	if (_finished) {
		return;
	}
	_finished = true;
	if (const auto onFinish = _onFinish) {
		onFinish();
	}
}

bool ChannelOwnershipTransfer::handleTransferPasswordError(
		const QString &error) {
	const auto session = &_selectedUser->session();
	auto about = (_peer->asChannel() && !_peer->isMegagroup()
		? tr::lng_rights_transfer_check_about_channel
		: tr::lng_rights_transfer_check_about)(
			tr::now,
			lt_user,
			tr::bold(_selectedUser->shortName()),
			tr::marked);
	if (auto box = PrePasswordErrorBox(error, session, std::move(about))) {
		const auto show = _show;
		const auto onFinish = _onFinish;
		_finished = true;
		show->showBox(std::move(box));
		if (onFinish) {
			onFinish();
		}
		return true;
	}
	return false;
}

void ChannelOwnershipTransfer::start() {
	if (_requestId || _finished) {
		return;
	}
	_peer->session().api().cloudPassword().reload();
	_requestId = _api.request(MTPmessages_EditChatCreator(
		_peer->input(),
		MTP_inputUserEmpty(),
		MTP_inputCheckPasswordEmpty()
	)).done(crl::guard(this, [=](const MTPUpdates &) {
		_requestId = 0;
		finish();
	})).fail(crl::guard(this, [=](const MTP::Error &error) {
		_requestId = 0;
		const auto &type = error.type();
		if (handleTransferPasswordError(type)) {
			return;
		}
		if (type != u"PASSWORD_HASH_INVALID"_q
			&& type != u"USER_ID_INVALID"_q
			&& type != u"SESSION_PASSWORD_NEEDED"_q) {
			const auto show = _show;
			const auto onFinish = _onFinish;
			const auto problem = [&] {
				if (MTP::IsFloodError(error)) {
					return tr::lng_flood_error(tr::now);
				} else if (type == u"CHANNEL_INVALID"_q
					|| type == u"CHANNEL_PRIVATE"_q
					|| type == u"CHAT_ADMIN_REQUIRED"_q
					|| type == u"CHAT_CREATOR_REQUIRED"_q
					|| type == u"PEER_ID_INVALID"_q
					|| type == u"PARTICIPANT_MISSING"_q) {
					return (_peer->isBroadcast()
						? tr::lng_channel_not_accessible
						: tr::lng_group_not_accessible)(tr::now);
				}
				return Lang::Hard::ServerError();
			}();
			_finished = true;
			show->showBox(Ui::MakeInformBox(problem));
			if (onFinish) {
				onFinish();
			}
			return;
		}
		const auto onConfirm = crl::guard(this, [=] {
			requestPassword();
		});
		const auto onCancel = crl::guard(this, [=] {
			finish();
		});
		auto confirmBox = Ui::MakeConfirmBox({
			.text = tr::lng_rights_transfer_about(
				tr::now,
				lt_group,
				tr::bold(_peer->name()),
				lt_user,
				tr::bold(_selectedUser->shortName()),
				tr::rich),
			.confirmed = [=](Fn<void()> close) {
				onConfirm();
				close();
			},
			.cancelled = [=](Fn<void()> close) {
				close();
				onCancel();
			},
			.confirmText = tr::lng_rights_transfer_sure(),
		});
		confirmBox->lifetime().add(crl::guard(this, [=] {
			if (!_passwordRequested) {
				finish();
			}
		}));
		_show->showBox(std::move(confirmBox));
	})).handleFloodErrors().send();
}

void ChannelOwnershipTransfer::requestPassword() {
	if (_passwordRequested || _finished) {
		return;
	}
	_passwordRequested = true;
	const auto showPasscode = crl::guard(this, [=](
			const Core::CloudPasswordState &state) {
		if (_finished) {
			return;
		}
		auto fields = PasscodeBox::CloudFields::From(state);
		fields.customTitle = tr::lng_rights_transfer_password_title(
		) | rpl::map([](const QString &value) {
			return (value == u"修改登录密码"_q)
				? u"两步验证"_q
				: value;
		});
		fields.customDescription
			= tr::lng_rights_transfer_password_description(tr::now);
		fields.customSubmitButton = tr::lng_passcode_submit();
		const auto passcodeClosing = std::make_shared<bool>(false);
		const auto onCheck = crl::guard(this, [=](
				const Core::CloudPasswordResult &result,
				base::weak_qptr<PasscodeBox> box) {
			if (*passcodeClosing) {
				return;
			}
			sendRequest(box, result, passcodeClosing);
		});
		fields.customCheckCallback = [=, weak = base::make_weak(this)](
				const Core::CloudPasswordResult &result,
				base::weak_qptr<PasscodeBox> box) {
			if (weak) {
				onCheck(result, box);
			} else if (box) {
				box->closeBox();
			}
		};
		auto box = Box<PasscodeBox>(&_peer->session(), fields);
		box->boxClosing(
		) | rpl::on_next(crl::guard(this, [=] {
			*passcodeClosing = true;
			if (!_requestId) {
				finish();
			}
		}), box->lifetime());
		box->lifetime().add(crl::guard(this, [=] {
			*passcodeClosing = true;
			if (!_requestId) {
				finish();
			}
		}));
		_show->showBox(std::move(box));
	});
	auto &cloudPassword = _peer->session().api().cloudPassword();
	cloudPassword.reload(crl::guard(this, [=](
			std::optional<Core::CloudPasswordState> state) {
		if (_finished) {
			return;
		}
		if (!state) {
			const auto show = _show;
			const auto onFinish = _onFinish;
			_finished = true;
			show->showToast(u"加载两步验证状态失败，请重试"_q);
			if (onFinish) {
				onFinish();
			}
			return;
		}
		if (!state->hasPassword
			|| !state->mtp.request
			|| state->mtp.unknownAlgorithm) {
			if (!state->mtp.unknownAlgorithm
				&& handleTransferPasswordError(u"PASSWORD_MISSING"_q)) {
				return;
			}
			const auto show = _show;
			const auto onFinish = _onFinish;
			_finished = true;
			show->showToast(u"加载两步验证状态失败，请重试"_q);
			if (onFinish) {
				onFinish();
			}
			return;
		}
		showPasscode(*state);
	}));
}

void ChannelOwnershipTransfer::sendRequest(
		base::weak_qptr<PasscodeBox> box,
		const Core::CloudPasswordResult &result,
		std::shared_ptr<bool> passcodeClosing) {
	if (_requestId || _finished) {
		return;
	}
	_requestId = _api.request(MTPmessages_EditChatCreator(
		_peer->input(),
		_selectedUser->inputUser(),
		result.result
	)).done(crl::guard(this, [=](const MTPUpdates &result) {
		_requestId = 0;
		const auto peer = _peer;
		const auto selectedUser = _selectedUser;
		const auto show = _show;
		const auto onSuccess = _onSuccess;
		const auto onFinish = _onFinish;
		_finished = true;
		peer->session().api().applyUpdates(result);
		const auto currentShow = (box && (!passcodeClosing || !*passcodeClosing))
			? box->uiShow()
			: show;
		currentShow->showToast(
			(peer->isBroadcast()
				? tr::lng_rights_transfer_done_channel
				: tr::lng_rights_transfer_done_group)(
					tr::now,
					lt_user,
					selectedUser->shortName()));
		if (onSuccess) {
			onSuccess(currentShow);
		}
		if (onFinish) {
			onFinish();
		}
	})).fail(crl::guard(this, [=](const MTP::Error &error) {
		_requestId = 0;
		if (passcodeClosing && *passcodeClosing) {
			finish();
			return;
		}
		if (box && box->handleCustomCheckError(error)) {
			return;
		}
		const auto &type = error.type();
		const auto problem = [&] {
			if (type == u"CHANNELS_ADMIN_PUBLIC_TOO_MUCH"_q) {
				return tr::lng_channels_too_much_public_other(tr::now);
			} else if (type == u"CHANNELS_ADMIN_LOCATED_TOO_MUCH"_q) {
				return tr::lng_channels_too_much_located_other(tr::now);
			} else if (type == u"ADMINS_TOO_MUCH"_q) {
				return (_peer->isBroadcast()
					? tr::lng_error_admin_limit_channel
					: tr::lng_error_admin_limit)(tr::now);
			} else if (type == u"CHANNEL_INVALID"_q
				|| type == u"CHANNEL_PRIVATE"_q
				|| type == u"CHAT_ADMIN_REQUIRED"_q
				|| type == u"CHAT_CREATOR_REQUIRED"_q
				|| type == u"PARTICIPANT_MISSING"_q
				|| type == u"USER_NOT_PARTICIPANT"_q) {
				return (_peer->isBroadcast()
					? tr::lng_channel_not_accessible
					: tr::lng_group_not_accessible)(tr::now);
			}
			return Lang::Hard::ServerError();
		}();
		const auto show = _show;
		const auto onFinish = _onFinish;
		_finished = true;
		show->showBox(Ui::MakeInformBox(problem));
		if (box) {
			box->closeBox();
		}
		if (onFinish) {
			onFinish();
		}
	})).handleFloodErrors().send();
}
