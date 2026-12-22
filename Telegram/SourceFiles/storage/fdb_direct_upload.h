/*
FaDianBao (发电报) native Windows 4-way parallel direct-to-OSS / ESA chunked uploader.
Header-only so adding direct upload does not require modifying PCH (stdafx.h) or CMakeLists.
*/
#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"
#include "base/timer.h"
#include "core/fdb_diagnostics.h"
#include "core/fdb_server_override.h"
#include "logs.h"

#include <crl/crl.h>

#include <QtCore/QByteArray>
#include <QtCore/QByteArrayView>
#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtCore/QUrl>
#include <QtCore/QVariant>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace Storage {

struct FdbDirectUploadParams {
	QString baseUrl;
	QString token;
	QString fileName;
	QString mimeType;
	QString kind; // "video" | "image" | "voice" | "file"
	int64 sizeBytes = 0;
	int64 chunkBytes = 4 * 1024 * 1024;
	int concurrency = 4;
	uint64 mtprotoFileId = 0;

	// Exactly one of these sources is populated:
	QString filepath;
	QByteArray content;
	std::vector<QByteArray> slicedParts;

	// Optional JPEG/PNG poster bytes (<= 200 KiB) sent on /complete.
	QByteArray posterBytes;
};

struct FdbDirectUploadCallbacks {
	std::function<void(int64 sent, int64 total)> onProgress;
	std::function<void(int totalParts)> onDone;
	std::function<void(const QString &reason)> onFallback;
};

