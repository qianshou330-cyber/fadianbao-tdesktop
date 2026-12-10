/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/about_box.h"

#include "base/platform/base_platform_info.h"
#include "core/application.h"
#include "core/fdb_server_override.h"
#include "core/file_utilities.h"
#include "core/update_channel.h"
#include "core/update_checker.h"
#include "core/version.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "storage/localstorage.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/vertical_list.h"

#include "styles/style_boxes.h"
#include "styles/style_channel_earn.h"
#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_premium.h"
#include "styles/style_settings.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QClipboard>
#include <QtGui/QMouseEvent>

void AboutBox(not_null<Ui::GenericBox*> box) {
	box->setTitle(rpl::single(u"关于发电报"_q));

	auto layout = box->verticalLayout();

	const auto versionText = u"版本 %1"_q.arg(currentVersionText());

	const auto versionLabel = layout->add(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(versionText),
			st::aboutLabel),
		QMargins(
			st::boxRowPadding.left(),
			0,
			st::boxRowPadding.right(),
			st::boxRowPadding.bottom()));

	struct OpsTapState {
		int count = 0;
		crl::time lastTapMs = 0;
	};
	const auto opsTap = box->lifetime().make_state<OpsTapState>();
	const auto weakAbout = base::make_weak(box);
	versionLabel->events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() != QEvent::MouseButtonPress) {
			return;
		}
		const auto mouse = static_cast<QMouseEvent*>(e.get());
		if (mouse->button() != Qt::LeftButton) {
			return;
		}
		const auto now = crl::now();
		if (opsTap->lastTapMs > 0 && (now - opsTap->lastTapMs) > 2000) {
			opsTap->count = 0;
		}
		opsTap->lastTapMs = now;
		if (++opsTap->count >= 7) {
			opsTap->count = 0;
			opsTap->lastTapMs = 0;
			if (weakAbout) {
				weakAbout->uiShow()->show(Box(FdbServerSettingsBox));
			}
		}
	}, versionLabel->lifetime());

	Ui::AddSkip(layout, st::aboutTopSkip);

	const auto addText = [&](const QString &text) {
		layout->add(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(text),
				st::aboutLabel),
			st::boxRowPadding);
		Ui::AddSkip(layout, st::aboutSkip);
	};

	addText(u"发电报（FaDianBao）是一款私有部署、全链路加密的高性能即时通讯客户端，支持 Windows、Android、iOS 与 Web 端实时消息同步。"_q);
	addText(u"媒体自动下载默认关闭「文件」格式，企业功能策略由管理后台实时下发控制。"_q);

	box->addLeftButton(rpl::single(u"复制版本信息"_q), [=] {
		QGuiApplication::clipboard()->setText(
			u"发电报桌面端 %1"_q.arg(currentVersionText()));
		box->uiShow()->showToast(u"已复制版本信息"_q);
	});
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });

	box->setWidth(st::aboutWidth);
}

