// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/agent/mcp_tools.h"

#include "ayu/features/agent/agent_config.h"
#include "ayu/features/download/bulk_download.h"
#include "ayu/features/forward/copy_forward.h"
#include "ayu/utils/telegram_helpers.h"

#include "api/api_common.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "base/random.h"
#include "core/application.h"
#include "core/version.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_messages.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_poll.h"
#include "data/data_search_controller.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/text/text_utilities.h"

#include <exception>
#include "styles/style_boxes.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QMutex>
#include <QtCore/QStandardPaths>
#include <QtCore/QTextStream>

#include <optional>
#include <thread>

namespace VgramMcp {
namespace {

constexpr auto kRpcTimeout = std::chrono::seconds(60);
constexpr auto kMaxFloodWaitSeconds = 120;
constexpr auto kMaxMessagesPerCall = 100;
constexpr auto kDefaultMessages = 50;
constexpr auto kMaxTopics = 500;
constexpr auto kTopicsPage = 100;
constexpr auto kDownloadTimeout = std::chrono::minutes(15);
constexpr auto kDownloadPoll = std::chrono::milliseconds(250);
constexpr auto kDownloadStall = std::chrono::seconds(300);
constexpr auto kTextLimit = 4000;

using Dialog = VgramAgent::DialogId;

struct ToolError {
	QString text;
};

// ---------------------------------------------------------------------
// Logging (Desktop/vgram_agent.log).
// ---------------------------------------------------------------------

QMutex LogMutex;

void Log(const QString &line) {
	auto lock = QMutexLocker(&LogMutex);
	const auto dir = QStandardPaths::writableLocation(
		QStandardPaths::DesktopLocation);
	auto file = QFile(dir + u"/vgram_agent.log"_q);
	if (!file.open(QIODevice::Append | QIODevice::Text)) {
		return;
	}
	auto stream = QTextStream(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	stream.setEncoding(QStringConverter::Utf8);
#else
	stream.setCodec("UTF-8");
#endif
	stream << QDateTime::currentDateTime().toString(u"yyyy-MM-dd HH:mm:ss"_q)
		<< ' ' << line << '\n';
}

// ---------------------------------------------------------------------
// Chat id <-> PeerId (Bot API style ids, what every agent already knows).
// ---------------------------------------------------------------------

constexpr auto kChannelBase = int64(1000000000000);

[[nodiscard]] Dialog ToDialog(PeerId id) {
	if (peerIsChannel(id)) {
		return -kChannelBase - int64(peerToChannel(id).bare);
	} else if (peerIsChat(id)) {
		return -int64(peerToChat(id).bare);
	}
	return int64(peerToUser(id).bare);
}

[[nodiscard]] PeerId FromDialog(Dialog id) {
	if (id <= -kChannelBase) {
		return peerFromChannel(ChannelId(-id - kChannelBase));
	} else if (id < 0) {
		return peerFromChat(ChatId(-id));
	}
	return peerFromUser(UserId(id));
}

[[nodiscard]] QString PeerType(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->isBroadcast()
			? u"channel"_q
			: channel->isForum()
			? u"forum"_q
			: u"supergroup"_q;
	} else if (peer->isChat()) {
		return u"group"_q;
	} else if (const auto user = peer->asUser()) {
		return user->isBot() ? u"bot"_q : u"user"_q;
	}
	return u"unknown"_q;
}

[[nodiscard]] QString IsoDate(TimeId date) {
	return QDateTime::fromSecsSinceEpoch(date).toUTC().toString(Qt::ISODate);
}

// ---------------------------------------------------------------------
// Argument access.
// ---------------------------------------------------------------------

[[nodiscard]] int64 ArgInt(
		const QJsonObject &args,
		const QString &name,
		int64 fallback = 0) {
	const auto value = args.value(name);
	if (value.isDouble()) {
		return int64(value.toDouble());
	} else if (value.isString()) {
		auto ok = false;
		const auto parsed = value.toString().trimmed().toLongLong(&ok);
		return ok ? parsed : fallback;
	}
	return fallback;
}

[[nodiscard]] QString ArgString(
		const QJsonObject &args,
		const QString &name,
		const QString &fallback = QString()) {
	const auto value = args.value(name);
	return value.isString() ? value.toString() : fallback;
}

[[nodiscard]] bool ArgBool(
		const QJsonObject &args,
		const QString &name,
		bool fallback = false) {
	const auto value = args.value(name);
	return value.isBool() ? value.toBool() : fallback;
}

[[nodiscard]] std::vector<MsgId> ArgIds(
		const QJsonObject &args,
		const QString &name) {
	auto result = std::vector<MsgId>();
	const auto value = args.value(name);
	if (value.isArray()) {
		for (const auto &entry : value.toArray()) {
			const auto id = entry.isString()
				? entry.toString().toLongLong()
				: int64(entry.toDouble());
			if (id > 0) {
				result.push_back(MsgId(id));
			}
		}
	} else if (value.isDouble() || value.isString()) {
		const auto id = ArgInt(args, name);
		if (id > 0) {
			result.push_back(MsgId(id));
		}
	}
	return result;
}

// ---------------------------------------------------------------------
// Session / peer resolution (main thread).
// ---------------------------------------------------------------------

[[nodiscard]] Main::Session *FindSession(const QString &account) {
	auto &domain = Core::App().domain();
	if (account.isEmpty()) {
		const auto &active = domain.active();
		if (active.sessionExists()) {
			return &active.session();
		}
		if (const auto some = domain.maybeLastOrSomeAuthedAccount()) {
			return some->sessionExists() ? &some->session() : nullptr;
		}
		return nullptr;
	}
	auto digits = QString();
	for (const auto ch : account) {
		if (ch.isDigit()) {
			digits.append(ch);
		}
	}
	for (const auto &entry : domain.accounts()) {
		if (!entry.account->sessionExists()) {
			continue;
		}
		const auto user = entry.account->session().user();
		const auto phone = user->phone();
		if (QString::number(user->id.value) == digits
			|| QString::number(peerToUser(user->id).bare) == digits
			|| (!digits.isEmpty() && !phone.isEmpty()
				&& phone.endsWith(digits))
			|| (!user->username().isEmpty()
				&& account.compare(
					u"@"_q + user->username(),
					Qt::CaseInsensitive) == 0)) {
			return &entry.account->session();
		}
	}
	return nullptr;
}

// Blocks the worker until `fn` ran on the main thread. Exceptions thrown
// by `fn` (ToolError etc.) are transported back and rethrown on the worker,
// never left to escape the main thread's event loop.
template <typename Fn>
void OnMain(Fn &&fn) {
	auto error = std::exception_ptr();
	crl::on_main_sync([&] {
		try {
			fn();
		} catch (...) {
			error = std::current_exception();
		}
	});
	if (error) {
		std::rethrow_exception(error);
	}
}

struct Ctx {
	Main::Session *session = nullptr; // null only for session-less tools
	QJsonObject args;
};

[[nodiscard]] PeerData *ResolvePeerOnMain(
		not_null<Main::Session*> session,
		const QJsonValue &value) {
	if (value.isString()) {
		auto text = value.toString().trimmed();
		if (text.startsWith('@')) {
			text = text.mid(1);
		}
		auto ok = false;
		const auto number = text.toLongLong(&ok);
		if (ok) {
			return session->data().peerLoaded(FromDialog(number));
		}
		if (text.startsWith(u"https://t.me/"_q)) {
			text = text.mid(13);
		} else if (text.startsWith(u"t.me/"_q)) {
			text = text.mid(5);
		}
		while (text.endsWith('/')) {
			text.chop(1);
		}
		return session->data().peerByUsername(text);
	} else if (value.isDouble()) {
		return session->data().peerLoaded(FromDialog(int64(value.toDouble())));
	}
	return nullptr;
}

// Main thread.
[[nodiscard]] not_null<PeerData*> RequirePeer(
		const Ctx &ctx,
		const QString &argName) {
	const auto value = ctx.args.value(argName);
	if (value.isUndefined() || value.isNull()) {
		throw ToolError{ u"Missing argument '%1'."_q.arg(argName) };
	}
	const auto peer = ResolvePeerOnMain(ctx.session, value);
	if (!peer) {
		throw ToolError{
			u"Chat '%1' is not known to this account. Use list_chats to "
			"find the chat_id; the chat must be in the account's chat "
			"list."_q.arg(value.isString()
				? value.toString()
				: QString::number(int64(value.toDouble()))) };
	}
	return peer;
}

// ---------------------------------------------------------------------
// Synchronous MTP requests (worker thread), with FLOOD_WAIT handling.
// ---------------------------------------------------------------------

struct RpcResult {
	bool ok = false;
	bool timedOut = false;
	int floodWait = 0;
	QString error;
};

[[nodiscard]] int ParseFloodWait(const QString &type) {
	if (!type.startsWith(u"FLOOD_WAIT_"_q)) {
		return 0;
	}
	return type.mid(11).toInt();
}

template <typename Request>
[[nodiscard]] RpcResult RpcOnce(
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
		auto request = std::optional<Request>();
		try {
			request = make();
		} catch (const ToolError &error) {
			auto lock = std::lock_guard(state->mutex);
			state->result.error = error.text;
			latch->countDown();
			return;
		} catch (const std::exception &error) {
			auto lock = std::lock_guard(state->mutex);
			state->result.error = QString::fromUtf8(error.what());
			latch->countDown();
			return;
		}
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
			try {
				done(response);
			} catch (const ToolError &error) {
				auto lock = std::lock_guard(state->mutex);
				state->result.error = error.text;
				latch->countDown();
				return;
			} catch (const std::exception &error) {
				auto lock = std::lock_guard(state->mutex);
				state->result.error = QString::fromUtf8(error.what());
				latch->countDown();
				return;
			}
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

	if (!latch->await(kRpcTimeout)) {
		auto lock = std::lock_guard(state->mutex);
		state->abandoned = true;
		const auto id = state->requestId;
		crl::on_main([=] {
			if (id) {
				session->api().request(id).cancel();
			}
		});
		state->result.timedOut = true;
		state->result.error = u"Telegram did not answer in time."_q;
		return state->result;
	}
	auto lock = std::lock_guard(state->mutex);
	return state->result;
}

template <typename Request>
[[nodiscard]] RpcResult Rpc(
		not_null<Main::Session*> session,
		Fn<std::optional<Request>()> make,
		Fn<void(const typename Request::ResponseType&)> done) {
	for (auto attempt = 0; attempt != 3; ++attempt) {
		auto result = RpcOnce<Request>(session, make, done);
		if (result.ok) {
			return result;
		}
		if (result.floodWait > 0 && result.floodWait <= kMaxFloodWaitSeconds) {
			Log(u"FLOOD_WAIT %1 s, waiting"_q.arg(result.floodWait));
			std::this_thread::sleep_for(
				std::chrono::seconds(result.floodWait + 1));
			continue;
		}
		if (result.timedOut && attempt == 0) {
			crl::on_main([=] { session->mtp().restart(); });
			std::this_thread::sleep_for(std::chrono::seconds(3));
			continue;
		}
		return result;
	}
	auto result = RpcResult();
	result.error = u"Gave up after repeated flood limits."_q;
	return result;
}

void Require(const RpcResult &result, const QString &what) {
	if (!result.ok) {
		throw ToolError{ u"%1 failed: %2"_q.arg(what, result.error) };
	}
}

// ---------------------------------------------------------------------
// JSON views of Telegram objects (main thread).
// ---------------------------------------------------------------------

[[nodiscard]] QJsonObject PeerJson(not_null<PeerData*> peer) {
	auto result = QJsonObject{
		{ u"chat_id"_q, double(ToDialog(peer->id)) },
		{ u"title"_q, peer->name() },
		{ u"type"_q, PeerType(peer) },
	};
	if (!peer->username().isEmpty()) {
		result.insert(u"username"_q, peer->username());
	}
	return result;
}

[[nodiscard]] QJsonObject ChatJson(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	auto result = PeerJson(peer);
	const auto history = session->data().history(peer);
	if (const auto channel = peer->asChannel()) {
		result.insert(u"members"_q, channel->membersCount());
		result.insert(u"is_forum"_q, channel->isForum());
		result.insert(u"is_public"_q, channel->isPublic());
		result.insert(u"am_in"_q, channel->amIn());
	} else if (const auto chat = peer->asChat()) {
		result.insert(u"members"_q, chat->count);
		result.insert(u"is_forum"_q, false);
		result.insert(u"am_in"_q, chat->amIn());
	}
	result.insert(u"unread_count"_q, history->unreadCount());
	if (const auto last = history->lastMessage()) {
		result.insert(u"last_message_id"_q, double(last->id.bare));
		result.insert(u"last_message_date"_q, IsoDate(last->date()));
	}
	return result;
}

[[nodiscard]] QString EntityTypeName(EntityType type) {
	switch (type) {
	case EntityType::Url: return u"url"_q;
	case EntityType::CustomUrl: return u"text_link"_q;
	case EntityType::Email: return u"email"_q;
	case EntityType::Hashtag: return u"hashtag"_q;
	case EntityType::Cashtag: return u"cashtag"_q;
	case EntityType::Mention: return u"mention"_q;
	case EntityType::MentionName: return u"text_mention"_q;
	case EntityType::BotCommand: return u"bot_command"_q;
	case EntityType::Phone: return u"phone"_q;
	case EntityType::Bold: return u"bold"_q;
	case EntityType::Italic: return u"italic"_q;
	case EntityType::Underline: return u"underline"_q;
	case EntityType::StrikeOut: return u"strikethrough"_q;
	case EntityType::Code: return u"code"_q;
	case EntityType::Pre: return u"pre"_q;
	case EntityType::Blockquote: return u"blockquote"_q;
	case EntityType::Spoiler: return u"spoiler"_q;
	case EntityType::CustomEmoji: return u"custom_emoji"_q;
	default: return QString();
	}
}

[[nodiscard]] QJsonObject MediaJson(not_null<HistoryItem*> item) {
	const auto media = item->media();
	if (!media) {
		return QJsonObject();
	}
	auto result = QJsonObject();
	if (const auto photo = media->photo()) {
		result.insert(u"type"_q, u"photo"_q);
		result.insert(u"width"_q, photo->width());
		result.insert(u"height"_q, photo->height());
		result.insert(
			u"size"_q,
			double(photo->imageByteSize(Data::PhotoSize::Large)));
	} else if (const auto document = media->document()) {
		const auto type = document->sticker()
			? u"sticker"_q
			: document->isVoiceMessage()
			? u"voice"_q
			: document->isVideoMessage()
			? u"video_note"_q
			: document->isAudioFile()
			? u"audio"_q
			: document->isAnimation()
			? u"gif"_q
			: document->isVideoFile()
			? u"video"_q
			: u"document"_q;
		result.insert(u"type"_q, type);
		result.insert(u"file_name"_q, document->filename());
		result.insert(u"mime"_q, document->mimeString());
		result.insert(u"size"_q, double(document->size));
		if (const auto duration = document->duration(); duration > 0) {
			result.insert(u"duration"_q, double(duration / 1000));
		}
	} else if (const auto webpage = media->webpage()) {
		result.insert(u"type"_q, u"webpage"_q);
		result.insert(u"url"_q, webpage->url);
		result.insert(u"site_name"_q, webpage->siteName);
		result.insert(u"title"_q, webpage->title);
		result.insert(u"description"_q, webpage->description.text);
	} else if (const auto poll = media->poll()) {
		result.insert(u"type"_q, u"poll"_q);
		result.insert(u"question"_q, poll->question.text);
	} else {
		result.insert(u"type"_q, u"other"_q);
	}
	if (media->hasSpoiler()) {
		result.insert(u"has_spoiler"_q, true);
	}
	return result;
}

[[nodiscard]] QJsonObject MessageJson(not_null<HistoryItem*> item) {
	const auto peer = item->history()->peer;
	auto result = QJsonObject{
		{ u"id"_q, double(item->id.bare) },
		{ u"chat_id"_q, double(ToDialog(peer->id)) },
		{ u"date"_q, IsoDate(item->date()) },
		{ u"date_unix"_q, double(item->date()) },
	};
	if (const auto topic = item->topicRootId(); topic) {
		result.insert(u"topic_id"_q, double(topic.bare));
	}
	if (item->isService()) {
		result.insert(u"is_service"_q, true);
		result.insert(u"text"_q, item->notificationText().text);
		return result;
	}
	const auto from = item->displayFrom()
		? not_null<PeerData*>(item->displayFrom())
		: item->from();
	result.insert(u"from"_q, PeerJson(from));
	if (item->out()) {
		result.insert(u"is_outgoing"_q, true);
	}
	const auto &text = item->originalText();
	result.insert(u"text"_q, text.text);
	auto entities = QJsonArray();
	auto links = QJsonArray();
	for (const auto &entity : text.entities) {
		const auto name = EntityTypeName(entity.type());
		if (name.isEmpty()) {
			continue;
		}
		auto json = QJsonObject{
			{ u"type"_q, name },
			{ u"offset"_q, entity.offset() },
			{ u"length"_q, entity.length() },
		};
		if (entity.type() == EntityType::Url) {
			const auto url = text.text.mid(entity.offset(), entity.length());
			links.append(url);
		} else if (entity.type() == EntityType::CustomUrl) {
			json.insert(u"url"_q, entity.data());
			links.append(entity.data());
		} else if (entity.type() == EntityType::Pre
			|| entity.type() == EntityType::MentionName) {
			json.insert(u"data"_q, entity.data());
		}
		entities.append(json);
	}
	if (!entities.isEmpty()) {
		result.insert(u"entities"_q, entities);
	}
	if (!links.isEmpty()) {
		result.insert(u"links"_q, links);
	}
	if (const auto media = MediaJson(item); !media.isEmpty()) {
		result.insert(u"media"_q, media);
		if (media.value(u"type"_q).toString() == u"webpage"_q) {
			links.append(media.value(u"url"_q).toString());
			result.insert(u"links"_q, links);
		}
	}
	if (const auto reply = item->replyToId(); reply) {
		result.insert(u"reply_to_id"_q, double(reply.bare));
	}
	if (const auto group = item->groupId().value; group) {
		result.insert(u"album_id"_q, QString::number(group));
	}
	if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
		auto json = QJsonObject();
		if (forwarded->originalSender) {
			json.insert(u"from"_q, PeerJson(forwarded->originalSender));
		} else if (forwarded->originalHiddenSenderInfo) {
			json.insert(
				u"from_name"_q,
				forwarded->originalHiddenSenderInfo->name);
		}
		if (forwarded->originalId) {
			json.insert(u"message_id"_q, double(forwarded->originalId.bare));
		}
		if (forwarded->originalDate) {
			json.insert(u"date"_q, IsoDate(forwarded->originalDate));
		}
		result.insert(u"forwarded_from"_q, json);
	}
	if (const auto views = item->viewsCount(); views > 0) {
		result.insert(u"views"_q, views);
	}
	return result;
}

[[nodiscard]] QJsonArray MessagesJson(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		std::vector<MsgId> ids) {
	ranges::sort(ids);
	auto result = QJsonArray();
	for (const auto id : ids) {
		if (const auto item = session->data().message(peer->id, id)) {
			result.append(MessageJson(item));
		}
	}
	return result;
}

// ---------------------------------------------------------------------
// History loading (worker thread).
// ---------------------------------------------------------------------

struct Page {
	std::vector<MsgId> ids;
	int fullCount = -1;
};

// Loads up to `limit` messages of `peer` (optionally one topic). With
// `afterId` the messages right after that id are returned (oldest first),
// otherwise the newest ones before `beforeId` (or the very latest).
[[nodiscard]] Page LoadPage(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		MsgId topicId,
		MsgId afterId,
		MsgId beforeId,
		int limit) {
	auto page = Page();
	const auto offsetId = afterId ? afterId : beforeId;
	const auto addOffset = afterId ? -limit : 0;
	const auto minId = afterId ? afterId : MsgId(0);
	const auto direction = afterId
		? Data::LoadDirection::After
		: Data::LoadDirection::Before;
	const auto done = [&](const MTPmessages_Messages &result) {
		const auto parsed = Api::ParseHistoryResult(
			peer,
			offsetId,
			direction,
			result);
		for (const auto &id : parsed.messageIds) {
			if (!afterId || id > afterId) {
				page.ids.push_back(id);
			}
		}
		page.fullCount = parsed.fullCount;
	};
	if (topicId && topicId != Data::ForumTopic::kGeneralId) {
		Require(Rpc<MTPmessages_GetReplies>(session, [=] {
			return MTPmessages_GetReplies(
				peer->input(),
				MTP_int(topicId.bare),
				MTP_int(offsetId.bare),
				MTP_int(0),
				MTP_int(addOffset),
				MTP_int(limit),
				MTP_int(0),
				MTP_int(minId.bare),
				MTP_long(0));
		}, done), u"Loading the topic history"_q);
	} else {
		Require(Rpc<MTPmessages_GetHistory>(session, [=] {
			return MTPmessages_GetHistory(
				peer->input(),
				MTP_int(offsetId.bare),
				MTP_int(0),
				MTP_int(addOffset),
				MTP_int(limit),
				MTP_int(0),
				MTP_int(minId.bare),
				MTP_long(0));
		}, done), u"Loading the history"_q);
	}
	return page;
}

struct TopicRow {
	MsgId rootId;
	QString title;
	MsgId topMessage;
	int unread = 0;
	bool closed = false;
	bool pinned = false;
};

[[nodiscard]] std::vector<TopicRow> LoadTopics(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	auto result = std::vector<TopicRow>();
	auto offsetDate = int32(0);
	auto offsetId = int32(0);
	auto offsetTopic = int32(0);
	while (int(result.size()) < kMaxTopics) {
		auto batch = std::vector<TopicRow>();
		auto lastDate = int32(0);
		auto lastTopic = int32(0);
		Require(Rpc<MTPmessages_GetForumTopics>(session, [=] {
			return MTPmessages_GetForumTopics(
				MTP_flags(0),
				peer->input(),
				MTP_string(),
				MTP_int(offsetDate),
				MTP_int(offsetId),
				MTP_int(offsetTopic),
				MTP_int(kTopicsPage));
		}, [&](const MTPmessages_ForumTopics &response) {
			const auto &data = response.data();
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());
			session->data().processMessages(
				data.vmessages(),
				NewMessageType::Existing);
			for (const auto &topic : data.vtopics().v) {
				topic.match([&](const MTPDforumTopic &t) {
					batch.push_back(TopicRow{
						.rootId = MsgId(t.vid().v),
						.title = qs(t.vtitle()),
						.topMessage = MsgId(t.vtop_message().v),
						.unread = t.vunread_count().v,
						.closed = t.is_closed(),
						.pinned = t.is_pinned(),
					});
					lastDate = t.vdate().v;
					lastTopic = t.vid().v;
				}, [](const MTPDforumTopicDeleted &) {
				});
			}
		}), u"Loading the topics"_q);
		if (batch.empty()) {
			break;
		}
		for (const auto &row : batch) {
			result.push_back(row);
		}
		if (int(batch.size()) < kTopicsPage) {
			break;
		}
		offsetDate = lastDate;
		offsetTopic = lastTopic;
	}
	return result;
}

