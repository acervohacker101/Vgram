// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_msg_id.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>

class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace VgramVps {

struct Config {
	bool enabled = false;
	QString url;
	QString token;
	bool autoOpenJobs = true;
};

[[nodiscard]] Config &Current();
void Save();
[[nodiscard]] bool Active();
[[nodiscard]] QString ActiveAccountId();
[[nodiscard]] QString AccountPath(const QString &account, const QString &path);

struct Reply {
	bool ok = false;
	int status = 0;
	QJsonObject json;
	QString error;
};

void Get(const QString &path, Fn<void(Reply)> done);
void Post(
	const QString &path,
	const QJsonObject &body,
	Fn<void(Reply)> done);
void Delete(const QString &path, Fn<void(Reply)> done);

[[nodiscard]] QJsonObject PeerRef(not_null<PeerData*> peer);
[[nodiscard]] QJsonObject PeerRef(PeerId id);

struct CloneRequest {
	not_null<PeerData*> source;
	bool hideSender = true;
	QString translateTo;
	std::vector<MsgId> topicIds;
};

struct ForwardRequest {
	PeerId source;
	std::vector<MsgId> ids;
	PeerId dest;
	MsgId topicRootId = 0;
	bool hideSender = true;
	bool dropCaptions = false;
	QString translateTo;
};

void SubmitClone(const CloneRequest &request, Fn<void(Reply)> done);
void SubmitForward(const QString &account, const ForwardRequest &request, Fn<void(Reply)> done);

[[nodiscard]] QString FormatBytes(qint64 bytes);
[[nodiscard]] QString DescribeJob(const QJsonObject &job);

} // namespace VgramVps
