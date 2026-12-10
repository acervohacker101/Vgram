// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/transfer/ownership_transfer.h"

#include "apiwrap.h"
#include "api/api_peer_photo.h"
#include "ayu/utils/telegram_helpers.h"
#include "core/application.h"
#include "core/core_cloud_password.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_participant_status.h"
#include "data/data_file_origin.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"
#include "ui/image/image.h"

#include <thread>

namespace VgramTransfer {
namespace {

// Plain API calls answer in seconds; a longer silence means the session's
// connection stalled (seen with dc download connections restarting under
// heavy auto-download). Give up early and reconnect, the job retries.
constexpr auto kLatchTimeout = std::chrono::seconds(90);

// Forces the session's MTProto connections to reconnect; pending requests
// are re-sent by the MTP layer.
void RestartMtp(not_null<Main::Session*> session) {
	crl::on_main([=] {
		session->mtp().restart();
	});
}
constexpr auto kPhotoTimeout = std::chrono::minutes(2);

[[nodiscard]] int ParseFloodWait(const QString &type) {
	if (!type.startsWith(u"FLOOD_WAIT_"_q)
		&& !type.startsWith(u"FLOOD_PREMIUM_WAIT_"_q)) {
		return 0;
	}
	const auto underscore = type.lastIndexOf('_');
	return (underscore >= 0) ? type.mid(underscore + 1).toInt() : 60;
}

[[nodiscard]] StepResult FromError(const MTP::Error &error) {
	auto result = StepResult();
	result.error = error.type();
	result.floodWaitSeconds = ParseFloodWait(result.error);
	return result;
}

[[nodiscard]] StepResult LocalFailure(const QString &text) {
	auto result = StepResult();
	result.error = text;
	return result;
}

[[nodiscard]] StepResult Success() {
	auto result = StepResult();
	result.ok = true;
	return result;
}

// https://t.me/+HASH or https://t.me/joinchat/HASH
[[nodiscard]] QString InviteHashFromLink(const QString &link) {
	const auto plus = link.lastIndexOf('+');
	if (plus >= 0) {
		return link.mid(plus + 1);
	}
	const auto slash = link.lastIndexOf('/');
	return (slash >= 0) ? link.mid(slash + 1) : QString();
}

[[nodiscard]] bool AmIn(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->amIn();
	} else if (const auto chat = peer->asChat()) {
		return chat->amIn();
	}
	return false;
}

// Loads the participants of `peer` in the owner's session so that the
// target user gets a usable access hash there.
[[nodiscard]] bool LoadTargetUserSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> peer,
		UserId targetUserId) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto loaded = std::make_shared<bool>(false);
	crl::on_main([=] {
		const auto finish = [=] {
			const auto user = owner->data().user(targetUserId);
			*loaded = !user->isInaccessible();
			latch->countDown();
		};
		if (const auto channel = peer->asChannel()) {
			owner->api().request(MTPchannels_GetParticipants(
				channel->inputChannel(),
				MTP_channelParticipantsRecent(),
				MTP_int(0),
				MTP_int(200),
				MTP_long(0)
			)).done([=](const MTPchannels_ChannelParticipants &result) {
				result.match([&](const MTPDchannels_channelParticipants &d) {
					owner->data().processUsers(d.vusers());
				}, [](const MTPDchannels_channelParticipantsNotModified &) {
				});
				finish();
			}).fail([=](const MTP::Error &) {
				finish();
			}).send();
		} else if (const auto chat = peer->asChat()) {
			owner->api().request(MTPmessages_GetFullChat(
				chat->inputChat()
			)).done([=](const MTPmessages_ChatFull &result) {
				owner->data().processUsers(result.data().vusers());
				finish();
			}).fail([=](const MTP::Error &) {
				finish();
			}).send();
		} else {
			finish();
		}
	});
	latch->await(kLatchTimeout);
	return *loaded;
}

} // namespace

bool IsJobFatalError(const QString &type) {
	return type == u"PASSWORD_HASH_INVALID"_q
		|| type == u"PASSWORD_MISSING"_q
		|| type.startsWith(u"PASSWORD_TOO_FRESH_"_q)
		|| type.startsWith(u"SESSION_TOO_FRESH_"_q)
		|| type.startsWith(u"AUTH_KEY_"_q)
		|| type == u"SESSION_REVOKED"_q;
}