[[nodiscard]] QJsonObject TopicJson(const TopicRow &row) {
	auto json = QJsonObject{
		{ u"topic_id"_q, double(row.rootId.bare) },
		{ u"title"_q, row.title },
		{ u"last_message_id"_q, double(row.topMessage.bare) },
		{ u"unread_count"_q, row.unread },
	};
	if (row.closed) {
		json.insert(u"closed"_q, true);
	}
	if (row.pinned) {
		json.insert(u"pinned"_q, true);
	}
	return json;
}

// Makes sure the items are in memory; returns them in the given order.
[[nodiscard]] std::vector<not_null<HistoryItem*>> LoadItems(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		const std::vector<MsgId> &ids) {
	auto missing = QVector<MTPInputMessage>();
	OnMain([&] {
		for (const auto id : ids) {
			if (!session->data().message(peer->id, id)) {
				missing.push_back(MTP_inputMessageID(MTP_int(id.bare)));
			}
		}
	});
	if (!missing.isEmpty()) {
		const auto done = [&](const MTPmessages_Messages &result) {
			[[maybe_unused]] const auto parsed = Api::ParseHistoryResult(
				peer,
				MsgId(0),
				Data::LoadDirection::Around,
				result);
		};
		if (const auto channel = peer->asChannel()) {
			Require(Rpc<MTPchannels_GetMessages>(session, [=] {
				return MTPchannels_GetMessages(
					channel->inputChannel(),
					MTP_vector<MTPInputMessage>(missing));
			}, done), u"Loading the messages"_q);
		} else {
			Require(Rpc<MTPmessages_GetMessages>(session, [=] {
				return MTPmessages_GetMessages(
					MTP_vector<MTPInputMessage>(missing));
			}, done), u"Loading the messages"_q);
		}
	}
	auto items = std::vector<not_null<HistoryItem*>>();
	OnMain([&] {
		for (const auto id : ids) {
			if (const auto item = session->data().message(peer->id, id)) {
				items.push_back(item);
			}
		}
	});
	return items;
}

