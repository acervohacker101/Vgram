// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/backup/chat_backup_ui.h"

#include "ayu/features/backup/chat_backup.h"
#include "core/file_utilities.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "settings/settings_common.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace VgramBackup {
namespace {

constexpr auto kButtonStyle =
	"QPushButton { background: #3a3a4a; color: #e0e0e0; "
	"border: 1px solid #555; border-radius: 4px; padding: 6px 16px; } "
	"QPushButton:hover { background: #4a4a5a; }"
	"QPushButton:disabled { color: #777; }";
constexpr auto kStopStyle =
	"QPushButton { background: #5a2a2a; color: #e0e0e0; "
	"border: 1px solid #855; border-radius: 4px; padding: 6px 16px; } "
	"QPushButton:hover { background: #6a3a3a; }";

[[nodiscard]] QString ChatKind(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		if (channel->isBroadcast()) {
			return channel->username().isEmpty()
				? u"private channel"_q
				: u"public channel"_q;
		}
		return channel->username().isEmpty()
			? u"private group"_q
			: u"public group"_q;
	}
	return u"private group"_q;
}

[[nodiscard]] int MembersCount(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->membersCount();
	} else if (const auto chat = peer->asChat()) {
		return chat->count;
	}
	return 0;
}

[[nodiscard]] bool AmIn(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->amIn();
	} else if (const auto chat = peer->asChat()) {
		return chat->amIn();
	}
	return false;
}

[[nodiscard]] QString DefaultExportPath() {
	auto dir = QStandardPaths::writableLocation(
		QStandardPaths::DocumentsLocation);
	if (dir.isEmpty()) {
		dir = QDir::homePath();
	}
	return dir + u"/vgram_backup_%1.csv"_q.arg(
		QDate::currentDate().toString(u"yyyy-MM-dd"_q));
}

[[nodiscard]] QString FormatElapsed(int64 ms) {
	const auto seconds = int(ms / 1000);
	const auto h = seconds / 3600;
	const auto m = (seconds % 3600) / 60;
	const auto s = seconds % 60;
	return (h > 0)
		? u"%1:%2:%3"_q
			.arg(h)
			.arg(m, 2, 10, QChar('0'))
			.arg(s, 2, 10, QChar('0'))
		: u"%1:%2"_q
			.arg(m, 2, 10, QChar('0'))
			.arg(s, 2, 10, QChar('0'));
}

// ============================================================
// Progress window (non-modal, minimizable), shared by export and import.
// ============================================================
class BackupWindow final : public QWidget {
public:
	BackupWindow(std::shared_ptr<BackupJob> job, QWidget *parent = nullptr)
	: QWidget(parent, Qt::Window | Qt::WindowMinimizeButtonHint
		| Qt::WindowCloseButtonHint)
	, _job(job) {
		const auto isExport = (job->kind == JobKind::Export);
		setWindowTitle(isExport
			? u"Backup groups & channels"_q
			: u"Import backup"_q);
		setMinimumSize(600, 440);
		resize(640, 520);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(16, 16, 16, 16);
		layout->setSpacing(10);

		_header = new QLabel(this);
		_header->setWordWrap(true);
		_header->setStyleSheet(
			u"color: #e0e0e0; font-size: 14px; font-weight: bold;"_q);
		layout->addWidget(_header);

		_bar = new QProgressBar(this);
		_bar->setRange(0, int(job->items.size()));
		_bar->setValue(0);
		_bar->setFormat(u"%v/%m chats"_q);
		_bar->setTextVisible(true);
		_bar->setStyleSheet(
			u"QProgressBar { border: 1px solid #555; border-radius: 4px; "
			"background: #2b2b2b; text-align: center; color: #e0e0e0; "
			"height: 22px; } "
			"QProgressBar::chunk { background: #64b4ff; "
			"border-radius: 3px; }"_q);
		layout->addWidget(_bar);

		_current = new QLabel(this);
		_current->setWordWrap(true);
		_current->setStyleSheet(u"color: #e0e0e0; font-size: 12px;"_q);
		_current->setMinimumHeight(56);
		layout->addWidget(_current);

		_list = new QListWidget(this);
		_list->setStyleSheet(
			u"QListWidget { background: #2b2b2b; color: #e0e0e0; "
			"border: 1px solid #555; border-radius: 4px; font-size: 12px; }"_q);
		for (const auto &item : job->items) {
			_list->addItem(item.entry.title);
		}
		layout->addWidget(_list, 1);

		auto *buttons = new QHBoxLayout();
		buttons->setSpacing(8);

		_pause = new QPushButton(u"Pause"_q, this);
		_pause->setStyleSheet(QString::fromLatin1(kButtonStyle));
		connect(_pause, &QPushButton::clicked, this, [this] {
			const auto paused = !_job->paused;
			_job->paused = paused;
			_pause->setText(paused ? u"Continue"_q : u"Pause"_q);
		});
		buttons->addWidget(_pause);

		_stop = new QPushButton(u"Stop"_q, this);
		_stop->setStyleSheet(QString::fromLatin1(kStopStyle));
		connect(_stop, &QPushButton::clicked, this, [this] {
			requestStop();
		});
		buttons->addWidget(_stop);

		_open = new QPushButton(
			isExport ? u"Open folder"_q : u"Open file folder"_q,
			this);
		_open->setStyleSheet(QString::fromLatin1(kButtonStyle));
		connect(_open, &QPushButton::clicked, this, [this] {
			QDesktopServices::openUrl(QUrl::fromLocalFile(
				QFileInfo(_job->filePath).absolutePath()));
		});
		buttons->addWidget(_open);

		buttons->addStretch();

		_close = new QPushButton(u"Close"_q, this);
		_close->setStyleSheet(QString::fromLatin1(kButtonStyle));
		_close->setEnabled(false);
		connect(_close, &QPushButton::clicked, this, &QWidget::close);
		buttons->addWidget(_close);

		layout->addLayout(buttons);
		setStyleSheet(u"background: #1e1e2e;"_q);

		_timer = new QTimer(this);
		connect(_timer, &QTimer::timeout, this, [this] { refresh(); });
		_timer->start(400);
		refresh();
	}

