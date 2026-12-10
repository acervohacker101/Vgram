// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// Bulk "transfer ownership" / "clone and transfer" job: model, pipeline
// loop and on-disk persistence (resumable after a restart).
#pragma once

#include "ayu/features/forward/bulk_forward.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace VgramTransfer {

enum class JobMode {
	Transfer,
	CloneAndTransfer,
};

enum class ItemStatus {
	Pending,
	Cloning,
	CopyCreated,
	Joining,
	Transferring,
	Done,
	Skipped,
	Failed,
	Leaving, // transferred, owner is leaving the chat (appended: the
	         // integer value is persisted in the job file)
};

struct JobItem {
	PeerId peerId;
	QString title;
	ItemStatus status = ItemStatus::Pending;
	PeerId copyPeerId = 0; // CloneAndTransfer only.
	QString error;
	int64 updatedAt = 0; // unix seconds
};

struct BulkJob {
	// Persisted.
	int version = 1;
	JobMode mode = JobMode::Transfer;
	UserId ownerUserId;
	UserId targetUserId;
	bool hideSender = false;
	QString translateTo;
	// After a successful transfer the owner leaves the chat (the copy, in
	// CloneAndTransfer), so nothing stays in this account and its
	// group/channel slot is freed.
	bool leaveAfterTransfer = false;
	int64 createdAt = 0;
	std::vector<JobItem> items;

	// Runtime only, never serialized.
	QString password; // guarded by mutex
	std::atomic<bool> stopRequested = false;
	std::atomic<bool> paused = false;
	std::atomic<bool> running = false;
	std::atomic<bool> fatal = false;
	std::atomic<int> currentIndex = -1;
	QString fatalError; // guarded by mutex
	QString currentStep; // guarded by mutex
	std::shared_ptr<AyuBulkForward::DuplicateState> currentClone; // mutex
	mutable std::mutex mutex;

	[[nodiscard]] int doneCount() const;
	[[nodiscard]] int failedCount() const;
	[[nodiscard]] int resolvedCount() const; // Done + Skipped + Failed
	[[nodiscard]] int pendingCount() const; // items - resolved
	[[nodiscard]] bool finished() const; // all resolved, or fatal
};

[[nodiscard]] QString JobFilePath(UserId ownerUserId);
void SaveJob(const BulkJob &job);
[[nodiscard]] std::shared_ptr<BulkJob> LoadJob(UserId ownerUserId);
void DeleteJob(UserId ownerUserId);

// Starts the worker thread. `onChanged` runs on the main thread after every
// status change; `onFinished` once at the end (also on stop or fatal).
void RunJob(
	std::shared_ptr<BulkJob> job,
	not_null<Main::Session*> owner,
	Fn<void()> onChanged,
	Fn<void()> onFinished);

[[nodiscard]] QString StatusText(ItemStatus status);

} // namespace VgramTransfer