[[nodiscard]] std::optional<MsgId> SentMessageId(const MTPUpdates &updates) {
	auto result = std::optional<MsgId>();
	const auto fromList = [&](const MTPVector<MTPUpdate> &list) {
		for (const auto &update : list.v) {
			update.match([&](const MTPDupdateNewChannelMessage &data) {
				data.vmessage().match([&](const auto &message) {
					if constexpr (requires { message.vid(); }) {
						result = MsgId(message.vid().v);
					}
				});
			}, [&](const MTPDupdateNewMessage &data) {
				data.vmessage().match([&](const auto &message) {
					if constexpr (requires { message.vid(); }) {
						result = MsgId(message.vid().v);
					}
				});
			}, [&](const MTPDupdateMessageID &data) {
				if (!result) {
					result = MsgId(data.vid().v);
				}
			}, [](const auto &) {
			});
		}
	};
	updates.match([&](const MTPDupdates &data) {
		fromList(data.vupdates());
	}, [&](const MTPDupdatesCombined &data) {
		fromList(data.vupdates());
	}, [&](const MTPDupdateShortSentMessage &data) {
		result = MsgId(data.vid().v);
	}, [&](const MTPDupdateShortMessage &data) {
		result = MsgId(data.vid().v);
	}, [&](const MTPDupdateShortChatMessage &data) {
		result = MsgId(data.vid().v);
	}, [](const auto &) {
	});
	return result;
}

[[nodiscard]] MTPInputReplyTo ReplyTo(MsgId topicId, MsgId replyTo) {
	const auto topic = (topicId && topicId != Data::ForumTopic::kGeneralId)
		? topicId
		: MsgId(0);
	if (!topic && !replyTo) {
		return MTPInputReplyTo();
	}
	using Flag = MTPDinputReplyToMessage::Flag;
	return MTP_inputReplyToMessage(
		MTP_flags(topic ? Flag::f_top_msg_id : Flag()),
		MTP_int(replyTo ? replyTo.bare : topic.bare),
		MTP_int(topic.bare),
		MTPInputPeer(),
		MTPstring(),
		MTPVector<MTPMessageEntity>(),
		MTPint(),
		MTPInputPeer(),
		MTPint(),
		MTPbytes());
}

