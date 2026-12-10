// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/transfer/bulk_transfer_job.h"

#include "ayu/features/transfer/ownership_transfer.h"
#include "apiwrap.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "main/main_session.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QStandardPaths>
#include <QTextStream>

#include <thread>

namespace VgramTransfer {
namespace {

constexpr auto kMaxAttempts = 3;
constexpr auto kInterItemDelay = std::chrono::seconds(2);

// ============================================================
// Job logger: Desktop/vgram_bulk_transfer.log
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
	gLogFile = new QFile(desktop + u"/vgram_bulk_transfer.log"_q);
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

[[nodiscard]] QString ModeKey(JobMode mode) {
	return (mode == JobMode::Transfer) ? u"transfer"_q : u"clone"_q;
}

[[nodiscard]] bool IsResolved(ItemStatus status) {
	return status == ItemStatus::Done
		|| status == ItemStatus::Skipped
		|| status == ItemStatus::Failed;
}

[[nodiscard]] bool IsCreator(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->amCreator();
	} else if (const auto chat = peer->asChat()) {
		return chat->amCreator();
	}
	return false;
}

// Data::Session is main-thread only; look peers up there.
[[nodiscard]] PeerData *PeerOnMain(
		not_null<Main::Session*> owner,
		PeerId peerId) {
	auto result = (PeerData*)nullptr;
	crl::on_main_sync([&] {
		result = owner->data().peerLoaded(peerId);
	});
	return result;
}

void SetStep(std::shared_ptr<BulkJob> job, const QString &step) {
	auto lock = std::lock_guard(job->mutex);
	job->currentStep = step;
}

// On a resume right after startup the chat list is still loading, so
// peerLoaded() returns null for chats this account does have and every
// item would fail with "Chat not found". Wait (nudging the dialogs
// loader) until the pending chats are loaded, the list is fully loaded,
// or two minutes pass.
void WaitForPeersSync(
		std::shared_ptr<BulkJob> job,
		not_null<Main::Session*> owner) {
	constexpr auto kMaxWait = std::chrono::seconds(120);
	const auto started = std::chrono::steady_clock::now();
	auto logged = false;
	while (!job->stopRequested) {
		auto missing = 0;
		auto listLoaded = false;
		crl::on_main_sync([&] {
			{
				auto lock = std::lock_guard(job->mutex);
				for (const auto &item : job->items) {
					if (!IsResolved(item.status)
						&& !owner->data().peerLoaded(item.peerId)) {
						++missing;
					}
				}
			}
			listLoaded = owner->data().chatsListLoaded();
			if (missing > 0 && !listLoaded) {
				owner->api().requestMoreDialogsIfNeeded();
			}
		});
		if (!missing || listLoaded) {
			if (logged) {
				JobLog(u"chat list loaded, %1 chat(s) still missing"_q
					.arg(missing));
			}
			return;
		}
		if (std::chrono::steady_clock::now() - started > kMaxWait) {
			JobLog(u"gave up waiting for the chat list, %1 missing"_q
				.arg(missing));
			return;
		}
		if (!logged) {
			JobLog(u"waiting for the chat list (%1 chats not loaded)"_q
				.arg(missing));
			logged = true;
		}
		SetStep(job, u"Waiting for the chat list to load (%1 pending)..."_q
			.arg(missing));
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
}

void SetStatus(
		std::shared_ptr<BulkJob> job,
		int index,
		ItemStatus status,
		const QString &error,
		const Fn<void()> &onChanged) {
	auto title = QString();
	{
		auto lock = std::lock_guard(job->mutex);
		auto &item = job->items[index];
		item.status = status;
		item.error = error;
		item.updatedAt = QDateTime::currentSecsSinceEpoch();
		title = item.title;
	}
	SaveJob(*job);
	JobLog(u"[%1] %2 -> %3 %4"_q
		.arg(index)
		.arg(title)
		.arg(StatusText(status))
		.arg(error));
	crl::on_main([onChanged] {
		if (onChanged) {
			onChanged();
		}
	});
}

void SetCopyPeer(std::shared_ptr<BulkJob> job, int index, PeerId copyId) {
	auto lock = std::lock_guard(job->mutex);
	job->items[index].copyPeerId = copyId;
}

// Runs `step` up to kMaxAttempts times, honouring pause/stop and sleeping
// through FLOOD_WAIT. Returns at once on success or on a fatal error.
[[nodiscard]] StepResult WithRetry(
		std::shared_ptr<BulkJob> job,
		Fn<StepResult()> step) {
	auto result = StepResult();
	for (auto attempt = 0; attempt != kMaxAttempts; ++attempt) {
		if (job->stopRequested) {
			result.ok = false;
			result.error = u"Stopped."_q;
			return result;
		}
		AyuBulkForward::WaitWhilePaused(job->paused, job->stopRequested);
		result = step();
		if (result.ok || IsJobFatalError(result.error)) {
			return result;
		}
		if (result.floodWaitSeconds > 0) {
			SetStep(job, u"Waiting %1 s (FLOOD_WAIT)..."_q
				.arg(result.floodWaitSeconds));
			JobLog(u"  FLOOD_WAIT %1 s"_q.arg(result.floodWaitSeconds));
			std::this_thread::sleep_for(std::chrono::milliseconds(
				result.floodWaitSeconds * 1100LL));
		} else {
			JobLog(u"  retry after error: %1"_q.arg(result.error));
			std::this_thread::sleep_for(std::chrono::seconds(3));
		}
	}
	return result;
}

// Clone `source` inside the owner account. Returns the copy or nullptr.
PeerData *CloneForJob(
		std::shared_ptr<BulkJob> job,
		not_null<Main::Session*> owner,
		not_null<PeerData*> source,
		QString *createError) {
	auto state = std::make_shared<AyuBulkForward::DuplicateState>();
	state->translateLang = job->translateTo;
	state->paused = job->paused.load();
	{
		auto lock = std::lock_guard(job->mutex);
		job->currentClone = state;
	}
	SetStep(job, u"Enumerating..."_q);
	AyuBulkForward::EnumerateGroupContents(owner, source, state);
	auto copy = (PeerData*)nullptr;
	if (!state->stopRequested && !job->stopRequested) {
		state->running = true;
		SetStep(job, u"Cloning..."_q);
		copy = AyuBulkForward::CloneGroupCore(
			owner,
			source,
			state,
			(job->hideSender
				? Data::ForwardOptions::NoSenderNames
				: Data::ForwardOptions::PreserveInfo));
		state->running = false;
	}
	if (createError) {
		*createError = state->createError;
	}
	{
		auto lock = std::lock_guard(job->mutex);
		job->currentClone = nullptr;
	}
	return copy;
}

} // namespace

int BulkJob::doneCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(items, [](const JobItem &item) {
		return item.status == ItemStatus::Done;
	}));
}

