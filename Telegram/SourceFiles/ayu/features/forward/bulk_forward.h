// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "ayu/features/forward/copy_forward.h"
#include "base/flat_set.h"
#include "data/data_peer.h"
#include "window/window_session_controller.h"

#include <atomic>
#include <mutex>

namespace Data {
class Forum;
class ForumTopic;
} // namespace Data

namespace AyuBulkForward {

struct TopicInfo {
	MsgId rootId;
	QString title;
	int32 iconColor = 0;
	uint64 iconEmojiId = 0;
};

struct DuplicateState {
	// Topic enumeration results.
	std::vector<TopicInfo> topics;
	std::vector<int> topicMessageCounts;
	int generalTopicMessages = 0;

	// Progress atomics (cross-thread safe).
	std::atomic<int> totalTopics = 0;
	std::atomic<int> enumeratedTopics = 0;
	std::atomic<bool> enumerationDone = false;

	std::atomic<int> totalMessages = 0;
	std::atomic<int> sentMessages = 0;
	std::atomic<int> skippedMessages = 0;
	std::atomic<int> processedTopics = 0;
	std::atomic<int64_t> startTimeMs = 0;

	std::atomic<bool> stopRequested = false;
	std::atomic<bool> paused = false;
	std::atomic<bool> running = false;

	// Translation: empty = no translation.
	QString translateLang;

	// Topic selection: when filtered, only these source roots are cloned.
	bool topicsFiltered = false;
	base::flat_set<MsgId> selectedTopicRoots;

	enum class Phase {
		Enumerating,
		CreatingGroup,
		CreatingTopics,
		Forwarding,
		Verifying,
		Finished,
		Failed,
	};
	std::atomic<Phase> phase = Phase::Enumerating;

	// Current topic name for progress display.
	std::mutex currentTopicMutex;
	QString currentTopicName;

	// File currently streamed in memory (restricted sources).
	std::mutex fileMutex;
	AyuCopy::FileProgress file;

	// Verification results.
	struct VerifyResult {
		int srcTopics = 0;
		int dstTopics = 0;
		int srcMessages = 0;
		int dstMessages = 0;
		std::vector<QString> missingTopics;
		std::vector<std::tuple<QString, int, int>> topicDiffs;
		// tuple: (topicName, srcCount, dstCount)
	};
	std::mutex verifyMutex;
	VerifyResult verifyResult;
	std::atomic<bool> verifyDone = false;

	// MTP error type when creating the destination group failed
	// (e.g. CHANNELS_TOO_MUCH); set on the main thread before the worker
	// is released, read by the worker afterwards.
	QString createError;
};

// Sleeps while `paused` is set, unless `stopRequested` becomes true.
void WaitWhilePaused(
	const std::atomic<bool> &paused,
	const std::atomic<bool> &stopRequested);

// Blocking (worker thread). Fills topics/counts/totalMessages and sets
// enumerationDone.
void EnumerateGroupContents(
	not_null<Main::Session*> session,
	not_null<PeerData*> sourcePeer,
	std::shared_ptr<DuplicateState> state);

// Blocking (worker thread). Creates "<name> (copy)", clones topics and
// messages, verifies. Returns the new peer, or nullptr if the group could
// not be created. Updates phase/running on `state`; no UI side effects.
PeerData *CloneGroupCore(
	not_null<Main::Session*> session,
	not_null<PeerData*> sourcePeer,
	std::shared_ptr<DuplicateState> state,
	Data::ForwardOptions options);

[[nodiscard]] QString BuildProgressText(
	const std::shared_ptr<DuplicateState> &state);

void ForwardAllMessages(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer,
	not_null<Data::Thread*> destThread,
	MsgId topicRootId = MsgId(0),
	Data::ForwardOptions options = Data::ForwardOptions::PreserveInfo);

void ForwardEntireTopic(
	not_null<Window::SessionController*> controller,
	not_null<Data::ForumTopic*> topic,
	not_null<Data::Thread*> destThread);

void ShowForwardAllBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer,
	MsgId topicRootId = MsgId(0));

void ShowDuplicateGroupBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer);

} // namespace AyuBulkForward
