// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_PLAYER_H
#define FS_PLAYER_H

#include "configmanager.h"
#include "container.h"
#include "creature.h"
#include "cylinder.h"
#include "depotchest.h"
#include "depotlocker.h"
#include "enums.h"
#include "groups.h"
#include "guild.h"
#include "loyalty.h"
#include "outfit.h"
#include "party.h"
#include "protocolgame.h"
#include "protocolspectator.h"
#include "rewardchest.h"
#include "spell_effect_source.h"
#include "storeinbox.h"
#include "town.h"
#include "vocation.h"
#include "weapon_proficiency.h"
#include "kv/kv.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include <unordered_map>
#include <unordered_set>

enum VirtueMonk_t : uint8_t {
	VIRTUE_NONE = 0,
	VIRTUE_HARMONY = 1,
	VIRTUE_JUSTICE = 2,
	VIRTUE_SUSTAIN = 3,
};

enum Stance_t : uint8_t {
	STANCE_NONE = 0,
	STANCE_PROTECTOR = 1,
	STANCE_BLOOD_RAGE = 2,
	STANCE_DIVINE_DEFIANCE = 3,
	STANCE_SHARPSHOOTER = 4,
	STANCE_EXPOSE_WEAKNESS = 5,
	STANCE_SAP_STRENGTH = 6,
	STANCE_MASTER_OF_FLAMES = 7,
	STANCE_MASTER_OF_THUNDER = 8,
	STANCE_MASTER_OF_DECAY = 9,
	STANCE_SHARED_CONSERVATION = 10,
	STANCE_ELEMENTAL_SYNTHESIS = 11,
};

class House;
class NetworkMessage;
class Weapon;
class ProtocolGame;
class ProtocolSpectator;
class Npc;
class Party;
class SchedulerTask;
class Bed;
class Guild;
class KV;
class Monster;

enum skillsid_t
{
	SKILLVALUE_LEVEL = 0,
	SKILLVALUE_TRIES = 1,
	SKILLVALUE_PERCENT = 2,
};

enum fightMode_t : uint8_t
{
	FIGHTMODE_ATTACK = 1,
	FIGHTMODE_BALANCED = 2,
	FIGHTMODE_DEFENSE = 3,
};

enum tradestate_t : uint8_t
{
	TRADE_NONE,
	TRADE_INITIATED,
	TRADE_ACCEPT,
	TRADE_ACKNOWLEDGE,
	TRADE_TRANSFER,
};

enum attackHand_t : uint8_t
{
	HAND_LEFT,
	HAND_RIGHT,
};

struct VIPEntry
{
	VIPEntry(uint32_t guid, std::string_view name) : guid{guid}, name{name} {}

	uint32_t guid;
	std::string name;
};

struct DeathLogEntry
{
	uint32_t timestamp = 0;
	uint8_t color = 0;    // 0 = white (loss), 1 = red (blood)
	std::string message;
};

struct ProficiencySpellAugmentBonus
{
	int32_t damagePercent = 0;
	int32_t healingPercent = 0;
	int32_t criticalDamage = 0;
	int32_t criticalChance = 0;
	int32_t lifeLeech = 0;
	int32_t manaLeech = 0;
	int32_t manaCostPercent = 0;
	int32_t cooldownReduction = 0;
	int32_t secondaryGroupCooldownReduction = 0;
	int32_t additionalDuration = 0;
	int32_t additionalTargets = 0;
	int32_t affectedAreaEnlarged = 0;
};

struct OpenContainer
{
	ContainerWeakPtr container;
	uint16_t index = 0;
};

inline constexpr int16_t MINIMUM_SKILL_LEVEL = 10;

struct Skill
{
	uint64_t tries = 0;
	uint16_t level = MINIMUM_SKILL_LEVEL;
	uint8_t percent = 0;
};

using AutoLootMap = std::map<ItemId, std::pair<ItemId, bool>>;

struct AutoLootConfig
{
	AutoLootMap itemList;
	bool lootAnything = false;
	bool enabled = false;
	bool goldEnabled = false;
	std::string text;
};

struct ManagedLootContainer
{
	ItemId loot = 0;
	ItemId obtain = 0;
	uint64_t lootUid = 0;
	uint64_t obtainUid = 0;
};

using MuteCountMap = std::unordered_map<uint32_t, uint32_t>;

inline constexpr int32_t PLAYER_MIN_SPEED = 10;
inline constexpr int32_t PLAYER_MAX_BLESSINGS = 8;

inline constexpr int32_t AVATAR_TIMER_STORAGE = 50099;
inline constexpr int32_t AVATAR_DAMAGE_REDUCTION_PERCENT = 10;
inline constexpr int32_t DUAL_WIELD_DAMAGE_BOOST_STORAGE = 50001;

class Spell;

struct WorldInfo;

class Player final : public Creature, public Cylinder
{
friend class Item;

public:
	explicit Player(ProtocolGame_ptr p);
	~Player();

	// non-copyable
	Player(const Player&) = delete;
	Player& operator=(const Player&) = delete;

	Player* getPlayer() override { return this; }
	const Player* getPlayer() const override { return this; }
	Faction_t getFaction() const override { return FACTION_PLAYER; }

	void setID() override
	{
		if (id == 0) {
			id = playerAutoID++;
		}
	}

	virtual void setLossSkill(bool _skillLoss);

	static MuteCountMap muteCountMap;

	const std::string& getName() const override { return name; }
	void setName(std::string_view name) { this->name = name; }
	const std::string& getNameDescription() const override { return name; }
	std::string getDescription(int32_t lookDistance) const override;

	CreatureType_t getType() const override { return CREATURETYPE_PLAYER; }

	uint16_t getRandomMount() const;
	uint16_t getCurrentMount() const;
	void setCurrentMount(uint16_t mountId);
	bool isMounted() const { return defaultOutfit.lookMount != 0; }
	bool toggleMount(bool mount);
	bool changeMount(uint16_t mountId, bool checkList = true);
	bool tameMount(uint16_t mountId);
	bool untameMount(uint16_t mountId);
	bool ownsMount(const Mount* mount) const;
	bool hasMount(const Mount* mount) const;
	bool hasMounts() const;
	void dismount();

	void sendFYIBox(std::string_view message)
	{
		if (client) {
			client->sendFYIBox(message);
		}
	}

	void setGUID(uint32_t guid) { this->guid = guid; }
	uint32_t getGUID() const { return guid; }
	void setBestiaryKillCount(uint16_t raceId, uint32_t count);
	std::pair<uint32_t, uint32_t> addBestiaryKillCount(uint16_t raceId, uint32_t amount = 1);
	uint32_t getBestiaryKillCount(uint16_t raceId) const;
	const std::unordered_map<uint16_t, uint32_t>& getBestiaryKillMap() const { return bestiaryKills; }
	struct BestiaryDirtySnapshot
	{
		uint64_t snapshotId = 0;
		std::unordered_set<uint16_t> modifiedRaceIds;
	};
	BestiaryDirtySnapshot getBestiaryDirtySnapshot() const;
	void acknowledgeBestiaryDirty(const BestiaryDirtySnapshot& snapshot);
	void clearBestiaryDirty();
	struct BestiaryKillResult
	{
		uint32_t victimId = 0;
		uint16_t raceId = 0;
		uint32_t oldCount = 0;
		uint32_t newCount = 0;
		bool charmPointsAwarded = false;
	};
	void setPendingBestiaryKill(BestiaryKillResult result);
	std::optional<BestiaryKillResult> takePendingBestiaryKill(uint32_t victimId, uint16_t raceId);
	void setWorldId(uint16_t worldId) { this->worldId = worldId; }
	uint16_t getWorldId() const { return worldId; }
	bool getSaveFlag() const { return saveFlag; }
	void setSaveFlag(bool value) { saveFlag = value; }
	bool canSeeInvisibility() const override { return hasFlag(PlayerFlag_CanSenseInvisibility) || group->access; }

	void removeList() override;
	void addList() override;
	void kickPlayer(bool displayEffect);
	void disconnectForPersistenceFailure();
	bool isPersistenceQuarantined() const { return persistenceQuarantined; }

	static uint64_t getExpForLevel(const uint64_t lv)
	{
		return (((lv - 6ULL) * lv + 17ULL) * lv - 12ULL) / 6ULL * 100ULL;
	}

	uint16_t getStaminaMinutes() const { return staminaMinutes; }

	uint64_t getBankBalance() const { return bankBalance; }
	void setBankBalance(uint64_t balance) { bankBalance = balance; }
	uint64_t getPreyWildcards() const { return preyWildcards; }
	void setPreyWildcards(uint64_t value) { preyWildcards = value; }
	uint32_t getBestiaryCharmPoints() const { return bestiaryCharmPoints; }
	void setBestiaryCharmPoints(uint32_t value) { bestiaryCharmPoints = value; }
	std::pair<uint32_t, uint32_t> addBestiaryCharmPoints(uint32_t amount);
	uint32_t getBosstiaryPoints() const { return bosstiaryPoints; }
	std::pair<uint32_t, uint32_t> addBosstiaryPoints(uint32_t amount);

	// Offline Training
	static constexpr int32_t SKILL_OFFLINE_AUTO = 255;
	bool addOfflineTrainingTries(skills_t skill, uint64_t tries);
	void applyOfflineTraining(uint32_t trainingTime);

	void addOfflineTrainingTime(int32_t addTime)
	{
		offlineTrainingTime = std::min<int32_t>(12 * 3600 * 1000, offlineTrainingTime + addTime);
	}
	void removeOfflineTrainingTime(int32_t removeTime)
	{
		offlineTrainingTime = std::max<int32_t>(0, offlineTrainingTime - removeTime);
	}
	int32_t getOfflineTrainingTime() const { return offlineTrainingTime; }

	int32_t getOfflineTrainingSkill() const { return offlineTrainingSkill; }
	void setOfflineTrainingSkill(int32_t skill) { offlineTrainingSkill = skill; }

	Guild_ptr getGuild() const { return guild.lock(); }
	void setGuild(Guild_ptr guild);

	GuildRank_ptr getGuildRank() const { return guildRank.lock(); }
	void setGuildRank(GuildRank_ptr newGuildRank) { guildRank = newGuildRank; }

	bool isGuildMate(const Player* player) const;

	std::string_view getGuildNick() const { return guildNick; }
	void setGuildNick(std::string nick) { guildNick = nick; }

	bool isInWar(const Player* player) const;
	bool isInWarList(uint32_t guildId) const;

	uint16_t getClientIcons() const;
	uint64_t getClientIcons64() const;
	IconBakragore_t getBakragoreIcon() const;

	const GuildWarVector& getGuildWarVector() const { return guildWarVector; }

	Vocation* getVocation() const { return vocation.get(); }

	void doReset(); // reset system (handled in Lua, retained for backward compat)

