// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_peer.h"
#include "main/main_session.h"

#include <QJsonArray>
#include <QJsonObject>

namespace AyuSync {

// A sync group is a set of peers that are kept in sync.
// Messages sent to any peer in the group are replicated to all others.
struct SyncGroup {
	QString id;          // Unique ID (UUID).
	QString name;        // Human-readable name.
	std::vector<PeerId> peers; // Peer IDs in this group.
};

// Maps a message in one peer to messages in other peers.
struct MessageMapping {
	PeerId sourcePeer;
	MsgId sourceMsg;
	struct Target {
		PeerId peer;
		MsgId msg;
	};
	std::vector<Target> targets;
};

// Maps a topic in one peer to topics in other peers.
struct TopicMapping {
	QString title;
	struct Entry {
		PeerId peer;
		MsgId rootId;
	};
	std::vector<Entry> entries;
};

class SyncManager final {
public:
	static SyncManager &Instance();

	// Initialize with a session (call once on app start).
	void init(not_null<Main::Session*> session);

	// Sync group management.
	[[nodiscard]] std::vector<SyncGroup> groups() const;
	[[nodiscard]] const SyncGroup *groupForPeer(PeerId peerId) const;
	[[nodiscard]] const SyncGroup *groupById(const QString &id) const;

	void addGroup(const SyncGroup &group);
	void removeGroup(const QString &groupId);
	void addPeerToGroup(const QString &groupId, PeerId peerId);
	void removePeerFromGroup(const QString &groupId, PeerId peerId);

	// Topic mapping.
	void setTopicMapping(
		const QString &groupId,
		const TopicMapping &mapping);
	[[nodiscard]] std::vector<TopicMapping> topicMappings(
		const QString &groupId) const;
	[[nodiscard]] MsgId findMatchingTopic(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceTopicRootId,
		PeerId targetPeer) const;

	// Message ID mapping.
	void storeMessageMapping(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceMsg,
		PeerId targetPeer,
		MsgId targetMsg);
	[[nodiscard]] MsgId findMappedMessage(
		const QString &groupId,
		PeerId sourcePeer,
		MsgId sourceMsg,
		PeerId targetPeer) const;

	// Check if sync is enabled for a peer.
	[[nodiscard]] bool isSynced(PeerId peerId) const;

	// Last synced message ID tracking.
	[[nodiscard]] MsgId getLastSyncedId(
		const QString &groupId,
		PeerId peerId) const;
	void setLastSyncedId(
		const QString &groupId,
		PeerId peerId,
		MsgId msgId);

	// Enumerate and build topic mappings between peers.
	void buildTopicMappings(
		const QString &groupId,
		not_null<Main::Session*> session);

	// Persistence.
	void save();
	void load();

private:
	SyncManager() = default;

	[[nodiscard]] QString configPath() const;

	std::vector<SyncGroup> _groups;

	// groupId -> topic mappings
	base::flat_map<QString, std::vector<TopicMapping>> _topicMaps;

	// groupId -> message mappings (in-memory LRU, persisted periodically)
	struct MsgKey {
		PeerId sourcePeer;
		MsgId sourceMsg;
		PeerId targetPeer;
		bool operator<(const MsgKey &o) const {
			if (sourcePeer != o.sourcePeer)
				return sourcePeer < o.sourcePeer;
			if (sourceMsg != o.sourceMsg)
				return sourceMsg < o.sourceMsg;
			return targetPeer < o.targetPeer;
		}
	};
	base::flat_map<QString,
		base::flat_map<MsgKey, MsgId>> _msgMaps;

	// groupId -> { peerId -> lastSyncedMsgId }
	base::flat_map<QString,
		base::flat_map<PeerId, MsgId>> _lastSyncedIds;

	Main::Session *_session = nullptr;
	mutable QMutex _mutex;
};

} // namespace AyuSync
