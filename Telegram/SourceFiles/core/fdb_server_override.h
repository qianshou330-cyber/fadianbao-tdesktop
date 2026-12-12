/*
FaDianBao (发电报) zero-rebuild runtime server override helper.
Allows switching MTProto host/port and auto-update URL prefix by placing
a plain JSON file `fdb_server.json` next to `FaDianBao.exe` without
recompiling the native Windows binary.
*/
#pragma once

#include "fdb_build_config.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QRegularExpression>
#include <QtCore/QStandardPaths>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QUrl>
#include <QtNetwork/QHostAddress>
#include <string>

namespace FdbConfig {

inline constexpr auto kRouteSignPublicKeyB64
	= "3FVtzCDKphxRWY5Z/KaYuhJFmVjUYxxLTbF+c/FWurQ=";

inline QStringList DefaultRouteBeacons() {
	return {
		QStringLiteral("https://dl.aiwl2027.com/downloads/routes.signed.json"),
		QStringLiteral("https://github.com/qianshou330-cyber/fadianbao-im/releases/latest/download/routes.signed.json"),
	};
}

inline QStringList DefaultDohTxtHosts() {
	return {
		QStringLiteral("_fdb-routes.aiwl2027.com"),
	};
}

inline QStringList DefaultChinaDohEndpoints() {
	return {
		QStringLiteral("https://223.5.5.5/resolve"),
		QStringLiteral("https://doh.pub/dns-query"),
		QStringLiteral("https://1.1.1.1/dns-query"),
	};
}

struct RuntimeOverride {
	bool active = false;
	bool hasUpdateUrlPrefix = false;
	std::string mtprotoHost;
	int mtprotoPort = 0;
	QString updateUrlPrefix;
	QStringList beaconUrls;
	QStringList dohTxtHosts;
};

struct RouteFailoverState {
	qint64 lastRevision = 0;
	QStringList beaconUrls;
	QStringList dohTxtHosts;
	std::string activeMtprotoHost;
	int activeMtprotoPort = 0;
	QString activeUpdateUrlPrefix;
	QString activeApiUrl;
};

inline QString NormalizeHost(const QString &raw) {
	auto host = raw.trimmed();
	if (host.startsWith(QLatin1Char('['))
		&& host.endsWith(QLatin1Char(']'))
		&& host.size() > 2) {
		host = host.mid(1, host.size() - 2).trimmed();
	}
	return host;
}

inline bool IsValidHost(const QString &raw) {
	const auto host = NormalizeHost(raw);
	if (host.isEmpty() || host.size() > 255) {
		return false;
	}
	if (host.contains(QStringLiteral("://"))
		|| host.contains(QLatin1Char('/'))
		|| host.contains(QLatin1Char('\\'))
		|| host.contains(QLatin1Char('?'))
		|| host.contains(QLatin1Char('#'))
		|| host.contains(QLatin1Char('@'))) {
		return false;
	}
	for (const auto ch : host) {
		if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7F) {
			return false;
		}
	}
	QHostAddress addr;
	if (addr.setAddress(host)) {
		return true;
	}
	if (host.contains(QLatin1Char(':'))) {
		// Reject unparseable IPv6 or accidental host:port in host field.
		return false;
	}
	static const QRegularExpression kHostnameRe(
		QStringLiteral(
			"^(?=.{1,253}$)(?:[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)"
			"(?:\\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*\\.?$"));
	return kHostnameRe.match(host).hasMatch();
}

inline bool IsValidDnsTxtHost(const QString &raw) {
	const auto host = NormalizeHost(raw);
	if (host.isEmpty() || host.size() > 255) {
		return false;
	}
	if (host.contains(QStringLiteral("://"))
		|| host.contains(QLatin1Char('/'))
		|| host.contains(QLatin1Char('\\'))
		|| host.contains(QLatin1Char('?'))
		|| host.contains(QLatin1Char('#'))
		|| host.contains(QLatin1Char('@'))
		|| host.contains(QLatin1Char(':'))) {
		return false;
	}
	for (const auto ch : host) {
		if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7F) {
			return false;
		}
	}
	// RFC 8552 DNS TXT / service discovery labels allow leading underscores (e.g. _fdb-routes.aiwl2027.com).
	static const QRegularExpression kDnsTxtHostnameRe(
		QStringLiteral(
			"^(?=.{1,253}$)(?:[A-Za-z0-9_](?:[A-Za-z0-9_-]{0,61}[A-Za-z0-9_])?)"
			"(?:\\.[A-Za-z0-9_](?:[A-Za-z0-9_-]{0,61}[A-Za-z0-9_])?)*\\.?$"));
	return kDnsTxtHostnameRe.match(host).hasMatch();
}

