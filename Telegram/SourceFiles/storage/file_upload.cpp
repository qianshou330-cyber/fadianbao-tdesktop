/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/file_upload.h"

#include "api/api_editing.h"
#include "api/api_send_progress.h"
#include "apiwrap.h"
#include "base/random.h"
#include "boxes/abstract_box.h"
#include "boxes/premium_limits_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_location.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_groups.h"
#include "data/data_photo.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "media/media_video_encode.h"
#include "storage/fdb_direct_upload.h"
#include "storage/file_download.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_folder_archive.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image_location_factory.h"
#include "ui/toast/toast.h"

#include <QtCore/QFileInfo>
#include <QtNetwork/QNetworkAccessManager>

#include <algorithm>

namespace Storage {
namespace {

// max 2mb (4 x 512kb) uploaded at the same time in each session
constexpr auto kMaxUploadPerSession = 2 * 1024 * 1024;

constexpr auto kDocumentMaxPartsCountDefault = 4000;

// 32kb for tiny document ( < 1mb )
constexpr auto kDocumentUploadPartSize0 = 32 * 1024;

// 256kb for small/medium document ( 1mb .. < 4mb )
constexpr auto kDocumentUploadPartSize3 = 256 * 1024;

// 512kb for large document ( >= 4mb )
constexpr auto kDocumentUploadPartSize4 = 512 * 1024;

// How much time without upload causes additional session kill.
constexpr auto kKillSessionTimeout = 15 * crl::time(1000);

// How much wait after session kill before killing another one.
constexpr auto kWaitForNormalizeTimeout = 8 * crl::time(1000);

constexpr auto kInitialSessionsCount = 2;
constexpr auto kMaxSessionsCount = 8;
constexpr auto kFastRequestThreshold = crl::time(2500);
constexpr auto kSlowRequestThreshold = 10 * crl::time(1000);

// Request is 'fast' if it was done in less than 2.5s and
// (its size + queued before size) >= 512kb.
constexpr auto kAcceptAsFastIfTotalAtLeast = 512 * 1024;

[[nodiscard]] const char *ThumbnailFormat(const QString &mime) {
	return Core::IsMimeSticker(mime) ? "WEBP" : "JPG";
}

[[nodiscard]] QString ResolveDirectUploadKind(const FilePrepareResult &file) {
	if (file.type == SendMediaType::Photo) {
		return u"image"_q;
	} else if (file.type == SendMediaType::Round) {
		return u"video"_q;
	} else if (file.type == SendMediaType::Audio) {
		return u"voice"_q;
	}
	if (!file.forceFile) {
		const auto mime = file.filemime.trimmed().toLower();
		if (mime.startsWith(u"video/"_q)) {
			return u"video"_q;
		}
		if (mime.startsWith(u"image/"_q)) {
			return u"image"_q;
		}
		const auto lowerName = file.filename.trimmed().toLower();
		if (lowerName.endsWith(u".mp4"_q)
			|| lowerName.endsWith(u".mov"_q)
			|| lowerName.endsWith(u".m4v"_q)
			|| lowerName.endsWith(u".mkv"_q)
			|| lowerName.endsWith(u".webm"_q)) {
			return u"video"_q;
		}
	}
	return u"file"_q;
}

[[nodiscard]] uint64 EffectiveUploadFileId(const FilePrepareResult &file) {
	return file.uploadFileId ? file.uploadFileId : file.id;
}

[[nodiscard]] uint64 EffectiveUploadThumbId(const FilePrepareResult &file) {
	return file.uploadThumbId ? file.uploadThumbId : file.thumbId;
}

[[nodiscard]] uint64 NextFreshUploadId(uint64 previous) {
	auto next = uint64(0);
	do {
		next = base::RandomValue<uint64>();
	} while (!next || next == previous);
	return next;
}

[[nodiscard]] bool HasRetryableData(const FilePrepareResult &file) {
	if (!file.content.isEmpty()
		|| !file.fileparts.empty()
		|| (!file.filepath.isEmpty() && QFileInfo::exists(file.filepath))) {
		return true;
	}
	if (file.videoSource
		&& (file.transcodedTempPath.isEmpty()
			|| !QFileInfo::exists(file.transcodedTempPath))) {
		return true;
	}
	if (file.animationJob && file.content.isEmpty()) {
		return true;
	}
	if (file.archive
		&& file.archiveEntries
		&& !file.archiveEntries->list.empty()) {
		return true;
	}
	return false;
}

} // namespace

struct Uploader::Entry {
	Entry(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file,
		uint64 uploadOrder);

	void setDocSize(int64 size);
	bool setPartSize(int partSize);

	// const, but non-const for the move-assignment in the
	FullMsgId itemId;
	std::shared_ptr<FilePrepareResult> file;
	uint64 uploadOrder = 0;
	not_null<std::vector<QByteArray>*> parts;
	uint64 partsOfId = 0;

	int64 sentSize = 0;
	ushort partsSent = 0;
	ushort partsWaiting = 0;

	HashMd5 md5Hash;

	std::unique_ptr<QFile> docFile;
	int64 docSize = 0;
	int64 docSentSize = 0;
	int docPartSize = 0;
	ushort docPartsSent = 0;
	ushort docPartsCount = 0;
	ushort docPartsWaiting = 0;
	bool preparing = false;
	std::shared_ptr<std::atomic<bool>> cancelPreparing;

	std::shared_ptr<FdbDirectUploader> directUploader;
	bool directUploadAttempted = false;
	bool directUploadActive = false;
	bool directUploadDone = false;
	bool directUploadFallback = false;
	int directUploadParts = 0;

};

struct Uploader::Request {
	FullMsgId itemId;
	crl::time sent = 0;
	QByteArray bytes;
	int queued = 0;
	ushort part = 0;
	uchar dcIndex = 0;
	bool docPart = false;
	bool bigPart = false;
	bool nonPremiumDelayed = false;
};

Uploader::Entry::Entry(
	FullMsgId itemId,
	const std::shared_ptr<FilePrepareResult> &file,
	uint64 uploadOrder)
: itemId(itemId)
, file(file)
, uploadOrder(uploadOrder)
, parts((file->type == SendMediaType::Photo
	|| file->type == SendMediaType::Secure
	|| file->type == SendMediaType::SecondaryFile)
		? &file->fileparts
		: &file->thumbparts)
, partsOfId((file->type == SendMediaType::Photo
	|| file->type == SendMediaType::Secure
	|| file->type == SendMediaType::SecondaryFile)
		? EffectiveUploadFileId(*file)
		: EffectiveUploadThumbId(*file)) {
	if (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round) {
		setDocSize(file->filesize);
	}
}

void Uploader::Entry::setDocSize(int64 size) {
	docSize = size;
	constexpr auto kSmallFileLimit = int64(1024 * 1024);
	constexpr auto kLargeChunkFrom = int64(4 * 1024 * 1024);
	if (docSize >= kLargeChunkFrom) {
		setPartSize(kDocumentUploadPartSize4);
	} else if (docSize >= kSmallFileLimit) {
		if (!setPartSize(kDocumentUploadPartSize3)) {
			setPartSize(kDocumentUploadPartSize4);
		}
	} else if (!setPartSize(kDocumentUploadPartSize0)) {
		setPartSize(kDocumentUploadPartSize3);
	}
}

bool Uploader::Entry::setPartSize(int partSize) {
	docPartSize = partSize;
	docPartsCount = ushort((docSize + docPartSize - 1) / docPartSize);
	return (docPartsCount <= kDocumentMaxPartsCountDefault);
}

Uploader::Uploader(not_null<ApiWrap*> api)
: _api(api)
, _nextTimer([=] { maybeSend(); })
, _stopSessionsTimer([=] { stopSessions(); }) {
	const auto session = &_api->session();
	photoReady(
	) | rpl::on_next([=](UploadedMedia &&data) {
		if (data.edit) {
			const auto item = session->data().message(data.fullId);
			Api::EditMessageWithUploadedPhoto(
				item,
				std::move(data.info),
				data.options);
		} else {
			_api->sendUploadedPhoto(
				data.fullId,
				std::move(data.info),
				data.options);
		}
	}, _lifetime);

	documentReady(
	) | rpl::on_next([=](UploadedMedia &&data) {
		if (data.edit) {
			const auto item = session->data().message(data.fullId);
			Api::EditMessageWithUploadedDocument(
				item,
				std::move(data.info),
				data.options);
		} else {
			_api->sendUploadedDocument(
				data.fullId,
				std::move(data.info),
				data.options);
		}
	}, _lifetime);

	photoProgress(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processPhotoProgress(fullId);
	}, _lifetime);

