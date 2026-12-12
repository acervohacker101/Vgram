// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/forward/copy_forward.h"

#include "api/api_common.h"
#include "api/api_media.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "ayu/features/forward/ayu_forward.h"
#include "ayu/features/forward/ayu_sync.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_forum_topic.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "media/streaming/media_streaming_loader_mtproto.h"
#include "mtproto/facade.h"
#include "mtproto/mtp_instance.h"
#include "mtproto/sender.h"
#include "settings/settings_common.h"
#include "storage/download_manager_mtproto.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "styles/style_settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <thread>

namespace AyuCopy {
namespace {

constexpr auto kWaitStep = std::chrono::milliseconds(200);
constexpr auto kRequestTimeout = std::chrono::hours(3);
constexpr auto kRelayTimeout = std::chrono::hours(12);
constexpr auto kTranslateTimeout = std::chrono::seconds(45);
constexpr auto kBetweenUnitsDelay = std::chrono::milliseconds(900);

constexpr auto kDownloadPart = Media::Streaming::Loader::kPartSize;
constexpr auto kUploadPart = int64(512 * 1024);
constexpr auto kBigFileFrom = int64(10 * 1024 * 1024);
constexpr auto kMaxBuffered = int64(6 * 1024 * 1024);
constexpr auto kUploadDcIndexFrom = 8;
constexpr auto kUploadDcIndexCount = 4;
constexpr auto kUploadPartRetries = 4;
constexpr auto kRelayStallTimeout = crl::time(120 * 1000);
constexpr auto kProgressReportInterval = crl::time(250);

constexpr auto kGoogleTranslateUrl
	= "https://translate-pa.googleapis.com/v1/translateHtml";
constexpr auto kGoogleApiKey = "AIzaSyATBXajvzQLTDHEQbcpq0Ihe0vWDHmO520";
constexpr auto kGoogleTimeoutMs = 20000;
constexpr auto kGoogleAttempts = 3;

constexpr auto kUploadSessionsIdleStop = crl::time(60 * 1000);

QString gLastLanguage;
int gActiveRelays = 0;
crl::time gLastRelayFinished = 0;

void RelayStarted() {
	++gActiveRelays;
}

void RelayFinished(not_null<Main::Session*> session) {
	--gActiveRelays;
	gLastRelayFinished = crl::now();
	base::call_delayed(kUploadSessionsIdleStop + 1000, session, [=] {
		const auto idle = crl::now() - gLastRelayFinished;
		if (gActiveRelays > 0 || idle < kUploadSessionsIdleStop) {
			return;
		}
		for (auto i = 0; i != kUploadDcIndexCount; ++i) {
			session->mtp().stopSession(
				MTP::uploadDcId(kUploadDcIndexFrom + i));
		}
	});
}

struct Outcome {
	bool ok = false;
	QString error;
};

[[nodiscard]] bool WaitFor(
		TimedCountDownLatch &latch,
		std::chrono::milliseconds timeout,
		const Fn<bool()> &cancelled) {
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	while (true) {
		if (latch.await(kWaitStep)) {
			return true;
		} else if (cancelled && cancelled()) {
			return false;
		} else if (std::chrono::steady_clock::now() >= deadline) {
			return false;
		}
	}
}

[[nodiscard]] Outcome RunSync(
		const Fn<bool()> &cancelled,
		Fn<void(Fn<void(Outcome)>)> start) {
	struct State {
		TimedCountDownLatch latch{ 1 };
		Outcome outcome;
	};
	const auto state = std::make_shared<State>();
	crl::on_main([=] {
		start([=](Outcome outcome) {
			state->outcome = std::move(outcome);
			state->latch.countDown();
		});
	});
	if (!WaitFor(state->latch, kRequestTimeout, cancelled)) {
		return { false, u"LOCAL_TIMEOUT"_q };
	}
	return state->outcome;
}

// ---------------------------------------------------------------------
// Text <-> flat HTML, in the form Google's translateHtml understands:
// every formatted run becomes <a i=N>run</a>, N indexes a segment table.
// Segments that must not be translated (urls, mentions, code, ...) are
// restored from the original text whatever the translator returned.
// ---------------------------------------------------------------------

[[nodiscard]] bool IsAtomic(EntityType type) {
	switch (type) {
	case EntityType::Url:
	case EntityType::Email:
	case EntityType::Hashtag:
	case EntityType::Cashtag:
	case EntityType::Mention:
	case EntityType::MentionName:
	case EntityType::CustomEmoji:
	case EntityType::BotCommand:
	case EntityType::MediaTimestamp:
	case EntityType::Phone:
	case EntityType::BankCard:
	case EntityType::Code:
	case EntityType::Pre:
	case EntityType::FormattedDate:
		return true;
	default:
		return false;
	}
}

struct Range {
	int from = 0;
	int till = 0;
	int index = 0;
	bool atomic = false;
};

struct Segment {
	int from = 0;
	int till = 0;
	std::vector<int> entities;
	int atomicOwner = -1;
};

struct HtmlSource {
	QString html;
	std::vector<Segment> segments;
	std::vector<Range> ranges;
};

[[nodiscard]] QString EscapeHtml(QStringView text) {
	auto result = QString();
	result.reserve(text.size() + 16);
	for (const auto ch : text) {
		if (ch == u'&') {
			result += u"&amp;"_q;
		} else if (ch == u'<') {
			result += u"&lt;"_q;
		} else if (ch == u'>') {
			result += u"&gt;"_q;
		} else if (ch == u'\n') {
			result += u"<br>"_q;
		} else if (ch != u'\r') {
			result += ch;
		}
	}
	return result;
}

[[nodiscard]] HtmlSource ToHtml(const TextWithEntities &text) {
	auto result = HtmlSource();
	const auto size = int(text.text.size());
	auto &all = result.ranges;
	for (auto i = 0; i != int(text.entities.size()); ++i) {
		const auto &entity = text.entities[i];
		const auto from = std::clamp(entity.offset(), 0, size);
		const auto till = std::clamp(
			entity.offset() + entity.length(),
			0,
			size);
		if (till > from) {
			all.push_back({ from, till, i, IsAtomic(entity.type()) });
		}
	}
	for (const auto &atomic : all) {
		if (!atomic.atomic) {
			continue;
		}
		for (auto &other : all) {
			if (other.atomic) {
				continue;
			}
			if (other.from > atomic.from && other.from < atomic.till) {
				other.from = atomic.from;
			}
			if (other.till > atomic.from && other.till < atomic.till) {
				other.till = atomic.till;
			}
		}
	}
	const auto insideAtomic = [&](const Range &range) {
		for (const auto &atomic : all) {
			if (!atomic.atomic || atomic.index == range.index) {
				continue;
			}
			const auto inside = (atomic.from <= range.from)
				&& (range.till <= atomic.till);
			const auto same = (atomic.from == range.from)
				&& (atomic.till == range.till);
			if (inside
				&& (!same || (range.atomic && atomic.index < range.index))) {
				return true;
			}
		}
		return false;
	};
	auto emitted = std::vector<Range>();
	for (const auto &range : all) {
		if (!insideAtomic(range)) {
			emitted.push_back(range);
		}
	}
	auto bounds = std::vector<int>{ 0, size };
	for (const auto &range : emitted) {
		bounds.push_back(range.from);
		bounds.push_back(range.till);
	}
	ranges::sort(bounds);
	bounds.erase(std::unique(bounds.begin(), bounds.end()), bounds.end());

	for (auto i = 0; i + 1 < int(bounds.size()); ++i) {
		const auto from = bounds[i];
		const auto till = bounds[i + 1];
		auto segment = Segment{ .from = from, .till = till };
		for (const auto &range : emitted) {
			if (range.from <= from && till <= range.till) {
				segment.entities.push_back(range.index);
				if (range.atomic) {
					segment.atomicOwner = range.index;
				}
			}
		}
		const auto part = QStringView(text.text).mid(from, till - from);
		if (segment.entities.empty()) {
			result.html += EscapeHtml(part);
		} else {
			result.html += u"<a i=%1>"_q.arg(int(result.segments.size()))
				+ EscapeHtml(part)
				+ u"</a>"_q;
			result.segments.push_back(std::move(segment));
		}
	}
	return result;
}

[[nodiscard]] QString DecodeHtmlEntity(const QString &name) {
	if (name == u"amp"_q) {
		return u"&"_q;
	} else if (name == u"lt"_q) {
		return u"<"_q;
	} else if (name == u"gt"_q) {
		return u">"_q;
	} else if (name == u"quot"_q) {
		return u"\""_q;
	} else if (name == u"apos"_q) {
		return u"'"_q;
	} else if (name == u"nbsp"_q) {
		return u" "_q;
	} else if (name.startsWith(u'#')) {
		auto ok = false;
		const auto hex = (name.size() > 1)
			&& (name[1] == u'x' || name[1] == u'X');
		const auto code = hex
			? name.mid(2).toUInt(&ok, 16)
			: name.mid(1).toUInt(&ok, 10);
		if (ok && code > 0 && code < 0x10000) {
			return QString(QChar(ushort(code)));
		} else if (ok && code <= 0x10FFFF) {
			return QString(QChar(QChar::highSurrogate(code)))
				+ QChar(QChar::lowSurrogate(code));
		}
	}
	return QString();
}

[[nodiscard]] QString DecodeHtmlText(const QString &text) {
	auto result = QString();
	result.reserve(text.size());
	for (auto i = 0; i < text.size();) {
		if (text[i] == u'&') {
			const auto end = text.indexOf(u';', i + 1);
			if (end > i && end - i <= 10) {
				const auto decoded = DecodeHtmlEntity(
					text.mid(i + 1, end - i - 1));
				if (!decoded.isEmpty()) {
					result += decoded;
					i = end + 1;
					continue;
				}
			}
		}
		result += text[i];
		++i;
	}
	return result;
}

[[nodiscard]] TextWithEntities FromHtml(
		const QString &html,
		const HtmlSource &source,
		const TextWithEntities &original) {
	struct Fragment {
		int entity = 0;
		int from = 0;
		int till = 0;
	};
	auto out = QString();
	auto fragments = std::vector<Fragment>();
	auto riders = EntitiesInText();
	auto atomicDone = base::flat_set<int>();
	auto open = -1;
	auto openFrom = 0;
	auto skipSpaces = false;

	const auto closeSegment = [&] {
		if (open < 0 || open >= int(source.segments.size())) {
			open = -1;
			return;
		}
		const auto &segment = source.segments[open];
		openFrom = std::min(openFrom, int(out.size()));
		if (segment.atomicOwner >= 0) {
			out.truncate(openFrom);
			if (atomicDone.emplace(open).second) {
				out += original.text.mid(
					segment.from,
					segment.till - segment.from);
				const auto shift = openFrom - segment.from;
				for (const auto &range : source.ranges) {
					const auto inside = (segment.from <= range.from)
						&& (range.till <= segment.till);
					if (inside
						&& !ranges::contains(segment.entities, range.index)) {
						const auto &entity = original.entities[range.index];
						riders.push_back(EntityInText(
							entity.type(),
							range.from + shift,
							range.till - range.from,
							entity.data()));
					}
				}
			}
		}
		if (int(out.size()) > openFrom) {
			for (const auto index : segment.entities) {
				fragments.push_back({ index, openFrom, int(out.size()) });
			}
		}
		open = -1;
	};
	const auto appendText = [&](QString text) {
		if (open >= 0
			&& open < int(source.segments.size())
			&& source.segments[open].atomicOwner >= 0) {
			return;
		}
		if (skipSpaces) {
			auto i = 0;
			while (i < text.size()
				&& (text[i] == u' ' || text[i] == u'\t')) {
				++i;
			}
			text = text.mid(i);
			if (text.isEmpty()) {
				return;
			}
			skipSpaces = false;
		}
		out += text;
	};
	const auto appendNewline = [&] {
		if (open >= 0
			&& open < int(source.segments.size())
			&& source.segments[open].atomicOwner >= 0) {
			return;
		}
		while (!out.isEmpty()
			&& (out.back() == u' ' || out.back() == u'\t')) {
			out.chop(1);
		}
		out += u'\n';
		skipSpaces = true;
	};

	static const auto IndexRegExp = QRegularExpression(
		u"\\bi\\s*=\\s*[\"']?(\\d+)"_q);
	for (auto i = 0; i < html.size();) {
		if (html[i] == u'<') {
			const auto end = html.indexOf(u'>', i + 1);
			if (end < 0) {
				appendText(DecodeHtmlText(html.mid(i)));
				break;
			}
			const auto tag = html.mid(i + 1, end - i - 1)
				.trimmed()
				.toLower();
			i = end + 1;
			if (tag.startsWith(u"br"_q)) {
				appendNewline();
			} else if (tag.startsWith(u"/a"_q)) {
				closeSegment();
			} else if (tag == u"a"_q || tag.startsWith(u"a "_q)) {
				closeSegment();
				const auto match = IndexRegExp.match(tag);
				if (match.hasMatch()) {
					open = match.captured(1).toInt();
					openFrom = int(out.size());
				}
			}
			continue;
		}
		auto next = html.indexOf(u'<', i);
		if (next < 0) {
			next = html.size();
		}
		appendText(DecodeHtmlText(html.mid(i, next - i)));
		i = next;
	}
	closeSegment();

	ranges::sort(fragments, [](const Fragment &a, const Fragment &b) {
		return std::tie(a.entity, a.from) < std::tie(b.entity, b.from);
	});
	auto result = TextWithEntities{ .text = out };
	const auto size = int(out.size());
	for (auto i = 0; i < int(fragments.size());) {
		auto merged = fragments[i];
		auto j = i + 1;
		while (j < int(fragments.size())
			&& fragments[j].entity == merged.entity
			&& fragments[j].from <= merged.till) {
			merged.till = std::max(merged.till, fragments[j].till);
			++j;
		}
		i = j;
		merged.from = std::clamp(merged.from, 0, size);
		merged.till = std::clamp(merged.till, 0, size);
		if (merged.till > merged.from) {
			const auto &entity = original.entities[merged.entity];
			result.entities.push_back(EntityInText(
				entity.type(),
				merged.from,
				merged.till - merged.from,
				entity.data()));
		}
	}
	for (const auto &rider : riders) {
		if (rider.offset() >= 0
			&& rider.offset() + rider.length() <= size) {
			result.entities.push_back(rider);
		}
	}
	ranges::stable_sort(
		result.entities,
		[](const EntityInText &a, const EntityInText &b) {
			return (a.offset() < b.offset())
				|| (a.offset() == b.offset() && a.length() > b.length());
		});
	TextUtilities::Trim(result);
	return result;
}

void EnsureLinksKept(
		const TextWithEntities &original,
		TextWithEntities &translated) {
	auto urls = QStringList();
	for (const auto &entity : original.entities) {
		if (entity.type() == EntityType::CustomUrl) {
			urls.push_back(entity.data());
		} else if (entity.type() == EntityType::Url) {
			urls.push_back(
				original.text.mid(entity.offset(), entity.length()));
		}
	}
	auto missing = QStringList();
	for (const auto &url : urls) {
		if (url.isEmpty() || missing.contains(url)) {
			continue;
		}
		auto kept = translated.text.contains(url, Qt::CaseInsensitive);
		for (const auto &entity : translated.entities) {
			if (kept) {
				break;
			}
			kept = (entity.type() == EntityType::CustomUrl)
				&& (entity.data() == url);
		}
		if (!kept) {
			missing.push_back(url);
		}
	}
	for (const auto &url : missing) {
		translated.text += u"\n"_q + url;
	}
}

// ---------------------------------------------------------------------
// Translation backends.
// ---------------------------------------------------------------------

[[nodiscard]] QNetworkAccessManager *NetworkManager() {
	static const auto result = new QNetworkAccessManager();
	return result;
}

void GoogleTranslateHtmlOnMain(
		const QString &html,
		const QString &to,
		Fn<void(QString)> done) {
	auto texts = QJsonArray();
	texts.append(html);
	auto payload = QJsonArray();
	payload.append(texts);
	payload.append(u"auto"_q);
	payload.append(to);
	auto root = QJsonArray();
	root.append(payload);
	root.append(u"wt_lib"_q);
	const auto body = QJsonDocument(root).toJson(QJsonDocument::Compact);

	auto request = QNetworkRequest(
		QUrl(QString::fromLatin1(kGoogleTranslateUrl)));
	request.setHeader(
		QNetworkRequest::UserAgentHeader,
		u"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"_q
			+ u" (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"_q);
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json+protobuf"_q);
	request.setRawHeader("Accept", "application/json");
	request.setRawHeader("X-Goog-Api-Key", QByteArray(kGoogleApiKey));

	const auto reply = NetworkManager()->post(request, body);
	const auto timer = new QTimer(reply);
	timer->setSingleShot(true);
	QObject::connect(timer, &QTimer::timeout, reply, [=] {
		reply->abort();
	});
	timer->start(kGoogleTimeoutMs);

	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		timer->stop();
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			done(QString());
			return;
		}
		const auto document = QJsonDocument::fromJson(reply->readAll());
		if (!document.isArray()) {
			done(QString());
			return;
		}
		const auto first = document.array().at(0);
		if (first.isString()) {
			done(first.toString());
		} else if (first.isArray() && first.toArray().at(0).isString()) {
			done(first.toArray().at(0).toString());
		} else {
			done(QString());
		}
	});
}

