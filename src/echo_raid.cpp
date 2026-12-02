// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "echo_raid.h"

#include "bestiary_charm.h"
#include "configmanager.h"
#include "container.h"
#include "database.h"
#include "events.h"
#include "game.h"
#include "item.h"
#include "logger.h"
#include "luascript.h"
#include "monster.h"
#include "monsters.h"
#include "player.h"
#include "save_manager.h"
#include "script.h"
#include "scriptmanager.h"
#include "tile.h"
#include "tools.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <fmt/format.h>
#include <limits>
#include <sstream>
#ifdef _WIN32
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

extern Game g_game;
extern Monsters g_monsters;

EchoRaidManager g_echoRaidManager;

namespace {

constexpr uint64_t ECHO_TICK_INTERVAL_MS = 100;
constexpr uint64_t WARDEN_REWARD_RETRY_INITIAL_MS = 1000;
constexpr uint64_t WARDEN_REWARD_RETRY_MAX_MS = 60000;
const std::filesystem::path wardenRewardDirectory{"data/echo-warden-pending"};

std::filesystem::path wardenRewardPath(uint32_t guid, uint16_t raceId)
{
	return wardenRewardDirectory / fmt::format("{}-{}.reward", guid, raceId);
}

#ifndef _WIN32
bool syncWardenRewardDirectory(const std::filesystem::path& path)
{
	const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		return false;
	}
	const bool synced = fsync(fd) == 0;
	close(fd);
	return synced;
}
#endif

bool writeWardenReward(uint32_t guid, uint16_t raceId, uint32_t points)
{
	const auto path = wardenRewardPath(guid, raceId);
	auto temporary = path;
	temporary += ".tmp";
	std::error_code error;
	std::filesystem::create_directories(wardenRewardDirectory, error);
	if (error) {
		return false;
	}
#ifdef _WIN32
	std::FILE* file = _wfopen(temporary.c_str(), L"wb");
#else
	std::FILE* file = std::fopen(temporary.c_str(), "wb");
#endif
	if (!file) {
		return false;
	}
	bool written = std::fprintf(file, "%u %u %u\n", static_cast<unsigned>(guid),
	                            static_cast<unsigned>(raceId), static_cast<unsigned>(points)) > 0 &&
	               std::fflush(file) == 0;
#ifdef _WIN32
	written = written && _commit(_fileno(file)) == 0;
#else
	written = written && fsync(fileno(file)) == 0;
#endif
	if (std::fclose(file) != 0 || !written) {
		return false;
	}
#ifdef _WIN32
	return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
	std::filesystem::rename(temporary, path, error);
	return !error && syncWardenRewardDirectory(wardenRewardDirectory) &&
	       syncWardenRewardDirectory(wardenRewardDirectory.parent_path());
#endif
}

std::string trim(std::string_view value)
{
	const size_t first = value.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos) {
		return {};
	}
	const size_t last = value.find_last_not_of(" \t\r\n");
	return std::string(value.substr(first, last - first + 1));
}

std::string lower(std::string value)
{
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
		return static_cast<char>(std::tolower(character));
	});
	return value;
}

uint32_t saturatingScaledWeight(uint32_t weight, double multiplier)
{
	if (weight == 0 || !std::isfinite(multiplier) || multiplier <= 0.0) {
		return 0;
	}
	const double scaled = std::round(static_cast<double>(weight) * multiplier);
	return static_cast<uint32_t>(std::clamp(scaled, 1.0, static_cast<double>(std::numeric_limits<uint32_t>::max())));
}

std::optional<uint32_t> grantForgeDust(Player& player, uint32_t amount)
{
	if (amount == 0) {
		return 0;
	}
	if (!g_scripts) {
		return std::nullopt;
	}

	LuaScriptInterface& scriptInterface = g_scripts->getScriptInterface();
	lua_State* L = scriptInterface.getLuaState();
	if (!L) {
		return std::nullopt;
	}
	const int stackTop = lua_gettop(L);
	lua_getglobal(L, "EchoRaidGrantForgeDust");
	if (!lua_isfunction(L, -1)) {
		lua_settop(L, stackTop);
		return std::nullopt;
	}
	if (!scriptInterface.reserveScriptEnv()) {
		lua_settop(L, stackTop);
		return std::nullopt;
	}

	ScriptEnvironment* env = scriptInterface.getScriptEnv();
	env->setScriptId(EVENT_ID_USER, &scriptInterface);
	Lua::pushUserdata<Player>(L, &player);
	Lua::setMetatable(L, -1, "Player");
	lua_pushinteger(L, static_cast<lua_Integer>(amount));
	if (scriptInterface.protectedCall(L, 2, 1) != LUA_OK) {
		LuaScriptInterface::reportError("EchoRaidGrantForgeDust", Lua::popString(L));
		lua_settop(L, stackTop);
		scriptInterface.resetScriptEnv();
		return std::nullopt;
	}

	std::optional<uint32_t> granted;
	if (lua_isnumber(L, -1)) {
		const lua_Number value = lua_tonumber(L, -1);
		if (std::isfinite(value) && value >= 0 && value <= std::numeric_limits<uint32_t>::max() &&
		    std::floor(value) == value) {
			granted = static_cast<uint32_t>(value);
		}
	}
	lua_settop(L, stackTop);
	scriptInterface.resetScriptEnv();
	return granted;
}

} // namespace

size_t EchoRaidManager::PositionKeyHash::operator()(const PositionKey& key) const noexcept
{
	uint64_t value = static_cast<uint64_t>(key.position.x) |
	                 (static_cast<uint64_t>(key.position.y) << 16) |
	                 (static_cast<uint64_t>(key.position.z) << 32);
	value ^= static_cast<uint64_t>(key.instanceId) * 0x9E3779B185EBCA87ULL;
	value ^= value >> 33;
	value *= 0xFF51AFD7ED558CCDULL;
	value ^= value >> 33;
	return static_cast<size_t>(value);
}