	uint32_t getResetCount() const {
		return reset;
	}
	void setResetCount(uint32_t count) {
		reset = count;
	}
	void addResetCount(uint32_t amount = 1);
	void addReset(uint32_t count = 1); // deprecated: use addResetCount
	int32_t getResetAttackSpeedBonus() const {
		return resetAttackSpeedBonus;
	}
	void setResetAttackSpeedBonus(int32_t value) {
		resetAttackSpeedBonus = value;
	}
	float getResetDamageBonus() const {
		return resetDamageBonus;
	}
	void setResetDamageBonus(float value) {
		resetDamageBonus = std::max(0.0f, value);
	}
	void clearPreyCombatBonuses();
	void setPreyDamageBoost(std::string monsterName, uint16_t value);
	void setPreyDamageReduction(std::string monsterName, uint16_t value);
	uint16_t getPreyDamageBoost(std::string_view monsterName) const;
	uint16_t getPreyDamageReduction(std::string_view monsterName) const;

	// Task Hunting / Bounty / Weekly / Soulseals
	uint64_t getTaskHuntingPoints() const { return taskHuntingPoints; }
	void setTaskHuntingPoints(uint64_t points) { taskHuntingPoints = points; }
	void addTaskHuntingPoints(uint64_t points);
	[[nodiscard]] bool removeTaskHuntingPoints(uint64_t points);

	uint64_t getBountyPoints() const { return bountyPoints; }
	void setBountyPoints(uint64_t points) { bountyPoints = points; }
	void addBountyPoints(uint64_t points);
	[[nodiscard]] bool removeBountyPoints(uint64_t points);

	uint64_t getSoulsealsPoints() const { return soulsealsPoints; }
	void setSoulsealsPoints(uint64_t points) { soulsealsPoints = points; }
	void addSoulsealsPoints(uint64_t points);
	[[nodiscard]] bool removeSoulsealsPoints(uint64_t points);

	bool hasWeeklyExpansion() const { return m_hasWeeklyExpansion; }
	void setWeeklyExpansion(bool has) { m_hasWeeklyExpansion = has; }
	float getResetDefenseBonus() const {
		return resetDefenseBonus;
	}
	void setResetDefenseBonus(float value) {
		resetDefenseBonus = std::max(0.0f, value);
	}
	float getResetHealingBonus() const {
		return resetHealingBonus;
	}
	void setResetHealingBonus(float value) {
		resetHealingBonus = std::max(0.0f, value);
	}
	float getResetHpBonus() const {
		return resetHpBonus;
	}
	void setResetHpBonus(float value) {
		resetHpBonus = std::max(0.0f, value);
	}
	float getResetManaBonus() const {
		return resetManaBonus;
	}
	void setResetManaBonus(float value) {
		resetManaBonus = std::max(0.0f, value);
	}
	float getResetManaPotionBonus() const {
		return resetManaPotionBonus;
	}
	void setResetManaPotionBonus(float value) {
		resetManaPotionBonus = std::max(0.0f, value);
	}
	float getResetManaSpellBonus() const {
		return resetManaSpellBonus;
	}
	void setResetManaSpellBonus(float value) {
		resetManaSpellBonus = std::max(0.0f, value);
	}

	OperatingSystem_t getOperatingSystem() const { return operatingSystem; }
	void setOperatingSystem(OperatingSystem_t clientos) { operatingSystem = clientos; }

	uint16_t getProtocolVersion() const
	{
		if (!client) {
			return 0;
		}

		return client->getVersion();
	}

	bool hasSecureMode() const { return isSecureModeEnabled(); }

	void setParty(Party* party);
	Party* getParty() const { return party.lock().get(); }
	PartyShields_t getPartyShield(const Player* player) const;
	bool isInviting(const Player* player) const;
	bool isPartner(const Player* player) const;
	void sendPlayerPartyIcons(Player* player);
	bool addPartyInvitation(Party* party);
	void removePartyInvitation(Party* party);
	void clearPartyInvitations();

	GuildEmblems_t getGuildEmblem(const Player* player, bool useGuildMembershipEmblems = false) const;
	void reloadWarList(bool updateVisuals = true);

	uint64_t getSpentMana() const { return manaSpent; }

	bool hasFlag(PlayerFlags value) const { return (group->flags & value) != 0; }

	void addBlessing(uint8_t blessing, uint8_t count = 1);
	void removeBlessing(uint8_t blessing, uint8_t count = 1);
	bool hasBlessing(uint8_t blessing) const;
	uint8_t getBlessingCount(uint8_t blessing) const;
	void sendBlessStatus();
	double getEquipmentLossPercent(bool isContainer) const;
	uint8_t getBlessingReduction() const;

	const std::vector<DeathLogEntry>& getDeathLog() const { return m_deathLog; }
	void addDeathLog(uint32_t timestamp, uint8_t color, std::string_view message);

	uint8_t getHarmony() const { return m_harmony; }
	void setHarmony(uint8_t value) {
		uint8_t minHarmony = (getVirtue() == VIRTUE_HARMONY) ? 1 : 0;
		m_harmony = static_cast<uint8_t>(std::clamp<int>(value, minHarmony, 5));
		sendMonkData();
	}
	void addHarmony(uint8_t value) { setHarmony(m_harmony + value); }
	void removeHarmony(uint8_t value) {
		int newVal = static_cast<int>(m_harmony) - static_cast<int>(value);
		setHarmony(static_cast<uint8_t>(std::max(newVal, 0)));
	}

	bool isSerene() const { return m_serene; }
	void setSerene(bool serene) { m_serene = serene; sendMonkData(); }

	uint64_t getSereneCooldown() const {
		uint64_t now = OTSYS_TIME();
		if (m_serene_cooldown > now) {
			return m_serene_cooldown - now;
		}
		return 0;
	}
	void setSereneCooldown(uint64_t addTime) {
		m_serene_cooldown = OTSYS_TIME() + addTime;
	}

	VirtueMonk_t getVirtue() const { return m_virtue; }
	void setVirtue(VirtueMonk_t virtue) {
		switch (virtue) {
			case VIRTUE_HARMONY:
			case VIRTUE_JUSTICE:
			case VIRTUE_SUSTAIN:
				m_virtue = virtue;
				break;
			default:
				m_virtue = VIRTUE_NONE;
				break;
		}
		sendMonkData();
		sendStanceProtocol();
	}

	void sendMonkData();
	void sendWheelFocusMasteryClientState(const std::string& state, uint32_t durationMs = 0);
	void sendStanceProtocol() const;
	std::vector<uint16_t> buildActiveStanceSpellIds() const;
	Stance_t getStance() const { return m_stancePrimary; }
	Stance_t getElementalStance() const { return m_stanceElemental; }
	CombatType_t getPendingElementConversion() const { return m_pendingElementConversion; }
	void setPendingElementConversion(CombatType_t type) { m_pendingElementConversion = type; }
	bool setStance(Stance_t stance);
	bool setElementalStance(Stance_t stance);
	void persistStances() const;
	void restoreStances();
	static bool isElementalStance(Stance_t stance);
	static bool isStanceCompatibleWithVocation(Stance_t stance, uint16_t vocationBaseId);
	static uint16_t getStanceSpellId(Stance_t stance);

	void clearCooldowns();

	bool isOffline() const { return (getID() == 0); }
	void disconnect()
	{
		if (client) {
			client->disconnect();
		}
	}
	uint32_t getIP() const;
	uint32_t getLastIP() const { return lastIP; }

	void addContainer(uint8_t cid, Container* container);
	void closeContainer(uint8_t cid);
	void setContainerIndex(uint8_t cid, uint16_t index);

	Container* getContainerByID(uint8_t cid);
	ContainerPtr getContainerByIDRef(uint8_t cid);
	int8_t getContainerID(const Container* container) const;
	uint16_t getContainerIndex(uint8_t cid) const;

	bool canOpenCorpse(uint32_t ownerId) const;

	void setStorageValue(const uint32_t key, const std::optional<int64_t> value) override;
	void loadStorageValue(uint32_t key, int64_t value);
	const std::unordered_set<uint32_t>& getModifiedStorageKeys() const { return modifiedStorageKeys; }
	const std::unordered_set<uint32_t>& getRemovedStorageKeys() const { return removedStorageKeys; }
	bool hasStorageDirty() const { return !modifiedStorageKeys.empty() || !removedStorageKeys.empty(); }
	struct StorageDirtySnapshot
	{
		uint64_t snapshotId = 0;
		std::unordered_set<uint32_t> modifiedKeys;
		std::unordered_set<uint32_t> removedKeys;
	};
	StorageDirtySnapshot getStorageDirtySnapshot() const;
	void acknowledgeStorageDirty(const StorageDirtySnapshot& snapshot);
	void clearStorageDirty();
	bool saveDailyReward();

	void setGroup(const std::shared_ptr<Group>& newGroup) { group = newGroup; }
	Group* getGroup() const { return group.get(); }

	void setLastDepotId(int16_t newId) { lastDepotId = newId; }
	int16_t getLastDepotId() const { return lastDepotId; }

	int32_t getIdleTime() const { return idleTime; }

	void resetIdleTime() { idleTime = 0; }

	bool isInGhostMode() const override { return ghostMode; }
	bool canSeeGhostMode(const Creature* creature) const override;
	void switchGhostMode() { ghostMode = !ghostMode; }