inline bool IsValidUpdateUrlPrefix(const QString &raw) {
	const auto trimmed = raw.trimmed();
	if (trimmed.isEmpty()) {
		return true;
	}
	const QUrl url(trimmed, QUrl::StrictMode);
	if (!url.isValid() || url.host().isEmpty()) {
		return false;
	}
	const auto scheme = url.scheme().toLower();
	return (scheme == QStringLiteral("http")
		|| scheme == QStringLiteral("https"));
}

inline bool IsValidHttpsBeaconUrl(const QString &raw) {
	const auto trimmed = raw.trimmed();
	if (trimmed.isEmpty() || trimmed.size() > 1024) {
		return false;
	}
	const QUrl url(trimmed, QUrl::StrictMode);
	if (!url.isValid() || url.host().isEmpty()) {
		return false;
	}
	return url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
}

inline QString DeriveUpdateUrlPrefix(const QString &host) {
	const auto normalized = NormalizeHost(host);
	if (normalized.isEmpty()) {
		return QString::fromUtf8(FdbConfig::kUpdateUrlPrefix);
	}
	QHostAddress addr;
	const auto isRawIp = addr.setAddress(normalized);
	const auto formattedHost = (isRawIp
		&& addr.protocol() == QAbstractSocket::IPv6Protocol)
		? QStringLiteral("[%1]").arg(normalized)
		: normalized;
	QUrl builtIn(QString::fromUtf8(FdbConfig::kUpdateUrlPrefix));
	if (builtIn.isValid() && !builtIn.scheme().isEmpty()) {
		if (isRawIp
			&& builtIn.scheme().compare(
				QStringLiteral("https"),
				Qt::CaseInsensitive) == 0) {
			builtIn.setScheme(QStringLiteral("http"));
			if (builtIn.port() <= 0 || builtIn.port() == 443) {
				builtIn.setPort(18800);
			}
		}
		builtIn.setHost(normalized);
		return builtIn.toString();
	}
	return QStringLiteral("http://%1:18800/downloads/tdesktop")
		.arg(formattedHost);
}

inline QStringList OverrideCandidatePaths() {
	QStringList candidates;
	// Portable drop-in `fdb_server.json` next to `FaDianBao.exe` takes
	// highest precedence for zero-rebuild ops server migration, followed by
	// user-writable AppConfigLocation and current working directory.
	if (QCoreApplication::instance()) {
		const auto exeDir = QCoreApplication::applicationDirPath();
		if (!exeDir.isEmpty()) {
			candidates.push_back(
				QDir(exeDir).filePath(QStringLiteral("fdb_server.json")));
		}
	}
	const auto appCfgDir = QStandardPaths::writableLocation(
		QStandardPaths::AppConfigLocation);
	if (!appCfgDir.isEmpty()) {
		const auto path = QDir(appCfgDir).filePath(
			QStringLiteral("fdb_server.json"));
		if (!candidates.contains(path)) {
			candidates.push_back(path);
		}
	}
	const auto cwdPath = QDir::current().filePath(
		QStringLiteral("fdb_server.json"));
	if (!candidates.contains(cwdPath)) {
		candidates.push_back(cwdPath);
	}
	return candidates;
}

