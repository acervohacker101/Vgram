// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/backup/chat_backup.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "ayu/features/forward/bulk_forward.h"
#include "ayu/utils/telegram_helpers.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"

#include <QDateTime>
#include <QFile>
#include <QMutex>
#include <QStandardPaths>
#include <QTextStream>

#include <optional>
#include <thread>

namespace VgramBackup {
namespace {

// Every request gets a real timeout; the old code waited on the main
// thread, so the UI froze for the whole wait and the answer never came.
constexpr auto kRequestTimeout = std::chrono::seconds(20);
constexpr auto kExportDelay = std::chrono::milliseconds(400);
constexpr auto kJoinDelay = std::chrono::seconds(3);
constexpr auto kAdminMessageDelay = std::chrono::seconds(5);
constexpr auto kMaxAdminsToMessage = 5;
constexpr auto kMaxFloodWaitSeconds = 15 * 60;
constexpr auto kFloodRetries = 3;
constexpr auto kAdminsLimit = 50;
constexpr auto kInvitesLimit = 20;

// ============================================================
// Job logger: Desktop/vgram_backup.log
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
	gLogFile = new QFile(desktop + u"/vgram_backup.log"_q);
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
	delete gLogFile;
	gLogFile = nullptr;
}

// ============================================================
// Worker-side helpers.
// ============================================================
struct Ctx {
	std::shared_ptr<BackupJob> job;
	not_null<Main::Session*> session;
	Fn<void()> onChanged;
};

void Notify(const Ctx &ctx) {
	if (ctx.onChanged) {
		crl::on_main(ctx.onChanged);
	}
}

void SetStep(const Ctx &ctx, const QString &step) {
	{
		auto lock = std::lock_guard(ctx.job->mutex);
		ctx.job->currentStep = step;
	}
	Notify(ctx);
}

void SetItem(
		const Ctx &ctx,
		int index,
		ItemStatus status,
		const QString &note = QString()) {
	{
		auto lock = std::lock_guard(ctx.job->mutex);
		auto &item = ctx.job->items[index];
		item.status = status;
		if (!note.isEmpty()) {
			item.note = note;
		}
	}
	Notify(ctx);
}

// Sleeps in small steps so Pause / Stop stay responsive.
void SleepChecked(const Ctx &ctx, std::chrono::milliseconds total) {
	const auto step = std::chrono::milliseconds(200);
	auto slept = std::chrono::milliseconds(0);
	while (slept < total && !ctx.job->stopRequested) {
		AyuBulkForward::WaitWhilePaused(
			ctx.job->paused,
			ctx.job->stopRequested);
		std::this_thread::sleep_for(step);
		slept += step;
	}
}

// Sleeps `seconds` while showing a countdown in the window.
void SleepWithCountdown(
		const Ctx &ctx,
		int seconds,
		const QString &format) {
	for (auto left = seconds; left > 0 && !ctx.job->stopRequested; --left) {
		SetStep(ctx, format.arg(left));
		SleepChecked(ctx, std::chrono::seconds(1));
	}
}

[[nodiscard]] int ParseFloodWait(const QString &type) {
	if (!type.startsWith(u"FLOOD_WAIT_"_q)
		&& !type.startsWith(u"FLOOD_PREMIUM_WAIT_"_q)) {
		return 0;
	}
	const auto underscore = type.lastIndexOf('_');
	return (underscore >= 0) ? type.mid(underscore + 1).toInt() : 60;
}

struct RpcResult {
	bool ok = false;
	bool timedOut = false;
	int floodWait = 0;
	QString error;
};

// Sends one request from the worker thread and waits for its answer.
// `make` runs on the main thread and may return nullopt when the peer is
// gone; `done` runs on the main thread with the response. On timeout the
// request is cancelled and late answers are ignored.
template <typename Request>
[[nodiscard]] RpcResult SendSync(
		not_null<Main::Session*> session,
		Fn<std::optional<Request>()> make,
		Fn<void(const typename Request::ResponseType&)> done) {
	struct State {
		std::mutex mutex;
		RpcResult result;
		mtpRequestId requestId = 0;
		bool abandoned = false;
	};
	auto state = std::make_shared<State>();
	auto latch = std::make_shared<TimedCountDownLatch>(1);

	crl::on_main([=] {
		auto request = make();
		if (!request) {
			auto lock = std::lock_guard(state->mutex);
			state->result.error = u"Chat not found in this account."_q;
			latch->countDown();
			return;
		}
		const auto id = session->api().request(
			std::move(*request)
		).done([=](const typename Request::ResponseType &response) {
			{
				auto lock = std::lock_guard(state->mutex);
				if (state->abandoned) {
					return;
				}
			}
			done(response);
			auto lock = std::lock_guard(state->mutex);
			state->result.ok = true;
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			auto lock = std::lock_guard(state->mutex);
			if (state->abandoned) {
				return;
			}
			state->result.error = error.type();
			state->result.floodWait = ParseFloodWait(error.type());
			latch->countDown();
		}).send();
		auto lock = std::lock_guard(state->mutex);
		state->requestId = id;
	});

	if (!latch->await(kRequestTimeout)) {
		auto lock = std::lock_guard(state->mutex);
		state->abandoned = true;
		const auto id = state->requestId;
		crl::on_main([=] {
			if (id) {
				session->api().request(id).cancel();
			}
		});
		state->result.timedOut = true;
		state->result.error = u"Timed out"_q;
		return state->result;
	}
	auto lock = std::lock_guard(state->mutex);
	return state->result;
}

// Retries on FLOOD_WAIT (waiting what Telegram asks, with a countdown)
// and once on timeout (after nudging the connection).
template <typename Sender>
[[nodiscard]] RpcResult WithRetries(
		const Ctx &ctx,
		const QString &what,
		Sender &&send) {
	auto floodRetries = 0;
	auto timeoutRetries = 0;
	while (true) {
		AyuBulkForward::WaitWhilePaused(
			ctx.job->paused,
			ctx.job->stopRequested);
		if (ctx.job->stopRequested) {
			auto result = RpcResult();
			result.error = u"Stopped"_q;
			return result;
		}
		SetStep(ctx, what);
		auto result = send();
		if (result.ok) {
			return result;
		}
		if (result.floodWait > 0
			&& result.floodWait <= kMaxFloodWaitSeconds
			&& floodRetries < kFloodRetries) {
			++floodRetries;
			JobLog(u"  %1: %2, waiting %3 s"_q
				.arg(what)
				.arg(result.error)
				.arg(result.floodWait));
			SleepWithCountdown(
				ctx,
				result.floodWait + 1,
				u"Telegram asked to wait: %1 s left (flood limit)"_q);
			continue;
		}
		if (result.timedOut && timeoutRetries < 1) {
			++timeoutRetries;
			JobLog(u"  %1: timed out, reconnecting"_q.arg(what));
			SetStep(ctx, u"%1: no answer, reconnecting..."_q.arg(what));
			const auto session = ctx.session;
			crl::on_main([=] {
				session->mtp().restart();
			});
			SleepChecked(ctx, std::chrono::seconds(3));
			continue;
		}
		return result;
	}
}

[[nodiscard]] QString InviteHashFromLink(const QString &link) {
	auto hash = link.trimmed();
	const auto plus = hash.lastIndexOf('+');
	const auto joinchat = hash.lastIndexOf(u"/joinchat/"_q);
	if (plus >= 0) {
		hash = hash.mid(plus + 1);
	} else if (joinchat >= 0) {
		hash = hash.mid(joinchat + 10);
	}
	while (hash.endsWith('/')) {
		hash.chop(1);
	}
	return hash;
}

// ============================================================
// Export.
// ============================================================
struct PeerSnapshot {
	bool found = false;
	bool isChannel = false;
	bool isBroadcast = false;
	bool canInvite = false;
	QString title;
	QString username;
	QString cachedLink;
	int members = 0;
	QStringList cachedAdmins; // basic groups keep admins locally
};

[[nodiscard]] PeerSnapshot SnapshotPeer(
		not_null<Main::Session*> session,
		PeerId peerId) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto result = std::make_shared<PeerSnapshot>();
	crl::on_main([=] {
		const auto peer = session->data().peerLoaded(peerId);
		if (!peer) {
			latch->countDown();
			return;
		}
		result->found = true;
		result->title = peer->name();
		if (const auto channel = peer->asChannel()) {
			result->isChannel = true;
			result->isBroadcast = channel->isBroadcast();
			result->username = channel->username();
			result->canInvite = channel->canHaveInviteLink();
			result->cachedLink = channel->inviteLink();
			result->members = channel->membersCount();
		} else if (const auto chat = peer->asChat()) {
			result->canInvite = chat->canHaveInviteLink();
			result->cachedLink = chat->inviteLink();
			result->members = chat->count;
			if (const auto creator = session->data().userLoaded(
					chat->creator)) {
				if (!creator->username().isEmpty()) {
					result->cachedAdmins.append(creator->username());
				}
			}
			for (const auto &admin : chat->admins) {
				if (!admin->username().isEmpty()
					&& !result->cachedAdmins.contains(admin->username())) {
					result->cachedAdmins.append(admin->username());
				}
			}
		}
		latch->countDown();
	});
	latch->await(kRequestTimeout);
	return *result;
}