	uint32_t getAccount() const { return accountNumber; }
	AccountType_t getAccountType() const { return accountType; }
	uint32_t getLevel() const { return level; }
	void setSpellAimPosition(const Position& pos)
	{
		m_spellAimPosition = pos;
		m_hasSpellAim = true;
	}
	void clearSpellAimPosition() { m_hasSpellAim = false; }
	bool hasSpellAimPosition() const { return m_hasSpellAim; }
	const Position& getSpellAimPosition() const { return m_spellAimPosition; }
	void setSpellAimAtTargetEnabled(uint16_t spellId, uint8_t enabled)
	{
		if (enabled == 1) {
			m_spellActivedAimMap[spellId] = 1;
		} else {
			m_spellActivedAimMap.erase(spellId);
		}
	}
	bool isSpellAimAtTargetEnabled(uint16_t spellId) const
	{
		const auto it = m_spellActivedAimMap.find(spellId);
		return it != m_spellActivedAimMap.end() && it->second == 1;
	}
	uint32_t getReset() const { return reset; }
	void setReset(uint32_t newReset) { reset = newReset; }
	uint8_t getLevelPercent() const { return levelPercent; }
	uint32_t getMagicLevel() const
	{
		int32_t ml = magLevel + loyaltyMagicBonus + varStats[STAT_MAGICPOINTS];
		if (ConfigManager::getBoolean(ConfigManager::WEAPON_PROFICIENCY_SYSTEM_ENABLED)) {
			int32_t bonus = static_cast<int32_t>(weaponProficiency().getSkillBonus(SKILL_MAGLEVEL));
			ml += bonus;
		}
		return std::max<int32_t>(0, ml);
	}
	uint32_t getSpecialMagicLevel(CombatType_t type) const
	{
		int32_t base = specialMagicLevelSkill[combatTypeToIndex(type)];
		if (ConfigManager::getBoolean(ConfigManager::WEAPON_PROFICIENCY_SYSTEM_ENABLED)) {
			base += static_cast<int32_t>(weaponProficiency().getSpecializedMagic(type));
		}
		if (m_stancePrimary == STANCE_DIVINE_DEFIANCE && (type == COMBAT_HOLYDAMAGE || type == COMBAT_HEALING)) {
			base += static_cast<int32_t>(getSkillLevel(SKILL_DISTANCE) * 0.075);
		} else if (m_stancePrimary == STANCE_ELEMENTAL_SYNTHESIS &&
		           (type == COMBAT_ICEDAMAGE || type == COMBAT_EARTHDAMAGE)) {
			base += static_cast<int32_t>(getMagicLevel() * 0.10);
		}
		return std::max<int32_t>(0, base);
	}
	int32_t getExperienceRate(ExperienceRateType type) const { return experienceRate[static_cast<size_t>(type)]; }
	uint16_t getBaseXpGain() const
	{
		return static_cast<uint16_t>(std::clamp<int32_t>(getExperienceRate(ExperienceRateType::BASE), 0, std::numeric_limits<uint16_t>::max()));
	}
	uint16_t getDisplayGrindingXpBoost() const
	{
		return static_cast<uint16_t>(std::clamp<int32_t>(getExperienceRate(ExperienceRateType::LOW_LEVEL) - 100, 0, std::numeric_limits<uint16_t>::max()));
	}
	uint16_t getXpBoostPercent() const { return xpBoostPercent; }
	uint16_t getDisplayXpBoostPercent() const { return xpBoostTime > 0 ? xpBoostPercent : 0; }
	uint16_t getStaminaXpBoost() const
	{
		return static_cast<uint16_t>(std::clamp<int32_t>(getExperienceRate(ExperienceRateType::STAMINA), 0, std::numeric_limits<uint16_t>::max()));
	}
	uint16_t getXpBoostTime() const { return xpBoostTime; }
	uint32_t getBaseMagicLevel() const { return magLevel; }
	// Loyalty: points of the account and the whole levels they add to the trained ones. The
	// trained levels, tries and mana spent never contain them.
	uint32_t getLoyaltyPoints() const { return loyaltyPoints; }
	void setLoyaltyPoints(uint32_t points);
	int64_t getLoyaltyDay() const { return loyaltyDay; }
	void setLoyaltyDay(int64_t day) { loyaltyDay = day; }
	uint8_t getLoyaltyPercent() const { return loyaltyPercent; }
	uint16_t getLoyaltySkillBonus(uint8_t skill) const { return loyaltySkillBonus[skill]; }
	uint16_t getLoyaltyMagicBonus() const { return loyaltyMagicBonus; }
	Loyalty::Progress getLoyaltyProgress(uint8_t skill) const { return loyaltyProgress[skill]; }
	// After a change of points, settings, vocation or load.
	void refreshLoyalty(bool notify = true);
	// After a change of level or progress. True when the bonus changed; the caller sends it.
	bool updateLoyaltySkill(uint8_t skill);
	bool updateLoyaltyMagic();
	void sendLoyaltyOffer();
	void sendLoyalty();

	uint8_t getMagicLevelPercent() const { return magLevelPercent; }
	uint8_t getSoul() const { return soul; }
	bool isAccessPlayer() const { return group->access; }
	bool isPremium() const;
	void setPremiumTime(time_t premiumEndsAt);

	// Token Protection System
	bool isTokenProtected() const { return tokenProtected; }
	void setTokenProtected(bool protected_) { tokenProtected = protected_; }
	std::string_view getTokenHash() const { return tokenHash; }
	void setTokenHash(std::string_view hash) { tokenHash = hash; }
	bool canMoveOwnItems(const Item* item) const;
	bool isTokenLocked() const { return tokenLocked; }
	void setTokenLocked(bool locked) { tokenLocked = locked; }
	bool unlockWithToken(const std::string& token);

