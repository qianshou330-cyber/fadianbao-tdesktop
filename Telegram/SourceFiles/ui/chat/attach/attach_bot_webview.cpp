/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/chat/attach/attach_bot_webview.h"

#include "base/platform/base_platform_info.h"
#include "base/debug_log.h"
#include "base/invoke_queued.h"
#include "base/qt_signal_producer.h"
#include "base/random.h"
#include "core/fdb_diagnostics.h"
#include "core/file_utilities.h"
#include "core/shortcuts.h"
#include "lang/lang_keys.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_bot_downloads.h"
#include "ui/chat/attach/attach_bot_webview_linux_shell.h"
#include "ui/effects/radial_animation.h"
#include "ui/effects/ripple_animation.h"
#include "ui/layers/box_content.h"
#include "ui/layers/standalone_layer_stack.h"
#include "ui/platform/ui_platform_utility.h"
#include "ui/style/style_core_palette.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/separate_panel.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/integration.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/round_rect.h"
#include "ui/ui_utility.h"
#include "webview/webview_dialog.h"
#include "webview/webview_embed.h"
#include "webview/webview_interface.h"

#include "styles/style_chat.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_payments.h"

#include <QtCore/QBuffer>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtCore/QtMath>
#include <QtGui/QGuiApplication>
#include <QtGui/QClipboard>
#include <QtGui/QEnterEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainterPath>
#include <QtGui/QWindow>
#include <QtGui/QScreen>
#include <QtWidgets/QToolTip>

#include <algorithm>
#include <cmath>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif // Q_OS_WIN

namespace Ui::BotWebView {

namespace {

constexpr auto kClipboardReadTimeout = crl::time(10000);
constexpr auto kOpenLinkTimeout = crl::time(3000);
constexpr auto kProgressDuration = crl::time(200);
constexpr auto kProgressOpacity = 0.3;
constexpr auto kLightnessThreshold = 128;
constexpr auto kLightnessDelta = 32;
constexpr auto kExternalShellButtonIconSize = 20;
constexpr auto kMaxNativeMessageBytes = 64 * 1024 * 1024;
constexpr auto kExternalMessageType = "tdesktop_external_bot_webapp";
constexpr auto kEnterpriseFailoverTimeout = crl::time(3500);

enum class NativeMessageSource {
	LegacyWebApp,
	ExternalWebApp,
	ExternalShell,
};

struct NativeMessage {
	NativeMessageSource source = NativeMessageSource::LegacyWebApp;
	QString origin;
	QString command;
	QJsonObject arguments;
};

[[nodiscard]] bool IsWidgetOrChildForeground(const QWidget *widget) {
#ifdef Q_OS_WIN
	if (!widget) {
		return false;
	}
	const auto handle = widget->internalWinId();
	if (!handle) {
		return false;
	}
	const auto fg = ::GetForegroundWindow();
	if (!fg) {
		return false;
	}
	const auto target = reinterpret_cast<HWND>(handle);
	if (fg == target) {
		return true;
	}
	if (::GetAncestor(fg, GA_ROOT) == target) {
		return true;
	}
	if (::GetAncestor(fg, GA_ROOTOWNER) == target) {
		return true;
	}
	return false;
#else // Q_OS_WIN
	(void)widget;
	return false;
#endif // !Q_OS_WIN
}

[[nodiscard]] QString GenerateExternalShellToken() {
	auto bytes = QByteArray();
	bytes.resize(32);
	base::RandomFill(bytes.data(), bytes.size());
	return QString::fromLatin1(bytes.toHex());
}

[[nodiscard]] QString ExternalShellTopUrl() {
	return u"https://web.telegram.org:443/blank.html"_q;
}

// Loaded locally with ExternalShellTopUrl() as the base URI, so that
// the shell document gets the web.telegram.org origin (required by
// Mini Apps frame-ancestors) without any network requests, that may
// fail in case web.telegram.org is not accessible from the network.
[[nodiscard]] QString ExternalShellTopHtml() {
	return u"<!DOCTYPE html><html><head></head><body></body></html>"_q;
}

void NavigateToExternalShellTop(not_null<Webview::Window*> window) {
	window->loadHtml(ExternalShellTopHtml(), ExternalShellTopUrl());
}

[[nodiscard]] TextWithEntities WebviewErrorText(
		const QString &text,
		const Webview::Available &information) {
	Expects(information.error != Webview::Available::Error::None);

	return TextWithEntities{ text }.append("\n\n").append(
		ErrorText(information));
}

[[nodiscard]] bool IsExternalShellOrigin(const QString &origin) {
	const auto url = QUrl(origin);
	return url.isValid()
		&& url.scheme() == u"https"_q
		&& url.host() == u"web.telegram.org"_q
		&& url.port(443) == 443
		&& url.userInfo().isEmpty()
		&& url.path().isEmpty()
		&& url.query().isEmpty()
		&& url.fragment().isEmpty();
}

[[nodiscard]] int EffectivePort(const QUrl &url) {
	const auto explicitPort = url.port(-1);
	if (explicitPort >= 0) {
		return explicitPort;
	}
	const auto scheme = url.scheme().toLower();
	if (scheme == u"http"_q) {
		return 80;
	} else if (scheme == u"https"_q) {
		return 443;
	}
	return -1;
}

[[nodiscard]] bool IsHttpUrl(const QString &url) {
	const auto trimmed = url.trimmed();
	if (trimmed.isEmpty()) {
		return false;
	}
	const auto parsed = QUrl(trimmed);
	if (!parsed.isValid()) {
		return false;
	}
	const auto scheme = parsed.scheme().toLower();
	return (scheme == u"https"_q || scheme == u"http"_q);
}

[[nodiscard]] QString DecodeParamKeyFixedPoint(const QString &rawKey) {
	auto current = rawKey;
	for (auto pass = 0; pass < 4; ++pass) {
		auto next = QUrl::fromPercentEncoding(current.toUtf8());
		if (next == current) {
			break;
		}
		current = std::move(next);
	}
	return current;
}

[[nodiscard]] bool IsSensitiveWebAppParamKey(const QString &key) {
	auto lower = DecodeParamKeyFixedPoint(key).trimmed().toLower();
	while (lower.startsWith(QLatin1Char('?'))) {
		lower.remove(0, 1);
		lower = lower.trimmed();
	}
	if (lower.isEmpty()) {
		return false;
	}
	if (lower.startsWith(u"tgwebauth"_q)) {
		return true;
	}
	return (lower == u"tgwebappdata"_q)
		|| (lower == u"tgwebappplatform"_q)
		|| (lower == u"tgwebappversion"_q)
		|| (lower == u"tgwebappthemeparams"_q)
		|| (lower == u"initdata"_q)
		|| (lower == u"init_data"_q)
		|| (lower == u"token"_q)
		|| (lower == u"access_token"_q)
		|| (lower == u"refresh_token"_q)
		|| (lower == u"auth_token"_q)
		|| (lower == u"id_token"_q)
		|| (lower == u"session_token"_q)
		|| (lower == u"autologin_token"_q)
		|| (lower == u"bot_token"_q)
		|| (lower == u"sig"_q)
		|| (lower == u"signature"_q)
		|| (lower == u"signature_b64"_q);
}

[[nodiscard]] QString SanitizeExternalBrowserUrl(const QString &rawUrl) {
	const auto trimmed = rawUrl.trimmed();
	auto url = QUrl(trimmed);
	if (!url.isValid()) {
		return trimmed;
	}
	const auto filterParams = [](const QString &rawParams) {
		auto stripped = rawParams;
		while (stripped.startsWith(QLatin1Char('?'))) {
			stripped.remove(0, 1);
		}
		auto cleanParts = QStringList();
		for (const auto &part : stripped.split(
				QLatin1Char('&'),
				Qt::SkipEmptyParts)) {
			const auto eq = part.indexOf(QLatin1Char('='));
			const auto key = (eq >= 0) ? part.left(eq) : part;
			if (!IsSensitiveWebAppParamKey(key)) {
				cleanParts.push_back(part);
			}
		}
		return cleanParts.join(QLatin1Char('&'));
	};
	if (url.hasQuery()) {
		const auto cleanQuery = filterParams(url.query(QUrl::FullyEncoded));
		if (cleanQuery.isEmpty()) {
			url.setQuery(QString());
		} else {
			url.setQuery(cleanQuery, QUrl::TolerantMode);
		}
	}
	if (url.hasFragment()) {
		const auto fragment = url.fragment(QUrl::FullyEncoded);
		const auto segments = fragment.split(
			QLatin1Char('#'),
			Qt::KeepEmptyParts);
		auto cleanSegments = QStringList();
		cleanSegments.reserve(segments.size());
		for (const auto &segment : segments) {
			const auto qPos = segment.indexOf(QLatin1Char('?'));
			auto rebuilt = QString();
			if (qPos >= 0) {
				auto routePart = segment.left(qPos);
				if (routePart.contains(QLatin1Char('='))) {
					routePart = filterParams(routePart);
				}
				const auto cleanParams = filterParams(segment.mid(qPos + 1));
				rebuilt = cleanParams.isEmpty()
					? routePart
					: (routePart + QLatin1Char('?') + cleanParams);
			} else if (segment.contains(QLatin1Char('='))) {
				rebuilt = filterParams(segment);
			} else {
				rebuilt = segment;
			}
			if (!rebuilt.isEmpty()) {
				cleanSegments.push_back(std::move(rebuilt));
			}
		}
		const auto rebuiltFragment = cleanSegments.join(QLatin1Char('#'));
		if (rebuiltFragment.isEmpty()) {
			url.setFragment(QString());
		} else {
			url.setFragment(rebuiltFragment, QUrl::TolerantMode);
		}
	}
	return url.toString();
}

[[nodiscard]] QString OriginFromUrl(const QString &url) {
	const auto parsed = QUrl(url);
	if (!parsed.isValid()) {
		return {};
	}
	const auto scheme = parsed.scheme().toLower();
	auto host = parsed.host().toLower();
	const auto port = EffectivePort(parsed);
	if (scheme.isEmpty() || host.isEmpty() || port < 0) {
		return {};
	}
	if (host.contains(':') && !host.startsWith('[')) {
		host = u"["_q + host + u"]"_q;
	}
	return u"%1://%2:%3"_q.arg(scheme, host, QString::number(port));
}

[[nodiscard]] bool OriginsMatch(const QString &a, const QString &b) {
	if (a.isEmpty() || b.isEmpty()) {
		return false;
	}
	const auto normalizedA = OriginFromUrl(a);
	const auto normalizedB = OriginFromUrl(b);
	return !normalizedA.isEmpty()
		&& !normalizedB.isEmpty()
		&& normalizedA == normalizedB;
}

[[nodiscard]] QByteArray OriginCheckScript(const QString &origin) {
	auto url = QUrl(origin);
	if ((url.scheme() == u"https"_q && url.port() == 443)
		|| (url.scheme() == u"http"_q && url.port() == 80)) {
		url.setPort(-1);
	}
	const auto encoded = QJsonDocument(QJsonArray{
		QString::fromLatin1(url.toEncoded()),
	}).toJson(QJsonDocument::Compact);
	return "this.location.origin === " + encoded + "[0]";
}

[[nodiscard]] RectPart ParsePosition(const QString &position) {
	if (position == u"left"_q) {
		return RectPart::Left;
	} else if (position == u"top"_q) {
		return RectPart::Top;
	} else if (position == u"right"_q) {
		return RectPart::Right;
	} else if (position == u"bottom"_q) {
		return RectPart::Bottom;
	}
	return RectPart::Left;
}

[[nodiscard]] bool IsNoArgumentsSentinel(const QString &string) {
	return string.isEmpty() || string == u"\"\""_q;
}

[[nodiscard]] bool CanParseArguments(QJsonValue value) {
	if (value.isObject()) {
		return true;
	} else if (!value.isString()) {
		return false;
	} else if (IsNoArgumentsSentinel(value.toString())) {
		return true;
	}
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(
		value.toString().toUtf8(),
		&error);
	return (error.error == QJsonParseError::NoError) && document.isObject();
}

[[nodiscard]] QJsonObject ParseArguments(QJsonValue value) {
	if (value.isObject()) {
		return value.toObject();
	} else if (!value.isString()) {
		return {};
	}
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(
		value.toString().toUtf8(),
		&error);
	return (error.error == QJsonParseError::NoError && document.isObject())
		? document.object()
		: QJsonObject();
}

[[nodiscard]] bool IsShellNamespaceCommand(const QString &command) {
	return command.startsWith(u"shell_"_q)
		|| command.startsWith(u"tdesktop_shell_"_q);
}

[[nodiscard]] QString SafeCommandForLog(const QString &command) {
	if (command.isEmpty() || command.size() > 80) {
		return {};
	}
	if (!command.startsWith(u"web_app_"_q)
		&& !command.startsWith(u"shell_"_q)
		&& !command.startsWith(u"tdesktop_shell_"_q)
		&& command != u"share_score"_q) {
		return {};
	}
	const auto safe = std::all_of(
		command.begin(),
		command.end(),
		[](QChar ch) {
			return ch.isLetterOrNumber() || ch == QChar('_');
		});
	return safe ? command : QString();
}

void LogNativeMessageRejected(
		const QString &reason,
		quint64 bytes,
		const QString &command = QString()) {
	const auto safeCommand = SafeCommandForLog(command);
	if (safeCommand.isEmpty()) {
		LOG(("BotWebView Error: Native message rejected: %1 (%2 bytes)."
			).arg(reason, QString::number(bytes)));
	} else {
		LOG(("BotWebView Error: Native message rejected: %1 "
			"(%2 bytes, command: %3)."
			).arg(reason, QString::number(bytes), safeCommand));
	}
}

[[nodiscard]] std::optional<NativeMessage> ParseNativeMessage(
		const QByteArray &bytes,
		const QString &sourceUrl,
		bool externalShell,
		const QString &shellToken) {
	const auto byteCount = quint64(bytes.size());
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(bytes, &error);
	if (error.error != QJsonParseError::NoError) {
		LogNativeMessageRejected(u"invalid json"_q, byteCount);
		return std::nullopt;
	}
	if (externalShell) {
		if (!document.isObject()) {
			LogNativeMessageRejected(
				u"external payload is not an object"_q,
				byteCount);
			return std::nullopt;
		}
		const auto object = document.object();
		const auto command = object.value(u"eventType"_q).toString();
		const auto reject = [&](const QString &reason) {
			LogNativeMessageRejected(reason, byteCount, command);
			return std::optional<NativeMessage>();
		};
		if (!IsExternalShellOrigin(OriginFromUrl(sourceUrl))) {
			return reject(u"bad external sender"_q);
		}
		if (object.value(u"type"_q).toString()
			!= QString::fromLatin1(kExternalMessageType)) {
			return reject(u"bad external type"_q);
		}
		const auto sourceText = object.value(u"source"_q).toString();
		auto source = NativeMessageSource::ExternalWebApp;
		if (sourceText == u"webapp"_q) {
			source = NativeMessageSource::ExternalWebApp;
		} else if (sourceText == u"shell"_q) {
			source = NativeMessageSource::ExternalShell;
		} else {
			return reject(u"bad external source"_q);
		}
		const auto token = object.value(u"token"_q);
		if (!token.isString()
			|| shellToken.isEmpty()
			|| token.toString() != shellToken) {
			return reject(u"bad external token"_q);
		}
		const auto origin = object.value(u"origin"_q);
		if (source == NativeMessageSource::ExternalShell) {
			if (!origin.isString()
				|| !IsExternalShellOrigin(origin.toString())) {
				return reject(u"bad shell origin"_q);
			}
		} else if (!origin.isString()
			|| OriginFromUrl(origin.toString()).isEmpty()) {
			return reject(u"bad webapp origin"_q);
		}
		if (!object.value(u"eventType"_q).isString() || command.isEmpty()) {
			return reject(u"bad command"_q);
		}
		const auto data = object.value(u"eventData"_q);
		if (!CanParseArguments(data)) {
			return reject(u"bad arguments"_q);
		}
		const auto arguments = ParseArguments(data);
		const auto shellCommand = IsShellNamespaceCommand(command);
		if (source == NativeMessageSource::ExternalShell) {
			if (!shellCommand) {
				return reject(u"non-shell command from shell"_q);
			}
		} else if (shellCommand) {
			return reject(u"shell command from webapp"_q);
		}
		return NativeMessage{
			.source = source,
			.origin = (source == NativeMessageSource::ExternalWebApp)
				? OriginFromUrl(origin.toString())
				: QString(),
			.command = command,
			.arguments = arguments,
		};
	}
	if (!document.isArray()) {
		LogNativeMessageRejected(
			u"legacy payload is not an array"_q,
			byteCount);
		return std::nullopt;
	}
	const auto list = document.array();
	const auto command = list.at(0).toString();
	const auto reject = [&](const QString &reason) {
		LogNativeMessageRejected(reason, byteCount, command);
		return std::optional<NativeMessage>();
	};
	if (!list.at(0).isString() || command.isEmpty()) {
		return reject(u"bad command"_q);
	} else if (IsShellNamespaceCommand(command)) {
		return reject(u"shell command from legacy"_q);
	}
	auto arguments = QJsonObject();
	if (list.size() > 1) {
		const auto value = list.at(1);
		if (!value.isNull()
			&& !value.isUndefined()
			&& !CanParseArguments(value)) {
			return reject(u"bad arguments"_q);
		}
		arguments = ParseArguments(value);
	}
	return NativeMessage{
		.source = NativeMessageSource::LegacyWebApp,
		.origin = OriginFromUrl(sourceUrl),
		.command = command,
		.arguments = arguments,
	};
}

[[nodiscard]] bool UseExternalBotWebApps() {
	return ::Platform::IsWayland();
}

[[nodiscard]] QString MiniAppWindowTitle(const QString &title) {
	return tr::lng_credits_box_history_entry_miniapp(tr::now)
		+ u": "_q
		+ title;
}

[[nodiscard]] QColor ResolveExternalShellThemeColor(QColor color) {
	return (color.alpha() == 255) ? color : st::windowBg->c;
}

[[nodiscard]] QJsonObject ThemeChangedPayload(
		const Webview::ThemeParams &params) {
	const auto parsed = QJsonDocument::fromJson(params.json);
	return { { u"theme_params"_q, parsed.object() } };
}

[[nodiscard]] Platform::ForeignParent CompatibleForeignParent(
		Platform::ForeignParent parent) {
	switch (parent.type) {
	case Platform::ForeignParent::Type::None:
		return {};
	case Platform::ForeignParent::Type::X11:
		return ::Platform::IsX11() ? parent : Platform::ForeignParent();
	case Platform::ForeignParent::Type::Wayland:
		return ::Platform::IsWayland() ? parent : Platform::ForeignParent();
	}
	return {};
}

enum class SharedPanelMenuAction {
	None,
	Minimize,
	Settings,
	OpenBot,
	Reload,
	OpenInBrowser,
	ShareGame,
	Terms,
	Privacy,
	Report,
	RemoveFromMenu,
	RemoveFromMainMenu,
	DownloadOpen,
	DownloadRetry,
	DownloadCancel,
};

struct SharedPanelMenuItem {
	QString id;
	QString text;
	QString subtitle;
	QString actionLabel;
	QString iconKey;
	const style::icon *icon = nullptr;
	bool isSeparator = false;
	bool isAttention = false;
	std::vector<SharedPanelMenuItem> children;
};

struct SharedPanelMenuBuildArgs {
	const std::vector<DownloadsEntry> *downloads = nullptr;
	bool hasSettings = false;
	bool hasOpenInBrowser = false;
	MenuButtons buttons = {};
};

struct SharedPanelMenuDispatchArgs {
	Fn<void()> minimize;
	Fn<void()> settings;
	Fn<void()> reload;
	Fn<void()> openInBrowser;
	Fn<void()> terms;
	Fn<void()> privacy;
	Fn<void(MenuButton)> menuButton;
	Fn<void(uint32, DownloadsAction)> download;
};

[[nodiscard]] QString SharedPanelMenuActionId(SharedPanelMenuAction action) {
	switch (action) {
	case SharedPanelMenuAction::Minimize:
		return u"minimize"_q;
	case SharedPanelMenuAction::Settings:
		return u"settings"_q;
	case SharedPanelMenuAction::OpenBot:
		return u"open_bot"_q;
	case SharedPanelMenuAction::Reload:
		return u"reload"_q;
	case SharedPanelMenuAction::OpenInBrowser:
		return u"open_in_browser"_q;
	case SharedPanelMenuAction::ShareGame:
		return u"share_game"_q;
	case SharedPanelMenuAction::Terms:
		return u"terms"_q;
	case SharedPanelMenuAction::Privacy:
		return u"privacy"_q;
	case SharedPanelMenuAction::Report:
		return u"report"_q;
	case SharedPanelMenuAction::RemoveFromMenu:
		return u"remove_from_menu"_q;
	case SharedPanelMenuAction::RemoveFromMainMenu:
		return u"remove_from_main_menu"_q;
	case SharedPanelMenuAction::None:
	case SharedPanelMenuAction::DownloadOpen:
	case SharedPanelMenuAction::DownloadRetry:
	case SharedPanelMenuAction::DownloadCancel:
		break;
	}
	return QString();
}

[[nodiscard]] QString DownloadPanelMenuActionId(
		uint32 id,
		DownloadsAction action) {
	auto type = QString();
	switch (action) {
	case DownloadsAction::Open:
		type = u"open"_q;
		break;
	case DownloadsAction::Retry:
		type = u"retry"_q;
		break;
	case DownloadsAction::Cancel:
		type = u"cancel"_q;
		break;
	}
	return u"download:%1:%2"_q.arg(id).arg(type);
}

[[nodiscard]] SharedPanelMenuAction ParseSharedPanelMenuActionType(
		const QString &type) {
	if (type == u"open"_q) {
		return SharedPanelMenuAction::DownloadOpen;
	} else if (type == u"retry"_q) {
		return SharedPanelMenuAction::DownloadRetry;
	} else if (type == u"cancel"_q) {
		return SharedPanelMenuAction::DownloadCancel;
	}
	return SharedPanelMenuAction::None;
}

struct ParsedSharedPanelMenuAction {
	SharedPanelMenuAction action = SharedPanelMenuAction::None;
	uint32 downloadId = 0;
};

[[nodiscard]] ParsedSharedPanelMenuAction ParseSharedPanelMenuAction(
		const QString &id) {
	if (id == u"minimize"_q) {
		return { SharedPanelMenuAction::Minimize };
	} else if (id == u"settings"_q) {
		return { SharedPanelMenuAction::Settings };
	} else if (id == u"open_bot"_q) {
		return { SharedPanelMenuAction::OpenBot };
	} else if (id == u"reload"_q) {
		return { SharedPanelMenuAction::Reload };
	} else if (id == u"open_in_browser"_q) {
		return { SharedPanelMenuAction::OpenInBrowser };
	} else if (id == u"share_game"_q) {
		return { SharedPanelMenuAction::ShareGame };
	} else if (id == u"terms"_q) {
		return { SharedPanelMenuAction::Terms };
	} else if (id == u"privacy"_q) {
		return { SharedPanelMenuAction::Privacy };
	} else if (id == u"report"_q) {
		return { SharedPanelMenuAction::Report };
	} else if (id == u"remove_from_menu"_q) {
		return { SharedPanelMenuAction::RemoveFromMenu };
	} else if (id == u"remove_from_main_menu"_q) {
		return { SharedPanelMenuAction::RemoveFromMainMenu };
	} else if (id.startsWith(u"download:"_q)) {
		const auto parts = id.split(u':');
		const auto downloadId = (parts.size() == 3)
			? parts[1].toUInt()
			: 0;
		return {
			.action = (parts.size() == 3)
				? ParseSharedPanelMenuActionType(parts[2])
				: SharedPanelMenuAction::None,
			.downloadId = downloadId,
		};
	}
	return {};
}

void DispatchSharedPanelMenuAction(
		const QString &id,
		const SharedPanelMenuDispatchArgs &dispatch) {
	const auto parsed = ParseSharedPanelMenuAction(id);
	switch (parsed.action) {
	case SharedPanelMenuAction::Minimize:
		if (dispatch.minimize) {
			dispatch.minimize();
		}
		break;
	case SharedPanelMenuAction::Settings:
		if (dispatch.settings) {
			dispatch.settings();
		}
		break;
	case SharedPanelMenuAction::OpenBot:
		if (dispatch.menuButton) {
			dispatch.menuButton(MenuButton::OpenBot);
		}
		break;
	case SharedPanelMenuAction::Reload:
		if (dispatch.reload) {
			dispatch.reload();
		}
		break;
	case SharedPanelMenuAction::OpenInBrowser:
		if (dispatch.openInBrowser) {
			dispatch.openInBrowser();
		}
		break;
	case SharedPanelMenuAction::ShareGame:
		if (dispatch.menuButton) {
			dispatch.menuButton(MenuButton::ShareGame);
		}
		break;
	case SharedPanelMenuAction::Terms:
		if (dispatch.terms) {
			dispatch.terms();
		}
		break;
	case SharedPanelMenuAction::Privacy:
		if (dispatch.privacy) {
			dispatch.privacy();
		}
		break;
	case SharedPanelMenuAction::Report:
		if (dispatch.menuButton) {
			dispatch.menuButton(MenuButton::Report);
		}
		break;
	case SharedPanelMenuAction::RemoveFromMenu:
		if (dispatch.menuButton) {
			dispatch.menuButton(MenuButton::RemoveFromMenu);
		}
		break;
	case SharedPanelMenuAction::RemoveFromMainMenu:
		if (dispatch.menuButton) {
			dispatch.menuButton(MenuButton::RemoveFromMainMenu);
		}
		break;
	case SharedPanelMenuAction::DownloadOpen:
		if (dispatch.download) {
			dispatch.download(parsed.downloadId, DownloadsAction::Open);
		}
		break;
	case SharedPanelMenuAction::DownloadRetry:
		if (dispatch.download) {
			dispatch.download(parsed.downloadId, DownloadsAction::Retry);
		}
		break;
	case SharedPanelMenuAction::DownloadCancel:
		if (dispatch.download) {
			dispatch.download(parsed.downloadId, DownloadsAction::Cancel);
		}
		break;
	case SharedPanelMenuAction::None:
		break;
	}
}

[[nodiscard]] SharedPanelMenuItem BuildDownloadPanelMenuItem(
		const DownloadsEntry &entry) {
	auto item = SharedPanelMenuItem();
	item.text = entry.path.section(u'/', -1);
	if (item.text.isEmpty()) {
		item.text = entry.path;
	}
	if (item.text.isEmpty()) {
		item.text = entry.url;
	}
	if (entry.total && (entry.total == entry.ready)) {
		item.id = DownloadPanelMenuActionId(entry.id, DownloadsAction::Open);
		item.subtitle = FormatSizeText(entry.total);
	} else if (entry.loading) {
		item.id = DownloadPanelMenuActionId(entry.id, DownloadsAction::Cancel);
		item.subtitle = entry.total
			? FormatProgressText(entry.ready, entry.total)
			: tr::lng_bot_download_starting(tr::now);
		item.actionLabel = tr::lng_cancel(tr::now);
	} else {
		item.id = DownloadPanelMenuActionId(entry.id, DownloadsAction::Retry);
		item.subtitle = tr::lng_bot_download_failed(
			tr::now,
			lt_retry,
			tr::lng_bot_download_retry(tr::now));
		item.actionLabel = tr::lng_bot_download_retry(tr::now);
	}
	return item;
}

[[nodiscard]] std::vector<SharedPanelMenuItem> BuildSharedPanelMenuItems(
		const SharedPanelMenuBuildArgs &args) {
	auto result = std::vector<SharedPanelMenuItem>();
	if (args.downloads && !args.downloads->empty()) {
		auto children = std::vector<SharedPanelMenuItem>();
		children.reserve(args.downloads->size());
		for (const auto &entry : *args.downloads | ranges::views::reverse) {
			children.push_back(BuildDownloadPanelMenuItem(entry));
		}
		result.push_back({
			.id = u"downloads"_q,
			.text = tr::lng_downloads_section(tr::now),
			.iconKey = u"downloads"_q,
			.icon = &st::menuIconDownload,
			.children = std::move(children),
		});
		result.push_back({
			.isSeparator = true,
		});
	}
	result.push_back({
		.id = SharedPanelMenuActionId(SharedPanelMenuAction::Minimize),
		.text = u"最小化为悬浮球"_q,
		.iconKey = u"minimize"_q,
		.icon = &st::menuIconPin,
	});
	if (args.hasSettings) {
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::Settings),
			.text = tr::lng_bot_settings(tr::now),
			.iconKey = u"settings"_q,
			.icon = &st::menuIconSettings,
		});
	}
	if (args.buttons & MenuButton::OpenBot) {
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::OpenBot),
			.text = tr::lng_bot_open(tr::now),
			.iconKey = u"open_bot"_q,
			.icon = &st::menuIconLeave,
		});
	}
	result.push_back({
		.id = SharedPanelMenuActionId(SharedPanelMenuAction::Reload),
		.text = tr::lng_bot_reload_page(tr::now),
		.iconKey = u"reload"_q,
		.icon = &st::menuIconRestore,
	});
	if (args.hasOpenInBrowser) {
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::OpenInBrowser),
			.text = u"在浏览器中打开"_q,
			.iconKey = u"open_in_browser"_q,
			.icon = &st::menuIconLink,
		});
	}
	if (args.buttons & MenuButton::ShareGame) {
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::ShareGame),
			.text = tr::lng_iv_share(tr::now),
			.iconKey = u"share_game"_q,
			.icon = &st::menuIconShare,
		});
	} else {
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::Terms),
			.text = tr::lng_bot_terms(tr::now),
			.iconKey = u"terms"_q,
			.icon = &st::menuIconGroupLog,
		});
		result.push_back({
			.id = SharedPanelMenuActionId(SharedPanelMenuAction::Privacy),
			.text = tr::lng_bot_privacy(tr::now),
			.iconKey = u"privacy"_q,
			.icon = &st::menuIconAntispam,
		});
		if (args.buttons & MenuButton::Report) {
			result.push_back({
				.id = SharedPanelMenuActionId(SharedPanelMenuAction::Report),
				.text = tr::lng_profile_report(tr::now),
				.iconKey = u"report"_q,
				.icon = &st::menuIconReport,
			});
		}
	}
	if (args.buttons & MenuButton::RemoveFromMainMenu) {
		result.push_back({
			.id = SharedPanelMenuActionId(
				SharedPanelMenuAction::RemoveFromMainMenu),
			.text = tr::lng_bot_remove_from_side_menu(tr::now),
			.iconKey = u"remove"_q,
			.icon = &st::menuIconDeleteAttention,
			.isAttention = true,
		});
	} else if (args.buttons & MenuButton::RemoveFromMenu) {
		result.push_back({
			.id = SharedPanelMenuActionId(
				SharedPanelMenuAction::RemoveFromMenu),
			.text = tr::lng_bot_remove_from_menu(tr::now),
			.iconKey = u"remove"_q,
			.icon = &st::menuIconDeleteAttention,
			.isAttention = true,
		});
	}
	return result;
}