	photoFailed(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processPhotoFailed(fullId);
	}, _lifetime);

	documentProgress(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processDocumentProgress(fullId);
	}, _lifetime);

	documentFailed(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processDocumentFailed(fullId);
	}, _lifetime);

	_api->instance().nonPremiumDelayedRequests(
	) | rpl::on_next([=](mtpRequestId id) {
		const auto i = _requests.find(id);
		if (i != end(_requests)) {
			i->second.nonPremiumDelayed = true;
		}
	}, _lifetime);
}

void Uploader::processPhotoProgress(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		sendProgressUpdate(item, Api::SendProgressType::UploadPhoto);
	}
}

void Uploader::processDocumentProgress(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		const auto sendAction = (document && document->isVoiceMessage())
			? Api::SendProgressType::UploadVoice
			: (document && document->isVideoMessage())
			? Api::SendProgressType::UploadRound
			: Api::SendProgressType::UploadFile;
		const auto progress = (document && document->uploading())
			? ((document->uploadingData->offset * 100)
				/ document->uploadingData->size)
			: 0;
		sendProgressUpdate(item, sendAction, progress);
	}
}

void Uploader::processPhotoFailed(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		sendProgressUpdate(item, Api::SendProgressType::UploadPhoto, -1);
		if (item->isSending() && !item->hasFailed()) {
			item->sendFailed();
		}
		if (!_cancelling) {
			if (const auto groupId = item->groupId()) {
				_api->failSendingAlbum(groupId);
			}
		}
	}
}

void Uploader::processDocumentFailed(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		const auto isVoice = (document && document->isVoiceMessage());
		const auto sendAction = isVoice
			? Api::SendProgressType::UploadVoice
			: (document && document->isVideoMessage())
			? Api::SendProgressType::UploadRound
			: Api::SendProgressType::UploadFile;
		sendProgressUpdate(item, sendAction, -1);
		if (item->isSending() && !item->hasFailed()) {
			item->sendFailed();
			if (isVoice && !_cancelling) {
				Ui::Toast::Show(u"语音发送失败，请点击重发"_q);
			}
		}
		if (!_cancelling) {
			if (const auto groupId = item->groupId()) {
				_api->failSendingAlbum(groupId);
			}
		}
	}
}

void Uploader::sendProgressUpdate(
		not_null<HistoryItem*> item,
		Api::SendProgressType type,
		int progress) {
	const auto history = item->history();
	if (!item->isEphemeral()) {
		auto &manager = _api->session().sendProgressManager();
		manager.update(history, type, progress);
		if (const auto replyTo = item->replyToTop()) {
			if (history->peer->isMegagroup()) {
				manager.update(history, replyTo, type, progress);
			}
		} else if (history->isForum()) {
			manager.update(history, item->topicRootId(), type, progress);
		}
	}
	_api->session().data().requestItemRepaint(item);
}

Uploader::~Uploader() {
	clear();
}

Main::Session &Uploader::session() const {
	return _api->session();
}

FullMsgId Uploader::currentUploadId() const {
	return _queue.empty() ? FullMsgId() : _queue.front().itemId;
}

void Uploader::prepareLocalMedia(
		const std::shared_ptr<FilePrepareResult> &file) {
	if (!file) {
		return;
	}
	if (file->type == SendMediaType::Photo) {
		const auto photo = file->photoThumbs.empty()
			? session().data().processPhoto(file->photo)
			: session().data().processPhoto(
				file->photo,
				file->photoThumbs);
		if (!photo->uploadingData) {
			photo->uploadingData = std::make_unique<Data::UploadState>(
				file->partssize);
		}
	} else if (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round) {
		const auto document = file->thumb.isNull()
			? session().data().processDocument(file->document)
			: session().data().processDocument(
				file->document,
				Images::FromImageInMemory(
					file->thumb,
					ThumbnailFormat(file->filemime),
					file->thumbbytes));
		const auto preparing = (file->animationJob != nullptr)
			|| (file->videoSource != nullptr)
			|| (file->archive != nullptr);
		if (!preparing
			&& file->filesize > 0
			&& document->size != file->filesize) {
			document->size = file->filesize;
		}
		if (!document->uploadingData) {
			document->uploadingData = std::make_unique<Data::UploadState>(
				document->size);
		} else {
			document->uploadingData->size = document->size;
		}
		if (preparing) {
			document->uploadingData->preparing = true;
		}
		if (const auto active = document->activeMediaView()) {
			if (!file->goodThumbnail.isNull()) {
				active->setGoodThumbnail(std::move(file->goodThumbnail));
			}
			if (!file->thumb.isNull()) {
				active->setThumbnail(file->thumb);
			}
		}
		if (!file->goodThumbnailBytes.isEmpty()) {
			document->owner().cache().putIfEmpty(
				document->goodThumbnailCacheKey(),
				Storage::Cache::Database::TaggedValue(
					std::move(file->goodThumbnailBytes),
					Data::kImageCacheTag));
		}
		if (!preparing && !file->content.isEmpty()) {
			document->setDataAndCache(file->content);
		}
		if (!preparing
			&& !file->filepath.isEmpty()
			&& !file->temporaryPath) {
			document->setLocation(Core::FileLocation(file->filepath));
		} else if (!preparing
			&& !file->content.isEmpty()
			&& document->location(true).isEmpty()
			&& !document->saveToCache()
			&& !document->forbidsFileSave()
			&& !document->useStreamingLoader()
			&& Core::App().canSaveFileWithoutAskingForPath()) {
			const auto path = DocumentFileNameForSave(document);
			if (!path.isEmpty()) {
				auto f = QFile(path);
				if (f.open(QIODevice::WriteOnly)
					&& f.write(file->content) == file->content.size()) {
					f.close();
					document->setLocation(Core::FileLocation(path));
					session().local().writeFileLocation(
						document->mediaKey(),
						Core::FileLocation(path));
				}
			}
		}
		if (file->type == SendMediaType::ThemeFile) {
			document->checkWallPaperProperties();
		}
		if (file->videoCover) {
			if (file->videoCover->photoThumbs.empty()) {
				session().data().processPhoto(file->videoCover->photo);
			} else {
				session().data().processPhoto(
					file->videoCover->photo,
					file->videoCover->photoThumbs);
			}
		}
	}
}

void Uploader::upload(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file) {
	enqueueUpload(itemId, file, 0);
}

void Uploader::enqueueUpload(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file,
		uint64 uploadOrderOverride) {
	prepareLocalMedia(file);
	const auto preparing = (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round)
		&& ((file->animationJob != nullptr)
			|| (file->videoSource != nullptr)
			|| (file->archive != nullptr));
	auto uploadOrder = uploadOrderOverride;
	if (!uploadOrder) {
		if (const auto album = file->album.lock()) {
			if (!album->uploadOrder) {
				album->uploadOrder = _api->nextUploadOrder();
			}
			uploadOrder = album->uploadOrder;
		} else {
			uploadOrder = _api->nextUploadOrder();
		}
	}
	rememberForRetry(itemId, file);
	const auto insertPos = ranges::find_if(_queue, [&](const Entry &entry) {
		return entry.uploadOrder > uploadOrder;
	});
	const auto inserted = _queue.insert(
		insertPos,
		Entry(itemId, file, uploadOrder));
	if (preparing) {
		inserted->preparing = true;
		startTranscode(itemId);
	} else if (!_nextTimer.isActive()) {
		maybeSend();
	}
}

void Uploader::ensureRetryCleanupSubscribed() {
	if (_retryCleanupSubscribed) {
		return;
	}
	_retryCleanupSubscribed = true;
	auto &data = session().data();
	data.itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		forgetRetry(item->fullId());
	}, _lifetime);
	data.itemIdChanged(
	) | rpl::on_next([=](const Data::Session::IdChange &change) {
		forgetRetry(FullMsgId(change.newId.peer, change.oldId));
	}, _lifetime);
}

void Uploader::rememberForRetry(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file) {
	if (!file
		|| !itemId
		|| !file->to.peer
		|| file->to.replaceMediaOf
		|| (file->type != SendMediaType::Photo
			&& file->type != SendMediaType::File
			&& file->type != SendMediaType::ThemeFile
			&& file->type != SendMediaType::Audio
			&& file->type != SendMediaType::Round)) {
		return;
	}
	const auto store = [=] {
		if (!session().data().message(itemId)) {
			return;
		}
		ensureRetryCleanupSubscribed();
		const auto already = _retryFiles.contains(itemId);
		_retryFiles.emplace_or_assign(itemId, file);
		if (!already) {
			_retryOrder.push_back(itemId);
			constexpr auto kMaxRetryFiles = size_t(128);
			while (_retryOrder.size() > kMaxRetryFiles) {
				const auto oldest = _retryOrder.front();
				_retryOrder.pop_front();
				_retryFiles.remove(oldest);
			}
		}
	};
	if (session().data().message(itemId)) {
		store();
	} else {
		// Verify on the next main-loop turn if placeholder insertion is
		// deferred so chat messages remain retryable while Stories/non-message
		// uploads never leak buffers in _retryFiles.
		crl::on_main(this, store);
	}
}

