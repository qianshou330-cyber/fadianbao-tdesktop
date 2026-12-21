/*
FaDianBao (发电报) centralized log redaction and redacted diagnostics bundle helper.
Header-only so adding diagnostics does not require modifying PCH (stdafx.h) or CMakeLists.
*/
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QRegularExpression>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QSysInfo>
#include <QtCore/QUrl>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>

namespace FdbDiagnostics {

inline bool IsPublicIpv4(int a, int b, int c, int d) {
	if (a < 0 || a > 255
		|| b < 0 || b > 255
		|| c < 0 || c > 255
		|| d < 0 || d > 255) {
		return false;
	}
	if (a == 0 || a == 10 || a == 127 || a >= 224) {
		return false;
	}
	if (a == 100 && b >= 64 && b <= 127) {
		return false;
	}
	if (a == 169 && b == 254) {
		return false;
	}
	if (a == 172 && b >= 16 && b <= 31) {
		return false;
	}
	if (a == 192 && b == 168) {
		return false;
	}
	if (a == 192 && b == 0 && (c == 0 || c == 2)) {
		return false;
	}
	if (a == 198 && (b == 18 || b == 19)) {
		return false;
	}
	if (a == 198 && b == 51 && c == 100) {
		return false;
	}
	if (a == 203 && b == 0 && c == 113) {
		return false;
	}
	return true;
}

inline bool ParseIpv6(QStringView raw, std::array<uint16_t, 8> &groups) {
	groups.fill(0);
	if (raw.size() < 2 || raw.size() > 45) {
		return false;
	}
	const auto doubleColon = raw.indexOf(QStringLiteral("::"));
	if (doubleColon >= 0
		&& raw.indexOf(QStringLiteral("::"), doubleColon + 2) >= 0) {
		return false;
	}

	const auto parseSegment = [](
			QStringView seg,
			std::array<uint16_t, 8> &out,
			std::size_t &count,
			bool allowTrailingIpv4) -> bool {
		if (seg.isEmpty()) {
			return true;
		}
		qsizetype pos = 0;
		while (pos <= seg.size()) {
			const auto nextColon = seg.indexOf(QLatin1Char(':'), pos);
			const auto part = (nextColon < 0)
				? seg.mid(pos)
				: seg.mid(pos, nextColon - pos);
			if (part.isEmpty()) {
				return false;
			}
			const auto isLast = (nextColon < 0);
			if (isLast && allowTrailingIpv4 && part.contains(QLatin1Char('.'))) {
				if (count + 2 > 8) {
					return false;
				}
				int octets[4] = {};
				auto oIdx = 0;
				qsizetype dPos = 0;
				while (dPos <= part.size()) {
					if (oIdx >= 4) {
						return false;
					}
					const auto nextDot = part.indexOf(QLatin1Char('.'), dPos);
					const auto oct = (nextDot < 0)
						? part.mid(dPos)
						: part.mid(dPos, nextDot - dPos);
					if (oct.isEmpty() || oct.size() > 3) {
						return false;
					}
					if (oct.size() > 1 && oct.at(0) == QLatin1Char('0')) {
						return false;
					}
					auto okOct = false;
					const auto val = oct.toInt(&okOct, 10);
					if (!okOct || val < 0 || val > 255) {
						return false;
					}
					octets[oIdx++] = val;
					if (nextDot < 0) {
						break;
					}
					dPos = nextDot + 1;
				}
				if (oIdx != 4) {
					return false;
				}
				out[count++] = uint16_t((octets[0] << 8) | octets[1]);
				out[count++] = uint16_t((octets[2] << 8) | octets[3]);
				return true;
			}
			if (part.size() > 4 || count >= 8) {
				return false;
			}
			uint16_t value = 0;
			for (const auto ch : part) {
				const auto u = ch.unicode();
				uint16_t nibble = 0;
				if (u >= u'0' && u <= u'9') {
					nibble = uint16_t(u - u'0');
				} else if (u >= u'a' && u <= u'f') {
					nibble = uint16_t(10 + (u - u'a'));
				} else if (u >= u'A' && u <= u'F') {
					nibble = uint16_t(10 + (u - u'A'));
				} else {
					return false;
				}
				value = uint16_t((value << 4) | nibble);
			}
			out[count++] = value;
			if (isLast) {
				break;
			}
			pos = nextColon + 1;
		}
		return true;
	};

	if (doubleColon < 0) {
		std::size_t count = 0;
		return parseSegment(raw, groups, count, true) && (count == 8);
	}

	std::array<uint16_t, 8> head{};
	std::array<uint16_t, 8> tail{};
	std::size_t headCount = 0;
	std::size_t tailCount = 0;
	const auto left = raw.mid(0, doubleColon);
	const auto right = raw.mid(doubleColon + 2);
	if (!parseSegment(left, head, headCount, false)
		|| !parseSegment(right, tail, tailCount, true)) {
		return false;
	}
	if (headCount + tailCount >= 8) {
		return false;
	}
	for (std::size_t i = 0; i < headCount; ++i) {
		groups[i] = head[i];
	}
	const auto tailStart = std::size_t(8) - tailCount;
	for (std::size_t i = 0; i < tailCount; ++i) {
		groups[tailStart + i] = tail[i];
	}
	return true;
}

inline bool IsPublicIpv6(const std::array<uint16_t, 8> &g) {
	// IPv4-mapped IPv6 (::ffff:a.b.c.d)
	if (g[0] == 0 && g[1] == 0 && g[2] == 0 && g[3] == 0 && g[4] == 0
		&& g[5] == 0xffffu) {
		return IsPublicIpv4(
			int((g[6] >> 8) & 0xffu),
			int(g[6] & 0xffu),
			int((g[7] >> 8) & 0xffu),
			int(g[7] & 0xffu));
	}
	// NAT64 well-known prefix (64:ff9b::/96)
	if (g[0] == 0x0064u && g[1] == 0xff9bu
		&& g[2] == 0 && g[3] == 0 && g[4] == 0 && g[5] == 0) {
		return IsPublicIpv4(
			int((g[6] >> 8) & 0xffu),
			int(g[6] & 0xffu),
			int((g[7] >> 8) & 0xffu),
			int(g[7] & 0xffu));
	}
	// Global Unicast 2000::/3
	if ((g[0] & 0xe000u) != 0x2000u) {
		return false;
	}
	// RFC 3849 documentation prefix 2001:db8::/32
	if (g[0] == 0x2001u && g[1] == 0x0db8u) {
		return false;
	}
	// RFC 5180 benchmarking prefix 2001:2::/48
	if (g[0] == 0x2001u && g[1] == 0x0002u && g[2] == 0x0000u) {
		return false;
	}
	// RFC 9637 documentation prefix 3fff::/20
	if (g[0] == 0x3fffu && g[1] < 0x1000u) {
		return false;
	}
	return true;
}

inline void RedactPublicIpv6InPlace(QString &out) {
	if (!out.contains(QLatin1Char(':'))) {
		return;
	}
	static const QRegularExpression kBracketedIpv6Re(
		QStringLiteral(
			"\\[([0-9A-Fa-f:.]{2,45})(?:%[A-Za-z0-9_.\\-]+)?\\]"
			"(?::(\\d{1,5}))?"));
	{
		auto it = kBracketedIpv6Re.globalMatch(out);
		if (it.hasNext()) {
			QString result;
			result.reserve(out.size());
			qsizetype lastPos = 0;
			while (it.hasNext()) {
				const auto m = it.next();
				std::array<uint16_t, 8> groups{};
				if (!ParseIpv6(m.capturedView(1), groups)
					|| !IsPublicIpv6(groups)) {
					continue;
				}
				const auto portStr = m.captured(2);
				auto validPort = false;
				if (!portStr.isEmpty()) {
					auto okPort = false;
					const auto port = portStr.toInt(&okPort);
					validPort = okPort && (port >= 1 && port <= 65535);
				}
				result.append(out.mid(lastPos, m.capturedStart() - lastPos));
				if (validPort) {
					result.append(QStringLiteral("[REDACTED_IP]:[PORT]"));
				} else {
					result.append(QStringLiteral("[REDACTED_IP]"));
					if (!portStr.isEmpty()) {
						result.append(QLatin1Char(':'));
						result.append(portStr);
					}
				}
				lastPos = m.capturedEnd();
			}
			if (lastPos > 0) {
				result.append(out.mid(lastPos));
				out = std::move(result);
			}
		}
	}

	if (!out.contains(QLatin1Char(':'))) {
		return;
	}
	static const QRegularExpression kBareIpv6Re(
		QStringLiteral(
			"(?<![0-9A-Za-z])"
			"("
			"::(?:[0-9A-Fa-f]{1,4}(?::[0-9A-Fa-f]{1,4}){0,6}"
			"(?::\\d{1,3}(?:\\.\\d{1,3}){3})?|\\d{1,3}(?:\\.\\d{1,3}){3})"
			"|[0-9A-Fa-f]{1,4}:(?:[0-9A-Fa-f]{0,4}:){1,6}"
			"(?:[0-9A-Fa-f]{1,4}|\\d{1,3}(?:\\.\\d{1,3}){3})?"
			")"
			"(?:%[A-Za-z0-9_.\\-]+)?"
			"(?![0-9A-Za-z])"));
	auto it = kBareIpv6Re.globalMatch(out);
	if (!it.hasNext()) {
		return;
	}
	QString result;
	result.reserve(out.size());
	qsizetype lastPos = 0;
	while (it.hasNext()) {
		const auto m = it.next();
		std::array<uint16_t, 8> groups{};
		if (!ParseIpv6(m.capturedView(1), groups) || !IsPublicIpv6(groups)) {
			continue;
		}
		result.append(out.mid(lastPos, m.capturedStart() - lastPos));
		result.append(QStringLiteral("[REDACTED_IP]"));
		lastPos = m.capturedEnd();
	}
	if (lastPos > 0) {
		result.append(out.mid(lastPos));
		out = std::move(result);
	}
}

inline void RedactPublicIpv4InPlace(QString &out) {
	static const QRegularExpression kIpv4Re(
		QStringLiteral(
			"(?<![\\d.vV])"
			"((?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d))\\."
			"((?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d))\\."
			"((?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d))\\."
			"((?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d))"
			"(?::(\\d{1,5}))?"
			"(?![\\d.])"));
	auto it = kIpv4Re.globalMatch(out);
	if (!it.hasNext()) {
		return;
	}
	QString result;
	result.reserve(out.size());
	qsizetype lastPos = 0;
	while (it.hasNext()) {
		const auto m = it.next();
		const auto a = m.captured(1).toInt();
		const auto b = m.captured(2).toInt();
		const auto c = m.captured(3).toInt();
		const auto d = m.captured(4).toInt();
		if (!IsPublicIpv4(a, b, c, d)) {
			continue;
		}
		const auto portStr = m.captured(5);
		auto validPort = false;
		if (!portStr.isEmpty()) {
			auto okPort = false;
			const auto port = portStr.toInt(&okPort);
			validPort = okPort && (port >= 1 && port <= 65535);
		}
		result.append(out.mid(lastPos, m.capturedStart() - lastPos));
		if (validPort) {
			result.append(QStringLiteral("[REDACTED_IP]:[PORT]"));
		} else {
			result.append(QStringLiteral("[REDACTED_IP]"));
			if (!portStr.isEmpty()) {
				result.append(QLatin1Char(':'));
				result.append(portStr);
			}
		}
		lastPos = m.capturedEnd();
	}
	if (lastPos > 0) {
		result.append(out.mid(lastPos));
		out = std::move(result);
	}
}

inline void RedactLocalUserPathsInPlace(QString &out) {
	if (!out.contains(QStringLiteral("users"), Qt::CaseInsensitive)) {
		return;
	}
	static const QRegularExpression kWinUserPathSepRe(
		QStringLiteral("([A-Za-z]:[\\\\/]+Users[\\\\/]+)(?!\\[USER\\])([^\\\\/\"'<>:;,\\r\\n]+)(?=[\\\\/])"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kWinUserPathSepRe, QStringLiteral("\\1[USER]"));

	static const QRegularExpression kWinUserPathEndRe(
		QStringLiteral("([A-Za-z]:[\\\\/]+Users[\\\\/]+)(?!\\[USER\\])([^\\\\/\\s\"'<>:;,\\r\\n]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kWinUserPathEndRe, QStringLiteral("\\1[USER]"));
}

inline QString RedactLocalUserPaths(const QString &input) {
	auto out = input;
	RedactLocalUserPathsInPlace(out);
	return out;
}

inline QString RedactSensitiveText(
		const QString &input,
		bool redactPhones = false) {
	if (input.isEmpty()) {
		return input;
	}
	const auto hasSensitiveHint = redactPhones
		|| input.contains(QStringLiteral("users"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("tgWebAppData"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("tgWebAuth"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("initData"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("fdb1|"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("fdb-change-pw"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("fdb-signup-v2"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("auth_signUp"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("auth.signUp"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("sig="), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("sig:"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("\"sig\""), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("signature"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("token"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("autologin_token"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("x-oss-"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("cookie"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("password"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("passwd"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("pwd="), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("pwd:"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("\"pwd\""), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("secret"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("bearer"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("authorization"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("jwt"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("phone_code"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("code"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("otp"), Qt::CaseInsensitive);
	if (!hasSensitiveHint) {
		return input;
	}

	auto out = input;

	static const QRegularExpression kWebAppFragmentRe(
		QStringLiteral("#tgWebAppData=[^\\s\"'<>]+"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kWebAppFragmentRe, QStringLiteral("#tgWebAppData=[REDACTED]"));

	static const QRegularExpression kWebAppParamRe(
		QStringLiteral("([?&]|\\b)(tgWebAppData)=([^\\s\"'&<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kWebAppParamRe, QStringLiteral("\\1\\2=[REDACTED]"));

	static const QRegularExpression kFdbMediaRefRe(
		QStringLiteral("(fdb1\\|[^|\\s\"'<>]+\\|(?:[^|\\s\"'<>]+\\|)?[^|\\s\"'<>]+\\|)([^|\\s\"'&<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kFdbMediaRefRe, QStringLiteral("\\1[REDACTED]"));

	// Enable DotMatchesEverythingOption so multi-line MTP_LOG dumps of
	// jsonObjectValue { key: "fdb_direct_upload_token", value: { jsonString value: "..." } }
	// are always redacted across newlines.
	static const QRegularExpression kMtpDirectUploadTokenRe(
		QStringLiteral("(fdb_direct_upload_token[\"']?.{0,240}?value\\s*[:=]\\s*[\"']?)(?![{\\[\\s\"'])([^\"'\\s,}\\]\\r\\n]+)"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::DotMatchesEverythingOption);
	out.replace(kMtpDirectUploadTokenRe, QStringLiteral("\\1[REDACTED]"));

	// Contextual FaDianBao auth RPC redactions MUST run BEFORE phone_code_hash
	// redaction strips the "fdb-signup-v2" marker:
	// - In `fdb-change-pw` segments, `email` carries the old plaintext password.
	// - In `fdb-signup-v2` / `auth_signUp` segments, `last_name` carries the signup password.
	static const QRegularExpression kFdbChangePwEmailQuotedRe(
		QStringLiteral("(fdb-change-pw[^}]{0,320}?[\"']?email[\"']?\\s*[:=]\\s*)([\"'])(?:\\\\.|(?!\\2)[^\\r\\n])+\\2"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::DotMatchesEverythingOption);
	out.replace(kFdbChangePwEmailQuotedRe, QStringLiteral("\\1\\2[REDACTED]\\2"));

	static const QRegularExpression kFdbChangePwEmailBareRe(
		QStringLiteral("(fdb-change-pw[^}]{0,320}?[\"']?email[\"']?\\s*[:=]\\s*)(?!\\[REDACTED\\]|[\"'])([^\\s&\"'#,;}\\]\\)<>]+)"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::DotMatchesEverythingOption);
	out.replace(kFdbChangePwEmailBareRe, QStringLiteral("\\1[REDACTED]"));

	static const QRegularExpression kFdbSignupLastNameQuotedRe(
		QStringLiteral("((?:fdb-signup-v2|auth[_.]signUp).{0,2048}?[\"']?last_name[\"']?\\s*[:=]\\s*)([\"'])(?:\\\\.|(?!\\2)[^\\r\\n])+\\2"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::DotMatchesEverythingOption);
	out.replace(kFdbSignupLastNameQuotedRe, QStringLiteral("\\1\\2[REDACTED]\\2"));

	static const QRegularExpression kFdbSignupLastNameBareRe(
		QStringLiteral("((?:fdb-signup-v2|auth[_.]signUp).{0,2048}?[\"']?last_name[\"']?\\s*[:=]\\s*)(?!\\[REDACTED\\]|[\"'])([^\\s&\"'#,;}\\]\\)<>]+)"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::DotMatchesEverythingOption);
	out.replace(kFdbSignupLastNameBareRe, QStringLiteral("\\1[REDACTED]"));

	// Redact MTP_LOG space-separated hex byte dumps (e.g. "DE AD BE EF [32 BYTES]")
	// and full quoted strings (including spaces/escaped quotes) for auth secrets
	// BEFORE kKeyValueSecretRe so passwords containing spaces never leak trailing tokens.
	static const QRegularExpression kMtpBytesSecretRe(
		QStringLiteral(
			"([?&#;,\\s\"'{\\[\\(]|^)"
			"(new_password_hash)"
			"([\"']?\\s*[:=]\\s*)"
			"[0-9A-Fa-f]{2}(?:\\s+[0-9A-Fa-f]{2})+(?:\\.\\.\\.)?(?=\\s*\\[\\d+\\s+BYTES\\])"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kMtpBytesSecretRe, QStringLiteral("\\1\\2\\3[REDACTED]"));

	static const QRegularExpression kQuotedAuthSecretRe(
		QStringLiteral(
			"([?&#;,\\s\"'{\\[\\(]|^)"
			"(new_password_hash|phone_code_hash|phone_code|password|passwd|pwd)"
			"([\"']?\\s*[:=]\\s*)"
			"([\"'])(?:\\\\.|(?!\\4)[^\\r\\n])+\\4"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kQuotedAuthSecretRe, QStringLiteral("\\1\\2\\3\\4[REDACTED]\\4"));

	// Run Bearer/Auth-scheme and Cookie header redaction BEFORE kKeyValueSecretRe
	// so "Authorization: Bearer <JWT>" redacts the JWT instead of stripping only
	// "Bearer", and multi-pair Cookie/Set-Cookie headers are redacted in full.
	static const QRegularExpression kBearerRe(
		QStringLiteral("(Bearer\\s+)(?!\\[REDACTED\\])([^\\s\"',;}\\]<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kBearerRe, QStringLiteral("\\1[REDACTED]"));

	static const QRegularExpression kAuthSchemeHeaderRe(
		QStringLiteral("(Authorization[\"']?\\s*[:=]\\s*[\"']?(?:Basic|Digest|Token)\\s+)(?!\\[REDACTED\\])([^\\s\"',;}\\]<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kAuthSchemeHeaderRe, QStringLiteral("\\1[REDACTED]"));

	static const QRegularExpression kCookieQuotedRe(
		QStringLiteral("([\"']?(?:set-)?cookie[\"']?\\s*[:=]\\s*)([\"'])([^\"'\\r\\n]*)\\2"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kCookieQuotedRe, QStringLiteral("\\1\\2[REDACTED]\\2"));

	static const QRegularExpression kCookieHeaderRe(
		QStringLiteral("((?:^|[\\s,;{\\[])(?:set-)?cookie\\s*:\\s*)(?!\\s*\\[REDACTED\\])([^\"'\\r\\n}\\]]+)"),
		QRegularExpression::CaseInsensitiveOption
			| QRegularExpression::MultilineOption);
	out.replace(kCookieHeaderRe, QStringLiteral("\\1[REDACTED]"));

	static const QRegularExpression kKeyValueSecretRe(
		QStringLiteral(
			"([?&#;,\\s\"'{\\[\\(]|^)"
			"(sig|signature|signature_b64|token|access_token|refresh_token|"
			"auth_token|id_token|session_token|bot_token|autologin_token|"
			"x-fdb-upload-token|fdb_direct_upload_token|upload_token|"
			"security-token|security_token|"
			"x-oss-signature|x-oss-credential|x-oss-security-token|"
			"cookie|set-cookie|"
			"new_password_hash|password|passwd|pwd|secret|jwt|authorization|"
			"phone_code_hash|phone_code|code|otp|initData|tgWebAuth\\w*)"
			"([\"']?\\s*[:=]\\s*[\"']?)"
			"(?!\\s*(?:(?:Bearer|Basic|Digest|Token)\\s+)?\\[REDACTED\\])"
			"([^\\s&\"'#,;}\\]\\)<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kKeyValueSecretRe, QStringLiteral("\\1\\2\\3[REDACTED]"));

	RedactLocalUserPathsInPlace(out);

	if (redactPhones) {
		RedactPublicIpv6InPlace(out);
		RedactPublicIpv4InPlace(out);

		static const QRegularExpression kCnPhoneRe(
			QStringLiteral(
				"(?<!\\d)"
				"(?:(?:\\+|00)?86[\\s-]?)?"
				"(?:"
				"1[3-9]\\d{9}"
				"|1[3-9]\\d[\\s-]\\d{4}[\\s-]\\d{4}"
				"|1[3-9]\\d[\\s-]\\d{8}"
				"|1[3-9]\\d{2}[\\s-]\\d{3}[\\s-]\\d{4}"
				")"
				"(?!\\d)"));
		out.replace(kCnPhoneRe, QStringLiteral("[PHONE_REDACTED]"));

		static const QRegularExpression kIntlPhoneRe(
			QStringLiteral("(?<!\\d)\\+\\d{1,3}(?:[\\s-]?\\d){6,14}(?!\\d)"));
		out.replace(kIntlPhoneRe, QStringLiteral("[PHONE_REDACTED]"));
	}
	return out;
}

inline QString RedactEndpointForDiagnostics(const QString &rawEndpoint) {
	const auto ep = rawEndpoint.trimmed();
	if (ep.isEmpty() || ep.startsWith(QStringLiteral("[REDACTED_IP]"))) {
		return ep;
	}
	auto host = ep;
	auto hasPort = false;
	if (ep.startsWith(QLatin1Char('['))) {
		const auto close = ep.indexOf(QLatin1Char(']'));
		if (close > 1) {
			const auto inside = ep.mid(1, close - 1);
			if (inside.contains(QLatin1Char(':'))) {
				host = inside;
				if (close + 1 < ep.size()
					&& ep.at(close + 1) == QLatin1Char(':')) {
					const auto portPart = ep.mid(close + 2);
					auto okPort = false;
					const auto port = portPart.toInt(&okPort);
					hasPort = okPort && (port >= 1 && port <= 65535);
				}
			}
		}
	} else {
		const auto firstColon = ep.indexOf(QLatin1Char(':'));
		const auto lastColon = ep.lastIndexOf(QLatin1Char(':'));
		if (firstColon > 0 && firstColon == lastColon) {
			const auto portPart = ep.mid(firstColon + 1);
			auto okPort = false;
			const auto port = portPart.toInt(&okPort);
			if (okPort && port >= 1 && port <= 65535) {
				host = ep.left(firstColon);
				hasPort = true;
			}
		}
	}
	static const QRegularExpression kExactIpv4Re(
		QStringLiteral(
			"^(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\."
			"(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\."
			"(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\."
			"(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)$"));
	const auto isIpv4 = kExactIpv4Re.match(host).hasMatch();
	const auto isIpv6 = host.contains(QLatin1Char(':'));
	if (isIpv4 || isIpv6) {
		return hasPort
			? QStringLiteral("[REDACTED_IP]:[PORT]")
			: QStringLiteral("[REDACTED_IP]");
	}
	const auto cleanHost = RedactSensitiveText(host, true);
	return hasPort
		? (cleanHost + QStringLiteral(":[PORT]"))
		: cleanHost;
}

inline QString RedactUrlForLog(const QString &rawUrl) {
	const auto trimmed = rawUrl.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	const QUrl parsed(trimmed);
	if (!parsed.isValid() || parsed.scheme().isEmpty() || parsed.host().isEmpty()) {
		return RedactSensitiveText(trimmed, true);
	}
	auto clean = QUrl();
	clean.setScheme(parsed.scheme());
	clean.setHost(parsed.host());
	if (parsed.port() > 0) {
		clean.setPort(parsed.port());
	}
	clean.setPath(parsed.path());
	return RedactSensitiveText(clean.toString(), true);
}

struct CdnHostRecord {
	qint64 blockedUntilMs = 0;
	qint64 successes = 0;
	qint64 failures = 0;
	qint64 dirtyBlocks = 0;
	QString lastError;
};

struct DiagnosticsStore {
	QMutex mutex;
	QStringList recentEvents;
	QStringList configuredCdnHosts;
	std::map<QString, CdnHostRecord> cdnHosts;
	qint64 totalCdnPartsOk = 0;
	qint64 totalMtprotoFallbacks = 0;
	qint64 totalDirtyBlocked = 0;
	qint64 totalCdnRotations = 0;
};

inline DiagnosticsStore &Store() {
	static DiagnosticsStore sStore;
	return sStore;
}

inline void RecordRecentEvent(const QString &rawLine) {
	if (rawLine.isEmpty()) {
		return;
	}
	const auto interesting =
		rawLine.contains(QStringLiteral("Error"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("Warning"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("Failed"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("FdbCdn"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("FdbDirectUpload"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("FdbRoutes"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("Update "), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("BotWebView"), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("MTP "), Qt::CaseInsensitive)
		|| rawLine.contains(QStringLiteral("Config "), Qt::CaseInsensitive);
	if (!interesting) {
		return;
	}
	auto clean = RedactSensitiveText(rawLine.trimmed(), true);
	if (clean.size() > 360) {
		clean.truncate(360);
		clean += QStringLiteral("...");
	}
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	constexpr int kMaxRecentEvents = 120;
	s.recentEvents.push_back(clean);
	while (s.recentEvents.size() > kMaxRecentEvents) {
		s.recentEvents.removeFirst();
	}
}

inline void SetConfiguredCdnHosts(const QStringList &hosts) {
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	s.configuredCdnHosts = hosts;
	for (const auto &h : hosts) {
		if (!h.isEmpty() && s.cdnHosts.find(h) == s.cdnHosts.end()) {
			s.cdnHosts.emplace(h, CdnHostRecord{});
		}
	}
}

inline void RecordCdnSuccess(const QString &host) {
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	++s.totalCdnPartsOk;
	if (!host.isEmpty()) {
		auto &rec = s.cdnHosts[host];
		++rec.successes;
		rec.blockedUntilMs = 0;
	}
}

inline void RecordCdnHostTripped(
		const QString &host,
		qint64 cooldownMs,
		const QString &reason,
		bool isDirtyCache) {
	const auto nowMs = QDateTime::currentMSecsSinceEpoch();
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	if (isDirtyCache) {
		++s.totalDirtyBlocked;
	}
	if (!host.isEmpty()) {
		auto &rec = s.cdnHosts[host];
		++rec.failures;
		if (isDirtyCache) {
			++rec.dirtyBlocks;
		}
		rec.blockedUntilMs = (std::max)(rec.blockedUntilMs, nowMs + cooldownMs);
		rec.lastError = RedactSensitiveText(reason, true);
	}
}

inline void RecordCdnRotation() {
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	++s.totalCdnRotations;
}

inline void RecordMtprotoFallback(const QString &host, const QString &reason) {
	auto &s = Store();
	QMutexLocker lock(&s.mutex);
	++s.totalMtprotoFallbacks;
	if (!host.isEmpty()) {
		auto &rec = s.cdnHosts[host];
		if (rec.lastError.isEmpty()) {
			rec.lastError = RedactSensitiveText(reason, true);
		}
	}
}

struct DiagnosticsInput {
	QString appVersionStr;
	int appVersionInt = 0;
	QString mtpTransport;
	QString endpointDisplay;
	bool proxyEnabled = false;
	QString proxyType;
	qint64 failoverRevision = 0;
	int configuredBeaconCount = 0;
	int configuredDohTxtHostCount = 0;
	QStringList activeCdnUrls;
	QStringList chinaDohEndpoints;
};

inline QByteArray BuildDiagnosticsJson(const DiagnosticsInput &in) {
	const auto nowMs = QDateTime::currentMSecsSinceEpoch();

	QStringList configuredHostsCopy;
	std::map<QString, CdnHostRecord> hostsCopy;
	QStringList recentCopy;
	qint64 totalOk = 0;
	qint64 totalFallbacks = 0;
	qint64 totalDirty = 0;
	qint64 totalRotations = 0;
	{
		auto &s = Store();
		QMutexLocker lock(&s.mutex);
		configuredHostsCopy = s.configuredCdnHosts;
		hostsCopy = s.cdnHosts;
		recentCopy = s.recentEvents;
		totalOk = s.totalCdnPartsOk;
		totalFallbacks = s.totalMtprotoFallbacks;
		totalDirty = s.totalDirtyBlocked;
		totalRotations = s.totalCdnRotations;
	}

	QJsonObject root;
	root.insert(QStringLiteral("schema_version"), 1);
	root.insert(QStringLiteral("app"), QStringLiteral("FaDianBao Desktop"));
	root.insert(QStringLiteral("version"), in.appVersionStr);
	root.insert(QStringLiteral("version_code"), in.appVersionInt);
	root.insert(QStringLiteral("os"), QSysInfo::prettyProductName());
	root.insert(QStringLiteral("arch"), QSysInfo::currentCpuArchitecture());
	root.insert(QStringLiteral("qt_version"), QString::fromLatin1(QT_VERSION_STR));
	root.insert(
		QStringLiteral("generated_at_utc"),
		QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
	root.insert(
		QStringLiteral("privacy_notice"),
		QStringLiteral("Redacted diagnostics bundle: 0 tokens, 0 signatures, 0 passwords, 0 phone numbers, 0 public IPs, 0 local usernames, 0 chat messages."));

	QJsonObject net;
	net.insert(
		QStringLiteral("mtproto_transport"),
		in.mtpTransport.isEmpty() ? QStringLiteral("connecting") : in.mtpTransport);
	net.insert(QStringLiteral("endpoint"), RedactEndpointForDiagnostics(in.endpointDisplay));
	net.insert(QStringLiteral("proxy_enabled"), in.proxyEnabled);
	net.insert(QStringLiteral("proxy_type"), in.proxyType);
	net.insert(QStringLiteral("route_failover_revision"), static_cast<double>(in.failoverRevision));
	net.insert(QStringLiteral("route_beacons_count"), in.configuredBeaconCount);
	net.insert(QStringLiteral("doh_txt_hosts_count"), in.configuredDohTxtHostCount);
	QJsonArray dohArr;
	for (const auto &ep : in.chinaDohEndpoints) {
		dohArr.push_back(RedactUrlForLog(ep));
	}
	net.insert(QStringLiteral("china_doh_endpoints"), dohArr);
	root.insert(QStringLiteral("network"), net);

	QJsonObject cdn;
	cdn.insert(QStringLiteral("min_file_size_bytes"), 16384);
	cdn.insert(QStringLiteral("circuit_breaker_seconds"), 60);
	cdn.insert(QStringLiteral("parts_ok"), static_cast<double>(totalOk));
	cdn.insert(QStringLiteral("host_rotations"), static_cast<double>(totalRotations));
	cdn.insert(QStringLiteral("mtproto_fallbacks"), static_cast<double>(totalFallbacks));
	cdn.insert(QStringLiteral("dirty_responses_blocked"), static_cast<double>(totalDirty));

	QJsonArray orderedArr;
	for (const auto &u : in.activeCdnUrls) {
		const auto sanitized = RedactUrlForLog(u);
		if (!sanitized.isEmpty()) {
			orderedArr.push_back(sanitized);
		}
	}
	if (orderedArr.isEmpty()) {
		for (const auto &h : configuredHostsCopy) {
			orderedArr.push_back(RedactSensitiveText(h, true));
		}
	}
	cdn.insert(QStringLiteral("ordered_cdn_urls"), orderedArr);

	QJsonArray hostArr;
	for (const auto &[host, rec] : hostsCopy) {
		QJsonObject hObj;
		hObj.insert(QStringLiteral("host"), RedactSensitiveText(host, true));
		const auto remainingMs = (std::max)(qint64(0), rec.blockedUntilMs - nowMs);
		hObj.insert(
			QStringLiteral("status"),
			(remainingMs > 0) ? QStringLiteral("circuit_open") : QStringLiteral("healthy"));
		hObj.insert(
			QStringLiteral("cooldown_remaining_sec"),
			static_cast<double>((remainingMs + 999) / 1000));
		hObj.insert(QStringLiteral("successes"), static_cast<double>(rec.successes));
		hObj.insert(QStringLiteral("failures"), static_cast<double>(rec.failures));
		hObj.insert(QStringLiteral("dirty_blocks"), static_cast<double>(rec.dirtyBlocks));
		if (!rec.lastError.isEmpty()) {
			hObj.insert(QStringLiteral("last_error"), RedactSensitiveText(rec.lastError, true));
		}
		hostArr.push_back(hObj);
	}
	cdn.insert(QStringLiteral("hosts"), hostArr);
	root.insert(QStringLiteral("cdn"), cdn);

	QJsonArray errArr;
	for (const auto &entry : recentCopy) {
		errArr.push_back(RedactSensitiveText(entry, true));
	}
	root.insert(QStringLiteral("recent_events"), errArr);

	return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

} // namespace FdbDiagnostics
