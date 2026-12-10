// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/transfer/bulk_transfer_ui.h"

#include "ayu/features/forward/copy_forward.h"
#include "ayu/features/transfer/ownership_transfer.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "settings/settings_common.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/rp_widget.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace VgramTransfer {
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

// PasswordInput is not an RpWidget, so GenericBox::addRow refuses it; wrap
// it the way boxes/connection_box.cpp does.
[[nodiscard]] Ui::PasswordInput *AddPasswordRow(
		not_null<Ui::GenericBox*> box,
		const QString &placeholder) {
	auto wrap = object_ptr<Ui::RpWidget>(box);
	const auto field = Ui::CreateChild<Ui::PasswordInput>(
		wrap.data(),
		st::defaultInputField,
		rpl::single(placeholder));
	field->move(0, 0);
	field->heightValue(
	) | rpl::on_next([wrap = wrap.data()](int height) {
		wrap->resize(wrap->width(), height);
	}, field->lifetime());
	wrap->widthValue(
	) | rpl::on_next([=](int width) {
		field->resize(width, field->height());
	}, field->lifetime());
	box->addRow(std::move(wrap));
	return field;
}

[[nodiscard]] QString AccountLabel(not_null<Main::Session*> session) {
	const auto user = session->user();
	const auto phone = user->phone();
	return phone.isEmpty()
		? user->name()
		: u"%1 (+%2)"_q.arg(user->name(), phone);
}

[[nodiscard]] QString ChatKind(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		if (channel->isBroadcast()) {
			return u"channel"_q;
		} else if (channel->isForum()) {
			return u"forum"_q;
		}
		return u"group"_q;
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

[[nodiscard]] bool AmCreator(not_null<PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		return channel->amCreator();
	} else if (const auto chat = peer->asChat()) {
		return chat->amCreator();
	}
	return false;
}