void FillNativeSharedPanelMenu(
		const Ui::Menu::MenuCallback &callback,
		const std::vector<SharedPanelMenuItem> &items,
		Fn<rpl::producer<std::vector<DownloadsEntry>>()> makeDownloads,
		const SharedPanelMenuDispatchArgs &dispatch) {
	for (const auto &item : items) {
		if (item.isSeparator) {
			callback({
				.separatorSt = &st::expandedMenuSeparator,
				.isSeparator = true,
			});
		} else if (!item.children.empty()) {
			callback(Ui::Menu::MenuCallback::Args{
				.text = item.text,
				.icon = item.icon,
				.fillSubmenu = FillAttachBotDownloadsSubmenu(
					makeDownloads(),
					[download = dispatch.download](
							uint32 id,
							DownloadsAction type) {
						if (download) {
							download(id, type);
						}
					}),
			});
		} else {
			callback(Ui::Menu::MenuCallback::Args{
				.text = item.text,
				.handler = [=] {
					DispatchSharedPanelMenuAction(item.id, dispatch);
				},
				.icon = item.icon,
				.isAttention = item.isAttention,
			});
		}
	}
}

// WebKit maps CSS pixels to the screen by itself, so rasterize above any
// screen density (Qt floors it on X11) and let it downscale.
[[nodiscard]] int ExternalShellAssetRatio() {
	return std::min(
		style::DevicePixelRatio() + 1,
		style::kScaleMax / 100);
}

[[nodiscard]] QString PngDataUrl(const QImage &image) {
	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "PNG");
	return u"data:image/png;base64,"_q + QString::fromLatin1(bytes.toBase64());
}

[[nodiscard]] QJsonObject SerializeRasterAsset(
		const QImage &image,
		QSize size,
		QString alt = QString()) {
	auto result = QJsonObject{
		{ u"url"_q, PngDataUrl(image) },
		{ u"width"_q, size.width() },
		{ u"height"_q, size.height() },
	};
	if (!alt.isEmpty()) {
		result.insert(u"alt"_q, alt);
	}
	return result;
}

[[nodiscard]] QJsonObject SerializeStyleIconAsset(
		const style::icon &icon,
		const style::color &color) {
	const auto ratio = ExternalShellAssetRatio();
	const auto image = icon.instance(
		color->c,
		ratio * 100,
		true);
	return SerializeRasterAsset(image, image.size() / ratio);
}

[[nodiscard]] QJsonObject SerializeVerifiedBadgeAsset() {
	const auto ratio = ExternalShellAssetRatio();
	const auto scale = ratio * 100;
	const auto star = st::infoVerifiedStar.instance(
		st::profileVerifiedCheckBg->c,
		scale,
		true);
	const auto check = st::infoPeerBadge.verifiedCheck.instance(
		st::profileVerifiedCheckFg->c,
		scale,
		true);
	const auto line = LinuxShell::Unscaled(st::lineWidth) * ratio;
	auto image = QImage(
		star.size() + QSize(0, line),
		QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		p.drawImage(line, 0, star);
		p.drawImage(line, 0, check);
	}
	return SerializeRasterAsset(
		image,
		image.size() / ratio,
		tr::lng_sr_verified_badge(tr::now));
}

void CollectSharedPanelMenuIcons(
		const std::vector<SharedPanelMenuItem> &items,
		QJsonObject &result) {
	for (const auto &item : items) {
		if (!item.iconKey.isEmpty()
			&& item.icon
			&& !result.contains(item.iconKey)) {
			result.insert(
				item.iconKey,
				SerializeStyleIconAsset(*item.icon, st::menuIconColor));
		}
		if (!item.children.empty()) {
			CollectSharedPanelMenuIcons(item.children, result);
		}
	}
}

[[nodiscard]] QJsonObject SerializeSharedPanelMenuItem(
		const SharedPanelMenuItem &item) {
	if (item.isSeparator) {
		return { { u"separator"_q, true } };
	}
	auto result = QJsonObject{
		{ u"id"_q, item.id },
		{ u"text"_q, item.text },
		{ u"attention"_q, item.isAttention },
	};
	if (!item.subtitle.isEmpty()) {
		result.insert(u"subtitle"_q, item.subtitle);
	}
	if (!item.actionLabel.isEmpty()) {
		result.insert(u"actionLabel"_q, item.actionLabel);
	}
	if (!item.iconKey.isEmpty()) {
		result.insert(u"icon"_q, item.iconKey);
	}
	if (!item.children.empty()) {
		auto children = QJsonArray();
		for (const auto &child : item.children) {
			children.push_back(SerializeSharedPanelMenuItem(child));
		}
		result.insert(u"children"_q, children);
	}
	return result;
}

[[nodiscard]] QJsonArray SerializeSharedPanelMenu(
		const std::vector<SharedPanelMenuItem> &items) {
	auto result = QJsonArray();
	for (const auto &item : items) {
		result.push_back(SerializeSharedPanelMenuItem(item));
	}
	return result;
}

[[nodiscard]] std::optional<QColor> ParseColor(const QString &text) {
	if (!text.startsWith('#') || text.size() != 7) {
		return {};
	}
	const auto data = text.data() + 1;
	const auto hex = [&](int from) -> std::optional<int> {
		const auto parse = [](QChar ch) -> std::optional<int> {
			const auto code = ch.unicode();
			return (code >= 'a' && code <= 'f')
				? std::make_optional(10 + (code - 'a'))
				: (code >= 'A' && code <= 'F')
				? std::make_optional(10 + (code - 'A'))
				: (code >= '0' && code <= '9')
				? std::make_optional(code - '0')
				: std::nullopt;
		};
		const auto h = parse(data[from]), l = parse(data[from + 1]);
		return (h && l) ? std::make_optional(*h * 16 + *l) : std::nullopt;
	};
	const auto r = hex(0), g = hex(2), b = hex(4);
	return (r && g && b) ? QColor(*r, *g, *b) : std::optional<QColor>();
}

[[nodiscard]] QColor ResolveRipple(QColor background) {
	auto hue = 0;
	auto saturation = 0;
	auto lightness = 0;
	auto alpha = 0;
	background.getHsv(&hue, &saturation, &lightness, &alpha);
	return QColor::fromHsv(
		hue,
		saturation,
		lightness - (lightness > kLightnessThreshold
			? kLightnessDelta
			: -kLightnessDelta),
		alpha);
}

[[nodiscard]] const style::color *LookupNamedColor(const QString &key) {
	if (key == u"secondary_bg_color"_q) {
		return &st::boxDividerBg;
	} else if (key == u"bottom_bar_bg_color"_q) {
		return &st::windowBg;
	}
	return nullptr;
}

} // namespace

class Panel::Button final : public RippleButton {
public:
	Button(
		QWidget *parent,
		const style::RoundButton &st,
		Text::MarkedContext textContext);
	~Button();

	void updateBg(QColor bg);
	void updateBg(not_null<const style::color*> paletteBg);
	void updateFg(QColor fg);
	void updateFg(not_null<const style::color*> paletteFg);

	void updateArgs(Panel::ButtonArgs &&args);

private:
	void paintEvent(QPaintEvent *e) override;

	QImage prepareRippleMask() const override;
	QPoint prepareRippleStartPosition() const override;

	void toggleProgress(bool shown);
	void setupProgressGeometry();
	void updateText(uint64 iconCustomEmojiId, const QString &text);

	std::unique_ptr<Progress> _progress;
	Ui::Text::String _text;

	Text::MarkedContext _textContext;
	const style::RoundButton &_st;
	QColor _fg;
	style::owned_color _bg;
	RoundRect _roundRect;

	rpl::lifetime _bgLifetime;
	rpl::lifetime _fgLifetime;

};

struct Panel::Progress {
	Progress(QWidget *parent, Fn<QRect()> rect);

	RpWidget widget;
	InfiniteRadialAnimation animation;
	Animations::Simple shownAnimation;
	bool shown = true;
	rpl::lifetime geometryLifetime;
};

struct Panel::WebviewWithLifetime {
	WebviewWithLifetime(
		QWidget *parent = nullptr,
		Webview::WindowConfig config = Webview::WindowConfig());

	Webview::Window window;
	std::vector<QPointer<RpWidget>> boxes;
	rpl::lifetime boxesLifetime;
	rpl::lifetime lifetime;
};

Panel::Button::Button(
	QWidget *parent,
	const style::RoundButton &st,
	Text::MarkedContext textContext)
: RippleButton(parent, st.ripple)
, _textContext(std::move(textContext))
, _st(st)
, _bg(st::windowBgActive->c)
, _roundRect(st::callRadius, st::windowBgActive) {
	resize(
		_st.padding.left() + _text.maxWidth() + _st.padding.right(),
		_st.padding.top() + _st.height + _st.padding.bottom());
}

Panel::Button::~Button() = default;

void Panel::Button::updateText(
		uint64 iconCustomEmojiId,
		const QString &text) {
	if (iconCustomEmojiId) {
		auto result = Text::SingleCustomEmoji(
			QString::number(iconCustomEmojiId));
		if (!text.isEmpty()) {
			result.append(' ').append(text);
		}
		auto context = _textContext;
		context.repaint = [=] { update(); };
		_text.setMarkedText(
			st::semiboldTextStyle,
			result,
			kMarkupTextOptions,
			context);
	} else {
		_text.setText(st::semiboldTextStyle, text);
	}
}

void Panel::Button::updateBg(QColor bg) {
	_bg.update(bg);
	_roundRect.setColor(_bg.color());
	_bgLifetime.destroy();
	update();
}

void Panel::Button::updateBg(not_null<const style::color*> paletteBg) {
	updateBg((*paletteBg)->c);
	_bgLifetime = style::PaletteChanged(
	) | rpl::on_next([=] {
		updateBg((*paletteBg)->c);
	});
}

void Panel::Button::updateFg(QColor fg) {
	_fg = fg;
	_fgLifetime.destroy();
	update();
}

void Panel::Button::updateFg(not_null<const style::color*> paletteFg) {
	updateFg((*paletteFg)->c);
	_fgLifetime = style::PaletteChanged(
	) | rpl::on_next([=] {
		updateFg((*paletteFg)->c);
	});
}

void Panel::Button::updateArgs(Panel::ButtonArgs &&args) {
	updateText(args.iconCustomEmojiId, args.text);
	setDisabled(!args.isActive);
	setPointerCursor(false);
	setCursor(args.isActive ? style::cur_pointer : Qt::ForbiddenCursor);
	setVisible(args.isVisible);
	toggleProgress(args.isProgressVisible);
	update();
}

void Panel::Button::toggleProgress(bool shown) {
	if (!_progress) {
		if (!shown) {
			return;
		}
		_progress = std::make_unique<Progress>(
			this,
			[=] { return _progress->widget.rect(); });
		_progress->widget.paintRequest(
		) | rpl::on_next([=](QRect clip) {
			auto p = QPainter(&_progress->widget);
			p.setOpacity(
				_progress->shownAnimation.value(_progress->shown ? 1. : 0.));
			auto thickness = st::paymentsLoading.thickness;
			const auto rect = _progress->widget.rect().marginsRemoved(
				{ thickness, thickness, thickness, thickness });
			InfiniteRadialAnimation::Draw(
				p,
				_progress->animation.computeState(),
				rect.topLeft(),
				rect.size() - QSize(),
				_progress->widget.width(),
				_fg,
				thickness);
		}, _progress->widget.lifetime());
		_progress->widget.show();
		_progress->animation.start();
	} else if (_progress->shown == shown) {
		return;
	}
	const auto callback = [=] {
		if (!_progress->shownAnimation.animating() && !_progress->shown) {
			_progress = nullptr;
		} else {
			_progress->widget.update();
		}
	};
	_progress->shown = shown;
	_progress->shownAnimation.start(
		callback,
		shown ? 0. : 1.,
		shown ? 1. : 0.,
		kProgressDuration);
	if (shown) {
		setupProgressGeometry();
	}
}