[[nodiscard]] TextWithEntities ParseText(const QString &text, bool markdown) {
	return TextUtilities::ParseEntities(
		text,
		TextParseLinks | TextParseMentions | TextParseHashtags
			| (markdown ? TextParseMarkdown : 0));
}

// Splits long text at line breaks so every part fits in one message.
[[nodiscard]] std::vector<TextWithEntities> SplitText(TextWithEntities text) {
	auto result = std::vector<TextWithEntities>();
	TextUtilities::Trim(text);
	auto part = TextWithEntities();
	while (TextUtilities::CutPart(part, text, kTextLimit)) {
		result.push_back(part);
	}
	return result;
}

// ---------------------------------------------------------------------
// Read tools.
// ---------------------------------------------------------------------

[[nodiscard]] QJsonValue ListAccounts(const Ctx &) {
	auto result = QJsonArray();
	OnMain([&] {
		auto &domain = Core::App().domain();
		const auto active = domain.active().sessionExists()
			? &domain.active().session()
			: nullptr;
		for (const auto &entry : domain.accounts()) {
			if (!entry.account->sessionExists()) {
				continue;
			}
			const auto session = &entry.account->session();
			const auto user = session->user();
			result.append(QJsonObject{
				{ u"user_id"_q, double(peerToUser(user->id).bare) },
				{ u"name"_q, user->name() },
				{ u"username"_q, user->username() },
				{ u"phone"_q, user->phone() },
				{ u"is_active"_q, session == active },
				{ u"is_premium"_q, user->isPremium() },
			});
		}
	});
	return result;
}

[[nodiscard]] QJsonValue ListFolders(const Ctx &ctx) {
	auto result = QJsonArray();
	OnMain([&] {
		const auto session = ctx.session;
		auto chats = std::vector<not_null<PeerData*>>();
		session->data().enumerateGroups([&](not_null<PeerData*> peer) {
			chats.push_back(peer);
		});
		session->data().enumerateBroadcasts([&](not_null<ChannelData*> c) {
			chats.push_back(c);
		});
		for (const auto &filter : session->data().chatsFilters().list()) {
			if (!filter.id()) {
				continue;
			}
			auto list = QJsonArray();
			for (const auto &peer : chats) {
				const auto history = session->data().history(peer);
				if (filter.contains(history)) {
					list.append(PeerJson(peer));
				}
			}
			result.append(QJsonObject{
				{ u"folder_id"_q, filter.id() },
				{ u"title"_q, filter.title().text.text },
				{ u"chats"_q, list },
			});
		}
	});
	return result;
}

[[nodiscard]] QJsonValue ListChats(const Ctx &ctx) {
	const auto kind = ArgString(ctx.args, u"kind"_q, u"groups_and_channels"_q);
	const auto query = ArgString(ctx.args, u"query"_q).trimmed();
	const auto folder = ArgString(ctx.args, u"folder"_q).trimmed();
	const auto onlyJoined = ArgBool(ctx.args, u"only_joined"_q, true);
	auto result = QJsonArray();
	OnMain([&] {
		const auto session = ctx.session;
		auto peers = std::vector<not_null<PeerData*>>();
		const auto wantGroups = (kind == u"all"_q)
			|| (kind == u"groups"_q)
			|| (kind == u"groups_and_channels"_q);
		const auto wantChannels = (kind == u"all"_q)
			|| (kind == u"channels"_q)
			|| (kind == u"groups_and_channels"_q);
		const auto wantUsers = (kind == u"all"_q) || (kind == u"users"_q);
		if (wantGroups) {
			session->data().enumerateGroups([&](not_null<PeerData*> peer) {
				peers.push_back(peer);
			});
		}
		if (wantChannels) {
			session->data().enumerateBroadcasts([&](not_null<ChannelData*> c) {
				peers.push_back(c);
			});
		}
		if (wantUsers) {
			session->data().enumerateUsers([&](not_null<UserData*> user) {
				if (!user->isInaccessible()) {
					peers.push_back(user);
				}
			});
		}
		const Data::ChatFilter *filter = nullptr;
		if (!folder.isEmpty()) {
			for (const auto &entry : session->data().chatsFilters().list()) {
				if (entry.title().text.text.compare(folder, Qt::CaseInsensitive) == 0
					|| QString::number(entry.id()) == folder) {
					filter = &entry;
					break;
				}
			}
			if (!filter) {
				throw ToolError{ u"Folder '%1' not found. Use list_folders."_q
					.arg(folder) };
			}
		}
		for (const auto &peer : peers) {
			if (onlyJoined) {
				if (const auto channel = peer->asChannel()) {
					if (!channel->amIn()) {
						continue;
					}
				} else if (const auto chat = peer->asChat()) {
					if (!chat->amIn()) {
						continue;
					}
				}
			}
			if (!query.isEmpty()
				&& !peer->name().contains(query, Qt::CaseInsensitive)
				&& !peer->username().contains(query, Qt::CaseInsensitive)) {
				continue;
			}
			if (filter && !filter->contains(session->data().history(peer))) {
				continue;
			}
			result.append(ChatJson(session, peer));
		}
	});
	return result;
}

[[nodiscard]] QJsonValue GetChatInfo(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	auto result = QJsonObject();
	OnMain([&] {
		peer = RequirePeer(ctx, u"chat_id"_q);
		result = ChatJson(ctx.session, peer);
		result.insert(u"about"_q, peer->about());
	});
	const auto channel = peer->asChannel();
	if (channel && channel->isForum()) {
		auto topics = QJsonArray();
		for (const auto &row : LoadTopics(ctx.session, peer)) {
			topics.append(TopicJson(row));
		}
		result.insert(u"topics"_q, topics);
	}
	return result;
}

[[nodiscard]] QJsonValue ListTopics(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] {
		peer = RequirePeer(ctx, u"chat_id"_q);
		const auto channel = peer->asChannel();
		if (!channel || !channel->isForum()) {
			throw ToolError{ u"This chat is not a forum (no topics)."_q };
		}
	});
	auto result = QJsonArray();
	for (const auto &row : LoadTopics(ctx.session, peer)) {
		result.append(TopicJson(row));
	}
	return result;
}

[[nodiscard]] QJsonValue GetMessages(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto limit = std::clamp(
		int(ArgInt(ctx.args, u"limit"_q, kDefaultMessages)),
		1,
		kMaxMessagesPerCall);
	const auto afterId = MsgId(ArgInt(ctx.args, u"after_id"_q));
	const auto beforeId = MsgId(ArgInt(ctx.args, u"before_id"_q));
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	const auto page = LoadPage(
		ctx.session,
		peer,
		topicId,
		afterId,
		beforeId,
		limit);
	auto messages = QJsonArray();
	OnMain([&] {
		messages = MessagesJson(ctx.session, peer, page.ids);
	});
	auto result = QJsonObject{
		{ u"chat_id"_q, double(ToDialog(peer->id)) },
		{ u"count"_q, messages.size() },
		{ u"messages"_q, messages },
	};
	if (!messages.isEmpty()) {
		result.insert(u"first_id"_q, messages.first().toObject().value(u"id"_q));
		result.insert(u"last_id"_q, messages.last().toObject().value(u"id"_q));
	}
	result.insert(u"has_more"_q, int(page.ids.size()) >= limit);
	if (page.fullCount >= 0) {
		result.insert(u"total_in_chat"_q, page.fullCount);
	}
	return result;
}

[[nodiscard]] QJsonValue SearchMessages(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto query = ArgString(ctx.args, u"query"_q);
	if (query.trimmed().isEmpty()) {
		throw ToolError{ u"Missing argument 'query'."_q };
	}
	const auto limit = std::clamp(
		int(ArgInt(ctx.args, u"limit"_q, kDefaultMessages)),
		1,
		kMaxMessagesPerCall);
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	auto ids = std::vector<MsgId>();
	Require(Rpc<MTPmessages_Search>(ctx.session, [=] {
		using Flag = MTPmessages_Search::Flag;
		return MTPmessages_Search(
			MTP_flags(topicId ? Flag::f_top_msg_id : Flag()),
			peer->input(),
			MTP_string(query),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(topicId.bare),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(limit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0));
	}, [&](const MTPmessages_Messages &result) {
		const auto parsed = Api::ParseHistoryResult(
			peer,
			MsgId(0),
			Data::LoadDirection::Before,
			result);
		ids = parsed.messageIds;
	}), u"Searching"_q);
	auto messages = QJsonArray();
	OnMain([&] { messages = MessagesJson(ctx.session, peer, ids); });
	return QJsonObject{
		{ u"chat_id"_q, double(ToDialog(peer->id)) },
		{ u"count"_q, messages.size() },
		{ u"messages"_q, messages },
	};
}

