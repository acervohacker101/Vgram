// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/forward/bulk_forward.h"

#include "apiwrap.h"
#include "lang_auto.h"
#include "ayu/features/forward/ayu_forward.h"
#include "ayu/features/forward/ayu_sync.h"
#include "ayu/features/forward/copy_forward.h"
#include "ayu/features/vps/vps_ui.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/flags.h"
#include "base/flat_set.h"
#include "base/random.h"
#include "base/timer.h"
#include "boxes/add_contact_box.h"
#include "core/application.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_search_controller.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/painter.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "settings/settings_common.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QCloseEvent>
#include <QDateTime>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMutex>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

namespace AyuBulkForward {

namespace {

constexpr auto kHistorySliceLimit = 100;
constexpr auto kForwardBatchLimit = 50;
constexpr auto kTopicsPageLimit = 100;
constexpr auto kInterBatchDelayMs = 1500;

// ============================================================
// Clone logger — writes to Desktop/vgram_clone.log
// ============================================================
QMutex gLogMutex;
QFile *gLogFile = nullptr;
QTextStream *gLogStream = nullptr;

void CloneLogOpen() {
	QMutexLocker lock(&gLogMutex);
	if (gLogFile) return;
	const auto desktop = QStandardPaths::writableLocation(
		QStandardPaths::DesktopLocation);
	gLogFile = new QFile(desktop + u"/vgram_clone.log"_q);
	gLogFile->open(QIODevice::WriteOnly | QIODevice::Append
		| QIODevice::Text);
	gLogStream = new QTextStream(gLogFile);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	gLogStream->setEncoding(QStringConverter::Utf8);
#else
	gLogStream->setCodec("UTF-8");
#endif
}

void CloneLog(const QString &msg) {
	QMutexLocker lock(&gLogMutex);
	if (!gLogStream) return;
	const auto ts = QDateTime::currentDateTime()
		.toString(u"yyyy-MM-dd HH:mm:ss.zzz"_q);
	*gLogStream << u"[%1] %2\n"_q.arg(ts, msg);
	gLogStream->flush();
}

void CloneLogClose() {
	QMutexLocker lock(&gLogMutex);
	if (gLogStream) {
		gLogStream->flush();
		delete gLogStream;
		gLogStream = nullptr;
	}
	if (gLogFile) {
		gLogFile->close();
		delete gLogFile;
		gLogFile = nullptr;
	}
}
constexpr auto kMaxRetries = 3;
constexpr auto kRetryDelayMs = 3000;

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
};

// ============================================================
// Simple progress bar widget.
// ============================================================
class ProgressBar final : public Ui::RpWidget {
public:
	ProgressBar(QWidget *parent)
	: Ui::RpWidget(parent) {
		resize(width(), 8);
	}

	void setValue(float64 value) {
		_value = std::clamp(value, 0.0, 1.0);
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.setRenderHint(QPainter::Antialiasing);

		const auto radius = height() / 2;

		// Background track.
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(80, 80, 90));
		p.drawRoundedRect(rect(), radius, radius);

		// Filled portion.
		if (_value > 0.0) {
			const auto fillW = std::max(
				int(width() * _value),
				height());
			p.setBrush(QColor(100, 180, 255));
			p.drawRoundedRect(
				QRect(0, 0, fillW, height()),
				radius,
				radius);
		}
	}

private:
	float64 _value = 0.0;
};

// ============================================================
// Wait while paused, checking for stop.
// ============================================================
void WaitWhilePaused(
		const std::atomic<bool> &paused,
		const std::atomic<bool> &stopRequested) {
	while (paused && !stopRequested) {
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	}
}

// ============================================================
// Load one page of message IDs from MTPmessages_Search.
// Messages are added to session by ParseHistoryResult.
// ============================================================
struct MessageBatchResult {
	std::vector<MsgId> ids;
	bool complete = false; // true if this was the last page
};