// Returns the existing primary link of this account in the chat, or an
// empty string.
[[nodiscard]] RpcResult FetchExistingLink(
		const Ctx &ctx,
		PeerId peerId,
		std::shared_ptr<QString> link) {
	const auto session = ctx.session;
	return WithRetries(ctx, u"Looking up the invite link"_q, [&] {
		return SendSync<MTPmessages_GetExportedChatInvites>(session, [=] {
			const auto peer = session->data().peerLoaded(peerId);
			if (!peer) {
				return std::optional<MTPmessages_GetExportedChatInvites>();
			}
			return std::make_optional(MTPmessages_GetExportedChatInvites(
				MTP_flags(0),
				peer->input(),
				MTP_inputUserSelf(),
				MTPint(),
				MTPstring(),
				MTP_int(kInvitesLimit)));
		}, [=](const MTPmessages_ExportedChatInvites &result) {
			result.match([&](const MTPDmessages_exportedChatInvites &data) {
				session->data().processUsers(data.vusers());
				auto fallback = QString();
				for (const auto &invite : data.vinvites().v) {
					invite.match([&](const MTPDchatInviteExported &d) {
						if (d.is_revoked()) {
							return;
						}
						if (d.is_permanent() && link->isEmpty()) {
							*link = qs(d.vlink());
						} else if (fallback.isEmpty()
							&& !d.vexpire_date()
							&& !d.vusage_limit()) {
							fallback = qs(d.vlink());
						}
					}, [](const auto &) {
					});
				}
				if (link->isEmpty()) {
					*link = fallback;
				}
			});
		});
	});
}