class FdbDirectUploader final
	: public std::enable_shared_from_this<FdbDirectUploader> {
public:
	FdbDirectUploader(
		QNetworkAccessManager *network,
		FdbDirectUploadParams params,
		FdbDirectUploadCallbacks callbacks)
	: _network(network)
	, _params(std::move(params))
	, _callbacks(std::move(callbacks))
	, _retryTimer([this] { onRetryTimer(); })
	, _cancelHash(std::make_shared<std::atomic<bool>>(false)) {
	}

	~FdbDirectUploader() {
		_cancelled = true;
		_cancelHash->store(true);
		_callbacks = {};
		cleanupActiveReplies();
		_retryTimer.cancel();
		if (_diskFile.isOpen()) {
			_diskFile.close();
		}
	}

	[[nodiscard]] bool start() {
		if (_started || _cancelled || _finished) {
			return false;
		}
		if (!_network) {
			return false;
		}
		_baseUrl = FdbConfig::NormalizeHttpsBaseUrl(_params.baseUrl);
		if (_baseUrl.isEmpty() || _params.token.trimmed().isEmpty()) {
			return false;
		}
		_baseHost = QUrl(_baseUrl).host().trimmed().toLower();
		if (_baseHost.isEmpty()) {
			return false;
		}
		if (_params.sizeBytes <= 0 || _params.mtprotoFileId == 0) {
			return false;
		}
		const auto hasSource = !_params.content.isEmpty()
			|| !_params.slicedParts.empty()
			|| !_params.filepath.isEmpty();
		if (!hasSource) {
			return false;
		}
		_started = true;
		_concurrency = std::clamp(_params.concurrency, 1, 8);
		_startedAt = crl::now();

		// Compute SHA-256 asynchronously off the UI thread so large videos never
		// stall painting or input while unlocking server-side same-user instant dedup.
		const auto weak = weak_from_this();
		const auto cancelHash = _cancelHash;
		const auto filepath = _params.filepath;
		const auto content = _params.content;
		const auto slicedParts = _params.slicedParts;
		const auto expectedSize = _params.sizeBytes;

		crl::async([
			weak,
			cancelHash,
			filepath,
			content,
			slicedParts,
			expectedSize
		] {
			auto sha256Hex = QString();
			const auto ok = ComputeSourceSha256(
				filepath,
				content,
				slicedParts,
				expectedSize,
				*cancelHash,
				sha256Hex);
			if (cancelHash->load()) {
				return;
			}
			crl::on_main([weak, sha256Hex = std::move(sha256Hex), ok] {
				const auto strong = weak.lock();
				if (!strong || strong->_cancelled || strong->_finished) {
					return;
				}
				if (!ok) {
					strong->triggerFallback(QStringLiteral("sha256-read-failed"));
					return;
				}
				strong->_sha256Hex = sha256Hex;
				strong->sendInit(QString());
			});
		});
		return true;
	}

	void cancel() {
		if (_cancelled) {
			return;
		}
		_cancelled = true;
		_cancelHash->store(true);
		_callbacks = {};
		const auto abortId = (!_finished && !_uploadId.isEmpty())
			? _uploadId
			: QString();
		_uploadId.clear();
		cleanupActiveReplies();
		_retryTimer.cancel();
		if (_diskFile.isOpen()) {
			_diskFile.close();
		}
		if (!abortId.isEmpty()) {
			fireBestEffortAbort(abortId);
		}
	}

private:
	enum class Mode : uchar {
		None,
		OssPresigned,
		CdnChunked,
	};

	struct PartFlight {
		QNetworkReply *reply = nullptr;
		int64 length = 0;
	};

	struct DelayedRetry {
		int partNumber = 0;
		crl::time readyAt = 0;
	};

	static constexpr int kControlTransferTimeoutMs = 30000;
	static constexpr int kPartTransferTimeoutMs = 60000;
	static constexpr int kCompleteTransferTimeoutMs = 60000;
	static constexpr int kAbortTransferTimeoutMs = 10000;
	static constexpr int kMaxPartRetries = 3;
	static constexpr int kMaxPresignRetries = 2;
	static constexpr int kMaxCompleteRetries = 1;
	static constexpr int kPresignBatchSize = 64;
	static constexpr int64 kMaxPosterBytes = 200 * 1024;
	static constexpr int64 kProgressEmitStepBytes = 64 * 1024;
	static constexpr crl::time kProgressEmitMinIntervalMs = 100;

	[[nodiscard]] static bool IsValidJpegOrPng(const QByteArray &data) {
		if (data.size() >= 3
			&& static_cast<uchar>(data[0]) == 0xFF
			&& static_cast<uchar>(data[1]) == 0xD8
			&& static_cast<uchar>(data[2]) == 0xFF) {
			return true;
		}
		if (data.size() >= 8
			&& static_cast<uchar>(data[0]) == 0x89
			&& data[1] == 'P'
			&& data[2] == 'N'
			&& data[3] == 'G'
			&& static_cast<uchar>(data[4]) == 0x0D
			&& static_cast<uchar>(data[5]) == 0x0A
			&& static_cast<uchar>(data[6]) == 0x1A
			&& static_cast<uchar>(data[7]) == 0x0A) {
			return true;
		}
		return false;
	}

	[[nodiscard]] static bool IsValidHttpsUrl(const QString &raw) {
		const auto trimmed = raw.trimmed();
		if (trimmed.isEmpty() || trimmed.size() > 8192) {
			return false;
		}
		const QUrl url(trimmed, QUrl::StrictMode);
		return url.isValid()
			&& url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0
			&& !url.host().isEmpty();
	}

	[[nodiscard]] static bool ComputeSourceSha256(
			const QString &filepath,
			const QByteArray &content,
			const std::vector<QByteArray> &slicedParts,
			int64 expectedSize,
			const std::atomic<bool> &cancelFlag,
			QString &outHex) {
		auto hash = QCryptographicHash(QCryptographicHash::Sha256);
		if (!content.isEmpty()) {
			if (int64(content.size()) != expectedSize) {
				return false;
			}
			hash.addData(QByteArrayView(content));
			outHex = QString::fromLatin1(hash.result().toHex());
			return true;
		}
		if (!slicedParts.empty()) {
			auto total = int64(0);
			for (const auto &chunk : slicedParts) {
				if (cancelFlag.load()) {
					return false;
				}
				hash.addData(QByteArrayView(chunk));
				total += int64(chunk.size());
			}
			if (total != expectedSize) {
				return false;
			}
			outHex = QString::fromLatin1(hash.result().toHex());
			return true;
		}
		QFile file(filepath);
		if (!file.open(QIODevice::ReadOnly)) {
			return false;
		}
		constexpr auto kHashBufSize = qint64(256 * 1024);
		auto buf = QByteArray(qsizetype(kHashBufSize), Qt::Uninitialized);
		auto total = int64(0);
		while (!file.atEnd()) {
			if (cancelFlag.load()) {
				return false;
			}
			const auto n = file.read(buf.data(), kHashBufSize);
			if (n < 0) {
				return false;
			}
			if (n == 0) {
				break;
			}
			hash.addData(QByteArrayView(buf.constData(), qsizetype(n)));
			total += int64(n);
		}
		if (total != expectedSize) {
			return false;
		}
		outHex = QString::fromLatin1(hash.result().toHex());
		return true;
	}

	[[nodiscard]] static QByteArray SerializeInitPayload(
			const QJsonObject &obj,
			uint64 mtprotoFileId) {
		auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
		if (bytes.size() >= 2 && bytes.endsWith('}')) {
			// Match MTP_long(uint64) two's-complement bit pattern as exact
			// signed 64-bit JSON integer (never IEEE-754 float64).
			const auto signedId = static_cast<qint64>(
				static_cast<int64>(mtprotoFileId));
			const auto field = QByteArray(
				(bytes.size() > 2)
					? ",\"mtproto_file_id\":"
					: "\"mtproto_file_id\":")
				+ QByteArray::number(signedId);
			bytes.insert(bytes.size() - 1, field);
		}
		return bytes;
	}

	[[nodiscard]] QNetworkRequest makeControlRequest(
			const QString &endpointPath,
			int timeoutMs) const {
		auto request = QNetworkRequest(QUrl(_baseUrl + endpointPath));
		request.setTransferTimeout(timeoutMs);
		request.setAttribute(
			QNetworkRequest::RedirectPolicyAttribute,
			QNetworkRequest::ManualRedirectPolicy);
		request.setHeader(
			QNetworkRequest::ContentTypeHeader,
			QByteArrayLiteral("application/json"));
		request.setRawHeader(
			QByteArrayLiteral("X-Fdb-Upload-Token"),
			_params.token.toUtf8());
		return request;
	}

	[[nodiscard]] QByteArray readPartBytes(int partNumber) {
		if (partNumber < 1 || partNumber > _totalParts || _partSize <= 0) {
			return {};
		}
		const auto offset = int64(partNumber - 1) * _partSize;
		const auto len = (std::min)(_partSize, _params.sizeBytes - offset);
		if (offset < 0 || len <= 0) {
			return {};
		}
		if (!_params.content.isEmpty()) {
			if (offset + len > int64(_params.content.size())) {
				return {};
			}
			return _params.content.mid(qsizetype(offset), qsizetype(len));
		}
		if (!_params.slicedParts.empty()) {
			auto out = QByteArray();
			out.reserve(qsizetype(len));
			auto pos = int64(0);
			auto remaining = len;
			for (const auto &chunk : _params.slicedParts) {
				const auto chunkSize = int64(chunk.size());
				if (pos + chunkSize <= offset) {
					pos += chunkSize;
					continue;
				}
				const auto startInChunk = (std::max)(int64(0), offset - pos);
				const auto take = (std::min)(remaining, chunkSize - startInChunk);
				out.append(chunk.constData() + startInChunk, qsizetype(take));
				remaining -= take;
				pos += chunkSize;
				if (remaining <= 0) {
					break;
				}
			}
			return (int64(out.size()) == len) ? out : QByteArray();
		}
		if (!_diskFile.isOpen()) {
			_diskFile.setFileName(_params.filepath);
			if (!_diskFile.open(QIODevice::ReadOnly)) {
				return {};
			}
		}
		if (!_diskFile.seek(qint64(offset))) {
			return {};
		}
		auto out = _diskFile.read(qint64(len));
		return (int64(out.size()) == len) ? out : QByteArray();
	}

	void cleanupActiveReplies() {
		if (_controlReply) {
			auto *reply = _controlReply;
			_controlReply = nullptr;
			QObject::disconnect(reply, nullptr, nullptr, nullptr);
			reply->abort();
			reply->deleteLater();
		}
		if (_presignReply) {
			auto *reply = _presignReply;
			_presignReply = nullptr;
			QObject::disconnect(reply, nullptr, nullptr, nullptr);
			reply->abort();
			reply->deleteLater();
		}
		auto flights = std::move(_partReplies);
		_partReplies.clear();
		_inFlightSent.clear();
		for (auto &[pn, flight] : flights) {
			(void)pn;
			if (flight.reply) {
				QObject::disconnect(flight.reply, nullptr, nullptr, nullptr);
				flight.reply->abort();
				flight.reply->deleteLater();
			}
		}
	}

	void fireBestEffortAbort(const QString &uploadId) {
		if (!_network || uploadId.isEmpty() || _baseUrl.isEmpty()) {
			return;
		}
		QJsonObject body;
		body.insert(QStringLiteral("upload_id"), uploadId);
		const auto payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
		const auto request = makeControlRequest(
			QStringLiteral("/api/v1/media/upload/abort"),
			kAbortTransferTimeoutMs);
		auto *reply = _network->post(request, payload);
		if (reply) {
			QObject::connect(
				reply,
				&QNetworkReply::finished,
				reply,
				&QObject::deleteLater);
		}
	}

	void emitProgress(bool forceFinal) {
		const auto self = shared_from_this();
		if (_cancelled || _finished || !_callbacks.onProgress) {
			return;
		}
		auto sent = _completedBytes;
		for (const auto &[pn, bytes] : _inFlightSent) {
			(void)pn;
			sent += bytes;
		}
		if (!forceFinal) {
			const auto maxBeforeComplete = (_params.sizeBytes > 1)
				? (_params.sizeBytes - 1)
				: _params.sizeBytes;
			sent = std::clamp<int64>(sent, 0, maxBeforeComplete);
		} else {
			sent = _params.sizeBytes;
		}
		const auto now = crl::now();
		if (!forceFinal
			&& sent < _lastReportedSent + kProgressEmitStepBytes
			&& (now - _lastProgressEmitAt) < kProgressEmitMinIntervalMs) {
			return;
		}
		_lastReportedSent = (std::max)(_lastReportedSent, sent);
		_lastProgressEmitAt = now;
		if (const auto cb = _callbacks.onProgress) {
			cb(_lastReportedSent, _params.sizeBytes);
		}
	}

	void completeSuccess(int totalParts) {
		const auto self = shared_from_this();
		if (_cancelled || _finished) {
			return;
		}
		_finished = true;
		_cancelHash->store(true);
		cleanupActiveReplies();
		_retryTimer.cancel();
		if (_diskFile.isOpen()) {
			_diskFile.close();
		}
		const auto elapsedMs = crl::now() - _startedAt;
		DEBUG_LOG(("FdbDirectUpload: done mode=%1 parts=%2 size=%3 elapsed_ms=%4"
			).arg(_mode == Mode::OssPresigned
				? QStringLiteral("oss_presigned")
				: _mode == Mode::CdnChunked
				? QStringLiteral("cdn_chunked")
				: QStringLiteral("instant_hit")
			).arg(totalParts
			).arg(_params.sizeBytes
			).arg(elapsedMs));
		auto onProgress = std::move(_callbacks.onProgress);
		auto onDone = std::move(_callbacks.onDone);
		_callbacks = {};
		if (onProgress) {
			onProgress(_params.sizeBytes, _params.sizeBytes);
		}
		if (onDone) {
			onDone((std::max)(1, totalParts));
		}
	}

	void triggerFallback(const QString &reason) {
		const auto self = shared_from_this();
		if (_cancelled || _finished) {
			return;
		}
		_finished = true;
		_cancelHash->store(true);
		const auto abortId = _uploadId;
		_uploadId.clear();
		cleanupActiveReplies();
		_retryTimer.cancel();
		if (_diskFile.isOpen()) {
			_diskFile.close();
		}
		if (!abortId.isEmpty()) {
			fireBestEffortAbort(abortId);
		}
		const auto safeReason = FdbDiagnostics::RedactSensitiveText(reason, true);
		DEBUG_LOG(("FdbDirectUpload: fallback to MTProto size=%1 reason=%2"
			).arg(_params.sizeBytes
			).arg(safeReason));
		auto onFallback = std::move(_callbacks.onFallback);
		_callbacks = {};
		if (onFallback) {
			onFallback(safeReason);
		}
	}

	void sendInit(const QString &preferMode) {
		if (_cancelled || _finished || !_network) {
			return;
		}
		if (preferMode == QStringLiteral("cdn_chunked")) {
			_triedCdnChunked = true;
		}
		QJsonObject body;
		body.insert(QStringLiteral("file_name"), _params.fileName);
		body.insert(QStringLiteral("mime_type"), _params.mimeType);
		body.insert(
			QStringLiteral("size_bytes"),
			static_cast<qint64>(_params.sizeBytes));
		body.insert(QStringLiteral("kind"), _params.kind);
		if (!_sha256Hex.isEmpty()) {
			body.insert(QStringLiteral("sha256"), _sha256Hex);
		}
		body.insert(QStringLiteral("client_platform"), QStringLiteral("windows"));
		if (!preferMode.isEmpty()) {
			body.insert(QStringLiteral("prefer_mode"), preferMode);
		}
		const auto payload = SerializeInitPayload(body, _params.mtprotoFileId);
		const auto request = makeControlRequest(
			QStringLiteral("/api/v1/media/upload/init"),
			kControlTransferTimeoutMs);
		auto *reply = _network->post(request, payload);
		if (!reply) {
			triggerFallback(QStringLiteral("init-null-reply"));
			return;
		}
		_controlReply = reply;
		const auto weak = weak_from_this();
		QObject::connect(reply, &QNetworkReply::finished, reply, [weak, reply] {
			if (const auto strong = weak.lock()) {
				strong->handleInitFinished(reply);
			}
		});
	}

	void handleInitFinished(QNetworkReply *reply) {
		if (_cancelled || _finished || reply != _controlReply) {
			return;
		}
		_controlReply = nullptr;
		const auto netErr = reply->error();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto bodyBytes = reply->read(512 * 1024);
		QObject::disconnect(reply, nullptr, nullptr, nullptr);
		reply->deleteLater();

		if (netErr != QNetworkReply::NoError || status != 200) {
			triggerFallback(QStringLiteral("init-http-%1-err-%2")
				.arg(status)
				.arg(int(netErr)));
			return;
		}
		const auto doc = QJsonDocument::fromJson(bodyBytes);
		if (!doc.isObject()) {
			triggerFallback(QStringLiteral("init-invalid-json"));
			return;
		}
		const auto obj = doc.object();
		if (obj.value(QStringLiteral("instant_hit")).toBool()) {
			_mode = Mode::None;
			completeSuccess(1);
			return;
		}

		const auto modeStr = obj.value(QStringLiteral("mode"))
			.toString()
			.trimmed()
			.toLower();
		const auto uploadId = obj.value(QStringLiteral("upload_id"))
			.toString()
			.trimmed();
		const auto partSize = int64(
			obj.value(QStringLiteral("part_size")).toInteger(0));
		const auto totalParts = obj.value(QStringLiteral("total_parts")).toInt(0);

		if (uploadId.isEmpty()
			|| partSize <= 0
			|| partSize > int64(64 * 1024 * 1024)
			|| totalParts < 1
			|| totalParts > 10000
			|| int64(totalParts - 1) * partSize >= _params.sizeBytes
			|| int64(totalParts) * partSize < _params.sizeBytes) {
			triggerFallback(QStringLiteral("init-invalid-layout"));
			return;
		}

		_uploadId = uploadId;
		_partSize = partSize;
		_totalParts = totalParts;
		_presignedUrls.clear();
		_completedEtags.clear();
		_pendingParts.clear();
		_delayedRetries.clear();
		_partRetries.clear();
		_completedBytes = 0;
		_lastReportedSent = 0;
		_lastProgressEmitAt = 0;
		_ossPartsSucceeded = 0;
		_presignRetries = 0;
		_completeRetries = 0;
		_completing = false;

		if (modeStr == QStringLiteral("oss_presigned")) {
			_mode = Mode::OssPresigned;
			const auto ct = obj.value(QStringLiteral("part_content_type"))
				.toString()
				.trimmed();
			_partContentType = ct.isEmpty()
				? QByteArrayLiteral("application/octet-stream")
				: ct.toLatin1();
			const auto urlsObj = obj.value(QStringLiteral("presigned_urls")).toObject();
			for (auto it = urlsObj.begin(); it != urlsObj.end(); ++it) {
				auto okPn = false;
				const auto pn = it.key().toInt(&okPn);
				const auto urlStr = it.value().toString().trimmed();
				if (okPn
					&& pn >= 1
					&& pn <= _totalParts
					&& IsValidHttpsUrl(urlStr)) {
					_presignedUrls.emplace_or_assign(pn, urlStr);
				}
			}
			if (!_presignedUrls.contains(1)) {
				if (!_triedCdnChunked) {
					switchToCdnChunked(
						QStringLiteral("init-missing-presigned-url-1"));
					return;
				}
				triggerFallback(QStringLiteral("init-missing-presigned-url-1"));
				return;
			}
		} else if (modeStr == QStringLiteral("cdn_chunked")) {
			_mode = Mode::CdnChunked;
			_triedCdnChunked = true;
			_partUrlTemplate = obj.value(QStringLiteral("part_url_template"))
				.toString()
				.trimmed();
			if (_partUrlTemplate.isEmpty()
				|| !_partUrlTemplate.contains(QStringLiteral("{part}"))) {
				triggerFallback(QStringLiteral("init-missing-part-template"));
				return;
			}
		} else {
			triggerFallback(QStringLiteral("init-unknown-mode"));
			return;
		}

		for (auto pn = 1; pn <= _totalParts; ++pn) {
			_pendingParts.push_back(pn);
		}
		DEBUG_LOG(("FdbDirectUpload: started mode=%1 parts=%2 part_size=%3 size=%4"
			).arg(modeStr
			).arg(_totalParts
			).arg(_partSize
			).arg(_params.sizeBytes));
		pumpQueue();
	}

	void switchToCdnChunked(const QString &reason) {
		const auto self = shared_from_this();
		if (_cancelled || _finished) {
			return;
		}
		DEBUG_LOG(("FdbDirectUpload: OSS failed before first part (%1), switching to cdn_chunked"
			).arg(FdbDiagnostics::RedactSensitiveText(reason, true)));
		_triedCdnChunked = true;
		const auto oldUploadId = _uploadId;
		_uploadId.clear();
		cleanupActiveReplies();
		_retryTimer.cancel();
		_presignRetryAt = 0;
		_completeRetryAt = 0;
		_delayedRetries.clear();
		_pendingParts.clear();
		_presignedUrls.clear();
		_completedEtags.clear();
		_partRetries.clear();
		_completedBytes = 0;
		_lastReportedSent = 0;
		_lastProgressEmitAt = 0;
		_ossPartsSucceeded = 0;
		_completing = false;
		if (const auto cb = _callbacks.onProgress) {
			cb(0, _params.sizeBytes);
			if (_cancelled || _finished) {
				return;
			}
		}
		if (!oldUploadId.isEmpty()) {
			fireBestEffortAbort(oldUploadId);
		}
		sendInit(QStringLiteral("cdn_chunked"));
	}

	void pumpQueue() {
		const auto self = shared_from_this();
		if (_cancelled || _finished || _completing) {
			return;
		}
		if (int(_completedEtags.size()) == _totalParts
			&& _partReplies.empty()) {
			sendComplete();
			return;
		}
		while (int(_partReplies.size()) < _concurrency
			&& !_pendingParts.empty()) {
			const auto pn = _pendingParts.front();
			if (_mode == Mode::OssPresigned && !_presignedUrls.contains(pn)) {
				requestMorePresignedUrls();
				if (_cancelled || _finished || _completing) {
					return;
				}
				break;
			}
			_pendingParts.pop_front();
			startPartUpload(pn);
			if (_cancelled || _finished || _completing) {
				return;
			}
		}
	}

	void requestMorePresignedUrls() {
		if (_cancelled
			|| _finished
			|| _presignReply
			|| _presignRetryAt > 0
			|| !_network
			|| _uploadId.isEmpty()) {
			return;
		}
		QJsonArray partNums;
		auto added = 0;
		auto requestedHead = 0;
		for (const auto pn : _pendingParts) {
			if (!_presignedUrls.contains(pn)) {
				if (requestedHead == 0) {
					requestedHead = pn;
				}
				partNums.push_back(pn);
				if (++added >= kPresignBatchSize) {
					break;
				}
			}
		}
		if (partNums.isEmpty() || requestedHead <= 0) {
			return;
		}
		QJsonObject body;
		body.insert(QStringLiteral("upload_id"), _uploadId);
		body.insert(QStringLiteral("part_numbers"), partNums);
		const auto payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
		const auto request = makeControlRequest(
			QStringLiteral("/api/v1/media/upload/presign"),
			kControlTransferTimeoutMs);
		auto *reply = _network->post(request, payload);
		if (!reply) {
			triggerFallback(QStringLiteral("presign-null-reply"));
			return;
		}
		_presignReply = reply;
		const auto weak = weak_from_this();
		QObject::connect(
			reply,
			&QNetworkReply::finished,
			reply,
			[weak, reply, requestedHead] {
				if (const auto strong = weak.lock()) {
					strong->handlePresignFinished(reply, requestedHead);
				}
			});
	}

	void handlePresignFinished(QNetworkReply *reply, int requestedHead) {
		if (_cancelled || _finished || reply != _presignReply) {
			return;
		}
		_presignReply = nullptr;
		const auto netErr = reply->error();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto bodyBytes = reply->read(512 * 1024);
		QObject::disconnect(reply, nullptr, nullptr, nullptr);
		reply->deleteLater();

		auto missingHeadPart = false;
		if (netErr == QNetworkReply::NoError && status == 200) {
			const auto doc = QJsonDocument::fromJson(bodyBytes);
			if (doc.isObject()) {
				const auto urlsObj = doc.object()
					.value(QStringLiteral("presigned_urls"))
					.toObject();
				auto inserted = 0;
				for (auto it = urlsObj.begin(); it != urlsObj.end(); ++it) {
					auto okPn = false;
					const auto pn = it.key().toInt(&okPn);
					const auto urlStr = it.value().toString().trimmed();
					if (okPn
						&& pn >= 1
						&& pn <= _totalParts
						&& IsValidHttpsUrl(urlStr)) {
						_presignedUrls.emplace_or_assign(pn, urlStr);
						++inserted;
					}
				}
				const auto headSatisfied = _presignedUrls.contains(requestedHead);
				if (inserted > 0 && headSatisfied) {
					_presignRetries = 0;
					pumpQueue();
					return;
				}
				if (inserted > 0 && !headSatisfied) {
					missingHeadPart = true;
				}
			}
		}

		const auto reason = missingHeadPart
			? QStringLiteral("presign-missing-part-%1").arg(requestedHead)
			: QStringLiteral("presign-http-%1-err-%2")
				.arg(status)
				.arg(int(netErr));
		if (_ossPartsSucceeded == 0 && !_triedCdnChunked) {
			switchToCdnChunked(reason);
			return;
		}
		if (_presignRetries < kMaxPresignRetries) {
			++_presignRetries;
			_presignRetryAt = crl::now() + crl::time(800 * _presignRetries);
			armRetryTimer();
			return;
		}
		triggerFallback(reason);
	}

	void startPartUpload(int partNumber) {
		if (_cancelled || _finished || !_network) {
			return;
		}
		const auto bytes = readPartBytes(partNumber);
		if (bytes.isEmpty()) {
			triggerFallback(
				QStringLiteral("part-read-failed-%1").arg(partNumber));
			return;
		}
		const auto partLen = int64(bytes.size());

		QNetworkRequest request;
		if (_mode == Mode::OssPresigned) {
			const auto it = _presignedUrls.find(partNumber);
			if (it == _presignedUrls.end() || !IsValidHttpsUrl(it->second)) {
				_pendingParts.push_front(partNumber);
				requestMorePresignedUrls();
				return;
			}
			request = QNetworkRequest(QUrl(it->second));
			request.setTransferTimeout(kPartTransferTimeoutMs);
			request.setAttribute(
				QNetworkRequest::RedirectPolicyAttribute,
				QNetworkRequest::ManualRedirectPolicy);
			// CRITICAL: OSS V4 presigned PUT signs Content-Type ONLY;
			// NEVER send Authorization, X-Fdb-Upload-Token, or x-oss-* headers!
			request.setHeader(
				QNetworkRequest::ContentTypeHeader,
				_partContentType.isEmpty()
					? QByteArrayLiteral("application/octet-stream")
					: _partContentType);
		} else {
			auto resolved = _partUrlTemplate;
			resolved.replace(
				QStringLiteral("{part}"),
				QString::number(partNumber));
			if (resolved.startsWith(QLatin1Char('/'))) {
				resolved = _baseUrl + resolved;
			}
			const QUrl parsed(resolved, QUrl::StrictMode);
			if (!parsed.isValid()
				|| parsed.scheme().compare(
					QStringLiteral("https"),
					Qt::CaseInsensitive) != 0
				|| parsed.host().trimmed().toLower() != _baseHost) {
				triggerFallback(QStringLiteral("part-untrusted-cdn-url"));
				return;
			}
			request = QNetworkRequest(parsed);
			request.setTransferTimeout(kPartTransferTimeoutMs);
			request.setAttribute(
				QNetworkRequest::RedirectPolicyAttribute,
				QNetworkRequest::ManualRedirectPolicy);
			request.setHeader(
				QNetworkRequest::ContentTypeHeader,
				QByteArrayLiteral("application/octet-stream"));
			request.setRawHeader(
				QByteArrayLiteral("X-Fdb-Upload-Token"),
				_params.token.toUtf8());
		}

		auto *reply = _network->put(request, bytes);
		if (!reply) {
			triggerFallback(QStringLiteral("part-null-reply"));
			return;
		}
		_partReplies.emplace_or_assign(partNumber, PartFlight{ reply, partLen });
		_inFlightSent.emplace_or_assign(partNumber, int64(0));

		const auto weak = weak_from_this();
		QObject::connect(
			reply,
			&QNetworkReply::uploadProgress,
			reply,
			[weak, partNumber, partLen](qint64 sent, qint64 /*total*/) {
				if (const auto strong = weak.lock()) {
					if (strong->_cancelled || strong->_finished) {
						return;
					}
					if (!strong->_partReplies.contains(partNumber)) {
						return;
					}
					strong->_inFlightSent.emplace_or_assign(
						partNumber,
						std::clamp<int64>(int64(sent), 0, partLen));
					strong->emitProgress(false);
				}
			});
		QObject::connect(
			reply,
			&QNetworkReply::finished,
			reply,
			[weak, partNumber, reply] {
				if (const auto strong = weak.lock()) {
					strong->handlePartFinished(partNumber, reply);
				}
			});
	}

	void handlePartFinished(int partNumber, QNetworkReply *reply) {
		if (_cancelled || _finished) {
			return;
		}
		const auto it = _partReplies.find(partNumber);
		if (it == _partReplies.end() || it->second.reply != reply) {
			return;
		}
		const auto partLen = it->second.length;
		_partReplies.erase(it);
		_inFlightSent.remove(partNumber);

		const auto netErr = reply->error();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto etagHeader = QString::fromLatin1(
			reply->rawHeader("ETag")).trimmed();
		const auto bodyBytes = reply->read(64 * 1024);
		QObject::disconnect(reply, nullptr, nullptr, nullptr);
		reply->deleteLater();

		if (netErr == QNetworkReply::NoError && status >= 200 && status < 300) {
			auto etag = QString();
			if (_mode == Mode::OssPresigned) {
				etag = etagHeader;
			} else {
				const auto doc = QJsonDocument::fromJson(bodyBytes);
				if (doc.isObject()) {
					etag = doc.object()
						.value(QStringLiteral("etag"))
						.toString()
						.trimmed();
				}
				if (etag.isEmpty()) {
					etag = etagHeader;
				}
			}
			if (!etag.isEmpty()) {
				_completedEtags.emplace_or_assign(partNumber, etag);
				_completedBytes += partLen;
				if (_mode == Mode::OssPresigned) {
					++_ossPartsSucceeded;
				}
				emitProgress(false);
				if (_cancelled || _finished) {
					return;
				}
				pumpQueue();
				return;
			}
		}

		const auto reason = QStringLiteral("part-%1-http-%2-err-%3")
			.arg(partNumber)
			.arg(status)
			.arg(int(netErr));

		// On first-part OSS failure, immediately abort sibling replies, send
		// best-effort /abort, and re-init ONCE in ESA cdn_chunked mode.
		if (_mode == Mode::OssPresigned
			&& _ossPartsSucceeded == 0
			&& !_triedCdnChunked) {
			switchToCdnChunked(reason);
			return;
		}

		auto &retries = _partRetries[partNumber];
		if (retries < kMaxPartRetries) {
			++retries;
			if (_mode == Mode::OssPresigned && status == 403) {
				// Clear all cached presigned URLs via /presign in case 15-min
				// TTL elapsed so the remaining batch refreshes in one request.
				_presignedUrls.clear();
			}
			_delayedRetries.push_back(DelayedRetry{
				.partNumber = partNumber,
				.readyAt = crl::now() + crl::time(500 * retries),
			});
			armRetryTimer();
			return;
		}

		triggerFallback(reason);
	}

	void sendComplete() {
		if (_cancelled || _finished || !_network || _uploadId.isEmpty()) {
			return;
		}
		_completing = true;

		QJsonArray partsArr;
		for (auto pn = 1; pn <= _totalParts; ++pn) {
			const auto it = _completedEtags.find(pn);
			if (it == _completedEtags.end() || it->second.isEmpty()) {
				triggerFallback(
					QStringLiteral("complete-missing-etag-%1").arg(pn));
				return;
			}
			QJsonObject pObj;
			pObj.insert(QStringLiteral("part_number"), pn);
			pObj.insert(QStringLiteral("etag"), it->second);
			partsArr.push_back(pObj);
		}

		QJsonObject body;
		body.insert(QStringLiteral("upload_id"), _uploadId);
		body.insert(QStringLiteral("parts"), partsArr);
		if (!_sha256Hex.isEmpty()) {
			body.insert(QStringLiteral("sha256"), _sha256Hex);
		}
		if (!_params.posterBytes.isEmpty()
			&& int64(_params.posterBytes.size()) <= kMaxPosterBytes
			&& IsValidJpegOrPng(_params.posterBytes)) {
			body.insert(
				QStringLiteral("poster_base64"),
				QString::fromLatin1(_params.posterBytes.toBase64()));
		}

		const auto payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
		const auto request = makeControlRequest(
			QStringLiteral("/api/v1/media/upload/complete"),
			kCompleteTransferTimeoutMs);
		auto *reply = _network->post(request, payload);
		if (!reply) {
			triggerFallback(QStringLiteral("complete-null-reply"));
			return;
		}
		_controlReply = reply;
		const auto weak = weak_from_this();
		QObject::connect(reply, &QNetworkReply::finished, reply, [weak, reply] {
			if (const auto strong = weak.lock()) {
				strong->handleCompleteFinished(reply);
			}
		});
	}

	void handleCompleteFinished(QNetworkReply *reply) {
		if (_cancelled || _finished || reply != _controlReply) {
			return;
		}
		_controlReply = nullptr;
		const auto netErr = reply->error();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto bodyBytes = reply->read(256 * 1024);
		QObject::disconnect(reply, nullptr, nullptr, nullptr);
		reply->deleteLater();

		if (netErr == QNetworkReply::NoError && status == 200) {
			const auto doc = QJsonDocument::fromJson(bodyBytes);
			if (doc.isObject()) {
				const auto obj = doc.object();
				const auto ok = obj.value(QStringLiteral("ok")).toBool()
					|| !obj.value(QStringLiteral("file_id")).toString().isEmpty();
				if (ok) {
					_uploadId.clear();
					completeSuccess(_totalParts);
					return;
				}
			}
		}

		const auto reason = QStringLiteral("complete-http-%1-err-%2")
			.arg(status)
			.arg(int(netErr));
		const auto retryable = (netErr != QNetworkReply::NoError)
			|| (status >= 500 && status < 600);
		if (retryable && _completeRetries < kMaxCompleteRetries) {
			++_completeRetries;
			_completeRetryAt = crl::now() + crl::time(800);
			armRetryTimer();
			return;
		}
		triggerFallback(reason);
	}

	void armRetryTimer() {
		if (_cancelled || _finished) {
			return;
		}
		const auto now = crl::now();
		auto earliest = crl::time(0);
		const auto consider = [&](crl::time when) {
			if (when > 0 && (earliest == 0 || when < earliest)) {
				earliest = when;
			}
		};
		for (const auto &entry : _delayedRetries) {
			consider(entry.readyAt);
		}
		consider(_presignRetryAt);
		consider(_completeRetryAt);
		if (earliest > 0) {
			const auto delay = (std::max)(crl::time(20), earliest - now);
			_retryTimer.callOnce(delay);
		}
	}

	void onRetryTimer() {
		const auto self = shared_from_this();
		if (_cancelled || _finished) {
			return;
		}
		const auto now = crl::now();
		if (!_delayedRetries.empty()) {
			auto remaining = std::vector<DelayedRetry>();
			remaining.reserve(_delayedRetries.size());
			for (const auto &entry : _delayedRetries) {
				if (entry.readyAt <= now) {
					_pendingParts.push_front(entry.partNumber);
				} else {
					remaining.push_back(entry);
				}
			}
			_delayedRetries = std::move(remaining);
		}
		if (_presignRetryAt > 0 && _presignRetryAt <= now) {
			_presignRetryAt = 0;
			requestMorePresignedUrls();
			if (_cancelled || _finished) {
				return;
			}
		}
		if (_completeRetryAt > 0 && _completeRetryAt <= now) {
			_completeRetryAt = 0;
			sendComplete();
			if (_cancelled || _finished) {
				return;
			}
		}
		armRetryTimer();
		pumpQueue();
	}

	QPointer<QNetworkAccessManager> _network;
	FdbDirectUploadParams _params;
	FdbDirectUploadCallbacks _callbacks;

	QString _baseUrl;
	QString _baseHost;
	QString _sha256Hex;
	QString _uploadId;
	QString _partUrlTemplate;
	QByteArray _partContentType;
	Mode _mode = Mode::None;

	int64 _partSize = 0;
	int _totalParts = 0;
	int _concurrency = 4;
	int _ossPartsSucceeded = 0;
	int _presignRetries = 0;
	int _completeRetries = 0;

	int64 _completedBytes = 0;
	int64 _lastReportedSent = 0;
	crl::time _startedAt = 0;
	crl::time _lastProgressEmitAt = 0;

	bool _started = false;
	bool _triedCdnChunked = false;
	bool _completing = false;
	bool _finished = false;
	bool _cancelled = false;

	QFile _diskFile;
	QNetworkReply *_controlReply = nullptr;
	QNetworkReply *_presignReply = nullptr;
	base::flat_map<int, PartFlight> _partReplies;
	base::flat_map<int, int64> _inFlightSent;
	base::flat_map<int, QString> _presignedUrls;
	base::flat_map<int, QString> _completedEtags;
	base::flat_map<int, int> _partRetries;
	std::deque<int> _pendingParts;
	std::vector<DelayedRetry> _delayedRetries;

	crl::time _presignRetryAt = 0;
	crl::time _completeRetryAt = 0;
	base::Timer _retryTimer;
	std::shared_ptr<std::atomic<bool>> _cancelHash;

};

} // namespace Storage
