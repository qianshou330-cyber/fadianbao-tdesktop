/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Lang {
namespace Hard {

inline QString FavedSetTitle() {
	return u"收藏的表情贴纸"_q;
}

inline QString CallErrorIncompatible() {
	return u"{user} 的客户端协议版本不兼容，请让对方更新发电报后再发起通话。"_q;
}

inline QString ServerError() {
	return u"服务器内部错误，请稍后重试。"_q;
}

inline QString ClearPathFailed() {
	return u"清理失败"_q;
}

inline QString ProxyConfigError() {
	return u"当前代理配置不正确，是否禁用代理并改用系统网络设置？"_q;
}

inline QString NoAuthorizationBot() {
	return u"无法获取授权机器人信息。"_q;
}

inline QString SecureSaveError() {
	return u"保存数据失败，请重试。"_q;
}

inline QString SecureAcceptError() {
	return u"提交表单失败，请重试。"_q;
}

inline QString PassportCorrupted() {
	return u"您的发电报通行证数据似乎已损坏。\n\n您可以重置发电报通行证并重新开始本次授权。"_q;
}

inline QString PassportCorruptedChange() {
	return u"您的发电报通行证数据似乎已损坏。\n\n您可以重置发电报通行证并修改云端密码。"_q;
}

inline QString PassportCorruptedReset() {
	return u"重置"_q;
}

inline QString PassportCorruptedResetSure() {
	return u"确定要重置您的发电报通行证数据吗？"_q;
}

inline QString UnknownSecureScanError() {
	return u"读取扫描件时发生未知错误。"_q;
}

inline QString EmailConfirmationExpired() {
	return u"邮箱确认链接已过期，请重新设置两步验证。"_q;
}

inline QString AutostartEnableError() {
	return u"无法注册开机自启动。"_q;
}

} // namespace Hard
} // namespace Lang
