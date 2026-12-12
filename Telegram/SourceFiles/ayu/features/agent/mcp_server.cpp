// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/agent/mcp_server.h"

#include "ayu/ayu_settings.h"
#include "ayu/features/agent/mcp_tools.h"
#include "base/random.h"
#include "core/version.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <mutex>

namespace VgramMcp {
namespace {

constexpr auto kMaxRequestBytes = 8 * 1024 * 1024;
constexpr auto kProtocolVersion = "2025-06-18";
constexpr auto kInstructions =
	"This server controls a Telegram account logged in Vgram Desktop. "
	"Start with get_agent_config (sources, cursors, destination) or "
	"list_chats. Read new content with get_messages(after_id = last_mined_id), "
	"publish with copy_messages / send_message, then save progress with "
	"mark_mined. Every write goes out from the user's own account: be careful.";

std::mutex ToolMutex; // tool calls run one at a time

[[nodiscard]] QByteArray StatusLine(int status) {
	switch (status) {
	case 200: return "HTTP/1.1 200 OK";
	case 202: return "HTTP/1.1 202 Accepted";
	case 400: return "HTTP/1.1 400 Bad Request";
	case 401: return "HTTP/1.1 401 Unauthorized";
	case 404: return "HTTP/1.1 404 Not Found";
	case 405: return "HTTP/1.1 405 Method Not Allowed";
	case 413: return "HTTP/1.1 413 Payload Too Large";
	default: return "HTTP/1.1 500 Internal Server Error";
	}
}

[[nodiscard]] QJsonObject RpcResultObject(
		const QJsonValue &id,
		const QJsonValue &result) {
	return QJsonObject{
		{ u"jsonrpc"_q, u"2.0"_q },
		{ u"id"_q, id },
		{ u"result"_q, result },
	};
}

} // namespace

QString GenerateToken() {
	auto result = QString();
	for (auto i = 0; i != 4; ++i) {
		result += QString::number(base::RandomValue<uint64>(), 16)
			.rightJustified(16, '0');
	}
	return result;
}

Server &Server::Instance() {
	static auto result = Server();
	return result;
}

Server::Server() : _status(u"stopped"_q) {
}

void Server::applySettings() {
	auto &settings = AyuSettings::getInstance();
	if (settings.mcpToken().isEmpty()) {
		settings.setMcpToken(GenerateToken());
	}
	_token = settings.mcpToken();
	const auto port = std::clamp(settings.mcpPort(), 1024, 65535);
	if (!settings.mcpEnabled()) {
		stop();
		return;
	}
	if (_listening && _port == port) {
		return;
	}
	stop();
	start(port);
}

void Server::regenerateToken() {
	AyuSettings::getInstance().setMcpToken(GenerateToken());
	applySettings();
}

void Server::start(int port) {
	_server = new QTcpServer(this);
	_server->setMaxPendingConnections(16);
	QObject::connect(_server, &QTcpServer::newConnection, this, [=] {
		acceptConnections();
	});
	if (!_server->listen(QHostAddress::LocalHost, port)) {
		const auto error = _server->errorString();
		delete _server;
		_server = nullptr;
		_listening = false;
		_status = u"error: %1 (port %2)"_q.arg(error).arg(port);
		AgentLog(u"MCP server failed to listen on %1: %2"_q.arg(port).arg(error));
		return;
	}
	_port = port;
	_listening = true;
	_sessionId = GenerateToken().left(16);
	_status = u"listening on %1"_q.arg(url());
	AgentLog(u"MCP server listening on %1"_q.arg(url()));
}

void Server::stop() {
	for (auto &[socket, connection] : _connections) {
		socket->disconnect();
		socket->deleteLater();
	}
	_connections.clear();
	if (_server) {
		_server->close();
		delete _server;
		_server = nullptr;
	}
	if (_listening) {
		AgentLog(u"MCP server stopped"_q);
	}
	_listening = false;
	_status = u"stopped"_q;
}

bool Server::listening() const {
	return _listening;
}

int Server::port() const {
	return _port;
}

QString Server::url() const {
	return u"http://127.0.0.1:%1/mcp"_q.arg(_port);
}

rpl::producer<QString> Server::status() const {
	return _status.value();
}

QString Server::statusNow() const {
	return _status.current();
}

void Server::acceptConnections() {
	while (_server && _server->hasPendingConnections()) {
		const auto socket = _server->nextPendingConnection();
		if (!socket) {
			break;
		}
		if (socket->peerAddress() != QHostAddress::LocalHost
			&& socket->peerAddress() != QHostAddress(u"::1"_q)
			&& socket->peerAddress() != QHostAddress(u"::ffff:127.0.0.1"_q)) {
			socket->abort();
			socket->deleteLater();
			continue;
		}
		_connections.emplace(socket, Connection());
		QObject::connect(socket, &QTcpSocket::readyRead, this, [=] {
			readFrom(socket);
		});
		QObject::connect(socket, &QTcpSocket::disconnected, this, [=] {
			_connections.erase(socket);
			socket->deleteLater();
		});
	}
}

bool Server::parseHeaders(Connection &connection) {
	const auto end = connection.buffer.indexOf("\r\n\r\n");
	if (end < 0) {
		return false;
	}
	const auto head = connection.buffer.left(end);
	connection.buffer = connection.buffer.mid(end + 4);
	const auto lines = head.split('\n');
	if (lines.isEmpty()) {
		return false;
	}
	const auto requestLine = QString::fromLatin1(lines.first()).trimmed();
	const auto parts = requestLine.split(' ');
	if (parts.size() < 2) {
		return false;
	}
	connection.request.method = parts[0].toUpper();
	connection.request.path = parts[1];
	for (auto i = 1; i != lines.size(); ++i) {
		const auto line = QString::fromLatin1(lines[i]).trimmed();
		const auto colon = line.indexOf(':');
		if (colon <= 0) {
			continue;
		}
		connection.request.headers.insert(
			line.left(colon).trimmed().toLower(),
			line.mid(colon + 1).trimmed());
	}
	connection.contentLength = connection.request.headers
		.value(u"content-length"_q, u"0"_q).toInt();
	connection.headersDone = true;
	return true;
}

void Server::readFrom(not_null<QTcpSocket*> socket) {
	const auto it = _connections.find(socket);
	if (it == _connections.end()) {
		return;
	}
	auto &connection = it->second;
	connection.buffer.append(socket->readAll());
	if (connection.buffer.size() > kMaxRequestBytes) {
		respond(socket.get(), 413, "{\"error\":\"request too large\"}");
		return;
	}
	if (!connection.headersDone && !parseHeaders(connection)) {
		return;
	}
	if (connection.buffer.size() < connection.contentLength) {
		return;
	}
	auto request = connection.request;
	request.body = connection.buffer.left(connection.contentLength);
	connection = Connection();
	handle(socket.get(), request);
}

bool Server::authorized(const HttpRequest &request) const {
	const auto header = request.headers.value(u"authorization"_q);
	if (header.startsWith(u"Bearer "_q, Qt::CaseInsensitive)) {
		return header.mid(7).trimmed() == _token;
	}
	return request.headers.value(u"x-vgram-token"_q) == _token;
}

void Server::handle(QPointer<QTcpSocket> socket, const HttpRequest &request) {
	const auto path = request.path.section('?', 0, 0);
	if (path == u"/health"_q) {
		respond(socket, 200, QJsonDocument(QJsonObject{
			{ u"ok"_q, true },
			{ u"server"_q, u"vgram"_q },
			{ u"version"_q, QString::fromLatin1(AppVersionStr) },
		}).toJson(QJsonDocument::Compact));
		return;
	}
	if (path != u"/mcp"_q && path != u"/"_q) {
		respond(socket, 404, "{\"error\":\"not found\"}");
		return;
	}
	if (!authorized(request)) {
		respond(socket, 401, "{\"error\":\"missing or wrong bearer token; "
			"copy it from Vgram Preferences > Other > AI agent\"}");
		return;
	}
	if (request.method == u"GET"_q) {
		// No server-initiated stream: plain request/response only.
		respond(socket, 405, "{\"error\":\"SSE stream not supported\"}");
		return;
	}
	if (request.method == u"DELETE"_q) {
		respond(socket, 200, "{}");
		return;
	}
	if (request.method != u"POST"_q) {
		respond(socket, 405, "{\"error\":\"use POST\"}");
		return;
	}
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(request.body, &error);
	if (error.error != QJsonParseError::NoError) {
		respondError(socket, QJsonValue(), -32700, u"Parse error: %1"_q
			.arg(error.errorString()));
		return;
	}
	if (document.isArray()) {
		// Batches were removed from the protocol; handle the first only.
		const auto array = document.array();
		if (array.isEmpty() || !array.first().isObject()) {
			respondError(socket, QJsonValue(), -32600, u"Empty batch"_q);
			return;
		}
		handleJsonRpc(socket, array.first().toObject());
		return;
	}
	if (!document.isObject()) {
		respondError(socket, QJsonValue(), -32600, u"Invalid request"_q);
		return;
	}
	handleJsonRpc(socket, document.object());
}

void Server::handleJsonRpc(
		QPointer<QTcpSocket> socket,
		const QJsonObject &message) {
	const auto method = message.value(u"method"_q).toString();
	const auto id = message.value(u"id"_q);
	const auto params = message.value(u"params"_q).toObject();
	const auto isNotification = id.isUndefined() || id.isNull();

	if (method.startsWith(u"notifications/"_q) || isNotification) {
		respond(socket, 202, QByteArray());
		return;
	}
	if (method == u"initialize"_q) {
		const auto requested = params.value(u"protocolVersion"_q).toString();
		const auto version = (requested == u"2024-11-05"_q
			|| requested == u"2025-03-26"_q
			|| requested == u"2025-06-18"_q)
			? requested
			: QString::fromLatin1(kProtocolVersion);
		respondJson(socket, RpcResultObject(id, QJsonObject{
			{ u"protocolVersion"_q, version },
			{ u"capabilities"_q, QJsonObject{
				{ u"tools"_q, QJsonObject{ { u"listChanged"_q, false } } },
			} },
			{ u"serverInfo"_q, QJsonObject{
				{ u"name"_q, u"vgram"_q },
				{ u"title"_q, u"Vgram Desktop"_q },
				{ u"version"_q, QString::fromLatin1(AppVersionStr) },
			} },
			{ u"instructions"_q, QString::fromLatin1(kInstructions) },
		}));
		return;
	}
	if (method == u"ping"_q) {
		respondJson(socket, RpcResultObject(id, QJsonObject()));
		return;
	}
	if (method == u"tools/list"_q) {
		auto tools = QJsonArray();
		for (const auto &tool : Tools()) {
			tools.append(QJsonObject{
				{ u"name"_q, tool.name },
				{ u"description"_q, tool.description },
				{ u"inputSchema"_q, tool.inputSchema },
			});
		}
		respondJson(socket, RpcResultObject(id, QJsonObject{
			{ u"tools"_q, tools },
		}));
		return;
	}
	if (method == u"resources/list"_q) {
		respondJson(socket, RpcResultObject(id, QJsonObject{
			{ u"resources"_q, QJsonArray() },
		}));
		return;
	}
	if (method == u"prompts/list"_q) {
		respondJson(socket, RpcResultObject(id, QJsonObject{
			{ u"prompts"_q, QJsonArray() },
		}));
		return;
	}
	if (method == u"tools/call"_q) {
		const auto name = params.value(u"name"_q).toString();
		const auto args = params.value(u"arguments"_q).toObject();
		AgentLog(u"tools/call %1 %2"_q.arg(name).arg(QString::fromUtf8(
			QJsonDocument(args).toJson(QJsonDocument::Compact).left(300))));
		crl::async([=] {
			auto lock = std::lock_guard(ToolMutex);
			const auto result = CallTool(name, args);
			crl::on_main([=] {
				if (!socket) {
					return;
				}
				auto content = QJsonArray();
				auto body = QJsonObject();
				if (result.isError) {
					content.append(QJsonObject{
						{ u"type"_q, u"text"_q },
						{ u"text"_q, result.error },
					});
					body.insert(u"isError"_q, true);
				} else {
					const auto text = result.value.isObject()
						? QJsonDocument(result.value.toObject())
							.toJson(QJsonDocument::Compact)
						: result.value.isArray()
						? QJsonDocument(result.value.toArray())
							.toJson(QJsonDocument::Compact)
						: result.value.toVariant().toString().toUtf8();
					content.append(QJsonObject{
						{ u"type"_q, u"text"_q },
						{ u"text"_q, QString::fromUtf8(text) },
					});
					if (result.value.isObject()) {
						body.insert(
							u"structuredContent"_q,
							result.value.toObject());
					}
				}
				body.insert(u"content"_q, content);
				respondJson(socket, RpcResultObject(id, body));
			});
		});
		return;
	}
	respondError(socket, id, -32601, u"Method not found: %1"_q.arg(method));
}

void Server::respondJson(QPointer<QTcpSocket> socket, const QJsonObject &json) {
	respond(socket, 200, QJsonDocument(json).toJson(QJsonDocument::Compact));
}

void Server::respondError(
		QPointer<QTcpSocket> socket,
		const QJsonValue &id,
		int code,
		const QString &message) {
	respondJson(socket, QJsonObject{
		{ u"jsonrpc"_q, u"2.0"_q },
		{ u"id"_q, id.isUndefined() ? QJsonValue() : id },
		{ u"error"_q, QJsonObject{
			{ u"code"_q, code },
			{ u"message"_q, message },
		} },
	});
}

void Server::respond(
		QPointer<QTcpSocket> socket,
		int status,
		const QByteArray &body,
		const QByteArray &contentType) {
	if (!socket || socket->state() != QAbstractSocket::ConnectedState) {
		return;
	}
	auto response = StatusLine(status) + "\r\n";
	if (!body.isEmpty()) {
		response += "Content-Type: " + contentType + "\r\n";
	}
	response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
	response += "Mcp-Session-Id: " + _sessionId.toLatin1() + "\r\n";
	response += "Cache-Control: no-store\r\n";
	response += "Connection: close\r\n\r\n";
	response += body;
	socket->write(response);
	socket->flush();
	socket->disconnectFromHost();
}

} // namespace VgramMcp
