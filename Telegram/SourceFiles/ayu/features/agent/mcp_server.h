// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
//
// Local MCP server (Streamable HTTP transport, JSON responses) that lets
// an AI agent drive the logged-in account through the tools declared in
// mcp_tools.*. Listens on 127.0.0.1 only and requires a bearer token.
#pragma once

#include <QtCore/QObject>
#include <QtCore/QPointer>

#include <rpl/variable.h>

class QTcpServer;
class QTcpSocket;

namespace VgramMcp {

struct HttpRequest {
	QString method;
	QString path;
	QMap<QString, QString> headers; // lower-case keys
	QByteArray body;
};

class Server final : public QObject {
public:
	static Server &Instance();

	// Reads AyuSettings (enabled / port / token) and starts or stops.
	void applySettings();
	void stop();

	[[nodiscard]] bool listening() const;
	[[nodiscard]] int port() const;
	[[nodiscard]] QString url() const;
	[[nodiscard]] rpl::producer<QString> status() const;
	[[nodiscard]] QString statusNow() const;

	// Generates a fresh token, saves it and restarts the server.
	void regenerateToken();

private:
	Server();

	struct Connection {
		QByteArray buffer;
		bool headersDone = false;
		int contentLength = 0;
		HttpRequest request;
	};

	void start(int port);
	void acceptConnections();
	void readFrom(not_null<QTcpSocket*> socket);
	bool parseHeaders(Connection &connection);
	void handle(QPointer<QTcpSocket> socket, const HttpRequest &request);
	void handleJsonRpc(QPointer<QTcpSocket> socket, const QJsonObject &message);
	void respond(
		QPointer<QTcpSocket> socket,
		int status,
		const QByteArray &body,
		const QByteArray &contentType = "application/json");
	void respondJson(QPointer<QTcpSocket> socket, const QJsonObject &json);
	void respondError(
		QPointer<QTcpSocket> socket,
		const QJsonValue &id,
		int code,
		const QString &message);
	[[nodiscard]] bool authorized(const HttpRequest &request) const;

	QTcpServer *_server = nullptr;
	std::map<QTcpSocket*, Connection> _connections;
	rpl::variable<QString> _status;
	QString _token;
	QString _sessionId;
	int _port = 0;
	bool _listening = false;

};

[[nodiscard]] QString GenerateToken();

} // namespace VgramMcp