[[nodiscard]] std::optional<TextWithEntities> TranslateWithGoogle(
		const TextWithEntities &text,
		const QString &to,
		const Fn<bool()> &cancelled) {
	const auto source = std::make_shared<HtmlSource>(ToHtml(text));
	for (auto attempt = 0; attempt != kGoogleAttempts; ++attempt) {
		if (cancelled && cancelled()) {
			return std::nullopt;
		}
		struct State {
			TimedCountDownLatch latch{ 1 };
			QString html;
		};
		const auto state = std::make_shared<State>();
		crl::on_main([=] {
			GoogleTranslateHtmlOnMain(source->html, to, [=](QString html) {
				state->html = std::move(html);
				state->latch.countDown();
			});
		});
		if (WaitFor(state->latch, kTranslateTimeout, cancelled)
			&& !state->html.trimmed().isEmpty()) {
			auto result = FromHtml(state->html, *source, text);
			if (!result.text.trimmed().isEmpty()) {
				return result;
			}
		}
		std::this_thread::sleep_for(
			std::chrono::milliseconds(700 * (attempt + 1)));
	}
	return std::nullopt;
}

[[nodiscard]] std::optional<TextWithEntities> TranslateWithTelegram(
		not_null<Main::Session*> session,
		const TextWithEntities &text,
		const QString &to,
		const Fn<bool()> &cancelled) {
	struct State {
		TimedCountDownLatch latch{ 1 };
		std::optional<TextWithEntities> result;
	};
	const auto state = std::make_shared<State>();
	crl::on_main([=] {
		using Flag = MTPmessages_TranslateText::Flag;
		session->api().request(MTPmessages_TranslateText(
			MTP_flags(Flag::f_text),
			MTP_inputPeerEmpty(),
			MTPVector<MTPint>(),
			MTP_vector<MTPTextWithEntities>(1, MTP_textWithEntities(
				MTP_string(text.text),
				Api::EntitiesToMTP(
					session,
					text.entities,
					Api::ConvertOption::SkipLocal))),
			MTP_string(to),
			MTPstring()
		)).done([=](const MTPmessages_TranslatedText &result) {
			const auto &list = result.data().vresult().v;
			if (!list.isEmpty()) {
				state->result = Api::ParseTextWithEntities(
					session,
					list.front());
			}
			state->latch.countDown();
		}).fail([=] {
			state->latch.countDown();
		}).send();
	});
	if (!WaitFor(state->latch, kTranslateTimeout, cancelled)) {
		return std::nullopt;
	}
	if (state->result && state->result->text.trimmed().isEmpty()) {
		return std::nullopt;
	}
	return state->result;
}