[[nodiscard]] QJsonValue AnalyzeChat(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	auto info = QJsonObject();
	OnMain([&] {
		peer = RequirePeer(ctx, u"chat_id"_q);
		info = ChatJson(ctx.session, peer);
		info.insert(u"about"_q, peer->about());
	});
	const auto sample = std::clamp(
		int(ArgInt(ctx.args, u"sample_per_topic"_q, 15)),
		1,
		kMaxMessagesPerCall);
	const auto maxTopics = std::clamp(
		int(ArgInt(ctx.args, u"max_topics"_q, 60)),
		1,
		kMaxTopics);
	const auto channel = peer->asChannel();
	if (channel && channel->isForum()) {
		auto topics = QJsonArray();
		auto rows = LoadTopics(ctx.session, peer);
		auto count = 0;
		for (const auto &row : rows) {
			if (++count > maxTopics) {
				break;
			}
			auto json = TopicJson(row);
			const auto page = LoadPage(
				ctx.session,
				peer,
				row.rootId,
				MsgId(0),
				MsgId(0),
				sample);
			OnMain([&] {
				json.insert(
					u"recent_messages"_q,
					MessagesJson(ctx.session, peer, page.ids));
			});
			if (page.fullCount >= 0) {
				json.insert(u"message_count"_q, page.fullCount);
			}
			topics.append(json);
		}
		info.insert(u"topic_count"_q, int(rows.size()));
		info.insert(u"topics"_q, topics);
	} else {
		const auto page = LoadPage(
			ctx.session,
			peer,
			MsgId(0),
			MsgId(0),
			MsgId(0),
			std::min(sample * 3, kMaxMessagesPerCall));
		OnMain([&] {
			info.insert(
				u"recent_messages"_q,
				MessagesJson(ctx.session, peer, page.ids));
		});
		if (page.fullCount >= 0) {
			info.insert(u"message_count"_q, page.fullCount);
		}
	}
	return info;
}

[[nodiscard]] QJsonValue GetAgentConfig(const Ctx &ctx) {
	auto result = QJsonObject();
	OnMain([&] {
		const auto session = ctx.session;
		const auto userId = peerToUser(session->user()->id).bare;
		const auto config = VgramAgent::Load(userId);
		result = VgramAgent::ToJson(config);
		result.insert(u"account_user_id"_q, double(userId));
		result.insert(u"config_path"_q, VgramAgent::ConfigPath(userId));
		auto sources = QJsonArray();
		for (const auto &source : config.sources) {
			auto json = QJsonObject{
				{ u"chat_id"_q, double(source.chatId) },
				{ u"title"_q, source.title },
				{ u"last_mined_id"_q, double(source.lastMinedId) },
				{ u"last_run_at"_q, source.lastRunAt },
			};
			const auto peer = session->data().peerLoaded(
				FromDialog(source.chatId));
			if (peer) {
				const auto history = session->data().history(peer);
				json.insert(u"type"_q, PeerType(peer));
				json.insert(u"unread_count"_q, history->unreadCount());
				if (const auto last = history->lastMessage()) {
					json.insert(u"last_message_id"_q, double(last->id.bare));
					json.insert(u"last_message_date"_q, IsoDate(last->date()));
					const auto fresh = source.lastMinedId
						? std::max(int64(0), int64(last->id.bare) - source.lastMinedId)
						: int64(-1);
					json.insert(u"new_since_cursor"_q, double(fresh));
				}
				json.insert(u"available"_q, true);
			} else {
				json.insert(u"available"_q, false);
			}
			sources.append(json);
		}
		result.insert(u"sources"_q, sources);
	});
	return result;
}

// ---------------------------------------------------------------------
// Write tools.
// ---------------------------------------------------------------------

[[nodiscard]] QJsonValue SendMessage(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto text = ArgString(ctx.args, u"text"_q);
	if (text.trimmed().isEmpty()) {
		throw ToolError{ u"Missing argument 'text'."_q };
	}
	const auto markdown = ArgBool(ctx.args, u"markdown"_q, true);
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	const auto replyTo = MsgId(ArgInt(ctx.args, u"reply_to"_q));
	const auto silent = ArgBool(ctx.args, u"silent"_q, false);
	const auto noPreview = ArgBool(ctx.args, u"disable_link_preview"_q, false);
	const auto session = ctx.session;

	auto parts = std::vector<TextWithEntities>();
	OnMain([&] { parts = SplitText(ParseText(text, markdown)); });
	auto ids = QJsonArray();
	auto first = true;
	for (const auto &part : parts) {
		auto sentId = std::optional<MsgId>();
		const auto reply = first ? replyTo : MsgId(0);
		first = false;
		Require(Rpc<MTPmessages_SendMessage>(session, [=] {
			using Flag = MTPmessages_SendMessage::Flag;
			const auto entities = Api::EntitiesToMTP(
				session,
				part.entities,
				Api::ConvertOption::SkipLocal);
			const auto flags = Flag()
				| ((topicId || reply) ? Flag::f_reply_to : Flag())
				| (entities.v.isEmpty() ? Flag() : Flag::f_entities)
				| (silent ? Flag::f_silent : Flag())
				| (noPreview ? Flag::f_no_webpage : Flag());
			return MTPmessages_SendMessage(
				MTP_flags(flags),
				peer->input(),
				ReplyTo(topicId, reply),
				MTP_string(part.text),
				MTP_long(base::RandomValue<uint64>()),
				MTPReplyMarkup(),
				entities,
				MTPint(),
				MTPint(),
				MTPInputPeer(),
				MTPInputQuickReplyShortcut(),
				MTPlong(),
				MTPlong(),
				MTPSuggestedPost(),
				MTPInputRichMessage());
		}, [&](const MTPUpdates &updates) {
			sentId = SentMessageId(updates);
			session->api().applyUpdates(updates);
		}), u"Sending the message"_q);
		ids.append(sentId ? double(sentId->bare) : QJsonValue());
		if (parts.size() > 1) {
			std::this_thread::sleep_for(std::chrono::milliseconds(700));
		}
	}
	Log(u"send_message -> %1 (%2 part(s))"_q
		.arg(ToDialog(peer->id))
		.arg(parts.size()));
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"chat_id"_q, double(ToDialog(peer->id)) },
		{ u"message_ids"_q, ids },
		{ u"parts"_q, int(parts.size()) },
	};
}

[[nodiscard]] QJsonValue CopyMessages(const Ctx &ctx) {
	auto from = (PeerData*)nullptr;
	auto to = (PeerData*)nullptr;
	OnMain([&] {
		from = RequirePeer(ctx, u"from_chat_id"_q);
		to = RequirePeer(ctx, u"to_chat_id"_q);
	});
	const auto ids = ArgIds(ctx.args, u"message_ids"_q);
	if (ids.empty()) {
		throw ToolError{ u"Missing argument 'message_ids'."_q };
	}
	if (ids.size() > 50) {
		throw ToolError{ u"At most 50 messages per call."_q };
	}
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	const auto caption = ctx.args.value(u"caption"_q);
	const auto markdown = ArgBool(ctx.args, u"markdown"_q, true);
	const auto session = ctx.session;

	const auto items = LoadItems(session, from, ids);
	if (items.empty()) {
		throw ToolError{ u"None of the messages could be loaded."_q };
	}
	auto options = AyuCopy::CopyOptions();
	options.translateTo = ArgString(ctx.args, u"translate_to"_q);
	options.dropCaptions = ArgBool(ctx.args, u"drop_captions"_q, false);
	if (caption.isString()) {
		OnMain([&] {
			options.captionOverride = ParseText(caption.toString(), markdown);
		});
	}
	options.log = [](const QString &line) { Log(u"  copy: "_q + line); };
	const auto result = AyuCopy::CopyItemsSync(
		session,
		items,
		to,
		topicId,
		options);
	Log(u"copy_messages %1 -> %2: sent %3, failed %4, skipped %5"_q
		.arg(ToDialog(from->id))
		.arg(ToDialog(to->id))
		.arg(result.sent)
		.arg(result.failed)
		.arg(result.skipped));
	return QJsonObject{
		{ u"ok"_q, result.failed == 0 },
		{ u"sent"_q, result.sent },
		{ u"failed"_q, result.failed },
		{ u"skipped"_q, result.skipped },
		{ u"relayed"_q, result.relayed },
		{ u"loaded"_q, int(items.size()) },
	};
}

