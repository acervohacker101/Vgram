// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_msg_id.h"
#include "ui/text/text_entity.h"

#include <optional>

class HistoryItem;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class Show;
} // namespace Ui

namespace AyuCopy {

struct Language {
	QString code;
	QString name;
};

[[nodiscard]] const std::vector<Language> &Languages();
[[nodiscard]] QString LanguageName(const QString &code);
[[nodiscard]] QString LastLanguageCode();
void SetLastLanguageCode(const QString &code);

void ShowLanguageBox(
	std::shared_ptr<Ui::Show> show,
	const QString &selected,
	Fn<void(QString code)> chosen);

struct FileProgress {
	QString name;
	int64 done = 0;
	int64 total = 0;
	int64 bytesPerSecond = 0;
};

[[nodiscard]] QString FormatBytes(int64 bytes);

struct CopyOptions {
	QString translateTo;
	// Vgram agent: replaces every caption/text with this one (put on the
	// first media unit; other texts are dropped). Skips translation.
	std::optional<TextWithEntities> captionOverride;
	bool dropCaptions = false;
	bool allowDiskFallback = true;
	Fn<bool()> cancelled;
	Fn<void()> checkpoint;
	Fn<void(int messages)> progress;
	Fn<void(const FileProgress &)> fileProgress;
	Fn<void(const QString &)> log;
};

struct CopyResult {
	int sent = 0;
	int failed = 0;
	int skipped = 0;
	int relayed = 0;
};

// Both must be called from a background thread.
[[nodiscard]] TextWithEntities TranslateSync(
	not_null<Main::Session*> session,
	const TextWithEntities &text,
	const QString &to,
	const Fn<bool()> &cancelled = nullptr);

CopyResult CopyItemsSync(
	not_null<Main::Session*> session,
	const std::vector<not_null<HistoryItem*>> &items,
	not_null<PeerData*> destPeer,
	MsgId destTopicRootId,
	const CopyOptions &options);

// Must be called from the main thread.
void CopyItemsAsync(
	not_null<Main::Session*> session,
	const std::vector<not_null<HistoryItem*>> &items,
	not_null<PeerData*> destPeer,
	MsgId destTopicRootId,
	CopyOptions options,
	Fn<void(CopyResult)> done);

} // namespace AyuCopy