inline RuntimeOverride ReadRuntimeOverrideFromDisk() {
	RuntimeOverride out;
	out.mtprotoHost = FdbConfig::kMtprotoHost;
	out.mtprotoPort = FdbConfig::kMtprotoPort;
	out.hasUpdateUrlPrefix = false;

	for (const auto &path : OverrideCandidatePaths()) {
		QFile f(path);
		if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
			continue;
		}
		const auto doc = QJsonDocument::fromJson(f.readAll());
		if (!doc.isObject()) {
			continue;
		}
		const auto obj = doc.object();
		const auto host = NormalizeHost(
			obj.value(QStringLiteral("mtproto_host")).toString());
		const auto port = obj.value(QStringLiteral("mtproto_port"))
			.toInt(0);
		const auto upd = obj.value(QStringLiteral("update_url_prefix"))
			.toString()
			.trimmed();
		if (!host.isEmpty() && IsValidHost(host)) {
			out.mtprotoHost = host.toStdString();
			out.active = true;
		}
		if (port > 0 && port <= 65535) {
			out.mtprotoPort = port;
			out.active = true;
		}
		if (!upd.isEmpty() && IsValidUpdateUrlPrefix(upd)) {
			out.updateUrlPrefix = upd;
			out.hasUpdateUrlPrefix = true;
			out.active = true;
		}
		for (const auto &v : obj.value(QStringLiteral("beacon_urls")).toArray()) {
			const auto url = v.toString().trimmed();
			if (IsValidHttpsBeaconUrl(url) && !out.beaconUrls.contains(url)) {
				out.beaconUrls.push_back(url);
			}
		}
		for (const auto &v : obj.value(QStringLiteral("doh_txt_hosts")).toArray()) {
			const auto h = NormalizeHost(v.toString());
			if (IsValidDnsTxtHost(h) && !out.dohTxtHosts.contains(h)) {
				out.dohTxtHosts.push_back(h);
			}
		}
		if (out.active || !out.beaconUrls.isEmpty() || !out.dohTxtHosts.isEmpty()) {
			break;
		}
	}

	if (!out.hasUpdateUrlPrefix) {
		const auto builtInHost = NormalizeHost(
			QString::fromUtf8(FdbConfig::kMtprotoHost));
		const auto activeHost = QString::fromStdString(out.mtprotoHost);
		if (out.active
			&& !activeHost.isEmpty()
			&& activeHost.compare(builtInHost, Qt::CaseInsensitive) != 0) {
			out.updateUrlPrefix = DeriveUpdateUrlPrefix(activeHost);
		} else {
			out.updateUrlPrefix = QString::fromUtf8(
				FdbConfig::kUpdateUrlPrefix);
		}
	}
	return out;
}

inline QMutex &RuntimeOverrideMutex() {
	static QMutex sMutex;
	return sMutex;
}

inline RuntimeOverride &MutableRuntimeOverrideLocked() {
	static RuntimeOverride sCached = ReadRuntimeOverrideFromDisk();
	return sCached;
}

inline RuntimeOverride LoadRuntimeOverride() {
	QMutexLocker lock(&RuntimeOverrideMutex());
	return MutableRuntimeOverrideLocked();
}

inline QString RouteFailoverStatePath() {
	const auto appCfgDir = QStandardPaths::writableLocation(
		QStandardPaths::AppConfigLocation);
	if (!appCfgDir.isEmpty()) {
		return QDir(appCfgDir).filePath(QStringLiteral("fdb_routes_state.json"));
	}
	if (QCoreApplication::instance()) {
		const auto exeDir = QCoreApplication::applicationDirPath();
		if (!exeDir.isEmpty()) {
			return QDir(exeDir).filePath(QStringLiteral("fdb_routes_state.json"));
		}
	}
	return QDir::current().filePath(QStringLiteral("fdb_routes_state.json"));
}

