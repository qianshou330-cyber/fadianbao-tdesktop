/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "intro/intro_step.h"

#include "api/api_peer_photo.h"
#include "apiwrap.h"
#include "boxes/abstract_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_auto_download.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "intro/intro_signup.h"
#include "intro/intro_widget.h"
#include "lang/lang_cloud_manager.h"
#include "lang/lang_instance.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_animation.h"
#include "lottie/lottie_single_player.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwindow.h"
#include "settings.h"
#include "storage/localstorage.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/effects/slide_animation.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "window/window_controller.h"

#include "styles/style_intro.h"
#include "styles/style_window.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtCore/QUrl>
#include <QtGui/QLinearGradient>
#include <QtGui/QPainterPath>
#include <QtGui/QRadialGradient>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Intro {
namespace details {
namespace {

constexpr auto kMinLoginLogoTgsBytes = qint64(32);
constexpr auto kMaxLoginLogoTgsBytes = qint64(512 * 1024);

[[nodiscard]] QString LoginLogoCacheDir() {
	const auto working = cWorkingDir();
	if (!working.isEmpty()) {
		return working + u"tdata"_q;
	}
	return QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
}

[[nodiscard]] QString CachedLoginLogoPath() {
	return LoginLogoCacheDir() + u"/fdb_login_logo.tgs"_q;
}

[[nodiscard]] QString CachedLoginLogoUrlPath() {
	return LoginLogoCacheDir() + u"/fdb_login_logo.url"_q;
}

[[nodiscard]] QByteArray ReadLoginLogoTgsContent() {
	const auto cachedPath = CachedLoginLogoPath();
	const auto cachedInfo = QFileInfo(cachedPath);
	if (cachedInfo.exists()
		&& cachedInfo.size() >= kMinLoginLogoTgsBytes
		&& cachedInfo.size() <= kMaxLoginLogoTgsBytes) {
		const auto candidate = Lottie::ReadContent(QByteArray(), cachedPath);
		if (!candidate.isEmpty() && !Lottie::ReadThumbnail(candidate).isNull()) {
			return candidate;
		}
		QFile::remove(cachedPath);
		QFile::remove(CachedLoginLogoUrlPath());
	}
	return Lottie::ReadContent(QByteArray(), u":/gui/art/fdb_logo.tgs"_q);
}

[[nodiscard]] QPixmap LoadFallbackLogoPixmap(int size) {
	const auto ratio = style::DevicePixelRatio();
	auto img = QImage(u":/gui/art/logo_256.png"_q);
	if (img.isNull()) {
		return QPixmap();
	}
	const auto scaledPx = size * ratio;
	img = img.scaled(
		scaledPx,
		scaledPx,
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);
	auto pixmap = Ui::PixmapFromImage(std::move(img));
	pixmap.setDevicePixelRatio(ratio);
	return pixmap;
}

void PrepareSupportMode(not_null<Main::Session*> session) {
	using ::Data::AutoDownload::Full;

	anim::SetDisabled(true);
	Core::App().settings().setDesktopNotify(false);
	Core::App().settings().setSoundNotify(false);
	Core::App().settings().setFlashBounceNotify(false);
	Core::App().saveSettings();

	session->settings().autoDownload() = Full::FullDisabled();
	session->saveSettings();
}

} // namespace

Step::CoverAnimation::~CoverAnimation() = default;

Step::Step(
	QWidget *parent,
	not_null<Main::Account*> account,
	not_null<Data*> data,
	bool hasCover)
: RpWidget(parent)
, _account(account)
, _data(data)
, _hasCover(hasCover)
, _title(this, _hasCover ? st::introCoverTitle : st::introTitle)
, _description(
	this,
	object_ptr<Ui::FlatLabel>(
		this,
		_hasCover
			? st::introCoverDescription
			: st::introDescription)) {
	hide();
	style::PaletteChanged(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	_errorText.value(
	) | rpl::on_next([=](const QString &text) {
		refreshError(text);
	}, lifetime());

	_titleText.value(
	) | rpl::on_next([=](const QString &text) {
		_title->setText(text);
		accessibilityNameChanged();
		updateLabelsPosition();
	}, lifetime());

	_descriptionText.value(
	) | rpl::on_next([=](const TextWithEntities &text) {
		const auto label = _description->entity();
		const auto hasSpoiler = ranges::contains(
			text.entities,
			EntityType::Spoiler,
			&EntityInText::type);
		label->setMarkedText(text);
		label->setAttribute(Qt::WA_TransparentForMouseEvents, hasSpoiler);
		accessibilityDescriptionChanged();
		updateLabelsPosition();
	}, lifetime());
}

Step::~Step() = default;

MTP::Sender &Step::api() const {
	if (!_api) {
		_api.emplace(&_account->mtp());
	}
	return *_api;
}

void Step::apiClear() {
	_api.reset();
}

rpl::producer<QString> Step::nextButtonText() const {
	return tr::lng_intro_next();
}

rpl::producer<const style::RoundButton*> Step::nextButtonStyle() const {
	return rpl::single((const style::RoundButton*)(nullptr));
}

rpl::producer<> Step::nextButtonFocusRequests() const {
	return rpl::never();
}

void Step::goBack() {
	if (_goCallback) {
		_goCallback(nullptr, StackAction::Back, Animate::Back);
	}
}

void Step::goNext(Step *step) {
	if (_goCallback) {
		_goCallback(step, StackAction::Forward, Animate::Forward);
	}
}

void Step::goReplace(Step *step, Animate animate) {
	if (_goCallback) {
		_goCallback(step, StackAction::Replace, animate);
	}
}

Step *Step::stepBelow() const {
	return _stepBelowCallback ? _stepBelowCallback() : nullptr;
}

void Step::finish(const MTPauth_Authorization &auth, QImage &&photo) {
	auth.match([&](const MTPDauth_authorization &data) {
		if (data.vuser().type() != mtpc_user
			|| !data.vuser().c_user().is_self()) {
			showError(rpl::single(Lang::Hard::ServerError())); // wtf?
			return;
		}
		finish(data.vuser(), std::move(photo));
	}, [&](const MTPDauth_authorizationSignUpRequired &data) {
		if (const auto terms = data.vterms_of_service()) {
			terms->match([&](const MTPDhelp_termsOfService &data) {
				getData()->termsLock = Window::TermsLock::FromMTP(
					nullptr,
					data);
			});
		} else {
			getData()->termsLock = Window::TermsLock();
		}
		goReplace<SignupWidget>(Animate::Forward);
	});
}

void Step::finish(const MTPUser &user, QImage &&photo) {
	if (user.type() != mtpc_user
		|| !user.c_user().is_self()
		|| !user.c_user().vid().v) {
		// No idea what to do here.
		// We could've reset intro and MTP, but this really should not happen.
		Ui::show(Ui::MakeInformBox(
			"Internal error: bad user.is_self() after sign in."));
		return;
	}

	// Check if such account is authorized already.
	for (const auto &[index, existing] : Core::App().domain().accounts()) {
		const auto raw = existing.get();
		if (const auto session = raw->maybeSession()) {
			if (raw->mtp().environment() == _account->mtp().environment()
				&& UserId(user.c_user().vid()) == session->userId()) {
				_account->logOut();
				crl::on_main(raw, [=] {
					Core::App().domain().activate(raw);
					Local::sync();
				});
				return;
			}
		}
	}

	api().request(MTPmessages_GetDialogFilters(
	)).done([=](const MTPmessages_DialogFilters &result) {
		const auto &d = result.data();
		createSession(user, photo, d.vfilters().v, d.is_tags_enabled());
	}).fail([=] {
		createSession(user, photo, QVector<MTPDialogFilter>(), false);
	}).send();
}

void Step::createSession(
		const MTPUser &user,
		QImage photo,
		const QVector<MTPDialogFilter> &filters,
		bool tagsEnabled) {
	// FaDianBao (C-P0-5): do not overwrite language to default English when a
	// suggested language pack (e.g. zh-hans) is pending or auto-applying during
	// fast first-launch login.
	const auto currentId = Lang::Id();
	const auto defaultId = Lang::DefaultLanguageId();
	auto &cloudLang = Lang::CurrentCloudManager();
	const auto suggested = cloudLang.suggestedLanguage();
	if (currentId.isEmpty()
		&& !suggested.isEmpty()
		&& suggested != defaultId
		&& !cloudLang.hasPendingSuggestedLanguage()
		&& !suggested.startsWith(u"zh"_q, Qt::CaseInsensitive)) {
		Lang::GetInstance().switchToId(Lang::DefaultLanguage());
		Local::writeLangPack();
	}

	auto settings = std::make_unique<Main::SessionSettings>();
	const auto hasFilters = ranges::contains(
		filters,
		mtpc_dialogFilter,
		&MTPDialogFilter::type);
	settings->setDialogsFiltersEnabled(hasFilters);

	const auto account = _account;
	account->createSession(user, std::move(settings));

	// "this" is already deleted here by creating the main widget.
	account->local().enforceModernStorageIdBots();
	account->local().writeMtpData();
	auto &session = account->session();
	session.data().chatsFilters().setPreloaded(filters, tagsEnabled);
	if (hasFilters) {
		session.saveSettingsDelayed();
	}
	if (!photo.isNull()) {
		session.api().peerPhoto().upload(
			session.user(),
			{ std::move(photo) });
	}
	account->appConfig().refresh();
	if (session.supportMode()) {
		PrepareSupportMode(&session);
	}
	Local::sync();
}

void Step::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	paintAnimated(p, e->rect());
}

void Step::resizeEvent(QResizeEvent *e) {
	updateLabelsPosition();
}

void Step::updateLabelsPosition() {
	Ui::SendPendingMoveResizeEvents(_description->entity());
	if (hasCover()) {
		_title->moveToLeft((width() - _title->width()) / 2, contentTop() + st::introCoverTitleTop);
		_description->moveToLeft((width() - _description->width()) / 2, contentTop() + st::introCoverDescriptionTop);
	} else {
		_title->moveToLeft(contentLeft() + st::buttonRadius, contentTop() + st::introTitleTop);
		_description->resizeToWidth(st::introDescription.minWidth);
		_description->moveToLeft(contentLeft() + st::buttonRadius, contentTop() + st::introDescriptionTop);
	}
	if (_error) {
		if (_errorCentered) {
			_error->entity()->resizeToWidth(width());
		}
		Ui::SendPendingMoveResizeEvents(_error->entity());
		auto errorLeft = _errorCentered ? 0 : (contentLeft() + st::buttonRadius);
		_error->moveToLeft(errorLeft, errorTop());
	}
}

int Step::descriptionBottom() const {
	if (!_description) {
		return contentTop() + st::introDescriptionTop;
	}
	Ui::SendPendingMoveResizeEvents(_description->entity());
	Ui::SendPendingMoveResizeEvents(_description.data());
	return _description->y()
		+ std::max(_description->height(), _description->entity()->height());
}

int Step::errorTop() const {
	return contentTop() + st::introErrorTop;
}

void Step::setTitleText(rpl::producer<QString> titleText) {
	_titleText = std::move(titleText);
}

void Step::setDescriptionText(v::text::data &&descriptionText) {
	_descriptionText = v::text::take_marked(std::move(descriptionText));
}

void Step::showFinished() {
	_a_show.stop();
	_coverAnimation = CoverAnimation();
	_slideAnimation.reset();
	prepareCoverLogo();
	activate();
}

bool Step::paintAnimated(QPainter &p, QRect clip) {
	if (_slideAnimation) {
		_slideAnimation->paintFrame(p, (width() - st::introStepWidth) / 2, contentTop(), width());
		if (!_slideAnimation->animating()) {
			showFinished();
			return false;
		}
		return true;
	}

	auto dt = _a_show.value(1.);
	if (!_a_show.animating()) {
		if (hasCover()) {
			paintCover(p, 0);
		}
		if (_coverAnimation.title) {
			showFinished();
		}
		if (!QRect(0, contentTop(), width(), st::introStepHeight).intersects(clip)) {
			return true;
		}
		return false;
	}
	if (!_coverAnimation.clipping.isEmpty()) {
		p.setClipRect(_coverAnimation.clipping);
	}

	auto progress = (hasCover() ? anim::easeOutCirc(1., dt) : anim::linear(1., dt));
	auto arrivingAlpha = progress;
	auto departingAlpha = 1. - progress;
	auto showCoverMethod = progress;
	auto hideCoverMethod = progress;
	auto coverTop = (hasCover() ? anim::interpolate(-st::introCoverHeight, 0, showCoverMethod) : anim::interpolate(0, -st::introCoverHeight, hideCoverMethod));

	paintCover(p, coverTop);

	auto positionReady = hasCover() ? showCoverMethod : hideCoverMethod;
	_coverAnimation.title->paintFrame(p, positionReady, departingAlpha, arrivingAlpha);
	_coverAnimation.description->paintFrame(p, positionReady, departingAlpha, arrivingAlpha);

	paintContentSnapshot(p, _coverAnimation.contentSnapshotWas, departingAlpha, showCoverMethod);
	paintContentSnapshot(p, _coverAnimation.contentSnapshotNow, arrivingAlpha, 1. - hideCoverMethod);

	return true;
}

void Step::fillSentCodeData(const MTPDauth_sentCode &data) {
	const auto bad = [](const char *type) {
		LOG(("API Error: Should not be '%1'.").arg(type));
	};
	getData()->codeByTelegram = false;
	getData()->codeByFragmentUrl = QString();
	data.vtype().match([&](const MTPDauth_sentCodeTypeApp &data) {
		getData()->codeByTelegram = true;
		getData()->codeLength = data.vlength().v;
	}, [&](const MTPDauth_sentCodeTypeSms &data) {
		getData()->codeLength = data.vlength().v;
	}, [&](const MTPDauth_sentCodeTypeFragmentSms &data) {
		getData()->codeByFragmentUrl = qs(data.vurl());
		getData()->codeLength = data.vlength().v;
	}, [&](const MTPDauth_sentCodeTypeCall &data) {
		getData()->codeLength = data.vlength().v;
	}, [&](const MTPDauth_sentCodeTypeFlashCall &) {
		bad("FlashCall");
	}, [&](const MTPDauth_sentCodeTypeMissedCall &) {
		bad("MissedCall");
	}, [&](const MTPDauth_sentCodeTypeFirebaseSms &) {
		bad("FirebaseSms");
	}, [&](const MTPDauth_sentCodeTypeEmailCode &data) {
		getData()->emailPatternLogin = qs(data.vemail_pattern());
		getData()->codeLength = data.vlength().v;
	}, [&](const MTPDauth_sentCodeTypeSmsWord &) {
		bad("SmsWord");
	}, [&](const MTPDauth_sentCodeTypeSmsPhrase &) {
		bad("SmsPhrase");
	}, [&](const MTPDauth_sentCodeTypeSetUpEmailRequired &) {
		getData()->emailStatus = EmailStatus::SetupRequired;
	});
}

void Step::paintContentSnapshot(QPainter &p, const QPixmap &snapshot, float64 alpha, float64 howMuchHidden) {
	if (!snapshot.isNull()) {
		const auto contentTop = anim::interpolate(
			height() - (snapshot.height() / style::DevicePixelRatio()),
			height(),
			howMuchHidden);
		if (contentTop < height()) {
			p.setOpacity(alpha);
			p.drawPixmap(
				QPoint(contentLeft(), contentTop),
				snapshot,
				QRect(
					0,
					0,
					snapshot.width(),
					(height() - contentTop) * style::DevicePixelRatio()));
		}
	}
}

void Step::prepareCoverLogo() {
	if (!_coverLogo.isNull()) {
		return;
	}
	const auto ratio = style::DevicePixelRatio();
	auto img = QImage();
	const auto tgsContent = ReadLoginLogoTgsContent();
	if (!tgsContent.isEmpty()) {
		img = Lottie::ReadThumbnail(tgsContent);
	}
	if (img.isNull()) {
		img = QImage(u":/gui/art/logo_256.png"_q);
	}
	if (!img.isNull()) {
		const auto scaledPx = IntroCoverLogoSize() * ratio;
		img = img.scaled(
			scaledPx,
			scaledPx,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
		_coverLogo = Ui::PixmapFromImage(std::move(img));
		_coverLogo.setDevicePixelRatio(ratio);
	}
}

void Step::paintCover(QPainter &p, int top) {
	const auto coverBottom = top + st::introCoverHeight;
	if (coverBottom <= 0) {
		return;
	}

	const auto isDark = (st::windowBg->c.lightness() < 128);
	const auto w = float64(width());
	const auto yTop = float64(top);
	const auto yBottom = float64(coverBottom);
	const auto yEdge = yBottom - style::ConvertScale(26.);
	const auto yCtrl = yBottom + style::ConvertScale(24.);
	const auto yStart = std::min(0., yTop);

	auto coverPath = QPainterPath();
	coverPath.moveTo(0., yStart);
	coverPath.lineTo(w, yStart);
	coverPath.lineTo(w, yEdge);
	coverPath.quadTo(w * 0.5, yCtrl, 0., yEdge);
	coverPath.closeSubpath();

	auto arcPath = QPainterPath();
	arcPath.moveTo(0., yEdge);
	arcPath.quadTo(w * 0.5, yCtrl, w, yEdge);

	p.save();
	auto hq = PainterHighQualityEnabler(p);

	p.save();
	p.setClipPath(coverPath, Qt::IntersectClip);

	const auto topColor = st::titleBgActive->c;
	auto bgGrad = QLinearGradient(0., yStart, 0., yBottom);
	if (isDark) {
		bgGrad.setColorAt(0., topColor);
		bgGrad.setColorAt(0.28, QColor(0x1E, 0x29, 0x37));
		bgGrad.setColorAt(0.68, QColor(0x1A, 0x25, 0x32));
		bgGrad.setColorAt(1., QColor(0x17, 0x21, 0x2D));
	} else {
		bgGrad.setColorAt(0., topColor);
		bgGrad.setColorAt(0.26, QColor(0xEE, 0xF3, 0xFA));
		bgGrad.setColorAt(0.68, QColor(0xF3, 0xF7, 0xFC));
		bgGrad.setColorAt(1., QColor(0xF7, 0xFA, 0xFE));
	}
	p.setPen(Qt::NoPen);
	p.setBrush(bgGrad);
	p.drawRect(QRectF(0., yStart, w, yBottom - yStart));

	const auto logoSize = IntroCoverLogoSize();
	const auto logoLeft = (width() - logoSize) / 2;
	const auto logoTop = top + IntroCoverLogoTop();
	const auto logoCenter = QPointF(
		logoLeft + logoSize * 0.5,
		logoTop + logoSize * 0.5);

	if (isDark) {
		const auto outerR = style::ConvertScale(152.);
		auto outerGlow = QRadialGradient(logoCenter, outerR);
		outerGlow.setColorAt(0., QColor(100, 155, 235, 36));
		outerGlow.setColorAt(0.5, QColor(100, 155, 235, 14));
		outerGlow.setColorAt(1., QColor(100, 155, 235, 0));
		p.setBrush(outerGlow);
		p.drawEllipse(logoCenter, outerR, outerR);

		const auto innerR = style::ConvertScale(78.);
		auto innerGlow = QRadialGradient(logoCenter, innerR);
		innerGlow.setColorAt(0., QColor(165, 200, 255, 20));
		innerGlow.setColorAt(1., QColor(165, 200, 255, 0));
		p.setBrush(innerGlow);
		p.drawEllipse(logoCenter, innerR, innerR);
	} else {
		const auto outerR = style::ConvertScale(156.);
		auto outerGlow = QRadialGradient(logoCenter, outerR);
		outerGlow.setColorAt(0., QColor(148, 178, 224, 38));
		outerGlow.setColorAt(0.5, QColor(148, 178, 224, 15));
		outerGlow.setColorAt(1., QColor(148, 178, 224, 0));
		p.setBrush(outerGlow);
		p.drawEllipse(logoCenter, outerR, outerR);

		const auto innerR = style::ConvertScale(84.);
		auto innerSheen = QRadialGradient(logoCenter, innerR);
		innerSheen.setColorAt(0., QColor(255, 255, 255, 190));
		innerSheen.setColorAt(0.55, QColor(255, 255, 255, 72));
		innerSheen.setColorAt(1., QColor(255, 255, 255, 0));
		p.setBrush(innerSheen);
		p.drawEllipse(logoCenter, innerR, innerR);
	}

	// Soft multi-layer rounded drop shadow hugging the scaled obsidian card
	// silhouette inside the animated brand logo widget.
	const auto inset = style::ConvertScale(4.);
	const auto cardRect = QRectF(
		logoLeft + inset,
		logoTop + inset,
		logoSize - inset * 2.,
		logoSize - inset * 2.);
	struct ShadowLayer {
		float64 dy;
		float64 spread;
		float64 radius;
		int alphaDay;
		int alphaNight;
	};
	constexpr ShadowLayer kShadowLayers[] = {
		{ 13.,  6.0, 26.0, 10, 18 },
		{  9.,  3.5, 24.0, 16, 26 },
		{  6.,  1.5, 22.0, 22, 36 },
		{  3.5, 0.0, 20.5, 26, 44 },
		{  1.5,-1.0, 19.5, 22, 34 },
	};
	for (const auto &layer : kShadowLayers) {
		p.setBrush(isDark
			? QColor(0, 0, 0, layer.alphaNight)
			: QColor(18, 28, 48, layer.alphaDay));
		const auto spread = style::ConvertScale(layer.spread);
		const auto dy = style::ConvertScale(layer.dy);
		const auto radius = style::ConvertScale(layer.radius);
		const auto r = cardRect.adjusted(
			-spread,
			-spread + dy,
			spread,
			spread + dy);
		p.drawRoundedRect(r, radius, radius);
	}

	// During the cover slide transition child widgets are hidden; paint the
	// cached badge snapshot so the logo glides smoothly with the cover.
	if (_a_show.animating()) {
		if (_coverLogo.isNull()
			|| _coverLogo.width() != logoSize * style::DevicePixelRatio()) {
			prepareCoverLogo();
		}
		if (!_coverLogo.isNull()) {
			p.drawPixmap(
				QRect(logoLeft, logoTop, logoSize, logoSize),
				_coverLogo);
		}
	}
	p.restore();

	// Crisp hairline stroke along the curved seam.
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(
		isDark
			? QColor(255, 255, 255, 18)
			: QColor(210, 220, 235, 160),
		style::ConvertScale(1.)));
	p.drawPath(arcPath);
	p.restore();
}

int Step::contentLeft() const {
	return (width() - st::introNextButton.width) / 2;
}

int Step::contentTop() const {
	auto result = (height() - st::introHeight) / 2;
	accumulate_max(result, st::introStepTopMin);
	if (_hasCover) {
		const auto currentHeightFull = result + st::introNextTop + st::introContentTopAdd;
		auto added = 1. - std::clamp(
			float64(currentHeightFull - st::windowMinHeight)
				/ (st::introStepHeightFull - st::windowMinHeight),
			0.,
			1.);
		result += int(base::SafeRound(added * st::introContentTopAdd));
	}
	return result;
}

void Step::setErrorCentered(bool centered) {
	_errorCentered = centered;
	_error.destroy();
}

void Step::showError(rpl::producer<QString> text) {
	_errorText = std::move(text);
}

void Step::refreshError(const QString &text) {
	if (text.isEmpty()) {
		if (_error) _error->hide(anim::type::normal);
	} else {
		if (!_error) {
			_error.create(
				this,
				object_ptr<Ui::FlatLabel>(
					this,
					_errorCentered
						? st::introErrorCentered
						: st::introError));
			_error->hide(anim::type::instant);
		}
		_error->entity()->setText(text);
		updateLabelsPosition();
		_error->show(anim::type::normal);
	}
}

void Step::prepareShowAnimated(Step *after) {
	setInnerFocus();
	if (hasCover() || after->hasCover()) {
		_coverAnimation = prepareCoverAnimation(after);
		prepareCoverLogo();
	} else {
		auto leftSnapshot = after->prepareSlideAnimation();
		auto rightSnapshot = prepareSlideAnimation();
		_slideAnimation = std::make_unique<Ui::SlideAnimation>();
		_slideAnimation->setSnapshots(std::move(leftSnapshot), std::move(rightSnapshot));
		_slideAnimation->setOverflowHidden(false);
	}
}

Step::CoverAnimation Step::prepareCoverAnimation(Step *after) {
	Ui::SendPendingMoveResizeEvents(this);

	auto result = CoverAnimation();
	result.title = Ui::FlatLabel::CrossFade(
		after->_title,
		_title,
		st::introBg);
	result.description = Ui::FlatLabel::CrossFade(
		after->_description->entity(),
		_description->entity(),
		st::introBg,
		after->_description->pos(),
		_description->pos());
	result.contentSnapshotWas = after->prepareContentSnapshot();
	result.contentSnapshotNow = prepareContentSnapshot();
	return result;
}

QPixmap Step::prepareContentSnapshot() {
	auto otherTop = _description->y() + _description->height();
	auto otherRect = myrtlrect(contentLeft(), otherTop, st::introStepWidth, height() - otherTop);
	return Ui::GrabWidget(this, otherRect);
}

QPixmap Step::prepareSlideAnimation() {
	auto grabLeft = (width() - st::introStepWidth) / 2;
	auto grabTop = contentTop();
	return Ui::GrabWidget(
		this,
		QRect(grabLeft, grabTop, st::introStepWidth, st::introStepHeight));
}

void Step::showAnimated(Animate animate) {
	setFocus();
	show();
	hideChildren();
	if (_slideAnimation) {
		auto slideLeft = (animate == Animate::Back);
		_slideAnimation->start(
			slideLeft,
			[=] { update(0, contentTop(), width(), st::introStepHeight); },
			st::introSlideDuration);
	} else {
		_a_show.start([this] { update(); }, 0., 1., st::introCoverDuration);
	}
}

void Step::setShowAnimationClipping(QRect clipping) {
	_coverAnimation.clipping = clipping;
}

void Step::setGoCallback(
		Fn<void(Step *step, StackAction action, Animate animate)> callback) {
	_goCallback = std::move(callback);
}

void Step::setStepBelowCallback(Fn<Step*()> callback) {
	_stepBelowCallback = std::move(callback);
}

void Step::setShowResetCallback(Fn<void()> callback) {
	_showResetCallback = std::move(callback);
}

void Step::setShowTermsCallback(Fn<void()> callback) {
	_showTermsCallback = std::move(callback);
}

void Step::setCancelNearestDcCallback(Fn<void()> callback) {
	_cancelNearestDcCallback = std::move(callback);
}

void Step::setAcceptTermsCallback(
		Fn<void(Fn<void()> callback)> callback) {
	_acceptTermsCallback = std::move(callback);
}

void Step::showFast() {
	show();
	showFinished();
}

bool Step::animating() const {
	return (_slideAnimation && _slideAnimation->animating())
		|| _a_show.animating();
}

bool Step::hasCover() const {
	return _hasCover;
}

bool Step::hasBack() const {
	return false;
}

void Step::activate() {
	_title->show();
	_description->show(anim::type::instant);
	if (!_errorText.current().isEmpty()) {
		_error->show(anim::type::instant);
	}
}

void Step::cancelled() {
}

void Step::finished() {
	hide();
}

int IntroCoverLogoSize() {
	return style::ConvertScale(92);
}

int IntroCoverLogoTop() {
	return style::ConvertScale(66);
}

void SetupAuthBrandLogo(not_null<Ui::RpWidget*> widget, int size) {
	widget->resize(size, size);
	widget->setAttribute(Qt::WA_TransparentForMouseEvents);
	widget->setAccessibleName(u"发电报品牌徽标"_q);

	struct BrandLogoState {
		QPixmap fallback;
		std::unique_ptr<Lottie::SinglePlayer> player;
	};
	const auto state = widget->lifetime().make_state<BrandLogoState>();
	state->fallback = LoadFallbackLogoPixmap(size);

	auto lottieContent = ReadLoginLogoTgsContent();
	if (!lottieContent.isEmpty()) {
		const auto ratio = style::DevicePixelRatio();
		state->player = std::make_unique<Lottie::SinglePlayer>(
			std::move(lottieContent),
			Lottie::FrameRequest{ QSize(size, size) * ratio },
			Lottie::Quality::High);
		state->player->updates(
		) | rpl::on_next([=] {
			widget->update();
		}, widget->lifetime());
	}

	widget->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(widget.get());
		auto hq = PainterHighQualityEnabler(p);
		if (state->player && state->player->ready()) {
			const auto image = state->player->frame();
			if (!image.isNull()) {
				p.drawImage(QRect(0, 0, size, size), image);
				state->player->markFrameShown();
				return;
			}
		}
		if (!state->fallback.isNull()) {
			p.drawPixmap(QRect(0, 0, size, size), state->fallback);
		}
	}, widget->lifetime());
}

