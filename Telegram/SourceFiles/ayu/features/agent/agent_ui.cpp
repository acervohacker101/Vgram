// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/agent/agent_ui.h"

#include "ayu/ayu_settings.h"
#include "ayu/features/agent/agent_config.h"
#include "ayu/features/agent/mcp_server.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"

#include <QtCore/QPointer>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QVBoxLayout>

namespace VgramAgent {
namespace {

constexpr auto kChannelBase = int64(1000000000000);

const auto kStyle = QStringLiteral(
	"QWidget { background: #1f1f24; color: #e0e0e0; font-size: 13px; }"
	"QGroupBox { border: 1px solid #3a3a4a; border-radius: 6px; "
	"margin-top: 14px; padding: 10px 8px 8px 8px; font-weight: bold; }"
	"QGroupBox::title { subcontrol-origin: margin; left: 10px; "
	"padding: 0 4px; }"
	"QLineEdit, QPlainTextEdit, QSpinBox, QComboBox, QListWidget { "
	"background: #2b2b33; border: 1px solid #44445a; border-radius: 4px; "
	"padding: 4px; selection-background-color: #3d6fa5; }"
	"QListWidget::item { padding: 3px; }"
	"QPushButton { background: #3a3a4a; border: 1px solid #55556a; "
	"border-radius: 4px; padding: 5px 12px; }"
	"QPushButton:hover { background: #4a4a5a; }"
	"QPushButton:checked { background: #3d6fa5; }"
	"QPushButton#primary { background: #2f7d4f; }"
	"QPushButton#primary:hover { background: #3a9460; }"
	"QLabel#hint { color: #9a9ab0; }"
	"QLabel#status { color: #8fd18f; }"
	"QLabel#code { background: #15151a; border: 1px solid #333; "
	"border-radius: 4px; padding: 6px; font-family: Consolas, monospace; "
	"font-size: 12px; }");

[[nodiscard]] DialogId ToDialog(PeerId id) {
	if (peerIsChannel(id)) {
		return -kChannelBase - int64(peerToChannel(id).bare);
	} else if (peerIsChat(id)) {
		return -int64(peerToChat(id).bare);
	}
	return int64(peerToUser(id).bare);
}

[[nodiscard]] QString KindText(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->isBroadcast()
			? u"channel"_q
			: channel->isForum()
			? u"forum"_q
			: u"group"_q;
	}
	return u"group"_q;
}

[[nodiscard]] bool Joined(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->amIn();
	} else if (const auto chat = peer->asChat()) {
		return chat->amIn();
	}
	return false;
}

struct ChatRow {
	not_null<PeerData*> peer;
	DialogId id;
	QString title;
	QString kind;
	int unread = 0;
};

[[nodiscard]] std::vector<ChatRow> CollectChats(
		not_null<Main::Session*> session) {
	auto result = std::vector<ChatRow>();
	const auto add = [&](not_null<PeerData*> peer) {
		if (!Joined(peer)) {
			return;
		}
		result.push_back(ChatRow{
			.peer = peer,
			.id = ToDialog(peer->id),
			.title = peer->name(),
			.kind = KindText(peer),
			.unread = session->data().history(peer)->unreadCount(),
		});
	};
	session->data().enumerateGroups(add);
	session->data().enumerateBroadcasts([&](not_null<ChannelData*> channel) {
		add(channel);
	});
	ranges::sort(result, [](const ChatRow &a, const ChatRow &b) {
		return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
	});
	return result;
}

class AgentWindow final : public QWidget {
public:
	AgentWindow(not_null<Window::SessionController*> controller);

private:
	void buildConnection(QVBoxLayout *layout);
	void buildSources(QVBoxLayout *layout);
	void buildDestination(QVBoxLayout *layout);
	void buildOptions(QVBoxLayout *layout);
	void buildButtons(QVBoxLayout *layout);

	void refreshStatus();
	void refreshCommands();
	void refreshCounter();
	void applySearch();
	void toggleFolder(not_null<const Data::ChatFilter*> filter);
	void save();

