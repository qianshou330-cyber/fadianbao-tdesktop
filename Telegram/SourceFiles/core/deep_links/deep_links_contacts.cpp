/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/deep_links/deep_links_router.h"

#include "apiwrap.h"
#include "boxes/contacts_box.h"
#include "boxes/peers/edit_contact_box.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_key.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace Core::DeepLinks {
namespace {

Result ShowContacts(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	ctx.controller->show(PrepareContactsBox(ctx.controller));
	return Result::Handled;
}

Result ShowAddContact(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	ctx.controller->showAddContact();
	return Result::Handled;
}

Result ShowEditContact(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	const auto domain = ctx.params.value(u"domain"_q);
	const auto cached = domain.isEmpty()
		? ctx.controller->activeChatCurrent().peer()
		: ctx.controller->session().data().peerByUsername(domain);
	if (const auto user = cached ? cached->asUser() : nullptr) {
		ctx.controller->show(Box(EditContactBox, ctx.controller, user));
		return Result::Handled;
	}
	if (domain.isEmpty()) {
		return Result::Handled;
	}
	const auto session = &ctx.controller->session();
	const auto weak = base::make_weak(ctx.controller);
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(domain),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto &data = result.data();
		session->data().processUsers(data.vusers());
		session->data().processChats(data.vchats());
		const auto strong = weak.get();
		const auto peerId = peerFromMTP(data.vpeer());
		if (strong && peerId) {
			if (const auto user = session->data().peer(peerId)->asUser()) {
				strong->show(Box(EditContactBox, strong, user));
			}
		}
	}).send();
	return Result::Handled;
}

} // namespace

void RegisterContactsHandlers(Router &router) {
	router.add(u"contacts"_q, {
		.path = QString(),
		.action = CodeBlock{ [](const Context &ctx) {
			return ShowContacts(ctx);
		}},
	});

	router.add(u"contacts"_q, {
		.path = u"search"_q,
		.action = CodeBlock{ [](const Context &ctx) {
			return ShowContacts(ctx);
		}},
	});

	router.add(u"contacts"_q, {
		.path = u"sort"_q,
		.action = CodeBlock{ [](const Context &ctx) {
			if (!ctx.controller) {
				return Result::NeedsAuth;
			}
			ctx.controller->setHighlightControlId(u"contacts/sort"_q);
			ctx.controller->show(PrepareContactsBox(ctx.controller));
			return Result::Handled;
		}},
	});

	router.add(u"contacts"_q, {
		.path = u"new"_q,
		.action = CodeBlock{ ShowAddContact },
	});

	router.add(u"contacts"_q, {
		.path = u"edit"_q,
		.action = CodeBlock{ ShowEditContact },
	});
}

} // namespace Core::DeepLinks