MessageBatchResult LoadMessageBatch(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		MsgId topicRootId,
		MsgId offsetId,
		const std::atomic<bool> &stopRequested) {
	if (stopRequested) return { {}, true };

	CloneLog(u"LoadMessageBatch: peer=%1 topic=%2 offset=%3"_q
		.arg(peer->id.value).arg(topicRootId.bare).arg(offsetId.bare));

	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto batch = std::make_shared<std::vector<MsgId>>();
	auto done = std::make_shared<bool>(false);

	crl::on_main([=] {
		using Flag = MTPmessages_Search::Flag;
		auto flags = base::flags<Flag>();
		if (topicRootId) {
			flags = Flag::f_top_msg_id;
		}
		session->api().request(MTPmessages_Search(
			MTP_flags(flags),
			peer->input(),
			MTP_string(),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(topicRootId.bare),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(offsetId.bare),
			MTP_int(0),
			MTP_int(kHistorySliceLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			const auto parsed = Api::ParseHistoryResult(
				peer,
				offsetId,
				Data::LoadDirection::Before,
				result);
			for (const auto &id : parsed.messageIds) {
				batch->push_back(id);
			}
			*done = true;
			CloneLog(u"  LoadMessageBatch: got %1 messages"_q
				.arg(batch->size()));
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			CloneLog(u"  LoadMessageBatch FAIL: %1"_q
				.arg(error.type()));
			latch->countDown();
		}).send();
	});

	latch->await(std::chrono::minutes(5));

	if (!*done) {
		CloneLog(u"  LoadMessageBatch: TIMEOUT (latch expired)"_q);
	}

	MessageBatchResult res;
	res.ids = std::move(*batch);
	res.complete = !*done || res.ids.empty()
		|| int(res.ids.size()) < kHistorySliceLimit;
	return res;
}

// ============================================================
// Forward items with retry logic.
// Returns number of items actually forwarded.
// ============================================================
struct CopyCounts {
	int sent = 0;
	int failed = 0;
};

CopyCounts CopyWithoutDownload(
		not_null<Main::Session*> session,
		const std::vector<not_null<HistoryItem*>> &items,
		const Api::SendAction &action,
		const QString &translateTo,
		Fn<bool()> cancelled,
		Fn<void()> checkpoint,
		Fn<void(int)> progress,
		Fn<void(const AyuCopy::FileProgress &)> fileProgress = nullptr) {
	const auto result = AyuCopy::CopyItemsSync(
		session,
		items,
		action.history->peer,
		action.replyTo.topicRootId,
		{
			.translateTo = translateTo,
			.cancelled = std::move(cancelled),
			.checkpoint = std::move(checkpoint),
			.progress = std::move(progress),
			.fileProgress = std::move(fileProgress),
			.log = [](const QString &text) { CloneLog(text); },
		});
	CloneLog(u"  Copy: %1 sent, %2 failed, %3 ignored, %4 in memory"_q
		.arg(result.sent)
		.arg(result.failed)
		.arg(result.skipped)
		.arg(result.relayed));
	return { result.sent, result.failed };
}

int ForwardItemsWithRetry(
		not_null<Main::Session*> session,
		const std::vector<not_null<HistoryItem*>> &items,
		const Api::SendAction &action,
		Data::ForwardOptions options,
		int maxRetries,
		Fn<bool()> cancelled = nullptr,
		Fn<void()> checkpoint = nullptr,
		Fn<void(const AyuCopy::FileProgress &)> fileProgress = nullptr) {
	CloneLog(u"ForwardItemsWithRetry: %1 items, topicRoot=%2"_q
		.arg(items.size())
		.arg(action.replyTo.topicRootId.bare));

	// Split items: some may need AyuForward (noForwards/restricted),
	// others can use fast normal forward.
	const auto peerNeedsAyu =
		AyuForward::isFullAyuForwardNeeded(items.front());

	if (peerNeedsAyu) {
		CloneLog(u"  Peer is noForwards: copying without download"_q);
		return CopyWithoutDownload(
			session,
			items,
			action,
			QString(),
			cancelled,
			checkpoint,
			nullptr,
			fileProgress).sent;
	}

	// Check if individual items need AyuForward.
	auto normalItems = std::vector<not_null<HistoryItem*>>();
	auto ayuItems = std::vector<not_null<HistoryItem*>>();
	for (const auto &item : items) {
		if (AyuForward::isAyuForwardNeeded(item)) {
			ayuItems.push_back(item);
		} else {
			normalItems.push_back(item);
		}
	}

	int totalForwarded = 0;

	// Forward normal items via fast MTP forward.
	if (!normalItems.empty()) {
		CloneLog(u"  Normal forward: %1 items"_q
			.arg(normalItems.size()));

		for (int attempt = 0; attempt < maxRetries; ++attempt) {
			auto latch = std::make_shared<TimedCountDownLatch>(1);
			auto success = std::make_shared<bool>(false);

			crl::on_main([=] {
				session->api().forwardMessages(
					Data::ResolvedForwardDraft(
						normalItems, options),
					action,
					[=] {
						*success = true;
						latch->countDown();
					});
			});

			latch->await(std::chrono::minutes(10));

			if (*success) {
				CloneLog(u"  Forward OK (attempt %1)"_q
					.arg(attempt + 1));
				totalForwarded += int(normalItems.size());
				break;
			}

			CloneLog(
				u"  Forward FAILED attempt %1/%2 (timeout or error)"_q
					.arg(attempt + 1).arg(maxRetries));

			if (attempt + 1 < maxRetries) {
				CloneLog(u"  Retrying in %1ms..."_q
					.arg(kRetryDelayMs));
				std::this_thread::sleep_for(
					std::chrono::milliseconds(kRetryDelayMs));
			}
		}
	}

	// Forward restricted items via AyuForward (download + re-send).
	if (!ayuItems.empty()) {
		CloneLog(u"  Restricted items: %1, copying without download"_q
			.arg(ayuItems.size()));
		totalForwarded += CopyWithoutDownload(
			session,
			ayuItems,
			action,
			QString(),
			cancelled,
			checkpoint,
			nullptr,
			fileProgress).sent;
	}

	return totalForwarded;
}

// ============================================================
// Load messages AND forward them immediately (same pass).
// Messages stay in memory because we use them right after load.
// ============================================================
int LoadAndForwardMessages(
		not_null<Main::Session*> session,
		not_null<PeerData*> sourcePeer,
		MsgId sourceTopicRootId,
		not_null<PeerData*> destPeer,
		MsgId destTopicRootId,
		Data::ForwardOptions options,
		std::shared_ptr<DuplicateState> state) {
	CloneLog(u"=== LoadAndForwardMessages: srcTopic=%1 dstTopic=%2 ==="_q
		.arg(sourceTopicRootId.bare).arg(destTopicRootId.bare));

	auto offsetId = MsgId(0);
	int totalForwarded = 0;

	// First: load ALL IDs so we can reverse them (oldest first).
	auto allIds = std::vector<MsgId>();
	while (!state->stopRequested) {
		WaitWhilePaused(state->paused, state->stopRequested);

		auto batch = LoadMessageBatch(
			session,
			sourcePeer,
			sourceTopicRootId,
			offsetId,
			state->stopRequested);

		if (batch.ids.empty()) break;

		for (const auto &id : batch.ids) {
			allIds.push_back(id);
		}
		offsetId = batch.ids.back();

		if (batch.complete) break;
	}

	// Reverse to get chronological order.
	std::ranges::reverse(allIds);
	CloneLog(u"  Total IDs loaded: %1"_q.arg(allIds.size()));

	// Now forward in small batches, re-loading each batch
	// immediately before forwarding to ensure items are in memory.
	const auto destHistory = session->data().history(destPeer);

	for (auto offset = 0;
			offset < int(allIds.size()) && !state->stopRequested;
			offset += kForwardBatchLimit) {
		WaitWhilePaused(state->paused, state->stopRequested);
		if (state->stopRequested) break;

		const auto end = std::min(
			offset + kForwardBatchLimit,
			int(allIds.size()));

		// Re-load this batch of messages to ensure they're in memory.
		// We do this by requesting them from the server again.
		auto batchIds = std::vector<MsgId>();
		for (auto j = offset; j < end; ++j) {
			batchIds.push_back(allIds[j]);
		}

		// Ensure messages are loaded: fetch them via search with
		// a tight range around our IDs. We use the first ID as offset
		// and load a page - ParseHistoryResult adds them to session.
		{
			auto latch = std::make_shared<TimedCountDownLatch>(1);
			crl::on_main([=] {
				using Flag = MTPmessages_Search::Flag;
				auto flags = base::flags<Flag>();
				if (sourceTopicRootId) {
					flags = Flag::f_top_msg_id;
				}
				// Load with offset just above our first needed message.
				// We add 1 because the offset_id message is excluded.
				const auto searchOffset = MsgId(
					batchIds.back().bare + 1);
				session->api().request(MTPmessages_Search(
					MTP_flags(flags),
					sourcePeer->input(),
					MTP_string(),
					MTP_inputPeerEmpty(),
					MTPInputPeer(),
					MTPVector<MTPReaction>(),
					MTP_int(sourceTopicRootId.bare),
					MTP_inputMessagesFilterEmpty(),
					MTP_int(0),
					MTP_int(0),
					MTP_int(searchOffset.bare),
					MTP_int(0),
					MTP_int(int(batchIds.size())),
					MTP_int(0),
					MTP_int(0),
					MTP_long(0)
				)).done([=](const MTPmessages_Messages &result) {
					// ParseHistoryResult adds messages to session.
					[[maybe_unused]] const auto parsed =
					Api::ParseHistoryResult(
						sourcePeer,
						searchOffset,
						Data::LoadDirection::Before,
						result);
					latch->countDown();
				}).fail([=](const MTP::Error &) {
					latch->countDown();
				}).send();
			});
			latch->await(std::chrono::minutes(5));
		}

		// Now resolve items from session (should be fresh in memory).
		auto items = std::vector<not_null<HistoryItem*>>();
		int resolvedCount = 0;
		int missingCount = 0;
		for (const auto &id : batchIds) {
			if (const auto item = session->data().message(
					sourcePeer->id, id)) {
				items.push_back(item);
				resolvedCount++;
			} else {
				missingCount++;
			}
		}

		CloneLog(u"  Batch offset=%1: %2 requested, %3 resolved, %4 missing"_q
			.arg(offset).arg(batchIds.size())
			.arg(resolvedCount).arg(missingCount));

		if (items.empty()) {
			CloneLog(u"  SKIPPING entire batch (0 items resolved)"_q);
			state->skippedMessages += int(batchIds.size());
			continue;
		}

		auto action = Api::SendAction(destHistory);
		action.replyTo.topicRootId = destTopicRootId;
		action.clearDraft = false;

		const auto cancelled = [=] {
			return state->stopRequested.load();
		};
		const auto checkpoint = [=] {
			WaitWhilePaused(state->paused, state->stopRequested);
		};
		const auto fileProgress = [=](const AyuCopy::FileProgress &file) {
			auto lock = std::lock_guard(state->fileMutex);
			state->file = file;
		};
		const auto progress = [=](int count) {
			state->sentMessages += count;
			auto lock = std::lock_guard(state->fileMutex);
			state->file = AyuCopy::FileProgress();
		};
		if (!state->translateLang.isEmpty()) {
			const auto counts = CopyWithoutDownload(
				session,
				items,
				action,
				state->translateLang,
				cancelled,
				checkpoint,
				progress,
				fileProgress);
			totalForwarded += counts.sent;
			state->skippedMessages += counts.failed;
		} else {
			const auto forwarded = ForwardItemsWithRetry(
				session,
				items,
				action,
				options,
				kMaxRetries,
				cancelled,
				checkpoint,
				fileProgress);
			{
				auto lock = std::lock_guard(state->fileMutex);
				state->file = AyuCopy::FileProgress();
			}

			if (forwarded > 0) {
				totalForwarded += forwarded;
				state->sentMessages += forwarded;
			}
			if (forwarded < int(items.size()) && !state->stopRequested) {
				state->skippedMessages += int(items.size()) - forwarded;
			}
		}

		// Delay between batches to avoid FLOOD_WAIT.
		if (offset + kForwardBatchLimit < int(allIds.size())) {
			std::this_thread::sleep_for(
				std::chrono::milliseconds(kInterBatchDelayMs));
		}
	}

	return totalForwarded;
}

// ============================================================
// Count messages in a topic (single API call with limit=1).
// ============================================================
int CountMessagesInTopic(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		MsgId topicRootId,
		const std::atomic<bool> &stopRequested) {
	if (stopRequested) return 0;

	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto count = std::make_shared<int>(0);

	crl::on_main([=] {
		using Flag = MTPmessages_Search::Flag;
		auto flags = base::flags<Flag>();
		if (topicRootId) {
			flags = Flag::f_top_msg_id;
		}
		session->api().request(MTPmessages_Search(
			MTP_flags(flags),
			peer->input(),
			MTP_string(),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(topicRootId.bare),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(1),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			result.match([=](const MTPDmessages_messages &data) {
				*count = int(data.vmessages().v.size());
			}, [=](const MTPDmessages_messagesSlice &data) {
				*count = data.vcount().v;
			}, [=](const MTPDmessages_channelMessages &data) {
				*count = data.vcount().v;
			}, [=](const MTPDmessages_messagesNotModified &data) {
				*count = data.vcount().v;
			});
			latch->countDown();
		}).fail([=](const MTP::Error &) {
			latch->countDown();
		}).send();
	});

	latch->await(std::chrono::minutes(2));
	return *count;
}

// ============================================================
// Load all forum topics (paginated).
// ============================================================
std::vector<TopicInfo> LoadTopics(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		const std::atomic<bool> &stopRequested) {
	auto result = std::vector<TopicInfo>();
	auto offsetDate = int32(0);
	auto offsetId = int32(0);
	auto offsetTopic = int32(0);

	while (!stopRequested) {
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		auto batch = std::make_shared<std::vector<TopicInfo>>();
		auto lastDate = std::make_shared<int32>(0);
		auto lastTopicId = std::make_shared<int32>(0);

		crl::on_main([=] {
			session->api().request(MTPmessages_GetForumTopics(
				MTP_flags(0),
				peer->input(),
				MTP_string(),
				MTP_int(offsetDate),
				MTP_int(offsetId),
				MTP_int(offsetTopic),
				MTP_int(kTopicsPageLimit)
			)).done([=](const MTPmessages_ForumTopics &response) {
				response.match([&](const MTPDmessages_forumTopics &data) {
					for (const auto &topic : data.vtopics().v) {
						topic.match([&](const MTPDforumTopic &t) {
							batch->push_back({
								.rootId = MsgId(t.vid().v),
								.title = qs(t.vtitle()),
								.iconColor = t.vicon_color().v,
								.iconEmojiId = t.vicon_emoji_id()
									? t.vicon_emoji_id()->v
									: uint64(0),
							});
							*lastDate = t.vdate().v;
							*lastTopicId = t.vid().v;
						}, [](const MTPDforumTopicDeleted &) {
						});
					}
				});
				latch->countDown();
			}).fail([=](const MTP::Error &) {
				latch->countDown();
			}).send();
		});

		latch->await(std::chrono::minutes(2));

		if (batch->empty()) {
			break;
		}

		for (const auto &t : *batch) {
			result.push_back(t);
		}

		offsetDate = *lastDate;
		offsetTopic = *lastTopicId;

		if (int(batch->size()) < kTopicsPageLimit) {
			break;
		}
	}

	return result;
}

// ============================================================
// Create a forum topic (sync).
// ============================================================
MsgId CreateTopicSyncInner(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		const TopicInfo &info,
		bool useEmoji) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto createdId = std::make_shared<MsgId>(MsgId(0));
	auto errorType = std::make_shared<QString>();

	crl::on_main([=] {
		using Flag = MTPmessages_CreateForumTopic::Flag;
		auto flags = base::flags<Flag>(Flag::f_icon_color);
		const auto emojiId = (useEmoji && info.iconEmojiId)
			? info.iconEmojiId
			: uint64(0);
		if (emojiId) {
			flags = flags | Flag::f_icon_emoji_id;
		}
		session->api().request(MTPmessages_CreateForumTopic(
			MTP_flags(flags),
			peer->input(),
			MTP_string(info.title),
			MTP_int(info.iconColor),
			MTP_long(emojiId),
			MTP_long(base::RandomValue<uint64>()),
			MTPInputPeer()
		)).done([=](const MTPUpdates &result) {
			session->api().applyUpdates(result);
			result.match([=](const MTPDupdates &data) {
				for (const auto &update : data.vupdates().v) {
					update.match([=](
							const MTPDupdateNewChannelMessage &u) {
						const auto &msg = u.vmessage();
						msg.match([=](const MTPDmessageService &s) {
							*createdId = MsgId(s.vid().v);
						}, [](const auto &) {});
					}, [](const auto &) {});
				}
			}, [](const auto &) {});
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			*errorType = error.type();
			CloneLog(u"  CreateTopic FAIL: %1 (emoji=%2)"_q
				.arg(error.type())
				.arg(useEmoji ? u"yes"_q : u"no"_q));
			latch->countDown();
		}).send();
	});

	latch->await(std::chrono::minutes(5));
	return *createdId;
}