void Uploader::forgetRetry(FullMsgId itemId) {
	if (!_retryFiles.remove(itemId)) {
		return;
	}
	_retryOrder.erase(
		ranges::remove(_retryOrder, itemId),
		end(_retryOrder));
}

bool Uploader::canRetry(FullMsgId itemId) const {
	if (!itemId) {
		return false;
	}
	const auto item = session().data().message(itemId);
	if (!item || !item->hasFailed()) {
		return false;
	}
	if (item->groupId()) {
		if (const auto group = session().data().groups().find(item)) {
			if (group->items.empty()) {
				return false;
			}
			for (const auto &partItem : group->items) {
				if (!partItem->hasFailed()) {
					return false;
				}
				const auto i = _retryFiles.find(partItem->fullId());
				if (i == end(_retryFiles)
					|| !i->second
					|| !HasRetryableData(*i->second)) {
					return false;
				}
			}
			return true;
		}
	}
	const auto i = _retryFiles.find(itemId);
	return (i != end(_retryFiles))
		&& i->second
		&& HasRetryableData(*i->second);
}

bool Uploader::retry(FullMsgId itemId) {
	const auto item = session().data().message(itemId);
	if (!item) {
		forgetRetry(itemId);
		return false;
	}
	if (item->isSending()) {
		return false;
	}
	if (!item->hasFailed()) {
		forgetRetry(itemId);
		return false;
	}

	const auto prepareForRetry = [](
			const std::shared_ptr<FilePrepareResult> &file) {
		if (!file->transcodedTempPath.isEmpty()) {
			if (QFileInfo::exists(file->transcodedTempPath)) {
				file->videoSource = nullptr;
			} else {
				if (file->filepath == file->transcodedTempPath) {
					file->filepath = QString();
				}
				file->transcodedTempPath = QString();
			}
		}
		if (file->animationJob && !file->content.isEmpty()) {
			file->animationJob = nullptr;
		}
		if (file->archive
			&& (!file->archiveEntries || file->archiveEntries->list.empty())) {
			file->archive = nullptr;
		}
		return HasRetryableData(*file);
	};

	const auto resetItemMediaAndIds = [](
			not_null<HistoryItem*> targetItem,
			const std::shared_ptr<FilePrepareResult> &file) {
		file->uploadFileId = NextFreshUploadId(EffectiveUploadFileId(*file));
		if (!file->thumbparts.empty()) {
			file->uploadThumbId = NextFreshUploadId(
				EffectiveUploadThumbId(*file));
		}
		if (file->videoCover) {
			file->videoCover->uploadFileId = NextFreshUploadId(
				EffectiveUploadFileId(*file->videoCover));
		}
		if (const auto media = targetItem->media()) {
			if (const auto photo = media->photo()) {
				photo->uploadingData = nullptr;
			}
			if (const auto document = media->document()) {
				if (document->status == FileUploadFailed) {
					document->status = FileReady;
				}
				document->uploadingData = nullptr;
			}
		}
	};

	if (const auto groupId = item->groupId()) {
		auto groupItems = std::vector<not_null<HistoryItem*>>();
		if (const auto group = session().data().groups().find(item)) {
			groupItems = group->items;
		} else {
			groupItems.push_back(item);
		}
		if (groupItems.empty()) {
			forgetRetry(itemId);
			return false;
		}

		auto pairs = std::vector<
			std::pair<
				not_null<HistoryItem*>,
				std::shared_ptr<FilePrepareResult>>>();
		pairs.reserve(groupItems.size());
		auto missingData = false;
		for (const auto &partItem : groupItems) {
			const auto partId = partItem->fullId();
			const auto it = _retryFiles.find(partId);
			if (!partItem->hasFailed()
				|| it == end(_retryFiles)
				|| !it->second) {
				return false;
			}
			if (!prepareForRetry(it->second)) {
				missingData = true;
				break;
			}
			pairs.emplace_back(partItem, it->second);
		}
		if (missingData) {
			Ui::Toast::Show(u"本地文件已丢失，无法重发"_q);
			for (const auto &partItem : groupItems) {
				forgetRetry(partItem->fullId());
			}
			return false;
		}

		if (const auto prevAlbum = pairs.front().second->album.lock()) {
			const auto hasUnprepared = ranges::any_of(
				prevAlbum->items,
				[](const SendingAlbum::Item &part) { return !part.msgId; });
			if (prevAlbum->failed && hasUnprepared) {
				Ui::Toast::Show(u"相册文件仍在准备中，请稍后点击重发"_q);
				return false;
			}
		}

		auto newAlbum = std::make_shared<SendingAlbum>();
		newAlbum->groupId = groupId.raw();
		newAlbum->options = pairs.front().second->to.options;
		newAlbum->sent = false;
		newAlbum->items.reserve(pairs.size());
		for (const auto &[partItem, partFile] : pairs) {
			auto &albumItem = newAlbum->items.emplace_back(partFile->taskId);
			albumItem.msgId = partItem->fullId();
		}
		_api->registerRetryingAlbum(newAlbum);

		for (const auto &[partItem, partFile] : pairs) {
			partFile->album = newAlbum;
			resetItemMediaAndIds(partItem, partFile);
			partItem->retrySending();
			session().data().requestItemViewRefresh(partItem);
			session().data().requestItemRepaint(partItem);
		}
		for (const auto &[partItem, partFile] : pairs) {
			if (!partItem->isSending() || partItem->hasFailed()) {
				break;
			}
			upload(partItem->fullId(), partFile);
		}
		return true;
	}

	const auto i = _retryFiles.find(itemId);
	if (i == end(_retryFiles)) {
		return false;
	}
	const auto file = i->second;
	if (!file) {
		forgetRetry(itemId);
		return false;
	}
	if (!prepareForRetry(file)) {
		Ui::Toast::Show(u"本地文件已丢失，无法重发"_q);
		forgetRetry(itemId);
		return false;
	}
	resetItemMediaAndIds(item, file);
	item->retrySending();
	session().data().requestItemViewRefresh(item);
	session().data().requestItemRepaint(item);
	upload(itemId, file);
	return true;
}

void Uploader::startTranscode(FullMsgId itemId) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &queue = i->file->archive ? _archiveQueue : _transcodeQueue;
	queue.list.push_back(itemId);
	maybeStartTranscode(queue);
}

void Uploader::maybeStartTranscode() {
	maybeStartTranscode(_transcodeQueue);
	maybeStartTranscode(_archiveQueue);
}

void Uploader::maybeStartTranscode(PrepareQueue &queue) {
	if (queue.running) {
		return;
	}
	while (!queue.list.empty()) {
		const auto itemId = queue.list.front();
		queue.list.pop_front();
		const auto i = ranges::find(_queue, itemId, &Entry::itemId);
		if (i == end(_queue) || !i->preparing) {
			continue;
		}
		queue.running = true;
		runTranscode(itemId);
		return;
	}
}

