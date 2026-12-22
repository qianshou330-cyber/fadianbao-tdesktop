/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_controller.h"

#include "api/api_updates.h"
#include "apiwrap.h" // ApiWrap::acceptTerms.
#include "chat_helpers/emoji_sets_manager.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "data/components/promo_suggestions.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "export/export_manager.h"
#include "inline_bots/bot_attach_web_view.h"
#include "intro/intro_widget.h"
#include "lang/lang_hardcoded.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "media/view/media_view_open_common.h"
#include "mtproto/mtproto_config.h"
#include "platform/platform_window_title.h"
#include "settings/settings_common.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/platform/ui_platform_window.h"
#include "ui/toast/toast.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/emoji_config.h"
#include "ui/painter.h"
#include "ui/userpic_view.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "window/themes/window_theme_editor.h"
#include "window/window_columns.h"
#include "window/window_logout_box.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

#include <QtGui/QContextMenuEvent>
#include <QtGui/QFontMetrics>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainterPath>
#include <QtGui/QWindow>
#include <QtGui/QScreen>
#include <QtWidgets/QApplication>

#include <algorithm>

namespace Window {
namespace {

class MiniAppFloatingBubble final : public Ui::RpWidget {
public:
	MiniAppFloatingBubble(
		not_null<QWidget*> parent,
		not_null<Controller*> window,
		not_null<Main::Session*> session);

	void syncFromSession();
	void clampToParent();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void setVisibleHook(bool visible) override;

private:
	static constexpr auto kShadowMarginBase = 4;
	static constexpr auto kPillHeightBase = 44;
	static constexpr auto kAvatarSizeBase = 28;
	static constexpr auto kCloseSizeBase = 24;
	static constexpr auto kMinWidthBase = 152;
	static constexpr auto kMaxWidthBase = 248;

	[[nodiscard]] static int ShadowMargin() {
		return style::ConvertScale(kShadowMarginBase);
	}
	[[nodiscard]] static int PillHeight() {
		return style::ConvertScale(kPillHeightBase);
	}
	[[nodiscard]] static int TotalHeight() {
		return PillHeight() + ShadowMargin() * 2;
	}
	[[nodiscard]] static int AvatarSize() {
		return style::ConvertScale(kAvatarSizeBase);
	}
	[[nodiscard]] static int CloseSize() {
		return style::ConvertScale(kCloseSizeBase);
	}
	[[nodiscard]] static int MinWidth() {
		return style::ConvertScale(kMinWidthBase);
	}
	[[nodiscard]] static int MaxWidth() {
		return style::ConvertScale(kMaxWidthBase);
	}

	[[nodiscard]] bool isBlockedByLock() const;
	[[nodiscard]] QRect pillRect() const;
	[[nodiscard]] QRect closeRect() const;
	void updateSizeForTitle();
	void showContextMenu(QPoint globalPos);

	const not_null<Controller*> _window;
	const not_null<Main::Session*> _session;
	base::weak_ptr<InlineBots::WebViewInstance> _instance;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	UserData *_bot = nullptr;
	Ui::PeerUserpicView _userpicView;
	QString _title;
	int _count = 0;