void SyncCloudLoginLogoTgs(const QString &rawUrl) {
	const auto isTrustedLogoUrl = [](const QUrl &candidate) {
		if (!candidate.isValid()
			|| candidate.scheme().compare(u"https"_q, Qt::CaseInsensitive) != 0
			|| !candidate.userInfo().isEmpty()) {
			return false;
		}
		const auto host = candidate.host().trimmed().toLower();
		return !host.isEmpty()
			&& (host == u"aiwl2027.com"_q
				|| host.endsWith(u".aiwl2027.com"_q));
	};

	const auto url = rawUrl.trimmed();
	const auto tgsPath = CachedLoginLogoPath();
	const auto urlPath = CachedLoginLogoUrlPath();
	if (url.isEmpty()) {
		QFile::remove(tgsPath);
		QFile::remove(urlPath);
		return;
	}
	const auto parsed = QUrl(url, QUrl::StrictMode);
	if (!isTrustedLogoUrl(parsed)) {
		return;
	}
	if (Core::IsAppLaunched()) {
		const auto &proxy = Core::App().settings().proxy();
		if (proxy.isEnabled()
			&& proxy.selected().type == MTP::ProxyData::Type::Mtproto) {
			return;
		}
	}
	if (QFileInfo::exists(tgsPath)
		&& QFileInfo(tgsPath).size() >= kMinLoginLogoTgsBytes) {
		auto marker = QFile(urlPath);
		if (marker.open(QIODevice::ReadOnly)) {
			const auto cachedUrl = QString::fromUtf8(marker.readAll()).trimmed();
			if (cachedUrl == url) {
				return;
			}
		}
	}

	static auto InFlightUrl = QString();
	if (InFlightUrl == url) {
		return;
	}
	InFlightUrl = url;

	static QPointer<QNetworkAccessManager> Manager;
	if (!Manager) {
		Manager = new QNetworkAccessManager(QCoreApplication::instance());
		Manager->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
	}
	auto request = QNetworkRequest(parsed);
	request.setTransferTimeout(15000);
	request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
	const auto reply = Manager->get(request);
	QObject::connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (reply->bytesAvailable() > kMaxLoginLogoTgsBytes) {
			reply->abort();
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		if (InFlightUrl == url) {
			InFlightUrl.clear();
		}
		const auto guard = gsl::finally([=] {
			reply->deleteLater();
		});
		if (reply->error() != QNetworkReply::NoError) {
			return;
		}
		if (!isTrustedLogoUrl(reply->url())) {
			return;
		}
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (status != 200) {
			return;
		}
		const auto data = reply->readAll();
		if (data.size() < kMinLoginLogoTgsBytes
			|| data.size() > kMaxLoginLogoTgsBytes) {
			return;
		}
		const auto content = Lottie::ReadContent(data, QString());
		if (content.isEmpty() || Lottie::ReadThumbnail(content).isNull()) {
			return;
		}
		const auto dirPath = QFileInfo(tgsPath).absolutePath();
		QDir().mkpath(dirPath);
		const auto tmpPath = tgsPath + u".tmp"_q;
		{
			auto out = QFile(tmpPath);
			if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				return;
			}
			if (out.write(data) != data.size()) {
				out.close();
				QFile::remove(tmpPath);
				return;
			}
		}
		QFile::remove(tgsPath);
		if (!QFile::rename(tmpPath, tgsPath)) {
			QFile::remove(tmpPath);
			return;
		}
		auto marker = QFile(urlPath);
		if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			marker.write(url.toUtf8());
		}
	});
}

} // namespace details
} // namespace Intro