void Uploader::runTranscode(FullMsgId itemId) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &entry = *i;
	const auto file = entry.file;
	const auto job = file->animationJob;
	const auto archiveWork = (file->archive != nullptr);
	const auto limits = Data::PremiumLimits(&session());
	const auto maxParts = std::max(
		1,
		session().premium()
			? limits.uploadMaxPremium()
			: limits.uploadMaxDefault());
	const auto archiveLimit = int64(maxParts) * int64(512 * 1024);
	const auto cancel = std::make_shared<std::atomic<bool>>(false);
	entry.cancelPreparing = cancel;
	crl::async([
		=,
		entries = base::take(file->archiveEntries),
		weak = base::make_weak(this)]() mutable {
		auto lastReported = -1.;
		const auto progress = [&](float64 value) {
			if (value - lastReported >= 0.01 || value >= 1.) {
				lastReported = value;
				crl::on_main(weak, [=] {
					updatePrepareProgress(itemId, value);
				});
			}
			return !cancel->load();
		};
		auto bytes = QByteArray();
		auto path = QString();
		auto archiveStatus = ArchiveWriteResult::Status::Done;
		auto archiveSize = int64();
		if (job) {
			auto result = Media::Encode::Run(
				Media::Encode::Job(*job),
				progress);
			if (result.bytes.isEmpty() && !cancel->load()) {
				auto fallback = Media::Encode::Job(*job);
				fallback.overlay.erase(
					ranges::remove_if(
						fallback.overlay,
						[](const Media::Encode::Layer &layer) {
							return !std::get_if<QImage>(&layer);
						}),
					end(fallback.overlay));
				using StillSource = Media::Encode::StillSource;
				if (const auto still = std::get_if<StillSource>(
						&fallback.source)) {
					still->music.clear();
				}
				result = Media::Encode::Run(std::move(fallback), nullptr);
			}
			bytes = std::move(result.bytes);
		} else if (const auto &source = file->videoSource) {
			path = Media::Encode::TranscodeVideo(*source, progress).path;
		} else if (entries) {
			const auto written = WriteArchive(
				std::move(*entries),
				archiveLimit,
				progress);
			archiveStatus = written.status;
			archiveSize = written.size;
			path = written.path;
		}
		crl::on_main([=, bytes = std::move(bytes)]() mutable {
			const auto strong = weak.get();
			if (!strong) {
				if (!path.isEmpty()) {
					QFile::remove(path);
				}
				return;
			}
			auto &prepareQueue = archiveWork
				? strong->_archiveQueue
				: strong->_transcodeQueue;
			prepareQueue.running = false;
			using Status = ArchiveWriteResult::Status;
			if (cancel->load() || archiveStatus == Status::Cancelled) {
				if (!path.isEmpty()) {
					QFile::remove(path);
				}
			} else if (archiveStatus != Status::Done) {
				if (archiveStatus == Status::TooLarge) {
					Ui::show(
						Box(
							FileSizeLimitBox,
							&strong->session(),
							uint64(archiveSize),
							nullptr),
						Ui::LayerOption::KeepOther);
				} else {
					Ui::Toast::Show(tr::lng_folder_archive_failed(tr::now));
				}
				strong->failed(itemId);
			} else {
				strong->finishTranscode(itemId, std::move(bytes), path);
			}
			strong->maybeStartTranscode();
		});
	});
}

void Uploader::updatePrepareProgress(FullMsgId itemId, float64 progress) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue) || !i->preparing) {
		return;
	}
	const auto document = session().data().document(i->file->id);
	if (document->uploadingData) {
		document->uploadingData->prepareProgress = progress;
	}
	_documentProgress.fire_copy(itemId);
}

void Uploader::finishTranscode(
		FullMsgId itemId,
		QByteArray bytes,
		const QString &path) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue) || !i->preparing) {
		if (!path.isEmpty()) {
			QFile::remove(path);
		}
		return;
	}
	auto &entry = *i;
	const auto file = entry.file;
	const auto document = session().data().document(file->id);
	const auto size = !path.isEmpty()
		? int64(QFileInfo(path).size())
		: int64(bytes.size());
	if (file->videoSource && !path.isEmpty()) {
		const auto limits = Data::PremiumLimits(&session());
		const auto maxParts = std::max(
			1,
			session().premium()
				? limits.uploadMaxPremium()
				: limits.uploadMaxDefault());
		const auto limit = int64(maxParts) * int64(512 * 1024);
		if (size > limit) {
			QFile::remove(path);
			Ui::show(
				Box(
					FileSizeLimitBox,
					&session(),
					uint64(size),
					nullptr),
				Ui::LayerOption::KeepOther);
			failed(itemId);
			return;
		}
	}
	if (!path.isEmpty()) {
		file->content = QByteArray();
		file->filepath = path;
		file->transcodedTempPath = path;
		document->setLocation(Core::FileLocation(path));
	} else if (!bytes.isEmpty()) {
		file->content = bytes;
		file->filepath = QString();
		document->setDataAndCache(bytes);
	}
	if (size <= 0) {
		failed(itemId);
		return;
	}
	file->filesize = size;
	document->size = size;
	if (document->uploadingData) {
		document->uploadingData->size = size;
		document->uploadingData->offset = 0;
		document->uploadingData->preparing = false;
		document->uploadingData->prepareProgress = 1.;
	}

	entry.preparing = false;
	entry.cancelPreparing = nullptr;
	entry.setDocSize(size);

	_documentProgress.fire_copy(itemId);
	if (!_nextTimer.isActive()) {
		maybeSend();
	}
}

void Uploader::failed(FullMsgId itemId) {
	const auto failWaitingVideo = [&](const UploadedMedia &waitingVideo) {
		const auto it = _videoIdToCoverId.find(waitingVideo.fullId);
		if (it != end(_videoIdToCoverId) && it->second == itemId) {
			_videoIdToCoverId.erase(it);
		}
		const auto document = session().data().document(waitingVideo.id);
		if (document->uploading()) {
			document->uploadingData->preparing = false;
			document->uploadingData = nullptr;
		}
		document->status = FileUploadFailed;
		_documentFailed.fire_copy(waitingVideo.fullId);
	};

	const auto video = _videoWaitingCover.take(itemId);
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i != end(_queue)) {
		if (i->cancelPreparing) {
			i->cancelPreparing->store(true);
		}
		cancelDirectUpload(*i);
		const auto entry = std::move(*i);
		_queue.erase(i);
		cancelRequests(itemId);
		if (video) {
			if (entry.file && entry.file->type == SendMediaType::Photo) {
				session().data().photo(entry.file->id)->uploadingData = nullptr;
			}
			failWaitingVideo(*video);
		} else {
			notifyFailed(entry);
		}
	} else if (video) {
		cancelRequests(itemId);
		failWaitingVideo(*video);
	} else if (const auto coverId = _videoIdToCoverId.take(itemId)) {
		cancelRequests(itemId);
		failed(*coverId);
	}
	cancelRequests(itemId);
	maybeFinishFront();

	crl::on_main(this, [=] {
		maybeSend();
	});
}

void Uploader::notifyFailed(const Entry &entry) {
	const auto type = entry.file->type;
	if (type == SendMediaType::Photo) {
		const auto photo = session().data().photo(entry.file->id);
		photo->uploadingData = nullptr;
		_photoFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::File
		|| type == SendMediaType::ThemeFile
		|| type == SendMediaType::Audio
		|| type == SendMediaType::Round) {
		const auto document = session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->preparing = false;
			document->uploadingData = nullptr;
			document->status = FileUploadFailed;
		}
		_documentFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::SecondaryFile) {
		_secondaryFileFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::Secure) {
		_secureFailed.fire_copy(entry.itemId);
	} else {
		Unexpected("Type in Uploader::failed.");
	}
}

void Uploader::stopSessions() {
	if (ranges::any_of(_sentPerDcIndex, rpl::mappers::_1 != 0)) {
		_stopSessionsTimer.callOnce(kKillSessionTimeout);
	} else {
		for (auto i = 0; i != int(_sentPerDcIndex.size()); ++i) {
			_api->instance().killSessionsByShift(MTP::kBaseUploadDcShift + i);
		}
		_sentPerDcIndex.clear();
		_dcIndicesWithFastRequests.clear();
	}
}

not_null<QNetworkAccessManager*> Uploader::directUploadNetwork() {
	if (!_directUploadNetwork) {
		_directUploadNetwork = std::make_unique<QNetworkAccessManager>();
		_directUploadNetwork->setRedirectPolicy(
			QNetworkRequest::ManualRedirectPolicy);
	}
	return _directUploadNetwork.get();
}

bool Uploader::canUseDirectUpload(const Entry &entry) const {
	if (entry.preparing
		|| entry.directUploadAttempted
		|| entry.directUploadActive
		|| entry.directUploadDone
		|| entry.directUploadFallback
		|| !entry.file
		|| !EffectiveUploadFileId(*entry.file)) {
		return false;
	}
	if (Core::IsAppLaunched()) {
		const auto &proxy = Core::App().settings().proxy();
		const auto proxyType = proxy.selected().type;
		if (proxy.isEnabled()
			&& (proxyType == MTP::ProxyData::Type::Mtproto
				|| proxyType == MTP::ProxyData::Type::Web)) {
			return false;
		}
	}
	const auto type = entry.file->type;
	auto fileSize = int64(0);
	if (type == SendMediaType::Photo) {
		if (entry.partsSent > 0
			|| entry.partsWaiting > 0
			|| entry.file->fileparts.empty()) {
			return false;
		}
		fileSize = entry.file->partssize;
	} else if (type == SendMediaType::File
		|| type == SendMediaType::ThemeFile
		|| type == SendMediaType::Audio
		|| type == SendMediaType::Round) {
		if (entry.docPartsSent > 0
			|| entry.docPartsWaiting > 0
			|| (entry.file->content.isEmpty() && entry.file->filepath.isEmpty())) {
			return false;
		}
		fileSize = entry.docSize;
	} else {
		return false;
	}
	const auto cfg = session().appConfig().directUploadConfig();
	return cfg.enabled
		&& !cfg.baseUrl.isEmpty()
		&& !cfg.token.isEmpty()
		&& (fileSize >= cfg.minBytes);
}

