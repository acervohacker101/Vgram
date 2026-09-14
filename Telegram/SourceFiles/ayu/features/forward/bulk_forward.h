// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_peer.h"
#include "window/window_session_controller.h"

namespace Data {
class Forum;
class ForumTopic;
} // namespace Data

namespace AyuBulkForward {

void ForwardAllMessages(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer,
	not_null<Data::Thread*> destThread,
	MsgId topicRootId = MsgId(0),
	Data::ForwardOptions options = Data::ForwardOptions::PreserveInfo);

void ForwardEntireTopic(
	not_null<Window::SessionController*> controller,
	not_null<Data::ForumTopic*> topic,
	not_null<Data::Thread*> destThread);

void ShowForwardAllBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer,
	MsgId topicRootId = MsgId(0));

void ShowDuplicateGroupBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> sourcePeer);

} // namespace AyuBulkForward