// ============================================================
// Progress window (non-modal, minimizable).
// ============================================================
class BulkTransferWindow final : public QWidget {
public:
	BulkTransferWindow(
			std::shared_ptr<BulkJob> job,
			const QString &targetName,
			QWidget *parent = nullptr)
	: QWidget(parent, Qt::Window | Qt::WindowMinimizeButtonHint
		| Qt::WindowCloseButtonHint)
	, _job(job)
	, _targetName(targetName) {
		setWindowTitle(u"Bulk transfer"_q);
		setMinimumSize(560, 420);
		resize(560, 480);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(16, 16, 16, 16);
		layout->setSpacing(10);

		_header = new QLabel(this);
		_header->setWordWrap(true);
		_header->setStyleSheet(
			u"color: #e0e0e0; font-size: 14px; font-weight: bold;"_q);
		layout->addWidget(_header);

		_items = new QProgressBar(this);
		_items->setRange(0, int(job->items.size()));
		_items->setValue(0);
		_items->setFormat(u"%v/%m chats"_q);
		_items->setTextVisible(true);
		_items->setStyleSheet(
			u"QProgressBar { border: 1px solid #555; border-radius: 4px; "
			"background: #2b2b2b; text-align: center; color: #e0e0e0; "
			"height: 22px; } "
			"QProgressBar::chunk { background: #64b4ff; "
			"border-radius: 3px; }"_q);
		layout->addWidget(_items);

		_current = new QLabel(this);
		_current->setWordWrap(true);
		_current->setStyleSheet(u"color: #e0e0e0; font-size: 12px;"_q);
		_current->setMinimumHeight(60);
		layout->addWidget(_current);

		_list = new QListWidget(this);
		_list->setStyleSheet(
			u"QListWidget { background: #2b2b2b; color: #e0e0e0; "
			"border: 1px solid #555; border-radius: 4px; font-size: 12px; }"_q);
		for (const auto &item : job->items) {
			_list->addItem(item.title);
		}
		layout->addWidget(_list, 1);

		auto *buttons = new QHBoxLayout();
		buttons->setSpacing(8);

		_pause = new QPushButton(u"Pause"_q, this);
		_pause->setStyleSheet(QString::fromLatin1(kButtonStyle));
		connect(_pause, &QPushButton::clicked, this, [this] {
			const auto paused = !_job->paused;
			_job->paused = paused;
			auto lock = std::lock_guard(_job->mutex);
			if (_job->currentClone) {
				_job->currentClone->paused = paused;
			}
			_pause->setText(paused ? u"Continue"_q : u"Pause"_q);
		});
		buttons->addWidget(_pause);

		_stop = new QPushButton(u"Stop"_q, this);
		_stop->setStyleSheet(QString::fromLatin1(kStopStyle));
		connect(_stop, &QPushButton::clicked, this, [this] {
			requestStop();
		});
		buttons->addWidget(_stop);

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
		const auto total = int(_job->items.size());
		const auto done = _job->doneCount();
		const auto failed = _job->failedCount();
		const auto resolved = _job->resolvedCount();

		auto header = (_job->mode == JobMode::Transfer
			? u"Transfer ownership to %1"_q
			: u"Clone and transfer copies to %1"_q).arg(_targetName);
		auto fatalError = QString();
		auto step = QString();
		auto cloneText = QString();
		{
			auto lock = std::lock_guard(_job->mutex);
			fatalError = _job->fatalError;
			step = _job->currentStep;
			if (_job->currentClone) {
				cloneText = AyuBulkForward::BuildProgressText(
					_job->currentClone);
			}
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
		_items->setValue(resolved);

		const auto index = _job->currentIndex.load();
		auto current = QString();
		if (running && index >= 0 && index < total) {
			auto lock = std::lock_guard(_job->mutex);
			current = u"Current: %1\n%2"_q
				.arg(_job->items[index].title)
				.arg(step);
			if (!cloneText.isEmpty()) {
				current += u"\n%1"_q.arg(cloneText);
			}
		} else {
			current = u"%1 done, %2 failed, %3 of %4 resolved."_q
				.arg(done)
				.arg(failed)
				.arg(resolved)
				.arg(total);
		}
		_current->setText(current);

		{
			auto lock = std::lock_guard(_job->mutex);
			for (auto i = 0; i != total && i < _list->count(); ++i) {
				const auto &item = _job->items[i];
				auto text = u"%1 — %2"_q
					.arg(item.title)
					.arg(StatusText(item.status));
				if (!item.error.isEmpty()) {
					text += u" (%1)"_q.arg(item.error);
				}
				auto *row = _list->item(i);
				row->setText(text);
				const auto color = (item.status == ItemStatus::Done)
					? QColor(0x4C, 0xAF, 0x50)
					: (item.status == ItemStatus::Failed)
					? QColor(0xF4, 0x43, 0x36)
					: (item.status == ItemStatus::Pending)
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
		auto lock = std::lock_guard(_job->mutex);
		if (_job->currentClone) {
			_job->currentClone->stopRequested = true;
			_job->currentClone->paused = false;
		}
	}

	std::shared_ptr<BulkJob> _job;
	QString _targetName;
	QLabel *_header = nullptr;
	QProgressBar *_items = nullptr;
	QLabel *_current = nullptr;
	QListWidget *_list = nullptr;
	QPushButton *_pause = nullptr;
	QPushButton *_stop = nullptr;
	QPushButton *_close = nullptr;
	QTimer *_timer = nullptr;

};

[[nodiscard]] Main::Session *FindSession(
		not_null<Main::Session*> owner,
		UserId userId) {
	for (const auto session : OtherSessions(owner)) {
		if (session->userId() == userId) {
			return session;
		}
	}
	return nullptr;
}

void StartJobWithWindow(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<BulkJob> job) {
	const auto session = &controller->session();
	const auto target = FindSession(session, job->targetUserId);
	const auto targetName = target
		? AccountLabel(target)
		: u"(account not logged in)"_q;
	const auto window = QPointer<BulkTransferWindow>(
		new BulkTransferWindow(job, targetName));
	window->show();
	window->raise();
	window->activateWindow();

	const auto weak = base::make_weak(controller.get());
	RunJob(job, session, [=] {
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
			strong->showToast(u"Bulk job stopped: %1"_q.arg(fatal));
		} else {
			strong->showToast(u"Bulk job finished: %1 done, %2 failed."_q
				.arg(job->doneCount())
				.arg(job->failedCount()));
		}
	});
}

void AskPasswordAndRun(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<BulkJob> job) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Resume bulk transfer"_q));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"%1 chats pending. Enter the 2FA password of this account "
			"to continue."_q.arg(job->pendingCount()),
			st::boxLabel));
		const auto password = AddPasswordRow(
			box,
			u"2FA password of this account"_q);
		box->setFocusCallback([=] { password->setFocus(); });
		const auto submit = [=] {
			const auto text = password->getLastText();
			if (text.isEmpty()) {
				controller->showToast(u"Enter the 2FA password."_q);
				return;
			}
			if (!FindSession(&controller->session(), job->targetUserId)) {
				controller->showToast(
					u"Target account is not logged in."_q);
				return;
			}
			{
				auto lock = std::lock_guard(job->mutex);
				job->password = text;
			}
			box->closeBox();
			StartJobWithWindow(controller, job);
		};
		QObject::connect(
			password,
			&Ui::MaskedInputField::submitted,
			box,
			[=](Qt::KeyboardModifiers) { submit(); });
		box->addButton(rpl::single(u"Continue"_q), submit);
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