[[nodiscard]] QJsonValue ForwardMessages(const Ctx &ctx) {
	auto from = (PeerData*)nullptr;
	auto to = (PeerData*)nullptr;
	OnMain([&] {
		from = RequirePeer(ctx, u"from_chat_id"_q);
		to = RequirePeer(ctx, u"to_chat_id"_q);
	});
	const auto ids = ArgIds(ctx.args, u"message_ids"_q);
	if (ids.empty()) {
		throw ToolError{ u"Missing argument 'message_ids'."_q };
	}
	if (ids.size() > 100) {
		throw ToolError{ u"At most 100 messages per call."_q };
	}
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	const auto dropAuthor = ArgBool(ctx.args, u"drop_author"_q, false);
	const auto dropCaptions = ArgBool(ctx.args, u"drop_captions"_q, false);
	const auto silent = ArgBool(ctx.args, u"silent"_q, false);
	const auto session = ctx.session;
	auto mtpIds = QVector<MTPint>();
	auto randomIds = QVector<MTPlong>();
	for (const auto id : ids) {
		mtpIds.push_back(MTP_int(id.bare));
		randomIds.push_back(MTP_long(base::RandomValue<uint64>()));
	}
	const auto topic = (topicId && topicId != Data::ForumTopic::kGeneralId)
		? topicId
		: MsgId(0);
	Require(Rpc<MTPmessages_ForwardMessages>(session, [=] {
		using Flag = MTPmessages_ForwardMessages::Flag;
		const auto flags = Flag()
			| (topic ? Flag::f_top_msg_id : Flag())
			| (dropAuthor ? Flag::f_drop_author : Flag())
			| (dropCaptions ? Flag::f_drop_media_captions : Flag())
			| (silent ? Flag::f_silent : Flag());
		return MTPmessages_ForwardMessages(
			MTP_flags(flags),
			from->input(),
			MTP_vector<MTPint>(mtpIds),
			MTP_vector<MTPlong>(randomIds),
			to->input(),
			MTP_int(topic.bare),
			MTPInputReplyTo(),
			MTPint(),
			MTPint(),
			MTPInputPeer(),
			MTPInputQuickReplyShortcut(),
			MTPlong(),
			MTPint(),
			MTPlong(),
			MTPSuggestedPost());
	}, [&](const MTPUpdates &updates) {
		session->api().applyUpdates(updates);
	}), u"Forwarding"_q);
	Log(u"forward_messages %1 -> %2: %3 message(s)"_q
		.arg(ToDialog(from->id))
		.arg(ToDialog(to->id))
		.arg(ids.size()));
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"forwarded"_q, int(ids.size()) },
	};
}

[[nodiscard]] QString DefaultDownloadDir() {
	return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)
		+ u"/vgram_agent"_q;
}

[[nodiscard]] QJsonValue DownloadMedia(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto id = MsgId(ArgInt(ctx.args, u"message_id"_q));
	if (!id) {
		throw ToolError{ u"Missing argument 'message_id'."_q };
	}
	auto dir = ArgString(ctx.args, u"dir"_q).trimmed();
	if (dir.isEmpty()) {
		dir = DefaultDownloadDir();
	}
	if (!QDir().mkpath(dir)) {
		throw ToolError{ u"Cannot create folder %1"_q.arg(dir) };
	}
	const auto session = ctx.session;
	const auto items = LoadItems(session, peer, { id });
	if (items.empty()) {
		throw ToolError{ u"Message %1 not found."_q.arg(id.bare) };
	}
	const auto item = items.front();

	struct State {
		DocumentData *document = nullptr;
		PhotoData *photo = nullptr;
		std::shared_ptr<Data::PhotoMedia> photoMedia;
		QString path;
		int64 expectedSize = 0;
		bool failed = false;
		bool finished = false;
		int64 progress = 0;
	};
	auto state = std::make_shared<State>();
	OnMain([&] {
		const auto media = item->media();
		if (!media) {
			throw ToolError{ u"The message has no media."_q };
		}
		const auto origin = Data::FileOrigin(item->fullId());
		if (const auto document = media->document()) {
			auto name = document->filename();
			if (name.isEmpty()) {
				const auto mime = document->mimeString();
				const auto ext = document->isVideoFile()
					? u".mp4"_q
					: document->isVoiceMessage()
					? u".ogg"_q
					: document->isAudioFile()
					? u".mp3"_q
					: document->sticker()
					? u".webp"_q
					: mime.contains(u"image/"_q)
					? u".jpg"_q
					: u".bin"_q;
				name = u"file_%1%2"_q.arg(id.bare).arg(ext);
			}
			name = VgramDownload::SanitizeFileName(name);
			state->document = document;
			state->path = dir + '/' + u"%1_%2"_q.arg(id.bare).arg(name);
			state->expectedSize = document->size;
			if (QFileInfo(state->path).size() == document->size
				&& document->size > 0) {
				state->finished = true;
				return;
			}
			document->save(origin, state->path);
		} else if (const auto photo = media->photo()) {
			state->photo = photo;
			state->path = dir + '/' + u"%1_photo.jpg"_q.arg(id.bare);
			if (QFileInfo(state->path).size() > 0) {
				state->finished = true;
				return;
			}
			state->photoMedia = photo->createMediaView();
			photo->load(Data::PhotoSize::Large, origin);
		} else {
			throw ToolError{ u"This media type cannot be downloaded (%1)."_q
				.arg(MediaJson(item).value(u"type"_q).toString()) };
		}
	});

	const auto started = std::chrono::steady_clock::now();
	auto lastChange = started;
	auto lastProgress = int64(-1);
	while (!state->finished && !state->failed) {
		std::this_thread::sleep_for(kDownloadPoll);
		OnMain([&] {
			if (const auto document = state->document) {
				if (document->loading()) {
					state->progress = document->loadOffset();
				} else if (document->cancelled()
					|| document->status == FileDownloadFailed) {
					state->failed = true;
				} else {
					const auto info = QFileInfo(state->path);
					if (info.exists()
						&& (!state->expectedSize
							|| info.size() == state->expectedSize)) {
						state->finished = true;
					} else if (info.exists()) {
						state->failed = true;
					} else {
						// Not loading and no file yet: ask again once.
						document->save(
							Data::FileOrigin(item->fullId()),
							state->path);
					}
				}
			} else if (const auto photo = state->photo) {
				if (photo->failed(Data::PhotoSize::Large)) {
					state->failed = true;
				} else if (state->photoMedia->loaded()) {
					const auto bytes = state->photoMedia->imageBytes(
						Data::PhotoSize::Large);
					auto file = QFile(state->path);
					if (!bytes.isEmpty()
						&& file.open(QIODevice::WriteOnly)) {
						file.write(bytes);
						file.close();
						state->finished = true;
					} else if (const auto image = state->photoMedia->image(
							Data::PhotoSize::Large)) {
						state->finished = image->original().save(
							state->path,
							"JPG",
							92);
						if (!state->finished) {
							state->failed = true;
						}
					} else {
						state->failed = true;
					}
				} else {
					state->progress = int64(
						state->photoMedia->progress() * 1000);
				}
			}
		});
		const auto now = std::chrono::steady_clock::now();
		if (state->progress != lastProgress) {
			lastProgress = state->progress;
			lastChange = now;
		}
		if (now - started > kDownloadTimeout
			|| now - lastChange > kDownloadStall) {
			OnMain([&] {
				if (state->document) {
					state->document->cancel();
				} else if (state->photo) {
					state->photo->cancel();
				}
			});
			throw ToolError{ u"Download timed out (%1)."_q.arg(state->path) };
		}
	}
	if (state->failed) {
		throw ToolError{ u"Download failed (%1)."_q.arg(state->path) };
	}
	Log(u"download_media %1/%2 -> %3"_q
		.arg(ToDialog(peer->id))
		.arg(id.bare)
		.arg(state->path));
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"path"_q, QDir::toNativeSeparators(state->path) },
		{ u"size"_q, double(QFileInfo(state->path).size()) },
	};
}

[[nodiscard]] QJsonValue SendFile(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto path = ArgString(ctx.args, u"path"_q).trimmed();
	if (path.isEmpty() || !QFileInfo::exists(path)) {
		throw ToolError{ u"File not found: %1"_q.arg(path) };
	}
	const auto caption = ArgString(ctx.args, u"caption"_q);
	const auto markdown = ArgBool(ctx.args, u"markdown"_q, true);
	const auto asPhoto = ArgBool(ctx.args, u"as_photo"_q, true);
	const auto topicId = MsgId(ArgInt(ctx.args, u"topic_id"_q));
	const auto session = ctx.session;
	auto error = QString();
	OnMain([&] {
		auto list = Storage::PrepareMediaList(
			QStringList{ path },
			st::sendMediaPreviewSize,
			session->premium());
		if (list.error != Ui::PreparedList::Error::None || list.files.empty()) {
			error = u"The file cannot be sent (%1)."_q.arg(int(list.error));
			return;
		}
		if (!caption.isEmpty()) {
			const auto parsed = ParseText(caption, markdown);
			list.files.front().caption = TextWithTags{
				parsed.text,
				TextUtilities::ConvertEntitiesToTextTags(parsed.entities),
			};
		}
		const auto history = session->data().history(peer);
		auto action = Api::SendAction(history);
		action.clearDraft = false;
		if (topicId && topicId != Data::ForumTopic::kGeneralId) {
			action.replyTo.topicRootId = topicId;
			action.replyTo.messageId = FullMsgId(peer->id, topicId);
		}
		const auto image = list.files.front().type
			== Ui::PreparedFile::Type::Photo;
		session->api().sendFiles(
			std::move(list),
			(asPhoto && image) ? SendMediaType::Photo : SendMediaType::File,
			nullptr,
			action);
	});
	if (!error.isEmpty()) {
		throw ToolError{ error };
	}
	Log(u"send_file %1 -> %2"_q.arg(path).arg(ToDialog(peer->id)));
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"status"_q, u"uploading"_q },
		{ u"note"_q, u"The upload runs in the background inside Vgram; "
			"check the chat with get_messages if you need the message id."_q },
	};
}

