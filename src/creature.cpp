// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "creature.h"

#include "configmanager.h"
#include "events.h"
#include "event_schedule.h"
#include "game.h"
#include "monster.h"
#include "performance_metrics.h"
#include "player.h"
#include "scheduler.h"
#include "scriptmanager.h"
#include "bestiary_charm.h"
#include "echo_raid.h"
#include "instance_utils.h"
#include "tools.h"
#include "unjustifiedkills.h"

extern Game g_game;

namespace {

std::shared_ptr<Creature> getSharedCreature(Creature* creature)
{
	return creature ? creature->weak_from_this().lock() : nullptr;
}

} // namespace

std::unordered_set<const Creature*>& Creature::getLiveCreatures()
{
	static auto* liveCreatures = new std::unordered_set<const Creature*>();
	return *liveCreatures;
}

std::shared_mutex& Creature::getLiveCreaturesMutex()
{
	static auto* liveCreaturesMutex = new std::shared_mutex();
	return *liveCreaturesMutex;
}

Creature::Creature()
{
	{
		std::unique_lock lock(getLiveCreaturesMutex());
		getLiveCreatures().insert(this);
	}
	onIdleStatus();
}

Creature::~Creature()
{
	{
		std::unique_lock lock(getLiveCreaturesMutex());
		getLiveCreatures().erase(this);
	}

	attackedCreature.reset();
	followCreature.reset();
	removeMaster();

	SummonList summonRefs;
	summonRefs.swap(summons);
	for (const auto& summonRef : summonRefs) {
		if (auto summon = summonRef.lock()) {
			summon->setAttackedCreature(nullptr);
			summon->removeMaster();
		}
	}

	conditions.clear();

	// clear damage for prevent memory leak
	damageMap.clear();

	// clear events list to prevent memory leak
	eventsList.clear();
}

void Creature::setInstanceID(uint32_t id)
{
	const uint32_t oldInstanceId = getInstanceID();
	if (oldInstanceId == id) {
		return;
	}

	Tile* tile = getTile();
	if (!tile || isRemoved()) {
		Thing::setInstanceID(id);
		return;
	}

	auto self = weak_from_this().lock();
	if (!self) {
		Thing::setInstanceID(id);
		return;
	}

	SpectatorVec oldSpectators;
	g_game.map.getSpectators(oldSpectators, getPosition(), true);
	Thing::setInstanceID(id);
	for (const auto& spectator : oldSpectators.monsters()) {
		if (spectator.get() != this && spectator->compareInstance(oldInstanceId)) {
			if (Monster* monster = spectator->getMonster()) {
				monster->onCreatureInstanceChange(this, false);
			}
		}
	}

	if (isRemoved()) {
		return;
	}

	if (Monster* monster = getMonster()) {
		monster->onCreatureInstanceChange(this, true);
	}

	SpectatorVec newSpectators;
	g_game.map.getSpectators(newSpectators, getPosition(), true);
	for (const auto& spectator : newSpectators.monsters()) {
		if (spectator.get() != this && spectator->compareInstance(id)) {
			if (Monster* monster = spectator->getMonster()) {
				monster->onCreatureInstanceChange(this, true);
			}
		}
	}
}

bool Creature::canSee(const Position& myPos, const Position& pos, int32_t viewRangeX, int32_t viewRangeY)
{
	if (myPos.z <= 7) {
		// we are on ground level or above (7 -> 0)
		// view is from current floor ±2, capped within 0-7
		if (pos.z > 7 || myPos.getDistanceZ(pos) > 2) {
			return false;
		}
	} else if (myPos.z >= 8) {
		// we are underground (8 -> 15)
		// we can't see floors above 8
		if (pos.z < 8) {
			return false;
		}

		// view is +/- 2 from the floor we stand on
		if (myPos.getDistanceZ(pos) > 2) {
			return false;
		}
	}

	int32_t offsetz = myPos.getOffsetZ(pos);
	return (pos.getX() >= myPos.getX() - viewRangeX + offsetz) && (pos.getX() <= myPos.getX() + viewRangeX + offsetz) &&
	       (pos.getY() >= myPos.getY() - viewRangeY + offsetz) && (pos.getY() <= myPos.getY() + viewRangeY + offsetz);
}

bool Creature::canSee(const Position& pos) const
{
	return canSee(getPosition(), pos, Map::maxViewportX, Map::maxViewportY);
}

bool Creature::canSeeCreature(const Creature* creature) const
{
	if (!creature) {
		return false;
	}

	if (getInstanceID() != creature->getInstanceID()) {
		return false;
	}

	if (!canSeeGhostMode(creature) && creature->isInGhostMode()) {
		return false;
	}

	if (!canSeeInvisibility() && creature->isInvisible()) {
		return false;
	}
	return true;
}

void Creature::setSkull(Skulls_t newSkull)
{
	skull = newSkull;
	g_game.updateCreatureSkull(this);
}

void Creature::setGuildEmblem(GuildEmblems_t newEmblem)
{
	emblem = newEmblem;
	g_game.updateCreatureEmblem(this);
}

void Creature::setSkillLoss(bool _skillLoss) { skillLoss = _skillLoss; }

int64_t Creature::getTimeSinceLastMove() const
{
	if (lastStep) {
		return OTSYS_TIME() - lastStep;
	}
	return std::numeric_limits<int64_t>::max();
}

int32_t Creature::getWalkDelay(Direction dir) const
{
	if (lastStep == 0) {
		return 0;
	}

	int64_t ct = OTSYS_TIME();
	int64_t stepDuration = getStepDuration(dir);
	return stepDuration - (ct - lastStep);
}

int32_t Creature::getWalkDelay() const
{
	// Used for auto-walking
	if (lastStep == 0) {
		return 0;
	}

	int64_t ct = OTSYS_TIME();
	int64_t stepDuration = getStepDuration();
	return stepDuration - (ct - lastStep);
}

void Creature::onThink(uint32_t interval)
{
	if (auto fc = followCreature.lock()) {
		auto masterCreature = master.lock();
		if (fc->isRemoved() || (masterCreature.get() != fc.get() && !canSeeCreature(fc.get()))) {
			onCreatureDisappear(fc.get(), false);
		}
	}

	if (auto ac = attackedCreature.lock()) {
		auto masterCreature = master.lock();
		if (ac->isRemoved() || (masterCreature.get() != ac.get() && !canSeeCreature(ac.get()))) {
			onCreatureDisappear(ac.get(), false);
		}
	}

	blockTicks += interval;
	if (blockTicks >= 1000) {
		blockCount = std::min<uint32_t>(blockCount + 1, 2);
		blockTicks = 0;
	}

	if (!followCreature.expired()) {
		walkUpdateTicks += interval;
		if (forceUpdateFollowPath || walkUpdateTicks >= 2000) {
			walkUpdateTicks = 0;
			// Adjacent stationary melee already arrived. Movement, losing the target,
			// forced refreshes and all other modes still drive the existing callbacks.
			bool arrived = false;
			if (ConfigManager::getBoolean(ConfigManager::MONSTER_EVENT_FOLLOW) && !forceUpdateFollowPath &&
			    hasFollowPath && listWalkDir.empty()) {
				auto* monster = getMonster();
				auto goal = followCreature.lock();
				arrived = monster && goal && !isSummon() && !monster->isFleeing() &&
				          monster->getEffectiveTargetDistance() == 1 && goal == attackedCreature.lock() &&
				          !goal->isDead() && !goal->isRemoved() && goal->getInstanceID() == getInstanceID() &&
				          position != goal->getPosition() && position.isInRange(goal->getPosition(), 1, 1, 0) &&
				          monster->isTarget(goal.get()) &&
				          g_game.isSightClear(position, goal->getPosition(), true, getInstanceID());
			}
			if (!arrived) {
				requestFollowPathUpdate();
			}
		}
	}

	// scripting event - onThink
	const CreatureEventList& thinkEvents = getCreatureEvents(CREATURE_EVENT_THINK);
	for (CreatureEvent* thinkEvent : thinkEvents) {
		thinkEvent->executeOnThink(this, interval);
	}
}

