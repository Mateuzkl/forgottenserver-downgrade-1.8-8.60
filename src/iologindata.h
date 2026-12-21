// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_IOLOGINDATA_H
#define FS_IOLOGINDATA_H

#include "account.h"
#include "database.h"
#include "observer_ptr.h"
#include "player.h"
#include <optional>
#include <unordered_set>
#include <vector>

using ItemBlockList = std::list<std::pair<int32_t, ObserverPtr<Item>>>;

class IOLoginData
{
public:
	enum class AuthenticationResult : uint8_t
	{
		Success,
		Rejected,
		DatabaseError,
	};

	struct GameworldAuthenticationResult
	{
		AuthenticationResult status = AuthenticationResult::Rejected;
		uint32_t accountId = 0;
		uint32_t characterId = 0;
		bool cast = false;
	};

	static Account loadAccount(uint32_t accno);

	// Canonical per-account brute-force key: resolved account name when the
	// identifier matches name or email, otherwise the trimmed lower-cased input.
	static std::string accountLimiterKey(std::string_view identifier);

	static AuthenticationResult loginserverAuthentication(std::string_view name, std::string_view password,
	                                                        Account& account);
	static GameworldAuthenticationResult gameworldAuthentication(std::string_view accountName,
	                                                              std::string_view password,
	                                                              std::string_view characterName);
	static uint32_t getAccountIdByPlayerName(std::string_view playerName);
	static uint32_t getAccountIdByPlayerId(uint32_t playerId);

	static AccountType_t getAccountType(uint32_t accountId);
	static void setAccountType(uint32_t accountId, AccountType_t accountType);
	static void updateOnlineStatus(uint32_t guid, bool login, bool broadcasting, const std::string& cast_password, const std::string& cast_description, uint32_t spectators);
	static void removeOnlineStatus(uint32_t guid);
	static bool preloadPlayer(Player* player);

	// requireActive: fail when the character is scheduled for deletion (game login).
	static bool loadPlayerById(Player* player, uint32_t id, bool deferWorldData = false, bool requireActive = false);
	static bool loadPlayerByName(Player* player, std::string_view name);
	static bool loadPlayer(Player* player, DBResult_ptr result, bool deferWorldData = false);
	static void loadPlayerWorldData(Player* player);
	struct PlayerSaveSnapshot
	{
		std::vector<std::string> queries;
		uint64_t storageSnapshotId = 0;
		std::unordered_set<uint32_t> snapshotModifiedKeys;
		std::unordered_set<uint32_t> snapshotRemovedKeys;
		uint64_t bestiarySnapshotId = 0;
		std::unordered_set<uint16_t> snapshotModifiedBestiaryRaceIds;
		// Executed in the same commit as the snapshot; matches this WAL generation.
		std::string walClearQuery;
		uint64_t supplyStashRevision = 0;
		// Header row (query_index 0) of this snapshot's WAL generation (escaped SQL literal).
		std::string walHeader;
	};
	// Busy: only with noWaitGuid, the `players` row was locked by another
	// transaction; nothing was written (rolled back) and nothing waited.
	enum class FlushResult { Failed, Committed, Indeterminate, Busy };
	static FlushResult flushPlayerSaveChecked(const PlayerSaveSnapshot& snapshot, uint32_t noWaitGuid = 0);
	static std::optional<PlayerSaveSnapshot> buildPlayerSave(Player* player);
	static bool flushPlayerSave(const PlayerSaveSnapshot& snapshot);
	static bool addRewardItems(uint32_t playerId, const ItemBlockList& itemList, DBInsert& query_insert, PropWriteStream& propWriteStream);
	// Gathers every inbox item of every town locker, keyed by depot id. Exposed so the
	// persistence tests can assert on it without a database round trip.
	static void collectInboxItems(const Player* player, ItemBlockList& itemList);
	// Serializes an item list, expanding nested containers, into query_insert. Public alongside
	// addRewardItems, which does the same job for the reward chest, so the persistence tests can
	// drive a real save.
	static bool saveItems(const Player* player, const ItemBlockList& itemList, DBInsert& query_insert,
	                      PropWriteStream& propWriteStream);
	static uint32_t getGuidByName(std::string_view name);
	static bool getGuidByNameEx(uint32_t& guid, bool& specialVip, std::string& name);
	static bool saveAutoLootConfig(Player* player);
	static bool savePlayerDailyRewardStorages(Player* player);
	enum class LunarOrbConsumeStatus : uint8_t
	{
		Committed,
		InsufficientOrbs,
		DatabaseError,
		Indeterminate,
	};
	struct LunarOrbConsumeResult
	{
		LunarOrbConsumeStatus status = LunarOrbConsumeStatus::DatabaseError;
		int64_t balance = 0;
	};
	static LunarOrbConsumeResult consumeLunarAscensionOrbForProficiency(uint32_t playerGuid, uint16_t itemId,
	                                                                    uint32_t experience, std::string_view perks,
	                                                                    std::string_view modifiers);
	static bool loadAutoLootConfig(Player* player);
	static std::string_view getNameByGuid(uint32_t guid);
	static bool formatPlayerName(std::string& name);
	static void increaseBankBalance(uint32_t guid, uint64_t bankBalance);
	static bool hasBiddedOnHouse(uint32_t guid_guild);

