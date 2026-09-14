// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/sync/sync_manager.h"

#include "ayu/utils/telegram_helpers.h"
#include "apiwrap.h"
#include "data/data_channel.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_session.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QUuid>

namespace AyuSync {

SyncManager &SyncManager::Instance() {
	static SyncManager instance;
	return instance;
}

void SyncManager::init(not_null<Main::Session*> session) {
	QMutexLocker lock(&_mutex);
	_session = session;
	load();
}

std::vector<SyncGroup> SyncManager::groups() const {
	QMutexLocker lock(&_mutex);
	return _groups;
}

const SyncGroup *SyncManager::groupForPeer(PeerId peerId) const {
	QMutexLocker lock(&_mutex);
	for (const auto &g : _groups) {
		for (const auto &p : g.peers) {
			if (p == peerId) return &g;
		}
	}
	return nullptr;
}

const SyncGroup *SyncManager::groupById(const QString &id) const {
	QMutexLocker lock(&_mutex);
	for (const auto &g : _groups) {
		if (g.id == id) return &g;
	}
	return nullptr;
}

void SyncManager::addGroup(const SyncGroup &group) {
	QMutexLocker lock(&_mutex);
	auto g = group;
	if (g.id.isEmpty()) {
		g.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	}
	_groups.push_back(std::move(g));
	save();
}

void SyncManager::removeGroup(const QString &groupId) {
	QMutexLocker lock(&_mutex);
	_groups.erase(
		std::remove_if(_groups.begin(), _groups.end(),
			[&](const SyncGroup &g) { return g.id == groupId; }),
		_groups.end());
	_topicMaps.erase(groupId);
	_msgMaps.erase(groupId);
	save();
}

void SyncManager::addPeerToGroup(
		const QString &groupId, PeerId peerId) {
	QMutexLocker lock(&_mutex);
	for (auto &g : _groups) {
		if (g.id == groupId) {
			// Don't add duplicates.
			for (const auto &p : g.peers) {
				if (p == peerId) return;
			}
			g.peers.push_back(peerId);
			save();
			return;
		}
	}
}

void SyncManager::removePeerFromGroup(
		const QString &groupId, PeerId peerId) {
	QMutexLocker lock(&_mutex);
	for (auto &g : _groups) {
		if (g.id == groupId) {
			g.peers.erase(
				std::remove(g.peers.begin(), g.peers.end(), peerId),
				g.peers.end());
			save();
			return;
		}
	}
}

void SyncManager::setTopicMapping(
		const QString &groupId,
		const TopicMapping &mapping) {
	QMutexLocker lock(&_mutex);
	auto &maps = _topicMaps[groupId];
	// Replace if same title exists.
	for (auto &m : maps) {
		if (m.title == mapping.title) {
			m = mapping;
			save();
			return;
		}
	}
	maps.push_back(mapping);
	save();
}

std::vector<TopicMapping> SyncManager::topicMappings(
		const QString &groupId) const {
	QMutexLocker lock(&_mutex);
	const auto it = _topicMaps.find(groupId);
	if (it != _topicMaps.end()) {
		return it->second;
	}
	return {};
}

MsgId SyncManager::findMatchingTopic(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceTopicRootId,
		PeerId targetPeer) const {
	QMutexLocker lock(&_mutex);
	const auto it = _topicMaps.find(groupId);
	if (it == _topicMaps.end()) return MsgId(0);

	for (const auto &mapping : it->second) {
		MsgId srcRoot = MsgId(0);
		MsgId tgtRoot = MsgId(0);
		for (const auto &entry : mapping.entries) {
			if (entry.peer == sourcePeer
					&& entry.rootId == sourceTopicRootId) {
				srcRoot = entry.rootId;
			}
			if (entry.peer == targetPeer) {
				tgtRoot = entry.rootId;
			}
		}
		if (srcRoot && tgtRoot) {
			return tgtRoot;
		}
	}
	return MsgId(0);
}

void SyncManager::storeMessageMapping(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceMsg,
		PeerId targetPeer,
		MsgId targetMsg) {
	QMutexLocker lock(&_mutex);
	_msgMaps[groupId][MsgKey{
		sourcePeer, sourceMsg, targetPeer}] = targetMsg;
}

MsgId SyncManager::findMappedMessage(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceMsg,
		PeerId targetPeer) const {
	QMutexLocker lock(&_mutex);
	const auto git = _msgMaps.find(groupId);
	if (git == _msgMaps.end()) return MsgId(0);

	const auto mit = git->second.find(
		MsgKey{sourcePeer, sourceMsg, targetPeer});
	if (mit != git->second.end()) {
		return mit->second;
	}
	return MsgId(0);
}

bool SyncManager::isSynced(PeerId peerId) const {
	return groupForPeer(peerId) != nullptr;
}

MsgId SyncManager::getLastSyncedId(
		const QString &groupId,
		PeerId peerId) const {
	QMutexLocker lock(&_mutex);
	const auto git = _lastSyncedIds.find(groupId);
	if (git == _lastSyncedIds.end()) return MsgId(0);
	const auto pit = git->second.find(peerId);
	if (pit != git->second.end()) return pit->second;
	return MsgId(0);
}

void SyncManager::setLastSyncedId(
		const QString &groupId,
		PeerId peerId,
		MsgId msgId) {
	QMutexLocker lock(&_mutex);
	_lastSyncedIds[groupId][peerId] = msgId;
}

namespace {

constexpr auto kTopicsPageLimit = 100;

struct SyncTopicInfo {
	MsgId rootId;
	QString title;
};

// Load all forum topics for a peer (sync, runs on background thread).
std::vector<SyncTopicInfo> LoadPeerTopics(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	auto result = std::vector<SyncTopicInfo>();
	auto offsetDate = int32(0);
	auto offsetId = int32(0);
	auto offsetTopic = int32(0);

	while (true) {
		auto latch = std::make_shared<TimedCountDownLatch>(1);
		auto batch = std::make_shared<std::vector<SyncTopicInfo>>();
		auto lastDate = std::make_shared<int32>(0);
		auto lastTopicId = std::make_shared<int32>(0);

		crl::on_main([=] {
			session->api().request(MTPmessages_GetForumTopics(
				MTP_flags(0),
				peer->input(),
				MTP_string(),
				MTP_int(offsetDate),
				MTP_int(offsetId),
				MTP_int(offsetTopic),
				MTP_int(kTopicsPageLimit)
			)).done([=](const MTPmessages_ForumTopics &response) {
				response.match([&](
						const MTPDmessages_forumTopics &data) {
					for (const auto &topic : data.vtopics().v) {
						topic.match([&](
								const MTPDforumTopic &t) {
							batch->push_back({
								.rootId = MsgId(t.vid().v),
								.title = qs(t.vtitle()),
							});
							*lastDate = t.vdate().v;
							*lastTopicId = t.vid().v;
						}, [](const MTPDforumTopicDeleted &) {
						});
					}
				});
				latch->countDown();
			}).fail([=](const MTP::Error &) {
				latch->countDown();
			}).send();
		});

		latch->await(std::chrono::minutes(2));

		if (batch->empty()) break;

		for (const auto &t : *batch) {
			result.push_back(t);
		}

		offsetDate = *lastDate;
		offsetTopic = *lastTopicId;

		if (int(batch->size()) < kTopicsPageLimit) break;
	}

	return result;
}

} // namespace

void SyncManager::buildTopicMappings(
		const QString &groupId,
		not_null<Main::Session*> session) {
	// Find the group.
	const SyncGroup *group = nullptr;
	{
		QMutexLocker lock(&_mutex);
		for (const auto &g : _groups) {
			if (g.id == groupId) {
				group = &g;
				break;
			}
		}
	}
	if (!group || group->peers.size() < 2) return;

	// Load topics for each peer.
	struct PeerTopics {
		PeerId peerId;
		std::vector<SyncTopicInfo> topics;
	};
	auto allPeerTopics = std::vector<PeerTopics>();

	for (const auto &peerId : group->peers) {
		const auto peer = session->data().peer(peerId);
		const auto channel = peer->asChannel();
		if (!channel || !channel->isForum()) continue;

		auto topics = LoadPeerTopics(session, peer);
		allPeerTopics.push_back({
			.peerId = peerId,
			.topics = std::move(topics),
		});
	}

	if (allPeerTopics.size() < 2) return;

	// Build a map: title -> entries from all peers.
	auto titleMap = base::flat_map<QString,
		std::vector<TopicMapping::Entry>>();

	for (const auto &pt : allPeerTopics) {
		for (const auto &topic : pt.topics) {
			titleMap[topic.title].push_back({
				.peer = pt.peerId,
				.rootId = topic.rootId,
			});
		}
	}

	// Create TopicMappings for titles present in 2+ peers.
	QMutexLocker lock(&_mutex);
	auto &maps = _topicMaps[groupId];
	maps.clear();

	for (const auto &[title, entries] : titleMap) {
		if (entries.size() >= 2) {
			maps.push_back({
				.title = title,
				.entries = entries,
			});
		}
	}

	save();
}

QString SyncManager::configPath() const {
	const auto appData = QStandardPaths::writableLocation(
		QStandardPaths::AppDataLocation);
	return appData + u"/ayugram_sync.json"_q;
}

void SyncManager::save() {
	// Must be called with _mutex locked.
	QJsonObject root;

	QJsonArray groupsArr;
	for (const auto &g : _groups) {
		QJsonObject gObj;
		gObj[u"id"_q] = g.id;
		gObj[u"name"_q] = g.name;
		QJsonArray peersArr;
		for (const auto &p : g.peers) {
			peersArr.append(QString::number(p.value));
		}
		gObj[u"peers"_q] = peersArr;
		groupsArr.append(gObj);
	}
	root[u"groups"_q] = groupsArr;

	// Save topic mappings.
	QJsonObject topicMapsObj;
	for (const auto &[groupId, mappings] : _topicMaps) {
		QJsonArray mapsArr;
		for (const auto &m : mappings) {
			QJsonObject mObj;
			mObj[u"title"_q] = m.title;
			QJsonArray entriesArr;
			for (const auto &e : m.entries) {
				QJsonObject eObj;
				eObj[u"peer"_q] = QString::number(e.peer.value);
				eObj[u"rootId"_q] = QString::number(e.rootId.bare);
				entriesArr.append(eObj);
			}
			mObj[u"entries"_q] = entriesArr;
			mapsArr.append(mObj);
		}
		topicMapsObj[groupId] = mapsArr;
	}
	root[u"topicMaps"_q] = topicMapsObj;

	// Save message mappings (latest 10000 per group).
	QJsonObject msgMapsObj;
	for (const auto &[groupId, maps] : _msgMaps) {
		QJsonArray mapsArr;
		int count = 0;
		for (const auto &[key, targetMsg] : maps) {
			if (count++ > 10000) break;
			QJsonObject mObj;
			mObj[u"sp"_q] = QString::number(key.sourcePeer.value);
			mObj[u"sm"_q] = QString::number(key.sourceMsg.bare);
			mObj[u"tp"_q] = QString::number(key.targetPeer.value);
			mObj[u"tm"_q] = QString::number(targetMsg.bare);
			mapsArr.append(mObj);
		}
		msgMapsObj[groupId] = mapsArr;
	}
	root[u"msgMaps"_q] = msgMapsObj;

	// Save last synced IDs.
	QJsonObject lastSyncObj;
	for (const auto &[groupId, peerMap] : _lastSyncedIds) {
		QJsonObject peerObj;
		for (const auto &[peerId, msgId] : peerMap) {
			peerObj[QString::number(peerId.value)] =
				QString::number(msgId.bare);
		}
		lastSyncObj[groupId] = peerObj;
	}
	root[u"lastSynced"_q] = lastSyncObj;

	const auto path = configPath();
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile file(path);
	if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
		file.write(QJsonDocument(root).toJson(
			QJsonDocument::Compact));
	}
}

