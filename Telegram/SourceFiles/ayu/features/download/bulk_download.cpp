// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/download/bulk_download.h"

#include "apiwrap.h"
#include "ayu/features/forward/bulk_forward.h"
#include "ayu/utils/telegram_helpers.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_search_controller.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/image/image.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTextStream>

#include <array>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <thread>

namespace VgramDownload {
namespace {

constexpr auto kHistoryPageLimit = 100;
constexpr auto kLanes = 2; // files downloaded at the same time
constexpr auto kPollInterval = std::chrono::milliseconds(250);
constexpr auto kPageTimeout = std::chrono::seconds(90);
// A file may sit in Telegram's own download queue behind auto-downloads
// before its first byte arrives, so give it a generous no-progress window.
constexpr auto kStallTimeout = std::chrono::seconds(300);
constexpr auto kFileAttempts = 2;
constexpr auto kInterChatDelay = std::chrono::seconds(1);
constexpr auto kMinFreeBytes = int64(100) * 1024 * 1024;

// ============================================================
// Job logger: Desktop/vgram_bulk_download.log
// ============================================================
QMutex gLogMutex;
QFile *gLogFile = nullptr;
QTextStream *gLogStream = nullptr;

void JobLogOpen() {
	QMutexLocker lock(&gLogMutex);
	if (gLogFile) {
		return;
	}
	const auto desktop = QStandardPaths::writableLocation(
		QStandardPaths::DesktopLocation);
	gLogFile = new QFile(desktop + u"/vgram_bulk_download.log"_q);
	if (gLogFile->open(QIODevice::Append | QIODevice::Text)) {
		gLogStream = new QTextStream(gLogFile);
	} else {
		delete gLogFile;
		gLogFile = nullptr;
	}
}

void JobLog(const QString &msg) {
	QMutexLocker lock(&gLogMutex);
	if (!gLogStream) {
		return;
	}
	*gLogStream << QDateTime::currentDateTime().toString(u"HH:mm:ss"_q)
		<< ' ' << msg << '\n';
	gLogStream->flush();
}

void JobLogClose() {
	QMutexLocker lock(&gLogMutex);
	delete gLogStream;
	gLogStream = nullptr;
	if (gLogFile) {
		gLogFile->close();
		delete gLogFile;
		gLogFile = nullptr;
	}
}

// ============================================================
// One downloadable file found in the history.
// ============================================================
struct Entry {
	MsgId msgId;
	MediaType type = MediaType::Documents;
	DocumentData *document = nullptr; // session-owned, main thread only
	PhotoData *photo = nullptr; // session-owned, main thread only
	Data::FileOrigin origin;
	QString fileName; // sanitized, without folder
	int64 expectedSize = 0; // 0 = unknown
};

[[nodiscard]] QString ExtensionForMime(const QString &mime) {
	const auto patterns = Core::MimeTypeForName(mime).globPatterns();
	for (const auto &pattern : patterns) {
		if (pattern.startsWith(u"*."_q) && pattern.size() > 2) {
			return pattern.mid(1);
		}
	}
	if (mime.startsWith(u"video/"_q)) {
		return u".mp4"_q;
	} else if (mime.startsWith(u"audio/"_q)) {
		return u".ogg"_q;
	} else if (mime.startsWith(u"image/"_q)) {
		return u".jpg"_q;
	}
	return QString();
}

[[nodiscard]] QString DatePart(TimeId date) {
	return QDateTime::fromSecsSinceEpoch(date).toString(u"yyyy-MM-dd"_q);
}

[[nodiscard]] MediaType ClassifyDocument(not_null<DocumentData*> document) {
	if (document->sticker()) {
		return MediaType::Stickers;
	} else if (document->isVideoFile()
		|| document->isAnimation()
		|| document->isGifv()
		|| document->isVideoMessage()) {
		return MediaType::Videos;
	} else if (document->isVoiceMessage()
		|| document->isAudioFile()
		|| document->isSong()) {
		return MediaType::Audio;
	}
	return MediaType::Documents;
}

[[nodiscard]] QString GenericBaseName(
		MediaType type,
		not_null<DocumentData*> document) {
	switch (type) {
	case MediaType::Videos:
		return document->isVideoMessage() ? u"round"_q : u"video"_q;
	case MediaType::Audio:
		return document->isVoiceMessage() ? u"voice"_q : u"audio"_q;
	case MediaType::Stickers: return u"sticker"_q;
	default: return u"file"_q;
	}
}

// Main thread: turns a message into an Entry, or nullopt when it has no
// media of a selected type.
[[nodiscard]] std::optional<Entry> MakeEntry(
		not_null<HistoryItem*> item,
		MediaTypes types) {
	const auto media = item->media();
	if (!media || media->webpage()) {
		return std::nullopt;
	}
	auto entry = Entry();
	entry.msgId = item->id;
	entry.origin = Data::FileOrigin(item->fullId());
	if (const auto document = media->document()) {
		entry.type = ClassifyDocument(document);
		if (!(types & int(entry.type))) {
			return std::nullopt;
		}
		entry.document = document;
		entry.expectedSize = document->size;
		auto name = SanitizeFileName(document->filename(), 150);
		if (name.isEmpty()) {
			name = u"%1_%2_%3%4"_q
				.arg(GenericBaseName(entry.type, document))
				.arg(DatePart(item->date()))
				.arg(item->id.bare)
				.arg(ExtensionForMime(document->mimeString()));
		}
		entry.fileName = name;
		return entry;
	} else if (const auto photo = media->photo()) {
		entry.type = MediaType::Photos;
		if (!(types & int(entry.type))) {
			return std::nullopt;
		}
		entry.photo = photo;
		entry.expectedSize = photo->imageByteSize(Data::PhotoSize::Large);
		entry.fileName = u"photo_%1_%2.jpg"_q
			.arg(DatePart(item->date()))
			.arg(item->id.bare);
		return entry;
	}
	return std::nullopt;
}

// ============================================================
// History paging (messages.search with an empty filter walks the
// whole history, forum topics included).
// ============================================================
struct Page {
	std::vector<Entry> entries;
	int messages = 0;
	MsgId lastId = 0;
	bool complete = false;
	QString error;
};

[[nodiscard]] Page LoadPageSync(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId offsetId,
		MediaTypes types,
		const std::atomic<bool> &stopRequested) {
	auto page = Page();
	if (stopRequested) {
		page.complete = true;
		return page;
	}
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto result = std::make_shared<Page>();
	auto answered = std::make_shared<std::atomic<bool>>(false);
	auto requestId = std::make_shared<mtpRequestId>(0);

	crl::on_main([=] {
		const auto peer = session->data().peerLoaded(peerId);
		if (!peer) {
			result->error = u"Chat not found in this account."_q;
			answered->store(true);
			latch->countDown();
			return;
		}
		*requestId = session->api().request(MTPmessages_Search(
			MTP_flags(0),
			peer->input(),
			MTP_string(),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(offsetId.bare),
			MTP_int(0),
			MTP_int(kHistoryPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &data) {
			const auto parsed = Api::ParseHistoryResult(
				peer,
				offsetId,
				Data::LoadDirection::Before,
				data);
			result->messages = int(parsed.messageIds.size());
			for (const auto &id : parsed.messageIds) {
				if (!result->lastId || id < result->lastId) {
					result->lastId = id;
				}
				const auto item = session->data().message(peerId, id);
				if (!item) {
					continue;
				}
				if (auto entry = MakeEntry(item, types)) {
					result->entries.push_back(std::move(*entry));
				}
			}
			answered->store(true);
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			result->error = error.type();
			answered->store(true);
			latch->countDown();
		}).send();
	});

	if (!latch->await(kPageTimeout) || !answered->load()) {
		crl::on_main([=] {
			if (*requestId) {
				session->api().request(*requestId).cancel();
			}
		});
		result->error = u"Timed out loading the history."_q;
	}
	page = std::move(*result);
	page.complete = !page.error.isEmpty()
		|| page.messages < kHistoryPageLimit;
	return page;
}

// ============================================================
// Per-file download, driven from the worker thread.
// ============================================================
enum class LaneState {
	Idle,
	Running,
	Finished, // check `ok`
};

struct Lane {
	LaneState state = LaneState::Idle;
	Entry entry;
	QString path;
	int attempt = 0;
	bool ok = false;
	QString error;
	int64 lastProgress = -1;
	std::chrono::steady_clock::time_point lastChange;
	std::shared_ptr<Data::PhotoMedia> photoMedia; // main thread only
};

// Main thread.
void StartDownload(not_null<Lane*> lane) {
	const auto &entry = lane->entry;
	if (entry.document) {
		entry.document->save(entry.origin, lane->path);
	} else if (entry.photo) {
		lane->photoMedia = entry.photo->createMediaView();
		entry.photo->load(Data::PhotoSize::Large, entry.origin);
	}
}

struct Snapshot {
	bool loading = false;
	bool failed = false;
	int64 progressBytes = 0;
	bool photoLoaded = false;
};

// Main thread.
[[nodiscard]] Snapshot Inspect(not_null<Lane*> lane) {
	auto snapshot = Snapshot();
	const auto &entry = lane->entry;
	if (const auto document = entry.document) {
		snapshot.loading = document->loading();
		snapshot.failed = document->cancelled()
			|| (document->status == FileDownloadFailed);
		snapshot.progressBytes = snapshot.loading
			? document->loadOffset()
			: 0;
	} else if (const auto photo = entry.photo) {
		snapshot.loading = photo->loading(Data::PhotoSize::Large);
		snapshot.failed = photo->failed(Data::PhotoSize::Large);
		snapshot.photoLoaded = lane->photoMedia
			&& lane->photoMedia->loaded();
		snapshot.progressBytes = int64(
			lane->photoMedia ? lane->photoMedia->progress() * 1000 : 0);
	}
	return snapshot;
}

// Main thread. Writes the loaded photo to disk; returns false on failure.
[[nodiscard]] bool SavePhoto(not_null<Lane*> lane) {
	const auto media = lane->photoMedia;
	if (!media) {
		return false;
	}
	const auto bytes = media->imageBytes(Data::PhotoSize::Large);
	if (!bytes.isEmpty()) {
		QFile file(lane->path);
		if (!file.open(QIODevice::WriteOnly)) {
			return false;
		}
		const auto written = file.write(bytes);
		file.close();
		return written == bytes.size();
	}
	const auto image = media->image(Data::PhotoSize::Large);
	if (!image || image->isNull()) {
		return false;
	}
	return image->original().save(lane->path, "JPG", 92);
}

// Main thread.
void CancelDownload(not_null<Lane*> lane) {
	const auto &entry = lane->entry;
	if (entry.document) {
		entry.document->cancel();
	} else if (entry.photo) {
		entry.photo->cancel();
	}
}

[[nodiscard]] bool FileMatches(const QString &path, int64 expectedSize) {
	const auto info = QFileInfo(path);
	if (!info.exists() || !info.isFile()) {
		return false;
	}
	return !expectedSize || info.size() == expectedSize;
}

[[nodiscard]] QString WithSuffix(const QString &fileName, MsgId msgId) {
	const auto dot = fileName.lastIndexOf('.');
	const auto suffix = u"_%1"_q.arg(msgId.bare);
	return (dot > 0)
		? fileName.left(dot) + suffix + fileName.mid(dot)
		: fileName + suffix;
}

void SetStep(std::shared_ptr<DownloadJob> job, const QString &step) {
	auto lock = std::lock_guard(job->mutex);
	job->currentStep = step;
}

void Notify(const Fn<void()> &onChanged) {
	if (onChanged) {
		crl::on_main([=] { onChanged(); });
	}
}

[[nodiscard]] bool DiskAlmostFull(const QString &dir) {
	const auto info = QStorageInfo(dir);
	return info.isValid() && info.bytesAvailable() < kMinFreeBytes;
}

// Resolves one folder per chat under baseDir, disambiguating chats with
// the same (sanitized) name by their peer id.
void ResolveFolders(std::shared_ptr<DownloadJob> job) {
	auto lock = std::lock_guard(job->mutex);
	auto used = std::map<QString, int>();
	for (auto &chat : job->chats) {
		auto name = SanitizeFileName(chat.title);
		if (name.isEmpty()) {
			name = u"chat_%1"_q.arg(chat.peerId.value);
		}
		const auto key = name.toLower();
		if (used[key]++ > 0) {
			name += u" (%1)"_q.arg(chat.peerId.value);
		}
		chat.folder = QDir(job->baseDir).filePath(name);
	}
}

// ============================================================
// Downloads every selected media of one chat. Returns false on a fatal
// (job-wide) condition such as a full disk.
// ============================================================
[[nodiscard]] bool DownloadChatSync(
		std::shared_ptr<DownloadJob> job,
		not_null<Main::Session*> session,
		int index,
		const Fn<void()> &onChanged) {
	auto chat = DownloadChat();
	{
		auto lock = std::lock_guard(job->mutex);
		chat = job->chats[index];
	}
	const auto update = [&](auto &&apply) {
		{
			auto lock = std::lock_guard(job->mutex);
			apply(job->chats[index]);
			chat = job->chats[index];
		}
		Notify(onChanged);
	};

	if (!QDir().mkpath(chat.folder)) {
		update([&](DownloadChat &c) {
			c.status = ChatStatus::Failed;
			c.error = u"Cannot create folder %1"_q.arg(chat.folder);
		});
		return true;
	}
	update([&](DownloadChat &c) { c.status = ChatStatus::Downloading; });
	JobLog(u"[%1] %2 -> %3"_q.arg(index).arg(chat.title).arg(chat.folder));

	auto lanes = std::array<Lane, kLanes>();
	auto queue = std::deque<Entry>();
	auto usedNames = std::map<QString, MsgId>(); // folder/name -> msg
	auto offsetId = MsgId(0);
	auto historyComplete = false;
	auto historyError = QString();
	auto createdTypeDirs = std::set<int>();
	auto fatal = false;

	const auto finishLane = [&](Lane &lane) {
		const auto name = lane.entry.fileName;
		if (lane.ok) {
			update([&](DownloadChat &c) {
				++c.filesDone;
				c.bytesDone += QFileInfo(lane.path).size();
			});
			JobLog(u"  ok      %1"_q.arg(name));
		} else {
			update([&](DownloadChat &c) {
				++c.filesFailed;
			});
			JobLog(u"  FAILED  %1: %2"_q.arg(name).arg(lane.error));
			QFile::remove(lane.path);
			if (DiskAlmostFull(job->baseDir)) {
				fatal = true;
			}
		}
		lane = Lane();
	};

	const auto beginLane = [&](Lane &lane, Entry entry) {
		const auto typeDir = QDir(chat.folder).filePath(
			FolderForType(entry.type));
		if (!createdTypeDirs.contains(int(entry.type))) {
			QDir().mkpath(typeDir);
			createdTypeDirs.insert(int(entry.type));
		}
		// Same name as another message of this run: suffix the msg id.
		const auto key = typeDir.toLower() + '/' + entry.fileName.toLower();
		const auto it = usedNames.find(key);
		if (it != usedNames.end() && it->second != entry.msgId) {
			entry.fileName = WithSuffix(entry.fileName, entry.msgId);
		} else {
			usedNames.emplace(key, entry.msgId);
		}
		auto path = QDir(typeDir).filePath(entry.fileName);
		if (FileMatches(path, entry.expectedSize)) {
			update([&](DownloadChat &c) { ++c.filesSkipped; });
			JobLog(u"  skip    %1"_q.arg(entry.fileName));
			return;
		}
		if (QFileInfo::exists(path)) {
			// Same name, other size: almost always a partial file left by
			// a crash or power loss (a second message with the same name
			// gets the msg id suffix above), so download it again.
			JobLog(u"  replace %1 (size differs)"_q.arg(entry.fileName));
			QFile::remove(path);
		}
		lane.entry = std::move(entry);
		lane.path = path;
		lane.state = LaneState::Running;
		++lane.attempt;
		lane.lastProgress = -1;
		lane.lastChange = std::chrono::steady_clock::now();
		const auto ptr = &lane;
		crl::on_main_sync([=] { StartDownload(ptr); });
	};

	const auto pollLane = [&](Lane &lane) {
		const auto ptr = &lane;
		auto snapshot = Snapshot();
		crl::on_main_sync([&] { snapshot = Inspect(ptr); });
		const auto now = std::chrono::steady_clock::now();
		if (snapshot.progressBytes != lane.lastProgress) {
			lane.lastProgress = snapshot.progressBytes;
			lane.lastChange = now;
		}
		{
			auto lock = std::lock_guard(job->mutex);
			if (job->currentFiles.size() != kLanes) {
				job->currentFiles.resize(kLanes);
			}
			const auto laneIndex = int(ptr - lanes.data());
			job->currentFiles[laneIndex] = FileProgress{
				.name = lane.entry.fileName,
				.done = lane.entry.document
					? snapshot.progressBytes
					: int64(snapshot.progressBytes
						* std::max<int64>(lane.entry.expectedSize, 1)
						/ 1000),
				.total = lane.entry.expectedSize,
			};
		}
		if (lane.entry.photo) {
			if (snapshot.photoLoaded) {
				auto saved = false;
				crl::on_main_sync([&] { saved = SavePhoto(ptr); });
				lane.ok = saved;
				lane.error = saved ? QString() : u"could not write file"_q;
				lane.state = LaneState::Finished;
			} else if (snapshot.failed
				|| (!snapshot.loading && !snapshot.photoLoaded)) {
				lane.ok = false;
				lane.error = u"download failed"_q;
				lane.state = LaneState::Finished;
			}
		} else if (!snapshot.loading) {
			// Loader gone: either finished or failed/cancelled.
			const auto exists = FileMatches(
				lane.path,
				lane.entry.expectedSize);
			lane.ok = exists;
			lane.error = exists
				? QString()
				: snapshot.failed
				? u"download failed"_q
				: QFileInfo::exists(lane.path)
				? u"file incomplete"_q
				: u"not saved"_q;
			lane.state = LaneState::Finished;
		}
		if (lane.state == LaneState::Running
			&& now - lane.lastChange > kStallTimeout) {
			crl::on_main_sync([=] { CancelDownload(ptr); });
			lane.ok = false;
			lane.error = u"stalled for %1 s"_q.arg(
				std::chrono::duration_cast<std::chrono::seconds>(
					kStallTimeout).count());
			lane.state = LaneState::Finished;
		}
	};

	while (true) {
		if (job->stopRequested) {
			break;
		}
		AyuBulkForward::WaitWhilePaused(job->paused, job->stopRequested);

		// Refill the queue with the next history page.
		if (queue.empty() && !historyComplete) {
			SetStep(job, u"Scanning history (%1 messages, %2 files)..."_q
				.arg(chat.messagesSeen)
				.arg(chat.filesFound));
			const auto page = LoadPageSync(
				session,
				chat.peerId,
				offsetId,
				job->types,
				job->stopRequested);
			if (!page.error.isEmpty()) {
				historyError = page.error;
				historyComplete = true;
			} else {
				for (auto &entry : page.entries) {
					queue.push_back(std::move(entry));
				}
				update([&](DownloadChat &c) {
					c.messagesSeen += page.messages;
					c.filesFound += int(page.entries.size());
				});
				if (page.complete) {
					historyComplete = true;
				} else {
					offsetId = page.lastId;
				}
			}
		}

		// Fill idle lanes.
		for (auto &lane : lanes) {
			while (lane.state == LaneState::Idle && !queue.empty()) {
				auto entry = std::move(queue.front());
				queue.pop_front();
				beginLane(lane, std::move(entry));
			}
		}

		const auto anyRunning = ranges::any_of(lanes, [](const Lane &l) {
			return l.state == LaneState::Running;
		});
		if (!anyRunning && queue.empty() && historyComplete) {
			break;
		}
		SetStep(job, u"Downloading (%1 of %2 files, %3 messages scanned)"_q
			.arg(chat.filesDone + chat.filesSkipped + chat.filesFailed)
			.arg(chat.filesFound)
			.arg(chat.messagesSeen));

		std::this_thread::sleep_for(kPollInterval);

		for (auto &lane : lanes) {
			if (lane.state != LaneState::Running) {
				continue;
			}
			pollLane(lane);
			if (lane.state == LaneState::Finished) {
				if (!lane.ok && lane.attempt < kFileAttempts
					&& !job->stopRequested) {
					JobLog(u"  retry   %1 (%2)"_q
						.arg(lane.entry.fileName)
						.arg(lane.error));
					QFile::remove(lane.path);
					auto entry = lane.entry;
					const auto attempt = lane.attempt;
					lane = Lane();
					lane.attempt = attempt;
					lane.entry = std::move(entry);
					lane.path = QDir(QDir(chat.folder).filePath(
						FolderForType(lane.entry.type)))
						.filePath(lane.entry.fileName);
					lane.state = LaneState::Running;
					++lane.attempt;
					lane.lastChange = std::chrono::steady_clock::now();
					const auto ptr = &lane;
					crl::on_main_sync([=] { StartDownload(ptr); });
				} else {
					finishLane(lane);
				}
			}
		}
		if (fatal) {
			break;
		}
	}

	// Stop: cancel what is still running and drop the partial files.
	for (auto &lane : lanes) {
		if (lane.state == LaneState::Running) {
			const auto ptr = &lane;
			crl::on_main_sync([=] { CancelDownload(ptr); });
			QFile::remove(lane.path);
		}
	}
	{
		auto lock = std::lock_guard(job->mutex);
		job->currentFiles.clear();
	}

	if (fatal) {
		update([&](DownloadChat &c) {
			c.status = ChatStatus::Failed;
			c.error = u"disk almost full"_q;
		});
		return false;
	} else if (job->stopRequested) {
		update([&](DownloadChat &c) { c.status = ChatStatus::Stopped; });
	} else if (!historyError.isEmpty() && chat.filesFound == 0) {
		update([&](DownloadChat &c) {
			c.status = ChatStatus::Failed;
			c.error = historyError;
		});
	} else {
		update([&](DownloadChat &c) {
			c.status = ChatStatus::Done;
			c.error = historyError.isEmpty()
				? QString()
				: u"history incomplete: %1"_q.arg(historyError);
		});
	}
	JobLog(u"[%1] %2 -> %3: %4 files, %5 skipped, %6 failed, %7"_q
		.arg(index)
		.arg(chat.title)
		.arg(StatusText(chat.status))
		.arg(chat.filesDone)
		.arg(chat.filesSkipped)
		.arg(chat.filesFailed)
		.arg(FormatBytes(chat.bytesDone)));
	return true;
}

} // namespace

int DownloadJob::doneCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(chats, [](const DownloadChat &c) {
		return c.status == ChatStatus::Done;
	}));
}