inline RouteFailoverState ReadRouteFailoverStateFromDisk() {
	RouteFailoverState state;
	QFile f(RouteFailoverStatePath());
	if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
		return state;
	}
	const auto doc = QJsonDocument::fromJson(f.readAll());
	if (!doc.isObject()) {
		return state;
	}
	const auto obj = doc.object();
	const auto revVal = obj.value(QStringLiteral("last_revision"));
	if (revVal.isDouble()) {
		const auto rev = static_cast<qint64>(revVal.toDouble(0.));
		if (rev > 0) {
			state.lastRevision = rev;
		}
	}
	for (const auto &v : obj.value(QStringLiteral("beacon_urls")).toArray()) {
		const auto url = v.toString().trimmed();
		if (IsValidHttpsBeaconUrl(url)
			&& !state.beaconUrls.contains(url)
			&& state.beaconUrls.size() < 16) {
			state.beaconUrls.push_back(url);
		}
	}
	for (const auto &v : obj.value(QStringLiteral("doh_txt_hosts")).toArray()) {
		const auto h = NormalizeHost(v.toString());
		if (IsValidDnsTxtHost(h)
			&& !state.dohTxtHosts.contains(h)
			&& state.dohTxtHosts.size() < 16) {
			state.dohTxtHosts.push_back(h);
		}
	}
	const auto activeHost = NormalizeHost(
		obj.value(QStringLiteral("active_mtproto_host")).toString());
	const auto activePort = obj.value(QStringLiteral("active_mtproto_port")).toInt(0);
	if (IsValidHost(activeHost) && activePort > 0 && activePort <= 65535) {
		state.activeMtprotoHost = activeHost.toStdString();
		state.activeMtprotoPort = activePort;
	}
	const auto activeUpd = obj.value(QStringLiteral("active_update_url_prefix"))
		.toString()
		.trimmed();
	if (!activeUpd.isEmpty() && IsValidUpdateUrlPrefix(activeUpd)) {
		state.activeUpdateUrlPrefix = activeUpd;
	}
	const auto activeApi = obj.value(QStringLiteral("active_api_url"))
		.toString()
		.trimmed();
	if (!activeApi.isEmpty() && IsValidUpdateUrlPrefix(activeApi)) {
		state.activeApiUrl = activeApi;
	}
	return state;
}

inline QMutex &RouteFailoverStateMutex() {
	static QMutex sMutex;
	return sMutex;
}

inline RouteFailoverState &MutableRouteFailoverStateLocked() {
	static RouteFailoverState sState = ReadRouteFailoverStateFromDisk();
	return sState;
}

inline RouteFailoverState LoadRouteFailoverState() {
	QMutexLocker lock(&RouteFailoverStateMutex());
	return MutableRouteFailoverStateLocked();
}

inline void SaveRouteFailoverState(const RouteFailoverState &incoming) {
	RouteFailoverState next;
	{
		QMutexLocker lock(&RouteFailoverStateMutex());
		auto &cur = MutableRouteFailoverStateLocked();
		if (incoming.lastRevision > cur.lastRevision) {
			cur.lastRevision = incoming.lastRevision;
		}
		for (const auto &u : incoming.beaconUrls) {
			const auto trimmed = u.trimmed();
			if (IsValidHttpsBeaconUrl(trimmed)
				&& !cur.beaconUrls.contains(trimmed)
				&& cur.beaconUrls.size() < 16) {
				cur.beaconUrls.push_back(trimmed);
			}
		}
		for (const auto &h : incoming.dohTxtHosts) {
			const auto norm = NormalizeHost(h);
			if (IsValidDnsTxtHost(norm)
				&& !cur.dohTxtHosts.contains(norm)
				&& cur.dohTxtHosts.size() < 16) {
				cur.dohTxtHosts.push_back(norm);
			}
		}
		const auto inHost = NormalizeHost(
			QString::fromStdString(incoming.activeMtprotoHost));
		if (IsValidHost(inHost)
			&& incoming.activeMtprotoPort > 0
			&& incoming.activeMtprotoPort <= 65535) {
			cur.activeMtprotoHost = inHost.toStdString();
			cur.activeMtprotoPort = incoming.activeMtprotoPort;
		}
		const auto inUpd = incoming.activeUpdateUrlPrefix.trimmed();
		if (!inUpd.isEmpty() && IsValidUpdateUrlPrefix(inUpd)) {
			cur.activeUpdateUrlPrefix = inUpd;
		}
		const auto inApi = incoming.activeApiUrl.trimmed();
		if (!inApi.isEmpty() && IsValidUpdateUrlPrefix(inApi)) {
			cur.activeApiUrl = inApi;
		}
		next = cur;
	}
	QJsonObject obj;
	obj.insert(QStringLiteral("last_revision"), static_cast<double>(next.lastRevision));
	QJsonArray beacons;
	for (const auto &u : next.beaconUrls) {
		beacons.push_back(u);
	}
	obj.insert(QStringLiteral("beacon_urls"), beacons);
	QJsonArray dohHosts;
	for (const auto &h : next.dohTxtHosts) {
		dohHosts.push_back(h);
	}
	obj.insert(QStringLiteral("doh_txt_hosts"), dohHosts);
	if (!next.activeMtprotoHost.empty() && next.activeMtprotoPort > 0) {
		obj.insert(
			QStringLiteral("active_mtproto_host"),
			QString::fromStdString(next.activeMtprotoHost));
		obj.insert(
			QStringLiteral("active_mtproto_port"),
			next.activeMtprotoPort);
	}
	if (!next.activeUpdateUrlPrefix.isEmpty()) {
		obj.insert(
			QStringLiteral("active_update_url_prefix"),
			next.activeUpdateUrlPrefix);
	}
	if (!next.activeApiUrl.isEmpty()) {
		obj.insert(
			QStringLiteral("active_api_url"),
			next.activeApiUrl);
	}

	const auto path = RouteFailoverStatePath();
	QDir().mkpath(QFileInfo(path).absolutePath());
	const auto tmpPath = path + QStringLiteral(".tmp");
	QFile f(tmpPath);
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		const auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
		const auto ok = (f.write(bytes) == bytes.size());
		f.close();
		if (ok) {
			QFile::remove(path);
			QFile::rename(tmpPath, path);
		} else {
			QFile::remove(tmpPath);
		}
	}
}