[[nodiscard]] QJsonValue EditMessage(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto id = MsgId(ArgInt(ctx.args, u"message_id"_q));
	const auto text = ArgString(ctx.args, u"text"_q);
	if (!id || text.trimmed().isEmpty()) {
		throw ToolError{ u"Need 'message_id' and 'text'."_q };
	}
	const auto markdown = ArgBool(ctx.args, u"markdown"_q, true);
	const auto session = ctx.session;
	auto parsed = TextWithEntities();
	OnMain([&] { parsed = ParseText(text, markdown); });
	Require(Rpc<MTPmessages_EditMessage>(session, [=] {
		using Flag = MTPmessages_EditMessage::Flag;
		const auto entities = Api::EntitiesToMTP(
			session,
			parsed.entities,
			Api::ConvertOption::SkipLocal);
		const auto flags = Flag::f_message
			| (entities.v.isEmpty() ? Flag() : Flag::f_entities);
		return MTPmessages_EditMessage(
			MTP_flags(flags),
			peer->input(),
			MTP_int(id.bare),
			MTP_string(parsed.text),
			MTPInputMedia(),
			MTPReplyMarkup(),
			entities,
			MTPint(),
			MTPint(),
			MTPint(),
			MTPInputRichMessage());
	}, [&](const MTPUpdates &updates) {
		session->api().applyUpdates(updates);
	}), u"Editing"_q);
	return QJsonObject{ { u"ok"_q, true } };
}

[[nodiscard]] QJsonValue DeleteMessages(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] { peer = RequirePeer(ctx, u"chat_id"_q); });
	const auto ids = ArgIds(ctx.args, u"message_ids"_q);
	if (ids.empty()) {
		throw ToolError{ u"Missing argument 'message_ids'."_q };
	}
	const auto revoke = ArgBool(ctx.args, u"revoke"_q, true);
	const auto session = ctx.session;
	auto mtpIds = QVector<MTPint>();
	for (const auto id : ids) {
		mtpIds.push_back(MTP_int(id.bare));
	}
	if (const auto channel = peer->asChannel()) {
		Require(Rpc<MTPchannels_DeleteMessages>(session, [=] {
			return MTPchannels_DeleteMessages(
				channel->inputChannel(),
				MTP_vector<MTPint>(mtpIds));
		}, [&](const MTPmessages_AffectedMessages &result) {
			session->api().applyAffectedMessages(peer, result);
			session->data().processMessagesDeleted(peer->id, mtpIds);
		}), u"Deleting"_q);
	} else {
		Require(Rpc<MTPmessages_DeleteMessages>(session, [=] {
			using Flag = MTPmessages_DeleteMessages::Flag;
			return MTPmessages_DeleteMessages(
				MTP_flags(revoke ? Flag::f_revoke : Flag()),
				MTP_vector<MTPint>(mtpIds));
		}, [&](const MTPmessages_AffectedMessages &result) {
			session->api().applyAffectedMessages(peer, result);
			session->data().processNonChannelMessagesDeleted(mtpIds);
		}), u"Deleting"_q);
	}
	return QJsonObject{ { u"ok"_q, true }, { u"deleted"_q, int(ids.size()) } };
}

[[nodiscard]] QJsonValue MarkRead(const Ctx &ctx) {
	OnMain([&] {
		const auto peer = RequirePeer(ctx, u"chat_id"_q);
		const auto history = ctx.session->data().history(peer);
		ctx.session->data().histories().readInbox(history);
	});
	return QJsonObject{ { u"ok"_q, true } };
}

[[nodiscard]] QJsonValue CreateTopic(const Ctx &ctx) {
	auto peer = (PeerData*)nullptr;
	OnMain([&] {
		peer = RequirePeer(ctx, u"chat_id"_q);
		const auto channel = peer->asChannel();
		if (!channel || !channel->isForum()) {
			throw ToolError{ u"This chat is not a forum."_q };
		}
	});
	const auto title = ArgString(ctx.args, u"title"_q).trimmed();
	if (title.isEmpty()) {
		throw ToolError{ u"Missing argument 'title'."_q };
	}
	const auto session = ctx.session;
	auto topicId = std::optional<MsgId>();
	Require(Rpc<MTPmessages_CreateForumTopic>(session, [=] {
		return MTPmessages_CreateForumTopic(
			MTP_flags(0),
			peer->input(),
			MTP_string(title),
			MTPint(),
			MTPlong(),
			MTP_long(base::RandomValue<uint64>()),
			MTPInputPeer());
	}, [&](const MTPUpdates &updates) {
		topicId = SentMessageId(updates);
		session->api().applyUpdates(updates);
	}), u"Creating the topic"_q);
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"topic_id"_q, topicId ? double(topicId->bare) : QJsonValue() },
		{ u"title"_q, title },
	};
}

[[nodiscard]] QJsonValue MarkMined(const Ctx &ctx) {
	const auto chatId = ArgInt(ctx.args, u"chat_id"_q);
	const auto lastId = ArgInt(ctx.args, u"last_message_id"_q);
	if (!chatId || lastId <= 0) {
		throw ToolError{ u"Need 'chat_id' and 'last_message_id'."_q };
	}
	auto ok = false;
	auto path = QString();
	OnMain([&] {
		const auto session = ctx.session;
		const auto userId = peerToUser(session->user()->id).bare;
		const auto peer = session->data().peerLoaded(FromDialog(chatId));
		ok = VgramAgent::MarkMined(
			userId,
			chatId,
			lastId,
			peer ? peer->name() : QString());
		path = VgramAgent::ConfigPath(userId);
	});
	if (!ok) {
		throw ToolError{ u"Could not save the cursor to %1"_q.arg(path) };
	}
	Log(u"mark_mined %1 -> %2"_q.arg(chatId).arg(lastId));
	return QJsonObject{
		{ u"ok"_q, true },
		{ u"chat_id"_q, double(chatId) },
		{ u"last_mined_id"_q, double(lastId) },
		{ u"saved_to"_q, path },
	};
}

[[nodiscard]] QJsonValue AgentNote(const Ctx &ctx) {
	const auto text = ArgString(ctx.args, u"text"_q).trimmed();
	if (text.isEmpty()) {
		throw ToolError{ u"Missing argument 'text'."_q };
	}
	Log(u"note: "_q + text);
	return QJsonObject{ { u"ok"_q, true } };
}

// ---------------------------------------------------------------------
// Registry.
// ---------------------------------------------------------------------

using Handler = QJsonValue (*)(const Ctx &);

struct Tool {
	QString name;
	QString description;
	const char *schema; // JSON object (input schema)
	Handler handler;
	bool needsSession = true;
};

constexpr auto kChatIdProp = R"("chat_id": {"type": ["integer", "string"], "description": "Chat id as returned by list_chats (Bot API style: -100... for channels/supergroups) or @username."})";
constexpr auto kAccountProp = R"("account": {"type": "string", "description": "Optional: which logged-in account to use (phone digits, user id or @username). Default: the active account."})";

