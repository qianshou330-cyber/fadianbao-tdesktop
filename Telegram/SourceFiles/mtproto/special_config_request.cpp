/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mtproto/special_config_request.h"

#include "core/fdb_server_override.h"
#include "mtproto/details/mtproto_rsa_public_key.h"
#include "mtproto/mtproto_dc_options.h"
#include "mtproto/mtproto_auth_key.h"
#include "base/unixtime.h"
#include "base/openssl_help.h"
#include "base/call_delayed.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>

#include <openssl/evp.h>

#include <algorithm>
#include <optional>

namespace MTP::details {
namespace {

constexpr auto kSendNextTimeout = crl::time(800);
constexpr auto kMaxDynamicBeacons = 8;

constexpr auto kPublicKey = "\
-----BEGIN RSA PUBLIC KEY-----\n\
MIIBCgKCAQEAyr+18Rex2ohtVy8sroGPBwXD3DOoKCSpjDqYoXgCqB7ioln4eDCF\n\
fOBUlfXUEvM/fnKCpF46VkAftlb4VuPDeQSS/ZxZYEGqHaywlroVnXHIjgqoxiAd\n\
192xRGreuXIaUKmkwlM9JID9WS2jUsTpzQ91L8MEPLJ/4zrBwZua8W5fECwCCh2c\n\
9G5IzzBm+otMS/YKwmR1olzRCyEkyAEjXWqBI9Ftv5eG8m0VkBzOG655WIYdyV0H\n\
fDK/NWcvGqa0w/nriMD6mDjKOryamw0OP9QuYgMN0C9xMW9y8SmP4h92OAWodTYg\n\
Y1hZCxdv6cs5UnW9+PWvS+WIbkh+GaWYxwIDAQAB\n\
-----END RSA PUBLIC KEY-----\
"_cs;

[[nodiscard]] bool IsOfficialTelegramTxtDomain(const QString &domain) {
	const auto lower = domain.trimmed().toLower();
	return lower.isEmpty()
		|| lower == u"apv3.stel.com"_q
		|| lower == u"tapv3.stel.com"_q
		|| lower.endsWith(u".stel.com"_q)
		|| lower.endsWith(u".local"_q);
}

[[nodiscard]] QByteArray DecodeFlexibleBase64(const QString &input) {
	const auto trimmed = input.trimmed();
	if (trimmed.isEmpty()) {
		return {};
	}
	const auto urlSafe = trimmed.contains(QLatin1Char('-'))
		|| trimmed.contains(QLatin1Char('_'));
	return QByteArray::fromBase64(
		trimmed.toLatin1(),
		urlSafe ? QByteArray::Base64UrlEncoding : QByteArray::Base64Encoding);
}

[[nodiscard]] bool VerifyFdbEd25519(
		const QByteArray &message,
		const QByteArray &signature) {
	static const auto kPubKey = QByteArray::fromBase64(
		QByteArray(FdbConfig::kRouteSignPublicKeyB64));
	if (kPubKey.size() != 32 || signature.size() != 64 || message.isEmpty()) {
		return false;
	}
	EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(
		EVP_PKEY_ED25519,
		nullptr,
		reinterpret_cast<const unsigned char*>(kPubKey.constData()),
		size_t(kPubKey.size()));
	if (!pkey) {
		return false;
	}
	const auto pkeyGuard = gsl::finally([&] { EVP_PKEY_free(pkey); });

	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (!ctx) {
		return false;
	}
	const auto ctxGuard = gsl::finally([&] { EVP_MD_CTX_free(ctx); });

	if (EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) != 1) {
		return false;
	}
	return EVP_DigestVerify(
		ctx,
		reinterpret_cast<const unsigned char*>(signature.constData()),
		size_t(signature.size()),
		reinterpret_cast<const unsigned char*>(message.constData()),
		size_t(message.size())) == 1;
}

[[nodiscard]] qint64 ReadJsonInt64(
		const QJsonObject &obj,
		const QString &key) {
	const auto val = obj.value(key);
	if (val.isDouble()) {
		return static_cast<qint64>(val.toDouble(0.));
	} else if (val.isString()) {
		bool ok = false;
		const auto parsed = val.toString().trimmed().toLongLong(&ok);
		return ok ? parsed : 0;
	}
	return 0;
}

[[nodiscard]] std::optional<qint64> ParseExpiresAtSecs(const QJsonValue &val) {
	if (val.isUndefined() || val.isNull()) {
		return std::nullopt;
	}
	if (val.isDouble()) {
		const auto num = val.toDouble(0.);
		if (num <= 0.) {
			return qint64(0);
		}
		return (num > 100000000000.)
			? static_cast<qint64>(num / 1000.)
			: static_cast<qint64>(num);
	}
	if (val.isString()) {
		const auto s = val.toString().trimmed();
		if (s.isEmpty()) {
			return std::nullopt;
		}
		auto dt = QDateTime::fromString(s, Qt::ISODateWithMs);
		if (!dt.isValid()) {
			dt = QDateTime::fromString(s, Qt::ISODate);
		}
		if (dt.isValid()) {
			return dt.toSecsSinceEpoch();
		}
		bool ok = false;
		const auto num = s.toLongLong(&ok);
		if (ok && num > 0) {
			return (num > 100000000000LL) ? (num / 1000LL) : num;
		}
		return qint64(0);
	}
	return qint64(0);
}

[[nodiscard]] QString CleanDnsTxtRecord(const QString &raw) {
	auto s = raw.trimmed();
	if (s.isEmpty()) {
		return {};
	}
	if (s.startsWith(QLatin1Char('"'))
		&& s.endsWith(QLatin1Char('"'))
		&& s.size() >= 2) {
		s = s.mid(1, s.size() - 2);
	}
	static const QRegularExpression kQuotedChunksRe(QStringLiteral(R"("\s+")"));
	s.replace(kQuotedChunksRe, QString());
	s.replace(QStringLiteral("\\\""), QStringLiteral("\""));
	return s.trimmed();
}

bool CheckPhoneByPrefixesRules(const QString &phone, const QString &rules) {
	static const auto RegExp = QRegularExpression("[^0-9]");
	const auto check = QString(phone).replace(
		RegExp,
		QString());
	auto result = false;
	for (const auto &prefix : rules.split(',')) {
		if (prefix.isEmpty()) {
			result = true;
		} else if (prefix[0] == '+' && check.startsWith(prefix.mid(1))) {
			result = true;
		} else if (prefix[0] == '-' && check.startsWith(prefix.mid(1))) {
			return false;
		}
	}
	return result;
}

[[nodiscard]] QDateTime ParseHttpDate(const QString &date) {
	// Wed, 10 Jul 2019 14:33:38 GMT
	static const auto expression = QRegularExpression(
		R"(\w\w\w, (\d\d) (\w\w\w) (\d\d\d\d) (\d\d):(\d\d):(\d\d) GMT)");
	const auto match = expression.match(date);
	if (!match.hasMatch()) {
		return QDateTime();
	}

	const auto number = [&](int index) {
		return match.capturedView(index).toInt();
	};
	const auto day = number(1);
	const auto month = [&] {
		static const auto months = {
			"Jan",
			"Feb",
			"Mar",
			"Apr",
			"May",
			"Jun",
			"Jul",
			"Aug",
			"Sep",
			"Oct",
			"Nov",
			"Dec"
		};
		const auto captured = match.capturedView(2);
		for (auto i = begin(months); i != end(months); ++i) {
			if (captured == QString(*i)) {
				return 1 + int(i - begin(months));
			}
		}
		return 0;
	}();
	const auto year = number(3);
	const auto hour = number(4);
	const auto minute = number(5);
	const auto second = number(6);
	return QDateTime(
		QDate(year, month, day),
		QTime(hour, minute, second),
		Qt::UTC);
}

} // namespace