void Panel::Button::setupProgressGeometry() {
	if (!_progress || !_progress->shown) {
		return;
	}
	_progress->geometryLifetime.destroy();
	sizeValue(
	) | rpl::on_next([=](QSize outer) {
		const auto height = outer.height();
		const auto size = st::paymentsLoading.size;
		const auto skip = (height - size.height()) / 2;
		const auto right = outer.width();
		const auto top = outer.height() - height;
		_progress->widget.setGeometry(QRect{
			QPoint(right - skip - size.width(), top + skip),
			size });
	}, _progress->geometryLifetime);

	_progress->widget.show();
	_progress->widget.raise();
	if (_progress->shown
		&& Ui::AppInFocus()
		&& Ui::InFocusChain(_progress->widget.window())) {
		_progress->widget.setFocus();
	}
}

void Panel::Button::paintEvent(QPaintEvent *e) {
	Painter p(this);

	_roundRect.paint(p, rect());

	if (!isDisabled()) {
		const auto ripple = ResolveRipple(_bg.color()->c);
		paintRipple(p, rect().topLeft(), &ripple);
	}

	p.setFont(_st.style.font);

	const auto height = rect().height();
	const auto progress = st::paymentsLoading.size;
	const auto minPad = (height - progress.height()) / 2;
	const auto rightReserved = _progress
		? (minPad + progress.width() + minPad)
		: minPad;
	const auto maxTextEnd = width() - rightReserved;
	const auto maxSpace = std::max(maxTextEnd - minPad, 0);
	const auto textWidth = std::min(_text.maxWidth(), maxSpace);
	const auto centered = (width() - textWidth) / 2;
	const auto textLeft = std::max(
		std::min(centered, maxTextEnd - textWidth),
		minPad);
	const auto textTop = _st.padding.top() + _st.textTop;
	p.setPen(_fg);
	_text.drawLeftElided(p, textLeft, textTop, textWidth, width());
}

QImage Panel::Button::prepareRippleMask() const {
	return RippleAnimation::RoundRectMask(size(), st::callRadius);
}

QPoint Panel::Button::prepareRippleStartPosition() const {
	return mapFromGlobal(QCursor::pos())
		- QPoint(_st.padding.left(), _st.padding.top());
}

class Panel::FullscreenCapsule final : public RpWidget {
public:
	[[nodiscard]] static int SegmentWidth() { return style::ConvertScale(38); }
	[[nodiscard]] static int CapsuleWidth() { return SegmentWidth() * 3; }
	[[nodiscard]] static int CapsuleHeight() { return style::ConvertScale(34); }
	[[nodiscard]] static int MarginRight() { return style::ConvertScale(14); }
	[[nodiscard]] static int MarginTop() { return style::ConvertScale(10); }

	FullscreenCapsule(
		not_null<QWidget*> parent,
		Fn<void(QPoint)> onMore,
		Fn<void()> onMinimize,
		Fn<void()> onClose);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	enum class Segment : uchar {
		None,
		More,
		Minimize,
		Close,
	};

	[[nodiscard]] Segment segmentAt(QPoint pos) const;
	[[nodiscard]] QRect segmentRect(Segment segment) const;
	void setHovered(Segment segment);

	Fn<void(QPoint)> _onMore;
	Fn<void()> _onMinimize;
	Fn<void()> _onClose;
	Segment _hovered = Segment::None;
	Segment _pressed = Segment::None;

};

Panel::FullscreenCapsule::FullscreenCapsule(
	not_null<QWidget*> parent,
	Fn<void(QPoint)> onMore,
	Fn<void()> onMinimize,
	Fn<void()> onClose)
: RpWidget(parent)
, _onMore(std::move(onMore))
, _onMinimize(std::move(onMinimize))
, _onClose(std::move(onClose)) {
	setWindowFlags(Qt::WindowFlags(Qt::FramelessWindowHint)
		| Qt::BypassWindowManagerHint
		| Qt::NoDropShadowWindowHint
		| Qt::Tool);
	setAttribute(Qt::WA_MacAlwaysShowToolWindow);
	setAttribute(Qt::WA_OpaquePaintEvent, false);
	setAttribute(Qt::WA_TranslucentBackground, true);
	setAttribute(Qt::WA_NoSystemBackground, true);
	setAttribute(Qt::WA_ShowWithoutActivating, true);
	setMouseTracking(true);
	setCursor(style::cur_pointer);
	resize(CapsuleWidth(), CapsuleHeight());
	style::PaletteChanged(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	if (const auto s = parent->screen()) {
		setScreen(s);
	}
#endif // Qt >= 6.0.0
	Platform::KeepOnCurrentSpace(this);
}

auto Panel::FullscreenCapsule::segmentAt(QPoint pos) const -> Segment {
	if (!rect().contains(pos)) {
		return Segment::None;
	}
	const auto segW = SegmentWidth();
	if (pos.x() < segW) {
		return Segment::More;
	} else if (pos.x() < segW * 2) {
		return Segment::Minimize;
	}
	return Segment::Close;
}

QRect Panel::FullscreenCapsule::segmentRect(Segment segment) const {
	const auto segW = SegmentWidth();
	const auto h = height();
	switch (segment) {
	case Segment::More:
		return QRect(0, 0, segW, h);
	case Segment::Minimize:
		return QRect(segW, 0, segW, h);
	case Segment::Close:
		return QRect(segW * 2, 0, width() - segW * 2, h);
	case Segment::None:
		break;
	}
	return QRect();
}

void Panel::FullscreenCapsule::setHovered(Segment segment) {
	if (_hovered == segment) {
		return;
	}
	_hovered = segment;
	switch (_hovered) {
	case Segment::More:
		setToolTip(u"更多"_q);
		break;
	case Segment::Minimize:
		setToolTip(u"最小化为悬浮球"_q);
		break;
	case Segment::Close:
		setToolTip(u"关闭"_q);
		break;
	case Segment::None:
		setToolTip(QString());
		QToolTip::hideText();
		break;
	}
	update();
}

void Panel::FullscreenCapsule::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto isDark = (st::windowBg->c.lightness() < 128);
	const auto segW = float64(SegmentWidth());
	const auto pen1 = style::ConvertScale(1.);
	const auto halfPen = pen1 * 0.5;
	const auto pill = QRectF(
		halfPen,
		halfPen,
		width() - pen1,
		height() - pen1);
	const auto radius = pill.height() / 2.;
	auto clip = QPainterPath();
	clip.addRoundedRect(pill, radius, radius);

	p.setPen(Qt::NoPen);
	p.setBrush(isDark
		? QColor(20, 22, 26, 178)
		: QColor(255, 255, 255, 226));
	p.drawPath(clip);

	const auto activeSegment = (_pressed != Segment::None)
		? _pressed
		: _hovered;
	const auto closeHot = (activeSegment == Segment::Close);
	if (activeSegment != Segment::None) {
		p.save();
		p.setClipPath(clip);
		const auto fill = closeHot
			? QColor(235, 77, 75, (_pressed != Segment::None) ? 210 : 170)
			: isDark
			? QColor(255, 255, 255, (_pressed != Segment::None) ? 62 : 36)
			: QColor(15, 23, 42, (_pressed != Segment::None) ? 32 : 18);
		p.fillRect(segmentRect(activeSegment), fill);
		p.restore();
	}

	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(
		isDark ? QColor(255, 255, 255, 64) : QColor(15, 23, 42, 44),
		pen1));
	p.drawRoundedRect(pill, radius, radius);

	// Crisp vertical hairlines separating [··· | — | ×], snapped to exact physical pixels.
	const auto dpr = std::max(1., devicePixelRatioF());
	const auto px1 = 1. / dpr;
	const auto snapPx = [&](float64 v) {
		return std::round(v * dpr) / dpr;
	};
	const auto dividerTop = snapPx(style::ConvertScale(10.));
	const auto dividerBottom = snapPx(height() - style::ConvertScale(10.));
	const auto dividerHeight = std::max(px1, dividerBottom - dividerTop);
	const auto dividerColor = isDark
		? QColor(255, 255, 255, 56)
		: QColor(15, 23, 42, 36);
	p.save();
	p.setRenderHint(QPainter::Antialiasing, false);
	p.fillRect(
		QRectF(snapPx(segW), dividerTop, px1, dividerHeight),
		dividerColor);
	p.fillRect(
		QRectF(snapPx(segW * 2.), dividerTop, px1, dividerHeight),
		dividerColor);
	p.restore();

	const auto fg = isDark
		? QColor(255, 255, 255, 242)
		: QColor(24, 32, 44, 238);
	const auto closeFg = closeHot ? QColor(255, 255, 255, 248) : fg;
	const auto cy = height() / 2.;

	// Left segment: ··· (More)
	p.setPen(Qt::NoPen);
	p.setBrush(fg);
	const auto moreCx = segW / 2.;
	const auto dotOffset = style::ConvertScale(6.5);
	const auto smallDot = style::ConvertScale(1.6);
	const auto bigDot = style::ConvertScale(2.1);
	p.drawEllipse(QPointF(moreCx - dotOffset, cy), smallDot, smallDot);
	p.drawEllipse(QPointF(moreCx, cy), bigDot, bigDot);
	p.drawEllipse(QPointF(moreCx + dotOffset, cy), smallDot, smallDot);

	// Middle segment: — (Minimize to floating bubble)
	const auto strokeW = style::ConvertScale(1.9);
	auto stroke = QPen(fg, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
	p.setPen(stroke);
	p.setBrush(Qt::NoBrush);
	const auto minCx = segW * 1.5;
	const auto minHalf = style::ConvertScale(5.5);
	p.drawLine(QPointF(minCx - minHalf, cy), QPointF(minCx + minHalf, cy));

	// Right segment: × (Close)
	auto closeStroke = QPen(
		closeFg,
		strokeW,
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);
	p.setPen(closeStroke);
	const auto closeCx = segW * 2.5;
	const auto crossHalf = style::ConvertScale(4.6);
	p.drawLine(
		QPointF(closeCx - crossHalf, cy - crossHalf),
		QPointF(closeCx + crossHalf, cy + crossHalf));
	p.drawLine(
		QPointF(closeCx + crossHalf, cy - crossHalf),
		QPointF(closeCx - crossHalf, cy + crossHalf));
}

void Panel::FullscreenCapsule::mouseMoveEvent(QMouseEvent *e) {
	setHovered(segmentAt(e->pos()));
}

void Panel::FullscreenCapsule::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = segmentAt(e->pos());
	update();
}

void Panel::FullscreenCapsule::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pressed = base::take(_pressed);
	const auto released = segmentAt(e->pos());
	setHovered(released);
	if (pressed == Segment::None || pressed != released) {
		update();
		return;
	}
	if (pressed == Segment::More && _onMore) {
		_onMore(mapToGlobal(QPoint(width(), height() + 4)));
	} else if (pressed == Segment::Minimize && _onMinimize) {
		_onMinimize();
	} else if (pressed == Segment::Close && _onClose) {
		_onClose();
	}
	update();
}

void Panel::FullscreenCapsule::leaveEventHook(QEvent *e) {
	setHovered(Segment::None);
}

class Panel::NormalMinimizeButton final : public RpWidget {
public:
	[[nodiscard]] static int ButtonSize() { return style::ConvertScale(36); }
	[[nodiscard]] static int GapFromMenu() { return style::ConvertScale(6); }

	NormalMinimizeButton(
		not_null<SeparatePanel*> parent,
		Fn<bool()> allowVisible,
		Fn<void()> onClick);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void setVisibleHook(bool visible) override;

private:
	const QPointer<SeparatePanel> _panel;
	Fn<bool()> _allowVisible;
	Fn<void()> _onClick;
	bool _hovered = false;
	bool _pressed = false;

};

Panel::NormalMinimizeButton::NormalMinimizeButton(
	not_null<SeparatePanel*> parent,
	Fn<bool()> allowVisible,
	Fn<void()> onClick)
: RpWidget(parent.get())
, _panel(parent.get())
, _allowVisible(std::move(allowVisible))
, _onClick(std::move(onClick)) {
	setMouseTracking(true);
	setCursor(style::cur_pointer);
	setToolTip(u"缩小为悬浮窗"_q);
	setAccessibleName(u"缩小为悬浮窗"_q);
	resize(ButtonSize(), ButtonSize());
	style::PaletteChanged(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
}

void Panel::NormalMinimizeButton::paintEvent(QPaintEvent *) {
	if (_allowVisible && !_allowVisible()) {
		return;
	}
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto palette = _panel ? _panel->titleOverridePalette() : nullptr;
	if (_hovered || _pressed) {
		const auto hoverBg = [&] {
			if (palette) {
				auto bg = palette->windowBgOver()->c;
				const auto minAlpha = _pressed ? 44 : 26;
				const auto targetAlpha = _pressed
					? std::min(255, bg.alpha() * 2)
					: bg.alpha();
				bg.setAlpha(std::max(targetAlpha, minAlpha));
				return bg;
			}
			return _pressed ? st::windowBgRipple->c : st::windowBgOver->c;
		}();
		const auto inset = style::ConvertScale(1.);
		p.setPen(Qt::NoPen);
		p.setBrush(hoverBg);
		p.drawEllipse(QRectF(rect()).adjusted(inset, inset, -inset, -inset));
	}

	const auto iconFg = [&] {
		if (palette) {
			return (_hovered || _pressed)
				? palette->windowFg()->c
				: palette->boxTitleCloseFg()->c;
		}
		return (_hovered || _pressed)
			? st::windowFgOver->c
			: st::windowSubTextFg->c;
	}();
	const auto strokeW = style::ConvertScale(1.9);
	auto pen = QPen(
		iconFg,
		strokeW,
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const auto center = QRectF(rect()).center();
	const auto halfLen = style::ConvertScale(6.0);
	p.drawLine(
		QPointF(center.x() - halfLen, center.y()),
		QPointF(center.x() + halfLen, center.y()));
}

void Panel::NormalMinimizeButton::mouseMoveEvent(QMouseEvent *e) {
	const auto inside = rect().contains(e->pos());
	if (_hovered != inside) {
		_hovered = inside;
		update();
	}
	if (_pressed) {
		e->accept();
	}
}

void Panel::NormalMinimizeButton::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = true;
	_hovered = rect().contains(e->pos());
	e->accept();
	update();
}

void Panel::NormalMinimizeButton::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || !_pressed) {
		return;
	}
	_pressed = false;
	const auto inside = rect().contains(e->pos());
	_hovered = inside;
	e->accept();
	update();
	if (inside && _onClick) {
		_onClick();
	}
}

void Panel::NormalMinimizeButton::enterEventHook(QEnterEvent *) {
	if (!_hovered) {
		_hovered = true;
		update();
	}
}

void Panel::NormalMinimizeButton::leaveEventHook(QEvent *) {
	if (_hovered) {
		_hovered = false;
		update();
	}
}

void Panel::NormalMinimizeButton::setVisibleHook(bool visible) {
	const auto allowed = visible && (!_allowVisible || _allowVisible());
	if (!allowed) {
		_hovered = false;
		_pressed = false;
	}
	RpWidget::setVisibleHook(allowed);
}

Panel::WebviewWithLifetime::WebviewWithLifetime(
	QWidget *parent,
	Webview::WindowConfig config)
: window(parent, std::move(config)) {
}

Panel::Progress::Progress(QWidget *parent, Fn<QRect()> rect)
: widget(parent)
, animation(
	[=] { if (!anim::Disabled()) widget.update(rect()); },
	st::paymentsLoading) {
}

Panel::Panel(Args &&args)
: _storageId(args.storageId)
, _delegate(args.delegate)
, _fallbackUrl(args.fallbackUrl.trimmed())
, _routeMode(args.routeMode.trimmed().toLower())
, _allowInsecureSslHost(args.allowInsecureSslHost.trimmed())
, _externalShell(UseExternalBotWebApps())
, _menuButtons(args.menuButtons)
, _externalPanelParent(_externalShell ? std::make_unique<RpWidget>() : nullptr)
, _widget(std::make_unique<SeparatePanel>(Ui::SeparatePanelArgs{
			.parent = _externalPanelParent.get(),
			.menuSt = &st::botWebViewMenu,
		}))
, _externalLayer(_externalShell
	? std::make_unique<StandaloneLayerStack>()
	: nullptr)
, _fullscreen(args.fullscreen)
, _enterpriseFailoverTimer([=] {
	if (!_primaryNavigationDone && !_enterpriseFailoverTriggered) {
		triggerEnterpriseFailover(u"timeout_3500ms"_q);
	}
})
, _allowClipboardRead(args.allowClipboardRead)
, _sameOrigin(args.sameOrigin)
, _allowInsecureSsl(args.allowInsecureSsl && !_allowInsecureSslHost.isEmpty()) {
	if (_externalShell) {
		_widget->setAttribute(Qt::WA_DontShowOnScreen);
		_externalLayer->boxAdded(
		) | rpl::on_next([=] {
			setWebviewBlocked(true);
		}, _widget->lifetime());
		_externalLayer->boxClosed(
		) | rpl::on_next([=] {
			setWebviewBlocked(false);
		}, _widget->lifetime());
	}
	_widget->setWindowFlag(Qt::WindowStaysOnTopHint, false);
	_widget->setInnerSize(st::botWebViewPanelSize, true);

	if (!_externalShell && args.attachScreenshotProtection) {
		args.attachScreenshotProtection(_widget.get(), _widget->lifetime());
	}

	const auto panel = _widget.get();
	rpl::duplicate(
		args.title
	) | rpl::on_next([=](const QString &title) {
		panel->window()->setWindowTitle(MiniAppWindowTitle(title));
	}, panel->lifetime());

	const auto params = _delegate->botThemeParams();
	updateColorOverrides(params);

	_fullscreen.value(
	) | rpl::on_next([=](bool fullscreen) {
		if (_externalShell) {
			if (!_webview) {
				return;
			}
			sendFullScreen();
			sendSafeArea();
			sendContentSafeArea();
			sendViewport();
			return;
		}
		if (!_minimized) {
			_widget->toggleFullScreen(fullscreen);
		}
		layoutButtons();
		updateCapsuleVisibility();
		updateNormalMinimizeButton();
		crl::on_main(_widget.get(), [=] {
			updateCapsuleVisibility();
			updateNormalMinimizeButton();
		});
		sendFullScreen();
		sendSafeArea();
		sendContentSafeArea();
	}, _widget->lifetime());

	_widget->fullScreenValue(
	) | rpl::skip(1) | rpl::on_next([=](bool fullscreen) {
		if (!_externalShell && !_minimized && !_widget->isMinimized()) {
			_fullscreen = fullscreen;
			updateCapsuleVisibility();
			updateNormalMinimizeButton();
		}
	}, _widget->lifetime());

	if (!_externalShell) {
		_widget->geometryValue(
		) | rpl::on_next([=] {
			updateCapsuleGeometry();
			updateNormalMinimizeButtonGeometry();
			if (_fullscreen.current() && !_minimized) {
				hideNativeTopRightFullScreenButtons();
			}
		}, _widget->lifetime());

		_widget->shownValue(
		) | rpl::on_next([=](bool shown) {
			if (shown && !_minimized && !_hiddenForPayment) {
				if (_fullscreen.current() && !_widget->isFullScreen()) {
					_widget->toggleFullScreen(true);
				}
			}
			updateCapsuleVisibility();
			updateNormalMinimizeButtonGeometry();
			crl::on_main(_widget.get(), [=] {
				updateCapsuleVisibility();
				updateNormalMinimizeButtonGeometry();
			});
		}, _widget->lifetime());

		_widget->events(
		) | rpl::on_next([=](not_null<QEvent*> e) {
			const auto type = e->type();
			if (type == QEvent::WindowDeactivate) {
				const auto stillOwnedForeground =
					(_capsuleMenu && _capsuleMenu->isVisible())
					|| (_capsule
						&& (_capsule->isActiveWindow() || _capsule->underMouse()))
					|| IsWidgetOrChildForeground(_widget.get())
					|| IsWidgetOrChildForeground(_capsule.get())
					|| IsWidgetOrChildForeground(_capsuleMenu.get());
				if (_capsule && !stillOwnedForeground) {
					_capsule->hide();
				}
				crl::on_main(_widget.get(), [=] {
					updateCapsuleVisibility();
				});
			} else if (type == QEvent::WindowStateChange
				|| type == QEvent::WindowActivate
				|| type == QEvent::Show
				|| type == QEvent::Hide) {
				if (type == QEvent::WindowStateChange
					&& !_fullscreen.current()
					&& !_minimized
					&& !_hiddenForPayment
					&& !_layerShown
					&& !_closeRequested
					&& !_handlingWindowMinimize
					&& _widget->isMinimized()) {
					_handlingWindowMinimize = true;
					const auto weak = base::make_weak(this);
					const auto widget = QPointer<SeparatePanel>(_widget.get());
					QTimer::singleShot(0, _widget.get(), [weak, widget] {
						const auto self = weak.get();
						if (!self) {
							return;
						}
						const auto resetGuard = gsl::finally([&] {
							self->_handlingWindowMinimize = false;
						});
						if (!widget
							|| self->_fullscreen.current()
							|| self->_minimized
							|| self->_hiddenForPayment
							|| self->_layerShown
							|| self->_closeRequested
							|| !widget->isMinimized()) {
							return;
						}
						// Do not call widget->showNormal() here: restoring before
						// hideForStacking() flashes the window onto desktop and breaks
						// Windows Win+D. Panel::restore() clears Qt::WindowMinimized.
						self->minimize();
					});
				}
				crl::on_main(_widget.get(), [=] {
					if (_fullscreen.current()
						&& !_minimized
						&& !_hiddenForPayment
						&& _widget->isVisible()
						&& !_widget->isMinimized()
						&& !_widget->isFullScreen()) {
						_widget->toggleFullScreen(true);
					}
					updateCapsuleVisibility();
					updateNormalMinimizeButtonGeometry();
				});
			}
		}, _widget->lifetime());
	}

	_widget->closeRequests(
	) | rpl::filter([=] {
		return !_minimized;
	}) | rpl::on_next([=] {
		requestWindowClose();
	}, _widget->lifetime());

	_widget->closeEvents(
	) | rpl::filter([=] {
		return !_hiddenForPayment && !_minimized;
	}) | rpl::on_next([=] {
		requestClose();
	}, _widget->lifetime());

	Ui::Integration::Instance().forcePopupMenuHideRequests(
	) | rpl::on_next([=] {
		_closeRequested = true;
		if (_minimized) {
			_minimized = false;
			_delegate->botMinimizedChanged(false);
		}
		if (_capsuleMenu) {
			_capsuleMenu->setDestroyedCallback(nullptr);
		}
		_capsuleMenu = nullptr;
		updateCapsuleVisibility();
		hideAllNativeFullScreenButtons();
		if (_externalShell) {
			if (_webview) {
				_webview->window.setVisible(false);
			}
		} else {
			_widget->hideForStacking();
		}
		crl::on_main(this, [=] {
			requestClose();
		});
	}, _widget->lifetime());

	_widget->backRequests(
	) | rpl::on_next([=] {
		_lastUserInteraction = crl::now();
		postEvent("back_button_pressed");
	}, _widget->lifetime());

	rpl::merge(
		style::PaletteChanged(),
		_themeUpdateForced.events()
	) | rpl::filter([=] {
		return !_themeUpdateScheduled;
	}) | rpl::on_next([=] {
		_themeUpdateScheduled = true;
		crl::on_main(_widget.get(), [=] {
			_themeUpdateScheduled = false;
			updateThemeParams(_delegate->botThemeParams());
		});
	}, _widget->lifetime());

	const auto childrenBeforeTitle = _widget->children().size();
	setTitle(std::move(args.title));
	if (!_externalShell && _widget->children().size() > childrenBeforeTitle) {
		_normalTitleWidget = qobject_cast<RpWidget*>(
			_widget->children().back());
	}
	_externalTitleBadgeVisible = (args.titleBadge.paint != nullptr);
	const auto childrenBeforeBadge = _widget->children().size();
	_widget->setTitleBadge(std::move(args.titleBadge));
	if (!_externalShell
		&& _externalTitleBadgeVisible
		&& _widget->children().size() > childrenBeforeBadge) {
		_normalTitleBadge = qobject_cast<RpWidget*>(
			_widget->children().back());
	}
	if (!_externalShell) {
		setupNormalMinimizeButton();
	}

	if (!showWebview(std::move(args), params)) {
		if (_externalLayer) {
			const auto available = Webview::Availability();
			if (available.error != Webview::Available::Error::None) {
				showExternalShellError(WebviewErrorText(
					tr::lng_bot_no_webview(tr::now),
					available));
			} else {
				showExternalShellError({ tr::lng_bot_webview_failed(tr::now) });
			}
		} else {
			const auto available = Webview::Availability();
			if (available.error != Webview::Available::Error::None) {
				showWebviewError(tr::lng_bot_no_webview(tr::now), available);
			} else {
				showCriticalError({ tr::lng_bot_webview_failed(tr::now) });
			}
		}
	}

	toggleApplicationEventFilter(true);
}