void Creature::onAttacking(uint32_t interval)
{
	PerformanceScope performanceScope(PerformanceMetric::CreatureOnAttacking);
	// OPTIMIZATION: Removed redundant isDead/isRemoved checks.
	// checkCreatures() already validates creature state before calling this.

	auto attacked = attackedCreature.lock();
	if (!attacked) {
		return;
	}

	if (attacked->isRemoved()) {
		setAttackedCreature(nullptr);
		return;
	}

	onAttacked();
	attacked->onAttacked();

	if (g_game.isSightClear(getPosition(), attacked->getPosition(), true)) {
		doAttacking(interval);
	}
}

void Creature::onIdleStatus()
{
	if (!isDead()) {
		damageMap.clear();
		lastAttacker.reset();
	}
}

void Creature::onWalk()
{
	// Completion, teleport or a speed change may stop this lineage and arm a
	// replacement from inside the callback. Do not overwrite that new event.
	const uint32_t generationAtEntry = walkGeneration;

	if (getWalkDelay() <= 0) {
		Direction dir;
		uint32_t flags = FLAG_IGNOREFIELDDAMAGE;
		if (getNextStep(dir, flags)) {
			ReturnValue ret;
			{
				struct PathStepScope {
					std::optional<PlannedPathStep>& active;
					std::optional<PlannedPathStep> previous;
					PathStepScope(std::optional<PlannedPathStep>& value, const Position& from, const Position& to) :
					    active(value), previous(value) { active = PlannedPathStep{from, to}; }
					~PathStepScope() { active = previous; }
				} stepScope(followingPathStep, getPosition(), getNextPosition(dir, getPosition()));
				ret = g_game.internalMoveCreature(this, dir, flags);
			}
			if (ret != RETURNVALUE_NOERROR) {
				if (Player* player = getPlayer()) {
					player->sendCancelMessage(ret);
					player->sendCancelWalk();
				}

				forceUpdateFollowPath = true;
			}
		} else {
			stopEventWalk();

			if (listWalkDir.empty()) {
				onWalkComplete();
			}
		}
	}

	if (cancelNextWalk) {
		listWalkDir.clear();
		onWalkAborted();
		cancelNextWalk = false;
	}

	if (walkGeneration == generationAtEntry && eventWalk != 0) {
		if (listWalkDir.empty() && !shouldScheduleWalkCompletion()) {
			stopEventWalk();
		} else {
			eventWalk = 0;
			addEventWalk();
		}
	}
}

void Creature::onWalk(Direction& dir)
{
	if (!hasCondition(CONDITION_DRUNK)) {
		return;
	}

	uint16_t rand = static_cast<uint16_t>(uniform_random(0, 399));
	if (rand / 4 > getDrunkenness()) {
		return;
	}

	dir = static_cast<Direction>(rand % 4);
	g_game.internalCreatureSay(this, TALKTYPE_MONSTER_SAY, "Hicks!", false);
}

bool Creature::getNextStep(Direction& dir, uint32_t&)
{
	if (listWalkDir.empty()) {
		return false;
	}

	dir = listWalkDir.back();
	listWalkDir.pop_back();
	onWalk(dir);
	return true;
}

void Creature::startAutoWalk()
{
	if (isMovementBlocked()) {
		if (auto player = getPlayer()) {
			player->sendCancelWalk();
		}
		return;
	}

	addEventWalk(listWalkDir.size() == 1);
}

void Creature::startAutoWalk(Direction direction)
{
	if (isMovementBlocked()) {
		if (auto player = getPlayer()) {
			player->sendCancelWalk();
		}
		return;
	}

	listWalkDir.clear();
	listWalkDir.push_back(direction);
	addEventWalk(true);
}

void Creature::startAutoWalk(const std::vector<Direction>& listDir)
{
	if (isMovementBlocked()) {
		if (auto player = getPlayer()) {
			player->sendCancelWalk();
		}
		return;
	}

	listWalkDir = listDir;
	addEventWalk(listWalkDir.size() == 1);
}

void Creature::addEventWalk(bool firstStep)
{
	cancelNextWalk = false;

	if (getStepSpeed() <= 0) {
		return;
	}

	if (eventWalk != 0) {
		return;
	}

	int64_t ticks = getEventStepTicks(firstStep);
	if (ticks <= 0) {
		return;
	}

	const uint32_t safeTicks = static_cast<uint32_t>(std::max<int64_t>(1, ticks));
	const uint32_t cid = getID();
	const uint32_t generation = walkGeneration;

	eventWalk = g_scheduler.addEvent(
	    createSchedulerTask(safeTicks, ([cid, generation]() { g_game.checkCreatureWalk(cid, generation); })));
}

void Creature::stopEventWalk()
{
	// Invalidate even if getNextStep() already cleared eventWalk: an in-flight
	// callback must not rearm over a replacement created by onWalkComplete().
	++walkGeneration;
	if (eventWalk != 0) {
		g_scheduler.stopEvent(eventWalk);
		eventWalk = 0;
	}
}

void Creature::onCreatureAppear(Creature* creature, bool isLogin)
{
	if (creature == this) {
		if (isLogin) {
			setLastPosition(getPosition());
		}
	}
}

void Creature::onRemoveCreature(Creature* creature, bool isLogout)
{
	(void)isLogout;
	onCreatureDisappear(creature, true);
}

void Creature::onCreatureDisappear(const Creature* creature, bool isLogout)
{
	if (auto attacked = attackedCreature.lock(); attacked.get() == creature) {
		setAttackedCreature(nullptr);
		onAttackedCreatureDisappear(isLogout);
	}

	if (auto follow = followCreature.lock(); follow.get() == creature) {
		setFollowCreature(nullptr);
		onFollowCreatureDisappear(isLogout);
	}
}

void Creature::onChangeZone(ZoneType_t zone)
{
	if (auto ac = attackedCreature.lock(); ac && zone == ZONE_PROTECTION) {
		onCreatureDisappear(ac.get(), false);
	}
}

void Creature::onAttackedCreatureChangeZone(ZoneType_t zone)
{
	if (zone == ZONE_PROTECTION) {
		if (auto ac = attackedCreature.lock()) {
			onCreatureDisappear(ac.get(), false);
		}
	}
}