SpecialConfigRequest::SpecialConfigRequest(
	Fn<void(
		DcId dcId,
		const std::string &ip,
		int port,
		bytes::const_span secret)> callback,
	Fn<void()> timeDoneCallback,
	bool isTestMode,
	const QString &domainString,
	const QString &phone)
: _callback(std::move(callback))
, _timeDoneCallback(std::move(timeDoneCallback))
, _domainString(domainString)
, _phone(phone) {
	Expects((_callback == nullptr) != (_timeDoneCallback == nullptr));
	Q_UNUSED(isTestMode);

	// Follow 302 redirects (required for GitHub Releases latest download beacon).
	_manager.setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);

	// FaDianBao Anti-DDoS Failover: fetch Ed25519-signed route manifests from
	// HTTPS beacons and China-reachable DoH TXT resolvers (never official
	// Telegram Firebase / blocked Google DoH endpoints).
	const auto overrideCfg = FdbConfig::LoadRuntimeOverride();
	const auto state = FdbConfig::LoadRouteFailoverState();

	for (const auto &url : FdbConfig::DefaultRouteBeacons()) {
		enqueueBeaconUrl(url);
	}
	for (const auto &url : overrideCfg.beaconUrls) {
		enqueueBeaconUrl(url);
	}
	for (const auto &url : state.beaconUrls) {
		enqueueBeaconUrl(url);
	}

	auto dohTxtHosts = QStringList();
	const auto addDohHost = [&](const QString &raw) {
		const auto host = FdbConfig::NormalizeHost(raw);
		if (!host.isEmpty()
			&& FdbConfig::IsValidDnsTxtHost(host)
			&& !IsOfficialTelegramTxtDomain(host)
			&& !dohTxtHosts.contains(host, Qt::CaseInsensitive)) {
			dohTxtHosts.push_back(host);
		}
	};
	for (const auto &host : FdbConfig::DefaultDohTxtHosts()) {
		addDohHost(host);
	}
	for (const auto &host : overrideCfg.dohTxtHosts) {
		addDohHost(host);
	}
	for (const auto &host : state.dohTxtHosts) {
		addDohHost(host);
	}
	addDohHost(_domainString);

	for (const auto &txtHost : dohTxtHosts) {
		_attempts.push_back({ Type::Google, u"223.5.5.5"_q, txtHost });
		_attempts.push_back({ Type::Mozilla, u"doh.pub"_q, txtHost });
		_attempts.push_back({ Type::Mozilla, u"1.1.1.1"_q, txtHost });
	}

	if (_attempts.empty()) {
		return;
	}
	std::reverse(begin(_attempts), end(_attempts));
	sendNextRequest();
}