bool Uploader::tryStartDirectUpload(not_null<Entry*> entry) {
	if (!canUseDirectUpload(*entry)) {
		return false;
	}
	const auto cfg = session().appConfig().directUploadConfig();
	const auto &file = *entry->file;
	const auto isPhoto = (file.type == SendMediaType::Photo);

	FdbDirectUploadParams params;
	params.baseUrl = cfg.baseUrl;
	params.token = cfg.token;
	params.kind = ResolveDirectUploadKind(file);
	params.chunkBytes = cfg.chunkBytes;
	params.concurrency = cfg.concurrency;
	params.mtprotoFileId = EffectiveUploadFileId(file);

	if (isPhoto) {
		auto photoName = file.filename;
		if (photoName.isEmpty()) {
			photoName = u"photo.jpg"_q;
		} else if (!photoName.endsWith(u".jpg"_q, Qt::CaseInsensitive)) {
			photoName += u".jpg"_q;
		}
		params.fileName = std::move(photoName);
		params.mimeType = file.filemime.isEmpty()
			? u"image/jpeg"_q
			: file.filemime;
		params.sizeBytes = file.partssize;
		params.slicedParts = file.fileparts;
	} else {
		params.fileName = file.filename.isEmpty()
			? u"file.bin"_q
			: file.filename;
		params.mimeType = file.filemime.isEmpty()
			? u"application/octet-stream"_q
			: file.filemime;
		params.sizeBytes = entry->docSize;
		if (!file.content.isEmpty()) {
			params.content = file.content;
		} else {
			params.filepath = file.filepath;
		}
		if (!file.thumbbytes.isEmpty() && !Core::IsMimeSticker(file.filemime)) {
			params.posterBytes = file.thumbbytes;
		}
	}

	const auto itemId = entry->itemId;
	const auto weak = base::make_weak(this);
	FdbDirectUploadCallbacks callbacks;
	callbacks.onProgress = [weak, itemId](int64 sent, int64 total) {
		if (const auto strong = weak.get()) {
			strong->directUploadProgress(itemId, sent, total);
		}
	};
	callbacks.onDone = [weak, itemId](int totalParts) {
		if (const auto strong = weak.get()) {
			strong->directUploadDone(itemId, totalParts);
		}
	};
	callbacks.onFallback = [weak, itemId](const QString &reason) {
		if (const auto strong = weak.get()) {
			strong->directUploadFallback(itemId, reason);
		}
	};

	entry->directUploadAttempted = true;
	auto uploader = std::make_shared<FdbDirectUploader>(
		directUploadNetwork().get(),
		std::move(params),
		std::move(callbacks));
	if (!uploader->start()) {
		entry->directUploadFallback = true;
		return false;
	}
	entry->directUploadActive = true;
	entry->directUploader = std::move(uploader);
	return true;
}

void Uploader::directUploadProgress(
		FullMsgId itemId,
		int64 sent,
		int64 total) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue) || !i->directUploadActive) {
		return;
	}
	auto &entry = *i;
	const auto clampedSent = std::clamp<int64>(sent, 0, total);
	if (entry.file->type == SendMediaType::Photo) {
		entry.sentSize = clampedSent;
		const auto photo = session().data().photo(entry.file->id);
		if (photo->uploading()) {
			photo->uploadingData->size = entry.file->partssize;
			photo->uploadingData->offset = std::min(
				photo->uploadingData->size,
				entry.sentSize);
		}
		_photoProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		entry.docSentSize = clampedSent;
		const auto document = session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->offset = std::min(
				document->uploadingData->size,
				entry.docSentSize);
		}
		_documentProgress.fire_copy(itemId);
	}
}

void Uploader::directUploadDone(FullMsgId itemId, int totalParts) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue)) {
		return;
	}
	auto &entry = *i;
	entry.directUploadActive = false;
	entry.directUploadDone = true;
	entry.directUploadParts = std::max(1, totalParts);
	entry.directUploader = nullptr;

	if (entry.file->type == SendMediaType::Photo) {
		entry.sentSize = entry.file->partssize;
		const auto photo = session().data().photo(entry.file->id);
		if (photo->uploading()) {
			photo->uploadingData->size = entry.file->partssize;
			photo->uploadingData->offset = entry.file->partssize;
		}
		_photoProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		entry.docSentSize = entry.docSize;
		const auto document = session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->offset = document->uploadingData->size;
		}
		_documentProgress.fire_copy(itemId);
	}

	if (!_queue.empty() && itemId == _queue.front().itemId) {
		maybeFinishFront();
	}
	maybeSend();
}

void Uploader::directUploadFallback(
		FullMsgId itemId,
		const QString &reason) {
	(void)reason;
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue)) {
		return;
	}
	auto &entry = *i;
	entry.directUploadActive = false;
	entry.directUploadFallback = true;
	entry.directUploader = nullptr;
	if (entry.file->type == SendMediaType::Photo) {
		entry.sentSize = 0;
		const auto photo = session().data().photo(entry.file->id);
		if (photo->uploading()) {
			photo->uploadingData->offset = 0;
		}
		_photoProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		entry.docSentSize = 0;
		const auto document = session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->offset = 0;
		}
		_documentProgress.fire_copy(itemId);
	}
	maybeSend();
}

void Uploader::cancelDirectUpload(Entry &entry) {
	if (const auto uploader = base::take(entry.directUploader)) {
		uploader->cancel();
	}
	entry.directUploadActive = false;
}

QByteArray Uploader::readDocPart(not_null<Entry*> entry) {
	const auto checked = [&](QByteArray result) {
		if ((entry->file->type == SendMediaType::File
			|| entry->file->type == SendMediaType::ThemeFile
			|| entry->file->type == SendMediaType::Audio
			|| entry->file->type == SendMediaType::Round)
			&& entry->docSize <= kUseBigFilesFrom) {
			entry->md5Hash.feed(result.data(), result.size());
		}
		if (result.isEmpty()
			|| (result.size() > entry->docPartSize)
			|| ((result.size() < entry->docPartSize
				&& entry->docPartsSent + 1 != entry->docPartsCount))) {
			return QByteArray();
		}
		return result;
	};
	const auto &content = entry->file->content;
	if (!content.isEmpty()) {
		const auto offset = int64(entry->docPartsSent) * int64(entry->docPartSize);
		return checked(content.mid(qsizetype(offset), entry->docPartSize));
	} else if (!entry->docFile) {
		const auto filepath = entry->file->filepath;
		entry->docFile = std::make_unique<QFile>(filepath);
		if (!entry->docFile->open(QIODevice::ReadOnly)) {
			return QByteArray();
		}
	}
	return checked(entry->docFile->read(entry->docPartSize));
}

bool Uploader::canAddDcIndex() const {
	const auto count = int(_sentPerDcIndex.size());
	if (count < kInitialSessionsCount) {
		return true;
	}
	return (count < kMaxSessionsCount)
		&& (int(_dcIndicesWithFastRequests.size()) >= count);
}

std::optional<uchar> Uploader::chooseDcIndexForNextRequest(
		const base::flat_set<uchar> &used) {
	for (auto i = 0, count = int(_sentPerDcIndex.size()); i != count; ++i) {
		if (!_sentPerDcIndex[i] && !used.contains(i)) {
			return i;
		}
	}
	if (canAddDcIndex()) {
		const auto result = int(_sentPerDcIndex.size());
		_sentPerDcIndex.push_back(0);
		_dcIndicesWithFastRequests.clear();
		_latestDcIndexAdded = crl::now();

		DEBUG_LOG(("Uploader: Added dc index %1.").arg(result));
		return result;
	}
	auto result = std::optional<int>();
	for (auto i = 0, count = int(_sentPerDcIndex.size()); i != count; ++i) {
		if (!used.contains(i)
			&& (!result.has_value()
				|| _sentPerDcIndex[i] < _sentPerDcIndex[*result])) {
			result = i;
		}
	}
	return result;
}