// ---------------------------------------------------------------------
// In-memory relay: download parts over MTProto and upload them right away
// as parts of a new file. Nothing is ever written to disk.
// ---------------------------------------------------------------------

class Relay final : public base::has_weak_ptr {
public:
	struct Result {
		bool ok = false;
		MTPInputFile file;
		int64 size = 0;
		QString error;
	};

	Relay(
		not_null<Main::Session*> session,
		const StorageFileLocation &location,
		Data::FileOrigin origin,
		int64 size,
		const QString &name,
		Fn<void(Result)> done,
		Fn<void(const FileProgress &)> progress);

	void start();

private:
	void requestMore();
	void partReceived(Media::Streaming::LoadedPart &&part);
	void assemble();
	void cutUploadParts();
	void uploadPart(int index, QByteArray bytes, int attempt);
	void partUploaded(int bytes);
	void report(bool force);
	void checkFinished();
	void finish(Result result);
	void fail(const QString &error);

	[[nodiscard]] int64 buffered() const;

	const not_null<Main::Session*> _session;
	const int64 _size = 0;
	const bool _big = false;
	const QString _name;
	const uint64 _fileId = 0;
	const int _totalParts = 0;
	Fn<void(Result)> _done;
	Fn<void(const FileProgress &)> _progress;
	crl::time _started = 0;
	crl::time _lastReport = 0;

	MTP::Sender _api;
	std::unique_ptr<Media::Streaming::LoaderMtproto> _loader;
	base::flat_set<int64> _outstanding;
	base::flat_map<int64, QByteArray> _received;
	QByteArray _buffer;
	QCryptographicHash _md5;
	int64 _nextRequestOffset = 0;
	int64 _assembleOffset = 0;
	int64 _uploadingBytes = 0;
	int _uploadingParts = 0;
	int _nextPartIndex = 0;
	bool _eof = false;
	bool _finished = false;

	base::Timer _watchdog;
	rpl::lifetime _lifetime;

};

Relay::Relay(
	not_null<Main::Session*> session,
	const StorageFileLocation &location,
	Data::FileOrigin origin,
	int64 size,
	const QString &name,
	Fn<void(Result)> done,
	Fn<void(const FileProgress &)> progress)
: _session(session)
, _size(size)
, _big(size > kBigFileFrom)
, _name(name)
, _fileId(base::RandomValue<uint64>())
, _totalParts(int((size + kUploadPart - 1) / kUploadPart))
, _done(std::move(done))
, _progress(std::move(progress))
, _api(&session->mtp())
, _loader(std::make_unique<Media::Streaming::LoaderMtproto>(
	&session->downloader(),
	location,
	size,
	origin))
