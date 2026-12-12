// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#pragma once

#include "window/window_session_controller.h"

namespace VgramBackup {

// "Backup Groups & Channels": pick the chats (search, select all or some),
// the options and the CSV path, then run the export with a progress window.
void ShowBackupExportBox(not_null<Window::SessionController*> controller);

// "Import Backup": pick a CSV, pick the entries to join, then run the
// import with a progress window.
void ShowBackupImportBox(not_null<Window::SessionController*> controller);

} // namespace VgramBackup