bool EchoRaidManager::configure(EchoRaidConfig newConfig)
{
	cleanupAll();
	configured = false;

	std::string error;
	if (!validateConfig(newConfig, error)) {
		LOG_ERROR("[EchoRaid] Disabled: {}", error);
		return false;
	}

	config = std::move(newConfig);
	configured = true;
	nextTickAt = 0;
	LOG_INFO("[EchoRaid] Enabled");
	LOG_INFO("[EchoRaid] Echo item id: {}", config.portalItemId);
	LOG_INFO("[EchoRaid] Raid lifetime: {} ms", config.lifetimeMs);
	return true;
}

bool EchoRaidManager::isEnabled() const
{
	return configured && config.enabled && ConfigManager::getBoolean(ConfigManager::ECHO_RAID_SYSTEM_ENABLED) &&
	       BestiaryCharmSystem::isEnabled();
}

bool EchoRaidManager::validateConfig(const EchoRaidConfig& candidate, std::string& error) const
{
	if (!candidate.enabled) {
		error = "disabled by EchoConfig";
		return false;
	}
	if (!ConfigManager::getBoolean(ConfigManager::ECHO_RAID_SYSTEM_ENABLED)) {
		error = "echoRaidSystemEnabled is false";
		return false;
	}
	if (!BestiaryCharmSystem::isEnabled()) {
		error = "Bestiary must be enabled";
		return false;
	}

	auto validItem = [](uint16_t itemId) {
		return itemId != 0 && Item::items[itemId].id == itemId &&
		       Item::items[itemId].group != ITEM_GROUP_DEPRECATED;
	};
	if (!validItem(candidate.portalItemId)) {
		error = fmt::format("portal item {} is missing from items.otb", candidate.portalItemId);
		return false;
	}
	constexpr uint64_t randomLimit = static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
	if (candidate.portalTtlMs == 0 || candidate.lifetimeMs == 0 || candidate.spawnChanceDenominator == 0 ||
	    candidate.spawnChanceNumerator > candidate.spawnChanceDenominator ||
	    candidate.spawnChanceNumerator > randomLimit || candidate.spawnChanceDenominator > randomLimit) {
		error = "invalid lifetime or spawn chance";
		return false;
	}
	const uint32_t maximumWardenWeight =
	    saturatingScaledWeight(candidate.wardenWeight, candidate.completedBestiaryWardenMultiplier);
	const uint64_t maximumOutcomeWeight = static_cast<uint64_t>(candidate.normalWeight) +
	                                      candidate.influencedWeight + maximumWardenWeight;
	if (maximumOutcomeWeight == 0 || maximumOutcomeWeight > randomLimit) {
		error = "invalid outcome weights";
		return false;
	}
	if (candidate.normalCountMin == 0 || candidate.normalCountMin > candidate.normalCountMax ||
	    candidate.influencedCount == 0 || candidate.influencedLevelMin == 0 ||
	    candidate.influencedLevelMin > candidate.influencedLevelMax || candidate.auraRange == 0 ||
	    candidate.auraIntervalMs == 0 || candidate.spawnIntervalMs == 0) {
		error = "invalid raid size, level, aura, or spawn interval";
		return false;
	}
	if (!std::isfinite(candidate.completedBestiaryWardenMultiplier) ||
	    candidate.completedBestiaryWardenMultiplier <= 0.0 || !std::isfinite(candidate.wardenHealthMultiplier) ||
	    candidate.wardenHealthMultiplier <= 0.0 || !std::isfinite(candidate.wardenSelfAttackMultiplier) ||
	    candidate.wardenSelfAttackMultiplier <= 0.0 || !std::isfinite(candidate.empoweredDamageMultiplier) ||
	    candidate.empoweredDamageMultiplier <= 0.0 || !std::isfinite(candidate.auraDodgeChancePercent) ||
	    candidate.auraDodgeChancePercent < 0.0 || candidate.auraDodgeChancePercent > 100.0) {
		error = "invalid multiplier or dodge chance";
		return false;
	}
	if (candidate.basicScrollItemIds.empty() || candidate.catalystItems.empty()) {
		error = "Warden loot tables are empty";
		return false;
	}
	for (uint16_t itemId : candidate.basicScrollItemIds) {
		if (!validItem(itemId)) {
			error = fmt::format("basic scroll item {} is missing from items.otb", itemId);
			return false;
		}
	}
	uint64_t catalystWeight = 0;
	for (const EchoRaidWeightedItem& entry : candidate.catalystItems) {
		if (!validItem(entry.itemId)) {
			error = fmt::format("catalyst item {} is missing from items.otb", entry.itemId);
			return false;
		}
		catalystWeight += entry.weight;
	}
	if (catalystWeight == 0 || catalystWeight > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) {
		error = "invalid catalyst weights";
		return false;
	}
	return true;
}

bool EchoRaidManager::isOccurrenceEligible(uint8_t occurrence,
	                                        const std::array<bool, 5>& eligibleOccurrences)
{
	return occurrence < eligibleOccurrences.size() && eligibleOccurrences[occurrence];
}

bool EchoRaidManager::passesEligibilityPolicy(uint8_t occurrence,
	                                           const std::array<bool, 5>& eligibleOccurrences, bool summon,
	                                           bool boss, bool rewardBoss, bool echoSpawn, bool influenced,
	                                           bool fiendish, bool warden)
{
	return isOccurrenceEligible(occurrence, eligibleOccurrences) && !summon && !boss && !rewardBoss &&
	       !echoSpawn && !influenced && !fiendish && !warden;
}

EchoRaidOutcome EchoRaidManager::selectOutcome(uint64_t roll, uint32_t normalWeight, uint32_t influencedWeight,
	                                            uint32_t wardenWeight, bool bestiaryCompleted,
	                                            double completedBestiaryWardenMultiplier)
{
	const uint32_t effectiveWardenWeight = bestiaryCompleted
	                                          ? saturatingScaledWeight(wardenWeight,
	                                                                   completedBestiaryWardenMultiplier)
	                                          : wardenWeight;
	const uint64_t total = static_cast<uint64_t>(normalWeight) + influencedWeight + effectiveWardenWeight;
	if (total == 0) {
		return EchoRaidOutcome::Normal;
	}
	roll %= total;
	if (roll < normalWeight) {
		return EchoRaidOutcome::Normal;
	}
	roll -= normalWeight;
	if (roll < influencedWeight) {
		return EchoRaidOutcome::Influenced;
	}
	return EchoRaidOutcome::Warden;
}

