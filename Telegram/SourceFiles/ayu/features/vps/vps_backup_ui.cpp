#include "ayu/features/vps/vps_ui.h"

#include "base/weak_ptr.h"
#include "core/application.h"
#include "styles/style_ayu_styles.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QVBoxLayout>

namespace VgramVps {
namespace {

constexpr auto kSourcesPollInterval = 2000;
QPointer<QWidget> gBackupWindow;

class BackupWindow final : public QWidget {
public:
	explicit BackupWindow(not_null<Window::SessionController*> controller)
	: QWidget(nullptr, Qt::Window)
	, _controller(base::make_weak(controller)) {
		setAttribute(Qt::WA_DeleteOnClose);
		setWindowTitle(u"VGram — Backup para nuvem"_q);
		resize(st::vpsBackupWidth, st::vpsBackupHeight);
		const auto layout = new QVBoxLayout(this);
		const auto intro = new QLabel(u"Selecione grupos e canais da conta conectada à VPS. "
			"A análise calcula o tamanho antes de enviar os arquivos. "
			"O backup continua com o VGram fechado."_q, this);
		intro->setWordWrap(true);
		layout->addWidget(intro);
		_search = new QLineEdit(this);
		_search->setPlaceholderText(u"Pesquisar grupos e canais"_q);
		layout->addWidget(_search);
		const auto select = new QCheckBox(u"Selecionar todos os resultados visíveis"_q, this);
		layout->addWidget(select);
		_sources = new QTableWidget(0, 2, this);
		_sources->setHorizontalHeaderLabels({ u"Selecionar"_q, u"Grupo / canal"_q });
		_sources->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
		_sources->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
		_sources->verticalHeader()->hide();
		_sources->setEditTriggers(QAbstractItemView::NoEditTriggers);
		layout->addWidget(_sources, 1);
		connect(_search, &QLineEdit::textChanged, this, [=](const QString &text) {
			for (auto row = 0; row < _sources->rowCount(); ++row) {
				_sources->setRowHidden(row, !_sources->item(row, 1)->text().contains(text, Qt::CaseInsensitive));
			}
		});
		connect(select, &QCheckBox::toggled, this, [=](bool checked) {
			for (auto row = 0; row < _sources->rowCount(); ++row) {
				if (!_sources->isRowHidden(row)) {
					_sources->item(row, 0)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
				}
			}
		});
		const auto form = new QFormLayout();
		_remote = new QComboBox(this);
		_folder = new QLineEdit(u"Vgram Backups"_q, this);
		_interval = new QSpinBox(this);
		_interval->setRange(0, 8760);
		_interval->setSpecialValueText(u"Uma vez"_q);
		_interval->setSuffix(u" horas"_q);
		form->addRow(u"Armazenamento:"_q, _remote);
		form->addRow(u"Pasta principal:"_q, _folder);
		form->addRow(u"Repetir a cada:"_q, _interval);
		layout->addLayout(form);
		const auto connections = new QHBoxLayout();
		const auto addConnection = [&](const QString &label, CloudProvider provider) {
			const auto button = new QPushButton(label, this);
			connections->addWidget(button);
			connect(button, &QPushButton::clicked, this, [=] {
				const auto weak = QPointer<BackupWindow>(this);
				ConnectCloud(provider, [=](QString name) {
					if (weak) {
						weak->loadDestinations(name);
					}
				});
			});
		};
		addConnection(u"Conectar Google Drive"_q, CloudProvider::GoogleDrive);
		addConnection(u"Conectar Dropbox"_q, CloudProvider::Dropbox);
		addConnection(u"Conectar TeraBox"_q, CloudProvider::TeraBox);
		layout->addLayout(connections);
		_unknown = new QCheckBox(u"Permitir destino que não informa espaço livre"_q, this);
		layout->addWidget(_unknown);
		const auto hint = new QLabel(u"Cada grupo terá sua própria pasta, com arquivos e histórico. "
			"Para incluir comentários de um canal, selecione também o grupo de discussão. "
			"Use os botões acima para conectar seu armazenamento."_q, this);
		hint->setWordWrap(true);
		layout->addWidget(hint);
		_status = new QLabel(u"Carregando grupos e destinos..."_q, this);
		_status->setWordWrap(true);
		layout->addWidget(_status);
		const auto actions = new QHBoxLayout();
		const auto reload = new QPushButton(u"Atualizar listas"_q, this);
		_start = new QPushButton(u"Analisar backup"_q, this);
		_start->setEnabled(false);
		actions->addWidget(reload);
		actions->addStretch();
		actions->addWidget(_start);
		layout->addLayout(actions);
		connect(reload, &QPushButton::clicked, this, [=] { load(true); });
		connect(_start, &QPushButton::clicked, this, [=] { submit(); });
		const auto accountTimer = new QTimer(this);
		connect(accountTimer, &QTimer::timeout, this, [=] {
			if (_account != ActiveAccountId()) {
				load(true);
			}
		});
		accountTimer->start(kSourcesPollInterval);
		load(true);
	}

private:
	void load(bool refresh) {
		auto window = Core::App().activeWindow();
		if (!window) {
			window = Core::App().activePrimaryWindow();
		}
		if (window && window->sessionController()) {
			_controller = base::make_weak(window->sessionController());
		}
		_account = ActiveAccountId();
		const auto account = _account;
		_sources->setRowCount(0);
		++_remoteGeneration;
		setWindowTitle(u"VGram — Backup para nuvem — conta %1"_q.arg(account));
		const auto weak = QPointer<BackupWindow>(this);
		const auto generation = ++_loadGeneration;
		_start->setEnabled(false);
		Get(AccountPath(account, refresh ? u"/backup/sources?refresh=1"_q : u"/backup/sources"_q), [=](Reply reply) {
			if (!weak || weak->_loadGeneration != generation || account != ActiveAccountId()) {
				return;
			}
			if (!reply.ok) {
				weak->_status->setText(reply.error);
				return;
			}
			if (reply.json.value(u"loading"_q).toBool()) {
				QTimer::singleShot(kSourcesPollInterval, weak.data(), [=] {
					if (weak && weak->_loadGeneration == generation) {
						weak->load(false);
					}
				});
				return;
			}
			const auto error = reply.json.value(u"error"_q).toString();
			if (!error.isEmpty()) {
				weak->_status->setText(error);
				return;
			}
			const auto items = reply.json.value(u"sources"_q).toArray();
			weak->_sources->setRowCount(int(items.size()));
			for (auto row = 0; row < items.size(); ++row) {
				const auto source = items[row].toObject();
				const auto check = new QTableWidgetItem();
				check->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
				check->setCheckState(Qt::Unchecked);
				check->setData(Qt::UserRole, source);
				weak->_sources->setItem(row, 0, check);
				weak->_sources->setItem(row, 1, new QTableWidgetItem(source.value(u"title"_q).toString()));
				weak->_sources->setRowHidden(row, !source.value(u"title"_q).toString().contains(weak->_search->text(), Qt::CaseInsensitive));
			}
			weak->_status->setText(u"%1 grupos/canais disponíveis."_q.arg(items.size()));
			weak->loadDestinations();
		});
	}