[[nodiscard]] RpcResult CreateLink(
		const Ctx &ctx,
		PeerId peerId,
		std::shared_ptr<QString> link) {
	const auto session = ctx.session;
	return WithRetries(ctx, u"Creating an invite link"_q, [&] {
		return SendSync<MTPmessages_ExportChatInvite>(session, [=] {
			const auto peer = session->data().peerLoaded(peerId);
			if (!peer) {
				return std::optional<MTPmessages_ExportChatInvite>();
			}
			using Flag = MTPmessages_ExportChatInvite::Flag;
			return std::make_optional(MTPmessages_ExportChatInvite(
				MTP_flags(Flag(0)),
				peer->input(),
				MTP_int(0),
				MTP_int(0),
				MTP_string(),
				MTP_starsSubscriptionPricing(MTP_int(0), MTP_long(0))));
		}, [=](const MTPExportedChatInvite &result) {
			result.match([&](const MTPDchatInviteExported &data) {
				*link = qs(data.vlink());
			}, [](const auto &) {
			});
		});
	});
}

[[nodiscard]] RpcResult FetchAdmins(
		const Ctx &ctx,
		PeerId peerId,
		std::shared_ptr<QStringList> admins) {
	const auto session = ctx.session;
	return WithRetries(ctx, u"Getting the admins"_q, [&] {
		return SendSync<MTPchannels_GetParticipants>(session, [=] {
			const auto peer = session->data().peerLoaded(peerId);
			const auto channel = peer ? peer->asChannel() : nullptr;
			if (!channel) {
				return std::optional<MTPchannels_GetParticipants>();
			}
			return std::make_optional(MTPchannels_GetParticipants(
				channel->inputChannel(),
				MTP_channelParticipantsAdmins(),
				MTP_int(0),
				MTP_int(kAdminsLimit),
				MTP_long(0)));
		}, [=](const MTPchannels_ChannelParticipants &result) {
			result.match([&](const MTPDchannels_channelParticipants &data) {
				session->data().processUsers(data.vusers());
				const auto add = [&](UserId userId, bool first) {
					const auto user = session->data().userLoaded(userId);
					if (!user || user->username().isEmpty()
						|| admins->contains(user->username())) {
						return;
					}
					if (first) {
						admins->prepend(user->username());
					} else {
						admins->append(user->username());
					}
				};
				for (const auto &p : data.vparticipants().v) {
					p.match([&](const MTPDchannelParticipantCreator &c) {
						add(UserId(c.vuser_id().v), true);
					}, [&](const MTPDchannelParticipantAdmin &a) {
						add(UserId(a.vuser_id().v), false);
					}, [](const auto &) {
					});
				}
			}, [](const auto &) {
			});
		});
	});
}