	[[nodiscard]] QString claudeCommand() const;
	[[nodiscard]] QString codexCommand() const;
	[[nodiscard]] QString mcpJson() const;

	const not_null<Window::SessionController*> _controller;
	const not_null<Main::Session*> _session;
	const uint64 _userId;
	std::vector<ChatRow> _chats;
	Config _config;

	QCheckBox *_enabled = nullptr;
	QSpinBox *_port = nullptr;
	QLineEdit *_token = nullptr;
	QLabel *_status = nullptr;
	QLabel *_claude = nullptr;
	QLabel *_codex = nullptr;

	QLineEdit *_search = nullptr;
	QListWidget *_sources = nullptr;
	QLabel *_counter = nullptr;

	QComboBox *_destination = nullptr;
	QListWidget *_clones = nullptr;

	QLineEdit *_language = nullptr;
	QComboBox *_mode = nullptr;
	QPlainTextEdit *_instructions = nullptr;
	QLabel *_saved = nullptr;

	rpl::lifetime _lifetime;

};

AgentWindow::AgentWindow(not_null<Window::SessionController*> controller)
: QWidget(nullptr, Qt::Window | Qt::WindowMinimizeButtonHint
	| Qt::WindowCloseButtonHint | Qt::WindowMaximizeButtonHint)
, _controller(controller)
, _session(&controller->session())
, _userId(peerToUser(_session->user()->id).bare)
, _chats(CollectChats(_session))
, _config(Load(_userId)) {
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(u"Vgram AI agent"_q);
	setStyleSheet(kStyle);
	resize(760, 860);

	const auto outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	const auto scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	const auto inner = new QWidget(scroll);
	const auto layout = new QVBoxLayout(inner);
	layout->setSpacing(10);
	scroll->setWidget(inner);
	outer->addWidget(scroll);

	const auto intro = new QLabel(
		u"Connect Claude Code, Codex CLI or any MCP client to this account, "
		"choose which groups and channels the agent mines and where it "
		"publishes. The agent remembers how far it read in every source "
		"(mark_mined), so nothing is posted twice."_q,
		inner);
	intro->setWordWrap(true);
	intro->setObjectName(u"hint"_q);
	layout->addWidget(intro);

	buildConnection(layout);
	buildSources(layout);
	buildDestination(layout);
	buildOptions(layout);
	buildButtons(layout);
	layout->addStretch();

	VgramMcp::Server::Instance().status(
	) | rpl::on_next([=](const QString &) {
		refreshStatus();
	}, _lifetime);
	refreshStatus();
	refreshCommands();
	refreshCounter();
}

