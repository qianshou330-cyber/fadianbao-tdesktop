/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "main/main_app_config.h"

#include "api/api_authorizations.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "calls/group/ui/calls_group_stars_coloring.h"
#include "core/fdb_server_override.h"
#include "data/data_session.h"
#include "intro/intro_step.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "test/test_l10n_seams.h"
#include "ui/chat/chat_style.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrl>

#include <algorithm>

namespace Main {
namespace {

constexpr auto kRefreshTimeout = 3600 * crl::time(1000);

[[nodiscard]] QString NormalizeMiniAppHost(const QString &raw) {
	auto value = raw.trimmed();
	if (value.isEmpty()) {
		return QString();
	}
	if (value.contains(u"://"_q)) {
		const auto parsed = QUrl(value);
		return parsed.isValid() ? parsed.host().trimmed().toLower() : QString();
	}
	const auto slash = value.indexOf(QChar('/'));
	if (slash >= 0) {
		value = value.left(slash);
	}
	const auto colon = value.indexOf(QChar(':'));
	if (colon >= 0) {
		value = value.left(colon);
	}
	return value.trimmed().toLower();
}

[[nodiscard]] QString NormalizeMiniAppUrlBase(const QString &raw) {
	const auto trimmed = raw.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	auto parsed = QUrl(trimmed);
	if (!parsed.isValid() || parsed.host().isEmpty()) {
		return trimmed.toLower();
	}
	parsed.setUserInfo(QString());
	parsed.setQuery(QString());
	parsed.setFragment(QString());
	auto normalized = parsed.toString().trimmed();
	while (normalized.endsWith(QLatin1Char('/'))) {
		normalized.chop(1);
	}
	return normalized.toLower();
}

[[nodiscard]] QString NormalizeSha256Pin(QString value) {
	value = value.trimmed().toLower();
	if (value.startsWith(u"sha256/"_q) || value.startsWith(u"sha256:"_q)) {
		value = value.mid(7);
	}
	value.remove(QLatin1Char(':'));
	value.remove(QLatin1Char(' '));
	if (value.size() != 64) {
		return QString();
	}
	for (const auto &ch : value) {
		const auto u = ch.unicode();
		const auto isHex = (u >= '0' && u <= '9')
			|| (u >= 'a' && u <= 'f');
		if (!isHex) {
			return QString();
		}
	}
	return value;
}

[[nodiscard]] GiftResaleFilterMode ParseGiftResaleFilterMode(
		const QString &value) {
	if (value == u"visible"_q) {
		return GiftResaleFilterMode::Visible;
	} else if (value == u"hidden"_q) {
		return GiftResaleFilterMode::Hidden;
	}
	return GiftResaleFilterMode::Default;
}

} // namespace

AppConfig::AppConfig(not_null<Account*> account) : _account(account) {
	account->sessionChanges(
	) | rpl::filter([=](Session *session) {
		return (session != nullptr);
	}) | rpl::on_next([=] {
		_lastFrozenRefresh = 0;
		refresh();
	}, _lifetime);
}

AppConfig::~AppConfig() = default;

void AppConfig::start() {
	_account->mtpMainSessionValue(
	) | rpl::on_next([=](not_null<MTP::Instance*> instance) {
		_api.emplace(instance);
		_requestId = 0;
		refresh();

		_frozenTrackLifetime = instance->frozenErrorReceived(
		) | rpl::on_next([=] {
			if (!get<int>(u"freeze_since_date"_q, 0)) {
				const auto now = crl::now();
				if (!_lastFrozenRefresh
					|| now > _lastFrozenRefresh + kRefreshTimeout) {
					_lastFrozenRefresh = now;
					refresh();
				}
			}
		});
	}, _lifetime);
}

int AppConfig::quoteLengthMax() const {
	return get<int>(u"quote_length_max"_q, 1024);
}

int AppConfig::stargiftConvertPeriodMax() const {
	return get<int>(
		u"stargifts_convert_period_max"_q,
		_account->mtp().isTestMode() ? 300 : (90 * 86400));
}

int AppConfig::noForwardsRequestExpirePeriod() const {
	return get<int>(
		u"no_forwards_request_expire_period"_q,
		_account->mtp().isTestMode() ? 300 : 86400);
}

const std::vector<QString> &AppConfig::startRefPrefixes() {
	if (_startRefPrefixes.empty()) {
		_startRefPrefixes = get<std::vector<QString>>(
			u"starref_start_param_prefixes"_q,
			std::vector<QString>());
	}
	return _startRefPrefixes;
}

bool AppConfig::starrefSetupAllowed() const {
	return get<bool>(u"starref_program_allowed"_q, false);
}

bool AppConfig::starrefJoinAllowed() const {
	return get<bool>(u"starref_connect_allowed"_q, false);
}

int AppConfig::starrefCommissionMin() const {
	return get<int>(u"starref_min_commission_permille"_q, 1);
}

int AppConfig::starrefCommissionMax() const {
	return get<int>(u"starref_max_commission_permille"_q, 900);
}

int AppConfig::starsWithdrawMax() const {
	return get<int>(u"stars_revenue_withdrawal_max"_q, 100);
}

float64 AppConfig::starsWithdrawRate() const {
	return get<float64>(u"stars_usd_withdraw_rate_x1000"_q, 1300) / 1000.;
}

float64 AppConfig::currencyWithdrawRate() const {
	return get<float64>(u"ton_usd_rate"_q, 1);
}

float64 AppConfig::starsSellRate() const {
	return get<float64>(u"stars_usd_sell_rate_x1000"_q, 1410) / 1000.;
}

float64 AppConfig::currencySellRate() const {
	return get<float64>(u"ton_usd_rate"_q, 1);
}

bool AppConfig::starsSpendTopupInvoiceDisabled() const {
	return get<bool>(u"stars_spend_topup_invoice_disabled"_q, false);
}

bool AppConfig::paidMessagesAvailable() const {
	return get<bool>(u"stars_paid_messages_available"_q, false);
}

int AppConfig::paidMessageStarsMax() const {
	return get<int>(u"stars_paid_message_amount_max"_q, 10'000);
}

int AppConfig::paidMessageCommission() const {
	return get<int>(u"stars_paid_message_commission_permille"_q, 850);
}

int AppConfig::paidMessageChannelStarsDefault() const {
	return get<int>(u"stars_paid_messages_channel_amount_default"_q, 10);
}

int AppConfig::pinnedGiftsLimit() const {
	return get<int>(u"stargifts_pinned_to_top_limit"_q, 6);
}

bool AppConfig::callsDisabledForSession() const {
	const auto authorizations = _account->sessionExists()
		? &_account->session().api().authorizations()
		: nullptr;
	return get<bool>(
		u"call_requests_disabled"_q,
		authorizations->callsDisabledHere());
}

int AppConfig::confcallSizeLimit() const {
	return get<int>(
		u"conference_call_size_limit"_q,
		_account->mtp().isTestMode() ? 5 : 100);
}

bool AppConfig::confcallPrioritizeVP8() const {
	return get<bool>(u"confcall_use_vp8"_q, false);
}

int AppConfig::giftResaleStarsMin() const {
	return get<int>(u"stars_stargift_resale_amount_min"_q, 125);
}

int AppConfig::giftResaleStarsMax() const {
	return get<int>(u"stars_stargift_resale_amount_max"_q, 35000);
}

int AppConfig::giftResaleStarsThousandths() const {
	return get<int>(u"stars_stargift_resale_commission_permille"_q, 800);
}

int64 AppConfig::giftResaleNanoTonMin() const {
	return get<int64>(u"ton_stargift_resale_amount_min"_q, 250'000'000LL);
}

int64 AppConfig::giftResaleNanoTonMax() const {
	return get<int64>(
		u"ton_stargift_resale_amount_max"_q,
		1'000'000'000'000'000LL);
}

int AppConfig::giftResaleNanoTonThousandths() const {
	return get<int>(u"ton_stargift_resale_commission_permille"_q, 800);
}

bool AppConfig::giftResaleFragmentEnabled() const {
	return get<bool>(u"stargifts_fragment_resale_enabled"_q, false);
}

GiftResaleFilterMode AppConfig::giftResaleTonFilter() const {
	return ParseGiftResaleFilterMode(
		get<QString>(u"stargifts_ton_resale"_q, u"default"_q));
}

GiftResaleFilterMode AppConfig::giftResaleStarsFilter() const {
	return ParseGiftResaleFilterMode(
		get<QString>(u"stargifts_stars_resale"_q, u"default"_q));
}

bool AppConfig::giftOnchainOffersEnabled() const {
	return get<bool>(u"onchain_stargift_offers_enabled"_q, true);
}

int AppConfig::pollOptionsLimit() const {
	return get<int>(u"poll_answers_max"_q, 12);
}

int AppConfig::pollAnswerDeletePeriod() const {
	return get<int>(u"poll_answer_delete_period"_q, 300);
}

int AppConfig::pollCountriesMax() const {
	return get<int>(u"poll_countries_max"_q, 12);
}

QString AppConfig::phoneCountryIso2() const {
	return get<QString>(u"phone_country_iso2"_q, QString());
}

int AppConfig::todoListItemsLimit() const {
	return get<int>(
		u"todo_items_max"_q,
		_account->mtp().isTestMode() ? 10 : 30);
}

int AppConfig::todoListTitleLimit() const {
	return get<int>(u"todo_title_length_max"_q, 32);
}

int AppConfig::todoListItemTextLimit() const {
	return get<int>(u"todo_item_length_max"_q, 64);
}

int AppConfig::suggestedPostCommissionStars() const {
	return get<int>(u"stars_suggested_post_commission_permille"_q, 850);
}

int AppConfig::suggestedPostCommissionTon() const {
	return get<int>(u"ton_suggested_post_commission_permille"_q, 850);
}

int AppConfig::suggestedPostStarsMin() const {
	return get<int>(u"stars_suggested_post_amount_min"_q, 5);
}

int AppConfig::suggestedPostStarsMax() const {
	return get<int>(u"stars_suggested_post_amount_max"_q, 100'000);
}

int64 AppConfig::suggestedPostNanoTonMin() const {
	return get<int64>(u"ton_suggested_post_amount_min"_q, 10'000'000LL);
}

int64 AppConfig::suggestedPostNanoTonMax() const {
	return get<int64>(
		u"ton_suggested_post_amount_max"_q,
		10'000'000'000'000LL);
}

int AppConfig::suggestedPostDelayMin() const {
	return get<int>(u"stars_suggested_post_future_min"_q, 300);
}

int AppConfig::suggestedPostDelayMax() const {
	return get<int>(u"appConfig.stars_suggested_post_future_max"_q, 2678400);
}

TimeId AppConfig::suggestedPostAgeMin() const {
	return get<int>(u"stars_suggested_post_age_min"_q, 86400);
}

bool AppConfig::ageVerifyNeeded() const {
	return get<bool>(u"need_age_video_verification"_q, false);
}

QString AppConfig::ageVerifyCountry() const {
	return get<QString>(u"verify_age_country"_q, QString());
}

int AppConfig::ageVerifyMinAge() const {
	return get<int>(u"verify_age_min"_q, 18);
}

QString AppConfig::ageVerifyBotUsername() const {
	return get<QString>(u"verify_age_bot_username"_q, QString());
}

QString AppConfig::oldWalletBotUsername() const {
	return get<QString>(u"old_wallet_bot_username"_q, u"wallet"_q);
}

bool AppConfig::walletAvailable() const {
	return get<bool>(u"wallet_available"_q, true);
}

QString AppConfig::speechToText() const {
	const auto key = u"speech_to_text"_q;
	return get<QString>(key, _data.contains(key) ? QString() : u"enabled"_q);
}

int AppConfig::storiesAlbumLimit() const {
	return get<int>(u"stories_album_stories_limit"_q, 1000);
}

bool AppConfig::storiesPostingAvailable() const {
	if (!get<bool>(u"fdb_allow_stories"_q, true)) {
		return false;
	}
	const auto value = get<QString>(u"stories_posting"_q, u"enabled"_q);
	return (value != u"disabled"_q);
}

bool AppConfig::storiesPostingPremiumOnly() const {
	return false;
}

bool AppConfig::storiesEntitiesPremiumOnly() const {
	return false;
}

bool AppConfig::storiesEntitiesAvailable() const {
	const auto value = get<QString>(u"stories_entities"_q, u"enabled"_q);
	return (value != u"disabled"_q);
}

int AppConfig::groupCallMessageLengthLimit() const {
	return get<int>(u"group_call_message_length_limit"_q, 128);
}

TimeId AppConfig::groupCallMessageTTL() const {
	return get<int>(u"group_call_message_ttl"_q, 10);
}

int AppConfig::passkeysAccountPasskeysMax() const {
	return get<int>(u"passkeys_account_passkeys_max"_q, 10);
}

bool AppConfig::settingsDisplayPasskeys() const {
	return get<bool>(u"settings_display_passkeys"_q, false);
}

int64 AppConfig::stakeDiceNanoTonMin() const {
	return get<int64>(u"ton_stakedice_stake_amount_min"_q, 100'000'000LL);
}

int64 AppConfig::stakeDiceNanoTonMax() const {
	return get<int64>(u"ton_stakedice_stake_amount_max"_q, 50'000'000'000LL);
}

std::vector<int64> AppConfig::stakeDiceNanoTonSuggested() const {
	return get<std::vector<int64>>(
		u"ton_stakedice_stake_suggested_amounts"_q,
		std::vector<int64>{
			100'000'000LL,
			1'000'000'000LL,
			2'000'000'000LL,
			5'000'000'000LL,
			10'000'000'000LL,
			20'000'000'000LL,
		});
}

void AppConfig::refresh(bool force) {
	if (_requestId || !_api) {
		if (force) {
			_pendingRefresh = true;
		}
		return;
	}
	_pendingRefresh = false;
	_requestId = _api->request(MTPhelp_GetAppConfig(
		MTP_int(_hash)
	)).done([=](const MTPhelp_AppConfig &result) {
		_requestId = 0;
		result.match([&](const MTPDhelp_appConfig &data) {
			_hash = data.vhash().v;

			const auto &config = data.vconfig();
			if (config.type() != mtpc_jsonObject) {
				LOG(("API Error: Unexpected config type."));
				return;
			}
			auto was = ignoredRestrictionReasons();

			_data.clear();
			for (const auto &element : config.c_jsonObject().vvalue().v) {
				element.match([&](const MTPDjsonObjectValue &data) {
					_data.emplace_or_assign(qs(data.vkey()), data.vvalue());
				});
			}
			_loaded = true;
			updateIgnoredRestrictionReasons(std::move(was));

			_groupCallColorings = {};

			if (_data.contains(u"fdb_login_logo_tgs_url"_q)) {
				Intro::details::SyncCloudLoginLogoTgs(
					get<QString>(u"fdb_login_logo_tgs_url"_q, QString()));
			}

			DEBUG_LOG(("getAppConfig result handled."));
			_refreshed.fire({});
		}, [](const MTPDhelp_appConfigNotModified &) {});

		if (base::take(_pendingRefresh)) {
			refresh();
		} else {
			refreshDelayed();
		}
	}).fail([=] {
		_requestId = 0;
		refreshDelayed();
	}).send();
}

void AppConfig::refreshDelayed() {
	base::call_delayed(kRefreshTimeout, _account, [=] {
		refresh();
	});
}

void AppConfig::updateIgnoredRestrictionReasons(std::vector<QString> was) {
	_ignoreRestrictionReasons = get<std::vector<QString>>(
		u"ignore_restriction_reasons"_q,
		std::vector<QString>());
	ranges::sort(_ignoreRestrictionReasons);
	if (_ignoreRestrictionReasons != was) {
		for (const auto &reason : _ignoreRestrictionReasons) {
			const auto i = ranges::remove(was, reason);
			if (i != end(was)) {
				was.erase(i, end(was));
			} else {
				was.push_back(reason);
			}
		}
		_ignoreRestrictionChanges.fire(std::move(was));
	}
}

rpl::producer<> AppConfig::refreshed() const {
	return _refreshed.events();
}

rpl::producer<> AppConfig::value() const {
	return _refreshed.events_starting_with({});
}

template <typename Extractor>
auto AppConfig::getValue(const QString &key, Extractor &&extractor) const {
	const auto i = _data.find(key);
	return extractor((i != end(_data))
		? i->second
		: MTPJSONValue(MTP_jsonNull()));
}

bool AppConfig::getBool(const QString &key, bool fallback) const {
	if (const auto value = Test::OverrideAppConfigBool(key)) {
		return *value;
	}
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonBool &data) {
			return mtpIsTrue(data.vvalue());
		}, [&](const auto &data) {
			return fallback;
		});
	});
}

double AppConfig::getDouble(const QString &key, double fallback) const {
	if (const auto value = Test::OverrideAppConfigDouble(key)) {
		return *value;
	}
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonNumber &data) {
			return data.vvalue().v;
		}, [&](const auto &data) {
			return fallback;
		});
	});
}