// Returns true when a network request was made (so the caller can pace).
bool ExportItemSync(const Ctx &ctx, int index) {
	const auto job = ctx.job;
	auto peerId = PeerId();
	auto title = QString();
	{
		auto lock = std::lock_guard(job->mutex);
		peerId = job->items[index].peerId;
		title = job->items[index].entry.title;
	}
	SetItem(ctx, index, ItemStatus::Working);
	SetStep(ctx, u"Reading chat info"_q);

	const auto snap = SnapshotPeer(ctx.session, peerId);
	if (!snap.found) {
		JobLog(u"[%1] '%2' not found in this account"_q
			.arg(index + 1)
			.arg(title));
		SetItem(ctx, index, ItemStatus::Failed,
			u"Chat not found in this account"_q);
		return false;
	}

	auto entry = BackupEntry();
	entry.id = peerId.value;
	entry.title = snap.title;
	entry.username = snap.username;
	entry.members = snap.members;
	const auto isPublic = !snap.username.isEmpty();
	entry.type = snap.isBroadcast
		? (isPublic ? u"public_channel"_q : u"private_channel"_q)
		: (isPublic ? u"public_group"_q : u"private_group"_q);

	auto requested = false;
	auto notes = QStringList();
	if (isPublic) {
		entry.inviteLink = u"https://t.me/"_q + snap.username;
		notes.append(u"public"_q);
	} else {
		if (job->fetchInviteLinks && snap.canInvite) {
			auto link = std::make_shared<QString>(snap.cachedLink);
			if (link->isEmpty()) {
				requested = true;
				const auto looked = FetchExistingLink(ctx, peerId, link);
				if (!looked.ok && !job->stopRequested) {
					JobLog(u"[%1] '%2' getExportedChatInvites: %3"_q
						.arg(index + 1)
						.arg(title)
						.arg(looked.error));
				}
			}
			if (link->isEmpty() && !job->stopRequested) {
				requested = true;
				const auto created = CreateLink(ctx, peerId, link);
				if (created.ok && !link->isEmpty()) {
					notes.append(u"link created"_q);
				} else if (!job->stopRequested) {
					notes.append(u"no link (%1)"_q.arg(created.error));
					JobLog(u"[%1] '%2' exportChatInvite: %3"_q
						.arg(index + 1)
						.arg(title)
						.arg(created.error));
				}
			} else if (!link->isEmpty()) {
				notes.append(u"link"_q);
			}
			entry.inviteLink = *link;
		} else if (job->fetchInviteLinks) {
			notes.append(u"not admin, no link"_q);
		}

		if (snap.isChannel) {
			if (!job->stopRequested) {
				requested = true;
				auto admins = std::make_shared<QStringList>();
				const auto fetched = FetchAdmins(ctx, peerId, admins);
				entry.admins = *admins;
				if (!fetched.ok && !job->stopRequested) {
					notes.append(u"admins: %1"_q.arg(fetched.error));
					JobLog(u"[%1] '%2' getParticipants: %3"_q
						.arg(index + 1)
						.arg(title)
						.arg(fetched.error));
				}
			}
		} else {
			entry.admins = snap.cachedAdmins;
		}
		if (!entry.admins.isEmpty()) {
			notes.append(u"%1 admin(s)"_q.arg(entry.admins.size()));
		}
	}

	{
		auto lock = std::lock_guard(job->mutex);
		job->items[index].entry = entry;
	}
	if (job->stopRequested) {
		SetItem(ctx, index, ItemStatus::Stopped);
		return requested;
	}
	JobLog(u"[%1] '%2' %3 link='%4' admins=%5"_q
		.arg(index + 1)
		.arg(entry.title)
		.arg(entry.type)
		.arg(entry.inviteLink)
		.arg(entry.admins.size()));
	SetItem(ctx, index, ItemStatus::Done, notes.join(u", "_q));
	return requested;
}

[[nodiscard]] QString CsvEscape(QString value) {
	value.replace(u"\""_q, u"\"\""_q);
	return u"\""_q + value + u"\""_q;
}