std::deque<bool> EchoRaidManager::buildSpawnPlan(EchoRaidOutcome outcome, uint8_t normalCount,
	                                               uint8_t influencedCount,
	                                               uint8_t wardenNormalCompanionCount,
	                                               uint8_t wardenInfluencedCompanionCount)
{
	std::deque<bool> plan;
	switch (outcome) {
		case EchoRaidOutcome::Normal:
			plan.assign(normalCount, false);
			break;
		case EchoRaidOutcome::Influenced:
			plan.assign(influencedCount, true);
			break;
		case EchoRaidOutcome::Warden:
			plan.insert(plan.end(), wardenNormalCompanionCount, false);
			plan.insert(plan.end(), wardenInfluencedCompanionCount, true);
			break;
	}
	return plan;
}

std::optional<Position> EchoRaidManager::selectFixedSpawnPosition(const Position& origin, bool originAvailable)
{
	return originAvailable ? std::optional<Position>(origin) : std::nullopt;
}

void EchoRaidManager::finishSpawnAttempt(bool spawned, bool attemptedWarden, bool& wardenPending,
	                                      std::deque<bool>& pendingSpawns)
{
	if (!spawned) {
		return;
	}
	if (attemptedWarden) {
		wardenPending = false;
	} else if (!pendingSpawns.empty()) {
		pendingSpawns.pop_front();
	}
}

bool EchoRaidManager::isEligibleMonster(const Monster& monster) const
{
	if (!isEnabled()) {
		return false;
	}

	const MonsterType* monsterType = monster.getMonsterType();
	if (!monsterType || monsterType->raceId == 0 || monsterType->raceId > std::numeric_limits<uint16_t>::max()) {
		return false;
	}
	const auto entry = g_bestiaryCharmSystem.getMonster(static_cast<uint16_t>(monsterType->raceId));
	return entry && passesEligibilityPolicy(entry->get().occurrence, config.eligibleOccurrences, monster.isSummon(),
	                                        monsterType->info.isBoss, monster.isRewardBoss(),
	                                        monster.isEchoRaidSpawn(), monster.isInfluenced(), monster.isFiendish(),
	                                        monster.isEchoWarden());
}

void EchoRaidManager::onMonsterDeath(Monster& monster)
{
	if (!isEligibleMonster(monster)) {
		return;
	}
	if (uniform_random(1, static_cast<int32_t>(config.spawnChanceDenominator)) >
	    static_cast<int32_t>(config.spawnChanceNumerator)) {
		return;
	}

	const MonsterType* monsterType = monster.getMonsterType();
	const PositionKey key{monster.getPosition(), monster.getInstanceID()};
	if (pendingEchoes.contains(key)) {
		return;
	}
	for (const auto& [_, portal] : portals) {
		if (portal.position == key.position && portal.instanceId == key.instanceId) {
			return;
		}
	}

	PendingEcho pending;
	pending.raceId = static_cast<uint16_t>(monsterType->raceId);
	pending.monsterName = monster.getName();
	pending.dueAt = static_cast<uint64_t>(OTSYS_TIME()) + config.portalDelayMs;
	pendingEchoes.emplace(key, std::move(pending));
}

bool EchoRaidManager::isValidPortalTile(const Position& position, uint32_t instanceId) const
{
	const Tile* tile = g_game.map.getTile(position);
	if (!tile || !tile->getGround() || tile->hasFlag(TILESTATE_BLOCKSOLID | TILESTATE_PROTECTIONZONE |
	                                                TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT)) {
		return false;
	}
	if (const TileItemVector* items = tile->getItemList()) {
		for (const auto& item : *items) {
			if (item && item->getID() == config.portalItemId && item->compareInstance(instanceId)) {
				return false;
			}
		}
	}
	return true;
}

bool EchoRaidManager::createPortal(const PositionKey& key, const PendingEcho& pending)
{
	if (!isEnabled() || !isValidPortalTile(key.position, key.instanceId)) {
		return false;
	}

	Tile* tile = g_game.map.getTile(key.position);
	auto item = Item::CreateItem(config.portalItemId, 1);
	if (!item) {
		LOG_ERROR("[EchoRaid] Item::CreateItem({}) failed after startup validation", config.portalItemId);
		return false;
	}
	item->setInstanceID(key.instanceId);
	item->setCustomAttribute("echo_raid_race_id", static_cast<int64_t>(pending.raceId));
	if (g_game.internalAddItem(tile, item.get(), INDEX_WHEREEVER, FLAG_NOLIMIT) != RETURNVALUE_NOERROR) {
		return false;
	}

	const uint64_t token = item->getItemUID();
	if (token == 0) {
		g_game.internalRemoveItem(item.get(), -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE);
		LOG_ERROR("[EchoRaid] Portal {} has no runtime item UID", config.portalItemId);
		return false;
	}

	PortalRecord portal;
	portal.item = item;
	portal.position = key.position;
	portal.instanceId = key.instanceId;
	portal.raceId = pending.raceId;
	portal.monsterName = pending.monsterName;
	portal.expiresAt = static_cast<uint64_t>(OTSYS_TIME()) + config.portalTtlMs;
	portals.emplace(token, std::move(portal));
	g_game.addMagicEffect(key.position, CONST_ME_TELEPORT, key.instanceId);
	return true;
}

void EchoRaidManager::expirePortals(uint64_t now)
{
	std::vector<uint64_t> expired;
	expired.reserve(portals.size());
	for (const auto& [token, portal] : portals) {
		if (now >= portal.expiresAt || portal.item.expired()) {
			expired.push_back(token);
		}
	}
	for (uint64_t token : expired) {
		removePortal(token, true);
	}
}