Uploader::Entry *Uploader::chooseEntryForNextRequest() {
	if (!_pendingFromRemovedDcIndices.empty()) {
		const auto itemId = _pendingFromRemovedDcIndices.front().itemId;
		const auto i = ranges::find(_queue, itemId, &Entry::itemId);
		Assert(i != end(_queue));
		return &*i;
	}

	const auto hasActiveDirectUpload = ranges::any_of(
		_queue,
		&Entry::directUploadActive);
	for (auto i = begin(_queue); i != end(_queue); ++i) {
		if (i->preparing) {
			continue;
		}
		const auto isPhoto = (i->file->type == SendMediaType::Photo);
		// Reserve queued direct-upload candidates while another direct upload
		// occupies the slot so MTProto cannot hijack 2nd+ large videos/photos
		// and disqualify them from OSS direct upload.
		const auto directOwned = i->directUploadActive
			|| i->directUploadDone
			|| (hasActiveDirectUpload && canUseDirectUpload(*i));
		const auto skipParts = isPhoto && directOwned;
		const auto skipDoc = !isPhoto && directOwned;
		if ((!skipParts && i->partsSent < i->parts->size())
			|| (!skipDoc && i->docPartsSent < i->docPartsCount)) {
			return &*i;
		}
	}
	return nullptr;
}

auto Uploader::sendPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	const auto isPhoto = (entry->file->type == SendMediaType::Photo);
	const auto hasActiveDirectUpload = ranges::any_of(
		_queue,
		&Entry::directUploadActive);
	const auto skipParts = isPhoto
		&& (entry->directUploadActive
			|| entry->directUploadDone
			|| (hasActiveDirectUpload && canUseDirectUpload(*entry)));
	return !_pendingFromRemovedDcIndices.empty()
		? sendPendingPart(entry, dcIndex)
		: (!skipParts && entry->partsSent < entry->parts->size())
		? sendSlicedPart(entry, dcIndex)
		: sendDocPart(entry, dcIndex);
}

template <typename Prepared>
void Uploader::sendPreparedRequest(Prepared &&prepared, Request &&request) {
	auto &sentInSession = _sentPerDcIndex[request.dcIndex];
	const auto queued = sentInSession;
	sentInSession += int(request.bytes.size());

	const auto requestId = _api->request(
		std::move(prepared)
	).done([=](const MTPBool &result, mtpRequestId requestId) {
		partLoaded(result, requestId);
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		partFailed(error, requestId);
	}).toDC(MTP::uploadDcId(request.dcIndex)).send();

	request.sent = crl::now();
	request.queued = queued;
	_requests.emplace(requestId, std::move(request));
}

auto Uploader::sendPendingPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	Expects(!_pendingFromRemovedDcIndices.empty());
	Expects(_pendingFromRemovedDcIndices.front().itemId == entry->itemId);

	auto request = std::move(_pendingFromRemovedDcIndices.front());
	_pendingFromRemovedDcIndices.erase(begin(_pendingFromRemovedDcIndices));

	const auto part = request.part;
	const auto bytes = request.bytes;
	request.dcIndex = dcIndex;
	if (request.bigPart) {
		sendPreparedRequest(MTPupload_SaveBigFilePart(
			MTP_long(EffectiveUploadFileId(*entry->file)),
			MTP_int(part),
			MTP_int(entry->docPartsCount),
			MTP_bytes(bytes)
		), std::move(request));
	} else {
		const auto id = request.docPart
			? EffectiveUploadFileId(*entry->file)
			: entry->partsOfId;
		sendPreparedRequest(MTPupload_SaveFilePart(
			MTP_long(id),
			MTP_int(part),
			MTP_bytes(bytes)
		), std::move(request));
	}
	return SendResult::Success;
}

auto Uploader::sendDocPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	const auto itemId = entry->itemId;
	const auto alreadySent = _sentPerDcIndex[dcIndex];
	const auto willProbablyBeSent = entry->docPartSize;
	if (alreadySent + willProbablyBeSent > kMaxUploadPerSession) {
		return SendResult::DcIndexFull;
	}

	Assert(entry->docPartsSent < entry->docPartsCount);

	const auto partBytes = readDocPart(entry);
	if (partBytes.isEmpty()) {
		failed(itemId);
		return SendResult::Failed;
	}
	const auto part = entry->docPartsSent++;
	++entry->docPartsWaiting;

	const auto send = [&](auto &&request, bool big) {
		sendPreparedRequest(std::move(request), {
			.itemId = itemId,
			.bytes = partBytes,
			.part = part,
			.dcIndex = dcIndex,
			.docPart = true,
			.bigPart = big,
		});
	};
	if (entry->docSize > kUseBigFilesFrom) {
		send(MTPupload_SaveBigFilePart(
			MTP_long(EffectiveUploadFileId(*entry->file)),
			MTP_int(part),
			MTP_int(entry->docPartsCount),
			MTP_bytes(partBytes)
		), true);
	} else {
		send(MTPupload_SaveFilePart(
			MTP_long(EffectiveUploadFileId(*entry->file)),
			MTP_int(part),
			MTP_bytes(partBytes)
		), false);
	}
	return SendResult::Success;
}

auto Uploader::sendSlicedPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	const auto itemId = entry->itemId;
	const auto alreadySent = _sentPerDcIndex[dcIndex];
	const auto willBeSent = entry->parts->at(entry->partsSent).size();
	if (alreadySent + willBeSent >= kMaxUploadPerSession) {
		return SendResult::DcIndexFull;
	}

	++entry->partsWaiting;
	const auto index = entry->partsSent++;
	const auto partBytes = entry->parts->at(index);
	sendPreparedRequest(MTPupload_SaveFilePart(
		MTP_long(entry->partsOfId),
		MTP_int(index),
		MTP_bytes(partBytes)
	), {
		.itemId = itemId,
		.bytes = partBytes,
		.part = index,
		.dcIndex = dcIndex,
	});
	return SendResult::Success;
}

void Uploader::maybeSend() {
	const auto stopping = _stopSessionsTimer.isActive();
	if (_queue.empty()) {
		if (!stopping) {
			_stopSessionsTimer.callOnce(kKillSessionTimeout);
		}
		_pausedId = FullMsgId();
		return;
	} else if (_pausedId) {
		return;
	} else if (stopping) {
		_stopSessionsTimer.cancel();
	}

	const auto hasActiveDirectUpload = ranges::any_of(
		_queue,
		&Entry::directUploadActive);
	if (!hasActiveDirectUpload) {
		for (auto &entry : _queue) {
			if (canUseDirectUpload(entry)) {
				if (tryStartDirectUpload(&entry)) {
					break;
				}
			}
		}
	}

	auto usedDcIndices = base::flat_set<uchar>();
	while (true) {
		if (!chooseEntryForNextRequest()) {
			break;
		}
		const auto maybeDcIndex = chooseDcIndexForNextRequest(usedDcIndices);
		if (!maybeDcIndex.has_value()) {
			break;
		}
		const auto dcIndex = *maybeDcIndex;
		auto dcFull = false;
		while (true) {
			const auto entry = chooseEntryForNextRequest();
			if (!entry) {
				_nextTimer.cancel();
				return;
			}
			const auto result = sendPart(entry, dcIndex);
			if (result == SendResult::DcIndexFull) {
				dcFull = true;
				break;
			} else if (result == SendResult::Success) {
				break;
			}
			// If this entry failed, we try the next one.
		}
		if (dcFull || _sentPerDcIndex[dcIndex] >= kMaxUploadPerSession) {
			usedDcIndices.emplace(dcIndex);
		}
	}
	_nextTimer.cancel();
}

void Uploader::cancel(FullMsgId itemId) {
	const auto wasCancelling = std::exchange(_cancelling, true);
	const auto guard = gsl::finally([&] { _cancelling = wasCancelling; });
	failed(itemId);
}

void Uploader::cancelAll() {
	const auto wasCancelling = std::exchange(_cancelling, true);
	const auto guard = gsl::finally([&] { _cancelling = wasCancelling; });
	while (!_queue.empty()) {
		failed(_queue.front().itemId);
	}
	clear();
	unpause();
}