// Writes every exported row (Done items). Returns an error or empty.
[[nodiscard]] QString WriteCsv(const BackupJob &job) {
	QFile file(job.filePath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
		return u"Cannot write %1"_q.arg(job.filePath);
	}
	QTextStream out(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	out.setEncoding(QStringConverter::Utf8);
#else
	out.setCodec("UTF-8");
#endif
	out << u"type,title,username,invite_link,id,members,admin_usernames\n"_q;
	auto lock = std::lock_guard(job.mutex);
	for (const auto &item : job.items) {
		if (item.status != ItemStatus::Done) {
			continue;
		}
		const auto &e = item.entry;
		out << e.type << ','
			<< CsvEscape(e.title) << ','
			<< e.username << ','
			<< e.inviteLink << ','
			<< e.id << ','
			<< e.members << ','
			<< e.admins.join(u";"_q) << '\n';
	}
	out.flush();
	file.close();
	return (file.error() == QFileDevice::NoError)
		? QString()
		: u"Error writing %1"_q.arg(job.filePath);
}

// ============================================================
// Import.
// ============================================================
enum class JoinOutcome {
	Joined,
	Already,
	RequestSent,
	Failed,
	Fatal,
};

struct JoinResult {
	JoinOutcome outcome = JoinOutcome::Failed;
	QString note;
};

[[nodiscard]] JoinResult FromJoinError(const QString &error) {
	auto result = JoinResult();
	if (error == u"USER_ALREADY_PARTICIPANT"_q) {
		result.outcome = JoinOutcome::Already;
		result.note = u"already a member"_q;
	} else if (error == u"INVITE_REQUEST_SENT"_q) {
		result.outcome = JoinOutcome::RequestSent;
		result.note = u"join request sent, waiting for approval"_q;
	} else if (error == u"CHANNELS_TOO_MUCH"_q) {
		result.outcome = JoinOutcome::Fatal;
		result.note = u"this account reached the limit of groups and channels"_q;
	} else if (error == u"INVITE_HASH_EXPIRED"_q) {
		result.note = u"invite link expired"_q;
	} else if (error == u"INVITE_HASH_INVALID"_q) {
		result.note = u"invite link invalid"_q;
	} else if (error == u"USERS_TOO_MUCH"_q) {
		result.note = u"group is full"_q;
	} else if (error == u"CHANNEL_PRIVATE"_q
		|| error == u"CHANNEL_INVALID"_q
		|| error == u"CHAT_INVALID"_q) {
		result.note = u"chat unavailable"_q;
	} else if (error == u"USERNAME_NOT_OCCUPIED"_q
		|| error == u"USERNAME_INVALID"_q) {
		result.note = u"username no longer exists"_q;
	} else if (error == u"USER_BANNED_IN_CHANNEL"_q
		|| error == u"CHAT_WRITE_FORBIDDEN"_q) {
		result.note = u"banned in this chat"_q;
	} else if (error == u"Stopped"_q) {
		result.note = QString();
	} else {
		result.note = error;
	}
	return result;
}

[[nodiscard]] JoinResult JoinByUsername(
		const Ctx &ctx,
		const QString &username) {
	const auto session = ctx.session;
	auto resolved = std::make_shared<PeerId>();
	auto alreadyIn = std::make_shared<bool>(false);
	auto isChannel = std::make_shared<bool>(false);
	const auto found = WithRetries(
		ctx,
		u"Resolving @%1"_q.arg(username),
		[&] {
		return SendSync<MTPcontacts_ResolveUsername>(session, [=] {
			return std::make_optional(MTPcontacts_ResolveUsername(
				MTP_flags(0),
				MTP_string(username),
				MTP_string()));
		}, [=](const MTPcontacts_ResolvedPeer &result) {
			session->data().processUsers(result.data().vusers());
			session->data().processChats(result.data().vchats());
			*resolved = peerFromMTP(result.data().vpeer());
			if (const auto peer = session->data().peerLoaded(*resolved)) {
				if (const auto channel = peer->asChannel()) {
					*isChannel = true;
					*alreadyIn = channel->amIn();
				}
			}
		});
	});
	if (!found.ok) {
		return FromJoinError(found.error);
	}
	if (!*isChannel) {
		return { JoinOutcome::Failed, u"@%1 is not a group or channel"_q
			.arg(username) };
	}
	if (*alreadyIn) {
		return { JoinOutcome::Already, u"already a member"_q };
	}

	const auto peerId = *resolved;
	const auto joined = WithRetries(ctx, u"Joining @%1"_q.arg(username), [&] {
		return SendSync<MTPchannels_JoinChannel>(session, [=] {
			const auto peer = session->data().peerLoaded(peerId);
			const auto channel = peer ? peer->asChannel() : nullptr;
			if (!channel) {
				return std::optional<MTPchannels_JoinChannel>();
			}
			return std::make_optional(MTPchannels_JoinChannel(
				channel->inputChannel()));
		}, [=](const MTPmessages_ChatInviteJoinResult &result) {
			result.match([&](const MTPDmessages_chatInviteJoinResultOk &d) {
				session->api().applyUpdates(d.vupdates());
			}, [](const auto &) {
			});
		});
	});
	if (!joined.ok) {
		return FromJoinError(joined.error);
	}
	return { JoinOutcome::Joined, u"joined"_q };
}

[[nodiscard]] JoinResult JoinByLink(const Ctx &ctx, const QString &link) {
	const auto session = ctx.session;
	const auto hash = InviteHashFromLink(link);
	if (hash.isEmpty()) {
		return { JoinOutcome::Failed, u"invite link invalid"_q };
	}

	// 1. Check first: cheap, and tells us when we are already inside.
	auto already = std::make_shared<bool>(false);
	auto requestNeeded = std::make_shared<bool>(false);
	const auto checked = WithRetries(ctx, u"Checking the invite link"_q, [&] {
		return SendSync<MTPmessages_CheckChatInvite>(session, [=] {
			return std::make_optional(MTPmessages_CheckChatInvite(
				MTP_string(hash)));
		}, [=](const MTPChatInvite &result) {
			result.match([&](const MTPDchatInviteAlready &d) {
				session->data().processChat(d.vchat());
				*already = true;
			}, [&](const MTPDchatInvite &d) {
				*requestNeeded = d.is_request_needed();
			}, [](const MTPDchatInvitePeek &) {
			});
		});
	});
	if (!checked.ok) {
		return FromJoinError(checked.error);
	}
	if (*already) {
		return { JoinOutcome::Already, u"already a member"_q };
	}

	// 2. Join.
	const auto step = *requestNeeded
		? u"Sending a join request"_q
		: u"Joining by invite link"_q;
	const auto joined = WithRetries(ctx, step, [&] {
		return SendSync<MTPmessages_ImportChatInvite>(session, [=] {
			return std::make_optional(MTPmessages_ImportChatInvite(
				MTP_string(hash)));
		}, [=](const MTPmessages_ChatInviteJoinResult &result) {
			result.match([&](const MTPDmessages_chatInviteJoinResultOk &d) {
				session->api().applyUpdates(d.vupdates());
			}, [](const auto &) {
			});
		});
	});
	if (!joined.ok) {
		return FromJoinError(joined.error);
	}
	return { JoinOutcome::Joined, u"joined"_q };
}

// Messages up to kMaxAdminsToMessage admins asking for a new link.
[[nodiscard]] JoinResult AskAdmins(
		const Ctx &ctx,
		const BackupEntry &entry) {
	const auto session = ctx.session;
	auto sent = 0;
	auto count = 0;
	for (const auto &admin : entry.admins) {
		if (ctx.job->stopRequested || count >= kMaxAdminsToMessage) {
			break;
		}
		++count;
		if (sent > 0) {
			SleepChecked(ctx, kAdminMessageDelay);
		}
		const auto title = entry.title;
		const auto delivered = WithRetries(
			ctx,
			u"Asking @%1 for an invite link"_q.arg(admin),
			[&] {
			return SendSync<MTPcontacts_ResolveUsername>(session, [=] {
				return std::make_optional(MTPcontacts_ResolveUsername(
					MTP_flags(0),
					MTP_string(admin),
					MTP_string()));
			}, [=](const MTPcontacts_ResolvedPeer &result) {
				session->data().processUsers(result.data().vusers());
				session->data().processChats(result.data().vchats());
				const auto peerId = peerFromMTP(result.data().vpeer());
				const auto peer = session->data().peerLoaded(peerId);
				if (!peer || !peer->isUser()) {
					return;
				}
				const auto history = session->data().history(peer);
				auto action = Api::SendAction(history);
				action.clearDraft = false;
				auto message = Api::MessageToSend(action);
				message.textWithTags.text = u"Hi! I previously had access "
					"to the group \"%1\". Could you please send me an "
					"invite link so I can rejoin? Thank you!"_q.arg(title);
				session->api().sendMessage(std::move(message));
			});
		});
		if (delivered.ok) {
			++sent;
		} else {
			JobLog(u"  admin @%1: %2"_q.arg(admin).arg(delivered.error));
		}
	}
	if (sent == 0) {
		return { JoinOutcome::Failed, u"could not reach any admin"_q };
	}
	return { JoinOutcome::RequestSent, u"asked %1 admin(s) for a link"_q
		.arg(sent) };
}

// Returns false when the job must stop (fatal).
bool ImportItemSync(const Ctx &ctx, int index, bool &requested) {
	const auto job = ctx.job;
	auto entry = BackupEntry();
	{
		auto lock = std::lock_guard(job->mutex);
		entry = job->items[index].entry;
	}
	SetItem(ctx, index, ItemStatus::Working);

	auto result = JoinResult();
	requested = true;
	if (!entry.username.isEmpty()) {
		result = JoinByUsername(ctx, entry.username);
	} else if (!entry.inviteLink.isEmpty()) {
		result = JoinByLink(ctx, entry.inviteLink);
	} else if (!entry.admins.isEmpty()) {
		result = AskAdmins(ctx, entry);
	} else {
		requested = false;
		result = { JoinOutcome::Failed, u"nothing to join with"_q };
	}

	if (job->stopRequested && result.outcome != JoinOutcome::Joined) {
		SetItem(ctx, index, ItemStatus::Stopped);
		return true;
	}
	JobLog(u"[%1] '%2' -> %3 (%4)"_q
		.arg(index + 1)
		.arg(entry.title)
		.arg(int(result.outcome))
		.arg(result.note));
	switch (result.outcome) {
	case JoinOutcome::Joined:
		SetItem(ctx, index, ItemStatus::Done, result.note);
		break;
	case JoinOutcome::Already:
		requested = false; // no join happened, no need to pace
		SetItem(ctx, index, ItemStatus::Skipped, result.note);
		break;
	case JoinOutcome::RequestSent:
		SetItem(ctx, index, ItemStatus::RequestSent, result.note);
		break;
	case JoinOutcome::Failed:
		SetItem(ctx, index, ItemStatus::Failed, result.note);
		break;
	case JoinOutcome::Fatal:
		SetItem(ctx, index, ItemStatus::Failed, result.note);
		return false;
	}
	return true;
}

// ============================================================
// Shared runner.
// ============================================================
void MarkPendingStopped(const Ctx &ctx) {
	auto lock = std::lock_guard(ctx.job->mutex);
	for (auto &item : ctx.job->items) {
		if (item.status == ItemStatus::Pending
			|| item.status == ItemStatus::Working) {
			item.status = ItemStatus::Stopped;
		}
	}
}

void Finish(
		const Ctx &ctx,
		Fn<void()> onFinished,
		const QString &fatalText) {
	const auto job = ctx.job;
	{
		auto lock = std::lock_guard(job->mutex);
		if (!fatalText.isEmpty()) {
			job->fatal = true;
			job->fatalError = fatalText;
		}
		job->currentStep = QString();
	}
	job->currentIndex = -1;
	job->running = false;
	JobLog(u"=== end. done=%1 skipped=%2 requests=%3 failed=%4 fatal='%5'"_q
		.arg(job->countWith(ItemStatus::Done))
		.arg(job->countWith(ItemStatus::Skipped))
		.arg(job->countWith(ItemStatus::RequestSent))
		.arg(job->countWith(ItemStatus::Failed))
		.arg(fatalText));
	JobLogClose();
	const auto onChanged = ctx.onChanged;
	crl::on_main([=] {
		if (onChanged) {
			onChanged();
		}
		if (onFinished) {
			onFinished();
		}
	});
}

void Prepare(const std::shared_ptr<BackupJob> &job) {
	job->running = true;
	job->stopRequested = false;
	job->paused = false;
	job->fatal = false;
	job->currentIndex = -1;
	job->startedAtMs = QDateTime::currentMSecsSinceEpoch();
	auto lock = std::lock_guard(job->mutex);
	job->fatalError = QString();
	job->currentStep = QString();
}

} // namespace