SpecialConfigRequest::SpecialConfigRequest(
	Fn<void(
		DcId dcId,
		const std::string &ip,
		int port,
		bytes::const_span secret)> callback,
	bool isTestMode,
	const QString &domainString,
	const QString &phone)
: SpecialConfigRequest(
	std::move(callback),
	nullptr,
	isTestMode,
	domainString,
	phone) {
}

SpecialConfigRequest::SpecialConfigRequest(
	Fn<void()> timeDoneCallback,
	bool isTestMode,
	const QString &domainString)
: SpecialConfigRequest(
	nullptr,
	std::move(timeDoneCallback),
	isTestMode,
	domainString,
	QString()) {
}

void SpecialConfigRequest::enqueueBeaconUrl(const QString &raw, bool immediate) {
	const auto url = raw.trimmed();
	if (!FdbConfig::IsValidHttpsBeaconUrl(url)
		|| _seenBeaconUrls.contains(url)) {
		return;
	}
	if (_seenBeaconUrls.size() >= kMaxDynamicBeacons + 8) {
		return;
	}
	_seenBeaconUrls.push_back(url);
	const auto attempt = Attempt{ Type::FdbBeacon, url, QString() };
	if (immediate) {
		performRequest(attempt);
	} else {
		_attempts.push_back(attempt);
	}
}

void SpecialConfigRequest::sendNextRequest() {
	if (_attempts.empty() || _deliveredEndpoints) {
		return;
	}

	const auto attempt = _attempts.back();
	_attempts.pop_back();
	if (!_attempts.empty()) {
		base::call_delayed(kSendNextTimeout, this, [=] {
			sendNextRequest();
		});
	}
	performRequest(attempt);
}