int BulkJob::failedCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(items, [](const JobItem &item) {
		return item.status == ItemStatus::Failed;
	}));
}

int BulkJob::resolvedCount() const {
	auto lock = std::lock_guard(mutex);
	return int(ranges::count_if(items, [](const JobItem &item) {
		return IsResolved(item.status);
	}));
}

int BulkJob::pendingCount() const {
	return int(items.size()) - resolvedCount();
}

bool BulkJob::finished() const {
	return fatal || (resolvedCount() == int(items.size()));
}

QString JobFilePath(UserId ownerUserId) {
	const auto appData = QStandardPaths::writableLocation(
		QStandardPaths::AppDataLocation);
	return appData + u"/vgram_bulk_job_%1.json"_q.arg(ownerUserId.bare);
}

void SaveJob(const BulkJob &job) {
	auto root = QJsonObject();
	auto items = QJsonArray();
	{
		auto lock = std::lock_guard(job.mutex);
		root[u"version"_q] = job.version;
		root[u"mode"_q] = ModeKey(job.mode);
		root[u"ownerUserId"_q] = QString::number(job.ownerUserId.bare);
		root[u"targetUserId"_q] = QString::number(job.targetUserId.bare);
		root[u"hideSender"_q] = job.hideSender;
		root[u"translateTo"_q] = job.translateTo;
		root[u"leaveAfterTransfer"_q] = job.leaveAfterTransfer;
		root[u"createdAt"_q] = double(job.createdAt);
		for (const auto &item : job.items) {
			auto object = QJsonObject();
			object[u"peerId"_q] = QString::number(item.peerId.value);
			object[u"title"_q] = item.title;
			object[u"status"_q] = int(item.status);
			object[u"copyPeerId"_q] = QString::number(item.copyPeerId.value);
			object[u"error"_q] = item.error;
			object[u"updatedAt"_q] = double(item.updatedAt);
			items.push_back(object);
		}
	}
	root[u"items"_q] = items;

	const auto path = JobFilePath(job.ownerUserId);
	QDir().mkpath(QFileInfo(path).absolutePath());
	const auto temp = path + u".tmp"_q;
	auto file = QFile(temp);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return;
	}
	file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
	file.close();
	QFile::remove(path);
	QFile::rename(temp, path);
}