	bool _customPos = false;
	bool _pressed = false;
	bool _pressedClose = false;
	bool _dragging = false;
	bool _hovered = false;
	bool _hoveredClose = false;
	QPoint _pressGlobalPos;
	QPoint _pressWidgetPos;

};

MiniAppFloatingBubble::MiniAppFloatingBubble(
	not_null<QWidget*> parent,
	not_null<Controller*> window,
	not_null<Main::Session*> session)
: Ui::RpWidget(parent)
, _window(window)
, _session(session) {
	setMouseTracking(true);
	setCursor(style::cur_pointer);
	resize(MinWidth(), TotalHeight());
	style::PaletteChanged(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
	hide();
}

bool MiniAppFloatingBubble::isBlockedByLock() const {
	return _window->locked() || Core::App().passcodeLocked();
}

QRect MiniAppFloatingBubble::pillRect() const {
	const auto shadow = ShadowMargin();
	return rect().adjusted(shadow, shadow, -shadow, -shadow);
}

QRect MiniAppFloatingBubble::closeRect() const {
	const auto pill = pillRect();
	const auto closeSize = CloseSize();
	const auto rightPad = style::ConvertScale(8);
	return QRect(
		pill.x() + pill.width() - closeSize - rightPad,
		pill.y() + (pill.height() - closeSize) / 2,
		closeSize,
		closeSize);
}

void MiniAppFloatingBubble::updateSizeForTitle() {
	const auto display = (_count > 1)
		? u"%1 (+%2)"_q.arg(_title).arg(_count - 1)
		: _title;
	const auto fm = QFontMetrics(st::semiboldFont->f);
	const auto textW = fm.horizontalAdvance(display);
	const auto shadow = ShadowMargin();
	const auto outerPad = style::ConvertScale(10);
	const auto gap = style::ConvertScale(8);
	const auto wantedW = shadow * 2
		+ outerPad
		+ AvatarSize()
		+ gap
		+ textW
		+ gap
		+ CloseSize()
		+ outerPad;
	const auto wantedPillH = std::max(
		PillHeight(),
		fm.height() + style::ConvertScale(14));
	resize(
		std::clamp(wantedW, MinWidth(), MaxWidth()),
		wantedPillH + shadow * 2);
}

void MiniAppFloatingBubble::clampToParent() {
	const auto parent = parentWidget();
	if (!parent) {
		return;
	}
	const auto bounds = parent->rect();
	if (bounds.isEmpty()) {
		return;
	}
	const auto edgeMargin = style::ConvertScale(10);
	const auto maxX = std::max(edgeMargin, bounds.width() - width() - edgeMargin);
	const auto maxY = std::max(edgeMargin, bounds.height() - height() - edgeMargin);
	if (!_customPos) {
		const auto defaultX = std::max(
			edgeMargin,
			bounds.width() - width() - style::ConvertScale(18));
		const auto defaultY = std::max(
			edgeMargin,
			bounds.height() - height() - style::ConvertScale(82));
		move(defaultX, defaultY);
		return;
	}
	move(
		std::clamp(x(), edgeMargin, maxX),
		std::clamp(y(), edgeMargin, maxY));
}

void MiniAppFloatingBubble::syncFromSession() {
	const auto list = _session->attachWebView().minimizedInstances();
	if (list.empty()) {
		_instance = nullptr;
		_bot = nullptr;
		_userpicView = {};
		_title.clear();
		_count = 0;
		_pressed = false;
		_pressedClose = false;
		_dragging = false;
		_hovered = false;
		_hoveredClose = false;
		hide();
		return;
	}
	const auto &top = list.back();
	if (_bot != top.bot.get()) {
		_bot = top.bot.get();
		_userpicView = {};
		_bot->loadUserpic();
	}
	_instance = top.instance;
	_title = !top.title.isEmpty() ? top.title : u"小程序"_q;
	_count = int(list.size());
	setToolTip(u"点击恢复「%1」（可拖动，右键更多）"_q.arg(_title));
	updateSizeForTitle();
	clampToParent();
	if (isBlockedByLock() || _window->isLayerShown()) {
		_pressed = false;
		_pressedClose = false;
		_dragging = false;
		_hovered = false;
		_hoveredClose = false;
		hide();
		return;
	}
	show();
	if (!_window->isLayerShown()) {
		raise();
	}
	update();
}

void MiniAppFloatingBubble::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto isDark = (st::windowBg->c.lightness() < 128);
	const auto pill = QRectF(pillRect());
	const auto radius = pill.height() / 2.;
	const auto s2 = style::ConvertScale(2.);
	const auto s1 = style::ConvertScale(1.);
	const auto s4 = style::ConvertScale(4.);
	const auto sHalf = style::ConvertScale(0.5);
	const auto s25 = style::ConvertScale(2.5);

	// Soft elevation shadow.
	p.setPen(Qt::NoPen);
	p.setBrush(isDark ? QColor(0, 0, 0, 28) : QColor(15, 23, 42, 18));
	p.drawRoundedRect(pill.adjusted(-s2, s1, s2, s4), radius + s2, radius + s2);
	p.setBrush(isDark ? QColor(0, 0, 0, 46) : QColor(15, 23, 42, 30));
	p.drawRoundedRect(
		pill.adjusted(-sHalf, s1, sHalf, s25),
		radius + sHalf,
		radius + sHalf);

	// Theme-adaptive frosted pill surface.
	const auto surfaceBg = isDark
		? (_hovered ? QColor(34, 38, 46, 242) : QColor(24, 27, 33, 234))
		: (_hovered ? QColor(248, 250, 252, 248) : QColor(255, 255, 255, 240));
	const auto surfaceBorder = isDark
		? QColor(255, 255, 255, _hovered ? 64 : 44)
		: QColor(15, 23, 42, _hovered ? 52 : 34);
	p.setBrush(surfaceBg);
	p.setPen(QPen(surfaceBorder, s1));
	p.drawRoundedRect(pill.adjusted(sHalf, sHalf, -sHalf, -sHalf), radius, radius);

	// Bot avatar + live green indicator dot.
	const auto avatarSize = AvatarSize();
	const auto avatarPad = style::ConvertScale(8);
	const auto avatarX = int(pill.x()) + avatarPad;
	const auto avatarY = int(pill.y()) + (int(pill.height()) - avatarSize) / 2;
	if (_bot) {
		_bot->paintUserpicLeft(
			p,
			_userpicView,
			avatarX,
			avatarY,
			width(),
			avatarSize,
			true);
	} else {
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(64, 158, 255));
		p.drawEllipse(avatarX, avatarY, avatarSize, avatarSize);
	}
	const auto dotOffset = style::ConvertScale(3.);
	const auto dotCenter = QPointF(
		avatarX + avatarSize - dotOffset,
		avatarY + avatarSize - dotOffset);
	const auto dotRadius = style::ConvertScale(4.);
	p.setPen(QPen(
		isDark ? QColor(24, 27, 33) : QColor(255, 255, 255),
		style::ConvertScale(1.6)));
	p.setBrush(QColor(46, 213, 115));
	p.drawEllipse(dotCenter, dotRadius, dotRadius);