MsgId CreateTopicSync(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		const TopicInfo &info) {
	// Try with emoji first.
	auto id = CreateTopicSyncInner(session, peer, info, true);
	if (id) return id;

	// If failed (likely PREMIUM_ACCOUNT_REQUIRED), retry without emoji.
	if (info.iconEmojiId) {
		CloneLog(u"  Retrying topic '%1' without emoji..."_q
			.arg(info.title));
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		id = CreateTopicSyncInner(session, peer, info, false);
	}
	return id;
}

// ============================================================
// Create a channel/supergroup (sync).
// ============================================================
PeerData *CreateChannelSync(
		not_null<Main::Session*> session,
		const QString &title,
		const QString &about,
		bool isMegagroup,
		bool isForum) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto created = std::make_shared<PeerData*>(nullptr);

	crl::on_main([=] {
		using Flag = MTPchannels_CreateChannel::Flag;
		auto flags = base::flags<Flag>();
		if (isMegagroup) {
			flags = flags | Flag::f_megagroup;
		} else {
			flags = flags | Flag::f_broadcast;
		}
		if (isForum) {
			flags = flags | Flag::f_forum;
		}
		session->api().request(MTPchannels_CreateChannel(
			MTP_flags(flags),
			MTP_string(title),
			MTP_string(about),
			MTPInputGeoPoint(),
			MTP_string(),
			MTP_int(0)
		)).done([=](const MTPUpdates &result) {
			session->api().applyUpdates(result);
			result.match([=](const MTPDupdates &data) {
				for (const auto &chat : data.vchats().v) {
					chat.match([=](const MTPDchannel &c) {
						*created = session->data().channel(c.vid().v);
					}, [](const auto &) {});
				}
			}, [](const auto &) {});
			latch->countDown();
		}).fail([=](const MTP::Error &) {
			latch->countDown();
		}).send();
	});

	latch->await(std::chrono::minutes(5));
	return *created;
}

