// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/sync/sync_hooks.h"

#include "ayu/features/sync/sync_manager.h"
#include "ayu/features/forward/ayu_sync.h"
#include "ayu/utils/telegram_helpers.h"
#include "apiwrap.h"
#include "core/application.h"
#include "mainwindow.h"
#include "window/window_controller.h"
#include "base/flags.h"
#include "base/timer.h"
#include "data/data_channel.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_search_controller.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "styles/style_boxes.h"
#include "styles/style_layers.h"

namespace AyuSync {

namespace {

// Guard to prevent triggering on our own sync forwards/topic creations.
std::atomic<bool> gSyncInProgress = false;

// ============================================================
// Batching: accumulate messages for 2 seconds before showing
// a single sync modal with the total count.
// ============================================================
constexpr auto kBatchDebounceMs = 2000;

struct PendingSyncItem {
	MsgId msgId;
	MsgId topicRootId;
};

struct PendingSyncBatch {
	Main::Session *session = nullptr;
	PeerData *sourcePeer = nullptr;
	PeerId sourcePeerId;
	QString groupId;
	QString groupName;
	std::vector<PeerId> peers;
	std::vector<PendingSyncItem> items;
};

std::unique_ptr<PendingSyncBatch> gPendingBatch;
QTimer *gBatchTimer = nullptr;

void FlushPendingSync();

// ============================================================
// Shared sync progress state (atomics for cross-thread access).
// ============================================================
struct SyncProgressState {
	std::atomic<bool> running = false;
	std::atomic<bool> stopRequested = false;
	std::atomic<int> totalItems = 0;
	std::atomic<int> processedItems = 0;
	std::atomic<crl::time> startTimeMs = 0;
	std::atomic<int> phase = 0; // 0=init, 1=loading, 2=syncing, 3=verifying, 4=done
	QString statusText;
	QMutex statusMutex;

	// Verification results.
	struct VerifyResult {
		struct PeerInfo {
			PeerId peerId;
			QString name;
			int topicCount = 0;
			int messageCount = 0;
		};
		std::vector<PeerInfo> peers;
		struct TopicDiff {
			QString title;
			int counts[8] = {}; // per-peer message counts (max 8 peers)
		};
		std::vector<TopicDiff> topicDiffs;
		bool done = false;
	};
	VerifyResult verifyResult;
	QMutex verifyMutex;

