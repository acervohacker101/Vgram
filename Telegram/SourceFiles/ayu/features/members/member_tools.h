// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_peer.h"
#include "window/window_session_controller.h"

namespace AyuMemberTools {

void ShowExportMembersBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

void ShowImportMembersBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer);

} // namespace AyuMemberTools
