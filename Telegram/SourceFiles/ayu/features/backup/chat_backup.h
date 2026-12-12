// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// Backup (export to CSV) and restore (join from CSV) of the groups and
// channels of an account. Both run on a worker thread with a progress
// window, so the UI never blocks, and both survive FLOOD_WAIT by waiting.
#pragma once

#include "data/data_peer.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <mutex>
#include <vector>

namespace Main {
class Session;
} // namespace Main

namespace VgramBackup {

enum class JobKind {
	Export,
	Import,
};

enum class ItemStatus {
	Pending,
	Working,
	Done,        // exported / joined
	Skipped,     // import: already a member
	RequestSent, // import: join request sent, or admins asked for a link
	Failed,
	Stopped,
};

// One CSV row. Columns (kept compatible with the old backups):
// type,title,username,invite_link,id,members,admin_usernames
struct BackupEntry {
	QString type; // public_group / private_group / public_channel / private_channel
	QString title;
	QString username;
	QString inviteLink;
	int64 id = 0;
	int members = 0;
	QStringList admins; // usernames without '@'

	[[nodiscard]] bool joinable() const {
		return !username.isEmpty()
			|| !inviteLink.isEmpty()
			|| !admins.isEmpty();
	}
};

struct JobItem {
	PeerId peerId; // export only
	BackupEntry entry;
	ItemStatus status = ItemStatus::Pending;
	QString note; // short human-readable result / error
};

struct BackupJob {
	JobKind kind = JobKind::Export;
	QString filePath;
	bool fetchInviteLinks = true; // export: get/create links where admin
	std::vector<JobItem> items; // guarded by mutex

	std::atomic<bool> stopRequested = false;
	std::atomic<bool> paused = false;
	std::atomic<bool> running = false;
	std::atomic<bool> fatal = false;
	std::atomic<int> currentIndex = -1;
	std::atomic<int64> startedAtMs = 0;
	QString currentStep; // guarded by mutex
	QString fatalError; // guarded by mutex
	mutable std::mutex mutex;

	[[nodiscard]] int countWith(ItemStatus status) const;
	[[nodiscard]] int resolvedCount() const; // everything but Pending/Working
};

[[nodiscard]] QString StatusText(ItemStatus status);

// Parses a backup CSV. Returns false and fills `error` when the file
// cannot be read. Rows without join information are still returned.
[[nodiscard]] bool ReadBackupCsv(
	const QString &path,
	std::vector<BackupEntry> &out,
	QString &error);

// Start the worker thread. `onChanged` runs on the main thread after each
// status change; `onFinished` once at the end (also on stop / fatal).
void RunExportJob(
	std::shared_ptr<BackupJob> job,
	not_null<Main::Session*> session,
	Fn<void()> onChanged,
	Fn<void()> onFinished);

void RunImportJob(
	std::shared_ptr<BackupJob> job,
	not_null<Main::Session*> session,
	Fn<void()> onChanged,
	Fn<void()> onFinished);

} // namespace VgramBackup
