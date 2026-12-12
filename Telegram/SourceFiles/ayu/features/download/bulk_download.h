// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// Bulk media download: every photo / video / document / audio of one or
// more groups and channels is saved to disk, one folder per chat (named
// after the chat) with a subfolder per media type. Files that already
// exist with the expected size are skipped, which makes a second run on
// the same folder resume where the first one stopped.
#pragma once

#include "data/data_peer.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace Main {
class Session;
} // namespace Main

namespace VgramDownload {

enum class MediaType : int {
	Photos = 1 << 0,
	Videos = 1 << 1, // video files, GIFs, round video messages
	Documents = 1 << 2, // everything that is not one of the others
	Audio = 1 << 3, // music and voice messages
	Stickers = 1 << 4,
};
using MediaTypes = int; // bitmask of MediaType

constexpr MediaTypes kDefaultTypes = int(MediaType::Photos)
	| int(MediaType::Videos)
	| int(MediaType::Documents)
	| int(MediaType::Audio);

enum class ChatStatus {
	Pending,
	Downloading,
	Done,
	Failed,
	Stopped,
};

struct DownloadChat {
	PeerId peerId;
	QString title;
	QString folder; // absolute, resolved when the job starts
	ChatStatus status = ChatStatus::Pending;
	int messagesSeen = 0;
	int filesFound = 0;
	int filesDone = 0;
	int filesSkipped = 0;
	int filesFailed = 0;
	int64 bytesDone = 0;
	QString error;
};

struct FileProgress {
	QString name;
	int64 done = 0;
	int64 total = 0;
};

struct DownloadJob {
	QString baseDir;
	MediaTypes types = kDefaultTypes;
	std::vector<DownloadChat> chats; // guarded by mutex

	std::atomic<bool> stopRequested = false;
	std::atomic<bool> paused = false;
	std::atomic<bool> running = false;
	std::atomic<bool> fatal = false;
	std::atomic<int> currentIndex = -1;
	QString currentStep; // guarded by mutex
	std::vector<FileProgress> currentFiles; // guarded by mutex
	QString fatalError; // guarded by mutex
	mutable std::mutex mutex;

	[[nodiscard]] int doneCount() const;
	[[nodiscard]] int failedCount() const;
	[[nodiscard]] int resolvedCount() const; // Done + Failed + Stopped
};

// Strips characters Windows refuses in file names, trims, and caps the
// length. Returns an empty string when nothing usable remains.
[[nodiscard]] QString SanitizeFileName(const QString &name, int maxLength = 100);

[[nodiscard]] QString FolderForType(MediaType type);
[[nodiscard]] QString StatusText(ChatStatus status);
[[nodiscard]] QString FormatBytes(int64 bytes);

// Starts the worker thread. `onChanged` runs on the main thread after
// every status change; `onFinished` once at the end (also on stop).
void RunDownloadJob(
	std::shared_ptr<DownloadJob> job,
	not_null<Main::Session*> session,
	Fn<void()> onChanged,
	Fn<void()> onFinished);

} // namespace VgramDownload
