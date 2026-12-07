// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// UI for the bulk ownership transfer / clone-to-account feature.
#pragma once

#include "ayu/features/transfer/bulk_transfer_job.h"
#include "window/window_session_controller.h"

namespace VgramTransfer {

// Opens the selection box. `preselected` may be null. `mode` is the initial
// radio choice.
void ShowBulkTransferBox(
	not_null<Window::SessionController*> controller,
	PeerData *preselected,
	JobMode mode);

// If a saved job exists for this account, asks Resume / Discard.
void MaybeOfferResume(not_null<Window::SessionController*> controller);

// True when at least one other account is logged in.
[[nodiscard]] bool HasOtherAccounts(not_null<Main::Session*> session);

} // namespace VgramTransfer