int DownloadJob::failedCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(chats, [](const DownloadChat &c) {
		return c.status == ChatStatus::Failed;
	}));
}

int DownloadJob::resolvedCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(chats, [](const DownloadChat &c) {
		return c.status == ChatStatus::Done
			|| c.status == ChatStatus::Failed
			|| c.status == ChatStatus::Stopped;
	}));
}

QString SanitizeFileName(const QString &name, int maxLength) {
	static const auto kForbidden = QStringView(u"\\/:*?\"<>|");
	auto result = QString();
	result.reserve(name.size());
	for (const auto ch : name) {
		if (kForbidden.contains(ch) || ch.unicode() < 0x20) {
			result += ' ';
		} else {
			result += ch;
		}
	}
	result = result.simplified();
	while (result.endsWith('.') || result.endsWith(' ')) {
		result.chop(1);
	}
	if (result.size() > maxLength) {
		const auto dot = result.lastIndexOf('.');
		const auto ext = (dot > 0 && result.size() - dot <= 8)
			? result.mid(dot)
			: QString();
		result = result.left(maxLength - ext.size()).trimmed() + ext;
	}
	static const auto kReserved = std::array{
		u"CON"_q, u"PRN"_q, u"AUX"_q, u"NUL"_q,
		u"COM1"_q, u"COM2"_q, u"COM3"_q, u"COM4"_q,
		u"LPT1"_q, u"LPT2"_q, u"LPT3"_q, u"LPT4"_q,
	};
	const auto stem = result.section('.', 0, 0).toUpper();
	if (ranges::contains(kReserved, stem)) {
		result = '_' + result;
	}
	return result;
}

