// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/members/member_tools.h"

#include "apiwrap.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/flags.h"
#include "base/random.h"
#include "base/timer.h"
#include "core/file_utilities.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/toast/toast.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "data/data_thread.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"

#include <QFile>
#include <QStandardPaths>
#include <QTextStream>

namespace AyuMemberTools {

namespace {

constexpr auto kParticipantsPageLimit = 200;
constexpr auto kAddDelayMinMs = 35000;
constexpr auto kAddDelayMaxMs = 65000;
constexpr auto kBatchPauseCount = 10;
constexpr auto kBatchPauseMs = 300000; // 5 min
constexpr auto kDailyLimit = 40;
constexpr auto kFloodWaitBufferPct = 50;

struct MemberInfo {
	UserId id;
	QString firstName;
	QString lastName;
	QString username;
	QString phone;
	TimeId joinedDate = 0;
	UserData *userData = nullptr;
};

struct ImportState {
	std::vector<MemberInfo> members;

	std::atomic<int> totalMembers = 0;
	std::atomic<int> loadedMembers = 0;
	std::atomic<bool> loadingDone = false;

	std::atomic<int> addedCount = 0;
	std::atomic<int> skippedCount = 0;
	std::atomic<int> failedCount = 0;
	std::atomic<int> currentIndex = 0;
	std::atomic<bool> stopRequested = false;
	std::atomic<bool> running = false;
	std::atomic<bool> paused = false;

	std::atomic<int64_t> nextAddTimeMs = 0;

