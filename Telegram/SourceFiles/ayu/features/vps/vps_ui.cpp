// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/vps/vps_ui.h"

#include "apiwrap.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "base/call_delayed.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "mtproto/sender.h"
#include "core/application.h"
#include "data/data_peer.h"
#include "main/main_session.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"
#include "styles/style_ayu_styles.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QItemSelectionModel>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QSignalBlocker>
#include <QtGui/QCloseEvent>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QComboBox>

namespace VgramVps {
namespace {

constexpr auto kPollIntervalMs = 2000;
constexpr auto kLoginPollIntervalMs = 1500;
constexpr auto kLoginPollAttempts = 60;

rpl::variable<QString> gUrlLabel;
rpl::variable<QString> gTokenLabel;
QPointer<QWidget> gJobsWindow;

[[nodiscard]] QString MaskToken(const QString &token) {
	if (token.isEmpty()) {
		return u"not set"_q;
	} else if (token.size() <= 8) {
		return u"••••"_q;
	}
	return token.left(4) + u"…"_q + token.right(4);
}

void RefreshLabels() {
	const auto &config = Current();
	gUrlLabel = config.url.isEmpty() ? u"not set"_q : config.url;
	gTokenLabel = MaskToken(config.token);
}

[[nodiscard]] Window::SessionController *AnyController() {
	if (const auto window = Core::App().activeWindow()) {
		return window->sessionController();
	} else if (const auto window = Core::App().activePrimaryWindow()) {
		return window->sessionController();
	}
	return nullptr;
}

void ShowTextEditBox(
		not_null<Window::SessionController*> controller,
		const QString &title,
		const QString &placeholder,
		const QString &current,
		Fn<void(QString)> save) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(title));
		const auto field = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(placeholder),
			current));
		box->setFocusCallback([=] { field->setFocus(); });
		const auto submit = [=] {
			save(field->getLastText().trimmed());
			box->closeBox();
		};
		field->submits() | rpl::on_next([=] { submit(); }, field->lifetime());
		box->addButton(rpl::single(u"Save"_q), submit);
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

void ShowPasswordBox(
		not_null<Window::SessionController*> controller,
		Fn<void(QString)> submit) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Cloud password"_q));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Your account has two-step verification. Enter the cloud "
			"password so the VPS worker can finish signing in."_q,
			st::boxLabel));
		const auto wrap = box->addRow(object_ptr<Ui::RpWidget>(box));
		const auto field = Ui::CreateChild<Ui::PasswordInput>(
			wrap,
			st::defaultInputField,
			rpl::single(u"Password"_q));
		wrap->resize(st::boxWidth, field->height());
		wrap->widthValue() | rpl::on_next([=](int width) {
			field->resize(width, field->height());
		}, wrap->lifetime());
		field->show();
		box->setFocusCallback([=] { field->setFocus(); });
		const auto done = [=] {
			const auto value = field->getLastText();
			if (value.isEmpty()) {
				field->showError();
				return;
			}
			box->closeBox();
			submit(value);
		};
		QObject::connect(
			field,
			&Ui::MaskedInputField::submitted,
			box,
			[=](Qt::KeyboardModifiers) { done(); });
		box->addButton(rpl::single(u"Sign in"_q), done);
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

