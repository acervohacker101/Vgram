// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/settings/settings_other.h"

#include "ayu/features/vps/vps_ui.h"
#include "ayu/features/transfer/bulk_transfer_ui.h"
#include "ayu/features/download/bulk_download_ui.h"

#include "lang_auto.h"
#include "ayu/ayu_settings.h"
#include "ayu/ui/boxes/donate_qr_box.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ui/settings/settings_main.h"
#include "boxes/abstract_box.h"
#include "core/application.h"
#include "lang/lang_text_entity.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "ui/integration.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/vertical_list.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "window/themes/window_theme.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "ayu/utils/telegram_helpers.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"

#include <QDesktopServices>
#include <QFileDialog>
#include <QGuiApplication>
#include <QSvgRenderer>

namespace Settings {

using namespace Builder;
using namespace AyuBuilder;

namespace {

struct Asset {
	QString icon;
	QColor background;
};

Asset getAsset(const QString &name) {
	const auto isNightMode = Window::Theme::IsNightMode();
	const auto normalized = name.toLower();
	QString icon = QString(":/gui/icons/ayu/donates/%1.svg").arg(normalized);
	QColor background = isNightMode ? QColor(0xEEEEEE) : QColor(0x242B2C);
	return {
		.icon = std::move(icon),
		.background = std::move(background)
	};
}

QImage getImage(const QString &name) {
	const auto iconData = getAsset(name);

	const auto factor = style::DevicePixelRatio();
	const auto size = st::menuIconLink.size();
	auto image = QImage(
		size * factor,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(factor);
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		auto hq = PainterHighQualityEnabler(p);

		p.setPen(Qt::NoPen);
		p.setBrush(iconData.background);
		p.drawRoundedRect(Rect(size), size.width() / 4., size.height() / 4.);
		p.setBrush(Qt::transparent);

		auto svgIcon = QSvgRenderer(iconData.icon);
		svgIcon.render(&p, Rect(size));
	}

	return image;
}

[[nodiscard]] not_null<Ui::SettingsButton*> AddDonate(
		not_null<Ui::SettingsButton*> button,
		const QString &name) {
	const auto btnContainer = Ui::CreateChild<Ui::RpWidget>(button);
	const auto &buttonSt = button->st();
	const auto fullHeight = buttonSt.height
		+ rect::m::sum::v(buttonSt.padding);

	const auto iconWidget = Ui::CreateChild<Ui::RpWidget>(button.get());

	auto icon = getImage(name);
	iconWidget->resize(icon.size() / style::DevicePixelRatio());
	iconWidget->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(iconWidget);
		p.drawImage(0, 0, icon);
	}, iconWidget->lifetime());

	button->sizeValue(
	) | rpl::on_next([=](const QSize &s) {
		iconWidget->moveToLeft(
			button->st().iconLeft
				+ (st::menuIconShop.width() - iconWidget->width()) / 2,
			(s.height() - iconWidget->height()) / 2);
		btnContainer->moveToLeft(
			iconWidget->x() - (fullHeight - iconWidget->height()) / 2,
			0);
	}, iconWidget->lifetime());

	btnContainer->resize(fullHeight, fullHeight);

	return button;
}

void AddCryptoDonate(
		const QString &name,
		const QString &address,
		not_null<Ui::VerticalLayout*> container) {
	const auto button = AddDonate(
		AddButtonWithIcon(
			container,
			rpl::single(name),
			st::settingsButton),
		name);
	button->setClickedCallback([=] {
		auto box = Box(
			Ui::FillDonateQrBox,
			address,
			getAsset(name).icon);
		Ui::show(std::move(box));
	});
}

void BuildDonations(SectionBuilder &builder) {
	builder.add([](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto container = wctx.container;

			AddSubsectionTitle(container, tr::ayu_SupportHeader());
			AddDonate(
				AddButtonWithIcon(
					container,
					rpl::single(QString("Boosty")),
					st::settingsButton),
				"boosty"
			)->setClickedCallback([=] {
				QDesktopServices::openUrl(QString("https://boosty.to/alexeyzavar"));
			});
			AddCryptoDonate("TON", QString("UQA4i8U8vP3mYUZSV3KqDQEHPwmhninEqCkkKc7BITQ652de"), container);
			AddCryptoDonate("Bitcoin", QString("bc1qdk6qq4mzq5yap3fpy0qau3246w3m3uwac9f0xd"), container);
			AddCryptoDonate("Ethereum", QString("0x405589857C8DFAb45B2027c68ad1e58877FDa347"), container);
			AddCryptoDonate("Solana", QString("8ZHQpPxpsdRjsWoBcF1dmvRM5dB6zEhJ3jMBFZjYfyHs"), container);
			AddCryptoDonate("Tron", QString("TRpbajq38qU8joThgAfKJLyEPbNjzsdPJ1"), container);
			AddSkip(container);

			AddDividerText(container,
				tr::ayu_SupportDescription2(
					lt_item,
					rpl::single(
						Ui::Text::Link(tr::ayu_SupportDescription1(tr::now), QString("tg://support"))
					),
					tr::marked));
		}, [&](const SearchContext &sctx) {
			sctx.entries->push_back({
				.id = u"ayu/donate"_q,
				.title = tr::ayu_SupportHeader(tr::now),
				.section = sctx.sectionId,
			});
		});
	});
}