void Creature::onCreatureMove(Creature* creature, const Tile* newTile, const Position& newPos, const Tile* oldTile,
                              const Position& oldPos, bool teleport)
{
	const bool plannedPathStep = creature == this && followingPathStep &&
	                             followingPathStep->from == oldPos && followingPathStep->to == newPos &&
	                             getPosition() == newPos;
	if (creature == this) {
		// Consume before invoking callbacks. Nested moves, including a later
		// replay of the same positions, must not inherit this step's permission.
		followingPathStep.reset();
		lastStep = OTSYS_TIME();
		lastStepCost = 1;

		if (!teleport) {
			if (oldPos.z != newPos.z) {
				// floor change extra cost
				lastStepCost = 2;
			} else if (newPos.getDistanceX(oldPos) >= 1 && newPos.getDistanceY(oldPos) >= 1) {
				// Diagonal extra cost. Protocol 8.60 clients (CIP and OTClient) animate a
				// diagonal step over three step durations, for players and monsters alike;
				// a shorter server step makes the next move cut that animation short.
				lastStepCost = 3;
			}
		} else {
			stopEventWalk();
		}

		if (!summons.empty()) {
			std::erase_if(summons, [](const std::weak_ptr<Creature>& summon) { return summon.expired(); });

			// check if any of our summons is out of range (+/- 2 floors or 30 tiles away)
			std::forward_list<Creature*> despawnList;
			for (const auto& summonRef : summons) {
				auto summon = summonRef.lock();
				if (!summon) {
					continue;
				}

				const Position& pos = summon->getPosition();
				if (newPos.getDistanceZ(pos) > 2 || std::max(newPos.getDistanceX(pos), newPos.getDistanceY(pos)) > 30) {
					const Monster* summonMonster = summon->getMonster();
					const bool canTeleportPlayerSummon = ConfigManager::getBoolean(ConfigManager::TELEPORT_SUMMON) ||
					                                     (summonMonster && summonMonster->isFamiliar());
					if (getPlayer() && canTeleportPlayerSummon) {
						summon->setInstanceID(getInstanceID());
						g_game.internalTeleport(summon.get(), newPos, false, 0, CONST_ME_NONE);
						g_game.addMagicEffect(newPos, CONST_ME_TELEPORT, summon->getInstanceID());
					} else if (!getPlayer()) {
						despawnList.push_front(summon.get());
					}
				}
			}

			for (Creature* despawnCreature : despawnList) {
				g_game.removeCreature(despawnCreature, true);
			}
		}

		// protection time - only check for the creature that is actually moving
		if (creature == this) {
			if (Player *player = creature->getPlayer()) {
				if (player->getProtectionTime() > 0) {
					player->setProtectionTime(0);
				}
			}
		}

		if (newTile->getZone() != oldTile->getZone()) {
			g_events->eventCreatureOnChangeZone(this, oldTile->getZone(), newTile->getZone());
			onChangeZone(getZone());
		}
	}

	if (auto fc = followCreature.lock(); creature == fc.get() || (creature == this && fc)) {
		if (hasFollowPath) {
			if (Monster* monster = getMonster()) {
				const bool targetMoved = creature == fc.get();
				if (targetMoved) {
					if (forceUpdateFollowPath || monster->shouldRepathAfterTargetStep()) {
						requestFollowPathUpdate();
					}
				} else if (!plannedPathStep || teleport || oldPos.z != newPos.z || listWalkDir.empty() ||
				           forceUpdateFollowPath || hasCondition(CONDITION_DRUNK)) {
					// Reuse only normal steps from this monster's own planned route.
					// Keep this branch's target-step throttle and walk-generation guards.
					requestFollowPathUpdate();
				}
			} else {
				requestFollowPathUpdate();
			}
		}

		auto masterCreature = master.lock();
		const bool followsLiveMaster = masterCreature && masterCreature == fc && !masterCreature->isRemoved() &&
		                               !masterCreature->isDead();
		if (!followsLiveMaster && (newPos.z != oldPos.z || !canSee(fc->getPosition()))) {
			onCreatureDisappear(fc.get(), false);
		}
	}

	if (auto ac = attackedCreature.lock(); creature == ac.get() || (creature == this && ac)) {
		if (newPos.z != oldPos.z || !canSee(ac->getPosition())) {
			onCreatureDisappear(ac.get(), false);
		} else {
			if (hasExtraSwing()) {
				// our target is moving lets see if we can get in hit
				g_dispatcher.addTask(createTask([id = getID()]() { g_game.checkCreatureAttack(id); }));
			}

			if (newTile->getZone() != oldTile->getZone()) {
				onAttackedCreatureChangeZone(ac->getZone());
			}
		}
	}
}

CreatureVector Creature::getKillers() const
{
	CreatureVector killers;
	killers.reserve(damageMap.size());
	const int64_t timeNow = OTSYS_TIME();
	const int64_t inFightTicks = getInteger(ConfigManager::PZ_LOCKED);
	for (const auto& it : damageMap) {
		auto attackerRef = g_game.getCreatureByIDShared(it.first);
		Creature* attacker = attackerRef.get();
		if (attacker && attacker != this && timeNow - it.second.ticks <= inFightTicks) {
			killers.push_back(std::move(attackerRef));
		}
	}
	return killers;
}

void Creature::onDeath()
{
	bool lastHitUnjustified = false;
	bool mostDamageUnjustified = false;
	auto self = getSharedCreature(this);
	if (!self) {
		return;
	}

	// onKilledCreature may execute Lua that removes this creature and clears
	// damageMap. Capture all attribution data before the first callback.
	const auto damageMapSnapshot = getDamageMapSnapshot();
	if (Monster* monster = getMonster()) {
		g_echoRaidManager.onMonsterDeath(*monster);
	}

	auto lastHitCreature = lastAttacker.lock();
	std::shared_ptr<Creature> lastHitCreatureMaster;
	if (lastHitCreature) {
		lastHitUnjustified = lastHitCreature->onKilledCreature(self);
		lastHitCreatureMaster = lastHitCreature->getMasterShared();
	}

	std::shared_ptr<Creature> mostDamageCreature;

	const int64_t timeNow = OTSYS_TIME();
	const int64_t inFightTicks = getInteger(ConfigManager::PZ_LOCKED);
	int32_t mostDamage = 0;
	std::unordered_map<std::shared_ptr<Creature>, uint64_t> experienceMap;

	// The player with the most damage is judged after this loop. The kills by period need to know then that it had
	// attacked, the frag timer never did.
	const bool judgeMostDamage = getPlayer() && UnjustifiedKills::usesPeriods();
	std::vector<std::shared_ptr<Player>> attackers;

	for (const auto& it : damageMapSnapshot) {
		auto attacker = g_game.getCreatureByIDShared(it.first);
		if (attacker) {
			const CountBlock_t& cb = it.second;
			if ((cb.total > mostDamage && (timeNow - cb.ticks <= inFightTicks))) {
				mostDamage = cb.total;
				mostDamageCreature = attacker;
			}

			if (attacker.get() != this) {
				const uint64_t gainExp =
				    getGainedExperience(attacker, getDamageRatio(attacker, damageMapSnapshot));
				if (Player* attackerPlayer = attacker->getPlayer()) {
					if (judgeMostDamage) {
						attackers.push_back(std::static_pointer_cast<Player>(attacker));
					} else {
						attackerPlayer->removeAttacked(getPlayer());
					}

					Party* party = attackerPlayer->getParty();
					auto partyLeader = party ? party->getLeader() : nullptr;
					if (partyLeader && party->isSharedExperienceActive() && party->isSharedExperienceEnabled()) {
						attacker = std::move(partyLeader);
					}
				}

				auto tmpIt = experienceMap.find(attacker);
				if (tmpIt == experienceMap.end()) {
					experienceMap[attacker] = gainExp;
				} else {
					tmpIt->second += gainExp;
				}
			}
		}
	}

	// Keep the Bestiary base kill on the game thread and independent from Lua event
	// registration. Recipient selection intentionally mirrors the former Lua onDeath:
	// last hit and most damage resolve a player summon to its master, while the damage
	// map contributes direct players only. GUID deduplication gives one base kill per
	// player and death; party sharing is deliberately not introduced here.
	if (Monster* monster = getMonster(); monster && !monster->isSummon() &&
	    !(monster->hasBossDifficulty() && monster->getBossDifficulty() == 0) &&
	    ConfigManager::getBoolean(ConfigManager::BESTIARY_SYSTEM_ENABLED)) {
		const MonsterType* monsterType = monster->getMonsterType();
		const uint32_t monsterRaceId = monsterType ? monsterType->raceId : 0;
		if (monsterType && monsterRaceId > 0 && monsterRaceId <= std::numeric_limits<uint16_t>::max()) {
			const uint16_t raceId = static_cast<uint16_t>(monsterRaceId);
			const auto registeredMonster = g_bestiaryCharmSystem.getMonster(raceId);
			if (registeredMonster) {
				std::unordered_map<uint32_t, std::shared_ptr<Player>> recipients;
				auto addPlayerOwner = [&recipients](const std::shared_ptr<Creature>& attacker) {
					if (!attacker) {
						return;
					}

					std::shared_ptr<Creature> owner = attacker;
					if (!owner->getPlayer()) {
						owner = owner->getMasterShared();
					}
					if (!owner || !owner->getPlayer()) {
						return;
					}

					if (auto player = g_game.getPlayerByID(owner->getID())) {
						recipients.try_emplace(player->getGUID(), std::move(player));
					}
				};

				addPlayerOwner(lastHitCreature);
				addPlayerOwner(mostDamageCreature);
				for (const auto& [attackerId, _] : damageMapSnapshot) {
					auto attacker = g_game.getCreatureByIDShared(attackerId);
					if (attacker && attacker->getPlayer()) {
						addPlayerOwner(attacker);
					}
				}

				const BestiaryCreatureInfo& info = registeredMonster->get();
				for (const auto& [_, player] : recipients) {
					const auto [oldCount, newCount] =
					    player->addBestiaryKillCount(raceId, EventSchedule::active.bestiary);
					const uint8_t oldProgress = BestiaryCharmSystem::getProgress(info, oldCount);
					const uint8_t newProgress = BestiaryCharmSystem::getProgress(info, newCount);
					if (oldProgress != newProgress) {
						player->sendScreenshotAndBannerProgressRace(info, newProgress);
					}
					const bool completed = oldCount < info.toKill && newCount >= info.toKill;
					if (completed) {
						player->addBestiaryCharmPoints(info.charmPoints);
					}
					player->setPendingBestiaryKill({getID(), raceId, oldCount, newCount, completed});
				}
			}
		}
	}

	if (Monster* monster = getMonster(); monster && monster->isEchoWarden()) {
		// Reward authority is the final damage snapshot: every still-online direct
		// attacker or summon master is eligible, independent of death-time range.
		std::unordered_map<uint32_t, std::shared_ptr<Player>> rewardRecipients;
		auto addPlayerOwner = [&rewardRecipients](const std::shared_ptr<Creature>& attacker) {
			if (!attacker) {
				return;
			}
			std::shared_ptr<Creature> owner = attacker;
			if (!owner->getPlayer()) {
				owner = owner->getMasterShared();
			}
			if (owner && owner->getPlayer()) {
				if (auto player = g_game.getPlayerByID(owner->getID())) {
					rewardRecipients.try_emplace(player->getGUID(), std::move(player));
				}
			}
		};
		addPlayerOwner(lastHitCreature);
		addPlayerOwner(mostDamageCreature);
		for (const auto& [attackerId, _] : damageMapSnapshot) {
			addPlayerOwner(g_game.getCreatureByIDShared(attackerId));
		}
		std::vector<std::shared_ptr<Player>> recipients;
		recipients.reserve(rewardRecipients.size());
		for (auto& [_, player] : rewardRecipients) {
			recipients.push_back(std::move(player));
		}
		g_echoRaidManager.grantWardenRewards(*monster, recipients);
	}

	for (const auto& it : experienceMap) {
		it.first->onGainExperience(it.second, self);
	}

	if (mostDamageCreature) {
		if (mostDamageCreature != lastHitCreature && mostDamageCreature != lastHitCreatureMaster) {
			auto mostDamageCreatureMaster = mostDamageCreature->getMasterShared();
			if (lastHitCreature != mostDamageCreatureMaster &&
			    (!lastHitCreatureMaster || mostDamageCreatureMaster != lastHitCreatureMaster)) {
				mostDamageUnjustified = mostDamageCreature->onKilledCreature(self, false);
			}
		}
	}

	for (const auto& attacker : attackers) {
		attacker->removeAttacked(getPlayer());
	}

	bool droppedCorpse = dropCorpse(lastHitCreature.get(), mostDamageCreature.get(), lastHitUnjustified,
	                               mostDamageUnjustified);
	death(lastHitCreature.get());

	if (!master.expired()) {
		setMaster(nullptr);
	}

	if (droppedCorpse) {
		g_game.removeCreature(this, false);
	}
}

