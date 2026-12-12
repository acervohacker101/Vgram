// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// UI for the bulk media download feature.
#pragma once

#include "ayu/features/download/bulk_download.h"
#include "window/window_session_controller.h"

namespace VgramDownload {

// Opens the selection box (media types, destination folder, chats).
// `preselected` may be null.
void ShowBulkDownloadBox(
	not_null<Window::SessionController*> controller,
	PeerData *preselected);

} // namespace VgramDownload
