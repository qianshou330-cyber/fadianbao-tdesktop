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
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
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

inline const RuntimeOverride &LoadRuntimeOverride() {
	static const RuntimeOverride kCached = []() {
		RuntimeOverride out;
		out.mtprotoHost = FdbConfig::kMtprotoHost;
		out.mtprotoPort = FdbConfig::kMtprotoPort;
		out.updateUrlPrefix = QString::fromUtf8(FdbConfig::kUpdateUrlPrefix);

		QStringList candidates;
		if (QCoreApplication::instance()) {
			const auto exeDir = QCoreApplication::applicationDirPath();
			if (!exeDir.isEmpty()) {
				candidates.push_back(
					QDir(exeDir).filePath(QStringLiteral("fdb_server.json")));
			}
		}
		candidates.push_back(
			QDir::current().filePath(QStringLiteral("fdb_server.json")));

		for (const auto &path : candidates) {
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
	}();
	return kCached;
}

} // namespace FdbConfig
