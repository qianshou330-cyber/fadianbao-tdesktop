/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/download_manager_mtproto.h"

#include "apiwrap.h"
#include "base/openssl_help.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/fdb_diagnostics.h"
#include "core/fdb_server_override.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mtproto/facade.h"
#include "mtproto/mtproto_auth_key.h"
#include "mtproto/mtproto_response.h"

#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Storage {
namespace {

constexpr auto kFdbCdnMinFileSize = int64(16 * 1024);
constexpr auto kFdbCdnTransferTimeoutMs = 10000;
constexpr auto kFdbCdnHardTimeoutMs = crl::time(20000);
constexpr auto kFdbCdnCircuitBreakerMs = crl::time(60 * 1000);
constexpr auto kFdbCdnMaxInFlightGlobal = 12;
constexpr auto kFdbCdnMaxInFlightPerTask = 6;
constexpr auto kFdbCdnMaxSliceParts = 4; // 4 x 128 KB = 512 KB HTTP Range slice

[[nodiscard]] bool IsSafeCdnToken(const QString &value, bool allowEquals = false) {
	if (value.isEmpty() || value.size() > 256) {
		return false;
	}
	for (const auto ch : value) {
		const auto u = ch.unicode();
		const auto ok = (u >= 'a' && u <= 'z')
			|| (u >= 'A' && u <= 'Z')
			|| (u >= '0' && u <= '9')
			|| (u == '_')
			|| (u == '-')
			|| (u == '.')
			|| (allowEquals && u == '=');
		if (!ok) {
			return false;
		}
	}
	return !value.contains(u".."_q);
}

[[nodiscard]] bool IsDigitsOnly(const QString &value) {
	if (value.isEmpty() || value.size() > 20) {
		return false;
	}
	for (const auto ch : value) {
		const auto u = ch.unicode();
		if (u < '0' || u > '9') {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool IsDirtyHtmlContentType(const QByteArray &rawContentType) {
	if (rawContentType.isEmpty()) {
		return false;
	}
	const auto semi = rawContentType.indexOf(';');
	const auto mime = ((semi >= 0) ? rawContentType.left(semi) : rawContentType)
		.trimmed()
		.toLower();
	return (mime == "text/html")
		|| (mime == "application/xhtml+xml")
		|| (mime == "text/xml")
		|| (mime == "application/xml");
}

[[nodiscard]] bool LooksLikeHtmlBody(const QByteArray &body) {
	if (body.isEmpty()) {
		return false;
	}
	auto pos = 0;
	while (pos < body.size() && pos < 64) {
		const auto c = body[pos];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			++pos;
		} else {
			break;
		}
	}
	if (pos >= body.size() || body[pos] != '<') {
		return false;
	}
	const auto prefix = body.mid(pos, 24).toLower();
	return prefix.startsWith("<!doctype html")
		|| prefix.startsWith("<html")
		|| prefix.startsWith("<head")
		|| prefix.startsWith("<script")
		|| prefix.startsWith("<title")
		|| prefix.startsWith("<?xml");
}

[[nodiscard]] bool ValidateCdnContentRange(
		const QByteArray &header,
		int64 expectedOffset,
		int64 bodySize,
		int64 fullSize,
		int64 maxRangeLen = Storage::kDownloadPartSize) {
	// Expected format: "bytes <start>-<end>/<total|*>"
	const auto trimmed = header.trimmed();
	if (!trimmed.startsWith("bytes ")) {
		return false;
	}
	const auto spec = trimmed.mid(6).trimmed();
	const auto slash = spec.indexOf('/');
	const auto dash = spec.indexOf('-');
	if (slash <= 0 || dash <= 0 || dash >= slash - 1) {
		return false;
	}
	auto okStart = false;
	auto okEnd = false;
	const auto start = spec.left(dash).toLongLong(&okStart);
	const auto end = spec.mid(dash + 1, slash - dash - 1).toLongLong(&okEnd);
	if (!okStart || !okEnd || start != expectedOffset || end < start) {
		return false;
	}
	const auto rangeLen = (end - start + 1);
	if (rangeLen <= 0 || rangeLen > maxRangeLen) {
		return false;
	}
	if (bodySize >= 0 && rangeLen != bodySize) {
		return false;
	}
	const auto totalRaw = spec.mid(slash + 1).trimmed();
	if (totalRaw != "*") {
		auto okTotal = false;
		const auto total = totalRaw.toLongLong(&okTotal);
		if (!okTotal || total <= 0 || (fullSize > 0 && total != fullSize)) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] QByteArray ReplyContentType(const QNetworkReply *reply) {
	if (!reply) {
		return {};
	}
	auto raw = reply->rawHeader("Content-Type");
	if (raw.isEmpty()) {
		raw = reply->header(QNetworkRequest::ContentTypeHeader)
			.toString()
			.toLatin1();
	}
	return raw;
}

[[nodiscard]] bool IsTrustedFdbCdnUrl(
		const QUrl &url,
		const std::vector<QString> &allowedBases) {
	if (!url.isValid()
		|| url.scheme().compare(u"https"_q, Qt::CaseInsensitive) != 0) {
		return false;
	}
	const auto host = FdbConfig::NormalizeHost(url.host()).toLower();
	if (host.isEmpty()) {
		return false;
	}
	if (FdbConfig::HostMatchesDomain(host, u"aiwl2027.com"_q)) {
		return true;
	}
	for (const auto &base : allowedBases) {
		const auto parsed = QUrl(base);
		const auto allowedHost = FdbConfig::NormalizeHost(
			parsed.host()).toLower();
		if (!allowedHost.isEmpty() && host == allowedHost) {
			return true;
		}
	}
	return false;
}

constexpr auto kKillSessionTimeout = 15 * crl::time(1000);
constexpr auto kStartWaitedInSession = 4 * kDownloadPartSize;
constexpr auto kMaxWaitedInSession = 16 * kDownloadPartSize;
constexpr auto kStartSessionsCount = 1;
constexpr auto kMaxSessionsCount = 8;
constexpr auto kMaxTaskDataParts = 2 * kMaxSessionsCount
	* (kMaxWaitedInSession / kDownloadPartSize);
constexpr auto kMaxTrackedSessionRemoves = 64;
constexpr auto kRetryAddSessionTimeout = 8 * crl::time(1000);
constexpr auto kRetryAddSessionSuccesses = 3;
constexpr auto kMaxTrackedSuccesses = kRetryAddSessionSuccesses
	* kMaxTrackedSessionRemoves;
constexpr auto kRemoveSessionAfterTimeouts = 4;
constexpr auto kResetDownloadPrioritiesTimeout = crl::time(200);
constexpr auto kBadRequestDurationThreshold = 18 * crl::time(1000);

// Each (session remove by timeouts) we wait for time:
// kRetryAddSessionTimeout * max(removesCount, kMaxTrackedSessionRemoves)
// and for successes in all remaining sessions:
// kRetryAddSessionSuccesses * max(removesCount, kMaxTrackedSessionRemoves)

} // namespace

void DownloadManagerMtproto::Queue::enqueue(
		not_null<Task*> task,
		int priority) {
	const auto position = ranges::find_if(_tasks, [&](const Enqueued &task) {
		return task.priority <= priority;
	}) - begin(_tasks);
	const auto now = ranges::find(_tasks, task, &Enqueued::task);
	const auto i = [&] {
		if (now != end(_tasks)) {
			(now->priority = priority);
			return now;
		}
		_tasks.push_back({ task, priority });
		return end(_tasks) - 1;
	}();
	const auto j = begin(_tasks) + position;
	if (j < i) {
		std::rotate(j, i, i + 1);
	} else if (j > i + 1) {
		std::rotate(i, i + 1, j);
	}
}

void DownloadManagerMtproto::Queue::remove(not_null<Task*> task) {
	_tasks.erase(ranges::remove(_tasks, task, &Enqueued::task), end(_tasks));
}

void DownloadManagerMtproto::Queue::resetGeneration() {
	const auto from = ranges::find(_tasks, 0, &Enqueued::priority);
	for (auto &task : ranges::make_subrange(from, end(_tasks))) {
		if (task.priority) {
			Assert(task.priority == -1);
			break;
		}
		task.priority = -1;
	}
}

bool DownloadManagerMtproto::Queue::empty() const {
	return _tasks.empty();
}

auto DownloadManagerMtproto::Queue::nextTask(
	bool onlyHighestPriority,
	bool onlyFdbCdn) const
-> Task* {
	if (_tasks.empty()) {
		return nullptr;
	}
	const auto highestPriority = _tasks.front().priority;
	const auto notHighestPriority = [&](const Enqueued &enqueued) {
		return (enqueued.priority != highestPriority);
	};
	const auto till = (onlyHighestPriority && highestPriority > 0)
		? ranges::find_if(_tasks, notHighestPriority)
		: end(_tasks);
	const auto readyToLoadPart = [&](const Enqueued &enqueued) {
		if (onlyFdbCdn && !enqueued.task->willUseFdbCdn()) {
			return false;
		}
		return enqueued.task->readyToLoadPart();
	};
	const auto first = ranges::find_if(
		ranges::make_subrange(begin(_tasks), till),
		readyToLoadPart);
	return (first != till) ? first->task.get() : nullptr;
}

void DownloadManagerMtproto::Queue::removeSession(int index) {
	for (const auto &enqueued : _tasks) {
		enqueued.task->removeSession(index);
	}
}

DownloadManagerMtproto::DcSessionBalanceData::DcSessionBalanceData()
: maxWaitedAmount(kStartWaitedInSession) {
}

DownloadManagerMtproto::DcBalanceData::DcBalanceData()
: sessions(kStartSessionsCount) {
}

DownloadManagerMtproto::DownloadManagerMtproto(not_null<ApiWrap*> api)
: _api(api)
, _resetGenerationTimer([=] { resetGeneration(); })
, _killSessionsTimer([=] { killSessions(); }) {
	_api->instance().restartsByTimeout(
	) | rpl::filter([](MTP::ShiftedDcId shiftedDcId) {
		return MTP::isDownloadDcId(shiftedDcId);
	}) | rpl::on_next([=](MTP::ShiftedDcId shiftedDcId) {
		sessionTimedOut(
			MTP::BareDcId(shiftedDcId),
			MTP::GetDcIdShift(shiftedDcId) - MTP::kBaseDownloadDcShift);
	}, _lifetime);
}

DownloadManagerMtproto::~DownloadManagerMtproto() {
	killSessions();
}

not_null<QNetworkAccessManager*> DownloadManagerMtproto::fdbCdnNetwork() {
	if (!_fdbCdnNetwork) {
		_fdbCdnNetwork = std::make_unique<QNetworkAccessManager>();
		_fdbCdnNetwork->setRedirectPolicy(
			QNetworkRequest::NoLessSafeRedirectPolicy);
	}
	return _fdbCdnNetwork.get();
}

bool DownloadManagerMtproto::isFdbCdnHostTripped(const QString &host) const {
	if (host.isEmpty()) {
		return false;
	}
	const auto it = _fdbCdnHostBlockedUntil.find(host);
	return (it != end(_fdbCdnHostBlockedUntil)) && (it->second > crl::now());
}

void DownloadManagerMtproto::tripFdbCdnHost(
		const QString &host,
		const QString &reason,
		bool isDirtyCache) {
	if (!host.isEmpty()) {
		_fdbCdnHostBlockedUntil[host] = crl::now() + kFdbCdnCircuitBreakerMs;
	}
	FdbDiagnostics::RecordCdnHostTripped(
		host,
		qint64(kFdbCdnCircuitBreakerMs),
		reason,
		isDirtyCache);
}

void DownloadManagerMtproto::recordFdbCdnHostSuccess(const QString &host) {
	if (!host.isEmpty()) {
		_fdbCdnHostBlockedUntil.remove(host);
	}
	FdbDiagnostics::RecordCdnSuccess(host);
}

bool DownloadManagerMtproto::canStartFdbCdnRequest() const {
	return _fdbCdnInFlight < kFdbCdnMaxInFlightGlobal;
}

void DownloadManagerMtproto::changeFdbCdnInFlight(int delta) {
	_fdbCdnInFlight = std::max(0, _fdbCdnInFlight + delta);
	if (delta < 0) {
		scheduleFdbCdnCheckSendNext();
	}
}

void DownloadManagerMtproto::scheduleFdbCdnCheckSendNext() {
	if (_fdbCdnCheckSendNextScheduled) {
		return;
	}
	_fdbCdnCheckSendNextScheduled = true;
	crl::on_main(this, [=] {
		_fdbCdnCheckSendNextScheduled = false;
		checkSendNext();
	});
}

void DownloadManagerMtproto::enqueue(not_null<Task*> task, int priority) {
	const auto dcId = task->dcId();
	auto &queue = _queues[dcId];
	queue.enqueue(task, priority);
	if (!_resetGenerationTimer.isActive()) {
		_resetGenerationTimer.callOnce(kResetDownloadPrioritiesTimeout);
	}
	checkSendNext(dcId, queue);
}

void DownloadManagerMtproto::remove(not_null<Task*> task) {
	const auto dcId = task->dcId();
	auto &queue = _queues[dcId];
	queue.remove(task);
	checkSendNext(dcId, queue);
}

void DownloadManagerMtproto::resetGeneration() {
	_resetGenerationTimer.cancel();
	for (auto &[dcId, queue] : _queues) {
		queue.resetGeneration();
	}
}

void DownloadManagerMtproto::checkSendNext() {
	for (auto &[dcId, queue] : _queues) {
		if (queue.empty()) {
			continue;
		}
		checkSendNext(dcId, queue);
	}
}

void DownloadManagerMtproto::checkSendNext(MTP::DcId dcId, Queue &queue) {
	while (trySendNextPart(dcId, queue)) {
	}
}

void DownloadManagerMtproto::checkSendNextAfterSuccess(MTP::DcId dcId) {
	checkSendNext(dcId, _queues[dcId]);
}

bool DownloadManagerMtproto::trySendNextPart(MTP::DcId dcId, Queue &queue) {
	const auto &balanceData = _balanceData[dcId];
	const auto &sessions = balanceData.sessions;
	const auto bestIndex = [&] {
		const auto proj = [](const DcSessionBalanceData &data) {
			return (data.requested < data.maxWaitedAmount)
				? data.requested
				: kMaxWaitedInSession;
		};
		const auto j = ranges::min_element(sessions, ranges::less(), proj);
		return (j->requested + kDownloadPartSize <= j->maxWaitedAmount)
			? (j - begin(sessions))
			: -1;
	}();
	const auto onlyHighestPriority = (balanceData.totalRequested > 0)
		|| (_fdbCdnInFlight > 0);
	if (bestIndex >= 0) {
		if (const auto task = queue.nextTask(onlyHighestPriority)) {
			task->loadPart(bestIndex);
			return true;
		}
		return false;
	}
	if (canStartFdbCdnRequest()) {
		if (const auto task = queue.nextTask(onlyHighestPriority, true)) {
			task->loadPart(chooseSessionIndex(dcId));
			return true;
		}
	}
	return false;
}

int DownloadManagerMtproto::changeRequestedAmount(
		MTP::DcId dcId,
		int index,
		int delta) {
	const auto i = _balanceData.find(dcId);
	Assert(i != _balanceData.end());
	Assert(index < i->second.sessions.size());
	const auto result = (i->second.sessions[index].requested += delta);
	i->second.totalRequested += delta;
	const auto findNonEmptySession = [](const DcBalanceData &data) {
		using namespace rpl::mappers;
		return ranges::find_if(
			data.sessions,
			_1 > 0,
			&DcSessionBalanceData::requested);
	};
	if (delta > 0) {
		killSessionsCancel(dcId);
	} else if (findNonEmptySession(i->second) == end(i->second.sessions)) {
		killSessionsSchedule(dcId);
	}
	return result;
}

void DownloadManagerMtproto::requestSucceeded(
		MTP::DcId dcId,
		int index,
		int amountAtRequestStart,
		crl::time timeAtRequestStart) {
	using namespace rpl::mappers;

	const auto i = _balanceData.find(dcId);
	Assert(i != end(_balanceData));
	auto &dc = i->second;
	Assert(index < dc.sessions.size());
	auto &data = dc.sessions[index];
	const auto overloaded = (timeAtRequestStart <= dc.lastSessionRemove)
		|| (amountAtRequestStart > data.maxWaitedAmount);
	const auto parts = amountAtRequestStart / kDownloadPartSize;
	const auto duration = (crl::now() - timeAtRequestStart);
	DEBUG_LOG(("Download (%1,%2) request done, duration: %3, parts: %4%5"
		).arg(dcId
		).arg(index
		).arg(duration
		).arg(parts
		).arg(overloaded ? " (overloaded)" : ""));
	if (overloaded) {
		return;
	}

	if (duration >= kBadRequestDurationThreshold) {
		DEBUG_LOG(("Duration too large, signaling time out."));
		crl::on_main(this, [=] {
			sessionTimedOut(dcId, index);
		});
		return;
	}
	if (amountAtRequestStart == data.maxWaitedAmount
		&& data.maxWaitedAmount < kMaxWaitedInSession) {
		data.maxWaitedAmount = std::min(
			data.maxWaitedAmount + kDownloadPartSize,
			kMaxWaitedInSession);
		DEBUG_LOG(("Download (%1,%2) increased max waited amount %3."
			).arg(dcId
			).arg(index
			).arg(data.maxWaitedAmount));
	}
	data.successes = std::min(data.successes + 1, kMaxTrackedSuccesses);
	const auto notEnough = ranges::any_of(
		dc.sessions,
		_1 < (dc.sessionRemoveTimes + 1) * kRetryAddSessionSuccesses,
		&DcSessionBalanceData::successes);
	if (notEnough) {
		return;
	}
	for (auto &session : dc.sessions) {
		session.successes = 0;
	}
	if (dc.timeouts > 0) {
		--dc.timeouts;
		return;
	} else if (dc.sessions.size() == kMaxSessionsCount) {
		return;
	}
	const auto now = crl::now();
	const auto delay = (dc.sessionRemoveTimes + 1) * kRetryAddSessionTimeout;
	if (dc.lastSessionRemove && now < dc.lastSessionRemove + delay) {
		return;
	}
	dc.sessions.emplace_back();
	DEBUG_LOG(("Download (%1,%2) adding, now sessions: %3"
		).arg(dcId
		).arg(dc.sessions.size() - 1
		).arg(dc.sessions.size()));
}

int DownloadManagerMtproto::chooseSessionIndex(MTP::DcId dcId) const {
	const auto i = _balanceData.find(dcId);
	Assert(i != end(_balanceData));
	const auto &sessions = i->second.sessions;
	const auto j = ranges::min_element(
		sessions,
		ranges::less(),
		&DcSessionBalanceData::requested);
	return (j - begin(sessions));
}

void DownloadManagerMtproto::sessionTimedOut(MTP::DcId dcId, int index) {
	const auto i = _balanceData.find(dcId);
	if (i == end(_balanceData)) {
		return;
	}
	auto &dc = i->second;
	if (index >= dc.sessions.size()) {
		return;
	}
	DEBUG_LOG(("Download (%1,%2) session timed-out.").arg(dcId).arg(index));
	for (auto &session : dc.sessions) {
		session.successes = 0;
	}
	if (dc.sessions.size() == kStartSessionsCount
		|| ++dc.timeouts < kRemoveSessionAfterTimeouts) {
		return;
	}
	dc.timeouts = 0;
	removeSession(dcId);
}

void DownloadManagerMtproto::removeSession(MTP::DcId dcId) {
	auto &dc = _balanceData[dcId];
	Assert(dc.sessions.size() > kStartSessionsCount);
	const auto index = int(dc.sessions.size() - 1);
	DEBUG_LOG(("Download (%1,%2) removing, now sessions: %3"
		).arg(dcId
		).arg(index
		).arg(index));
	auto &queue = _queues[dcId];
	if (dc.sessionRemoveIndex == index) {
		dc.sessionRemoveTimes = std::min(
			dc.sessionRemoveTimes + 1,
			kMaxTrackedSessionRemoves);
	} else {
		dc.sessionRemoveIndex = index;
		dc.sessionRemoveTimes = 1;
	}
	auto &session = dc.sessions.back();

	// Make sure we don't send anything to that session while redirecting.
	session.requested += kMaxWaitedInSession * kMaxSessionsCount;
	queue.removeSession(index);
	Assert(session.requested == kMaxWaitedInSession * kMaxSessionsCount);

	dc.sessions.pop_back();
	// A part migrated here from another datacenter keeps the session alive.
	if (!api().instance().killSessionIfIdle(MTP::downloadDcId(dcId, index))
		&& !dc.totalRequested) {
		killSessionsSchedule(dcId, true);
	}

	dc.lastSessionRemove = crl::now();
}

void DownloadManagerMtproto::killSessionsSchedule(MTP::DcId dcId, bool retry) {
	if (!_killSessionsWhen.contains(dcId)) {
		_killSessionsWhen.emplace(dcId, KillSessionsWhen{
			.when = crl::now() + kKillSessionTimeout,
			.retry = retry,
		});
	}
	if (!_killSessionsTimer.isActive()) {
		_killSessionsTimer.callOnce(kKillSessionTimeout + 5);
	}
}

void DownloadManagerMtproto::killSessionsCancel(MTP::DcId dcId) {
	_killSessionsWhen.erase(dcId);
	if (_killSessionsWhen.empty()) {
		_killSessionsTimer.cancel();
	}
}

void DownloadManagerMtproto::killSessions() {
	const auto now = crl::now();
	auto left = kKillSessionTimeout;
	for (auto i = begin(_killSessionsWhen); i != end(_killSessionsWhen); ) {
		auto &entry = i->second;
		if (entry.when <= now) {
			if (killSessions(i->first, entry.retry)) {
				i = _killSessionsWhen.erase(i);
				continue;
			}
			entry.when = now + kKillSessionTimeout;
			entry.retry = true;
		}
		if (entry.when - now < left) {
			left = entry.when - now;
		}
		++i;
	}
	if (!_killSessionsWhen.empty()) {
		_killSessionsTimer.callOnce(left);
	}
}

bool DownloadManagerMtproto::killSessions(MTP::DcId dcId, bool retry) {
	const auto i = _balanceData.find(dcId);
	if (i == end(_balanceData)) {
		return true;
	}
	auto &dc = i->second;
	Assert(dc.totalRequested == 0);
	if (!retry) {
		auto sessions = base::take(dc.sessions);
		dc = DcBalanceData();
		for (auto &session : sessions) {
			Assert(session.requested == 0);
			session = DcSessionBalanceData();
		}
		dc.sessions = base::take(sessions);
	}
	auto &instance = api().instance();
	auto allRetired = true;
	for (auto j = 0; j != kMaxSessionsCount; ++j) {
		if (!instance.killSessionIfIdle(MTP::downloadDcId(dcId, j))) {
			allRetired = false;
		}
	}
	return allRetired;
}

DownloadMtprotoTask::DownloadMtprotoTask(
	not_null<DownloadManagerMtproto*> owner,
	const StorageFileLocation &location,
	Data::FileOrigin origin)
: _owner(owner)
, _dcId(location.dcId())
, _location({ location })
, _origin(origin) {
}

DownloadMtprotoTask::DownloadMtprotoTask(
	not_null<DownloadManagerMtproto*> owner,
	MTP::DcId dcId,
	const Location &location)
: _owner(owner)
, _dcId(dcId)
, _location(location) {
}

DownloadMtprotoTask::~DownloadMtprotoTask() {
	cancelAllRequests();
	_owner->remove(this);
}

MTP::DcId DownloadMtprotoTask::dcId() const {
	return _dcId;
}

Data::FileOrigin DownloadMtprotoTask::fileOrigin() const {
	return _origin;
}

uint64 DownloadMtprotoTask::objectId() const {
	if (const auto v = std::get_if<StorageFileLocation>(&_location.data)) {
		return v->objectId();
	}
	return 0;
}

const DownloadMtprotoTask::Location &DownloadMtprotoTask::location() const {
	return _location;
}

void DownloadMtprotoTask::refreshFileReferenceFrom(
		const Data::UpdatedFileReferences &updates,
		int requestId,
		const QByteArray &current) {
	if (const auto v = std::get_if<StorageFileLocation>(&_location.data)) {
		v->refreshFileReference(updates);
		if (v->fileReference() == current) {
			failRequest(requestId);
			return;
		}
	} else {
		failRequest(requestId);
		return;
	}
	if (_sentRequests.contains(requestId)) {
		makeRequest(finishSentRequest(
			requestId,
			FinishRequestReason::Redirect));
	}
}

bool DownloadMtprotoTask::willUseFdbCdn() const {
	if (_fdbCdnDisabled || _cdnDcId != 0) {
		return false;
	}
	if (!_fdbCdnRequests.empty()) {
		return true;
	}
	if (fdbFullSize() <= kFdbCdnMinFileSize) {
		return false;
	}
	const auto storage = std::get_if<StorageFileLocation>(&_location.data);
	if (!storage || storage->isDocumentThumbnail()) {
		return false;
	}
	const auto locType = storage->type();
	if (locType != StorageFileLocation::Type::Document
		&& locType != StorageFileLocation::Type::Photo) {
		return false;
	}
	if (!storage->fileReference().startsWith("fdb1|")) {
		return false;
	}
	return !resolveFdbCdnTarget().url.isEmpty();
}

bool DownloadMtprotoTask::readyToLoadPart() const {
	if (_feedingCoalescedParts) {
		return false;
	}
	const auto parts = int(_sentRequests.size())
		- (_cdnHashesRequestId ? 1 : 0)
		+ int(_cdnUncheckedParts.size());
	if (parts >= kMaxTaskDataParts) {
		return false;
	}
	if (willUseFdbCdn()) {
		if (int(_fdbCdnRequests.size()) >= kFdbCdnMaxInFlightPerTask
			|| !_owner->canStartFdbCdnRequest()) {
			return false;
		}
	}
	return !_resendOffsets.empty() || readyToRequest();
}

void DownloadMtprotoTask::loadPart(int sessionIndex) {
	if (_resendOffsets.empty()) {
		makeRequest({ takeNextRequestOffset(), sessionIndex });
		return;
	}
	const auto offset = _resendOffsets.front();
	_resendOffsets.erase(begin(_resendOffsets));
	makeRequest({ offset, sessionIndex });
}

void DownloadMtprotoTask::removeSession(int sessionIndex) {
	struct Redirect {
		mtpRequestId requestId = 0;
		int64 offset = 0;
	};
	auto redirect = std::vector<Redirect>();
	for (const auto &[requestId, requestData] : _sentRequests) {
		if (!requestData.isFdbCdn && requestData.sessionIndex == sessionIndex) {
			redirect.reserve(_sentRequests.size());
			redirect.push_back({ requestId, requestData.offset });
		}
	}
	for (auto &[requestData, bytes] : _cdnUncheckedParts) {
		if (requestData.sessionIndex == sessionIndex) {
			const auto newIndex = _owner->chooseSessionIndex(dcId());
			Assert(newIndex < sessionIndex);
			requestData.sessionIndex = newIndex;
		}
	}
	for (const auto &[requestId, offset] : redirect) {
		const auto needMakeRequest = (requestId != _cdnHashesRequestId);
		cancelRequest(requestId);
		if (needMakeRequest) {
			const auto newIndex = _owner->chooseSessionIndex(dcId());
			Assert(newIndex < sessionIndex);
			makeRequest({ offset, newIndex });
		}
	}
}

std::vector<QString> DownloadMtprotoTask::resolveFdbCdnBaseUrls() const {
	auto urls = std::vector<QString>();
	auto hosts = QStringList();
	const auto pushNormalized = [&](const QString &raw) {
		const auto normalized = FdbConfig::NormalizeHttpsBaseUrl(raw);
		if (normalized.isEmpty()) {
			return;
		}
		if (ranges::contains(urls, normalized)) {
			return;
		}
		if (urls.size() >= 8) {
			return;
		}
		urls.push_back(normalized);
		const auto parsed = QUrl(normalized);
		const auto host = parsed.host().trimmed().toLower();
		if (!host.isEmpty() && !hosts.contains(host)) {
			hosts.push_back(host);
		}
	};

	const auto &appCfg = api().session().appConfig();
	const auto configuredList = appCfg.get<std::vector<QString>>(
		u"fdb_media_cdn_urls"_q,
		{});
	for (const auto &entry : configuredList) {
		pushNormalized(entry);
	}
	const auto primaryBase = appCfg.get<QString>(
		u"fdb_media_cdn_base_url"_q,
		QString());
	pushNormalized(primaryBase);

	if (urls.empty()) {
		const auto failover = FdbConfig::LoadRouteFailoverState();
		for (const auto &entry : failover.mediaCdnUrls) {
			pushNormalized(entry);
		}
	}
	if (urls.empty()) {
		pushNormalized(FdbConfig::DefaultPrimaryMediaCdnUrl());
	}
	if (!hosts.isEmpty()) {
		FdbDiagnostics::SetConfiguredCdnHosts(hosts);
	}
	return urls;
}

DownloadMtprotoTask::FdbCdnTarget DownloadMtprotoTask::resolveFdbCdnTarget() const {
	if (_fdbCdnDisabled || _cdnDcId != 0) {
		return {};
	}
	if (Core::IsAppLaunched()) {
		const auto &proxy = Core::App().settings().proxy();
		const auto proxyType = proxy.selected().type;
		if (proxy.isEnabled()
			&& (proxyType == MTP::ProxyData::Type::Mtproto
				|| proxyType == MTP::ProxyData::Type::Web)) {
			// MTProxy and WebProxy do not proxy plain HTTPS requests; fall back
			// to MTProto file download so traffic never bypasses the proxy.
			return {};
		}
	}
	if (fdbFullSize() <= kFdbCdnMinFileSize) {
		return {};
	}
	const auto storage = std::get_if<StorageFileLocation>(&_location.data);
	if (!storage || storage->isDocumentThumbnail()) {
		return {};
	}
	const auto locType = storage->type();
	if (locType != StorageFileLocation::Type::Document
		&& locType != StorageFileLocation::Type::Photo) {
		return {};
	}

	const auto ref = storage->fileReference();
	if (!ref.startsWith("fdb1|")) {
		return {};
	}
	const auto parts = QString::fromUtf8(ref).split(QLatin1Char('|'));
	auto fid = QString();
	auto refVariant = QString();
	auto exp = QString();
	auto sig = QString();
	if (parts.size() == 5) {
		fid = parts[1];
		refVariant = parts[2].trimmed().toLower();
		exp = parts[3];
		sig = parts[4];
	} else if (parts.size() == 4) {
		fid = parts[1];
		exp = parts[2];
		sig = parts[3];
	} else {
		return {};
	}
	if (!IsSafeCdnToken(fid)
		|| (!refVariant.isEmpty() && !IsSafeCdnToken(refVariant))
		|| !IsDigitsOnly(exp)
		|| !IsSafeCdnToken(sig, true)) {
		return {};
	}
	auto okExp = false;
	const auto expTs = exp.toLongLong(&okExp);
	if (!okExp || expTs <= 0 || base::unixtime::now() >= expTs) {
		return {};
	}

	auto variant = refVariant;
	auto mappedPhotoXFromOrig = false;
	if (locType == StorageFileLocation::Type::Photo) {
		const auto tl = storage->tl(api().session().userId());
		if (tl.type() != mtpc_inputPhotoFileLocation) {
			return {};
		}
		const auto thumb = qs(
			tl.c_inputPhotoFileLocation().vthumb_size()).trimmed().toLower();
		const auto isVideoThumb = (thumb == u"u"_q)
			|| (thumb == u"p"_q)
			|| (thumb == u"v"_q);
		const auto isVideoRefVariant = (refVariant == u"u"_q)
			|| (refVariant == u"p"_q)
			|| (refVariant == u"v"_q)
			|| (refVariant == u"video"_q);
		const auto isStaticThumb = thumb.isEmpty()
			|| (thumb == u"y"_q)
			|| (thumb == u"w"_q)
			|| (thumb == u"z"_q)
			|| (thumb == u"m"_q)
			|| (thumb == u"x"_q)
			|| (thumb == u"a"_q)
			|| (thumb == u"b"_q)
			|| (thumb == u"c"_q);
		if (isVideoThumb) {
			// Only allow CDN for video avatar streams when refVariant matches
			// the requested thumb size exactly; otherwise fall back to MTProto.
			if (refVariant != thumb) {
				return {};
			}
			variant = refVariant;
		} else if (isStaticThumb && isVideoRefVariant) {
			// Never fetch a static photo/avatar thumb using a video-signed
			// file_reference (prevents JPEG/MP4 mismatch and circuit-breaker trips).
			return {};
		} else if (thumb == u"m"_q) {
			if (!refVariant.isEmpty()
				&& refVariant != u"orig"_q
				&& refVariant != u"m"_q) {
				return {};
			}
			variant = u"m"_q;
		} else if (thumb == u"x"_q) {
			if (!refVariant.isEmpty()
				&& refVariant != u"orig"_q
				&& refVariant != u"x"_q) {
				return {};
			}
			if (_fdbCdnPhotoXFallbackOrig
				&& (refVariant.isEmpty() || refVariant == u"orig"_q)) {
				variant = u"orig"_q;
			} else {
				variant = u"x"_q;
				mappedPhotoXFromOrig = (refVariant.isEmpty()
					|| refVariant == u"orig"_q);
			}
		} else if (thumb.isEmpty()
			|| thumb == u"y"_q
			|| thumb == u"w"_q
			|| thumb == u"z"_q) {
			variant = refVariant.isEmpty() ? u"orig"_q : refVariant;
		} else if (refVariant == thumb) {
			variant = refVariant;
		} else {
			// Skip stripped/tiny/non-standard thumbnails not mapped to m/x/orig.
			return {};
		}
	}
	// Document downloads use server's explicit refVariant (v4.6.4 emits "raw"
	// matching immutable tg.Document.Size 1:1).

	const auto candidates = resolveFdbCdnBaseUrls();
	auto selectedBase = QString();
	auto selectedHost = QString();
	for (const auto &base : candidates) {
		const auto parsedBase = QUrl(base);
		const auto host = parsedBase.host().trimmed().toLower();
		if (host.isEmpty()
			|| _fdbCdnTriedHosts.contains(host)
			|| _owner->isFdbCdnHostTripped(host)) {
			continue;
		}
		selectedBase = base;
		selectedHost = host;
		break;
	}
	if (selectedBase.isEmpty()) {
		return {};
	}

	const auto path = variant.isEmpty()
		? (selectedBase + u"/api/v1/media/"_q + fid)
		: (selectedBase + u"/api/v1/media/"_q + fid + QLatin1Char('/') + variant);
	const auto fullUrl = path + u"?exp="_q + exp + u"&sig="_q + sig;
	const auto parsed = QUrl(fullUrl);
	if (!parsed.isValid()
		|| parsed.scheme().compare(u"https"_q, Qt::CaseInsensitive) != 0) {
		return {};
	}
	return FdbCdnTarget{
		.url = fullUrl,
		.host = selectedHost,
		.mappedPhotoXFromOrig = mappedPhotoXFromOrig,
		.expTs = expTs,
	};
}

auto DownloadMtprotoTask::takeFdbCdnRequest(mtpRequestId requestId)
-> std::optional<FdbCdnRequest> {
	const auto i = _fdbCdnRequests.find(requestId);
	if (i == end(_fdbCdnRequests)) {
		return std::nullopt;
	}
	auto entry = std::move(i->second);
	_fdbCdnRequests.erase(i);
	_owner->changeFdbCdnInFlight(-1);
	return entry;
}

mtpRequestId DownloadMtprotoTask::sendFdbCdnRequest(
		RequestData &requestData) {
	const auto target = resolveFdbCdnTarget();
	if (target.url.isEmpty()) {
		return 0;
	}
	const auto fullSize = fdbFullSize();
	const auto offset = requestData.offset;
	if (offset < 0 || (fullSize > 0 && offset >= fullSize)) {
		return 0;
	}

	// Coalesce up to kFdbCdnMaxSliceParts (4 x 128 KB = 512 KB) contiguous
	// offsets into a single HTTP Range GET while preserving exact 128 KB
	// part delivery into feedPart() for both mtpFileLoader and LoaderMtproto.
	auto offsets = std::vector<int64>();
	offsets.reserve(kFdbCdnMaxSliceParts);
	offsets.push_back(offset);
	if (fullSize > Storage::kDownloadPartSize) {
		auto expectedNext = offset + Storage::kDownloadPartSize;
		while (int(offsets.size()) < kFdbCdnMaxSliceParts
			&& expectedNext < fullSize
			&& !haveSentRequestForOffset(expectedNext)) {
			if (_resendOffsets.contains(expectedNext)) {
				_resendOffsets.remove(expectedNext);
				offsets.push_back(expectedNext);
				expectedNext += Storage::kDownloadPartSize;
				continue;
			}
			if (!readyToRequest()) {
				break;
			}
			const auto nextOffset = takeNextRequestOffset();
			if (nextOffset == expectedNext
				&& !haveSentRequestForOffset(nextOffset)) {
				offsets.push_back(nextOffset);
				expectedNext += Storage::kDownloadPartSize;
			} else {
				requeueOffset(nextOffset);
				break;
			}
		}
	}

	const auto sliceLimit = int64(offsets.size())
		* int64(Storage::kDownloadPartSize);
	const auto expectedSize = (fullSize > 0)
		? std::min<int64>(sliceLimit, fullSize - offset)
		: int64(Storage::kDownloadPartSize);
	const auto rangeEnd = offset + expectedSize - 1;
	if (expectedSize <= 0 || rangeEnd < offset) {
		for (auto idx = size_t(1); idx != offsets.size(); ++idx) {
			requeueOffset(offsets[idx]);
		}
		return 0;
	}

	auto id = --_fdbCdnNextId;
	if (id >= 0 || id <= -1000000000) {
		_fdbCdnNextId = -1;
		id = -1;
	}
	while (_sentRequests.contains(id) || _fdbCdnRequests.contains(id)) {
		id = --_fdbCdnNextId;
	}

	auto request = QNetworkRequest(QUrl(target.url));
	request.setTransferTimeout(kFdbCdnTransferTimeoutMs);
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	request.setRawHeader(
		"Range",
		QByteArray("bytes=")
			+ QByteArray::number(qint64(offset))
			+ '-'
			+ QByteArray::number(qint64(rangeEnd)));
	request.setRawHeader("Accept-Encoding", "identity");

	auto *reply = _owner->fdbCdnNetwork()->get(request);
	if (!reply) {
		for (auto idx = size_t(1); idx != offsets.size(); ++idx) {
			requeueOffset(offsets[idx]);
		}
		return 0;
	}
	reply->setReadBufferSize(expectedSize + 4096);
	const auto weak = base::make_weak(this);
	auto timer = std::make_unique<base::Timer>([weak, id] {
		crl::on_main(weak, [weak, id] {
			if (const auto strong = weak.get()) {
				strong->fdbCdnPartFallback(
					id,
					u"hard-timeout-20s"_q,
					true);
			}
		});
	});
	timer->callOnce(kFdbCdnHardTimeoutMs);
	_fdbCdnRequests.emplace(id, FdbCdnRequest{
		.reply = reply,
		.timer = std::move(timer),
		.host = target.host,
		.mappedPhotoXFromOrig = target.mappedPhotoXFromOrig,
		.expTs = target.expTs,
		.expectedSize = expectedSize,
	});
	requestData.fdbOffsets = std::move(offsets);
	_owner->changeFdbCdnInFlight(1);
	QObject::connect(
		reply,
		&QNetworkReply::redirected,
		reply,
		[weak, id](const QUrl &redirectUrl) {
			if (const auto strong = weak.get()) {
				const auto reqIt = strong->_fdbCdnRequests.find(id);
				if (reqIt == end(strong->_fdbCdnRequests)
					|| !reqIt->second.reply) {
					return;
				}
				const auto resolved = reqIt->second.reply->url().resolved(
					redirectUrl);
				if (!IsTrustedFdbCdnUrl(
						resolved,
						strong->resolveFdbCdnBaseUrls())) {
					strong->fdbCdnPartFallback(
						id,
						u"untrusted-redirect-host"_q,
						true,
						true);
				}
			}
		});
	QObject::connect(reply, &QNetworkReply::metaDataChanged, reply, [weak, id] {
		if (const auto strong = weak.get()) {
			strong->fdbCdnPartMetaDataChanged(id);
		}
	});
	QObject::connect(reply, &QNetworkReply::readyRead, reply, [weak, id] {
		if (const auto strong = weak.get()) {
			strong->fdbCdnPartReadyRead(id);
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, reply, [weak, id] {
		if (const auto strong = weak.get()) {
			strong->fdbCdnPartFinished(id);
		}
	});
	return id;
}

void DownloadMtprotoTask::fdbCdnPartMetaDataChanged(mtpRequestId requestId) {
	const auto i = _fdbCdnRequests.find(requestId);
	if (i == end(_fdbCdnRequests) || !i->second.reply) {
		return;
	}
	const auto sentIt = _sentRequests.find(requestId);
	if (sentIt == end(_sentRequests)) {
		return;
	}
	auto *reply = i->second.reply;
	const auto allowedBases = resolveFdbCdnBaseUrls();
	if (!IsTrustedFdbCdnUrl(reply->url(), allowedBases)) {
		fdbCdnPartFallback(
			requestId,
			u"meta-untrusted-host"_q,
			true,
			true);
		return;
	}
	const auto status = reply->attribute(
		QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status >= 300 && status < 400) {
		const auto redirectTarget = reply->attribute(
			QNetworkRequest::RedirectionTargetAttribute).toUrl();
		if (redirectTarget.isValid()) {
			const auto resolved = reply->url().resolved(redirectTarget);
			if (!IsTrustedFdbCdnUrl(resolved, allowedBases)) {
				fdbCdnPartFallback(
					requestId,
					u"meta-untrusted-redirect-host"_q,
					true,
					true);
			}
		}
		return;
	}
	if (status == 0) {
		return;
	}

	const auto contentType = ReplyContentType(reply);
	if (IsDirtyHtmlContentType(contentType)) {
		fdbCdnPartFallback(
			requestId,
			u"meta-dirty-content-type-%1"_q.arg(
				QString::fromLatin1(contentType.left(48))),
			true,
			true);
		return;
	}
	if (status == 403) {
		const auto sigStillFresh = (i->second.expTs > int64(base::unixtime::now()) + 60);
		fdbCdnPartFallback(
			requestId,
			sigStillFresh ? u"meta-http-403-fresh-sig"_q : u"meta-http-403"_q,
			sigStillFresh,
			false,
			true);
		return;
	}
	if (status == 404) {
		fdbCdnPartFallback(requestId, u"meta-http-404"_q, false, false, false);
		return;
	}
	if (status != 200 && status != 206) {
		fdbCdnPartFallback(
			requestId,
			u"meta-http-%1"_q.arg(status),
			true);
		return;
	}

	const auto offset = sentIt->second.offset;
	const auto fullSize = fdbFullSize();
	const auto sliceCap = (i->second.expectedSize > 0)
		? i->second.expectedSize
		: int64(Storage::kDownloadPartSize);
	const auto expectedSize = (fullSize > 0)
		? std::min<int64>(sliceCap, fullSize - offset)
		: int64(-1);
	const auto lenVar = reply->header(QNetworkRequest::ContentLengthHeader);
	const auto hasLen = lenVar.isValid();
	const auto contentLen = hasLen ? int64(lenVar.toLongLong()) : int64(-1);

	const auto tripOnSizeMismatch = !_fdbCdnPhotoXFallbackOrig;
	if (status == 200) {
		if (offset != 0) {
			fdbCdnPartFallback(
				requestId,
				u"meta-200-nonzero-offset-%1"_q.arg(offset),
				true,
				true);
			return;
		}
		if (hasLen
			&& (contentLen <= 0
				|| contentLen > sliceCap
				|| (fullSize > 0 && contentLen != fullSize))) {
			fdbCdnPartFallback(
				requestId,
				u"meta-unexpected-200-len-%1"_q.arg(contentLen),
				tripOnSizeMismatch,
				tripOnSizeMismatch);
			return;
		}
	} else {
		if (hasLen
			&& (contentLen <= 0
				|| contentLen > sliceCap
				|| (expectedSize > 0 && contentLen != expectedSize))) {
			fdbCdnPartFallback(
				requestId,
				u"meta-bad-206-len-%1"_q.arg(contentLen),
				tripOnSizeMismatch,
				tripOnSizeMismatch);
			return;
		}
		const auto rangeHeader = reply->rawHeader("Content-Range");
		if (!rangeHeader.isEmpty()
			&& !ValidateCdnContentRange(
				rangeHeader,
				offset,
				expectedSize,
				fullSize,
				sliceCap)) {
			fdbCdnPartFallback(
				requestId,
				u"meta-bad-206-range"_q,
				tripOnSizeMismatch,
				tripOnSizeMismatch);
			return;
		}
	}
}

void DownloadMtprotoTask::fdbCdnPartReadyRead(mtpRequestId requestId) {
	const auto i = _fdbCdnRequests.find(requestId);
	if (i == end(_fdbCdnRequests) || !i->second.reply) {
		return;
	}
	if (!IsTrustedFdbCdnUrl(
			i->second.reply->url(),
			resolveFdbCdnBaseUrls())) {
		fdbCdnPartFallback(
			requestId,
			u"readyread-untrusted-host"_q,
			true,
			true);
		return;
	}
	const auto fullSize = fdbFullSize();
	const auto sliceCap = (i->second.expectedSize > 0)
		? i->second.expectedSize
		: int64(Storage::kDownloadPartSize);
	const auto cap = (fullSize > 0)
		? std::min<int64>(sliceCap, fullSize)
		: sliceCap;
	const auto avail = int64(i->second.reply->bytesAvailable());
	if (avail > cap) {
		fdbCdnPartFallback(
			requestId,
			u"readyread-exceeds-cap-%1"_q.arg(avail),
			true,
			true);
	}
}

void DownloadMtprotoTask::fdbCdnPartFinished(mtpRequestId requestId) {
	const auto i = _fdbCdnRequests.find(requestId);
	if (i == end(_fdbCdnRequests)) {
		return;
	}
	const auto sentIt = _sentRequests.find(requestId);
	if (sentIt == end(_sentRequests)) {
		if (auto entry = takeFdbCdnRequest(requestId)) {
			if (entry->timer) {
				entry->timer->cancel();
			}
			if (entry->reply) {
				QObject::disconnect(entry->reply, nullptr, nullptr, nullptr);
				entry->reply->deleteLater();
			}
		}
		return;
	}
	auto *reply = i->second.reply;
	if (!reply || reply->error() != QNetworkReply::NoError) {
		const auto status = reply
			? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()
			: 0;
		const auto is403Fresh = (status == 403)
			&& (i->second.expTs > int64(base::unixtime::now()) + 60);
		const auto isPerFile4xx = (status == 404)
			|| ((status == 403) && !is403Fresh);
		fdbCdnPartFallback(
			requestId,
			is403Fresh
				? u"http-403-fresh-sig"_q
				: isPerFile4xx
				? u"http-%1"_q.arg(status)
				: (reply ? reply->errorString() : u"null-reply"_q),
			!isPerFile4xx,
			false,
			(status == 403));
		return;
	}
	if (!IsTrustedFdbCdnUrl(reply->url(), resolveFdbCdnBaseUrls())) {
		fdbCdnPartFallback(
			requestId,
			u"finished-untrusted-host"_q,
			true,
			true);
		return;
	}
	const auto contentType = ReplyContentType(reply);
	if (IsDirtyHtmlContentType(contentType)) {
		fdbCdnPartFallback(
			requestId,
			u"dirty-content-type-%1"_q.arg(
				QString::fromLatin1(contentType.left(48))),
			true,
			true);
		return;
	}
	const auto status = reply->attribute(
		QNetworkRequest::HttpStatusCodeAttribute).toInt();
	const auto sliceCap = (i->second.expectedSize > 0)
		? i->second.expectedSize
		: int64(Storage::kDownloadPartSize);
	const auto body = reply->read(sliceCap + 1);
	if (int64(body.size()) > sliceCap) {
		fdbCdnPartFallback(
			requestId,
			u"body-exceeds-part-cap"_q,
			true,
			true);
		return;
	}
	if (LooksLikeHtmlBody(body)) {
		fdbCdnPartFallback(
			requestId,
			u"dirty-html-body"_q,
			true,
			true);
		return;
	}

	const auto offset = sentIt->second.offset;
	const auto fullSize = fdbFullSize();
	const auto expectedSize = (fullSize > 0)
		? std::min<int64>(sliceCap, fullSize - offset)
		: int64(-1);

	auto valid = false;
	if (status == 206) {
		const auto rangeHeader = reply->rawHeader("Content-Range");
		valid = !body.isEmpty()
			&& int64(body.size()) <= sliceCap
			&& (expectedSize < 0 || int64(body.size()) == expectedSize)
			&& ValidateCdnContentRange(
				rangeHeader,
				offset,
				int64(body.size()),
				fullSize,
				sliceCap);
	} else if (status == 200) {
		valid = (offset == 0)
			&& !body.isEmpty()
			&& int64(body.size()) <= sliceCap
			&& (fullSize <= 0 || int64(body.size()) == fullSize);
	}
	if (!valid) {
		const auto tripOnSizeMismatch = !_fdbCdnPhotoXFallbackOrig;
		fdbCdnPartFallback(
			requestId,
			u"http-%1-len-%2"_q.arg(status).arg(body.size()),
			tripOnSizeMismatch,
			tripOnSizeMismatch);
		return;
	}

	auto entry = takeFdbCdnRequest(requestId);
	if (!entry) {
		return;
	}
	if (entry->timer) {
		entry->timer->cancel();
	}
	if (entry->reply) {
		QObject::disconnect(entry->reply, nullptr, nullptr, nullptr);
		entry->reply->deleteLater();
	}
	_owner->recordFdbCdnHostSuccess(entry->host);

	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Success);
	const auto weak = base::make_weak(this);
	const auto owner = _owner;
	const auto activeOffsets = requestData.fdbOffsets.empty()
		? std::vector<int64>{ requestData.offset }
		: requestData.fdbOffsets;
	const auto totalActive = activeOffsets.size();
	if (totalActive > 1) {
		_feedingCoalescedParts = true;
	}
	const auto resetFeeding = gsl::finally([weak] {
		if (const auto strong = weak.get()) {
			strong->_feedingCoalescedParts = false;
		}
	});
	for (auto idx = size_t(0); idx != totalActive; ++idx) {
		if (idx + 1 == totalActive) {
			_feedingCoalescedParts = false;
		}
		const auto partOffset = activeOffsets[idx];
		const auto rel = partOffset - requestData.offset;
		const auto chunkLen = std::min<int64>(
			Storage::kDownloadPartSize,
			int64(body.size()) - rel);
		if (rel < 0 || chunkLen <= 0) {
			continue;
		}
		const auto slice = (rel == 0 && chunkLen == int64(body.size()))
			? body
			: body.mid(qsizetype(rel), qsizetype(chunkLen));
		if (!partLoaded(partOffset, slice) || !weak) {
			break;
		}
	}

	// 'this' may be deleted at this point.
	owner->checkSendNext();
}

void DownloadMtprotoTask::fdbCdnPartFallback(
		mtpRequestId requestId,
		const QString &reason,
		bool tripHost,
		bool isDirtyCache,
		bool allowPhotoXOrigRetry) {
	auto host = QString();
	auto mappedPhotoXFromOrig = false;
	if (auto entry = takeFdbCdnRequest(requestId)) {
		host = entry->host;
		mappedPhotoXFromOrig = entry->mappedPhotoXFromOrig;
		if (entry->timer) {
			entry->timer->cancel();
		}
		if (entry->reply) {
			QObject::disconnect(entry->reply, nullptr, nullptr, nullptr);
			entry->reply->abort();
			entry->reply->deleteLater();
		}
	}
	if (!_sentRequests.contains(requestId)) {
		return;
	}

	const auto unpackCoalesced = [&](RequestData &data) -> bool {
		if (data.fdbOffsets.empty()) {
			return false;
		}
		data.offset = data.fdbOffsets.front();
		const auto hadExtras = (data.fdbOffsets.size() > 1);
		for (auto idx = size_t(1); idx != data.fdbOffsets.size(); ++idx) {
			requeueOffset(data.fdbOffsets[idx]);
		}
		data.fdbOffsets.clear();
		return hadExtras;
	};

	if (allowPhotoXOrigRetry
		&& mappedPhotoXFromOrig
		&& !_fdbCdnPhotoXFallbackOrig) {
		_fdbCdnPhotoXFallbackOrig = true;
		auto requestData = finishSentRequest(
			requestId,
			FinishRequestReason::Redirect);
		const auto hadExtras = unpackCoalesced(requestData);
		requestData.isFdbCdn = false;
		requestData.sessionIndex = _owner->chooseSessionIndex(dcId());
		DEBUG_LOG(("FdbCdn: retry photo x as orig on host=%1 offset=%2 reason=%3"
			).arg(host
			).arg(requestData.offset
			).arg(reason));
		const auto owner = _owner;
		makeRequest(requestData);
		if (hadExtras) {
			owner->checkSendNext();
		}
		return;
	}

	if (tripHost && !host.isEmpty()) {
		_owner->tripFdbCdnHost(host, reason, isDirtyCache);
		_fdbCdnTriedHosts.emplace(host);
	}

	const auto canRotate = tripHost && !resolveFdbCdnTarget().url.isEmpty();
	auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Redirect);
	const auto hadExtras = unpackCoalesced(requestData);
	requestData.isFdbCdn = false;
	requestData.sessionIndex = _owner->chooseSessionIndex(dcId());
	if (canRotate) {
		FdbDiagnostics::RecordCdnRotation();
		DEBUG_LOG(("FdbCdn: tripped host=%1 (60s), rotating to next healthy CDN offset=%2 reason=%3"
			).arg(host
			).arg(requestData.offset
			).arg(reason));
	} else {
		_fdbCdnDisabled = true;
		FdbDiagnostics::RecordMtprotoFallback(host, reason);
		DEBUG_LOG(("FdbCdn: fallback to MTProto host=%1 offset=%2 reason=%3"
			).arg(host
			).arg(requestData.offset
			).arg(reason));
	}
	const auto owner = _owner;
	makeRequest(requestData);
	if (hadExtras) {
		owner->checkSendNext();
	}
}

mtpRequestId DownloadMtprotoTask::sendRequest(
		RequestData &requestData) {
	const auto offset = requestData.offset;
	const auto limit = Storage::kDownloadPartSize;
	const auto shiftedDcId = MTP::downloadDcId(
		_cdnDcId ? _cdnDcId : dcId(),
		requestData.sessionIndex);
	if (_cdnDcId) {
		return api().request(MTPupload_GetCdnFile(
			MTP_bytes(_cdnToken),
			MTP_long(offset),
			MTP_int(limit)
		)).done([=](const MTPupload_CdnFile &result, mtpRequestId id) {
			cdnPartLoaded(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			cdnPartFailed(error, id);
		}).toDC(shiftedDcId).send();
	}
	return v::match(_location.data, [&](const WebFileLocation &location) {
		return api().request(MTPupload_GetWebFile(
			MTP_inputWebFileLocation(
				MTP_bytes(location.url()),
				MTP_long(location.accessHash())),
			MTP_int(offset),
			MTP_int(limit)
		)).done([=](const MTPupload_WebFile &result, mtpRequestId id) {
			webPartLoaded(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			partFailed(error, id);
		}).toDC(shiftedDcId).send();
	}, [&](const GeoPointLocation &location) {
		return api().request(MTPupload_GetWebFile(
			MTP_inputWebFileGeoPointLocation(
				MTP_inputGeoPoint(
					MTP_flags(0),
					MTP_double(location.lat),
					MTP_double(location.lon),
					MTP_int(0)), // accuracy_radius
				MTP_long(location.access),
				MTP_int(location.width),
				MTP_int(location.height),
				MTP_int(location.zoom),
				MTP_int(location.scale)),
			MTP_int(offset),
			MTP_int(limit)
		)).done([=](const MTPupload_WebFile &result, mtpRequestId id) {
			webPartLoaded(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			partFailed(error, id);
		}).toDC(shiftedDcId).send();
	}, [&](const AudioAlbumThumbLocation &location) {
		using Flag = MTPDinputWebFileAudioAlbumThumbLocation::Flag;
		const auto owner = &api().session().data();
		return api().request(MTPupload_GetWebFile(
			MTP_inputWebFileAudioAlbumThumbLocation(
				MTP_flags(Flag::f_document | Flag::f_small),
				owner->document(location.documentId)->mtpInput(),
				MTPstring(),
				MTPstring()),
			MTP_int(offset),
			MTP_int(limit)
		)).done([=](const MTPupload_WebFile &result, mtpRequestId id) {
			webPartLoaded(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			partFailed(error, id);
		}).toDC(shiftedDcId).send();
	}, [&](const StorageFileLocation &location) {
		if (const auto cdnId = sendFdbCdnRequest(requestData)) {
			return cdnId;
		}
		const auto reference = location.fileReference();
		return api().request(MTPupload_GetFile(
			MTP_flags(MTPupload_GetFile::Flag::f_cdn_supported),
			location.tl(api().session().userId()),
			MTP_long(offset),
			MTP_int(limit)
		)).done([=](const MTPupload_File &result, mtpRequestId id) {
			normalPartLoaded(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			normalPartFailed(reference, error, id);
		}).toDC(shiftedDcId).send();
	});
}

bool DownloadMtprotoTask::setWebFileSizeHook(int64 size) {
	return true;
}

void DownloadMtprotoTask::requeueOffset(int64 offset) {
	_resendOffsets.emplace(offset);
}

void DownloadMtprotoTask::makeRequest(const RequestData &requestData) {
	auto copy = requestData;
	copy.fdbOffsets.clear();
	const auto requestId = sendRequest(copy);
	copy.isFdbCdn = _fdbCdnRequests.contains(requestId);
	placeSentRequest(requestId, copy);
}

void DownloadMtprotoTask::requestMoreCdnFileHashes() {
	if (_cdnHashesRequestId || _cdnUncheckedParts.empty()) {
		return;
	}

	const auto requestData = _cdnUncheckedParts.cbegin()->first;
	const auto shiftedDcId = MTP::downloadDcId(
		dcId(),
		requestData.sessionIndex);
	_cdnHashesRequestId = api().request(MTPupload_GetCdnFileHashes(
		MTP_bytes(_cdnToken),
		MTP_long(requestData.offset)
	)).done([=](const MTPVector<MTPFileHash> &result, mtpRequestId id) {
		getCdnFileHashesDone(result, id);
	}).fail([=](const MTP::Error &error, mtpRequestId id) {
		cdnPartFailed(error, id);
	}).toDC(shiftedDcId).send();
	placeSentRequest(_cdnHashesRequestId, requestData);
}

void DownloadMtprotoTask::normalPartLoaded(
		const MTPupload_File &result,
		mtpRequestId requestId) {
	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Success);
	const auto owner = _owner;
	const auto dcId = this->dcId();
	result.match([&](const MTPDupload_fileCdnRedirect &data) {
		switchToCDN(requestData, data);
	}, [&](const MTPDupload_file &data) {
		partLoaded(requestData.offset, data.vbytes().v);
	});

	// 'this' may be deleted at this point.
	owner->checkSendNextAfterSuccess(dcId);
}

void DownloadMtprotoTask::webPartLoaded(
		const MTPupload_WebFile &result,
		mtpRequestId requestId) {
	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Success);
	const auto owner = _owner;
	const auto dcId = this->dcId();
	result.match([&](const MTPDupload_webFile &data) {
		if (setWebFileSizeHook(data.vsize().v)) {
			partLoaded(requestData.offset, data.vbytes().v);
		}
	});

	// 'this' may be deleted at this point.
	owner->checkSendNextAfterSuccess(dcId);
}

void DownloadMtprotoTask::cdnPartLoaded(const MTPupload_CdnFile &result, mtpRequestId requestId) {
	result.match([&](const MTPDupload_cdnFileReuploadNeeded &data) {
		const auto requestData = finishSentRequest(
			requestId,
			FinishRequestReason::Redirect);
		const auto shiftedDcId = MTP::downloadDcId(
			dcId(),
			requestData.sessionIndex);
		const auto requestId = api().request(MTPupload_ReuploadCdnFile(
			MTP_bytes(_cdnToken),
			data.vrequest_token()
		)).done([=](const MTPVector<MTPFileHash> &result, mtpRequestId id) {
			reuploadDone(result, id);
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			cdnPartFailed(error, id);
		}).toDC(shiftedDcId).send();
		placeSentRequest(requestId, requestData);
	}, [&](const MTPDupload_cdnFile &data) {
		const auto requestData = finishSentRequest(
			requestId,
			FinishRequestReason::Success);
		const auto owner = _owner;
		const auto dcId = this->dcId();
		const auto guard = gsl::finally([=] {
			// 'this' may be deleted at this point.
			owner->checkSendNextAfterSuccess(dcId);
		});

		auto key = bytes::make_span(_cdnEncryptionKey);
		auto iv = bytes::make_span(_cdnEncryptionIV);
		Expects(key.size() == MTP::CTRState::KeySize);
		Expects(iv.size() == MTP::CTRState::IvecSize);

		auto state = MTP::CTRState();
		auto ivec = bytes::make_span(state.ivec);
		std::copy(iv.begin(), iv.end(), ivec.begin());

		auto counterOffset = static_cast<uint32>(requestData.offset >> 4);
		state.ivec[15] = static_cast<uchar>(counterOffset & 0xFF);
		state.ivec[14] = static_cast<uchar>((counterOffset >> 8) & 0xFF);
		state.ivec[13] = static_cast<uchar>((counterOffset >> 16) & 0xFF);
		state.ivec[12] = static_cast<uchar>((counterOffset >> 24) & 0xFF);

		auto decryptInPlace = data.vbytes().v;
		auto buffer = bytes::make_detached_span(decryptInPlace);
		MTP::aesCtrEncrypt(buffer, key.data(), &state);

		switch (checkCdnFileHash(requestData.offset, buffer)) {
		case CheckCdnHashResult::NoHash: {
			_cdnUncheckedParts.emplace(requestData, decryptInPlace);
			requestMoreCdnFileHashes();
		} return;

		case CheckCdnHashResult::Invalid: {
			LOG(("API Error: Wrong cdnFileHash for offset %1."
				).arg(requestData.offset));
			cancelOnFail();
		} return;

		case CheckCdnHashResult::Good: {
			partLoaded(requestData.offset, decryptInPlace);
		} return;
		}
		Unexpected("Result of checkCdnFileHash()");
	});
}

DownloadMtprotoTask::CheckCdnHashResult DownloadMtprotoTask::checkCdnFileHash(
		int64 offset,
		bytes::const_span buffer) {
	const auto cdnFileHashIt = _cdnFileHashes.find(offset);
	if (cdnFileHashIt == _cdnFileHashes.cend()) {
		return CheckCdnHashResult::NoHash;
	}
	const auto realHash = openssl::Sha256(buffer);
	const auto receivedHash = bytes::make_span(cdnFileHashIt->second.hash);
	if (bytes::compare(realHash, receivedHash)) {
		return CheckCdnHashResult::Invalid;
	}
	return CheckCdnHashResult::Good;
}

void DownloadMtprotoTask::reuploadDone(
		const MTPVector<MTPFileHash> &result,
		mtpRequestId requestId) {
	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Redirect);
	addCdnHashes(result.v);
	makeRequest(requestData);
}

void DownloadMtprotoTask::getCdnFileHashesDone(
		const MTPVector<MTPFileHash> &result,
		mtpRequestId requestId) {
	Expects(_cdnHashesRequestId == requestId);

	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Redirect);
	const auto owner = _owner;
	const auto dcId = this->dcId();
	const auto guard = gsl::finally([=] {
		// 'this' may be deleted at this point.
		owner->checkSendNextAfterSuccess(dcId);
	});
	addCdnHashes(result.v);
	auto someMoreChecked = false;
	for (auto i = _cdnUncheckedParts.begin(); i != _cdnUncheckedParts.cend();) {
		const auto uncheckedData = i->first;
		const auto uncheckedBytes = bytes::make_span(i->second);

		switch (checkCdnFileHash(uncheckedData.offset, uncheckedBytes)) {
		case CheckCdnHashResult::NoHash: {
			++i;
		} break;

		case CheckCdnHashResult::Invalid: {
			LOG(("API Error: Wrong cdnFileHash for offset %1."
				).arg(uncheckedData.offset));
			failFinishedRequest(requestData, true);
			return;
		} break;

		case CheckCdnHashResult::Good: {
			someMoreChecked = true;
			const auto goodOffset = uncheckedData.offset;
			const auto goodBytes = std::move(i->second);
			const auto weak = base::make_weak(this);
			i = _cdnUncheckedParts.erase(i);
			if (!partLoaded(goodOffset, goodBytes) || !weak) {
				return;
			}
		} break;

		default: Unexpected("Result of checkCdnFileHash()");
		}
	}
	if (!someMoreChecked) {
		LOG(("API Error: "
			"Could not find cdnFileHash for offset %1 "
			"after getCdnFileHashes request."
			).arg(requestData.offset));
		failFinishedRequest(requestData, true);
		return;
	}
	requestMoreCdnFileHashes();
}

void DownloadMtprotoTask::placeSentRequest(
		mtpRequestId requestId,
		const RequestData &requestData) {
	if (_sentRequests.empty()) {
		subscribeToNonPremiumLimit();
	}

	const auto amount = requestData.isFdbCdn
		? 0
		: _owner->changeRequestedAmount(
			dcId(),
			requestData.sessionIndex,
			Storage::kDownloadPartSize);
	const auto &[i, ok1] = _sentRequests.emplace(requestId, requestData);
	auto ok2 = true;
	if (requestData.isFdbCdn && !requestData.fdbOffsets.empty()) {
		for (const auto off : requestData.fdbOffsets) {
			if (!_requestByOffset.emplace(off, requestId).second) {
				ok2 = false;
			}
		}
	} else {
		ok2 = _requestByOffset.emplace(requestData.offset, requestId).second;
	}

	i->second.requestedInSession = amount;
	i->second.sent = crl::now();

	Ensures(ok1 && ok2);
}

void DownloadMtprotoTask::subscribeToNonPremiumLimit() {
	if (_nonPremiumLimitSubscription) {
		return;
	}
	_owner->api().instance().nonPremiumDelayedRequests(
	) | rpl::on_next([=](mtpRequestId id) {
		if (_sentRequests.contains(id)) {
			if (const auto documentId = objectId()) {
				const auto type = v::get<StorageFileLocation>(
					_location.data).type();
				if (type == StorageFileLocation::Type::Document) {
					_owner->notifyNonPremiumDelay(documentId);
				}
			}
		}
	}, _nonPremiumLimitSubscription);
}

auto DownloadMtprotoTask::finishSentRequest(
	mtpRequestId requestId,
	FinishRequestReason reason)
-> RequestData {
	auto it = _sentRequests.find(requestId);
	Assert(it != _sentRequests.cend());

	if (_cdnHashesRequestId == requestId) {
		_cdnHashesRequestId = 0;
	}
	const auto result = it->second;
	if (!result.isFdbCdn) {
		_owner->changeRequestedAmount(
			dcId(),
			result.sessionIndex,
			-Storage::kDownloadPartSize);
	}
	_sentRequests.erase(it);
	auto ok = true;
	if (result.isFdbCdn && !result.fdbOffsets.empty()) {
		for (const auto off : result.fdbOffsets) {
			if (!_requestByOffset.remove(off)) {
				ok = false;
			}
		}
	} else {
		ok = _requestByOffset.remove(result.offset);
	}

	if (_sentRequests.empty()) {
		_nonPremiumLimitSubscription.destroy();
	}

	if (reason == FinishRequestReason::Success && !result.isFdbCdn) {
		_owner->requestSucceeded(
			dcId(),
			result.sessionIndex,
			result.requestedInSession,
			result.sent);
	}

	Ensures(ok);
	return result;
}

bool DownloadMtprotoTask::haveSentRequests() const {
	return _feedingCoalescedParts
		|| !_sentRequests.empty()
		|| !_cdnUncheckedParts.empty()
		|| !_resendOffsets.empty();
}

bool DownloadMtprotoTask::haveSentRequestForOffset(int64 offset) const {
	return _requestByOffset.contains(offset)
		|| _cdnUncheckedParts.contains({ offset, 0 });
}

void DownloadMtprotoTask::cancelAllRequests() {
	while (!_sentRequests.empty()) {
		cancelRequest(_sentRequests.begin()->first);
	}
	while (!_fdbCdnRequests.empty()) {
		cancelUnderlyingRequest(_fdbCdnRequests.begin()->first);
	}
	_cdnUncheckedParts.clear();
	_resendOffsets.clear();
}

void DownloadMtprotoTask::cancelRequestForOffset(int64 offset) {
	const auto i = _requestByOffset.find(offset);
	if (i != end(_requestByOffset)) {
		const auto requestId = i->second;
		const auto sentIt = _sentRequests.find(requestId);
		if (sentIt != end(_sentRequests)
			&& sentIt->second.isFdbCdn
			&& sentIt->second.fdbOffsets.size() > 1) {
			_requestByOffset.erase(i);
			auto &offsets = sentIt->second.fdbOffsets;
			offsets.erase(
				ranges::remove(offsets, offset),
				end(offsets));
		} else {
			cancelRequest(requestId);
		}
	}
	_cdnUncheckedParts.remove({ offset, 0 });
	_resendOffsets.remove(offset);
}

void DownloadMtprotoTask::cancelUnderlyingRequest(mtpRequestId requestId) {
	if (auto entry = takeFdbCdnRequest(requestId)) {
		if (entry->timer) {
			entry->timer->cancel();
		}
		if (entry->reply) {
			QObject::disconnect(entry->reply, nullptr, nullptr, nullptr);
			entry->reply->abort();
			entry->reply->deleteLater();
		}
		return;
	}
	api().request(requestId).cancel();
}

void DownloadMtprotoTask::cancelRequest(mtpRequestId requestId) {
	const auto hashes = (_cdnHashesRequestId == requestId);
	cancelUnderlyingRequest(requestId);
	[[maybe_unused]] const auto data = finishSentRequest(
		requestId,
		FinishRequestReason::Cancel);
	if (hashes && !_cdnUncheckedParts.empty()) {
		crl::on_main(this, [=] {
			requestMoreCdnFileHashes();
		});
	}
}

void DownloadMtprotoTask::failRequest(mtpRequestId requestId) {
	if (!_sentRequests.contains(requestId)) {
		return;
	}
	const auto hashes = (_cdnHashesRequestId == requestId);
	const auto requestData = finishSentRequest(
		requestId,
		FinishRequestReason::Cancel);
	const auto owner = _owner;
	const auto dcId = this->dcId();
	failFinishedRequest(requestData, hashes);

	// 'this' may be deleted at this point.
	owner->checkSendNextAfterSuccess(dcId);
}

void DownloadMtprotoTask::failFinishedRequest(
		const RequestData &requestData,
		bool hashes) {
	if (hashes) {
		_cdnUncheckedParts.clear();
	} else {
		_cdnUncheckedParts.remove(requestData);
	}
	cancelOnFail();
}

void DownloadMtprotoTask::addToQueue(int priority) {
	_owner->enqueue(this, priority);
}

void DownloadMtprotoTask::removeFromQueue() {
	_owner->remove(this);
}

bool DownloadMtprotoTask::partLoaded(
		int64 offset,
		const QByteArray &bytes) {
	if (bytes.size() > Storage::kDownloadPartSize) {
		cancelOnFail();
		return false;
	}
	return feedPart(offset, bytes);
}

bool DownloadMtprotoTask::normalPartFailed(
		QByteArray fileReference,
		const MTP::Error &error,
		mtpRequestId requestId) {
	if (MTP::IsDefaultHandledError(error)) {
		return false;
	}
	if (error.code() == 400
		&& error.type().startsWith(u"FILE_REFERENCE_"_q)) {
		api().refreshFileReference(
			_origin,
			this,
			requestId,
			fileReference);
		return true;
	}
	return partFailed(error, requestId);
}

bool DownloadMtprotoTask::partFailed(
		const MTP::Error &error,
		mtpRequestId requestId) {
	if (MTP::IsDefaultHandledError(error)) {
		return false;
	}
	failRequest(requestId);
	return true;
}

bool DownloadMtprotoTask::cdnPartFailed(
		const MTP::Error &error,
		mtpRequestId requestId) {
	if (MTP::IsDefaultHandledError(error)) {
		return false;
	}

	if (error.type() == u"FILE_TOKEN_INVALID"_q
		|| error.type() == u"REQUEST_TOKEN_INVALID"_q) {
		const auto requestData = finishSentRequest(
			requestId,
			FinishRequestReason::Redirect);
		changeCDNParams(
			requestData,
			0,
			QByteArray(),
			QByteArray(),
			QByteArray(),
			QVector<MTPFileHash>());
		return true;
	}
	return partFailed(error, requestId);
}

void DownloadMtprotoTask::switchToCDN(
		const RequestData &requestData,
		const MTPDupload_fileCdnRedirect &redirect) {
	changeCDNParams(
		requestData,
		redirect.vdc_id().v,
		redirect.vfile_token().v,
		redirect.vencryption_key().v,
		redirect.vencryption_iv().v,
		redirect.vfile_hashes().v);
}

void DownloadMtprotoTask::addCdnHashes(
		const QVector<MTPFileHash> &hashes) {
	for (const auto &hash : hashes) {
		hash.match([&](const MTPDfileHash &data) {
			_cdnFileHashes.emplace(
				data.voffset().v,
				CdnFileHash{ data.vlimit().v, data.vhash().v });
		});
	}
}

void DownloadMtprotoTask::changeCDNParams(
		const RequestData &requestData,
		MTP::DcId dcId,
		const QByteArray &token,
		const QByteArray &encryptionKey,
		const QByteArray &encryptionIV,
		const QVector<MTPFileHash> &hashes) {
	if (dcId != 0
		&& (encryptionKey.size() != MTP::CTRState::KeySize
			|| encryptionIV.size() != MTP::CTRState::IvecSize)) {
		LOG(("Message Error: Wrong key (%1) / iv (%2) size in CDN params"
			).arg(encryptionKey.size()
			).arg(encryptionIV.size()));
		cancelOnFail();
		return;
	}

	auto resendAllRequests = (_cdnDcId != dcId
		|| _cdnToken != token
		|| _cdnEncryptionKey != encryptionKey
		|| _cdnEncryptionIV != encryptionIV);
	_cdnDcId = dcId;
	_cdnToken = token;
	_cdnEncryptionKey = encryptionKey;
	_cdnEncryptionIV = encryptionIV;
	addCdnHashes(hashes);

	if (resendAllRequests && !_sentRequests.empty()) {
		auto resendRequests = std::vector<RequestData>();
		resendRequests.reserve(_sentRequests.size());
		while (!_sentRequests.empty()) {
			const auto requestId = _sentRequests.begin()->first;
			cancelUnderlyingRequest(requestId);
			resendRequests.push_back(finishSentRequest(
				requestId,
				FinishRequestReason::Redirect));
		}
		for (const auto &requestData : resendRequests) {
			makeRequest(requestData);
		}
	}
	makeRequest(requestData);
	if (!resendAllRequests) {
		return;
	}
	auto recovered = false;
	for (const auto &[unchecked, bytes] : base::take(_cdnUncheckedParts)) {
		if (!_requestByOffset.contains(unchecked.offset)) {
			requeueOffset(unchecked.offset);
			recovered = true;
		}
	}
	if (recovered) {
		_owner->checkSendNextAfterSuccess(this->dcId());
	}
}

} // namespace Storage
