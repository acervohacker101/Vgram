#include "ayu/features/vps/vps_ui.h"

#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QUrlQuery>
#include <QtGui/QDesktopServices>
#include <QtGui/QPixmap>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include "styles/style_layers.h"

namespace VgramVps {
namespace {

constexpr auto kFlowTimeoutMs = 600000;
constexpr auto kPollIntervalMs = 1500;
constexpr auto kSocketTimeoutMs = 10000;
constexpr auto kMaxCallbackBytes = 16384;
constexpr auto kMaxCredentialsBytes = 65536;

class CloudConnectWindow final : public QWidget {
public:

	CloudConnectWindow(CloudProvider provider, Fn<void(QString)> done)
	: QWidget(nullptr, Qt::Window)
	, _provider(provider)
	, _done(std::move(done)) {
		setAttribute(Qt::WA_DeleteOnClose);
		setMinimumWidth(st::boxWideWidth);
		const auto google = (_provider == CloudProvider::GoogleDrive);
		const auto dropbox = (_provider == CloudProvider::Dropbox);
		_kind = google ? u"google"_q : dropbox ? u"dropbox"_q : u"terabox"_q;
		const auto label = google ? u"Google Drive"_q : dropbox ? u"Dropbox"_q : u"TeraBox"_q;
		setWindowTitle(u"Conectar "_q + label);
		const auto layout = new QVBoxLayout(this);
		const auto intro = new QLabel(google
			? u"Importe o JSON do aplicativo Google do tipo Desktop ou preencha as credenciais. Depois, autorize sua conta no navegador."_q
			: dropbox
			? u"Informe as credenciais do aplicativo Dropbox. Autorize no navegador e cole aqui o código exibido pelo Dropbox."_q
			: u"Informe as credenciais de integração TeraBox e escaneie o QR com o aplicativo. Uma conta comum não substitui essas credenciais. O envio atual usa espaço temporário na VPS para um arquivo por vez."_q, this);
		intro->setWordWrap(true);
		layout->addWidget(intro);
		const auto help = new QLabel(google
			? u"<a href=\"https://console.cloud.google.com/auth/clients\">Abrir credenciais no Google Cloud</a>"_q
			: dropbox
			? u"<a href=\"https://www.dropbox.com/developers/apps\">Abrir aplicativos no Dropbox</a><br>Permissões: account_info.read, files.metadata.read, files.content.read e files.content.write."_q
			: u"<a href=\"https://www.terabox.com/integrations\">Abrir integrações TeraBox</a>"_q, this);
		help->setWordWrap(true);
		help->setOpenExternalLinks(true);
		layout->addWidget(help);
		_credentials = new QWidget(this);
		const auto form = new QFormLayout(_credentials);
		_name = new QComboBox(_credentials);
		_name->setEditable(true);
		_name->addItem((google ? u"gdrive"_q : _kind) + u"-vgram"_q);
		_client = new QLineEdit(_credentials);
		_secret = new QLineEdit(_credentials);
		_secret->setEchoMode(QLineEdit::Password);
		form->addRow(u"Nome da conexão:"_q, _name);
		form->addRow(dropbox ? u"App Key:"_q : u"Client ID:"_q, _client);
		form->addRow(dropbox ? u"App Secret:"_q : u"Client Secret:"_q, _secret);
		if (_provider == CloudProvider::TeraBox) {
			_private = new QLineEdit(_credentials);
			_private->setEchoMode(QLineEdit::Password);
			_folder = new QLineEdit(_credentials);
			_folder->setPlaceholderText(u"Pasta exata atribuída ao aplicativo TeraBox"_q);
			form->addRow(u"Private Secret:"_q, _private);
			form->addRow(u"Pasta do aplicativo:"_q, _folder);
		}
		if (google) {
			const auto import = new QPushButton(u"Importar JSON do Google..."_q, _credentials);
			form->addRow(import);
			connect(import, &QPushButton::clicked, this, [=] { importGoogle(); });
		}
		connect(_name, qOverload<int>(&QComboBox::currentIndexChanged), this, [=](int index) {
			const auto client = _name->itemData(index).toString();
			if (!client.isEmpty()) {
				_client->setText(client);
			}
		});
		layout->addWidget(_credentials);
		_qr = new QLabel(this);
		_qr->setAlignment(Qt::AlignCenter);
		_qr->hide();
		layout->addWidget(_qr);
		_link = new QLineEdit(this);
		_link->setReadOnly(true);
		_link->hide();
		layout->addWidget(_link);
		_open = new QPushButton(u"Abrir autorização no navegador"_q, this);
		_open->hide();
		connect(_open, &QPushButton::clicked, this, [=] { openBrowser(); });
		layout->addWidget(_open);
		_code = new QLineEdit(this);
		_code->setEchoMode(QLineEdit::Password);
		_code->setPlaceholderText(u"Cole o código de autorização exibido pelo Dropbox"_q);
		_code->hide();
		layout->addWidget(_code);
		_confirm = new QPushButton(u"Confirmar código"_q, this);
		_confirm->hide();
		connect(_confirm, &QPushButton::clicked, this, [=] {
			if (!_code->text().trimmed().isEmpty()) {
				submitCode(_code->text().trimmed());
			}
		});
		layout->addWidget(_confirm);
		_status = new QLabel(u"Conferindo suporte do worker..."_q, this);
		_status->setTextFormat(Qt::PlainText);
		_status->setWordWrap(true);
		layout->addWidget(_status);
		const auto actions = new QHBoxLayout();
		_start = new QPushButton(_provider == CloudProvider::TeraBox
			? u"Gerar QR de autorização"_q
			: u"Autorizar conta"_q, this);
		_start->setEnabled(false);
		connect(_start, &QPushButton::clicked, this, [=] { begin(); });
		actions->addWidget(_start);
		const auto close = new QPushButton(u"Fechar"_q, this);
		connect(close, &QPushButton::clicked, this, &QWidget::close);
		actions->addWidget(close);
		layout->addLayout(actions);
		_listener = new QTcpServer(this);
		_listener->setMaxPendingConnections(4);
		connect(_listener, &QTcpServer::newConnection, this, [=] { acceptCallback(); });
		_poll = new QTimer(this);
		_poll->setInterval(kPollIntervalMs);
		connect(_poll, &QTimer::timeout, this, [=] { poll(); });
		_expiry = new QTimer(this);
		_expiry->setSingleShot(true);
		connect(_expiry, &QTimer::timeout, this, [=] {
			fail(u"A autorização expirou. Tente novamente."_q);
		});
		const auto weak = QPointer<CloudConnectWindow>(this);
		Get(endpoint(), [=](Reply reply) {
			if (!weak) {
				return;
			}
			if (!reply.ok) {
				weak->_status->setText(reply.status == 404
					? u"Atualize o worker da VPS para 1.2.0 ou superior para conectar nuvens pelo VGram."_q
					: reply.error);
				return;
			}
			for (const auto &value : reply.json.value(u"accounts"_q).toArray()) {
				const auto item = value.toObject();
				const auto name = item.value(u"name"_q).toString();
				const auto index = weak->_name->findText(name);
				if (index >= 0) {
					weak->_name->setItemData(index, item.value(u"client_id"_q).toString());
				} else {
					weak->_name->addItem(name, item.value(u"client_id"_q).toString());
				}
			}
			if (weak->_client->text().isEmpty()) {
				weak->_client->setText(weak->_name->currentData().toString());
			}
			weak->_start->setEnabled(true);
			weak->_status->setText(u"Preencha as credenciais do aplicativo para conectar sua conta."_q);
		});
	}