	void refresh() {
		const auto running = _job->running.load();
		const auto fatal = _job->fatal.load();
		const auto isExport = (_job->kind == JobKind::Export);
		const auto total = int(_job->items.size());
		const auto resolved = _job->resolvedCount();
		const auto done = _job->countWith(ItemStatus::Done);
		const auto skipped = _job->countWith(ItemStatus::Skipped);
		const auto requests = _job->countWith(ItemStatus::RequestSent);
		const auto failed = _job->countWith(ItemStatus::Failed);

		auto fatalError = QString();
		auto step = QString();
		{
			auto lock = std::lock_guard(_job->mutex);
			fatalError = _job->fatalError;
			step = _job->currentStep;
		}
		auto header = isExport
			? u"Saving backup to %1"_q.arg(
				QDir::toNativeSeparators(_job->filePath))
			: u"Joining chats from %1"_q.arg(
				QDir::toNativeSeparators(_job->filePath));
		if (!running) {
			if (fatal) {
				header += u" — ERROR: %1"_q.arg(fatalError);
			} else if (_job->stopRequested) {
				header += u" — stopped"_q;
			} else {
				header += u" — finished"_q;
			}
		}
		_header->setText(header);
		_bar->setValue(resolved);

		if (!running && !_finishedAtMs) {
			_finishedAtMs = QDateTime::currentMSecsSinceEpoch();
		}
		const auto started = _job->startedAtMs.load();
		const auto now = _finishedAtMs
			? _finishedAtMs
			: QDateTime::currentMSecsSinceEpoch();
		const auto elapsed = started ? FormatElapsed(now - started) : QString();

		const auto index = _job->currentIndex.load();
		auto current = QString();
		if (running && index >= 0 && index < total) {
			auto title = QString();
			{
				auto lock = std::lock_guard(_job->mutex);
				title = _job->items[index].entry.title;
			}
			current = u"Elapsed %1  ·  chat %2 of %3\nCurrent: %4\n%5"_q
				.arg(elapsed)
				.arg(index + 1)
				.arg(total)
				.arg(title)
				.arg(step);
		} else if (running) {
			current = u"Elapsed %1\n%2"_q.arg(elapsed).arg(step);
		} else if (isExport) {
			current = u"Finished in %1. %2 chats saved, %3 failed."_q
				.arg(elapsed)
				.arg(done)
				.arg(failed);
		} else {
			current = u"Finished in %1. %2 joined, %3 already a member, "
				"%4 requests sent, %5 failed."_q
				.arg(elapsed)
				.arg(done)
				.arg(skipped)
				.arg(requests)
				.arg(failed);
		}
		_current->setText(current);

		{
			auto lock = std::lock_guard(_job->mutex);
			for (auto i = 0; i != total && i < _list->count(); ++i) {
				const auto &item = _job->items[i];
				auto text = u"%1 — %2"_q
					.arg(item.entry.title)
					.arg(StatusText(item.status));
				if (!item.note.isEmpty()) {
					text += u" (%1)"_q.arg(item.note);
				}
				auto *row = _list->item(i);
				row->setText(text);
				const auto color = (item.status == ItemStatus::Done)
					? QColor(0x4C, 0xAF, 0x50)
					: (item.status == ItemStatus::Failed)
					? QColor(0xF4, 0x43, 0x36)
					: (item.status == ItemStatus::Skipped
						|| item.status == ItemStatus::RequestSent)
					? QColor(0xFF, 0xC1, 0x07)
					: (item.status == ItemStatus::Working)
					? QColor(0x64, 0xb4, 0xff)
					: QColor(0xe0, 0xe0, 0xe0);
				row->setForeground(color);
			}
		}

		if (running && index >= 0 && index < _list->count()) {
			_list->scrollToItem(_list->item(index));
		}
		if (!running) {
			_timer->stop();
			_pause->hide();
			_stop->hide();
			_close->setEnabled(true);
		}
	}

protected:
	void closeEvent(QCloseEvent *e) override {
		if (_job->running) {
			requestStop();
		}
		e->accept();
		deleteLater();
	}

private:
	void requestStop() {
		_job->stopRequested = true;
		_job->paused = false;
	}