	// Elided Mini App title.
	const auto closeR = closeRect();
	const auto textLeft = avatarX + avatarSize + style::ConvertScale(8);
	const auto textRight = closeR.x() - style::ConvertScale(6);
	const auto textWidth = std::max(0, textRight - textLeft);
	const auto display = (_count > 1)
		? u"%1 (+%2)"_q.arg(_title).arg(_count - 1)
		: _title;
	p.setFont(st::semiboldFont->f);
	const auto elided = QFontMetrics(st::semiboldFont->f).elidedText(
		display,
		Qt::ElideRight,
		textWidth);
	p.setPen(isDark
		? QColor(255, 255, 255, 242)
		: QColor(22, 30, 42, 242));
	p.drawText(
		QRect(textLeft, int(pill.y()), textWidth, int(pill.height())),
		Qt::AlignVCenter | Qt::AlignLeft,
		elided);

	// Quick close × button.
	if (_hoveredClose) {
		p.setPen(Qt::NoPen);
		p.setBrush(isDark
			? QColor(255, 255, 255, 38)
			: QColor(15, 23, 42, 24));
		p.drawEllipse(closeR);
	}
	auto pen = QPen(
		isDark
			? QColor(255, 255, 255, _hoveredClose ? 245 : 185)
			: QColor(22, 30, 42, _hoveredClose ? 235 : 155),
		style::ConvertScale(1.7),
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);
	p.setPen(pen);
	const auto c = QRectF(closeR).center();
	const auto half = style::ConvertScale(4.2);
	p.drawLine(QPointF(c.x() - half, c.y() - half), QPointF(c.x() + half, c.y() + half));
	p.drawLine(QPointF(c.x() + half, c.y() - half), QPointF(c.x() - half, c.y() + half));
}

void MiniAppFloatingBubble::showContextMenu(QPoint globalPos) {
	if (isBlockedByLock() || _window->isLayerShown()) {
		if (_contextMenu) {
			_contextMenu->hideMenu(true);
		}
		hide();
		return;
	}
	const auto list = _session->attachWebView().minimizedInstances();
	if (list.empty()) {
		_contextMenu = nullptr;
		return;
	}
	const auto currentWeak = list.back().instance;
	const auto attachWeak = base::make_weak(&_session->attachWebView());

	_contextMenu = nullptr;
	_contextMenu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	const auto addAction = Ui::Menu::CreateAddActionCallback(_contextMenu);
	addAction(
		u"还原当前小程序"_q,
		[currentWeak] {
			if (const auto strong = currentWeak.get()) {
				strong->restore();
			}
		},
		&st::menuIconExpand);
	addAction(
		u"关闭当前小程序"_q,
		[currentWeak] {
			if (const auto strong = currentWeak.get()) {
				strong->close();
			}
		},
		&st::menuIconCancel);
	if (list.size() > 1) {
		_contextMenu->addSeparator();
		for (auto i = list.size(); i > 0; --i) {
			const auto &item = list[i - 1];
			const auto itemWeak = item.instance;
			const auto itemTitle = !item.title.isEmpty()
				? item.title
				: u"小程序"_q;
			addAction(
				itemTitle,
				[itemWeak] {
					if (const auto strong = itemWeak.get()) {
						strong->restore();
					}
				},
				&st::menuIconBot);
		}
	}
	_contextMenu->addSeparator();
	addAction({
		.text = u"关闭全部小程序"_q,
		.handler = [attachWeak] {
			if (const auto strong = attachWeak.get()) {
				strong->closeAll();
			}
		},
		.icon = &st::menuIconDeleteAttention,
		.isAttention = true,
	});
	_contextMenu->popup(globalPos);
}

void MiniAppFloatingBubble::mousePressEvent(QMouseEvent *e) {
	if (isBlockedByLock() || _window->isLayerShown()) {
		_pressed = false;
		_pressedClose = false;
		_dragging = false;
		hide();
		return;
	}
	if (e->button() == Qt::RightButton) {
		_pressed = false;
		_pressedClose = false;
		_dragging = false;
		e->accept();
		return;
	}
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = true;
	_dragging = false;
	_pressedClose = closeRect().contains(e->pos());
	_pressGlobalPos = e->globalPos();
	_pressWidgetPos = pos();
	if (!_window->isLayerShown()) {
		raise();
	}
}

void MiniAppFloatingBubble::mouseMoveEvent(QMouseEvent *e) {
	const auto overClose = closeRect().contains(e->pos());
	const auto overPill = pillRect().contains(e->pos());
	if (_hovered != overPill || _hoveredClose != overClose) {
		_hovered = overPill;
		_hoveredClose = overClose;
		setToolTip(_hoveredClose
			? u"关闭小程序"_q
			: u"点击恢复「%1」（可拖动，右键更多）"_q.arg(_title));
		update();
	}
	if (!_pressed) {
		return;
	}
	const auto delta = e->globalPos() - _pressGlobalPos;
	if (!_dragging && delta.manhattanLength() >= QApplication::startDragDistance()) {
		_dragging = true;
		_pressedClose = false;
	}
	if (_dragging) {
		_customPos = true;
		move(_pressWidgetPos + delta);
		clampToParent();
	}
}

void MiniAppFloatingBubble::mouseReleaseEvent(QMouseEvent *e) {
	if (isBlockedByLock()) {
		_pressed = false;
		_pressedClose = false;
		_dragging = false;
		hide();
		return;
	}
	if (e->button() != Qt::LeftButton || !_pressed) {
		return;
	}
	const auto wasDragging = _dragging;
	const auto wasClose = _pressedClose && closeRect().contains(e->pos());
	_pressed = false;
	_dragging = false;
	_pressedClose = false;
	if (wasDragging) {
		clampToParent();
		return;
	}
	if (const auto strong = _instance.get()) {
		if (wasClose) {
			strong->close();
		} else {
			strong->restore();
		}
	}
}

void MiniAppFloatingBubble::contextMenuEvent(QContextMenuEvent *e) {
	if (isBlockedByLock() || _window->isLayerShown()) {
		hide();
		e->accept();
		return;
	}
	_pressed = false;
	_pressedClose = false;
	_dragging = false;
	e->accept();
	showContextMenu(
		(e->reason() == QContextMenuEvent::Mouse)
			? e->globalPos()
			: mapToGlobal(rect().center()));
}

void MiniAppFloatingBubble::leaveEventHook(QEvent *e) {
	if (_hovered || _hoveredClose) {
		_hovered = false;
		_hoveredClose = false;
		update();
	}
}

void MiniAppFloatingBubble::setVisibleHook(bool visible) {
	if (!visible && _contextMenu) {
		_contextMenu->hideMenu(true);
	}
	Ui::RpWidget::setVisibleHook(visible);
}

class Show final : public Ui::Show {
public:
	explicit Show(not_null<Controller*> window);

