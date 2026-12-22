/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/username_box.h"

#include "base/timer.h"
#include "boxes/peers/edit_peer_common.h"
#include "boxes/peers/edit_peer_usernames_list.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_app_config_values.h"
#include "main/main_session.h"
#include "mtproto/sender.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/text/text_variant.h"
#include "ui/toast/toast.h"
#include "ui/widgets/fields/special_fields.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/follow_slide_wrap.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"

#include "styles/style_boxes.h"
#include "styles/style_edit_peer_members.h"
#include "styles/style_layers.h"

namespace {

const auto kLockedText = u"用户名仅支持设置一次，已锁定不可修改；如需变更请联系管理员"_q;
const auto kOneTimeText = u"用户名只能设置一次，设置后不可修改"_q;
const auto kInvalidText = u"用户名格式不正确：须以字母开头，5-32 位英文字母、数字或下划线"_q;
const auto kOccupiedText = u"该用户名已被占用，请换一个"_q;

[[nodiscard]] bool UsernameLocked(not_null<PeerData*> peer) {
	const auto &config = peer->session().appConfig();
	return peer->isSelf()
		&& !config.get<bool>(u"fdb_is_admin"_q, false)
		&& config.get<bool>(u"fdb_username_locked"_q, false);
}

[[nodiscard]] bool UsernameOneTimeOnly(not_null<PeerData*> peer) {
	const auto &config = peer->session().appConfig();
	return peer->isSelf()
		&& !config.get<bool>(u"fdb_is_admin"_q, false)
		&& config.get<bool>(u"fdb_username_one_time_only"_q, false);
}

[[nodiscard]] bool UsernameChangeDisabled(not_null<PeerData*> peer) {
	const auto &config = peer->session().appConfig();
	return peer->isSelf()
		&& !config.get<bool>(u"fdb_is_admin"_q, false)
		&& !config.get<bool>(u"fdb_allow_change_username"_q, true);
}

class UsernameEditor final : public Ui::RpWidget {
public:
	UsernameEditor(not_null<Ui::RpWidget*>, not_null<PeerData*> peer);

	void setInnerFocus();
	void setEnabled(bool value);
	[[nodiscard]] rpl::producer<> submitted() const;
	[[nodiscard]] rpl::producer<> save();
	[[nodiscard]] rpl::producer<UsernameCheckInfo> checkInfoChanged() const;
	[[nodiscard]] QString currentName() const;
	[[nodiscard]] bool nameChanged() const;
	[[nodiscard]] bool validateForSave();
	void showLocked();

protected:
	void resizeEvent(QResizeEvent *e) override;

private:
	void updateFail(const QString &error);
	void checkFail(const QString &error);

	void checkInfoPurchaseAvailable();

	void check();
	void changed();

	void checkInfoChange();

	[[nodiscard]] QString editableUsername() const;

	QString getName() const;

	const not_null<PeerData*> _peer;
	const not_null<Main::Session*> _session;
	const style::margins &_padding;
	MTP::Sender _api;

	object_ptr<Ui::UsernameInput> _username;

	mtpRequestId _saveRequestId = 0;
	mtpRequestId _checkRequestId = 0;
	QString _sentUsername, _checkUsername, _errorText, _goodText;

	base::Timer _checkTimer;