void SpecialConfigRequest::performRequest(const Attempt &attempt) {
	const auto type = attempt.type;
	auto url = QUrl();
	auto request = QNetworkRequest();
	switch (type) {
	case Type::FdbBeacon: {
		url = QUrl(attempt.data);
		request.setRawHeader("Accept", "application/json");
		request.setRawHeader("Cache-Control", "no-cache");
		request.setTransferTimeout(8000);
	} break;
	case Type::Mozilla: {
		const auto txtDomain = attempt.host.isEmpty()
			? _domainString
			: attempt.host;
		url.setScheme(u"https"_q);
		url.setHost(attempt.data);
		url.setPath(u"/dns-query"_q);
		QUrlQuery q;
		q.addQueryItem(u"name"_q, txtDomain);
		q.addQueryItem(u"type"_q, u"16"_q);
		url.setQuery(q);
		request.setRawHeader("accept", "application/dns-json");
		request.setTransferTimeout(6000);
	} break;
	case Type::Google: {
		const auto txtDomain = attempt.host.isEmpty()
			? _domainString
			: attempt.host;
		url.setScheme(u"https"_q);
		url.setHost(attempt.data);
		url.setPath(u"/resolve"_q);
		QUrlQuery q;
		q.addQueryItem(u"name"_q, txtDomain);
		q.addQueryItem(u"type"_q, u"16"_q);
		url.setQuery(q);
		request.setRawHeader("accept", "application/dns-json");
		request.setTransferTimeout(6000);
	} break;
	case Type::RemoteConfig:
	case Type::Realtime:
	case Type::FireStore:
		return;
	default: Unexpected("Type in SpecialConfigRequest::performRequest.");
	}
	if (!url.isValid()) {
		return;
	}
	request.setUrl(url);
	request.setRawHeader("User-Agent", DnsUserAgent());
	const auto reply = _requests.emplace_back(
		_manager.get(request)
	).reply;
	connect(reply, &QNetworkReply::finished, this, [=] {
		requestFinished(type, reply);
	});
}

void SpecialConfigRequest::handleHeaderUnixtime(
		not_null<QNetworkReply*> reply) {
	if (reply->error() != QNetworkReply::NoError) {
		return;
	}
	const auto date = QString::fromLatin1([&] {
		for (const auto &pair : reply->rawHeaderPairs()) {
			if (pair.first.compare("date", Qt::CaseInsensitive) == 0) {
				return pair.second;
			}
		}
		return QByteArray();
	}());
	if (date.isEmpty()) {
		return;
	}
	const auto parsed = ParseHttpDate(date);
	if (!parsed.isValid()) {
		LOG(("Config Error: Bad 'Date' header received: %1").arg(date));
		return;
	}
	base::unixtime::http_update(parsed.toSecsSinceEpoch());
	if (_timeDoneCallback) {
		_timeDoneCallback();
	}
}

void SpecialConfigRequest::requestFinished(
		Type type,
		not_null<QNetworkReply*> reply) {
	handleHeaderUnixtime(reply);
	const auto result = finalizeRequest(reply);
	if (!_callback || result.isEmpty()) {
		return;
	}

	switch (type) {
	case Type::FdbBeacon: {
		handleSignedManifest(result);
	} break;
	case Type::Mozilla:
	case Type::Google: {
		constexpr auto kTypeRestriction = 16; // TXT
		handleDnsTxtRecords(ParseDnsResponse(result, kTypeRestriction));
	} break;
	case Type::RemoteConfig:
	case Type::Realtime:
	case Type::FireStore:
		break;
	default: Unexpected("Type in SpecialConfigRequest::requestFinished.");
	}
}

