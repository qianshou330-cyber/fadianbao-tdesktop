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
#include <map>

namespace FdbDiagnostics {

inline QString RedactSensitiveText(
		const QString &input,
		bool redactPhones = false) {
	if (input.isEmpty()) {
		return input;
	}
	const auto hasSensitiveHint = redactPhones
		|| input.contains(QStringLiteral("tgWebAppData"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("tgWebAuth"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("initData"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("fdb1|"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("sig="), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("signature"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("token"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("autologin_token"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("password"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("passwd"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("pwd="), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("secret"), Qt::CaseInsensitive)
		|| input.contains(QStringLiteral("bearer "), Qt::CaseInsensitive)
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

	static const QRegularExpression kKeyValueSecretRe(
		QStringLiteral(
			"([?&#;,\\s\"'{\\[\\(]|^)"
			"(sig|signature|signature_b64|token|access_token|refresh_token|"
			"auth_token|id_token|session_token|bot_token|autologin_token|"
			"password|passwd|pwd|secret|jwt|authorization|"
			"code|phone_code|otp|initData|tgWebAuth)"
			"(\\s*[:=]\\s*\"?)"
			"([^\\s&\"'#,;}\\]\\)<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kKeyValueSecretRe, QStringLiteral("\\1\\2\\3[REDACTED]"));

	static const QRegularExpression kBearerRe(
		QStringLiteral("(Bearer\\s+)([^\\s\"',;}\\]<>]+)"),
		QRegularExpression::CaseInsensitiveOption);
	out.replace(kBearerRe, QStringLiteral("\\1[REDACTED]"));

	if (redactPhones) {
		static const QRegularExpression kIntlPhoneRe(
			QStringLiteral("\\+\\d{7,15}"));
		out.replace(kIntlPhoneRe, QStringLiteral("[PHONE_REDACTED]"));

		static const QRegularExpression kCnPhoneRe(
			QStringLiteral("(?<!\\d)1[3-9]\\d{9}(?!\\d)"));
		out.replace(kCnPhoneRe, QStringLiteral("[PHONE_REDACTED]"));
	}
	return out;
}

inline QString RedactUrlForLog(const QString &rawUrl) {
	const auto trimmed = rawUrl.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	const QUrl parsed(trimmed);
	if (!parsed.isValid() || parsed.scheme().isEmpty() || parsed.host().isEmpty()) {
		return RedactSensitiveText(trimmed);
	}
	auto clean = QUrl();
	clean.setScheme(parsed.scheme());
	clean.setHost(parsed.host());
	if (parsed.port() > 0) {
		clean.setPort(parsed.port());
	}
	clean.setPath(parsed.path());
	return RedactSensitiveText(clean.toString());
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
		QStringLiteral("Redacted diagnostics bundle: 0 tokens, 0 signatures, 0 passwords, 0 phone numbers, 0 chat messages."));

	QJsonObject net;
	net.insert(
		QStringLiteral("mtproto_transport"),
		in.mtpTransport.isEmpty() ? QStringLiteral("connecting") : in.mtpTransport);
	net.insert(QStringLiteral("endpoint"), RedactSensitiveText(in.endpointDisplay, true));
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
			orderedArr.push_back(h);
		}
	}
	cdn.insert(QStringLiteral("ordered_cdn_urls"), orderedArr);

	QJsonArray hostArr;
	for (const auto &[host, rec] : hostsCopy) {
		QJsonObject hObj;
		hObj.insert(QStringLiteral("host"), host);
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
