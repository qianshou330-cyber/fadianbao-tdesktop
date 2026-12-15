/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/premium_story_limits_box.h"

#include "boxes/premium_preview_box.h"
#include "data/data_premium_limits.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "ui/effects/premium_bubble.h"
#include "ui/effects/premium_graphics.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/gradient_round_button.h"
#include "ui/widgets/labels.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_premium.h"

namespace {

using Type = Api::CanSendStory::Type;

struct Limit {
	int free = 0;
	tr::phrase<lngtag_count> text;
};

[[nodiscard]] std::optional<Limit> PostingLimit(
		not_null<Main::Session*> session,
		Type type) {
	const auto limits = Data::PremiumLimits(session);
	switch (type) {
	case Type::CountLimit: {
		const auto daily = session->appConfig().get<int>(
			u"fdb_story_daily_limit"_q,
			0);
		return Limit{
			(daily > 0) ? daily : limits.storiesExpiringDefault(),
			tr::lng_story_limit_count_premium,
		};
	}
	case Type::WeeklyLimit:
		return Limit{
			limits.storiesSentWeeklyDefault(),
			tr::lng_story_limit_weekly_premium,
		};
	case Type::MonthlyLimit:
		return Limit{
			limits.storiesSentMonthlyDefault(),
			tr::lng_story_limit_monthly_premium,
		};
	default: return std::nullopt;
	}
}

} // namespace

void StoryPostingLimitBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		Type type) {
	const auto session = &controller->session();
	const auto limit = PostingLimit(session, type);
	Expects(limit.has_value());

	const auto current = limit->free;
	using BubbleType = Ui::Premium::BubbleType;

	box->setWidth(st::boxWideWidth);
	box->setStyle(st::storyPostingLimitBox);
	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	box->addSkip(st::premiumInfographicPadding.top());

	const auto layout = box->verticalLayout();
	Ui::Premium::AddBubbleRow(
		layout,
		st::defaultPremiumBubble,
		Ui::BoxShowFinishes(box),
		rpl::single(
			Ui::Premium::BubbleRowState{
				.counter = current,
				.ratio = Ui::Premium::kLimitRowRatio,
			}),
		BubbleType::NoPremium,
		{},
		&st::premiumIconStories,
		st::boxRowPadding);
	box->addSkip(st::premiumInfographicPadding.bottom());
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_story_limit_title(),
			st::boostCenteredTitle),
		st::boxRowPadding,
		style::al_top);
	box->addSkip(st::boostTextSkip);

	auto text = limit->text(
		lt_count,
		rpl::single(float64(current)),
		tr::rich);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			std::move(text),
			st::boostText),
		st::boxRowPadding,
		style::al_top);

	box->addButton(tr::lng_box_ok(), [=] { box->closeBox(); });
}