	std::shared_ptr<BackupJob> _job;
	QLabel *_header = nullptr;
	QProgressBar *_bar = nullptr;
	QLabel *_current = nullptr;
	QListWidget *_list = nullptr;
	QPushButton *_pause = nullptr;
	QPushButton *_stop = nullptr;
	QPushButton *_open = nullptr;
	QPushButton *_close = nullptr;
	QTimer *_timer = nullptr;
	int64 _finishedAtMs = 0;

};

void StartJobWithWindow(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<BackupJob> job) {
	const auto session = &controller->session();
	const auto window = QPointer<BackupWindow>(new BackupWindow(job));
	window->show();
	window->raise();
	window->activateWindow();

	const auto weak = base::make_weak(controller.get());
	const auto onChanged = [=] {
		if (window) {
			window->refresh();
		}
	};
	const auto onFinished = [=] {
		const auto strong = weak.get();
		if (!strong) {
			return;
		}
		auto fatal = QString();
		{
			auto lock = std::lock_guard(job->mutex);
			fatal = job->fatalError;
		}
		if (job->fatal) {
			strong->showToast(u"Backup stopped: %1"_q.arg(fatal));
		} else if (job->kind == JobKind::Export) {
			strong->showToast(u"Backup saved: %1 chats, %2 failed."_q
				.arg(job->countWith(ItemStatus::Done))
				.arg(job->countWith(ItemStatus::Failed)));
		} else {
			strong->showToast(
				u"Import finished: %1 joined, %2 skipped, %3 requests, "
				"%4 failed."_q
					.arg(job->countWith(ItemStatus::Done))
					.arg(job->countWith(ItemStatus::Skipped))
					.arg(job->countWith(ItemStatus::RequestSent))
					.arg(job->countWith(ItemStatus::Failed)));
		}
	};
	if (job->kind == JobKind::Export) {
		RunExportJob(job, session, onChanged, onFinished);
	} else {
		RunImportJob(job, session, onChanged, onFinished);
	}
}

// ============================================================
// Selection list shared by both boxes: search, select all, counter.
// ============================================================
struct SelectRow {
	QString label;
	QString searchText;
	Ui::SlideWrap<Ui::Checkbox> *wrap = nullptr;
	Ui::Checkbox *check = nullptr;
	bool visible = true;
};