, _md5(QCryptographicHash::Md5)
, _watchdog([=] { fail(u"RELAY_STALLED"_q); }) {
}

void Relay::start() {
	_started = crl::now();
	report(true);
	_loader->parts(
	) | rpl::on_next([=](Media::Streaming::LoadedPart part) {
		partReceived(std::move(part));
	}, _lifetime);
	_watchdog.callOnce(kRelayStallTimeout);
	requestMore();
}

int64 Relay::buffered() const {
	return int64(_outstanding.size() + _received.size()) * kDownloadPart
		+ _buffer.size()
		+ _uploadingBytes;
}

void Relay::requestMore() {
	if (_finished || _eof) {
		return;
	}
	while (buffered() < kMaxBuffered) {
		if (_size > 0) {
			if (_nextRequestOffset >= _size) {
				return;
			}
		} else if (!_outstanding.empty() || !_received.empty()) {
			return;
		}
		const auto offset = _nextRequestOffset;
		_nextRequestOffset += kDownloadPart;
		_outstanding.emplace(offset);
		_loader->load(offset);
	}
}

void Relay::partReceived(Media::Streaming::LoadedPart &&part) {
	if (_finished) {
		return;
	} else if (part.offset == Media::Streaming::LoadedPart::kFailedOffset) {
		fail(u"RELAY_DOWNLOAD_FAILED"_q);
		return;
	} else if (!_outstanding.remove(part.offset)) {
		return;
	}
	_watchdog.callOnce(kRelayStallTimeout);
	_received.emplace(part.offset, std::move(part.bytes));
	assemble();
	if (!_finished) {
		requestMore();
		checkFinished();
	}
}

void Relay::assemble() {
	while (!_eof) {
		const auto i = _received.find(_assembleOffset);
		if (i == end(_received)) {
			break;
		}
		const auto bytes = std::move(i->second);
		_received.erase(i);
		const auto expected = (_size > 0)
			? std::min(kDownloadPart, _size - _assembleOffset)
			: kDownloadPart;
		const auto shorter = (_size > 0) && (bytes.size() < expected);
		if (_size > 0
			&& (bytes.size() > expected || (shorter && _big))) {
			fail(u"RELAY_BAD_PART_SIZE"_q);
			return;
		}
		if (!_big) {
			_md5.addData(bytes);
		}
		_buffer.append(bytes);
		_assembleOffset += bytes.size();
		if (shorter
			|| ((_size > 0)
				? (_assembleOffset >= _size)
				: (bytes.size() < kDownloadPart))) {
			_eof = true;
		}
		if (!_size && _assembleOffset > kBigFileFrom) {
			fail(u"RELAY_UNKNOWN_SIZE_TOO_BIG"_q);
			return;
		}
		cutUploadParts();
	}
	if (_eof) {
		cutUploadParts();
	}
}

void Relay::cutUploadParts() {
	while (_buffer.size() >= kUploadPart
		|| (_eof && !_buffer.isEmpty())) {
		const auto take = int(std::min(int64(_buffer.size()), kUploadPart));
		auto bytes = _buffer.left(take);
		_buffer.remove(0, take);
		uploadPart(_nextPartIndex++, std::move(bytes), 0);
	}
}

void Relay::uploadPart(int index, QByteArray bytes, int attempt) {
	if (_finished) {
		return;
	}
	if (!attempt) {
		_uploadingBytes += bytes.size();
		++_uploadingParts;
	}
	const auto dcId = MTP::uploadDcId(
		kUploadDcIndexFrom + (index % kUploadDcIndexCount));
	const auto done = [=](const MTPBool &result) {
		if (mtpIsTrue(result)) {
			partUploaded(bytes.size());
		} else {
			fail(u"RELAY_UPLOAD_REJECTED"_q);
		}
	};
	const auto failed = [=](const MTP::Error &error) {
		if (attempt + 1 >= kUploadPartRetries) {
			fail(u"RELAY_UPLOAD_"_q + error.type());
			return;
		}
		base::call_delayed(1500 * (attempt + 1), this, [=] {
			uploadPart(index, bytes, attempt + 1);
		});
	};
	if (_big) {
		_api.request(MTPupload_SaveBigFilePart(
			MTP_long(_fileId),
			MTP_int(index),
			MTP_int(_totalParts),
			MTP_bytes(bytes)
		)).done(done).fail(failed).toDC(dcId).send();
	} else {
		_api.request(MTPupload_SaveFilePart(
			MTP_long(_fileId),
			MTP_int(index),
			MTP_bytes(bytes)
		)).done(done).fail(failed).toDC(dcId).send();
	}
}

void Relay::partUploaded(int bytes) {
	if (_finished) {
		return;
	}
	_watchdog.callOnce(kRelayStallTimeout);
	_uploadingBytes -= bytes;
	--_uploadingParts;
	report(false);
	requestMore();
	checkFinished();
}

void Relay::report(bool force) {
	if (!_progress) {
		return;
	}
	const auto now = crl::now();
	if (!force && now - _lastReport < kProgressReportInterval) {
		return;
	}
	_lastReport = now;
	const auto uploaded = int64(_nextPartIndex) * kUploadPart
		- _uploadingBytes
		- int64(_buffer.size());
	const auto done = std::clamp(uploaded, int64(0), _size > 0 ? _size : uploaded);
	const auto elapsed = now - _started;
	_progress({
		.name = _name,
		.done = done,
		.total = _size,
		.bytesPerSecond = (elapsed > 500) ? (done * 1000 / elapsed) : 0,
	});
}

void Relay::checkFinished() {
	if (_finished || !_eof || _uploadingParts > 0 || !_buffer.isEmpty()) {
		return;
	} else if (!_nextPartIndex) {
		fail(u"RELAY_EMPTY_FILE"_q);
		return;
	} else if (_big && _nextPartIndex != _totalParts) {
		fail(u"RELAY_PARTS_MISMATCH"_q);
		return;
	}
	finish({
		.ok = true,
		.file = (_big
			? MTP_inputFileBig(
				MTP_long(_fileId),
				MTP_int(_nextPartIndex),
				MTP_string(_name))
			: MTP_inputFile(
				MTP_long(_fileId),
				MTP_int(_nextPartIndex),
				MTP_string(_name),
				MTP_bytes(_md5.result().toHex()))),
		.size = _assembleOffset,
	});
}

void Relay::fail(const QString &error) {
	finish({ .ok = false, .error = error });
}

void Relay::finish(Result result) {
	if (_finished) {
		return;
	}
	_finished = true;
	_watchdog.cancel();
	_lifetime.destroy();
	_loader->stop();
	if (const auto done = base::take(_done)) {
		done(std::move(result));
	}
}

[[nodiscard]] Relay::Result RelaySync(
		not_null<Main::Session*> session,
		const StorageFileLocation &location,
		Data::FileOrigin origin,
		int64 size,
		const QString &name,
		const Fn<bool()> &cancelled,
		Fn<void(const FileProgress &)> progress = nullptr) {
	struct State {
		std::unique_ptr<Relay> relay;
		TimedCountDownLatch latch{ 1 };
		Relay::Result result;
	};
	const auto state = std::make_shared<State>();
	crl::on_main([=] {
		RelayStarted();
		state->relay = std::make_unique<Relay>(
			session,
			location,
			origin,
			size,
			name,
			[=](Relay::Result result) {
				state->result = std::move(result);
				crl::on_main([=] {
					if (base::take(state->relay)) {
						RelayFinished(session);
					}
					state->latch.countDown();
				});
			},
			progress);
		state->relay->start();
	});
	if (!WaitFor(state->latch, kRelayTimeout, cancelled)) {
		crl::on_main_sync([&] {
			if (base::take(state->relay)) {
				RelayFinished(session);
			}
		});
		return { .ok = false, .error = u"RELAY_CANCELLED"_q };
	}
	return state->result;
}