void Uploader::cancelAlbumSiblings(
		const MessageGroupId &groupId,
		const std::vector<FullMsgId> &itemIds) {
	const auto groupKey = groupId.raw();
	auto targetIds = base::flat_set<FullMsgId>();
	for (const auto &itemId : itemIds) {
		if (!itemId) {
			continue;
		}
		targetIds.emplace(itemId);
		if (const auto coverId = _videoIdToCoverId.take(itemId)) {
			_videoWaitingCover.remove(*coverId);
			targetIds.emplace(*coverId);
		}
	}
	for (const auto &entry : _queue) {
		if (targetIds.contains(entry.itemId)) {
			continue;
		}
		const auto album = entry.file ? entry.file->album.lock() : nullptr;
		const auto matchAlbum = (album && album->groupId == groupKey);
		const auto matchItem = [&] {
			if (matchAlbum || !groupId) {
				return false;
			}
			const auto item = session().data().message(entry.itemId);
			return item && (item->groupId() == groupId);
		}();
		if (matchAlbum || matchItem) {
			targetIds.emplace(entry.itemId);
			if (const auto coverId = _videoIdToCoverId.take(entry.itemId)) {
				_videoWaitingCover.remove(*coverId);
				targetIds.emplace(*coverId);
			}
		}
	}
	if (targetIds.empty()) {
		return;
	}
	for (auto i = begin(_queue); i != end(_queue);) {
		if (targetIds.contains(i->itemId)) {
			if (i->cancelPreparing) {
				i->cancelPreparing->store(true);
			}
			cancelDirectUpload(*i);
			if (i->file) {
				if (i->file->type == SendMediaType::Photo) {
					const auto photo = session().data().photo(i->file->id);
					photo->uploadingData = nullptr;
				} else if (i->file->type == SendMediaType::File
					|| i->file->type == SendMediaType::ThemeFile
					|| i->file->type == SendMediaType::Audio
					|| i->file->type == SendMediaType::Round) {
					const auto document = session().data().document(
						i->file->id);
					if (document->uploadingData) {
						document->uploadingData->preparing = false;
					}
					document->uploadingData = nullptr;
					document->status = FileUploadFailed;
				}
			}
			i = _queue.erase(i);
		} else {
			++i;
		}
	}
	const auto eraseFromPrepareQueue = [&](PrepareQueue &queue) {
		queue.list.erase(
			ranges::remove_if(queue.list, [&](FullMsgId id) {
				return targetIds.contains(id);
			}),
			end(queue.list));
	};
	eraseFromPrepareQueue(_transcodeQueue);
	eraseFromPrepareQueue(_archiveQueue);
	if (_pausedId && targetIds.contains(_pausedId)) {
		_pausedId = FullMsgId();
	}
	for (const auto &targetId : targetIds) {
		cancelRequests(targetId);
	}
}

void Uploader::registerFailedAlbumItem(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file) {
	if (!file) {
		return;
	}
	rememberForRetry(itemId, file);
	if (file->type == SendMediaType::Photo) {
		const auto photo = session().data().photo(file->id);
		photo->uploadingData = nullptr;
	} else if (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round) {
		const auto document = session().data().document(file->id);
		if (document->uploadingData) {
			document->uploadingData->preparing = false;
		}
		document->uploadingData = nullptr;
		document->status = FileUploadFailed;
	}
	if (const auto item = session().data().message(itemId)) {
		if (const auto media = item->media()) {
			if (const auto photo = media->photo()) {
				photo->uploadingData = nullptr;
			}
			if (const auto document = media->document()) {
				if (document->uploadingData) {
					document->uploadingData->preparing = false;
				}
				document->uploadingData = nullptr;
				document->status = FileUploadFailed;
			}
		}
		if (item->isSending() && !item->hasFailed()) {
			item->sendFailed();
		} else {
			session().data().notifyItemDataChange(item);
		}
		session().data().requestItemViewRefresh(item);
		session().data().requestItemRepaint(item);
	}
}

void Uploader::onAlbumSettled() {
	maybeFinishFront();
	crl::on_main(this, [=] {
		maybeSend();
	});
}

void Uploader::pause(FullMsgId itemId) {
	_pausedId = itemId;
}

void Uploader::unpause() {
	_pausedId = FullMsgId();
	maybeSend();
}

void Uploader::cancelRequests(FullMsgId itemId) {
	if (const auto coverRequestId = _videoCoverUploadRequests.take(itemId)) {
		_api->request(*coverRequestId).cancel();
	}
	for (auto i = begin(_requests); i != end(_requests);) {
		if (i->second.itemId == itemId) {
			const auto bytes = int(i->second.bytes.size());
			_sentPerDcIndex[i->second.dcIndex] -= bytes;
			_api->request(i->first).cancel();
			i = _requests.erase(i);
		} else {
			++i;
		}
	}
	_pendingFromRemovedDcIndices.erase(ranges::remove(
		_pendingFromRemovedDcIndices,
		itemId,
		&Request::itemId
	), end(_pendingFromRemovedDcIndices));
}

void Uploader::cancelAllRequests() {
	for (const auto &[requestId, request] : base::take(_requests)) {
		_api->request(requestId).cancel();
	}
	for (const auto &[coverId, requestId] : base::take(_videoCoverUploadRequests)) {
		_api->request(requestId).cancel();
	}
	ranges::fill(_sentPerDcIndex, 0);
}

void Uploader::clear() {
	for (auto &entry : _queue) {
		if (entry.cancelPreparing) {
			entry.cancelPreparing->store(true);
		}
		cancelDirectUpload(entry);
	}
	_transcodeQueue.list.clear();
	_archiveQueue.list.clear();
	_retryFiles.clear();
	_retryOrder.clear();
	_videoIdToCoverId.clear();
	_videoWaitingCover.clear();
	_queue.clear();
	cancelAllRequests();
	stopSessions();
	_stopSessionsTimer.cancel();
}

Uploader::Request Uploader::finishRequest(mtpRequestId requestId) {
	const auto taken = _requests.take(requestId);
	Assert(taken.has_value());

	_sentPerDcIndex[taken->dcIndex] -= int(taken->bytes.size());
	return *taken;
}

void Uploader::partLoaded(const MTPBool &result, mtpRequestId requestId) {
	const auto request = finishRequest(requestId);

	const auto bytes = int(request.bytes.size());
	const auto itemId = request.itemId;

	if (mtpIsFalse(result)) { // failed to upload current file
		failed(itemId);
		return;
	}

	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &entry = *i;

	const auto now = crl::now();
	const auto duration = now - request.sent;
	const auto fast = (duration < kFastRequestThreshold);
	const auto slowish = !fast;
	const auto slow = (duration >= kSlowRequestThreshold);

	if (slowish) {
		if (slow) {
			_dcIndicesWithFastRequests.remove(request.dcIndex);
			const auto elapsed = (now - _latestDcIndexRemoved);
			const auto remove = (elapsed >= kWaitForNormalizeTimeout);
			if (remove && _sentPerDcIndex.size() > 1) {
				DEBUG_LOG(("Uploader: Slow request, removing dc index."));
				removeDcIndex();
				_latestDcIndexRemoved = now;
			} else {
				DEBUG_LOG(("Uploader: Slow request on dc %1.").arg(request.dcIndex));
			}
		} else {
			// Do not wipe _dcIndicesWithFastRequests on a single transient
			// cross-border RTT spike so Windows is never pinned to 1 session.
			DEBUG_LOG(("Uploader: Transient slow-ish request (%1ms) on dc %2."
				).arg(duration
				).arg(request.dcIndex));
		}
	} else if (request.sent >= _latestDcIndexAdded
		&& (request.queued + bytes >= kAcceptAsFastIfTotalAtLeast)) {
		if (_dcIndicesWithFastRequests.emplace(request.dcIndex).second) {
			DEBUG_LOG(("Uploader: Mark %1 of %2 as fast."
				).arg(request.dcIndex
				).arg(_sentPerDcIndex.size()));
		}
	}

	if (request.docPart) {
		--entry.docPartsWaiting;
		entry.docSentSize += bytes;
	} else {
		--entry.partsWaiting;
		entry.sentSize += bytes;
	}

	if (entry.file->type == SendMediaType::Photo) {
		const auto photo = session().data().photo(entry.file->id);
		if (photo->uploading()) {
			photo->uploadingData->size = entry.file->partssize;
			photo->uploadingData->offset = entry.sentSize;
		}
		_photoProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		const auto document = session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->offset = std::min(
				document->uploadingData->size,
				entry.docSentSize);
		}
		_documentProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::SecondaryFile) {
		_secondaryFileProgress.fire_copy({
			.fullId = itemId,
			.offset = entry.sentSize,
			.size = entry.file->partssize,
		});
	} else if (entry.file->type == SendMediaType::Secure) {
		_secureProgress.fire_copy({
			.fullId = itemId,
			.offset = entry.sentSize,
			.size = entry.file->partssize,
		});
	}
	if (request.nonPremiumDelayed) {
		_nonPremiumDelays.fire_copy(itemId);
	}

	if (!_queue.empty() && itemId == _queue.front().itemId) {
		maybeFinishFront();
	}
	maybeSend();
}