// Adds search / "Select all visible" / counter / list to the box and
// returns the rows (same order as `labels`).
[[nodiscard]] std::shared_ptr<std::vector<SelectRow>> AddSelectionList(
		not_null<Ui::GenericBox*> box,
		const QString &title,
		std::vector<SelectRow> initial,
		bool checkedByDefault) {
	box->addRow(object_ptr<Ui::FlatLabel>(box, title, st::boxLabel));
	const auto search = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::defaultInputField,
		rpl::single(u"Search"_q)));
	const auto selectAll = box->addRow(object_ptr<Ui::Checkbox>(
		box,
		u"Select all visible"_q,
		checkedByDefault,
		st::defaultBoxCheckbox));
	const auto counter = box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"0 selected"_q,
		st::boxDividerLabel));

	const auto rows = std::make_shared<std::vector<SelectRow>>(
		std::move(initial));
	const auto list = box->verticalLayout()->add(
		object_ptr<Ui::VerticalLayout>(box));
	for (auto &row : *rows) {
		row.wrap = list->add(
			object_ptr<Ui::SlideWrap<Ui::Checkbox>>(
				list,
				object_ptr<Ui::Checkbox>(
					list,
					row.label,
					checkedByDefault,
					st::defaultBoxCheckbox)),
			st::boxRowPadding);
		row.check = row.wrap->entity();
	}

	const auto refreshCounter = [=] {
		auto selected = 0;
		for (const auto &row : *rows) {
			if (row.visible && row.check->checked()) {
				++selected;
			}
		}
		counter->setText(u"%1 of %2 selected"_q
			.arg(selected)
			.arg(rows->size()));
	};
	const auto refreshList = [=] {
		const auto query = search->getLastText().trimmed().toLower();
		for (auto &row : *rows) {
			row.visible = query.isEmpty()
				|| row.searchText.contains(query);
			row.wrap->toggle(row.visible, anim::type::instant);
		}
		refreshCounter();
	};
	for (auto &row : *rows) {
		row.check->checkedChanges(
		) | rpl::on_next([=](bool) {
			refreshCounter();
		}, box->lifetime());
	}
	search->changes() | rpl::on_next([=] {
		refreshList();
	}, box->lifetime());
	selectAll->checkedChanges(
	) | rpl::on_next([=](bool checked) {
		for (const auto &row : *rows) {
			if (row.visible) {
				row.check->setChecked(
					checked,
					Ui::Checkbox::NotifyAboutChange::DontNotify);
			}
		}
		refreshCounter();
	}, box->lifetime());
	refreshList();
	return rows;
}