void AgentWindow::buildConnection(QVBoxLayout *layout) {
	const auto &settings = AyuSettings::getInstance();
	const auto group = new QGroupBox(u"1. Connection (MCP server)"_q, this);
	const auto box = new QVBoxLayout(group);

	const auto row = new QHBoxLayout();
	_enabled = new QCheckBox(u"Enable the local MCP server"_q, group);
	_enabled->setChecked(settings.mcpEnabled());
	row->addWidget(_enabled);
	row->addStretch();
	row->addWidget(new QLabel(u"Port:"_q, group));
	_port = new QSpinBox(group);
	_port->setRange(1024, 65535);
	_port->setValue(settings.mcpPort());
	row->addWidget(_port);
	box->addLayout(row);

	const auto tokenRow = new QHBoxLayout();
	tokenRow->addWidget(new QLabel(u"Token:"_q, group));
	_token = new QLineEdit(group);
	_token->setReadOnly(true);
	_token->setText(settings.mcpToken().isEmpty()
		? VgramMcp::GenerateToken()
		: settings.mcpToken());
	if (settings.mcpToken().isEmpty()) {
		AyuSettings::getInstance().setMcpToken(_token->text());
	}
	tokenRow->addWidget(_token, 1);
	const auto copyToken = new QPushButton(u"Copy"_q, group);
	connect(copyToken, &QPushButton::clicked, this, [=] {
		QGuiApplication::clipboard()->setText(_token->text());
	});
	tokenRow->addWidget(copyToken);
	const auto regenerate = new QPushButton(u"Regenerate"_q, group);
	connect(regenerate, &QPushButton::clicked, this, [=] {
		_token->setText(VgramMcp::GenerateToken());
		AyuSettings::getInstance().setMcpToken(_token->text());
		VgramMcp::Server::Instance().applySettings();
		refreshCommands();
	});
	tokenRow->addWidget(regenerate);
	box->addLayout(tokenRow);

	_status = new QLabel(group);
	_status->setObjectName(u"status"_q);
	box->addWidget(_status);

	const auto applyRow = new QHBoxLayout();
	const auto apply = new QPushButton(u"Apply connection settings"_q, group);
	connect(apply, &QPushButton::clicked, this, [=] {
		auto &settings = AyuSettings::getInstance();
		settings.setMcpPort(_port->value());
		settings.setMcpEnabled(_enabled->isChecked());
		VgramMcp::Server::Instance().applySettings();
		refreshStatus();
		refreshCommands();
	});
	applyRow->addWidget(apply);
	applyRow->addStretch();
	box->addLayout(applyRow);

	const auto hint = new QLabel(
		u"Run one of these once in a terminal (the token is included). "
		"Only this computer can connect: the server listens on 127.0.0.1."_q,
		group);
	hint->setWordWrap(true);
	hint->setObjectName(u"hint"_q);
	box->addWidget(hint);

	const auto addCommand = [&](const QString &title, QLabel *&label, Fn<QString()> text) {
		const auto head = new QHBoxLayout();
		head->addWidget(new QLabel(title, group));
		head->addStretch();
		const auto copy = new QPushButton(u"Copy"_q, group);
		connect(copy, &QPushButton::clicked, this, [=] {
			QGuiApplication::clipboard()->setText(text());
		});
		head->addWidget(copy);
		box->addLayout(head);
		label = new QLabel(group);
		label->setObjectName(u"code"_q);
		label->setWordWrap(true);
		label->setTextInteractionFlags(Qt::TextSelectableByMouse);
		box->addWidget(label);
	};
	addCommand(u"Claude Code:"_q, _claude, [=] { return claudeCommand(); });
	addCommand(u"Codex CLI:"_q, _codex, [=] { return codexCommand(); });

	const auto jsonRow = new QHBoxLayout();
	const auto copyJson = new QPushButton(
		u"Copy .mcp.json entry (Claude Desktop / other clients)"_q,
		group);
	connect(copyJson, &QPushButton::clicked, this, [=] {
		QGuiApplication::clipboard()->setText(mcpJson());
	});
	jsonRow->addWidget(copyJson);
	jsonRow->addStretch();
	box->addLayout(jsonRow);

	layout->addWidget(group);
}