bool Creature::dropCorpse(Creature* lastHitCreature, Creature* mostDamageCreature, bool lastHitUnjustified,
                          bool mostDamageUnjustified)
{
	if (!lootDrop && getMonster()) {
		if (!master.expired()) {
			// scripting event - onDeath
			const CreatureEventList& deathEvents = getCreatureEvents(CREATURE_EVENT_DEATH);
			for (CreatureEvent* deathEvent : deathEvents) {
				deathEvent->executeOnDeath(this, nullptr, lastHitCreature, mostDamageCreature, lastHitUnjustified,
				                           mostDamageUnjustified);
			}
		}

		InstanceUtils::sendMagicEffectToInstance(getPosition(), getInstanceID(), CONST_ME_POFF);
	} else {
		std::shared_ptr<Item> splash;
		switch (getRace()) {
			case RACE_VENOM:
				splash = Item::CreateItem(ITEM_FULLSPLASH, FLUID_SLIME);
				break;

			case RACE_BLOOD:
				splash = Item::CreateItem(ITEM_FULLSPLASH, FLUID_BLOOD);
				break;

			case RACE_INK:
				splash = Item::CreateItem(ITEM_FULLSPLASH, FLUID_INK);
				break;

			default:
				break;
		}

		Tile* tile = getTile();

		if (splash) {
			splash->setInstanceID(getInstanceID());
			if (!tile || g_game.internalAddItem(tile, splash.get(), INDEX_WHEREEVER, FLAG_NOLIMIT) != RETURNVALUE_NOERROR) {
				splash.reset();
			} else {
				g_game.startDecay(splash.get());
			}
		}

		auto corpse = getCorpse(lastHitCreature, mostDamageCreature);
		if (corpse) {
			uint32_t corpseInstanceId = getInstanceID();
			if (corpseInstanceId == 0) {
				if (mostDamageCreature && mostDamageCreature->getInstanceID() != 0) {
					corpseInstanceId = mostDamageCreature->getInstanceID();
				} else if (lastHitCreature && lastHitCreature->getInstanceID() != 0) {
					corpseInstanceId = lastHitCreature->getInstanceID();
				}
			}
			corpse->setInstanceID(corpseInstanceId);
			if (!tile || g_game.internalAddItem(tile, corpse.get(), INDEX_WHEREEVER, FLAG_NOLIMIT) != RETURNVALUE_NOERROR) {
				corpse.reset();
			} else {
				g_game.startDecay(corpse.get());
			}
		}

		// MonsterType onDeath
		if (auto monster = getMonster()) {
			const MonsterType* mType = monster->getMonsterType();
			if (mType->info.deathEvent != -1) {
				LuaScriptInterface* scriptInterface = mType->info.scriptInterface;
				if (!scriptInterface->reserveScriptEnv()) {
					LOG_ERROR("[Error - Creature::dropCorpse] Call stack overflow");
				} else {
					ScriptEnvironment* env = scriptInterface->getScriptEnv();
					env->setScriptId(mType->info.deathEvent, scriptInterface);

					lua_State* L = scriptInterface->getLuaState();
					scriptInterface->pushFunction(mType->info.deathEvent);
					Lua::pushUserdata<Creature>(L, this);
					Lua::setCreatureMetatable(L, -1, this);

					Lua::pushThing(L, corpse.get());

					if (lastHitCreature) {
						Lua::pushUserdata<Creature>(L, lastHitCreature);
						Lua::setCreatureMetatable(L, -1, lastHitCreature);
					} else {
						lua_pushnil(L);
					}

					if (mostDamageCreature) {
						Lua::pushUserdata<Creature>(L, mostDamageCreature);
						Lua::setCreatureMetatable(L, -1, mostDamageCreature);
					} else {
						lua_pushnil(L);
					}

					Lua::pushBoolean(L, lastHitUnjustified);
					Lua::pushBoolean(L, mostDamageUnjustified);

					scriptInterface->callFunction(6);
				}
			}
		}

		// scripting event - onDeath
		for (CreatureEvent* deathEvent : getCreatureEvents(CREATURE_EVENT_DEATH)) {
			deathEvent->executeOnDeath(this, corpse.get(), lastHitCreature, mostDamageCreature, lastHitUnjustified,
			                           mostDamageUnjustified);
		}

		if (corpse) {
			if (Container* corpseContainer = corpse->getContainer()) {
				dropLoot(corpseContainer, lastHitCreature);

				uint32_t corpseOwnerId = corpse->getCorpseOwner();
				if (corpseOwnerId != 0) {
					if (auto corpseOwner = g_game.getPlayerByID(corpseOwnerId)) {
						if (ConfigManager::getBoolean(ConfigManager::LOOT_GROUPING_ENABLED)) {
							corpseOwner->addPendingLoot(getNameDescription(), corpseContainer);
						}
						const Monster* deadMonster = getMonster();
						const bool allowOrdinaryBossQuickLoot =
						    ConfigManager::getBoolean(ConfigManager::QUICK_LOOT_ALLOW_ORDINARY_BOSSES);
						const bool canAutoQuickLootCorpse =
						    deadMonster && !deadMonster->isRewardBoss() &&
						    (allowOrdinaryBossQuickLoot || !deadMonster->getMonsterType()->info.isBoss);
						if (ConfigManager::getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
							if (canAutoQuickLootCorpse) {
								if (corpseOwner->isQuickLootAutoEnabled()) {
									g_game.playerQuickLootCorpse(corpseOwner->getID(), corpseContainer);
								} else {
									corpseOwner->lootCorpse(corpseContainer);
								}
							}
						} else if (canAutoQuickLootCorpse) {
							corpseOwner->lootCorpse(corpseContainer);
						}
					}
				}

				// Start loot highlight — shows the sparkling effect on the corpse
				// so the owner (and later everyone) knows there's loot inside
				if (!corpseContainer->empty() && corpseOwnerId != 0) {
					g_game.startLootHighlight(corpseContainer, corpseOwnerId);
				}
			}
		}
	}

	return true;
}