struct ChatRow {
	not_null<PeerData*> peer;
	bool creator = false;
	Ui::SlideWrap<Ui::Checkbox> *wrap = nullptr;
	Ui::Checkbox *check = nullptr;
	bool visible = true;
};

} // namespace

bool HasOtherAccounts(not_null<Main::Session*> session) {
	return !OtherSessions(session).empty();
}

void ShowBulkTransferBox(
		not_null<Window::SessionController*> controller,
		PeerData *preselected,
		JobMode initialMode) {
	const auto session = &controller->session();
	const auto sessions = OtherSessions(session);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Transfer / clone to account"_q));
		box->setWidth(st::boxWideWidth);

		// 1. Target account.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Target account"_q,
			st::boxLabel));
		const auto accountGroup = std::make_shared<Ui::RadiobuttonGroup>(0);
		if (sessions.empty()) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				u"No other account is logged in. Add the receiving account "
				"in the main menu first."_q,
				st::boxDividerLabel));
		}
		for (auto i = 0; i != int(sessions.size()); ++i) {
			box->addRow(object_ptr<Ui::Radiobutton>(
				box,
				accountGroup,
				i,
				AccountLabel(sessions[i]),
				st::defaultBoxCheckbox));
		}

		// 2. Mode.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Mode"_q,
			st::boxLabel));
		const auto modeGroup = std::make_shared<Ui::RadiobuttonGroup>(
			(initialMode == JobMode::Transfer) ? 0 : 1);
		box->addRow(object_ptr<Ui::Radiobutton>(
			box,
			modeGroup,
			0,
			u"Transfer ownership (chats I created)"_q,
			st::defaultBoxCheckbox));
		box->addRow(object_ptr<Ui::Radiobutton>(
			box,
			modeGroup,
			1,
			u"Clone and transfer the copy (any chat)"_q,
			st::defaultBoxCheckbox));

		// 3. Clone options.
		const auto cloneWrap = box->verticalLayout()->add(
			object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
				box,
				object_ptr<Ui::VerticalLayout>(box)));
		const auto cloneInner = cloneWrap->entity();
		const auto hideSender = cloneInner->add(
			object_ptr<Ui::Checkbox>(
				cloneInner,
				u"Hide sender name"_q,
				false,
				st::defaultBoxCheckbox),
			st::boxRowPadding);
		const auto translateCheck = cloneInner->add(
			object_ptr<Ui::Checkbox>(
				cloneInner,
				u"Translate content"_q,
				false,
				st::defaultBoxCheckbox),
			st::boxRowPadding);
		const auto language = box->lifetime().make_state<
			rpl::variable<QString>>(AyuCopy::LastLanguageCode());
		const auto languageWrap = cloneInner->add(
			object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
				cloneInner,
				object_ptr<Ui::VerticalLayout>(cloneInner)));
		languageWrap->hide(anim::type::instant);
		Settings::AddButtonWithLabel(
			languageWrap->entity(),
			rpl::single(u"Language"_q),
			language->value() | rpl::map([](const QString &code) {
				return u"%1 (%2)"_q.arg(AyuCopy::LanguageName(code), code);
			}),
			st::settingsButtonNoIcon
		)->setClickedCallback([=] {
			AyuCopy::ShowLanguageBox(
				controller->uiShow(),
				language->current(),
				[=](QString code) { *language = code; });
		});
		translateCheck->checkedChanges(
		) | rpl::on_next([=](bool checked) {
			languageWrap->toggle(checked, anim::type::normal);
		}, box->lifetime());
		cloneWrap->toggle(modeGroup->current() == 1, anim::type::instant);

		// 3b. Leave after transferring: on by default in clone mode (no
		// copy stays in this account, and its group slot is freed), off in
		// transfer mode (the owner keeps the original as admin).
		const auto leaveAfter = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				u"Leave the chat after transferring (nothing stays in "
				"this account; frees a group/channel slot)"_q,
				modeGroup->current() == 1,
				st::defaultBoxCheckbox));

		// 4. Search + select all + counter.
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

		// 5. Chat list.
		const auto rows = std::make_shared<std::vector<ChatRow>>();
		session->data().enumerateGroups([&](not_null<PeerData*> peer) {
			if (!AmIn(peer)) {
				return;
			}
			rows->push_back({ .peer = peer, .creator = AmCreator(peer) });
		});
		session->data().enumerateBroadcasts([&](
				not_null<ChannelData*> channel) {
			if (!channel->amIn()) {
				return;
			}
			rows->push_back({
				.peer = channel,
				.creator = channel->amCreator(),
			});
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
			const auto transferMode = (modeGroup->current() == 0);
			for (auto &row : *rows) {
				const auto matches = query.isEmpty()
					|| row.peer->name().toLower().contains(query);
				row.visible = matches && (!transferMode || row.creator);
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
		modeGroup->setChangedCallback([=](int value) {
			cloneWrap->toggle(value == 1, anim::type::normal);
			leaveAfter->setChecked(
				value == 1,
				Ui::Checkbox::NotifyAboutChange::DontNotify);
			refreshList();
		});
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

		// 6. Password.
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"2FA password of this account (used only in memory, "
			"required by Telegram to transfer ownership)"_q,
			st::boxDividerLabel));
		const auto password = AddPasswordRow(box, u"2FA password"_q);

		// 7. Start / Cancel.
		box->addButton(rpl::single(u"Start"_q), [=] {
			if (sessions.empty()) {
				controller->showToast(u"No other account is logged in."_q);
				return;
			}
			auto job = std::make_shared<BulkJob>();
			job->mode = (modeGroup->current() == 0)
				? JobMode::Transfer
				: JobMode::CloneAndTransfer;
			for (const auto &row : *rows) {
				if (row.visible && row.check->checked()) {
					job->items.push_back({
						.peerId = row.peer->id,
						.title = row.peer->name(),
					});
				}
			}
			if (job->items.empty()) {
				controller->showToast(u"Select at least one chat."_q);
				return;
			}
			const auto text = password->getLastText();
			if (text.isEmpty()) {
				controller->showToast(u"Enter the 2FA password."_q);
				return;
			}
			const auto accountIndex = accountGroup->current();
			if (accountIndex < 0 || accountIndex >= int(sessions.size())) {
				controller->showToast(u"Choose the target account."_q);
				return;
			}
			job->ownerUserId = session->userId();
			job->targetUserId = sessions[accountIndex]->userId();
			job->hideSender = hideSender->checked();
			job->translateTo = translateCheck->checked()
				? language->current()
				: QString();
			job->leaveAfterTransfer = leaveAfter->checked();
			job->createdAt = QDateTime::currentSecsSinceEpoch();
			job->password = text;
			SaveJob(*job);
			box->closeBox();
			StartJobWithWindow(controller, job);
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}

void MaybeOfferResume(not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	const auto job = LoadJob(session->userId());
	if (!job) {
		return;
	}
	const auto pending = job->pendingCount();
	if (pending <= 0) {
		DeleteJob(session->userId());
		return;
	}
	const auto ownerId = session->userId();
	controller->show(Ui::MakeConfirmBox({
		.text = u"A bulk transfer job with %1 pending chats was "
			"interrupted. Resume it?"_q.arg(pending),
		.confirmed = [=](Fn<void()> close) {
			close();
			AskPasswordAndRun(controller, job);
		},
		.cancelled = [=](Fn<void()> close) {
			DeleteJob(ownerId);
			close();
		},
		.confirmText = u"Resume"_q,
		.cancelText = u"Discard"_q,
	}));
}

} // namespace VgramTransfer