// ============================================================
// Enumerate: count topics and messages before cloning.
// ============================================================
void EnumerateGroupContents(
		not_null<Main::Session*> session,
		not_null<PeerData*> sourcePeer,
		std::shared_ptr<DuplicateState> state) {
	state->phase = DuplicateState::Phase::Enumerating;

	const auto channel = sourcePeer->asChannel();
	const auto isForum = channel && channel->isForum();

	if (isForum) {
		const auto topics = LoadTopics(
			session,
			sourcePeer,
			state->stopRequested);

		state->totalTopics = int(topics.size());

		int totalMsgs = 0;
		for (const auto &topic : topics) {
			if (state->stopRequested) return;

			const auto count = CountMessagesInTopic(
				session,
				sourcePeer,
				topic.rootId,
				state->stopRequested);

			state->topics.push_back(topic);
			state->topicMessageCounts.push_back(count);
			totalMsgs += count;
			state->enumeratedTopics++;
		}

		// Count General topic if not in the list.
		if (!state->stopRequested) {
			bool hasGeneral = false;
			for (const auto &t : state->topics) {
				if (t.rootId == MsgId(1)) {
					hasGeneral = true;
					break;
				}
			}
			if (!hasGeneral) {
				const auto generalCount = CountMessagesInTopic(
					session,
					sourcePeer,
					MsgId(1),
					state->stopRequested);
				state->generalTopicMessages = generalCount;
				totalMsgs += generalCount;
			}
		}

		state->totalMessages = totalMsgs;
	} else {
		const auto count = CountMessagesInTopic(
			session,
			sourcePeer,
			MsgId(0),
			state->stopRequested);
		state->totalMessages = count;
	}

	state->enumerationDone = true;
}

// ============================================================
// Build progress text for display.
// ============================================================
QString BuildProgressText(const std::shared_ptr<DuplicateState> &state) {
	const auto phase = state->phase.load();
	const auto sent = state->sentMessages.load();
	const auto total = state->totalMessages.load();
	const auto topics = state->processedTopics.load();
	const auto totalT = state->totalTopics.load();
	const auto skipped = state->skippedMessages.load();

	QString text;
	switch (phase) {
	case DuplicateState::Phase::CreatingGroup:
		text = u"Creating group..."_q;
		break;
	case DuplicateState::Phase::CreatingTopics:
		text = u"Creating topics: %1/%2"_q.arg(topics).arg(totalT);
		break;
	case DuplicateState::Phase::Forwarding: {
		QString topicName;
		{
			auto lock = std::lock_guard(state->currentTopicMutex);
			topicName = state->currentTopicName;
		}
		const auto pct = (total > 0)
			? int(sent * 100 / total)
			: 0;
		text = u"Cloning: %1/%2 (%3%)"_q
			.arg(sent).arg(total).arg(pct);
		if (!topicName.isEmpty()) {
			text += u" \u2014 "_q + topicName;
		}
		if (skipped > 0) {
			text += u" [%1 skipped]"_q.arg(skipped);
		}
		{
			auto lock = std::lock_guard(state->fileMutex);
			const auto &file = state->file;
			if (!file.name.isEmpty() && file.total > 0) {
				text += u"\n%1: %2 / %3 (%4%)"_q
					.arg(file.name)
					.arg(AyuCopy::FormatBytes(file.done))
					.arg(AyuCopy::FormatBytes(file.total))
					.arg(file.done * 100 / file.total);
				if (file.bytesPerSecond > 0) {
					text += u" \u2022 %1/s"_q
						.arg(AyuCopy::FormatBytes(file.bytesPerSecond));
				}
			}
		}
		const auto startMs = state->startTimeMs.load();
		if (sent > 0 && startMs > 0) {
			const auto elapsed = crl::now() - startMs;
			const auto remaining =
				(total - sent) * (elapsed / sent);
			const auto secs = int(remaining / 1000);
			if (secs < 60) {
				text += u" (ETA: %1s)"_q.arg(secs);
			} else {
				text += u" (ETA: %1m %2s)"_q
					.arg(secs / 60).arg(secs % 60);
			}
		}
		break;
	}
	case DuplicateState::Phase::Verifying:
		text = u"Verifying clone..."_q;
		break;
	case DuplicateState::Phase::Finished:
		text = u"Cloning complete!"_q;
		break;
	case DuplicateState::Phase::Failed:
		text = u"Cloning failed."_q;
		break;
	default:
		text = u"Cloning..."_q;
		break;
	}
	return text;
}

// ============================================================
// Post-clone verification: compare source vs destination.
// ============================================================
void VerifyClone(
		not_null<Main::Session*> session,
		not_null<PeerData*> sourcePeer,
		not_null<PeerData*> destPeer,
		std::shared_ptr<DuplicateState> state) {
	state->phase = DuplicateState::Phase::Verifying;
	CloneLog(u"========================================="_q);
	CloneLog(u"VERIFICATION START"_q);

	const auto channel = sourcePeer->asChannel();
	const auto isForum = channel && channel->isForum();

	auto result = DuplicateState::VerifyResult();

	if (isForum) {
		// Load source topics.
		const auto srcTopics = LoadTopics(
			session, sourcePeer, state->stopRequested);
		result.srcTopics = int(srcTopics.size());

		// Load dest topics.
		const auto dstTopics = LoadTopics(
			session, destPeer, state->stopRequested);
		result.dstTopics = int(dstTopics.size());

		CloneLog(u"  Source topics: %1"_q.arg(result.srcTopics));
		CloneLog(u"  Dest topics: %1"_q.arg(result.dstTopics));

		// Build dest topic map by title.
		auto dstByTitle = base::flat_map<QString, MsgId>();
		for (const auto &t : dstTopics) {
			dstByTitle[t.title] = t.rootId;
		}

		int totalSrcMsgs = 0;
		int totalDstMsgs = 0;
		auto generalSeen = false;
		if (state->topicsFiltered) {
			result.srcTopics = int(state->selectedTopicRoots.size());
		}

		for (const auto &srcTopic : srcTopics) {
			if (state->stopRequested) return;
			if (state->topicsFiltered
				&& !state->selectedTopicRoots.contains(srcTopic.rootId)) {
				continue;
			}
			if (srcTopic.rootId == MsgId(1)) {
				generalSeen = true;
			}

			const auto srcCount = CountMessagesInTopic(
				session, sourcePeer, srcTopic.rootId,
				state->stopRequested);
			totalSrcMsgs += srcCount;

			const auto it = dstByTitle.find(srcTopic.title);
			if (it == dstByTitle.end()) {
				result.missingTopics.push_back(srcTopic.title);
				CloneLog(u"  MISSING topic: '%1' (%2 msgs)"_q
					.arg(srcTopic.title).arg(srcCount));
				continue;
			}

			const auto dstCount = CountMessagesInTopic(
				session, destPeer, it->second,
				state->stopRequested);
			totalDstMsgs += dstCount;

			if (srcCount != dstCount) {
				result.topicDiffs.push_back({
					srcTopic.title, srcCount, dstCount });
				CloneLog(u"  DIFF '%1': src=%2 dst=%3 (-%4)"_q
					.arg(srcTopic.title)
					.arg(srcCount).arg(dstCount)
					.arg(srcCount - dstCount));
			} else {
				CloneLog(u"  OK '%1': %2 msgs"_q
					.arg(srcTopic.title).arg(srcCount));
			}
		}

		// Check General topic.
		const auto checkGeneral = !generalSeen
			&& (!state->topicsFiltered
				|| state->selectedTopicRoots.contains(MsgId(1)));
		const auto srcGeneral = checkGeneral
			? CountMessagesInTopic(
				session, sourcePeer, MsgId(1), state->stopRequested)
			: 0;
		const auto dstGeneral = checkGeneral
			? CountMessagesInTopic(
				session, destPeer, MsgId(1), state->stopRequested)
			: 0;
		totalSrcMsgs += srcGeneral;
		totalDstMsgs += dstGeneral;
		if (srcGeneral != dstGeneral) {
			result.topicDiffs.push_back({
				u"General"_q, srcGeneral, dstGeneral });
			CloneLog(u"  DIFF 'General': src=%1 dst=%2"_q
				.arg(srcGeneral).arg(dstGeneral));
		}

		result.srcMessages = totalSrcMsgs;
		result.dstMessages = totalDstMsgs;
	} else {
		// Non-forum: just compare total message count.
		result.srcMessages = CountMessagesInTopic(
			session, sourcePeer, MsgId(0), state->stopRequested);
		result.dstMessages = CountMessagesInTopic(
			session, destPeer, MsgId(0), state->stopRequested);
	}

	CloneLog(u"  Total src messages: %1"_q.arg(result.srcMessages));
	CloneLog(u"  Total dst messages: %1"_q.arg(result.dstMessages));
	CloneLog(u"  Missing topics: %1"_q
		.arg(result.missingTopics.size()));
	CloneLog(u"  Topics with diffs: %1"_q
		.arg(result.topicDiffs.size()));

	const auto pct = (result.srcMessages > 0)
		? int(result.dstMessages * 100 / result.srcMessages)
		: 100;
	CloneLog(u"  Clone completeness: %1%%"_q.arg(pct));
	CloneLog(u"========================================="_q);

	{
		auto lock = std::lock_guard(state->verifyMutex);
		state->verifyResult = std::move(result);
	}
	state->verifyDone = true;
}