	void showOrHideBoxOrLayer(
		std::variant<
			v::null_t,
			object_ptr<Ui::BoxContent>,
			std::unique_ptr<Ui::LayerWidget>> &&layer,
		Ui::LayerOptions options,
		anim::type animated) const override;
	[[nodiscard]] not_null<QWidget*> toastParent() const override;
	[[nodiscard]] bool valid() const override;
	operator bool() const override;

private:
	const base::weak_ptr<Controller> _window;

};

Show::Show(not_null<Controller*> window)
: _window(base::make_weak(window)) {
}

void Show::showOrHideBoxOrLayer(
		std::variant<
			v::null_t,
			object_ptr<Ui::BoxContent>,
			std::unique_ptr<Ui::LayerWidget>> &&layer,
		Ui::LayerOptions options,
		anim::type animated) const {
	if (const auto window = _window.get()) {
		window->widget()->showOrHideBoxOrLayer(
			std::move(layer),
			options,
			animated);
	}
}

not_null<QWidget*> Show::toastParent() const {
	const auto window = _window.get();
	Assert(window != nullptr);
	return window->widget()->bodyWidget();
}

bool Show::valid() const {
	return !_window.empty();
}

Show::operator bool() const {
	return valid();
}

} // namespace

Controller::Controller() : Controller(CreateArgs{ nullptr }) {
}

Controller::Controller(SeparateId id, MsgId showAtMsgId)
: Controller(CreateArgs{ id }) {
	if (id) {
		showAccount(id.account, showAtMsgId);
	}
}

Controller::Controller(CreateArgs &&args)
: _id(args.id)
, _isActiveTimer([=] { updateIsActive(); })
, _widget(this)
, _adaptive(std::make_unique<Adaptive>())
, _columns(std::make_unique<Columns>(this)) {
	_widget.init();
}

Controller::~Controller() {
	// We want to delete all widgets before the _sessionController.
	_widget.ui_hideSettingsAndLayer(anim::type::instant);
	_widget.clearWidgets();
	_accountLifetime.destroy();
	_sessionControllerValue = nullptr;
	_sessionController = nullptr;
}

SeparateId Controller::id() const {
	return _id;
}

bool Controller::isPrimary() const {
	return _id.primary();
}

Main::Account &Controller::account() const {
	Expects(_id.account != nullptr);

	return *_id.account;
}