	static std::forward_list<VIPEntry> getVIPEntries(uint32_t accountId);
	static void addVIPEntry(uint32_t accountId, uint32_t guid);
	static void removeVIPEntry(uint32_t accountId, uint32_t guid);

	static bool updatePremiumTime(uint32_t accountId, time_t endTime);

	static uint64_t getTibiaCoins(uint32_t accountId);
	static void updateTibiaCoins(uint32_t accountId, uint64_t tibiaCoins);

	static bool createAccount(const std::string& name, const std::string& password, uint32_t& accountId,
	                          std::string_view email = {});
	static bool renameNamelockedPlayer(uint32_t playerId, uint32_t accountId, std::string_view newName);
	static bool setAccountEmail(uint32_t accountId, const std::string& email);
	static bool accountEmailExists(std::string_view email);
	static bool setPassword(uint32_t accountId, const std::string& newPassword);
	static bool setRecoveryKey(uint32_t accountId, const std::string& recoveryKey);
	static bool resetPasswordWithRecoveryKey(uint32_t accountId, std::string_view verifiedHash, std::string_view password);
	// Starting town, position, level and stats of a new character (newPlayer* in config.lua).
	struct NewPlayerDefaults
	{
		uint16_t level = 1;
		uint16_t magicLevel = 0;
		uint32_t townId = 1;
		int32_t posX = 0;
		int32_t posY = 0;
		int32_t posZ = 0;
		uint32_t health = 150;
		uint32_t mana = 0;
		uint32_t cap = 400;
	};
	static NewPlayerDefaults getLocalNewPlayerDefaults();
	// Multi-world: every world publishes its own at startup (server_config `new_player_<id>`),
	// so a character created from another world's process starts with its world's settings.
	static bool publishNewPlayerDefaults(uint16_t worldId);
	// nullopt when the world has not published them (never started with this version).
	static std::optional<NewPlayerDefaults> getNewPlayerDefaults(uint16_t worldId);
	// worldId 0: this process's world. Another world's character uses that world's
	// published NewPlayerDefaults, and is not created while it has none.
	static bool createPlayer(uint32_t accountId, const std::string& name, uint16_t vocationId, PlayerSex_t sex,
	                         uint16_t worldId = 0);
	// expectedName: delete only while the character still has the name the owner confirmed.
	static bool deletePlayer(uint32_t playerId, uint32_t accountId, std::string_view expectedName = {});
	// Characters of the account in one world (0: every world), for the character limit.
	static uint32_t countAccountCharacters(uint32_t accountId, uint16_t worldId);
	static std::vector<std::string> getPlayersByAccountId(uint32_t accountId);
	// worldId 0: the world of this process.
	static bool playerNameExists(const std::string& name, uint16_t worldId = 0);
	// Characters of the account with this name in the world of this process (every world with
	// everyWorld): (guid, world id).
	static std::vector<std::pair<uint32_t, uint16_t>> getAccountCharactersByName(uint32_t accountId,
	                                                                             std::string_view name,
	                                                                             bool everyWorld = false);
	static bool accountNameExists(const std::string& name);
	// Resolves a login identifier (account name or email) to the stored account name.
	static std::optional<std::string> resolveAccountNameByIdentifier(std::string_view identifier);

	static GuildWarVector getWarList(uint32_t guildId);
	static std::vector<std::pair<std::string, std::string>> getCastList(const std::string& password);

private:
	friend class SaveManager;

	using ItemMap = std::map<uint32_t, std::pair<std::shared_ptr<Item>, uint32_t>>;

	static void loadItems(ItemMap& itemMap, DBResult_ptr result);
	static void cleanupItemMap(ItemMap& itemMap);
	static void loadPlayerGuild(Player* player);
	static bool savePlayer(Player* player);
	static bool savePlayerQueries(Player* player, const Player::BestiaryDirtySnapshot& bestiarySnapshot);
};

#endif