	void setStatus(const QString &text) {
		QMutexLocker lock(&statusMutex);
		statusText = text;
	}
	QString getStatus() {
		QMutexLocker lock(&statusMutex);
		return statusText;
	}
};

// ============================================================
// SyncProgressWindow: non-modal progress window.
// ============================================================
class SyncProgressWindow final : public QWidget {
public:
	SyncProgressWindow(
			std::shared_ptr<SyncProgressState> state,
			const QString &title,
			QWidget *parent = nullptr)
	: QWidget(parent, Qt::Window | Qt::WindowMinimizeButtonHint
		| Qt::WindowCloseButtonHint)
	, _state(state) {
		setWindowTitle(title);
		setFixedSize(440, 220);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(16, 16, 16, 16);
		layout->setSpacing(10);

		_statusLabel = new QLabel(u"Initializing..."_q, this);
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

		setStyleSheet(u"background: #1e1e2e;"_q);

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
		const auto total = _state->totalItems.load();
		const auto processed = _state->processedItems.load();
		const auto phase = _state->phase.load();

		_statusLabel->setText(_state->getStatus());

		if (total > 0) {
			_progressBar->setValue(int(processed * 1000 / total));
			_progressBar->setFormat(
				u"%1/%2 (%p%)"_q.arg(processed).arg(total));
		}

		// ETA.
		const auto startMs = _state->startTimeMs.load();
		if (processed > 0 && startMs > 0 && phase == 2) {
			const auto elapsed = crl::now() - startMs;
			const auto remaining =
				(total - processed) * (elapsed / processed);
			const auto secs = int(remaining / 1000);
			if (secs < 60) {
				_etaLabel->setText(
					u"ETA: %1 seconds remaining"_q.arg(secs));
			} else {
				_etaLabel->setText(
					u"ETA: %1m %2s remaining"_q
						.arg(secs / 60).arg(secs % 60));
			}
		} else if (phase == 3) {
			_etaLabel->setText(u"Verifying sync..."_q);
		} else {
			_etaLabel->setText(QString());
		}

		// Finished.
		if (!_state->running && phase >= 4) {
			_timer->stop();
			_progressBar->setValue(1000);

			// Show verification results if available.
			{
				QMutexLocker lock(&_state->verifyMutex);
				const auto &v = _state->verifyResult;
				if (v.done && !v.peers.empty()) {
					auto text = _state->getStatus();
					text += u"\n\nVerification:"_q;
					for (const auto &p : v.peers) {
						text += u"\n  \u2022 %1: %2 topics, %3 msgs"_q
							.arg(p.name).arg(p.topicCount)
							.arg(p.messageCount);
					}
					if (!v.topicDiffs.empty()) {
						text += u"\n\nTopic differences:"_q;
						for (const auto &d : v.topicDiffs) {
							text += u"\n  %1:"_q.arg(d.title);
							for (size_t i = 0;
									i < v.peers.size(); ++i) {
								text += u" %1=%2"_q
									.arg(v.peers[i].name
										.left(10))
									.arg(d.counts[i]);
							}
						}
						setFixedHeight(280 +
							int(v.topicDiffs.size()) * 18);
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
							"QProgressBar::chunk { background: #4CAF50; "
							"border-radius: 3px; }"_q);
					}
					_statusLabel->setText(text);
				}
			}

			_etaLabel->setText(QString());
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

	std::shared_ptr<SyncProgressState> _state;
	QLabel *_statusLabel = nullptr;
	QProgressBar *_progressBar = nullptr;
	QLabel *_etaLabel = nullptr;
	QPushButton *_cancelBtn = nullptr;
	QTimer *_timer = nullptr;
};

// ============================================================
// Count messages in a peer (sync helper, runs on bg thread).
// ============================================================
int CountPeerMessages(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto count = std::make_shared<int>(0);

	crl::on_main([=] {
		using Flag = MTPmessages_Search::Flag;
		auto flags = base::flags<Flag>();
		session->api().request(MTPmessages_Search(
			MTP_flags(flags),
			peer->input(),
			MTP_string(),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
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
			result.match([=](const MTPDmessages_messages &d) {
				*count = int(d.vmessages().v.size());
			}, [=](const MTPDmessages_messagesSlice &d) {
				*count = d.vcount().v;
			}, [=](const MTPDmessages_channelMessages &d) {
				*count = d.vcount().v;
			}, [](const MTPDmessages_messagesNotModified &) {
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
// Auto-create a topic in the target peer if it doesn't exist.
// Returns the new topic's root MsgId, or 0 on failure.
// Must be called from a background thread.
// ============================================================
MsgId CreateTopicInPeer(
		not_null<Main::Session*> session,
		not_null<PeerData*> targetPeer,
		const QString &title,
		int32 iconColor,
		uint64 iconEmojiId) {
	const auto targetChannel = targetPeer->asChannel();
	if (!targetChannel || !targetChannel->isForum()) {
		return MsgId(0);
	}

	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto createdId = std::make_shared<MsgId>(MsgId(0));

	crl::on_main([=] {
		using Flag = MTPmessages_CreateForumTopic::Flag;
		auto flags = base::flags<Flag>(Flag::f_icon_color);
		if (iconEmojiId) {
			flags = flags | Flag::f_icon_emoji_id;
		}
		session->api().request(MTPmessages_CreateForumTopic(
			MTP_flags(flags),
			targetPeer->input(),
			MTP_string(title),
			MTP_int(iconColor),
			MTP_long(iconEmojiId),
			MTP_long(base::RandomValue<uint64>()),
			MTPInputPeer()
		)).done([=](const MTPUpdates &result) {
			session->api().applyUpdates(result);
			result.match([=](const MTPDupdates &data) {
				for (const auto &upd : data.vupdates().v) {
					upd.match([=](
							const MTPDupdateNewChannelMessage &u) {
						u.vmessage().match([=](
								const MTPDmessageService &s) {
							*createdId = MsgId(s.vid().v);
						}, [](const auto &) {});
					}, [](const auto &) {});
				}
			}, [](const auto &) {});
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			if (iconEmojiId
					&& error.type().contains(u"PREMIUM"_q)) {
				session->api().request(
					MTPmessages_CreateForumTopic(
						MTP_flags(base::flags<Flag>(
							Flag::f_icon_color)),
						targetPeer->input(),
						MTP_string(title),
						MTP_int(iconColor),
						MTP_long(0),
						MTP_long(
							base::RandomValue<uint64>()),
						MTPInputPeer()
				)).done([=](const MTPUpdates &r) {
					session->api().applyUpdates(r);
					latch->countDown();
				}).fail([=](const MTP::Error &) {
					latch->countDown();
				}).send();
			} else {
				latch->countDown();
			}
		}).send();
	});

	latch->await(std::chrono::minutes(2));
	return *createdId;
}

// ============================================================
// Resolve the target topic for forwarding. Tries cached mapping
// first, rebuilds if stale, and auto-creates the topic if it
// doesn't exist in the target peer.
// Must be called from a background thread.
// ============================================================
MsgId ResolveTargetTopic(
		not_null<Main::Session*> session,
		SyncManager &mgr,
		const QString &groupId,
		PeerId sourcePeerId,
		not_null<PeerData*> sourcePeer,
		MsgId topicRootId,
		PeerId targetPeerId) {
	auto targetTopicId = mgr.findMatchingTopic(
		groupId, sourcePeerId, topicRootId, targetPeerId);
	if (targetTopicId) {
		return targetTopicId;
	}

	mgr.buildTopicMappings(groupId, session);
	targetTopicId = mgr.findMatchingTopic(
		groupId, sourcePeerId, topicRootId, targetPeerId);
	if (targetTopicId) {
		return targetTopicId;
	}

	auto topicTitle = std::make_shared<QString>();
	auto topicColor = std::make_shared<int32>(0);
	auto topicEmojiId = std::make_shared<uint64>(0);

	auto infoLatch = std::make_shared<TimedCountDownLatch>(1);
	crl::on_main([=] {
		const auto channel = sourcePeer->asChannel();
		if (channel && channel->isForum()) {
			if (const auto forum = channel->forum()) {
				if (const auto topic =
						forum->topicFor(topicRootId)) {
					*topicTitle = topic->title();
					*topicColor = topic->colorId();
					*topicEmojiId = uint64(topic->iconId());
				}
			}
		}
		infoLatch->countDown();
	});
	infoLatch->await(std::chrono::minutes(1));

	if (topicTitle->isEmpty()) {
		return MsgId(0);
	}

	const auto targetPeer = session->data().peer(targetPeerId);
	const auto created = CreateTopicInPeer(
		session,
		targetPeer,
		*topicTitle,
		*topicColor,
		*topicEmojiId);

	if (created) {
		std::this_thread::sleep_for(
			std::chrono::milliseconds(1500));
		mgr.buildTopicMappings(groupId, session);
		targetTopicId = mgr.findMatchingTopic(
			groupId, sourcePeerId, topicRootId, targetPeerId);
	}
	return targetTopicId;
}

// ============================================================
// Sync a batch of messages to all peers.
// Groups items by topic and forwards each group together.
// Must be called from a background thread.
// ============================================================
void DoSyncMessages(
		not_null<Main::Session*> session,
		PeerId peerId,
		not_null<PeerData*> peer,
		const std::vector<PendingSyncItem> &syncItems,
		const QString &groupId,
		const std::vector<PeerId> &peers) {
	gSyncInProgress = true;

	auto &mgr = SyncManager::Instance();

	auto hasTopics = false;
	for (const auto &si : syncItems) {
		if (si.topicRootId) { hasTopics = true; break; }
	}
	if (hasTopics && mgr.topicMappings(groupId).empty()) {
		mgr.buildTopicMappings(groupId, session);
	}

	auto byTopic = base::flat_map<MsgId, std::vector<MsgId>>();
	for (const auto &si : syncItems) {
		byTopic[si.topicRootId].push_back(si.msgId);
	}

	for (const auto &targetPeerId : peers) {
		if (targetPeerId == peerId) continue;

		for (const auto &[topicRootId, msgIds] : byTopic) {
			auto targetTopicId = MsgId(0);
			if (topicRootId) {
				targetTopicId = ResolveTargetTopic(
					session, mgr, groupId,
					peerId, peer,
					topicRootId, targetPeerId);
			}

			auto items = std::vector<not_null<HistoryItem*>>();
			for (const auto &msgId : msgIds) {
				if (const auto item =
						session->data().message(peerId, msgId)) {
					items.push_back(item);
				}
			}
			if (items.empty()) continue;

			const auto tp = session->data().peer(targetPeerId);
			const auto th = session->data().history(tp);
			auto action = Api::SendAction(th);
			action.clearDraft = false;

			if (targetTopicId) {
				action.replyTo.messageId = FullMsgId(
					targetPeerId, targetTopicId);
				action.replyTo.topicRootId = targetTopicId;
			}

			AyuSync::forwardMessagesSync(
				session, items, action,
				Data::ForwardOptions::NoSenderNames);

			std::this_thread::sleep_for(
				std::chrono::milliseconds(1500));
		}
	}

	gSyncInProgress = false;
}

// ============================================================
// Show the batched sync modal after debounce.
// Called from the batch timer on the main thread.
// ============================================================
void FlushPendingSync() {
	auto batch = std::move(gPendingBatch);
	if (!batch || batch->items.empty()) return;

	const auto window = Core::App().activeWindow();
	if (!window) return;
	const auto controller = window->sessionController();
	if (!controller) return;

	const auto count = int(batch->items.size());
	const auto targetCount = int(batch->peers.size()) - 1;

	auto text = u"Sync %1 message(s) to %2 other group(s) in \"%3\"?"_q
		.arg(count)
		.arg(targetCount)
		.arg(batch->groupName);

	auto sharedItems = std::make_shared<std::vector<PendingSyncItem>>(
		std::move(batch->items));
	const auto session = batch->session;
	const auto peerId = batch->sourcePeerId;
	const auto peer = batch->sourcePeer;
	const auto groupId = batch->groupId;
	const auto peers = batch->peers;

	controller->show(Ui::MakeConfirmBox({
		.text = text,
		.confirmed = [=](Fn<void()> &&close) {
			close();
			crl::async([=] {
				DoSyncMessages(
					session, peerId, peer,
					*sharedItems,
					groupId, peers);
			});
		},
		.confirmText = u"Sync"_q,
	}));
}

} // namespace

// ============================================================
// Initialize sync system.
// ============================================================
void InstallSyncHooks(not_null<Main::Session*> session) {
	SyncManager::Instance().init(session);
}

// ============================================================
// Called when the user sends a message in a synced group.
// Accumulates messages and shows a single modal after 2s.
// ============================================================
void OnSelfMessageSent(
		not_null<Main::Session*> session,
		not_null<HistoryItem*> item) {
	if (gSyncInProgress) return;

	const auto peer = item->history()->peer;
	const auto peerId = peer->id;
	auto &mgr = SyncManager::Instance();

	if (!mgr.isSynced(peerId)) return;

	const auto group = mgr.groupForPeer(peerId);
	if (!group) return;

	const auto targetCount = int(group->peers.size()) - 1;
	if (targetCount < 1) return;

	if (item->isService()) return;

	if (!gPendingBatch
			|| gPendingBatch->groupId != group->id
			|| gPendingBatch->sourcePeerId != peerId) {
		gPendingBatch = std::make_unique<PendingSyncBatch>();
		gPendingBatch->session = session;
		gPendingBatch->sourcePeer = peer;
		gPendingBatch->sourcePeerId = peerId;
		gPendingBatch->groupId = group->id;
		gPendingBatch->groupName = group->name;
		gPendingBatch->peers = group->peers;
	}

	gPendingBatch->items.push_back({
		.msgId = item->id,
		.topicRootId = item->topicRootId(),
	});

	if (!gBatchTimer) {
		gBatchTimer = new QTimer();
		gBatchTimer->setSingleShot(true);
		QObject::connect(gBatchTimer, &QTimer::timeout,
			[] { FlushPendingSync(); });
	}
	gBatchTimer->start(kBatchDebounceMs);
}

// ============================================================
// Called when a topic is created in a synced group.
// Automatically replicates it in all other peers.
// ============================================================
void OnTopicCreated(
		not_null<Main::Session*> session,
		PeerId peerId,
		const QString &title,
		int32 iconColor,
		uint64 iconEmojiId) {
	// Guard: don't trigger on topics WE just created via sync.
	if (gSyncInProgress) return;

	auto &mgr = SyncManager::Instance();
	if (!mgr.isSynced(peerId)) return;

	const auto group = mgr.groupForPeer(peerId);
	if (!group) return;

	const auto targetCount = int(group->peers.size()) - 1;
	if (targetCount < 1) return;

	const auto groupId = group->id;
	const auto peers = group->peers; // copy

	// Create progress window on the main thread.
	auto state = std::make_shared<SyncProgressState>();
	state->running = true;
	state->totalItems = targetCount;
	state->processedItems = 0;
	state->startTimeMs = crl::now();
	state->phase = 2; // syncing
	state->setStatus(u"Creating topic \"%1\" in %2 group(s)..."_q
		.arg(title).arg(targetCount));

	auto *progressWin = new SyncProgressWindow(
		state, u"Sync Topic"_q);
	progressWin->show();
	progressWin->raise();

	gSyncInProgress = true;

	crl::async([=] {
		int created = 0;
		for (const auto &targetPeerId : peers) {
			if (targetPeerId == peerId) continue;
			if (state->stopRequested) break;

			const auto targetPeer =
				session->data().peer(targetPeerId);
			const auto channel = targetPeer->asChannel();
			if (!channel || !channel->isForum()) {
				state->processedItems.fetch_add(1);
				continue;
			}

			state->setStatus(
				u"Creating topic \"%1\" in %2..."_q
					.arg(title).arg(targetPeer->name()));

			auto latch = std::make_shared<
				TimedCountDownLatch>(1);
			auto createdId = std::make_shared<MsgId>(
				MsgId(0));

			crl::on_main([=] {
				using Flag =
					MTPmessages_CreateForumTopic::Flag;
				auto flags = base::flags<Flag>(
					Flag::f_icon_color);
				if (iconEmojiId) {
					flags = flags | Flag::f_icon_emoji_id;
				}
				session->api().request(
					MTPmessages_CreateForumTopic(
						MTP_flags(flags),
						targetPeer->input(),
						MTP_string(title),
						MTP_int(iconColor),
						MTP_long(iconEmojiId),
						MTP_long(
							base::RandomValue<uint64>()),
						MTPInputPeer()
				)).done([=](const MTPUpdates &result) {
					session->api().applyUpdates(result);
					result.match([=](
							const MTPDupdates &data) {
						for (const auto &upd
								: data.vupdates().v) {
							upd.match([=](
								const MTPDupdateNewChannelMessage &u) {
								u.vmessage().match([=](
									const MTPDmessageService &s) {
									*createdId = MsgId(
										s.vid().v);
								}, [](const auto &) {});
							}, [](const auto &) {});
						}
					}, [](const auto &) {});
					latch->countDown();
				}).fail([=](const MTP::Error &error) {
					if (iconEmojiId && error.type()
							.contains(u"PREMIUM"_q)) {
						session->api().request(
							MTPmessages_CreateForumTopic(
								MTP_flags(
									base::flags<Flag>(
										Flag::f_icon_color)),
								targetPeer->input(),
								MTP_string(title),
								MTP_int(iconColor),
								MTP_long(0),
								MTP_long(
									base::RandomValue<
										uint64>()),
								MTPInputPeer()
						)).done([=](
								const MTPUpdates &r) {
							session->api().applyUpdates(r);
							latch->countDown();
						}).fail([=](const MTP::Error &) {
							latch->countDown();
						}).send();
					} else {
						latch->countDown();
					}
				}).send();
			});

			latch->await(std::chrono::minutes(2));
			if (*createdId) ++created;
			state->processedItems.fetch_add(1);

			std::this_thread::sleep_for(
				std::chrono::milliseconds(1500));
		}

		// Rebuild topic mappings.
		auto &m = SyncManager::Instance();
		m.buildTopicMappings(groupId, session);

		state->setStatus(
			u"Done! Created topic \"%1\" in %2 group(s)."_q
				.arg(title).arg(created));
		state->phase = 4; // done
		state->running = false;
		gSyncInProgress = false;
	});
}

// ============================================================
// Called when a message is edited in a synced group.
// Shows a confirmation modal, then sends the edited content
// as a new message to the matching topic in all synced peers.
// ============================================================
void OnMessageEdited(
		not_null<Main::Session*> session,
		not_null<HistoryItem*> item) {
	if (gSyncInProgress) return;

	const auto peer = item->history()->peer;
	const auto peerId = peer->id;
	auto &mgr = SyncManager::Instance();

	if (!mgr.isSynced(peerId)) return;

	const auto group = mgr.groupForPeer(peerId);
	if (!group) return;

	const auto targetCount = int(group->peers.size()) - 1;
	if (targetCount < 1) return;

	if (item->isService()) return;

	const auto window = Core::App().activeWindow();
	if (!window) return;
	const auto controller = window->sessionController();
	if (!controller) return;

	const auto groupId = group->id;
	const auto groupName = group->name;
	const auto peers = group->peers;
	const auto msgId = item->id;
	const auto topicRootId = item->topicRootId();

	auto topicName = QString();
	if (topicRootId) {
		const auto channel = peer->asChannel();
		if (channel && channel->isForum()) {
			if (const auto forum = channel->forum()) {
				if (const auto topic =
						forum->topicFor(topicRootId)) {
					topicName = topic->title();
				}
			}
		}
	}

	auto text = u"Sync this edited message to %1 other group(s) in \"%2\"?"_q
		.arg(targetCount)
		.arg(groupName);
	if (!topicName.isEmpty()) {
		text += u"\n\nTopic: \"%1\""_q.arg(topicName);
	}

	controller->show(Ui::MakeConfirmBox({
		.text = text,
		.confirmed = [=](Fn<void()> &&close) {
			close();
			crl::async([=] {
				auto items = std::vector<PendingSyncItem>();
				items.push_back({
					.msgId = msgId,
					.topicRootId = topicRootId,
				});
				DoSyncMessages(
					session, peerId, peer,
					items, groupId, peers);
			});
		},
		.confirmText = u"Sync"_q,
	}));
}

// ============================================================
// UI: Sync now - forward self messages with progress window.
// ============================================================
void ShowSyncNowBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	auto &mgr = SyncManager::Instance();
	const auto group = mgr.groupForPeer(peer->id);
	if (!group) {
		controller->showToast(
			u"This group is not in any sync group."_q);
		return;
	}

	const auto groupId = group->id;
	const auto groupName = group->name;
	const auto peers = group->peers; // copy
	const auto targetCount = int(peers.size()) - 1;

	if (targetCount < 1) {
		controller->showToast(
			u"Need at least 2 groups in the sync."_q);
		return;
	}

	controller->show(Ui::MakeConfirmBox({
		.text = u"Sync all your recent messages from "
			"\"%1\" to %2 other group(s) in \"%3\"?\n\n"
			"Messages will be forwarded without sender name."_q
				.arg(peer->name())
				.arg(targetCount)
				.arg(groupName),
		.confirmed = [=](Fn<void()> &&close) {
			close();

			const auto session = &controller->session();

			auto state = std::make_shared<SyncProgressState>();
			state->running = true;
			state->startTimeMs = crl::now();
			state->phase = 1; // loading
			state->setStatus(u"Loading messages..."_q);

			auto *progressWin = new SyncProgressWindow(
				state, u"Sync Messages"_q);
			progressWin->show();
			progressWin->raise();

			gSyncInProgress = true;
			crl::async([=] {
				auto &mgr = SyncManager::Instance();

				// Build topic mappings first.
				mgr.buildTopicMappings(groupId, session);

				const auto lastSynced = mgr.getLastSyncedId(
					groupId, peer->id);

				// Load all message IDs.
				auto allIds = std::vector<MsgId>();
				auto offsetId = MsgId(0);

				while (!state->stopRequested) {
					auto latch = std::make_shared<
						TimedCountDownLatch>(1);
					auto batch = std::make_shared<
						std::vector<MsgId>>();
					auto done = std::make_shared<bool>(false);

					crl::on_main([=] {
						using Flag = MTPmessages_Search::Flag;
						auto flags = base::flags<Flag>();
						session->api().request(MTPmessages_Search(
							MTP_flags(flags),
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
							MTP_int(100),
							MTP_int(0),
							MTP_int(0),
							MTP_long(0)
						)).done([=](
								const MTPmessages_Messages &r) {
							const auto parsed =
								Api::ParseHistoryResult(
									peer,
									offsetId,
									Data::LoadDirection::Before,
									r);
							for (const auto &id
									: parsed.messageIds) {
								batch->push_back(id);
							}
							*done = true;
							latch->countDown();
						}).fail([=](const MTP::Error &) {
							latch->countDown();
						}).send();
					});

					latch->await(std::chrono::minutes(2));

					if (batch->empty() || !*done) break;

					bool reachedEnd = false;
					for (const auto &id : *batch) {
						if (lastSynced
								&& id.bare <= lastSynced.bare) {
							reachedEnd = true;
							break;
						}
						allIds.push_back(id);
					}

					if (reachedEnd) break;
					offsetId = batch->back();
					if (int(batch->size()) < 100) break;
				}

				std::ranges::reverse(allIds);

				// Filter to self-sent and group by topic.
				struct MsgWithTopic {
					MsgId msgId;
					MsgId topicRootId;
				};
				auto selfMsgs = std::vector<MsgWithTopic>();
				for (const auto &id : allIds) {
					const auto item = session->data().message(
						peer->id, id);
					if (item && item->out()) {
						selfMsgs.push_back({
							.msgId = id,
							.topicRootId = item->topicRootId(),
						});
					}
				}

				if (selfMsgs.empty() || state->stopRequested) {
					state->setStatus(
						u"No new messages to sync."_q);
					state->phase = 4;
					state->running = false;
					gSyncInProgress = false;
					return;
				}

				state->totalItems = int(selfMsgs.size())
					* targetCount;
				state->processedItems = 0;
				state->phase = 2; // syncing
				state->setStatus(
					u"Syncing %1 messages to %2 group(s)..."_q
						.arg(int(selfMsgs.size()))
						.arg(targetCount));

				int totalSynced = 0;

				for (const auto &targetPeerId : peers) {
					if (targetPeerId == peer->id) continue;
					if (state->stopRequested) break;

					auto byTopic = base::flat_map<MsgId,
						std::vector<MsgId>>();
					for (const auto &m : selfMsgs) {
						byTopic[m.topicRootId].push_back(
							m.msgId);
					}

					for (const auto &[srcTopicId, msgIds]
							: byTopic) {
						if (state->stopRequested) break;

						const auto targetTopicId =
							srcTopicId
							? mgr.findMatchingTopic(
								groupId,
								peer->id,
								srcTopicId,
								targetPeerId)
							: MsgId(0);

						for (int offset = 0;
								offset < int(msgIds.size());
								offset += 50) {
							if (state->stopRequested) break;

							const auto end = std::min(
								offset + 50,
								int(msgIds.size()));

							auto items = std::vector<
								not_null<HistoryItem*>>();
							for (int j = offset;
									j < end; ++j) {
								if (const auto item =
										session->data().message(
											peer->id,
											msgIds[j])) {
									items.push_back(item);
								}
							}
							if (items.empty()) continue;

							const auto tp =
								session->data().peer(
									targetPeerId);
							const auto th =
								session->data().history(tp);
							auto action =
								Api::SendAction(th);
							action.clearDraft = false;

							if (targetTopicId) {
								action.replyTo.messageId =
									FullMsgId(
										targetPeerId,
										targetTopicId);
								action.replyTo.topicRootId =
									targetTopicId;
							}

							AyuSync::forwardMessagesSync(
								session,
								items,
								action,
								Data::ForwardOptions
									::NoSenderNames);
							totalSynced += int(items.size());
							state->processedItems.fetch_add(
								int(items.size()));
							state->setStatus(
								u"Synced %1/%2 messages..."_q
									.arg(totalSynced)
									.arg(int(selfMsgs.size())
										* targetCount));

							std::this_thread::sleep_for(
								std::chrono::milliseconds(
									1500));
						}
					}
				}

				// Update last synced ID.
				if (!selfMsgs.empty()) {
					mgr.setLastSyncedId(
						groupId,
						peer->id,
						selfMsgs.back().msgId);
					mgr.save();
				}

				state->setStatus(
					u"Done! Synced %1 messages to %2 group(s)."_q
						.arg(totalSynced)
						.arg(targetCount));
				state->phase = 4;
				state->running = false;
				gSyncInProgress = false;
			});
		},
		.confirmText = u"Sync Now"_q,
	}));
}

// ============================================================
// UI: Verify sync - enumerate and compare all peers.
// ============================================================
void ShowVerifySyncBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	auto &mgr = SyncManager::Instance();
	const auto group = mgr.groupForPeer(peer->id);
	if (!group) {
		controller->showToast(
			u"This group is not in any sync group."_q);
		return;
	}

	const auto groupId = group->id;
	const auto peers = group->peers; // copy
	const auto session = &controller->session();

	auto state = std::make_shared<SyncProgressState>();
	state->running = true;
	state->totalItems = int(peers.size());
	state->processedItems = 0;
	state->startTimeMs = crl::now();
	state->phase = 3; // verifying
	state->setStatus(u"Enumerating synced groups..."_q);

	auto *progressWin = new SyncProgressWindow(
		state, u"Verify Sync"_q);
	progressWin->show();
	progressWin->raise();

	crl::async([=] {
		auto &mgr = SyncManager::Instance();

		// Build topic mappings first.
		mgr.buildTopicMappings(groupId, session);

		// For each peer, load topics and count messages.
		struct PeerTopicData {
			PeerId peerId;
			QString name;
			struct TopicEntry {
				QString title;
				MsgId rootId;
				int msgCount;
			};
			std::vector<TopicEntry> topics;
			int totalMsgs = 0;
		};

		auto allPeers = std::vector<PeerTopicData>();

		for (const auto &peerId : peers) {
			if (state->stopRequested) break;

			const auto p = session->data().peer(peerId);
			state->setStatus(
				u"Enumerating %1..."_q.arg(p->name()));

			PeerTopicData pd;
			pd.peerId = peerId;
			pd.name = p->name();

			const auto channel = p->asChannel();
			if (channel && channel->isForum()) {
				// Load topics via API.
				auto offsetDate = int32(0);
				auto offsetTopic = int32(0);

				while (!state->stopRequested) {
					auto latch = std::make_shared<
						TimedCountDownLatch>(1);
					auto batch = std::make_shared<
						std::vector<PeerTopicData::TopicEntry>>();
					auto lastDate = std::make_shared<int32>(0);
					auto lastTopicId = std::make_shared<int32>(0);

					crl::on_main([=] {
						session->api().request(
							MTPmessages_GetForumTopics(
								MTP_flags(0),
								p->input(),
								MTP_string(),
								MTP_int(offsetDate),
								MTP_int(0),
								MTP_int(offsetTopic),
								MTP_int(100)
						)).done([=](
								const MTPmessages_ForumTopics &r) {
							r.match([&](
								const MTPDmessages_forumTopics &d) {
								for (const auto &t
										: d.vtopics().v) {
									t.match([&](
										const MTPDforumTopic &ft) {
										batch->push_back({
											.title = qs(ft.vtitle()),
											.rootId = MsgId(
												ft.vid().v),
											.msgCount = 0,
										});
										*lastDate = ft.vdate().v;
										*lastTopicId = ft.vid().v;
									}, [](const auto &) {});
								}
							});
							latch->countDown();
						}).fail([=](const MTP::Error &) {
							latch->countDown();
						}).send();
					});

					latch->await(std::chrono::minutes(2));
					if (batch->empty()) break;

					for (auto &t : *batch) {
						pd.topics.push_back(std::move(t));
					}

					offsetDate = *lastDate;
					offsetTopic = *lastTopicId;
					if (int(batch->size()) < 100) break;
				}
			}

			// Count total messages.
			pd.totalMsgs = CountPeerMessages(session, p);

			allPeers.push_back(std::move(pd));
			state->processedItems.fetch_add(1);
		}

		// Build verification result.
		{
			QMutexLocker lock(&state->verifyMutex);
			auto &v = state->verifyResult;

			for (const auto &pd : allPeers) {
				v.peers.push_back({
					.peerId = pd.peerId,
					.name = pd.name,
					.topicCount = int(pd.topics.size()),
					.messageCount = pd.totalMsgs,
				});
			}

			// Find topic differences.
			auto allTitles = std::set<QString>();
			for (const auto &pd : allPeers) {
				for (const auto &t : pd.topics) {
					allTitles.insert(t.title);
				}
			}

			for (const auto &title : allTitles) {
				SyncProgressState::VerifyResult::TopicDiff diff;
				diff.title = title;
				bool hasDiff = false;
				int firstCount = -1;

				for (size_t i = 0;
						i < allPeers.size() && i < 8; ++i) {
					bool found = false;
					for (const auto &t : allPeers[i].topics) {
						if (t.title == title) {
							diff.counts[i] = 1; // present
							found = true;
							break;
						}
					}
					if (!found) {
						diff.counts[i] = 0; // missing
						hasDiff = true;
					}
					if (firstCount < 0) {
						firstCount = diff.counts[i];
					} else if (diff.counts[i] != firstCount) {
						hasDiff = true;
					}
				}

				if (hasDiff) {
					v.topicDiffs.push_back(std::move(diff));
				}
			}

			v.done = true;
		}

		auto totalDiffs = 0;
		{
			QMutexLocker lock(&state->verifyMutex);
			totalDiffs = int(
				state->verifyResult.topicDiffs.size());
		}

		if (totalDiffs > 0) {
			state->setStatus(
				u"Verification complete: %1 difference(s) found."_q
					.arg(totalDiffs));
		} else {
			state->setStatus(
				u"Verification complete: all groups are in sync!"_q);
		}

		state->phase = 4;
		state->running = false;
	});
}

// ============================================================
// UI: Manage sync groups dialog.
// ============================================================
void ShowManageSyncGroupBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	auto &mgr = SyncManager::Instance();
	const auto existingGroup = mgr.groupForPeer(peer->id);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Sync Groups"_q));

		auto &mgr = SyncManager::Instance();
		const auto groups = mgr.groups();

		if (existingGroup) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				u"\"%1\" is synced in: \"%2\""_q
					.arg(peer->name())
					.arg(existingGroup->name),
				st::boxLabel));

			auto peersText = u"Synced peers:"_q;
			const auto session = &controller->session();
			for (size_t i = 0;
					i < existingGroup->peers.size(); ++i) {
				const auto pid = existingGroup->peers[i];
				const auto p = session->data().peer(pid);
				peersText += u"\n  \u2022 "_q + p->name();
			}
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				peersText,
				st::boxLabel));