void PollLogin(
		base::weak_ptr<Window::SessionController> weak,
		const QString &account,
		int attempt) {
	Get(AccountPath(account, u"/auth/status"_q), [=](Reply reply) {
		const auto controller = weak.get();
		if (!controller || QString::number(controller->session().userId().bare) != account) {
			return;
		}
		const auto state = reply.json.value(u"state"_q).toString();
		if (!reply.ok) {
			controller->showToast(u"VPS: %1"_q.arg(reply.error));
		} else if (state == u"logged_in"_q) {
			const auto user = reply.json.value(u"user"_q).toObject();
			controller->showToast(u"VPS connected to Telegram as %1."_q
				.arg(user.value(u"name"_q).toString()));
		} else if (state == u"password"_q) {
			ShowPasswordBox(controller, [=](QString password) {
				auto body = QJsonObject();
				body[u"password"_q] = password;
				Post(AccountPath(account, u"/auth/password"_q), body, [=](Reply reply) {
					const auto controller = weak.get();
					if (!controller) {
						return;
					} else if (!reply.ok) {
						controller->showToast(u"VPS: %1"_q.arg(reply.error));
						return;
					}
					const auto user = reply.json.value(u"user"_q).toObject();
					controller->showToast(
						u"VPS connected to Telegram as %1."_q
							.arg(user.value(u"name"_q).toString()));
				});
			});
		} else if (state == u"error"_q) {
			controller->showToast(u"VPS login failed: %1"_q
				.arg(reply.json.value(u"error"_q).toString()));
		} else if (attempt + 1 < kLoginPollAttempts) {
			base::call_delayed(kLoginPollIntervalMs, controller, [=] {
				PollLogin(weak, account, attempt + 1);
			});
		} else {
			controller->showToast(u"VPS login timed out."_q);
		}
	});
}

class JobsWindow final : public QWidget {
public:
	explicit JobsWindow(not_null<Window::SessionController*> controller);

private:
	void refresh();
	void apply(const QJsonArray &jobs);
	[[nodiscard]] QString selectedId() const;
	void act(const QString &action);
	void showLog();
	void closeEvent(QCloseEvent *e) override;

	base::weak_ptr<Window::SessionController> _controller;
	QLabel *_status = nullptr;
	QLabel *_summary = nullptr;
	QComboBox *_scope = nullptr;
	QComboBox *_kind = nullptr;
	QComboBox *_state = nullptr;
	QJsonArray _jobs;
	QTableWidget *_table = nullptr;
	QTimer *_timer = nullptr;
	QString _lastSelected;
	bool _requestInFlight = false;

};

JobsWindow::JobsWindow(not_null<Window::SessionController*> controller)
: QWidget(nullptr, Qt::Window | Qt::WindowMinimizeButtonHint
	| Qt::WindowCloseButtonHint)