// ---------------------------------------------------------------------
// Snapshot of the source messages, taken on the main thread.
// ---------------------------------------------------------------------

enum class Kind {
	Skip,
	Text,
	Photo,
	Document,
	Unsupported,
};

struct Entry {
	FullMsgId id;
	Kind kind = Kind::Skip;
	TextWithEntities text;
	uint64 groupId = 0;
	bool invert = false;
	bool spoiler = false;
	PhotoData *photo = nullptr;
	DocumentData *document = nullptr;
};

[[nodiscard]] Entry SnapshotItem(not_null<HistoryItem*> item) {
	auto result = Entry{
		.id = item->fullId(),
		.text = item->originalText(),
		.groupId = item->groupId().value,
		.invert = item->invertMedia(),
	};
	if (item->isService()) {
		return result;
	}
	const auto media = item->media();
	if (!media || media->webpage()) {
		result.kind = result.text.text.trimmed().isEmpty()
			? Kind::Skip
			: Kind::Text;
	} else if (media->ttlSeconds()) {
		result.kind = Kind::Unsupported;
	} else if (dynamic_cast<Data::MediaPhoto*>(media) && media->photo()) {
		result.kind = Kind::Photo;
		result.photo = media->photo();
		result.spoiler = media->hasSpoiler();
	} else if (dynamic_cast<Data::MediaFile*>(media) && media->document()) {
		result.kind = Kind::Document;
		result.document = media->document();
		result.spoiler = media->hasSpoiler();
	} else {
		result.kind = Kind::Unsupported;
	}
	return result;
}

[[nodiscard]] std::vector<Entry> SnapshotItems(
		const std::vector<not_null<HistoryItem*>> &items) {
	auto result = std::vector<Entry>();
	result.reserve(items.size());
	for (const auto &item : items) {
		result.push_back(SnapshotItem(item));
	}
	return result;
}

// ---------------------------------------------------------------------
// Sending.
// ---------------------------------------------------------------------

struct Target {
	not_null<Main::Session*> session;
	not_null<PeerData*> peer;
	MsgId topicRootId = 0;
};

struct MediaToSend {
	MTPInputMedia media;
	TextWithEntities caption;
};

[[nodiscard]] bool HasTopicReply(const Target &target) {
	return target.topicRootId
		&& (target.topicRootId != Data::ForumTopic::kGeneralId);
}

[[nodiscard]] MTPInputReplyTo TopicReply(const Target &target) {
	if (!HasTopicReply(target)) {
		return MTPInputReplyTo();
	}
	using Flag = MTPDinputReplyToMessage::Flag;
	const auto id = MTP_int(int32(target.topicRootId.bare));
	return MTP_inputReplyToMessage(
		MTP_flags(Flag::f_top_msg_id),
		id,
		id,
		MTPInputPeer(),
		MTPstring(),
		MTPVector<MTPMessageEntity>(),
		MTPint(),
		MTPInputPeer(),
		MTPint(),
		MTPbytes());
}

[[nodiscard]] MTPVector<MTPMessageEntity> EntitiesForSend(
		const Target &target,
		const TextWithEntities &text) {
	return Api::EntitiesToMTP(
		target.session,
		text.entities,
		Api::ConvertOption::SkipLocal);
}

void SendTextOnMain(
		const Target &target,
		const TextWithEntities &text,
		bool invert,
		Fn<void(Outcome)> done) {
	using Flag = MTPmessages_SendMessage::Flag;
	const auto entities = EntitiesForSend(target, text);
	const auto flags = Flag()
		| (HasTopicReply(target) ? Flag::f_reply_to : Flag())
		| (entities.v.isEmpty() ? Flag() : Flag::f_entities)
		| (invert ? Flag::f_invert_media : Flag());
	const auto session = target.session;
	session->api().request(MTPmessages_SendMessage(
		MTP_flags(flags),
		target.peer->input(),
		TopicReply(target),
		MTP_string(text.text),
		MTP_long(base::RandomValue<uint64>()),
		MTPReplyMarkup(),
		entities,
		MTPint(),
		MTPint(),
		MTPInputPeer(),
		MTPInputQuickReplyShortcut(),
		MTPlong(),
		MTPlong(),
		MTPSuggestedPost(),
		MTPInputRichMessage()
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
		done({ .ok = true });
	}).fail([=](const MTP::Error &error) {
		done({ .ok = false, .error = error.type() });
	}).send();
}

void SendMediaOnMain(
		const Target &target,
		const MediaToSend &media,
		bool invert,
		Fn<void(Outcome)> done) {
	using Flag = MTPmessages_SendMedia::Flag;
	const auto entities = EntitiesForSend(target, media.caption);
	const auto flags = Flag()
		| (HasTopicReply(target) ? Flag::f_reply_to : Flag())
		| (entities.v.isEmpty() ? Flag() : Flag::f_entities)
		| (invert ? Flag::f_invert_media : Flag());
	const auto session = target.session;
	session->api().request(MTPmessages_SendMedia(
		MTP_flags(flags),
		target.peer->input(),
		TopicReply(target),
		media.media,
		MTP_string(media.caption.text),
		MTP_long(base::RandomValue<uint64>()),
		MTPReplyMarkup(),
		entities,
		MTPint(),
		MTPint(),
		MTPInputPeer(),
		MTPInputQuickReplyShortcut(),
		MTPlong(),
		MTPlong(),
		MTPSuggestedPost()
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
		done({ .ok = true });
	}).fail([=](const MTP::Error &error) {
		done({ .ok = false, .error = error.type() });
	}).send();
}

void SendAlbumOnMain(
		const Target &target,
		const std::vector<MediaToSend> &list,
		bool invert,
		Fn<void(Outcome)> done) {
	using Flag = MTPmessages_SendMultiMedia::Flag;
	auto medias = QVector<MTPInputSingleMedia>();
	medias.reserve(list.size());
	for (const auto &media : list) {
		const auto entities = EntitiesForSend(target, media.caption);
		using SingleFlag = MTPDinputSingleMedia::Flag;
		medias.push_back(MTP_inputSingleMedia(
			MTP_flags(entities.v.isEmpty()
				? SingleFlag()
				: SingleFlag::f_entities),
			media.media,
			MTP_long(base::RandomValue<uint64>()),
			MTP_string(media.caption.text),
			entities));
	}
	const auto flags = Flag()
		| (HasTopicReply(target) ? Flag::f_reply_to : Flag())
		| (invert ? Flag::f_invert_media : Flag());
	const auto session = target.session;
	session->api().request(MTPmessages_SendMultiMedia(
		MTP_flags(flags),
		target.peer->input(),
		TopicReply(target),
		MTP_vector<MTPInputSingleMedia>(medias),
		MTPint(),
		MTPInputPeer(),
		MTPInputQuickReplyShortcut(),
		MTPlong(),
		MTPlong()
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
		done({ .ok = true });
	}).fail([=](const MTP::Error &error) {
		done({ .ok = false, .error = error.type() });
	}).send();
}