void EchoRaidManager::removePortal(uint64_t token, bool removeItem)
{
	auto it = portals.find(token);
	if (it == portals.end()) {
		return;
	}
	auto item = it->second.item.lock();
	portals.erase(it);
	if (removeItem && item && !item->isRemoved()) {
		g_game.internalRemoveItem(item.get(), -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE);
	}
}

EchoRaidOutcome EchoRaidManager::rollOutcome(const Player& player, uint16_t raceId) const
{
	bool completed = false;
	if (const auto entry = g_bestiaryCharmSystem.getMonster(raceId)) {
		completed = player.getBestiaryKillCount(raceId) >= entry->get().toKill;
	}
	const uint32_t effectiveWardenWeight = completed
	                                          ? saturatingScaledWeight(config.wardenWeight,
	                                                                   config.completedBestiaryWardenMultiplier)
	                                          : config.wardenWeight;
	const uint64_t total = static_cast<uint64_t>(config.normalWeight) + config.influencedWeight +
	                       effectiveWardenWeight;
	const uint64_t roll = static_cast<uint64_t>(uniform_random(0, static_cast<int32_t>(total - 1)));
	return selectOutcome(roll, config.normalWeight, config.influencedWeight, config.wardenWeight, completed,
	                     config.completedBestiaryWardenMultiplier);
}

bool EchoRaidManager::activateEcho(Player& player, Item& item, std::string& message)
{
	if (!isEnabled()) {
		message = "The Echo Raid system is disabled.";
		return false;
	}
	if (item.getID() != config.portalItemId || !item.compareInstance(player.getInstanceID())) {
		message = "This is not an active Echo.";
		return false;
	}

	const uint64_t token = item.getItemUID();
	auto it = portals.find(token);
	if (it == portals.end()) {
		message = "This Echo has already been consumed or expired.";
		return false;
	}
	PortalRecord portal = it->second;
	auto trackedItem = portal.item.lock();
	const uint64_t now = static_cast<uint64_t>(OTSYS_TIME());
	if (!trackedItem || trackedItem.get() != &item || now >= portal.expiresAt) {
		removePortal(token, true);
		message = "This Echo has expired.";
		return false;
	}

	// Erasing the record is the activation lock. The physical portal remains until
	// raid startup succeeds, so an environmental spawn failure is recoverable.
	portals.erase(it);
	const EchoRaidOutcome outcome = rollOutcome(player, portal.raceId);
	uint64_t raidId = 0;
	if (!startRaid(portal.position, portal.instanceId, portal.raceId, portal.monsterName, outcome, message, &raidId)) {
		if (!item.isRemoved() && static_cast<uint64_t>(OTSYS_TIME()) < portal.expiresAt) {
			portals.emplace(token, std::move(portal));
		} else if (!item.isRemoved()) {
			g_game.internalRemoveItem(&item, -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE);
		}
		return false;
	}

	if (g_game.internalRemoveItem(&item, -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE) != RETURNVALUE_NOERROR) {
		cleanupRaid(raidId);
		portals.emplace(token, std::move(portal));
		message = "The Echo could not be consumed.";
		return false;
	}
	return true;
}

std::optional<Position> EchoRaidManager::findSpawnPosition(Monster& monster, const RaidInstance& raid) const
{
	Tile* tile = g_game.map.getTile(raid.origin);
	const bool originAvailable = tile && tile->getGround() &&
	                             !tile->hasFlag(TILESTATE_BLOCKSOLID | TILESTATE_PROTECTIONZONE |
	                                            TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT) &&
	                             tile->queryAdd(0, monster, 1, 0, &monster) == RETURNVALUE_NOERROR;
	return selectFixedSpawnPosition(raid.origin, originAvailable);
}

std::shared_ptr<Monster> EchoRaidManager::spawnRaidMonster(RaidInstance& raid, bool warden, bool influenced)
{
	auto uniqueMonster = Monster::createMonster(raid.monsterName);
	if (!uniqueMonster) {
		LOG_ERROR("[EchoRaid] Monster '{}' is no longer registered", raid.monsterName);
		return nullptr;
	}
	auto monster = std::shared_ptr<Monster>(std::move(uniqueMonster));
	monster->setInstanceID(raid.instanceId);
	monster->setEchoRaidId(raid.id);
	const auto position = findSpawnPosition(*monster, raid);
	if (!position || !g_events->eventMonsterOnSpawn(monster.get(), *position, false, true) ||
	    !g_game.placeCreature(monster.get(), *position, false, false, CONST_ME_TELEPORT)) {
		return nullptr;
	}

	if (warden && !monster->applyEchoWarden(config.wardenHealthMultiplier, config.wardenSelfAttackMultiplier)) {
		g_game.removeCreature(monster.get(), false);
		return nullptr;
	}
	if (influenced) {
		monster->setInfluenced(true);
		monster->setInfluencedLevel(static_cast<uint8_t>(uniform_random(config.influencedLevelMin,
		                                                               config.influencedLevelMax)));
	}
	if (warden) {
		monster->setEchoRaidVisualState(EchoRaidVisualState::Warden);
	}

	raid.creatureIds.insert(monster->getID());
	creatureToRaid[monster->getID()] = raid.id;
	if (warden) {
		raid.wardenId = monster->getID();
	}
	return monster;
}

bool EchoRaidManager::spawnNextRaidMonster(RaidInstance& raid)
{
	if (!hasPendingSpawns(raid)) {
		return false;
	}

	const bool attemptedWarden = raid.wardenPending;
	const bool influenced = !attemptedWarden && raid.pendingSpawns.front();
	const bool spawned = static_cast<bool>(spawnRaidMonster(raid, attemptedWarden, influenced));
	finishSpawnAttempt(spawned, attemptedWarden, raid.wardenPending, raid.pendingSpawns);
	if (hasPendingSpawns(raid)) {
		raid.nextSpawnAt = static_cast<uint64_t>(OTSYS_TIME()) + config.spawnIntervalMs;
	} else {
		raid.nextSpawnAt = 0;
	}
	return spawned;
}