// ============================================================
// Main cloning implementation.
// Uses LoadAndForwardMessages to avoid memory eviction.
// ============================================================
void DuplicateGroupImpl(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer,
		std::shared_ptr<DuplicateState> state,
		Data::ForwardOptions options) {
	CloneLogOpen();
	CloneLog(u"========================================="_q);
	CloneLog(u"DuplicateGroupImpl START"_q);
	CloneLog(u"Source: %1 (id=%2)"_q
		.arg(sourcePeer->name())
		.arg(sourcePeer->id.value));
	CloneLog(u"Options: hideSender=%1"_q
		.arg(options == Data::ForwardOptions::NoSenderNames
			? u"yes"_q : u"no"_q));
	CloneLog(u"Source protected (noForwards): %1"_q
		.arg(sourcePeer->isAyuNoForwards() ? u"YES"_q : u"no"_q));
	CloneLog(u"Options: translateTo=%1"_q
		.arg(state->translateLang.isEmpty()
			? u"(none)"_q
			: state->translateLang));
	CloneLog(u"Total messages to clone: %1"_q
		.arg(state->totalMessages.load()));
	CloneLog(u"Total topics: %1"_q
		.arg(state->totalTopics.load()));
	CloneLog(u"========================================="_q);

	const auto session = &controller->session();
	const auto channel = sourcePeer->asChannel();
	const auto isMegagroup = channel && channel->isMegagroup();
	const auto isForum = channel && channel->isForum();
	const auto title = sourcePeer->name() + u" (copy)"_q;

	auto about = QString();
	if (channel) {
		about = channel->about();
	}

	// Phase 1: Create the destination group.
	state->phase = DuplicateState::Phase::CreatingGroup;
	CloneLog(u"Phase 1: Creating group '%1'..."_q.arg(title));

	const auto newPeer = CreateChannelSync(
		session,
		title,
		about,
		isMegagroup,
		isForum);

	if (!newPeer) {
		CloneLog(u"FATAL: Failed to create group!"_q);
		CloneLogClose();
		state->phase = DuplicateState::Phase::Failed;
		state->running = false;
		crl::on_main([=] {
			controller->showToast(u"Failed to create group."_q);
		});
		return;
	}

	CloneLog(u"Group created: id=%1"_q.arg(newPeer->id.value));

	if (isForum && !state->topics.empty()) {
		// Phase 2: Create topics.
		CloneLog(u"Phase 2: Creating %1 topics..."_q
			.arg(state->topics.size()));
		state->phase = DuplicateState::Phase::CreatingTopics;
		state->processedTopics = 0;

		auto newTopicIds = std::vector<MsgId>(
			state->topics.size(),
			MsgId(0));

		for (size_t i = 0; i < state->topics.size(); ++i) {
			if (state->stopRequested) break;
			WaitWhilePaused(state->paused, state->stopRequested);

			const auto &topicInfo = state->topics[i];

			if (topicInfo.rootId == MsgId(1)) {
				newTopicIds[i] = MsgId(1);
				state->processedTopics++;
				continue;
			}

			newTopicIds[i] = CreateTopicSync(
				session,
				newPeer,
				topicInfo);
			CloneLog(u"  Topic '%1' created -> newId=%2"_q
				.arg(topicInfo.title)
				.arg(newTopicIds[i].bare));
			state->processedTopics++;

			// Small delay between topic creation.
			std::this_thread::sleep_for(
				std::chrono::milliseconds(500));
		}

		// Phase 3: Forward messages topic by topic.
		CloneLog(u"Phase 3: Forwarding messages..."_q);
		state->phase = DuplicateState::Phase::Forwarding;
		state->startTimeMs = crl::now();
		state->sentMessages = 0;

		for (size_t i = 0; i < state->topics.size(); ++i) {
			if (state->stopRequested) {
				CloneLog(u"  STOP requested at topic %1"_q
					.arg(i));
				break;
			}
			if (!newTopicIds[i]) {
				CloneLog(u"  Skipping topic %1 (no dest id)"_q
					.arg(i));
				continue;
			}

			const auto &topicInfo = state->topics[i];
			const auto newRootId = newTopicIds[i];

			CloneLog(u"  --- Topic %1/%2: '%3' (srcRoot=%4 -> dstRoot=%5) ---"_q
				.arg(i + 1)
				.arg(state->topics.size())
				.arg(topicInfo.title)
				.arg(topicInfo.rootId.bare)
				.arg(newRootId.bare));

			{
				auto lock = std::lock_guard(state->currentTopicMutex);
				state->currentTopicName = topicInfo.title;
			}

			LoadAndForwardMessages(
				session,
				sourcePeer,
				topicInfo.rootId,
				newPeer,
				newRootId,
				options,
				state);

			CloneLog(u"  Topic '%1' done. Total sent so far: %2"_q
				.arg(topicInfo.title)
				.arg(state->sentMessages.load()));
		}

		// Forward General topic if not in the list.
		if (!state->stopRequested
				&& state->generalTopicMessages > 0) {
			CloneLog(u"  --- General topic ---"_q);
			{
				auto lock = std::lock_guard(state->currentTopicMutex);
				state->currentTopicName = u"General"_q;
			}

			LoadAndForwardMessages(
				session,
				sourcePeer,
				MsgId(1),
				newPeer,
				MsgId(1),
				options,
				state);
		}
	} else {
		// Non-forum: forward all messages directly.
		CloneLog(u"Non-forum: forwarding all messages..."_q);
		state->phase = DuplicateState::Phase::Forwarding;
		state->startTimeMs = crl::now();
		state->sentMessages = 0;

		LoadAndForwardMessages(
			session,
			sourcePeer,
			MsgId(0),
			newPeer,
			MsgId(0),
			options,
			state);
	}

	const auto finalSent = state->sentMessages.load();
	const auto finalSkipped = state->skippedMessages.load();
	CloneLog(u"========================================="_q);
	CloneLog(u"FORWARDING FINISHED"_q);
	CloneLog(u"  Sent: %1"_q.arg(finalSent));
	CloneLog(u"  Skipped: %1"_q.arg(finalSkipped));
	CloneLog(u"  Stop requested: %1"_q
		.arg(state->stopRequested ? u"yes"_q : u"no"_q));
	CloneLog(u"========================================="_q);

	// Run verification (compare source vs dest).
	if (!state->stopRequested && newPeer) {
		VerifyClone(session, sourcePeer, newPeer, state);
	}

	CloneLogClose();

	if (state->stopRequested) {
		state->phase = DuplicateState::Phase::Failed;
	} else {
		state->phase = DuplicateState::Phase::Finished;
	}
	state->running = false;

	crl::on_main([=] {
		const auto sent = state->sentMessages.load();
		const auto skipped = state->skippedMessages.load();

		if (state->stopRequested) {
			controller->showToast(
				u"Cloning cancelled. %1 messages forwarded."_q
					.arg(sent));
		} else {
			auto msg = u"Group duplicated! %1 messages forwarded."_q
				.arg(sent);
			if (skipped > 0) {
				msg += u" (%1 skipped)"_q.arg(skipped);
			}
			controller->showToast(msg);
		}

		controller->showPeerHistory(
			newPeer,
			Window::SectionShow::Way::Forward);
	});
}