void AgentWindow::buildSources(QVBoxLayout *layout) {
	const auto group = new QGroupBox(
		u"2. Sources: groups and channels the agent mines"_q,
		this);
	const auto box = new QVBoxLayout(group);

	const auto hint = new QLabel(
		u"Tick the chats to mine. Click a folder to tick every chat in it "
		"(click again to untick). The agent only reads what is newer than "
		"its cursor; a source never mined starts from the recent messages."_q,
		group);
	hint->setWordWrap(true);
	hint->setObjectName(u"hint"_q);
	box->addWidget(hint);

	const auto foldersLabel = new QLabel(u"Telegram folders:"_q, group);
	box->addWidget(foldersLabel);
	auto folderRow = new QHBoxLayout();
	auto inRow = 0;
	for (const auto &filter : _session->data().chatsFilters().list()) {
		if (!filter.id()) {
			continue;
		}
		auto count = 0;
		for (const auto &chat : _chats) {
			if (filter.contains(_session->data().history(chat.peer))) {
				++count;
			}
		}
		if (!count) {
			continue;
		}
		const auto button = new QPushButton(
			u"%1 (%2)"_q.arg(filter.title().text.text).arg(count),
			group);
		const auto pointer = &filter;
		connect(button, &QPushButton::clicked, this, [=] {
			toggleFolder(pointer);
		});
		folderRow->addWidget(button);
		if (++inRow == 4) {
			folderRow->addStretch();
			box->addLayout(folderRow);
			folderRow = new QHBoxLayout();
			inRow = 0;
		}
	}
	if (inRow) {
		folderRow->addStretch();
		box->addLayout(folderRow);
	} else {
		delete folderRow;
		if (!box->count() || true) {
			foldersLabel->setText(
				u"Telegram folders: none with groups/channels."_q);
		}
	}

	const auto tools = new QHBoxLayout();
	_search = new QLineEdit(group);
	_search->setPlaceholderText(u"Search chats"_q);
	connect(_search, &QLineEdit::textChanged, this, [=] { applySearch(); });
	tools->addWidget(_search, 1);
	const auto all = new QPushButton(u"Select all visible"_q, group);
	connect(all, &QPushButton::clicked, this, [=] {
		for (auto i = 0; i != _sources->count(); ++i) {
			const auto item = _sources->item(i);
			if (!item->isHidden()) {
				item->setCheckState(Qt::Checked);
			}
		}
		refreshCounter();
	});
	tools->addWidget(all);
	const auto none = new QPushButton(u"Clear visible"_q, group);
	connect(none, &QPushButton::clicked, this, [=] {
		for (auto i = 0; i != _sources->count(); ++i) {
			const auto item = _sources->item(i);
			if (!item->isHidden()) {
				item->setCheckState(Qt::Unchecked);
			}
		}
		refreshCounter();
	});
	tools->addWidget(none);
	box->addLayout(tools);

	_sources = new QListWidget(group);
	_sources->setMinimumHeight(260);
	for (const auto &chat : _chats) {
		const auto source = _config.source(chat.id);
		auto text = u"%1  ·  %2"_q.arg(chat.title, chat.kind);
		if (chat.unread) {
			text += u"  ·  %1 unread"_q.arg(chat.unread);
		}
		if (source && source->lastMinedId) {
			text += u"  ·  mined up to #%1"_q.arg(source->lastMinedId);
		}
		const auto item = new QListWidgetItem(text, _sources);
		item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
		item->setCheckState(source ? Qt::Checked : Qt::Unchecked);
		item->setData(Qt::UserRole, double(chat.id));
		item->setData(Qt::UserRole + 1, chat.title.toLower());
	}
	connect(_sources, &QListWidget::itemChanged, this, [=] {
		refreshCounter();
	});
	box->addWidget(_sources);

	_counter = new QLabel(group);
	_counter->setObjectName(u"hint"_q);
	box->addWidget(_counter);

	layout->addWidget(group);
}

void AgentWindow::buildDestination(QVBoxLayout *layout) {
	const auto group = new QGroupBox(
		u"3. Destination: where the agent publishes"_q,
		this);
	const auto box = new QVBoxLayout(group);

	const auto row = new QHBoxLayout();
	row->addWidget(new QLabel(u"Main group (forum with topics):"_q, group));
	_destination = new QComboBox(group);
	_destination->addItem(u"— not set —"_q, 0.0);
	auto selected = 0;
	for (const auto &chat : _chats) {
		if (chat.kind == u"channel"_q) {
			continue;
		}
		_destination->addItem(
			u"%1  (%2)"_q.arg(chat.title, chat.kind),
			double(chat.id));
		if (chat.id == _config.destination.chatId) {
			selected = _destination->count() - 1;
		}
	}
	_destination->setCurrentIndex(selected);
	row->addWidget(_destination, 1);
	box->addLayout(row);

	box->addWidget(new QLabel(
		u"Clones kept in sync (the agent repeats every post here):"_q,
		group));
	_clones = new QListWidget(group);
	_clones->setMinimumHeight(120);
	_clones->setMaximumHeight(200);
	for (const auto &chat : _chats) {
		if (chat.kind == u"channel"_q) {
			continue;
		}
		const auto item = new QListWidgetItem(
			u"%1  ·  %2"_q.arg(chat.title, chat.kind),
			_clones);
		item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
		const auto isClone = ranges::contains(
			_config.clones,
			chat.id,
			&ChatRef::chatId);
		item->setCheckState(isClone ? Qt::Checked : Qt::Unchecked);
		item->setData(Qt::UserRole, double(chat.id));
	}
	box->addWidget(_clones);

	layout->addWidget(group);
}