bool SpecialConfigRequest::handleSignedManifest(const QByteArray &bytes) {
	if (bytes.isEmpty()) {
		return false;
	}
	auto error = QJsonParseError{ 0, QJsonParseError::NoError };
	const auto doc = QJsonDocument::fromJson(bytes, &error);
	if (error.error != QJsonParseError::NoError || !doc.isObject()) {
		LOG(("FdbRoutes Error: Failed to parse signed manifest JSON."));
		return false;
	}
	const auto envelope = doc.object();
	const auto payloadB64 = envelope.value(u"payload_b64"_q).toString().trimmed();
	const auto signatureB64 = envelope.value(u"signature_b64"_q).toString().trimmed();
	if (payloadB64.isEmpty() || signatureB64.isEmpty()) {
		LOG(("FdbRoutes Error: Missing payload_b64 or signature_b64."));
		return false;
	}
	const auto rawPayload = DecodeFlexibleBase64(payloadB64);
	const auto sigBytes = DecodeFlexibleBase64(signatureB64);
	if (!VerifyFdbEd25519(payloadB64.toUtf8(), sigBytes)
		&& !VerifyFdbEd25519(rawPayload, sigBytes)) {
		LOG(("FdbRoutes Error: Ed25519 signature verification FAILED."));
		return false;
	}

	const auto payloadDoc = QJsonDocument::fromJson(rawPayload, &error);
	if (error.error != QJsonParseError::NoError || !payloadDoc.isObject()) {
		LOG(("FdbRoutes Error: Invalid JSON inside verified payload_b64."));
		return false;
	}
	const auto payload = payloadDoc.object();

	// Enforce expires_at.
	if (const auto expSecs = ParseExpiresAtSecs(payload.value(u"expires_at"_q))) {
		const auto nowSecs = base::unixtime::http_valid()
			? qint64(base::unixtime::http_now())
			: QDateTime::currentSecsSinceEpoch();
		if (*expSecs <= 0 || nowSecs > *expSecs) {
			LOG(("FdbRoutes Error: Signed route manifest expired."));
			return false;
		}
	}

	// Enforce monotonic anti-rollback on revision (alias: version).
	auto revision = ReadJsonInt64(payload, u"revision"_q);
	if (revision <= 0) {
		revision = ReadJsonInt64(payload, u"version"_q);
	}
	const auto prevState = FdbConfig::LoadRouteFailoverState();
	if (revision > 0 && prevState.lastRevision > 0 && revision < prevState.lastRevision) {
		LOG(("FdbRoutes Error: Rejecting rollback revision %1 < %2."
			).arg(revision
			).arg(prevState.lastRevision));
		return false;
	}

	// Collect learned revision, beacon URLs, and DoH TXT hosts.
	FdbConfig::RouteFailoverState nextState;
	nextState.lastRevision = revision;
	for (const auto &v : payload.value(u"beacon_urls"_q).toArray()) {
		const auto u = v.toString().trimmed();
		if (FdbConfig::IsValidHttpsBeaconUrl(u)) {
			nextState.beaconUrls.push_back(u);
		}
	}
	for (const auto &v : payload.value(u"doh_txt_hosts"_q).toArray()) {
		const auto h = FdbConfig::NormalizeHost(v.toString());
		if (FdbConfig::IsValidDnsTxtHost(h) && !IsOfficialTelegramTxtDomain(h)) {
			nextState.dohTxtHosts.push_back(h);
		}
	}

	struct Candidate {
		DcId dcId = 0;
		std::string host;
		int port = 0;
		int priority = 100;
		QString updateUrlPrefix;
		QString apiUrl;
	};
	auto candidates = std::vector<Candidate>();
	const auto endpoints = payload.value(u"endpoints"_q).toArray();
	for (const auto &entry : endpoints) {
		if (!entry.isObject()) {
			continue;
		}
		const auto ep = entry.toObject();
		const auto host = FdbConfig::NormalizeHost(
			ep.value(u"mtproto_host"_q).toString());
		const auto port = ep.value(u"mtproto_port"_q).toInt(0);
		if (!FdbConfig::IsValidHost(host) || port <= 0 || port > 65535) {
			continue;
		}
		const auto rawDc = ep.value(u"dc_id"_q).toInt(0);
		const auto dcId = (rawDc >= 1 && rawDc <= 5) ? DcId(rawDc) : DcId(0);
		const auto priority = ep.value(u"priority"_q).toInt(100);
		const auto upd = ep.value(u"update_url_prefix"_q).toString().trimmed();
		const auto api = ep.value(u"api_url"_q).toString().trimmed();
		candidates.push_back({
			.dcId = dcId,
			.host = host.toStdString(),
			.port = port,
			.priority = priority,
			.updateUrlPrefix = (!upd.isEmpty() && FdbConfig::IsValidUpdateUrlPrefix(upd))
				? upd
				: QString(),
			.apiUrl = (!api.isEmpty() && FdbConfig::IsValidUpdateUrlPrefix(api))
				? api
				: QString(),
		});
	}
	if (candidates.empty()) {
		if (revision > prevState.lastRevision
			|| !nextState.beaconUrls.isEmpty()
			|| !nextState.dohTxtHosts.isEmpty()) {
			FdbConfig::SaveRouteFailoverState(nextState);
		}
		LOG(("FdbRoutes Warning: Verified manifest contains no MTProto endpoints."));
		return false;
	}
	std::stable_sort(
		begin(candidates),
		end(candidates),
		[](const Candidate &a, const Candidate &b) {
			return a.priority < b.priority;
		});

	// Persist active failover endpoint, update_url_prefix, and api_url without
	// overwriting an explicitly locked user fdb_server.json.
	const auto userLockedOverride = FdbConfig::LoadRuntimeOverride().active;
	if (!userLockedOverride) {
		const auto &winner = candidates.front();
		nextState.activeMtprotoHost = winner.host;
		nextState.activeMtprotoPort = winner.port;
		for (const auto &ep : candidates) {
			if (nextState.activeUpdateUrlPrefix.isEmpty()
				&& !ep.updateUrlPrefix.isEmpty()) {
				nextState.activeUpdateUrlPrefix = ep.updateUrlPrefix;
			}
			if (nextState.activeApiUrl.isEmpty() && !ep.apiUrl.isEmpty()) {
				nextState.activeApiUrl = ep.apiUrl;
			}
		}
		if (nextState.activeUpdateUrlPrefix.isEmpty()) {
			const auto topUpd = payload.value(u"update_url_prefix"_q)
				.toString()
				.trimmed();
			if (!topUpd.isEmpty() && FdbConfig::IsValidUpdateUrlPrefix(topUpd)) {
				nextState.activeUpdateUrlPrefix = topUpd;
			}
		}
	}
	if (revision > prevState.lastRevision
		|| !nextState.beaconUrls.isEmpty()
		|| !nextState.dohTxtHosts.isEmpty()
		|| !nextState.activeMtprotoHost.empty()
		|| !nextState.activeUpdateUrlPrefix.isEmpty()
		|| !nextState.activeApiUrl.isEmpty()) {
		FdbConfig::SaveRouteFailoverState(nextState);
	}

	LOG(("FdbRoutes Info: Verified Ed25519 route manifest rev=%1 with %2 MTProto endpoints."
		).arg(revision
		).arg(candidates.size()));
	_deliveredEndpoints = true;
	_attempts.clear();
	for (const auto &ep : candidates) {
		if (_callback) {
			_callback(ep.dcId, ep.host, ep.port, {});
		}
	}
	return true;
}