struct TopicChoice {
	MsgId rootId = 0;
	QString title;
	int messages = 0;
	bool selected = true;
};

void ShowTopicSelectionBox(
		std::shared_ptr<Ui::Show> show,
		std::shared_ptr<std::vector<TopicChoice>> choices,
		Fn<void()> saved) {
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Topics to clone"_q));

		const auto boxes = std::make_shared<std::vector<Ui::Checkbox*>>();
		const auto setAll = [=](bool value) {
			for (const auto checkbox : *boxes) {
				checkbox->setChecked(value);
			}
		};
		Settings::AddButtonWithIcon(
			box->verticalLayout(),
			rpl::single(u"Select all"_q),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] { setAll(true); });
		Settings::AddButtonWithIcon(
			box->verticalLayout(),
			rpl::single(u"Deselect all"_q),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] { setAll(false); });

		for (const auto &choice : *choices) {
			boxes->push_back(box->addRow(
				object_ptr<Ui::Checkbox>(
					box,
					u"%1 (%2)"_q.arg(choice.title).arg(choice.messages),
					choice.selected,
					st::defaultBoxCheckbox),
				style::margins(
					st::boxRowPadding.left(),
					st::boxRowPadding.left() / 2,
					st::boxRowPadding.right(),
					st::boxRowPadding.left() / 2)));
		}

		box->addButton(rpl::single(u"Save"_q), [=] {
			for (auto i = 0; i != int(boxes->size()); ++i) {
				(*choices)[i].selected = (*boxes)[i]->checked();
			}
			const auto callback = saved;
			box->closeBox();
			callback();
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] {
			box->closeBox();
		});
	}));
}

} // namespace

// ============================================================
// Public API: ForwardAllMessages
// ============================================================
void ForwardAllMessages(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer,
		not_null<Data::Thread*> destThread,
		MsgId topicRootId,
		Data::ForwardOptions options) {
	const auto session = &controller->session();

	crl::async([=] {
		std::atomic<bool> stopRequested = false;

		auto offsetId = MsgId(0);
		auto allIds = std::vector<MsgId>();

		// Load all message IDs.
		while (!stopRequested) {
			auto batch = LoadMessageBatch(
				session,
				sourcePeer,
				topicRootId,
				offsetId,
				stopRequested);
			if (batch.ids.empty()) break;
			for (const auto &id : batch.ids) {
				allIds.push_back(id);
			}
			offsetId = batch.ids.back();
			if (batch.complete) break;
		}

		std::ranges::reverse(allIds);

		if (allIds.empty()) return;

		const auto toHistory = destThread->owningHistory();
		const auto destTopicRootId = destThread->asTopic()
			? destThread->asTopic()->rootId()
			: MsgId(0);

		int sent = 0;
		for (auto offset = 0;
				offset < int(allIds.size());
				offset += kForwardBatchLimit) {
			// Re-load batch to ensure items are in memory.
			auto batchIds = std::vector<MsgId>();
			const auto end = std::min(
				offset + kForwardBatchLimit,
				int(allIds.size()));
			for (auto j = offset; j < end; ++j) {
				batchIds.push_back(allIds[j]);
			}

			// Reload messages into session.
			{
				auto latch = std::make_shared<TimedCountDownLatch>(1);
				crl::on_main([=] {
					using Flag = MTPmessages_Search::Flag;
					auto flags = base::flags<Flag>();
					if (topicRootId) {
						flags = Flag::f_top_msg_id;
					}
					const auto searchOff = MsgId(
						batchIds.back().bare + 1);
					session->api().request(MTPmessages_Search(
						MTP_flags(flags),
						sourcePeer->input(),
						MTP_string(),
						MTP_inputPeerEmpty(),
						MTPInputPeer(),
						MTPVector<MTPReaction>(),
						MTP_int(topicRootId.bare),
						MTP_inputMessagesFilterEmpty(),
						MTP_int(0),
						MTP_int(0),
						MTP_int(searchOff.bare),
						MTP_int(0),
						MTP_int(int(batchIds.size())),
						MTP_int(0),
						MTP_int(0),
						MTP_long(0)
					)).done([=](const MTPmessages_Messages &result) {
						[[maybe_unused]] const auto parsed =
						Api::ParseHistoryResult(
							sourcePeer,
							searchOff,
							Data::LoadDirection::Before,
							result);
						latch->countDown();
					}).fail([=](const MTP::Error &) {
						latch->countDown();
					}).send();
				});
				latch->await(std::chrono::minutes(5));
			}

			auto items = std::vector<not_null<HistoryItem*>>();
			for (const auto &id : batchIds) {
				if (const auto item = session->data().message(
						sourcePeer->id, id)) {
					items.push_back(item);
				}
			}

			if (!items.empty()) {
				auto action = Api::SendAction(toHistory);
				action.replyTo.topicRootId = destTopicRootId;
				action.clearDraft = false;

				const auto forwarded = ForwardItemsWithRetry(
					session,
					items,
					action,
					options,
					kMaxRetries);
				sent += forwarded;
			}

			if (offset + kForwardBatchLimit < int(allIds.size())) {
				std::this_thread::sleep_for(
					std::chrono::milliseconds(kInterBatchDelayMs));
			}
		}

		crl::on_main([=] {
			controller->showToast(
				u"Forwarded %1 messages."_q.arg(sent));
		});
	});
}

// ============================================================
// Public API: ForwardEntireTopic
// ============================================================
void ForwardEntireTopic(
		not_null<Window::SessionController*> controller,
		not_null<Data::ForumTopic*> topic,
		not_null<Data::Thread*> destThread) {
	ForwardAllMessages(
		controller,
		topic->peer(),
		destThread,
		topic->rootId());
}

// ============================================================
// Public API: ShowForwardAllBox
// ============================================================
void ShowForwardAllBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer,
		MsgId topicRootId) {
	const auto weak = base::make_weak(controller);
	Window::ShowChooseRecipientBox(
		controller,
		[=](not_null<Data::Thread*> thread) -> bool {
			if (const auto strong = weak.get()) {
				strong->show(Ui::MakeConfirmBox({
					.text = u"Forward all messages from \"%1\" to \"%2\"?"_q
						.arg(sourcePeer->name())
						.arg(thread->peer()->name()),
					.confirmed = [=](Fn<void()> &&close) {
						ForwardAllMessages(
							strong,
							sourcePeer,
							thread,
							topicRootId);
						close();
					},
					.confirmText = u"Forward All"_q,
				}));
			}
			return true;
		},
		rpl::single(u"Forward all messages to..."_q));
}

