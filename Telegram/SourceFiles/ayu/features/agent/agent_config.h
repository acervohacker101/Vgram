// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// AI agent configuration: which chats the agent mines, where it posts,
// and how far it has already read in every source. Stored per account in
// <working dir>/tdata/vgram_agent/<userId>.json so that any MCP client
// (Claude Code, Codex, an API runner) shares the same memory.
#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QString>

#include <vector>

namespace VgramAgent {

// Bot-API style chat id: -100<channelId>, -<chatId> or <userId>.
using DialogId = int64;

struct ChatRef {
	DialogId chatId = 0;
	QString title;
};

struct SourceEntry {
	DialogId chatId = 0;
	QString title;
	int64 lastMinedId = 0; // 0 = never mined
	QString lastRunAt; // ISO 8601 UTC, empty = never
};

struct Config {
	QString language = u"pt-BR"_q;
	QString mode = u"copy"_q; // "copy" | "forward"
	QString instructions;
	ChatRef destination;
	std::vector<ChatRef> clones;
	std::vector<SourceEntry> sources;

	[[nodiscard]] SourceEntry *source(DialogId chatId);
};

[[nodiscard]] QString ConfigDir();
[[nodiscard]] QString ConfigPath(uint64 userId);

[[nodiscard]] Config Load(uint64 userId);
bool Save(uint64 userId, const Config &config);

[[nodiscard]] QJsonObject ToJson(const Config &config);
[[nodiscard]] Config FromJson(const QJsonObject &json);

// Updates the cursor of one source (adds it when missing) and saves.
bool MarkMined(uint64 userId, DialogId chatId, int64 lastMinedId, const QString &title);

[[nodiscard]] QString NowIso();

} // namespace VgramAgent