QString FolderForType(MediaType type) {
	switch (type) {
	case MediaType::Photos: return u"Photos"_q;
	case MediaType::Videos: return u"Videos"_q;
	case MediaType::Documents: return u"Documents"_q;
	case MediaType::Audio: return u"Audio"_q;
	case MediaType::Stickers: return u"Stickers"_q;
	}
	return u"Other"_q;
}

QString StatusText(ChatStatus status) {
	switch (status) {
	case ChatStatus::Pending: return u"Pending"_q;
	case ChatStatus::Downloading: return u"Downloading..."_q;
	case ChatStatus::Done: return u"Done"_q;
	case ChatStatus::Failed: return u"Failed"_q;
	case ChatStatus::Stopped: return u"Stopped"_q;
	}
	return QString();
}

QString FormatBytes(int64 bytes) {
	if (bytes >= int64(1024) * 1024 * 1024) {
		return QString::number(bytes / (1024.0 * 1024 * 1024), 'f', 2)
			+ u" GB"_q;
	} else if (bytes >= 1024 * 1024) {
		return QString::number(bytes / (1024.0 * 1024), 'f', 1) + u" MB"_q;
	} else if (bytes >= 1024) {
		return QString::number(bytes / 1024.0, 'f', 0) + u" KB"_q;
	}
	return QString::number(bytes) + u" B"_q;
}