[[nodiscard]] std::optional<MTPInputMedia> UploadedToReference(
		const MTPMessageMedia &result,
		bool spoiler) {
	if (result.type() == mtpc_messageMediaPhoto) {
		const auto &data = result.c_messageMediaPhoto();
		const auto photo = data.vphoto();
		if (!photo || photo->type() != mtpc_photo) {
			return std::nullopt;
		}
		const auto &fields = photo->c_photo();
		using Flag = MTPDinputMediaPhoto::Flag;
		return MTP_inputMediaPhoto(
			MTP_flags(spoiler ? Flag::f_spoiler : Flag()),
			MTP_inputPhoto(
				fields.vid(),
				fields.vaccess_hash(),
				fields.vfile_reference()),
			MTPint(),
			MTPInputDocument());
	} else if (result.type() == mtpc_messageMediaDocument) {
		const auto &data = result.c_messageMediaDocument();
		const auto document = data.vdocument();
		if (!document || document->type() != mtpc_document) {
			return std::nullopt;
		}
		const auto &fields = document->c_document();
		using Flag = MTPDinputMediaDocument::Flag;
		return MTP_inputMediaDocument(
			MTP_flags(spoiler ? Flag::f_spoiler : Flag()),
			MTP_inputDocument(
				fields.vid(),
				fields.vaccess_hash(),
				fields.vfile_reference()),
			MTPInputPhoto(),
			MTPint(),
			MTPint(),
			MTPstring());
	}
	return std::nullopt;
}

[[nodiscard]] MTPInputMedia ReferenceMedia(const Entry &entry) {
	if (entry.photo) {
		using Flag = MTPDinputMediaPhoto::Flag;
		return MTP_inputMediaPhoto(
			MTP_flags(entry.spoiler ? Flag::f_spoiler : Flag()),
			entry.photo->mtpInput(),
			MTPint(),
			MTPInputDocument());
	}
	using Flag = MTPDinputMediaDocument::Flag;
	return MTP_inputMediaDocument(
		MTP_flags(entry.spoiler ? Flag::f_spoiler : Flag()),
		entry.document->mtpInput(),
		MTPInputPhoto(),
		MTPint(),
		MTPint(),
		MTPstring());
}

[[nodiscard]] bool IsFileReferenceError(const QString &error) {
	return error.startsWith(u"FILE_REFERENCE_"_q);
}

class Copier final {
public:
	Copier(Target target, const CopyOptions &options);

	[[nodiscard]] CopyResult run(std::vector<Entry> entries);

private:
	using Unit = std::vector<Entry>;

	[[nodiscard]] bool cancelled() const;
	void log(const QString &text) const;
	void translate(Unit &unit) const;
	[[nodiscard]] bool process(Unit &unit);
	[[nodiscard]] bool sendText(const TextWithEntities &text, bool invert);
	[[nodiscard]] Outcome sendPrepared(
		const std::vector<MediaToSend> &list,
		bool invert);
	[[nodiscard]] Outcome sendByReference(const Unit &unit);
	[[nodiscard]] Outcome sendRelayed(const Unit &unit);
	[[nodiscard]] std::optional<MTPInputMedia> relay(const Entry &entry);
	[[nodiscard]] bool sendLegacy(const Unit &unit);
	void refreshMessages(const Unit &unit);

	const Target _target;
	const CopyOptions &_options;
	int _captionLimit = 1024;
	int _messageLimit = 4096;
	bool _referenceBlocked = false;
	CopyResult _result;

};

Copier::Copier(Target target, const CopyOptions &options)
: _target(target)
, _options(options) {
	crl::on_main_sync([&] {
		const auto limits = Data::PremiumLimits(_target.session);
		_captionLimit = std::max(limits.captionLengthCurrent(), 200);
		_messageLimit = std::max(limits.messageLengthCurrent(), 1000);
	});
}

bool Copier::cancelled() const {
	return _options.cancelled && _options.cancelled();
}

void Copier::log(const QString &text) const {
	if (_options.log) {
		_options.log(text);
	}
}

CopyResult Copier::run(std::vector<Entry> entries) {
	if (_options.captionOverride) {
		// One new caption for the whole batch: it goes on the first media
		// entry (or on the first text entry when there is no media), every
		// other text is dropped.
		auto target = (Entry*)nullptr;
		for (auto &entry : entries) {
			if (entry.kind == Kind::Photo || entry.kind == Kind::Document) {
				target = &entry;
				break;
			}
		}
		if (!target) {
			for (auto &entry : entries) {
				if (entry.kind == Kind::Text) {
					target = &entry;
					break;
				}
			}
		}
		for (auto &entry : entries) {
			if (&entry == target) {
				entry.text = *_options.captionOverride;
			} else if (entry.kind == Kind::Text) {
				entry.kind = Kind::Skip;
			} else {
				entry.text = TextWithEntities();
			}
		}
	}
	auto units = std::vector<Unit>();
	for (auto &entry : entries) {
		if (entry.kind == Kind::Skip) {
			++_result.skipped;
			continue;
		}
		const auto groupable = [](const Entry &entry) {
			return (entry.kind == Kind::Photo)
				|| (entry.kind == Kind::Document);
		};
		const auto album = entry.groupId
			&& !units.empty()
			&& (units.back().front().groupId == entry.groupId)
			&& groupable(units.back().front())
			&& groupable(entry)
			&& (units.back().size() < 10);
		if (album) {
			units.back().push_back(std::move(entry));
		} else {
			units.push_back({ std::move(entry) });
		}
	}
	for (auto &unit : units) {
		if (_options.checkpoint) {
			_options.checkpoint();
		}
		if (cancelled()) {
			break;
		}
		const auto count = int(unit.size());
		if (process(unit)) {
			_result.sent += count;
			if (_options.progress) {
				_options.progress(count);
			}
		} else {
			_result.failed += count;
		}
		std::this_thread::sleep_for(kBetweenUnitsDelay);
	}
	return _result;
}

void Copier::translate(Unit &unit) const {
	if (_options.captionOverride) {
		return;
	}
	for (auto &entry : unit) {
		if (_options.dropCaptions && entry.kind != Kind::Text) {
			entry.text = TextWithEntities();
		} else if (!_options.translateTo.isEmpty()
			&& !entry.text.text.trimmed().isEmpty()) {
			entry.text = TranslateSync(
				_target.session,
				entry.text,
				_options.translateTo,
				_options.cancelled);
		}
	}
}

bool Copier::sendText(const TextWithEntities &text, bool invert) {
	auto left = text;
	TextUtilities::Trim(left);
	auto sending = TextWithEntities();
	while (TextUtilities::CutPart(sending, left, _messageLimit)) {
		if (cancelled()) {
			return false;
		}
		const auto part = sending;
		const auto target = _target;
		if (target.peer->isChannel()) {
			const auto outcome = RunSync(_options.cancelled, [=](
					Fn<void(Outcome)> done) {
				SendTextOnMain(target, part, invert, std::move(done));
			});
			if (!outcome.ok) {
				log(u"  copy: sendMessage failed: %1"_q.arg(outcome.error));
				return false;
			}
		} else {
			auto message = std::optional<Api::MessageToSend>();
			crl::on_main_sync([&] {
				auto action = Api::SendAction(
					target.session->data().history(target.peer));
				action.clearDraft = false;
				message.emplace(action);
				message->textWithTags = TextWithTags{
					part.text,
					TextUtilities::ConvertEntitiesToTextTags(part.entities),
				};
			});
			AyuSync::sendMessageSync(target.session, std::move(*message));
		}
	}
	return true;
}

Outcome Copier::sendPrepared(
		const std::vector<MediaToSend> &list,
		bool invert) {
	const auto target = _target;
	if (list.size() == 1) {
		const auto media = list.front();
		return RunSync(_options.cancelled, [=](Fn<void(Outcome)> done) {
			SendMediaOnMain(target, media, invert, std::move(done));
		});
	}
	return RunSync(_options.cancelled, [=](Fn<void(Outcome)> done) {
		SendAlbumOnMain(target, list, invert, std::move(done));
	});
}

