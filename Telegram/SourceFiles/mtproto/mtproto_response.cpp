/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mtproto/mtproto_response.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QDebug>

namespace MTP {
namespace {

[[nodiscard]] MTPrpcError ParseError(const mtpBuffer &reply) {
	auto result = MTPRpcError();
	auto from = reply.constData();
	return result.read(from, from + reply.size())
		? result
		: Error::MTPLocal("RESPONSE_PARSE_FAILED", "Error parse failed.");
}

} // namespace

Error::Error(const MTPrpcError &error)
: _code(error.c_rpc_error().verror_code().v) {
	QString text = qs(error.c_rpc_error().verror_message());
	static const auto Expression = QRegularExpression(
		"^([A-Z0-9_]+)(: .*)?$",
		(QRegularExpression::DotMatchesEverythingOption
			| QRegularExpression::MultilineOption));
	const auto match = Expression.match(text);
	if (match.hasMatch()) {
		_type = match.captured(1);
		_description = match.captured(2).mid(2);
	} else if (_code < 0 || _code >= 500) {
		_type = "INTERNAL_SERVER_ERROR";
		_description = text;
	} else {
		_type = "CLIENT_BAD_RPC_ERROR";
		_description = "Bad rpc error received, text = '" + text + '\'';
	}
}

Error::Error(const mtpBuffer &reply) : Error(ParseError(reply)) {
}

int32 Error::code() const {
	return _code;
}

const QString &Error::type() const {
	return _type;
}

const QString &Error::description() const {
	return _description;
}

MTPrpcError Error::MTPLocal(
		const QString &type,
		const QString &description) {
	return MTP_rpc_error(
		MTP_int(0),
		MTP_bytes(
			("CLIENT_"
				+ type
				+ (description.length()
					? (": " + description)
					: QString())).toUtf8()));
}

Error Error::Local(
		const QString &type,
		const QString &description) {
	return Error(MTPLocal(type, description));
}

QString LocalizedErrorMessage(const QString &type) {
	auto code = type.trimmed();
	if (code.startsWith(u"Error: "_q, Qt::CaseInsensitive)) {
		code = code.mid(7).trimmed();
	}
	if (code.isEmpty()) {
		return u"操作失败，请稍后重试"_q;
	}
	if (code.startsWith(u"METHOD_NOT_IMPLEMENTED"_q)
		|| code == u"PREMIUM_ACCOUNT_REQUIRED"_q
		|| code == u"PAYMENT_REQUIRED"_q
		|| code == u"STARS_FORM_AMOUNT_MISMATCH"_q
		|| code == u"BOOSTS_REQUIRED"_q) {
		return u"当前版本暂不支持此功能"_q;
	}
	if (code == u"PEER_STRANGER_DM_DISABLED"_q) {
		return u"管理员已禁止向非联系人发起私聊"_q;
	}
	if (code == u"SUPPORT_UNAVAILABLE"_q) {
		return u"如需帮助请联系系统管理员"_q;
	}
	if (IsFloodError(code)) {
		return u"操作过于频繁，请稍后再试"_q;
	}
	if (code == u"USER_IS_BLOCKED"_q) {
		return u"对方已将你拉黑"_q;
	}
	if (code == u"YOU_BLOCKED_USER"_q) {
		return u"你已将对方拉黑，请先解除拉黑"_q;
	}
	if (code == u"CONTACT_ADD_DISABLED_BY_ADMIN"_q) {
		return u"管理员已关闭添加联系人"_q;
	}
	if (code == u"USER_ID_INVALID"_q || code == u"CONTACT_ID_INVALID"_q) {
		return u"用户不存在或无权操作"_q;
	}
	if (code == u"PHONE_NUMBER_INVALID"_q) {
		return u"手机号格式无效"_q;
	}
	if (code == u"USER_PRIVACY_RESTRICTED"_q) {
		return u"受对方隐私设置限制，无法完成操作"_q;
	}
	if (code == u"PEER_FLOOD"_q) {
		return u"操作受限，请稍后再试或联系系统管理员"_q;
	}
	if (code == u"CHAT_WRITE_FORBIDDEN"_q) {
		return u"您没有权限在此群组发送消息"_q;
	}
	if (code == u"CHAT_ADMIN_REQUIRED"_q) {
		return u"需要管理员权限才能执行此操作"_q;
	}
	if (code == u"CHANNEL_PRIVATE"_q || code == u"CHANNEL_INVALID"_q) {
		return u"该群组或频道不可访问"_q;
	}
	if (code == u"INPUT_USER_DEACTIVATED"_q) {
		return u"对方账号已注销"_q;
	}
	if (code.startsWith(u"CHAT_SEND_"_q) && code.endsWith(u"_FORBIDDEN"_q)) {
		return u"管理员已限制发送该类型消息"_q;
	}
	if (code == u"USER_NOT_MUTUAL_CONTACT"_q) {
		return u"仅限双向联系人执行此操作"_q;
	}
	if (code == u"USERS_TOO_MUCH"_q
		|| code == u"CHANNELS_TOO_MUCH"_q
		|| code == u"CHAT_ADMIN_INVITE_REQUIRED"_q) {
		return u"数量已达上限或权限不足"_q;
	}
	if (code == u"INVITE_HASH_EXPIRED"_q
		|| code == u"INVITE_HASH_INVALID"_q
		|| code == u"INVITE_HASH_EMPTY"_q) {
		return u"邀请链接无效或已过期"_q;
	}
	if (code == u"USERNAME_OCCUPIED"_q) {
		return u"该用户名已被占用"_q;
	}
	if (code == u"USERNAME_INVALID"_q || code == u"USERNAME_NOT_OCCUPIED"_q) {
		return u"用户名无效或不存在"_q;
	}
	if (code == u"MESSAGE_TOO_LONG"_q) {
		return u"消息内容过长，请精简后重试"_q;
	}
	if (code == u"MESSAGE_NOT_MODIFIED"_q || code == u"CHAT_NOT_MODIFIED"_q) {
		return u"内容未发生变更"_q;
	}
	if (code == u"FILE_TOO_BIG"_q) {
		return u"文件大小超过限制"_q;
	}
	if (code == u"FILE_PARTS_INVALID"_q
		|| code == u"FILE_PART_MISSING"_q
		|| code == u"MEDIA_EMPTY"_q
		|| code == u"MEDIA_INVALID"_q) {
		return u"文件传输失败，请重试"_q;
	}
	if (code == u"INTERNAL_SERVER_ERROR"_q
		|| code == u"RPC_CALL_FAIL"_q
		|| code == u"TIMEOUT"_q
		|| code == u"CLIENT_RESPONSE_PARSE_FAILED"_q) {
		return u"服务暂不可用，请稍后重试"_q;
	}
	return u"操作失败，请稍后重试"_q;
}

QString LocalizeToastIfRpcError(const QString &text) {
	auto candidate = text.trimmed();
	auto hadErrorPrefix = false;
	if (candidate.startsWith(u"Error: "_q, Qt::CaseInsensitive)) {
		candidate = candidate.mid(7).trimmed();
		hadErrorPrefix = true;
	}
	if (candidate.size() < 4) {
		return text;
	}
	auto hasUnderscore = false;
	auto hasLetter = false;
	for (const auto ch : candidate) {
		const auto u = ch.unicode();
		if (u >= 'A' && u <= 'Z') {
			hasLetter = true;
		} else if (u == '_') {
			hasUnderscore = true;
		} else if (u >= '0' && u <= '9') {
		} else {
			return text;
		}
	}
	if (!hasLetter || (!hasUnderscore && !hadErrorPrefix && candidate != u"TIMEOUT"_q)) {
		return text;
	}
	return LocalizedErrorMessage(candidate);
}

QDebug operator<<(QDebug debug, const Error &error) {
	return debug.nospace()
		<< "MTP::Error("
		<< error.code()
		<< ", "
		<< error.type()
		<< ", "
		<< error.description()
		<< ")";
}

} // namespace MTP