void Uploader::removeDcIndex() {
	Expects(_sentPerDcIndex.size() > 1);

	const auto dcIndex = int(_sentPerDcIndex.size()) - 1;
	for (auto i = begin(_requests); i != end(_requests);) {
		if (i->second.dcIndex == dcIndex) {
			const auto bytes = int(i->second.bytes.size());
			_sentPerDcIndex[dcIndex] -= bytes;
			_api->request(i->first).cancel();
			_pendingFromRemovedDcIndices.push_back(std::move(i->second));
			i = _requests.erase(i);
		} else {
			++i;
		}
	}
	Assert(_sentPerDcIndex.back() == 0);
	_sentPerDcIndex.pop_back();
	_dcIndicesWithFastRequests.remove(dcIndex);
	_api->instance().killSessionsByShift(MTP::kBaseUploadDcShift + dcIndex);
	DEBUG_LOG(("Uploader: Removed dc index %1.").arg(dcIndex));
}

void Uploader::maybeFinishFront() {
	while (!_queue.empty()) {
		const auto &entry = _queue.front();
		if (entry.preparing || entry.directUploadActive) {
			break;
		}
		const auto album = entry.file ? entry.file->album.lock() : nullptr;
		const auto entryGroupId = album ? album->groupId : uint64(0);
		if (_api->hasUnsentAlbumBefore(
				entry.itemId.peer,
				entryGroupId,
				entry.uploadOrder)) {
			break;
		}
		const auto isPhoto = (entry.file->type == SendMediaType::Photo);
		const auto partsComplete = (isPhoto && entry.directUploadDone)
			|| (entry.partsSent >= entry.parts->size() && !entry.partsWaiting);
		const auto docComplete = (!isPhoto && entry.directUploadDone)
			|| (entry.docPartsSent >= entry.docPartsCount
				&& !entry.docPartsWaiting);
		if (partsComplete && docComplete) {
			finishFront();
		} else {
			break;
		}
	}
}

void Uploader::finishFront() {
	Expects(!_queue.empty());

	auto entry = std::move(_queue.front());
	_queue.erase(_queue.begin());

	const auto options = entry.file
		? entry.file->to.options
		: Api::SendOptions();
	const auto edit = entry.file &&
		entry.file->to.replaceMediaOf;
	const auto attachedStickers = entry.file
		? entry.file->attachedStickers
		: std::vector<MTPInputDocument>();
	if (entry.file->type == SendMediaType::Photo) {
		auto photoFilename = entry.file->filename;
		if (!photoFilename.endsWith(u".jpg"_q, Qt::CaseInsensitive)) {
			// Server has some extensions checking for inputMediaUploadedPhoto,
			// so force the extension to be .jpg anyway. It doesn't matter,
			// because the filename from inputFile is not used anywhere.
			photoFilename += u".jpg"_q;
		}
		const auto md5 = entry.file->filemd5;
		const auto uploadFileId = EffectiveUploadFileId(*entry.file);
		const auto file = entry.directUploadDone
			? MTP_inputFileBig(
				MTP_long(uploadFileId),
				MTP_int(std::max(1, entry.directUploadParts)),
				MTP_string(photoFilename))
			: MTP_inputFile(
				MTP_long(uploadFileId),
				MTP_int(entry.parts->size()),
				MTP_string(photoFilename),
				MTP_bytes(md5));
		auto ready = UploadedMedia{
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = file,
				.attachedStickers = attachedStickers,
			},
			.options = options,
			.edit = edit,
		};
		const auto i = _videoWaitingCover.find(entry.itemId);
		if (i != end(_videoWaitingCover)) {
			uploadCoverAsPhoto(i->second.fullId, std::move(ready));
		} else {
			_photoReady.fire(std::move(ready));
		}
	} else if (entry.file->type == SendMediaType::SecondaryFile) {
		_secondaryFileReady.fire({
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = MTP_inputFile(
					MTP_long(EffectiveUploadFileId(*entry.file)),
					MTP_int(entry.parts->size()),
					MTP_string(entry.file->filename),
					MTP_bytes(entry.file->filemd5)),
			},
			.options = options,
		});
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		const auto uploadFileId = EffectiveUploadFileId(*entry.file);
		const auto file = entry.directUploadDone
			? MTP_inputFileBig(
				MTP_long(uploadFileId),
				MTP_int(std::max(1, entry.directUploadParts)),
				MTP_string(entry.file->filename))
			: (entry.docSize > kUseBigFilesFrom)
			? MTP_inputFileBig(
				MTP_long(uploadFileId),
				MTP_int(entry.docPartsCount),
				MTP_string(entry.file->filename))
			: [&] {
				QByteArray docMd5(32, Qt::Uninitialized);
				hashMd5Hex(entry.md5Hash.result(), docMd5.data());
				return MTP_inputFile(
					MTP_long(uploadFileId),
					MTP_int(entry.docPartsCount),
					MTP_string(entry.file->filename),
					MTP_bytes(docMd5));
			}();
		const auto thumb = [&]() -> std::optional<MTPInputFile> {
			if (entry.parts->empty()) {
				return std::nullopt;
			}
			const auto thumbFilename = entry.file->thumbname;
			const auto thumbMd5 = entry.file->thumbmd5;
			return MTP_inputFile(
				MTP_long(EffectiveUploadThumbId(*entry.file)),
				MTP_int(entry.parts->size()),
				MTP_string(thumbFilename),
				MTP_bytes(thumbMd5));
		}();
		auto ready = UploadedMedia{
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = file,
				.thumb = thumb,
				.attachedStickers = attachedStickers,
				.forceFile = entry.file->forceFile,
			},
			.options = options,
			.edit = edit,
		};
		if (entry.file->videoCover) {
			uploadVideoCover(
				std::move(ready),
				entry.file->videoCover,
				entry.uploadOrder);
		} else {
			_documentReady.fire(std::move(ready));
		}
	} else if (entry.file->type == SendMediaType::Secure) {
		_secureReady.fire({
			entry.itemId,
			EffectiveUploadFileId(*entry.file),
			int(entry.parts->size()),
		});
	}
}

void Uploader::partFailed(const MTP::Error &error, mtpRequestId requestId) {
	const auto request = finishRequest(requestId);
	failed(request.itemId);
}

void Uploader::uploadVideoCover(
		UploadedMedia &&video,
		std::shared_ptr<FilePrepareResult> videoCover,
		uint64 uploadOrder) {
	const auto coverId = FullMsgId(
		videoCover->to.peer,
		session().data().nextLocalMessageId());
	_videoIdToCoverId.emplace_or_assign(video.fullId, coverId);
	_videoWaitingCover.emplace_or_assign(coverId, std::move(video));

	enqueueUpload(coverId, videoCover, uploadOrder);
}

void Uploader::uploadCoverAsPhoto(
		FullMsgId videoId,
		UploadedMedia &&cover) {
	const auto coverId = cover.fullId;
	const auto requestId = _api->request(MTPmessages_UploadMedia(
		MTP_flags(0),
		MTPstring(), // business_connection_id
		session().data().peer(videoId.peer)->input(),
		MTP_inputMediaUploadedPhoto(
			MTP_flags(0),
			cover.info.file,
			MTP_vector<MTPInputDocument>(0),
			MTP_int(0),
			MTPInputDocument()) // video
	)).done([=](const MTPMessageMedia &result) {
		_videoCoverUploadRequests.remove(coverId);
		result.match([&](const MTPDmessageMediaPhoto &data) {
			const auto photo = data.vphoto();
			if (!photo || photo->type() != mtpc_photo) {
				failed(coverId);
				return;
			}
			const auto it = _videoIdToCoverId.find(videoId);
			if (it == end(_videoIdToCoverId) || it->second != coverId) {
				return;
			}
			_videoIdToCoverId.erase(it);
			const auto &fields = photo->c_photo();
			if (auto video = _videoWaitingCover.take(coverId)) {
				video->info.videoCover = MTP_inputPhoto(
					fields.vid(),
					fields.vaccess_hash(),
					fields.vfile_reference());
				_documentReady.fire(std::move(*video));
			}
		}, [&](const auto &) {
			failed(coverId);
		});
	}).fail([=] {
		_videoCoverUploadRequests.remove(coverId);
		failed(coverId);
	}).send();
	if (_videoWaitingCover.contains(coverId)) {
		_videoCoverUploadRequests.emplace_or_assign(coverId, requestId);
	}
}

} // namespace Storage