	std::unique_ptr<base::Timer> progressTimer;
	base::weak_ptr<Ui::Toast::Instance> progressToast;
};

std::vector<MemberInfo> LoadAllParticipants(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		const std::atomic<bool> &stopRequested,
		std::atomic<int> &loadedCount) {
	auto result = std::vector<MemberInfo>();
	const auto channel = peer->asChannel();
	if (!channel) return result;

	auto offset = int(0);

	while (!stopRequested) {
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		auto batch = std::make_shared<std::vector<MemberInfo>>();
		auto totalCount = std::make_shared<int>(0);

		crl::on_main([=] {
			session->api().request(MTPchannels_GetParticipants(
				channel->inputChannel(),
				MTP_channelParticipantsRecent(),
				MTP_int(offset),
				MTP_int(kParticipantsPageLimit),
				MTP_long(0)
			)).done([=](const MTPchannels_ChannelParticipants &result) {
				result.match([&](
						const MTPDchannels_channelParticipants &data) {
					*totalCount = data.vcount().v;

					// Process users first to build lookup.
					auto userMap = base::flat_map<
						UserId, const MTPDuser*>();
					for (const auto &u : data.vusers().v) {
						u.match([&](const MTPDuser &d) {
							userMap[UserId(d.vid().v)] = &d;
						}, [](const auto &) {});
					}

					for (const auto &p : data.vparticipants().v) {
						auto info = MemberInfo();
						auto peerId = UserId(0);
						auto date = TimeId(0);

						p.match([&](const MTPDchannelParticipant &d) {
							peerId = UserId(d.vuser_id().v);
							date = d.vdate().v;
						}, [&](const MTPDchannelParticipantSelf &d) {
							peerId = UserId(d.vuser_id().v);
							date = d.vdate().v;
						}, [&](const MTPDchannelParticipantCreator &d) {
							peerId = UserId(d.vuser_id().v);
						}, [&](const MTPDchannelParticipantAdmin &d) {
							peerId = UserId(d.vuser_id().v);
							date = d.vdate().v;
						}, [&](const auto &) {});

						if (!peerId) continue;

						info.id = peerId;
						info.joinedDate = date;

						const auto it = userMap.find(peerId);
						if (it != userMap.end()) {
							const auto &u = *it->second;
							info.firstName = u.vfirst_name()
								? qs(*u.vfirst_name())
								: QString();
							info.lastName = u.vlast_name()
								? qs(*u.vlast_name())
								: QString();
							info.username = u.vusername()
								? qs(*u.vusername())
								: QString();
							info.phone = u.vphone()
								? qs(*u.vphone())
								: QString();
						}

						// Store UserData pointer for import.
						const auto userData =
							session->data().userLoaded(peerId);
						info.userData = userData;

						batch->push_back(std::move(info));
					}
				}, [](const MTPDchannels_channelParticipantsNotModified &) {
				});
				latch->countDown();
			}).fail([=](const MTP::Error &) {
				latch->countDown();
			}).send();
		});

		latch->await(std::chrono::minutes(5));

		if (batch->empty()) break;

		for (auto &m : *batch) {
			result.push_back(std::move(m));
		}

		loadedCount = int(result.size());
		offset = int(result.size());

		if (int(batch->size()) < kParticipantsPageLimit) {
			break;
		}
	}

	return result;
}

QString EscapeCsvField(const QString &field) {
	if (field.contains(u',') || field.contains(u'"')
			|| field.contains(u'\n')) {
		return u"\""_q + QString(field).replace(u"\""_q, u"\"\""_q) + u"\""_q;
	}
	return field;
}

void WriteMembersCSV(
		const QString &filePath,
		const std::vector<MemberInfo> &members) {
	QFile file(filePath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
		return;
	}

	QTextStream out(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	out.setEncoding(QStringConverter::Utf8);
#else
	out.setCodec("UTF-8");
#endif

	// Header.
	out << "id,username,first_name,last_name,phone,joined_date\n";

	for (const auto &m : members) {
		out << m.id.bare
			<< u","_q << EscapeCsvField(m.username)
			<< u","_q << EscapeCsvField(m.firstName)
			<< u","_q << EscapeCsvField(m.lastName)
			<< u","_q << EscapeCsvField(m.phone)
			<< u","_q << m.joinedDate
			<< u"\n"_q;
	}

	file.close();
}

int RandomDelay() {
	return kAddDelayMinMs
		+ (base::RandomValue<uint32>()
			% (kAddDelayMaxMs - kAddDelayMinMs));
}

QString BuildImportProgressText(
		const std::shared_ptr<ImportState> &state) {
	const auto added = state->addedCount.load();
	const auto skipped = state->skippedCount.load();
	const auto failed = state->failedCount.load();
	const auto total = int(state->members.size());
	const auto current = state->currentIndex.load();

	if (state->paused) {
		return u"Adding paused (rate limit). Resuming soon... [%1/%2]"_q
			.arg(added).arg(total);
	}

	const auto nextMs = state->nextAddTimeMs.load();
	const auto now = crl::now();
	const auto waitSecs = (nextMs > now) ? int((nextMs - now) / 1000) : 0;

	auto text = u"Adding members: %1/%2 added"_q.arg(added).arg(total);
	if (skipped > 0) {
		text += u", %1 skipped"_q.arg(skipped);
	}
	if (failed > 0) {
		text += u", %1 failed"_q.arg(failed);
	}
	if (waitSecs > 0) {
		text += u" \u2014 next in %1s"_q.arg(waitSecs);
	}
	if (added >= kDailyLimit) {
		text = u"Daily limit reached (%1/%2). Try again tomorrow."_q
			.arg(added).arg(total);
	}

	return text;
}

void AddSingleMember(
		not_null<Main::Session*> session,
		not_null<ChannelData*> destChannel,
		not_null<UserData*> user,
		std::shared_ptr<ImportState> state) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto success = std::make_shared<bool>(false);
	auto floodWait = std::make_shared<int>(0);
	auto peerFlood = std::make_shared<bool>(false);

	crl::on_main([=] {
		auto users = QVector<MTPInputUser>();
		users.push_back(user->inputUser());

		session->api().request(MTPchannels_InviteToChannel(
			destChannel->inputChannel(),
			MTP_vector<MTPInputUser>(users)
		)).done([=](const MTPmessages_InvitedUsers &result) {
			const auto &data = result.data();
			session->api().applyUpdates(data.vupdates());
			*success = true;
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			const auto type = error.type();
			if (type.startsWith(u"FLOOD_WAIT_"_q)
					|| type.startsWith(u"FLOOD_PREMIUM_WAIT_"_q)) {
				const auto underscore = type.lastIndexOf('_');
				*floodWait = (underscore >= 0)
					? type.mid(underscore + 1).toInt()
					: 60;
			} else if (type == u"PEER_FLOOD"_q) {
				*peerFlood = true;
			}
			// USER_PRIVACY_RESTRICTED, USER_NOT_MUTUAL_CONTACT,
			// USER_CHANNELS_TOO_MUCH, etc. → skip.
			latch->countDown();
		}).send();
	});

	latch->await(std::chrono::minutes(10));

	if (*success) {
		state->addedCount++;
	} else if (*peerFlood) {
		// PEER_FLOOD: Telegram flagged us. Pause 24h.
		state->paused = true;
		const auto pauseMs = 24 * 60 * 60 * 1000LL;
		state->nextAddTimeMs = crl::now() + pauseMs;
		std::this_thread::sleep_for(std::chrono::hours(24));
		state->paused = false;
	} else if (*floodWait > 0) {
		// FLOOD_WAIT: wait specified time + buffer.
		state->paused = true;
		const auto waitMs = (*floodWait * 1000LL)
			+ (*floodWait * 1000LL * kFloodWaitBufferPct / 100);
		state->nextAddTimeMs = crl::now() + waitMs;
		std::this_thread::sleep_for(
			std::chrono::milliseconds(waitMs));
		state->paused = false;
		// Retry this user (don't increment index).
		return;
	} else {
		state->skippedCount++;
	}

	state->currentIndex++;
}

void RunImport(
		not_null<Window::SessionController*> controller,
		not_null<ChannelData*> destChannel,
		std::shared_ptr<ImportState> state) {
	const auto session = &controller->session();

	for (int i = state->currentIndex.load();
			i < int(state->members.size()) && !state->stopRequested;
			/* increment in AddSingleMember */) {
		const auto &member = state->members[i];

		// Skip if no UserData (can't construct InputUser).
		if (!member.userData) {
			state->skippedCount++;
			state->currentIndex++;
			i = state->currentIndex.load();
			continue;
		}

		// Skip bots.
		if (member.userData->isBot()) {
			state->skippedCount++;
			state->currentIndex++;
			i = state->currentIndex.load();
			continue;
		}

		// Daily limit check.
		if (state->addedCount.load() >= kDailyLimit) {
			break;
		}

		AddSingleMember(
			session,
			destChannel,
			not_null<UserData*>(member.userData),
			state);

		i = state->currentIndex.load();

		if (state->stopRequested) break;
		if (state->addedCount.load() >= kDailyLimit) break;

		// Batch pause every kBatchPauseCount.
		if (state->addedCount.load() > 0
				&& (state->addedCount.load() % kBatchPauseCount) == 0) {
			state->paused = true;
			state->nextAddTimeMs = crl::now() + kBatchPauseMs;
			std::this_thread::sleep_for(
				std::chrono::milliseconds(kBatchPauseMs));
			state->paused = false;
		}

		// Random delay between adds.
		const auto delay = RandomDelay();
		state->nextAddTimeMs = crl::now() + delay;
		std::this_thread::sleep_for(
			std::chrono::milliseconds(delay));
	}

	state->running = false;

	const auto added = state->addedCount.load();
	const auto skipped = state->skippedCount.load();
	const auto total = int(state->members.size());
	const auto hitLimit = (added >= kDailyLimit)
		&& (state->currentIndex.load() < total);

	crl::on_main([=] {
		if (state->progressTimer) {
			state->progressTimer->cancel();
			state->progressTimer.reset();
		}
		if (const auto s = state->progressToast.get()) {
			s->hide();
		}

		auto text = u"Added %1 members"_q.arg(added);
		if (skipped > 0) text += u", %1 skipped"_q.arg(skipped);
		if (hitLimit) {
			text += u". Daily limit reached \u2014 run again tomorrow.";
		} else {
			text += u". Done!";
		}
		controller->showToast(text);
	});
}

} // namespace

void ShowExportMembersBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto channel = peer->asChannel();
	if (!channel) {
		controller->showToast(u"Only channels/supergroups supported."_q);
		return;
	}

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Export Members"_q));

		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Export all members of \"%1\" to CSV."_q
				.arg(peer->name()),
			st::boxLabel));

		const auto statusLabel = box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Loading members..."_q,
			st::boxLabel));

		const auto exportButton = box->addButton(
			rpl::single(u"Export"_q),
			[=] {});
		exportButton->setEnabled(false);

		box->addButton(rpl::single(u"Cancel"_q), [=] {
			box->closeBox();
		});

		auto stopFlag = std::make_shared<std::atomic<bool>>(false);
		auto loadedCount = std::make_shared<std::atomic<int>>(0);
		auto members = std::make_shared<std::vector<MemberInfo>>();

		const auto session = &controller->session();
		crl::async([=] {
			*members = LoadAllParticipants(
				session,
				peer,
				*stopFlag,
				*loadedCount);

			crl::on_main([=] {
				statusLabel->setText(
					u"Loaded %1 members. Ready to export."_q
						.arg(members->size()));
				exportButton->setEnabled(true);
			});
		});

		// Poll loading progress.
		const auto timer = box->lifetime().make_state<base::Timer>();
		timer->setCallback([=] {
			const auto count = loadedCount->load();
			if (count > 0) {
				statusLabel->setText(
					u"Loading members: %1..."_q.arg(count));
			}
		});
		timer->callEach(500);

		exportButton->setClickedCallback([=] {
			if (members->empty()) {
				controller->showToast(u"No members found."_q);
				box->closeBox();
				return;
			}

			const auto desktopPath =
				QStandardPaths::writableLocation(
					QStandardPaths::DesktopLocation);
			const auto safeName = QString(peer->name())
				.replace(QRegularExpression(u"[^\\w\\s-]"_q), u""_q)
				.replace(u' ', u'_');
			const auto defaultPath = desktopPath
				+ u"/members_"_q + safeName + u".csv"_q;

			FileDialog::GetWritePath(
				box.get(),
				u"Save Members CSV"_q,
				u"CSV files (*.csv)"_q,
				defaultPath,
				crl::guard(box, [=](QString &&filePath) {
					if (filePath.isEmpty()) return;

					WriteMembersCSV(filePath, *members);
					controller->showToast(
						u"Exported %1 members to:\n%2"_q
							.arg(members->size())
							.arg(filePath));
					box->closeBox();
				}));
		});

		box->lifetime().add([stopFlag] {
			*stopFlag = true;
		});
	}));
}

void ShowImportMembersBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer) {
	const auto sourceChannel = sourcePeer->asChannel();
	if (!sourceChannel) {
		controller->showToast(
			u"Only channels/supergroups supported."_q);
		return;
	}

	auto state = std::make_shared<ImportState>();

	// Step 1: Choose destination group.
	const auto weak = base::make_weak(controller);
	Window::ShowChooseRecipientBox(
		controller,
		[=](not_null<Data::Thread*> thread) -> bool {
			const auto strong = weak.get();
			if (!strong) return false;

			const auto destPeer = thread->peer();
			const auto destChannel = destPeer->asChannel();
			if (!destChannel || !destChannel->canAddMembers()) {
				strong->showToast(
					u"You must be admin in the destination group."_q);
				return false;
			}

			// Step 2: Show confirmation dialog.
			strong->show(Box([=](not_null<Ui::GenericBox*> box) {
				box->setTitle(rpl::single(u"Import Members"_q));

				box->addRow(object_ptr<Ui::FlatLabel>(
					box,
					u"Add members from \"%1\" to \"%2\"."_q
						.arg(sourcePeer->name())
						.arg(destPeer->name()),
					st::boxLabel));

				const auto statusLabel =
					box->addRow(object_ptr<Ui::FlatLabel>(
						box,
						u"Loading source members..."_q,
						st::boxLabel));

				box->addRow(object_ptr<Ui::FlatLabel>(
					box,
					u"\u26A0 Rate limited to ~40 users/day to "
					u"protect your account."_q,
					st::boxLabel));

				const auto startButton = box->addButton(
					rpl::single(u"Start Adding"_q),
					[=] {});
				startButton->setEnabled(false);

				box->addButton(rpl::single(u"Cancel"_q), [=] {
					state->stopRequested = true;
					box->closeBox();
				});

				// Load source members.
				const auto session = &strong->session();
				crl::async([=] {
					state->members = LoadAllParticipants(
						session,
						sourcePeer,
						state->stopRequested,
						state->loadedMembers);
					state->totalMembers = int(state->members.size());
					state->loadingDone = true;

					crl::on_main([=] {
						const auto count = int(state->members.size());
						const auto days = (count + kDailyLimit - 1)
							/ kDailyLimit;
						statusLabel->setText(
							u"Found %1 members. "
							u"Estimated time: ~%2 day(s)."_q
								.arg(count).arg(days));
						startButton->setEnabled(true);
					});
				});

				// Poll loading progress.
				const auto timer =
					box->lifetime().make_state<base::Timer>();
				timer->setCallback([=] {
					if (state->loadingDone) {
						timer->cancel();
						return;
					}
					const auto count = state->loadedMembers.load();
					if (count > 0) {
						statusLabel->setText(
							u"Loading members: %1..."_q.arg(count));
					}
				});
				timer->callEach(500);

				startButton->setClickedCallback([=] {
					if (state->members.empty()) {
						strong->showToast(u"No members to add."_q);
						box->closeBox();
						return;
					}

					state->running = true;
					state->addedCount = 0;
					state->skippedCount = 0;
					state->failedCount = 0;
					state->currentIndex = 0;

					box->closeBox();

					// Show progress toast.
					state->progressToast = strong->showToast({
						.text = { u"Adding members: starting..."_q },
						.attach = RectPart::Top,
						.infinite = true,
					});

					state->progressTimer =
						std::make_unique<base::Timer>();
					state->progressTimer->setCallback([=] {
						if (!state->running) {
							state->progressTimer->cancel();
							return;
						}
						if (const auto s =
								state->progressToast.get()) {
							s->hide();
						}
						state->progressToast =
							strong->showToast({
								.text = {
									BuildImportProgressText(state)
								},
								.attach = RectPart::Top,
								.infinite = true,
							});
					});
					state->progressTimer->callEach(2000);

					crl::async([=] {
						RunImport(strong, destChannel, state);
					});
				});

				box->lifetime().add([state] {
					if (!state->running) {
						state->stopRequested = true;
					}
				});
			}));

			return true;
		},
		rpl::single(u"Choose destination group..."_q));
}

} // namespace AyuMemberTools
