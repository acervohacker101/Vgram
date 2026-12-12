// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/download/bulk_download_ui.h"

#include "ayu/ayu_settings.h"
#include "core/application.h"
#include "core/core_settings.h"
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
#include <QDesktopServices>
#include <QDir>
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

namespace VgramDownload {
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
			return u"channel"_q;
		} else if (channel->isForum()) {
			return u"forum"_q;
		}
	}
	return u"group"_q;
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

[[nodiscard]] QString DefaultBaseDir() {
	const auto saved = AyuSettings::getInstance().bulkDownloadDir();
	if (!saved.isEmpty() && QDir(saved).exists()) {
		return saved;
	}
	const auto downloads = Core::App().settings().downloadPath();
	if (!downloads.isEmpty() && downloads != u"tmp"_q
		&& QDir(downloads).exists()) {
		return QDir(downloads).absolutePath();
	}
	return QStandardPaths::writableLocation(
		QStandardPaths::DownloadLocation);
}

// ============================================================
// Progress window (non-modal, minimizable).
// ============================================================
class BulkDownloadWindow final : public QWidget {
public:
	BulkDownloadWindow(std::shared_ptr<DownloadJob> job, QWidget *parent = nullptr)
	: QWidget(parent, Qt::Window | Qt::WindowMinimizeButtonHint
		| Qt::WindowCloseButtonHint)
	, _job(job) {
		setWindowTitle(u"Bulk media download"_q);
		setMinimumSize(600, 440);
		resize(620, 500);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(16, 16, 16, 16);
		layout->setSpacing(10);

		_header = new QLabel(this);
		_header->setWordWrap(true);
		_header->setStyleSheet(
			u"color: #e0e0e0; font-size: 14px; font-weight: bold;"_q);
		layout->addWidget(_header);

		_chats = new QProgressBar(this);
		_chats->setRange(0, int(job->chats.size()));
		_chats->setValue(0);
		_chats->setFormat(u"%v/%m chats"_q);
		_chats->setTextVisible(true);
		_chats->setStyleSheet(
			u"QProgressBar { border: 1px solid #555; border-radius: 4px; "
			"background: #2b2b2b; text-align: center; color: #e0e0e0; "
			"height: 22px; } "
			"QProgressBar::chunk { background: #64b4ff; "
			"border-radius: 3px; }"_q);
		layout->addWidget(_chats);

		_current = new QLabel(this);
		_current->setWordWrap(true);
		_current->setStyleSheet(u"color: #e0e0e0; font-size: 12px;"_q);
		_current->setMinimumHeight(72);
		layout->addWidget(_current);

		_list = new QListWidget(this);
		_list->setStyleSheet(
			u"QListWidget { background: #2b2b2b; color: #e0e0e0; "
			"border: 1px solid #555; border-radius: 4px; font-size: 12px; }"_q);
		for (const auto &chat : job->chats) {
			_list->addItem(chat.title);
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

		_open = new QPushButton(u"Open folder"_q, this);
		_open->setStyleSheet(QString::fromLatin1(kButtonStyle));
		connect(_open, &QPushButton::clicked, this, [this] {
			QDesktopServices::openUrl(QUrl::fromLocalFile(_job->baseDir));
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
		const auto total = int(_job->chats.size());
		const auto done = _job->doneCount();
		const auto failed = _job->failedCount();
		const auto resolved = _job->resolvedCount();

		auto header = u"Downloading media to %1"_q.arg(
			QDir::toNativeSeparators(_job->baseDir));
		auto fatalError = QString();
		auto step = QString();
		auto files = std::vector<FileProgress>();
		{
			auto lock = std::lock_guard(_job->mutex);
			fatalError = _job->fatalError;
			step = _job->currentStep;
			files = _job->currentFiles;
		}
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
		_chats->setValue(resolved);

		const auto index = _job->currentIndex.load();
		auto current = QString();
		if (running && index >= 0 && index < total) {
			{
				auto lock = std::lock_guard(_job->mutex);
				current = u"Current: %1\n%2"_q
					.arg(_job->chats[index].title)
					.arg(step);
			}
			for (const auto &file : files) {
				if (file.name.isEmpty()) {
					continue;
				}
				current += u"\n%1"_q.arg(file.name);
				if (file.total > 0) {
					current += u"  (%1 / %2)"_q
						.arg(FormatBytes(file.done))
						.arg(FormatBytes(file.total));
				} else if (file.done > 0) {
					current += u"  (%1)"_q.arg(FormatBytes(file.done));
				}
			}
		} else {
			auto bytes = int64(0);
			auto filesDone = 0;
			{
				auto lock = std::lock_guard(_job->mutex);
				for (const auto &chat : _job->chats) {
					bytes += chat.bytesDone;
					filesDone += chat.filesDone;
				}
			}
			current = u"%1 chats done, %2 failed, %3 of %4 resolved.\n"
				"%5 files downloaded, %6."_q
				.arg(done)
				.arg(failed)
				.arg(resolved)
				.arg(total)
				.arg(filesDone)
				.arg(FormatBytes(bytes));
		}
		_current->setText(current);

		{
			auto lock = std::lock_guard(_job->mutex);
			for (auto i = 0; i != total && i < _list->count(); ++i) {
				const auto &chat = _job->chats[i];
				auto text = u"%1 — %2"_q
					.arg(chat.title)
					.arg(StatusText(chat.status));
				if (chat.status == ChatStatus::Downloading) {
					text += u" %1/%2 files"_q
						.arg(chat.filesDone + chat.filesSkipped
							+ chat.filesFailed)
						.arg(chat.filesFound);
				} else if (chat.status != ChatStatus::Pending) {
					text += u" (%1 files, %2 skipped, %3 failed, %4)"_q
						.arg(chat.filesDone)
						.arg(chat.filesSkipped)
						.arg(chat.filesFailed)
						.arg(FormatBytes(chat.bytesDone));
				}
				if (!chat.error.isEmpty()) {
					text += u" — %1"_q.arg(chat.error);
				}
				auto *row = _list->item(i);
				row->setText(text);
				const auto color = (chat.status == ChatStatus::Done)
					? QColor(0x4C, 0xAF, 0x50)
					: (chat.status == ChatStatus::Failed)
					? QColor(0xF4, 0x43, 0x36)
					: (chat.status == ChatStatus::Pending
						|| chat.status == ChatStatus::Stopped)
					? QColor(0xe0, 0xe0, 0xe0)
					: QColor(0x64, 0xb4, 0xff);
				row->setForeground(color);
			}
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

	std::shared_ptr<DownloadJob> _job;
	QLabel *_header = nullptr;
	QProgressBar *_chats = nullptr;
	QLabel *_current = nullptr;
	QListWidget *_list = nullptr;
	QPushButton *_pause = nullptr;
	QPushButton *_stop = nullptr;
	QPushButton *_open = nullptr;
	QPushButton *_close = nullptr;
	QTimer *_timer = nullptr;

};

void StartJobWithWindow(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<DownloadJob> job) {
	const auto session = &controller->session();
	const auto window = QPointer<BulkDownloadWindow>(
		new BulkDownloadWindow(job));
	window->show();
	window->raise();
	window->activateWindow();

	const auto weak = base::make_weak(controller.get());
	RunDownloadJob(job, session, [=] {
		if (window) {
			window->refresh();
		}
	}, [=] {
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
			strong->showToast(u"Bulk download stopped: %1"_q.arg(fatal));
		} else {
			strong->showToast(
				u"Bulk download finished: %1 chats done, %2 failed."_q
					.arg(job->doneCount())
					.arg(job->failedCount()));
		}
	});
}

struct ChatRow {
	not_null<PeerData*> peer;
	Ui::SlideWrap<Ui::Checkbox> *wrap = nullptr;
	Ui::Checkbox *check = nullptr;
	bool visible = true;
};

struct TypeRow {
	MediaType type;
	QString label;
	Ui::Checkbox *check = nullptr;
};

} // namespace

void ShowBulkDownloadBox(
		not_null<Window::SessionController*> controller,
		PeerData *preselected) {
	const auto session = &controller->session();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Download media from chats"_q));
		box->setWidth(st::boxWideWidth);

		// 1. Media types.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Media types"_q,
			st::boxLabel));
		const auto savedTypes = AyuSettings::getInstance().bulkDownloadTypes();
		const auto types = std::make_shared<std::vector<TypeRow>>(
			std::vector<TypeRow>{
				{ MediaType::Photos, u"Photos"_q },
				{ MediaType::Videos, u"Videos and GIFs"_q },
				{ MediaType::Documents, u"Documents and files"_q },
				{ MediaType::Audio, u"Audio and voice messages"_q },
				{ MediaType::Stickers, u"Stickers"_q },
			});
		for (auto &row : *types) {
			row.check = box->addRow(object_ptr<Ui::Checkbox>(
				box,
				row.label,
				(savedTypes & int(row.type)) != 0,
				st::defaultBoxCheckbox));
		}

		// 2. Destination folder.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Destination (one folder per chat is created inside)"_q,
			st::boxLabel));
		const auto dir = box->lifetime().make_state<
			rpl::variable<QString>>(DefaultBaseDir());
		Settings::AddButtonWithLabel(
			box->verticalLayout(),
			rpl::single(u"Folder"_q),
			dir->value() | rpl::map([](const QString &path) {
				return QDir::toNativeSeparators(path);
			}),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] {
			FileDialog::GetFolder(
				box.get(),
				u"Choose the destination folder"_q,
				dir->current(),
				crl::guard(box.get(), [=](QString &&result) {
					if (!result.isEmpty()) {
						*dir = result;
					}
				}));
		});

		// 3. Search + select all + counter.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Chats"_q,
			st::boxLabel));
		const auto search = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(u"Search chats"_q)));
		const auto selectAll = box->addRow(object_ptr<Ui::Checkbox>(
			box,
			u"Select all visible"_q,
			false,
			st::defaultBoxCheckbox));
		const auto counter = box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"0 selected"_q,
			st::boxDividerLabel));

		// 4. Chat list.
		const auto rows = std::make_shared<std::vector<ChatRow>>();
		session->data().enumerateGroups([&](not_null<PeerData*> peer) {
			if (AmIn(peer)) {
				rows->push_back({ .peer = peer });
			}
		});
		session->data().enumerateBroadcasts([&](
				not_null<ChannelData*> channel) {
			if (channel->amIn()) {
				rows->push_back({ .peer = channel });
			}
		});
		ranges::sort(*rows, std::less<>(), [](const ChatRow &row) {
			return row.peer->name().toLower();
		});
		const auto list = box->verticalLayout()->add(
			object_ptr<Ui::VerticalLayout>(box));
		for (auto &row : *rows) {
			auto label = u"%1  ·  %2"_q
				.arg(row.peer->name())
				.arg(ChatKind(row.peer));
			if (const auto members = MembersCount(row.peer)) {
				label += u"  ·  %1 members"_q.arg(members);
			}
			const auto checked = (preselected == row.peer.get());
			row.wrap = list->add(
				object_ptr<Ui::SlideWrap<Ui::Checkbox>>(
					list,
					object_ptr<Ui::Checkbox>(
						list,
						label,
						checked,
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
			counter->setText(u"%1 selected"_q.arg(selected));
		};
		const auto refreshList = [=] {
			const auto query = search->getLastText().trimmed().toLower();
			for (auto &row : *rows) {
				row.visible = query.isEmpty()
					|| row.peer->name().toLower().contains(query);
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

		// 5. Start / Cancel.
		box->addButton(rpl::single(u"Start"_q), [=] {
			auto mask = MediaTypes(0);
			for (const auto &row : *types) {
				if (row.check->checked()) {
					mask |= int(row.type);
				}
			}
			if (!mask) {
				controller->showToast(u"Select at least one media type."_q);
				return;
			}
			auto job = std::make_shared<DownloadJob>();
			for (const auto &row : *rows) {
				if (row.visible && row.check->checked()) {
					job->chats.push_back({
						.peerId = row.peer->id,
						.title = row.peer->name(),
					});
				}
			}
			if (job->chats.empty()) {
				controller->showToast(u"Select at least one chat."_q);
				return;
			}
			const auto base = dir->current();
			if (base.isEmpty()) {
				controller->showToast(u"Choose the destination folder."_q);
				return;
			}
			job->baseDir = base;
			job->types = mask;
			auto &settings = AyuSettings::getInstance();
			settings.setBulkDownloadDir(base);
			settings.setBulkDownloadTypes(mask);
			box->closeBox();
			StartJobWithWindow(controller, job);
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

} // namespace VgramDownload