	rpl::event_stream<> _saved;
	rpl::event_stream<UsernameCheckInfo> _checkInfoChanged;

};

UsernameEditor::UsernameEditor(
	not_null<Ui::RpWidget*>,
	not_null<PeerData*> peer)
: _peer(peer)
, _session(&peer->session())
, _padding(st::usernamePadding)
, _api(&_session->mtp())
, _username(
	this,
	st::defaultInputField,
	tr::lng_username_title(),
	editableUsername(),
	QString())
, _checkTimer([=] { check(); }) {
	_goodText = editableUsername().isEmpty()
		? QString()
		: tr::lng_username_available(tr::now);

	connect(_username, &Ui::MaskedInputField::changed, [=] { changed(); });

	resize(width(), (_padding.top() + _username->height()));
}

rpl::producer<> UsernameEditor::submitted() const {
	return [=](auto consumer) {
		auto lifetime = rpl::lifetime();
		QObject::connect(
			_username,
			&Ui::MaskedInputField::submitted,
			[=] { consumer.put_next({}); });
		return lifetime;
	};
}

void UsernameEditor::setInnerFocus() {
	if (_username->isEnabled()) {
		_username->setFocusFast();
	}
}

void UsernameEditor::setEnabled(bool value) {
	_username->setEnabled(value);
	_username->setDisplayFocused(value);
}

void UsernameEditor::resizeEvent(QResizeEvent *e) {
	_username->resize(
		width() - _padding.left() - _padding.right(),
		_username->height());
	_username->moveToLeft(_padding.left(), _padding.top());
}

bool UsernameEditor::validateForSave() {
	const auto name = getName();
	if (name.isEmpty() || (name == editableUsername())) {
		return true;
	}
	if (!Ui::EditPeer::IsValidFdbUsername(name)) {
		_checkTimer.cancel();
		_api.request(base::take(_checkRequestId)).cancel();
		_username->setFocus();
		_username->showError();
		_goodText = QString();
		_errorText = kInvalidText;
		checkInfoChange();
		return false;
	}
	return true;
}

rpl::producer<> UsernameEditor::save() {
	if (UsernameChangeDisabled(_peer)) {
		_goodText = QString();
		_errorText = u"管理员已关闭修改用户名功能"_q;
		checkInfoChange();
		return _saved.events();
	}
	if (_saveRequestId) {
		return _saved.events();
	}
	if (!validateForSave()) {
		return _saved.events();
	}

	_sentUsername = getName();
	_saveRequestId = _api.request(MTPaccount_UpdateUsername(
		MTP_string(_sentUsername)
	)).done([=](const MTPUser &result) {
		_saveRequestId = 0;
		_session->data().processUser(result);
		_session->appConfig().refresh(true);
		_saved.fire_done();
	}).fail([=](const MTP::Error &error) {
		_saveRequestId = 0;
		updateFail(error.type());
	}).send();
	return _saved.events();
}

QString UsernameEditor::currentName() const {
	return getName();
}

bool UsernameEditor::nameChanged() const {
	return getName() != editableUsername();
}

void UsernameEditor::showLocked() {
	_errorText = kLockedText;
	_goodText = QString();
	checkInfoChange();
}

QString UsernameEditor::editableUsername() const {
	if (const auto user = _peer->asUser()) {
		return user->editableUsername();
	} else if (const auto channel = _peer->asChannel()) {
		return channel->editableUsername();
	} else {
		return QString();
	}
}

rpl::producer<UsernameCheckInfo> UsernameEditor::checkInfoChanged() const {
	return _checkInfoChanged.events();
}

void UsernameEditor::check() {
	_api.request(base::take(_checkRequestId)).cancel();

	const auto name = getName();
	if (!Ui::EditPeer::IsValidFdbUsername(name)) {
		return;
	}
	_checkUsername = name;
	_checkRequestId = _api.request(MTPaccount_CheckUsername(
		MTP_string(name)
	)).done([=](const MTPBool &result) {
		_checkRequestId = 0;

		_errorText = (mtpIsTrue(result)
				|| (_checkUsername == editableUsername()))
			? QString()
			: kOccupiedText;
		_goodText = _errorText.isEmpty()
			? tr::lng_username_available(tr::now)
			: QString();

		checkInfoChange();
	}).fail([=](const MTP::Error &error) {
		_checkRequestId = 0;
		checkFail(error.type());
	}).send();
}

void UsernameEditor::changed() {
	const auto name = getName();
	if (name.isEmpty()) {
		if (!_errorText.isEmpty() || !_goodText.isEmpty()) {
			_errorText = _goodText = QString();
			_checkInfoChanged.fire({ UsernameCheckInfo::Type::Default });
		}
		_checkTimer.cancel();
		_api.request(base::take(_checkRequestId)).cancel();
		return;
	}
	const auto len = int(name.size());
	for (auto i = 0; i < len; ++i) {
		const auto ch = name.at(i);
		if ((ch < 'A' || ch > 'Z')
			&& (ch < 'a' || ch > 'z')
			&& (ch < '0' || ch > '9')
			&& ch != '_') {
			if (_errorText != tr::lng_username_bad_symbols(tr::now)
				|| !_goodText.isEmpty()) {
				_goodText = QString();
				_errorText = tr::lng_username_bad_symbols(tr::now);
				checkInfoChange();
			}
			_checkTimer.cancel();
			_api.request(base::take(_checkRequestId)).cancel();
			return;
		}
	}
	const auto first = name.at(0);
	const auto startsWithLetter = (first >= 'A' && first <= 'Z')
		|| (first >= 'a' && first <= 'z');
	if (!startsWithLetter) {
		if (_errorText != kInvalidText || !_goodText.isEmpty()) {
			_goodText = QString();
			_errorText = kInvalidText;
			checkInfoChange();
		}
		_checkTimer.cancel();
		_api.request(base::take(_checkRequestId)).cancel();
		return;
	}
	if (len < Ui::EditPeer::kMinUsernameLength) {
		const auto tooShort = _peer->isSelf()
			? u"用户名至少需要 5 个字符"_q
			: tr::lng_username_too_short(tr::now);
		if (_errorText != tooShort || !_goodText.isEmpty()) {
			_goodText = QString();
			_errorText = tooShort;
			checkInfoChange();
		}
		_checkTimer.cancel();
		_api.request(base::take(_checkRequestId)).cancel();
		return;
	}
	if (!Ui::EditPeer::IsValidFdbUsername(name)) {
		if (_errorText != kInvalidText || !_goodText.isEmpty()) {
			_goodText = QString();
			_errorText = kInvalidText;
			checkInfoChange();
		}
		_checkTimer.cancel();
		_api.request(base::take(_checkRequestId)).cancel();
		return;
	}
	if (!_errorText.isEmpty() || !_goodText.isEmpty()) {
		_errorText = _goodText = QString();
		checkInfoChange();
	}
	_checkTimer.callOnce(Ui::EditPeer::kUsernameCheckTimeout);
}

void UsernameEditor::checkInfoChange() {
	if (!_errorText.isEmpty()) {
		_checkInfoChanged.fire({
			.type = UsernameCheckInfo::Type::Error,
			.text = { _errorText },
		});
	} else if (!_goodText.isEmpty()) {
		_checkInfoChanged.fire({
			.type = UsernameCheckInfo::Type::Good,
			.text = { _goodText },
		});
	} else {
		_checkInfoChanged.fire({
			.type = UsernameCheckInfo::Type::Default,
			.text = { tr::lng_username_choose(tr::now) },
		});
	}
}

void UsernameEditor::checkInfoPurchaseAvailable() {
	_username->setFocus();
	_username->showError();
	_errorText = u".bad."_q;

	_checkInfoChanged.fire(
		UsernameCheckInfo::PurchaseAvailable(_checkUsername, _peer));
}

void UsernameEditor::updateFail(const QString &error) {
	if ((error == u"USERNAME_NOT_MODIFIED"_q)
		|| (_sentUsername == editableUsername())) {
		if (const auto user = _peer->asUser()) {
			user->setName(
				TextUtilities::SingleLine(user->firstName),
				TextUtilities::SingleLine(user->lastName),
				TextUtilities::SingleLine(user->nameOrPhone),
				TextUtilities::SingleLine(_sentUsername));
		}
		_saved.fire_done();
	} else if (error == u"USERNAME_CHANGE_LOCKED"_q) {
		_username->showError();
		setEnabled(false);
		showLocked();
		_session->appConfig().refresh(true);
	} else if (error == u"USERNAME_INVALID"_q) {
		_username->setFocus();
		_username->showError();
		_errorText = kInvalidText;
		checkInfoChange();
	} else if ((error == u"USERNAME_OCCUPIED"_q)
		|| (error == u"USERNAMES_UNAVAILABLE"_q)) {
		_username->setFocus();
		_username->showError();
		_errorText = kOccupiedText;
		checkInfoChange();
	} else if (error == u"USERNAME_PURCHASE_AVAILABLE"_q) {
		checkInfoPurchaseAvailable();
	} else {
		_username->setFocus();
		_username->showError();
		_errorText = u"用户名保存失败，请稍后重试"_q;
		checkInfoChange();
	}
}

void UsernameEditor::checkFail(const QString &error) {
	if (error == u"USERNAME_CHANGE_LOCKED"_q) {
		showLocked();
	} else if (error == u"USERNAME_INVALID"_q) {
		_errorText = kInvalidText;
		checkInfoChange();
	} else if ((error == u"USERNAME_OCCUPIED"_q)
		&& (_checkUsername != editableUsername())) {
		_errorText = kOccupiedText;
		checkInfoChange();
	} else if (error == u"USERNAME_PURCHASE_AVAILABLE"_q) {
		checkInfoPurchaseAvailable();
	} else {
		_goodText = QString();
		_username->setFocus();
	}
}

QString UsernameEditor::getName() const {
	return _username->text().replace('@', QString()).trimmed();
}

} // namespace