void Controller::showAccount(not_null<Main::Account*> account) {
	showAccount(account, ShowAtUnreadMsgId);
}

void Controller::showAccount(
		not_null<Main::Account*> account,
		MsgId singlePeerShowAtMsgId) {
	Expects(isPrimary() || _id.account == account);

	const auto prevAccount = _id.account;
	const auto prevSession = maybeSession();
	const auto prevSessionUniqueId = prevSession
		? prevSession->uniqueId()
		: 0;
	// Weak: the account can be destroyed by removeRedundantAccounts()
	// before this subscription fires again.
	const auto accountBeforeIntro = (prevAccount
		&& prevAccount != account
		&& prevAccount->sessionExists())
		? base::make_weak(prevAccount)
		: base::weak_ptr<Main::Account>();
	_accountLifetime.destroy();
	_id.account = account;
	Core::App().checkWindowId(this);

	if (!prevAccount && Core::App().isWindowInSettings(this)) {
		_columns->seedFirstWindow();
	}

	if (!isPrimary()) {
		_id.account->sessionChanges(
		) | rpl::on_next([=](Main::Session *session) {
			Core::App().closeWindow(this);
		}, _accountLifetime);
	}

	_id.account->sessionValue(
	) | rpl::on_next([=](Main::Session *session) {
		const auto was = base::take(_sessionController);
		_sessionController = session
			? std::make_unique<SessionController>(session, this)
			: nullptr;
		_sessionControllerValue = _sessionController.get();

		auto oldContentCache = _widget.grabForSlideAnimation();
		_widget.updateWindowIcon();
		if (session) {
			setupSideBar();
			setupMain(singlePeerShowAtMsgId, std::move(oldContentCache));

			session->updates().isIdleValue(
			) | rpl::filter([=](bool idle) {
				return !idle;
			}) | rpl::on_next([=] {
				widget()->checkActivation();
			}, _sessionController->lifetime());

			session->termsLockValue(
			) | rpl::on_next([=] {
				checkLockByTerms();
				_widget.updateGlobalMenu();
			}, _sessionController->lifetime());

			widget()->setInnerFocus();

			_sessionController->activeChatChanges(
			) | rpl::on_next([=] {
				_widget.updateTitle();
			}, _sessionController->lifetime());
			_widget.updateTitle();

			if (session->promoSuggestions().setupEmailState()
				!= Data::SetupEmailState::None) {
				_widget.setupSetupEmailLock();
			}

			session->updates().updateOnline(crl::now());
		} else {
			sideBarChanged();
			setupIntro(
				accountBeforeIntro.get(),
				std::move(oldContentCache));
			_widget.updateTitle();
			_widget.updateGlobalMenu();
		}

		crl::on_main(this, [=] {
			if (!prevSessionUniqueId) {
				return;
			}
			for (auto &[index, account] : _id.account->domain().accounts()) {
				if (const auto anotherSession = account->maybeSession()) {
					if (anotherSession->uniqueId() == prevSessionUniqueId) {
						anotherSession->updates().updateOnline(crl::now());
						return;
					}
				}
			}
		});
	}, _accountLifetime);
}

void Controller::setupSideBar() {
	Expects(_sessionController != nullptr);

	if (!isPrimary()) {
		return;
	}
	_sessionController->filtersMenuChanged(
	) | rpl::on_next([=] {
		sideBarChanged();
	}, _sessionController->lifetime());

	if (_sessionController->session().appConfig().get<bool>(
			u"fdb_allow_chat_folders"_q,
			true)
		&& _sessionController->session().settings().dialogsFiltersEnabled()
		&& _sessionController->enoughSpaceForFilters()
		&& !Core::App().settings().chatFiltersHorizontal()) {
		_sessionController->toggleFiltersMenu(true);
	} else {
		sideBarChanged();
	}
}

void Controller::checkLockByTerms() {
	const auto data = account().sessionExists()
		? account().session().termsLocked()
		: std::nullopt;
	if (!data) {
		if (_termsBox) {
			_termsBox->closeBox();
		}
		return;
	}
	hideSettingsAndLayer(anim::type::instant);
	Wallet::CloseWallet(&account().session());
	const auto box = show(Box<TermsBox>(
		*data,
		tr::lng_terms_agree(),
		tr::lng_terms_decline()));

	box->setCloseByEscape(false);
	box->setCloseByOutsideClick(false);

	const auto id = data->id;
	box->agreeClicks(
	) | rpl::on_next([=] {
		const auto mention = box ? box->lastClickedMention() : QString();
		box->closeBox();
		if (const auto session = account().maybeSession()) {
			session->api().acceptTerms(id);
			session->unlockTerms();
			if (!mention.isEmpty()) {
				MentionClickHandler(mention).onClick({});
			}
		}
	}, box->lifetime());

	box->cancelClicks(
	) | rpl::on_next([=] {
		showTermsDecline();
	}, box->lifetime());

	QObject::connect(box.get(), &QObject::destroyed, [=] {
		crl::on_main(widget(), [=] { checkLockByTerms(); });
	});

	_termsBox = box;
}