	bool setVocation(uint16_t vocId);
	uint16_t getVocationId() const { return vocation->getId(); }
	bool isSorcerer() const { return vocation->getId() == 1 || vocation->getFromVocation() == 1; }
	bool isDruid() const { return vocation->getId() == 2 || vocation->getFromVocation() == 2; }
	bool isPaladin() const { return vocation->getId() == 3 || vocation->getFromVocation() == 3; }
	bool isKnight() const { return vocation->getId() == 4 || vocation->getFromVocation() == 4; }
	bool isMonk() const
	{
		return ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED) &&
		       (vocation->getId() == 9 || vocation->getFromVocation() == 9);
	}

	bool isAvatarActive() const {
		auto val = getStorageValue(AVATAR_TIMER_STORAGE);
		return val.has_value() && val.value() > static_cast<int64_t>(OTSYS_TIME());
	}

	PlayerSex_t getSex() const { return sex; }
	void setSex(PlayerSex_t);
	uint64_t getExperience() const { return experience; }

	time_t getLastLoginSaved() const { return lastLoginSaved; }
	uint64_t getOnlineTimeAt(time_t now) const
	{
		const uint64_t elapsed = onlineTimeSessionStart && now > onlineTimeSessionStart ?
		    static_cast<uint64_t>(now - onlineTimeSessionStart) : 0;
		return elapsed > UINT64_MAX - onlineTimeAtLogin ? UINT64_MAX : onlineTimeAtLogin + elapsed;
	}

	time_t getLastLogout() const { return lastLogout; }

	const Position& getLoginPosition() const { return loginPosition; }
	const Position& getTemplePosition() const { return town->getTemplePosition(); }
	Town* getTown() const { return town.get(); }
	void setTown(const std::shared_ptr<Town>& town) { this->town = town; }

	void clearModalWindows();
	bool hasModalWindowOpen(uint32_t modalWindowId) const;
	void onModalWindowHandled(uint32_t modalWindowId);

	bool isPushable() const override;
	uint32_t isMuted() const;
	void addMessageBuffer();
	void removeMessageBuffer();

	bool removeItemOfType(ItemId itemId, uint32_t amount, int32_t subType, bool ignoreEquipped = false) const;

	uint32_t getCapacity() const
	{
		if (hasFlag(PlayerFlag_CannotPickupItem)) {
			return 0;
		} else if (hasFlag(PlayerFlag_HasInfiniteCapacity)) {
			return std::numeric_limits<uint32_t>::max();
		}
		return static_cast<uint32_t>(std::max<int32_t>(0, static_cast<int32_t>(capacity) + varStats[STAT_CAPACITY]));
	}

	uint32_t getFreeCapacity() const
	{
		if (hasFlag(PlayerFlag_CannotPickupItem)) {
			return 0;
		} else if (hasFlag(PlayerFlag_HasInfiniteCapacity)) {
			return std::numeric_limits<uint32_t>::max();
		}
		return static_cast<uint32_t>(std::max<int32_t>(0, static_cast<int32_t>(capacity) + varStats[STAT_CAPACITY] - static_cast<int32_t>(inventoryWeight)));
	}

	int32_t getMaxHealth() const override { return std::max<int32_t>(1, healthMax + varStats[STAT_MAXHITPOINTS] + static_cast<int32_t>(std::round(resetHpBonus))); }
	uint32_t getMana() const { return mana; }
	uint32_t getMaxMana() const { return std::max<int32_t>(0, manaMax + varStats[STAT_MAXMANAPOINTS] + static_cast<int32_t>(std::round(resetManaBonus))); }

	Item* getInventoryItem(slots_t slot) const;
	Item* getInventoryItem(uint32_t slot) const;
	std::shared_ptr<Item> getInventoryItemShared(slots_t slot) const;
	std::vector<std::shared_ptr<Item>> getEquippedItems() const;
	std::vector<std::shared_ptr<Item>> getEquippedAugmentItems() const;
	std::vector<std::shared_ptr<Item>> getEquippedAugmentItemsByType(Augment_t augmentType) const;
	void clearProficiencySpellAugments();
	void addProficiencySpellAugment(ItemId weaponId, uint16_t spellId, Augment_t augmentType, double value);
	ProficiencySpellAugmentBonus getProficiencySpellAugmentBonus(uint16_t spellId) const;
	void clearWheelSpellAugments();
	void addWheelSpellAugment(std::string spellName, Augment_t augmentType, double value);
	ProficiencySpellAugmentBonus getWheelSpellAugmentBonus(std::string_view spellName) const;
	bool getWheelSpellAdditionalArea(std::string_view spellName) const;
	int32_t getWheelSpellAdditionalTarget(std::string_view spellName) const;
	int32_t getWheelSpellAdditionalDuration(std::string_view spellName) const;

	WeaponProficiency& weaponProficiency() { assert(m_weaponProficiency); return *m_weaponProficiency; }
	const WeaponProficiency& weaponProficiency() const { assert(m_weaponProficiency); return *m_weaponProficiency; }

	bool hasInventoryItem(slots_t slot, const std::shared_ptr<const Item>& item) const;
	bool isInventorySlot(slots_t slot) const;

	bool isItemAbilityEnabled(slots_t slot) const { return inventoryAbilities[slot]; }
	void setItemAbility(slots_t slot, bool enabled) { inventoryAbilities[slot] = enabled; }

	void setVarSkill(skills_t skill, int32_t modifier) { varSkills[skill] += modifier; }

	void setVarSpecialSkill(SpecialSkills_t skill, int32_t modifier) { varSpecialSkills[skill] += modifier; }
	void setTemporaryDeathLossReduction(int32_t value) { temporaryDeathLossReduction = std::max<int32_t>(0, value); }
	void clearTemporaryDeathLossReduction() { temporaryDeathLossReduction = 0; }

	void setSpecialMagicLevelSkill(CombatType_t type, int16_t modifier)
	{
		specialMagicLevelSkill[combatTypeToIndex(type)] += modifier;
	}

	void setExperienceRate(ExperienceRateType type, int32_t rate) { experienceRate[static_cast<size_t>(type)] = rate; }
	void addExperienceRate(ExperienceRateType type, int32_t rate) { experienceRate[static_cast<size_t>(type)] += rate; }
	void setXpBoostPercent(int32_t percent)
	{
		xpBoostPercent = static_cast<uint16_t>(std::clamp<int32_t>(percent, 0, 255));
	}
	void setXpBoostTime(uint16_t timeLeft)
	{
		xpBoostTime = timeLeft;
		if (xpBoostTime == 0) {
			xpBoostPercent = 0;
		}
	}

	void setVarStats(stats_t stat, int32_t modifier);
	int32_t getDefaultStats(stats_t stat) const;

	int32_t getHelmetCooldownReduction() const { return helmetCooldownReduction; }
	void setHelmetCooldownReduction(int32_t value) { helmetCooldownReduction = value; }

	void addConditionSuppressions(uint64_t conditions);
	void removeConditionSuppressions(uint64_t conditions);

	DepotChest* getDepotChest(uint32_t depotId, bool autoCreate);
	DepotLocker* getDepotLocker(uint32_t depotId);
	void checkDepotBoxes(DepotChest* chest);
	bool isLoading() const { return loading; }
	void setLoading(bool b) { loading = b; }
	RewardChest& getRewardChest();
	Inbox* getInbox();
	Inbox* getInbox(uint32_t depotId);
	StoreInbox* getStoreInbox() const { return storeInbox.get(); }
	void onReceiveMail() const;
	bool isNearDepotBox() const;

	bool canSee(const Position& pos) const override;
	bool canSeeCreature(const Creature* creature) const override;

	bool canWalkthrough(const Creature* creature) const;
	bool canWalkthroughEx(const Creature* creature) const;

	RaceType_t getRace() const override { return RACE_BLOOD; }

	uint64_t getMoney() const;

	// safe-trade functions
	void setTradeState(tradestate_t state) { tradeState = state; }
	tradestate_t getTradeState() const { return tradeState; }
	Item* getTradeItem() { return tradeItem.lock().get(); }
	std::shared_ptr<Item> getTradeItemRef() { return tradeItem.lock(); }
	void setTradeItem(const std::shared_ptr<Item>& item) { tradeItem = item; }
	void setTradePartner(const std::shared_ptr<Player>& partner) { tradePartner = partner; }
	std::shared_ptr<Player> getTradePartner() { return tradePartner.lock(); }

	// shop functions
	void setShopOwner(Npc* owner, int32_t onBuy, int32_t onSell);

	Npc* getShopOwner(int32_t& onBuy, int32_t& onSell)
	{
		onBuy = purchaseCallback;
		onSell = saleCallback;
		return shopOwner.lock().get();
	}

	const Npc* getShopOwner(int32_t& onBuy, int32_t& onSell) const
	{
		onBuy = purchaseCallback;
		onSell = saleCallback;
		return shopOwner.lock().get();
	}

	// V.I.P. functions
	void notifyStatusChange(Player* loginPlayer, VipStatus_t status);
	bool removeVIP(uint32_t vipGuid);
	bool addVIP(uint32_t vipGuid, std::string_view vipName, VipStatus_t status);
	bool addVIPInternal(uint32_t vipGuid);

	// follow functions
	bool setFollowCreature(Creature* creature) override;
	void goToFollowCreature() override;

	// follow events
	void onFollowCreature(const Creature* creature) override;

	// walk events
	using Creature::onWalk;
	void onWalk(Direction& dir) override;
	void onWalkAborted() override;
	void onWalkComplete() override;
	bool shouldScheduleWalkCompletion() const override;

	void stopWalk();
	void openShopWindow(const std::list<ShopInfo>& shop);
	bool closeShopWindow(bool sendCloseShopWindow = true);
	bool updateSaleShopList(const Item* item);
	void scheduleSaleItemList();
	void flushSaleItemList();
	bool hasShopItem(uint32_t itemId, uint8_t subType) const;
	bool hasShopItemForSale(uint32_t itemId, uint8_t subType) const;

	bool isWearingImbuedItem() const {
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			Item* item = getInventoryItem(static_cast<slots_t>(slot));
			if (item && item->hasImbuements()) {
				return true;
			}
		}
		return false;
	}

	void setChaseMode(bool mode);
	void setFightMode(fightMode_t mode) { fightMode = mode; }
	void setFightMode(fightMode_t stance, bool chase, bool secure);
	void setSecureMode(bool mode) { secureMode = mode; }

	void setAttackSpeed(uint32_t speed) { attackSpeed = speed; }
	uint32_t getAttackSpeed() const;
	uint32_t getRawAttackSpeed() const;
	uint32_t getEquipmentAttackSpeedPercent() const;
	uint32_t getEquipmentDamagePercent() const;
	uint32_t getEquipmentDamageReductionPercent() const;

	// combat functions
	bool setAttackedCreature(Creature* creature) override;
	bool isImmune(CombatType_t type) const override;
	bool isImmune(ConditionType_t type) const override;
	void setRootImmunity();
	bool isRootImmune() const;
	void setFearImmunity();
	bool isFearImmune() const;
	bool hasShield() const;
	bool hasRealShield() const;
	bool isAttackable() const override;
	static bool lastHitIsPlayer(Creature* lastHitCreature);

	void changeHealth(int32_t healthChange, bool sendHealthChange = true) override;
	void changeMana(int32_t manaChange);
	void changeSoul(int32_t soulChange);

	bool isPzLocked() const { return pzLocked; }
	BlockType_t blockHit(const std::shared_ptr<Creature>& attacker, CombatType_t combatType, int32_t& damage, bool checkDefense = false,
	                     bool checkArmor = false, bool field = false, bool ignoreResistances = false, CombatOrigin origin = ORIGIN_NONE) override;
	void doAttacking(uint32_t interval) override;
	bool hasExtraSwing() override { return lastAttack > 0 && ((OTSYS_TIME() - lastAttack) >= getAttackSpeed()); }
	void maintainAttackFlow();

	uint16_t getSpecialSkill(uint8_t skill) const
	{
		return static_cast<uint16_t>(std::max<int32_t>(0, varSpecialSkills[skill]));
	}
	uint16_t getSkillLevel(uint8_t skill) const
	{
		int32_t base = skills[skill].level + loyaltySkillBonus[skill] + varSkills[skill];
		if (ConfigManager::getBoolean(ConfigManager::WEAPON_PROFICIENCY_SYSTEM_ENABLED)) {
			int32_t bonus = static_cast<int32_t>(weaponProficiency().getSkillBonus(static_cast<skills_t>(skill)));
			return static_cast<uint16_t>(std::max<int32_t>(0, base + bonus));
		}
		return static_cast<uint16_t>(std::max<int32_t>(0, base));
	}
	uint16_t getSpecialMagicLevelSkill(CombatType_t type) const
	{
		return static_cast<uint16_t>(std::max<int32_t>(0, specialMagicLevelSkill[combatTypeToIndex(type)]));
	}
	uint16_t getBaseSkill(uint8_t skill) const { return skills[skill].level; }
	uint8_t getSkillPercent(uint8_t skill) const { return skills[skill].percent; }
	uint64_t getSkillTries(uint8_t skill) const { return skills[skill].tries; }

	bool getAddAttackSkill() const { return addAttackSkillPoint; }
	BlockType_t getLastAttackBlockType() const { return lastAttackBlockType; }

	Item* getWeapon(slots_t slot, bool ignoreAmmo) const;
	Item* getWeapon(bool ignoreAmmo = false) const;
	WeaponType_t getWeaponType() const;
	int32_t getWeaponSkill(const Item* item) const;
	void getShieldAndWeapon(const Item*& shield, const Item*& weapon) const;
	bool isDualWielding() const;

	void switchAttackHand() { lastAttackHand = lastAttackHand == HAND_LEFT ? HAND_RIGHT : HAND_LEFT; }
	slots_t getAttackHand() const { return lastAttackHand == HAND_LEFT ? CONST_SLOT_LEFT : CONST_SLOT_RIGHT; }
	void switchBlockSkillAdvance() { blockSkillAdvance = !blockSkillAdvance; }
	bool getBlockSkillAdvance() const { return blockSkillAdvance; }
	int32_t getDualWieldDamageBoost() const;

	void drainHealth(const std::shared_ptr<Creature>& attacker, int32_t damage) override;
	void drainMana(const std::shared_ptr<Creature>& attacker, int32_t manaLoss);

	void addManaSpent(uint64_t amount, bool artificial = false);
	void removeManaSpent(uint64_t amount, bool notify = false);

	void addSkillAdvance(skills_t skill, uint64_t count, bool artificial = false);
	void removeSkillTries(skills_t skill, uint64_t count, bool notify = false);

	int32_t getMantraTotal() const;
	int16_t getMantraAbsorbPercent(int32_t mantraTotal) const;

	int32_t getArmor() const override;
	int32_t getDefense() const override;
	float getCombatAbsorbPercent(CombatType_t combatType) const;
	void addCombatAbsorbPercent(CombatType_t combatType, float modifier)
	{
		varCombatAbsorbPercent[combatTypeToIndex(combatType)] += modifier;
	}

	float getMitigation() const override;
	void addMitigation(float modifier) { varMitigation += modifier; }
	void addWheelMitigationMultiplier(float modifier) { varWheelMitigationMultiplier += modifier; }
	float getWheelDodgeChance() const { return varWheelDodgeChance; }
	void addWheelDodgeChance(float modifier) { varWheelDodgeChance += modifier; }
	bool hasWheelBallisticMastery() const { return wheelBallisticMastery; }
	void setWheelBallisticMastery(bool enabled) { wheelBallisticMastery = enabled; }
	bool hasWheelGuidingPresence() const { return wheelGuidingPresence; }
	void setWheelGuidingPresence(bool enabled) { wheelGuidingPresence = enabled; }
	bool hasWheelSanctuary() const { return wheelSanctuary; }
	void setWheelSanctuary(bool enabled);
	void triggerWheelSanctuary(uint8_t harmonyConsumed, const Position& position);
	void applyWheelSanctuaryCombatBonus(CombatDamage& damage, const Creature* target) const;
	int32_t getWheelSanctuaryHealingBonusPercent(const Creature* healTarget) const;
	int32_t getWheelBallisticMasteryCriticalBonus(CombatOrigin origin) const;
	int32_t getWheelBallisticMasteryElementPierce(CombatType_t combatType) const;
	bool hasWheelRunicMastery() const { return wheelRunicMastery; }
	void setWheelRunicMastery(bool enabled) { wheelRunicMastery = enabled; }
	void tryWheelRunicMastery(const Spell* runeSpell);
	void clearWheelRunicMasteryBonus() { wheelRunicMasteryBonus = 0; }
	int32_t getWheelRunicMasteryBonus() const { return wheelRunicMasteryBonus; }
	bool hasWheelFocusMastery() const { return wheelFocusMastery; }
	void setWheelFocusMastery(bool enabled);
	void tryArmWheelFocusMastery(const Spell* spell);
	void resetWheelFocusMasteryCastMultiplier() { wheelFocusMasteryCastMultiplier = 1.0f; }
	float consumeWheelFocusMasteryForCast(const Spell* spell);
	void applyWheelFocusMasteryCastMultiplier(CombatDamage& damage) const;

	float getAttackFactor() const override;
	float getDefenseFactor() const override;

	void addCombatExhaust(uint32_t ticks);
	void addHealExhaust(uint32_t ticks);
	void addInFightTicks(bool pzlock = false);

	uint64_t getGainedExperience(const std::shared_ptr<Creature>& attacker) const override;
	uint64_t getGainedExperience(const std::shared_ptr<Creature>& attacker, double damageRatio) const override;

	// combat event functions
	void onAddCondition(ConditionType_t type) override;
	void onAddCombatCondition(ConditionType_t type) override;
	void onEndCondition(ConditionType_t type) override;
	void onCombatRemoveCondition(const Condition_ptr& condition) override;
	void onAttackedCreature(const std::shared_ptr<Creature>& target, bool addFightTicks = true) override;
	void onAttacked() override;
	void onAttackedCreatureDrainHealth(const std::shared_ptr<Creature>& target, int32_t points) override;
	void onTargetCreatureGainHealth(const std::shared_ptr<Creature>& target, int32_t points) override;
	bool onKilledCreature(const std::shared_ptr<Creature>& target, bool lastHit = true) override;
	void onGainExperience(uint64_t gainExp, const std::shared_ptr<Creature>& target) override;
	void onGainSharedExperience(uint64_t gainExp, const std::shared_ptr<Creature>& source);
	void onAttackedCreatureBlockHit(BlockType_t blockType) override;
	void onBlockHit() override;
	void onChangeZone(ZoneType_t zone) override;
	void onAttackedCreatureChangeZone(ZoneType_t zone) override;
	void onIdleStatus() override;
	void onPlacedCreature() override;

	LightInfo getCreatureLight() const override;

	Skulls_t getSkull() const override;
	Skulls_t getSkullClient(const Creature* creature) const override;
	// The same without the orange skull, for the clients that do not have it.
	Skulls_t getSkullWithoutRevenge(const Creature* creature) const;
	bool canTakeRevenge(const Player* killer) const;
	int64_t getSkullTicks() const { return skullTicks; }
	void setSkullTicks(int64_t ticks) { skullTicks = ticks; }

	bool hasAttacked(const Player* attacked) const;
	void addAttacked(const Player* attacked);
	void removeAttacked(const Player* attacked);
	void clearAttacked();
	bool hasAttackedBy(const Player* attacker) const;
	void removeAttackedBy(const Player* attacker);
	void clearAttackedBy();
	bool hasPvpActivity(const Player* player, bool guildAndParty) const;
	bool isInPvpSituation() const;
	SquareColor_t getCreatureSquare(const Creature* creature) const;

	void addUnjustifiedDead(Player* attacked);
	// Day, week and month of the unjustified kills, and the time left of the skull. Custom clients only.
	void sendUnjustifiedPoints();
	void sendCreatureSkull(const Creature* creature) const
	{
		if (client) {
			client->sendCreatureSkull(creature);
		}
	}
	void sendCreatureEmblem(Creature* creature) const
	{
		if (client) {
			client->sendCreatureEmblem(creature);
		}
	}

	void sendCreatureIcon(const Creature* creature) const
	{
		if (!client || !client->isAstraClient) {
			return;
		}
		client->sendCreatureIcon(creature);
	}
	void sendCreatureEchoRaidVisual(const Creature* creature, bool force = false) const
	{
		if (client) {
			client->sendCreatureEchoRaidVisual(creature, force);
		}
	}

	void checkSkullTicks(int64_t ticks);

	bool canWear(uint32_t lookType, uint8_t addons) const;
	bool hasOutfit(uint32_t lookType, uint8_t addons);
	bool changeOutfit(Outfit_t outfit, bool checkList);
	void addOutfit(uint16_t lookType, uint8_t addons);
	bool removeOutfit(uint16_t lookType);
	bool removeOutfitAddon(uint16_t lookType, uint8_t addons);
	bool getOutfitAddons(const Outfit& outfit, uint8_t& addons) const;

	size_t getMaxVIPEntries() const;
	size_t getMaxDepotItems() const;

	// tile
	// send methods
	void sendAddTileItem(const Tile* tile, const Position& pos, const Item* item)
	{
		if (client) {
			int32_t stackpos = tile->getStackposOfItem(this, item);
			if (stackpos != -1) {
				client->sendAddTileItem(pos, stackpos, item);
			}
		}
	}
	void sendUpdateTileItem(const Tile* tile, const Position& pos, const Item* item)
	{
		if (client) {
			int32_t stackpos = tile->getStackposOfItem(this, item);
			if (stackpos != -1) {
				client->sendUpdateTileItem(pos, stackpos, item);
			}
		}
	}
	void sendRemoveTileThing(const Position& pos, int32_t stackpos)
	{
		if (stackpos != -1 && client) {
			client->sendRemoveTileThing(pos, stackpos);
		}
	}
	void sendUpdateTileCreature(const Creature* creature)
	{
		if (client) {
			auto tile = creature->getTile();
			if (!tile) {
				return;
			}
			uint32_t stackpos = tile->getClientIndexOfCreature(this, creature);
			if (stackpos < 10) {
				client->sendUpdateTileCreature(creature->getPosition(), stackpos, creature);
			}
		}
	}
	void sendUpdateTile(const Tile* tile, const Position& pos)
	{
		if (client) {
			client->sendUpdateTile(tile, pos);
		}
	}

	void refreshWorldView()
	{
		if (client) {
			client->refreshWorldView();
		}
	}

	void sendChannelMessage(std::string_view author, std::string_view text, SpeakClasses type, uint16_t channel)
	{
		if (client) {
			client->sendChannelMessage(author, text, type, channel);
		}
	}
	void sendCreatureAppear(const Creature* creature, const Position& pos,
	                        MagicEffectClasses magicEffect = CONST_ME_NONE)
	{
		if (client) {
			client->sendAddCreature(creature, pos, creature->getTile()->getClientIndexOfCreature(this, creature),
			                        magicEffect);
		}
	}
	void sendCreatureMove(const Creature* creature, const Position& newPos, int32_t newStackPos, const Position& oldPos,
	                      int32_t oldStackPos, bool teleport)
	{
		if (client) {
			client->sendMoveCreature(creature, newPos, newStackPos, oldPos, oldStackPos, teleport);
		}
	}
	void sendCreatureTurn(const Creature* creature)
	{
		if (client && canSeeCreature(creature)) {
			int32_t stackpos = creature->getTile()->getClientIndexOfCreature(this, creature);
			if (stackpos != -1) {
				client->sendCreatureTurn(creature, stackpos);
			}
		}
	}
	void sendCreatureSay(const Creature* creature, SpeakClasses type, std::string_view text,
	                     const Position* pos = nullptr)
	{
		if (client) {
			client->sendCreatureSay(creature, type, text, pos);
		}
	}
	void sendPrivateMessage(const Player* speaker, SpeakClasses type, std::string_view text)
	{
		if (client) {
			client->sendPrivateMessage(speaker, type, text);
		}
	}
	void sendCreatureSquare(const Creature* creature, SquareColor_t color)
	{
		if (client) {
			client->sendCreatureSquare(creature, color);
		}
	}
	void sendCreatureWeaponAttackMark(const Creature* target, uint8_t weaponType) const
	{
		if (!client || weaponType == 0) {
			return;
		}
		client->sendCreatureWeaponAttackMark(target, weaponType);
	}
	void sendCreatureChangeOutfit(const Creature* creature, const Outfit_t& outfit)
	{
		if (client) {
			client->sendCreatureOutfit(creature, outfit);
		}
	}
	void sendCreatureChangeVisible(const Creature* creature, bool visible)
	{
		if (!client) {
			return;
		}

		if (creature->getPlayer()) {
			if (visible) {
				client->sendCreatureOutfit(creature, creature->getCurrentOutfit());
			} else {
				static Outfit_t outfit;
				client->sendCreatureOutfit(creature, outfit);
			}
		} else if (canSeeInvisibility()) {
			client->sendCreatureOutfit(creature, creature->getCurrentOutfit());
		} else {
			int32_t stackpos = creature->getTile()->getClientIndexOfCreature(this, creature);
			if (stackpos == -1) {
				return;
			}

			if (visible) {
				client->sendAddCreature(creature, creature->getPosition(), stackpos);
			} else {
				client->sendRemoveTileThing(creature->getPosition(), stackpos);
			}
		}
	}
	void sendCreatureLight(const Creature* creature)
	{
		if (client) {
			client->sendCreatureLight(creature);
		}
	}
	void sendCreatureWalkthrough(const Creature* creature, bool walkthrough)
	{
		if (client) {
			client->sendCreatureWalkthrough(creature, walkthrough);
		}
	}
	void sendCreatureShield(const Creature* creature)
	{
		if (client) {
			client->sendCreatureShield(creature);
		}
	}

	void sendAnimatedText(std::string_view message, const Position& pos, TextColor_t color)
	{
		if (client) {
			client->sendAnimatedText(message, pos, color);
		}
	}

	void sendSpellCooldown(uint16_t spellId, uint32_t time)
	{
		if (client) {
			client->sendSpellCooldown(spellId, time);
		}
	}
	void sendSpellGroupCooldown(SpellGroup_t groupId, uint32_t time)
	{
		if (client) {
			client->sendSpellGroupCooldown(groupId, time);
		}
	}
	void sendUseItemCooldown(uint32_t time)
	{
		if (client) {
			client->sendUseItemCooldown(time);
		}
	}

	void sendVoice(std::string_view data)
	{
		if (client) {
			client->sendVoice(data);
		}
	}
	void sendExtendedOpcode(uint8_t opcode, std::string_view data)
	{
		if (client) {
			client->sendExtendedOpcode(opcode, data);
		}
	}

	void sendModalWindow(const ModalWindow& modalWindow);

	// container
	void sendAddContainerItem(const Container* container, const Item* item);
	void sendUpdateContainerItem(const Container* container, uint16_t slot, const Item* newItem);
	void sendRemoveContainerItem(const Container* container, uint16_t slot);
	void sendContainer(uint8_t cid, const Container* container, bool hasParent, uint16_t firstIndex)
	{
		if (client) {
			client->sendContainer(cid, container, hasParent, firstIndex);
		}
	}

	// inventory
	void sendInventoryItem(slots_t slot, const Item* item)
	{
		if (client) {
			client->sendInventoryItem(slot, item);
		}
	}
	void sendLootContainers() const;

	void sendImbuementDurations()
	{
		if (client) {
			client->sendImbuementDurations();
		}
	}

	void sendQuiverUpdate(bool sendAll = false)
	{
		if (client) {
			Item* rightItem = inventory[CONST_SLOT_RIGHT].get();
			if (rightItem && rightItem->getWeaponType() == WEAPON_QUIVER) {
				client->sendInventoryItem(CONST_SLOT_RIGHT, rightItem);
			}
			if (sendAll) {
				Item* ammoItem = inventory[CONST_SLOT_AMMO].get();
				if (ammoItem) {
					client->sendInventoryItem(CONST_SLOT_AMMO, ammoItem);
				}
			}
		}
	}

	// event methods
	void onUpdateTileItem(const Tile* tile, const Position& pos, const Item* oldItem, const ItemType& oldType,
	                      const Item* newItem, const ItemType& newType) override;
	void onRemoveTileItem(const Tile* tile, const Position& pos, const ItemType& iType, const Item* item) override;

	void onCreatureAppear(Creature* creature, bool isLogin) override;
	void onRemoveCreature(Creature* creature, bool isLogout) override;
	void onCreatureMove(Creature* creature, const Tile* newTile, const Position& newPos, const Tile* oldTile,
	                    const Position& oldPos, bool teleport) override;

	void onAttackedCreatureDisappear(bool isLogout) override;
	void onFollowCreatureDisappear(bool isLogout) override;

	// container
	void onAddContainerItem(const Item* item);
	void onUpdateContainerItem(const Container* container, const Item* oldItem, const Item* newItem);
	void onRemoveContainerItem(const Container* container, const Item* item);

	void onCloseContainer(const Container* container);
	void onSendContainer(const Container* container);
	void autoCloseContainers(const Container* container);

	// inventory
	void onUpdateInventoryItem(Item* oldItem, Item* newItem);
	void onRemoveInventoryItem(Item* item);
	bool canReceiveAstraItemState() const;
	bool canReceivePackedPlayerInventory() const;
	void sendAstraPlayerInventorySnapshot() const;
	void scheduleAstraPlayerInventorySnapshot();

	void sendCancelMessage(std::string_view msg) const
	{
		if (client) {
			client->sendTextMessage(TextMessage(MESSAGE_STATUS_SMALL, msg));
		}
	}
	void sendCancelMessage(ReturnValue message) const;
	void sendCancelTarget() const
	{
		if (client) {
			client->sendCancelTarget();
		}
	}
	void sendCancelWalk() const
	{
		if (client) {
			client->sendCancelWalk();
		}
	}
	void sendChangeSpeed(const Creature* creature, uint32_t newSpeed) const
	{
		if (client) {
			client->sendChangeSpeed(creature, newSpeed);
		}
	}
	void sendCreatureHealth(const Creature* creature) const
	{
		if (client) {
			client->sendCreatureHealth(creature);
		}
	}
	void sendDistanceShoot(const Position& from, const Position& to, uint16_t type, Creature* actor = nullptr) const
	{
		if (client) {
			client->sendDistanceShoot(from, to, type, actor ? actor : SpellEffectSourceScope::getActor());
		}
	}
	void sendHouseWindow(House* house, uint32_t listId) const;
	void sendCreatePrivateChannel(uint16_t channelId, std::string_view channelName)
	{
		if (client) {
			client->sendCreatePrivateChannel(channelId, channelName);
		}
	}
	void sendClosePrivate(uint16_t channelId);
	void sendIcons() const;
	void sendMagicEffect(const Position& pos, uint16_t type, Creature* actor = nullptr) const
	{
		if (client) {
			client->sendMagicEffect(pos, type, actor ? actor : SpellEffectSourceScope::getActor());
		}
	}
	void sendAmbientSound(uint32_t ambientId) const
	{
		if (client) {
			if (const auto protocol = client->protocol()) protocol->sendAmbientSound(ambientId);
		}
	}
	void sendSingleSoundEffect(const Position& pos, uint16_t soundId, uint8_t source = 0) const
	{
		if (client) {
			if (const auto protocol = client->protocol()) {
				protocol->sendSingleSoundEffect(pos, soundId, source);
			}
		}
	}
	void sendDoubleSoundEffect(const Position& pos, uint16_t mainSoundId, uint16_t secondarySoundId, uint8_t source = 0) const
	{
		if (client) {
			if (const auto protocol = client->protocol()) {
				protocol->sendDoubleSoundEffect(pos, mainSoundId, secondarySoundId, source);
			}
		}
	}
	void sendCharmActivated(uint8_t charmId, const Position* soundPosition = nullptr) const;
	void updateKillTracker(const std::shared_ptr<Monster>& monster, const std::shared_ptr<Container>& corpse) const;
	void updateImpactTracker(uint8_t analyzerType, uint32_t amount, CombatType_t combatType,
	                         std::string_view targetName = {}) const;
	void recordPartySupply(ItemId itemId, uint32_t count = 1) const;
	void sendItemValues() const;
	void sendBannerType(Banner_t bannerType) const
	{
		if (client) {
			client->sendBannerType(bannerType);
		}
	}
	void sendScreenshotAndBannerUpLevel(uint16_t newLevel) const
	{
		if (client) {
			client->sendScreenshotAndBannerUpLevel(newLevel);
		}
	}
	void sendScreenshotAndBannerUnlockedCosmetic(std::string_view skinName, uint16_t lookType, uint8_t skinType) const
	{
		if (client) {
			client->sendScreenshotAndBannerUnlockedCosmetic(skinName, lookType, skinType);
		}
	}
	void sendScreenshotAndBannerUpSkill(skills_t skill, uint16_t newLevel) const
	{
		if (client) {
			client->sendScreenshotAndBannerUpSkill(skill, newLevel);
		}
	}
	void sendScreenshotAndBannerProgressRace(const BestiaryCreatureInfo& info, uint8_t progressLevel,
	                                         bool isBoss = false) const
	{
		if (client) {
			client->sendScreenshotAndBannerProgressRace(info, progressLevel, isBoss);
		}
	}
	void sendEchoWardenReward(uint16_t raceId, uint32_t charmPoints) const
	{
		if (client) {
			client->sendEchoWardenReward(raceId, charmPoints);
		}
	}
	void sendPing();
	void sendStats();
	void refreshInventoryStats()
	{
		updateInventoryWeight();
		sendStats();
	}
	void sendBasicData() const
	{
		if (client) {
			client->sendBasicData();
		}
	}
	void sendSkills() const
	{
		if (client) {
			client->sendSkills();
		}
	}
	void sendTextMessage(MessageClasses mclass, std::string_view message) const
	{
		sendTextMessage(TextMessage(mclass, message));
	}
	void sendTextMessage(const TextMessage& message) const
	{
		if (!client) {
			return;
		}
		if (isAccountManager()) {
			// Dialogues can contain a newly issued password or recovery key.
			if (auto owner = client->protocol()) {
				owner->sendTextMessage(message);
			}
			return;
		}
		client->sendTextMessage(message);
	}
	void sendReLoginWindow() const
	{
		if (client) {
			client->sendReLoginWindow();
		}
	}
	void sendTextWindow(Item* item, uint16_t maxlen, bool canWrite) const
	{
		if (client) {
			client->sendTextWindow(windowTextId, item, maxlen, canWrite);
		}
	}
	void sendTextWindow(ItemId itemId, std::string_view text) const
	{
		if (client) {
			client->sendTextWindow(windowTextId, itemId, text);
		}
	}
	void sendToChannel(const Creature* creature, SpeakClasses type, std::string_view text, uint16_t channelId) const
	{
		if (client) {
			client->sendToChannel(creature, type, text, channelId);
		}
	}
	void sendShop() const
	{
		if (client) {
			client->sendShop(shopItemList);
		}
	}
	void sendSaleItemList();
	void sendCloseShop() const
	{
		if (client) {
			client->sendCloseShop();
		}
	}
	void sendTradeItemRequest(std::string_view traderName, const Item* item, bool ack) const
	{
		if (client) {
			client->sendTradeItemRequest(traderName, item, ack);
		}
	}
	void sendTradeClose() const
	{
		if (client) {
			client->sendCloseTrade();
		}
	}
	void sendWorldLight(LightInfo lightInfo)
	{
		if (client) {
			client->sendWorldLight(lightInfo);
		}
	}
	void sendChannelsDialog()
	{
		if (client) {
			client->sendChannelsDialog();
		}
	}
	void sendOpenPrivateChannel(std::string_view receiver)
	{
		if (client) {
			client->sendOpenPrivateChannel(receiver);
		}
	}
	void sendOutfitWindow()
	{
		if (client) {
			client->sendOutfitWindow();
		}
	}
	void sendItemInspection(std::shared_ptr<Item> item = nullptr, ItemId itemId = 0, uint8_t itemCount = 1,
	                        uint8_t inspectionType = INSPECT_NORMALOBJECT)
	{
		if (client) {
			client->sendItemInspection(item, itemId, itemCount, inspectionType);
		}
	}
	void sendMonsterPodiumWindow(const Item* podium, const Position& position, ItemId itemId, uint8_t stackPos)
	{
		if (client) {
			client->sendMonsterPodiumWindow(podium, position, itemId, stackPos);
		}
	}
	void sendCloseContainer(uint8_t cid)
	{
		if (client) {
			client->sendCloseContainer(cid);
		}
	}

	void sendChannel(uint16_t channelId, std::string_view channelName)
	{
		if (client) {
			client->sendChannel(channelId, channelName);
		}
	}
	void sendTutorial(uint8_t tutorialId)
	{
		if (client) {
			client->sendTutorial(tutorialId);
		}
	}
	void sendAddMarker(const Position& pos, uint8_t markType, std::string_view desc)
	{
		if (client) {
			client->sendAddMarker(pos, markType, desc);
		}
	}
	void sendFightModes()
	{
		if (client) {
			client->sendFightModes();
		}
	}
	void sendNetworkMessage(const NetworkMessage& message)
	{
		if (client) {
			client->writeToOutputBuffer(message);
		}
	}

	void receivePing() { lastPong = OTSYS_TIME(); }

	void onThink(uint32_t interval) override;

	void postAddNotification(Thing* thing, const Cylinder* oldParent, int32_t index,
	                         cylinderlink_t link = LINK_OWNER) override;
	void postRemoveNotification(Thing* thing, const Cylinder* newParent, int32_t index,
	                            cylinderlink_t link = LINK_OWNER) override;

	void setNextAction(int64_t time)
	{
		if (time > nextAction) {
			nextAction = time;
		}
	}
	bool canDoAction() const { return nextAction <= OTSYS_TIME(); }
	uint32_t getNextActionTime() const;

	Item* getWriteItem(uint32_t& windowTextId, uint16_t& maxWriteLen);
	void setWriteItem(const std::shared_ptr<Item>& item, uint16_t maxWriteLen = 0);

	House* getEditHouse(uint32_t& windowTextId, uint32_t& listId);
	void setEditHouse(House* house, uint32_t listId = 0);

	void learnInstantSpell(std::string_view spellName);
	void forgetInstantSpell(const std::string& spellName);
	bool hasLearnedInstantSpell(std::string_view spellName) const;

	// Autoloot
	void sendAutoLootWindow() const;
	void parseAutoLootWindow(const std::string& text);
	Container* findNonEmptyContainer(ItemId itemId);
	Container* findGoldPouch() const;
	Container* getOrCreateGoldPouchPage(Container* pouch);
	void lootCorpse(Container* container);
	bool isQuickLootListedItem(const Item* item) const;
	QuickLootFilter_t getQuickLootFilter() const { return quickLootFilter; }
	void setQuickLootBlackWhitelist(QuickLootFilter_t filter, const std::vector<ItemId>& itemIds);
	void setQuickLootFallbackToMainContainer(bool fallback);
	bool getQuickLootFallbackToMainContainer() const { return quickLootFallbackToMainContainer; }
	bool isQuickLootAutoEnabled() const;
	void ensureQuickLootStateLoaded();
	void saveQuickLootState() const;
	bool flushQuickLootPersistence(bool sync = false) const;
	void scheduleQuickLootPersistence() const;
	void setManagedLootContainer(ObjectCategory_t category, ItemId containerId, uint64_t containerUid, bool isLootContainer);
	void clearManagedLootContainer(ObjectCategory_t category, bool isLootContainer);
	ItemId getManagedLootContainerId(ObjectCategory_t category, bool isLootContainer) const;
	uint64_t getManagedLootContainerUid(ObjectCategory_t category, bool isLootContainer) const;
	Container* getManagedLootContainer(ObjectCategory_t category, bool isLootContainer) const;
	ContainerPtr getManagedLootContainerRef(ObjectCategory_t category, bool isLootContainer) const;
	const std::map<ObjectCategory_t, ManagedLootContainer>& getManagedLootContainers() const { return managedLootContainers; }

	// Loot grouping
	void addPendingLoot(std::string monsterName, Container* corpse);
	void flushPendingLoot(const std::string& groupKey);

	void updateRegeneration();
	void addItemImbuements(Item* item, slots_t slot);
	void removeItemImbuements(Item* item, slots_t slot);
	void removeImbuementEffect(const std::shared_ptr<Imbuement>& imbue);
	void addImbuementEffect(const std::shared_ptr<Imbuement>& imbue);

	const std::unordered_map<uint8_t, OpenContainer>& getOpenContainers() const { return openContainers; }

	uint16_t getProtectionTime() const { return protectionTime; }
	void setProtectionTime(uint16_t newProtectionTime) { protectionTime = newProtectionTime; }

	ProtocolSpectator_ptr client;

	void manageAccount(const std::string& text);
	bool isAccountManager() const { return accountManager != ACCOUNT_MANAGER_NONE; }
	AccountManagerMode getAccountManagerMode() const { return accountManager; }
	void setAccountManagerMode(AccountManagerMode mode) { accountManager = mode; }
	void setAccountManagerData(uint32_t accId) { managerData.accountId = accId; }

	static constexpr uint8_t MAX_RECOVERY_ATTEMPTS_PER_SESSION = 5;
	static bool canAccountDeleteCharacter(uint32_t sessionAccountId, uint32_t targetPlayerId, uint32_t ownerAccountId);
	static std::string makeAccountRecoveryLimiterKey(std::string_view canonicalAccountName);
	static bool isAccountRecoveryAllowed(uint32_t clientIp, std::string_view canonicalAccountName = {});
	static void recordAccountRecoveryFailure(uint32_t clientIp, std::string_view canonicalAccountName);
	static void recordAccountRecoverySuccess(uint32_t clientIp, std::string_view canonicalAccountName);

	// for lua module
	void setAccountType(AccountType_t newType) { accountType = newType; }

	void setCapacity(uint32_t newCapacity) { capacity = newCapacity; }

	double getLostPercent() const;

	void addExperience(const std::shared_ptr<Creature>& source, uint64_t exp, bool sendText = false);
	void removeExperience(uint64_t exp, bool sendText = false);

	void setMana(uint32_t newMana) { mana = std::min<uint32_t>(newMana, manaMax); }
	void setMaxMana(uint32_t newMaxMana) { manaMax = newMaxMana; }

	int32_t getBaseMaxHealth() const { return healthMax; }
	int32_t getBaseMaxMana() const { return manaMax; }

	uint32_t getItemTypeCount(ItemId itemId, int32_t subType = -1, bool ignoreEquipped = false) const override;

	void setStaminaMinutes(uint16_t newStamina) { staminaMinutes = std::min<uint16_t>(2520, newStamina); }

	void updateStaminaRegen(int64_t timePassed);
	uint8_t getRestingAreaLevel() const { return restingAreaLevel; }
	void updateRestingArea(uint32_t interval = 0, bool force = false);
	void stopStaminaPzRegen() { staminaPzActive = false; }
	void stopStaminaTrainerRegen() { staminaTrainerActive = false; }
	bool isTrainerTarget(Creature* creature) const;

	void incrementWindowTextId() { windowTextId++; }
	void setMaxWriteLen(uint16_t len) { maxWriteLen = len; }
	uint32_t getWindowTextId() const { return windowTextId; }

	Thing* getThing(size_t index) const override;

	auto getPremiumEndsAt() const { return premiumEndsAt; }

	void setLoginPosition(const Position& loginPos) { loginPosition = loginPos; }

	bool getChaseMode() const { return chaseMode; }
	bool getSecureMode() const { return secureMode; }
	auto getFightMode() const { return fightMode; }
	bool isChasingEnabled() const { return chaseMode; }
	bool isSecureModeEnabled() const { return secureMode; }

	bool checkChainSystem() const;
	bool checkCleaveSystem() const;

	void resetCachedSettings() { cachedPlayerSettings_ = nullptr; }

	bool hasDebugAssertSent() const { return client ? client->debugAssertSent : false; }

	bool isOTCv8() const { return client ? client->isOTCv8 : false; }
	bool isMehah() const { return client ? client->isMehah : false; }
	bool isAstraClient() const { return client ? client->isAstraClient : false; }
	uint16_t getBloodClientVersion() const { return client ? client->bloodClientVersion : 0; }
	bool isBloodClient() const { return getBloodClientVersion() != 0; }
	bool isFonticakClient() const { return client ? client->isFonticakClient : false; }
	bool isOTC() const
	{
		switch (operatingSystem) {
			case CLIENTOS_OTCLIENT_LINUX:
			case CLIENTOS_OTCLIENT_WINDOWS:
			case CLIENTOS_OTCLIENT_MAC:
			case CLIENTOS_OTCLIENTV8_LINUX:
			case CLIENTOS_OTCLIENTV8_WINDOWS:
			case CLIENTOS_OTCLIENTV8_MAC:
			case CLIENTOS_OTCLIENTV8_ANDROID:
			case CLIENTOS_OTCLIENTV8_IOS:
			case CLIENTOS_OTCLIENTV8_WEB:
				return true;
			default:
				break;
		}
		return client ? (client->isOTCv8 || client->isMehah) : false;
	}

	static uint32_t playerAutoID;

	uint32_t totalReduceSkillLoss = 0;
	int32_t totalDropBonus = 0;