void SpecialConfigRequest::handleDnsTxtRecords(
		const std::vector<DnsEntry> &entries) {
	auto dynamicBeacons = 0;
	const auto trySignedPair = [&](const QString &pVal, const QString &sVal) {
		if (pVal.isEmpty() || sVal.isEmpty()) {
			return false;
		}
		const auto synth = QJsonDocument(QJsonObject{
			{ u"payload_b64"_q, pVal },
			{ u"signature_b64"_q, sVal },
		}).toJson(QJsonDocument::Compact);
		return handleSignedManifest(synth);
	};
	for (const auto &entry : entries) {
		const auto txt = CleanDnsTxtRecord(entry.data);
		if (txt.isEmpty()) {
			continue;
		}
		// Format 1: JSON signed envelope embedded directly in TXT record.
		if (txt.startsWith(QLatin1Char('{'))) {
			if (handleSignedManifest(txt.toUtf8())) {
				return;
			}
			continue;
		}
		// Format 2: compact signed dot format `v1.<payload_b64>.<signature_b64>`.
		if (txt.startsWith(u"v1."_q, Qt::CaseInsensitive)) {
			const auto parts = txt.split(QLatin1Char('.'));
			if (parts.size() == 3 && trySignedPair(parts[1].trimmed(), parts[2].trimmed())) {
				return;
			}
			continue;
		}
		// Format 3: compact signed colon format `fdb1:<payload_b64>:<signature_b64>`.
		if (txt.startsWith(u"fdb1:"_q, Qt::CaseInsensitive)) {
			const auto parts = txt.split(QLatin1Char(':'));
			if (parts.size() == 3 && trySignedPair(parts[1].trimmed(), parts[2].trimmed())) {
				return;
			}
			continue;
		}
		// Format 4: bare HTTPS beacon URL directly in TXT record.
		if (txt.startsWith(u"https://"_q, Qt::CaseInsensitive)
			&& FdbConfig::IsValidHttpsBeaconUrl(txt)
			&& dynamicBeacons < kMaxDynamicBeacons) {
			++dynamicBeacons;
			enqueueBeaconUrl(txt, true);
			continue;
		}
		// Format 5: key=value pairs (`p=...;s=...`, `beacon=https://...`, `url=https://...`).
		static const QRegularExpression kSepRe(QStringLiteral(R"([;\s]+)"));
		QString pVal;
		QString sVal;
		QString beaconUrl;
		for (const auto &part : txt.split(kSepRe, Qt::SkipEmptyParts)) {
			const auto eq = part.indexOf(QLatin1Char('='));
			if (eq <= 0) {
				continue;
			}
			const auto key = part.left(eq).trimmed().toLower();
			const auto val = part.mid(eq + 1).trimmed();
			if (key == u"p"_q || key == u"payload_b64"_q) {
				pVal = val;
			} else if (key == u"s"_q || key == u"sig"_q || key == u"signature_b64"_q) {
				sVal = val;
			} else if (key == u"beacon"_q
				|| key == u"url"_q
				|| key == u"routes"_q
				|| key == u"fdb-beacon"_q
				|| key == u"fdb-route"_q) {
				beaconUrl = val;
			}
		}
		if (trySignedPair(pVal, sVal)) {
			return;
		} else if (!beaconUrl.isEmpty()
			&& FdbConfig::IsValidHttpsBeaconUrl(beaconUrl)
			&& dynamicBeacons < kMaxDynamicBeacons) {
			++dynamicBeacons;
			enqueueBeaconUrl(beaconUrl, true);
		}
	}
}