void ShowImportSelection(
		not_null<Window::SessionController*> controller,
		const QString &path,
		std::vector<BackupEntry> entries) {
	auto joinable = std::vector<BackupEntry>();
	for (auto &entry : entries) {
		if (entry.joinable()) {
			joinable.push_back(std::move(entry));
		}
	}
	const auto skippedRows = int(entries.size() - joinable.size());
	if (joinable.empty()) {
		controller->showToast(
			u"No joinable groups or channels in this backup."_q);
		return;
	}
	const auto shared = std::make_shared<std::vector<BackupEntry>>(
		std::move(joinable));

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Import backup"_q));
		box->setWidth(st::boxWideWidth);

		auto info = u"%1 entries in %2."_q
			.arg(shared->size())
			.arg(QFileInfo(path).fileName());
		if (skippedRows > 0) {
			info += u" %1 rows have no link or admins and were left out."_q
				.arg(skippedRows);
		}
		info += u"\nPublic chats and invite links are joined directly. "
			"Chats you are already in are skipped. Private chats without "
			"a link get a message to their admins asking for one."_q;
		box->addRow(object_ptr<Ui::FlatLabel>(box, info, st::boxLabel));

		auto rows = std::vector<SelectRow>();
		for (const auto &entry : *shared) {
			const auto how = !entry.username.isEmpty()
				? u"@%1"_q.arg(entry.username)
				: !entry.inviteLink.isEmpty()
				? u"invite link"_q
				: u"ask %1 admin(s)"_q.arg(entry.admins.size());
			auto label = u"%1  ·  %2  ·  %3"_q
				.arg(entry.title)
				.arg(QString(entry.type).replace('_', ' '))
				.arg(how);
			rows.push_back({
				.label = label,
				.searchText = label.toLower(),
			});
		}
		const auto selection = AddSelectionList(
			box,
			u"Chats to join"_q,
			std::move(rows),
			true);

		box->addButton(rpl::single(u"Start"_q), [=] {
			auto job = std::make_shared<BackupJob>();
			job->kind = JobKind::Import;
			job->filePath = path;
			for (auto i = 0; i != int(selection->size()); ++i) {
				const auto &row = (*selection)[i];
				if (row.visible && row.check->checked()) {
					job->items.push_back({ .entry = (*shared)[i] });
				}
			}
			if (job->items.empty()) {
				controller->showToast(u"Select at least one chat."_q);
				return;
			}
			box->closeBox();
			StartJobWithWindow(controller, job);
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

} // namespace

void ShowBackupExportBox(not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Backup groups & channels"_q));
		box->setWidth(st::boxWideWidth);

		// 1. Options.
		const auto links = box->addRow(object_ptr<Ui::Checkbox>(
			box,
			u"Get or create invite links for private chats where I am admin"_q,
			true,
			st::defaultBoxCheckbox));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Private chats where you are not admin are saved with their "
			"admins' usernames, so the import can ask them for a link."_q,
			st::boxDividerLabel));

		// 2. File.
		const auto file = box->lifetime().make_state<
			rpl::variable<QString>>(DefaultExportPath());
		Settings::AddButtonWithLabel(
			box->verticalLayout(),
			rpl::single(u"Save to"_q),
			file->value() | rpl::map([](const QString &path) {
				return QFileInfo(path).fileName();
			}),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] {
			FileDialog::GetWritePath(
				box.get(),
				u"Backup groups & channels"_q,
				u"CSV files (*.csv)"_q,
				file->current(),
				crl::guard(box.get(), [=](QString &&result) {
					if (!result.isEmpty()) {
						*file = result;
					}
				}));
		});

		// 3. Chats.
		auto peers = std::vector<not_null<PeerData*>>();
		session->data().enumerateGroups([&](not_null<PeerData*> peer) {
			if (AmIn(peer)) {
				peers.push_back(peer);
			}
		});
		session->data().enumerateBroadcasts([&](
				not_null<ChannelData*> channel) {
			if (channel->amIn()) {
				peers.push_back(channel);
			}
		});
		ranges::sort(peers, std::less<>(), [](not_null<PeerData*> peer) {
			return peer->name().toLower();
		});
		auto rows = std::vector<SelectRow>();
		for (const auto &peer : peers) {
			auto label = u"%1  ·  %2"_q
				.arg(peer->name())
				.arg(ChatKind(peer));
			if (const auto members = MembersCount(peer)) {
				label += u"  ·  %1 members"_q.arg(members);
			}
			rows.push_back({
				.label = label,
				.searchText = peer->name().toLower(),
			});
		}
		const auto shared = std::make_shared<
			std::vector<not_null<PeerData*>>>(std::move(peers));
		const auto selection = AddSelectionList(
			box,
			u"Chats (%1)"_q.arg(shared->size()),
			std::move(rows),
			true);

		// 4. Start / Cancel.
		box->addButton(rpl::single(u"Start"_q), [=] {
			auto job = std::make_shared<BackupJob>();
			job->kind = JobKind::Export;
			job->fetchInviteLinks = links->checked();
			for (auto i = 0; i != int(selection->size()); ++i) {
				const auto &row = (*selection)[i];
				if (row.visible && row.check->checked()) {
					const auto peer = (*shared)[i];
					auto item = JobItem();
					item.peerId = peer->id;
					item.entry.title = peer->name();
					job->items.push_back(std::move(item));
				}
			}
			if (job->items.empty()) {
				controller->showToast(u"Select at least one chat."_q);
				return;
			}
			const auto path = file->current();
			if (path.isEmpty()) {
				controller->showToast(u"Choose where to save the file."_q);
				return;
			}
			if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
				controller->showToast(u"Cannot create the folder."_q);
				return;
			}
			job->filePath = path;
			box->closeBox();
			StartJobWithWindow(controller, job);
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

void ShowBackupImportBox(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller.get());
	FileDialog::GetOpenPath(
		nullptr,
		u"Import backup"_q,
		u"CSV files (*.csv);;All files (*)"_q,
		[=](FileDialog::OpenResult &&result) {
			const auto strong = weak.get();
			if (!strong || result.paths.isEmpty()) {
				return;
			}
			const auto path = result.paths.front();
			auto entries = std::vector<BackupEntry>();
			auto error = QString();
			if (!ReadBackupCsv(path, entries, error)) {
				strong->showToast(error);
				return;
			}
			if (entries.empty()) {
				strong->showToast(u"The file has no entries."_q);
				return;
			}
			ShowImportSelection(strong, path, std::move(entries));
		});
}

} // namespace VgramBackup