bool EchoRaidManager::hasPendingSpawns(const RaidInstance& raid)
{
	return raid.wardenPending || !raid.pendingSpawns.empty();
}

bool EchoRaidManager::startRaid(const Position& origin, uint32_t instanceId, uint16_t raceId,
	                             std::string_view monsterName, EchoRaidOutcome outcome, std::string& message,
	                             uint64_t* startedRaidId)
{
	if (!g_monsters.getMonsterType(std::string(monsterName))) {
		message = "The Echo creature is no longer registered.";
		return false;
	}

	RaidInstance raid;
	raid.id = nextRaidId++;
	raid.raceId = raceId;
	raid.monsterName = std::string(monsterName);
	raid.origin = origin;
	raid.instanceId = instanceId;
	raid.outcome = outcome;
	raid.createdAt = static_cast<uint64_t>(OTSYS_TIME());
	raid.expiresAt = raid.createdAt + config.lifetimeMs;
	raid.nextAuraAt = raid.createdAt + config.auraIntervalMs;
	const uint64_t raidId = raid.id;
	raids.emplace(raidId, std::move(raid));
	RaidInstance& activeRaid = raids.at(raidId);

	const bool warden = outcome == EchoRaidOutcome::Warden;
	activeRaid.wardenPending = warden;
	const uint8_t normalCount = outcome == EchoRaidOutcome::Normal
	                                ? static_cast<uint8_t>(uniform_random(config.normalCountMin,
	                                                                      config.normalCountMax))
	                                : 0;
	activeRaid.pendingSpawns = buildSpawnPlan(outcome, normalCount, config.influencedCount,
	                                          config.wardenNormalCompanionCount,
	                                          config.wardenInfluencedCompanionCount);
	switch (outcome) {
		case EchoRaidOutcome::Normal:
			message = "A normal Echo Raid has begun.";
			break;
		case EchoRaidOutcome::Influenced:
			message = "An influenced Echo Raid has begun.";
			break;
		case EchoRaidOutcome::Warden:
			message = "An Echo Warden has emerged.";
			break;
	}

	// The origin may still be occupied by the player who activated the Echo.
	// Keep the first spawn pending and retry at the configured interval instead
	// of consuming it or falling back to a neighboring tile.
	activeRaid.nextSpawnAt = activeRaid.createdAt;
	(void)spawnNextRaidMonster(activeRaid);

	g_game.addMagicEffect(origin, CONST_ME_AGONY, instanceId);
	if (warden && activeRaid.wardenId != 0) {
		updateWardenAura(activeRaid, activeRaid.createdAt);
	}
	if (startedRaidId) {
		*startedRaidId = raidId;
	}
	return true;
}

void EchoRaidManager::clearWardenProtection(RaidInstance& raid)
{
	for (uint32_t creatureId : raid.protectedCreatureIds) {
		if (auto monster = g_game.getMonsterByIDShared(creatureId)) {
			if (monster->getEchoWardOwnerRaidId() == raid.id) {
				monster->setEchoWardProtected(false);
				if (monster->getEchoRaidVisualState() == EchoRaidVisualState::Empowered) {
					monster->setEchoRaidVisualState(EchoRaidVisualState::None);
				}
			}
		}
	}
	raid.protectedCreatureIds.clear();
}

void EchoRaidManager::updateWardenAura(RaidInstance& raid, uint64_t now)
{
	auto warden = g_game.getMonsterByIDShared(raid.wardenId);
	if (!warden || warden->isRemoved() || !warden->isEchoWarden()) {
		clearWardenProtection(raid);
		raid.wardenId = 0;
		return;
	}

	std::unordered_set<uint32_t> protectedNow;
	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, warden->getPosition(), false, false, config.auraRange, config.auraRange,
	                         config.auraRange, config.auraRange);
	for (const auto& spectator : spectators.monsters()) {
		Monster* monster = static_cast<Monster*>(spectator.get());
		const MonsterType* monsterType = monster ? monster->getMonsterType() : nullptr;
		if (!monster || monster == warden.get() || monster->isRemoved() || monster->isSummon() || monster->isBoss() ||
		    monster->isFiendish() || !monster->compareInstance(raid.instanceId) ||
		    !monsterType || monsterType->raceId != raid.raceId ||
		    (monster->getEchoRaidId() != 0 && monster->getEchoRaidId() != raid.id) ||
		    (monster->getEchoWardOwnerRaidId() != 0 && monster->getEchoWardOwnerRaidId() != raid.id)) {
			continue;
		}
		protectedNow.insert(monster->getID());
		monster->setEchoWardProtected(true, raid.id, config.empoweredDamageMultiplier);
		monster->setEchoRaidVisualState(EchoRaidVisualState::Empowered);
	}

	for (uint32_t previousId : raid.protectedCreatureIds) {
		if (!protectedNow.contains(previousId)) {
			if (auto monster = g_game.getMonsterByIDShared(previousId)) {
				if (monster->getEchoWardOwnerRaidId() == raid.id) {
					monster->setEchoWardProtected(false);
					if (monster->getEchoRaidVisualState() == EchoRaidVisualState::Empowered) {
						monster->setEchoRaidVisualState(EchoRaidVisualState::None);
					}
				}
			}
		}
	}
	raid.protectedCreatureIds = std::move(protectedNow);
	raid.nextAuraAt = now + config.auraIntervalMs;
}

void EchoRaidManager::cleanupRaid(uint64_t raidId)
{
	auto node = raids.extract(raidId);
	if (node.empty()) {
		return;
	}
	RaidInstance raid = std::move(node.mapped());
	for (uint32_t creatureId : raid.creatureIds) {
		creatureToRaid.erase(creatureId);
	}
	clearWardenProtection(raid);
	for (uint32_t creatureId : raid.creatureIds) {
		if (auto creature = g_game.getCreatureByIDShared(creatureId); creature && !creature->isRemoved()) {
			if (Monster* monster = creature->getMonster()) {
				monster->setEchoRaidVisualState(EchoRaidVisualState::None);
			}
			g_game.removeCreature(creature.get(), false);
		}
	}
}