// ============================================================
// Non-modal progress window for cloning.
// Can be minimized to taskbar while cloning continues.
// ============================================================
class CloneProgressWindow final : public QWidget {
public:
	CloneProgressWindow(
			std::shared_ptr<DuplicateState> state,
			QWidget *parent = nullptr)
	: QWidget(parent, Qt::Window | Qt::WindowMinimizeButtonHint
		| Qt::WindowCloseButtonHint)
	, _state(state) {
		setWindowTitle(u"Clone Progress"_q);
		setFixedSize(420, 200);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(16, 16, 16, 16);
		layout->setSpacing(10);

		_statusLabel = new QLabel(u"Starting..."_q, this);
		_statusLabel->setWordWrap(true);
		_statusLabel->setStyleSheet(
			u"color: #e0e0e0; font-size: 13px;"_q);
		layout->addWidget(_statusLabel);

		_progressBar = new QProgressBar(this);
		_progressBar->setRange(0, 1000);
		_progressBar->setValue(0);
		_progressBar->setTextVisible(true);
		_progressBar->setStyleSheet(
			u"QProgressBar { border: 1px solid #555; border-radius: 4px; "
			"background: #2b2b2b; text-align: center; color: #e0e0e0; "
			"height: 22px; } "
			"QProgressBar::chunk { background: #64b4ff; "
			"border-radius: 3px; }"_q);
		layout->addWidget(_progressBar);

		_etaLabel = new QLabel(this);
		_etaLabel->setStyleSheet(
			u"color: #999; font-size: 11px;"_q);
		layout->addWidget(_etaLabel);

		auto *btnLayout = new QHBoxLayout();
		btnLayout->setSpacing(8);

		_pauseBtn = new QPushButton(u"Pause"_q, this);
		_pauseBtn->setStyleSheet(
			u"QPushButton { background: #3a3a4a; color: #e0e0e0; "
			"border: 1px solid #555; border-radius: 4px; "
			"padding: 6px 16px; } "
			"QPushButton:hover { background: #4a4a5a; }"_q);
		connect(_pauseBtn, &QPushButton::clicked, this, [this] {
			if (_state->paused) {
				_state->paused = false;
				_pauseBtn->setText(u"Pause"_q);
			} else {
				_state->paused = true;
				_pauseBtn->setText(u"Continue"_q);
			}
		});
		btnLayout->addWidget(_pauseBtn);

		_cancelBtn = new QPushButton(u"Cancel"_q, this);
		_cancelBtn->setStyleSheet(
			u"QPushButton { background: #5a2a2a; color: #e0e0e0; "
			"border: 1px solid #855; border-radius: 4px; "
			"padding: 6px 16px; } "
			"QPushButton:hover { background: #6a3a3a; }"_q);
		connect(_cancelBtn, &QPushButton::clicked, this, [this] {
			_state->stopRequested = true;
		});
		btnLayout->addWidget(_cancelBtn);

		btnLayout->addStretch();
		layout->addLayout(btnLayout);

		// Dark theme.
		setStyleSheet(u"background: #1e1e2e;"_q);

		// Poll timer.
		_timer = new QTimer(this);
		connect(_timer, &QTimer::timeout, this, [this] {
			updateProgress();
		});
		_timer->start(400);
	}

protected:
	void closeEvent(QCloseEvent *e) override {
		if (_state->running) {
			_state->stopRequested = true;
		}
		e->accept();
		deleteLater();
	}

private:
	void updateProgress() {
		const auto phase = _state->phase.load();
		const auto total = _state->totalMessages.load();
		const auto sent = _state->sentMessages.load();

		_statusLabel->setText(BuildProgressText(_state));

		if (total > 0) {
			_progressBar->setValue(int(sent * 1000 / total));
			_progressBar->setFormat(
				u"%1/%2 (%p%)"_q.arg(sent).arg(total));
		}

		// ETA.
		const auto startMs = _state->startTimeMs.load();
		if (sent > 0 && startMs > 0
				&& phase == DuplicateState::Phase::Forwarding) {
			const auto elapsed = crl::now() - startMs;
			const auto remaining =
				(total - sent) * (elapsed / sent);
			const auto secs = int(remaining / 1000);
			if (secs < 60) {
				_etaLabel->setText(
					u"ETA: %1 seconds remaining"_q.arg(secs));
			} else {
				_etaLabel->setText(
					u"ETA: %1m %2s remaining"_q
						.arg(secs / 60).arg(secs % 60));
			}
		} else {
			_etaLabel->setText(QString());
		}

		// Verifying phase.
		if (phase == DuplicateState::Phase::Verifying) {
			_etaLabel->setText(u"Comparing source and destination..."_q);
			return;
		}

		// Finished.
		if (!_state->running
				&& phase != DuplicateState::Phase::Enumerating) {
			_timer->stop();
			_progressBar->setValue(1000);

			const auto skipped = _state->skippedMessages.load();
			auto doneText = u"Done! %1 messages cloned."_q
				.arg(sent);
			if (skipped > 0) {
				doneText += u" (%1 skipped)"_q.arg(skipped);
			}

			// Show verification results.
			if (_state->verifyDone) {
				auto lock = std::lock_guard(
					_state->verifyMutex);
				const auto &v = _state->verifyResult;
				const auto pct = (v.srcMessages > 0)
					? int(v.dstMessages * 100 / v.srcMessages)
					: 100;

				doneText += u"\n\nVerification: %1%% complete"_q
					.arg(pct);
				doneText += u"\nSource: %1 msgs | Dest: %2 msgs"_q
					.arg(v.srcMessages).arg(v.dstMessages);

				if (!v.missingTopics.empty()) {
					doneText += u"\nMissing topics: %1"_q
						.arg(int(v.missingTopics.size()));
				}
				if (!v.topicDiffs.empty()) {
					doneText += u"\nTopics with differences: %1"_q
						.arg(int(v.topicDiffs.size()));
					for (const auto &[name, src, dst]
							: v.topicDiffs) {
						doneText += u"\n  %1: %2→%3"_q
							.arg(name).arg(src).arg(dst);
					}
				}

				if (pct >= 100) {
					_progressBar->setStyleSheet(
						u"QProgressBar { border: 1px solid #555; "
						"border-radius: 4px; background: #2b2b2b; "
						"text-align: center; color: #e0e0e0; "
						"height: 22px; } "
						"QProgressBar::chunk { background: #4CAF50; "
						"border-radius: 3px; }"_q);
				} else if (pct >= 90) {
					_progressBar->setStyleSheet(
						u"QProgressBar { border: 1px solid #555; "
						"border-radius: 4px; background: #2b2b2b; "
						"text-align: center; color: #e0e0e0; "
						"height: 22px; } "
						"QProgressBar::chunk { background: #FFC107; "
						"border-radius: 3px; }"_q);
				} else {
					_progressBar->setStyleSheet(
						u"QProgressBar { border: 1px solid #555; "
						"border-radius: 4px; background: #2b2b2b; "
						"text-align: center; color: #e0e0e0; "
						"height: 22px; } "
						"QProgressBar::chunk { background: #F44336; "
						"border-radius: 3px; }"_q);
				}

				// Resize to fit verification text.
				setFixedHeight(280 +
					int(v.topicDiffs.size()) * 18);
			}

			_statusLabel->setText(doneText);
			_etaLabel->setText(QString());
			_pauseBtn->hide();
			_cancelBtn->setText(u"Close"_q);
			_cancelBtn->setStyleSheet(
				u"QPushButton { background: #3a3a4a; color: #e0e0e0; "
				"border: 1px solid #555; border-radius: 4px; "
				"padding: 6px 16px; } "
				"QPushButton:hover { background: #4a4a5a; }"_q);
			disconnect(_cancelBtn, nullptr, nullptr, nullptr);
			connect(_cancelBtn, &QPushButton::clicked,
				this, &QWidget::close);
		}
	}

	std::shared_ptr<DuplicateState> _state;
	QLabel *_statusLabel = nullptr;
	QProgressBar *_progressBar = nullptr;
	QLabel *_etaLabel = nullptr;
	QPushButton *_pauseBtn = nullptr;
	QPushButton *_cancelBtn = nullptr;
	QTimer *_timer = nullptr;
};