Outcome Copier::sendByReference(const Unit &unit) {
	auto list = std::vector<MediaToSend>();
	crl::on_main_sync([&] {
		for (const auto &entry : unit) {
			list.push_back({ ReferenceMedia(entry), entry.text });
		}
	});
	return sendPrepared(list, unit.front().invert);
}

void Copier::refreshMessages(const Unit &unit) {
	for (const auto &entry : unit) {
		const auto session = _target.session;
		const auto id = entry.id;
		[[maybe_unused]] const auto outcome = RunSync(
			_options.cancelled,
			[=](Fn<void(Outcome)> done) {
				const auto peer = session->data().peerLoaded(id.peer);
				if (!peer) {
					done({ .ok = false });
					return;
				}
				session->api().requestMessageData(peer, id.msg, [=] {
					done({ .ok = true });
				});
			});
	}
}

std::optional<MTPInputMedia> Copier::relay(const Entry &entry) {
	struct Source {
		StorageFileLocation location;
		int64 size = 0;
		QString name;
		std::optional<StorageFileLocation> thumb;
		int64 thumbSize = 0;
	};
	auto source = std::optional<Source>();
	const auto session = _target.session;
	crl::on_main_sync([&] {
		if (const auto photo = entry.photo) {
			const auto &location = photo->location(Data::PhotoSize::Large);
			const auto storage = std::get_if<StorageFileLocation>(
				&location.file().data);
			if (storage && storage->valid()) {
				source = Source{
					.location = *storage,
					.size = photo->imageByteSize(Data::PhotoSize::Large),
					.name = u"photo.jpg"_q,
				};
			}
		} else if (const auto document = entry.document) {
			if (!document->hasRemoteLocation() || document->size <= 0) {
				return;
			}
			auto name = AyuSync::documentFileName(document);
			if (name.isEmpty()) {
				name = u"file"_q;
			}
			document->mtpInput().match([&](const MTPDinputDocument &data) {
				source = Source{
					.location = StorageFileLocation(
						document->getDC(),
						session->userId(),
						MTP_inputDocumentFileLocation(
							data.vid(),
							data.vaccess_hash(),
							data.vfile_reference(),
							MTP_string())),
					.size = document->size,
					.name = name,
				};
			}, [](const MTPDinputDocumentEmpty &) {
			});
			if (source && document->hasThumbnail()) {
				const auto &thumb = document->thumbnailLocation();
				const auto storage = std::get_if<StorageFileLocation>(
					&thumb.file().data);
				if (storage && storage->valid()) {
					source->thumb = *storage;
					source->thumbSize = document->thumbnailByteSize();
				}
			}
		}
	});
	if (!source) {
		log(u"  relay: no remote location for %1"_q.arg(entry.id.msg.bare));
		return std::nullopt;
	}
	log(u"  relay: streaming %1 (%2 bytes) in memory"_q
		.arg(source->name)
		.arg(source->size));
	const auto origin = Data::FileOrigin(entry.id);
	const auto file = RelaySync(
		session,
		source->location,
		origin,
		source->size,
		source->name,
		_options.cancelled,
		_options.fileProgress);
	if (!file.ok) {
		log(u"  relay: FAILED %1"_q.arg(file.error));
		return std::nullopt;
	}
	auto info = Api::RemoteFileInfo{ .file = file.file };
	if (source->thumb && !cancelled()) {
		const auto thumb = RelaySync(
			session,
			*source->thumb,
			origin,
			(source->thumbSize > 0 && source->thumbSize <= kBigFileFrom)
				? source->thumbSize
				: 0,
			u"thumb.jpg"_q,
			_options.cancelled);
		if (thumb.ok) {
			info.thumb = thumb.file;
		}
	}
	auto result = std::optional<MTPInputMedia>();
	crl::on_main_sync([&] {
		const auto item = session->data().message(entry.id);
		if (!item || !item->media()) {
			return;
		} else if (entry.photo) {
			result = Api::PrepareUploadedPhoto(item, info);
		} else {
			result = Api::PrepareUploadedDocument(item, info);
		}
	});
	if (result) {
		++_result.relayed;
	}
	return result;
}

Outcome Copier::sendRelayed(const Unit &unit) {
	auto list = std::vector<MediaToSend>();
	const auto session = _target.session;
	const auto peer = _target.peer;
	for (const auto &entry : unit) {
		if (cancelled()) {
			return { false, u"CANCELLED"_q };
		}
		auto media = relay(entry);
		if (!media) {
			return { false, u"RELAY_FAILED"_q };
		}
		if (unit.size() > 1) {
			struct State {
				std::optional<MTPInputMedia> media;
			};
			const auto state = std::make_shared<State>();
			const auto uploaded = *media;
			const auto spoiler = entry.spoiler;
			const auto outcome = RunSync(_options.cancelled, [=](
					Fn<void(Outcome)> done) {
				session->api().request(MTPmessages_UploadMedia(
					MTP_flags(0),
					MTPstring(),
					peer->input(),
					uploaded
				)).done([=](const MTPMessageMedia &result) {
					state->media = UploadedToReference(result, spoiler);
					done({ .ok = state->media.has_value() });
				}).fail([=](const MTP::Error &error) {
					done({ .ok = false, .error = error.type() });
				}).send();
			});
			if (!outcome.ok || !state->media) {
				return { false, u"UPLOAD_MEDIA_"_q + outcome.error };
			}
			media = state->media;
		}
		list.push_back({ *media, entry.text });
	}
	return sendPrepared(list, unit.front().invert);
}

bool Copier::sendLegacy(const Unit &unit) {
	if (!_options.allowDiskFallback) {
		return false;
	}
	const auto session = _target.session;
	auto items = std::vector<not_null<HistoryItem*>>();
	auto action = std::optional<Api::SendAction>();
	crl::on_main_sync([&] {
		for (const auto &entry : unit) {
			if (const auto item = session->data().message(entry.id)) {
				items.push_back(item);
			}
		}
		action.emplace(session->data().history(_target.peer));
		action->clearDraft = false;
		if (_target.topicRootId) {
			action->replyTo.topicRootId = _target.topicRootId;
		}
	});
	if (items.empty()) {
		return false;
	}
	auto restricted = false;
	crl::on_main_sync([&] {
		restricted = AyuForward::isFullAyuForwardNeeded(items.front())
			|| AyuForward::isAyuForwardNeeded(items);
	});
	if (restricted) {
		log(u"  copy: DISK fallback (download, send, delete) for %1 item(s)"_q
			.arg(items.size()));
		AyuForward::forwardMessagesLegacy(
			session,
			*action,
			false,
			Data::ResolvedForwardDraft(
				items,
				Data::ForwardOptions::NoSenderNames));
	} else {
		log(u"  copy: plain forward for %1 item(s)"_q.arg(items.size()));
		AyuSync::forwardMessagesSync(
			session,
			items,
			*action,
			Data::ForwardOptions::NoSenderNames);
	}
	return true;
}