bool Creature::hasBeenAttacked(uint32_t attackerId)
{
	auto it = damageMap.find(attackerId);
	if (it == damageMap.end()) {
		return false;
	}
	return (OTSYS_TIME() - it->second.ticks) <= getInteger(ConfigManager::PZ_LOCKED);
}

std::shared_ptr<Item> Creature::getCorpse(Creature*, Creature*) { return Item::CreateItem(getLookCorpse()); }

void Creature::changeHealth(int32_t healthChange, bool sendHealthChange /* = true*/)
{
	int32_t oldHealth = health;

	if (healthChange > 0) {
		health += std::min<int32_t>(healthChange, getMaxHealth() - health);
	} else {
		health = std::max<int32_t>(0, health + healthChange);
	}

	if (sendHealthChange && oldHealth != health) {
		g_game.addCreatureHealth(this);
	}

	if (isDead()) {
		g_dispatcher.addTask([id = getID()]() { g_game.executeDeath(id); });
	}
}

void Creature::gainHealth(const std::shared_ptr<Creature>& healer, int32_t healthGain)
{
	changeHealth(healthGain);
	if (healer) {
		if (auto self = getSharedCreature(this)) {
			healer->onTargetCreatureGainHealth(self, healthGain);
		}
	}
}

void Creature::drainHealth(const std::shared_ptr<Creature>& attacker, int32_t damage)
{
	changeHealth(-damage, false);

	if (attacker) {
		if (auto self = getSharedCreature(this)) {
			attacker->onAttackedCreatureDrainHealth(self, damage);
		}
	} else {
		lastAttacker.reset();
	}
}

BlockType_t Creature::blockHit(const std::shared_ptr<Creature>& attacker, CombatType_t combatType, int32_t& damage,
                               bool checkDefense /* = false */, bool checkArmor /* = false */, bool /* field = false */,
                               bool /* ignoreResistances = false */, CombatOrigin /* origin = ORIGIN_NONE */)
{
	BlockType_t blockType = BLOCK_NONE;

	if (attacker && combatType != COMBAT_HEALING) {
		Player* attackerPlayer = attacker->getPlayer();
		Player* targetPlayer = getPlayer();
		if (attackerPlayer && targetPlayer) {
			damage = std::round(damage * attackerPlayer->getVocation()->pvpDamageDealtMultiplier);
			damage = std::round(damage * targetPlayer->getVocation()->pvpDamageReceivedMultiplier);
		}
	}

	if (isImmune(combatType)) {
		damage = 0;
		blockType = BLOCK_IMMUNITY;
	} else if (combatType != COMBAT_HEALING && (checkDefense || checkArmor)) {
		bool hasDefense = false;

		if (blockCount > 0) {
			--blockCount;
			hasDefense = true;
		}

		if (checkDefense && hasDefense && canUseDefense) {
			int32_t defense = getDefense();
			damage -= uniform_random(defense / 2, defense);
			if (damage <= 0) {
				damage = 0;
				blockType = BLOCK_DEFENSE;
				checkArmor = false;
			}
		}

		if (checkArmor) {
			int32_t armor = getArmor();
			if (attacker && ConfigManager::getBoolean(ConfigManager::WEAPON_PROFICIENCY_SYSTEM_ENABLED)) {
				if (Player* attackerPlayer = attacker->getPlayer()) {
					const double_t penetration = attackerPlayer->weaponProficiency().getArmorPenetration();
					armor -= static_cast<int32_t>(std::floor(armor * penetration));
				}
			}
			if (armor > 3) {
				damage -= uniform_random(armor / 2, armor - (armor % 2 + 1));
			} else if (armor > 0) {
				--damage;
			}

			if (damage <= 0) {
				damage = 0;
				blockType = BLOCK_ARMOR;
			}
		}

		if (hasDefense && blockType != BLOCK_NONE) {
			onBlockHit();
		}
	}

	if (attacker) {
		if (Player* attackerPlayer = attacker->getPlayer()) {
			for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
				if (!attackerPlayer->isItemAbilityEnabled(static_cast<slots_t>(slot))) {
					continue;
				}

				Item* item = attackerPlayer->getInventoryItem(static_cast<slots_t>(slot));
				if (!item) {
					continue;
				}

				const uint16_t boostPercent = item->getBoostPercent(combatType);
				if (boostPercent != 0) {
					damage += std::round(damage * (boostPercent / 100.));
				}
			}
		}

		if (damage <= 0) {
			damage = 0;
			blockType = BLOCK_ARMOR;
		}

		if (combatType != COMBAT_HEALING) {
			if (auto self = getSharedCreature(this)) {
				attacker->onAttackedCreature(self);
			}
			attacker->onAttackedCreatureBlockHit(blockType);
			// OPTIMIZATION: Removed per-hit master notification for summons.
			// onAttackedCreature on master was called every single hit which
			// adds 3 virtual calls per hit per summon. PZ/skull logic is
			// already handled in combat/death paths.
		}
	}

	if (combatType != COMBAT_HEALING) {
		float mitigation = getMitigation();
		if (mitigation > 0.0f) {
			damage -= std::round(damage * (mitigation / 100.0f));
			if (damage <= 0) {
				damage = 0;
				blockType = BLOCK_ARMOR;
			}
		}

		onAttacked();
	}
	return blockType;
}

bool Creature::setAttackedCreature(Creature* creature)
{
	if (creature) {
		assert(!creature->isRemoved() && "Setting removed creature as attack target");
		const Position& creaturePos = creature->getPosition();
		if (creaturePos.z != getPosition().z || !canSee(creaturePos)) {
			attackedCreature.reset();
			return false;
		}

		auto creatureRef = getSharedCreature(creature);
		if (!creatureRef) {
			attackedCreature.reset();
			return false;
		}
		attackedCreature = creatureRef;
		onAttackedCreature(creatureRef);
		creature->onAttacked();
	} else {
		attackedCreature.reset();
	}

	if (getMonster()) {
		g_game.updateCreatureSquare(this);
	}

	for (const auto& summonRef : summons) {
		if (auto summon = summonRef.lock()) {
			summon->setAttackedCreature(creature);
		}
	}
	return true;
}

void Creature::getPathSearchParams(const Creature*, FindPathParams& fpp) const
{
	const Monster* monster = getMonster();
	if (monster && monster->getMaster()) {
		fpp.fullPathSearch = false;
		fpp.clearSight = false;
		fpp.maxSearchDist = 8;
		fpp.minTargetDist = 1;
		fpp.maxTargetDist = 2;
	} else if (monster) {
		fpp.fullPathSearch = false;
		fpp.clearSight = true;
		fpp.maxSearchDist = 10;
		fpp.minTargetDist = 1;
		fpp.maxTargetDist = 1;
	} else {
		fpp.fullPathSearch = !hasFollowPath;
		fpp.clearSight = true;
		fpp.maxSearchDist = 12;
		fpp.minTargetDist = 1;
		fpp.maxTargetDist = 1;
	}
}

void Creature::goToFollowCreature()
{
	PerformanceScope performanceScope(PerformanceMetric::CreatureGoToFollow);
	// Keep forced requests latched until this queued update is actually handled.
	forceUpdateFollowPath = false;
	if (auto fc = followCreature.lock()) {
		FindPathParams fpp;
		getPathSearchParams(fc.get(), fpp);

		listWalkDir.clear();

		if (getPathTo(fc->getPosition(), listWalkDir, fpp)) {
			hasFollowPath = true;
			startAutoWalk(listWalkDir);
		} else
			hasFollowPath = false;
	}

	auto follow = followCreature.lock();
	onFollowCreatureComplete(follow.get());
}

void Creature::requestFollowPathUpdate()
{
	if (isUpdatingPath || followCreature.expired()) {
		return;
	}

	isUpdatingPath = true;
	g_dispatcher.addTask(createTask([id = getID()] { g_game.updateCreatureWalk(id); }));
}