Panel::~Panel() {
	toggleApplicationEventFilter(false);
	closeExternalShellPopup();
	if (_capsuleMenu) {
		_capsuleMenu->setDestroyedCallback(nullptr);
	}
	_capsuleMenu = nullptr;
	_capsule = nullptr;
	_normalMinimizeButton = nullptr;
	base::take(_webview);
	_progress = nullptr;
	_externalLayer = nullptr;
	_externalWebviewParent = nullptr;
	_widget = nullptr;
	_externalPanelParent = nullptr;
}

void Panel::toggleApplicationEventFilter(bool install) {
	if (!install) {
		_applicationEventFilter = nullptr;
		return;
	} else if (_applicationEventFilter) {
		return;
	}
	class Filter final : public QObject {
	public:
		explicit Filter(not_null<Panel*> owner) : _owner(owner) {
		}

	private:
		bool eventFilter(QObject *obj, QEvent *e) override {
			return obj && e && _owner->filterApplicationEvent(obj, e);
		}

		const not_null<Panel*> _owner;

	};

	_applicationEventFilter = std::make_unique<Filter>(this);
	qApp->installEventFilter(_applicationEventFilter.get());
}

bool Panel::filterApplicationEvent(
		not_null<QObject*> object,
		not_null<QEvent*> e) {
	if (e->type() != QEvent::ShortcutOverride) {
		return false;
	}
	const auto event = static_cast<QKeyEvent*>(e.get());
	if (!isActiveWindow()) {
		return false;
	} else if (Shortcuts::MatchesCommand(
			event,
			Shortcuts::Command::Close)) {
		e->accept();
		requestWindowClose();
		return true;
	}
	return false;
}

void Panel::requestWindowClose() {
	if (_closeNeedConfirmation) {
		scheduleCloseWithConfirmation();
	} else {
		requestClose();
	}
}

bool Panel::isActiveWindow() const {
	if (_externalShell) {
		const auto widget = _webview ? _webview->window.widget() : nullptr;
		return widget && widget->isActiveWindow();
	}
	return _widget->isActiveWindow();
}

void Panel::setupDownloadsProgress(
		not_null<RpWidget*> button,
		rpl::producer<DownloadsProgress> progress,
		bool fullscreen) {
	const auto widget = Ui::CreateChild<RpWidget>(button.get());
	widget->show();
	widget->setAttribute(Qt::WA_TransparentForMouseEvents);

	button->sizeValue() | rpl::on_next([=](QSize size) {
		widget->setGeometry(QRect(QPoint(), size));
	}, widget->lifetime());

	struct State {
		State(QWidget *parent)
		: animation([=](crl::time now) {
			const auto total = progress.total;
			const auto current = total
				? (progress.ready / float64(total))
				: 0.;
			const auto updated = animation.update(current, false, now);
			if (!anim::Disabled() || updated) {
				parent->update();
			}
		}) {
		}

		DownloadsProgress progress;
		RadialAnimation animation;
		Animations::Simple fade;
		bool shown = false;
	};
	const auto state = widget->lifetime().make_state<State>(widget);
	std::move(
		progress
	) | rpl::on_next([=](DownloadsProgress progress) {
		const auto toggle = [&](bool shown) {
			if (state->shown == shown) {
				return;
			}
			state->shown = shown;
			if (shown && !state->fade.animating()) {
				return;
			}
			state->fade.start([=] {
				widget->update();
				if (!state->shown
					&& !state->fade.animating()
					&& (!state->progress.total
						|| (state->progress.ready
							== state->progress.total))) {
					state->animation.stop();
				}
			}, shown ? 0. : 2., shown ? 2. : 0., st::radialDuration * 2);
		};
		if (!state->shown && progress.loading) {
			if (!state->animation.animating()) {
				state->animation.start(0.);
			}
			toggle(true);
		} else if (state->shown && !progress.loading) {
			state->animation.update(1., false, crl::now());
			toggle(false);
		}
		state->progress = progress;
	}, widget->lifetime());

	widget->paintRequest() | rpl::on_next([=] {
		const auto opacity = std::clamp(
			state->fade.value(state->shown ? 2. : 0.) - 1.,
			0.,
			1.);
		if (!opacity) {
			return;
		}
		auto p = QPainter(widget);
		p.setOpacity(opacity);
		const auto palette = _widget->titleOverridePalette();
		const auto color = fullscreen
			? st::radialFg
			: palette
			? palette->boxTitleCloseFg()
			: st::paymentsLoading.color;
		const auto &st = fullscreen
			? st::fullScreenPanelMenu
			: st::separatePanelMenu;
		const auto size = st.rippleAreaSize;
		const auto rect = QRect(st.rippleAreaPosition, QSize(size, size));
		const auto stroke = st::botWebViewRadialStroke;
		const auto shift = stroke * 1.5;
		const auto inner = QRectF(rect).marginsRemoved(
			QMarginsF{ shift, shift, shift, shift });
		state->animation.draw(p, inner, stroke, color);
	}, widget->lifetime());
}

void Panel::requestActivate() {
	if (_minimized) {
		restore();
		return;
	}
	if (_externalShell) {
		if (_webview) {
			_webview->window.focus();
		}
		return;
	}
	if (_widget->isMinimized()) {
		if (_fullscreen.current()) {
			_widget->setWindowState(
				(_widget->windowState() & ~Qt::WindowMinimized)
				| Qt::WindowFullScreen);
			_widget->showFullScreen();
		} else {
			_widget->showNormal();
		}
	}
	updateNormalMinimizeButton();
	_widget->showAndActivate();
	if (_fullscreen.current()) {
		if (!_widget->isFullScreen()) {
			_widget->toggleFullScreen(true);
		} else {
			_widget->showFullScreen();
		}
	}
	updateCapsuleVisibility();
	if (const auto widget = _webview ? _webview->window.widget() : nullptr) {
		InvokeQueued(widget, [=] {
			if (widget->isVisible()) {
				_webview->window.focus();
			}
		});
	}
}

void Panel::toggleProgress(bool shown) {
	if (_externalShell) {
		return;
	}
	if (!_progress) {
		if (!shown) {
			return;
		}
		_progress = std::make_unique<Progress>(
			_widget.get(),
			[=] { return progressRect(); });
		_progress->widget.paintRequest(
		) | rpl::on_next([=](QRect clip) {
			auto p = QPainter(&_progress->widget);
			p.setOpacity(
				_progress->shownAnimation.value(_progress->shown ? 1. : 0.));
			const auto thickness = st::paymentsLoading.thickness;
			if (progressWithBackground()) {
				auto color = st::windowBg->c;
				color.setAlphaF(kProgressOpacity);
				p.fillRect(clip, color);
			}
			const auto rect = progressRect() - Margins(thickness);
			InfiniteRadialAnimation::Draw(
				p,
				_progress->animation.computeState(),
				rect.topLeft(),
				rect.size() - QSize(),
				_progress->widget.width(),
				st::paymentsLoading.color,
				anim::Disabled() ? (thickness / 2.) : thickness);
		}, _progress->widget.lifetime());
		_progress->widget.show();
		_progress->animation.start();
	} else if (_progress->shown == shown) {
		return;
	}
	const auto callback = [=] {
		if (!_progress->shownAnimation.animating() && !_progress->shown) {
			_progress = nullptr;
		} else {
			_progress->widget.update();
		}
	};
	_progress->shown = shown;
	_progress->shownAnimation.start(
		callback,
		shown ? 0. : 1.,
		shown ? 1. : 0.,
		kProgressDuration);
	if (shown) {
		setupProgressGeometry();
	}
}

bool Panel::progressWithBackground() const {
	return (_progress->widget.width() == _widget->innerGeometry().width());
}

QRect Panel::progressRect() const {
	const auto rect = _progress->widget.rect();
	if (!progressWithBackground()) {
		return rect;
	}
	const auto size = st::defaultBoxButton.height;
	return QRect(
		rect.x() + (rect.width() - size) / 2,
		rect.y() + (rect.height() - size) / 2,
		size,
		size);
}

void Panel::setupProgressGeometry() {
	if (!_progress || !_progress->shown) {
		return;
	}
	_progress->geometryLifetime.destroy();
	if (_webviewBottom) {
		_webviewBottom->geometryValue(
		) | rpl::on_next([=](QRect bottom) {
			const auto height = bottom.height();
			const auto size = st::paymentsLoading.size;
			const auto skip = (height - size.height()) / 2;
			const auto inner = _widget->innerGeometry();
			const auto right = inner.x() + inner.width();
			const auto top = inner.y() + inner.height() - height;
			// This doesn't work, because first we get the correct bottom
			// geometry and after that we get the previous event (which
			// triggered the 'fire' of correct geometry before getting here).
			//const auto right = bottom.x() + bottom.width();
			//const auto top = bottom.y();
			_progress->widget.setGeometry(QRect{
				QPoint(right - skip - size.width(), top + skip),
				size });
		}, _progress->geometryLifetime);
	}
	_progress->widget.show();
	_progress->widget.raise();
	if (_progress->shown) {
		_progress->widget.setFocus();
	}
}

void Panel::showWebviewProgress() {
	if (_webviewProgress && _progress && _progress->shown) {
		return;
	}
	_webviewProgress = true;
	toggleProgress(true);
}

void Panel::hideWebviewProgress() {
	if (!_webviewProgress) {
		return;
	}
	_webviewProgress = false;
	toggleProgress(false);
}

void Panel::fillNativePanelMenu(const Ui::Menu::MenuCallback &callback) {
	const auto url = _externalUrl;
	const auto dispatch = SharedPanelMenuDispatchArgs{
		.minimize = [=] {
			minimize();
		},
		.settings = [=] {
			_lastUserInteraction = crl::now();
			postEvent("settings_button_pressed");
		},
		.reload = [=] {
			if (_webview && _webview->window.widget()) {
				_webview->window.reload();
			} else if (!IsHttpUrl(url)) {
				LOG(("BotWebView Error: Blocked non-HTTP reload url."));
			} else if (const auto params = _delegate->botThemeParams()
				; createWebview(params)) {
				showWebviewProgress();
				updateThemeParams(params);
				_webview->window.navigate(url);
			}
		},
		.openInBrowser = [=] {
			if (IsHttpUrl(_externalUrl)) {
				File::OpenUrl(SanitizeExternalBrowserUrl(_externalUrl));
			}
		},
		.terms = [=] {
			_delegate->botOpenTermsOfService();
		},
		.privacy = [=] {
			_delegate->botOpenPrivacyPolicy();
		},
		.menuButton = [=](MenuButton button) {
			_delegate->botHandleMenuButton(button);
		},
		.download = [=](uint32 id, DownloadsAction type) {
			_delegate->botDownloadsAction(id, type);
		},
	};
	const auto &downloads = _delegate->botDownloads(true);
	const auto items = BuildSharedPanelMenuItems({
		.downloads = &downloads,
		.hasSettings = _webview
			&& _webview->window.widget()
			&& _hasSettingsButton,
		.hasOpenInBrowser = IsHttpUrl(_externalUrl),
		.buttons = _menuButtons,
	});
	FillNativeSharedPanelMenu(
		callback,
		items,
		[=] {
			return rpl::single(_delegate->botDownloads(true))
				| rpl::then(_downloadsUpdated.events(
				) | rpl::map([=] {
					return _delegate->botDownloads();
				}));
		},
		dispatch);
}

bool Panel::showWebview(Args &&args, const Webview::ThemeParams &params) {
	if (!IsHttpUrl(args.url)) {
		LOG(("BotWebView Error: Blocked non-HTTP initial url."));
		return false;
	}
	_bottomText = std::move(args.bottom);
	_externalUrl = args.url;
	if (!args.fallbackUrl.trimmed().isEmpty()) {
		_fallbackUrl = args.fallbackUrl.trimmed();
	}
	if (!args.routeMode.trimmed().isEmpty()) {
		_routeMode = args.routeMode.trimmed().toLower();
	}
	_allowInsecureSslHost = args.allowInsecureSslHost.trimmed();
	_allowInsecureSsl = args.allowInsecureSsl && !_allowInsecureSslHost.isEmpty();
	_sameOrigin = args.sameOrigin;
	_initialOrigin = OriginFromUrl(args.url);
	_enterpriseFailoverTriggered = false;
	_primaryNavigationDone = false;
	_enterpriseFailoverTimer.cancel();
	if (_allowInsecureSsl) {
		DEBUG_LOG(("BotWebView: pinned SSL certificate override enabled for %1."
			).arg(_initialOrigin));
	}
	if (_externalShell && !_webview) {
		resetExternalShellIdentity();
	}
	if (!_webview && !createWebview(params)) {
		return false;
	}
	const auto allowBack = false;
	showWebviewProgress();
	if (!_externalShell) {
		_widget->hideLayer(anim::type::instant);
	}
	updateThemeParams(params);
	const auto url = args.url;
	if (_externalShell) {
		_externalShellBootstrapped = false;
		NavigateToExternalShellTop(&_webview->window);
	} else {
		if (_routeMode == u"enterprise_first"_q
			&& IsHttpUrl(_fallbackUrl)
			&& _fallbackUrl.compare(url, Qt::CaseInsensitive) != 0) {
			_enterpriseFailoverTimer.callOnce(kEnterpriseFailoverTimeout);
		}
		_webview->window.navigate(url);
		_backVisible = allowBack;
		_widget->setBackAllowed(allowBack);
	}

	rpl::duplicate(args.downloadsProgress) | rpl::on_next([=] {
		_downloadsUpdated.fire({});
		if (_externalShell && _externalShellBootstrapped) {
			sendExternalShellMenu();
		}
	}, lifetime());

	if (_externalShell) {
		return true;
	}

	_widget->setMenuAllowed([=](
			const Ui::Menu::MenuCallback &callback) {
		fillNativePanelMenu(callback);
	}, [=, progress = std::move(args.downloadsProgress)](
			not_null<RpWidget*> button,
			bool fullscreen) {
		if (!fullscreen) {
			_normalMenuButton = button.get();
			updateNormalMinimizeButtonGeometry();
		}
		setupDownloadsProgress(
			button,
			rpl::duplicate(progress),
			fullscreen);
	});
	updateCapsuleVisibility();
	updateNormalMinimizeButton();

	return true;
}

QString BuildEnterpriseFailoverUrl(
		const QString &primaryUrl,
		const QString &fallbackUrl) {
	const auto target = fallbackUrl.trimmed();
	if (target.isEmpty()) {
		return target;
	}
	const auto primaryHash = primaryUrl.indexOf(QLatin1Char('#'));
	if (primaryHash < 0 || primaryHash + 1 >= primaryUrl.size()) {
		return target;
	}
	const auto primaryFragment = primaryUrl.mid(primaryHash + 1);
	if (!primaryFragment.contains(u"tgWebAppData="_q, Qt::CaseInsensitive)) {
		return target;
	}
	const auto fallbackHash = target.indexOf(QLatin1Char('#'));
	if (fallbackHash < 0) {
		return target + QLatin1Char('#') + primaryFragment;
	}
	const auto fallbackFragment = target.mid(fallbackHash + 1);
	if (fallbackFragment.contains(u"tgWebAppData="_q, Qt::CaseInsensitive)) {
		return target;
	}
	if (fallbackFragment.isEmpty()) {
		return target + primaryFragment;
	}
	return target + QLatin1Char('&') + primaryFragment;
}

void Panel::triggerEnterpriseFailover(const QString &reason) {
	_enterpriseFailoverTimer.cancel();
	if (_enterpriseFailoverTriggered
		|| _routeMode != u"enterprise_first"_q
		|| !IsHttpUrl(_fallbackUrl)
		|| !_webview) {
		return;
	}
	const auto targetUrl = BuildEnterpriseFailoverUrl(_externalUrl, _fallbackUrl);
	_enterpriseFailoverTriggered = true;
	_externalUrl = targetUrl;
	_initialOrigin = OriginFromUrl(targetUrl);
	LOG(("BotWebView: enterprise_first failover (%1) -> %2."
		).arg(reason
		).arg(FdbDiagnostics::RedactUrlForLog(targetUrl)));
	showWebviewProgress();
	_webview->window.navigate(targetUrl);
	showToast({ u"主线路连接较慢，已自动切换备用线路"_q });
}

void Panel::setExternalShellTitleColor(std::optional<QColor> color) {
	_externalShellColorState.titleUsesTheme = !color.has_value();
	_externalShellColorState.title = std::move(color);
}

void Panel::setExternalShellBodyColor(std::optional<QColor> color) {
	_externalShellColorState.bodyUsesTheme = !color.has_value();
	_externalShellColorState.body = std::move(color);
}

void Panel::setExternalShellBottomColor(std::optional<QColor> color) {
	_externalShellColorState.bottomUsesTheme = !color.has_value();
	_externalShellColorState.bottom = std::move(color);
}

LinuxShell::ResolvedColors Panel::externalShellColors(
		const Webview::ThemeParams &params) const {
	const auto title = _externalShellColorState.titleUsesTheme
		? ResolveExternalShellThemeColor(params.titleBg)
		: _externalShellColorState.title.value_or(params.titleBg);
	const auto body = _externalShellColorState.bodyUsesTheme
		? ResolveExternalShellThemeColor(params.bodyBg)
		: _externalShellColorState.body.value_or(params.bodyBg);
	const auto titleContrast = ComputeContrastColors(title);
	return {
		.titleBg = title,
		.bodyBg = body,
		.bottomBg = _externalShellColorState.bottomUsesTheme
			? body
			: _externalShellColorState.bottom.value_or(body),
		.titleFg = titleContrast.text,
		.titleControlFg = titleContrast.control,
		.titleControlRipple = titleContrast.ripple,
	};
}