	~CloudConnectWindow() {
		stop();
	}

private:

	QString endpoint() const {
		return u"/cloud/connect/"_q + _kind;
	}

	void stop() {
		++_generation;
		_poll->stop();
		_expiry->stop();
		_listener->close();
		_waitingCallback = false;
		_polling = false;
		if (!_flow.isEmpty()) {
			Delete(endpoint() + u"/"_q + _flow, [](Reply) {});
			_flow.clear();
		}
	}

	void fail(const QString &message) {
		stop();
		_credentials->setEnabled(true);
		_start->setEnabled(true);
		_link->hide();
		_open->hide();
		_qr->hide();
		_code->hide();
		_confirm->hide();
		_status->setText(message);
	}

	void importGoogle() {
		const auto weak = QPointer<CloudConnectWindow>(this);
		const auto path = QFileDialog::getOpenFileName(this,
			u"Credenciais do aplicativo Google Desktop"_q, QString(),
			u"Credenciais JSON (*.json)"_q);
		if (!weak || path.isEmpty()) {
			return;
		}
		auto file = QFile(path);
		if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxCredentialsBytes) {
			_status->setText(u"Não foi possível ler o arquivo de credenciais."_q);
			return;
		}
		const auto data = QJsonDocument::fromJson(file.readAll()).object()
			.value(u"installed"_q).toObject();
		if (data.value(u"client_id"_q).toString().isEmpty()
			|| data.value(u"client_secret"_q).toString().isEmpty()) {
			_status->setText(u"Importe o JSON de um cliente OAuth do tipo Desktop, com Client ID e Client Secret."_q);
			return;
		}
		_client->setText(data.value(u"client_id"_q).toString());
		_secret->setText(data.value(u"client_secret"_q).toString());
		_status->setText(u"Credenciais importadas. Clique em Autorizar conta."_q);
	}