void BuildCrashReporting(SectionBuilder &builder, AyuSectionBuilder &ayu) {
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
	builder.addSkip();
	builder.addSubsectionTitle(tr::ayu_CategoryOther());

	ayu.addSettingToggle({
		.id = u"ayu/crashReporting"_q,
		.altIds = { u"ayu/crashlytics"_q },
		.title = tr::ayu_CrashReporting(),
		.getter = &AyuSettings::crashReporting,
		.setter = &AyuSettings::setCrashReporting,
		.icon = { &st::menuIconReport },
	});
	builder.addSkip();
	builder.addDividerText(tr::ayu_CrashReportingDescription());
#endif
}

void DoBackupGroups(not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();

	struct ChatEntry {
		QString type;
		QString title;
		QString username;
		QString inviteLink;
		int64 id;
		int members;
		QString adminUsernames; // semicolon-separated
	};

	// Enumerate all groups (chats + megagroups).
	auto entries = std::vector<ChatEntry>();

	session->data().enumerateGroups([&](not_null<PeerData*> peer) {
		ChatEntry entry;
		entry.title = peer->name();
		entry.id = peer->id.value;

		if (const auto channel = peer->asChannel()) {
			if (!channel->amIn()) return;
			entry.username = channel->username();
			const auto isPublic = !entry.username.isEmpty();
			entry.type = isPublic
				? u"public_group"_q : u"private_group"_q;
			if (isPublic) {
				entry.inviteLink = u"https://t.me/"_q
					+ entry.username;
			}
			entry.members = channel->membersCount();
		} else if (const auto chat = peer->asChat()) {
			if (!chat->amIn()) return;
			entry.type = u"private_group"_q;
			entry.members = chat->count;
		} else {
			return;
		}

		entries.push_back(std::move(entry));
	});

	// Enumerate all broadcast channels.
	session->data().enumerateBroadcasts([&](
			not_null<ChannelData*> channel) {
		if (!channel->amIn()) return;

		ChatEntry entry;
		entry.title = channel->name();
		entry.id = channel->id.value;
		entry.username = channel->username();
		const auto isPublic = !entry.username.isEmpty();
		entry.type = isPublic
			? u"public_channel"_q : u"private_channel"_q;
		if (isPublic) {
			entry.inviteLink = u"https://t.me/"_q
				+ entry.username;
		}
		entry.members = channel->membersCount();
		entries.push_back(std::move(entry));
	});

	if (entries.empty()) {
		controller->showToast(u"No groups or channels found."_q);
		return;
	}

	// Fetch admins for private groups/channels (need invite links).
	controller->showToast(u"Fetching admin info..."_q);
	for (auto &entry : entries) {
		if (!entry.inviteLink.isEmpty()) continue; // public, skip
		if (entry.type != u"private_group"_q
				&& entry.type != u"private_channel"_q) continue;

		const auto peer = session->data().peerLoaded(
			PeerId(entry.id));
		if (!peer) continue;
		const auto channel = peer->asChannel();
		if (!channel) continue;

		auto latch = std::make_shared<TimedCountDownLatch>(1);
		auto admins = std::make_shared<QStringList>();

		crl::on_main([=] {
			session->api().request(MTPchannels_GetParticipants(
				channel->inputChannel(),
				MTP_channelParticipantsAdmins(),
				MTP_int(0),
				MTP_int(50),
				MTP_long(0)
			)).done([=](
					const MTPchannels_ChannelParticipants &result) {
				result.match([&](
						const MTPDchannels_channelParticipants &d) {
					session->data().processUsers(d.vusers());
					for (const auto &p : d.vparticipants().v) {
						p.match([&](
								const MTPDchannelParticipantCreator &c) {
							const auto uid = UserId(c.vuser_id().v);
							if (const auto user =
									session->data().userLoaded(uid)) {
								if (!user->username().isEmpty()) {
									admins->append(
										user->username());
								}
							}
						}, [&](
								const MTPDchannelParticipantAdmin &a) {
							const auto uid = UserId(a.vuser_id().v);
							if (const auto user =
									session->data().userLoaded(uid)) {
								if (!user->username().isEmpty()) {
									admins->append(
										user->username());
								}
							}
						}, [](const auto &) {});
					}
				}, [](const auto &) {});
				latch->countDown();
			}).fail([=](const MTP::Error &) {
				latch->countDown();
			}).send();
		});

		latch->await(std::chrono::seconds(10));
		entry.adminUsernames = admins->join(u";"_q);
	}

	std::ranges::sort(entries, [](const auto &a, const auto &b) {
		if (a.type != b.type) return a.type < b.type;
		return a.title < b.title;
	});

	const auto path = QFileDialog::getSaveFileName(
		nullptr,
		u"Backup Groups & Channels"_q,
		QDir::homePath() + u"/ayugram_backup.csv"_q,
		u"CSV files (*.csv)"_q);

	if (path.isEmpty()) return;

	QFile file(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
		controller->showToast(u"Failed to create file."_q);
		return;
	}

	QTextStream out(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	out.setEncoding(QStringConverter::Utf8);
#else
	out.setCodec("UTF-8");
#endif
	out << u"type,title,username,invite_link,id,members,admin_usernames\n"_q;

	int pubGroups = 0, privGroups = 0;
	int pubChannels = 0, privChannels = 0;

	for (const auto &e : entries) {
		auto title = e.title;
		title.replace(u"\""_q, u"\"\""_q);

		out << e.type << u","_q
			<< u"\""_q << title << u"\","_q
			<< e.username << u","_q
			<< e.inviteLink << u","_q
			<< e.id << u","_q
			<< e.members << u","_q
			<< e.adminUsernames << u"\n"_q;

		if (e.type == u"public_group"_q) pubGroups++;
		else if (e.type == u"private_group"_q) privGroups++;
		else if (e.type == u"public_channel"_q) pubChannels++;
		else if (e.type == u"private_channel"_q) privChannels++;
	}

	file.close();

	controller->showToast(
		u"Backup saved! %1 public groups, %2 private groups, "
		"%3 public channels, %4 private channels. "
		"Total: %5 entries."_q
			.arg(pubGroups).arg(privGroups)
			.arg(pubChannels).arg(privChannels)
			.arg(int(entries.size())));
}

void DoImportBackup(not_null<Window::SessionController*> controller) {
	const auto path = QFileDialog::getOpenFileName(
		nullptr,
		u"Import Backup"_q,
		QDir::homePath(),
		u"CSV files (*.csv)"_q);

	if (path.isEmpty()) return;

	QFile file(path);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		controller->showToast(u"Failed to open file."_q);
		return;
	}

	QTextStream in(&file);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	in.setEncoding(QStringConverter::Utf8);
#else
	in.setCodec("UTF-8");
#endif

	// Skip header.
	if (!in.atEnd()) in.readLine();

	struct JoinEntry {
		QString type;
		QString title;
		QString username;
		QString inviteLink;
		QStringList adminUsernames;
	};
	auto toJoin = std::vector<JoinEntry>();

	while (!in.atEnd()) {
		const auto line = in.readLine();
		if (line.trimmed().isEmpty()) continue;

		// Simple CSV parse.
		auto fields = QStringList();
		bool inQuote = false;
		QString current;
		for (const auto &ch : line) {
			if (ch == '"') {
				inQuote = !inQuote;
			} else if (ch == ',' && !inQuote) {
				fields.append(current);
				current.clear();
			} else {
				current += ch;
			}
		}
		fields.append(current);

		if (fields.size() < 4) continue;

		JoinEntry entry;
		entry.type = fields[0];
		entry.title = fields[1];
		entry.username = fields[2];
		entry.inviteLink = fields[3];
		if (fields.size() >= 7 && !fields[6].isEmpty()) {
			entry.adminUsernames = fields[6].split(u";"_q,
				Qt::SkipEmptyParts);
		}

		if (!entry.username.isEmpty()
				|| !entry.inviteLink.isEmpty()
				|| !entry.adminUsernames.isEmpty()) {
			toJoin.push_back(std::move(entry));
		}
	}
	file.close();

	if (toJoin.empty()) {
		controller->showToast(
			u"No joinable groups/channels in backup."_q);
		return;
	}

	const auto session = &controller->session();

	controller->show(Ui::MakeConfirmBox({
		.text = u"Join %1 groups/channels from backup?\n\n"
			"Public chats will be joined automatically.\n"
			"Private chats with invite links will request access."_q
				.arg(int(toJoin.size())),
		.confirmed = [=](Fn<void()> &&close) {
			close();
			controller->showToast(
				u"Joining groups..."_q);

			auto entriesToJoin = std::make_shared<
				std::vector<JoinEntry>>(toJoin);

			crl::async([=] {
				int joined = 0;
				int failed = 0;

				for (const auto &entry : *entriesToJoin) {
					if (!entry.username.isEmpty()) {
						// Public: resolve username + join.
						auto latch = std::make_shared<
							TimedCountDownLatch>(1);
						auto ok = std::make_shared<bool>(false);

						crl::on_main([=] {
							session->api().request(
								MTPcontacts_ResolveUsername(
									MTP_flags(0),
									MTP_string(entry.username),
									MTP_string()
							)).done([=](
									const MTPcontacts_ResolvedPeer
										&result) {
								session->data().processUsers(
									result.data().vusers());
								session->data().processChats(
									result.data().vchats());
								const auto peerId = peerFromMTP(
									result.data().vpeer());
								const auto peer =
									session->data().peer(peerId);
								const auto channel =
									peer->asChannel();
								if (channel && !channel->amIn()) {
									session->api().request(
										MTPchannels_JoinChannel(
											channel->inputChannel())
									).done([=](
										const MTPmessages_ChatInviteJoinResult &r) {
										if (r.type() == mtpc_messages_chatInviteJoinResultOk) {
											session->api().applyUpdates(
												r.c_messages_chatInviteJoinResultOk().vupdates());
										}
										*ok = true;
										latch->countDown();
									}).fail([=](
											const MTP::Error &) {
										latch->countDown();
									}).send();
								} else {
									*ok = true;
									latch->countDown();
								}
							}).fail([=](const MTP::Error &) {
								latch->countDown();
							}).send();
						});

						latch->await(std::chrono::minutes(1));
						if (*ok) joined++;
						else failed++;

					} else if (!entry.inviteLink.isEmpty()) {
						// Private with invite link.
						auto hash = entry.inviteLink;
						// Extract hash from link.
						const auto plusIdx = hash.lastIndexOf('+');
						const auto joinIdx =
							hash.lastIndexOf(u"/joinchat/"_q);
						if (plusIdx >= 0) {
							hash = hash.mid(plusIdx + 1);
						} else if (joinIdx >= 0) {
							hash = hash.mid(joinIdx + 10);
						}

						auto latch = std::make_shared<
							TimedCountDownLatch>(1);
						auto ok = std::make_shared<bool>(false);

						crl::on_main([=] {
							session->api().request(
								MTPmessages_ImportChatInvite(
									MTP_string(hash)
							)).done([=](
								const MTPmessages_ChatInviteJoinResult &r) {
								if (r.type() == mtpc_messages_chatInviteJoinResultOk) {
									session->api().applyUpdates(
										r.c_messages_chatInviteJoinResultOk().vupdates());
								}
								*ok = true;
								latch->countDown();
							}).fail([=](const MTP::Error &) {
								latch->countDown();
							}).send();
						});

						latch->await(std::chrono::minutes(1));
						if (*ok) joined++;
						else failed++;

					} else if (!entry.adminUsernames.isEmpty()) {
						// No link — message admins asking for access.
						for (const auto &adminUser
								: entry.adminUsernames) {
							auto latch = std::make_shared<
								TimedCountDownLatch>(1);

							crl::on_main([=] {
								session->api().request(
									MTPcontacts_ResolveUsername(
										MTP_flags(0),
										MTP_string(adminUser),
										MTP_string()
								)).done([=](
									const MTPcontacts_ResolvedPeer
										&result) {
									session->data().processUsers(
										result.data().vusers());
									session->data().processChats(
										result.data().vchats());
									const auto peerId =
										peerFromMTP(
											result.data().vpeer());
									const auto peer =
										session->data().peer(
											peerId);
									const auto history =
										session->data().history(
											peer);

									auto action =
										Api::SendAction(history);
									action.clearDraft = false;
									auto msg =
										Api::MessageToSend(
											action);
									msg.textWithTags.text =
										u"Hi! I previously had "
										"access to the group "
										"\"%1\". Could you "
										"please send me an "
										"invite link so I can "
										"rejoin? Thank you!"_q
											.arg(entry.title);
									session->api().sendMessage(
										std::move(msg));

									latch->countDown();
								}).fail([=](const MTP::Error &) {
									latch->countDown();
								}).send();
							});

							latch->await(
								std::chrono::seconds(30));
							std::this_thread::sleep_for(
								std::chrono::seconds(5));
						}
						// Count as "joined" since we contacted
						// the admins.
						joined++;
					}

					// Rate limit to avoid FLOOD_WAIT.
					std::this_thread::sleep_for(
						std::chrono::seconds(3));
				}

				crl::on_main([=] {
					controller->showToast(
						u"Import complete! Joined: %1 | Failed: %2"_q
							.arg(joined).arg(failed));
				});
			});
		},
		.confirmText = u"Join All"_q,
	}));
}

