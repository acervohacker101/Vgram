// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/vps/vps_client.h"

#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "core/application.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"

#include <QtCore/QFile>
#include <QtCore/QDateTime>
#include <QtCore/QJsonDocument>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace VgramVps {
namespace {

constexpr auto kRequestTimeoutMs = 30000;

[[nodiscard]] QString ConfigPath() {
	const auto appData = QStandardPaths::writableLocation(
		QStandardPaths::AppDataLocation);
	return appData + u"/vgram_vps.json"_q;
}

[[nodiscard]] Config LoadConfig() {
	auto result = Config();
	auto file = QFile(ConfigPath());
	if (!file.open(QIODevice::ReadOnly)) {
		return result;
	}
	const auto document = QJsonDocument::fromJson(file.readAll());
	const auto root = document.object();
	result.enabled = root.value(u"enabled"_q).toBool(false);
	result.url = root.value(u"url"_q).toString().trimmed();
	result.token = root.value(u"token"_q).toString().trimmed();
	result.autoOpenJobs = root.value(u"autoOpenJobs"_q).toBool(true);
	return result;
}

[[nodiscard]] QNetworkAccessManager *Manager() {
	static const auto result = new QNetworkAccessManager();
	return result;
}

[[nodiscard]] QString BaseUrl() {
	auto url = Current().url.trimmed();
	while (url.endsWith(u'/')) {
		url.chop(1);
	}
	return url;
}

[[nodiscard]] QNetworkRequest MakeRequest(const QString &path) {
	auto request = QNetworkRequest(QUrl(BaseUrl() + path));
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	request.setRawHeader(
		"Authorization",
		("Bearer " + Current().token).toUtf8());
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		path.startsWith(u"/cloud/connect/"_q)
			? QNetworkRequest::ManualRedirectPolicy
			: QNetworkRequest::NoLessSafeRedirectPolicy);
	return request;
}

void Finish(QNetworkReply *reply, Fn<void(Reply)> done) {
	const auto timer = new QTimer(reply);
	timer->setSingleShot(true);
	QObject::connect(timer, &QTimer::timeout, reply, [=] {
		reply->abort();
	});
	timer->start(kRequestTimeoutMs);
	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		timer->stop();
		reply->deleteLater();
		auto result = Reply();
		result.status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto body = reply->readAll();
		const auto document = QJsonDocument::fromJson(body);
		if (document.isObject()) {
			result.json = document.object();
		}
		if (reply->error() != QNetworkReply::NoError && !result.status) {
			result.error = reply->errorString();
		} else if (result.status < 200 || result.status >= 300) {
			result.error = result.json.value(u"error"_q).toString();
			if (result.error.isEmpty()) {
				result.error = u"HTTP %1"_q.arg(result.status);
			}
			if (result.status == 404 && reply->url().path().startsWith(u"/accounts"_q)) {
				result.error = u"Atualize o worker da VPS para 1.3.0 ou superior para usar múltiplas contas."_q;
			}
		} else {
			result.ok = true;
		}
		done(std::move(result));
	});
}

} // namespace

Config &Current() {
	static auto result = LoadConfig();
	return result;
}

QString ActiveAccountId() {
	const auto &domain = Core::App().domain();
	const auto session = domain.started() ? domain.active().maybeSession() : nullptr;
	return session ? QString::number(session->userId().bare) : QString();
}

QString AccountPath(const QString &account, const QString &path) {
	return u"/accounts/%1"_q.arg(account.isEmpty() ? u"none"_q : account) + path;
}

void Save() {
	const auto &config = Current();
	auto root = QJsonObject();
	root[u"enabled"_q] = config.enabled;
	root[u"url"_q] = config.url;
	root[u"token"_q] = config.token;
	root[u"autoOpenJobs"_q] = config.autoOpenJobs;
	auto file = QFile(ConfigPath());
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
	}
}

bool Active() {
	const auto &config = Current();
	return config.enabled
		&& !config.url.trimmed().isEmpty()
		&& !config.token.trimmed().isEmpty();
}

