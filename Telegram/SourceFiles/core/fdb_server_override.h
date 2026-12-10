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

struct RuntimeOverride {
	bool active = false;
	bool hasUpdateUrlPrefix = false;
	std::string mtprotoHost;
	int mtprotoPort = 0;
	QString updateUrlPrefix;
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
		if (out.active) {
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