void EchoRaidManager::tick(uint64_t now)
{
	if (now < nextTickAt) {
		return;
	}
	nextTickAt = now + ECHO_TICK_INTERVAL_MS;
	if (!wardenRewardsLoaded) {
		loadPendingWardenRewards();
		wardenRewardsLoaded = true;
	}
	retryPendingWardenRewards(now);
	if (!isEnabled()) {
		return;
	}

	std::vector<std::pair<PositionKey, PendingEcho>> ready;
	for (auto it = pendingEchoes.begin(); it != pendingEchoes.end();) {
		if (now >= it->second.dueAt) {
			ready.emplace_back(it->first, std::move(it->second));
			it = pendingEchoes.erase(it);
		} else {
			++it;
		}
	}
	for (const auto& [key, pending] : ready) {
		(void)createPortal(key, pending);
	}
	expirePortals(now);

	std::vector<uint64_t> expiredRaids;
	for (auto& [raidId, raid] : raids) {
		if (now >= raid.expiresAt) {
			expiredRaids.push_back(raidId);
			continue;
		}
		if (hasPendingSpawns(raid) && now >= raid.nextSpawnAt) {
			(void)spawnNextRaidMonster(raid);
		}
		if (raid.wardenId != 0 && now >= raid.nextAuraAt) {
			updateWardenAura(raid, now);
		}
	}
	for (uint64_t raidId : expiredRaids) {
		cleanupRaid(raidId);
	}
}

void EchoRaidManager::onCreatureRemoved(uint32_t creatureId)
{
	auto mapping = creatureToRaid.find(creatureId);
	if (mapping == creatureToRaid.end()) {
		return;
	}
	const uint64_t raidId = mapping->second;
	creatureToRaid.erase(mapping);
	auto raidIt = raids.find(raidId);
	if (raidIt == raids.end()) {
		return;
	}
	RaidInstance& raid = raidIt->second;
	raid.creatureIds.erase(creatureId);
	raid.protectedCreatureIds.erase(creatureId);
	if (raid.wardenId == creatureId) {
		raid.wardenId = 0;
		raid.wardenPending = false;
		// The Warden is authoritative only for its aura. Its already scheduled
		// companions belong to the raid and must still materialize after it dies.
		clearWardenProtection(raid);
	}
	if (raid.creatureIds.empty() && !hasPendingSpawns(raid)) {
		raids.erase(raidIt);
	}
}

void EchoRaidManager::cleanupAll()
{
	pendingEchoes.clear();

	std::vector<uint64_t> portalTokens;
	portalTokens.reserve(portals.size());
	for (const auto& [token, _] : portals) {
		portalTokens.push_back(token);
	}
	for (uint64_t token : portalTokens) {
		removePortal(token, true);
	}

	std::vector<uint64_t> raidIds;
	raidIds.reserve(raids.size());
	for (const auto& [raidId, _] : raids) {
		raidIds.push_back(raidId);
	}
	for (uint64_t raidId : raidIds) {
		cleanupRaid(raidId);
	}
	creatureToRaid.clear();

	if (g_game.getGameState() == GAME_STATE_SHUTDOWN) {
		retryPendingWardenRewards(static_cast<uint64_t>(OTSYS_TIME()), true);
	}
}

uint32_t EchoRaidManager::firstWardenCharmPoints(uint8_t stars) const
{
	const size_t index = std::min<size_t>(stars, config.charmPointsByStars.size() - 1);
	return config.charmPointsByStars[index];
}

bool EchoRaidManager::persistWardenReward(uint32_t playerGuid, uint16_t raceId, uint32_t charmPoints,
	                                      bool& insertedClaim)
{
	insertedClaim = false;
	if (g_saveManager.isPlayerPersistenceBusy(playerGuid)) {
		return false;
	}

	auto& database = Database::getInstance();
	const auto claim = database.storeQuery(fmt::format(
	    "SELECT COUNT(*) AS `claimed` FROM `player_echo_warden_rewards` WHERE `player_id` = {} AND `raceid` = {}",
	    playerGuid, raceId));
	if (!claim || claim->getNumber<uint32_t>("claimed") != 0) {
		return static_cast<bool>(claim);
	}

	const auto player = g_game.getPlayerByGUID(playerGuid);
	const auto previousPoints = player ? player->getBestiaryCharmPoints() : 0;
	const std::vector<Player*> players = player ? std::vector<Player*>{player.get()} : std::vector<Player*>{};
	if (player) {
		player->addBestiaryCharmPoints(charmPoints);
	}
	const auto result = g_saveManager.savePlayersAtomic(players, [&] {
		return database.executeQuery(fmt::format(
		           "INSERT INTO `player_echo_warden_rewards` (`player_id`, `raceid`) VALUES ({}, {})",
		           playerGuid, raceId)) &&
		       database.getAffectedRows() == 1 &&
		       (player || database.executeQuery(fmt::format(
		           "UPDATE `players` SET `charmpoints` = LEAST(4294967295, `charmpoints` + {}) WHERE `id` = {}",
		           charmPoints, playerGuid)));
	});
	if (result == SaveManager::AtomicSaveResult::Failed && player) {
		player->setBestiaryCharmPoints(previousPoints);
	}
	insertedClaim = result == SaveManager::AtomicSaveResult::Committed;
	return insertedClaim;
}

void EchoRaidManager::loadPendingWardenRewards()
{
	std::error_code error;
	if (!std::filesystem::exists(wardenRewardDirectory, error) && !error) {
		return;
	}
	for (std::filesystem::directory_iterator it(wardenRewardDirectory, error), end; !error && it != end;
	     it.increment(error)) {
		const auto& path = it->path();
		if (path.extension() != ".reward") {
			continue;
		}
		std::ifstream input(path);
		uint32_t guid = 0, raceId = 0, points = 0;
		if (!(input >> guid >> raceId >> points) || guid == 0 || raceId == 0 ||
		    raceId > std::numeric_limits<uint16_t>::max() ||
		    path != wardenRewardPath(guid, static_cast<uint16_t>(raceId))) {
			LOG_ERROR("[EchoRaid] Invalid pending Warden reward file: {}", path.string());
			continue;
		}
		const auto race = static_cast<uint16_t>(raceId);
		const uint64_t key = (static_cast<uint64_t>(guid) << 16) | race;
		pendingWardenRewards.try_emplace(key, PendingWardenReward{guid, race, points, 0, 0, true});
	}
	if (error) {
		LOG_ERROR("[EchoRaid] Could not read pending Warden rewards: {}", error.message());
	}
}