	void loadDestinations(QString preferred = {}) {
		const auto weak = QPointer<BackupWindow>(this);
		const auto generation = ++_remoteGeneration;
		if (preferred.isEmpty()) {
			preferred = _remote->currentData().toString();
		}
		Get(u"/cloud/remotes"_q, [=](Reply clouds) {
			if (!weak || weak->_remoteGeneration != generation) {
				return;
			}
			if (!clouds.ok) {
				weak->_status->setText(clouds.error);
				return;
			}
			weak->_remote->clear();
			for (const auto &value : clouds.json.value(u"remotes"_q).toArray()) {
				const auto remote = value.toObject();
				const auto name = remote.value(u"name"_q).toString();
				weak->_remote->addItem(name + u" — "_q + remote.value(u"type"_q).toString(), name);
			}
			const auto selected = weak->_remote->findData(preferred);
			if (selected >= 0) {
				weak->_remote->setCurrentIndex(selected);
			}
			weak->_start->setEnabled(weak->_remote->count() > 0 && weak->_sources->rowCount() > 0);
			weak->_status->setText(weak->_remote->count()
				? u"Armazenamento disponível. Selecione os grupos e analise o backup."_q
				: u"Nenhuma nuvem configurada. Use um dos botões Conectar. "_q
					+ clouds.json.value(u"warning"_q).toString());
		});
	}

	void submit() {
		if (_account != ActiveAccountId()) {
			load(true);
			return;
		}
		auto sources = QJsonArray();
		for (auto row = 0; row < _sources->rowCount(); ++row) {
			const auto item = _sources->item(row, 0);
			if (item->checkState() == Qt::Checked) {
				sources.push_back(item->data(Qt::UserRole).toJsonObject());
			}
		}
		if (sources.isEmpty()) {
			_status->setText(u"Selecione pelo menos um grupo ou canal."_q);
			return;
		}
		auto params = QJsonObject();
		params[u"sources"_q] = sources;
		params[u"destination"_q] = _remote->currentData().toString() + _folder->text().trimmed();
		params[u"allow_unknown_quota"_q] = _unknown->isChecked();
		params[u"interval_hours"_q] = _interval->value();
		params[u"auto_start"_q] = false;
		auto body = QJsonObject();
		body[u"type"_q] = u"backup"_q;
		body[u"params"_q] = params;
		_start->setEnabled(false);
		const auto weak = QPointer<BackupWindow>(this);
		Post(AccountPath(_account, u"/jobs"_q), body, [=](Reply reply) {
			if (!weak) {
				return;
			}
			weak->_start->setEnabled(true);
			if (!reply.ok) {
				weak->_status->setText(reply.error);
				return;
			}
			weak->_status->setText(u"Análise adicionada à fila. Em VPS jobs, use Iniciar/Retomar após revisar os tamanhos."_q);
			if (const auto controller = weak->_controller.get()) {
				ShowJobsWindow(controller);
			}
		});
	}

	base::weak_ptr<Window::SessionController> _controller;
	QLineEdit *_search = nullptr;
	QTableWidget *_sources = nullptr;
	QComboBox *_remote = nullptr;
	QLineEdit *_folder = nullptr;
	QSpinBox *_interval = nullptr;
	QCheckBox *_unknown = nullptr;
	QLabel *_status = nullptr;
	QPushButton *_start = nullptr;
	int _loadGeneration = 0;
	int _remoteGeneration = 0;
	QString _account;

};

}

void ShowBackupWindow(not_null<Window::SessionController*> controller) {
	if (!Active()) {
		controller->showToast(u"Configure e ative a VPS nas preferências do VGram."_q);
		return;
	}
	if (!gBackupWindow) {
		gBackupWindow = new BackupWindow(controller);
	}
	gBackupWindow->show();
	gBackupWindow->raise();
	gBackupWindow->activateWindow();
}

}
