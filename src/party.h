// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_PARTY_H
#define FS_PARTY_H

#include <unordered_set>

#include "monsters.h"
#include "player.h"

class Player;
class Party;

using PlayerVector = std::vector<std::weak_ptr<Player>>;

enum SharedExpStatus_t : uint8_t {
	SHAREDEXP_OK,
	SHAREDEXP_TOOFARAWAY,
	SHAREDEXP_LEVELDIFFTOOLARGE,
	SHAREDEXP_MEMBERINACTIVE,
	SHAREDEXP_EMPTYPARTY
};

class Party : public std::enable_shared_from_this<Party>
{
public:
	static std::shared_ptr<Party> create(Player* leader);

	explicit Party(Player* leader);

	std::shared_ptr<Player> getLeader() const { return leader.lock(); }
	PlayerVector& getMembers() { return memberList; }
	const PlayerVector& getMembers() const { return memberList; }
	const PlayerVector& getInvitees() const { return inviteList; }
	size_t getMemberCount() const { return memberList.size(); }
	size_t getInvitationCount() const { return inviteList.size(); }

	bool disband();
	bool invitePlayer(Player& player, bool fromTeam = false);
	bool hasTeamInvite(uint32_t id) const { return teamInvitees.contains(id); }
	bool joinParty(Player& player);
	void revokeInvitation(Player& player);
	bool passPartyLeadership(Player* player, bool forceRemove = false);
	bool leaveParty(Player* player, bool forceRemove = false);

	bool removeInvite(Player& player, bool removeFromPlayer = true);

	bool isPlayerInvited(const Player* player) const;
	void updateAllPartyIcons();
	void broadcastPartyMessage(MessageClasses msgClass, std::string_view msg, bool sendToInvitations = false);
	bool empty() const { return memberList.empty() && inviteList.empty(); }
	bool canOpenCorpse(uint32_t ownerId) const;

	void shareExperience(uint64_t experience, const std::shared_ptr<Creature>& source = nullptr);
	bool setSharedExperience(Player* player, bool sharedExpActive);
	bool isSharedExperienceActive() const { return sharedExpActive; }
	bool isSharedExperienceEnabled() const { return sharedExpEnabled; }
	bool canUseSharedExperience(const Player* player) const;
	SharedExpStatus_t getMemberSharedExperienceStatus(const Player* player) const;
	void updateSharedExperience();

	void updatePlayerTicks(Player* player, uint32_t points);
	void clearPlayerPoints(Player* player);

	struct AnalyzerMemberStats {
		uint64_t loot = 0;
		uint64_t supplies = 0;
		uint64_t damage = 0;
		uint64_t healing = 0;
	};
	enum class AnalyzerPrices : uint8_t { Market = 0, Leader = 1 };
	static constexpr uint64_t MAX_ANALYZER_PRICE = 999'999'999'999;

	uint64_t getAnalyzerId() const { return analyzerId; }
	AnalyzerMemberStats& analyzerMemberStats(uint32_t playerId) { return analyzerStats[playerId]; }
	AnalyzerMemberStats getAnalyzerMemberStats(uint32_t playerId) const;
	void resetAnalyzerStats();
	// Seconds since the epoch, when the party was created or its analyzer last reset.
	uint32_t getAnalyzerStartTime() const { return analyzerStartTime; }

	void addCollectedLoot(uint32_t playerId, uint16_t itemId, uint32_t count);
	AnalyzerPrices getAnalyzerPriceType() const { return analyzerPriceType; }
	void setAnalyzerPriceType(AnalyzerPrices type) { analyzerPriceType = type; }
	// Only for this report. Forgotten when the leader changes. A price of 0 removes it.
	bool setAnalyzerLeaderPrice(uint16_t itemId, uint64_t price);
	void clearAnalyzerLeaderPrices() { analyzerLeaderPrices.clear(); }
	uint64_t getAnalyzerPrice(uint16_t itemId) const;

private:
	bool canEnableSharedExperience();
	SharedExpStatus_t getSharedExperienceStatus();

	std::unordered_map<uint32_t, int64_t> ticksMap;
	const uint64_t analyzerId;
	uint32_t analyzerStartTime;
	AnalyzerPrices analyzerPriceType = AnalyzerPrices::Market;
	std::unordered_map<uint32_t, AnalyzerMemberStats> analyzerStats;
	// Collected items by member and item id. Their value is worked out when asked, with the prices of that moment.
	std::unordered_map<uint32_t, std::unordered_map<uint16_t, uint64_t>> collectedLoot;
	std::unordered_map<uint16_t, uint64_t> analyzerLeaderPrices;

	PlayerVector memberList;
	PlayerVector inviteList;
	std::unordered_set<uint32_t> teamInvitees;

	std::weak_ptr<Player> leader;

	bool sharedExpActive = false;
	bool sharedExpEnabled = false;
	bool disbanding = false;

	std::shared_ptr<Party> self;
};

#endif