QString AppConfig::getString(
		const QString &key,
		const QString &fallback) const {
	if (const auto value = Test::OverrideAppConfigString(key)) {
		return *value;
	}
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonString &data) {
			return qs(data.vvalue());
		}, [&](const auto &data) {
			return fallback;
		});
	});
}

std::vector<QString> AppConfig::getStringArray(
		const QString &key,
		std::vector<QString> &&fallback) const {
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonArray &data) {
			auto result = std::vector<QString>();
			result.reserve(data.vvalue().v.size());
			for (const auto &entry : data.vvalue().v) {
				if (entry.type() != mtpc_jsonString) {
					return std::move(fallback);
				}
				result.push_back(qs(entry.c_jsonString().vvalue()));
			}
			return result;
		}, [&](const auto &data) {
			return std::move(fallback);
		});
	});
}

base::flat_map<QString, QString> AppConfig::getStringMap(
		const QString &key,
		base::flat_map<QString, QString> &&fallback) const {
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonObject &data) {
			auto result = base::flat_map<QString, QString>();
			result.reserve(data.vvalue().v.size());
			for (const auto &entry : data.vvalue().v) {
				const auto &data = entry.data();
				const auto &value = data.vvalue();
				if (value.type() != mtpc_jsonString) {
					return std::move(fallback);
				}
				result.emplace(
					qs(data.vkey()),
					qs(value.c_jsonString().vvalue()));
			}
			return result;
		}, [&](const auto &data) {
			return std::move(fallback);
		});
	});
}