, _controller(base::make_weak(controller)) {
	setWindowTitle(u"Vgram VPS jobs"_q);
	resize(st::vpsJobsWidth, st::vpsJobsHeight);
	setAttribute(Qt::WA_DeleteOnClose);
	setStyleSheet(u"background: #1e1e2e; color: #e0e0e0;"_q);

	const auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(12, 12, 12, 12);
	layout->setSpacing(8);

	_status = new QLabel(u"Connecting..."_q, this);
	_status->setStyleSheet(u"color: #999; font-size: 11px;"_q);
	layout->addWidget(_status);
	const auto filters = new QHBoxLayout();
	_scope = new QComboBox(this);
	_scope->addItem(u"Todas as contas — global"_q, QString());
	_scope->addItem(u"Conta ativa no VGram"_q, u"current"_q);
	_kind = new QComboBox(this);
	_kind->addItem(u"Todos os trabalhos"_q, QString());
	_kind->addItem(u"Backups"_q, u"backup"_q);
	_kind->addItem(u"Clonagens"_q, u"clone"_q);
	_kind->addItem(u"Encaminhamentos"_q, u"forward"_q);
	_state = new QComboBox(this);
	_state->addItem(u"Todos os estados"_q, QString());
	for (const auto &state : { u"running"_q, u"queued"_q, u"paused"_q,
			u"waiting_account"_q, u"awaiting_start"_q, u"scheduled"_q,
			u"waiting_space"_q, u"waiting_quota"_q, u"waiting_auth"_q,
			u"waiting_retry"_q, u"waiting_review"_q, u"done"_q,
			u"partial"_q, u"failed"_q, u"cancelled"_q }) {
		_state->addItem(state, state);
	}
	for (const auto combo : { _scope, _kind, _state }) {
		filters->addWidget(combo);
		connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [=] {
			apply(_jobs);
		});
	}
	layout->addLayout(filters);
	_summary = new QLabel(this);
	_summary->setWordWrap(true);
	layout->addWidget(_summary);

	_table = new QTableWidget(0, 5, this);
	_table->setHorizontalHeaderLabels({
		u"Job"_q, u"Target"_q, u"State / progress"_q, u"Started"_q, u"Conta Telegram"_q });
	_table->horizontalHeader()->setSectionResizeMode(
		2,
		QHeaderView::Stretch);
	_table->horizontalHeader()->setSectionResizeMode(
		0,
		QHeaderView::ResizeToContents);
	_table->horizontalHeader()->setSectionResizeMode(
		1,
		QHeaderView::ResizeToContents);
	_table->horizontalHeader()->setSectionResizeMode(
		3,
		QHeaderView::ResizeToContents);
	_table->verticalHeader()->hide();
	_table->setSelectionBehavior(QAbstractItemView::SelectRows);
	_table->setSelectionMode(QAbstractItemView::SingleSelection);
	_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	_table->setWordWrap(true);
	_table->setStyleSheet(
		u"QTableWidget { background: #2b2b2b; gridline-color: #444; "
		"selection-background-color: #3a4a6a; } "
		"QHeaderView::section { background: #33334a; color: #e0e0e0; "
		"padding: 4px; border: 0px; }"_q);
	layout->addWidget(_table, 1);

	const auto buttons = new QHBoxLayout();
	const auto style = u"QPushButton { background: #3a3a4a; color: #e0e0e0; "
		"border: 1px solid #555; border-radius: 4px; padding: 5px 12px; } "
		"QPushButton:hover { background: #4a4a5a; }"_q;
	const auto add = [&](const QString &text, Fn<void()> handler) {
		const auto button = new QPushButton(text, this);
		button->setStyleSheet(style);
		connect(button, &QPushButton::clicked, this, std::move(handler));
		buttons->addWidget(button);
		return button;
	};
	add(u"Pause"_q, [=] { act(u"pause"_q); });
	add(u"Iniciar/Retomar"_q, [=] { act(u"resume"_q); });
	add(u"Reanalisar"_q, [=] { act(u"reanalyze"_q); });
	add(u"Backup para nuvem"_q, [=] {
		if (const auto controller = AnyController()) {
			ShowBackupWindow(controller);
		}
	});
	add(u"Cancel"_q, [=] { act(u"cancel"_q); });
	add(u"Delete"_q, [=] { act(u"delete"_q); });
	add(u"Log"_q, [=] { showLog(); });
	buttons->addStretch();
	add(u"Limpar concluídos (global)"_q, [=] { act(u"clear"_q); });
	add(u"Refresh"_q, [=] { refresh(); });
	layout->addLayout(buttons);
	const auto accounts = new QHBoxLayout();
	const auto connectAccount = new QPushButton(u"Conectar conta ativa do VGram"_q, this);
	const auto disconnectAccount = new QPushButton(u"Desconectar conta selecionada"_q, this);
	accounts->addWidget(connectAccount);
	accounts->addWidget(disconnectAccount);
	accounts->addStretch();
	layout->addLayout(accounts);
	connect(connectAccount, &QPushButton::clicked, this, [=] {
		if (const auto controller = AnyController()) {
			ConnectAccount(controller);
		}
	});
	connect(disconnectAccount, &QPushButton::clicked, this, [=] {
		auto account = _scope->currentData().toString();
		if (account == u"current"_q) {
			account = ActiveAccountId();
		}
		if (account.isEmpty()) {
			_status->setText(u"Selecione uma conta no filtro antes de desconectar."_q);
			return;
		}
		if (QMessageBox::question(this, u"Desconectar da VPS"_q,
			u"Desconectar a conta %1 da VPS? Seus trabalhos aguardarão uma nova conexão."_q.arg(account)) != QMessageBox::Yes) {
			return;
		}
		const auto weak = QPointer<JobsWindow>(this);
		Post(AccountPath(account, u"/auth/logout"_q), QJsonObject(), [=](Reply reply) {
			if (weak) {
				weak->_status->setText(reply.ok ? u"Conta desconectada da VPS."_q : reply.error);
			}
		});
	});

	_timer = new QTimer(this);
	connect(_timer, &QTimer::timeout, this, [=] { refresh(); });
	_timer->start(kPollIntervalMs);
	refresh();
}