void EchoRaidManager::queueWardenRewardRetry(uint32_t playerGuid, uint16_t raceId, uint32_t charmPoints)
{
	const uint64_t key = (static_cast<uint64_t>(playerGuid) << 16) | raceId;
	pendingWardenRewards.try_emplace(key, PendingWardenReward{playerGuid, raceId, charmPoints, 0, 0, false});
}

void EchoRaidManager::retryPendingWardenRewards(uint64_t now, bool shuttingDown)
{
	for (auto it = pendingWardenRewards.begin(); it != pendingWardenRewards.end();) {
		PendingWardenReward& reward = it->second;
		if (!shuttingDown && now < reward.nextAttemptAt) {
			++it;
			continue;
		}

		if (!reward.journaled) {
			reward.journaled = writeWardenReward(reward.playerGuid, reward.raceId, reward.charmPoints);
		}
		bool insertedClaim = false;
		if (!persistWardenReward(reward.playerGuid, reward.raceId, reward.charmPoints, insertedClaim)) {
			reward.attempts = std::min<uint8_t>(static_cast<uint8_t>(reward.attempts + 1), 6);
			const uint64_t retryDelay = std::min<uint64_t>(
			    WARDEN_REWARD_RETRY_INITIAL_MS << reward.attempts, WARDEN_REWARD_RETRY_MAX_MS);
			reward.nextAttemptAt = now + retryDelay;
			if (!reward.journaled) {
				LOG_CRITICAL("[EchoRaid] Warden reward for player {} and race {} could not be persisted to disk or SQL.",
				             reward.playerGuid, reward.raceId);
			}
			++it;
			continue;
		}

		if (insertedClaim) {
			if (const auto player = g_game.getPlayerByGUID(reward.playerGuid); player && !player->isRemoved()) {
				player->sendEchoWardenReward(reward.raceId, reward.charmPoints);
				player->sendTextMessage(
				    MESSAGE_EVENT_ADVANCE,
				    fmt::format("First Echo Warden defeated for this species: +{} Charm Points.", reward.charmPoints));
			}
		}
		std::error_code error;
		std::filesystem::remove(wardenRewardPath(reward.playerGuid, reward.raceId), error);
		if (error) {
			LOG_WARN("[EchoRaid] Could not remove the completed Warden reward journal: {}", error.message());
		}
		it = pendingWardenRewards.erase(it);
	}
}

void EchoRaidManager::grantWardenRewards(Monster& monster,
	                                      const std::vector<std::shared_ptr<Player>>& recipients)
{
	if (!isEnabled() || !monster.isEchoWarden() || recipients.empty() ||
	    !monster.markEchoWardenRewardsGranted()) {
		return;
	}

	const MonsterType* monsterType = monster.getMonsterType();
	uint16_t raceId = 0;
	uint32_t charmPoints = 0;
	bool hasFirstKillReward = false;
	if (monsterType && monsterType->raceId > 0 && monsterType->raceId <= std::numeric_limits<uint16_t>::max()) {
		raceId = static_cast<uint16_t>(monsterType->raceId);
		if (const auto entry = g_bestiaryCharmSystem.getMonster(raceId)) {
			charmPoints = firstWardenCharmPoints(entry->get().stars);
			hasFirstKillReward = true;
		}
	}

	std::vector<std::shared_ptr<Player>> eligibleRecipients;
	eligibleRecipients.reserve(recipients.size());
	std::unordered_set<uint32_t> rewardedPlayers;
	for (const auto& player : recipients) {
		if (!player || player->isRemoved() || !rewardedPlayers.insert(player->getGUID()).second) {
			continue;
		}
		eligibleRecipients.push_back(player);

		if (config.wardenDust > 0) {
			const auto dustGranted = grantForgeDust(*player, config.wardenDust);
			if (!dustGranted) {
				LOG_ERROR("[EchoRaid] Failed to grant Forge Dust to player {}", player->getGUID());
			} else if (*dustGranted > 0) {
				player->sendTextMessage(MESSAGE_EVENT_ADVANCE,
				                        fmt::format("Echo Warden reward: +{} Forge Dust.", *dustGranted));
			}
		}
	}

	if (!hasFirstKillReward || eligibleRecipients.empty()) {
		return;
	}

	for (const auto& player : eligibleRecipients) {
		queueWardenRewardRetry(player->getGUID(), raceId, charmPoints);
	}
	retryPendingWardenRewards(static_cast<uint64_t>(OTSYS_TIME()));
}

uint16_t EchoRaidManager::selectBasicScroll() const
{
	return config.basicScrollItemIds[static_cast<size_t>(
	    uniform_random(0, static_cast<int32_t>(config.basicScrollItemIds.size() - 1)))];
}

uint16_t EchoRaidManager::selectCatalyst() const
{
	uint32_t totalWeight = 0;
	for (const EchoRaidWeightedItem& entry : config.catalystItems) {
		totalWeight += entry.weight;
	}
	uint32_t roll = static_cast<uint32_t>(uniform_random(1, static_cast<int32_t>(totalWeight)));
	for (const EchoRaidWeightedItem& entry : config.catalystItems) {
		if (roll <= entry.weight) {
			return entry.itemId;
		}
		roll -= entry.weight;
	}
	return config.catalystItems.back().itemId;
}