void Get(const QString &path, Fn<void(Reply)> done) {
	if (BaseUrl().isEmpty()) {
		done({ .error = u"VPS URL is not configured"_q });
		return;
	}
	Finish(Manager()->get(MakeRequest(path)), std::move(done));
}

void Post(
		const QString &path,
		const QJsonObject &body,
		Fn<void(Reply)> done) {
	if (BaseUrl().isEmpty()) {
		done({ .error = u"VPS URL is not configured"_q });
		return;
	}
	Finish(
		Manager()->post(
			MakeRequest(path),
			QJsonDocument(body).toJson(QJsonDocument::Compact)),
		std::move(done));
}

void Delete(const QString &path, Fn<void(Reply)> done) {
	if (BaseUrl().isEmpty()) {
		done({ .error = u"VPS URL is not configured"_q });
		return;
	}
	Finish(Manager()->deleteResource(MakeRequest(path)), std::move(done));
}

QJsonObject PeerRef(PeerId id) {
	auto result = QJsonObject();
	if (peerIsChannel(id)) {
		result[u"type"_q] = u"channel"_q;
		result[u"id"_q] = QString::number(peerToChannel(id).bare);
	} else if (peerIsChat(id)) {
		result[u"type"_q] = u"chat"_q;
		result[u"id"_q] = QString::number(peerToChat(id).bare);
	} else {
		result[u"type"_q] = u"user"_q;
		result[u"id"_q] = QString::number(peerToUser(id).bare);
	}
	return result;
}

QJsonObject PeerRef(not_null<PeerData*> peer) {
	auto result = PeerRef(peer->id);
	result[u"title"_q] = peer->name();
	return result;
}

void SubmitClone(const CloneRequest &request, Fn<void(Reply)> done) {
	auto params = QJsonObject();
	params[u"source"_q] = PeerRef(request.source);
	params[u"title"_q] = request.source->name() + u" (copy)"_q;
	params[u"hide_sender"_q] = request.hideSender;
	params[u"translate_to"_q] = request.translateTo;
	if (!request.topicIds.empty()) {
		auto topics = QJsonArray();
		for (const auto &id : request.topicIds) {
			topics.push_back(qint64(id.bare));
		}
		params[u"topic_ids"_q] = topics;
	}
	auto body = QJsonObject();
	body[u"type"_q] = u"clone"_q;
	body[u"params"_q] = params;
	Post(AccountPath(QString::number(request.source->session().userId().bare), u"/jobs"_q), body, std::move(done));
}

void SubmitForward(const QString &account, const ForwardRequest &request, Fn<void(Reply)> done) {
	auto ids = QJsonArray();
	for (const auto &id : request.ids) {
		ids.push_back(qint64(id.bare));
	}
	auto params = QJsonObject();
	params[u"source"_q] = PeerRef(request.source);
	params[u"dest"_q] = PeerRef(request.dest);
	params[u"message_ids"_q] = ids;
	params[u"topic_id"_q] = qint64(request.topicRootId.bare);
	params[u"hide_sender"_q] = request.hideSender;
	params[u"drop_captions"_q] = request.dropCaptions;
	params[u"translate_to"_q] = request.translateTo;
	auto body = QJsonObject();
	body[u"type"_q] = u"forward"_q;
	body[u"params"_q] = params;
	Post(AccountPath(account, u"/jobs"_q), body, std::move(done));
}