	void begin() {
		const auto server = QUrl(Current().url);
		if (server.scheme() != u"https"_q
			&& !(server.scheme() == u"http"_q && server.host() == u"127.0.0.1"_q)) {
			_status->setText(u"Configure a URL HTTPS da VPS antes de enviar as credenciais."_q);
			return;
		}
		if (_client->text().trimmed().isEmpty() || _secret->text().trimmed().isEmpty()) {
			_status->setText(u"Preencha as credenciais do aplicativo."_q);
			return;
		}
		stop();
		_credentials->setEnabled(false);
		_start->setEnabled(false);
		_status->setText(u"Preparando autorização..."_q);
		auto body = QJsonObject();
		body[u"name"_q] = _name->currentText().trimmed();
		body[u"client_id"_q] = _client->text().trimmed();
		body[u"client_secret"_q] = _secret->text().trimmed();
		if (_provider == CloudProvider::GoogleDrive) {
			if (!_listener->listen(QHostAddress::LocalHost, 0)) {
				fail(u"Não foi possível abrir o retorno local da autorização. Tente novamente."_q);
				return;
			}
			body[u"redirect_uri"_q] = u"http://127.0.0.1:%1/vgram-google-oauth"_q.arg(_listener->serverPort());
		} else if (_provider == CloudProvider::TeraBox) {
			body[u"private_secret"_q] = _private->text().trimmed();
			body[u"app_root"_q] = _folder->text().trimmed();
		}
		const auto generation = _generation;
		const auto route = endpoint();
		const auto weak = QPointer<CloudConnectWindow>(this);
		Post(route, body, [=](Reply reply) {
			if (!weak || weak->_generation != generation) {
				const auto flow = reply.json.value(u"id"_q).toString();
				if (reply.ok && !flow.isEmpty()) {
					Delete(route + u"/"_q + flow, [](Reply) {});
				}
				return;
			}
			if (!reply.ok) {
				weak->fail(reply.error);
				return;
			}
			weak->_flow = reply.json.value(u"id"_q).toString();
			weak->_state = reply.json.value(u"state"_q).toString();
			if (weak->_flow.isEmpty()) {
				weak->fail(u"O worker não retornou uma sessão de autorização."_q);
				return;
			}
			weak->_expiry->start(kFlowTimeoutMs);
			if (weak->_provider == CloudProvider::TeraBox) {
				auto qr = QPixmap();
				const auto encoded = reply.json.value(u"qrcode"_q).toString().toLatin1();
				if (encoded.size() > 1024 * 1024 || !qr.loadFromData(QByteArray::fromBase64(encoded), "PNG")) {
					weak->fail(u"O TeraBox não retornou uma imagem QR válida."_q);
					return;
				}
				weak->_qr->setPixmap(qr.scaled(st::boxWideWidth, st::boxWideWidth,
					Qt::KeepAspectRatio, Qt::SmoothTransformation));
				weak->_qr->show();
				weak->_status->setText(u"Escaneie o QR com o aplicativo TeraBox. Aguardando autorização..."_q);
				weak->_poll->start();
			} else {
				const auto url = QUrl(reply.json.value(u"authorization_url"_q).toString());
				const auto google = weak->_provider == CloudProvider::GoogleDrive;
				if (url.scheme() != u"https"_q || url.host() != (google
					? u"accounts.google.com"_q : u"www.dropbox.com"_q)
					|| !url.userInfo().isEmpty() || url.port(443) != 443) {
					weak->fail(u"O worker retornou um endereço de autorização inválido."_q);
					return;
				}
				weak->_link->setText(url.toString(QUrl::FullyEncoded));
				weak->_link->show();
				weak->_open->show();
				weak->_waitingCallback = google;
				weak->_code->setVisible(!google);
				weak->_code->clear();
				weak->_confirm->setVisible(!google);
				weak->_confirm->setEnabled(true);
				weak->_status->setText(google
					? u"Autorize no navegador e volte ao VGram. A conexão será salva na VPS."_q
					: u"Autorize no Dropbox, copie o código exibido e confirme nesta janela."_q);
				weak->openBrowser();
			}
		});
	}

