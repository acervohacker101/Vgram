// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "history/history_item.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace AyuSync {

// Initialize sync system for a session.
void InstallSyncHooks(not_null<Main::Session*> session);

// Called from api_updates.cpp when self sends a message
// in a synced group. Shows sync prompt.
void OnSelfMessageSent(
	not_null<Main::Session*> session,
	not_null<HistoryItem*> item);

// Called when a topic is created in a synced group.
// Offers to replicate it in other synced peers.
void OnTopicCreated(
	not_null<Main::Session*> session,
	PeerId peerId,
	const QString &title,
	int32 iconColor,
	uint64 iconEmojiId);

// Called when a message is edited in a synced group.
// Shows a confirmation modal, then sends the edited text
// to the matching topic in all other synced peers.
void OnMessageEdited(
	not_null<Main::Session*> session,
	not_null<HistoryItem*> item);

// UI: Manage sync groups (create, join, remove).
void ShowManageSyncGroupBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

// UI: Sync pending messages now.
void ShowSyncNowBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

// UI: Verify sync groups - enumerate and compare.
void ShowVerifySyncBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

} // namespace AyuSync