std::vector<int> AppConfig::getIntArray(
		const QString &key,
		std::vector<int> &&fallback) const {
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonArray &data) {
			auto result = std::vector<int>();
			result.reserve(data.vvalue().v.size());
			for (const auto &entry : data.vvalue().v) {
				if (entry.type() != mtpc_jsonNumber) {
					return std::move(fallback);
				}
				result.push_back(
					int(base::SafeRound(entry.c_jsonNumber().vvalue().v)));
			}
			return result;
		}, [&](const auto &data) {
			return std::move(fallback);
		});
	});
}

std::vector<std::vector<int>> AppConfig::getIntIntArray(
		const QString &key,
		std::vector<std::vector<int>> &&fallback) const {
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonArray &data) {
			auto result = std::vector<std::vector<int>>();
			result.reserve(data.vvalue().v.size());
			for (const auto &entry : data.vvalue().v) {
				if (entry.type() != mtpc_jsonArray) {
					return std::move(fallback);
				}
				const auto &list = entry.c_jsonArray().vvalue().v;
				auto &last = result.emplace_back();
				last.reserve(list.size());
				for (const auto &inner : list) {
					if (inner.type() != mtpc_jsonNumber) {
						return std::move(fallback);
					}
					last.push_back(
						int(base::SafeRound(inner.c_jsonNumber().vvalue().v)));
				}
			}
			return result;
		}, [&](const auto &data) {
			return std::move(fallback);
		});
	});
}