bool Copier::process(Unit &unit) {
	const auto kind = unit.front().kind;
	if (kind == Kind::Unsupported) {
		return sendLegacy(unit);
	}
	translate(unit);
	if (cancelled()) {
		return false;
	}
	if (kind == Kind::Text) {
		return sendText(unit.front().text, unit.front().invert);
	}

	auto separate = std::vector<TextWithEntities>();
	for (auto &entry : unit) {
		if (int(entry.text.text.size()) > _captionLimit) {
			separate.push_back(base::take(entry.text));
		}
	}

	auto outcome = Outcome();
	if (!_referenceBlocked) {
		outcome = sendByReference(unit);
		if (!outcome.ok && IsFileReferenceError(outcome.error)) {
			refreshMessages(unit);
			outcome = sendByReference(unit);
		}
		if (!outcome.ok) {
			log(u"  copy: by-reference send refused: %1"_q
				.arg(outcome.error));
			if (outcome.error == u"CHAT_FORWARDS_RESTRICTED"_q) {
				_referenceBlocked = true;
			}
		}
	}
	if (!outcome.ok && !cancelled()) {
		outcome = sendRelayed(unit);
		if (!outcome.ok) {
			log(u"  copy: relayed send failed: %1"_q.arg(outcome.error));
		}
	}
	if (!outcome.ok) {
		if (cancelled() || !sendLegacy(unit)) {
			return false;
		}
	}
	for (const auto &text : separate) {
		if (!sendText(text, false)) {
			break;
		}
	}
	return true;
}

} // namespace

QString FormatBytes(int64 bytes) {
	if (bytes < 1024) {
		return u"%1 B"_q.arg(bytes);
	} else if (bytes < 1024 * 1024) {
		return u"%1 KB"_q.arg(bytes / 1024);
	} else if (bytes < 1024 * 1024 * 1024) {
		return u"%1 MB"_q.arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
	}
	return u"%1 GB"_q.arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

const std::vector<Language> &Languages() {
	static const auto result = std::vector<Language>{
		{ u"en"_q, u"English"_q },
		{ u"pt"_q, u"Portugu\u00eas"_q },
		{ u"es"_q, u"Espa\u00f1ol"_q },
		{ u"fr"_q, u"Fran\u00e7ais"_q },
		{ u"de"_q, u"Deutsch"_q },
		{ u"it"_q, u"Italiano"_q },
		{ u"ru"_q, u"\u0420\u0443\u0441\u0441\u043a\u0438\u0439"_q },
		{ u"uk"_q, u"\u0423\u043a\u0440\u0430\u0457\u043d\u0441\u044c\u043a\u0430"_q },
		{ u"zh"_q, u"\u4e2d\u6587"_q },
		{ u"ja"_q, u"\u65e5\u672c\u8a9e"_q },
		{ u"ko"_q, u"\ud55c\uad6d\uc5b4"_q },
		{ u"ar"_q, u"\u0627\u0644\u0639\u0631\u0628\u064a\u0629"_q },
		{ u"fa"_q, u"\u0641\u0627\u0631\u0633\u06cc"_q },
		{ u"he"_q, u"\u05e2\u05d1\u05e8\u05d9\u05ea"_q },
		{ u"hi"_q, u"\u0939\u093f\u0928\u094d\u0926\u0940"_q },
		{ u"bn"_q, u"\u09ac\u09be\u0982\u09b2\u09be"_q },
		{ u"tr"_q, u"T\u00fcrk\u00e7e"_q },
		{ u"pl"_q, u"Polski"_q },
		{ u"nl"_q, u"Nederlands"_q },
		{ u"sv"_q, u"Svenska"_q },
		{ u"no"_q, u"Norsk"_q },
		{ u"da"_q, u"Dansk"_q },
		{ u"fi"_q, u"Suomi"_q },
		{ u"cs"_q, u"\u010ce\u0161tina"_q },
		{ u"sk"_q, u"Sloven\u010dina"_q },
		{ u"hu"_q, u"Magyar"_q },
		{ u"ro"_q, u"Rom\u00e2n\u0103"_q },
		{ u"bg"_q, u"\u0411\u044a\u043b\u0433\u0430\u0440\u0441\u043a\u0438"_q },
		{ u"el"_q, u"\u0395\u03bb\u03bb\u03b7\u03bd\u03b9\u03ba\u03ac"_q },
		{ u"sr"_q, u"\u0421\u0440\u043f\u0441\u043a\u0438"_q },
		{ u"hr"_q, u"Hrvatski"_q },
		{ u"id"_q, u"Bahasa Indonesia"_q },
		{ u"ms"_q, u"Bahasa Melayu"_q },
		{ u"th"_q, u"\u0e44\u0e17\u0e22"_q },
		{ u"vi"_q, u"Ti\u1ebfng Vi\u1ec7t"_q },
		{ u"tl"_q, u"Filipino"_q },
		{ u"uz"_q, u"O\u02bbzbek"_q },
		{ u"kk"_q, u"\u049a\u0430\u0437\u0430\u049b\u0448\u0430"_q },
		{ u"az"_q, u"Az\u0259rbaycan"_q },
		{ u"ca"_q, u"Catal\u00e0"_q },
	};
	return result;
}

QString LanguageName(const QString &code) {
	for (const auto &language : Languages()) {
		if (language.code == code) {
			return language.name;
		}
	}
	return code;
}

QString LastLanguageCode() {
	if (!gLastLanguage.isEmpty()) {
		return gLastLanguage;
	}
	const auto system = QLocale::system().name().toLower().mid(0, 2);
	for (const auto &language : Languages()) {
		if (language.code == system) {
			return system;
		}
	}
	return u"en"_q;
}

void SetLastLanguageCode(const QString &code) {
	gLastLanguage = code;
}

void ShowLanguageBox(
		std::shared_ptr<Ui::Show> show,
		const QString &selected,
		Fn<void(QString code)> chosen) {
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Translate to"_q));
		for (const auto &language : Languages()) {
			const auto code = language.code;
			const auto current = (code == selected);
			Settings::AddButtonWithIcon(
				box->verticalLayout(),
				rpl::single((current ? u"\u2713  "_q : QString())
					+ u"%1 (%2)"_q.arg(language.name, code)),
				st::settingsButtonNoIcon
			)->setClickedCallback([=] {
				const auto callback = chosen;
				const auto result = code;
				SetLastLanguageCode(result);
				box->closeBox();
				callback(result);
			});
		}
		box->addButton(rpl::single(u"Cancel"_q), [=] {
			box->closeBox();
		});
	}));
}

TextWithEntities TranslateSync(
		not_null<Main::Session*> session,
		const TextWithEntities &text,
		const QString &to,
		const Fn<bool()> &cancelled) {
	if (to.isEmpty() || text.text.trimmed().isEmpty()) {
		return text;
	}
	auto result = TranslateWithGoogle(text, to, cancelled);
	if (!result && !(cancelled && cancelled())) {
		result = TranslateWithTelegram(session, text, to, cancelled);
	}
	if (!result) {
		return text;
	}
	EnsureLinksKept(text, *result);
	return *result;
}

CopyResult CopyItemsSync(
		not_null<Main::Session*> session,
		const std::vector<not_null<HistoryItem*>> &items,
		not_null<PeerData*> destPeer,
		MsgId destTopicRootId,
		const CopyOptions &options) {
	auto entries = std::vector<Entry>();
	crl::on_main_sync([&] {
		entries = SnapshotItems(items);
	});
	return Copier(
		{ session, destPeer, destTopicRootId },
		options
	).run(std::move(entries));
}

void CopyItemsAsync(
		not_null<Main::Session*> session,
		const std::vector<not_null<HistoryItem*>> &items,
		not_null<PeerData*> destPeer,
		MsgId destTopicRootId,
		CopyOptions options,
		Fn<void(CopyResult)> done) {
	auto entries = SnapshotItems(items);
	crl::async([=, entries = std::move(entries)]() mutable {
		const auto result = Copier(
			{ session, destPeer, destTopicRootId },
			options
		).run(std::move(entries));
		if (done) {
			crl::on_main([=] {
				done(result);
			});
		}
	});
}

} // namespace AyuCopy