QString DescribeTransferError(const QString &type) {
	if (type == u"PASSWORD_HASH_INVALID"_q) {
		return u"Wrong 2FA password."_q;
	} else if (type == u"PASSWORD_MISSING"_q) {
		return u"This account has no 2FA password."_q;
	} else if (type.startsWith(u"PASSWORD_TOO_FRESH_"_q)
		|| type.startsWith(u"SESSION_TOO_FRESH_"_q)) {
		const auto secs = type.mid(type.lastIndexOf('_') + 1).toInt();
		const auto hours = (secs + 3599) / 3600;
		return (type.startsWith(u"PASSWORD"_q)
			? u"2FA password was changed recently. Wait %1 h."_q
			: u"This session is too new. Wait %1 h."_q).arg(hours);
	} else if (type == u"CHANNELS_ADMIN_PUBLIC_TOO_MUCH"_q) {
		return u"Target owns too many public channels."_q;
	} else if (type == u"CHANNELS_ADMIN_LOCATED_TOO_MUCH"_q) {
		return u"Target owns too many location-based groups."_q;
	} else if (type == u"ADMINS_TOO_MUCH"_q) {
		return u"Too many admins in this chat."_q;
	} else if (type == u"CHANNELS_TOO_MUCH"_q) {
		return u"Account is in too many groups/channels (Telegram limit: "
			"500, or 1000 with Premium). Leave some chats, or enable "
			"\"Leave the chat after transferring\"."_q;
	} else if (type == u"CHAT_CREATOR_REQUIRED"_q) {
		return u"Only the creator can transfer this chat."_q;
	} else if (type == u"PARTICIPANT_MISSING"_q) {
		return u"Target is not a member of this chat."_q;
	} else if (type == u"USER_PRIVACY_RESTRICTED"_q) {
		return u"Target privacy settings block this."_q;
	} else if (type == u"CHAT_ID_INVALID"_q || type == u"PEER_ID_INVALID"_q) {
		return u"Basic group: convert to supergroup first."_q;
	}
	return type;
}

std::vector<not_null<Main::Session*>> OtherSessions(
		not_null<Main::Session*> current) {
	auto result = std::vector<not_null<Main::Session*>>();
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			if (session != current) {
				result.push_back(session);
			}
		}
	}
	return result;
}

StepResult PreflightSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> ownedPeer) {
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	auto result = std::make_shared<StepResult>();
	crl::on_main([=] {
		owner->api().request(MTPmessages_EditChatCreator(
			ownedPeer->input(),
			MTP_inputUserEmpty(),
			MTP_inputCheckPasswordEmpty()
		)).done([=](const MTPUpdates &) {
			// Cannot happen with an empty user, but treat as ready.
			result->ok = true;
			latch->countDown();
		}).fail([=](const MTP::Error &error) {
			*result = FromError(error);
			// Same rule as the official ChannelOwnershipTransfer /
			// PrePasswordErrorBox: only "no 2FA" and "too fresh" block.
			// The server answers the empty check with
			// PASSWORD_HASH_INVALID when the account IS allowed to
			// transfer (that is the "now send the real password" signal),
			// so it must not be treated as a wrong password here.
			const auto &type = result->error;
			result->ok = !(type == u"PASSWORD_MISSING"_q
				|| type.startsWith(u"PASSWORD_TOO_FRESH_"_q)
				|| type.startsWith(u"SESSION_TOO_FRESH_"_q)
				|| type.startsWith(u"AUTH_KEY_"_q)
				|| type == u"SESSION_REVOKED"_q);
			latch->countDown();
		}).send();
	});
	if (!latch->await(kLatchTimeout)) {
		RestartMtp(owner);
		return LocalFailure(u"Timed out checking 2FA state."_q);
	}
	return *result;
}

StepResult EnsureTargetIsMemberSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> peer,
		not_null<Main::Session*> target) {
	const auto peerId = peer->id;
	const auto targetUserId = target->userId();

	// (a) Already a member, as seen from the target account?
	auto already = std::make_shared<bool>(false);
	{
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		crl::on_main([=] {
			if (const auto loaded = target->data().peerLoaded(peerId)) {
				*already = AmIn(loaded);
			}
			latch->countDown();
		});
		latch->await(kLatchTimeout);
	}

	if (!*already) {
		// (b) Owner exports an invite link.
		auto link = std::make_shared<QString>();
		auto exported = std::make_shared<StepResult>();
		{
			auto latch = std::make_shared<TimedCountDownLatch>(1);
			crl::on_main([=] {
				using Flag = MTPmessages_ExportChatInvite::Flag;
				owner->api().request(MTPmessages_ExportChatInvite(
					MTP_flags(Flag(0)),
					peer->input(),
					MTP_int(0),
					MTP_int(0),
					MTP_string(),
					MTP_starsSubscriptionPricing(MTP_int(0), MTP_long(0))
				)).done([=](const MTPExportedChatInvite &result) {
					result.match([&](const MTPDchatInviteExported &data) {
						*link = qs(data.vlink());
					}, [](const auto &) {
					});
					if (link->isEmpty()) {
						*exported = LocalFailure(
							u"No invite link returned."_q);
					} else {
						*exported = Success();
					}
					latch->countDown();
				}).fail([=](const MTP::Error &error) {
					*exported = FromError(error);
					latch->countDown();
				}).send();
			});
			if (!latch->await(kLatchTimeout)) {
				RestartMtp(owner);
				return LocalFailure(u"Timed out exporting invite link."_q);
			}
		}
		if (!exported->ok) {
			return *exported;
		}

		// (c) Target imports it with its own session.
		const auto hash = InviteHashFromLink(*link);
		auto imported = std::make_shared<StepResult>();
		auto requestSent = std::make_shared<bool>(false);
		{
			auto latch = std::make_shared<TimedCountDownLatch>(1);
			crl::on_main([=] {
				target->api().request(MTPmessages_ImportChatInvite(
					MTP_string(hash)
				)).done([=](const MTPmessages_ChatInviteJoinResult &result) {
					result.match([&](
							const MTPDmessages_chatInviteJoinResultOk &data) {
						target->api().applyUpdates(data.vupdates());
					}, [](const auto &) {
					});
					*imported = Success();
					latch->countDown();
				}).fail([=](const MTP::Error &error) {
					*imported = FromError(error);
					if (imported->error == u"USER_ALREADY_PARTICIPANT"_q) {
						*imported = Success();
					} else if (imported->error == u"INVITE_REQUEST_SENT"_q) {
						*imported = Success();
						*requestSent = true;
					}
					latch->countDown();
				}).send();
			});
			if (!latch->await(kLatchTimeout)) {
				RestartMtp(target);
				return LocalFailure(u"Timed out joining with target "
					"(its connection stalled; reconnecting)."_q);
			}
		}
		if (!imported->ok) {
			return *imported;
		}

		if (*requestSent) {
			// Group with join approval: the owner approves the request.
			// The request update normally brings the user into the
			// owner's data; load participants anyway to be safe.
			std::this_thread::sleep_for(std::chrono::seconds(2));
			std::ignore = LoadTargetUserSync(owner, peer, targetUserId);
			auto approved = std::make_shared<StepResult>();
			auto latch = std::make_shared<TimedCountDownLatch>(1);
			crl::on_main([=] {
				using Flag = MTPmessages_HideChatJoinRequest::Flag;
				const auto user = owner->data().user(targetUserId);
				owner->api().request(MTPmessages_HideChatJoinRequest(
					MTP_flags(Flag::f_approved),
					peer->input(),
					user->inputUser()
				)).done([=](const MTPUpdates &updates) {
					owner->api().applyUpdates(updates);
					*approved = Success();
					latch->countDown();
				}).fail([=](const MTP::Error &error) {
					*approved = FromError(error);
					if (approved->error == u"USER_ALREADY_PARTICIPANT"_q) {
						*approved = Success();
					}
					latch->countDown();
				}).send();
			});
			if (!latch->await(kLatchTimeout)) {
				RestartMtp(owner);
				return LocalFailure(u"Timed out approving join request."_q);
			}
			if (!approved->ok) {
				return *approved;
			}
		}
	}

	// (d) Owner must know the target user with an access hash.
	for (auto attempt = 0; attempt != 2; ++attempt) {
		if (LoadTargetUserSync(owner, peer, targetUserId)) {
			return Success();
		}
		std::this_thread::sleep_for(std::chrono::seconds(2));
	}
	return LocalFailure(u"Target user not loaded in this account."_q);
}

StepResult TransferOwnershipSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> peer,
		not_null<Main::Session*> target,
		const QString &password) {
	const auto targetUserId = target->userId();
	auto result = std::make_shared<StepResult>();
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	crl::on_main([=] {
		owner->api().request(MTPaccount_GetPassword(
		)).done([=](const MTPaccount_Password &pwd) {
			const auto request = Core::ParseCloudPasswordCheckRequest(
				pwd.data());
			if (!request) {
				result->error = u"PASSWORD_MISSING"_q;
				latch->countDown();
				return;
			}
			const auto utf8 = password.toUtf8();
			const auto hash = Core::ComputeCloudPasswordHash(
				request.algo,
				bytes::make_span(utf8));
			const auto check = Core::ComputeCloudPasswordCheck(
				request,
				hash);
			if (!check) {
				result->error = u"PASSWORD_HASH_INVALID"_q;
				latch->countDown();
				return;
			}
			const auto user = owner->data().user(targetUserId);
			owner->api().request(MTPmessages_EditChatCreator(
				peer->input(),
				user->inputUser(),
				check.result
			)).done([=](const MTPUpdates &updates) {
				owner->api().applyUpdates(updates);
				*result = Success();
				latch->countDown();
			}).fail([=](const MTP::Error &error) {
				*result = FromError(error);
				latch->countDown();
			}).send();
		}).fail([=](const MTP::Error &error) {
			*result = FromError(error);
			latch->countDown();
		}).send();
	});
	if (!latch->await(kLatchTimeout)) {
		RestartMtp(owner);
		return LocalFailure(u"Timed out transferring ownership."_q);
	}
	return *result;
}