void FdbServerSettingsBox(not_null<Ui::GenericBox*> box) {
	box->setTitle(rpl::single(u"私有服务器设置"_q));
	box->setWidth(st::boxWideWidth);

	const auto layout = box->verticalLayout();
	const auto cfg = FdbConfig::LoadRuntimeOverride();
	const auto currentHost = cfg.mtprotoHost.empty()
		? QString::fromUtf8(FdbConfig::kMtprotoHost)
		: QString::fromStdString(cfg.mtprotoHost);
	const auto currentPort = (cfg.mtprotoPort > 0)
		? cfg.mtprotoPort
		: FdbConfig::kMtprotoPort;
	const auto currentUpdate = cfg.hasUpdateUrlPrefix
		? cfg.updateUrlPrefix
		: QString();

	layout->add(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(
				u"修改私有服务器地址后会自动写入 fdb_server.json，保存后需重启发电报以生效。若切换至不同服务器主机或端口，将安全退出当前登录态以避免会话异常。"_q),
			st::boxLabel),
		st::boxRowPadding);
	Ui::AddSkip(layout);

	const auto hostField = layout->add(
		object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(u"服务器 IP 或域名"_q),
			currentHost),
		st::boxRowPadding);
	Ui::AddSkip(layout);

	const auto portField = layout->add(
		object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(u"MTProto 端口（默认 18802）"_q),
			QString::number(currentPort)),
		st::boxRowPadding);
	Ui::AddSkip(layout);

	const auto updateField = layout->add(
		object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(u"更新源前缀（留空自动跟随新服务器地址）"_q),
			currentUpdate),
		st::boxRowPadding);
	Ui::AddSkip(layout);

	const auto hasAuthedAccounts = [] {
		return Core::App().domain().started()
			&& (Core::App().domain().accountsAuthedCount() > 0);
	};

	const auto forceLogoutAllAndRestart = [] {
		if (Core::App().domain().started()) {
			auto accounts = std::vector<not_null<Main::Account*>>();
			for (const auto &[index, account] : Core::App().domain().accounts()) {
				if (account && account->sessionExists()) {
					accounts.push_back(account.get());
				}
			}
			for (const auto account : accounts) {
				account->forcedLogOut();
			}
			Local::sync();
		}
		Core::Restart();
	};

	const auto weakBox = base::make_weak(box);

	const auto applySave = [=](
			const QString &normalizedHost,
			int port,
			const QString &updatePrefix,
			bool shouldLogout) {
		if (!FdbConfig::SaveRuntimeOverride(
				normalizedHost,
				port,
				updatePrefix)) {
			if (weakBox) {
				weakBox->uiShow()->showToast(
					u"保存配置文件失败，请检查配置目录写入权限"_q);
			}
			return;
		}
		if (!updatePrefix.isEmpty()) {
			Local::writeAutoupdatePrefix(updatePrefix);
		} else {
			Local::clearAutoupdatePrefix();
		}
		if (weakBox) {
			weakBox->closeBox();
		}
		if (shouldLogout) {
			forceLogoutAllAndRestart();
		} else {
			Core::Restart();
		}
	};

	const auto saveAndRestart = [=] {
		if (!weakBox) {
			return;
		}
		const auto rawHost = hostField->getLastText().trimmed();
		const auto normalizedHost = FdbConfig::NormalizeHost(rawHost);
		auto okPort = false;
		const auto port = portField->getLastText().trimmed().toInt(&okPort);
		const auto updatePrefix = updateField->getLastText().trimmed();

		if (normalizedHost.isEmpty()) {
			hostField->showError();
			hostField->setFocus();
			weakBox->uiShow()->showToast(u"请输入服务器 IP 或域名"_q);
			return;
		}
		if (!FdbConfig::IsValidHost(normalizedHost)) {
			hostField->showError();
			hostField->setFocus();
			weakBox->uiShow()->showToast(
				u"服务器地址格式无效，请填写合法域名或 IPv4/IPv6 地址（不含协议或端口）"_q);
			return;
		}
		if (!okPort || port <= 0 || port > 65535) {
			portField->showError();
			portField->setFocus();
			weakBox->uiShow()->showToast(u"请输入 1 - 65535 之间的有效端口号"_q);
			return;
		}
		if (!FdbConfig::IsValidUpdateUrlPrefix(updatePrefix)) {
			updateField->showError();
			updateField->setFocus();
			weakBox->uiShow()->showToast(
				u"更新源前缀格式无效，需以 http:// 或 https:// 开头"_q);
			return;
		}

		const auto prevHost = FdbConfig::NormalizeHost(currentHost);
		const auto endpointChanged = (normalizedHost.compare(
			prevHost,
			Qt::CaseInsensitive) != 0) || (port != currentPort);
		if (endpointChanged && hasAuthedAccounts()) {
			weakBox->uiShow()->show(Ui::MakeConfirmBox({
				.text = u"切换服务器地址或端口将安全退出当前登录账号并重启发电报，是否继续？"_q,
				.confirmed = [=](Fn<void()> close) {
					close();
					if (!weakBox) {
						return;
					}
					applySave(normalizedHost, port, updatePrefix, true);
				},
				.confirmText = u"退出并重启"_q,
			}));
			return;
		}
		applySave(normalizedHost, port, updatePrefix, false);
	};

	const auto applyReset = [=](bool shouldLogout) {
		if (!FdbConfig::ResetRuntimeOverride()) {
			if (weakBox) {
				weakBox->uiShow()->showToast(
					u"恢复默认失败：安装目录中的 fdb_server.json 为只读，请以管理员权限删除后重试"_q);
			}
			return;
		}
		Local::clearAutoupdatePrefix();
		if (weakBox) {
			weakBox->closeBox();
		}
		if (shouldLogout) {
			forceLogoutAllAndRestart();
		} else {
			Core::Restart();
		}
	};

	hostField->submits(
	) | rpl::to_empty | rpl::on_next(saveAndRestart, hostField->lifetime());
	portField->submits(
	) | rpl::to_empty | rpl::on_next(saveAndRestart, portField->lifetime());
	updateField->submits(
	) | rpl::to_empty | rpl::on_next(saveAndRestart, updateField->lifetime());

	box->addLeftButton(rpl::single(u"恢复默认"_q), [=] {
		if (!weakBox) {
			return;
		}
		const auto builtInHost = FdbConfig::NormalizeHost(
			QString::fromUtf8(FdbConfig::kMtprotoHost));
		const auto prevHost = FdbConfig::NormalizeHost(currentHost);
		const auto endpointChanged = (builtInHost.compare(
			prevHost,
			Qt::CaseInsensitive) != 0) || (FdbConfig::kMtprotoPort != currentPort);
		if (endpointChanged && hasAuthedAccounts()) {
			weakBox->uiShow()->show(Ui::MakeConfirmBox({
				.text = u"恢复默认服务器将安全退出当前登录账号并重启发电报，是否继续？"_q,
				.confirmed = [=](Fn<void()> close) {
					close();
					if (!weakBox) {
						return;
					}
					applyReset(true);
				},
				.confirmText = u"退出并重启"_q,
			}));
			return;
		}
		applyReset(false);
	});
	box->addButton(rpl::single(u"保存并重启"_q), saveAndRestart);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

	box->setFocusCallback([=] {
		hostField->setFocusFast();
	});
}