int BackupJob::countWith(ItemStatus status) const {
	auto lock = std::lock_guard(mutex);
	auto count = 0;
	for (const auto &item : items) {
		if (item.status == status) {
			++count;
		}
	}
	return count;
}

int BackupJob::resolvedCount() const {
	auto lock = std::lock_guard(mutex);
	auto count = 0;
	for (const auto &item : items) {
		if (item.status != ItemStatus::Pending
			&& item.status != ItemStatus::Working) {
			++count;
		}
	}
	return count;
}

QString StatusText(ItemStatus status) {
	switch (status) {
	case ItemStatus::Pending: return u"pending"_q;
	case ItemStatus::Working: return u"working"_q;
	case ItemStatus::Done: return u"done"_q;
	case ItemStatus::Skipped: return u"skipped"_q;
	case ItemStatus::RequestSent: return u"request sent"_q;
	case ItemStatus::Failed: return u"FAILED"_q;
	case ItemStatus::Stopped: return u"stopped"_q;
	}
	return QString();
}

bool ReadBackupCsv(
		const QString &path,
		std::vector<BackupEntry> &out,
		QString &error) {
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		error = u"Cannot open %1"_q.arg(path);
		return false;
	}
	QTextStream in(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	in.setEncoding(QStringConverter::Utf8);
#else
	in.setCodec("UTF-8");
#endif
	if (!in.atEnd()) {
		in.readLine(); // header
	}
	while (!in.atEnd()) {
		const auto line = in.readLine();
		if (line.trimmed().isEmpty()) {
			continue;
		}
		auto fields = QStringList();
		auto inQuote = false;
		auto current = QString();
		for (auto i = 0; i != line.size(); ++i) {
			const auto ch = line[i];
			if (ch == '"') {
				if (inQuote && i + 1 < line.size() && line[i + 1] == '"') {
					current += '"';
					++i;
				} else {
					inQuote = !inQuote;
				}
			} else if (ch == ',' && !inQuote) {
				fields.append(current);
				current.clear();
			} else {
				current += ch;
			}
		}
		fields.append(current);
		if (fields.size() < 4) {
			continue;
		}
		auto entry = BackupEntry();
		entry.type = fields[0].trimmed();
		entry.title = fields[1];
		entry.username = fields[2].trimmed();
		if (entry.username.startsWith('@')) {
			entry.username = entry.username.mid(1);
		}
		entry.inviteLink = fields[3].trimmed();
		if (fields.size() >= 5) {
			entry.id = fields[4].trimmed().toLongLong();
		}
		if (fields.size() >= 6) {
			entry.members = fields[5].trimmed().toInt();
		}
		if (fields.size() >= 7) {
			for (auto admin : fields[6].split(';', Qt::SkipEmptyParts)) {
				admin = admin.trimmed();
				if (admin.startsWith('@')) {
					admin = admin.mid(1);
				}
				if (!admin.isEmpty()) {
					entry.admins.append(admin);
				}
			}
		}
		// A public chat exported as a t.me link only.
		if (entry.username.isEmpty()
			&& entry.inviteLink.contains(u"t.me/"_q)
			&& !entry.inviteLink.contains('+')
			&& !entry.inviteLink.contains(u"joinchat"_q)) {
			auto name = entry.inviteLink.section(u"t.me/"_q, 1);
			name = name.section('/', 0, 0).section('?', 0, 0);
			if (!name.isEmpty()) {
				entry.username = name;
			}
		}
		out.push_back(std::move(entry));
	}
	return true;
}