void UsernamesBox(
		not_null<Ui::GenericBox*> box,
		not_null<PeerData*> peer) {
	const auto isBot = peer && peer->isUser() && peer->asUser()->isBot();
	box->setTitle(isBot
		? tr::lng_bot_username_title()
		: tr::lng_username_title());

	const auto container = box->verticalLayout();

	const auto disabled = !isBot && UsernameChangeDisabled(peer);
	const auto locked = !isBot && !disabled && UsernameLocked(peer);
	const auto readOnly = disabled || locked;
	const auto oneTime = !isBot && !readOnly && UsernameOneTimeOnly(peer);

	const auto editor = box->addRow(
		object_ptr<UsernameEditor>(box, peer),
		style::margins());
	editor->setEnabled(!isBot && !readOnly);
	box->setFocusCallback([=] { editor->setInnerFocus(); });

	AddUsernameCheckLabel(
		container,
		disabled
			? (rpl::single(UsernameCheckInfo{
				.type = UsernameCheckInfo::Type::Error,
				.text = { u"管理员已关闭修改用户名功能"_q },
			}) | rpl::type_erased)
			: locked
			? (rpl::single(UsernameCheckInfo{
				.type = UsernameCheckInfo::Type::Error,
				.text = { u"用户名已锁定，不可修改"_q },
			}) | rpl::type_erased)
			: editor->checkInfoChanged());

	auto description = [&]() -> rpl::producer<TextWithEntities> {
		if (disabled) {
			return rpl::single(TextWithEntities{
				u"管理员已关闭修改用户名功能，如需变更请联系管理员"_q,
			});
		} else if (locked) {
			return rpl::single(TextWithEntities{ kLockedText });
		} else if (oneTime) {
			return rpl::single(TextWithEntities{
				kOneTimeText
					+ u"。\n\n用户名须以字母开头，可由英文字母、数字和下划线组成，长度 5-32 位。设置后其他人可以通过 @用户名 找到您。"_q,
			});
		} else if (!isBot) {
			return tr::lng_username_description1(
				tr::rich
			) | rpl::map([](TextWithEntities d1) {
				return d1.append(
					u"\n\n用户名须以字母开头，可由英文字母、数字和下划线组成，长度 5-32 位。"_q);
			});
		}
		if (const auto url = AppConfig::FragmentLink(&peer->session())) {
			const auto link = tr::link(
				tr::lng_bot_username_description1_link(tr::now),
				*url);
			return tr::lng_bot_username_description1(
				lt_link,
				rpl::single(link),
				tr::rich);
		}
		return rpl::single<TextWithEntities>({});
	}();
	container->add(object_ptr<Ui::DividerLabel>(
		container,
		object_ptr<Ui::FlatLabel>(
			container,
			std::move(description),
			st::boxDividerLabel),
		st::defaultBoxDividerLabelPadding));

	const auto list = box->addRow(
		object_ptr<UsernamesList>(
			box,
			peer,
			box->uiShow(),
			!isBot
				? [=] { box->scrollToY(0); editor->setInnerFocus(); }
				: Fn<void()>(nullptr)),
		style::margins());

	const auto save = [=] {
		if (UsernameChangeDisabled(peer)) {
			box->uiShow()->showToast(u"管理员已关闭修改用户名功能"_q);
			return;
		}
		list->save(
		) | rpl::on_done([=] {
			editor->save(
			) | rpl::on_done([=] {
				if (oneTime) {
					peer->session().appConfig().refresh(true);
				}
				box->closeBox();
			}, box->lifetime());
		}, box->lifetime());
	};
	const auto finish = [=] {
		if (readOnly) {
			box->closeBox();
			return;
		} else if (UsernameChangeDisabled(peer)) {
			box->uiShow()->showToast(u"管理员已关闭修改用户名功能"_q);
			return;
		} else if (!editor->validateForSave()) {
			return;
		} else if (!oneTime
			|| !editor->nameChanged()
			|| editor->currentName().isEmpty()) {
			save();
			return;
		}
		box->uiShow()->showBox(Ui::MakeConfirmBox({
			.text = kOneTimeText
				+ u"。\n\n确定将用户名设置为 @"_q
				+ editor->currentName()
				+ u" 吗？"_q,
			.confirmed = [=](Fn<void()> close) {
				close();
				save();
			},
			.confirmText = u"确定设置"_q,
			.cancelText = u"再想想"_q,
			.title = u"设置用户名"_q,
		}));
	};
	editor->submitted(
	) | rpl::on_next(finish, editor->lifetime());

	if (isBot || readOnly) {
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	} else {
		box->addButton(tr::lng_settings_save(), finish);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}
}