QByteArray SpecialConfigRequest::finalizeRequest(
		not_null<QNetworkReply*> reply) {
	if (reply->error() != QNetworkReply::NoError) {
		DEBUG_LOG(("Config Error: Failed to get response, error: %2 (%3)"
			).arg(reply->errorString()
			).arg(reply->error()));
	}
	const auto result = reply->readAll();
	const auto from = ranges::remove(
		_requests,
		reply,
		[](const ServiceWebRequest &request) { return request.reply; });
	_requests.erase(from, end(_requests));
	return result;
}

bool SpecialConfigRequest::decryptSimpleConfig(const QByteArray &bytes) {
	auto cleanBytes = bytes;
	auto removeFrom = std::remove_if(cleanBytes.begin(), cleanBytes.end(), [](char ch) {
		auto isGoodBase64 = (ch == '+') || (ch == '=') || (ch == '/')
			|| (ch >= 'a' && ch <= 'z')
			|| (ch >= 'A' && ch <= 'Z')
			|| (ch >= '0' && ch <= '9');
		return !isGoodBase64;
	});
	if (removeFrom != cleanBytes.end()) {
		cleanBytes.remove(removeFrom - cleanBytes.begin(), cleanBytes.end() - removeFrom);
	}

	constexpr auto kGoodSizeBase64 = 344;
	if (cleanBytes.size() != kGoodSizeBase64) {
		LOG(("Config Error: Bad data size %1 required %2").arg(cleanBytes.size()).arg(kGoodSizeBase64));
		return false;
	}
	constexpr auto kGoodSizeData = 256;
	auto decodedBytes = QByteArray::fromBase64(cleanBytes, QByteArray::Base64Encoding);
	if (decodedBytes.size() != kGoodSizeData) {
		LOG(("Config Error: Bad data size %1 required %2").arg(decodedBytes.size()).arg(kGoodSizeData));
		return false;
	}

	auto publicKey = details::RSAPublicKey(bytes::make_span(kPublicKey));
	auto decrypted = publicKey.decrypt(bytes::make_span(decodedBytes));
	if (decrypted.size() != kGoodSizeData) {
		LOG(("Config Error: Bad decrypted size %1 required %2"
			).arg(decrypted.size()).arg(kGoodSizeData));
		return false;
	}
	auto decryptedBytes = gsl::make_span(decrypted);

	auto aesEncryptedBytes = decryptedBytes.subspan(CTRState::KeySize);
	auto aesivec = bytes::make_vector(decryptedBytes.subspan(CTRState::KeySize - CTRState::IvecSize, CTRState::IvecSize));
	AES_KEY aeskey;
	AES_set_decrypt_key(reinterpret_cast<const unsigned char*>(decryptedBytes.data()), CTRState::KeySize * CHAR_BIT, &aeskey);
	AES_cbc_encrypt(reinterpret_cast<const unsigned char*>(aesEncryptedBytes.data()), reinterpret_cast<unsigned char*>(aesEncryptedBytes.data()), aesEncryptedBytes.size(), &aeskey, reinterpret_cast<unsigned char*>(aesivec.data()), AES_DECRYPT);

	constexpr auto kDigestSize = 16;
	auto dataSize = aesEncryptedBytes.size() - kDigestSize;
	auto data = aesEncryptedBytes.subspan(0, dataSize);
	auto hash = openssl::Sha256(data);
	if (bytes::compare(gsl::make_span(hash).subspan(0, kDigestSize), aesEncryptedBytes.subspan(dataSize)) != 0) {
		LOG(("Config Error: Bad digest."));
		return false;
	}

	mtpBuffer buffer;
	buffer.resize(data.size() / sizeof(mtpPrime));
	bytes::copy(bytes::make_span(buffer), data);
	auto from = &*buffer.cbegin();
	auto end = from + buffer.size();
	auto realLength = *from++;
	if (realLength <= 0 || realLength > dataSize || (realLength & 0x03)) {
		LOG(("Config Error: Bad length %1.").arg(realLength));
		return false;
	}

	if (!_simpleConfig.read(from, end)) {
		LOG(("Config Error: Could not read configSimple."));
		return false;
	}
	if ((end - from) * sizeof(mtpPrime) != (dataSize - realLength)) {
		LOG(("Config Error: Bad read length %1, should be %2.").arg((end - from) * sizeof(mtpPrime)).arg(dataSize - realLength));
		return false;
	}
	return true;
}

