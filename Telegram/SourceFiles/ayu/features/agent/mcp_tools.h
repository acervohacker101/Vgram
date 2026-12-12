// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// MCP tools: what an AI agent (Claude Code, Codex CLI, an API runner) can
// do with the account logged in this Vgram. Every tool runs on a worker
// thread and blocks until Telegram answers; the HTTP layer lives in
// mcp_server.*.
#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QString>

#include <vector>

namespace VgramMcp {

struct ToolInfo {
	QString name;
	QString description;
	QJsonObject inputSchema;
};

struct ToolResult {
	QJsonValue value; // object or array; serialized as text for the agent
	bool isError = false;
	QString error;
};

[[nodiscard]] const std::vector<ToolInfo> &Tools();

// Worker thread only. Never throws.
[[nodiscard]] ToolResult CallTool(const QString &name, const QJsonObject &args);

void AgentLog(const QString &line);

} // namespace VgramMcp