const std::vector<Tool> &Registry() {
	static const auto result = std::vector<Tool>{
		{
			u"list_accounts"_q,
			u"Lists the Telegram accounts logged in this Vgram (user id, name, phone, which one is active). Pass 'account' to other tools to pick one."_q,
			R"({"type": "object", "properties": {}})",
			ListAccounts,
			false,
		},
		{
			u"get_agent_config"_q,
			u"Returns the agent configuration saved in Vgram (Preferences > Other > AI agent): source chats to mine with their cursor (last_mined_id), unread count, last message id and new_since_cursor (-1 = never mined, read only the recent messages); destination forum, clone groups, output language, mode (copy/forward) and free-form instructions from the user. Call this first."_q,
			R"({"type": "object", "properties": {ACCOUNT}})",
			GetAgentConfig,
		},
		{
			u"list_folders"_q,
			u"Lists the Telegram chat folders of the account with the groups/channels inside each one."_q,
			R"({"type": "object", "properties": {ACCOUNT}})",
			ListFolders,
		},
		{
			u"list_chats"_q,
			u"Lists chats of the account with id, title, type (group/supergroup/forum/channel/user/bot), members, unread_count and last_message_id. Filter by kind, text query or folder title."_q,
			R"({"type": "object", "properties": {
				"kind": {"type": "string", "enum": ["groups_and_channels", "groups", "channels", "users", "all"], "default": "groups_and_channels"},
				"query": {"type": "string", "description": "Substring of the title or @username."},
				"folder": {"type": "string", "description": "Telegram folder title (or id) to restrict the list to."},
				"only_joined": {"type": "boolean", "default": true},
				ACCOUNT}})",
			ListChats,
		},
		{
			u"get_chat_info"_q,
			u"Details of one chat: title, type, description (about), members, unread count, last message, and the topics when it is a forum."_q,
			R"({"type": "object", "required": ["chat_id"], "properties": {CHAT, ACCOUNT}})",
			GetChatInfo,
		},
		{
			u"list_topics"_q,
			u"Lists the topics of a forum group: topic_id, title, last_message_id, unread_count, closed/pinned flags."_q,
			R"({"type": "object", "required": ["chat_id"], "properties": {CHAT, ACCOUNT}})",
			ListTopics,
		},
		{
			u"get_messages"_q,
			u"Reads messages of a chat (or of one topic). With after_id you get the messages right after that id, oldest first (use the source's last_mined_id to read only what is new). Without it you get the newest messages (before before_id when given). Each message has id, date, from, text, entities, links, media (type, file_name, size...), reply_to_id, forwarded_from, views, album_id."_q,
			R"({"type": "object", "required": ["chat_id"], "properties": {CHAT,
				"topic_id": {"type": "integer", "description": "Forum topic id (optional)."},
				"after_id": {"type": "integer", "description": "Return messages with id greater than this (pagination forward)."},
				"before_id": {"type": "integer", "description": "Return messages older than this id (pagination backward)."},
				"limit": {"type": "integer", "minimum": 1, "maximum": 100, "default": 50},
				ACCOUNT}})",
			GetMessages,
		},
		{
			u"search_messages"_q,
			u"Full-text search inside one chat (optionally one topic)."_q,
			R"({"type": "object", "required": ["chat_id", "query"], "properties": {CHAT,
				"query": {"type": "string"},
				"topic_id": {"type": "integer"},
				"limit": {"type": "integer", "minimum": 1, "maximum": 100, "default": 50},
				ACCOUNT}})",
			SearchMessages,
		},
		{
			u"analyze_chat"_q,
			u"Complete picture of a chat for building its profile: description, members, every topic (title, message_count, last/unread) with a sample of the most recent messages per topic. Use it on the destination group to learn how content is organized, and on a source to understand what it publishes. Slow on big forums: tune sample_per_topic and max_topics."_q,
			R"({"type": "object", "required": ["chat_id"], "properties": {CHAT,
				"sample_per_topic": {"type": "integer", "minimum": 1, "maximum": 100, "default": 15},
				"max_topics": {"type": "integer", "minimum": 1, "maximum": 500, "default": 60},
				ACCOUNT}})",
			AnalyzeChat,
		},
		{
			u"send_message"_q,
			u"Sends a text message to a chat or forum topic. Telegram Markdown is parsed by default (**bold**, __italic__, `code`, ```pre```, [text](url)). Long texts are split automatically. Returns the new message ids."_q,
			R"({"type": "object", "required": ["chat_id", "text"], "properties": {CHAT,
				"text": {"type": "string"},
				"topic_id": {"type": "integer", "description": "Forum topic to post in."},
				"reply_to": {"type": "integer", "description": "Message id to reply to."},
				"markdown": {"type": "boolean", "default": true},
				"silent": {"type": "boolean", "default": false},
				"disable_link_preview": {"type": "boolean", "default": false},
				ACCOUNT}})",
			SendMessage,
		},
		{
			u"copy_messages"_q,
			u"Republishes messages as the account's own posts (no 'forwarded from' header): media is re-sent, albums are kept together, restricted chats are relayed through memory. Give 'caption' to replace the original text with your own (e.g. the translated version); otherwise the original captions are kept, optionally translated by Vgram with translate_to (e.g. 'pt'). Use this to post mined content into the destination topic and the clones."_q,
			R"({"type": "object", "required": ["from_chat_id", "message_ids", "to_chat_id"], "properties": {
				"from_chat_id": {"type": ["integer", "string"]},
				"message_ids": {"type": "array", "items": {"type": "integer"}, "description": "Up to 50 ids; consecutive ids of one album are sent as one album."},
				"to_chat_id": {"type": ["integer", "string"]},
				"topic_id": {"type": "integer", "description": "Destination forum topic."},
				"caption": {"type": "string", "description": "New text/caption for the whole batch (Markdown)."},
				"markdown": {"type": "boolean", "default": true},
				"translate_to": {"type": "string", "description": "Language code for Vgram's own translator when no caption is given."},
				"drop_captions": {"type": "boolean", "default": false},
				ACCOUNT}})",
			CopyMessages,
		},
		{
			u"forward_messages"_q,
			u"Native Telegram forward (keeps the 'forwarded from' header unless drop_author is true)."_q,
			R"({"type": "object", "required": ["from_chat_id", "message_ids", "to_chat_id"], "properties": {
				"from_chat_id": {"type": ["integer", "string"]},
				"message_ids": {"type": "array", "items": {"type": "integer"}},
				"to_chat_id": {"type": ["integer", "string"]},
				"topic_id": {"type": "integer"},
				"drop_author": {"type": "boolean", "default": false},
				"drop_captions": {"type": "boolean", "default": false},
				"silent": {"type": "boolean", "default": false},
				ACCOUNT}})",
			ForwardMessages,
		},
		{
			u"download_media"_q,
			u"Downloads the photo/video/document of one message to a local folder (default: Downloads/vgram_agent) and returns the file path. Blocks until the file is complete."_q,
			R"({"type": "object", "required": ["chat_id", "message_id"], "properties": {CHAT,
				"message_id": {"type": "integer"},
				"dir": {"type": "string", "description": "Destination folder (created when missing)."},
				ACCOUNT}})",
			DownloadMedia,
		},
		{
			u"send_file"_q,
			u"Uploads a local file to a chat/topic with an optional caption (images are sent as photos unless as_photo is false). The upload continues in the background."_q,
			R"({"type": "object", "required": ["chat_id", "path"], "properties": {CHAT,
				"path": {"type": "string"},
				"caption": {"type": "string"},
				"markdown": {"type": "boolean", "default": true},
				"as_photo": {"type": "boolean", "default": true},
				"topic_id": {"type": "integer"},
				ACCOUNT}})",
			SendFile,
		},
		{
			u"edit_message"_q,
			u"Edits the text of a message sent by the account."_q,
			R"({"type": "object", "required": ["chat_id", "message_id", "text"], "properties": {CHAT,
				"message_id": {"type": "integer"},
				"text": {"type": "string"},
				"markdown": {"type": "boolean", "default": true},
				ACCOUNT}})",
			EditMessage,
		},
		{
			u"delete_messages"_q,
			u"Deletes messages (for everyone when the account may)."_q,
			R"({"type": "object", "required": ["chat_id", "message_ids"], "properties": {CHAT,
				"message_ids": {"type": "array", "items": {"type": "integer"}},
				"revoke": {"type": "boolean", "default": true},
				ACCOUNT}})",
			DeleteMessages,
		},
		{
			u"mark_read"_q,
			u"Marks a chat as read."_q,
			R"({"type": "object", "required": ["chat_id"], "properties": {CHAT, ACCOUNT}})",
			MarkRead,
		},
		{
			u"create_topic"_q,
			u"Creates a new topic in a forum group and returns its topic_id."_q,
			R"({"type": "object", "required": ["chat_id", "title"], "properties": {CHAT,
				"title": {"type": "string"},
				ACCOUNT}})",
			CreateTopic,
		},
		{
			u"mark_mined"_q,
			u"Saves the mining cursor of a source: the greatest message id you have processed, so the next run starts after it. Call it after finishing each source."_q,
			R"({"type": "object", "required": ["chat_id", "last_message_id"], "properties": {
				"chat_id": {"type": "integer"},
				"last_message_id": {"type": "integer"},
				ACCOUNT}})",
			MarkMined,
		},
		{
			u"agent_note"_q,
			u"Appends a line to the agent audit log on the user's Desktop (vgram_agent.log). Use it to record what was posted and why."_q,
			R"({"type": "object", "required": ["text"], "properties": {"text": {"type": "string"}}})",
			AgentNote,
			false,
		},
	};
	return result;
}

[[nodiscard]] QJsonObject ParseSchema(const char *raw) {
	auto text = QString::fromUtf8(raw);
	text.replace(u"CHAT"_q, QString::fromUtf8(kChatIdProp));
	text.replace(u"ACCOUNT"_q, QString::fromUtf8(kAccountProp));
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(text.toUtf8(), &error);
	if (error.error != QJsonParseError::NoError) {
		Log(u"schema parse error: %1 in %2"_q.arg(error.errorString(), text));
		return QJsonObject{ { u"type"_q, u"object"_q } };
	}
	return document.object();
}

} // namespace

const std::vector<ToolInfo> &Tools() {
	static const auto result = [] {
		auto list = std::vector<ToolInfo>();
		for (const auto &tool : Registry()) {
			list.push_back(ToolInfo{
				.name = tool.name,
				.description = tool.description,
				.inputSchema = ParseSchema(tool.schema),
			});
		}
		return list;
	}();
	return result;
}

ToolResult CallTool(const QString &name, const QJsonObject &args) {
	const auto tool = ranges::find(Registry(), name, &Tool::name);
	if (tool == end(Registry())) {
		return { .isError = true, .error = u"Unknown tool: %1"_q.arg(name) };
	}
	try {
		const auto account = ArgString(args, u"account"_q).trimmed();
		auto session = (Main::Session*)nullptr;
		OnMain([&] { session = FindSession(account); });
		if (!session && tool->needsSession) {
			throw ToolError{ account.isEmpty()
				? u"No account is logged in."_q
				: u"Account '%1' is not logged in this Vgram."_q.arg(account) };
		}
		return { .value = tool->handler(Ctx{ session, args }) };
	} catch (const ToolError &error) {
		Log(u"%1 error: %2"_q.arg(name, error.text));
		return { .isError = true, .error = error.text };
	} catch (const std::exception &error) {
		Log(u"%1 exception: %2"_q.arg(name, QString::fromUtf8(error.what())));
		return {
			.isError = true,
			.error = u"Internal error: %1"_q.arg(QString::fromUtf8(error.what())),
		};
	}
}

void AgentLog(const QString &line) {
	Log(line);
}

} // namespace VgramMcp