void Controller::showTermsDecline() {
	const auto box = show(Box<Window::TermsBox>(
		TextWithEntities{ tr::lng_terms_update_sorry(tr::now) },
		tr::lng_terms_decline_and_delete(),
		tr::lng_terms_back(),
		true));

	box->agreeClicks(
	) | rpl::on_next([=] {
		if (box) {
			box->closeBox();
		}
		showTermsDelete();
	}, box->lifetime());

	box->cancelClicks(
	) | rpl::on_next([=] {
		if (box) {
			box->closeBox();
		}
	}, box->lifetime());
}

void Controller::showTermsDelete() {
	const auto deleteByTerms = [=] {
		if (const auto session = account().maybeSession()) {
			session->termsDeleteNow();
		} else {
			hideLayer();
		}
	};
	show(Ui::MakeConfirmBox({
		.text = tr::lng_terms_delete_warning(),
		.confirmed = deleteByTerms,
		.confirmText = tr::lng_terms_delete_now(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

void Controller::firstShow() {
	_widget.firstShow();
}

void Controller::finishFirstShow() {
	_widget.finishFirstShow();
	checkThemeEditor();
}

Main::Session *Controller::maybeSession() const {
	return _id.account ? _id.account->maybeSession() : nullptr;
}

auto Controller::sessionControllerValue() const
-> rpl::producer<SessionController*> {
	return _sessionControllerValue.value();
}

bool Controller::locked() const {
	if (Core::App().passcodeLocked()/* || Core::App().setupEmailLocked()*/) {
		return true;
	} else if (const auto controller = sessionController()) {
		return controller->session().termsLocked().has_value();
	}
	return false;
}

void Controller::checkThemeEditor() {
	using namespace Window::Theme;

	if (const auto editing = Background()->editingTheme()) {
		showRightColumn(Box<Editor>(this, *editing));
	}
}

void Controller::setupPasscodeLock() {
	_widget.setupPasscodeLock();
}

void Controller::clearPasscodeLock() {
	if (!_id) {
		showAccount(&Core::App().activeAccount());
	} else {
		_widget.clearPasscodeLock();
	}
}

void Controller::setupSetupEmailLock() {
	if (const auto &session = _sessionController) {
		if (session->session().promoSuggestions().setupEmailState()
			!= Data::SetupEmailState::None) {
			_widget.setupSetupEmailLock();
		}
	}
}

void Controller::clearSetupEmailLock() {
	_widget.clearSetupEmailLock();
}

void Controller::setupIntro(
		Main::Account *accountBeforeIntro,
		QPixmap oldContentCache) {
	const auto point = Core::App().domain().maybeLastOrSomeAuthedAccount()
		? Intro::EnterPoint::Qr
		: Intro::EnterPoint::Start;
	_widget.setupIntro(point, accountBeforeIntro, std::move(oldContentCache));
}

void Controller::setupMain(
		MsgId singlePeerShowAtMsgId,
		QPixmap oldContentCache) {
	Expects(_sessionController != nullptr);

	_widget.setupMain(singlePeerShowAtMsgId, std::move(oldContentCache));

	if (isPrimary()) {
		if (const auto body = _widget.bodyWidget()) {
			const auto session = &_sessionController->session();
			const auto bubbleHolder = _sessionController->lifetime().make_state<
				base::unique_qptr<MiniAppFloatingBubble>
			>(base::make_unique_q<MiniAppFloatingBubble>(body, this, session));
			const auto bubble = bubbleHolder->get();
			const auto refreshZOrder = [=] {
				if (!bubble) {
					return;
				}
				if (locked() || Core::App().passcodeLocked() || isLayerShown()) {
					bubble->hide();
					return;
				}
				if (!bubble->isHidden()) {
					bubble->raise();
				}
			};
			body->sizeValue(
			) | rpl::on_next([=] {
				if (bubble) {
					bubble->clampToParent();
					refreshZOrder();
				}
			}, bubble->lifetime());
			Core::App().passcodeLockValue(
			) | rpl::on_next([=](bool isLocked) {
				if (!bubble) {
					return;
				}
				if (isLocked) {
					bubble->hide();
					crl::on_main(session, [=] {
						if (Core::App().passcodeLocked()) {
							session->attachWebView().closeAll();
						}
					});
				} else {
					bubble->syncFromSession();
					refreshZOrder();
				}
			}, bubble->lifetime());
			rpl::single(
				rpl::empty
			) | rpl::then(
				session->attachWebView().minimizedInstancesChanges()
			) | rpl::on_next([=] {
				if (bubble) {
					bubble->syncFromSession();
					refreshZOrder();
				}
			}, bubble->lifetime());
			_sessionController->activeChatChanges(
			) | rpl::on_next([=] {
				refreshZOrder();
			}, bubble->lifetime());
			layerShownValue(
			) | rpl::on_next([=](bool shown) {
				if (!bubble) {
					return;
				}
				if (shown) {
					bubble->hide();
				} else {
					bubble->syncFromSession();
					refreshZOrder();
				}
			}, bubble->lifetime());
			session->downloaderTaskFinished(
			) | rpl::on_next([=] {
				if (bubble && !bubble->isHidden()) {
					bubble->update();
				}
			}, bubble->lifetime());
		}
	}

	if (const auto id = Ui::Emoji::NeedToSwitchBackToId()) {
		Ui::Emoji::LoadAndSwitchTo(&_sessionController->session(), id);
	}
}

void Controller::showSettings() {
	_widget.showSettings();
}

int Controller::verticalShadowTop() const {
	return (Platform::NativeTitleRequiresShadow()
		&& Ui::Platform::NativeWindowFrameSupported()
		&& Core::App().settings().nativeWindowFrame())
		? st::lineWidth
		: 0;
}

void Controller::showToast(Ui::Toast::Config &&config) {
	if (config.text.entities.empty() && !config.text.text.isEmpty()) {
		config.text.text = MTP::LocalizeToastIfRpcError(config.text.text);
	}
	Show(this).showToast(std::move(config));
}

void Controller::showToast(TextWithEntities &&text, crl::time duration) {
	if (text.entities.empty() && !text.text.isEmpty()) {
		text.text = MTP::LocalizeToastIfRpcError(text.text);
	}
	Show(this).showToast(std::move(text), duration);
}

void Controller::showToast(const QString &text, crl::time duration) {
	Show(this).showToast(MTP::LocalizeToastIfRpcError(text), duration);
}

void Controller::showLayer(
		std::unique_ptr<Ui::LayerWidget> &&layer,
		Ui::LayerOptions options,
		anim::type animated) {
	_widget.showOrHideBoxOrLayer(std::move(layer), options, animated);
}

void Controller::showBox(
		object_ptr<Ui::BoxContent> content,
		Ui::LayerOptions options,
		anim::type animated) {
	_widget.showOrHideBoxOrLayer(std::move(content), options, animated);
}

void Controller::showRightColumn(object_ptr<Ui::RpWidget> widget) {
	_widget.showRightColumn(std::move(widget));
}

void Controller::hideLayer(anim::type animated) {
	_widget.showOrHideBoxOrLayer(v::null, Ui::LayerOption::CloseOther, animated);
}

void Controller::hideSettingsAndLayer(anim::type animated) {
	_widget.ui_hideSettingsAndLayer(animated);
}

bool Controller::closeLayerByBackButton() {
	return _widget.closeLayerByBackButton();
}

bool Controller::isLayerShown() const {
	return _widget.ui_isLayerShown();
}

rpl::producer<bool> Controller::layerShownValue() const {
	return _widget.ui_layerShownValue();
}

rpl::producer<bool> Controller::boxShownValue() const {
	return _widget.ui_boxShownValue();
}

void Controller::sideBarChanged() {
	_widget.recountGeometryConstraints();
}

void Controller::activate() {
	_widget.activate();
	Core::App().registerWindowActivation(&_widget);
}

void Controller::updateIsActiveFocus() {
	_isActiveTimer.callOnce(sessionController()
		? sessionController()->session().serverConfig().onlineFocusTimeout
		: crl::time(1000));
}

void Controller::updateIsActiveBlur() {
	_isActiveTimer.callOnce(sessionController()
		? sessionController()->session().serverConfig().offlineBlurTimeout
		: crl::time(1000));
}

void Controller::updateIsActive() {
	_widget.updateIsActive();
}

void Controller::minimize() {
	if (Core::App().settings().workMode()
			== Core::Settings::WorkMode::TrayOnly) {
		_widget.minimizeToTray();
	} else {
		_widget.setWindowState(_widget.windowState() | Qt::WindowMinimized);
	}
}

void Controller::close() {
	_widget.close();
}

void Controller::preventOrInvoke(Fn<void()> &&callback) {
	_widget.preventOrInvoke(std::move(callback));
}

void Controller::invokeForSessionController(
		not_null<Main::Account*> account,
		PeerData *singlePeer,
		Fn<void(not_null<SessionController*>)> &&callback) {
	const auto separateWindow = singlePeer
		? Core::App().separateWindowFor(not_null(singlePeer))
		: nullptr;
	const auto separateSession = separateWindow
		? separateWindow->sessionController()
		: nullptr;
	if (separateSession) {
		return callback(separateSession);
	}
	const auto accountWindow = account
		? Core::App().separateWindowFor(not_null(account))
		: nullptr;
	const auto accountSession = accountWindow
		? accountWindow->sessionController()
		: nullptr;
	if (accountSession) {
		return callback(accountSession);
	}
	_id.account->domain().activate(std::move(account));
	if (_sessionController) {
		callback(_sessionController.get());
	}
}

QPoint Controller::getPointForCallPanelCenter() const {
	if (_widget.isActive()) {
		return _widget.geometry().center();
	}
	// When the last monitor is removed QGuiApplication has no screens at
	// all, so screen() is nullptr.
	const auto screen = _widget.screen();
	return screen
		? screen->geometry().center()
		: _widget.geometry().center();
}

QString LogoutConfirmationText(Main::Account *account) {
	auto result = tr::lng_sure_logout(tr::now);
	const auto append = [&](const QString &line) {
		if (!line.isEmpty()) {
			result += u"\n\n"_q + line;
		}
	};
	const auto &domain = Core::App().domain();
	if (account) {
		append(Wallet::WalletLossWarning(
			Wallet::WalletLossOnLogout(account)));
	} else if (!domain.started()) {
		append(tr::lng_sure_logout_wallet_unknown(tr::now));
	} else {
		auto loss = Wallet::WalletLoss();
		for (const auto &[index, one] : domain.accounts()) {
			loss.add(Wallet::WalletLossOnLogout(one.get()));
		}
		append(Wallet::WalletLossWarning(loss));
	}
	return result;
}

void Controller::showLogoutOptions() {
	if (const auto controller = sessionController();
		controller && !Core::App().passcodeLocked()) {
		ShowLogoutOptions(this, &controller->session());
	} else {
		showLogoutConfirmation();
	}
}

void Controller::showLogoutConfirmation() {
	const auto account = Core::App().passcodeLocked()
		? nullptr
		: sessionController()
		? &sessionController()->session().account()
		: nullptr;
	ShowLogoutConfirmation(this, account);
}

void Controller::showPasscodeClearFailed(Fn<bool()> retry) {
	if (_passcodeClearFailedBox) {
		return;
	}
	_passcodeClearFailedBox = show(Ui::MakeConfirmBox({
		.text = Lang::Hard::SecureSaveError(),
		.confirmed = [=](Fn<void()> close) {
			if (retry && retry()) {
				close();
			}
		},
		.confirmText = tr::lng_bot_download_retry(),
		.cancelText = tr::lng_close(),
		.title = tr::lng_passcode_remove(),
	}));
}

Window::Adaptive &Controller::adaptive() const {
	return *_adaptive;
}

Window::Columns &Controller::columns() const {
	return *_columns;
}

void Controller::openInMediaView(Media::View::OpenRequest &&request) {
	_openInMediaViewRequests.fire(std::move(request));
}

auto Controller::openInMediaViewRequests() const
-> rpl::producer<Media::View::OpenRequest> {
	return _openInMediaViewRequests.events();
}

void Controller::setDefaultFloatPlayerDelegate(
		not_null<Media::Player::FloatDelegate*> delegate) {
	_defaultFloatPlayerDelegate = delegate;
	_replacementFloatPlayerDelegate = nullptr;
	_floatPlayerDelegate = delegate;
}

void Controller::replaceFloatPlayerDelegate(
		not_null<Media::Player::FloatDelegate*> replacement) {
	Expects(_defaultFloatPlayerDelegate != nullptr);

	_replacementFloatPlayerDelegate = replacement;
	_floatPlayerDelegate = replacement;
}

void Controller::restoreFloatPlayerDelegate(
		not_null<Media::Player::FloatDelegate*> replacement) {
	Expects(_defaultFloatPlayerDelegate != nullptr);

	if (_replacementFloatPlayerDelegate == replacement) {
		_replacementFloatPlayerDelegate = nullptr;
		_floatPlayerDelegate = _defaultFloatPlayerDelegate;
	}
}

auto Controller::floatPlayerDelegate() const -> FloatDelegate* {
	return _floatPlayerDelegate.current();
}

auto Controller::floatPlayerDelegateValue() const
-> rpl::producer<FloatDelegate*> {
	return _floatPlayerDelegate.value();
}

std::shared_ptr<Ui::Show> Controller::uiShow() {
	return std::make_shared<Show>(this);
}

void Controller::setHighlightControlId(const QString &id) {
	_highlightControlId = id;
}

QString Controller::highlightControlId() const {
	return _highlightControlId;
}

bool Controller::takeHighlightControlId(const QString &id) {
	if (_highlightControlId == id) {
		_highlightControlId = QString();
		return true;
	}
	return false;
}

void Controller::checkHighlightControl(
		const QString &id,
		QWidget *widget,
		Settings::HighlightArgs &&args) {
	if (widget && takeHighlightControlId(id)) {
		Settings::HighlightWidget(widget, std::move(args));
	}
}

void Controller::checkHighlightControl(const QString &id, QWidget *widget) {
	checkHighlightControl(id, widget, {});
}

rpl::lifetime &Controller::lifetime() {
	return _lifetime;
}

} // namespace Window