void BuildOtherThings(SectionBuilder &builder) {
	const auto controller = builder.controller();

	builder.addSkip();
	builder.addButton({
		.id = u"ayu/registerUrlScheme"_q,
		.title = tr::ayu_RegisterURLScheme(),
		.icon = { &st::menuIconLink },
		.onClick = [=] {
			Core::Application::RegisterUrlScheme();
			controller->showToast(tr::lng_box_done(tr::now));
		},
	});
	builder.addButton({
		.id = u"ayu/backupGroups"_q,
		.title = rpl::single(u"Backup Groups & Channels"_q),
		.icon = { &st::menuIconExport },
		.onClick = [=] {
			DoBackupGroups(controller);
		},
	});
	builder.addButton({
		.id = u"ayu/importBackup"_q,
		.title = rpl::single(u"Import Backup"_q),
		.icon = { &st::menuIconInvite },
		.onClick = [=] {
			DoImportBackup(controller);
		},
	});
	builder.addButton({
		.id = u"ayu/bulkTransfer"_q,
		.title = rpl::single(u"Transfer / clone groups in bulk..."_q),
		.icon = { &st::menuIconInvite },
		.onClick = [=] {
			// Vgram: transfer ownership of (or clone and transfer) many
			// groups/channels to another account logged in this Vgram.
			VgramTransfer::ShowBulkTransferBox(
				controller,
				nullptr,
				VgramTransfer::JobMode::Transfer);
		},
	});
	builder.addButton({
		.id = u"ayu/bulkDownload"_q,
		.title = rpl::single(u"Download media from chats in bulk..."_q),
		.icon = { &st::menuIconDownload },
		.onClick = [=] {
			// Vgram: save every photo/video/document of many groups and
			// channels to disk, one folder per chat.
			VgramDownload::ShowBulkDownloadBox(controller, nullptr);
		},
	});
	builder.addSkip();
	builder.addButton({
		.id = u"ayu/reconnectMedia"_q,
		.title = rpl::single(u"Reconnect & resume downloads"_q),
		.icon = { &st::menuIconRestore },
		.onClick = [=] {
			// Vgram: one-click recovery for stuck media connections.
			// Re-initializes every datacenter connection of this account
			// (main, upload and download sessions); pending downloads are
			// resent automatically once the sessions are back.
			auto &instance = controller->session().mtp();
			for (auto dcId = 1; dcId <= 5; ++dcId) {
				instance.reInitConnection(dcId);
			}
			instance.restart();
			controller->showToast(
				u"Reconnecting to Telegram, downloads will resume."_q);
		},
	});
	builder.addButton({
		.id = u"ayu/resetSettings"_q,
		.title = tr::ayu_ResetSettings(),
		.icon = { &st::menuIconRestore },
		.onClick = [=] {
			controller->show(Ui::MakeConfirmBox({
				.text = tr::ayu_ResetSettingsConfirmation(tr::rich),
				.confirmed = [=](Fn<void()> &&close) {
					AyuSettings::reset();
					controller->showToast(tr::lng_box_done(tr::now));
					close();
				},
				.confirmText = tr::lng_box_yes(),
			}));
		},
	});
	builder.addSkip();
}

const auto kMeta = BuildHelper({
	.id = AyuOther::Id(),
	.parentId = AyuMain::Id(),
	.title = &tr::ayu_CategoryOther,
	.icon = &st::menuIconFave,
}, [](SectionBuilder &builder) {
	auto ayu = AyuSectionBuilder(builder);

	builder.addSkip();
	BuildDonations(builder);
	BuildCrashReporting(builder, ayu);
	VgramVps::BuildSettingsSection(builder, ayu);
	BuildOtherThings(builder);
});

} // namespace

rpl::producer<QString> AyuOther::title() {
	return tr::ayu_CategoryOther();
}

AyuOther::AyuOther(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuOther::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type AyuOtherId() {
	return AyuOther::Id();
}

} // namespace Settings