void JobsWindow::closeEvent(QCloseEvent *e) {
	_timer->stop();
	QWidget::closeEvent(e);
}

QString JobsWindow::selectedId() const {
	const auto row = _table->currentRow();
	if (row < 0) {
		return QString();
	}
	const auto item = _table->item(row, 0);
	return item ? item->data(Qt::UserRole).toString() : QString();
}

void JobsWindow::refresh() {
	if (_requestInFlight) {
		return;
	}
	_requestInFlight = true;
	const auto weak = QPointer<JobsWindow>(this);
	Get(u"/jobs"_q, [=](Reply reply) {
		if (!weak) {
			return;
		}
		weak->_requestInFlight = false;
		if (!reply.ok) {
			weak->_status->setText(u"Error: %1"_q.arg(reply.error));
			return;
		}
		weak->_jobs = reply.json.value(u"jobs"_q).toArray();
		weak->apply(weak->_jobs);
		Get(u"/accounts"_q, [=](Reply reply) {
			if (!weak || !reply.ok) {
				return;
			}
			const auto blocker = QSignalBlocker(weak->_scope);
			const auto selected = weak->_scope->currentData();
			while (weak->_scope->count() > 2) {
				weak->_scope->removeItem(2);
			}
			for (const auto &value : reply.json.value(u"accounts"_q).toArray()) {
				const auto account = value.toObject();
				const auto id = account.value(u"account_id"_q).toString();
				const auto name = account.value(u"user"_q).toObject().value(u"name"_q).toString();
				weak->_scope->addItem(u"%1 (%2) — %3"_q.arg(name, id,
					account.value(u"state"_q).toString()), id);
			}
			const auto index = weak->_scope->findData(selected);
			weak->_scope->setCurrentIndex(index >= 0 ? index : 0);
		});
	});
}