QString FormatBytes(qint64 bytes) {
	if (bytes < 1024) {
		return u"%1 B"_q.arg(bytes);
	} else if (bytes < 1024 * 1024) {
		return u"%1 KB"_q.arg(bytes / 1024);
	} else if (bytes < 1024 * 1024 * 1024) {
		return u"%1 MB"_q.arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
	}
	return u"%1 GB"_q.arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString DescribeJob(const QJsonObject &job) {
	const auto progress = job.value(u"progress"_q).toObject();
	const auto state = job.value(u"state"_q).toString();
	const auto phase = progress.value(u"phase"_q).toString();
	const auto done = progress.value(u"messages_done"_q).toInt();
	const auto total = progress.value(u"messages_total"_q).toInt();
	auto text = state;
	if (job.value(u"type"_q).toString() == u"backup"_q) {
		text += u" — %1\n%2/%3 arquivos — %4 / %5"_q
			.arg(phase)
			.arg(progress.value(u"files_done"_q).toInt())
			.arg(progress.value(u"files_total"_q).toInt())
			.arg(FormatBytes(qint64(progress.value(u"bytes_done"_q).toDouble())))
			.arg(FormatBytes(qint64(progress.value(u"bytes_total"_q).toDouble())));
		const auto group = progress.value(u"current_group"_q).toString();
		if (!group.isEmpty()) {
			text += u"\n"_q + group;
		}
		if (progress.contains(u"bytes_required"_q)) {
			text += u"\nNecessário: %1 — disponível: %2"_q
				.arg(FormatBytes(qint64(progress.value(u"bytes_required"_q).toDouble())))
				.arg(progress.value(u"cloud_free"_q).isDouble()
					? FormatBytes(qint64(progress.value(u"cloud_free"_q).toDouble()))
					: u"não informado"_q);
		}
		text += u"\nMensagens analisadas: %1 — falhas: %2"_q
			.arg(progress.value(u"messages_scanned"_q).toInt())
			.arg(progress.value(u"files_failed"_q).toInt());
		const auto unavailable = job.value(u"result"_q).toObject().value(u"unavailable_media"_q).toInt();
		if (unavailable) {
			text += u" — mídias indisponíveis: %1"_q.arg(unavailable);
		}
		const auto nextRun = qint64(job.value(u"next_run"_q).toDouble());
		const auto eta = progress.value(u"eta_seconds"_q);
		if (state == u"running"_q && eta.isDouble() && eta.toDouble() > 0) {
			text += u"\nTempo restante estimado: %1 min"_q.arg(qint64(eta.toDouble() / 60) + 1);
		}
		if (nextRun) {
			text += u"\nPróximo backup: "_q + QDateTime::fromSecsSinceEpoch(nextRun).toString(u"dd/MM HH:mm"_q);
		}
	}
	if (!phase.isEmpty() && phase != state && job.value(u"type"_q).toString() != u"backup"_q) {
		text += u" — "_q + phase;
	}
	if (total > 0) {
		text += u" — %1/%2 msgs (%3%)"_q
			.arg(done)
			.arg(total)
			.arg(done * 100 / total);
	} else if (done > 0) {
		text += u" — %1 msgs"_q.arg(done);
	}
	const auto topic = progress.value(u"current_topic"_q).toString();
	if (!topic.isEmpty()) {
		text += u" — "_q + topic;
	}
	const auto fileName = progress.value(u"file_name"_q).toString();
	const auto fileTotal = qint64(progress.value(u"file_total"_q).toDouble());
	if (!fileName.isEmpty() && (state == u"running"_q || state == u"paused"_q)) {
		const auto fileDone = qint64(progress.value(u"file_done"_q).toDouble());
		const auto recent = QDateTime::currentSecsSinceEpoch()
			- progress.value(u"file_updated"_q).toDouble() < 5;
		const auto speed = (state == u"running"_q && recent)
			? qint64(progress.value(u"file_speed"_q).toDouble())
			: qint64(0);
		text += u"\n%1: %2 / %3"_q
			.arg(fileName)
			.arg(FormatBytes(fileDone))
			.arg(fileTotal > 0 ? FormatBytes(fileTotal) : u"?"_q);
		if (fileTotal > 0) {
			text += u" (%1%)"_q.arg(fileDone * 100 / fileTotal);
		}
		if (speed > 0) {
			text += u" • %1/s"_q.arg(FormatBytes(speed));
		}
	}
	const auto error = job.value(u"error"_q).toString();
	if (!error.isEmpty()) {
		text += u"\n"_q + error;
	}
	return text;
}

} // namespace VgramVps