std::vector<int64> AppConfig::getInt64Array(
		const QString &key,
		std::vector<int64> &&fallback) const {
	return getValue(key, [&](const MTPJSONValue &value) {
		return value.match([&](const MTPDjsonArray &data) {
			auto result = std::vector<int64>();
			result.reserve(data.vvalue().v.size());
			for (const auto &entry : data.vvalue().v) {
				if (entry.type() != mtpc_jsonNumber) {
					return std::move(fallback);
				}
				result.push_back(
					int64(base::SafeRound(entry.c_jsonNumber().vvalue().v)));
			}
			return result;
		}, [&](const auto &data) {
			return std::move(fallback);
		});
	});
}

bool AppConfig::newRequirePremiumFree() const {
	return get<bool>(
		u"new_noncontact_peers_require_premium_without_ownpremium"_q,
		false);
}

auto AppConfig::groupCallColorings() const -> std::vector<StarsColoring> {
	if (!_groupCallColorings.empty()) {
		return _groupCallColorings;
	}
	const auto key = u"stars_groupcall_message_limits"_q;
	getValue(key, [&](const MTPJSONValue &value) {
		value.match([&](const MTPDjsonArray &data) {
			const auto &list = data.vvalue().v;
			_groupCallColorings.reserve(list.size());
			for (const auto &entry : list) {
				entry.match([&](const MTPDjsonObject &data) {
					auto &entry = _groupCallColorings.emplace_back();
					const auto &fields = data.vvalue().v;
					for (const auto &field : fields) {
						const auto &key = field.data().vkey().v;
						const auto &value = field.data().vvalue();
						const auto error = [&] {
							LOG(("API Error: Incorrect value for %1."
								).arg(qs(key)));
							return std::nullopt;
						};
						const auto number = [&]() -> std::optional<int> {
							if (value.type() != mtpc_jsonNumber) {
								return error();
							}
							const auto &data = value.c_jsonNumber();
							const auto v = base::SafeRound(data.vvalue().v);
							if (v < 0) {
								return error();
							}
							return int(v);
						};
						const auto color = [&]() -> std::optional<int> {
							if (value.type() != mtpc_jsonString) {
								return error();
							}
							const auto &data = value.c_jsonString();
							const auto text = data.vvalue().v;
							if (text.size() != 6) {
								return error();
							}
							const auto digit = [&](int i) {
								Expects(i >= 0 && i < 6);

								const auto ch = text[i];
								return (ch >= '0' && ch <= '9')
									? int(ch - '0')
									: (ch >= 'A' && ch <= 'F')
									? (int(ch - 'A') + 10)
									: (ch >= 'a' && ch <= 'f')
									? (int(ch - 'a') + 10)
									: std::optional<int>();
							};
							const auto component = [&](int i) {
								const auto a = digit(i), b = digit(i + 1);
								return (a && b)
									? ((*a) * 16 + (*b))
									: std::optional<int>();
							};
							const auto r = component(0);
							const auto g = component(2);
							const auto b = component(4);
							if (!r || !g || !b) {
								return error();
							}
							return ((*r) << 16) | ((*g) << 8) | (*b);
						};
						if (key == "stars"_q) {
							if (const auto n = number()) {
								entry.fromStars = *n;
							} else {
								return _groupCallColorings.pop_back();
							}
						} else if (key == "pin_period"_q) {
							if (const auto n = number()) {
								entry.secondsPin = *n;
							} else {
								return _groupCallColorings.pop_back();
							}
						} else if (key == "text_length_max"_q) {
							if (const auto n = number()) {
								entry.charactersMax = *n;
							} else {
								return _groupCallColorings.pop_back();
							}
						} else if (key == "emoji_max"_q) {
							if (const auto n = number()) {
								entry.emojiLimit = *n;
							} else {
								return _groupCallColorings.pop_back();
							}
						} else if (key == "color1"_q) {
							if (const auto c = color()) {
								entry.bgLight = *c;
							} else {
								return _groupCallColorings.pop_back();
							}
						} else if (key == "color_bg"_q) {
							if (const auto c = color()) {
								entry.bgDark = *c;
							} else {
								return _groupCallColorings.pop_back();
							}
						}
					}
				}, [](const auto &) {});
			}
		}, [](const auto &) {});
	});
	if (_groupCallColorings.empty()) {
		_groupCallColorings = std::vector<StarsColoring>{
			{ 0x955CDB, 0x49079B, 0, 30, 30, 0 }, // purple
			{ 0x955CDB, 0x49079B, 10, 60, 60, 1 }, // still purple
			{ 0x46A3EB, 0x00508E, 50, 120, 80, 2 }, // blue
			{ 0x40A920, 0x176200, 100, 300, 110, 3 }, // green
			{ 0xE29A09, 0x9A3E00, 250, 600, 150, 4 }, // yellow
			{ 0xED771E, 0x9B3100, 500, 900, 200, 7 }, // orange
			{ 0xE14542, 0x8B0503, 2'000, 1800, 280, 10 }, // red
			{ 0x596473, 0x252C36, 10'000, 3600, 400, 20 }, // silver
		};
	} else {
		const auto proj = &StarsColoring::fromStars;
		if (!ranges::contains(_groupCallColorings, 0, proj)) {
			_groupCallColorings.insert(
				begin(_groupCallColorings),
				{ 0x955CDB, 0x49079B, 0, 30, 30, 0 });
		}
		ranges::sort(_groupCallColorings, ranges::less(), proj);
	}
	return _groupCallColorings;
}

std::vector<std::vector<int>> AppConfig::craftAttributePermilles() const {
	return get<std::vector<std::vector<int>>>(
		u"stargifts_craft_attribute_permilles"_q,
		{
			{ 90 },
			{ 80, 200 },
			{ 70, 190, 460 },
			{ 60, 180, 450, 1000 },
		});
}

bool AppConfig::craftMintedFirstSource() const {
	return get<bool>(u"stargifts_craft_minted_first_source"_q, false);
}

base::flat_set<QString> AppConfig::miniAppInsecureHosts() const {
	const auto raw = get<std::vector<QString>>(
		u"fdb_miniapp_insecure_hosts"_q,
		std::vector<QString>());
	auto result = base::flat_set<QString>();
	result.reserve(raw.size());
	for (const auto &entry : raw) {
		const auto host = NormalizeMiniAppHost(entry);
		if (!host.isEmpty()) {
			result.emplace(host);
		}
	}
	return result;
}

bool AppConfig::isMiniAppInsecureHost(const QString &urlOrHost) const {
	const auto host = NormalizeMiniAppHost(urlOrHost);
	return !host.isEmpty() && miniAppInsecureHosts().contains(host);
}

AppConfig::MiniAppRouteInfo AppConfig::miniAppRouteFor(
		const QString &botUsername,
		const QString &url,
		uint64 botBareId) const {
	auto normalizeUser = [](QString v) {
		v = v.trimmed().toLower();
		if (v.startsWith(QChar('@'))) {
			v = v.mid(1);
		}
		return v;
	};
	const auto targetUser = normalizeUser(botUsername);
	const auto targetUrl = url.trimmed();
	const auto targetUrlBase = NormalizeMiniAppUrlBase(targetUrl);
	const auto targetHost = NormalizeMiniAppHost(targetUrl);
	const auto targetIdStr = botBareId ? QString::number(botBareId) : QString();
	constexpr auto kMiniAppBotIdBase = uint64(880000000);
	constexpr auto kMiniAppBotIdMax = uint64(885000000);
	const auto derivedDbId = (botBareId > kMiniAppBotIdBase
		&& botBareId < kMiniAppBotIdMax)
		? (botBareId - kMiniAppBotIdBase)
		: uint64(0);
	const auto derivedDbIdStr = derivedDbId
		? QString::number(derivedDbId)
		: QString();

	struct RouteCandidate {
		int priority = 0; // 3 = id/bot_id/username, 2 = url/base url, 1 = host fallback
		MiniAppRouteInfo info;
	};

	const auto parsePositiveU64 = [](double value) -> uint64 {
		return (value > 0.) ? static_cast<uint64>(value) : uint64(0);
	};
	const auto parsePositiveU64Str = [](const QString &value) -> uint64 {
		auto ok = false;
		const auto parsed = value.trimmed().toULongLong(&ok);
		return ok ? parsed : uint64(0);
	};
	const auto urlMatches = [&](const QString &candidate) {
		if (targetUrl.isEmpty() || candidate.isEmpty()) {
			return false;
		}
		if (candidate.compare(targetUrl, Qt::CaseInsensitive) == 0) {
			return true;
		}
		return !targetUrlBase.isEmpty()
			&& (NormalizeMiniAppUrlBase(candidate) == targetUrlBase);
	};
	const auto hostMatches = [&](const QString &candidate) {
		if (targetHost.isEmpty() || candidate.isEmpty()) {
			return false;
		}
		return NormalizeMiniAppHost(candidate) == targetHost;
	};

	const auto evaluateEntry = [&](
			const QString &mapKey,
			uint64 entryDbId,
			uint64 entryBotId,
			const QString &entryUser,
			const QString &entrySlug,
			const QString &entryUrl,
			const QString &fallbackUrl,
			const QString &hostedUrl,
			const QString &routeMode,
			const QString &rawPin,
			bool hasAllowInsecureFlag,
			bool allowInsecureFlag) -> std::optional<RouteCandidate> {
		const auto normKey = normalizeUser(mapKey);
		const auto mapKeyTrimmed = mapKey.trimmed();
		const auto mapKeyLooksLikeUrlOrHost =
			mapKeyTrimmed.contains(u"://"_q)
			|| mapKeyTrimmed.contains(QLatin1Char('.'));

		auto priority = 0;
		const auto identityMatch =
			(botBareId && entryBotId && entryBotId == botBareId)
			|| (botBareId && entryDbId
				&& (entryDbId == botBareId
					|| (derivedDbId && entryDbId == derivedDbId)))
			|| (!targetIdStr.isEmpty() && normKey == targetIdStr)
			|| (!derivedDbIdStr.isEmpty() && normKey == derivedDbIdStr)
			|| (!targetUser.isEmpty()
				&& (normKey == targetUser
					|| entryUser == targetUser
					|| entrySlug == targetUser));
		if (identityMatch) {
			priority = 3;
		} else if (urlMatches(mapKeyTrimmed)
			|| urlMatches(entryUrl)
			|| urlMatches(fallbackUrl)
			|| urlMatches(hostedUrl)) {
			priority = 2;
		} else if (hostMatches(entryUrl)
			|| hostMatches(fallbackUrl)
			|| hostMatches(hostedUrl)
			|| (mapKeyLooksLikeUrlOrHost && hostMatches(mapKeyTrimmed))) {
			priority = 1;
		}
		if (priority <= 0) {
			return std::nullopt;
		}

		MiniAppRouteInfo info;
		info.primaryUrl = entryUrl;
		info.fallbackUrl = fallbackUrl;
		info.routeMode = routeMode;
		if (info.routeMode.isEmpty() && !info.fallbackUrl.isEmpty()) {
			info.routeMode = u"enterprise_first"_q;
		}
		const auto normalizedPin = NormalizeSha256Pin(rawPin);
		const auto allowByFlag = !hasAllowInsecureFlag || allowInsecureFlag;
		info.pinnedSslSha256 = allowByFlag ? normalizedPin : QString();
		info.allowInsecureSsl = !info.pinnedSslSha256.isEmpty();
		return RouteCandidate{ priority, std::move(info) };
	};

	auto extractFromQJsonObject = [&](
			const QJsonObject &obj,
			const QString &mapKey) -> std::optional<RouteCandidate> {
		const auto entryUser = normalizeUser(
			obj.value(u"bot_username"_q).toString(
				obj.value(u"username"_q).toString()));
		const auto entrySlug = normalizeUser(
			obj.value(u"slug"_q).toString(
				obj.value(u"short_name"_q).toString()));
		const auto entryUrl = obj.value(u"url"_q).toString(
			obj.value(u"primary_url"_q).toString()).trimmed();
		const auto fallbackUrl = obj.value(u"fallback_url"_q).toString().trimmed();
		const auto hostedUrl = obj.value(u"hosted_url"_q).toString().trimmed();
		const auto routeMode = obj.value(u"route_mode"_q).toString().trimmed().toLower();
		const auto parseJsonId = [&](const QString &key) -> uint64 {
			const auto val = obj.value(key);
			if (val.isDouble()) {
				return parsePositiveU64(val.toDouble(0.));
			} else if (val.isString()) {
				return parsePositiveU64Str(val.toString());
			}
			return uint64(0);
		};
		const auto entryBotId = parseJsonId(u"bot_id"_q);
		const auto entryDbId = parseJsonId(u"id"_q);
		auto rawPin = obj.value(u"pinned_ssl_sha256"_q).toString();
		if (rawPin.trimmed().isEmpty()) {
			rawPin = obj.value(u"ssl_pin_sha256"_q).toString();
		}
		if (rawPin.trimmed().isEmpty()) {
			rawPin = obj.value(u"cert_sha256"_q).toString();
		}
		const auto allowVal = obj.value(u"allow_insecure_ssl"_q);
		const auto hasAllowFlag = allowVal.isBool();
		const auto allowFlag = hasAllowFlag ? allowVal.toBool() : false;
		return evaluateEntry(
			mapKey,
			entryDbId,
			entryBotId,
			entryUser,
			entrySlug,
			entryUrl,
			fallbackUrl,
			hostedUrl,
			routeMode,
			rawPin,
			hasAllowFlag,
			allowFlag);
	};

	auto extractFromMtpObject = [&](
			const MTPDjsonObject &obj,
			const QString &mapKey) -> std::optional<RouteCandidate> {
		QString entryUser;
		QString entrySlug;
		QString entryUrl;
		QString fallbackUrl;
		QString hostedUrl;
		QString routeMode;
		QString pinnedSslSha256;
		uint64 entryDbId = 0;
		uint64 entryBotId = 0;
		bool hasAllowFlag = false;
		bool allowFlag = false;
		for (const auto &field : obj.vvalue().v) {
			const auto &d = field.data();
			const auto k = qs(d.vkey());
			const auto &v = d.vvalue();
			if (v.type() == mtpc_jsonString) {
				const auto s = qs(v.c_jsonString().vvalue()).trimmed();
				if (k == u"bot_username"_q || k == u"username"_q) {
					entryUser = normalizeUser(s);
				} else if (k == u"slug"_q || k == u"short_name"_q) {
					entrySlug = normalizeUser(s);
				} else if (k == u"url"_q || k == u"primary_url"_q) {
					entryUrl = s;
				} else if (k == u"fallback_url"_q) {
					fallbackUrl = s;
				} else if (k == u"hosted_url"_q) {
					hostedUrl = s;
				} else if (k == u"route_mode"_q) {
					routeMode = s.toLower();
				} else if (k == u"pinned_ssl_sha256"_q
					|| k == u"ssl_pin_sha256"_q
					|| k == u"cert_sha256"_q) {
					if (pinnedSslSha256.isEmpty()) {
						pinnedSslSha256 = s;
					}
				} else if (k == u"bot_id"_q) {
					entryBotId = parsePositiveU64Str(s);
				} else if (k == u"id"_q) {
					entryDbId = parsePositiveU64Str(s);
				}
			} else if (v.type() == mtpc_jsonNumber) {
				if (k == u"bot_id"_q) {
					entryBotId = parsePositiveU64(v.c_jsonNumber().vvalue().v);
				} else if (k == u"id"_q) {
					entryDbId = parsePositiveU64(v.c_jsonNumber().vvalue().v);
				}
			} else if (v.type() == mtpc_jsonBool) {
				if (k == u"allow_insecure_ssl"_q) {
					hasAllowFlag = true;
					allowFlag = mtpIsTrue(v.c_jsonBool().vvalue());
				}
			}
		}
		return evaluateEntry(
			mapKey,
			entryDbId,
			entryBotId,
			entryUser,
			entrySlug,
			entryUrl,
			fallbackUrl,
			hostedUrl,
			routeMode,
			pinnedSslSha256,
			hasAllowFlag,
			allowFlag);
	};

	MiniAppRouteInfo result;
	auto bestPriority = 0;
	const auto acceptCandidate = [&](RouteCandidate &&candidate) {
		if (candidate.priority > bestPriority
			|| (candidate.priority == bestPriority
				&& candidate.priority > 0
				&& result.pinnedSslSha256.isEmpty()
				&& !candidate.info.pinnedSslSha256.isEmpty())) {
			bestPriority = candidate.priority;
			result = std::move(candidate.info);
		}
	};
	const auto acceptLegacyString = [&](
			const QString &mapKey,
			const QString &fallbackVal) {
		const auto normKey = normalizeUser(mapKey);
		const auto mapKeyTrimmed = mapKey.trimmed();
		auto priority = 0;
		if ((!targetIdStr.isEmpty() && normKey == targetIdStr)
			|| (!derivedDbIdStr.isEmpty() && normKey == derivedDbIdStr)
			|| (!targetUser.isEmpty() && normKey == targetUser)) {
			priority = 3;
		} else if (urlMatches(mapKeyTrimmed)) {
			priority = 2;
		}
		if (priority <= 0) {
			return;
		}
		MiniAppRouteInfo info;
		info.fallbackUrl = fallbackVal.trimmed();
		if (!info.fallbackUrl.isEmpty()) {
			info.routeMode = u"enterprise_first"_q;
		}
		acceptCandidate(RouteCandidate{ priority, std::move(info) });
	};

	getValue(u"fdb_miniapp_routes"_q, [&](const MTPJSONValue &value) {
		value.match([&](const MTPDjsonArray &arr) {
			for (const auto &entry : arr.vvalue().v) {
				if (entry.type() == mtpc_jsonObject) {
					if (auto found = extractFromMtpObject(
							entry.c_jsonObject(),
							QString())) {
						acceptCandidate(std::move(*found));
					}
				}
			}
		}, [&](const MTPDjsonObject &obj) {
			for (const auto &field : obj.vvalue().v) {
				const auto &d = field.data();
				const auto mapKey = qs(d.vkey());
				const auto &v = d.vvalue();
				if (v.type() == mtpc_jsonObject) {
					if (auto found = extractFromMtpObject(
							v.c_jsonObject(),
							mapKey)) {
						acceptCandidate(std::move(*found));
					}
				} else if (v.type() == mtpc_jsonString) {
					acceptLegacyString(mapKey, qs(v.c_jsonString().vvalue()));
				}
			}
		}, [&](const MTPDjsonString &str) {
			const auto raw = qs(str.vvalue()).trimmed();
			if (raw.isEmpty()) {
				return;
			}
			const auto doc = QJsonDocument::fromJson(raw.toUtf8());
			if (doc.isArray()) {
				for (const auto &item : doc.array()) {
					if (item.isObject()) {
						if (auto found = extractFromQJsonObject(
								item.toObject(),
								QString())) {
							acceptCandidate(std::move(*found));
						}
					}
				}
			} else if (doc.isObject()) {
				const auto root = doc.object();
				for (auto it = root.begin(); it != root.end(); ++it) {
					if (it.value().isObject()) {
						if (auto found = extractFromQJsonObject(
								it.value().toObject(),
								it.key())) {
							acceptCandidate(std::move(*found));
						}
					} else if (it.value().isString()) {
						acceptLegacyString(it.key(), it.value().toString());
					}
				}
			}
		}, [](const auto &) {
		});
	});
	return result;
}

AppConfig::DirectUploadConfig AppConfig::directUploadConfig() const {
	DirectUploadConfig cfg;
	cfg.enabled = get<bool>(u"fdb_direct_upload_enabled"_q, true);

	auto baseUrl = FdbConfig::NormalizeHttpsBaseUrl(
		get<QString>(u"fdb_direct_upload_base_url"_q, QString()));
	if (baseUrl.isEmpty()) {
		baseUrl = FdbConfig::NormalizeHttpsBaseUrl(
			get<QString>(u"fdb_media_cdn_base_url"_q, QString()));
	}
	if (baseUrl.isEmpty()) {
		baseUrl = FdbConfig::NormalizeHttpsBaseUrl(
			FdbConfig::DefaultPrimaryMediaCdnUrl());
	}
	cfg.baseUrl = std::move(baseUrl);

	const auto rawMinBytes = get<int64>(
		u"fdb_direct_upload_min_bytes"_q,
		int64(2 * 1024 * 1024));
	cfg.minBytes = (rawMinBytes > 0)
		? std::clamp<int64>(rawMinBytes, 64 * 1024, 64 * 1024 * 1024)
		: int64(2 * 1024 * 1024);

	const auto rawChunkBytes = get<int64>(
		u"fdb_direct_upload_chunk_bytes"_q,
		int64(4 * 1024 * 1024));
	cfg.chunkBytes = (rawChunkBytes > 0)
		? std::clamp<int64>(rawChunkBytes, 1024 * 1024, 16 * 1024 * 1024)
		: int64(4 * 1024 * 1024);

	const auto rawConcurrency = get<int>(
		u"fdb_direct_upload_concurrency"_q,
		4);
	cfg.concurrency = std::clamp(rawConcurrency, 1, 8);

	cfg.token = get<QString>(u"fdb_direct_upload_token"_q, QString()).trimmed();
	return cfg;
}

} // namespace Main