QString telegramFaqLink() {
	return Local::readAutoupdatePrefix();
}

namespace {

[[nodiscard]] QString CurrentVersionText(bool withCommit) {
	auto result = QString::fromLatin1(AppVersionStr);
	if (Core::BuildIsCanary) {
		result += Core::CanaryVersionSuffix();
	} else if (cAlphaVersion()) {
		result += u" alpha %1"_q.arg(cAlphaVersion() % 1000);
	} else if (AppBetaVersion) {
		result += " beta";
	}
	if (Platform::IsWindows64Bit()) {
		result += " x64";
	} else if (Platform::IsWindowsARM64()) {
		result += " arm64";
	}
#ifdef _DEBUG
	result += " DEBUG";
#endif
	if (withCommit
		&& Core::BuildIsCanary
		&& Core::CanaryCommitHash[0] != '\0') {
		result += u" \u00B7 "_q + QLatin1String(Core::CanaryCommitHash);
	}
	return result;
}

} // namespace

QString currentVersionText() {
	return CurrentVersionText(true);
}

QString currentVersionShortText() {
	return CurrentVersionText(false);
}

void ArchiveHintBox(
		not_null<Ui::GenericBox*> box,
		bool unarchiveOnNewMessage,
		Fn<void()> onUnarchive) {
	box->setNoContentMargin(true);

	const auto content = box->verticalLayout().get();

	Ui::AddSkip(content);
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	{
		const auto &icon = st::dialogsArchiveUserpic;
		const auto rect = Rect(icon.size() * 2);
		auto owned = object_ptr<Ui::RpWidget>(content);
		owned->resize(rect.size());
		owned->setNaturalWidth(rect.width());
		const auto widget = box->addRow(std::move(owned), style::al_top);
		widget->paintRequest(
		) | rpl::on_next([=] {
			auto p = Painter(widget);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::activeButtonBg);
			p.drawEllipse(rect);
			icon.paintInCenter(p, rect);
		}, widget->lifetime());
	}
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			content,
			tr::lng_archive_hint_title(),
			st::boxTitle),
		style::al_top);
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	{
		const auto label = box->addRow(
			object_ptr<Ui::FlatLabel>(
				content,
				(unarchiveOnNewMessage
						? tr::lng_archive_hint_about_unmuted
						: tr::lng_archive_hint_about)(
					lt_link,
					tr::lng_archive_hint_about_link(
						lt_emoji,
						rpl::single(
							Ui::Text::IconEmoji(&st::textMoreIconEmoji)),
						tr::rich
					) | rpl::map([](TextWithEntities text) {
						return tr::link(std::move(text), 1);
					}),
					tr::rich),
				st::channelEarnHistoryRecipientLabel));
		label->resizeToWidth(box->width()
			- rect::m::sum::h(st::boxRowPadding));
		label->setLink(
			1,
			std::make_shared<GenericClickHandler>([=](ClickContext context) {
				if (context.button == Qt::LeftButton) {
					onUnarchive();
				}
			}));
	}
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	{
		const auto padding = QMargins(
			st::settingsButton.padding.left(),
			st::boxRowPadding.top(),
			st::boxRowPadding.right(),
			st::boxRowPadding.bottom());
		const auto addEntry = [&](
				rpl::producer<QString> title,
				rpl::producer<QString> about,
				const style::icon &icon) {
			const auto top = content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					std::move(title),
					st::channelEarnSemiboldLabel),
				padding);
			Ui::AddSkip(content, st::channelEarnHistoryThreeSkip);
			content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					std::move(about),
					st::channelEarnHistoryRecipientLabel),
				padding);
			const auto left = Ui::CreateChild<Ui::RpWidget>(
				box->verticalLayout().get());
			left->paintRequest(
			) | rpl::on_next([=] {
				auto p = Painter(left);
				icon.paint(p, 0, 0, left->width());
			}, left->lifetime());
			left->resize(icon.size());
			top->geometryValue(
			) | rpl::on_next([=](const QRect &g) {
				left->moveToLeft(
					(g.left() - left->width()) / 2,
					g.top() + st::channelEarnHistoryThreeSkip);
			}, left->lifetime());
		};
		addEntry(
			tr::lng_archive_hint_section_1(),
			tr::lng_archive_hint_section_1_info(),
			st::menuIconArchive);
		Ui::AddSkip(content);
		Ui::AddSkip(content);
		addEntry(
			tr::lng_archive_hint_section_2(),
			tr::lng_archive_hint_section_2_info(),
			st::menuIconStealth);
		Ui::AddSkip(content);
		Ui::AddSkip(content);
		addEntry(
			tr::lng_archive_hint_section_3(),
			tr::lng_archive_hint_section_3_info(),
			st::menuIconStoriesSavedSection);
		Ui::AddSkip(content);
		Ui::AddSkip(content);
	}
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	Ui::AddSkip(content);
	{
		const auto &st = st::premiumPreviewDoubledLimitsBox;
		box->setStyle(st);
		auto button = object_ptr<Ui::RoundButton>(
			box,
			tr::lng_archive_hint_button(),
			st::defaultActiveButton);
		button->resizeToWidth(box->width()
			- st.buttonPadding.left()
			- st.buttonPadding.left());
		button->setClickedCallback([=] { box->closeBox(); });
		box->addButton(std::move(button));
	}
}