inline QString DisplayEndpoint() {
	const auto cfg = LoadRuntimeOverride();
	const auto host = cfg.mtprotoHost.empty()
		? QString::fromUtf8(FdbConfig::kMtprotoHost)
		: QString::fromStdString(cfg.mtprotoHost);
	const auto port = (cfg.mtprotoPort > 0)
		? cfg.mtprotoPort
		: FdbConfig::kMtprotoPort;
	QHostAddress addr;
	const auto formattedHost = (addr.setAddress(host)
		&& addr.protocol() == QAbstractSocket::IPv6Protocol)
		? QStringLiteral("[%1]").arg(host)
		: host;
	return QStringLiteral("%1:%2").arg(formattedHost).arg(port);
}

inline bool SaveRuntimeOverride(
		const QString &host,
		int port,
		const QString &updateUrlPrefix) {
	const auto normalizedHost = NormalizeHost(host);
	const auto trimmedUpd = updateUrlPrefix.trimmed();
	if (!IsValidHost(normalizedHost)
		|| port <= 0
		|| port > 65535
		|| !IsValidUpdateUrlPrefix(trimmedUpd)) {
		return false;
	}
	QJsonObject obj;
	obj.insert(QStringLiteral("mtproto_host"), normalizedHost);
	obj.insert(QStringLiteral("mtproto_port"), port);
	if (!trimmedUpd.isEmpty()) {
		obj.insert(QStringLiteral("update_url_prefix"), trimmedUpd);
	}
	const auto payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);

	const auto candidates = OverrideCandidatePaths();
	for (const auto &path : candidates) {
		const auto existed = QFile::exists(path);
		const QFileInfo fi(path);
		QDir().mkpath(fi.absolutePath());
		QFile f(path);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			if (f.write(payload) == payload.size()) {
				f.close();
				const auto refreshed = ReadRuntimeOverrideFromDisk();
				QMutexLocker lock(&RuntimeOverrideMutex());
				MutableRuntimeOverrideLocked() = refreshed;
				return true;
			}
			f.close();
		} else if (existed) {
			// A higher-priority override file already exists and is read-only;
			// writing a lower-priority file would be shadowed on next launch.
			return false;
		}
	}
	return false;
}

inline bool ResetRuntimeOverride() {
	auto allRemoved = true;
	for (const auto &path : OverrideCandidatePaths()) {
		if (QFile::exists(path)) {
			if (!QFile::remove(path)) {
				allRemoved = false;
			}
		}
	}
	const auto refreshed = ReadRuntimeOverrideFromDisk();
	QMutexLocker lock(&RuntimeOverrideMutex());
	MutableRuntimeOverrideLocked() = refreshed;
	return allRemoved;
}

} // namespace FdbConfig