	void openBrowser() {
		if (!QDesktopServices::openUrl(QUrl(_link->text()))) {
			_status->setText(u"Não foi possível abrir o navegador. Copie o endereço acima e abra manualmente neste computador."_q);
		}
	}

	void respond(QTcpSocket *socket, bool valid) {
		const auto body = valid
			? QByteArray("Resposta recebida. Volte ao VGram para conferir a conexao.")
			: QByteArray("Resposta invalida. Inicie a autorizacao pelo VGram.");
		socket->write(QByteArray(valid ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 400 Bad Request\r\n")
			+ "Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n"
			+ "Referrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'\r\n"
			+ "Connection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
		socket->disconnectFromHost();
	}

	void acceptCallback() {
		while (_listener->hasPendingConnections()) {
			const auto socket = _listener->nextPendingConnection();
			socket->setReadBufferSize(kMaxCallbackBytes);
			connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
			QTimer::singleShot(kSocketTimeoutMs, socket, [=] { socket->abort(); });
			connect(socket, &QTcpSocket::readyRead, this, [=] {
				if (socket->property("handled").toBool()) {
					return;
				}
				auto bytes = socket->property("request").toByteArray() + socket->readAll();
				if (bytes.size() >= kMaxCallbackBytes) {
					socket->setProperty("handled", true);
					respond(socket, false);
					return;
				}
				socket->setProperty("request", bytes);
				if (!bytes.contains("\r\n\r\n")) {
					return;
				}
				socket->setProperty("handled", true);
				const auto line = bytes.left(bytes.indexOf("\r\n")).split(' ');
				const auto target = QUrl::fromEncoded(line.value(1));
				const auto query = QUrlQuery(target);
				if (!_waitingCallback || line.size() != 3 || line[0] != "GET"
					|| !target.isRelative() || target.path() != u"/vgram-google-oauth"_q
					|| query.allQueryItemValues(u"state"_q).size() != 1
					|| query.queryItemValue(u"state"_q, QUrl::FullyDecoded) != _state) {
					respond(socket, false);
					return;
				}
				const auto code = query.queryItemValue(u"code"_q, QUrl::FullyDecoded);
				if (query.hasQueryItem(u"error"_q)) {
					respond(socket, true);
					fail(u"A autorização foi cancelada ou recusada pelo Google. Tente novamente."_q);
				} else if (query.allQueryItemValues(u"code"_q).size() != 1 || code.isEmpty()) {
					respond(socket, false);
				} else {
					respond(socket, true);
					_waitingCallback = false;
					_listener->close();
					submitCode(code);
				}
			});
		}
	}

	void submitCode(const QString &code) {
		_confirm->setEnabled(false);
		_status->setText(u"Validando autorização e salvando a conexão na VPS..."_q);
		const auto generation = _generation;
		const auto weak = QPointer<CloudConnectWindow>(this);
		Post(endpoint() + u"/"_q + _flow,
			{ { u"state"_q, _state }, { u"code"_q, code } },
			[=](Reply reply) {
				if (!weak || weak->_generation != generation) {
					return;
				}
				weak->_code->clear();
				if (!reply.ok) {
					weak->fail(reply.error);
				} else {
					weak->_poll->start();
				}
			});
	}

	void poll() {
		if (_polling || _flow.isEmpty()) {
			return;
		}
		_polling = true;
		const auto generation = _generation;
		const auto weak = QPointer<CloudConnectWindow>(this);
		Get(endpoint() + u"/"_q + _flow, [=](Reply reply) {
			if (!weak || weak->_generation != generation) {
				return;
			}
			weak->_polling = false;
			if (!reply.ok) {
				weak->fail(reply.error);
				return;
			}
			const auto status = reply.json.value(u"status"_q).toString();
			if (status == u"error"_q || status == u"cancelled"_q) {
				weak->fail(reply.json.value(u"error"_q).toString());
			} else if (status == u"connected"_q) {
				const auto name = reply.json.value(u"name"_q).toString() + u":"_q;
				auto message = u"Conectado: %1\nA conta está disponível para os backups na VPS."_q.arg(name);
				const auto email = reply.json.value(u"email"_q).toString();
				if (!email.isEmpty()) {
					message += u"\nConta: "_q + email;
				}
				const auto free = reply.json.value(u"free"_q);
				if (free.isDouble()) {
					message += u"\nEspaço disponível: "_q + FormatBytes(qint64(free.toDouble()));
				}
				weak->fail(message);
				weak->_secret->clear();
				if (weak->_private) {
					weak->_private->clear();
				}
				if (weak->_done) {
					weak->_done(name);
				}
			}
		});
	}

	CloudProvider _provider;
	Fn<void(QString)> _done;
	QString _kind;
	QString _flow;
	QString _state;
	QWidget *_credentials = nullptr;
	QComboBox *_name = nullptr;
	QLineEdit *_client = nullptr;
	QLineEdit *_secret = nullptr;
	QLineEdit *_private = nullptr;
	QLineEdit *_folder = nullptr;
	QLineEdit *_link = nullptr;
	QLineEdit *_code = nullptr;
	QLabel *_qr = nullptr;
	QLabel *_status = nullptr;
	QPushButton *_start = nullptr;
	QPushButton *_open = nullptr;
	QPushButton *_confirm = nullptr;
	QTcpServer *_listener = nullptr;
	QTimer *_poll = nullptr;
	QTimer *_expiry = nullptr;
	int _generation = 0;
	bool _waitingCallback = false;
	bool _polling = false;

};

}

void ConnectCloud(CloudProvider provider, Fn<void(QString)> done) {
	const auto window = new CloudConnectWindow(provider, std::move(done));
	window->show();
	window->raise();
	window->activateWindow();
}

}
