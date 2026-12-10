// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// Transfer of group/channel ownership to another account logged in the
// same Vgram, plus the helpers the bulk job needs around it. Every *Sync
// function blocks the calling (worker) thread and must never run on the
// main thread: it posts its MTP requests to the main thread and waits on a
// TimedCountDownLatch.
#pragma once

#include "data/data_peer.h"
#include "main/main_session.h"

#include <vector>

namespace VgramTransfer {

struct StepResult {
	bool ok = false;
	QString error; // MTP error type, or a human text for local failures.
	int floodWaitSeconds = 0; // > 0 when the server asked to wait.
};

// Errors that abort the whole job (2FA / session / auth problems).
[[nodiscard]] bool IsJobFatalError(const QString &type);

// Human text for the known editChatCreator errors; falls back to `type`.
[[nodiscard]] QString DescribeTransferError(const QString &type);

// Accounts other than `current` that have a live session, in domain order.
[[nodiscard]] std::vector<not_null<Main::Session*>> OtherSessions(
	not_null<Main::Session*> current);

// Probes editChatCreator with an empty user, the way Telegram Desktop does
// before asking for the password: detects PASSWORD_MISSING and the
// *_TOO_FRESH_* errors without changing anything.
[[nodiscard]] StepResult PreflightSync(
	not_null<Main::Session*> owner,
	not_null<PeerData*> ownedPeer);

// Makes the target account a member of `peer` (invite link exported by the
// owner, imported by the target's own session) and loads the target user
// into the owner's data so it has a valid access hash.
[[nodiscard]] StepResult EnsureTargetIsMemberSync(
	not_null<Main::Session*> owner,
	not_null<PeerData*> peer,
	not_null<Main::Session*> target);

// account.getPassword + SRP check from `password` + messages.editChatCreator.
// A fresh SRP is computed on every call (srp_id is single use).
[[nodiscard]] StepResult TransferOwnershipSync(
	not_null<Main::Session*> owner,
	not_null<PeerData*> peer,
	not_null<Main::Session*> target,
	const QString &password);

// The owner account leaves `peer` (channels.leaveChannel, or
// messages.deleteChatUser for a basic group) and drops the dialog locally.
// Used after a successful transfer so no copy stays in the owner account
// and its group/channel slot is freed.
[[nodiscard]] StepResult LeaveChatSync(
	not_null<Main::Session*> owner,
	not_null<PeerData*> peer);

// Best effort: copies the chat photo and the default permissions from
// `source` to `copy`. Failures are reported through `log` only.
void CopyPhotoAndRightsSync(
	not_null<Main::Session*> owner,
	not_null<PeerData*> source,
	not_null<PeerData*> copy,
	Fn<void(const QString&)> log);

} // namespace VgramTransfer