private:
	void notifyLoyaltyProgress(skills_t skill, Loyalty::Progress previous, bool bonusChanged);

	mutable std::shared_ptr<KV> cachedPlayerSettings_;

	struct PreyCombatBonus {
		uint16_t damageBoost = 0;
		uint16_t damageReduction = 0;
	};

	std::forward_list<Condition_ptr> getMuteConditions() const;

	void checkTradeState(const Item* item);
	bool isTradeAcceptedByBoth() const;
	bool hasCapacity(const Item* item, uint32_t count) const;
	Item* getEquippedQuiver() const;
	Item* getDistanceAmmo(Ammo_t ammoType) const;

	void handleNamelockManager(const std::string& text, std::ostringstream& msg, bool& shouldShowHelp);
	void handleAccountManager(const std::string& text, std::ostringstream& msg, bool& shouldShowHelp);
	void handleNewAccountManager(const std::string& text, std::ostringstream& msg, bool& shouldShowHelp);
	bool verifyAccountRecoveryAttempt(uint32_t accId, std::string_view storedKeyHash, std::string_view recoveryKey,
	                                  uint32_t clientIp, std::ostringstream& msg);
	bool checkText(std::string_view text, std::string_view match) const;
	void resetTalkState(size_t from = 0, size_t to = 15);
	void setManagerTalkState(size_t index, bool value) { managerTalkState[index] = value; }

	friend struct AccountManagerSecurityTestAccess;

	void gainExperience(uint64_t gainExp, const std::shared_ptr<Creature>& source);
	void updateSkullAfterPzLockEnded();
	void updateSkullByPeriods();
	bool takeRevenge(const Player* killer);
	void checkExpiredRevenges();

	void updateInventoryWeight();
	void reloadEquipmentStats();
	void applyEquipmentStats();
	void flushAstraPlayerInventorySnapshot();
	uint64_t getAttackSpeedBeforeEquipmentBonus() const;

	void setNextWalkActionTask(std::unique_ptr<SchedulerTask> task);
	void setNextWalkTask(std::unique_ptr<SchedulerTask> task);
	void setNextActionTask(std::unique_ptr<SchedulerTask> task, bool resetIdleTime = true);

	void death(Creature* lastHitCreature) override;
	bool dropCorpse(Creature* lastHitCreature, Creature* mostDamageCreature, bool lastHitUnjustified,
	                bool mostDamageUnjustified) override;
	std::shared_ptr<Item> getCorpse(Creature* lastHitCreature, Creature* mostDamageCreature) override;

	// cylinder implementations
	ReturnValue queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags,
	                     Creature* actor = nullptr) const override;
	ReturnValue queryMaxCount(int32_t index, const Thing& thing, uint32_t count, uint32_t& maxQueryCount,
	                          uint32_t flags) const override;
	ReturnValue queryRemove(const Thing& thing, uint32_t count, uint32_t flags,
	                        Creature* actor = nullptr) const override;
	Cylinder* queryDestination(int32_t& index, const Thing& thing, Item** destItem, uint32_t& flags,
	                           uint32_t destinationInstanceId) override;

	void addThing(Thing*) override {}
	void addThing(int32_t index, Thing* thing) override;

	void updateThing(Thing* thing, ItemId itemId, uint32_t count) override;
	void refreshThing(Thing* thing) override;
	void replaceThing(uint32_t index, Thing* thing) override;

	void removeThing(Thing* thing, uint32_t count) override;

	int32_t getThingIndex(const Thing* thing) const override;
	size_t getFirstIndex() const override;
	size_t getLastIndex() const override;
	std::unordered_map<uint32_t, uint32_t>& getAllItemTypeCount(std::unordered_map<uint32_t, uint32_t>& countMap) const override;

	void internalAddThing(Thing* thing) override;
	void internalAddThing(uint32_t index, Thing* thing) override;

	std::unordered_set<uint32_t> attackedSet;
	std::unordered_set<uint32_t> attackedBySet;
	// Players already judged for the current death of this one.
	std::unordered_set<uint32_t> judgedKillers;
	uint32_t pvpSquareRefreshTicks = 0;
	std::unordered_set<uint32_t> VIPList;
	std::unordered_set<uint32_t> modifiedStorageKeys;
	std::unordered_set<uint32_t> removedStorageKeys;
	uint64_t storageDirtyRevision = 0;
	std::unordered_map<uint32_t, uint64_t> storageDirtyKeyRevisions;
	std::unordered_map<std::string, PreyCombatBonus> preyCombatBonuses;

	std::unordered_map<uint8_t, OpenContainer> openContainers;
	std::unordered_map<uint32_t, DepotLocker_ptr> depotLockerMap;
	std::unordered_map<uint32_t, std::shared_ptr<DepotChest>> depotChests;

	std::unordered_map<uint16_t, uint8_t> outfits;
	std::unordered_set<uint16_t> mounts;
	GuildWarVector guildWarVector;

	std::list<ShopInfo> shopItemList;

	std::forward_list<std::weak_ptr<Party>> invitePartyList;
	std::forward_list<uint32_t> modalWindows;
	std::forward_list<std::string> learnedInstantSpellList;

	std::forward_list<Condition_ptr>
	    storedConditionList; // per-player buffer used temporarily during login

	std::string name;
	std::string guildNick;

	Skill skills[SKILL_LAST + 1];
	LightInfo itemsLight;
	Position loginPosition;
	AutoLootConfig autolootConfig;
	std::unordered_set<ItemId> quickLootListItemIds;
	std::map<ObjectCategory_t, ManagedLootContainer> managedLootContainers;

	time_t lastLoginSaved = 0;
	time_t onlineTimeSessionStart = 0;
	uint64_t onlineTimeAtLogin = 0;
	bool persistenceQuarantined = false;
	bool removalInProgress = false;
	time_t lastLogout = 0;
	time_t premiumEndsAt = 0;

	uint64_t experience = 0;
	uint64_t manaSpent = 0;
	uint64_t lastAttack = 0;
	uint64_t bankBalance = 0;
	uint64_t preyWildcards = 0;
	uint32_t bestiaryCharmPoints = 0;
	uint32_t bosstiaryPoints = 0;
	uint64_t taskHuntingPoints = 0;
	uint64_t bountyPoints = 0;
	uint64_t soulsealsPoints = 0;
	int64_t lastFailedFollow = 0;
	int64_t skullTicks = 0;
	int64_t lastToggleMount = 0;
	int64_t lastPing;
	int64_t lastPong;
	int64_t ghostModeStartTime = 0;
	int64_t nextAction = 0;

	uint32_t lastIP = 0;
	std::weak_ptr<Guild> guild;
	std::weak_ptr<GuildRank> guildRank;
	std::shared_ptr<Group> group;
	std::weak_ptr<Item> tradeItem;
	std::shared_ptr<Item> inventory[CONST_SLOT_LAST + 1] = {};
	std::unordered_map<ItemId, std::unordered_map<uint16_t, ProficiencySpellAugmentBonus>> proficiencySpellAugments;
	std::unordered_map<std::string, ProficiencySpellAugmentBonus> wheelSpellAugments;
	std::unordered_map<uint16_t, uint32_t> bestiaryKills;
	std::unordered_set<uint16_t> modifiedBestiaryRaceIds;
	std::unordered_map<uint16_t, uint64_t> bestiaryDirtyRaceRevisions;
	uint64_t bestiaryDirtyRevision = 0;
	std::deque<BestiaryKillResult> pendingBestiaryKills;
	std::unique_ptr<WeaponProficiency> m_weaponProficiency;
	std::weak_ptr<Item> writeItem;
	std::weak_ptr<House> editHouse;
	std::weak_ptr<Npc> shopOwner;
	std::weak_ptr<Party> party;
	std::weak_ptr<Player> tradePartner;
	std::unique_ptr<SchedulerTask> walkTask;
	std::shared_ptr<Town> town;
	std::shared_ptr<Vocation> vocation;
	std::shared_ptr<RewardChest> rewardChest = nullptr;
	std::shared_ptr<StoreInbox> storeInbox = nullptr;

	uint32_t attackSpeed = 0;
	uint32_t inventoryWeight = 0;
	uint32_t capacity = 40000;
	uint32_t damageImmunities = 0;
	uint64_t conditionImmunities = 0;
	uint64_t conditionSuppressions = 0;
	uint32_t level = 1;
	uint32_t reset = 0; // reset system
	int32_t resetAttackSpeedBonus = 0;
	float resetDamageBonus = 0.0f;
	float resetDefenseBonus = 0.0f;
	float resetHealingBonus = 0.0f;
	float resetHpBonus = 0.0f;
	float resetManaBonus = 0.0f;
	float resetManaPotionBonus = 0.0f;
	float resetManaSpellBonus = 0.0f;
	uint32_t magLevel = 0;
	uint32_t loyaltyPoints = 0;
	int64_t loyaltyDay = 0; // last paid day included in loyaltyPoints, 0 after loading
	uint16_t loyaltySkillBonus[SKILL_LAST + 1] = {};
	uint16_t loyaltyMagicBonus = 0;
	Loyalty::Progress loyaltyProgress[SKILL_MAGLEVEL + 1] = {};
	uint8_t loyaltyPercent = 0;
	uint32_t actionTaskEvent = 0;
	uint32_t nextStepEvent = 0;
	uint32_t walkTaskEvent = 0;
	uint32_t MessageBufferTicks = 0;
	uint32_t accountNumber = 0;
	uint32_t guid = 0;
	uint16_t worldId = 1;
	bool saveFlag = true;
	uint32_t windowTextId = 0;
	uint32_t editListId = 0;
	uint32_t mana = 0;
	uint32_t manaMax = 0;
	int32_t varSpecialSkills[SPECIALSKILL_LAST + 1] = {};
	int32_t varSkills[SKILL_LAST + 1] = {};
	int32_t varStats[STAT_LAST + 1] = {};
	float varMitigation = 0.0f;
	float varWheelMitigationMultiplier = 0.0f;
	float varWheelDodgeChance = 0.0f;
	bool wheelBallisticMastery = false;
	bool wheelGuidingPresence = false;
	bool wheelSanctuary = false;
	uint8_t wheelSanctuaryBonusPercent = 0;
	int64_t wheelSanctuaryExpireTime = 0;
	Position wheelSanctuaryFieldPosition;
	bool wheelRunicMastery = false;
	int32_t wheelRunicMasteryBonus = 0;
	bool wheelFocusMastery = false;
	bool wheelFocusMasteryReady = false;
	int64_t wheelFocusMasteryExpireTime = 0;
	float wheelFocusMasteryCastMultiplier = 1.0f;
	std::array<float, COMBAT_COUNT> varCombatAbsorbPercent = {0};
	std::array<int16_t, COMBAT_COUNT> specialMagicLevelSkill = {0};
	std::array<int32_t, static_cast<size_t>(ExperienceRateType::STAMINA) + 1> experienceRate = {0};
	int32_t purchaseCallback = -1;
	int32_t saleCallback = -1;
	int32_t MessageBufferCount = 0;
	int32_t bloodHitCount = 0;
	int32_t shieldBlockCount = 0;
	int32_t offlineTrainingSkill = -1;
	int32_t offlineTrainingTime = 0;
	int32_t idleTime = 0;
	int32_t helmetCooldownReduction = 0;
	QuickLootFilter_t quickLootFilter = QUICKLOOTFILTER_SKIPPEDLOOT;
	bool quickLootFallbackToMainContainer = true;
	bool quickLootStateLoaded = false;
	mutable bool quickLootSaveDirty = false;
	mutable uint64_t quickLootSaveGeneration = 0;
	mutable uint32_t quickLootSaveEventId = 0;
	mutable std::chrono::steady_clock::time_point lastQuickLootDbSave{};
	int32_t temporaryDeathLossReduction = 0;

	uint16_t lastStatsTrainingTime = 0;
	uint16_t staminaMinutes = 2520;
	uint16_t xpBoostTime = 0;
	uint16_t xpBoostPercent = 0;
	uint16_t protectionTime = 10;
	uint16_t maxWriteLen = 0;
	int16_t lastDepotId = -1;

	int64_t staminaPzTicks = 0;
	uint16_t getStaminaPzGain() const;
	uint8_t restingAreaLevel = 0;
	bool restingStaminaBonus = false;
	uint32_t restingSoulTicks = 0;
	int64_t staminaTrainerTicks = 0;

	uint32_t staminaPzOrangeDelayMs = 0;
	uint32_t staminaPzGreenDelayMs = 0;
	uint32_t staminaTrainerDelayMs = 0;

	uint8_t soul = 0;
	std::array<uint8_t, PLAYER_MAX_BLESSINGS + 1> blessings{};
	std::vector<DeathLogEntry> m_deathLog;
	uint8_t levelPercent = 0;
	uint8_t magLevelPercent = 0;

	PlayerSex_t sex = PLAYERSEX_FEMALE;
	OperatingSystem_t operatingSystem = CLIENTOS_NONE;
	BlockType_t lastAttackBlockType = BLOCK_NONE;
	tradestate_t tradeState = TRADE_NONE;
	fightMode_t fightMode = FIGHTMODE_ATTACK;
	attackHand_t lastAttackHand = HAND_LEFT;
	AccountType_t accountType = ACCOUNT_TYPE_NORMAL;

	bool chaseMode = false;
	bool secureMode = false;
	bool ghostMode = false;
	bool wasMounted = false;
	bool requestedOutfit = false;
	bool outfitAttributes = false;
	bool mountAttributes = false;
	bool pzLocked = false;
	bool isConnecting = false;
	bool logoutRequested = false;
	bool addAttackSkillPoint = false;
	bool randomizeMount = false;
	bool blockSkillAdvance = false;
	bool inventoryAbilities[CONST_SLOT_LAST + 1] = {};
	bool tokenProtected = false;
	std::string tokenHash;
	bool tokenLocked = false;
	bool staminaPzActive = false;
	bool staminaTrainerActive = false;
	bool astraPlayerInventorySnapshotScheduled = false;
	bool saleItemListScheduled = false;
	uint8_t m_harmony = 0;
	bool m_serene = false;
	uint64_t m_serene_cooldown = 0;
	bool m_hasWeeklyExpansion = false;
	int64_t rootImmunityEnd = 0;
	int64_t fearImmunityEnd = 0;
	VirtueMonk_t m_virtue = VIRTUE_NONE;
	Stance_t m_stancePrimary = STANCE_NONE;
	Stance_t m_stanceElemental = STANCE_NONE;
	CombatType_t m_pendingElementConversion = COMBAT_NONE;
	Position m_spellAimPosition;
	bool m_hasSpellAim = false;
	std::unordered_map<uint16_t, uint8_t> m_spellActivedAimMap;
	bool loading = false;

	AccountManagerMode accountManager{ACCOUNT_MANAGER_NONE};
	std::array<bool, 15> managerTalkState{};
	struct
	{
		PlayerSex_t sex{PLAYERSEX_FEMALE};
		uint32_t accountId{0};
		uint32_t vocationId{0};
		uint32_t townId{0};
		uint8_t recoveryAttempts{0};
		std::string string1;
		std::string string2;
		std::string accountName;
		// World the new character goes to (0: this process's world).
		uint16_t worldId{0};
		// (id, name) of every world, for a shared Account Manager (accountManagerRefreshWorlds).
		std::vector<std::pair<uint16_t, std::string>> worlds;
		// (guid, world) of the characters named string1 when the owner chose to delete it:
		// this world's only, or every world's with a shared Account Manager.
		std::vector<std::pair<uint32_t, uint16_t>> deleteCandidates;
	} managerData;

	// Account Manager helpers (implemented in player.cpp). With multi-world either each world
	// serves its own Account Manager, which creates and manages the characters of its world
	// only, or one shared Account Manager (accountManagerWorld) manages every world's
	// characters and asks in which world a new character goes.
	// False when the worlds could not be read: it has answered the owner and reset the talk.
	bool accountManagerRefreshWorlds(std::ostringstream& msg);
	bool accountManagerIsShared() const;
	std::string accountManagerWorldPrompt(
	    std::string_view question = "In which world should this character be created?") const;
	const std::pair<uint16_t, std::string>* accountManagerParseWorld(const std::string& text) const;
	// The world step reached once the vocation (or sex) is confirmed.
	void accountManagerAskWorld(std::ostringstream& msg);
	// No room for one more character: this world full, or every world full with a shared
	// Account Manager.
	bool accountManagerAccountFull() const;
	bool accountManagerNameTaken(const std::string& name) const;
	void accountManagerCreateCharacter();
	void accountManagerDeleteCharacter(uint32_t playerId, std::ostringstream& msg);

	void updateItemsLight(bool internal = false);

	int32_t getStepSpeed() const override;
	void updateBaseSpeed();

	bool isPromoted() const;

	static uint16_t getBasisPointLevel(uint64_t count, uint64_t nextLevelCount);
	uint64_t getLostExperience() const override
	{
		return skillLoss ? static_cast<uint64_t>(experience * getLostPercent()) : 0;
	}
	uint32_t getDamageImmunities() const override { return damageImmunities; }
	uint64_t getConditionImmunities() const override { return conditionImmunities; }
	uint64_t getConditionSuppressions() const override { return conditionSuppressions; }
	ItemId getLookCorpse() const override;
	void getPathSearchParams(const Creature* creature, FindPathParams& fpp) const override;

	struct LootGroup {
		std::string monsterName;
		uint32_t killCount = 0;
		std::unordered_map<ItemId, uint32_t> items;
		uint32_t flushEventId = 0;
	};
	std::unordered_map<std::string, std::shared_ptr<LootGroup>> m_pendingLootGroups;

	friend class Game;
	friend class Npc;
	friend class LuaScriptInterface;
	friend class Map;
	friend class Actions;
	// Supply Stash is loaded on demand and saved together with inventory and depot.
	std::optional<std::map<std::pair<ItemId, uint8_t>, uint32_t>> supplyStash;
	uint64_t supplyStashRevision = 0;
	uint64_t supplyStashSavedRevision = 0;
	bool supplyStashMutating = false;

	friend class Stash;
	friend class IOLoginData;
	friend class ProtocolGame;
	friend class ProtocolSpectator;
	friend struct CreatureWalkTestAccess;
	friend struct QuickLootTestAccess;
	friend struct PlayerOnlineTimeTestAccess;
};

#endif