void Panel::sendExternalShellColors(const Webview::ThemeParams &params) {
	sendExternalShellMethod(
		"setColors",
		LinuxShell::ColorPayload(externalShellColors(params)));
}

void Panel::resetExternalShellIdentity() {
	_externalShellToken = GenerateExternalShellToken();
	++_externalShellGeneration;
	_externalShellBootstrapped = false;
}

void Panel::invalidateExternalShellSession() {
	const auto wasActive = _externalShellBootstrapped
		|| !_externalShellToken.isEmpty();
	_externalShellBootstrapped = false;
	_externalShellToken.clear();
	if (wasActive) {
		++_externalShellGeneration;
	}
}

void Panel::installExternalShellDocument() {
	if (!_externalShell
		|| !_externalShellBootstrapped
		|| !_webview
		|| _externalShellToken.isEmpty()) {
		return;
	}
	_webview->window.eval(LinuxShell::InstallScript(_externalShellToken));
}

void Panel::sendExternalShellBootstrap() {
	const auto params = _delegate->botThemeParams();
	sendExternalShellMethod("bootstrap", {
		{ u"url"_q, _externalUrl },
		{ u"sameOrigin"_q, bool(_sameOrigin) },
		{ u"title"_q, _externalTitle },
		{ u"windowTitle"_q, MiniAppWindowTitle(_externalTitle) },
		{ u"metrics"_q, LinuxShell::Metrics() },
		{ u"colors"_q, LinuxShell::ColorPayload(externalShellColors(params)) },
		{ u"backVisible"_q, _externalBackVisible },
		{ u"badgeVisible"_q, _externalTitleBadgeVisible },
	});
	sendExternalShellAssets();
	sendExternalShellMenu();
	postEvent("theme_changed", ThemeChangedPayload(params));
	sendFullScreen();
	sendSafeArea();
	sendContentSafeArea();
}

void Panel::sendExternalShellMethod(
		const QByteArray &method,
		const QJsonObject &data) {
	if (!_externalShell
		|| !_externalShellBootstrapped
		|| !_webview
		|| _externalShellToken.isEmpty()) {
		return;
	}
	_webview->window.eval(
		LinuxShell::MethodCallScript(method, data, _externalShellToken));
}

void Panel::sendExternalShellEvent(
		const QString &event,
		const QJsonObject &data) {
	if (!_externalShell
		|| !_externalShellBootstrapped
		|| !_webview
		|| _externalShellToken.isEmpty()) {
		return;
	}
	_webview->window.eval(
		LinuxShell::EventScript(event, data, _externalShellToken));
}

void Panel::sendExternalShellButton(
		const char *name,
		const QJsonObject &args) {
	auto &state = (name[0] == 'm')
		? _externalMainButton
		: _externalSecondaryButton;
	const auto text = args["text"].toString();
	const auto trimmed = text.trimmed();
	const auto iconCustomEmojiId
		= args["icon_custom_emoji_id"].toString().toULongLong();
	const auto color = ParseColor(args["color"].toString()).value_or(
		st::windowBgActive->c);
	const auto textColor = ParseColor(args["text_color"].toString()).value_or(
		st::windowFgActive->c);
	const auto iconAffectingChanged
		= (state.args.iconCustomEmojiId != iconCustomEmojiId)
		|| (iconCustomEmojiId && state.textColor != textColor);
	state.args = {
		.isActive = args["is_active"].toBool(),
		.isVisible = args["is_visible"].toBool()
			&& (!trimmed.isEmpty() || iconCustomEmojiId),
		.isProgressVisible = args["is_progress_visible"].toBool(),
		.iconCustomEmojiId = iconCustomEmojiId,
		.text = text,
	};
	state.color = color;
	state.textColor = textColor;
	state.position = args["position"].toString();
	if (iconAffectingChanged) {
		++state.iconGeneration;
	}
	const auto visible = state.args.isVisible;
	sendExternalShellMethod("setButton", {
		{ u"name"_q, QString::fromLatin1(name) },
		{ u"visible"_q, visible },
		{ u"active"_q, state.args.isActive },
		{ u"progress"_q, state.args.isProgressVisible },
		{ u"text"_q, state.args.text },
		{ u"color"_q, state.color.name(QColor::HexRgb) },
		{ u"textColor"_q, state.textColor.name(QColor::HexRgb) },
		{ u"position"_q, state.position },
		{ u"iconCustomEmojiId"_q, state.args.iconCustomEmojiId
			? QString::number(state.args.iconCustomEmojiId)
			: QString() },
		{ u"iconGeneration"_q, QString::number(state.iconGeneration) },
	});
}

void Panel::applyExternalShellFullscreen(bool fullscreen) {
	if (!_externalShell || !_webview) {
		return;
	}
	_webview->window.setFullscreen(fullscreen);
}

void Panel::requestExternalShellButtonEmoji(const QString &name) {
	auto *state = (name == u"main"_q)
		? &_externalMainButton
		: (name == u"secondary"_q)
		? &_externalSecondaryButton
		: nullptr;
	if (!state || !_externalShell) {
		return;
	}
	const auto generation = state->iconGeneration;
	const auto responseName = name;
	const auto weak = base::make_weak(this);
	auto send = [=](QImage image = QImage()) {
		const auto panel = weak.get();
		if (!panel) {
			return;
		}
		const auto *current = (responseName == u"main"_q)
			? &panel->_externalMainButton
			: &panel->_externalSecondaryButton;
		if (current->iconGeneration != generation) {
			return;
		}
		auto data = QJsonObject{
			{ u"name"_q, responseName },
			{ u"generation"_q, QString::number(generation) },
		};
		if (!image.isNull()) {
			data.insert(
				u"icon"_q,
				SerializeRasterAsset(
					image,
					QSize(
						kExternalShellButtonIconSize,
						kExternalShellButtonIconSize)));
		}
		panel->sendExternalShellMethod("setButtonIcon", data);
	};
	if (!state->args.isVisible || !state->args.iconCustomEmojiId) {
		send();
		return;
	}
	_delegate->botResolveButtonEmoji({
		.customEmojiId = state->args.iconCustomEmojiId,
		.textColor = state->textColor,
		// Custom emoji take a logical size, rasterize them as other assets.
		.size = int(std::ceil(kExternalShellButtonIconSize
			* ExternalShellAssetRatio()
			/ double(style::DevicePixelRatio()))),
		.callback = std::move(send),
	});
}

void Panel::sendExternalShellMenu() {
	const auto &downloads = _delegate->botDownloads(true);
	const auto items = BuildSharedPanelMenuItems({
		.downloads = &downloads,
		.hasSettings = _webview && _webview->window.widget() && _hasSettingsButton,
		.hasOpenInBrowser = IsHttpUrl(_externalUrl),
		.buttons = _menuButtons,
	});
	sendExternalShellMethod("setMenu", {
		{ u"items"_q, SerializeSharedPanelMenu(items) },
	});
}

void Panel::sendExternalShellAssets() {
	const auto &downloads = _delegate->botDownloads(true);
	const auto items = BuildSharedPanelMenuItems({
		.downloads = &downloads,
		.hasSettings = _webview && _webview->window.widget() && _hasSettingsButton,
		.hasOpenInBrowser = IsHttpUrl(_externalUrl),
		.buttons = _menuButtons,
	});
	auto icons = QJsonObject();
	CollectSharedPanelMenuIcons(items, icons);
	sendExternalShellMethod("setAssets", {
		{ u"icons"_q, icons },
		{ u"titleMenuIcon"_q,
			SerializeStyleIconAsset(
				st::separatePanelMenu.icon,
				st::boxTitleCloseFg) },
		{ u"verifiedBadge"_q, SerializeVerifiedBadgeAsset() },
		{ u"menuPalette"_q, LinuxShell::MenuPalette() },
	});
}

void Panel::handleExternalShellMenuAction(const QString &id) {
	DispatchSharedPanelMenuAction(id, {
		.minimize = [=] {
			minimize();
		},
		.settings = [=] {
			_lastUserInteraction = crl::now();
			postEvent("settings_button_pressed");
		},
		.reload = [=] {
			if (_webview && _webview->window.widget()) {
				sendExternalShellMethod("reloadFrame", {});
			} else {
				const auto params = _delegate->botThemeParams();
				resetExternalShellIdentity();
				if (!createWebview(params)) {
					return;
				}
				showWebviewProgress();
				updateThemeParams(params);
				NavigateToExternalShellTop(&_webview->window);
			}
		},
		.openInBrowser = [=] {
			if (IsHttpUrl(_externalUrl)) {
				File::OpenUrl(SanitizeExternalBrowserUrl(_externalUrl));
			}
		},
		.terms = [=] {
			_delegate->botOpenTermsOfService();
		},
		.privacy = [=] {
			_delegate->botOpenPrivacyPolicy();
		},
		.menuButton = [=](MenuButton button) {
			_delegate->botHandleMenuButton(button);
		},
		.download = [=](uint32 downloadId, DownloadsAction type) {
			_delegate->botDownloadsAction(downloadId, type);
		},
	});
}

void Panel::sendExternalShellChrome() {
	sendExternalShellMethod("setChrome", {
		{ u"backVisible"_q, _externalBackVisible },
		{ u"badgeVisible"_q, _externalTitleBadgeVisible },
	});
}

void Panel::setWebviewBlocked(bool blocked) {
	const auto was = (_webviewBlockCount > 0);
	if (blocked) {
		++_webviewBlockCount;
	} else if (_webviewBlockCount > 0) {
		--_webviewBlockCount;
	}
	const auto now = (_webviewBlockCount > 0);
	if (was != now && _webview) {
		_webview->window.setInputBlocked(now);
	}
}

void Panel::closeExternalShellPopup() {
	if (const auto close = base::take(_closeExternalShellPopup)) {
		close();
	}
}

void Panel::showExternalShellError(TextWithEntities text) {
	const auto anchor = externalShellAnchor();
	invalidateExternalShellSession();
	_progress = nullptr;
	_webviewProgress = false;
	base::take(_webview);
	_externalWebviewParent = nullptr;
	_webviewParent = nullptr;
	closeExternalShellPopup();
	if (!_externalLayer) {
		showCriticalError(text);
		return;
	}
	_externalLayer->setAnchor(anchor.outerSize, anchor.transientParent);
	const auto weak = base::make_weak(this);
	const auto botClosed = std::make_shared<bool>(false);
	const auto closeBot = [=] {
		if (*botClosed) {
			return;
		}
		*botClosed = true;
		if (const auto panel = weak.get()) {
			panel->requestClose();
		}
	};
	const auto fallbackUrl = SanitizeExternalBrowserUrl(_externalUrl);
	auto box = IsHttpUrl(fallbackUrl)
		? Ui::MakeConfirmBox({
			.text = std::move(text),
			.confirmed = [=](Fn<void()> close) {
				File::OpenUrl(fallbackUrl);
				close();
				closeBot();
			},
			.cancelled = [=](Fn<void()> close) {
				close();
				closeBot();
			},
			.confirmText = u"在浏览器中打开"_q,
			.cancelText = tr::lng_box_ok(),
		})
		: Ui::MakeInformBox({
			.text = std::move(text),
			.confirmed = [=](Fn<void()> close) {
				close();
				closeBot();
			},
		});
	box->boxClosing() | rpl::on_next(closeBot, box->lifetime());
	_externalLayer->showBox(
		std::move(box),
		LayerOption::CloseOther,
		anim::type::normal);
}

Panel::ExternalShellAnchor Panel::externalShellAnchor() const {
	if (!_webview) {
		return {};
	}
	auto popupAnchor = _webview->window.popupAnchor();
	auto result = ExternalShellAnchor{
		.outerSize = std::move(popupAnchor.outerSize),
		.transientParent = CompatibleForeignParent(
			std::move(popupAnchor.transientParent)),
	};
	if (!result.transientParent && !result.outerSize) {
		return {};
	}
	return result;
}

QWidget *Panel::webviewWindowForPopup() const {
	const auto widget = _webview ? _webview->window.widget() : nullptr;
	return widget ? widget->window() : nullptr;
}

void Panel::showPopup(
		Webview::PopupArgs &&args,
		Fn<void(Webview::PopupResult)> done) {
	if (_externalShell) {
		const auto anchor = externalShellAnchor();
		args.transientParent = anchor.transientParent;
		args.parent = nullptr;
	}
	setWebviewBlocked(true);
	const auto weak = base::make_weak(this);
	// WHY: never block here, a nested event loop would run the deferred
	// close of this panel under the running webview callback.
	auto close = Webview::ShowPopupAsync(
		std::move(args),
		[=, done = std::move(done)](
				Webview::PopupResult result) mutable {
			if (weak) {
				weak->setWebviewBlocked(false);
			}
			if (done) {
				done(std::move(result));
			}
		},
		true);
	if (_externalShell) {
		_closeExternalShellPopup = std::move(close);
	}
}

void Panel::createWebviewBottom() {
	_webviewBottom = std::make_unique<RpWidget>(_widget.get());
	const auto bottom = _webviewBottom.get();
	bottom->setVisible(!_fullscreen.current());

	const auto &padding = st::paymentsPanelPadding;
	const auto label = CreateChild<FlatLabel>(
		_webviewBottom.get(),
		_bottomText.value(),
		st::paymentsWebviewBottom);
	_webviewBottomLabel = label;

	const auto height = padding.top()
		+ label->heightNoMargins()
		+ padding.bottom();
	rpl::combine(
		_webviewBottom->widthValue(),
		label->widthValue()
	) | rpl::on_next([=](int outerWidth, int width) {
		label->move((outerWidth - width) / 2, padding.top());
	}, label->lifetime());
	label->show();
	_webviewBottom->resize(_webviewBottom->width(), height);

	rpl::combine(
		_webviewParent->geometryValue() | rpl::map([=] {
			return _widget->innerGeometry();
		}),
		bottom->heightValue()
	) | rpl::on_next([=](QRect inner, int height) {
		bottom->move(inner.x(), inner.y() + inner.height() - height);
		bottom->resizeToWidth(inner.width());
		layoutButtons();
	}, bottom->lifetime());
}