void RunExportJob(
		std::shared_ptr<BackupJob> job,
		not_null<Main::Session*> session,
		Fn<void()> onChanged,
		Fn<void()> onFinished) {
	Prepare(job);
	job->kind = JobKind::Export;
	const auto ctx = Ctx{ job, session, onChanged };

	crl::async([=] {
		JobLogOpen();
		JobLog(u"=== Backup export start: chats=%1 links=%2 file=%3"_q
			.arg(job->items.size())
			.arg(job->fetchInviteLinks ? 1 : 0)
			.arg(job->filePath));

		const auto total = int(job->items.size());
		for (auto i = 0; i != total; ++i) {
			if (job->stopRequested) {
				break;
			}
			job->currentIndex = i;
			const auto requested = ExportItemSync(ctx, i);
			if (requested && i + 1 != total) {
				SleepChecked(ctx, kExportDelay);
			}
		}
		MarkPendingStopped(ctx);

		SetStep(ctx, u"Writing the file"_q);
		const auto error = WriteCsv(*job);
		Finish(ctx, onFinished, error);
	});
}

void RunImportJob(
		std::shared_ptr<BackupJob> job,
		not_null<Main::Session*> session,
		Fn<void()> onChanged,
		Fn<void()> onFinished) {
	Prepare(job);
	job->kind = JobKind::Import;
	const auto ctx = Ctx{ job, session, onChanged };

	crl::async([=] {
		JobLogOpen();
		JobLog(u"=== Backup import start: entries=%1 file=%2"_q
			.arg(job->items.size())
			.arg(job->filePath));

		const auto total = int(job->items.size());
		for (auto i = 0; i != total; ++i) {
			if (job->stopRequested) {
				break;
			}
			job->currentIndex = i;
			auto requested = false;
			if (!ImportItemSync(ctx, i, requested)) {
				MarkPendingStopped(ctx);
				Finish(ctx, onFinished,
					u"This account reached Telegram's limit of groups and "
					"channels (CHANNELS_TOO_MUCH). Leave some chats and run "
					"the import again; chats already joined are skipped."_q);
				return;
			}
			if (requested && i + 1 != total && !job->stopRequested) {
				SleepWithCountdown(
					ctx,
					int(kJoinDelay.count()),
					u"Pausing %1 s between joins (anti-flood)"_q);
			}
		}
		MarkPendingStopped(ctx);
		Finish(ctx, onFinished, QString());
	});
}

} // namespace VgramBackup