void RunDownloadJob(
		std::shared_ptr<DownloadJob> job,
		not_null<Main::Session*> session,
		Fn<void()> onChanged,
		Fn<void()> onFinished) {
	job->running = true;
	job->stopRequested = false;
	job->fatal = false;
	ResolveFolders(job);

	crl::async([=] {
		JobLogOpen();
		JobLog(u"=== Bulk download start: chats=%1 types=%2 dir=%3"_q
			.arg(job->chats.size())
			.arg(job->types)
			.arg(job->baseDir));

		const auto finish = [=](const QString &fatalText) {
			{
				auto lock = std::lock_guard(job->mutex);
				if (!fatalText.isEmpty()) {
					job->fatal = true;
					job->fatalError = fatalText;
				}
				job->currentStep = QString();
				job->currentFiles.clear();
			}
			job->currentIndex = -1;
			job->running = false;
			JobLog(u"=== Bulk download end. done=%1 failed=%2 fatal='%3'"_q
				.arg(job->doneCount())
				.arg(job->failedCount())
				.arg(fatalText));
			JobLogClose();
			crl::on_main([=] {
				if (onChanged) {
					onChanged();
				}
				if (onFinished) {
					onFinished();
				}
			});
		};

		if (!QDir().mkpath(job->baseDir)) {
			finish(u"Cannot create folder %1"_q.arg(job->baseDir));
			return;
		}
		const auto total = int(job->chats.size());
		for (auto i = 0; i != total; ++i) {
			if (job->stopRequested) {
				break;
			}
			job->currentIndex = i;
			if (!DownloadChatSync(job, session, i, onChanged)) {
				finish(u"Disk almost full; stopped."_q);
				return;
			}
			if (i + 1 != total && !job->stopRequested) {
				std::this_thread::sleep_for(kInterChatDelay);
			}
		}
		if (job->stopRequested) {
			auto lock = std::lock_guard(job->mutex);
			for (auto &chat : job->chats) {
				if (chat.status == ChatStatus::Pending) {
					chat.status = ChatStatus::Stopped;
				}
			}
		}
		finish(QString());
	});
}

} // namespace VgramDownload