bool Panel::createWebview(const Webview::ThemeParams &params) {
	auto container = (RpWidget*)nullptr;
	if (_externalShell) {
		_externalWebviewParent = std::make_unique<RpWidget>();
		container = _externalWebviewParent.get();
	} else {
		auto outer = base::make_unique_q<RpWidget>(_widget.get());
		container = outer.get();
		_widget->showInner(std::move(outer));
	}
	_webviewParent = container;

	_headerColorReceived = false;
	_bodyColorReceived = false;
	_bottomColorReceived = false;
	_headerColorLifetime.destroy();
	_bodyColorLifetime.destroy();
	_bottomBarColorLifetime.destroy();
	_externalShellColorState = {};
	_bottomBarColor = std::nullopt;
	_widget->overrideBottomBarColor(std::nullopt);
	updateColorOverrides(params);
	if (!_externalShell) {
		createWebviewBottom();
	}

	if (!_externalShell) {
		container->show();
	}
	_externalWindowCloseRequested = false;
	const auto pinnedSslSpec = (_allowInsecureSsl
		&& !_allowInsecureSslHost.isEmpty())
		? _allowInsecureSslHost
		: QString();
	const auto allowPinnedSsl = !pinnedSslSpec.isEmpty();
	_webview = std::make_unique<WebviewWithLifetime>(
		container,
		Webview::WindowConfig{
			.opaqueBg = params.bodyBg,
			.storageId = _storageId,
			.allowThirdPartyCookies = _externalShell,
			.allowInsecureSsl = allowPinnedSsl,
			.allowInsecureSslHost = pinnedSslSpec,
			.mode = _externalShell
				? Webview::WindowMode::External
				: Webview::WindowMode::Embedded,
			.windowStyle = _externalShell
				? Webview::WindowStyle::Frameless
				: Webview::WindowStyle::Default,
			.windowMargins = _externalShell
				? LinuxShell::Unscaled(st::botWebViewShellShadowPadding)
				: QMargins(),
			.initialSize = _externalShell
				? LinuxShell::WindowSize(st::botWebViewPanelSize)
				: QSize(),
			.shellMessageToken = _externalShell
				? _externalShellToken
				: QString(),
		});
	const auto raw = &_webview->window;

	const auto bottom = _webviewBottom.get();
	QObject::connect(container, &QObject::destroyed, [=] {
		_enterpriseFailoverTimer.cancel();
		if (_webview && &_webview->window == raw) {
			if (_externalShell) {
				_externalShellBootstrapped = false;
				++_externalShellGeneration;
			}
			base::take(_webview);
			if (_webviewProgress) {
				hideWebviewProgress();
				if (_progress && !_progress->shown) {
					_progress = nullptr;
				}
			}
		}
		if (_webviewBottom.get() == bottom) {
			_webviewBottomLabel = nullptr;
			_webviewBottom = nullptr;
			_secondaryButton = nullptr;
			_mainButton = nullptr;
			_bottomButtonsBg = nullptr;
		}
	});
	if (!raw->widget()) {
		return false;
	}

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
	if (!_externalShell) {
		_widget->allowChildFullScreenControls(
			!raw->widget()->inherits("QWindowContainer"));
	}
#endif // !Q_OS_WIN && !Q_OS_MACOS

	raw->setInteractionHandler([=] {
		_lastUserInteraction = crl::now();
	});
	raw->setExternalWindowCloseHandler([=] {
		if (!_externalShell
			|| !_webview
			|| &_webview->window != raw) {
			return;
		}
		_externalWindowCloseRequested = true;
		invalidateExternalShellSession();
		requestClose();
	});
	raw->setFullscreenChangedHandler([=](bool fullscreen) {
		if (_externalShell && _webview && &_webview->window == raw) {
			_fullscreen = fullscreen;
		}
	});

	QObject::connect(raw->widget(), &QObject::destroyed, [=] {
		const auto parent = _webviewParent.data();
		if (!_webview
			|| &_webview->window != raw
			|| (_externalShell && _externalWindowCloseRequested)
			|| (!_externalShell
				&& (!parent || _widget->inner() != parent))) {
			// If we destroyed _webview ourselves,
			// or if we changed _widget->inner ourselves,
			// we don't show any message, nothing crashed.
			return;
		}
		if (_externalShell) {
			invalidateExternalShellSession();
		}
		crl::on_main(this, [=] {
			if (!_webview || &_webview->window != raw || _closeRequested) {
				return;
			}
			if (_externalShell) {
				showExternalShellError({ tr::lng_bot_webview_crashed(tr::now) });
			} else {
				showCriticalError({ tr::lng_bot_webview_crashed(tr::now) });
			}
		});
	});

	if (_externalShell) {
		applyExternalShellFullscreen(_fullscreen.current());
	} else {
		rpl::combine(
			container->geometryValue(),
			_footerHeight.value()
		) | rpl::on_next([=](QRect geometry, int footer) {
			if (const auto view = raw->widget()) {
				view->setGeometry(geometry.marginsRemoved({ 0, 0, 0, footer }));
				crl::on_main(view, [=] {
					sendViewport();
					InvokeQueued(view, [=] { sendViewport(); });
				});
			}
		}, _webview->lifetime);
		raw->widget()->show();
	}

	raw->setMessageHandler([=](Webview::Message message) {
		if (_closeRequested) {
			return;
		} else if (message.text.size() > size_t(kMaxNativeMessageBytes)) {
			LogNativeMessageRejected(
				u"payload too large"_q,
				quint64(message.text.size()));
			return;
		}
		const auto bytes = QByteArray::fromRawData(
			message.text.data(),
			int(message.text.size()));
		const auto parsed = ParseNativeMessage(
			bytes,
			QString::fromStdString(message.sourceUrl),
			_externalShell,
			_externalShellToken);
		if (!parsed) {
			return;
		}
		if (_sameOrigin
			&& parsed->source != NativeMessageSource::ExternalShell
			&& !OriginsMatch(parsed->origin, _initialOrigin)) {
			LogNativeMessageRejected(
				u"bad webapp origin"_q,
				quint64(message.text.size()),
				parsed->command);
			return;
		}
		const auto &command = parsed->command;
		const auto &arguments = parsed->arguments;
		if (parsed->source == NativeMessageSource::ExternalShell) {
			if (!_externalShell || !_externalShellBootstrapped) {
				return;
			}
			if (command == "shell_close") {
				if (_closeNeedConfirmation) {
					scheduleCloseWithConfirmation();
				} else {
					requestClose();
				}
			} else if (command == "shell_minimize") {
				minimize();
			} else if (command == "shell_menu_request") {
				if (_webviewBlockCount <= 0) {
					sendExternalShellAssets();
					sendExternalShellMenu();
				}
			} else if (command == "shell_menu_action") {
				if (_webviewBlockCount <= 0) {
					handleExternalShellMenuAction(arguments["id"].toString());
				}
			} else if (command == "shell_request_button_icon") {
				const auto name = arguments["name"];
				if (name.isString()) {
					requestExternalShellButtonEmoji(name.toString());
				}
			}
			return;
		}
		if (command == "web_app_close") {
			requestClose();
		} else if (command == "web_app_data_send") {
			sendDataMessage(arguments);
		} else if (command == "web_app_switch_inline_query") {
			switchInlineQueryMessage(arguments);
		} else if (command == "web_app_setup_main_button") {
			processButtonMessage(_mainButton, arguments);
		} else if (command == "web_app_setup_secondary_button") {
			processButtonMessage(_secondaryButton, arguments);
		} else if (command == "web_app_setup_back_button") {
			processBackButtonMessage(arguments);
		} else if (command == "web_app_setup_settings_button") {
			processSettingsButtonMessage(arguments);
		} else if (command == "web_app_request_theme") {
			_themeUpdateForced.fire({});
		} else if (command == "web_app_request_viewport") {
			sendViewport();
		} else if (command == "web_app_request_safe_area") {
			sendSafeArea();
		} else if (command == "web_app_request_content_safe_area") {
			sendContentSafeArea();
		} else if (command == "web_app_request_fullscreen") {
			if (_fullscreen.current()) {
				sendFullScreen();
			} else if (_externalShell) {
				applyExternalShellFullscreen(true);
			} else {
				_fullscreen = true;
			}
		} else if (command == "web_app_request_file_download") {
			processDownloadRequest(arguments);
		} else if (command == "web_app_exit_fullscreen") {
			if (!_fullscreen.current()) {
				sendFullScreen();
			} else if (_externalShell) {
				applyExternalShellFullscreen(false);
			} else {
				_fullscreen = false;
			}
		} else if (command == "web_app_check_home_screen") {
			postEvent("home_screen_checked", QJsonObject{
				{ u"status"_q, u"unsupported"_q },
			});
		} else if (command == "web_app_start_accelerometer") {
			postEvent("accelerometer_failed", QJsonObject{
				{ u"error"_q, u"UNSUPPORTED"_q },
			});
		} else if (command == "web_app_start_device_orientation") {
			postEvent("device_orientation_failed", QJsonObject{
				{ u"error"_q, u"UNSUPPORTED"_q },
			});
		} else if (command == "web_app_start_gyroscope") {
			postEvent("gyroscope_failed", QJsonObject{
				{ u"error"_q, u"UNSUPPORTED"_q },
			});
		} else if (command == "web_app_check_location") {
			postEvent("location_checked", QJsonObject{
				{ u"available"_q, false },
			});
		} else if (command == "web_app_request_location") {
			postEvent("location_requested", QJsonObject{
				{ u"available"_q, false },
			});
		} else if (command == "web_app_biometry_get_info") {
			postEvent("biometry_info_received", QJsonObject{
				{ u"available"_q, false },
			});
		} else if (command == "web_app_open_tg_link") {
			openTgLink(arguments);
		} else if (command == "web_app_open_link") {
			openExternalLink(arguments);
		} else if (command == "web_app_open_invoice") {
			openInvoice(arguments);
		} else if (command == "web_app_open_popup") {
			openPopup(arguments);
		} else if (command == "web_app_open_scan_qr_popup") {
			openScanQrPopup(arguments);
		} else if (command == "web_app_share_to_story") {
			processShareToStory(arguments);
		} else if (command == "web_app_request_write_access") {
			requestWriteAccess();
		} else if (command == "web_app_request_phone") {
			requestPhone();
		} else if (command == "web_app_invoke_custom_method") {
			invokeCustomMethod(arguments);
		} else if (command == "web_app_setup_closing_behavior") {
			setupClosingBehaviour(arguments);
		} else if (command == "web_app_read_text_from_clipboard") {
			requestClipboardText(arguments);
		} else if (command == "web_app_set_header_color") {
			processHeaderColor(arguments);
		} else if (command == "web_app_set_background_color") {
			processBackgroundColor(arguments);
		} else if (command == "web_app_set_bottom_bar_color") {
			processBottomBarColor(arguments);
		} else if (command == "web_app_send_prepared_message") {
			processSendMessageRequest(arguments);
		} else if (command == "web_app_request_chat") {
			processRequestChat(arguments);
		} else if (command == "web_app_set_emoji_status") {
			processEmojiStatusRequest(arguments);
		} else if (command == "web_app_request_emoji_status_access") {
			processEmojiStatusAccessRequest();
		} else if (command == "web_app_device_storage_save_key") {
			processStorageSaveKey(arguments);
		} else if (command == "web_app_device_storage_get_key") {
			processStorageGetKey(arguments);
		} else if (command == "web_app_device_storage_clear") {
			processStorageClear(arguments);
		} else if (command == "web_app_secure_storage_save_key") {
			secureStorageFailed(arguments);
		} else if (command == "web_app_secure_storage_get_key") {
			secureStorageFailed(arguments);
		} else if (command == "web_app_secure_storage_restore_key") {
			secureStorageFailed(arguments);
		} else if (command == "web_app_secure_storage_clear") {
			secureStorageFailed(arguments);
		} else if (command == "web_app_verify_age") {
			const auto passed = arguments["passed"];
			const auto detected = arguments["age"];
			const auto valid = passed.isBool()
				&& passed.toBool()
				&& detected.isDouble();
			const auto age = valid
				? int(std::floor(detected.toDouble()))
				: 0;
			_delegate->botVerifyAge(age);
		} else if (command == "share_score") {
			_delegate->botHandleMenuButton(MenuButton::ShareGame);
		}
	});

	raw->setNavigationPolicyHandler([=](const QString &uri, bool newWindow) {
		if (_delegate->botHandleLocalUri(uri, false)) {
			return false;
		} else if (newWindow) {
			if (IsHttpUrl(uri) && _delegate->botValidateExternalLink(uri)) {
				const auto safeUrl = SanitizeExternalBrowserUrl(uri);
				if (IsHttpUrl(safeUrl)) {
					crl::on_main(this, [=] {
						requestOpenLink(safeUrl, [=] {
							File::OpenUrl(safeUrl);
						});
					});
				}
			} else {
				LOG(("BotWebView Error: Blocked unsafe newWindow uri."));
			}
			return false;
		}
		const auto trimmed = uri.trimmed();
		if (IsHttpUrl(trimmed)
			|| trimmed.compare(u"about:blank"_q, Qt::CaseInsensitive) == 0) {
			return true;
		}
		LOG(("BotWebView Error: Blocked non-HTTP webview navigation."));
		return false;
	});
	raw->setNavigationStartHandler([=] {
		showWebviewProgress();
	});
	raw->setNavigationDoneHandler([=](bool success) {
		hideWebviewProgress();
		if (!_externalShell) {
			if (!success
				&& !_enterpriseFailoverTriggered
				&& _routeMode == u"enterprise_first"_q
				&& IsHttpUrl(_fallbackUrl)) {
				triggerEnterpriseFailover(u"navigation_error"_q);
				return;
			}
			if (success) {
				_primaryNavigationDone = true;
				_enterpriseFailoverTimer.cancel();
			}
		}
		if (_externalShell && !_externalShellBootstrapped) {
			if (!success) {
				invalidateExternalShellSession();
				crl::on_main(this, [=] {
					if (_externalShell && _webview && &_webview->window == raw) {
						showExternalShellError({
							tr::lng_bot_webview_failed(tr::now),
						});
					}
				});
				return;
			}
			_externalShellBootstrapped = true;
			installExternalShellDocument();
			sendExternalShellBootstrap();
		}
	});
	if (_externalShell) {
		raw->setDialogHandler([=](Webview::DialogArgs args) {
			const auto anchor = externalShellAnchor();
			args.transientParent = anchor.transientParent;
			args.parent = nullptr;
			setWebviewBlocked(true);
			const auto weak = base::make_weak(this);
			const auto guard = gsl::finally([=] {
				if (weak) {
					weak->setWebviewBlocked(false);
				}
			});
			return Webview::DefaultDialogHandler(std::move(args));
		});
		raw->setAsyncDialogHandler([=](
				Webview::DialogArgs args,
				std::function<void(Webview::DialogResult)> done) {
			const auto anchor = externalShellAnchor();
			args.transientParent = anchor.transientParent;
			args.parent = nullptr;
			setWebviewBlocked(true);
			const auto weak = base::make_weak(this);
			_closeExternalShellPopup = Webview::DefaultDialogHandlerAsync(
				std::move(args),
				[=, done = std::move(done)](
						Webview::DialogResult result) mutable {
					if (weak) {
						weak->setWebviewBlocked(false);
					}
					done(std::move(result));
				},
				true);
			return true;
		});
	} else {
		raw->setDialogHandler([=](Webview::DialogArgs args) {
			if (_closeRequested) {
				return Webview::DialogResult();
			}
			setWebviewBlocked(true);
			const auto weak = base::make_weak(this);
			const auto guard = gsl::finally([=] {
				if (weak) {
					weak->setWebviewBlocked(false);
				}
			});
			return Webview::DefaultDialogHandler(std::move(args));
		});
	}
	raw->setPermissionHandler([=](
			Webview::PermissionType type,
			Fn<void(bool)> done) {
		requestPermission(type, std::move(done));
	});

	auto initScript = QByteArray(R"(
window.TelegramWebviewProxy = {
postEvent: function(eventType, eventData) {
	if (window.external && window.external.invoke) {
		window.external.invoke(JSON.stringify([eventType, eventData]));
	}
}
};)");
		raw->init(initScript);

	if (!_webview) {
		return false;
	}

	if (!_externalShell) {
		layoutButtons();
		setupProgressGeometry();
	}

	base::qt_signal_producer(
		qApp,
		&QGuiApplication::focusWindowChanged
	) | rpl::filter([=](QWindow *focused) {
		const auto handle = _widget->window()->windowHandle();
		const auto widget = _webview ? _webview->window.widget() : nullptr;
		return widget
			&& !widget->isHidden()
			&& handle
			&& (focused == handle);
	}) | rpl::on_next([=] {
		_webview->window.focus();
	}, _webview->lifetime);

	return true;
}

void Panel::sendViewport() {
	if (_externalShell) {
		sendExternalShellMethod("sendViewport", {});
		return;
	}
	postEvent("viewport_changed", "{ "
		"height: window.innerHeight, "
		"is_state_stable: true, "
		"is_expanded: true }");
}

void Panel::sendFullScreen() {
	postEvent("fullscreen_changed", QJsonObject{
		{ u"is_fullscreen"_q, _fullscreen.current() },
	});
}

void Panel::sendSafeArea() {
	postEvent("safe_area_changed", QJsonObject{
		{ u"top"_q, 0 },
		{ u"right"_q, 0 },
		{ u"bottom"_q, 0 },
		{ u"left"_q, 0 },
	});
}

void Panel::sendContentSafeArea() {
	const auto shift = st::separatePanelClose.rippleAreaPosition.y();
	const auto top = _fullscreen.current()
		? (shift + st::fullScreenPanelClose.height + (shift / 2))
		: 0;
	const auto scaled = top * style::DevicePixelRatio();
	auto report = 0;
	if (_externalShell) {
		report = LinuxShell::Unscaled(top);
	} else if (const auto screen = QGuiApplication::primaryScreen()) {
		const auto dpi = screen->logicalDotsPerInch();
		const auto ratio = screen->devicePixelRatio();
		const auto base = style::BaseDpi();
		const auto systemScreenScale = dpi * ratio / base;
		report = int(base::SafeRound(scaled / systemScreenScale));
	}
	postEvent("content_safe_area_changed", QJsonObject{
		{ u"top"_q, report },
		{ u"right"_q, 0 },
		{ u"bottom"_q, 0 },
		{ u"left"_q, 0 },
	});
}

void Panel::setTitle(rpl::producer<QString> title) {
	if (!_externalShell) {
		_widget->setTitle(std::move(title));
		return;
	}
	std::move(title) | rpl::on_next([=](const QString &title) {
		_externalTitle = title;
		sendExternalShellMethod("setTitle", {
			{ u"title"_q, title },
			{ u"windowTitle"_q, MiniAppWindowTitle(title) },
		});
	}, _widget->lifetime());
}

void Panel::sendDataMessage(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto data = args["data"].toString();
	if (data.isEmpty()) {
		LOG(("BotWebView Error: Bad 'data' in sendDataMessage."));
		requestClose();
		return;
	}
	_delegate->botSendData(data.toUtf8());
}

void Panel::switchInlineQueryMessage(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	} else if (!args.contains("query")) {
		LOG(("BotWebView Error: No 'query' in switchInlineQueryMessage."));
		requestClose();
		return;
	}
	const auto query = args["query"].toString();
	const auto valid = base::flat_set<QString>{
		u"users"_q,
		u"bots"_q,
		u"groups"_q,
		u"channels"_q,
	};
	const auto typeArray = args["chat_types"].toArray();
	auto types = std::vector<QString>();
	for (const auto &value : typeArray) {
		const auto type = value.toString();
		if (valid.contains(type)) {
			types.push_back(type);
		} else {
			LOG(("BotWebView Error: "
				"Bad chat type in switchInlineQueryMessage: %1.").arg(type));
			types.clear();
			break;
		}
	}
	_delegate->botSwitchInlineQuery(types, query);
}

void Panel::processSendMessageRequest(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto id = args["id"].toString();
	auto callback = crl::guard(this, [=](QString error) {
		if (error.isEmpty()) {
			postEvent("prepared_message_sent");
		} else {
			postEvent("prepared_message_failed", QJsonObject{
				{ u"error"_q, error },
			});
		}
	});
	_delegate->botSendPreparedMessage({
		.id = id,
		.callback = std::move(callback),
	});
}

void Panel::processRequestChat(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto requestId = args["req_id"].toString();
	if (requestId.isEmpty()) {
		return;
	}
	auto callback = crl::guard(this, [=](QString error) {
		if (error.isEmpty()) {
			postEvent("requested_chat_sent", QJsonObject{
				{ u"req_id"_q, requestId },
			});
		} else {
			postEvent("requested_chat_failed", QJsonObject{
				{ u"req_id"_q, requestId },
				{ u"error"_q, error },
			});
		}
	});
	_delegate->botRequestChat({
		.requestId = requestId,
		.callback = std::move(callback),
	});
}

void Panel::processEmojiStatusRequest(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto emojiId = args["custom_emoji_id"].toString().toULongLong();
	const auto duration = TimeId(base::SafeRound(
		args["duration"].toDouble()));
	if (!emojiId) {
		postEvent("emoji_status_failed", QJsonObject{
			{ u"error"_q, u"SUGGESTED_EMOJI_INVALID"_q },
		});
		return;
	} else if (duration < 0) {
		postEvent("emoji_status_failed", QJsonObject{
			{ u"error"_q, u"DURATION_INVALID"_q },
		});
		return;
	}
	auto callback = crl::guard(this, [=](QString error) {
		if (error.isEmpty()) {
			postEvent("emoji_status_set");
		} else {
			postEvent("emoji_status_failed", QJsonObject{
				{ u"error"_q, error },
			});
		}
	});
	_delegate->botSetEmojiStatus({
		.customEmojiId = emojiId,
		.duration = duration,
		.callback = std::move(callback),
	});
}

void Panel::processEmojiStatusAccessRequest() {
	auto callback = crl::guard(this, [=](bool allowed) {
		postEvent("emoji_status_access_requested", QJsonObject{
			{ u"status"_q, allowed ? u"allowed"_q : u"cancelled"_q },
		});
	});
	_delegate->botRequestEmojiStatusAccess(std::move(callback));
}

void Panel::processStorageSaveKey(const QJsonObject &args) {
	const auto keyObject = args["key"];
	const auto valueObject = args["value"];
	const auto key = keyObject.toString();
	if (!keyObject.isString()) {
		deviceStorageFailed(args, u"KEY_INVALID"_q);
	} else if (valueObject.isNull()) {
		_delegate->botStorageWrite(key, std::nullopt);
		replyDeviceStorage(args, u"device_storage_key_saved"_q, {});
	} else if (!valueObject.isString()) {
		deviceStorageFailed(args, u"VALUE_INVALID"_q);
	} else if (_delegate->botStorageWrite(key, valueObject.toString())) {
		replyDeviceStorage(args, u"device_storage_key_saved"_q, {});
	} else {
		deviceStorageFailed(args, u"QUOTA_EXCEEDED"_q);
	}
}

void Panel::processStorageGetKey(const QJsonObject &args) {
	const auto keyObject = args["key"];
	const auto key = keyObject.toString();
	if (!keyObject.isString()) {
		deviceStorageFailed(args, u"KEY_INVALID"_q);
	} else {
		const auto value = _delegate->botStorageRead(key);
		replyDeviceStorage(args, u"device_storage_key_received"_q, {
			{ u"value"_q, value ? QJsonValue(*value) : QJsonValue::Null },
		});
	}
}

void Panel::processStorageClear(const QJsonObject &args) {
	_delegate->botStorageClear();
	replyDeviceStorage(args, u"device_storage_cleared"_q, {});
}

void Panel::replyDeviceStorage(
		const QJsonObject &args,
		const QString &event,
		QJsonObject response) {
	response[u"req_id"_q] = args[u"req_id"_q];
	postEvent(event, response);
}

void Panel::deviceStorageFailed(const QJsonObject &args, QString error) {
	replyDeviceStorage(args, u"device_storage_failed"_q, {
		{ u"error"_q, error },
	});
}

void Panel::secureStorageFailed(const QJsonObject &args) {
	postEvent(u"secure_storage_failed"_q, QJsonObject{
		{ u"req_id"_q, args["req_id"] },
		{ u"error"_q, u"UNSUPPORTED"_q },
	});
}

void Panel::openTgLink(const QJsonObject &args) {
	if (args.isEmpty()) {
		LOG(("BotWebView Error: Bad arguments in 'web_app_open_tg_link'."));
		requestClose();
		return;
	}
	const auto path = args["path_full"].toString();
	if (path.isEmpty()) {
		LOG(("BotWebView Error: Bad 'path_full' in 'web_app_open_tg_link'."));
		requestClose();
		return;
	}
	_delegate->botHandleLocalUri("https://aiwl2027.com" + path, true);
}

void Panel::openExternalLink(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto iv = args["try_instant_view"].toBool();
	const auto url = args["url"].toString();
	if (!_delegate->botValidateExternalLink(url)) {
		LOG(("BotWebView Error: Bad url in openExternalLink."));
		requestClose();
		return;
	}
	const auto open = [=] {
		if (iv) {
			_delegate->botOpenIvLink(url);
		} else {
			File::OpenUrl(url);
		}
	};
	requestOpenLink(url, open);
}

void Panel::requestOpenLink(const QString &url, Fn<void()> open) {
	if (allowOpenLink()) {
		open();
	} else {
		confirmExternalLink(url, std::move(open));
	}
}

void Panel::confirmExternalLink(const QString &url, Fn<void()> open) {
	if (!_webview) {
		return;
	}
	using Button = Webview::PopupArgs::Button;
	const auto parsed = QUrl(url);
	const auto weak = base::make_weak(this);
	showPopup({
		.parent = webviewWindowForPopup(),
		.title = tr::lng_open_this_link(tr::now),
		.text = (parsed.isValid()
			? QString::fromUtf8(parsed.toEncoded())
			: url),
		.buttons = {
			{ .id = "open", .text = tr::lng_open_link(tr::now) },
			{ .id = "cancel", .type = Button::Type::Cancel },
		},
	}, [=](Webview::PopupResult result) {
		if (weak && result.id == "open") {
			open();
		}
	});
}

void Panel::openInvoice(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto slug = args["slug"].toString();
	if (slug.isEmpty()) {
		LOG(("BotWebView Error: Bad 'slug' in openInvoice."));
		requestClose();
		return;
	}
	_delegate->botHandleInvoice(slug);
}

void Panel::openPopup(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	using Button = Webview::PopupArgs::Button;
	using Type = Button::Type;
	const auto message = args["message"].toString();
	const auto types = base::flat_map<QString, Button::Type>{
		{ "default", Type::Default },
		{ "ok", Type::Ok },
		{ "close", Type::Close },
		{ "cancel", Type::Cancel },
		{ "destructive", Type::Destructive },
	};
	const auto buttonArray = args["buttons"].toArray();
	auto buttons = std::vector<Webview::PopupArgs::Button>();
	for (const auto button : buttonArray) {
		const auto fields = button.toObject();
		const auto i = types.find(fields["type"].toString());
		if (i == end(types)) {
			LOG(("BotWebView Error: Bad 'type' in openPopup buttons."));
			requestClose();
			return;
		}
		buttons.push_back({
			.id = fields["id"].toString(),
			.text = fields["text"].toString(),
			.type = i->second,
		});
	}
	if (message.isEmpty()) {
		LOG(("BotWebView Error: Bad 'message' in openPopup."));
		requestClose();
		return;
	} else if (buttons.empty()) {
		LOG(("BotWebView Error: Bad 'buttons' in openPopup."));
		requestClose();
		return;
	}
	const auto weak = base::make_weak(this);
	showPopup({
		.parent = webviewWindowForPopup(),
		.title = args["title"].toString(),
		.text = message,
		.buttons = std::move(buttons),
	}, [=](Webview::PopupResult result) {
		if (!weak) {
			return;
		} else if (result.id) {
			_lastUserInteraction = crl::now();
		}
		postEvent("popup_closed", result.id
			? QJsonObject{ { u"button_id"_q, *result.id } }
			: EventData());
	});
}

void Panel::openScanQrPopup(const QJsonObject &args) {
	showPopup({
		.parent = webviewWindowForPopup(),
		.text = tr::lng_bot_no_scan_qr(tr::now),
		.buttons = { {
			.id = "ok",
			.text = tr::lng_box_ok(tr::now),
			.type = Webview::PopupArgs::Button::Type::Ok,
		}},
	}, [](Webview::PopupResult) {});
}