			const auto gId = existingGroup->id;
			box->addButton(
				rpl::single(u"Remove from sync"_q),
				[=] {
					auto &m = SyncManager::Instance();
					m.removePeerFromGroup(gId, peer->id);
					controller->showToast(
						u"Removed from sync group."_q);
					box->closeBox();
				});

			box->addButton(
				rpl::single(u"Close"_q),
				[=] { box->closeBox(); });

		} else {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				u"Add \"%1\" to a sync group.\n\n"
				"After adding, use \"Sync now\" from "
				"the context menu to push your messages "
				"to all synced groups."_q
					.arg(peer->name()),
				st::boxLabel));

			if (!groups.empty()) {
				box->addRow(object_ptr<Ui::FlatLabel>(
					box,
					u"Join existing group:"_q,
					st::boxLabel));

				for (size_t i = 0; i < groups.size(); ++i) {
					const auto gId = groups[i].id;
					const auto gName = groups[i].name;
					const auto count =
						int(groups[i].peers.size());

					box->addButton(
						rpl::single(
							u"\"%1\" (%2 peers)"_q
								.arg(gName).arg(count)),
						[=] {
							auto &m =
								SyncManager::Instance();
							m.addPeerToGroup(gId, peer->id);
							controller->showToast(
								u"Added to \"%1\"."_q
									.arg(gName));
							box->closeBox();
						});
				}
			}

			const auto nameInput = box->addRow(
				object_ptr<Ui::InputField>(
					box,
					st::defaultInputField,
					rpl::single(
						u"New sync group name..."_q)));

			box->addButton(
				rpl::single(u"Create new sync group"_q),
				[=] {
					const auto name =
						nameInput->getLastText().trimmed();
					if (name.isEmpty()) {
						controller->showToast(
							u"Enter a group name."_q);
						return;
					}
					auto &m = SyncManager::Instance();
					SyncGroup g;
					g.name = name;
					g.peers.push_back(peer->id);
					m.addGroup(g);
					controller->showToast(
						u"Sync group \"%1\" created."_q
							.arg(name));
					box->closeBox();
				});

			box->addButton(
				rpl::single(u"Cancel"_q),
				[=] { box->closeBox(); });
		}
	}));
}

} // namespace AyuSync