void SpecialConfigRequest::handleResponse(const QByteArray &bytes) {
	if (!decryptSimpleConfig(bytes)) {
		return;
	}
	Assert(_simpleConfig.type() == mtpc_help_configSimple);
	const auto &config = _simpleConfig.c_help_configSimple();
	const auto now = base::unixtime::http_now();
	if (now > config.vexpires().v) {
		LOG(("Config Error: "
			"Bad date frame for simple config: %1-%2, our time is %3."
			).arg(config.vdate().v
			).arg(config.vexpires().v
			).arg(now));
		return;
	}
	if (config.vrules().v.empty()) {
		LOG(("Config Error: Empty simple config received."));
		return;
	}
	for (const auto &rule : config.vrules().v) {
		Assert(rule.type() == mtpc_accessPointRule);
		const auto &data = rule.c_accessPointRule();
		const auto phoneRules = qs(data.vphone_prefix_rules());
		if (!CheckPhoneByPrefixesRules(_phone, phoneRules)) {
			continue;
		}

		const auto dcId = data.vdc_id().v;
		for (const auto &address : data.vips().v) {
			const auto parseIp = [](const MTPint &ipv4) {
				const auto ip = *reinterpret_cast<const uint32*>(&ipv4.v);
				return (u"%1.%2.%3.%4"_q
				).arg((ip >> 24) & 0xFF
				).arg((ip >> 16) & 0xFF
				).arg((ip >> 8) & 0xFF
				).arg(ip & 0xFF).toStdString();
			};
			switch (address.type()) {
			case mtpc_ipPort: {
				const auto &fields = address.c_ipPort();
				const auto ip = parseIp(fields.vipv4());
				if (!ip.empty()) {
					_callback(dcId, ip, fields.vport().v, {});
				}
			} break;
			case mtpc_ipPortSecret: {
				const auto &fields = address.c_ipPortSecret();
				const auto ip = parseIp(fields.vipv4());
				if (!ip.empty()) {
					_callback(
						dcId,
						ip,
						fields.vport().v,
						bytes::make_span(fields.vsecret().v));
				}
			} break;
			default: Unexpected("Type in simpleConfig ips.");
			}
		}
	}
	_callback(0, std::string(), 0, {});
}

} // namespace MTP::details