void Panel::processShareToStory(const QJsonObject &args) {
	const auto mediaUrl = args["media_url"].toString();
	const auto widget = args["widget_link"];
	auto widgetLinkUrl = widget.isObject()
		? widget["url"].toString()
		: QString();
	if (!widgetLinkUrl.startsWith(u"https://"_q, Qt::CaseInsensitive)) {
		widgetLinkUrl = QString();
	}
	const auto widgetLinkName = widgetLinkUrl.isEmpty()
		? QString()
		: widget["name"].toString();
	_delegate->botShareToStory({
		.mediaUrl = mediaUrl,
		.caption = {
			args["text"].toString(),
			TextWithTags::Tags(),
		},
		.widgetLinkUrl = std::move(widgetLinkUrl),
		.widgetLinkName = widgetLinkName,
	});
}

void Panel::requestWriteAccess() {
	if (_inBlockingRequest) {
		replyRequestWriteAccess(false);
		return;
	}
	_inBlockingRequest = true;
	const auto finish = [=](bool allowed) {
		_inBlockingRequest = false;
		replyRequestWriteAccess(allowed);
	};
	const auto weak = base::make_weak(this);
	_delegate->botCheckWriteAccess([=](bool allowed) {
		if (!weak) {
			return;
		} else if (allowed) {
			finish(true);
			return;
		}
		using Button = Webview::PopupArgs::Button;
		if (!_webview) {
			_inBlockingRequest = false;
			return;
		}
		const auto integration = &Ui::Integration::Instance();
		showPopup({
			.parent = webviewWindowForPopup(),
			.title = integration->phraseBotAllowWriteTitle(),
			.text = integration->phraseBotAllowWrite(),
			.buttons = {
				{
					.id = "allow",
					.text = integration->phraseBotAllowWriteConfirm(),
				},
				{ .id = "cancel", .type = Button::Type::Cancel },
			},
		}, [=](Webview::PopupResult result) {
			if (!weak) {
				return;
			} else if (result.id == "allow") {
				_delegate->botAllowWriteAccess(crl::guard(this, finish));
			} else {
				finish(false);
			}
		});
	});
}

void Panel::replyRequestWriteAccess(bool allowed) {
	postEvent("write_access_requested", QJsonObject{
		{ u"status"_q, allowed ? u"allowed"_q : u"cancelled"_q }
	});
}

void Panel::requestPhone() {
	if (_inBlockingRequest) {
		replyRequestPhone(false);
		return;
	}
	_inBlockingRequest = true;
	const auto finish = [=](bool shared) {
		_inBlockingRequest = false;
		replyRequestPhone(shared);
	};
	using Button = Webview::PopupArgs::Button;
	const auto weak = base::make_weak(this);
	if (!_webview) {
		_inBlockingRequest = false;
		return;
	}
	const auto integration = &Ui::Integration::Instance();
	showPopup({
		.parent = webviewWindowForPopup(),
		.title = integration->phraseBotSharePhoneTitle(),
		.text = integration->phraseBotSharePhone(),
		.buttons = {
			{
				.id = "share",
				.text = integration->phraseBotSharePhoneConfirm(),
			},
			{ .id = "cancel", .type = Button::Type::Cancel },
		},
	}, [=](Webview::PopupResult result) {
		if (!weak) {
			return;
		} else if (result.id == "share") {
			_delegate->botSharePhone(crl::guard(this, finish));
		} else {
			finish(false);
		}
	});
}

void Panel::replyRequestPhone(bool shared) {
	postEvent("phone_requested", QJsonObject{
		{ u"status"_q, shared ? u"sent"_q : u"cancelled"_q }
	});
}

void Panel::requestPermission(
		Webview::PermissionType type,
		Fn<void(bool)> done) {
	if (_inBlockingRequest) {
		done(false);
		return;
	}
	_inBlockingRequest = true;
	using Type = Webview::PermissionType;
	using Button = Webview::PopupArgs::Button;
	const auto text = [&] {
		switch (type) {
		case Type::Microphone:
			return tr::lng_bot_allow_microphone(tr::now);
		case Type::Camera:
			return tr::lng_bot_allow_camera(tr::now);
		case Type::CameraAndMicrophone:
			return tr::lng_bot_allow_camera_microphone(tr::now);
		case Type::Geolocation:
			return tr::lng_bot_allow_location(tr::now);
		}
		Unexpected("Type in Panel::requestPermission.");
	}();
	showPopup({
		.parent = webviewWindowForPopup(),
		.text = text,
		.buttons = {
			{
				.id = "allow",
				.text = tr::lng_bot_allow_permission_confirm(tr::now),
			},
			{ .id = "cancel", .type = Button::Type::Cancel },
		},
	}, crl::guard(this, [=](Webview::PopupResult result) {
		_inBlockingRequest = false;
		done(result.id == "allow");
	}));
}

void Panel::invokeCustomMethod(const QJsonObject &args) {
	const auto requestId = args["req_id"];
	if (requestId.isUndefined()) {
		return;
	}
	const auto finish = [=](QJsonObject response) {
		replyCustomMethod(requestId, std::move(response));
	};
	auto callback = crl::guard(this, [=](CustomMethodResult result) {
		if (result) {
			auto error = QJsonParseError();
			const auto parsed = QJsonDocument::fromJson(
				"{ \"result\": " + *result + '}',
				&error);
			if (error.error != QJsonParseError::NoError
				|| !parsed.isObject()
				|| parsed.object().size() != 1) {
				finish({ { u"error"_q, u"Could not parse response."_q } });
			} else {
				finish(parsed.object());
			}
		} else {
			finish({ { u"error"_q, result.error() } });
		}
	});
	const auto params = QJsonDocument(
		args["params"].toObject()
	).toJson(QJsonDocument::Compact);
	_delegate->botInvokeCustomMethod({
		.method = args["method"].toString(),
		.params = params,
		.callback = std::move(callback),
	});
}

void Panel::replyCustomMethod(QJsonValue requestId, QJsonObject response) {
	response["req_id"] = requestId;
	postEvent(u"custom_method_invoked"_q, response);
}

void Panel::requestClipboardText(const QJsonObject &args) {
	const auto requestId = args["req_id"];
	if (requestId.isUndefined()) {
		return;
	}
	auto result = QJsonObject();
	result["req_id"] = requestId;
	if (allowClipboardQuery()) {
		result["data"] = QGuiApplication::clipboard()->text();
	}
	postEvent(u"clipboard_text_received"_q, result);
}

bool Panel::allowOpenLink() {
	if (!_lastUserInteraction
		|| _lastUserInteraction == _openLinkInteraction
		|| _lastUserInteraction + kOpenLinkTimeout < crl::now()) {
		return false;
	}
	_openLinkInteraction = _lastUserInteraction;
	return true;
}

bool Panel::allowClipboardQuery() const {
	if (!_allowClipboardRead) {
		return false;
	}
	const auto now = crl::now();
	return _lastUserInteraction
		&& (_lastUserInteraction + kClipboardReadTimeout >= now);
}

void Panel::scheduleCloseWithConfirmation() {
	if (!_closeWithConfirmationScheduled) {
		_closeWithConfirmationScheduled = true;
		const auto generation = _externalShellGeneration;
		InvokeQueued(_widget.get(), [=] {
			if (_externalShell && generation != _externalShellGeneration) {
				_closeWithConfirmationScheduled = false;
				return;
			}
			closeWithConfirmation();
		});
	}
}

void Panel::closeWithConfirmation() {
	if (!_webview) {
		_closeWithConfirmationScheduled = false;
		requestClose();
		return;
	}
	using Button = Webview::PopupArgs::Button;
	const auto weak = base::make_weak(this);
	const auto integration = &Ui::Integration::Instance();
	showPopup({
		.parent = webviewWindowForPopup(),
		.title = integration->phrasePanelCloseWarning(),
		.text = integration->phrasePanelCloseUnsaved(),
		.buttons = {
			{
				.id = "close",
				.text = integration->phrasePanelCloseAnyway(),
				.type = Button::Type::Destructive,
			},
			{ .id = "cancel", .type = Button::Type::Cancel },
		},
		.ignoreFloodCheck = true,
	}, [=](Webview::PopupResult result) {
		if (!weak) {
			return;
		} else if (result.id == "close") {
			requestClose();
		} else {
			_closeWithConfirmationScheduled = false;
		}
	});
}

void Panel::setupClosingBehaviour(const QJsonObject &args) {
	_closeNeedConfirmation = args["need_confirmation"].toBool();
}

void Panel::requestClose() {
	_closeRequested = true;
	_delegate->botClose();
}

void Panel::processButtonMessage(
		std::unique_ptr<Button> &button,
		const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	if (_externalShell) {
		sendExternalShellButton(
			(&button == &_mainButton) ? "main" : "secondary",
			args);
		return;
	}

	const auto shown = [&] {
		return button && !button->isHidden();
	};
	const auto wasShown = shown();
	const auto guard = gsl::finally([&] {
		if (shown() != wasShown) {
			crl::on_main(this, [=] {
				sendViewport();
			});
		}
	});

	const auto text = args["text"].toString().trimmed();
	const auto iconCustomEmojiId
		= args["icon_custom_emoji_id"].toString().toULongLong();
	const auto visible = args["is_visible"].toBool()
		&& (!text.isEmpty() || iconCustomEmojiId);
	if (!button) {
		if (visible) {
			createButton(button);
			_bottomButtonsBg->show();
		} else {
			return;
		}
	}

	if (const auto bg = ParseColor(args["color"].toString())) {
		button->updateBg(*bg);
	} else {
		button->updateBg(&st::windowBgActive);
	}

	if (const auto fg = ParseColor(args["text_color"].toString())) {
		button->updateFg(*fg);
	} else {
		button->updateFg(&st::windowFgActive);
	}

	button->updateArgs({
		.isActive = args["is_active"].toBool(),
		.isVisible = visible,
		.isProgressVisible = args["is_progress_visible"].toBool(),
		.iconCustomEmojiId = iconCustomEmojiId,
		.text = args["text"].toString(),
	});
	if (button.get() == _secondaryButton.get()) {
		const auto position = ParsePosition(args["position"].toString());
		if (_secondaryPosition != position) {
			_secondaryPosition = position;
			layoutButtons();
		}
	}
}

void Panel::processBackButtonMessage(const QJsonObject &args) {
	const auto visible = args["is_visible"].toBool();
	if (_externalShell) {
		_externalBackVisible = visible;
		sendExternalShellChrome();
		return;
	}
	_backVisible = visible;
	_widget->setBackAllowed(visible);
}

void Panel::processSettingsButtonMessage(const QJsonObject &args) {
	_hasSettingsButton = args["is_visible"].toBool();
	if (_externalShell) {
		sendExternalShellChrome();
		sendExternalShellAssets();
		sendExternalShellMenu();
	}
}

void Panel::processHeaderColor(const QJsonObject &args) {
	_headerColorReceived = true;
	const auto apply = [&](std::optional<QColor> color) {
		if (_externalShell) {
			setExternalShellTitleColor(color);
			sendExternalShellColors(_delegate->botThemeParams());
		} else {
			_widget->overrideTitleColor(color);
			if (_normalMinimizeButton) {
				_normalMinimizeButton->update();
			}
		}
	};
	if (const auto color = ParseColor(args["color"].toString())) {
		apply(*color);
		_headerColorLifetime.destroy();
	} else if (const auto color = LookupNamedColor(
			args["color_key"].toString())) {
		apply((*color)->c);
		_headerColorLifetime = style::PaletteChanged(
		) | rpl::on_next([=] {
			apply((*color)->c);
		});
	} else {
		apply(std::nullopt);
		_headerColorLifetime.destroy();
	}
}

void Panel::overrideBodyColor(std::optional<QColor> color) {
	if (_externalShell) {
		setExternalShellBodyColor(color);
		sendExternalShellColors(_delegate->botThemeParams());
		return;
	}
	_widget->overrideBodyColor(color);
	const auto raw = _webviewBottomLabel.data();
	if (!raw) {
		return;
	} else if (!color) {
		raw->setTextColorOverride(std::nullopt);
		return;
	}
	raw->setTextColorOverride(ComputeContrastColors(*color).control);
}

void Panel::processBackgroundColor(const QJsonObject &args) {
	_bodyColorReceived = true;
	if (const auto color = ParseColor(args["color"].toString())) {
		overrideBodyColor(*color);
		_bodyColorLifetime.destroy();
	} else if (const auto color = LookupNamedColor(
			args["color_key"].toString())) {
		overrideBodyColor((*color)->c);
		_bodyColorLifetime = style::PaletteChanged(
		) | rpl::on_next([=] {
			overrideBodyColor((*color)->c);
		});
	} else {
		overrideBodyColor(std::nullopt);
		_bodyColorLifetime.destroy();
	}
	if (const auto raw = _bottomButtonsBg.get()) {
		raw->update();
	}
	if (const auto raw = _webviewBottom.get()) {
		raw->update();
	}
}

void Panel::processBottomBarColor(const QJsonObject &args) {
	_bottomColorReceived = true;
	const auto apply = [&](std::optional<QColor> color) {
		_bottomBarColor = color;
		if (_externalShell) {
			setExternalShellBottomColor(color);
			sendExternalShellColors(_delegate->botThemeParams());
		} else {
			_widget->overrideBottomBarColor(color);
		}
	};
	if (const auto color = ParseColor(args["color"].toString())) {
		apply(*color);
		_bottomBarColorLifetime.destroy();
	} else if (const auto color = LookupNamedColor(
			args["color_key"].toString())) {
		apply((*color)->c);
		_bottomBarColorLifetime = style::PaletteChanged(
		) | rpl::on_next([=] {
			apply((*color)->c);
		});
	} else {
		apply(std::nullopt);
		_bottomBarColorLifetime.destroy();
	}
	if (_externalShell) {
		return;
	}
	if (const auto raw = _bottomButtonsBg.get()) {
		raw->update();
	}
}

void Panel::processDownloadRequest(const QJsonObject &args) {
	if (args.isEmpty()) {
		requestClose();
		return;
	}
	const auto url = args["url"].toString();
	const auto name = args["file_name"].toString();
	if (url.isEmpty()) {
		LOG(("BotWebView Error: Bad 'url' in download request."));
		requestClose();
		return;
	} else if (name.isEmpty()) {
		LOG(("BotWebView Error: Bad 'file_name' in download request."));
		requestClose();
		return;
	}
	const auto done = crl::guard(this, [=](bool started) {
		postEvent("file_download_requested", QJsonObject{
			{ u"status"_q, started ? u"downloading"_q : u"cancelled"_q },
		});
	});
	_delegate->botDownloadFile({
		.url = url,
		.name = name,
		.callback = done,
	});
}

void Panel::createButton(std::unique_ptr<Button> &button) {
	if (!_bottomButtonsBg) {
		_bottomButtonsBg = std::make_unique<RpWidget>(_widget.get());

		const auto raw = _bottomButtonsBg.get();
		raw->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(raw);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(_bottomBarColor.value_or(st::windowBg->c));
			p.drawRoundedRect(
				raw->rect().marginsAdded({ 0, 2 * st::callRadius, 0, 0 }),
				st::callRadius,
				st::callRadius);
		}, raw->lifetime());
	}
	button = std::make_unique<Button>(
		_bottomButtonsBg.get(),
		st::botWebViewBottomButton,
		_delegate->botTextContext());
	const auto raw = button.get();

	raw->setClickedCallback([=] {
		if (!raw->isDisabled()) {
			_lastUserInteraction = crl::now();
			if (raw == _mainButton.get()) {
				postEvent("main_button_pressed");
			} else if (raw == _secondaryButton.get()) {
				postEvent("secondary_button_pressed");
			}
		}
	});
	raw->hide();

	rpl::combine(
		raw->shownValue(),
		raw->heightValue()
	) | rpl::on_next([=] {
		layoutButtons();
	}, raw->lifetime());
}

void Panel::layoutButtons() {
	if (!_webviewBottom) {
		return;
	}
	const auto inner = _widget->innerGeometry();
	const auto shown = [](std::unique_ptr<Button> &button) {
		return button && !button->isHidden();
	};
	const auto any = shown(_mainButton) || shown(_secondaryButton);
	_webviewBottom->setVisible(!any
		&& !_fullscreen.current()
		&& !_layerShown);
	if (any) {
		_bottomButtonsBg->setVisible(!_layerShown);

		const auto one = shown(_mainButton)
			? _mainButton.get()
			: _secondaryButton.get();
		const auto both = shown(_mainButton) && shown(_secondaryButton);
		const auto vertical = both
			&& ((_secondaryPosition == RectPart::Top)
				|| (_secondaryPosition == RectPart::Bottom));
		const auto padding = st::botWebViewBottomPadding;
		const auto height = padding.top()
			+ (vertical
				? (_mainButton->height()
					+ st::botWebViewBottomSkip.y()
					+ _secondaryButton->height())
				: one->height())
			+ padding.bottom();
		_bottomButtonsBg->setGeometry(
			inner.x(),
			inner.y() + inner.height() - height,
			inner.width(),
			height);
		auto left = padding.left();
		auto bottom = height - padding.bottom();
		auto available = inner.width() - padding.left() - padding.right();
		if (!both) {
			one->resizeToWidth(available);
			one->move(left, bottom - one->height());
		} else if (_secondaryPosition == RectPart::Top) {
			_mainButton->resizeToWidth(available);
			bottom -= _mainButton->height();
			_mainButton->move(left, bottom);
			bottom -= st::botWebViewBottomSkip.y();
			_secondaryButton->resizeToWidth(available);
			bottom -= _secondaryButton->height();
			_secondaryButton->move(left, bottom);
		} else if (_secondaryPosition == RectPart::Bottom) {
			_secondaryButton->resizeToWidth(available);
			bottom -= _secondaryButton->height();
			_secondaryButton->move(left, bottom);
			bottom -= st::botWebViewBottomSkip.y();
			_mainButton->resizeToWidth(available);
			bottom -= _mainButton->height();
			_mainButton->move(left, bottom);
		} else if (_secondaryPosition == RectPart::Left) {
			available = (available - st::botWebViewBottomSkip.x()) / 2;
			_secondaryButton->resizeToWidth(available);
			bottom -= _secondaryButton->height();
			_secondaryButton->move(left, bottom);
			_mainButton->resizeToWidth(available);
			_mainButton->move(
				inner.width() - padding.right() - available,
				bottom);
		} else {
			available = (available - st::botWebViewBottomSkip.x()) / 2;
			_mainButton->resizeToWidth(available);
			bottom -= _mainButton->height();
			_mainButton->move(left, bottom);
			_secondaryButton->resizeToWidth(available);
			_secondaryButton->move(
				inner.width() - padding.right() - available,
				bottom);
		}
	} else if (_bottomButtonsBg) {
		_bottomButtonsBg->hide();
	}
	const auto footer = _layerShown
		? 0
		: any
		? _bottomButtonsBg->height()
		: _fullscreen.current()
		? 0
		: _webviewBottom->height();
	_widget->setBottomBarHeight((!_layerShown && any) ? footer : 0);
	_footerHeight = footer;
}

void Panel::showBox(object_ptr<BoxContent> box) {
	showBox(std::move(box), LayerOption::KeepOther, anim::type::normal);
}

void Panel::showBox(
		object_ptr<BoxContent> box,
		LayerOptions options,
		anim::type animated) {
	if (_externalShell) {
		const auto anchor = externalShellAnchor();
		_externalLayer->setAnchor(anchor.outerSize, anchor.transientParent);
		_externalLayer->showBox(std::move(box), options, animated);
		return;
	}
	if (const auto widget = _webview ? _webview->window.widget() : nullptr) {
		_layerShown = true;
		updateCapsuleVisibility();
		updateNormalMinimizeButton();
		const auto hideNow = !widget->isHidden();
		const auto raw = box.data();
		_webview->boxes.push_back(raw);
		raw->boxClosing(
		) | rpl::filter([=] {
			return _webview != nullptr;
		}) | rpl::on_next([=] {
			auto &list = _webview->boxes;
			list.erase(ranges::remove_if(list, [&](QPointer<RpWidget> b) {
				return !b || (b == raw);
			}), end(list));
			if (list.empty()) {
				_webview->boxesLifetime.destroy();
				_layerShown = false;
				const auto widget = _webview
					? _webview->window.widget()
					: nullptr;
				if (widget && widget->isHidden()) {
					widget->show();
					layoutButtons();
				}
				updateCapsuleVisibility();
				updateNormalMinimizeButton();
			}
		}, _webview->boxesLifetime);

		if (hideNow) {
			widget->hide();
			layoutButtons();
		}
	}
	const auto raw = box.data();

	InvokeQueued(raw, [=] {
		if (raw->window()->isActiveWindow()) {
			// In case focus is somewhat in a native child window,
			// like a webview, Qt glitches here with input fields showing
			// focused state, but not receiving any keyboard input:
			//
			// window()->windowHandle()->isActive() == false.
			//
			// Steps were: SeparatePanel with a WebView2 child,
			// some interaction with mouse inside the WebView2,
			// so that WebView2 gets focus and active window state,
			// then we call setSearchAllowed() and after animation
			// is finished try typing -> nothing happens.
			//
			// With this workaround it works fine.
			_widget->activateWindow();
		}
	});

	_widget->showBox(
		std::move(box),
		LayerOption::KeepOther,
		anim::type::normal);
}

void Panel::showToast(TextWithEntities &&text) {
	_widget->showToast(std::move(text));
}

not_null<QWidget*> Panel::toastParent() const {
	return _widget->uiShow()->toastParent();
}