void JobsWindow::apply(const QJsonArray &jobs) {
	if (!_table) {
		return;
	}
	_lastSelected = selectedId().isEmpty() ? _lastSelected : selectedId();
	_table->selectionModel()->clear();
	_table->setRowCount(int(jobs.size()));
	auto active = 0;
	auto row = 0;
	auto selectRow = -1;
	auto bytesDone = qint64(0);
	auto bytesTotal = qint64(0);
	auto speed = qint64(0);
	auto messagesDone = qint64(0);
	auto messagesTotal = qint64(0);
	auto unknown = 0;
	const auto scope = _scope->currentData().toString();
	const auto account = (scope == u"current"_q) ? ActiveAccountId() : scope;
	const auto kind = _kind->currentData().toString();
	const auto stateFilter = _state->currentData().toString();
	for (const auto &value : jobs) {
		const auto job = value.toObject();
		const auto id = job.value(u"id"_q).toString();
		const auto type = job.value(u"type"_q).toString();
		const auto state = job.value(u"state"_q).toString();
		const auto owner = job.value(u"account_id"_q).toString();
		if ((!scope.isEmpty() && owner != account)
			|| (!kind.isEmpty() && kind != type)
			|| (!stateFilter.isEmpty() && stateFilter != state)) {
			continue;
		}
		const auto progress = job.value(u"progress"_q).toObject();
		if (type == u"backup"_q) {
			bytesDone += qint64(progress.value(u"bytes_done"_q).toDouble());
			bytesTotal += qint64(progress.value(u"bytes_total"_q).toDouble());
			if (!job.value(u"checkpoint"_q).toObject().value(u"scanned"_q).toBool()) {
				++unknown;
			}
		} else {
			messagesDone += qint64(progress.value(u"messages_done"_q).toDouble());
			messagesTotal += qint64(progress.value(u"messages_total"_q).toDouble());
		}
		if (state == u"running"_q && !progress.value(u"file_name"_q).toString().isEmpty()
			&& QDateTime::currentSecsSinceEpoch() - progress.value(u"file_updated"_q).toDouble() < 5) {
			speed += qint64(progress.value(u"file_speed"_q).toDouble());
		}
		const auto params = job.value(u"params"_q).toObject();
		if (state != u"done"_q && state != u"partial"_q && state != u"failed"_q && state != u"cancelled"_q) {
			++active;
		}
		auto target = params.value(u"source"_q).toObject()
			.value(u"title"_q).toString();
		if (type == u"forward"_q) {
			target += u" → "_q + params.value(u"dest"_q).toObject()
				.value(u"title"_q).toString();
			target += u" (%1 msgs)"_q.arg(
				params.value(u"message_ids"_q).toArray().size());
		}
		if (type == u"backup"_q) {
			target = u"%1 grupos → %2"_q
				.arg(params.value(u"sources"_q).toArray().size())
				.arg(params.value(u"destination"_q).toString());
		}
		const auto translate = params.value(u"translate_to"_q).toString();
		if (!translate.isEmpty()) {
			target += u" [→ %1]"_q.arg(translate);
		}
		const auto started = qint64(job.value(u"started"_q).toDouble());
		const auto startedText = started
			? QDateTime::fromSecsSinceEpoch(started).toString(u"dd/MM HH:mm"_q)
			: QString();

		const auto first = new QTableWidgetItem(type + u"\n"_q + id);
		first->setData(Qt::UserRole, id);
		_table->setItem(row, 0, first);
		_table->setItem(row, 1, new QTableWidgetItem(target));
		_table->setItem(row, 2, new QTableWidgetItem(DescribeJob(job)));
		_table->setItem(row, 3, new QTableWidgetItem(startedText));
		_table->setItem(row, 4, new QTableWidgetItem(
			job.value(u"account_name"_q).toString() + u"\n"_q + owner));
		if (id == _lastSelected) {
			selectRow = row;
		}
		++row;
	}
	_table->setRowCount(row);
	_table->resizeRowsToContents();
	_summary->setText(u"Backups verificados: %1 / %2 • %3 análise(s) pendente(s)\n"
		"Clonagens/encaminhamentos: %4 / %5 mensagens • Transferência atual: %6/s"_q
		.arg(FormatBytes(bytesDone), FormatBytes(bytesTotal)).arg(unknown)
		.arg(messagesDone).arg(messagesTotal).arg(FormatBytes(speed)));
	if (selectRow >= 0) {
		_table->setCurrentCell(selectRow, 0);
		_table->selectRow(selectRow);
	}
	_status->setText(u"%1 job(s), %2 active — updated %3"_q
		.arg(row)
		.arg(active)
		.arg(QDateTime::currentDateTime().toString(u"HH:mm:ss"_q)));
}