void AddUsernameCheckLabel(
		not_null<Ui::VerticalLayout*> container,
		rpl::producer<UsernameCheckInfo> checkInfo) {
	const auto padding = st::boxRowPadding;
	const auto &st = st::aboutRevokePublicLabel;
	const auto skip = (st::usernameSkip - st.style.font->height) / 4;

	auto wrapped = object_ptr<Ui::VerticalLayout>(container);
	Ui::AddSkip(wrapped, skip);
	const auto label = wrapped->add(object_ptr<Ui::FlatLabel>(wrapped, st));
	Ui::AddSkip(wrapped, skip);

	Ui::AddSkip(container, skip);
	container->add(
		object_ptr<Ui::FollowSlideWrap<Ui::VerticalLayout>>(
			container,
			std::move(wrapped)),
		padding);

	rpl::combine(
		std::move(checkInfo),
		container->widthValue()
	) | rpl::on_next([=](const UsernameCheckInfo &info, int w) {
		using Type = UsernameCheckInfo::Type;
		label->setMarkedText(info.text);
		const auto &color = (info.type == Type::Good)
			? st::boxTextFgGood
			: (info.type == Type::Error)
			? st::boxTextFgError
			: st::usernameDefaultFg;
		label->setTextColorOverride(color->c);
		label->resizeToWidth(w - padding.left() - padding.right());
	}, label->lifetime());
	Ui::AddSkip(container, skip);
}

UsernameCheckInfo UsernameCheckInfo::PurchaseAvailable(
		const QString &username,
		not_null<PeerData*> peer) {
	if (const auto fragmentLink = AppConfig::FragmentLink(&peer->session())) {
		return {
			.type = UsernameCheckInfo::Type::Default,
			.text = tr::lng_username_purchase_available(
				tr::now,
				lt_link,
				tr::link(
					tr::lng_username_purchase_available_link(tr::now),
					(*fragmentLink) + u"/username/"_q + username),
				tr::rich),
		};
	} else {
		return {
			.type = UsernameCheckInfo::Type::Error,
			.text = { u"INTERNAL_SERVER_ERROR"_q },
		};
	}
}