bool Creature::setFollowCreature(Creature* creature)
{
	if (creature) {
		if (auto follow = followCreature.lock(); follow.get() == creature) {
			requestFollowPathUpdate();
			return true;
		}

		const Position& creaturePos = creature->getPosition();
		if (creaturePos.z != getPosition().z || !canSee(creaturePos)) {
			hasFollowPath = false;
			followCreature.reset();
			return false;
		}

		if (!listWalkDir.empty()) {
			listWalkDir.clear();
			onWalkAborted();
		}

		hasFollowPath = false;
		forceUpdateFollowPath = false;
		auto creatureRef = getSharedCreature(creature);
		if (!creatureRef) {
			hasFollowPath = false;
			followCreature.reset();
			return false;
		}
		followCreature = creatureRef;
		requestFollowPathUpdate();
	} else {
		hasFollowPath = false;
		followCreature.reset();
	}

	onFollowCreature(creature);
	return true;
}

size_t Creature::getSummonCount() const
{
	return std::count_if(summons.begin(), summons.end(),
	                     [](const std::weak_ptr<Creature>& summon) { return !summon.expired(); });
}

double Creature::getDamageRatio(const std::shared_ptr<Creature>& attacker) const
{
	return getDamageRatio(attacker, damageMap);
}

double Creature::getDamageRatio(const std::shared_ptr<Creature>& attacker, const CountMap& damageCounts) const
{
	uint64_t totalDamage = 0;
	uint64_t attackerDamage = 0;

	for (const auto& it : damageCounts) {
		const CountBlock_t& cb = it.second;
		if (cb.total <= 0) {
			continue;
		}

		totalDamage += static_cast<uint64_t>(cb.total);
		if (attacker && it.first == attacker->getID()) {
			attackerDamage += static_cast<uint64_t>(cb.total);
		}
	}

	if (totalDamage == 0) {
		return 0;
	}

	return (static_cast<double>(attackerDamage) / totalDamage);
}

uint64_t Creature::getGainedExperience(const std::shared_ptr<Creature>& attacker) const
{
	return getGainedExperience(attacker, getDamageRatio(attacker));
}

uint64_t Creature::getGainedExperience(const std::shared_ptr<Creature>&, double damageRatio) const
{
	return std::floor(damageRatio * getLostExperience());
}

void Creature::addDamagePoints(const std::shared_ptr<Creature>& attacker, int32_t damagePoints)
{
	if (damagePoints <= 0 || !attacker) {
		return;
	}

	uint32_t attackerId = attacker->id;

	auto it = damageMap.try_emplace(attackerId, CountBlock_t{0, 0}).first;
	it->second.total += damagePoints;
	it->second.ticks = OTSYS_TIME();

	lastAttacker = attacker;
}

void Creature::onAddCondition(ConditionType_t type)
{
	if ((type & CONDITION_PARALYZE) && hasCondition(CONDITION_HASTE)) {
		removeCondition(CONDITION_HASTE);
	} else if ((type & CONDITION_HASTE) && hasCondition(CONDITION_PARALYZE)) {
		removeCondition(CONDITION_PARALYZE);
	}
}

void Creature::onAddCombatCondition(ConditionType_t)
{
	//
}

void Creature::onEndCondition(ConditionType_t)
{
	//
}

void Creature::onTickCondition(ConditionType_t type, bool& bRemove)
{
	const Tile* tile = getTile();
	if (!tile) {
		return;
	}

	const MagicField* field = tile->getFieldItem(getInstanceID());
	if (!field) {
		return;
	}

	switch (type) {
		case CONDITION_FIRE:
			bRemove = (field->getCombatType() != COMBAT_FIREDAMAGE);
			break;
		case CONDITION_ENERGY:
			bRemove = (field->getCombatType() != COMBAT_ENERGYDAMAGE);
			break;
		case CONDITION_POISON:
			bRemove = (field->getCombatType() != COMBAT_EARTHDAMAGE);
			break;
		case CONDITION_FREEZING:
			bRemove = (field->getCombatType() != COMBAT_ICEDAMAGE);
			break;
		case CONDITION_DAZZLED:
			bRemove = (field->getCombatType() != COMBAT_HOLYDAMAGE);
			break;
		case CONDITION_CURSED:
			bRemove = (field->getCombatType() != COMBAT_DEATHDAMAGE);
			break;
		case CONDITION_AGONY:
			bRemove = (field->getCombatType() != COMBAT_AGONYDAMAGE);
			break;
		case CONDITION_DROWN:
			bRemove = (field->getCombatType() != COMBAT_DROWNDAMAGE);
			break;
		case CONDITION_BLEEDING:
			bRemove = (field->getCombatType() != COMBAT_PHYSICALDAMAGE);
			break;
		default:
			break;
	}
}

void Creature::onCombatRemoveCondition(const Condition_ptr& condition) { removeCondition(condition); }

void Creature::onAttacked()
{
	//
}

void Creature::onAttackedCreatureDrainHealth(const std::shared_ptr<Creature>& target, int32_t points)
{
	if (auto self = getSharedCreature(this)) {
		target->addDamagePoints(self, points);
	}
}

bool Creature::onKilledCreature(const std::shared_ptr<Creature>& target, bool)
{
	bool unjustified = false;
	if (auto m = master.lock()) {
		unjustified = m->onKilledCreature(target);
	}

	// scripting event - onKill
	const CreatureEventList& killEvents = getCreatureEvents(CREATURE_EVENT_KILL);
	for (CreatureEvent* killEvent : killEvents) {
		killEvent->executeOnKill(this, target.get());
	}
	return unjustified;
}

void Creature::onGainExperience(uint64_t gainExp, const std::shared_ptr<Creature>& target)
{
	auto m = master.lock();
	if (gainExp == 0 || !m) {
		return;
	}

	gainExp /= 2;
	m->onGainExperience(gainExp, target);

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, position, false, true);
	InstanceUtils::filterByInstanceInPlace(spectators, getInstanceID());
	if (spectators.empty()) {
		return;
	}

	std::string expText = std::to_string(gainExp);
	if (getBoolean(ConfigManager::MODIFY_EXP_IN_K)) {
		expText = formatValueK(static_cast<int64_t>(gainExp));
	}

	TextMessage textMessage(MESSAGE_STATUS_DEFAULT,
	                        fmt::format("{:s} gained {:s} {:s}.", ucfirst(getNameDescription()), expText,
	                                    gainExp != 1 ? "experience points" : "experience point"));
	for (const auto& spectator : spectators) {
		static_cast<Player*>(spectator.get())->sendTextMessage(textMessage);
	}

	std::string animatedText = expText;
	TextColor_t animatedColor = TEXTCOLOR_WHITE;
	if (getBoolean(ConfigManager::MODIFY_EXP_IN_K)) {
		if (const auto storedColor = m->getStorageValue(STORAGE_EXP_COLOR); storedColor && storedColor.value() > 0 &&
		                                                         storedColor.value() <= std::numeric_limits<uint8_t>::max()) {
			animatedColor = static_cast<TextColor_t>(storedColor.value());
		} else {
			animatedColor = static_cast<TextColor_t>(getInteger(ConfigManager::DEFAULT_EXP_COLOR));
		}
	}

	g_game.addAnimatedText(spectators, animatedText, position, animatedColor);
}

bool Creature::setMaster(Creature* newMaster)
{
	auto oldMaster = master.lock();
	if (!newMaster) {
		if (!oldMaster) {
			return false;
		}
		removeMaster();
		return true;
	}

	if (oldMaster.get() == newMaster) {
		return true;
	}

	if (oldMaster) {
		removeMaster();
	}

	auto& newMasterSummons = newMaster->summons;
	std::erase_if(newMasterSummons, [](const std::weak_ptr<Creature>& summon) { return summon.expired(); });

	const bool alreadySummoned = std::any_of(newMasterSummons.begin(), newMasterSummons.end(),
	                                         [this](const std::weak_ptr<Creature>& summon) {
		                                         auto lockedSummon = summon.lock();
		                                         return lockedSummon && lockedSummon.get() == this;
	                                         });
	auto self = getSharedCreature(this);
	auto masterRef = getSharedCreature(newMaster);
	if (!self || !masterRef) {
		return false;
	}

	if (!alreadySummoned) {
		newMasterSummons.emplace_back(self);
	}

	master = std::move(masterRef);
	if (getInstanceID() != newMaster->getInstanceID()) {
		setInstanceID(newMaster->getInstanceID());
	}
	return true;
}