void JobsWindow::act(const QString &action) {
	const auto weak = QPointer<JobsWindow>(this);
	const auto done = [=](Reply reply) {
		if (!weak) {
			return;
		} else if (!reply.ok) {
			weak->_status->setText(u"Error: %1"_q.arg(reply.error));
			return;
		}
		weak->refresh();
	};
	if (action == u"clear"_q) {
		Post(u"/jobs/clear"_q, QJsonObject(), done);
		return;
	}
	const auto id = selectedId();
	if (id.isEmpty()) {
		_status->setText(u"Select a job first."_q);
		return;
	}
	if (action == u"delete"_q) {
		Delete(u"/jobs/"_q + id, done);
	} else if (action == u"resume"_q) {
		Get(u"/jobs/"_q + id, [=](Reply reply) {
			if (!weak || !reply.ok) {
				done(std::move(reply));
				return;
			}
			auto body = QJsonObject();
			if (reply.json.value(u"type"_q).toString() == u"backup"_q
				&& reply.json.value(u"checkpoint"_q).toObject().value(u"scanned"_q).toBool()) {
				const auto progress = reply.json.value(u"progress"_q).toObject();
				const auto result = reply.json.value(u"result"_q).toObject();
				auto summary = QString();
				const auto groups = result.value(u"groups"_q).toArray();
				for (auto index = 0; index < groups.size() && index < 20; ++index) {
					const auto group = groups[index].toObject();
					summary += u"%1: %2 arquivos, %3\n"_q
						.arg(group.value(u"title"_q).toString())
						.arg(group.value(u"files"_q).toInt())
						.arg(FormatBytes(qint64(group.value(u"bytes"_q).toDouble())));
				}
				if (groups.size() > 20) {
					summary += u"Mais %1 grupos/canais. Lista completa em Log.\n"_q.arg(groups.size() - 20);
				}
				summary += u"\nEspaço necessário, incluindo margem: %1\n"_q
					.arg(FormatBytes(qint64(progress.value(u"bytes_required"_q).toDouble())));
				const auto free = progress.value(u"cloud_free"_q);
				summary += free.isDouble()
					? u"Disponível: %1\n"_q.arg(FormatBytes(qint64(free.toDouble())))
					: u"O destino não informou o espaço livre.\n"_q;
				summary += u"\nIniciar ou retomar o backup?"_q;
				if (QMessageBox::question(weak.data(), u"Backup para nuvem"_q, summary) != QMessageBox::Yes) {
					return;
				}
				if (!weak) {
					return;
				}
				if (reply.json.value(u"state"_q).toString() == u"waiting_quota"_q) {
					body[u"allow_unknown_quota"_q] = true;
				}
			}
			Post(u"/jobs/%1/resume"_q.arg(id), body, done);
		});
	} else {
		Post(u"/jobs/%1/%2"_q.arg(id, action), QJsonObject(), done);
	}
}

void JobsWindow::showLog() {
	const auto id = selectedId();
	if (id.isEmpty()) {
		_status->setText(u"Select a job first."_q);
		return;
	}
	Get(u"/jobs/"_q + id, [=](Reply reply) {
		if (!reply.ok) {
			return;
		}
		const auto window = new QWidget(
			nullptr,
			Qt::Window | Qt::WindowCloseButtonHint);
		window->setAttribute(Qt::WA_DeleteOnClose);
		window->setWindowTitle(u"Job %1 log"_q.arg(id));
		window->resize(720, 480);
		window->setStyleSheet(u"background: #1e1e2e; color: #e0e0e0;"_q);
		const auto layout = new QVBoxLayout(window);
		const auto edit = new QPlainTextEdit(window);
		edit->setReadOnly(true);
		edit->setStyleSheet(u"background: #2b2b2b; color: #e0e0e0;"_q);
		auto lines = QStringList();
		for (const auto &line : reply.json.value(u"log"_q).toArray()) {
			lines.push_back(line.toString());
		}
		if (reply.json.value(u"type"_q).toString() == u"backup"_q) {
			lines.prepend(DescribeJob(reply.json));
			for (const auto &value : reply.json.value(u"result"_q).toObject().value(u"groups"_q).toArray()) {
				const auto group = value.toObject();
				lines.push_back(u"%1 — %2 arquivos — %3"_q
					.arg(group.value(u"title"_q).toString())
					.arg(group.value(u"files"_q).toInt())
					.arg(FormatBytes(qint64(group.value(u"bytes"_q).toDouble()))));
			}
		}
		edit->setPlainText(lines.join(u'\n'));
		layout->addWidget(edit);
		window->show();
		edit->verticalScrollBar()->setValue(
			edit->verticalScrollBar()->maximum());
	});
}

} // namespace

