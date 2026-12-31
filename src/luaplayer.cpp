// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "bed.h"
#include "bestiary_charm.h"
#include "chat.h"
#include "configmanager.h"
#include "game.h"
#include "account_coins.h"
#include "database.h"
#include "iologindata.h"
#include "save_manager.h"
#include "loyalty.h"
#include "luascript.h"
#include "const.h"
#include "map.h"
#include "monster.h"
#include "mounts.h"
#include "player.h"
#include "scriptmanager.h"
#include "spells.h"
#include "tile.h"
#include "unjustifiedkills.h"
#include "vocation.h"
#include "familiar.h"
#include "weapons.h"
#include "kv/kv.h"

extern Game g_game;
extern Vocations g_vocations;
extern LuaEnvironment g_luaEnvironment;

namespace {
using namespace Lua;

bool luaPlayerIsMonkVocationId(uint16_t vocationId)
{
	return vocationId == 9 || vocationId == 10;
}

bool luaPlayerIsMonkVocation(const Vocation* vocation)
{
	return vocation && (luaPlayerIsMonkVocationId(vocation->getId()) || vocation->getFromVocation() == 9);
}

bool luaPlayerIsDisabledMonkVocation(const Player* player)
{
	return player && !ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED) &&
	       luaPlayerIsMonkVocationId(player->getVocationId());
}

int32_t getWheelRevelationStage(const Player& player, const std::string& spellName)
{
	auto wheelKV = KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", player.getGUID()))->scoped("wheel");
	const auto stagesValue = wheelKV->get("revelationStages");
	if (!stagesValue) {
		return 0;
	}

	const auto stages = stagesValue->get<MapType>();
	const auto it = stages.find(spellName);
	if (it == stages.end() || !it->second) {
		return 0;
	}

	return std::clamp(static_cast<int32_t>(it->second->getNumber()), 0, 3);
}

bool luaPlayerIsFamiliarSpell(std::string_view name)
{
	return name.find("Familiar") != std::string_view::npos || name.find("familiar") != std::string_view::npos;
}

std::shared_ptr<Player> getLuaPlayerShared(lua_State* L, int32_t arg)
{
	Player* player = getUserdata<Player>(L, arg);
	if (!player) {
		return nullptr;
	}

	return std::dynamic_pointer_cast<Player>(player->weak_from_this().lock());
}