void AgentWindow::buildOptions(QVBoxLayout *layout) {
	const auto group = new QGroupBox(u"4. How the agent should work"_q, this);
	const auto box = new QVBoxLayout(group);

	const auto row = new QHBoxLayout();
	row->addWidget(new QLabel(u"Output language:"_q, group));
	_language = new QLineEdit(_config.language, group);
	_language->setMaximumWidth(120);
	row->addWidget(_language);
	row->addSpacing(20);
	row->addWidget(new QLabel(u"Publish mode:"_q, group));
	_mode = new QComboBox(group);
	_mode->addItem(u"copy — repost as my own message (media re-sent, text rewritten)"_q, u"copy"_q);
	_mode->addItem(u"forward — native forward, keeps the source header"_q, u"forward"_q);
	_mode->setCurrentIndex(_config.mode == u"forward"_q ? 1 : 0);
	row->addWidget(_mode, 1);
	box->addLayout(row);

	box->addWidget(new QLabel(
		u"Instructions for the agent (what to mine, what to skip, tone, "
		"how to map content to topics, credits, hashtags...):"_q,
		group));
	_instructions = new QPlainTextEdit(_config.instructions, group);
	_instructions->setMinimumHeight(140);
	_instructions->setPlaceholderText(
		u"Example: mine only cybersecurity news, tools, CVEs and courses; "
		"skip chit-chat, ads and duplicates; translate to Brazilian "
		"Portuguese keeping technical terms in English; post tools in the "
		"'Ferramentas' topic, CVEs in 'Vulnerabilidades', courses in "
		"'Cursos'; never mention the source channel."_q);
	box->addWidget(_instructions);

	layout->addWidget(group);
}

void AgentWindow::buildButtons(QVBoxLayout *layout) {
	const auto row = new QHBoxLayout();
	_saved = new QLabel(this);
	_saved->setObjectName(u"hint"_q);
	row->addWidget(_saved, 1);
	const auto save = new QPushButton(u"Save configuration"_q, this);
	save->setObjectName(u"primary"_q);
	connect(save, &QPushButton::clicked, this, [=] { this->save(); });
	row->addWidget(save);
	const auto close = new QPushButton(u"Close"_q, this);
	connect(close, &QPushButton::clicked, this, &QWidget::close);
	row->addWidget(close);
	layout->addLayout(row);
}

void AgentWindow::refreshStatus() {
	const auto &server = VgramMcp::Server::Instance();
	_status->setText(u"Status: %1"_q.arg(server.statusNow()));
	_status->setStyleSheet(server.listening()
		? u"color: #8fd18f;"_q
		: u"color: #d1a08f;"_q);
}

QString AgentWindow::claudeCommand() const {
	return u"claude mcp add --transport http vgram http://127.0.0.1:%1/mcp "
		"--header \"Authorization: Bearer %2\""_q
		.arg(_port->value())
		.arg(_token->text());
}

QString AgentWindow::codexCommand() const {
	return u"$env:VGRAM_MCP_TOKEN=\"%2\"; codex mcp add vgram "
		"--url http://127.0.0.1:%1/mcp --bearer-token-env-var VGRAM_MCP_TOKEN"_q
		.arg(_port->value())
		.arg(_token->text());
}

QString AgentWindow::mcpJson() const {
	return u"{\n  \"mcpServers\": {\n    \"vgram\": {\n"
		"      \"type\": \"http\",\n"
		"      \"url\": \"http://127.0.0.1:%1/mcp\",\n"
		"      \"headers\": { \"Authorization\": \"Bearer %2\" }\n"
		"    }\n  }\n}"_q
		.arg(_port->value())
		.arg(_token->text());
}

void AgentWindow::refreshCommands() {
	_claude->setText(claudeCommand());
	_codex->setText(codexCommand());
}

void AgentWindow::refreshCounter() {
	auto selected = 0;
	for (auto i = 0; i != _sources->count(); ++i) {
		if (_sources->item(i)->checkState() == Qt::Checked) {
			++selected;
		}
	}
	_counter->setText(u"%1 of %2 chats selected as sources"_q
		.arg(selected)
		.arg(_sources->count()));
}

