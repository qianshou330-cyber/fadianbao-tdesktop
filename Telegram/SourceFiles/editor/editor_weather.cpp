/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/editor_weather.h"

#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/algorithm.h"
#include "base/weak_ptr.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/current_geo_location.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_app_config.h"
#include "main/main_session.h"

#include <QtCore/QDateTime>

namespace Editor {
namespace {

constexpr auto kCacheKeyScale = 1000;
constexpr auto kCacheHours = 3600;

struct WeatherCache {
	QString key;
	WeatherInfo value;
};

WeatherCache &Cache() {
	static auto result = WeatherCache();
	return result;
}

struct WeatherRequest : base::has_weak_ptr {
	QString key;
	QPointF point;
};

void RequestWeatherBot(
		not_null<Main::Session*> session,
		std::shared_ptr<WeatherRequest> state,
		Fn<void(WeatherInfo)> done,
		Fn<void()> fail) {
	if (fail) {
		fail();
	}
}

} // namespace

std::optional<WeatherInfo> CachedWeather() {
	auto &cache = Cache();
	return cache.key.isEmpty()
		? std::nullopt
		: std::make_optional(cache.value);
}

bool WeatherInCelsius() {
	const auto saved = Core::App().settings().weatherInCelsius();
	return saved.value_or(!ranges::contains(
		std::array{ u"US"_q, u"BS"_q, u"KY"_q, u"LR"_q, u"BZ"_q },
		Platform::SystemCountry().toUpper()));
}

QString WeatherTemperatureText(float64 celsius) {
	const auto format = [](float64 value) {
		return QString::number(int(base::SafeRound(value)));
	};
	return WeatherInCelsius()
		? format(celsius) + QChar(0xb0) + QChar('C')
		: format(celsius * 9. / 5. + 32) + QChar(0xb0) + QChar('F');
}

QColor WeatherTextColor(QColor background) {
	const auto luminance = (0.2126 * background.redF())
		+ (0.7152 * background.greenF())
		+ (0.0722 * background.blueF());
	return (luminance > 0.705) ? QColor(0, 0, 0) : QColor(255, 255, 255);
}

void FetchWeather(
		not_null<Main::Session*> session,
		QPointF point,
		Fn<void(WeatherInfo)> done,
		Fn<void()> fail) {
	const auto hours = int(QDateTime::currentSecsSinceEpoch() / kCacheHours);
	const auto key = u"%1:%2at%3"_q
		.arg(int(base::SafeRound(point.x() * kCacheKeyScale)))
		.arg(int(base::SafeRound(point.y() * kCacheKeyScale)))
		.arg(hours);
	auto &cache = Cache();
	if (cache.key == key) {
		done(cache.value);
		return;
	}
	const auto state = std::make_shared<WeatherRequest>(
		WeatherRequest{ .key = key, .point = point });
	RequestWeatherBot(
		session,
		std::move(state),
		std::move(done),
		std::move(fail));
}

void FetchWeatherForCurrentLocation(
		not_null<Main::Session*> session,
		Fn<void(WeatherInfo)> done,
		Fn<void()> fail) {
	Core::ResolveCurrentGeoLocation(crl::guard(
		session,
		[=](Core::GeoLocation location) {
			if (!location) {
				fail();
				return;
			}
			FetchWeather(session, location.point, done, fail);
		}));
}

} // namespace Editor