void Creature::removeMaster()
{
	auto oldMaster = master.lock();
	master.reset();
	if (!oldMaster) {
		return;
	}

	std::erase_if(oldMaster->summons, [this](const std::weak_ptr<Creature>& summon) {
		auto lockedSummon = summon.lock();
		return !lockedSummon || lockedSummon.get() == this;
	});
}

bool Creature::addCondition(Condition_ptr condition, bool force /* = false*/)
{
	if (!condition) {
		return false;
	}

	if (!force && (condition->getType() == CONDITION_ROOTED || condition->getType() == CONDITION_FEARED) &&
	    isImmune(condition->getType())) {
		return false;
	}

	if (!force && condition->getType() == CONDITION_HASTE && hasCondition(CONDITION_PARALYZE)) {
		int64_t walkDelay = getWalkDelay();
		if (walkDelay > 0) {
			g_scheduler.addEvent(createSchedulerTask(
			    walkDelay,
			    ([id = getID(), condition = std::move(condition)]() { g_game.forceAddCondition(id, condition); })));
			return false;
		}
	}

	Condition_ptr prevCond = getCondition(condition->getType(), condition->getId(), condition->getSubId());
	if (prevCond) {
		prevCond->addCondition(this, condition.get());
		return true;
	}

	if (condition->startCondition(this)) {
		const ConditionType_t type = condition->getType();
		conditions.push_back(std::move(condition));
		onAddCondition(type);
		return true;
	}

	return false;
}

bool Creature::addCombatCondition(Condition_ptr condition)
{
	// Caution: condition variable could be deleted after the call to addCondition
	ConditionType_t type = condition->getType();

	if (!addCondition(std::move(condition))) {
		return false;
	}

	onAddCombatCondition(type);
	return true;
}

void Creature::removeCondition(ConditionType_t type, bool force /* = false*/)
{
	auto it = conditions.begin();
	while (it != conditions.end()) {
		if ((*it)->getType() != type) {
			++it;
			continue;
		}

		if (!force && type == CONDITION_PARALYZE) {
			int64_t walkDelay = getWalkDelay();
			if (walkDelay > 0) {
				g_scheduler.addEvent(
				    createSchedulerTask(walkDelay, ([=, id = getID()]() { g_game.forceRemoveCondition(id, type); })));
				return;
			}
		}

		auto condition = *it;
		it = conditions.erase(it);

		condition->endCondition(this);
		onEndCondition(type);
	}
}

void Creature::removeCondition(ConditionType_t type, ConditionId_t conditionId, bool force /* = false*/)
{
	auto it = conditions.begin();
	while (it != conditions.end()) {
		if ((*it)->getType() != type || (*it)->getId() != conditionId) {
			++it;
			continue;
		}

		if (!force && type == CONDITION_PARALYZE) {
			int64_t walkDelay = getWalkDelay();
			if (walkDelay > 0) {
				g_scheduler.addEvent(
				    createSchedulerTask(walkDelay, ([=, id = getID()]() { g_game.forceRemoveCondition(id, type); })));
				return;
			}
		}

		auto condition = *it;
		it = conditions.erase(it);
		condition->endCondition(this);
		onEndCondition(type);
	}
}

void Creature::removeCombatCondition(ConditionType_t type)
{
	ConditionList removeConditions;
	for (const auto& condition : conditions) {
		if (condition->getType() == type) {
			removeConditions.push_back(condition);
		}
	}

	for (const auto& condition : removeConditions) {
		onCombatRemoveCondition(condition);
	}
}

void Creature::removeCondition(const Condition_ptr& condition, bool force /* = false*/)
{
	auto it = std::find(conditions.begin(), conditions.end(), condition);
	if (it == conditions.end()) {
		return;
	}

	if (!force && condition->getType() == CONDITION_PARALYZE) {
		int64_t walkDelay = getWalkDelay();
		if (walkDelay > 0) {
			g_scheduler.addEvent(createSchedulerTask(
			    walkDelay, ([id = getID(), type = condition->getType()]() { g_game.forceRemoveCondition(id, type); })));
			return;
		}
	}

	auto owned = *it;
	conditions.erase(it);

	owned->endCondition(this);
	onEndCondition(owned->getType());
}

Condition_ptr Creature::getCondition(ConditionType_t type) const
{
	for (const auto& condition : conditions) {
		if (condition->getType() == type) {
			return condition;
		}
	}
	return nullptr;
}

Condition_ptr Creature::getCondition(ConditionType_t type, ConditionId_t conditionId, uint32_t subId /* = 0*/) const
{
	for (const auto& condition : conditions) {
		if (condition->getType() == type && condition->getId() == conditionId && condition->getSubId() == subId) {
			return condition;
		}
	}
	return nullptr;
}