void EchoRaidManager::addWardenLoot(Monster& monster, Container& corpse)
{
	if (!isEnabled() || !monster.isEchoWarden() || !monster.markEchoWardenLootGranted()) {
		return;
	}
	const uint16_t scrollId = selectBasicScroll();
	const uint16_t catalystId = selectCatalyst();
	auto scroll = Item::CreateItem(scrollId, 1);
	auto catalyst = Item::CreateItem(catalystId, 1);
	if (!scroll || !catalyst || !corpse.addItem(scroll) || !corpse.addItem(catalyst)) {
		LOG_ERROR("[EchoRaid] Failed to add verified Warden loot (scroll {}, catalyst {}) to corpse", scrollId,
		          catalystId);
	}
}

bool EchoRaidManager::tryEchoWardDodge(const Monster& monster) const
{
	return isEnabled() && monster.isEchoWardProtected() && config.auraDodgeChancePercent > 0.0 &&
	       static_cast<double>(uniform_random(1, 10000)) <= config.auraDodgeChancePercent * 100.0;
}

EchoRaidRuntimeStatus EchoRaidManager::getStatus() const
{
	size_t pendingSpawns = 0;
	for (const auto& [_, raid] : raids) {
		pendingSpawns += raid.pendingSpawns.size() + static_cast<size_t>(raid.wardenPending);
	}
	return {isEnabled(), pendingEchoes.size(), portals.size(), raids.size(), creatureToRaid.size(), pendingSpawns};
}

bool EchoRaidManager::hasActiveVisuals() const
{
	return std::ranges::any_of(raids, [](const auto& entry) {
		const RaidInstance& raid = entry.second;
		return raid.wardenId != 0 || !raid.protectedCreatureIds.empty();
	});
}

bool EchoRaidManager::executeDebugCommand(Player& player, std::string_view command, std::string& message)
{
	std::string input = trim(command);
	std::string operation;
	std::string monsterName;
	if (const size_t separator = input.find(' '); separator != std::string::npos) {
		operation = lower(trim(input.substr(0, separator)));
		monsterName = trim(input.substr(separator + 1));
	} else {
		operation = lower(input);
	}

	if (operation == "status") {
		const EchoRaidRuntimeStatus status = getStatus();
		message = fmt::format("EchoRaid: {}, pending={}, portals={}, raids={}, creatures={}, queued-spawns={}",
		                      status.enabled ? "enabled" : "disabled", status.pendingEchoes, status.portals,
		                      status.activeRaids, status.trackedCreatures, status.pendingSpawns);
		return true;
	}
	if (operation == "cleanup") {
		cleanupAll();
		message = "All Echo portals and raids were cleaned up.";
		return true;
	}
	if (!isEnabled()) {
		message = "The Echo Raid system is disabled.";
		return false;
	}

	uint16_t raceId = 0;
	if (monsterName.empty()) {
		if (auto target = player.getAttackedCreatureShared()) {
			if (const Monster* monster = target->getMonster()) {
				const MonsterType* monsterType = monster->getMonsterType();
				if (monsterType && monsterType->raceId <= std::numeric_limits<uint16_t>::max()) {
					raceId = static_cast<uint16_t>(monsterType->raceId);
					monsterName = monster->getName();
				}
			}
		}
	} else {
		auto probe = Monster::createMonster(monsterName);
		if (probe) {
			const MonsterType* monsterType = probe->getMonsterType();
			if (monsterType && monsterType->raceId <= std::numeric_limits<uint16_t>::max()) {
				raceId = static_cast<uint16_t>(monsterType->raceId);
				monsterName = probe->getName();
			}
		}
	}
	if (raceId == 0 || !g_bestiaryCharmSystem.getMonster(raceId)) {
		message = "Target a registered Bestiary monster or provide its name.";
		return false;
	}

	if (operation == "spawn") {
		const PositionKey key{player.getPosition(), player.getInstanceID()};
		if (pendingEchoes.contains(key) || !isValidPortalTile(key.position, key.instanceId)) {
			message = "This tile cannot receive another Echo portal.";
			return false;
		}
		PendingEcho pending{raceId, monsterName, static_cast<uint64_t>(OTSYS_TIME())};
		if (!createPortal(key, pending)) {
			message = "The Echo portal could not be created.";
			return false;
		}
		message = fmt::format("Echo portal created for {}.", monsterName);
		return true;
	}
	if (operation == "visualwarden" || operation == "visualleader" ||
	    operation == "visualempowered" || operation == "visualminion") {
		RaidInstance raid;
		raid.id = nextRaidId++;
		raid.raceId = raceId;
		raid.monsterName = monsterName;
		raid.origin = player.getPosition();
		raid.instanceId = player.getInstanceID();
		raid.outcome = EchoRaidOutcome::Warden;
		raid.createdAt = static_cast<uint64_t>(OTSYS_TIME());
		raid.expiresAt = raid.createdAt + config.lifetimeMs;
		raid.nextAuraAt = raid.expiresAt;
		const uint64_t raidId = raid.id;
		raids.emplace(raidId, std::move(raid));
		RaidInstance& activeRaid = raids.at(raidId);
		const bool warden = operation == "visualwarden" || operation == "visualleader";
		auto monster = spawnRaidMonster(activeRaid, warden, false);
		if (!monster) {
			cleanupRaid(raidId);
			message = "The visual test creature could not find a valid spawn tile.";
			return false;
		}
		if (!warden) {
			monster->setEchoWardProtected(true, raidId, config.empoweredDamageMultiplier);
			monster->setEchoRaidVisualState(EchoRaidVisualState::Empowered);
			activeRaid.protectedCreatureIds.insert(monster->getID());
		}
		message = fmt::format("Echo {} name shader created for {}.", warden ? "Warden" : "empowered",
		                      monsterName);
		return true;
	}

	std::optional<EchoRaidOutcome> outcome;
	if (operation == "normal") {
		outcome = EchoRaidOutcome::Normal;
	} else if (operation == "influenced") {
		outcome = EchoRaidOutcome::Influenced;
	} else if (operation == "warden") {
		outcome = EchoRaidOutcome::Warden;
	}
	if (!outcome) {
		message = "Usage: /echo spawn|normal|influenced|warden|visualwarden|visualempowered [monster] | cleanup | status";
		return false;
	}
	return startRaid(player.getPosition(), player.getInstanceID(), raceId, monsterName, *outcome, message);
}
