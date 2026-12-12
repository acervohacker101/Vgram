// This is the source code of Vgram Desktop, a fork of AyuGram Desktop.
#include "ayu/features/agent/agent_config.h"

#include "settings.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QSaveFile>

namespace VgramAgent {
namespace {

[[nodiscard]] QJsonObject RefToJson(const ChatRef &ref) {
	return QJsonObject{
		{ u"chat_id"_q, double(ref.chatId) },
		{ u"title"_q, ref.title },
	};
}

[[nodiscard]] ChatRef RefFromJson(const QJsonObject &json) {
	return ChatRef{
		.chatId = int64(json.value(u"chat_id"_q).toDouble()),
		.title = json.value(u"title"_q).toString(),
	};
}

} // namespace

SourceEntry *Config::source(DialogId chatId) {
	for (auto &entry : sources) {
		if (entry.chatId == chatId) {
			return &entry;
		}
	}
	return nullptr;
}

QString ConfigDir() {
	return cWorkingDir() + u"tdata/vgram_agent/"_q;
}

QString ConfigPath(uint64 userId) {
	return ConfigDir() + QString::number(userId) + u".json"_q;
}

QJsonObject ToJson(const Config &config) {
	auto clones = QJsonArray();
	for (const auto &clone : config.clones) {
		clones.append(RefToJson(clone));
	}
	auto sources = QJsonArray();
	for (const auto &source : config.sources) {
		sources.append(QJsonObject{
			{ u"chat_id"_q, double(source.chatId) },
			{ u"title"_q, source.title },
			{ u"last_mined_id"_q, double(source.lastMinedId) },
			{ u"last_run_at"_q, source.lastRunAt },
		});
	}
	return QJsonObject{
		{ u"language"_q, config.language },
		{ u"mode"_q, config.mode },
		{ u"instructions"_q, config.instructions },
		{ u"destination"_q, RefToJson(config.destination) },
		{ u"clones"_q, clones },
		{ u"sources"_q, sources },
	};
}

Config FromJson(const QJsonObject &json) {
	auto result = Config();
	result.language = json.value(u"language"_q).toString(result.language);
	result.mode = json.value(u"mode"_q).toString(result.mode);
	result.instructions = json.value(u"instructions"_q).toString();
	result.destination = RefFromJson(json.value(u"destination"_q).toObject());
	for (const auto &value : json.value(u"clones"_q).toArray()) {
		result.clones.push_back(RefFromJson(value.toObject()));
	}
	for (const auto &value : json.value(u"sources"_q).toArray()) {
		const auto object = value.toObject();
		result.sources.push_back(SourceEntry{
			.chatId = int64(object.value(u"chat_id"_q).toDouble()),
			.title = object.value(u"title"_q).toString(),
			.lastMinedId = int64(object.value(u"last_mined_id"_q).toDouble()),
			.lastRunAt = object.value(u"last_run_at"_q).toString(),
		});
	}
	return result;
}

Config Load(uint64 userId) {
	auto file = QFile(ConfigPath(userId));
	if (!file.open(QIODevice::ReadOnly)) {
		return Config();
	}
	const auto document = QJsonDocument::fromJson(file.readAll());
	if (!document.isObject()) {
		return Config();
	}
	return FromJson(document.object());
}

bool Save(uint64 userId, const Config &config) {
	QDir().mkpath(ConfigDir());
	auto file = QSaveFile(ConfigPath(userId));
	if (!file.open(QIODevice::WriteOnly)) {
		return false;
	}
	file.write(QJsonDocument(ToJson(config)).toJson(QJsonDocument::Indented));
	return file.commit();
}

bool MarkMined(
		uint64 userId,
		DialogId chatId,
		int64 lastMinedId,
		const QString &title) {
	auto config = Load(userId);
	auto entry = config.source(chatId);
	if (!entry) {
		config.sources.push_back(SourceEntry{ .chatId = chatId, .title = title });
		entry = &config.sources.back();
	}
	if (!title.isEmpty()) {
		entry->title = title;
	}
	if (lastMinedId > entry->lastMinedId) {
		entry->lastMinedId = lastMinedId;
	}
	entry->lastRunAt = NowIso();
	return Save(userId, config);
}

QString NowIso() {
	return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

} // namespace VgramAgent