void BuildSettingsSection(
		Settings::Builder::SectionBuilder &builder,
		Settings::AyuBuilder::AyuSectionBuilder &ayu) {
	const auto controller = builder.controller();
	RefreshLabels();

	builder.addSkip();
	builder.addSubsectionTitle(rpl::single(u"Vgram VPS worker"_q));
	ayu.addToggle({
		.id = u"vgram/vpsEnabled"_q,
		.title = rpl::single(
			u"Use VPS for cloning and restricted forwards"_q),
		.getter = [] { return Current().enabled; },
		.setter = [=](bool value) {
			Current().enabled = value;
			Save();
			if (value && !Active()) {
				controller->showToast(
					u"Set the VPS URL and token below."_q);
			}
		},
		.icon = { &st::menuIconLink },
	});
	builder.addButton({
		.id = u"vgram/vpsUrl"_q,
		.title = rpl::single(u"Server URL"_q),
		.icon = { &st::menuIconLink },
		.label = gUrlLabel.value(),
		.onClick = [=] {
			ShowTextEditBox(
				controller,
				u"VPS server URL"_q,
				u"https://host:8443"_q,
				Current().url,
				[=](QString value) {
					Current().url = value;
					Save();
					RefreshLabels();
				});
		},
	});
	builder.addButton({
		.id = u"vgram/vpsToken"_q,
		.title = rpl::single(u"Access token"_q),
		.icon = { &st::menuIconLock },
		.label = gTokenLabel.value(),
		.onClick = [=] {
			ShowTextEditBox(
				controller,
				u"VPS access token"_q,
				u"Token from data/token on the VPS"_q,
				Current().token,
				[=](QString value) {
					Current().token = value;
					Save();
					RefreshLabels();
				});
		},
	});
	builder.addButton({
		.id = u"vgram/vpsTest"_q,
		.title = rpl::single(u"Test connection"_q),
		.icon = { &st::menuIconRestore },
		.onClick = [=] {
			Get(u"/health"_q, [=](Reply reply) {
				if (!reply.ok) {
					controller->showToast(u"VPS: %1"_q.arg(reply.error));
					return;
				}
				const auto auth = reply.json.value(u"auth"_q).toObject();
				const auto state = auth.value(u"state"_q).toString();
				const auto user = auth.value(u"user"_q).toObject()
					.value(u"name"_q).toString();
				const auto jobs = reply.json.value(u"jobs"_q).toObject();
				controller->showToast(u"VPS worker %1 — Telegram: %2%3 "
					"— %4 active job(s)"_q
					.arg(reply.json.value(u"version"_q).toString())
					.arg(state)
					.arg(user.isEmpty() ? QString() : u" (%1)"_q.arg(user))
					.arg(jobs.value(u"active"_q).toInt()));
				Get(u"/jobs"_q, [=](Reply reply) {
					if (!reply.ok) {
						controller->showToast(
							u"Token rejected: %1"_q.arg(reply.error));
					}
				});
			});
		},
	});
	builder.addButton({
		.id = u"vgram/vpsConnect"_q,
		.title = rpl::single(u"Connect this Telegram account"_q),
		.icon = { &st::menuIconInvite },
		.onClick = [=] { ConnectAccount(controller); },
	});
	builder.addButton({
		.id = u"vgram/vpsJobs"_q,
		.title = rpl::single(u"VPS jobs..."_q),
		.icon = { &st::menuIconExport },
		.onClick = [=] { ShowJobsWindow(controller); },
	});
	builder.addButton({
		.id = u"vgram/cloudBackup"_q,
		.title = rpl::single(u"Backup de grupos/canais para nuvem..."_q),
		.icon = { &st::menuIconExport },
		.onClick = [=] { ShowBackupWindow(controller); },
	});
	const auto addCloud = [&](const QString &id, const QString &title, CloudProvider provider) {
		builder.addButton({
			.id = id,
			.title = rpl::single(title),
			.icon = { &st::menuIconExport },
			.onClick = [=] { ConnectCloud(provider); },
		});
	};
	addCloud(u"vgram/connectGoogle"_q, u"Conectar Google Drive"_q, CloudProvider::GoogleDrive);
	addCloud(u"vgram/connectDropbox"_q, u"Conectar Dropbox"_q, CloudProvider::Dropbox);
	addCloud(u"vgram/connectTeraBox"_q, u"Conectar TeraBox"_q, CloudProvider::TeraBox);
	builder.addDividerText(rpl::single(
		u"With the VPS enabled, \"Duplicate group\" and forwards from "
		"protected chats run on the server: nothing is downloaded to this "
		"computer and jobs keep running after Vgram is closed. "
		"\"Connect this Telegram account\" signs the worker in through "
		"the QR-login flow, without typing your phone number."_q));
}