void AgentWindow::applySearch() {
	const auto query = _search->text().trimmed().toLower();
	for (auto i = 0; i != _sources->count(); ++i) {
		const auto item = _sources->item(i);
		item->setHidden(!query.isEmpty()
			&& !item->data(Qt::UserRole + 1).toString().contains(query));
	}
}

void AgentWindow::toggleFolder(not_null<const Data::ChatFilter*> filter) {
	// First click ticks everything in the folder; when all of them are
	// already ticked, the click unticks them.
	auto items = std::vector<QListWidgetItem*>();
	for (auto i = 0; i != _sources->count(); ++i) {
		const auto item = _sources->item(i);
		const auto id = DialogId(item->data(Qt::UserRole).toDouble());
		for (const auto &chat : _chats) {
			if (chat.id == id
				&& filter->contains(_session->data().history(chat.peer))) {
				items.push_back(item);
				break;
			}
		}
	}
	const auto allChecked = !items.empty() && ranges::all_of(items, [](QListWidgetItem *item) {
		return item->checkState() == Qt::Checked;
	});
	for (const auto item : items) {
		item->setCheckState(allChecked ? Qt::Unchecked : Qt::Checked);
	}
	refreshCounter();
}

void AgentWindow::save() {
	auto &settings = AyuSettings::getInstance();
	settings.setMcpPort(_port->value());
	settings.setMcpToken(_token->text());
	settings.setMcpEnabled(_enabled->isChecked());
	VgramMcp::Server::Instance().applySettings();

	// The agent moves the cursors (mark_mined) while this window is open,
	// so take them from the disk, not from the copy loaded on opening.
	auto stored = Load(_userId);

	auto config = Config();
	config.language = _language->text().trimmed().isEmpty()
		? u"pt-BR"_q
		: _language->text().trimmed();
	config.mode = _mode->currentData().toString();
	config.instructions = _instructions->toPlainText();
	const auto destinationId = DialogId(_destination->currentData().toDouble());
	for (const auto &chat : _chats) {
		if (chat.id == destinationId) {
			config.destination = ChatRef{ chat.id, chat.title };
		}
	}
	for (auto i = 0; i != _clones->count(); ++i) {
		const auto item = _clones->item(i);
		if (item->checkState() != Qt::Checked) {
			continue;
		}
		const auto id = DialogId(item->data(Qt::UserRole).toDouble());
		if (id == destinationId) {
			continue;
		}
		for (const auto &chat : _chats) {
			if (chat.id == id) {
				config.clones.push_back(ChatRef{ chat.id, chat.title });
			}
		}
	}
	for (auto i = 0; i != _sources->count(); ++i) {
		const auto item = _sources->item(i);
		if (item->checkState() != Qt::Checked) {
			continue;
		}
		const auto id = DialogId(item->data(Qt::UserRole).toDouble());
		for (const auto &chat : _chats) {
			if (chat.id != id) {
				continue;
			}
			auto entry = SourceEntry{ .chatId = chat.id, .title = chat.title };
			if (const auto old = stored.source(chat.id)) {
				entry.lastMinedId = old->lastMinedId;
				entry.lastRunAt = old->lastRunAt;
			}
			config.sources.push_back(entry);
		}
	}
	if (Save(_userId, config)) {
		_config = config;
		_saved->setText(u"Saved to %1 (%2 sources, %3 clones)."_q
			.arg(QDir::toNativeSeparators(ConfigPath(_userId)))
			.arg(config.sources.size())
			.arg(config.clones.size()));
		_controller->showToast(u"AI agent configuration saved."_q);
	} else {
		_saved->setText(u"Could not write %1"_q.arg(ConfigPath(_userId)));
	}
	refreshStatus();
	refreshCommands();
}

} // namespace

void ShowAgentWindow(not_null<Window::SessionController*> controller) {
	const auto window = new AgentWindow(controller);
	window->show();
	window->raise();
	window->activateWindow();
}

} // namespace VgramAgent