void Panel::hideLayer(anim::type animated) {
	if (_externalLayer) {
		_externalLayer->hideLayers(animated);
		return;
	}
	_widget->hideLayer(animated);
}

void Panel::showCriticalError(const TextWithEntities &text) {
	_progress = nullptr;
	_webviewProgress = false;
	auto wrap = base::make_unique_q<RpWidget>(_widget.get());
	const auto raw = wrap.get();

	const auto error = CreateChild<PaddingWrap<FlatLabel>>(
		raw,
		object_ptr<FlatLabel>(
			raw,
			rpl::single(text),
			st::paymentsCriticalError),
		st::paymentsCriticalErrorPadding);
	error->entity()->setClickHandlerFilter([=](
			const ClickHandlerPtr &handler,
			Qt::MouseButton) {
		const auto entity = handler->getTextEntity();
		if (entity.type != EntityType::CustomUrl) {
			return true;
		}
		File::OpenUrl(entity.data);
		return false;
	});

	const auto fallbackUrl = SanitizeExternalBrowserUrl(_externalUrl);
	const auto openButton = IsHttpUrl(fallbackUrl)
		? CreateChild<RoundButton>(
			raw,
			rpl::single(u"在浏览器中打开"_q),
			st::defaultActiveButton)
		: nullptr;
	if (openButton) {
		openButton->setTextTransform(RoundButtonTextTransform::NoTransform);
		openButton->setClickedCallback([=] {
			File::OpenUrl(fallbackUrl);
		});
		openButton->show();
	}

	raw->widthValue() | rpl::on_next([=](int width) {
		error->resizeToWidth(width);
		auto totalHeight = error->height();
		if (openButton) {
			const auto buttonTopSkip = style::ConvertScale(20);
			const auto buttonBottomSkip = style::ConvertScale(24);
			const auto buttonTop = totalHeight + buttonTopSkip;
			const auto buttonWidth = std::clamp(
				width - st::boxPadding.left() - st::boxPadding.right(),
				style::ConvertScale(160),
				style::ConvertScale(260));
			openButton->resizeToWidth(buttonWidth);
			openButton->moveToLeft((width - openButton->width()) / 2, buttonTop);
			totalHeight = buttonTop + openButton->height() + buttonBottomSkip;
		}
		raw->resize(width, totalHeight);
	}, raw->lifetime());

	_widget->showInner(std::move(wrap));
}

void Panel::updateThemeParams(const Webview::ThemeParams &params) {
	updateColorOverrides(params);
	if (!_webview || !_webview->window.widget()) {
		return;
	}
	if (_externalShell) {
		_webview->window.updateTheme(
			params.bodyBg,
			params.scrollBg,
			params.scrollBgOver,
			params.scrollBarBg,
			params.scrollBarBgOver);
		sendExternalShellColors(params);
		sendExternalShellAssets();
		postEvent("theme_changed", ThemeChangedPayload(params));
		return;
	}
	_webview->window.updateTheme(
		params.bodyBg,
		params.scrollBg,
		params.scrollBgOver,
		params.scrollBarBg,
		params.scrollBarBgOver);
	postEvent("theme_changed", "{\"theme_params\": " + params.json + "}");
}

void Panel::updateColorOverrides(const Webview::ThemeParams &params) {
	if (_externalShell) {
		return;
	}
	if (!_headerColorReceived && params.titleBg.alpha() == 255) {
		_widget->overrideTitleColor(params.titleBg);
		if (_normalMinimizeButton) {
			_normalMinimizeButton->update();
		}
	}
	if (!_bodyColorReceived && params.bodyBg.alpha() == 255) {
		overrideBodyColor(params.bodyBg);
	}
}

void Panel::invoiceClosed(const QString &slug, const QString &status) {
	if (!_webview || !_webview->window.widget()) {
		return;
	}
	postEvent("invoice_closed", QJsonObject{
		{ u"slug"_q, slug },
		{ u"status"_q, status },
	});
	if (_hiddenForPayment && !_closeRequested) {
		_hiddenForPayment = false;
		if (_minimized) {
			return;
		}
		if (_externalShell) {
			_webview->window.setVisible(true);
			_webview->window.focus();
		} else {
			if (_widget->isMinimized()) {
				if (_fullscreen.current()) {
					_widget->setWindowState(
						(_widget->windowState() & ~Qt::WindowMinimized)
						| Qt::WindowFullScreen);
					_widget->showFullScreen();
				} else {
					_widget->showNormal();
				}
			}
			updateNormalMinimizeButton();
			_widget->showAndActivate();
			if (_fullscreen.current()) {
				if (!_widget->isFullScreen()) {
					_widget->toggleFullScreen(true);
				} else {
					_widget->showFullScreen();
				}
			}
			updateCapsuleVisibility();
		}
	}
}

void Panel::hideForPayment() {
	_hiddenForPayment = true;
	if (_capsuleMenu) {
		_capsuleMenu->setDestroyedCallback(nullptr);
	}
	_capsuleMenu = nullptr;
	updateCapsuleVisibility();
	hideAllNativeFullScreenButtons();
	if (_externalShell) {
		if (_webview) {
			_webview->window.setVisible(false);
		}
	} else {
		_widget->hideGetDuration();
	}
}

void Panel::ensureCapsule() {
	if (_externalShell || _capsule || !_widget) {
		return;
	}
	_capsule = std::make_unique<FullscreenCapsule>(
		_widget.get(),
		[=](QPoint globalPos) {
			openCapsuleMenu(globalPos);
		},
		[=] {
			minimize();
		},
		[=] {
			requestWindowClose();
		});
	updateCapsuleGeometry();
}

void Panel::updateCapsuleGeometry() {
	if (!_capsule || !_widget) {
		return;
	}
	const auto geo = _widget->geometry();
	if (geo.isEmpty()) {
		return;
	}
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	if (const auto s = _widget->screen(); s && _capsule->screen() != s) {
		_capsule->setScreen(s);
	}
#endif // Qt >= 6.0.0
	_capsule->resize(
		FullscreenCapsule::CapsuleWidth(),
		FullscreenCapsule::CapsuleHeight());
	_capsule->move(
		geo.x() + geo.width()
			- FullscreenCapsule::CapsuleWidth()
			- FullscreenCapsule::MarginRight(),
		geo.y() + FullscreenCapsule::MarginTop());
}

void Panel::hideNativeTopRightFullScreenButtons() {
	if (_externalShell || !_widget) {
		return;
	}
	const auto centerX = _widget->geometry().center().x();
	const auto maxButtonSide = style::ConvertScale(80);
	for (const auto child : _widget->findChildren<QWidget*>(
			QString(),
			Qt::FindDirectChildrenOnly)) {
		if (!child
			|| child == _capsule.get()
			|| child == _capsuleMenu.get()
			|| !child->isWindow()
			|| !(child->windowFlags() & Qt::Tool)) {
			continue;
		}
		if (child->width() <= maxButtonSide
			&& child->height() <= maxButtonSide
			&& child->geometry().left() >= centerX) {
			child->hide();
		}
	}
}

void Panel::hideAllNativeFullScreenButtons() {
	if (_externalShell || !_widget) {
		return;
	}
	const auto maxButtonSide = style::ConvertScale(80);
	for (const auto child : _widget->findChildren<QWidget*>(
			QString(),
			Qt::FindDirectChildrenOnly)) {
		if (!child
			|| child == _capsule.get()
			|| child == _capsuleMenu.get()
			|| !child->isWindow()
			|| !(child->windowFlags() & Qt::Tool)) {
			continue;
		}
		if (child->width() <= maxButtonSide
			&& child->height() <= maxButtonSide) {
			child->hide();
		}
	}
}

void Panel::updateCapsuleVisibility() {
	if (_externalShell || !_widget) {
		return;
	}
	const auto activeOrCapsule = _widget->isActiveWindow()
		|| (_capsule && _capsule->isActiveWindow())
		|| (_capsuleMenu && _capsuleMenu->isVisible())
		|| IsWidgetOrChildForeground(_widget.get())
		|| IsWidgetOrChildForeground(_capsule.get())
		|| IsWidgetOrChildForeground(_capsuleMenu.get());
	const auto shouldShow = _fullscreen.current()
		&& !_minimized
		&& !_hiddenForPayment
		&& !_layerShown
		&& !_closeRequested
		&& _widget->isVisible()
		&& !_widget->isMinimized()
		&& activeOrCapsule;
	if (!shouldShow) {
		if (_capsule) {
			_capsule->hide();
		}
		if (_minimized
			|| _hiddenForPayment
			|| _closeRequested
			|| _widget->isMinimized()) {
			hideAllNativeFullScreenButtons();
		}
		return;
	}
	ensureCapsule();
	updateCapsuleGeometry();
	hideNativeTopRightFullScreenButtons();
	if (_capsule) {
		if (_capsule->isHidden()) {
			_capsule->show();
		}
		_capsule->raise();
	}
}

void Panel::setupNormalMinimizeButton() {
	if (_externalShell || !_widget || _normalMinimizeButton) {
		return;
	}
	const auto weak = base::make_weak(this);
	_normalMinimizeButton = base::make_unique_q<NormalMinimizeButton>(
		_widget.get(),
		[weak] {
			const auto self = weak.get();
			return self
				&& !self->_fullscreen.current()
				&& !self->_minimized
				&& !self->_layerShown;
		},
		[weak] {
			if (const auto self = weak.get(); self && !self->_layerShown) {
				self->minimize();
			}
		});
	_widget->widthValue(
	) | rpl::on_next([weak] {
		if (const auto self = weak.get()) {
			self->updateNormalMinimizeButtonGeometry();
		}
	}, _normalMinimizeButton->lifetime());
	if (const auto title = _normalTitleWidget.data()) {
		title->geometryValue(
		) | rpl::on_next([weak] {
			if (const auto self = weak.get()) {
				self->updateNormalMinimizeButtonGeometry();
			}
		}, _normalMinimizeButton->lifetime());
	}
	updateNormalMinimizeButton();
}

void Panel::updateNormalMinimizeButtonGeometry() {
	if (_externalShell || !_widget || !_normalMinimizeButton) {
		return;
	}
	const auto panelWidth = _widget->width();
	if (panelWidth <= 0) {
		return;
	}
	const auto padding = _widget->computePadding();
	const auto btnSize = NormalMinimizeButton::ButtonSize();
	if (_normalMinimizeButton->size() != QSize(btnSize, btnSize)) {
		_normalMinimizeButton->resize(btnSize, btnSize);
	}
	const auto menuWidth = _normalMenuButton
		? _normalMenuButton->width()
		: st::separatePanelMenu.width;
	const auto rightOffset = padding.right()
		+ st::separatePanelClose.width
		+ menuWidth
		+ NormalMinimizeButton::GapFromMenu();
	const auto menuCircleTop = padding.top()
		+ st::separatePanelMenu.rippleAreaPosition.y();
	const auto top = menuCircleTop
		+ (st::separatePanelMenu.rippleAreaSize - btnSize) / 2;
	_normalMinimizeButton->moveToRight(rightOffset, top, panelWidth);
	clampNormalTitleWidth();
}

void Panel::clampNormalTitleWidth() {
	if (_clampingTitle
		|| _externalShell
		|| !_widget
		|| !_normalMinimizeButton
		|| _fullscreen.current()
		|| _minimized
		|| _layerShown) {
		return;
	}
	const auto title = _normalTitleWidget.data();
	if (!title || title->isHidden()) {
		return;
	}
	const auto panelWidth = _widget->width();
	if (panelWidth <= 0) {
		return;
	}
	const auto btnRect = _normalMinimizeButton->geometry();
	const auto titleGap = style::ConvertScale(8);
	const auto badge = _normalTitleBadge.data();
	const auto badgeReserve = (badge && !badge->isHidden())
		? (badge->width() + st::separatePanelTitleBadgeSkip * 2)
		: 0;
	const auto availableWidth = style::RightToLeft()
		? (title->x() + title->width()
			- (btnRect.x() + btnRect.width())
			- titleGap
			- badgeReserve)
		: (btnRect.x() - titleGap - badgeReserve - title->x());
	const auto maxWidth = std::max(style::ConvertScale(32), availableWidth);
	const auto natural = title->naturalWidth();
	const auto targetWidth = (natural > 0)
		? std::min(natural, maxWidth)
		: std::min(title->width(), maxWidth);
	if (targetWidth <= 0 || title->width() == targetWidth) {
		return;
	}
	_clampingTitle = true;
	const auto guard = gsl::finally([&] {
		_clampingTitle = false;
	});
	const auto rtlRightOffset = panelWidth - (title->x() + title->width());
	title->resizeToWidth(targetWidth);
	if (style::RightToLeft()) {
		title->moveToLeft(rtlRightOffset, title->y(), panelWidth);
	}
	if (badge && !badge->isHidden()) {
		const auto titleLeft = style::RightToLeft()
			? (panelWidth - title->x() - title->width())
			: title->x();
		badge->moveToLeft(
			titleLeft + title->width() + st::separatePanelTitleBadgeSkip,
			title->y() + st::separatePanelTitleBadgeTop,
			panelWidth);
	}
}

void Panel::updateNormalMinimizeButton() {
	if (_externalShell || !_widget || !_normalMinimizeButton) {
		return;
	}
	const auto shouldShow = !_fullscreen.current()
		&& !_minimized
		&& !_layerShown;
	if (shouldShow) {
		updateNormalMinimizeButtonGeometry();
	}
	_normalMinimizeButton->setVisible(shouldShow);
	if (shouldShow) {
		_normalMinimizeButton->raise();
		_normalMinimizeButton->update();
	}
}

void Panel::openCapsuleMenu(QPoint globalPos) {
	if (!_widget || _minimized || _closeRequested) {
		return;
	}
	if (_capsuleMenu) {
		_capsuleMenu->setDestroyedCallback(nullptr);
	}
	_capsuleMenu = nullptr;
	_capsuleMenu = base::make_unique_q<PopupMenu>(
		_widget.get(),
		st::botWebViewMenu);
	fillNativePanelMenu(Ui::Menu::CreateAddActionCallback(_capsuleMenu));
	if (_capsuleMenu->empty()) {
		_capsuleMenu = nullptr;
		return;
	}
	const auto weak = base::make_weak(this);
	_capsuleMenu->setDestroyedCallback([weak] {
		if (const auto self = weak.get(); self && self->_widget) {
			crl::on_main(self->_widget.get(), [weak] {
				if (const auto strong = weak.get()) {
					strong->updateCapsuleVisibility();
				}
			});
		}
	});
	_capsuleMenu->setForcedOrigin(PanelAnimation::Origin::TopRight);
	_capsuleMenu->popup(globalPos);
}

void Panel::minimize() {
	if (_minimized || _closeRequested || _layerShown) {
		return;
	}
	_minimized = true;
	if (_capsuleMenu) {
		_capsuleMenu->setDestroyedCallback(nullptr);
	}
	_capsuleMenu = nullptr;
	updateCapsuleVisibility();
	updateNormalMinimizeButton();
	hideAllNativeFullScreenButtons();
	postEvent("visibility_changed", QJsonObject{
		{ u"is_visible"_q, false },
	});
	if (_externalShell) {
		if (_webview) {
			_webview->window.setVisible(false);
		}
	} else {
		_widget->hideForStacking();
	}
	_delegate->botMinimizedChanged(true);
}

void Panel::restore() {
	if (_closeRequested) {
		if (_minimized) {
			_minimized = false;
			_delegate->botMinimizedChanged(false);
		}
		_delegate->botClose();
		return;
	}
	if (!_minimized) {
		return;
	}
	_minimized = false;
	if (_externalShell) {
		if (_webview) {
			_webview->window.setVisible(true);
			_webview->window.focus();
		}
	} else {
		if (_widget->isMinimized()) {
			if (_fullscreen.current()) {
				_widget->setWindowState(
					(_widget->windowState() & ~Qt::WindowMinimized)
					| Qt::WindowFullScreen);
				_widget->showFullScreen();
			} else {
				_widget->showNormal();
			}
		}
		updateNormalMinimizeButton();
		_widget->showAndActivate();
		if (_fullscreen.current()) {
			if (!_widget->isFullScreen()) {
				_widget->toggleFullScreen(true);
			} else {
				_widget->showFullScreen();
			}
		}
		if (_backVisible && _fullscreen.current()) {
			const auto centerX = _widget->geometry().center().x();
			const auto maxButtonSide = style::ConvertScale(80);
			for (const auto child : _widget->findChildren<QWidget*>(
					QString(),
					Qt::FindDirectChildrenOnly)) {
				if (child
					&& child != _capsule.get()
					&& child != _capsuleMenu.get()
					&& child->isWindow()
					&& (child->windowFlags() & Qt::Tool)
					&& child->width() <= maxButtonSide
					&& child->height() <= maxButtonSide
					&& child->geometry().left() < centerX) {
					child->show();
					child->raise();
				}
			}
		}
		if (const auto widget = _webview ? _webview->window.widget() : nullptr) {
			InvokeQueued(widget, [=] {
				if (widget->isVisible()) {
					_webview->window.focus();
				}
			});
		}
		updateCapsuleVisibility();
		crl::on_main(_widget.get(), [=] {
			if (_fullscreen.current()
				&& !_minimized
				&& !_hiddenForPayment
				&& _widget->isVisible()
				&& !_widget->isMinimized()
				&& !_widget->isFullScreen()) {
				_widget->toggleFullScreen(true);
			}
			updateCapsuleVisibility();
			updateNormalMinimizeButtonGeometry();
		});
	}
	postEvent("visibility_changed", QJsonObject{
		{ u"is_visible"_q, true },
	});
	_delegate->botMinimizedChanged(false);
}

bool Panel::isMinimized() const {
	return _minimized;
}

void Panel::postEvent(const QString &event) {
	postEvent(event, {});
}

void Panel::postEvent(const QString &event, EventData data) {
	if (!_webview) {
		LOG(("BotWebView Error: Post event \"%1\" on crashed webview."
			).arg(event));
		return;
	}
	if (_externalShell) {
		if (v::is<QJsonObject>(data)) {
			sendExternalShellEvent(event, v::get<QJsonObject>(data));
		} else if (v::get<QString>(data).isEmpty()) {
			sendExternalShellEvent(event, {});
		} else {
			LOG(("BotWebView Error: Drop raw external event \"%1\"."
				).arg(event));
		}
		return;
	}
	const auto originCheck = _sameOrigin
		? OriginCheckScript(_initialOrigin) + " && "
		: QByteArray();
	auto written = v::is<QString>(data)
		? v::get<QString>(data).toUtf8()
		: QJsonDocument(
			v::get<QJsonObject>(data)).toJson(QJsonDocument::Compact);
	_webview->window.eval("if (" + originCheck + R"(this.TelegramGameProxy) {
this.TelegramGameProxy.receiveEvent(
		")"
		+ event.toUtf8()
		+ '"' + (written.isEmpty() ? QByteArray() : ", " + written)
		+ R"();
}
)");
}

TextWithEntities ErrorText(const Webview::Available &info) {
	Expects(info.error != Webview::Available::Error::None);

	using Error = Webview::Available::Error;
	switch (info.error) {
	case Error::NoWebview2: {
		auto result = TextWithEntities{
			u"当前电脑未安装 Microsoft Edge WebView2 运行时组件，暂无法在应用内加载小程序。\n\n请前往微软官方页面下载安装 "_q
		};
		result.append(Text::Link(
			u"Microsoft Edge WebView2 运行时"_q,
			u"https://go.microsoft.com/fwlink/p/?LinkId=2124703"_q));
		result.append(
			u"，安装完成后重启发电报即可正常使用；您也可以点击下方按钮在系统浏览器中打开。"_q);
		return result;
	}
	case Error::NoWebKitGTK:
		return { tr::lng_payments_webview_install_webkit(tr::now) };
	case Error::OldWindows:
		return {
			u"当前 Windows 系统版本过低，请升级至 Windows 10 及以上版本后再使用内置小程序，或点击下方按钮在系统浏览器中打开。"_q
		};
	default:
		return { QString::fromStdString(info.details) };
	}
}

void Panel::showWebviewError(
		const QString &text,
		const Webview::Available &information) {
	if (information.error == Webview::Available::Error::NoWebview2) {
		showCriticalError(ErrorText(information));
		const auto weak = base::make_weak(this);
		crl::on_main(_widget.get(), [weak] {
			const auto self = weak.get();
			if (!self || self->_closeRequested) {
				return;
			}
			self->showBox(Ui::MakeConfirmBox({
				.text = u"检测到当前电脑未安装 Microsoft Edge WebView2 运行时组件，暂无法在应用内打开小程序。\n\n点击「下载 WebView2 运行时」将前往微软官方下载页，安装完成后重启发电报即可正常使用。"_q,
				.confirmed = [](Fn<void()> close) {
					File::OpenUrl(
						u"https://go.microsoft.com/fwlink/p/?LinkId=2124703"_q);
					close();
				},
				.confirmText = u"下载 WebView2 运行时"_q,
				.cancelText = u"暂不安装"_q,
				.title = u"需要安装 WebView2 运行时"_q,
			}));
		});
		return;
	}
	showCriticalError(WebviewErrorText(text, information));
}

rpl::lifetime &Panel::lifetime() {
	return _widget->lifetime();
}

std::unique_ptr<Panel> Show(Args &&args) {
	return std::make_unique<Panel>(std::move(args));
}

} // namespace Ui::BotWebView