void SyncManager::load() {
	// Must be called with _mutex locked.
	QFile file(configPath());
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		return;
	}

	const auto doc = QJsonDocument::fromJson(file.readAll());
	if (!doc.isObject()) return;

	const auto root = doc.object();

	// Load groups.
	_groups.clear();
	const auto groupsArr = root[u"groups"_q].toArray();
	for (const auto &gVal : groupsArr) {
		const auto gObj = gVal.toObject();
		SyncGroup g;
		g.id = gObj[u"id"_q].toString();
		g.name = gObj[u"name"_q].toString();
		const auto peersArr = gObj[u"peers"_q].toArray();
		for (const auto &pVal : peersArr) {
			g.peers.push_back(
				PeerId(pVal.toString().toULongLong()));
		}
		_groups.push_back(std::move(g));
	}

	// Load topic mappings.
	_topicMaps.clear();
	const auto topicMapsObj = root[u"topicMaps"_q].toObject();
	for (auto it = topicMapsObj.begin();
			it != topicMapsObj.end(); ++it) {
		const auto groupId = it.key();
		const auto mapsArr = it.value().toArray();
		auto &mappings = _topicMaps[groupId];
		for (const auto &mVal : mapsArr) {
			const auto mObj = mVal.toObject();
			TopicMapping m;
			m.title = mObj[u"title"_q].toString();
			const auto entriesArr = mObj[u"entries"_q].toArray();
			for (const auto &eVal : entriesArr) {
				const auto eObj = eVal.toObject();
				m.entries.push_back({
					.peer = PeerId(
						eObj[u"peer"_q].toString().toULongLong()),
					.rootId = MsgId(
						eObj[u"rootId"_q].toString().toLongLong()),
				});
			}
			mappings.push_back(std::move(m));
		}
	}

	// Load message mappings.
	_msgMaps.clear();
	const auto msgMapsObj = root[u"msgMaps"_q].toObject();
	for (auto it = msgMapsObj.begin();
			it != msgMapsObj.end(); ++it) {
		const auto groupId = it.key();
		const auto mapsArr = it.value().toArray();
		auto &maps = _msgMaps[groupId];
		for (const auto &mVal : mapsArr) {
			const auto mObj = mVal.toObject();
			const auto key = MsgKey{
				.sourcePeer = PeerId(
					mObj[u"sp"_q].toString().toULongLong()),
				.sourceMsg = MsgId(
					mObj[u"sm"_q].toString().toLongLong()),
				.targetPeer = PeerId(
					mObj[u"tp"_q].toString().toULongLong()),
			};
			maps[key] = MsgId(
				mObj[u"tm"_q].toString().toLongLong());
		}
	}

	// Load last synced IDs.
	_lastSyncedIds.clear();
	const auto lastSyncObj = root[u"lastSynced"_q].toObject();
	for (auto it = lastSyncObj.begin();
			it != lastSyncObj.end(); ++it) {
		const auto groupId = it.key();
		const auto peerObj = it.value().toObject();
		auto &peerMap = _lastSyncedIds[groupId];
		for (auto pit = peerObj.begin();
				pit != peerObj.end(); ++pit) {
			peerMap[PeerId(pit.key().toULongLong())] =
				MsgId(pit.value().toString().toLongLong());
		}
	}
}

} // namespace AyuSync