// ============================================================
// Public API: ShowDuplicateGroupBox
// Uses GenericBox for setup, then non-modal window for progress.
// ============================================================
void ShowDuplicateGroupBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer) {
	const auto channel = sourcePeer->asChannel();
	const auto isForum = channel && channel->isForum();

	auto state = std::make_shared<DuplicateState>();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Duplicate Group"_q));

		auto descText = u"Create a copy of \"%1\""_q
			.arg(sourcePeer->name());
		if (isForum) {
			descText += u" with all topics and messages."_q;
		} else {
			descText += u" with all messages."_q;
		}

		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			descText,
			st::boxLabel));

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				u"Enumerating contents..."_q,
				st::boxLabel));

		// Hide sender checkbox.
		const auto hideSender = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				u"Hide sender name"_q,
				false,
				st::defaultBoxCheckbox));

		// Translate checkbox + language input.
		const auto translateCheck = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				u"Translate content"_q,
				false,
				st::defaultBoxCheckbox));

		const auto language = box->lifetime().make_state<
			rpl::variable<QString>>(AyuCopy::LastLanguageCode());
		const auto languageWrap = box->verticalLayout()->add(
			object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
				box,
				object_ptr<Ui::VerticalLayout>(box)));
		languageWrap->hide(anim::type::instant);
		Settings::AddButtonWithLabel(
			languageWrap->entity(),
			rpl::single(u"Language"_q),
			language->value() | rpl::map([](const QString &code) {
				return u"%1 (%2)"_q.arg(AyuCopy::LanguageName(code), code);
			}),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] {
			AyuCopy::ShowLanguageBox(
				controller->uiShow(),
				language->current(),
				[=](QString code) { *language = code; });
		});

		translateCheck->checkedChanges(
		) | rpl::on_next([=](bool checked) {
			languageWrap->toggle(checked, anim::type::normal);
		}, box->lifetime());

		const auto choices = std::make_shared<std::vector<TopicChoice>>();
		const auto topicsLabel = box->lifetime().make_state<
			rpl::variable<QString>>();
		const auto refreshTopicsLabel = [=] {
			auto selected = 0;
			auto messages = 0;
			for (const auto &choice : *choices) {
				if (choice.selected) {
					++selected;
					messages += choice.messages;
				}
			}
			*topicsLabel = u"%1 of %2 (%3 msgs)"_q
				.arg(selected)
				.arg(choices->size())
				.arg(messages);
		};
		const auto topicsWrap = box->verticalLayout()->add(
			object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
				box,
				object_ptr<Ui::VerticalLayout>(box)));
		topicsWrap->hide(anim::type::instant);
		Settings::AddButtonWithLabel(
			topicsWrap->entity(),
			rpl::single(u"Select topics..."_q),
			topicsLabel->value(),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] {
			ShowTopicSelectionBox(
				controller->uiShow(),
				choices,
				refreshTopicsLabel);
		});

		// Clone button (disabled until enumeration done).
		const auto cloneButton = box->addButton(
			rpl::single(u"Clone"_q),
			[=] {});
		cloneButton->setEnabled(false);

		box->addButton(rpl::single(u"Cancel"_q), [=] {
			state->stopRequested = true;
			box->closeBox();
		});

		// Start enumeration.
		const auto session = &controller->session();
		crl::async([=] {
			EnumerateGroupContents(session, sourcePeer, state);
		});

		// Timer for enumeration progress.
		const auto timer =
			box->lifetime().make_state<base::Timer>();
		timer->setCallback([=] {
			if (state->stopRequested) {
				timer->cancel();
				return;
			}

			if (state->enumerationDone) {
				timer->cancel();

				const auto total = state->totalMessages.load();
				QString text;
				if (isForum) {
					text = u"Ready: %1 topics, %2 messages."_q
						.arg(state->totalTopics.load())
						.arg(total);
				} else {
					text = u"Ready: %1 messages."_q.arg(total);
				}
				statusLabel->setText(text);
				cloneButton->setEnabled(true);

				if (isForum && choices->empty()) {
					auto hasGeneral = false;
					for (auto i = 0; i != int(state->topics.size()); ++i) {
						const auto &topic = state->topics[i];
						hasGeneral = hasGeneral
							|| (topic.rootId == MsgId(1));
						choices->push_back({
							.rootId = topic.rootId,
							.title = topic.title,
							.messages = (i < int(
								state->topicMessageCounts.size()))
								? state->topicMessageCounts[i]
								: 0,
						});
					}
					if (!hasGeneral && state->generalTopicMessages > 0) {
						choices->push_back({
							.rootId = MsgId(1),
							.title = u"General"_q,
							.messages = state->generalTopicMessages,
						});
					}
					refreshTopicsLabel();
					topicsWrap->toggle(
						!choices->empty(),
						anim::type::normal);
				}

				cloneButton->setClickedCallback([=] {
					const auto options = hideSender->checked()
						? Data::ForwardOptions::NoSenderNames
						: Data::ForwardOptions::PreserveInfo;

					// Set translation language if enabled.
					if (translateCheck->checked()) {
						state->translateLang = language->current();
					}

					auto selectedRoots = std::vector<MsgId>();
					if (isForum && !choices->empty()) {
						auto all = true;
						for (const auto &choice : *choices) {
							if (choice.selected) {
								selectedRoots.push_back(choice.rootId);
							} else {
								all = false;
							}
						}
						if (selectedRoots.empty()) {
							controller->showToast(
								u"Select at least one topic."_q);
							return;
						}
						if (all) {
							selectedRoots.clear();
						} else {
							auto topics = std::vector<TopicInfo>();
							auto counts = std::vector<int>();
							auto total = 0;
							state->selectedTopicRoots.clear();
							for (const auto &root : selectedRoots) {
								state->selectedTopicRoots.emplace(root);
							}
							for (auto i = 0;
									i != int(state->topics.size());
									++i) {
								const auto &topic = state->topics[i];
								if (!state->selectedTopicRoots.contains(
										topic.rootId)) {
									continue;
								}
								const auto count = (i < int(
									state->topicMessageCounts.size()))
									? state->topicMessageCounts[i]
									: 0;
								topics.push_back(topic);
								counts.push_back(count);
								total += count;
							}
							const auto explicitGeneral = ranges::any_of(
								topics,
								[](const TopicInfo &topic) {
									return topic.rootId == MsgId(1);
								});
							if (explicitGeneral
								|| !state->selectedTopicRoots.contains(
									MsgId(1))) {
								state->generalTopicMessages = 0;
							}
							total += state->generalTopicMessages;
							state->topics = std::move(topics);
							state->topicMessageCounts = std::move(counts);
							state->totalTopics = int(state->topics.size());
							state->totalMessages = total;
							state->topicsFiltered = true;
						}
					}

					if (VgramVps::Active()) {
						const auto request = VgramVps::CloneRequest{
							.source = sourcePeer,
							.hideSender = (options
								== Data::ForwardOptions::NoSenderNames),
							.translateTo = state->translateLang,
							.topicIds = selectedRoots,
						};
						state->stopRequested = true;
						box->closeBox();
						VgramVps::StartClone(controller, request);
						return;
					}

					state->running = true;
					state->sentMessages = 0;

					// Close the modal setup box.
					box->closeBox();

					// Open non-modal progress window.
					auto *progressWin =
						new CloneProgressWindow(state);
					progressWin->show();
					progressWin->raise();

					// Start cloning in background.
					crl::async([=] {
						DuplicateGroupImpl(
							controller,
							sourcePeer,
							state,
							options);
					});
				});
			} else if (isForum) {
				const auto enumerated =
					state->enumeratedTopics.load();
				const auto total = state->totalTopics.load();
				if (total > 0) {
					statusLabel->setText(
						u"Enumerating: %1/%2 topics..."_q
							.arg(enumerated).arg(total));
				}
			}
		});
		timer->callEach(500);

		// Stop enumeration if box closed without cloning.
		box->lifetime().add([state] {
			if (!state->running) {
				state->stopRequested = true;
			}
		});
	}));
}

} // namespace AyuBulkForward