// Player
int luaPlayerCreate(lua_State* L)
{
	// Player(id or guid or name or userdata)
	std::shared_ptr<Player> player;
	Player* rawPlayer = nullptr;
	if (isInteger(L, 2)) {
		uint32_t id = getInteger<uint32_t>(L, 2);
		if (id >= 0x10000000 && id <= Player::playerAutoID) {
			player = g_game.getPlayerByID(id);
		} else {
			player = g_game.getPlayerByGUID(id);
		}
	} else if (isString(L, 2)) {
		ReturnValue ret = g_game.getPlayerByNameWildcard(getStringView(L, 2), player);
		if (ret != RETURNVALUE_NOERROR) {
			lua_pushnil(L);
			lua_pushinteger(L, ret);
			return 2;
		}
	} else if (isUserdata(L, 2)) {
		rawPlayer = getUserdata<Player>(L, 2);
	} else {
		rawPlayer = nullptr;
	}

	Player* playerRaw = player ? player.get() : rawPlayer;
	if (playerRaw) {
		pushUserdata<Player>(L, playerRaw);
		setCreatureMetatable(L, -1, playerRaw);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsPlayer(lua_State* L)
{
	// player:isPlayer()
	pushBoolean(L, getUserdata<const Player>(L, 1) != nullptr);
	return 1;
}

int luaPlayerGetGuid(lua_State* L)
{
	// player:getGuid()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getGUID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetIp(lua_State* L)
{
	// player:getIp()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getIP());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetAccountId(lua_State* L)
{
	// player:getAccountId()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getAccount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLastLoginSaved(lua_State* L)
{
	// player:getLastLoginSaved()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLastLoginSaved());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLastLogout(lua_State* L)
{
	// player:getLastLogout()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLastLogout());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetAccountType(lua_State* L)
{
	// player:getAccountType()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getAccountType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetAccountType(lua_State* L)
{
	// player:setAccountType(accountType)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setAccountType(getInteger<AccountType_t>(L, 2));
		IOLoginData::setAccountType(player->getAccount(), player->getAccountType());
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetTibiaCoins(lua_State* L)
{
	// player:getTibiaCoins()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, IOLoginData::getTibiaCoins(player->getAccount()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTibiaCoins(lua_State* L)
{
	// player:setTibiaCoins(tibiaCoins)
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		IOLoginData::updateTibiaCoins(player->getAccount(), getInteger<uint64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// The balance is the account's, shared by every world: change it in the database with
// one relative UPDATE, never by writing back a value read earlier.
int luaPlayerAddTibiaCoins(lua_State* L)
{
	// player:addTibiaCoins(tibiaCoins)
	const Player* player = getUserdata<const Player>(L, 1);
	const auto amount = getInteger<int64_t>(L, 2);
	if (!player || amount < 0) {
		lua_pushnil(L);
		return 1;
	}
	if (AccountCoins::credit(player->getAccount(), static_cast<uint64_t>(amount))) {
		pushBoolean(L, true);
		return 1;
	}
	// The connection dropped during the write: it may or may not have been applied. Callers
	// must not retry or undo it as an ordinary failure; it is logged for reconciliation.
	if (Database::getInstance().lastFailureIndeterminate()) {
		LOG_ERROR("[Coins] Outcome unknown (connection lost) crediting {} Tibia Coins to account {} (player {}); "
		          "reconcile it by hand.",
		          amount, player->getAccount(), player->getName());
		pushBoolean(L, false);
		pushString(L, "indeterminate");
		return 2;
	}
	pushBoolean(L, false);
	return 1;
}

int luaPlayerRemoveTibiaCoins(lua_State* L)
{
	// player:removeTibiaCoins(tibiaCoins)
	const Player* player = getUserdata<const Player>(L, 1);
	const auto amount = getInteger<int64_t>(L, 2);
	if (!player || amount < 0) {
		lua_pushnil(L);
		return 1;
	}
	if (AccountCoins::debit(player->getAccount(), static_cast<uint64_t>(amount))) {
		pushBoolean(L, true);
		return 1;
	}
	// The connection dropped during the write: it may or may not have been applied. Callers
	// must not retry or undo it as an ordinary failure; it is logged for reconciliation.
	if (Database::getInstance().lastFailureIndeterminate()) {
		LOG_ERROR("[Coins] Outcome unknown (connection lost) debiting {} Tibia Coins from account {} (player {}); "
		          "reconcile it by hand.",
		          amount, player->getAccount(), player->getName());
		pushBoolean(L, false);
		pushString(L, "indeterminate");
		return 2;
	}
	pushBoolean(L, false);
	return 1;
}

int luaPlayerGetCapacity(lua_State* L)
{
	// player:getCapacity()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getCapacity());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetCapacity(lua_State* L)
{
	// player:setCapacity(capacity)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setCapacity(getInteger<uint32_t>(L, 2));
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetFreeCapacity(lua_State* L)
{
	// player:getFreeCapacity()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getFreeCapacity());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetDepotChest(lua_State* L)
{
	// player:getDepotChest(depotId[, autoCreate = false])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t depotId = getInteger<uint32_t>(L, 2);
	bool autoCreate = getBoolean(L, 3, false);
	DepotChest* depotChest = player->getDepotChest(depotId, autoCreate);
	if (depotChest) {
		player->setLastDepotId(static_cast<uint16_t>(depotId)); // FIXME: workaround for #2251
		pushItem(L, depotChest);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int luaPlayerGetDepotBox(lua_State* L)
{
	// player:getDepotBox(depotId, boxIndex)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t depotId = getInteger<uint32_t>(L, 2);
	uint32_t boxIndex = getInteger<uint32_t>(L, 3);
	if (boxIndex >= 1 && boxIndex <= 17) {
		DepotChest* chest = player->getDepotChest(depotId, true);
		if (chest) {
			for (const auto& item : chest->getItemList()) {
				if (item->getID() == static_cast<uint16_t>(ITEM_DEPOT_BOX_1 + boxIndex - 1)) {
					Container* box = item->getContainer();
					if (box) {
						pushItem(L, box);
						return 1;
					}
				}
			}
		}
	}

	lua_pushnil(L);
	return 1;
}

int luaPlayerGetLastDepotId(lua_State* L)
{
	// player:getLastDepotId()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLastDepotId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetRewardChest(lua_State* L)
{
	// player:getRewardChest()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	RewardChest& rewardChest = player->getRewardChest();

	pushItem(L, &rewardChest);

	return 1;
}

int luaPlayerGetInbox(lua_State* L)
{
	// player:getInbox([depotId]) -- omitted keeps the home-town inbox.
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Inbox* inbox = isInteger(L, 2) ? player->getInbox(getInteger<uint32_t>(L, 2)) : player->getInbox();
	if (inbox) {
		pushItem(L, inbox);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int luaPlayerGetStoreInbox(lua_State* L)
{
	// player:getStoreInbox()
	Player* player = getUserdata<Player>(L, 1);
	if (!player || !player->getStoreInbox()) {
		lua_pushnil(L);
		return 1;
	}

	StoreInbox* storeInbox = player->getStoreInbox();
	pushItem(L, storeInbox);
	return 1;
}

int luaPlayerGetProtectionTime(lua_State* L)
{
    // player:getProtectionTime()
    Player* player = getUserdata<Player>(L, 1);
    if (player) {
        lua_pushnumber(L, player->getProtectionTime());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int luaPlayerSetProtectionTime(lua_State* L)
{
    // player:setProtectionTime(time)
    Player* player = getUserdata<Player>(L, 1);
    if (!player) {
        lua_pushnil(L);
        return 1;
    }

    uint16_t time = getNumber<uint16_t>(L, 2);
    player->setProtectionTime(time);
    pushBoolean(L, true);
    return 1;
}

int luaPlayerGetSkullTime(lua_State* L)
{
	// player:getSkullTime()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSkullTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetUnjustifiedKills(lua_State* L)
{
	// player:getUnjustifiedKills()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto kills = g_unjustifiedKills.getCounts(player->getGUID());
	lua_createtable(L, 0, 3);
	setField(L, "day", kills.day);
	setField(L, "week", kills.week);
	setField(L, "month", kills.month);
	return 1;
}

int luaPlayerGetRevengeTargets(lua_State* L)
{
	// player:getRevengeTargets()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_newtable(L);
	if (!UnjustifiedKills::usesPeriods()) {
		return 1;
	}

	int index = 0;
	for (const auto& revenge : g_unjustifiedKills.getRevenges(player->getGUID())) {
		lua_createtable(L, 0, 3);
		setField(L, "guid", revenge.killerGuid);
		setField(L, "name", g_unjustifiedKills.getKillerName(revenge.killerGuid));
		setField(L, "timeLeft", revenge.until - g_unjustifiedKills.now());
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int luaPlayerSendUnjustifiedPoints(lua_State* L)
{
	// player:sendUnjustifiedPoints()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->sendUnjustifiedPoints();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetSkullTime(lua_State* L)
{
	// player:setSkullTime(skullTime)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setSkullTicks(getInteger<int64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetDeathPenalty(lua_State* L)
{
	// player:getDeathPenalty()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getLostPercent() * 100);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetDropBonus(lua_State* L)
{
	// player:getDropBonus()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->totalDropBonus);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTemporaryDeathLossReduction(lua_State* L)
{
	// player:setTemporaryDeathLossReduction(percent)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setTemporaryDeathLossReduction(getInteger<int32_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}


int luaPlayerSendAmbientSound(lua_State* L)
{
	auto* player = getUserdata<Player>(L, 1);
	if (!player) { lua_pushnil(L); return 1; }
	player->sendAmbientSound(getInteger<uint32_t>(L, 2));
	pushBoolean(L, true); return 1;
}

int luaPlayerSendSingleSoundEffect(lua_State* L)
{
	auto* player = getUserdata<Player>(L, 1);
	if (!player) { lua_pushnil(L); return 1; }
	player->sendSingleSoundEffect(player->getPosition(), getInteger<uint16_t>(L, 2), getBoolean(L, 3, true) ? 1 : 0);
	pushBoolean(L, true); return 1;
}
int luaPlayerSendDoubleSoundEffect(lua_State* L)
{
	auto* player = getUserdata<Player>(L, 1);
	if (!player) { lua_pushnil(L); return 1; }
	player->sendDoubleSoundEffect(player->getPosition(), getInteger<uint16_t>(L, 2), getInteger<uint16_t>(L, 3), getBoolean(L, 4, true) ? 1 : 0);
	pushBoolean(L, true); return 1;
}

int luaPlayerSendCharmActivated(lua_State* L)
{
	// player:sendCharmActivated(charmId)
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		Position position;
		const Position* soundPosition = nullptr;
		if (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) { position = getPosition(L, 3); soundPosition = &position; }
		player->sendCharmActivated(getInteger<uint8_t>(L, 2), soundPosition);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRecordPartySupply(lua_State* L)
{
	if (const auto player = getPlayer(L, 1)) {
		player->recordPartySupply(getInteger<ItemId>(L, 2), getInteger<uint32_t>(L, 3, 1));
	}
	return 0;
}

int luaPlayerUpdateKillTracker(lua_State* L)
{
	// player:updateKillTracker(monster, corpse)
	const auto player = getLuaPlayerShared(L, 1);
	Monster* monsterRaw = getUserdata<Monster>(L, 2);
	Container* corpseRaw = getUserdata<Container>(L, 3);
	const auto monster = monsterRaw ? std::dynamic_pointer_cast<Monster>(monsterRaw->weak_from_this().lock()) : nullptr;
	const auto corpse = corpseRaw ? std::dynamic_pointer_cast<Container>(corpseRaw->weak_from_this().lock()) : nullptr;
	if (!player || !monster || !corpse) {
		lua_pushnil(L);
		return 1;
	}

	player->updateKillTracker(monster, corpse);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddConditionSuppressions(lua_State* L)
{
	// player:addConditionSuppressions(conditions)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->addConditionSuppressions(getInteger<uint64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveConditionSuppressions(lua_State* L)
{
	// player:removeConditionSuppressions(conditions)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->removeConditionSuppressions(getInteger<uint64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetExperience(lua_State* L)
{
	// player:getExperience()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getExperience());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddExperience(lua_State* L)
{
	// player:addExperience(experience[, sendText = false])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint64_t experience = getInteger<uint64_t>(L, 2);
		bool sendText = getBoolean(L, 3, false);
		player->addExperience(nullptr, experience, sendText);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveExperience(lua_State* L)
{
	// player:removeExperience(experience[, sendText = false])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint64_t experience = getInteger<uint64_t>(L, 2);
		bool sendText = getBoolean(L, 3, false);
		player->removeExperience(experience, sendText);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLevel(lua_State* L)
{
	// player:getLevel()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetMagicLevel(lua_State* L)
{
	// player:getMagicLevel()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getMagicLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetBaseMagicLevel(lua_State* L)
{
	// player:getBaseMagicLevel()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBaseMagicLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltyPoints(lua_State* L)
{
	// player:getLoyaltyPoints() -- of the account
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLoyaltyPoints());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltyPercent(lua_State* L)
{
	// player:getLoyaltyPercent() -- of the skill progress, 0 while the system is off
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLoyaltyPercent());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltyTitle(lua_State* L)
{
	// player:getLoyaltyTitle() -- empty without a title
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushString(L, Loyalty::getTitle(player->getLoyaltyPoints()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltyMagicBonus(lua_State* L)
{
	// player:getLoyaltyMagicBonus() -- levels added by loyalty
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getLoyaltyMagicBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltyMagicLevel(lua_State* L)
{
	// player:getLoyaltyMagicLevel() -- base level plus loyalty, no other bonus
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBaseMagicLevel() + player->getLoyaltyMagicBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltySkillBonus(lua_State* L)
{
	// player:getLoyaltySkillBonus(skillType) -- levels added by loyalty
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getLoyaltySkillBonus(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetLoyaltySkillLevel(lua_State* L)
{
	// player:getLoyaltySkillLevel(skillType) -- base level plus loyalty, no other bonus
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getBaseSkill(skillType) + player->getLoyaltySkillBonus(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetMana(lua_State* L)
{
	// player:getMana()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetMana(lua_State* L)
{
	// player:setMana(mana)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setMana(getInteger<uint32_t>(L, 2));
	player->sendStats();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddMana(lua_State* L)
{
	// player:addMana(manaChange[, animationOnLoss = false])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int32_t manaChange = getInteger<int32_t>(L, 2);
	bool animationOnLoss = getBoolean(L, 3, false);
	if (!animationOnLoss && manaChange < 0) {
		player->changeMana(manaChange);
	} else {
		CombatDamage damage;
		damage.primary.value = manaChange;
		damage.origin = ORIGIN_NONE;
		g_game.combatChangeMana(nullptr, player, damage);
	}
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetMaxMana(lua_State* L)
{
	// player:getMaxMana()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getMaxMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetMaxMana(lua_State* L)
{
	// player:setMaxMana(maxMana)
	Player* player = getPlayer(L, 1);
	if (player) {
		player->setMaxMana(getInteger<uint32_t>(L, 2));
		player->setMana(player->getMana());
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetManaSpent(lua_State* L)
{
	// player:getManaSpent()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSpentMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddManaSpent(lua_State* L)
{
	// player:addManaSpent(amount[, artificial = true])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint64_t amount = getInteger<uint64_t>(L, 2);
		bool artificial = getBoolean(L, 3, true);
		player->addManaSpent(amount, artificial);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveManaSpent(lua_State* L)
{
	// player:removeManaSpent(amount[, notify = true])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->removeManaSpent(getInteger<uint64_t>(L, 2), getBoolean(L, 3, true));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetBaseMaxHealth(lua_State* L)
{
	// player:getBaseMaxHealth()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBaseMaxHealth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetBaseMaxMana(lua_State* L)
{
	// player:getBaseMaxMana()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBaseMaxMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSkillLevel(lua_State* L)
{
	// player:getSkillLevel(skillType)
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getBaseSkill(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetEffectiveSkillLevel(lua_State* L)
{
	// player:getEffectiveSkillLevel(skillType)
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getSkillLevel(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSkillPercent(lua_State* L)
{
	// player:getSkillPercent(skillType)
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getSkillPercent(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSkillTries(lua_State* L)
{
	// player:getSkillTries(skillType)
	skills_t skillType = getInteger<skills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getSkillTries(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddSkillTries(lua_State* L)
{
	// player:addSkillTries(skillType, tries[, artificial = false])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		skills_t skillType = getInteger<skills_t>(L, 2);
		uint64_t tries = getInteger<uint64_t>(L, 3);
		bool artificial = getBoolean(L, 4, true);
		player->addSkillAdvance(skillType, tries, artificial);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveSkillTries(lua_State* L)
{
	// player:removeSkillTries(skillType, tries[, notify = true])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		skills_t skillType = getInteger<skills_t>(L, 2);
		uint64_t tries = getInteger<uint64_t>(L, 3);
		player->removeSkillTries(skillType, tries, getBoolean(L, 4, true));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSpecialSkill(lua_State* L)
{
	// player:getSpecialSkill(specialSkillType)
	SpecialSkills_t specialSkillType = getInteger<SpecialSkills_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && specialSkillType >= SPECIALSKILL_FIRST && specialSkillType <= SPECIALSKILL_LAST) {
		lua_pushinteger(L, player->getSpecialSkill(specialSkillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddSpecialSkill(lua_State* L)
{
	// player:addSpecialSkill(specialSkillType, value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	SpecialSkills_t specialSkillType = getInteger<SpecialSkills_t>(L, 2);
	if (specialSkillType < SPECIALSKILL_FIRST || specialSkillType > SPECIALSKILL_LAST) {
		lua_pushnil(L);
		return 1;
	}

	player->setVarSpecialSkill(specialSkillType, getInteger<int32_t>(L, 3));
	player->sendSkills();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetSpecialMagicLevel(lua_State* L)
{
	// player:getSpecialMagicLevel(combatType)
	CombatType_t combatType = getInteger<CombatType_t>(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSpecialMagicLevel(combatType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddSpecialMagicLevel(lua_State* L)
{
	// player:addSpecialMagicLevel(combatType, value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setSpecialMagicLevelSkill(getInteger<CombatType_t>(L, 2), getInteger<int16_t>(L, 3));
	player->sendSkills();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetMitigation(lua_State* L)
{
	// player:getMitigation()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getMitigation());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetArmor(lua_State* L)
{
	// player:getArmor()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getArmor());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetDefense(lua_State* L)
{
	// player:getDefense()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getDefense());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetCombatAbsorbPercent(lua_State* L)
{
	// player:getCombatAbsorbPercent(combatType)
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getCombatAbsorbPercent(getInteger<CombatType_t>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddCombatAbsorbPercent(lua_State* L)
{
	// player:addCombatAbsorbPercent(combatType, value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addCombatAbsorbPercent(getInteger<CombatType_t>(L, 2), getNumber<float>(L, 3));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddMitigation(lua_State* L)
{
	// player:addMitigation(value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addMitigation(getNumber<float>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddWheelMitigationMultiplier(lua_State* L)
{
	// player:addWheelMitigationMultiplier(value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addWheelMitigationMultiplier(getNumber<float>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddWheelDodgeChance(lua_State* L)
{
	// player:addWheelDodgeChance(value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addWheelDodgeChance(getNumber<float>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetWheelBallisticMastery(lua_State* L)
{
	// player:setWheelBallisticMastery(enabled)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWheelBallisticMastery(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetWheelGuidingPresence(lua_State* L)
{
	// player:setWheelGuidingPresence(enabled)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWheelGuidingPresence(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetWheelSanctuary(lua_State* L)
{
	// player:setWheelSanctuary(enabled)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWheelSanctuary(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetWheelSanctuaryHealingBonusPercent(lua_State* L)
{
	// player:getWheelSanctuaryHealingBonusPercent([target])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const Creature* target = nullptr;
	if (lua_gettop(L) >= 2) {
		target = getCreature(L, 2);
	}

	lua_pushinteger(L, player->getWheelSanctuaryHealingBonusPercent(target));
	return 1;
}

int luaPlayerSetWheelRunicMastery(lua_State* L)
{
	// player:setWheelRunicMastery(enabled)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWheelRunicMastery(getBoolean(L, 2));
	player->clearWheelRunicMasteryBonus();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetWheelFocusMastery(lua_State* L)
{
	// player:setWheelFocusMastery(enabled)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWheelFocusMastery(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerHasWheelFocusMastery(lua_State* L)
{
	// player:hasWheelFocusMastery()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->hasWheelFocusMastery());
	return 1;
}

int luaPlayerGetItemCount(lua_State* L)
{
	// player:getItemCount(itemId[, subType = -1[, ignoreEquipped = false]])
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	ItemId itemId;
	if (isInteger(L, 2)) {
		itemId = getInteger<ItemId>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	int32_t subType = getInteger<int32_t>(L, 3, -1);
	bool ignoreEquipped = getBoolean(L, 4, false);
	lua_pushinteger(L, player->getItemTypeCount(itemId, subType, ignoreEquipped));
	return 1;
}

int luaPlayerGetItemById(lua_State* L)
{
	// player:getItemById(itemId, deepSearch[, subType = -1])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	ItemId itemId;
	if (isInteger(L, 2)) {
		itemId = getInteger<ItemId>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}
	bool deepSearch = getBoolean(L, 3);
	int32_t subType = getInteger<int32_t>(L, 4, -1);

	Item* item = g_game.findItemOfType(player, itemId, deepSearch, subType);
	if (item) {
		pushItem(L, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetVocation(lua_State* L)
{
	// player:getVocation()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushUserdata<Vocation>(L, player->getVocation());
		setMetatable(L, -1, "Vocation");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetVocation(lua_State* L)
{
	// player:setVocation(id or name or userdata)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Vocation* vocation;
	if (isInteger(L, 2)) {
		vocation = g_vocations.getVocation(getInteger<uint16_t>(L, 2));
	} else if (isString(L, 2)) {
		if (auto id = g_vocations.getVocationId(getStringView(L, 2))) {
			vocation = g_vocations.getVocation(id.value());
		} else {
			vocation = nullptr;
		}
	} else if (isUserdata(L, 2)) {
		vocation = getUserdata<Vocation>(L, 2);
	} else {
		vocation = nullptr;
	}

	if (!vocation) {
		pushBoolean(L, false);
		return 1;
	}

	if (!ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED) && luaPlayerIsMonkVocation(vocation)) {
		pushBoolean(L, false);
		return 1;
	}

	player->setVocation(vocation->getId());
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetSex(lua_State* L)
{
	// player:getSex()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSex());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetSex(lua_State* L)
{
	// player:setSex(newSex)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		PlayerSex_t newSex = getInteger<PlayerSex_t>(L, 2);
		player->setSex(newSex);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetTown(lua_State* L)
{
	// player:getTown()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushUserdata<Town>(L, player->getTown());
		setMetatable(L, -1, "Town");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTown(lua_State* L)
{
	// player:setTown(town)
	Town* town = getUserdata<Town>(L, 2);
	if (!town) {
		pushBoolean(L, false);
		return 1;
	}

	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		auto sharedTown = g_game.map.towns.getSharedTown(town->getID());
		player->setTown(sharedTown);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetGuild(lua_State* L)
{
	// player:getGuild()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto& guild = player->getGuild()) {
		pushSharedPtr(L, guild);
		setMetatable(L, -1, "Guild");
	} else {
		lua_pushnil(L);
	}

	return 1;
}

int luaPlayerSetGuild(lua_State* L)
{
	// player:setGuild(guild)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setGuild(getSharedPtr<Guild>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetGuildLevel(lua_State* L)
{
	// player:getGuildLevel()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && player->getGuild()) {
		lua_pushinteger(L, player->getGuildRank()->level);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetGuildLevel(lua_State* L)
{
	// player:setGuildLevel(level)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto& guild = player->getGuild();
	if (!guild) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t level = getNumber<uint8_t>(L, 2);
	if (auto rank = guild->getRankByLevel(level)) {
		player->setGuildRank(rank);
		pushBoolean(L, true);
		} else {
		lua_pushnil(L);
	}

	return 1;
}

int luaPlayerIsGuildLeader(lua_State* L)
{
	// player:isGuildLeader()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && player->getGuild()) {
		pushBoolean(L, player->getGuildRank()->level == GUILDLEVEL_LEADER);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsGuildVice(lua_State* L)
{
	// player:isGuildVice()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && player->getGuild()) {
		pushBoolean(L, player->getGuildRank()->level == GUILDLEVEL_VICE);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsGuildMember(lua_State* L)
{
	// player:isGuildMember()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && player->getGuild()) {
		pushBoolean(L, player->getGuildRank()->level == GUILDLEVEL_MEMBER);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetGuildNick(lua_State* L)
{
	// player:getGuildNick()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushString(L, player->getGuildNick());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetGuildNick(lua_State* L)
{
	// player:setGuildNick(nick)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& nick = getString(L, 2);
		player->setGuildNick(nick);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetGroup(lua_State* L)
{
	// player:getGroup()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushUserdata<Group>(L, player->getGroup());
		setMetatable(L, -1, "Group");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetGroup(lua_State* L)
{
	// player:setGroup(group)
	Group* group = getUserdata<Group>(L, 2);
	if (!group) {
		pushBoolean(L, false);
		return 1;
	}

	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		auto sharedGroup = g_game.groups.getSharedGroup(group->id);
		player->setGroup(sharedGroup);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetStamina(lua_State* L)
{
	// player:getStamina()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getStaminaMinutes());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetStamina(lua_State* L)
{
	// player:setStamina(stamina)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint16_t stamina = getInteger<uint16_t>(L, 2);
		player->setStaminaMinutes(stamina);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSoul(lua_State* L)
{
	// player:getSoul()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSoul());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddSoul(lua_State* L)
{
	// player:addSoul(soulChange)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		int32_t soulChange = getInteger<int32_t>(L, 2);
		player->changeSoul(soulChange);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetHarmony(lua_State* L)
{
	// player:getHarmony()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getHarmony());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetHarmony(lua_State* L)
{
	// player:setHarmony(value)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint8_t value = getNumber<uint8_t>(L, 2, 0);
		player->setHarmony(value);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddHarmony(lua_State* L)
{
	// player:addHarmony(value)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint8_t value = getNumber<uint8_t>(L, 2, 0);
		player->addHarmony(value);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveHarmony(lua_State* L)
{
	// player:removeHarmony(value)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint8_t value = getNumber<uint8_t>(L, 2, 0);
		player->removeHarmony(value);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsSerene(lua_State* L)
{
	// player:isSerene()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isSerene());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetSerene(lua_State* L)
{
	// player:setSerene(serene)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setSerene(getBoolean(L, 2, true));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSereneCooldown(lua_State* L)
{
	// player:getSereneCooldown()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getSereneCooldown());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetSereneCooldown(lua_State* L)
{
	// player:setSereneCooldown(addTime)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint64_t addTime = getNumber<uint64_t>(L, 2, 0);
		player->setSereneCooldown(addTime);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetVirtue(lua_State* L)
{
	// player:getVirtue()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, static_cast<int>(player->getVirtue()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetVirtue(lua_State* L)
{
	// player:setVirtue(virtue)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint8_t virtue = getNumber<uint8_t>(L, 2, 0);
		player->setVirtue(static_cast<VirtueMonk_t>(virtue));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetStance(lua_State* L)
{
	// player:getStance()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, static_cast<int>(player->getStance()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetStance(lua_State* L)
{
	// player:setStance(stance)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const auto stance = static_cast<Stance_t>(getNumber<uint8_t>(L, 2, 0));
		const bool result = player->setStance(stance);
		if (result) {
			player->persistStances();
		}
		pushBoolean(L, result);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetElementalStance(lua_State* L)
{
	// player:getElementalStance()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, static_cast<int>(player->getElementalStance()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetElementalStance(lua_State* L)
{
	// player:setElementalStance(stance)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const auto stance = static_cast<Stance_t>(getNumber<uint8_t>(L, 2, 0));
		const bool result = player->setElementalStance(stance);
		if (result) {
			player->persistStances();
		}
		pushBoolean(L, result);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSpellAimPosition(lua_State* L)
{
	// player:getSpellAimPosition()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && player->hasSpellAimPosition()) {
		pushPosition(L, player->getSpellAimPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerClearSpellCooldowns(lua_State* L)
{
	// player:clearSpellCooldowns()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->clearCooldowns();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetMaxSoul(lua_State* L)
{
	// player:getMaxSoul()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		if (auto vocation = player->getVocation()) {
			lua_pushinteger(L, vocation->getSoulMax());
		} else {
			pushBoolean(L, false);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetBankBalance(lua_State* L)
{
	// player:getBankBalance()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBankBalance());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetBankBalance(lua_State* L)
{
	// player:setBankBalance(bankBalance)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t balance = getInteger<int64_t>(L, 2);
	if (balance < 0) {
		reportErrorFunc(L, "Invalid bank balance value.");
		lua_pushnil(L);
		return 1;
	}

	player->setBankBalance(balance);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetPreyWildcards(lua_State* L)
{
	// player:getPreyWildcards()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getPreyWildcards());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetPreyWildcards(lua_State* L)
{
	// player:setPreyWildcards(value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setPreyWildcards(getInteger<uint64_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

// Task Hunting Points
int luaPlayerGetTaskHuntingPoints(lua_State* L)
{
	// player:getTaskHuntingPoints()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getTaskHuntingPoints());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTaskHuntingPoints(lua_State* L)
{
	// player:setTaskHuntingPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Task hunting points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->setTaskHuntingPoints(static_cast<uint64_t>(points));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddTaskHuntingPoints(lua_State* L)
{
	// player:addTaskHuntingPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Task hunting points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->addTaskHuntingPoints(static_cast<uint64_t>(points));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerRemoveTaskHuntingPoints(lua_State* L)
{
	// player:removeTaskHuntingPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Task hunting points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	pushBoolean(L, player->removeTaskHuntingPoints(static_cast<uint64_t>(points)));
	return 1;
}

// Bounty Task Points
int luaPlayerGetBountyPoints(lua_State* L)
{
	// player:getBountyPoints()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getBountyPoints());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetBountyPoints(lua_State* L)
{
	// player:setBountyPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t bountyPoints = getInteger<int64_t>(L, 2);
	if (bountyPoints < 0) {
		reportErrorFunc(L, "Bounty points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->setBountyPoints(static_cast<uint64_t>(bountyPoints));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddBountyPoints(lua_State* L)
{
	// player:addBountyPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Bounty points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->addBountyPoints(static_cast<uint64_t>(points));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerRemoveBountyPoints(lua_State* L)
{
	// player:removeBountyPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Bounty points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	pushBoolean(L, player->removeBountyPoints(static_cast<uint64_t>(points)));
	return 1;
}

// Soulseals Points
int luaPlayerGetSoulsealsPoints(lua_State* L)
{
	// player:getSoulsealsPoints()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getSoulsealsPoints());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetSoulsealsPoints(lua_State* L)
{
	// player:setSoulsealsPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t soulsealsPoints = getInteger<int64_t>(L, 2);
	if (soulsealsPoints < 0) {
		reportErrorFunc(L, "Soulseals points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->setSoulsealsPoints(static_cast<uint64_t>(soulsealsPoints));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddSoulsealsPoints(lua_State* L)
{
	// player:addSoulsealsPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Soulseals points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	player->addSoulsealsPoints(static_cast<uint64_t>(points));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerRemoveSoulsealsPoints(lua_State* L)
{
	// player:removeSoulsealsPoints(points)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t points = getInteger<int64_t>(L, 2);
	if (points < 0) {
		reportErrorFunc(L, "Soulseals points value must be non-negative.");
		lua_pushnil(L);
		return 1;
	}
	pushBoolean(L, player->removeSoulsealsPoints(static_cast<uint64_t>(points)));
	return 1;
}

// Weekly Expansion
int luaPlayerHasWeeklyExpansion(lua_State* L)
{
	// player:hasWeeklyExpansion()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->hasWeeklyExpansion());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetWeeklyExpansion(lua_State* L)
{
	// player:setWeeklyExpansion(has)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setWeeklyExpansion(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddItem(lua_State* L)
{
	// player:addItem(itemId[, count = 1[, canDropOnMap = true[, subType = 1[, slot = CONST_SLOT_WHEREEVER]]]])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		pushBoolean(L, false);
		return 1;
	}

	ItemId itemId;
	if (isInteger(L, 2)) {
		itemId = getInteger<ItemId>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	int32_t count = getInteger<int32_t>(L, 3, 1);
	int32_t subType = getInteger<int32_t>(L, 5, 1);

	const ItemType& it = Item::items[itemId];

	int32_t itemCount = 1;
	int parameters = lua_gettop(L);
	if (parameters >= 5) {
		itemCount = std::max<int32_t>(1, count);
	} else if (it.hasSubType()) {
		if (it.stackable) {
			itemCount = std::ceil(count / static_cast<float>(it.stackSize));
		}

		subType = count;
	} else {
		itemCount = std::max<int32_t>(1, count);
	}

	bool hasTable = itemCount > 1;
	if (hasTable) {
		lua_newtable(L);
	} else if (itemCount == 0) {
		lua_pushnil(L);
		return 1;
	}

	bool canDropOnMap = getBoolean(L, 4, true);
	slots_t slot = getInteger<slots_t>(L, 6, CONST_SLOT_WHEREEVER);
	for (int32_t i = 1; i <= itemCount; ++i) {
		int32_t stackCount = subType;
		if (it.stackable) {
			stackCount = std::min<int32_t>(stackCount, it.stackSize);
			subType -= stackCount;
		}

		auto itemPtr = Item::CreateItem(itemId, static_cast<uint16_t>(stackCount));
		if (!itemPtr) {
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		ReturnValue ret = g_game.internalPlayerAddItem(player, itemPtr.get(), canDropOnMap, slot);
		if (ret != RETURNVALUE_NOERROR) {
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		Item* item = itemPtr.get();
		if (hasTable) {
			lua_pushinteger(L, i);
			pushItem(L, item);
			lua_settable(L, -3);
		} else {
			pushItem(L, item);
		}
	}
	return 1;
}

int luaPlayerAddItemEx(lua_State* L)
{
	// player:addItemEx(item[, canDropOnMap = false[, index = INDEX_WHEREEVER[, flags = 0]]])
	// player:addItemEx(item[, canDropOnMap = true[, slot = CONST_SLOT_WHEREEVER]])
	Item* item = getItemUserdata<Item>(L, 2);
	if (!item) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::ITEM_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (item->getParent() != VirtualCylinder::virtualCylinder) {
		reportErrorFunc(L, "Item already has a parent");
		pushBoolean(L, false);
		return 1;
	}

	bool canDropOnMap = getBoolean(L, 3, false);
	ReturnValue returnValue;
	if (canDropOnMap) {
		slots_t slot = getInteger<slots_t>(L, 4, CONST_SLOT_WHEREEVER);
		returnValue = g_game.internalPlayerAddItem(player, item, true, slot);
	} else {
		int32_t index = getInteger<int32_t>(L, 4, INDEX_WHEREEVER);
		uint32_t flags = getInteger<uint32_t>(L, 5, 0);
		if (index == INDEX_WHEREEVER && flags == 0) {
			returnValue = g_game.internalPlayerAddItem(player, item, false, CONST_SLOT_WHEREEVER);
		} else {
			returnValue = g_game.internalAddItem(player, item, index, flags);
		}
	}

	if (returnValue == RETURNVALUE_NOERROR) {
		ScriptEnvironment::removeTempItem(item);
	}
	lua_pushinteger(L, returnValue);
	return 1;
}

int luaPlayerAddItemExact(lua_State* L)
{
	// player:addItemExact(itemId, count[, subType = -1])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		pushBoolean(L, false);
		lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
		return 2;
	}

	ItemId itemId;
	if (isInteger(L, 2)) {
		itemId = getInteger<ItemId>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			pushBoolean(L, false);
			lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
			return 2;
		}
	}

	const int64_t rawCount = getInteger<int64_t>(L, 3, 0);
	if (rawCount <= 0 || rawCount > std::numeric_limits<uint32_t>::max()) {
		pushBoolean(L, false);
		lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
		return 2;
	}

	const int32_t subType = getInteger<int32_t>(L, 4, -1);
	const ReturnValue ret =
	    g_game.internalPlayerAddItemsExact(player, itemId, static_cast<uint32_t>(rawCount), subType);
	pushBoolean(L, ret == RETURNVALUE_NOERROR);
	lua_pushinteger(L, ret);
	return 2;
}

int luaPlayerExchangeItemsExact(lua_State* L)
{
	// player:exchangeItemsExact(removeItemId, removeCount, addItemId, addCount[, removeSubType = -1[, addSubType = -1]])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		pushBoolean(L, false);
		lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
		return 2;
	}

	const ItemId removeItemId = getInteger<ItemId>(L, 2, 0);
	const int64_t rawRemoveCount = getInteger<int64_t>(L, 3, 0);
	const ItemId addItemId = getInteger<ItemId>(L, 4, 0);
	const int64_t rawAddCount = getInteger<int64_t>(L, 5, 0);
	if (removeItemId == 0 || addItemId == 0 || rawRemoveCount <= 0 || rawAddCount <= 0 ||
	    rawRemoveCount > std::numeric_limits<uint32_t>::max() ||
	    rawAddCount > std::numeric_limits<uint32_t>::max()) {
		pushBoolean(L, false);
		lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
		return 2;
	}

	const int32_t removeSubType = getInteger<int32_t>(L, 6, -1);
	const int32_t addSubType = getInteger<int32_t>(L, 7, -1);
	const ReturnValue ret = g_game.internalPlayerExchangeItemsExact(
	    player, removeItemId, static_cast<uint32_t>(rawRemoveCount), addItemId,
	    static_cast<uint32_t>(rawAddCount), removeSubType, addSubType);
	pushBoolean(L, ret == RETURNVALUE_NOERROR);
	lua_pushinteger(L, ret);
	return 2;
}

int luaPlayerIsPersistenceQuarantined(lua_State* L)
{
	// player:isPersistenceQuarantined()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		pushBoolean(L, true);
		return 1;
	}
	pushBoolean(L, player->isPersistenceQuarantined() || g_saveManager.hasFailedRecovery(player->getGUID()));
	return 1;
}

int luaPlayerQuarantinePersistence(lua_State* L)
{
	// player:quarantinePersistence(stage[, commitUnknown = false])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		pushBoolean(L, false);
		return 1;
	}
	std::string stage = isString(L, 2) ? getString(L, 2) : "lua-rollback-failed";
	if (stage.empty()) {
		stage = "lua-rollback-failed";
	}
	const bool commitUnknown = getBoolean(L, 3, false);
	if (player->getGUID() != 0) {
		g_saveManager.quarantinePlayer(player->getGUID(), stage, commitUnknown);
	}
	if (!player->isPersistenceQuarantined()) {
		player->disconnectForPersistenceFailure();
	}
	pushBoolean(L, true);
	return 1;
}

int luaPlayerConsumeLunarAscensionOrbForProficiency(lua_State* L)
{
	// player:consumeLunarAscensionOrbForProficiency(itemId, experience, perks, modifiers)
	Player* player = getUserdata<Player>(L, 1);
	if (!player || player->getGUID() == 0) {
		pushBoolean(L, false);
		lua_pushnil(L);
		pushString(L, "invalid_player");
		return 3;
	}

	if (player->isPersistenceQuarantined() || g_saveManager.hasFailedRecovery(player->getGUID())) {
		pushBoolean(L, false);
		lua_pushnil(L);
		pushString(L, "quarantined");
		return 3;
	}

	const ItemId itemId = getInteger<ItemId>(L, 2, 0);
	const uint32_t experience = getInteger<uint32_t>(L, 3, 0);
	const std::string perks = getString(L, 4);
	const std::string modifiers = getString(L, 5);

	const auto result = IOLoginData::consumeLunarAscensionOrbForProficiency(
	    player->getGUID(), itemId, experience, perks, modifiers);

	switch (result.status) {
		case IOLoginData::LunarOrbConsumeStatus::Committed:
			player->loadStorageValue(STORAGE_LUNAR_ASCENSION_ORBS, result.balance);
			pushBoolean(L, true);
			lua_pushinteger(L, result.balance);
			pushString(L, "ok");
			return 3;
		case IOLoginData::LunarOrbConsumeStatus::InsufficientOrbs:
			player->loadStorageValue(STORAGE_LUNAR_ASCENSION_ORBS, result.balance);
			pushBoolean(L, false);
			lua_pushinteger(L, result.balance);
			pushString(L, "insufficient_orbs");
			return 3;
		case IOLoginData::LunarOrbConsumeStatus::Indeterminate:
			g_saveManager.quarantinePlayer(player->getGUID(), "proficiency-lunar-orb-commit", true);
			pushBoolean(L, false);
			lua_pushnil(L);
			pushString(L, "indeterminate");
			return 3;
		case IOLoginData::LunarOrbConsumeStatus::DatabaseError:
		default:
			pushBoolean(L, false);
			lua_pushnil(L);
			pushString(L, "db_error");
			return 3;
	}
}

int luaPlayerRemoveItem(lua_State* L)
{
	// player:removeItem(itemId, count[, subType = -1[, ignoreEquipped = false]])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	ItemId itemId;
	if (isInteger(L, 2)) {
		itemId = getInteger<ItemId>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	uint32_t count = getInteger<uint32_t>(L, 3);
	int32_t subType = getInteger<int32_t>(L, 4, -1);
	bool ignoreEquipped = getBoolean(L, 5, false);
	pushBoolean(L, player->removeItemOfType(itemId, count, subType, ignoreEquipped));
	return 1;
}

int luaPlayerGetMoney(lua_State* L)
{
	// player:getMoney()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getMoney());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddMoney(lua_State* L)
{
	// player:addMoney(money)
	uint64_t money = getInteger<uint64_t>(L, 2);
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		g_game.addMoney(player, money);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveMoney(lua_State* L)
{
	// player:removeMoney(money)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint64_t money = getInteger<uint64_t>(L, 2);
		pushBoolean(L, g_game.removeMoney(player, money));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerTransferBankToOffline(lua_State* L)
{
	// player:transferBankToOffline(targetGuid, amount) -- atomic: sender debit + offline target credit
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}
	const auto targetGuid = getInteger<uint32_t>(L, 2);
	const auto amount = getInteger<uint64_t>(L, 3);
	const uint64_t balance = player->getBankBalance();
	if (amount == 0 || targetGuid == 0 || targetGuid == player->getGUID() || balance < amount ||
	    g_game.getPlayerByGUID(targetGuid) || g_saveManager.isPlayerPersistenceBusy(targetGuid) ||
	    !g_saveManager.canSavePlayersSync({player})) {
		pushBoolean(L, false);
		return 1;
	}

	Database& db = Database::getInstance();
	player->setBankBalance(balance - amount);
	const auto result = g_saveManager.savePlayersAtomic({player}, [&] {
		return db.executeQuery(fmt::format("UPDATE `players` SET `balance` = `balance` + {} WHERE `id` = {}", amount, targetGuid)) &&
		       db.getAffectedRows() == 1;
	});
	if (result == SaveManager::AtomicSaveResult::Failed) {
		player->setBankBalance(balance);
	}
	// Indeterminate: the commit may have happened, never refund
	pushBoolean(L, result == SaveManager::AtomicSaveResult::Committed);
	return 1;
}

int luaPlayerShowTextDialog(lua_State* L)
{
	// player:showTextDialog(id or name or userdata[, text[, canWrite[, length]]])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	bool canWrite = getBoolean(L, 4, false);
	int32_t length = getInteger<int32_t>(L, 5, -1);
	std::string text;

	int parameters = lua_gettop(L);
	if (parameters >= 3) {
		text = getString(L, 3);
	}

	std::shared_ptr<Item> itemHolder;
	Item* item;
	if (isInteger(L, 2)) {
		itemHolder = Item::CreateItem(getInteger<ItemId>(L, 2));
		item = itemHolder.get();
	} else if (isString(L, 2)) {
		itemHolder = Item::CreateItem(Item::items.getItemIdByName(getString(L, 2)));
		item = itemHolder.get();
	} else if (isUserdata(L, 2)) {
		if (getUserdataType(L, 2) != LuaData_Item) {
			pushBoolean(L, false);
			return 1;
		}

		item = getItemUserdata<Item>(L, 2);
	} else {
		item = nullptr;
	}

	if (!item) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::ITEM_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	if (length < 0) {
		length = Item::items[item->getID()].maxTextLen;
	}

	if (!text.empty()) {
		item->setText(text);
		length = std::max<int32_t>(text.size(), length);
	}

	auto itemRef = item->weak_from_this().lock();
	if (!itemRef) {
		lua_pushnil(L);
		return 1;
	}
	item->setParent(player);
	player->setWriteItem(std::move(itemRef), static_cast<uint16_t>(length));
	player->sendTextWindow(item, static_cast<uint16_t>(length), canWrite);
	lua_pushinteger(L, player->getWindowTextId());
	return 1;
}

int luaPlayerSendTextMessage(lua_State* L)
{
	// player:sendTextMessage(type, text[, position, primaryValue = 0, primaryColor = TEXTCOLOR_NONE[, secondaryValue =
	// 0, secondaryColor = TEXTCOLOR_NONE]]) player:sendTextMessage(type, text, channelId)

	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int parameters = lua_gettop(L);

	TextMessage message(getInteger<MessageClasses>(L, 2), getString(L, 3));
	if (parameters == 4) {
		uint16_t channelId = getInteger<uint16_t>(L, 4);
		ChatChannel* channel = g_chat->getChannel(*player, channelId);
		if (!channel || !channel->hasUser(*player)) {
			pushBoolean(L, false);
			return 1;
		}
		message.channelId = channelId;
	} else {
		if (parameters >= 6) {
			message.position = getPosition(L, 4);
			message.primary.value = getInteger<int32_t>(L, 5);
			message.primary.color = getInteger<TextColor_t>(L, 6);
		}

		if (parameters >= 8) {
			message.secondary.value = getInteger<int32_t>(L, 7);
			message.secondary.color = getInteger<TextColor_t>(L, 8);
		}
	}

	player->sendTextMessage(message);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendBannerType(lua_State* L)
{
	// player:sendBannerType(bannerType)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendBannerType(getInteger<Banner_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendBestiaryBanner(lua_State* L)
{
	// player:sendBestiaryBanner(raceId, progressLevel, name, outfit[, isBoss])
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const Outfit_t outfit = getOutfit(L, 5);
	BestiaryCreatureInfo info;
	info.raceId = getInteger<uint16_t>(L, 2);
	info.name = getString(L, 4);
	info.lookType = outfit.lookType;
	info.lookTypeEx = outfit.lookTypeEx;
	info.lookHead = outfit.lookHead;
	info.lookBody = outfit.lookBody;
	info.lookLegs = outfit.lookLegs;
	info.lookFeet = outfit.lookFeet;
	info.lookAddons = outfit.lookAddons;
	player->sendScreenshotAndBannerProgressRace(info, getInteger<uint8_t>(L, 3), getBoolean(L, 6, false));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendStats(lua_State* L)
{
	// player:sendStats()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendStats();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendSkills(lua_State* L)
{
	// player:sendSkills()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendSkills();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendItemValues(lua_State* L)
{
	// player:sendItemValues()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendItemValues();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendChannelMessage(lua_State* L)
{
	// player:sendChannelMessage(author, text, type, channelId)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t channelId = getInteger<uint16_t>(L, 5);
	SpeakClasses type = getInteger<SpeakClasses>(L, 4);
	const std::string& text = getString(L, 3);
	const std::string& author = getString(L, 2);
	player->sendChannelMessage(author, text, type, channelId);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSendPrivateMessage(lua_State* L)
{
	// player:sendPrivateMessage(speaker, text[, type])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const Player* speaker = getUserdata<const Player>(L, 2);
	const std::string& text = getString(L, 3);
	SpeakClasses type = getInteger<SpeakClasses>(L, 4, TALKTYPE_PRIVATE);
	player->sendPrivateMessage(speaker, type, text);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerChannelSay(lua_State* L)
{
	// player:channelSay(speaker, type, text, channelId)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Creature* speaker = getCreature(L, 2);
	SpeakClasses type = getInteger<SpeakClasses>(L, 3);
	const std::string& text = getString(L, 4);
	uint16_t channelId = getInteger<uint16_t>(L, 5);
	player->sendToChannel(speaker, type, text, channelId);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerOpenChannel(lua_State* L)
{
	// player:openChannel(channelId)
	uint16_t channelId = getInteger<uint16_t>(L, 2);
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		g_game.playerOpenChannel(player->getID(), channelId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerCloseChannel(lua_State* L)
{
	// player:closeChannel(channelId)
	uint16_t channelId = getNumber<uint16_t>(L, 2);
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		g_game.playerCloseChannel(player->getID(), channelId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetSlotItem(lua_State* L)
{
	// player:getSlotItem(slot)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t slot = getInteger<uint32_t>(L, 2);
	Thing* thing = player->getThing(slot);
	if (!thing) {
		lua_pushnil(L);
		return 1;
	}

	Item* item = thing->getItem();
	if (item) {
		pushItem(L, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetWeaponProficiencyId(lua_State* L)
{
	// player:getWeaponProficiencyId()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const Item* weapon = player->getWeapon(true);
	lua_pushinteger(L, weapon ? weapon->getID() : 0);
	return 1;
}

int luaPlayerClearProficiencySpellAugments(lua_State* L)
{
	// player:clearProficiencySpellAugments()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->clearProficiencySpellAugments();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddProficiencySpellAugment(lua_State* L)
{
	// player:addProficiencySpellAugment(weaponId, spellId, augmentType, value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addProficiencySpellAugment(getInteger<ItemId>(L, 2), getInteger<uint16_t>(L, 3),
	                                  static_cast<Augment_t>(getInteger<uint8_t>(L, 4)),
	                                  getNumber<double>(L, 5));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerClearWheelSpellAugments(lua_State* L)
{
	// player:clearWheelSpellAugments()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->clearWheelSpellAugments();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddWheelSpellAugment(lua_State* L)
{
	// player:addWheelSpellAugment(spellName, augmentType, value)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->addWheelSpellAugment(getString(L, 2), static_cast<Augment_t>(getInteger<uint8_t>(L, 3)),
	                             getNumber<double>(L, 4));
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetWheelSpellAdditionalArea(lua_State* L)
{
	// player:getWheelSpellAdditionalArea(spellName)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->getWheelSpellAdditionalArea(getString(L, 2)));
	return 1;
}

int luaPlayerGetWheelSpellAdditionalTarget(lua_State* L)
{
	// player:getWheelSpellAdditionalTarget(spellName)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getWheelSpellAdditionalTarget(getString(L, 2)));
	return 1;
}

int luaPlayerGetWheelSpellAdditionalDuration(lua_State* L)
{
	// player:getWheelSpellAdditionalDuration(spellName)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getWheelSpellAdditionalDuration(getString(L, 2)));
	return 1;
}

int luaPlayerResetWeaponProficiencyStats(lua_State* L)
{
	// player:resetWeaponProficiencyStats()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->weaponProficiency().resetStats();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerApplyWeaponProficiencyPerk(lua_State* L)
{
	// player:applyWeaponProficiencyPerk(perkType, value[, spellId, augmentType, skillId, element, range,
	//                                    bestiaryId, missileId, missileMultiplier, missileProbability])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t perkType = getInteger<uint8_t>(L, 2);
	double value = getNumber<double>(L, 3);
	uint16_t spellId = getInteger<uint16_t>(L, 4, 0);
	uint8_t augmentType = getInteger<uint8_t>(L, 5, 0);
	skills_t skillId = static_cast<skills_t>(getInteger<uint8_t>(L, 6, SKILL_FIST));
	CombatType_t element = static_cast<CombatType_t>(getInteger<uint16_t>(L, 7, COMBAT_NONE));
	uint8_t range = getInteger<uint8_t>(L, 8, 0);
	uint16_t bestiaryId = getInteger<uint16_t>(L, 9, 0);
	uint16_t missileId = getInteger<uint16_t>(L, 10, 0);
	double missileMultiplier = getNumber<double>(L, 11, 0);
	double missileProbability = getNumber<double>(L, 12, 0);

	player->weaponProficiency().applyPerk(perkType, value, spellId, augmentType, skillId, element, range,
	                                      bestiaryId, missileId, missileMultiplier, missileProbability);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAddMinorCharmEchoes(lua_State* L)
{
	// player:addMinorCharmEchoes(amount)
	if (!BestiaryCharmSystem::isEnabled()) {
		pushBoolean(L, false);
		return 1;
	}

	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t amount = getInteger<uint32_t>(L, 2);
	pushBoolean(L, g_bestiaryCharmSystem.addMinorCharmEchoes(player->getGUID(), amount));
	return 1;
}

int luaPlayerInviteToTeam(lua_State* L)
{
	const auto player = getPlayer(L, 1);
	const auto target = getPlayer(L, 2);
	pushBoolean(L, player && target && g_game.playerInviteToParty(player->getID(), target->getID(), true));
	return 1;
}

int luaPlayerGetParty(lua_State* L)
{
	// player:getParty()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Party* party = player->getParty();
	if (party) {
		pushUserdata<Party>(L, party);
		setMetatable(L, -1, "Party");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddOutfit(lua_State* L)
{
	// player:addOutfit(lookType)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->addOutfit(getInteger<uint16_t>(L, 2), 0);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddOutfitAddon(lua_State* L)
{
	// player:addOutfitAddon(lookType, addon)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint16_t lookType = getInteger<uint16_t>(L, 2);
		uint8_t addon = getInteger<uint8_t>(L, 3);
		player->addOutfit(lookType, addon);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveOutfit(lua_State* L)
{
	// player:removeOutfit(lookType)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint16_t lookType = getInteger<uint16_t>(L, 2);
		pushBoolean(L, player->removeOutfit(lookType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveOutfitAddon(lua_State* L)
{
	// player:removeOutfitAddon(lookType, addon)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint16_t lookType = getInteger<uint16_t>(L, 2);
		uint8_t addon = getInteger<uint8_t>(L, 3);
		pushBoolean(L, player->removeOutfitAddon(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerHasOutfit(lua_State* L)
{
	// player:hasOutfit(lookType[, addon = 0])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint16_t lookType = getInteger<uint16_t>(L, 2);
		uint8_t addon = getInteger<uint8_t>(L, 3, 0);
		pushBoolean(L, player->hasOutfit(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerCanWearOutfit(lua_State* L)
{
	// player:canWearOutfit(lookType[, addon = 0])
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		uint16_t lookType = getInteger<uint16_t>(L, 2);
		uint8_t addon = getInteger<uint8_t>(L, 3, 0);
		pushBoolean(L, player->canWear(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSendOutfitWindow(lua_State* L)
{
	// player:sendOutfitWindow()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->sendOutfitWindow();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddMount(lua_State* L)
{
	// player:addMount(mountId or mountName)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t mountId;
	if (isInteger(L, 2)) {
		mountId = getInteger<uint16_t>(L, 2);
	} else {
		Mount* mount = g_game.mounts.getMountByName(getStringView(L, 2));
		if (!mount) {
			lua_pushnil(L);
			return 1;
		}
		mountId = mount->id;
	}

	pushBoolean(L, player->tameMount(mountId));
	return 1;
}

int luaPlayerRemoveMount(lua_State* L)
{
	// player:removeMount(mountId or mountName)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t mountId;
	if (isInteger(L, 2)) {
		mountId = getInteger<uint16_t>(L, 2);
	} else {
		Mount* mount = g_game.mounts.getMountByName(getStringView(L, 2));
		if (!mount) {
			lua_pushnil(L);
			return 1;
		}
		mountId = mount->id;
	}

	pushBoolean(L, player->untameMount(mountId));
	return 1;
}

int luaPlayerHasMount(lua_State* L)
{
	// player:hasMount(mountId or mountName)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Mount* mount = nullptr;
	if (isInteger(L, 2)) {
		mount = g_game.mounts.getMountByID(getInteger<uint16_t>(L, 2));
	} else {
		mount = g_game.mounts.getMountByName(getStringView(L, 2));
	}

	if (mount) {
		pushBoolean(L, player->hasMount(mount));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerOwnsMount(lua_State* L)
{
	// player:ownsMount(mountId or mountName)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Mount* mount = nullptr;
	if (isInteger(L, 2)) {
		mount = g_game.mounts.getMountByID(getInteger<uint16_t>(L, 2));
	} else {
		mount = g_game.mounts.getMountByName(getStringView(L, 2));
	}

	if (mount) {
		pushBoolean(L, player->ownsMount(mount));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerToggleMount(lua_State* L)
{
	// player:toggleMount(mount)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	bool mount = getBoolean(L, 2);
	pushBoolean(L, player->toggleMount(mount));
	return 1;
}

int luaPlayerGetPremiumEndsAt(lua_State* L)
{
	// player:getPremiumEndsAt()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getPremiumEndsAt());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetPremiumEndsAt(lua_State* L)
{
	// player:setPremiumEndsAt(timestamp)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	time_t timestamp = getInteger<time_t>(L, 2);

	player->setPremiumTime(timestamp);
	IOLoginData::updatePremiumTime(player->getAccount(), timestamp);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerHasBlessing(lua_State* L)
{
	// player:hasBlessing(blessing)
	auto blessing = getBlessingId(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && blessing) {
		pushBoolean(L, player->hasBlessing(blessing.value()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddBlessing(lua_State* L)
{
	// player:addBlessing(blessing[, count])
	auto blessing = getBlessingId(L, 2);
	Player* player = getUserdata<Player>(L, 1);
	if (!player || !blessing) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t count = getInteger<uint8_t>(L, 3, 1);
	player->addBlessing(blessing.value(), count);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerRemoveBlessing(lua_State* L)
{
	// player:removeBlessing(blessing[, count])
	auto blessing = getBlessingId(L, 2);
	Player* player = getUserdata<Player>(L, 1);
	if (!player || !blessing) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t count = getInteger<uint8_t>(L, 3, 1);
	player->removeBlessing(blessing.value(), count);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetBlessingCount(lua_State* L)
{
	// player:getBlessingCount(blessing)
	auto blessing = getBlessingId(L, 2);
	const Player* player = getUserdata<const Player>(L, 1);
	if (player && blessing) {
		lua_pushinteger(L, player->getBlessingCount(blessing.value()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSendBlessStatus(lua_State* L)
{
	// player:sendBlessStatus()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->sendBlessStatus();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerCanLearnSpell(lua_State* L)
{
	// player:canLearnSpell(spellName)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const std::string& spellName = getString(L, 2);
	InstantSpell* spell = g_spells->getInstantSpellByName(spellName);
	if (!spell) {
		reportErrorFunc(L, "Spell \"" + spellName + "\" not found");
		pushBoolean(L, false);
		return 1;
	}

	if (player->hasFlag(PlayerFlag_IgnoreSpellCheck)) {
		pushBoolean(L, true);
		return 1;
	}

	if (luaPlayerIsDisabledMonkVocation(player) ||
	    (!ConfigManager::getBoolean(ConfigManager::FAMILIAR_SYSTEM_ENABLED) && luaPlayerIsFamiliarSpell(spell->getName()))) {
		pushBoolean(L, false);
	} else if (player->getLevel() < spell->getLevel()) {
		pushBoolean(L, false);
	} else if (player->getMagicLevel() < spell->getMagicLevel()) {
		pushBoolean(L, false);
	} else if (!spell->hasVocationSpellMap(player->getVocationId())) {
		pushBoolean(L, false);
	} else {
		pushBoolean(L, true);
	}
	return 1;
}

int luaPlayerLearnSpell(lua_State* L)
{
	// player:learnSpell(spellName)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& spellName = getString(L, 2);
		player->learnInstantSpell(spellName);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerForgetSpell(lua_State* L)
{
	// player:forgetSpell(spellName)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& spellName = getString(L, 2);
		player->forgetInstantSpell(spellName);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerHasLearnedSpell(lua_State* L)
{
	// player:hasLearnedSpell(spellName)
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		const std::string& spellName = getString(L, 2);
		pushBoolean(L, player->hasLearnedInstantSpell(spellName));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSendTutorial(lua_State* L)
{
	// player:sendTutorial(tutorialId)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint8_t tutorialId = getInteger<uint8_t>(L, 2);
		player->sendTutorial(tutorialId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddMapMark(lua_State* L)
{
	// player:addMapMark(position, type, description)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const Position& position = getPosition(L, 2);
		uint8_t type = getInteger<uint8_t>(L, 3);
		const std::string& description = getString(L, 4);
		player->sendAddMarker(position, type, description);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSave(lua_State* L)
{
	// player:save()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setLoginPosition(player->getPosition());
		// true: committed, or durably queued in the WAL (will be applied; do NOT roll back).
		// false: real failure (nothing durable / player quarantined).
		const auto result = g_saveManager.savePlayerSyncResult(player);
		pushBoolean(L, result != SaveManager::SyncSaveResult::Failed);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSaveDailyReward(lua_State* L)
{
	// player:saveDailyReward()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		pushBoolean(L, player->saveDailyReward());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSaveAsync(lua_State* L)
{
	// player:saveAsync()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setLoginPosition(player->getPosition());
		pushBoolean(L, g_saveManager.savePlayer(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerDrainAsyncSave(lua_State* L)
{
	// player:drainAsyncSave(callback)
	// Non-blocking: invoca callback(true) quando o flush chain para este player completar,
	// ou callback(false) em caso de timeout.
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) < 2 || !lua_isfunction(L, 2)) {
		lua_pushnil(L);
		lua_pushstring(L, "callback function expected as second argument");
		return 2;
	}

	lua_pushvalue(L, 2);
	const int32_t cbRef = luaL_ref(L, LUA_REGISTRYINDEX);
	const uint32_t guid = player->getGUID();

	// Releases the registry ref even if the dispatcher drops the task unrun (stopped).
	// Sole owner of the registry ref: non-copyable so no temporary can release it early.
	struct CallbackRef
	{
		explicit CallbackRef(int32_t r) : ref(r) {}
		CallbackRef(const CallbackRef&) = delete;
		CallbackRef& operator=(const CallbackRef&) = delete;
		int32_t ref;
		~CallbackRef()
		{
			if (ref != LUA_NOREF && g_dispatcher.isDispatcherThread()) {
				if (lua_State* luaState = g_luaEnvironment.getLuaState()) {
					luaL_unref(luaState, LUA_REGISTRYINDEX, ref);
				}
			}
		}
	};
	auto holder = std::make_shared<CallbackRef>(cbRef);

	g_saveManager.drainPlayerFlushAsync(guid,
		[holder](bool success) {
			g_dispatcher.addTask([holder, success]() {
				lua_State* luaState = g_luaEnvironment.getLuaState();
				if (!luaState) return;

				lua_rawgeti(luaState, LUA_REGISTRYINDEX, holder->ref);
				lua_pushboolean(luaState, success ? 1 : 0);
				if (lua_pcall(luaState, 1, 0, 0) != LUA_OK) {
					LOG_ERROR(fmt::format("[luaPlayerDrainAsyncSave] callback error: {}",
						lua_tostring(luaState, -1)));
					lua_pop(luaState, 1);
				}
			});
		});

	pushBoolean(L, true);
	return 1;
}

int luaPlayerPopupFYI(lua_State* L)
{
	// player:popupFYI(message)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& message = getString(L, 2);
		player->sendFYIBox(message);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsPzLocked(lua_State* L)
{
	// player:isPzLocked()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isPzLocked());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetClient(lua_State* L)
{
	// player:getClient()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_createtable(L, 0, 2);
		setField(L, "version", player->getProtocolVersion());
		setField(L, "os", player->getOperatingSystem());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetHouse(lua_State* L)
{
	// player:getHouse()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto house = g_game.map.houses.getHouseByPlayerId(player->getGUID());
	if (house) {
		pushSharedPtr(L, house);
		setMetatable(L, -1, "House");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSendHouseWindow(lua_State* L)
{
	// player:sendHouseWindow(house, listId)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	House* house = getSharedUserdata<House>(L, 2);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t listId = getInteger<uint32_t>(L, 3);
	player->sendHouseWindow(house, listId);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetEditHouse(lua_State* L)
{
	// player:setEditHouse(house, listId)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	House* house = getSharedUserdata<House>(L, 2);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t listId = getInteger<uint32_t>(L, 3);
	player->setEditHouse(house, listId);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerSetGhostMode(lua_State* L)
{
	// player:setGhostMode(enabled[, magicEffect = CONST_ME_TELEPORT])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	bool enabled = getBoolean(L, 2);
	if (player->isInGhostMode() == enabled) {
		pushBoolean(L, true);
		return 1;
	}

	MagicEffectClasses magicEffect = getInteger<MagicEffectClasses>(L, 3, CONST_ME_TELEPORT);

	player->switchGhostMode();

	Tile* tile = player->getTile();
	const Position& position = player->getPosition();

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, position, true, true);
	for (const auto& spectator : spectators.players()) {
		Player* tmpPlayer = static_cast<Player*>(spectator.get());
		if (tmpPlayer != player && !tmpPlayer->isAccessPlayer()) {
			if (enabled) {
				tmpPlayer->sendRemoveTileThing(position, tile->getClientIndexOfCreature(tmpPlayer, player));
			} else {
				tmpPlayer->sendCreatureAppear(player, position, magicEffect);
			}
		} else {
			tmpPlayer->sendCreatureChangeVisible(player, !enabled);
		}
	}

	if (player->isInGhostMode()) {
		for (const auto& onlinePlayer : g_game.getPlayers()) {
			if (!onlinePlayer->isAccessPlayer()) {
				onlinePlayer->notifyStatusChange(player, VIPSTATUS_OFFLINE);
			}
		}
		IOLoginData::removeOnlineStatus(player->getGUID());
	} else {
		for (const auto& onlinePlayer : g_game.getPlayers()) {
			if (!onlinePlayer->isAccessPlayer()) {
				onlinePlayer->notifyStatusChange(player, VIPSTATUS_ONLINE);
			}
		}
		IOLoginData::updateOnlineStatus(player->getGUID(), true, player->client->isBroadcasting(), player->client->password(), player->client->description(), player->client->spectatorList().size());
	}
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetContainerId(lua_State* L)
{
	// player:getContainerId(container)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Container* container = getItemUserdata<Container>(L, 2);
	if (container) {
		lua_pushinteger(L, player->getContainerID(container));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetContainerById(lua_State* L)
{
	// player:getContainerById(id)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto container = player->getContainerByIDRef(getInteger<uint8_t>(L, 2));
	if (container) {
		pushSharedPtr(L, std::static_pointer_cast<Item>(container));
		setMetatable(L, -1, "Container");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetContainerIndex(lua_State* L)
{
	// player:getContainerIndex(id)
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getContainerIndex(getInteger<uint8_t>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetInstantSpells(lua_State* L)
{
	// player:getInstantSpells()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	std::vector<const InstantSpell*> spells;
	for (auto& spell : g_spells->getInstantSpells()) {
		if (spell.second.canCast(player)) {
			spells.push_back(&spell.second);
		}
	}

	lua_createtable(L, spells.size(), 0);

	int index = 0;
	for (auto spell : spells) {
		pushInstantSpell(L, *spell);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int luaPlayerCanCast(lua_State* L)
{
	// player:canCast(spell)
	const Player* player = getUserdata<const Player>(L, 1);
	InstantSpell* spell = getUserdata<InstantSpell>(L, 2);
	if (player && spell) {
		pushBoolean(L, spell->canCast(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerHasChaseMode(lua_State* L)
{
	// player:hasChaseMode()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->getChaseMode());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerHasSecureMode(lua_State* L)
{
	// player:hasSecureMode()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->getSecureMode());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetFightMode(lua_State* L)
{
	// player:getFightMode()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getFightMode());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsSecureModeEnabled(lua_State* L)
{
	// player:isSecureModeEnabled()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isSecureModeEnabled());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsChasingEnabled(lua_State* L)
{
	// player:isChasingEnabled()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isChasingEnabled());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetFightMode(lua_State* L)
{
	// player:setFightMode(stance[, chase[, secure]])
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const fightMode_t stance = getNumber<fightMode_t>(L, 2, player->getFightMode());
		const bool chase = getBoolean(L, 3, player->isChasingEnabled());
		const bool secure = getBoolean(L, 4, player->isSecureModeEnabled());
		player->setFightMode(stance, chase, secure);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerStopWalk(lua_State* L)
{
	// player:stopWalk()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->stopWalk();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetAttackSpeed(lua_State* L)
{
	// player:setAttackSpeed(ms)
	Player* player = getUserdata<Player>(L, 1);
	uint32_t ms = getInteger<uint32_t>(L, 2);
	if (player) {
		player->setAttackSpeed(ms);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetWeaponAttackValue(lua_State* L)
{
	// player:getWeaponAttackValue()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const Item* weapon = player->getWeapon(true);
	if (!weapon) {
		lua_pushinteger(L, 0);
		return 1;
	}

	int32_t attack = weapon->getAttack();
	const ItemType& it = Item::items[weapon->getID()];

	if (it.weaponType == WEAPON_DISTANCE && it.ammoType != AMMO_NONE) {
		const Item* ammo = player->getWeapon(false);
		if (ammo && ammo != weapon) {
			attack += ammo->getAttack();
		}
	}

	if (attack <= 0 && it.maxHitChance > 0) {
		attack = it.maxHitChance;
	}

	if (attack <= 0 && g_weapons) {
		const WeaponWand* wand = dynamic_cast<const WeaponWand*>(g_weapons->getWeapon(weapon));
		if (wand) {
			attack = wand->getMaxChange();
		}
	}

	lua_pushinteger(L, std::max<int32_t>(0, attack));
	return 1;
}

int luaPlayerGetAttackSpeed(lua_State* L)
{
	// player:getAttackSpeed()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getAttackSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetIdleTime(lua_State* L)
{
	// player:getIdleTime()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getIdleTime());
	return 1;
}

int luaPlayerResetIdleTime(lua_State* L)
{
	// player:resetIdleTime()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->resetIdleTime();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerOpenContainer(lua_State* L)
{
	// player:openContainer(container)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Container* container = getItemUserdata<Container>(L, 2);
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	int8_t containerId = player->getContainerID(container);
	if (containerId == -1) {
		for (uint8_t cid = 0; cid <= 0xF; ++cid) {
			if (!player->getOpenContainers().contains(cid)) {
				player->addContainer(cid, container);
				containerId = static_cast<int8_t>(cid);
				break;
			}
		}
		if (containerId == -1) {
			pushBoolean(L, false);
			return 1;
		}
	}

	player->onSendContainer(container);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerCloseContainer(lua_State* L)
{
	// player:closeContainer(container or containerId)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (isNumber(L, 2)) {
		uint8_t containerId = getInteger<uint8_t>(L, 2);
		if (player->getContainerByID(containerId)) {
			player->sendCloseContainer(containerId);
			player->closeContainer(containerId);
			pushBoolean(L, true);
			return 1;
		}

		pushBoolean(L, false);
		return 1;
	}

	const Container* container = getItemUserdata<const Container>(L, 2);
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	int8_t oldContainerId = player->getContainerID(container);
	if (oldContainerId != -1) {
		player->onCloseContainer(container);
		player->closeContainer(oldContainerId);
		pushBoolean(L, true);
		return 1;
	}

	pushBoolean(L, false);
	return 1;
}

int luaPlayerHasDebugAssertSent(lua_State* L)
{
	// player:hasDebugAssertSent()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->hasDebugAssertSent());
	return 1;
}

int luaPlayerGetExperienceRate(lua_State* L)
{
	// player:getExperienceRate(type)
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto type = getInteger<uint8_t>(L, 2);
	if (type > static_cast<uint8_t>(ExperienceRateType::STAMINA)) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getExperienceRate(static_cast<ExperienceRateType>(type)));
	return 1;
}

int luaPlayerSetExperienceRate(lua_State* L)
{
	// player:setExperienceRate(type, rate)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto type = getInteger<uint8_t>(L, 2);
	if (type > static_cast<uint8_t>(ExperienceRateType::STAMINA)) {
		lua_pushnil(L);
		return 1;
	}

	auto rate = getInteger<int16_t>(L, 3);
	player->setExperienceRate(static_cast<ExperienceRateType>(type), rate);
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetXpBoostPercent(lua_State* L)
{
	// player:getXpBoostPercent()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getXpBoostPercent());
	return 1;
}

int luaPlayerSetXpBoostPercent(lua_State* L)
{
	// player:setXpBoostPercent(percent)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setXpBoostPercent(getInteger<int32_t>(L, 2));
	player->sendStats();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerGetXpBoostTime(lua_State* L)
{
	// player:getXpBoostTime()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getXpBoostTime());
	return 1;
}

int luaPlayerSetXpBoostTime(lua_State* L)
{
	// player:setXpBoostTime(timeLeft)
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setXpBoostTime(getInteger<uint16_t>(L, 2));
	player->sendStats();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerIsUsingOtcV8(lua_State* L)
{
	// player:isUsingOtcV8()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->isOTCv8());
	return 1;
}

int luaPlayerIsUsingAstraClient(lua_State* L)
{
	// player:isUsingAstraClient()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->isAstraClient());
	return 1;
}

int luaPlayerIsUsingBloodClient(lua_State* L)
{
	// player:isUsingBloodClient()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->isBloodClient());
	return 1;
}

int luaPlayerGetBloodClientVersion(lua_State* L)
{
	// player:getBloodClientVersion() -- 0 when the client is another one
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getBloodClientVersion());
	return 1;
}

int luaPlayerIsUsingFonticakClient(lua_State* L)
{
	// player:isUsingFonticakClient()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->isFonticakClient());
	return 1;
}

int luaPlayerIsUsingOtc(lua_State* L)
{
	// player:isUsingOtc()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, player->isOTC());
	return 1;
}

int luaPlayerGetLastIp(lua_State* L)
{
	// player:getLastIp()
	const Player* player = getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, player->getLastIP());
	return 1;
}

int luaPlayerIsAccountManager(lua_State* L)
{
	// player:isAccountManager()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isAccountManager());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetAccountManagerMode(lua_State* L)
{
	// player:getAccountManagerMode()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, static_cast<uint8_t>(player->getAccountManagerMode()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Offline Training Functions
int luaPlayerAddOfflineTrainingTime(lua_State* L)
{
	// player:addOfflineTrainingTime(time)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		int32_t time = getInteger<int32_t>(L, 2);
		player->addOfflineTrainingTime(time);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetOfflineTrainingTime(lua_State* L)
{
	// player:getOfflineTrainingTime()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getOfflineTrainingTime());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRemoveOfflineTrainingTime(lua_State* L)
{
	// player:removeOfflineTrainingTime(time)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		int32_t time = getInteger<int32_t>(L, 2);
		player->removeOfflineTrainingTime(time);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddOfflineTrainingTries(lua_State* L)
{
	// player:addOfflineTrainingTries(skillType, tries)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		skills_t skillType = getInteger<skills_t>(L, 2);
		uint64_t tries = getInteger<uint64_t>(L, 3);
		pushBoolean(L, player->addOfflineTrainingTries(skillType, tries));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetOfflineTrainingSkill(lua_State* L)
{
	// player:getOfflineTrainingSkill()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getOfflineTrainingSkill());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetOfflineTrainingSkill(lua_State* L)
{
	// player:setOfflineTrainingSkill(skillId)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint32_t skillId = getInteger<uint32_t>(L, 2);
		player->setOfflineTrainingSkill(skillId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsNearBed(lua_State* L)
{
	// player:isNearBed()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const Position& playerPos = player->getPosition();
		Position lookPosition = playerPos;
		
		Direction direction = player->getDirection();
		if (direction == DIRECTION_NORTH) {
			lookPosition.y = lookPosition.y - 1;
		} else if (direction == DIRECTION_SOUTH) {
			lookPosition.y = lookPosition.y + 1;
		} else if (direction == DIRECTION_EAST) {
			lookPosition.x = lookPosition.x + 1;
		} else if (direction == DIRECTION_WEST) {
			lookPosition.x = lookPosition.x - 1;
		}
		
		Tile* tile = g_game.map.getTile(lookPosition);
		if (tile && tile->getBedItem()) {
			pushBoolean(L, true);
		} else {
			pushBoolean(L, false);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerStartOfflineTraining(lua_State* L)
{
	// player:startOfflineTraining()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const Position& playerPos = player->getPosition();
		Position lookPosition = playerPos;
		
		Direction direction = player->getDirection();
		if (direction == DIRECTION_NORTH) {
			lookPosition.y = lookPosition.y - 1;
		} else if (direction == DIRECTION_SOUTH) {
			lookPosition.y = lookPosition.y + 1;
		} else if (direction == DIRECTION_EAST) {
			lookPosition.x = lookPosition.x + 1;
		} else if (direction == DIRECTION_WEST) {
			lookPosition.x = lookPosition.x - 1;
		}
		
		Tile* tile = g_game.map.getTile(lookPosition);
		std::shared_ptr<BedItem> bed = tile ? tile->getBedItem() : nullptr;
		
		if (bed) {
			if (!player->isPremium()) {
				pushBoolean(L, false);
				return 1;
			}
			
			if (bed->trySleep(player)) {
				if (bed->sleep(player)) {
					pushBoolean(L, true);
					return 1;
				}
			}
		}
		pushBoolean(L, false);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// OfflinePlayer
int luaOfflinePlayerCreate(lua_State* L)
{
	// OfflinePlayer(guid or name)
	auto player = std::make_unique<Player>(nullptr);
	if (const uint32_t guid = getInteger<uint32_t>(L, 2)) {
		if (g_game.getPlayerByGUID(guid) || !IOLoginData::loadPlayerById(player.get(), guid)) {
			lua_pushnil(L);
			return 1;
		}
	} else if (const std::string& name = getString(L, 2); !name.empty()) {
		if (g_game.getPlayerByName(name) || !IOLoginData::loadPlayerByName(player.get(), name)) {
			lua_pushnil(L);
			return 1;
		}
	}

	if (player) {
		pushOwnedUserdata<Player>(L, std::move(player));
		setMetatable(L, -1, "OfflinePlayer");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaOfflinePlayerRemove(lua_State* L)
{
	// offlinePlayer:__close() or offlinePlayer:__gc()
	return deleteOwnedUserdata(L);
}
int luaPlayerGetResetCount(lua_State* L)
{

	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->getResetCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddReset(lua_State* L)
{

	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint32_t count = getInteger<uint32_t>(L, 2, 1);
		player->addResetCount(count);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetCount(lua_State* L)
{

	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint32_t count = getInteger<uint32_t>(L, 2);
		player->setResetCount(count);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerAddResetCount(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->addResetCount(getInteger<uint32_t>(L, 2, 1));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetAttackSpeedBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetAttackSpeedBonus(getInteger<int32_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetAttackSpeedBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetAttackSpeedBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetDamageBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetDamageBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetDamageBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetDamageBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerClearPreyCombatBonuses(lua_State* L)
{
	// player:clearPreyCombatBonuses()
	auto player = getLuaPlayerShared(L, 1);
	if (player) {
		player->clearPreyCombatBonuses();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetPreyDamageBoost(lua_State* L)
{
	// player:setPreyDamageBoost(monsterName, percent)
	auto player = getLuaPlayerShared(L, 1);
	if (player) {
		player->setPreyDamageBoost(getString(L, 2), getInteger<uint16_t>(L, 3));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetPreyDamageReduction(lua_State* L)
{
	// player:setPreyDamageReduction(monsterName, percent)
	auto player = getLuaPlayerShared(L, 1);
	if (player) {
		player->setPreyDamageReduction(getString(L, 2), getInteger<uint16_t>(L, 3));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetPreyDamageBoost(lua_State* L)
{
	// player:getPreyDamageBoost(monsterName)
	auto player = getLuaPlayerShared(L, 1);
	if (player) {
		lua_pushinteger(L, player->getPreyDamageBoost(getStringView(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetPreyDamageReduction(lua_State* L)
{
	// player:getPreyDamageReduction(monsterName)
	auto player = getLuaPlayerShared(L, 1);
	if (player) {
		lua_pushinteger(L, player->getPreyDamageReduction(getStringView(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetDefenseBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetDefenseBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetDefenseBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetDefenseBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetHealingBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetHealingBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetHealingBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetHealingBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetHpBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetHpBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetHpBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetHpBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetManaBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetManaBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetManaBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetManaBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetManaPotionBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetManaPotionBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetManaPotionBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetManaPotionBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetResetManaSpellBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getResetManaSpellBonus());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetResetManaSpellBonus(lua_State* L)
{
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->setResetManaSpellBonus(getNumber<float>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Token Protection System
int luaPlayerIsTokenProtected(lua_State* L)
{
	// player:isTokenProtected()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isTokenProtected());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTokenProtected(lua_State* L)
{
	// player:setTokenProtected(protected)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		bool protected_ = getBoolean(L, 2);
		player->setTokenProtected(protected_);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetTokenHash(lua_State* L)
{
	// player:getTokenHash()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushString(L, player->getTokenHash());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTokenHash(lua_State* L)
{
	// player:setTokenHash(hash)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& hash = getString(L, 2);
		player->setTokenHash(hash);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerIsTokenLocked(lua_State* L)
{
	// player:isTokenLocked()
	const Player* player = getUserdata<const Player>(L, 1);
	if (player) {
		pushBoolean(L, player->isTokenLocked());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetTokenLocked(lua_State* L)
{
	// player:setTokenLocked(locked)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		bool locked = getBoolean(L, 2);
		player->setTokenLocked(locked);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerUnlockWithToken(lua_State* L)
{
	// player:unlockWithToken(token)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		const std::string& token = getString(L, 2);
		pushBoolean(L, player->unlockWithToken(token));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerRevelationStageWOD(lua_State* L)
{
	// player:revelationStageWOD([name[, set]])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) < 2) {
		pushBoolean(L, true);
		return 1;
	}

	if (lua_gettop(L) >= 3) {
		pushBoolean(L, true);
		return 1;
	}

	lua_pushinteger(L, getWheelRevelationStage(*player, getString(L, 2)));
	return 1;
}

int luaPlayerReloadData(lua_State* L)
{
	// player:reloadData()
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendSkills();
	player->sendStats();
	player->sendBasicData();
	pushBoolean(L, true);
	return 1;
}

int luaPlayerAvatarTimer(lua_State* L)
{
	// player:avatarTimer([value])
	Player* player = getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1) {
		auto value = player->getStorageValue(AVATAR_TIMER_STORAGE);
		lua_pushnumber(L, static_cast<lua_Number>(value.value_or(0)));
	} else {
		int64_t timerValue = getNumber<int64_t>(L, 2);
		player->setStorageValue(AVATAR_TIMER_STORAGE, timerValue);
		pushBoolean(L, true);
	}
	return 1;
}

int luaPlayerRefreshWorldView(lua_State *L)
{
	// player:refreshWorldView()
	Player *player = getUserdata<Player>(L, 1);
	if (player) {
		player->refreshWorldView();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerGetHelmetCooldownReduction(lua_State *L)
{
	// player:getHelmetCooldownReduction()
	Player *player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getHelmetCooldownReduction());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetHelmetCooldownReduction(lua_State *L)
{
	// player:setHelmetCooldownReduction(value)
	Player *player = getUserdata<Player>(L, 1);
	if (player) {
		player->setHelmetCooldownReduction(getNumber<int32_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// reset system
int luaPlayerGetReset(lua_State* L)
{
	// player:getReset()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		lua_pushnumber(L, player->getReset());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerDoReset(lua_State* L)
{
	// player:doReset()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->doReset();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerSetReset(lua_State* L)
{
	// player:setReset(reset)
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		uint32_t reset = getNumber<uint32_t>(L, 2);
		player->setReset(reset);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerReloadWarList(lua_State* L)
{
	// player:reloadWarList()
	Player* player = getUserdata<Player>(L, 1);
	if (player) {
		player->reloadWarList();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

} // namespace

int LuaScriptInterface::luaPlayerGetFamiliarName(lua_State* L)
{
	const Player* player = Lua::getUserdata<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const std::string name = Familiar::getFamiliarName(player);
	if (name.empty()) {
		lua_pushnil(L);
	} else {
		Lua::pushString(L, name);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerCreateFamiliar(lua_State* L)
{
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const std::string familiarName = Lua::getString(L, 2);
	const uint32_t timeLeft = Lua::getNumber<uint32_t>(L, 3, 0);
	Lua::pushBoolean(L, Familiar::createFamiliar(player, familiarName, timeLeft));
	return 1;
}

int LuaScriptInterface::luaPlayerDispellFamiliar(lua_State* L)
{
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Lua::pushBoolean(L, Familiar::dispellFamiliar(player));
	return 1;
}

int LuaScriptInterface::luaPlayerCreateFamiliarSpell(lua_State* L)
{
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t spellId = Lua::getNumber<uint32_t>(L, 2);
	Lua::pushBoolean(L, Familiar::createFamiliarSpell(player, spellId));
	return 1;
}

int LuaScriptInterface::luaPlayerSendAutoLootWindow(lua_State* L)
{
	// player:sendAutoLootWindow()
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->sendAutoLootWindow();
	Lua::pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetAutoLootItemCount(lua_State* L)
{
	// player:getAutoLootItemCount()
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		lua_pushinteger(L, player->autolootConfig.itemList.size());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetAutoLootEnabled(lua_State* L)
{
	// player:setAutoLootEnabled(enabled)
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		bool enabled = Lua::getBoolean(L, 2);
		player->autolootConfig.enabled = enabled;
		Lua::pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerIsAutoLootEnabled(lua_State* L)
{
	// player:isAutoLootEnabled()
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		Lua::pushBoolean(L, player->autolootConfig.enabled);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerClearAutoLoot(lua_State* L)
{
	// player:clearAutoLoot()
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		player->autolootConfig.itemList.clear();
		player->autolootConfig.text.clear();
		player->autolootConfig.lootAnything = false;
		Lua::pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetAutoLootGold(lua_State* L)
{
	// player:setAutoLootGold(enabled)
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		bool enabled = Lua::getBoolean(L, 2);
		player->autolootConfig.goldEnabled = enabled;
		Lua::pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerIsAutoLootGoldEnabled(lua_State* L)
{
	// player:isAutoLootGoldEnabled()
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		Lua::pushBoolean(L, player->autolootConfig.goldEnabled);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSpectators(lua_State* L)
{
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		Lua::pushBoolean(L, false);
		return 1;
	}

	lua_newtable(L);
	Lua::setField(L, "broadcast", player->client->isBroadcasting());
	Lua::setField(L, "password", player->client->password());
	Lua::setField(L, "description", player->client->description());

	lua_pushstring(L, "spectators");
	lua_newtable(L);

	for (const auto& it : player->client->spectatorList()) {
		lua_pushstring(L, it.first.c_str());
		lua_pushnumber(L, it.second);
		lua_settable(L, -3);
	}

	lua_settable(L, -3);

	lua_pushstring(L, "mutes");
	lua_newtable(L);

	for (const auto& it : player->client->muteList()) {
		lua_pushstring(L, it.first.c_str());
		lua_pushnumber(L, it.second);
		lua_settable(L, -3);
	}

	lua_settable(L, -3);

	lua_pushstring(L, "bans");
	lua_newtable(L);

	for (const auto& it : player->client->banList()) {
		lua_pushstring(L, it.first.c_str());
		lua_pushnumber(L, it.second);
		lua_settable(L, -3);
	}

	lua_settable(L, -3);

	lua_pushstring(L, "kicks");
	lua_newtable(L);
	lua_settable(L, -3);
	return 1;
}

int LuaScriptInterface::luaPlayerSetSpectators(lua_State* L)
{
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (!player) {
		Lua::pushBoolean(L, false);
		return 1;
	}

	lua_pushstring(L, "password");
	lua_gettable(L, -2);
	std::string password = std::string(lua_tostring(L, -1)).substr(0, 32);
	lua_pop(L, 1);

	lua_pushstring(L, "description");
	lua_gettable(L, -2);
	std::string description = std::string(lua_tostring(L, -1)).substr(0, 250);
	lua_pop(L, 1);

	lua_pushstring(L, "broadcast");
	lua_gettable(L, -2);
	bool broadcast = lua_toboolean(L, -1);
	lua_pop(L, 1);

	DataList m, b, k;

	lua_pushstring(L, "mutes");
	lua_gettable(L, -2);

	lua_pushnil(L);
	while (lua_next(L, -2)) {
		m[std::string(lua_tostring(L, -2)).substr(0, 32)] = lua_tonumber(L, -1);
		lua_pop(L, 1);
	}

	lua_pop(L, 1);

	lua_pushstring(L, "bans");
	lua_gettable(L, -2);

	lua_pushnil(L);
	while (lua_next(L, -2)) {
		b[std::string(lua_tostring(L, -2)).substr(0, 32)] = lua_tonumber(L, -1);
		lua_pop(L, 1);
	}

	lua_pop(L, 1);

	lua_pushstring(L, "kicks");
	lua_gettable(L, -2);

	lua_pushnil(L);
	while (lua_next(L, -2)) {
		k[std::string(lua_tostring(L, -2)).substr(0, 32)] = lua_tonumber(L, -1);
		lua_pop(L, 1);
	}

	lua_pop(L, 1);

	if (!broadcast) {
		if (player->client->isBroadcasting()) {
			player->client->setBroadcast(false);
			player->client->setUpdateStatus(true);
		}
		lua_pushboolean(L, true);
		return 1;
	}

	player->client->setBroadcast(true);
	player->client->setUpdateStatus(true);

	player->client->kick(k);
	player->client->mute(m);
	player->client->ban(b);

	if (player->client->password() != password && !password.empty()) {
		player->client->clear(false);
	}
	player->client->setPassword(password);
	player->client->setDescription(description);
	return 1;
}

int LuaScriptInterface::luaPlayerSendCastChannelMessage(lua_State* L)
{
	// player:sendCastChannelMessage(author, text, type)
	SpeakClasses type = Lua::getNumber<SpeakClasses>(L, 4);
	const std::string& text = Lua::getString(L, 3);
	const std::string& author = Lua::getString(L, 2);
	Player* player = Lua::getUserdata<Player>(L, 1);
	if (player) {
		player->sendChannelMessage(author, text, type, CHANNEL_CAST);
		Lua::pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaPlayerKV(lua_State* L);
int luaPlayerResetCachedSettings(lua_State* L);

void LuaScriptInterface::registerPlayer()
{
    // Player
    registerClass("Player", "Creature", luaPlayerCreate);
    registerMetaMethod("Player", "__eq", LuaScriptInterface::luaUserdataCompare);
	registerMetaMethod("Player", "__gc", LuaScriptInterface::luaCreatureGC);

    registerMethod("Player", "isPlayer", luaPlayerIsPlayer);

	registerMethod("Player", "getGuid", luaPlayerGetGuid);
	registerMethod("Player", "getIp", luaPlayerGetIp);
	registerMethod("Player", "getAccountId", luaPlayerGetAccountId);
	registerMethod("Player", "getLastLoginSaved", luaPlayerGetLastLoginSaved);
	registerMethod("Player", "getLastLogout", luaPlayerGetLastLogout);

	registerMethod("Player", "getAccountType", luaPlayerGetAccountType);
	registerMethod("Player", "setAccountType", luaPlayerSetAccountType);

	registerMethod("Player", "getTibiaCoins", luaPlayerGetTibiaCoins);
	registerMethod("Player", "setTibiaCoins", luaPlayerSetTibiaCoins);
	registerMethod("Player", "addTibiaCoins", luaPlayerAddTibiaCoins);
	registerMethod("Player", "removeTibiaCoins", luaPlayerRemoveTibiaCoins);

	registerMethod("Player", "getCapacity", luaPlayerGetCapacity);
	registerMethod("Player", "setCapacity", luaPlayerSetCapacity);

	registerMethod("Player", "getFreeCapacity", luaPlayerGetFreeCapacity);

	registerMethod("Player", "getDepotChest", luaPlayerGetDepotChest);
	registerMethod("Player", "getDepotBox", luaPlayerGetDepotBox);
	registerMethod("Player", "getLastDepotId", luaPlayerGetLastDepotId);
	registerMethod("Player", "getRewardChest", luaPlayerGetRewardChest);
	registerMethod("Player", "getInbox", luaPlayerGetInbox);
	registerMethod("Player", "getStoreInbox", luaPlayerGetStoreInbox);

	registerMethod("Player", "getProtectionTime", luaPlayerGetProtectionTime);
	registerMethod("Player", "setProtectionTime", luaPlayerSetProtectionTime);
	registerMethod("Player", "getFamiliarName", LuaScriptInterface::luaPlayerGetFamiliarName);
	registerMethod("Player", "createFamiliar", LuaScriptInterface::luaPlayerCreateFamiliar);
	registerMethod("Player", "dispellFamiliar", LuaScriptInterface::luaPlayerDispellFamiliar);
	registerMethod("Player", "createFamiliarSpell", LuaScriptInterface::luaPlayerCreateFamiliarSpell);

	registerMethod("Player", "getSkullTime", luaPlayerGetSkullTime);
	registerMethod("Player", "setSkullTime", luaPlayerSetSkullTime);
	registerMethod("Player", "getUnjustifiedKills", luaPlayerGetUnjustifiedKills);
	registerMethod("Player", "getRevengeTargets", luaPlayerGetRevengeTargets);
	registerMethod("Player", "sendUnjustifiedPoints", luaPlayerSendUnjustifiedPoints);
	registerMethod("Player", "getDeathPenalty", luaPlayerGetDeathPenalty);
	registerMethod("Player", "getDropBonus", luaPlayerGetDropBonus);
	registerMethod("Player", "setTemporaryDeathLossReduction", luaPlayerSetTemporaryDeathLossReduction);
	registerMethod("Player", "sendCharmActivated", luaPlayerSendCharmActivated);
	registerMethod("Player", "sendAmbientSound", luaPlayerSendAmbientSound);
	registerMethod("Player", "sendSingleSoundEffect", luaPlayerSendSingleSoundEffect);
	registerMethod("Player", "sendDoubleSoundEffect", luaPlayerSendDoubleSoundEffect);
	registerMethod("Player", "updateKillTracker", luaPlayerUpdateKillTracker);
	registerMethod("Player", "recordPartySupply", luaPlayerRecordPartySupply);
	registerMethod("Player", "addConditionSuppressions", luaPlayerAddConditionSuppressions);
	registerMethod("Player", "removeConditionSuppressions", luaPlayerRemoveConditionSuppressions);

	registerMethod("Player", "getExperience", luaPlayerGetExperience);
	registerMethod("Player", "addExperience", luaPlayerAddExperience);
	registerMethod("Player", "removeExperience", luaPlayerRemoveExperience);
	registerMethod("Player", "getLevel", luaPlayerGetLevel);

	registerMethod("Player", "getMagicLevel", luaPlayerGetMagicLevel);
	registerMethod("Player", "getBaseMagicLevel", luaPlayerGetBaseMagicLevel);
	registerMethod("Player", "getMana", luaPlayerGetMana);
	registerMethod("Player", "setMana", luaPlayerSetMana);
	registerMethod("Player", "addMana", luaPlayerAddMana);
	registerMethod("Player", "getMaxMana", luaPlayerGetMaxMana);
	registerMethod("Player", "setMaxMana", luaPlayerSetMaxMana);
	registerMethod("Player", "getManaSpent", luaPlayerGetManaSpent);
	registerMethod("Player", "addManaSpent", luaPlayerAddManaSpent);
	registerMethod("Player", "removeManaSpent", luaPlayerRemoveManaSpent);

	registerMethod("Player", "getBaseMaxHealth", luaPlayerGetBaseMaxHealth);
	registerMethod("Player", "getBaseMaxMana", luaPlayerGetBaseMaxMana);

	registerMethod("Player", "getSkillLevel", luaPlayerGetSkillLevel);
	registerMethod("Player", "getEffectiveSkillLevel", luaPlayerGetEffectiveSkillLevel);
	registerMethod("Player", "getSkillPercent", luaPlayerGetSkillPercent);
	registerMethod("Player", "getSkillTries", luaPlayerGetSkillTries);
	registerMethod("Player", "addSkillTries", luaPlayerAddSkillTries);
	registerMethod("Player", "removeSkillTries", luaPlayerRemoveSkillTries);
	registerMethod("Player", "getSpecialSkill", luaPlayerGetSpecialSkill);
	registerMethod("Player", "addSpecialSkill", luaPlayerAddSpecialSkill);
	registerMethod("Player", "getSpecialMagicLevel", luaPlayerGetSpecialMagicLevel);
	registerMethod("Player", "addSpecialMagicLevel", luaPlayerAddSpecialMagicLevel);
	registerMethod("Player", "getMitigation", luaPlayerGetMitigation);
	registerMethod("Player", "getArmor", luaPlayerGetArmor);
	registerMethod("Player", "getDefense", luaPlayerGetDefense);
	registerMethod("Player", "getCombatAbsorbPercent", luaPlayerGetCombatAbsorbPercent);
	registerMethod("Player", "addCombatAbsorbPercent", luaPlayerAddCombatAbsorbPercent);
	registerMethod("Player", "addMitigation", luaPlayerAddMitigation);
	registerMethod("Player", "addWheelMitigationMultiplier", luaPlayerAddWheelMitigationMultiplier);
	registerMethod("Player", "addWheelDodgeChance", luaPlayerAddWheelDodgeChance);
	registerMethod("Player", "setWheelBallisticMastery", luaPlayerSetWheelBallisticMastery);
	registerMethod("Player", "setWheelGuidingPresence", luaPlayerSetWheelGuidingPresence);
	registerMethod("Player", "setWheelSanctuary", luaPlayerSetWheelSanctuary);
	registerMethod("Player", "getWheelSanctuaryHealingBonusPercent", luaPlayerGetWheelSanctuaryHealingBonusPercent);
	registerMethod("Player", "setWheelRunicMastery", luaPlayerSetWheelRunicMastery);
	registerMethod("Player", "setWheelFocusMastery", luaPlayerSetWheelFocusMastery);
	registerMethod("Player", "hasWheelFocusMastery", luaPlayerHasWheelFocusMastery);

	registerMethod("Player", "getItemCount", luaPlayerGetItemCount);
	registerMethod("Player", "getItemById", luaPlayerGetItemById);

	registerMethod("Player", "getVocation", luaPlayerGetVocation);
	registerMethod("Player", "setVocation", luaPlayerSetVocation);

	registerMethod("Player", "getSex", luaPlayerGetSex);
	registerMethod("Player", "setSex", luaPlayerSetSex);

	registerMethod("Player", "getTown", luaPlayerGetTown);
	registerMethod("Player", "setTown", luaPlayerSetTown);

	registerMethod("Player", "getGuild", luaPlayerGetGuild);
	registerMethod("Player", "setGuild", luaPlayerSetGuild);

	registerMethod("Player", "getGuildLevel", luaPlayerGetGuildLevel);
	registerMethod("Player", "setGuildLevel", luaPlayerSetGuildLevel);
	registerMethod("Player", "isGuildLeader", luaPlayerIsGuildLeader);
	registerMethod("Player", "isGuildVice", luaPlayerIsGuildVice);
	registerMethod("Player", "isGuildMember", luaPlayerIsGuildMember);
	registerMethod("Player", "getGuildNick", luaPlayerGetGuildNick);
	registerMethod("Player", "setGuildNick", luaPlayerSetGuildNick);

	registerMethod("Player", "getGroup", luaPlayerGetGroup);
	registerMethod("Player", "setGroup", luaPlayerSetGroup);

	registerMethod("Player", "getStamina", luaPlayerGetStamina);
	registerMethod("Player", "setStamina", luaPlayerSetStamina);

	registerMethod("Player", "getSoul", luaPlayerGetSoul);
	registerMethod("Player", "addSoul", luaPlayerAddSoul);
	registerMethod("Player", "getMaxSoul", luaPlayerGetMaxSoul);

	registerMethod("Player", "getHarmony", luaPlayerGetHarmony);
	registerMethod("Player", "setHarmony", luaPlayerSetHarmony);
	registerMethod("Player", "addHarmony", luaPlayerAddHarmony);
	registerMethod("Player", "removeHarmony", luaPlayerRemoveHarmony);
	registerMethod("Player", "isSerene", luaPlayerIsSerene);
	registerMethod("Player", "setSerene", luaPlayerSetSerene);
	registerMethod("Player", "getSereneCooldown", luaPlayerGetSereneCooldown);
	registerMethod("Player", "setSereneCooldown", luaPlayerSetSereneCooldown);
	registerMethod("Player", "getVirtue", luaPlayerGetVirtue);
	registerMethod("Player", "setVirtue", luaPlayerSetVirtue);
	registerMethod("Player", "getStance", luaPlayerGetStance);
	registerMethod("Player", "setStance", luaPlayerSetStance);
	registerMethod("Player", "getElementalStance", luaPlayerGetElementalStance);
	registerMethod("Player", "setElementalStance", luaPlayerSetElementalStance);
	registerMethod("Player", "getSpellAimPosition", luaPlayerGetSpellAimPosition);
	registerMethod("Player", "clearSpellCooldowns", luaPlayerClearSpellCooldowns);

	registerMethod("Player", "getBankBalance", luaPlayerGetBankBalance);
	registerMethod("Player", "setBankBalance", luaPlayerSetBankBalance);
	registerMethod("Player", "getPreyWildcards", luaPlayerGetPreyWildcards);
	registerMethod("Player", "setPreyWildcards", luaPlayerSetPreyWildcards);

	registerMethod("Player", "getTaskHuntingPoints", luaPlayerGetTaskHuntingPoints);
	registerMethod("Player", "setTaskHuntingPoints", luaPlayerSetTaskHuntingPoints);
	registerMethod("Player", "addTaskHuntingPoints", luaPlayerAddTaskHuntingPoints);
	registerMethod("Player", "removeTaskHuntingPoints", luaPlayerRemoveTaskHuntingPoints);

	registerMethod("Player", "getBountyPoints", luaPlayerGetBountyPoints);
	registerMethod("Player", "setBountyPoints", luaPlayerSetBountyPoints);
	registerMethod("Player", "addBountyPoints", luaPlayerAddBountyPoints);
	registerMethod("Player", "removeBountyPoints", luaPlayerRemoveBountyPoints);

	registerMethod("Player", "getSoulsealsPoints", luaPlayerGetSoulsealsPoints);
	registerMethod("Player", "setSoulsealsPoints", luaPlayerSetSoulsealsPoints);
	registerMethod("Player", "addSoulsealsPoints", luaPlayerAddSoulsealsPoints);
	registerMethod("Player", "removeSoulsealsPoints", luaPlayerRemoveSoulsealsPoints);

	registerMethod("Player", "hasWeeklyExpansion", luaPlayerHasWeeklyExpansion);
	registerMethod("Player", "setWeeklyExpansion", luaPlayerSetWeeklyExpansion);

	registerMethod("Player", "addItem", luaPlayerAddItem);
	registerMethod("Player", "addItemEx", luaPlayerAddItemEx);
	registerMethod("Player", "addItemExact", luaPlayerAddItemExact);
	registerMethod("Player", "exchangeItemsExact", luaPlayerExchangeItemsExact);
	registerMethod("Player", "removeItem", luaPlayerRemoveItem);
	registerMethod("Player", "isPersistenceQuarantined", luaPlayerIsPersistenceQuarantined);
	registerMethod("Player", "quarantinePersistence", luaPlayerQuarantinePersistence);
	registerMethod("Player", "consumeLunarAscensionOrbForProficiency", luaPlayerConsumeLunarAscensionOrbForProficiency);

	registerMethod("Player", "getMoney", luaPlayerGetMoney);
	registerMethod("Player", "addMoney", luaPlayerAddMoney);
	registerMethod("Player", "removeMoney", luaPlayerRemoveMoney);
	registerMethod("Player", "transferBankToOffline", luaPlayerTransferBankToOffline);

	registerMethod("Player", "showTextDialog", luaPlayerShowTextDialog);

	registerMethod("Player", "sendTextMessage", luaPlayerSendTextMessage);
	registerMethod("Player", "sendBannerType", luaPlayerSendBannerType);
	registerMethod("Player", "sendBestiaryBanner", luaPlayerSendBestiaryBanner);
	registerMethod("Player", "sendStats", luaPlayerSendStats);
	registerMethod("Player", "sendSkills", luaPlayerSendSkills);
	registerMethod("Player", "sendItemValues", luaPlayerSendItemValues);
	registerMethod("Player", "sendChannelMessage", luaPlayerSendChannelMessage);
	registerMethod("Player", "sendPrivateMessage", luaPlayerSendPrivateMessage);
	registerMethod("Player", "channelSay", luaPlayerChannelSay);
	registerMethod("Player", "openChannel", luaPlayerOpenChannel);
	registerMethod("Player", "closeChannel", luaPlayerCloseChannel);

	registerMethod("Player", "getSlotItem", luaPlayerGetSlotItem);
	registerMethod("Player", "getWeaponProficiencyId", luaPlayerGetWeaponProficiencyId);
	registerMethod("Player", "clearProficiencySpellAugments", luaPlayerClearProficiencySpellAugments);
	registerMethod("Player", "addProficiencySpellAugment", luaPlayerAddProficiencySpellAugment);
	registerMethod("Player", "clearWheelSpellAugments", luaPlayerClearWheelSpellAugments);
	registerMethod("Player", "addWheelSpellAugment", luaPlayerAddWheelSpellAugment);
	registerMethod("Player", "getWheelSpellAdditionalArea", luaPlayerGetWheelSpellAdditionalArea);
	registerMethod("Player", "getWheelSpellAdditionalTarget", luaPlayerGetWheelSpellAdditionalTarget);
	registerMethod("Player", "getWheelSpellAdditionalDuration", luaPlayerGetWheelSpellAdditionalDuration);
	registerMethod("Player", "resetWeaponProficiencyStats", luaPlayerResetWeaponProficiencyStats);
	registerMethod("Player", "applyWeaponProficiencyPerk", luaPlayerApplyWeaponProficiencyPerk);
	registerMethod("Player", "addMinorCharmEchoes", luaPlayerAddMinorCharmEchoes);

	registerMethod("Player", "getParty", luaPlayerGetParty);
	registerMethod("Player", "inviteToTeam", luaPlayerInviteToTeam);

	registerMethod("Player", "addOutfit", luaPlayerAddOutfit);
	registerMethod("Player", "addOutfitAddon", luaPlayerAddOutfitAddon);
	registerMethod("Player", "removeOutfit", luaPlayerRemoveOutfit);
	registerMethod("Player", "removeOutfitAddon", luaPlayerRemoveOutfitAddon);
	registerMethod("Player", "hasOutfit", luaPlayerHasOutfit);
	registerMethod("Player", "canWearOutfit", luaPlayerCanWearOutfit);
	registerMethod("Player", "sendOutfitWindow", luaPlayerSendOutfitWindow);

	registerMethod("Player", "addMount", luaPlayerAddMount);
	registerMethod("Player", "removeMount", luaPlayerRemoveMount);
	registerMethod("Player", "hasMount", luaPlayerHasMount);
	registerMethod("Player", "ownsMount", luaPlayerOwnsMount);
	registerMethod("Player", "toggleMount", luaPlayerToggleMount);

	registerMethod("Player", "getPremiumEndsAt", luaPlayerGetPremiumEndsAt);
	registerMethod("Player", "setPremiumEndsAt", luaPlayerSetPremiumEndsAt);
	registerMethod("Player", "getLoyaltyPoints", luaPlayerGetLoyaltyPoints);
	registerMethod("Player", "getLoyaltyPercent", luaPlayerGetLoyaltyPercent);
	registerMethod("Player", "getLoyaltyTitle", luaPlayerGetLoyaltyTitle);
	registerMethod("Player", "getLoyaltyMagicBonus", luaPlayerGetLoyaltyMagicBonus);
	registerMethod("Player", "getLoyaltyMagicLevel", luaPlayerGetLoyaltyMagicLevel);
	registerMethod("Player", "getLoyaltySkillBonus", luaPlayerGetLoyaltySkillBonus);
	registerMethod("Player", "getLoyaltySkillLevel", luaPlayerGetLoyaltySkillLevel);

	registerMethod("Player", "hasBlessing", luaPlayerHasBlessing);
	registerMethod("Player", "addBlessing", luaPlayerAddBlessing);
	registerMethod("Player", "removeBlessing", luaPlayerRemoveBlessing);
	registerMethod("Player", "getBlessingCount", luaPlayerGetBlessingCount);
	registerMethod("Player", "sendBlessStatus", luaPlayerSendBlessStatus);

	registerMethod("Player", "canLearnSpell", luaPlayerCanLearnSpell);
	registerMethod("Player", "learnSpell", luaPlayerLearnSpell);
	registerMethod("Player", "forgetSpell", luaPlayerForgetSpell);
	registerMethod("Player", "hasLearnedSpell", luaPlayerHasLearnedSpell);

	registerMethod("Player", "sendTutorial", luaPlayerSendTutorial);
	registerMethod("Player", "addMapMark", luaPlayerAddMapMark);

	registerMethod("Player", "save", luaPlayerSave);
	registerMethod("Player", "saveDailyReward", luaPlayerSaveDailyReward);
	registerMethod("Player", "saveAsync", luaPlayerSaveAsync);
	registerMethod("Player", "drainAsyncSave", luaPlayerDrainAsyncSave);
	registerMethod("Player", "popupFYI", luaPlayerPopupFYI);

	registerMethod("Player", "isPzLocked", luaPlayerIsPzLocked);

	registerMethod("Player", "getClient", luaPlayerGetClient);

	registerMethod("Player", "getHouse", luaPlayerGetHouse);
	registerMethod("Player", "sendHouseWindow", luaPlayerSendHouseWindow);
	registerMethod("Player", "setEditHouse", luaPlayerSetEditHouse);

	registerMethod("Player", "setGhostMode", luaPlayerSetGhostMode);

	registerMethod("Player", "getContainerId", luaPlayerGetContainerId);
	registerMethod("Player", "getContainerID", luaPlayerGetContainerId);
	registerMethod("Player", "getContainerById", luaPlayerGetContainerById);
	registerMethod("Player", "getContainerIndex", luaPlayerGetContainerIndex);

	registerMethod("Player", "getInstantSpells", luaPlayerGetInstantSpells);
	registerMethod("Player", "canCast", luaPlayerCanCast);

	registerMethod("Player", "hasChaseMode", luaPlayerHasChaseMode);
	registerMethod("Player", "hasSecureMode", luaPlayerHasSecureMode);
	registerMethod("Player", "getFightMode", luaPlayerGetFightMode);
	registerMethod("Player", "isSecureModeEnabled", luaPlayerIsSecureModeEnabled);
	registerMethod("Player", "isChasingEnabled", luaPlayerIsChasingEnabled);
	registerMethod("Player", "setFightMode", luaPlayerSetFightMode);
	registerMethod("Player", "setFightingModes", luaPlayerSetFightMode);
	registerMethod("Player", "stopWalk", luaPlayerStopWalk);

	registerMethod("Player", "getWeaponAttackValue", luaPlayerGetWeaponAttackValue);
	registerMethod("Player", "getAttackSpeed", luaPlayerGetAttackSpeed);
	registerMethod("Player", "setAttackSpeed", luaPlayerSetAttackSpeed);

	registerMethod("Player", "guildWar", [](lua_State* L) {
		// player:guildWar(param)
		Player* player = getUserdata<Player>(L, 1);
		if (player) {
			const std::string& param = getString(L, 2);
			IOGuild::guildWar(player, param);
			pushBoolean(L, true);
		} else {
			lua_pushnil(L);
		}
		return 1;
	});

	registerMethod("Player", "guildBalance", [](lua_State* L) {
		// player:guildBalance(param)
		Player* player = getUserdata<Player>(L, 1);
		if (player) {
			const std::string& param = getString(L, 2);
			IOGuild::guildBalance(player, param);
			pushBoolean(L, true);
		} else {
			lua_pushnil(L);
		}
		return 1;
	});

	registerMethod("Player", "getIdleTime", luaPlayerGetIdleTime);
	registerMethod("Player", "resetIdleTime", luaPlayerResetIdleTime);

	registerMethod("Player", "openContainer", luaPlayerOpenContainer);
	registerMethod("Player", "closeContainer", luaPlayerCloseContainer);

	registerMethod("Player", "hasDebugAssertSent", luaPlayerHasDebugAssertSent);

	registerMethod("Player", "getExperienceRate", luaPlayerGetExperienceRate);
	registerMethod("Player", "setExperienceRate", luaPlayerSetExperienceRate);
	registerMethod("Player", "getXpBoostPercent", luaPlayerGetXpBoostPercent);
	registerMethod("Player", "setXpBoostPercent", luaPlayerSetXpBoostPercent);
	registerMethod("Player", "getXpBoostTime", luaPlayerGetXpBoostTime);
	registerMethod("Player", "setXpBoostTime", luaPlayerSetXpBoostTime);

	registerMethod("Player", "isUsingOtcV8", luaPlayerIsUsingOtcV8);
	registerMethod("Player", "isUsingAstraClient", luaPlayerIsUsingAstraClient);
	registerMethod("Player", "isUsingBloodClient", luaPlayerIsUsingBloodClient);
	registerMethod("Player", "getBloodClientVersion", luaPlayerGetBloodClientVersion);
	registerMethod("Player", "isUsingFonticakClient", luaPlayerIsUsingFonticakClient);
	registerMethod("Player", "isUsingOtc", luaPlayerIsUsingOtc);
	registerMethod("Player", "getLastIp", luaPlayerGetLastIp);

	// Offline Training Functions
	registerMethod("Player", "addOfflineTrainingTime", luaPlayerAddOfflineTrainingTime);
	registerMethod("Player", "getOfflineTrainingTime", luaPlayerGetOfflineTrainingTime);
	registerMethod("Player", "removeOfflineTrainingTime", luaPlayerRemoveOfflineTrainingTime);
	registerMethod("Player", "addOfflineTrainingTries", luaPlayerAddOfflineTrainingTries);
	registerMethod("Player", "getOfflineTrainingSkill", luaPlayerGetOfflineTrainingSkill);
	registerMethod("Player", "setOfflineTrainingSkill", luaPlayerSetOfflineTrainingSkill);
	registerMethod("Player", "isNearBed", luaPlayerIsNearBed);
	registerMethod("Player", "startOfflineTraining", luaPlayerStartOfflineTraining);

	registerMethod("Player", "isAccountManager", luaPlayerIsAccountManager);
	registerMethod("Player", "getAccountManagerMode", luaPlayerGetAccountManagerMode);


	// Reset system methods
	registerMethod("Player", "getResetCount", luaPlayerGetResetCount);
	registerMethod("Player", "setResetCount", luaPlayerSetResetCount);
	registerMethod("Player", "addResetCount", luaPlayerAddResetCount);
	registerMethod("Player", "addReset", luaPlayerAddReset);
	registerMethod("Player", "setResetAttackSpeedBonus", luaPlayerSetResetAttackSpeedBonus);
	registerMethod("Player", "getResetAttackSpeedBonus", luaPlayerGetResetAttackSpeedBonus);
	registerMethod("Player", "getResetDamageBonus", luaPlayerGetResetDamageBonus);
	registerMethod("Player", "setResetDamageBonus", luaPlayerSetResetDamageBonus);
	registerMethod("Player", "clearPreyCombatBonuses", luaPlayerClearPreyCombatBonuses);
	registerMethod("Player", "setPreyDamageBoost", luaPlayerSetPreyDamageBoost);
	registerMethod("Player", "setPreyDamageReduction", luaPlayerSetPreyDamageReduction);
	registerMethod("Player", "getPreyDamageBoost", luaPlayerGetPreyDamageBoost);
	registerMethod("Player", "getPreyDamageReduction", luaPlayerGetPreyDamageReduction);
	registerMethod("Player", "getResetDefenseBonus", luaPlayerGetResetDefenseBonus);
	registerMethod("Player", "setResetDefenseBonus", luaPlayerSetResetDefenseBonus);
	registerMethod("Player", "getResetHealingBonus", luaPlayerGetResetHealingBonus);
	registerMethod("Player", "setResetHealingBonus", luaPlayerSetResetHealingBonus);
	registerMethod("Player", "getResetHpBonus", luaPlayerGetResetHpBonus);
	registerMethod("Player", "setResetHpBonus", luaPlayerSetResetHpBonus);
	registerMethod("Player", "getResetManaBonus", luaPlayerGetResetManaBonus);
	registerMethod("Player", "setResetManaBonus", luaPlayerSetResetManaBonus);
	registerMethod("Player", "getResetManaPotionBonus", luaPlayerGetResetManaPotionBonus);
	registerMethod("Player", "setResetManaPotionBonus", luaPlayerSetResetManaPotionBonus);
	registerMethod("Player", "getResetManaSpellBonus", luaPlayerGetResetManaSpellBonus);
	registerMethod("Player", "setResetManaSpellBonus", luaPlayerSetResetManaSpellBonus);
	registerMethod("Player", "sendAutoLootWindow", LuaScriptInterface::luaPlayerSendAutoLootWindow);
	registerMethod("Player", "getAutoLootItemCount", LuaScriptInterface::luaPlayerGetAutoLootItemCount);
	registerMethod("Player", "setAutoLootEnabled", LuaScriptInterface::luaPlayerSetAutoLootEnabled);
	registerMethod("Player", "isAutoLootEnabled", LuaScriptInterface::luaPlayerIsAutoLootEnabled);
	registerMethod("Player", "setAutoLootGold", LuaScriptInterface::luaPlayerSetAutoLootGold);
	registerMethod("Player", "isAutoLootGoldEnabled", LuaScriptInterface::luaPlayerIsAutoLootGoldEnabled);
	registerMethod("Player", "clearAutoLoot", LuaScriptInterface::luaPlayerClearAutoLoot);

	// Token Protection System
	registerMethod("Player", "isTokenProtected", luaPlayerIsTokenProtected);
	registerMethod("Player", "setTokenProtected", luaPlayerSetTokenProtected);
	registerMethod("Player", "getTokenHash", luaPlayerGetTokenHash);
	registerMethod("Player", "setTokenHash", luaPlayerSetTokenHash);
	registerMethod("Player", "isTokenLocked", luaPlayerIsTokenLocked);
	registerMethod("Player", "setTokenLocked", luaPlayerSetTokenLocked);
	registerMethod("Player", "unlockWithToken", luaPlayerUnlockWithToken);

	// Cast/Spectator system
	registerMethod("Player", "getSpectators", LuaScriptInterface::luaPlayerGetSpectators);
	registerMethod("Player", "setSpectators", LuaScriptInterface::luaPlayerSetSpectators);
	registerMethod("Player", "sendCastChannelMessage", LuaScriptInterface::luaPlayerSendCastChannelMessage);

	// Avatar / Wheel of Destiny adapted functions
	registerMethod("Player", "revelationStageWOD", luaPlayerRevelationStageWOD);
	registerMethod("Player", "reloadData", luaPlayerReloadData);
	registerMethod("Player", "avatarTimer", luaPlayerAvatarTimer);

	// Instance system
	registerMethod("Player", "refreshWorldView", luaPlayerRefreshWorldView);

	// Forge Momentum
	registerMethod("Player", "getHelmetCooldownReduction", luaPlayerGetHelmetCooldownReduction);
	registerMethod("Player", "setHelmetCooldownReduction", luaPlayerSetHelmetCooldownReduction);

	// Reset system
	registerMethod("Player", "getReset", luaPlayerGetReset);
	registerMethod("Player", "doReset", luaPlayerDoReset);
	registerMethod("Player", "setReset", luaPlayerSetReset);
	registerMethod("Player", "reloadWarList", luaPlayerReloadWarList);

	// KV
	registerMethod("Player", "kv", luaPlayerKV);
	registerMethod("Player", "resetCachedSettings", luaPlayerResetCachedSettings);

	// OfflinePlayer
	registerClass("OfflinePlayer", "Player", luaOfflinePlayerCreate);
	registerMetaMethod("OfflinePlayer", "__gc", luaOfflinePlayerRemove);
	registerMetaMethod("OfflinePlayer", "__close", luaOfflinePlayerRemove);
}

int luaPlayerKV(lua_State* L) {
	// player:kv()
	Player* player = Lua::getPlayer(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto scoped = KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", player->getGUID()));
	LuaScriptInterface::pushSharedPtrCopy(L, scoped);
	Lua::setMetatable(L, -1, "KV");
	return 1;
}

int luaPlayerResetCachedSettings(lua_State* L) {
	// player:resetCachedSettings()
	Player* player = Lua::getPlayer(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->resetCachedSettings();
	pushBoolean(L, true);
	return 1;
}