StepResult LeaveChatSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> peer) {
	auto result = std::make_shared<StepResult>();
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	crl::on_main([=] {
		const auto done = [=](const MTPUpdates &updates) {
			owner->api().applyUpdates(updates);
			owner->data().deleteConversationLocally(peer);
			*result = Success();
			latch->countDown();
		};
		const auto fail = [=](const MTP::Error &error) {
			*result = FromError(error);
			latch->countDown();
		};
		if (const auto channel = peer->asChannel()) {
			owner->api().request(MTPchannels_LeaveChannel(
				channel->inputChannel()
			)).done(done).fail(fail).send();
		} else if (const auto chat = peer->asChat()) {
			owner->api().request(MTPmessages_DeleteChatUser(
				MTP_flags(0),
				chat->inputChat(),
				owner->user()->inputUser()
			)).done(done).fail(fail).send();
		} else {
			result->error = u"Not a group or channel."_q;
			latch->countDown();
		}
	});
	if (!latch->await(kLatchTimeout)) {
		RestartMtp(owner);
		return LocalFailure(u"Timed out leaving the chat."_q);
	}
	return *result;
}

void CopyPhotoAndRightsSync(
		not_null<Main::Session*> owner,
		not_null<PeerData*> source,
		not_null<PeerData*> copy,
		Fn<void(const QString&)> log) {
	// 1. Default permissions (groups only).
	{
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		crl::on_main([=] {
			const auto srcChannel = source->asChannel();
			const auto srcChat = source->asChat();
			const auto isGroup = srcChat
				|| (srcChannel && srcChannel->isMegagroup());
			if (!isGroup || !copy->asChannel()) {
				latch->countDown();
				return;
			}
			const auto rights = srcChat
				? srcChat->defaultRestrictions()
				: srcChannel->defaultRestrictions();
			owner->api().request(MTPmessages_EditChatDefaultBannedRights(
				copy->input(),
				RestrictionsToMTP({ rights, 0 })
			)).done([=](const MTPUpdates &updates) {
				owner->api().applyUpdates(updates);
				latch->countDown();
			}).fail([=](const MTP::Error &error) {
				log(u"  default permissions not copied: %1"_q
					.arg(error.type()));
				latch->countDown();
			}).send();
		});
		latch->await(kLatchTimeout);
	}

	// 2. Photo: download the large userpic of the source...
	auto image = std::make_shared<QImage>();
	auto hasPhoto = std::make_shared<bool>(false);
	{
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		auto lifetime = std::make_shared<rpl::lifetime>();
		crl::on_main([=] {
			const auto photoId = source->userpicPhotoId();
			if (!photoId || photoId == PeerData::kUnknownPhotoId) {
				latch->countDown();
				return;
			}
			*hasPhoto = true;
			const auto photo = owner->data().photo(photoId);
			const auto media = photo->createMediaView();
			const auto origin = Data::FileOrigin(
				Data::FileOriginPeerPhoto(source->id));
			const auto take = [=] {
				if (const auto img = media->image(Data::PhotoSize::Large)) {
					*image = img->original();
					return true;
				}
				return false;
			};
			if (take()) {
				latch->countDown();
				return;
			}
			media->wanted(Data::PhotoSize::Large, origin);
			owner->downloaderTaskFinished(
			) | rpl::on_next([=] {
				if (take()) {
					latch->countDown();
				}
			}, *lifetime);
		});
		latch->await(kPhotoTimeout);
		// The subscription must die on the main thread.
		crl::on_main([lifetime] {});
	}
	if (!*hasPhoto) {
		log(u"  source has no photo; skipped."_q);
		return;
	} else if (image->isNull()) {
		log(u"  photo download timed out; skipped."_q);
		return;
	}

	// ...and upload it as the copy's photo.
	auto latch = std::make_shared<TimedCountDownLatch>(1);
	crl::on_main([=] {
		owner->api().peerPhoto().upload(
			copy,
			Api::PeerPhoto::UserPhoto{ .image = *image },
			[=] { latch->countDown(); });
	});
	if (!latch->await(kPhotoTimeout)) {
		log(u"  photo upload timed out."_q);
	} else {
		log(u"  photo copied."_q);
	}
}

} // namespace VgramTransfer
