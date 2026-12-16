// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "container.h"
#include "creature.h"
#include "events.h"
#include "game.h"
#include "luascript.h"
#include "monster.h"
#include "player.h"
#include "scriptmanager.h"

extern Game g_game;

namespace {
using namespace Lua;

void closeContainersFromOtherInstances(Player* player, uint32_t instanceId)
{
	if (!player) {
		return;
	}

	std::vector<uint8_t> closeList;
	for (const auto& it : player->getOpenContainers()) {
		auto container = it.second.container.lock();
		if (container && container->getInstanceID() != 0 && container->getInstanceID() != instanceId) {
			closeList.push_back(it.first);
		}
	}

	for (uint8_t cid : closeList) {
		player->closeContainer(cid);
		player->sendCloseContainer(cid);
	}
}

void updateCreatureInstance(const std::shared_ptr<Creature>& creature, uint32_t instanceId, bool refreshWorldView)
{
	if (!creature) {
		return;
	}

	Creature* creaturePtr = creature.get();
	closeContainersFromOtherInstances(creaturePtr->getPlayer(), instanceId);

	Tile* tile = creaturePtr->getTile();
	SpectatorVec oldSpectators;
	g_game.map.getSpectators(oldSpectators, creaturePtr->getPosition(), true, true);
	for (const auto& spectator : oldSpectators.players()) {
		Player* player = static_cast<Player*>(spectator.get());
		if (tile && player != creaturePtr && player->canSeeCreature(creaturePtr)) {
			int32_t stackpos = tile->getClientIndexOfCreature(player, creaturePtr);
			if (stackpos != -1) {
				player->sendRemoveTileThing(creaturePtr->getPosition(), stackpos);
			}
		}
	}

	creaturePtr->setInstanceID(instanceId);

	SpectatorVec newSpectators;
	g_game.map.getSpectators(newSpectators, creaturePtr->getPosition(), true, true);
	for (const auto& spectator : newSpectators.players()) {
		Player* player = static_cast<Player*>(spectator.get());
		if (player != creaturePtr && player->canSeeCreature(creaturePtr)) {
			player->sendCreatureAppear(creaturePtr, creaturePtr->getPosition());
		}
	}

	if (refreshWorldView) {
		if (Player* player = creaturePtr->getPlayer()) {
			player->refreshWorldView();
		}
	}
}

// Creature
int luaCreatureCreate(lua_State* L)
{
	// Creature(id or name or userdata)
	Creature* creature = nullptr;
	std::shared_ptr<Creature> creatureRef;
	if (isInteger(L, 2)) {
		creatureRef = g_game.getCreatureByIDShared(getInteger<uint32_t>(L, 2));
		creature = creatureRef.get();
	} else if (isString(L, 2)) {
		creatureRef = g_game.getCreatureByNameShared(getString(L, 2));
		creature = creatureRef.get();
	} else if (isUserdata(L, 2)) {
		LuaDataType type = getUserdataType(L, 2);
		if (type != LuaData_Player && type != LuaData_Monster && type != LuaData_Npc) {
			lua_pushnil(L);
			return 1;
		}
		creature = getUserdata<Creature>(L, 2);
	}

	if (creature && !creature->isRemoved()) {
		pushUserdata<Creature>(L, creature);
		setCreatureMetatable(L, -1, creature);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetEvents(lua_State* L)
{
	// creature:getEvents(type)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	CreatureEventType_t eventType = getInteger<CreatureEventType_t>(L, 2);
	const auto& eventList = creature->getCreatureEvents(eventType);
	lua_createtable(L, eventList.size(), 0);

	int index = 0;
	for (CreatureEvent* event : eventList) {
		pushString(L, event->getName());
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int luaCreatureRegisterEvent(lua_State* L)
{
	// creature:registerEvent(name)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		const std::string& name = getString(L, 2);
		pushBoolean(L, creature->registerCreatureEvent(name));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureUnregisterEvent(lua_State* L)
{
	// creature:unregisterEvent(name)
	const std::string& name = getString(L, 2);
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->unregisterCreatureEvent(name));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureIsRemoved(lua_State* L)
{
	// creature:isRemoved()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->isRemoved());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureIsCreature(lua_State* L)
{
	// creature:isCreature()
	pushBoolean(L, getUserdata<const Creature>(L, 1) != nullptr);
	return 1;
}

int luaCreatureIsInGhostMode(lua_State* L)
{
	// creature:isInGhostMode()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->isInGhostMode());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureIsHealthHidden(lua_State* L)
{
	// creature:isHealthHidden()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->isHealthHidden());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureIsMovementBlocked(lua_State* L)
{
	// creature:isMovementBlocked()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->isMovementBlocked());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureCanSee(lua_State* L)
{
	// creature:canSee(position)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		const Position& position = getPosition(L, 2);
		pushBoolean(L, creature->canSee(position));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureCanSeeCreature(lua_State* L)
{
	// creature:canSeeCreature(creature)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		const Creature* otherCreature = getCreature(L, 2);
		if (!otherCreature) {
			reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, creature->canSeeCreature(otherCreature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureCanSeeGhostMode(lua_State* L)
{
	// creature:canSeeGhostMode(creature)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		const Creature* otherCreature = getCreature(L, 2);
		if (!otherCreature) {
			reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, creature->canSeeGhostMode(otherCreature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureCanSeeInvisibility(lua_State* L)
{
	// creature:canSeeInvisibility()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->canSeeInvisibility());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetParent(lua_State* L)
{
	// creature:getParent()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	Cylinder* parent = creature->getParent();
	if (!parent) {
		lua_pushnil(L);
		return 1;
	}

	pushCylinder(L, parent);
	return 1;
}

int luaCreatureGetId(lua_State* L)
{
	// creature:getId()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetName(lua_State* L)
{
	// creature:getName()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushString(L, creature->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetTarget(lua_State* L)
{
	// creature:getTarget()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	auto target = creature->getAttackedCreatureShared();
	if (target) {
		pushUserdata<Creature>(L, target.get());
		setCreatureMetatable(L, -1, target.get());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetTarget(lua_State* L)
{
	// creature:setTarget(target)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->setAttackedCreature(getCreature(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetFollowCreature(lua_State* L)
{
	// creature:getFollowCreature()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	auto followCreature = creature->getFollowCreatureShared();
	if (followCreature) {
		pushUserdata<Creature>(L, followCreature.get());
		setCreatureMetatable(L, -1, followCreature.get());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetFollowCreature(lua_State* L)
{
	// creature:setFollowCreature(followedCreature)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		pushBoolean(L, creature->setFollowCreature(getCreature(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetMaster(lua_State* L)
{
	// creature:getMaster()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	auto master = creature->getMaster();
	if (!master) {
		lua_pushnil(L);
		return 1;
	}

	pushUserdata<Creature>(L, master.get());
	setCreatureMetatable(L, -1, master.get());
	return 1;
}

int luaCreatureSetMaster(lua_State* L)
{
	// creature:setMaster(master)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	auto creatureRef = g_game.getCreatureSharedRef(creature);
	if (!creatureRef) {
		pushBoolean(L, false);
		return 1;
	}

	Creature* master = getCreature(L, 2);
	std::shared_ptr<Creature> masterRef;
	if (master) {
		masterRef = g_game.getCreatureSharedRef(master);
		if (!masterRef) {
			pushBoolean(L, false);
			return 1;
		}
	}

	const bool result = creatureRef->setMaster(masterRef.get());
	if (result && masterRef && creatureRef->getInstanceID() != masterRef->getInstanceID()) {
		updateCreatureInstance(creatureRef, masterRef->getInstanceID(), creatureRef->getPlayer() != nullptr);
	}

	pushBoolean(L, result);
	return 1;
}

int luaCreatureGetLight(lua_State* L)
{
	// creature:getLight()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	LightInfo lightInfo = creature->getCreatureLight();
	lua_pushinteger(L, lightInfo.level);
	lua_pushinteger(L, lightInfo.color);
	return 2;
}

int luaCreatureSetLight(lua_State* L)
{
	// creature:setLight(color, level)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	LightInfo light;
	light.color = getInteger<uint8_t>(L, 2);
	light.level = getInteger<uint8_t>(L, 3);
	creature->setCreatureLight(light);
	g_game.changeLight(creature);
	pushBoolean(L, true);
	return 1;
}

int luaCreatureGetSpeed(lua_State* L)
{
	// creature:getSpeed()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetSpeed(lua_State* L)
{
	// creature:setSpeed(speed)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	int32_t speed = getInteger<int32_t>(L, 2);
	g_game.setCreatureSpeed(creature, speed);
	pushBoolean(L, true);
	return 1;
}

int luaCreatureGetBaseSpeed(lua_State* L)
{
	// creature:getBaseSpeed()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getBaseSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureChangeSpeed(lua_State* L)
{
	// creature:changeSpeed(delta)
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	int32_t delta = getInteger<int32_t>(L, 2);
	g_game.changeSpeed(creature, delta);
	pushBoolean(L, true);
	return 1;
}

int luaCreatureSetDropLoot(lua_State* L)
{
	// creature:setDropLoot(doDrop)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setDropLoot(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetSkillLoss(lua_State* L)
{
	// creature:setSkillLoss(skillLoss)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setSkillLoss(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetPosition(lua_State* L)
{
	// creature:getPosition()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushPosition(L, creature->getPosition(), 0, creature->getInstanceID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetTile(lua_State* L)
{
	// creature:getTile()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const Tile* tile = creature->getTile();
	if (tile) {
		pushUserdata<const Tile>(L, tile);
		setMetatable(L, -1, "Tile");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetDirection(lua_State* L)
{
	// creature:getDirection()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getDirection());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetDirection(lua_State* L)
{
	// creature:setDirection(direction)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		pushBoolean(L, g_game.internalCreatureTurn(creature, getInteger<Direction>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetHealth(lua_State* L)
{
	// creature:getHealth()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getHealth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetHealth(lua_State* L)
{
	// creature:setHealth(health[, actor = nil])
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	auto health = getInteger<int32_t>(L, 2);
	if (health > 0) {
		creature->setHealth(health);
		g_game.addCreatureHealth(creature);
	} else {
		Creature* attacker = getCreature(L, 3);
		std::shared_ptr<Creature> attackerRef;
		if (attacker) {
			attackerRef = g_game.getCreatureSharedRef(attacker);
			if (!attackerRef) {
				pushBoolean(L, false);
				return 1;
			}
		}
		creature->drainHealth(std::move(attackerRef), creature->getHealth());
	}

	if (!creature->isDead()) {
		if (dynamic_cast<Player*>(creature) != nullptr) {
			static_cast<Player*>(creature)->sendStats();
		}
	}

	pushBoolean(L, true);
	return 1;
}

int luaCreatureAddHealth(lua_State* L)
{
	// creature:addHealth(healthChange)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	CombatDamage damage;
	damage.primary.value = getInteger<int32_t>(L, 2);
	if (damage.primary.value >= 0) {
		damage.primary.type = COMBAT_HEALING;
	} else {
		damage.primary.type = COMBAT_UNDEFINEDDAMAGE;
	}
	pushBoolean(L, g_game.combatChangeHealth(nullptr, creature, damage));
	return 1;
}

int luaCreatureGetMaxHealth(lua_State* L)
{
	// creature:getMaxHealth()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getMaxHealth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetMaxHealth(lua_State* L)
{
	// creature:setMaxHealth(maxHealth)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	creature->setMaxHealth(getInteger<uint32_t>(L, 2));
	creature->setHealth(creature->getHealth());
	g_game.addCreatureHealth(creature);

	Player* player = creature->getPlayer();
	if (player) {
		player->sendStats();
	}
	pushBoolean(L, true);
	return 1;
}

int luaCreatureSetHiddenHealth(lua_State* L)
{
	// creature:setHiddenHealth(hide)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setHiddenHealth(getBoolean(L, 2));
		g_game.addCreatureHealth(creature);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetMovementBlocked(lua_State* L)
{
	// creature:setMovementBlocked(state)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setMovementBlocked(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetSkull(lua_State* L)
{
	// creature:getSkull()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getSkull());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetSkull(lua_State* L)
{
	// creature:setSkull(skull)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setSkull(getInteger<Skulls_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetEmblem(lua_State* L)
{
	// creature:getEmblem()
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getEmblem());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetEmblem(lua_State* L)
{
	// creature:setEmblem(emblem)
	Creature* creature = getUserdata<Creature>(L, 1);
	GuildEmblems_t emblem = static_cast<GuildEmblems_t>(getInteger<int32_t>(L, 2));
	if (creature) {
		creature->setGuildEmblem(emblem);
		pushBoolean(L, true);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int luaCreatureGetOutfit(lua_State* L)
{
	// creature:getOutfit()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		pushOutfit(L, creature->getCurrentOutfit());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetOutfit(lua_State* L)
{
	// creature:setOutfit(outfit)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (creature) {
		creature->setDefaultOutfit(getOutfit(L, 2));
		g_game.internalCreatureChangeOutfit(creature, creature->getDefaultOutfit());
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetCondition(lua_State* L)
{
	// creature:getCondition(conditionType[, conditionId = CONDITIONID_COMBAT[, subId = 0]])
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	ConditionType_t conditionType = getInteger<ConditionType_t>(L, 2);
	ConditionId_t conditionId = getInteger<ConditionId_t>(L, 3, CONDITIONID_COMBAT);
	uint32_t subId = getInteger<uint32_t>(L, 4, 0);

	Condition_ptr condition = creature->getCondition(conditionType, conditionId, subId);
	if (condition) {
		pushSharedPtr(L, std::move(condition));
		setMetatable(L, -1, "Condition");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureAddCondition(lua_State* L)
{
	// creature:addCondition(condition[, force = false])
	Creature* creature = getUserdata<Creature>(L, 1);
	Condition* condition = getSharedUserdata<Condition>(L, 2);
	if (creature && condition) {
		bool force = getBoolean(L, 3, false);
		pushBoolean(L, creature->addCondition(condition->clone(), force));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureRemoveCondition(lua_State* L)
{
	// creature:removeCondition(conditionType[, conditionId = CONDITIONID_COMBAT[, subId = 0[, force = false]]])
	// creature:removeCondition(condition[, force = false])
	Creature* const creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	Condition_ptr creatureCondition;

	bool force = false;

	if (isUserdata(L, 2)) {
		const Condition* const condition = getSharedUserdata<Condition>(L, 2);
		// isUserdata() only says argument 2 is some userdata, not that it is a
		// Condition. getSharedUserdata() type-checks and returns nullptr on a mismatch,
		// so passing any other userdata here reached this dereference.
		if (!condition) {
			lua_pushnil(L);
			return 1;
		}

		const ConditionType_t conditionType = condition->getType();
		const ConditionId_t conditionId = condition->getId();
		const uint32_t subId = condition->getSubId();
		creatureCondition = creature->getCondition(conditionType, conditionId, subId);
		force = getBoolean(L, 3, false);
	} else {
		const ConditionType_t conditionType = getNumber<ConditionType_t>(L, 2);
		const ConditionId_t conditionId = getNumber<ConditionId_t>(L, 3, CONDITIONID_COMBAT);
		const uint32_t subId = getNumber<uint32_t>(L, 4, 0);
		creatureCondition = creature->getCondition(conditionType, conditionId, subId);
		force = getBoolean(L, 5, false);
	}

	if (creatureCondition) {
		creature->removeCondition(creatureCondition, force);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureHasCondition(lua_State* L)
{
	// creature:hasCondition(conditionType[, subId = 0])
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	ConditionType_t conditionType = getInteger<ConditionType_t>(L, 2);
	uint32_t subId = getInteger<uint32_t>(L, 3, 0);
	pushBoolean(L, creature->hasCondition(conditionType, subId));
	return 1;
}

int luaCreatureIsImmune(lua_State* L)
{
	// creature:isImmune(condition or conditionType)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (isInteger(L, 2)) {
		pushBoolean(L, creature->isImmune(getInteger<ConditionType_t>(L, 2)));
	} else if (Condition* condition = getSharedUserdata<Condition>(L, 2)) {
		pushBoolean(L, creature->isImmune(condition->getType()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureRemove(lua_State* L)
{
	// creature:remove()
	// Creature.remove(x) is reachable with any userdata from plain Lua: only a
	// genuine creature handle (its own token) may be written through.
	Creature** creaturePtr =
	    getCreatureLifetimeToken(L, 1) ? static_cast<Creature**>(lua_touserdata(L, 1)) : nullptr;
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creaturePtr || !creature) {
		if (creaturePtr) {
			*creaturePtr = nullptr;
		}
		lua_pushnil(L);
		return 1;
	}

	if (creature->isRemoved()) {
		*creaturePtr = nullptr;
		pushBoolean(L, false);
		return 1;
	}

	// kickPlayer() runs logout callbacks (Lua) before the removal itself; keep
	// the object alive for the whole call no matter what those callbacks do.
	const auto keepAlive = creature->asCreature();

	if (Player* player = dynamic_cast<Player*>(creature)) {
		player->kickPlayer(true);
	} else {
		g_game.removeCreature(creature);
	}

	// Always invalidate, as before the cache: a removal can be deferred (e.g.
	// kickPlayer while the player's persistence is quarantined), and the
	// handle must not keep working meanwhile. With the userdata cache this
	// handle may be shared; a nulled entry is stale, so the next push of a
	// creature that did not leave gets a fresh handle.
	*creaturePtr = nullptr;
	pushBoolean(L, true);
	return 1;
}

int luaCreatureTeleportTo(lua_State* L)
{
	// creature:teleportTo(position[, pushMovement = false[, magicEffect = CONST_ME_TELEPORT]])
	// Also accepts creature:teleportTo(position, magicEffect) for compatibility with doTeleportThing(uid, pos, effect).
	bool pushMovement = false;
	MagicEffectClasses magicEffect = CONST_ME_TELEPORT;
	if (isBoolean(L, 3)) {
		pushMovement = getBoolean(L, 3, false);
		magicEffect = getInteger<MagicEffectClasses>(L, 4, CONST_ME_TELEPORT);
	} else if (isInteger(L, 3)) {
		magicEffect = getInteger<MagicEffectClasses>(L, 3, CONST_ME_TELEPORT);
	}

	const Position& position = getPosition(L, 2);
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const Position oldPosition = creature->getPosition();
	if (g_game.internalTeleport(creature, position, pushMovement, 0, magicEffect) != RETURNVALUE_NOERROR) {
		pushBoolean(L, false);
		return 1;
	}

	if (pushMovement) {
		if (oldPosition.x == position.x) {
			if (oldPosition.y < position.y) {
				g_game.internalCreatureTurn(creature, DIRECTION_SOUTH);
			} else {
				g_game.internalCreatureTurn(creature, DIRECTION_NORTH);
			}
		} else if (oldPosition.x > position.x) {
			g_game.internalCreatureTurn(creature, DIRECTION_WEST);
		} else if (oldPosition.x < position.x) {
			g_game.internalCreatureTurn(creature, DIRECTION_EAST);
		}
	}
	pushBoolean(L, true);
	return 1;
}

int luaCreatureSay(lua_State* L)
{
	// creature:say(text[, type = TALKTYPE_MONSTER_SAY[, ghost = false[, targets = {}[, position]]]])
	int parameters = lua_gettop(L);

	Position position;
	if (parameters >= 6) {
		position = getPosition(L, 6);
		if (!position.x || !position.y) {
			reportErrorFunc(L, "Invalid position specified.");
			pushBoolean(L, false);
			return 1;
		}
	}

	bool ghost = getBoolean(L, 4, false);

	SpeakClasses type = getInteger<SpeakClasses>(L, 3, TALKTYPE_MONSTER_SAY);
	const std::string& text = getString(L, 2);
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	SpectatorVec spectators;
	if (parameters >= 5) {
		getSpectators<Creature>(L, 5, spectators);
	}

	// Prevent infinity echo on event onHear
	bool echo =
	    LuaScriptInterface::getScriptEnv()->getScriptId() == g_events->getScriptId(EventInfoId::CREATURE_ONHEAR);

	if (position.x != 0) {
		pushBoolean(L, g_game.internalCreatureSay(creature, type, text, ghost, &spectators, &position, echo));
	} else {
		pushBoolean(L, g_game.internalCreatureSay(creature, type, text, ghost, &spectators, nullptr, echo));
	}
	return 1;
}

int luaCreatureGetDamageMap(lua_State* L)
{
	// creature:getDamageMap()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const auto& damageMap = creature->getDamageMapSnapshot();
	lua_createtable(L, damageMap.size(), 0);
	for (const auto& damageEntry : damageMap) {
		lua_createtable(L, 0, 2);
		setField(L, "total", damageEntry.second.total);
		setField(L, "ticks", damageEntry.second.ticks);
		lua_rawseti(L, -2, damageEntry.first);
	}
	return 1;
}

int luaCreatureGetSummons(lua_State* L)
{
	// creature:getSummons()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	lua_createtable(L, creature->getSummonCount(), 0);

	int index = 0;
	for (const auto& summonRef : creature->getSummons()) {
		auto summon = summonRef.lock();
		if (!summon) {
			continue;
		}

		pushUserdata<Creature>(L, summon.get());
		setCreatureMetatable(L, -1, summon.get());
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int luaCreatureGetDescription(lua_State* L)
{
	// creature:getDescription(distance)
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		int32_t distance = getInteger<int32_t>(L, 2);
		pushString(L, creature->getDescription(distance));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetPathTo(lua_State* L)
{
	// creature:getPathTo(pos[, minTargetDist = 0[, maxTargetDist = 1[, fullPathSearch = true[, clearSight = true[,
	// maxSearchDist = 0]]]]])
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const Position& position = getPosition(L, 2);

	FindPathParams fpp;
	fpp.minTargetDist = getInteger<int32_t>(L, 3, 0);
	fpp.maxTargetDist = getInteger<int32_t>(L, 4, 1);
	fpp.fullPathSearch = getBoolean(L, 5, fpp.fullPathSearch);
	fpp.clearSight = getBoolean(L, 6, fpp.clearSight);
	fpp.maxSearchDist = getInteger<int32_t>(L, 7, fpp.maxSearchDist);

	std::vector<Direction> dirList;
	if (creature->getPathTo(position, dirList, fpp)) {
		lua_createtable(L, dirList.size(), 0);

		int index = 1;
		for (auto it = dirList.rbegin(); it != dirList.rend(); ++it) {
			lua_pushinteger(L, *it);
			lua_rawseti(L, -2, index++);
		}
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int luaCreatureMove(lua_State* L)
{
	// creature:move(direction)
	// creature:move(tile[, flags = 0])
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (isInteger(L, 2)) {
		Direction direction = getInteger<Direction>(L, 2);
		if (direction > DIRECTION_LAST) {
			lua_pushnil(L);
			return 1;
		}
		lua_pushinteger(L, g_game.internalMoveCreature(creature, direction, FLAG_NOLIMIT));
	} else {
		Tile* tile = getUserdata<Tile>(L, 2);
		if (!tile) {
			lua_pushnil(L);
			return 1;
		}
		lua_pushinteger(L, g_game.internalMoveCreature(*creature, *tile, getInteger<uint32_t>(L, 3)));
	}
	return 1;
}

int luaCreatureGetZone(lua_State* L)
{
	// creature:getZone()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getZone());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetZoneIds(lua_State* L)
{
	// creature:getZoneIds()
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const auto& zoneIds = creature->getZoneIds();
	lua_createtable(L, static_cast<int>(zoneIds.size()), 0);

	int index = 0;
	for (ZoneId zoneId : zoneIds) {
		lua_pushinteger(L, zoneId);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int luaCreatureGetStorageValue(lua_State* L)
{
	// creature:getStorageValue(key[, defaultValue = 0])
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t key = getInteger<uint32_t>(L, 2);
	const auto& value = creature->getStorageValue(key);
	if (value) {
		lua_pushinteger(L, value.value());
	} else if (isInteger(L, 3)) {
		lua_pushinteger(L, getInteger<int64_t>(L, 3));
	} else {
		lua_pushinteger(L, -1);
	}
	return 1;
}

int luaCreatureSetStorageValue(lua_State* L)
{
	// creature:setStorageValue(key, value)
	Creature* creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (!isInteger(L, 2)) {
		reportErrorFunc(L, "Invalid storage key.");
		lua_pushnil(L);
		return 1;
	}

	uint32_t key = getInteger<uint32_t>(L, 2);
	if (isInteger(L, 3)) {
		int64_t value = getInteger<int64_t>(L, 3);
		creature->setStorageValue(key, value);
	} else {
		creature->setStorageValue(key, std::nullopt);
	}

	pushBoolean(L, true);
	return 1;
}

int luaCreatureSendCreatureSquare(lua_State* L)
{
	// creature:sendCreatureSquare(color[, players = {}])
	const Creature* creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		SpectatorVec spectators;
		if (lua_gettop(L) >= 3) {
			getSpectators<Player>(L, 3, spectators);
		} else {
			g_game.map.getSpectators(spectators, creature->getPosition(), false, true);
		}

		for (const auto& spectator : spectators) {
			Player* player = spectator ? spectator->getPlayer() : nullptr;
			if (!player) {
				continue;
			}
			player->sendCreatureSquare(creature, getInteger<SquareColor_t>(L, 2));
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureGetInstanceId(lua_State *L)
{
	// creature:getInstanceId()
	const Creature *creature = getUserdata<const Creature>(L, 1);
	if (creature) {
		lua_pushinteger(L, creature->getInstanceID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int luaCreatureSetInstanceId(lua_State *L)
{
	// creature:setInstanceId(id)
	Creature *creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t instanceId = getInteger<uint32_t>(L, 2);

	auto creatureRef = g_game.getCreatureSharedRef(creature);
	if (!creatureRef) {
		pushBoolean(L, false);
		return 1;
	}

	updateCreatureInstance(creatureRef, instanceId, true);
	lua_pushboolean(L, true);
	return 1;
}

int luaCreatureSetInstanceIdRaw(lua_State *L)
{
	// creature:setInstanceIdRaw(id)
	// Same as setInstanceId but WITHOUT refreshWorldView.
	// Use when a teleportTo() follows immediately (avoids double map refresh).
	Creature *creature = getUserdata<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t instanceId = getInteger<uint32_t>(L, 2);

	auto creatureRef = g_game.getCreatureSharedRef(creature);
	if (!creatureRef) {
		pushBoolean(L, false);
		return 1;
	}

	updateCreatureInstance(creatureRef, instanceId, false);
	// NO refreshWorldView here — caller is responsible (typically via teleportTo).

	lua_pushboolean(L, true);
	return 1;
}
} // namespace

int LuaScriptInterface::luaCreatureGC(lua_State* L)
{
	// debug.setmetatable can give this finalizer to a userdata of any size:
	// write only into a genuine creature handle. A handle whose token was
	// detached is already rejected by every validation.
	CreatureLifetimeToken* token = getCreatureLifetimeToken(L, 1);
	if (!token) {
		return 0;
	}
	*static_cast<Creature**>(lua_touserdata(L, 1)) = nullptr;

	// The lifetime token owns its weak_ptr and has its own finalizer
	// (_tfs_creature_lifetime.__gc). Resetting it here only makes the handle
	// invalid immediately; it is idempotent and never ends the token's lifetime,
	// so a repeated finalizer or a later finalizer that still reaches the token
	// sees an empty reference, not a destroyed object.
	token->ref.reset();
	return 0;
}

int luaCreatureSetIcon(lua_State* L)
{
	// creature:setIcon(key, category, iconId, count)
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		Lua::pushBoolean(L, false);
		return 1;
	}

	std::string key = Lua::getString(L, 2);
	CreatureIconCategory_t category = Lua::getInteger<CreatureIconCategory_t>(L, 3);
	if (category != CreatureIconCategory_Quests && category != CreatureIconCategory_Modifications) {
		reportErrorFunc(L, "setIcon: category must be CreatureIconCategory_Quests (0) or CreatureIconCategory_Modifications (1)");
		Lua::pushBoolean(L, false);
		return 1;
	}
	uint8_t iconId = Lua::getInteger<uint8_t>(L, 4);
	uint16_t count = Lua::getInteger<uint16_t>(L, 5, 0);

	CreatureIcon icon;
	if (category == CreatureIconCategory_Modifications) {
		icon = CreatureIcon(static_cast<CreatureIconModifications_t>(iconId), count);
	} else {
		icon = CreatureIcon(static_cast<CreatureIconQuests_t>(iconId), count);
	}

	creature->setIcon(key, icon);
	Lua::pushBoolean(L, true);
	return 1;
}

int luaCreatureRemoveIcon(lua_State* L)
{
	// creature:removeIcon(key)
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		Lua::pushBoolean(L, false);
		return 1;
	}

	std::string key = Lua::getString(L, 2);
	creature->removeIcon(key);
	Lua::pushBoolean(L, true);
	return 1;
}

int luaCreatureGetIcons(lua_State* L)
{
	// creature:getIcons() -> returns table of { key, category, iconId, count }
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const auto& icons = creature->getIcons();
	lua_newtable(L);
	int index = 1;
	for (const auto& icon : icons) {
		if (!icon.isSet()) {
			continue;
		}
		lua_newtable(L);
		lua_pushinteger(L, static_cast<int32_t>(icon.category));
		lua_setfield(L, -2, "category");
		lua_pushinteger(L, icon.serialize());
		lua_setfield(L, -2, "iconId");
		lua_pushinteger(L, icon.count);
		lua_setfield(L, -2, "count");
		lua_rawseti(L, -2, index++);
	}
	return 1;
}

int luaCreatureClearIcons(lua_State* L)
{
	// creature:clearIcons()
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		Lua::pushBoolean(L, false);
		return 1;
	}
	creature->clearIcons();
	Lua::pushBoolean(L, true);
	return 1;
}

int luaCreatureChangeTargetDistance(lua_State* L)
{
	// creature:changeTargetDistance(distance, duration)
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		Lua::pushBoolean(L, false);
		return 1;
	}

	Monster* monster = creature->getMonster();
	if (!monster) {
		Lua::pushBoolean(L, false);
		return 1;
	}

	const int32_t distance = getInteger<int32_t>(L, 2);
	const int32_t duration = getInteger<int32_t>(L, 3);
	monster->changeTargetDistance(distance, duration);
	Lua::pushBoolean(L, true);
	return 1;
}

int luaCreatureSendCreatureIcon(lua_State* L)
{
	// creature:sendCreatureIcon() — send icon update to all spectators
	Creature* creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, LuaScriptInterface::getErrorDesc(LuaErrorCode::CREATURE_NOT_FOUND));
		Lua::pushBoolean(L, false);
		return 1;
	}

	creature->iconChanged();
	Lua::pushBoolean(L, true);
	return 1;
}

void LuaScriptInterface::registerCreature()
{
	// Creature
	registerClass("Creature", "", luaCreatureCreate);
	registerMetaMethod("Creature", "__eq", LuaScriptInterface::luaUserdataCompare);
	registerMetaMethod("Creature", "__gc", LuaScriptInterface::luaCreatureGC);

	registerMethod("Creature", "getEvents", luaCreatureGetEvents);
	registerMethod("Creature", "registerEvent", luaCreatureRegisterEvent);
	registerMethod("Creature", "unregisterEvent", luaCreatureUnregisterEvent);

	registerMethod("Creature", "isRemoved", luaCreatureIsRemoved);
	registerMethod("Creature", "isCreature", luaCreatureIsCreature);
	registerMethod("Creature", "isInGhostMode", luaCreatureIsInGhostMode);
	registerMethod("Creature", "isHealthHidden", luaCreatureIsHealthHidden);
	registerMethod("Creature", "isMovementBlocked", luaCreatureIsMovementBlocked);
	registerMethod("Creature", "isImmune", luaCreatureIsImmune);

	registerMethod("Creature", "canSee", luaCreatureCanSee);
	registerMethod("Creature", "canSeeCreature", luaCreatureCanSeeCreature);
	registerMethod("Creature", "canSeeGhostMode", luaCreatureCanSeeGhostMode);
	registerMethod("Creature", "canSeeInvisibility", luaCreatureCanSeeInvisibility);

	registerMethod("Creature", "getParent", luaCreatureGetParent);

	registerMethod("Creature", "getId", luaCreatureGetId);
	registerMethod("Creature", "getName", luaCreatureGetName);

	registerMethod("Creature", "getTarget", luaCreatureGetTarget);
	registerMethod("Creature", "setTarget", luaCreatureSetTarget);
	registerMethod("Creature", "changeTargetDistance", luaCreatureChangeTargetDistance);

	registerMethod("Creature", "getFollowCreature", luaCreatureGetFollowCreature);
	registerMethod("Creature", "setFollowCreature", luaCreatureSetFollowCreature);

	registerMethod("Creature", "getMaster", luaCreatureGetMaster);
	registerMethod("Creature", "setMaster", luaCreatureSetMaster);

	registerMethod("Creature", "getLight", luaCreatureGetLight);
	registerMethod("Creature", "setLight", luaCreatureSetLight);

	registerMethod("Creature", "getSpeed", luaCreatureGetSpeed);
	registerMethod("Creature", "setSpeed", luaCreatureSetSpeed);
	registerMethod("Creature", "getBaseSpeed", luaCreatureGetBaseSpeed);
	registerMethod("Creature", "changeSpeed", luaCreatureChangeSpeed);

	registerMethod("Creature", "setDropLoot", luaCreatureSetDropLoot);
	registerMethod("Creature", "setSkillLoss", luaCreatureSetSkillLoss);

	registerMethod("Creature", "getPosition", luaCreatureGetPosition);
	registerMethod("Creature", "getTile", luaCreatureGetTile);
	registerMethod("Creature", "getDirection", luaCreatureGetDirection);
	registerMethod("Creature", "setDirection", luaCreatureSetDirection);

	registerMethod("Creature", "getHealth", luaCreatureGetHealth);
	registerMethod("Creature", "setHealth", luaCreatureSetHealth);
	registerMethod("Creature", "addHealth", luaCreatureAddHealth);
	registerMethod("Creature", "getMaxHealth", luaCreatureGetMaxHealth);
	registerMethod("Creature", "setMaxHealth", luaCreatureSetMaxHealth);
	registerMethod("Creature", "setHiddenHealth", luaCreatureSetHiddenHealth);
	registerMethod("Creature", "setMovementBlocked", luaCreatureSetMovementBlocked);

	registerMethod("Creature", "getSkull", luaCreatureGetSkull);
	registerMethod("Creature", "setSkull", luaCreatureSetSkull);

	registerMethod("Creature", "getEmblem", luaCreatureGetEmblem);
	registerMethod("Creature", "setEmblem", luaCreatureSetEmblem);

	registerMethod("Creature", "getOutfit", luaCreatureGetOutfit);
	registerMethod("Creature", "setOutfit", luaCreatureSetOutfit);

	registerMethod("Creature", "getCondition", luaCreatureGetCondition);
	registerMethod("Creature", "addCondition", luaCreatureAddCondition);
	registerMethod("Creature", "removeCondition", luaCreatureRemoveCondition);
	registerMethod("Creature", "hasCondition", luaCreatureHasCondition);

	registerMethod("Creature", "remove", luaCreatureRemove);
	registerMethod("Creature", "teleportTo", luaCreatureTeleportTo);
	registerMethod("Creature", "say", luaCreatureSay);

	registerMethod("Creature", "getDamageMap", luaCreatureGetDamageMap);

	registerMethod("Creature", "getSummons", luaCreatureGetSummons);

	registerMethod("Creature", "getDescription", luaCreatureGetDescription);

	registerMethod("Creature", "getPathTo", luaCreatureGetPathTo);
	registerMethod("Creature", "move", luaCreatureMove);

	registerMethod("Creature", "getZone", luaCreatureGetZone);
	registerMethod("Creature", "getZoneIds", luaCreatureGetZoneIds);

	registerMethod("Creature", "getStorageValue", luaCreatureGetStorageValue);
	registerMethod("Creature", "setStorageValue", luaCreatureSetStorageValue);

	registerMethod("Creature", "sendCreatureSquare", luaCreatureSendCreatureSquare);

	registerMethod("Creature", "getInstanceId", luaCreatureGetInstanceId);
	registerMethod("Creature", "setInstanceId", luaCreatureSetInstanceId);
	registerMethod("Creature", "setInstanceIdRaw", luaCreatureSetInstanceIdRaw);

	registerMethod("Creature", "setIcon", luaCreatureSetIcon);
	registerMethod("Creature", "removeIcon", luaCreatureRemoveIcon);
	registerMethod("Creature", "clearIcons", luaCreatureClearIcons);
	registerMethod("Creature", "getIcons", luaCreatureGetIcons);
	registerMethod("Creature", "sendCreatureIcon", luaCreatureSendCreatureIcon);
}