std::shared_ptr<BulkJob> LoadJob(UserId ownerUserId) {
	auto file = QFile(JobFilePath(ownerUserId));
	if (!file.open(QIODevice::ReadOnly)) {
		return nullptr;
	}
	const auto document = QJsonDocument::fromJson(file.readAll());
	if (!document.isObject()) {
		return nullptr;
	}
	const auto root = document.object();
	if (root[u"version"_q].toInt() != 1) {
		return nullptr;
	}
	auto job = std::make_shared<BulkJob>();
	job->mode = (root[u"mode"_q].toString() == u"clone"_q)
		? JobMode::CloneAndTransfer
		: JobMode::Transfer;
	job->ownerUserId = UserId(root[u"ownerUserId"_q].toString().toULongLong());
	job->targetUserId = UserId(
		root[u"targetUserId"_q].toString().toULongLong());
	job->hideSender = root[u"hideSender"_q].toBool();
	job->translateTo = root[u"translateTo"_q].toString();
	job->leaveAfterTransfer = root[u"leaveAfterTransfer"_q].toBool();
	job->createdAt = int64(root[u"createdAt"_q].toDouble());
	for (const auto &value : root[u"items"_q].toArray()) {
		const auto object = value.toObject();
		auto item = JobItem();
		item.peerId = PeerId(object[u"peerId"_q].toString().toULongLong());
		item.title = object[u"title"_q].toString();
		item.status = ItemStatus(object[u"status"_q].toInt());
		item.copyPeerId = PeerId(
			object[u"copyPeerId"_q].toString().toULongLong());
		item.error = object[u"error"_q].toString();
		item.updatedAt = int64(object[u"updatedAt"_q].toDouble());
		job->items.push_back(std::move(item));
	}
	if (job->items.empty() || job->ownerUserId != ownerUserId) {
		return nullptr;
	}
	return job;
}

void DeleteJob(UserId ownerUserId) {
	QFile::remove(JobFilePath(ownerUserId));
	QFile::remove(JobFilePath(ownerUserId) + u".tmp"_q);
}

QString StatusText(ItemStatus status) {
	switch (status) {
	case ItemStatus::Pending: return u"Pending"_q;
	case ItemStatus::Cloning: return u"Cloning..."_q;
	case ItemStatus::CopyCreated: return u"Copy created"_q;
	case ItemStatus::Joining: return u"Inviting target..."_q;
	case ItemStatus::Transferring: return u"Transferring..."_q;
	case ItemStatus::Done: return u"Done"_q;
	case ItemStatus::Skipped: return u"Skipped"_q;
	case ItemStatus::Failed: return u"Failed"_q;
	case ItemStatus::Leaving: return u"Leaving the chat..."_q;
	}
	return QString();
}

