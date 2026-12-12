// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// "AI agent" window: MCP server switch/port/token with ready-to-paste
// connection commands, plus the agent configuration (sources to mine,
// with quick selection by Telegram folder; destination forum; clones;
// language; mode; free-form instructions).
#pragma once

#include "window/window_session_controller.h"

namespace VgramAgent {

void ShowAgentWindow(not_null<Window::SessionController*> controller);

} // namespace VgramAgent