int32_t Creature::getConditionParamPercent(ConditionParam_t param, int32_t defaultPercent /* = 100*/) const
{
	int64_t percent = defaultPercent;
	for (const auto& condition : conditions) {
		const int32_t value = condition->getParam(param);
		if (value == std::numeric_limits<int32_t>().max()) {
			continue;
		}

		percent = (percent * value) / 100;
	}

	return static_cast<int32_t>(
	    std::clamp<int64_t>(percent, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
}

void Creature::executeConditions(uint32_t interval)
{
	PerformanceScope performanceScope(PerformanceMetric::CreatureExecuteConditions);
	ConditionList tempConditions = conditions;

	for (const auto& condition : tempConditions) {
		if (isDead() || isRemoved()) {
			break;
		}

		auto it = std::find(conditions.begin(), conditions.end(), condition);
		if (it == conditions.end()) {
			continue;
		}

		if (!condition->executeCondition(this, interval)) {
			auto it2 = std::find(conditions.begin(), conditions.end(), condition);
			if (it2 != conditions.end()) {
				const ConditionType_t condType = condition->getType();
				auto owned = *it2;
				conditions.erase(it2);
				owned->endCondition(this);
				onEndCondition(condType);
			}
		}
	}
}

bool Creature::hasCondition(ConditionType_t type, uint32_t subId /* = 0*/) const
{
	if (isSuppress(type)) {
		return false;
	}

	int64_t timeNow = OTSYS_TIME();
	for (const auto& condition : conditions) {
		if (condition->getType() != type || condition->getSubId() != subId) {
			continue;
		}

		if (condition->getEndTime() >= timeNow || condition->getTicks() == -1) {
			return true;
		}
	}
	return false;
}

bool Creature::isImmune(CombatType_t type) const
{
	return hasBitSet(static_cast<uint32_t>(type), getDamageImmunities());
}

bool Creature::isImmune(ConditionType_t type) const
{
	return hasBitSet(static_cast<uint64_t>(type), getConditionImmunities());
}

bool Creature::isSuppress(ConditionType_t type) const
{
	return hasBitSet(static_cast<uint64_t>(type), getConditionSuppressions());
}

int64_t Creature::getStepDuration(Direction dir) const
{
	// getStepDuration() already carries the cost of the last step; a step in dir costs
	// only its own factor on top of the base duration.
	int64_t stepDuration = getStepDuration() / std::max<uint32_t>(1, lastStepCost);
	if ((dir & DIRECTION_DIAGONAL_MASK) != 0) {
		stepDuration *= 3;
	}
	return stepDuration;
}

int64_t Creature::getStepDuration() const
{
	if (isRemoved()) {
		return 0;
	}

	const int32_t stepSpeed = getStepSpeed();
	if (stepSpeed <= 0) {
		return 0;
	}

	uint32_t groundSpeed = 100;
	if (const Tile* tile = getTile()) {
		if (const Item* ground = tile->getGround()) {
			groundSpeed = Item::items[ground->getID()].speed;
			if (groundSpeed == 0) {
				groundSpeed = 100;
			}
		}
	}

	int64_t stepDuration = (1000 * static_cast<int64_t>(groundSpeed)) / stepSpeed;

	if (stepDuration < MIN_TASK_INTERVAL) {
		stepDuration = MIN_TASK_INTERVAL;
	}

	return stepDuration * lastStepCost;
}

int64_t Creature::getEventStepTicks(bool onlyDelay) const
{
	int64_t ret = getWalkDelay();
	if (ret > 0) {
		return ret;
	}

	if (onlyDelay) {
		return 1;
	}

	return 1;
}

LightInfo Creature::getCreatureLight() const { return internalLight; }

void Creature::setCreatureLight(LightInfo lightInfo) { internalLight = std::move(lightInfo); }

void Creature::setNormalCreatureLight() { internalLight = {}; }

bool Creature::registerCreatureEvent(std::string_view name)
{
	CreatureEvent* event = g_creatureEvents->getEventByName(name);
	if (!event) {
		return false;
	}

	CreatureEventType_t type = event->getEventType();
	const std::string normalizedName = asLowerCaseString(std::string{name});
	if (hasEventRegistered(type)) {
		for (const auto& creatureEvent : eventsList) {
			if (creatureEvent.name == normalizedName && creatureEvent.type == type) {
				return false;
			}
		}
	} else {
		scriptEventsBitField |= static_cast<uint32_t>(1) << type;
	}

	eventsList.push_back({normalizedName, type});
	return true;
}

bool Creature::unregisterCreatureEvent(std::string_view name)
{
	CreatureEvent* event = g_creatureEvents->getEventByName(name);
	if (!event) {
		return false;
	}

	CreatureEventType_t type = event->getEventType();
	if (!hasEventRegistered(type)) {
		return false;
	}

	const std::string normalizedName = asLowerCaseString(std::string{name});

	std::erase_if(eventsList, [&normalizedName, type](const auto& event) {
		return event.name == normalizedName && event.type == type;
	});

	if (std::none_of(eventsList.begin(), eventsList.end(), [type](const auto& event) { return event.type == type; })) {
		scriptEventsBitField &= ~(static_cast<uint32_t>(1) << type);
	}
	return true;
}

CreatureEventList Creature::getCreatureEvents(CreatureEventType_t type) const
{
	CreatureEventList tmpEventList;

	if (!hasEventRegistered(type)) {
		return tmpEventList;
	}

	tmpEventList.reserve(eventsList.size());
	for (const auto& registeredEvent : eventsList) {
		if (registeredEvent.type != type) {
			continue;
		}

		CreatureEvent* creatureEvent = g_creatureEvents->getEventByName(registeredEvent.name);
		if (!creatureEvent) {
			continue;
		}

		if (!creatureEvent->isLoaded()) {
			continue;
		}

		if (creatureEvent->getEventType() == registeredEvent.type) {
			tmpEventList.push_back(creatureEvent);
		}
	}

	return tmpEventList;
}

bool FrozenPathingConditionCall::isInRange(const Position& startPos, const Position& testPos,
                                           const FindPathParams& fpp) const
{
	if (fpp.fullPathSearch) {
		if (testPos.x > targetPos.x + fpp.maxTargetDist) {
			return false;
		}

		if (testPos.x < targetPos.x - fpp.maxTargetDist) {
			return false;
		}

		if (testPos.y > targetPos.y + fpp.maxTargetDist) {
			return false;
		}

		if (testPos.y < targetPos.y - fpp.maxTargetDist) {
			return false;
		}
	} else {
		int32_t dx = startPos.getOffsetX(targetPos);

		int32_t dxMax = (dx >= 0 ? fpp.maxTargetDist : 0);
		if (testPos.x > targetPos.x + dxMax) {
			return false;
		}

		int32_t dxMin = (dx <= 0 ? fpp.maxTargetDist : 0);
		if (testPos.x < targetPos.x - dxMin) {
			return false;
		}

		int32_t dy = startPos.getOffsetY(targetPos);

		int32_t dyMax = (dy >= 0 ? fpp.maxTargetDist : 0);
		if (testPos.y > targetPos.y + dyMax) {
			return false;
		}

		int32_t dyMin = (dy <= 0 ? fpp.maxTargetDist : 0);
		if (testPos.y < targetPos.y - dyMin) {
			return false;
		}
	}
	return true;
}

bool FrozenPathingConditionCall::operator()(const Position& startPos, const Position& testPos,
                                            const FindPathParams& fpp, int32_t& bestMatchDist) const
{
	if (!isInRange(startPos, testPos, fpp)) {
		return false;
	}

	if (fpp.clearSight && !g_game.isSightClear(testPos, targetPos, true)) {
		return false;
	}

	int32_t testDist = std::max(targetPos.getDistanceX(testPos), targetPos.getDistanceY(testPos));
	if (fpp.maxTargetDist == 1) {
		if (testDist < fpp.minTargetDist || testDist > fpp.maxTargetDist) {
			return false;
		}

		return true;
	} else if (testDist <= fpp.maxTargetDist) {
		if (testDist < fpp.minTargetDist) {
			return false;
		}

		if (testDist == fpp.maxTargetDist) {
			bestMatchDist = 0;
			return true;
		} else if (testDist > bestMatchDist) {
			// not quite what we want, but the best so far
			bestMatchDist = testDist;
			return true;
		}
	}
	return false;
}

bool Creature::isInvisible() const
{
	return std::find_if(conditions.begin(), conditions.end(), [](const auto& condition) {
		       return condition->getType() == CONDITION_INVISIBLE;
	       }) != conditions.end();
}

bool Creature::getPathTo(const Position& targetPos, std::vector<Direction>& dirList, const FindPathParams& fpp) const
{
	return g_game.map.getPathMatching(*this, dirList, FrozenPathingConditionCall(targetPos), fpp);
}

bool Creature::getPathTo(const Position& targetPos, std::vector<Direction>& dirList, int32_t minTargetDist,
                         int32_t maxTargetDist, bool fullPathSearch /*= true*/, bool clearSight /*= true*/,
                         int32_t maxSearchDist /*= 0*/) const
{
	FindPathParams fpp;
	fpp.fullPathSearch = fullPathSearch;
	fpp.maxSearchDist = maxSearchDist;
	fpp.clearSight = clearSight;
	fpp.minTargetDist = minTargetDist;
	fpp.maxTargetDist = maxTargetDist;
	return getPathTo(targetPos, dirList, fpp);
}

const std::vector<ZoneId>& Creature::getZoneIds() const
{
	static const std::vector<ZoneId> emptyZoneIds;
	if (const Tile* currentTile = getTile()) {
		return currentTile->getZoneIds();
	}
	return emptyZoneIds;
}

void Creature::setStorageValue(uint32_t key, std::optional<int64_t> value)
{
	auto oldValue = getStorageValue(key);

	auto normalize = [](int64_t v) -> std::optional<int64_t> {
		return v == -1 ? std::nullopt : std::optional<int64_t>{v};
	};
	std::optional<int64_t> normalizedNewValue = value ? normalize(value.value()) : std::nullopt;
	std::optional<int64_t> normalizedOldValue = oldValue ? normalize(oldValue.value()) : std::nullopt;

	// Complete the map modification BEFORE calling Lua callbacks to prevent
	// reentrant access to the same flat_hash_map during element construction.
	if (normalizedNewValue) {
		storageMap.insert_or_assign(key, normalizedNewValue.value());
	} else {
		storageMap.erase(key);
	}

	// Keep the creature alive for the whole callback after the map reaches a
	// consistent state. The callback receives (new value, old value).
	auto selfRef = getSharedCreature(this);
	if (!selfRef || selfRef->isRemoved()) {
		return;
	}
	g_events->eventCreatureOnUpdateStorage(this, key, normalizedNewValue, normalizedOldValue);
}

void Creature::loadStorageValue(uint32_t key, int64_t value)
{
	// Database loading can run on a worker thread. This path updates only the
	// map; it deliberately never enters Lua or marks Player storage as dirty.
	if (value == -1) {
		storageMap.erase(key);
		return;
	}

	storageMap.insert_or_assign(key, value);
}

void Creature::iconChanged()
{
	g_game.updateCreatureIcon(this);
}

std::optional<int64_t> Creature::getStorageValue(uint32_t key) const
{
	auto it = storageMap.find(key);
	if (it == storageMap.end()) {
		return std::nullopt;
	}
	return std::make_optional(it->second);
}