void RunJob(
		std::shared_ptr<BulkJob> job,
		not_null<Main::Session*> owner,
		Fn<void()> onChanged,
		Fn<void()> onFinished) {
	job->running = true;
	job->stopRequested = false;
	job->fatal = false;
	const auto clone = (job->mode == JobMode::CloneAndTransfer);

	crl::async([=] {
		JobLogOpen();
		JobLog(u"=== Bulk job start: mode=%1 items=%2 target=%3"_q
			.arg(ModeKey(job->mode))
			.arg(job->items.size())
			.arg(job->targetUserId.bare));

		const auto finish = [=](const QString &fatalText) {
			{
				auto lock = std::lock_guard(job->mutex);
				if (!fatalText.isEmpty()) {
					job->fatal = true;
					job->fatalError = fatalText;
				}
				job->password.fill(QChar(0));
				job->password.clear();
				job->currentClone = nullptr;
				job->currentStep = QString();
			}
			job->currentIndex = -1;
			job->running = false;
			if (fatalText.isEmpty() && !job->stopRequested
				&& job->resolvedCount() == int(job->items.size())) {
				DeleteJob(job->ownerUserId);
			}
			JobLog(u"=== Bulk job end. done=%1 failed=%2 fatal='%3'"_q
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

		// Resolve the target session.
		auto target = (Main::Session*)nullptr;
		for (const auto session : OtherSessions(owner)) {
			if (session->userId() == job->targetUserId) {
				target = session;
			}
		}
		if (!target) {
			finish(u"Target account is not logged in."_q);
			return;
		}

		WaitForPeersSync(job, owner);

		// Preflight once, on the first chat this account created.
		for (const auto &item : job->items) {
			const auto peer = PeerOnMain(owner, item.peerId);
			if (!peer || !IsCreator(peer)) {
				continue;
			}
			SetStep(job, u"Checking 2FA state..."_q);
			const auto pre = PreflightSync(owner, peer);
			if (!pre.ok) {
				JobLog(u"preflight failed: %1"_q.arg(pre.error));
				finish(DescribeTransferError(pre.error));
				return;
			}
			break;
		}

		for (auto i = 0; i != int(job->items.size()); ++i) {
			if (job->stopRequested) {
				break;
			}
			auto status = ItemStatus::Pending;
			auto peerId = PeerId();
			auto copyPeerId = PeerId();
			{
				auto lock = std::lock_guard(job->mutex);
				status = job->items[i].status;
				peerId = job->items[i].peerId;
				copyPeerId = job->items[i].copyPeerId;
			}
			if (IsResolved(status)) {
				continue;
			}
			job->currentIndex = i;
			AyuBulkForward::WaitWhilePaused(job->paused, job->stopRequested);

			const auto source = PeerOnMain(owner, peerId);
			if (!source) {
				SetStatus(job, i, ItemStatus::Failed,
					u"Chat not found in this account."_q, onChanged);
				continue;
			}

			// 1. Clone (CloneAndTransfer only).
			auto peerToTransfer = source;
			// Leaving = the transfer already succeeded before a restart;
			// only the final leave step is left to do.
			const auto alreadyTransferred = (status == ItemStatus::Leaving);
			if (clone) {
				const auto resumable = (status == ItemStatus::CopyCreated)
					|| (status == ItemStatus::Joining)
					|| (status == ItemStatus::Transferring)
					|| alreadyTransferred;
				if (resumable) {
					peerToTransfer = PeerOnMain(owner, copyPeerId);
					if (!peerToTransfer) {
						SetStatus(job, i, ItemStatus::Failed,
							u"Copy not found; cannot resume."_q, onChanged);
						continue;
					}
					JobLog(u"[%1] resuming with existing copy %2"_q
						.arg(i).arg(copyPeerId.value));
				} else {
					if (status == ItemStatus::Cloning) {
						JobLog(u"[%1] previous partial copy left in the "
							"account; cloning again"_q.arg(i));
					}
					SetStatus(job, i, ItemStatus::Cloning, QString(), onChanged);
					auto createError = QString();
					const auto copy = CloneForJob(
						job,
						owner,
						source,
						&createError);
					if (copy) {
						SetCopyPeer(job, i, copy->id);
					}
					if (job->stopRequested) {
						SaveJob(*job);
						break;
					}
					if (!copy) {
						if (createError == u"CHANNELS_TOO_MUCH"_q) {
							// Nothing was created; every further item
							// would fail the same way. Keep this one
							// Pending so a resume retries it.
							SetStatus(job, i, ItemStatus::Pending,
								QString(), onChanged);
							JobLog(u"[%1] stopping: %2"_q
								.arg(i).arg(createError));
							finish(DescribeTransferError(createError));
							return;
						}
						SetStatus(job, i, ItemStatus::Failed,
							(createError.isEmpty()
								? u"Clone failed."_q
								: u"Clone failed: %1"_q.arg(
									DescribeTransferError(createError))),
							onChanged);
						continue;
					}
					SetStatus(job, i, ItemStatus::CopyCreated, QString(),
						onChanged);
					SetStep(job, u"Copying photo and permissions..."_q);
					CopyPhotoAndRightsSync(owner, source, copy, [](
							const QString &message) {
						JobLog(message);
					});
					peerToTransfer = copy;
				}
			}

			if (!alreadyTransferred) {
				// 2. Target joins.
				SetStatus(job, i, ItemStatus::Joining, QString(), onChanged);
				SetStep(job, u"Inviting target account..."_q);
				const auto joined = WithRetry(job, [&] {
					return EnsureTargetIsMemberSync(
						owner,
						peerToTransfer,
						target);
				});
				if (!joined.ok) {
					if (IsJobFatalError(joined.error)) {
						finish(DescribeTransferError(joined.error));
						return;
					}
					SetStatus(job, i, ItemStatus::Failed,
						u"Join failed: %1"_q.arg(
							DescribeTransferError(joined.error)),
						onChanged);
					continue;
				}

				// 3. Transfer.
				SetStatus(job, i, ItemStatus::Transferring, QString(),
					onChanged);
				SetStep(job, u"Transferring ownership..."_q);
				auto password = QString();
				{
					auto lock = std::lock_guard(job->mutex);
					password = job->password;
				}
				const auto transferred = WithRetry(job, [&] {
					return TransferOwnershipSync(
						owner,
						peerToTransfer,
						target,
						password);
				});
				password.fill(QChar(0));
				password.clear();
				if (!transferred.ok) {
					const auto text = DescribeTransferError(
						transferred.error);
					if (IsJobFatalError(transferred.error)) {
						SetStatus(job, i, ItemStatus::Failed,
							(clone
								? u"Copy created, transfer failed: %1"_q
								: u"Transfer failed: %1"_q).arg(text),
							onChanged);
						finish(text);
						return;
					}
					SetStatus(job, i, ItemStatus::Failed, text, onChanged);
					continue;
				}
			}

			// 4. Leave (optional): the chat now belongs to the target, so
			// the owner account drops out and frees its slot.
			if (job->leaveAfterTransfer) {
				SetStatus(job, i, ItemStatus::Leaving, QString(), onChanged);
				SetStep(job, u"Leaving the chat..."_q);
				const auto left = WithRetry(job, [&] {
					return LeaveChatSync(owner, peerToTransfer);
				});
				if (!left.ok) {
					// The transfer itself succeeded; report, don't fail.
					JobLog(u"[%1] leave failed: %2"_q
						.arg(i).arg(left.error));
					SetStatus(job, i, ItemStatus::Done,
						u"transferred, but leaving failed: %1"_q.arg(
							DescribeTransferError(left.error)),
						onChanged);
					std::this_thread::sleep_for(kInterItemDelay);
					continue;
				}
			}
			SetStatus(job, i, ItemStatus::Done, QString(), onChanged);
			std::this_thread::sleep_for(kInterItemDelay);
		}
		finish(QString());
	});
}

} // namespace VgramTransfer