void ShowJobsWindow(not_null<Window::SessionController*> controller) {
	if (!Active()) {
		controller->showToast(u"Enable the VPS worker in Vgram "
			"Preferences > Other first."_q);
		return;
	}
	if (gJobsWindow) {
		gJobsWindow->show();
		gJobsWindow->raise();
		gJobsWindow->activateWindow();
		return;
	}
	const auto window = new JobsWindow(controller);
	gJobsWindow = window;
	window->show();
}

void ConnectAccount(not_null<Window::SessionController*> controller) {
	if (Current().url.isEmpty() || Current().token.isEmpty()) {
		controller->showToast(u"Set the VPS URL and token first."_q);
		return;
	}
	const auto weak = base::make_weak(controller);
	const auto session = &controller->session();
	const auto account = QString::number(session->userId().bare);
	Post(AccountPath(account, u"/auth/qr"_q), QJsonObject(), [=](Reply reply) {
		const auto controller = weak.get();
		if (!controller) {
			return;
		} else if (!reply.ok) {
			controller->showToast(u"VPS: %1"_q.arg(reply.error));
			return;
		}
		if (QString::number(controller->session().userId().bare) != account) {
			return;
		}
		const auto state = reply.json.value(u"state"_q).toString();
		if (state == u"logged_in"_q) {
			const auto user = reply.json.value(u"user"_q).toObject();
			controller->showToast(u"VPS is already connected as %1."_q
				.arg(user.value(u"name"_q).toString()));
			return;
		}
		if (state == u"password"_q) {
			PollLogin(weak, account, 0);
			return;
		}
		const auto token = QByteArray::fromBase64(
			reply.json.value(u"token"_q).toString().toLatin1());
		if (token.isEmpty()) {
			controller->showToast(u"VPS returned no login token."_q);
			return;
		}
		controller->session().api().request(MTPauth_AcceptLoginToken(
			MTP_bytes(token)
		)).done([=](const MTPAuthorization &) {
			if (const auto controller = weak.get()) {
				controller->showToast(
					u"Login accepted, waiting for the VPS..."_q);
			}
			PollLogin(weak, account, 0);
		}).fail([=](const MTP::Error &error) {
			if (const auto controller = weak.get()) {
				controller->showToast(u"Telegram refused the login: %1"_q
					.arg(error.type()));
			}
		}).send();
	});
}

void StartClone(
		not_null<Window::SessionController*> controller,
		const CloneRequest &request) {
	const auto weak = base::make_weak(controller);
	const auto title = request.source->name();
	SubmitClone(request, [=](Reply reply) {
		const auto controller = weak.get();
		if (!controller) {
			return;
		} else if (!reply.ok) {
			controller->showToast(u"VPS refused the clone: %1"_q
				.arg(reply.error));
			return;
		}
		controller->showToast(u"Clone of \"%1\" queued on the VPS."_q
			.arg(title));
		if (Current().autoOpenJobs) {
			ShowJobsWindow(controller);
		}
	});
}

void StartForward(
		not_null<Main::Session*> session,
		const ForwardRequest &request) {
	crl::on_main(session, [=] {
		SubmitForward(QString::number(session->userId().bare), request, [=](Reply reply) {
			const auto controller = AnyController();
			if (!controller) {
				return;
			} else if (!reply.ok) {
				controller->showToast(u"VPS refused the forward: %1"_q
					.arg(reply.error));
				return;
			}
			controller->showToast(u"Forward of %1 message(s) queued on the "
				"VPS."_q.arg(request.ids.size()));
			if (Current().autoOpenJobs) {
				ShowJobsWindow(controller);
			}
		});
	});
}

} // namespace VgramVps
