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
#include <QtCore/QStandardPaths>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <string>

namespace FdbConfig {

struct RuntimeOverride {
	bool active = false;
	std::string mtprotoHost;
	int mtprotoPort = 0;
	QString updateUrlPrefix;
};

inline QStringList OverrideCandidatePaths() {
	QStringList candidates;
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
	out.updateUrlPrefix = QString::fromUtf8(FdbConfig::kUpdateUrlPrefix);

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
		const auto host = obj.value(QStringLiteral("mtproto_host"))
			.toString()
			.trimmed();
		const auto port = obj.value(QStringLiteral("mtproto_port"))
			.toInt(0);
		const auto upd = obj.value(QStringLiteral("update_url_prefix"))
			.toString()
			.trimmed();
		if (!host.isEmpty()) {
			out.mtprotoHost = host.toStdString();
			out.active = true;
		}
		if (port > 0 && port <= 65535) {
			out.mtprotoPort = port;
			out.active = true;
		}
		if (!upd.isEmpty()) {
			out.updateUrlPrefix = upd;
			out.active = true;
		}
		if (out.active) {
			break;
		}
	}
	return out;
}

inline RuntimeOverride &MutableRuntimeOverride() {
	static RuntimeOverride sCached = ReadRuntimeOverrideFromDisk();
	return sCached;
}

inline const RuntimeOverride &LoadRuntimeOverride() {
	return MutableRuntimeOverride();
}

inline QString DisplayEndpoint() {
	const auto &cfg = LoadRuntimeOverride();
	const auto host = cfg.mtprotoHost.empty()
		? QString::fromUtf8(FdbConfig::kMtprotoHost)
		: QString::fromStdString(cfg.mtprotoHost);
	const auto port = (cfg.mtprotoPort > 0)
		? cfg.mtprotoPort
		: FdbConfig::kMtprotoPort;
	return QStringLiteral("%1:%2").arg(host).arg(port);
}

inline bool SaveRuntimeOverride(
		const QString &host,
		int port,
		const QString &updateUrlPrefix) {
	const auto trimmedHost = host.trimmed();
	if (trimmedHost.isEmpty() || port <= 0 || port > 65535) {
		return false;
	}
	QJsonObject obj;
	obj.insert(QStringLiteral("mtproto_host"), trimmedHost);
	obj.insert(QStringLiteral("mtproto_port"), port);
	const auto trimmedUpd = updateUrlPrefix.trimmed();
	if (!trimmedUpd.isEmpty()) {
		obj.insert(QStringLiteral("update_url_prefix"), trimmedUpd);
	}
	const auto payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);

	for (const auto &path : OverrideCandidatePaths()) {
		const QFileInfo fi(path);
		QDir().mkpath(fi.absolutePath());
		QFile f(path);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			if (f.write(payload) == payload.size()) {
				f.close();
				MutableRuntimeOverride() = ReadRuntimeOverrideFromDisk();
				return true;
			}
			f.close();
		}
	}
	return false;
}

inline void ResetRuntimeOverride() {
	for (const auto &path : OverrideCandidatePaths()) {
		if (QFile::exists(path)) {
			QFile::remove(path);
		}
	}
	MutableRuntimeOverride() = ReadRuntimeOverrideFromDisk();
}

} // namespace FdbConfig
