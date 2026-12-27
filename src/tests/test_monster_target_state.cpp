#include "../otpch.h"

#include "../chat.h"
#include "../configmanager.h"
#include "../events.h"
#include "../game.h"
#include "../globalevent.h"
#include "../groups.h"
#include "../item.h"
#include "../monster.h"
#include "../npc.h"
#include "../performance_metrics.h"
#include "../movement.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../tile.h"

#include "test_support.h"

#include <filesystem>

struct CreatureWalkTestAccess
{
	static void pathReady(Creature& creature, size_t steps = 7)
	{
		creature.hasFollowPath = true;
		creature.listWalkDir.assign(steps, DIRECTION_EAST);
		creature.isUpdatingPath = false;
		creature.forceUpdateFollowPath = false;
	}
	static bool pending(const Creature& creature) { return creature.isUpdatingPath; }
	static void walkStep(Creature& creature)
	{
		creature.lastStep = OTSYS_TIME() - static_cast<uint64_t>(std::max<int64_t>(1, creature.getStepDuration()) + 1);
		creature.onWalk();
	}
	static void clearPending(Creature& creature) { creature.isUpdatingPath = false; }
	static void forceRefresh(Creature& creature) { creature.forceUpdateFollowPath = true; }
};

struct MonsterTestAccess
{
	// Script overrides only: friends in view are never stored.
	static size_t friendOverrides(const Monster& monster) { return monster.friendOverrides.size(); }
	static bool selectBlocker(Monster& monster) { return monster.selectBlockerTarget(); }
};

namespace {

class TestCreature final : public Creature
{
public:
	const std::string& getName() const override { return name; }
	const std::string& getNameDescription() const override { return name; }
	std::string getDescription(int32_t) const override { return name; }
	CreatureType_t getType() const override { return CREATURETYPE_MONSTER; }
	void removeList() override {}
	void addList() override {}
	void setID() override
	{
		if (id == 0) {
			id = nextId++;
		}
	}
	void markDead() { health = 0; }

private:
	inline static uint32_t nextId = 0x50000000;
	std::string name = "monster target state test creature";
};

std::shared_ptr<Monster> makeMonster(bool target = false)
{
	auto type = std::make_shared<MonsterType>();
	type->name = target ? "Target State Enemy" : "Target State Test Monster";
	type->nameDescription = target ? "a target state enemy" : "a target state test monster";
	type->info.isHostile = true;
	type->info.faction = target ? FACTION_LIONUSURPERS : FACTION_LION;
	type->info.enemyFactions.insert(target ? FACTION_LION : FACTION_LIONUSURPERS);
	return std::make_shared<Monster>(type);
}

std::shared_ptr<Player> makePlayer()
{
	auto player = std::make_shared<Player>(nullptr);
	player->setName("Monster Target State Player");
	player->setGroup(std::make_shared<Group>());
	return player;
}

void ensureItemTypes()
{
	static const bool loaded = [] {
		const auto itemFile = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
		                      "data/items/items.otb";
		return Item::items.loadFromOtb(itemFile.string());
	}();
	CHECK(loaded);
}

void ensureTile(const Position& position)
{
	if (!g_game.map.getTile(position)) {
		g_game.map.setTile(position.x, position.y, position.z,
		                   std::make_unique<StaticTile>(position.x, position.y, position.z));
	}

	Tile* tile = g_game.map.getTile(position);
	if (!tile->getGround()) {
		tile->setGround(std::make_shared<Item>(0));
	}
}

void addStairHeight(Tile* tile)
{
	static const uint16_t heightItemId = [] {
		for (size_t id = 1; id < Item::items.size(); ++id) {
			const ItemType& itemType = Item::items[id];
			if (itemType.id != 0 && !itemType.isGroundTile() && itemType.hasHeight &&
			    (!itemType.blockSolid || itemType.moveable)) {
				return static_cast<uint16_t>(id);
			}
		}
		return uint16_t{0};
	}();
	CHECK(heightItemId != 0);
	for (uint8_t i = 0; i < 3; ++i) {
		auto item = std::make_shared<Item>(heightItemId);
		tile->internalAddThing(item.get());
	}
	CHECK(tile->hasHeight(3));
}

class WorldFixture
{
public:
	WorldFixture()
	    : oldChat(g_chat), oldEvents(g_events), oldGlobalEvents(g_globalEvents),
	      oldFactionSystem(ConfigManager::getBoolean(ConfigManager::MONSTER_FACTION_SYSTEM)),
	      oldRequirePlayer(ConfigManager::getBoolean(ConfigManager::MONSTER_FACTION_REQUIRE_PLAYER_NEARBY)),
	      previousMoveEvents(std::make_unique<MoveEvents>())
	{
		ensureItemTypes();
		g_chat = &chat;
		g_events = &events;
		g_globalEvents = &globalEvents;
		ConfigManager::setBoolean(ConfigManager::MONSTER_FACTION_SYSTEM, true);
		ConfigManager::setBoolean(ConfigManager::MONSTER_FACTION_REQUIRE_PLAYER_NEARBY, false);
		g_moveEvents.swap(previousMoveEvents);
	}

	~WorldFixture()
	{
		for (auto it = creatures.rbegin(); it != creatures.rend(); ++it) {
			if (auto creature = it->lock(); creature && !creature->isRemoved()) {
				g_game.removeCreature(creature.get(), false);
			}
		}
		g_moveEvents.swap(previousMoveEvents);
		ConfigManager::setBoolean(ConfigManager::MONSTER_FACTION_SYSTEM, oldFactionSystem);
		ConfigManager::setBoolean(ConfigManager::MONSTER_FACTION_REQUIRE_PLAYER_NEARBY, oldRequirePlayer);
		g_globalEvents = oldGlobalEvents;
		g_events = oldEvents;
		g_chat = oldChat;
	}

	void place(const std::shared_ptr<Creature>& creature, const Position& position)
	{
		creatures.push_back(creature);
		ensureTile(position);
		CHECK(g_game.internalPlaceCreature(creature.get(), position, false, true));
	}

private:
	Chat* oldChat;
	Events* oldEvents;
	GlobalEvents* oldGlobalEvents;
	Chat chat;
	Events events;
	GlobalEvents globalEvents;
	bool oldFactionSystem;
	bool oldRequirePlayer;
	std::unique_ptr<MoveEvents> previousMoveEvents;
	std::vector<std::weak_ptr<Creature>> creatures;
};

void selectTarget(const std::shared_ptr<Monster>& monster, const std::shared_ptr<Creature>& target)
{
	monster->addTarget(target.get());
	CHECK(monster->getTargetList().size() == 1);
	CHECK(monster->setAttackedCreature(target.get()));
	CHECK(monster->setFollowCreature(target.get()));
	monster->setIdle(false);
}

void moveCreatureForMonster(const std::shared_ptr<Creature>& creature, const Position& newPosition)
{
	ensureTile(newPosition);
	Tile* expectedTile = g_game.map.getTile(newPosition);
	CHECK(g_game.internalMoveCreature(*creature, *expectedTile, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
	CHECK(creature->getPosition() == newPosition);
	CHECK(creature->getTile() == expectedTile);
}

void moveCreatureByDirection(const std::shared_ptr<Creature>& creature, Direction direction,
                             const Position& expectedPosition)
{
	ensureTile(expectedPosition);
	Tile* expectedTile = g_game.map.getTile(expectedPosition);
	const ReturnValue result = g_game.internalMoveCreature(creature.get(), direction, FLAG_NOLIMIT);
	if (result != RETURNVALUE_NOERROR) {
		throw std::runtime_error("directional creature move failed with ReturnValue " +
		                         std::to_string(static_cast<uint8_t>(result)));
	}
	CHECK(creature->getPosition() == expectedPosition);
	CHECK(creature->getTile() == expectedTile);
}

void flushCreatureChecks()
{
	for (size_t index = 0; index < EVENT_CREATURECOUNT; ++index) {
		g_game.checkCreatures(index);
	}
}

bool hasTarget(const std::shared_ptr<Monster>& monster, const Creature* creature)
{
	return std::ranges::any_of(monster->getTargetList(), [creature](const auto& weakRef) {
		return weakRef.lock().get() == creature;
	});
}

} // namespace

TEST_CASE(monster_removes_leaving_creature_by_identity)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = std::make_shared<TestCreature>();
	world.place(monster, Position{500, 500, 7});
	world.place(target, Position{501, 500, 7});
	selectTarget(monster, target);
	target->markDead();

	monster->onRemoveCreature(target.get(), false);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());
}

TEST_CASE(monster_keeps_other_valid_target_after_one_leaves)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto firstTarget = std::make_shared<TestCreature>();
	auto secondTarget = makeMonster(true);
	world.place(monster, Position{510, 500, 7});
	world.place(firstTarget, Position{511, 500, 7});
	world.place(secondTarget, Position{512, 500, 7});
	selectTarget(monster, firstTarget);
	monster->addTarget(secondTarget.get());
	CHECK(monster->getTargetList().size() == 2);

	monster->onRemoveCreature(firstTarget.get(), false);

	CHECK(monster->getTargetList().size() == 1);
	CHECK(monster->getTargetList().front().lock() == secondTarget);
	CHECK(!monster->getIdleStatus());
}

TEST_CASE(monster_prunes_target_removed_without_leave_callback)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{520, 500, 7});
	world.place(target, Position{521, 500, 7});
	selectTarget(monster, target);

	// A different instance prevents the normal removal callback from reaching
	// the monster, reproducing stale state after an external transition.
	target->setInstanceID(1);
	CHECK(g_game.removeCreature(target.get(), false));
	std::weak_ptr<Monster> expiredTarget = target;
	target.reset();
	flushCreatureChecks();
	CHECK(expiredTarget.expired());
	monster->onThink(EVENT_CREATURE_THINK_INTERVAL);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());
}

TEST_CASE(monster_stays_active_while_aggressive_condition_exists)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = std::make_shared<TestCreature>();
	world.place(monster, Position{530, 500, 7});
	world.place(target, Position{531, 500, 7});
	selectTarget(monster, target);
	CHECK(monster->addCondition(
	    Condition::createCondition(CONDITIONID_COMBAT, CONDITION_INFIGHT, 10'000, 0, false, 0, true)));

	monster->onRemoveCreature(target.get(), false);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getIdleStatus());

	monster->removeCondition(CONDITION_INFIGHT, true);
	CHECK(monster->getIdleStatus());
}

TEST_CASE(summon_preserves_master_follow_across_floor_change)
{
	WorldFixture world;
	auto summon = makeMonster();
	auto master = std::make_shared<TestCreature>();
	const Position summonPosition{540, 500, 7};
	const Position oldMasterPosition{541, 500, 7};
	const Position newMasterPosition{541, 500, 8};
	world.place(summon, summonPosition);
	world.place(master, oldMasterPosition);
	ensureTile(newMasterPosition);
	CHECK(summon->setMaster(master.get()));
	CHECK(summon->setFollowCreature(master.get()));

	moveCreatureForMonster(master, newMasterPosition);

	CHECK(summon->getMaster() == master);
	CHECK(summon->getFollowCreatureShared() == master);
}

TEST_CASE(monster_does_not_duplicate_known_target)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{550, 500, 7});
	world.place(target, Position{551, 500, 7});

	monster->addTarget(target.get());
	monster->addTarget(target.get());

	CHECK(monster->getTargetList().size() == 1);
}

TEST_CASE(monster_cleans_target_that_moves_out_of_view)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	const Position oldPosition{560, 500, 7};
	const Position newPosition{590, 500, 7};
	world.place(monster, Position{559, 500, 7});
	world.place(target, oldPosition);
	selectTarget(monster, target);

	moveCreatureForMonster(target, newPosition);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());
}

TEST_CASE(monster_cleans_target_that_changes_floor)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	const Position oldPosition{600, 500, 7};
	const Position newPosition{600, 500, 6};
	world.place(monster, Position{599, 500, 7});
	world.place(target, oldPosition);
	selectTarget(monster, target);
	CHECK(monster->canSee(oldPosition));
	CHECK(Creature::canSee(monster->getPosition(), oldPosition, Map::maxClientViewportX + 1,
	                       Map::maxClientViewportY + 1));
	CHECK(Creature::canSee(monster->getPosition(), newPosition, Map::maxClientViewportX + 1,
	                       Map::maxClientViewportY + 1));
	CHECK(!monster->canSee(newPosition));

	moveCreatureForMonster(target, newPosition);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());

	moveCreatureForMonster(target, oldPosition);
	CHECK(hasTarget(monster, target.get()));
	CHECK(!monster->getIdleStatus());
}

TEST_CASE(monster_cleans_target_that_enters_protection_zone)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	const Position oldPosition{610, 500, 7};
	const Position newPosition{612, 500, 7};
	world.place(monster, Position{609, 500, 7});
	world.place(target, oldPosition);
	selectTarget(monster, target);
	ensureTile(newPosition);
	g_game.map.getTile(newPosition)->setFlag(TILESTATE_PROTECTIONZONE);

	moveCreatureForMonster(target, newPosition);
	CHECK(target->getZone() == ZONE_PROTECTION);

	CHECK(monster->getTargetList().empty());
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());

	moveCreatureForMonster(target, oldPosition);
	CHECK(target->getZone() != ZONE_PROTECTION);
	CHECK(hasTarget(monster, target.get()));
	CHECK(!monster->getIdleStatus());
}

TEST_CASE(monster_prunes_expired_friend_reference)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto friendMonster = makeMonster();
	world.place(monster, Position{620, 500, 7});
	world.place(friendMonster, Position{621, 500, 7});
	monster->addFriend(friendMonster.get());
	CHECK(!monster->getFriendList().empty());

	friendMonster->setInstanceID(1);
	CHECK(g_game.removeCreature(friendMonster.get(), false));
	std::weak_ptr<Monster> expiredFriend = friendMonster;
	friendMonster.reset();
	flushCreatureChecks();
	CHECK(expiredFriend.expired());
	monster->onThink(EVENT_CREATURE_THINK_INTERVAL);

	CHECK(monster->getFriendList().empty());
}

TEST_CASE(monster_friend_list_is_validated_on_read)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto friendMonster = makeMonster();
	world.place(monster, Position{640, 500, 7});
	world.place(friendMonster, Position{690, 530, 7});
	CHECK(monster->addFriend(friendMonster.get()));

	// Added while out of view, so no leave callback ever reaches the monster: the
	// entry stays stored and the read leaves it out.
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 1);
	CHECK(monster->getFriendList().empty());
}

TEST_CASE(monster_removes_friend_that_leaves_view)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto friendMonster = makeMonster();
	auto otherFriend = makeMonster();
	world.place(monster, Position{650, 500, 7});
	world.place(friendMonster, Position{651, 500, 7});
	world.place(otherFriend, Position{650, 501, 7});
	CHECK(monster->addFriend(friendMonster.get()));
	CHECK(monster->addFriend(otherFriend.get()));

	moveCreatureForMonster(friendMonster, Position{690, 500, 7});
	// Dropped by the leave itself, not by a read.
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 1);

	const auto friends = monster->getFriendList();
	CHECK(friends.size() == 1);
	CHECK(friends.front() == otherFriend);
}

TEST_CASE(monster_friend_set_stays_bounded_without_moving)
{
	WorldFixture world;
	auto monster = makeMonster();
	world.place(monster, Position{660, 500, 7});
	// The monster never moves and no leave callback reaches it: every friend is
	// stale on purpose (out of view). Insertions alone keep the set bounded.
	std::vector<std::shared_ptr<Monster>> farAway;
	size_t maxStored = 0;
	for (uint16_t i = 0; i < 40; ++i) {
		auto creature = makeMonster();
		world.place(creature, Position{static_cast<uint16_t>(700 + i), 530, 7});
		CHECK(monster->addFriend(creature.get()));
		maxStored = std::max(maxStored, MonsterTestAccess::friendOverrides(*monster));
		farAway.push_back(std::move(creature));
	}
	CHECK(maxStored < 40);
	CHECK(maxStored <= 16);
	CHECK(monster->getFriendList().empty());
}

TEST_CASE(monster_self_move_drops_script_friends_out_of_view)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	auto farAway = makeMonster();
	world.place(monster, Position{670, 500, 7});
	world.place(target, Position{672, 500, 7});
	world.place(farAway, Position{720, 530, 7});
	selectTarget(monster, target);
	auto nearby = makeMonster();
	world.place(nearby, Position{671, 502, 7});
	CHECK(monster->removeFriend(nearby.get()));
	CHECK(monster->addFriend(farAway.get()));
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 2);
	moveCreatureByDirection(monster, DIRECTION_SOUTH, Position{670, 501, 7});
	// No leave callback for what the monster itself walked away from: its own step
	// drops that entry and keeps the one for the creature still in view.
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 1);
	CHECK(monster->getFriendList().empty());
}

TEST_CASE(monster_walking_away_and_back_forgets_script_friend_changes)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	auto friendMonster = makeMonster();
	const Position start{800, 500, 7};
	const Position away{801, 500, 7};
	world.place(monster, start);
	world.place(target, Position{803, 500, 7});
	// On the last column the monster sees: one step east takes it out of view.
	world.place(friendMonster, Position{static_cast<uint16_t>(start.x - Map::maxClientViewportX - 1), 500, 7});
	selectTarget(monster, target);
	CHECK(monster->getFriendList().size() == 1);
	CHECK(monster->removeFriend(friendMonster.get()));
	CHECK(monster->getFriendList().empty());
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 1);

	moveCreatureByDirection(monster, DIRECTION_EAST, away);
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 0);
	CHECK(monster->getFriendList().empty());

	moveCreatureByDirection(monster, DIRECTION_WEST, start);
	CHECK(monster->getFriendList().size() == 1);
	CHECK(monster->getFriendList().front() == friendMonster);
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 0);
}

TEST_CASE(active_monster_lists_friends_in_view_without_storing_them)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	auto nearFriend = makeMonster();
	auto farFriend = makeMonster();
	auto otherInstance = makeMonster();
	world.place(monster, Position{680, 500, 7});
	world.place(target, Position{682, 500, 7});
	world.place(nearFriend, Position{681, 501, 7});
	world.place(farFriend, Position{720, 530, 7});
	world.place(otherInstance, Position{681, 499, 7});
	otherInstance->setInstanceID(7);

	// Idle monsters track nobody.
	CHECK(monster->getIdleStatus());
	CHECK(monster->getFriendList().empty());

	selectTarget(monster, target);
	monster->setIdle(false);
	const auto has = [&](const std::shared_ptr<Monster>& creature) {
		const auto friends = monster->getFriendList();
		return std::ranges::count(friends, std::static_pointer_cast<Creature>(creature)) == 1;
	};
	CHECK(has(nearFriend));
	CHECK(!has(farFriend));
	CHECK(!has(otherInstance));
	CHECK(!has(monster));

	// Walking in and out of view changes the result with nothing stored.
	moveCreatureForMonster(farFriend, Position{683, 501, 7});
	CHECK(has(farFriend));
	moveCreatureForMonster(nearFriend, Position{720, 531, 7});
	CHECK(!has(nearFriend));
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 0);
}

TEST_CASE(script_friend_removal_lasts_until_friend_is_noticed_again)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	auto friendMonster = makeMonster();
	world.place(monster, Position{690, 500, 7});
	world.place(target, Position{692, 500, 7});
	world.place(friendMonster, Position{691, 501, 7});
	selectTarget(monster, target);
	monster->setIdle(false);
	const auto listed = [&] {
		const auto friends = monster->getFriendList();
		return std::ranges::count(friends, std::static_pointer_cast<Creature>(friendMonster)) == 1;
	};

	CHECK(listed());
	CHECK(!monster->addFriend(friendMonster.get())); // already known
	CHECK(monster->removeFriend(friendMonster.get()));
	CHECK(!monster->removeFriend(friendMonster.get()));
	CHECK(!listed());
	CHECK(monster->addFriend(friendMonster.get()));
	CHECK(listed());

	CHECK(monster->removeFriend(friendMonster.get()));
	moveCreatureForMonster(friendMonster, Position{740, 530, 7});
	moveCreatureForMonster(friendMonster, Position{691, 501, 7});
	CHECK(listed());
	CHECK(MonsterTestAccess::friendOverrides(*monster) == 0);
}

TEST_CASE(familiar_preserves_master_follow_across_floor_change)
{
	WorldFixture world;
	auto familiar = makeMonster();
	auto master = std::make_shared<TestCreature>();
	const Position oldMasterPosition{631, 500, 7};
	const Position newMasterPosition{631, 500, 8};
	world.place(familiar, Position{630, 500, 7});
	world.place(master, oldMasterPosition);
	familiar->setGuildEmblem(GUILDEMBLEM_ALLY);
	CHECK(familiar->setMaster(master.get()));
	CHECK(familiar->setFollowCreature(master.get()));

	moveCreatureForMonster(master, newMasterPosition);

	CHECK(familiar->getMaster() == master);
	CHECK(familiar->getFollowCreatureShared() == master);
}

TEST_CASE(removing_master_definitively_removes_summon)
{
	WorldFixture world;
	auto master = std::make_shared<TestCreature>();
	auto summon = makeMonster();
	world.place(master, Position{640, 500, 7});
	world.place(summon, Position{641, 500, 7});
	CHECK(summon->setMaster(master.get()));
	CHECK(summon->setFollowCreature(master.get()));

	CHECK(g_game.removeCreature(master.get(), true));

	CHECK(master->isRemoved());
	CHECK(summon->isRemoved());
	CHECK(!summon->getMaster());
	CHECK(!summon->getFollowCreatureShared());
}

TEST_CASE(monster_can_return_to_combat_after_becoming_idle)
{
	WorldFixture world;
	auto monster = makeMonster();
	world.place(monster, Position{650, 500, 7});
	monster->setIdle(false);
	monster->setIdle(false);
	monster->onThink(EVENT_CREATURE_THINK_INTERVAL);
	CHECK(monster->getIdleStatus());

	auto target = makeMonster(true);
	world.place(target, Position{651, 500, 7});
	monster->addTarget(target.get());
	CHECK(monster->selectTarget(target.get()));
	monster->setIdle(false);

	CHECK(!monster->getIdleStatus());
	CHECK(monster->getAttackedCreatureShared() == target);
	CHECK(monster->getFollowCreatureShared() == target);
}

TEST_CASE(monsters_clean_all_player_target_states_after_real_floor_transition)
{
	WorldFixture world;
	auto monsterA = makeMonster();
	auto monsterB = makeMonster();
	auto monsterC = makeMonster();
	auto player = makePlayer();
	const Position oldPosition{900, 500, 7};
	const Position newPosition{901, 500, 6};
	world.place(monsterA, Position{899, 499, 7});
	world.place(monsterB, Position{899, 500, 7});
	world.place(monsterC, Position{899, 501, 7});
	world.place(player, oldPosition);
	ensureTile(newPosition);
	addStairHeight(player->getTile());

	CHECK(monsterA->canSee(oldPosition));
	CHECK(Creature::canSee(monsterA->getPosition(), newPosition, Map::maxClientViewportX + 1,
	                       Map::maxClientViewportY + 1));
	CHECK(!monsterA->canSee(newPosition));
	selectTarget(monsterA, player);
	CHECK(monsterB->addTarget(player.get()));
	CHECK(monsterB->setFollowCreature(player.get()));
	monsterB->setAttackedCreature(nullptr);
	CHECK(monsterC->addTarget(player.get()));
	monsterC->setAttackedCreature(nullptr);
	monsterC->setFollowCreature(nullptr);
	CHECK(hasTarget(monsterA, player.get()));
	CHECK(hasTarget(monsterB, player.get()));
	CHECK(hasTarget(monsterC, player.get()));

	moveCreatureByDirection(player, DIRECTION_EAST, newPosition);

	for (const auto& monster : {monsterA, monsterB, monsterC}) {
		CHECK(!hasTarget(monster, player.get()));
		CHECK(!monster->getAttackedCreatureShared());
		CHECK(!monster->getFollowCreatureShared());
		CHECK(monster->getIdleStatus());
		CHECK(!monster->isCreatureCheckEnabled());
	}
	// Execute the work an already queued follow task would perform. The stale
	// task must observe the cleared follow pointer and stop before pathfinding.
	g_game.updateCreatureWalk(monsterA->getID());
	CHECK(monsterA->getIdleStatus());
	CHECK(!monsterA->getFollowCreatureShared());

	moveCreatureByDirection(player, DIRECTION_WEST, oldPosition);
	for (const auto& monster : {monsterA, monsterB, monsterC}) {
		CHECK(hasTarget(monster, player.get()));
		CHECK(!monster->getIdleStatus());
		CHECK(monster->isCreatureCheckEnabled());
	}
}

TEST_CASE(monster_does_not_readd_player_during_same_position_instance_change)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto newInstanceMonster = makeMonster();
	auto player = makePlayer();
	const Position position{920, 500, 7};
	world.place(monster, Position{919, 500, 7});
	newInstanceMonster->setInstanceID(7);
	world.place(newInstanceMonster, Position{921, 500, 7});
	world.place(player, position);
	selectTarget(monster, player);

	player->setInstanceID(7);

	CHECK(player->getPosition() == position);
	CHECK(player->getTile() == g_game.map.getTile(position));
	CHECK(player->getInstanceID() == 7);
	CHECK(!hasTarget(monster, player.get()));
	CHECK(!monster->getAttackedCreatureShared());
	CHECK(!monster->getFollowCreatureShared());
	CHECK(monster->getIdleStatus());
	CHECK(hasTarget(newInstanceMonster, player.get()));
	CHECK(!newInstanceMonster->getIdleStatus());
}

TEST_CASE(moving_monster_discovers_new_stationary_target)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto followedTarget = makeMonster(true);
	auto stationaryTarget = makeMonster(true);
	const Position oldPosition{940, 500, 7};
	const Position newPosition{941, 500, 7};
	world.place(monster, oldPosition);
	world.place(followedTarget, Position{940, 501, 7});
	world.place(stationaryTarget, Position{950, 500, 7});
	selectTarget(monster, followedTarget);
	CHECK(!hasTarget(monster, stationaryTarget.get()));
	CHECK(!monster->canSee(stationaryTarget->getPosition()));

	moveCreatureForMonster(monster, newPosition);

	CHECK(monster->canSee(stationaryTarget->getPosition()));
	CHECK(hasTarget(monster, followedTarget.get()));
	CHECK(hasTarget(monster, stationaryTarget.get()));
}

TEST_CASE(monster_player_proximity_uses_viewer_floors_and_native_instance)
{
	for (const auto& [floor, instance, expected] : {
	         std::tuple<uint8_t, uint32_t, bool>{7, 0, true}, {8, 0, false}, {4, 0, false}, {7, 2, false}}) {
		WorldFixture world;
		auto player = makePlayer();
		player->setInstanceID(instance);
		world.place(player, Position{1000, 700, floor});
		auto monster = makeMonster();
		world.place(monster, Position{1000, 700, 7});
		CHECK(monster->hasPlayerNearby() == expected);
	}
}

TEST_CASE(monster_player_proximity_preserves_its_configured_horizontal_range)
{
	WorldFixture world;
	auto player = makePlayer();
	world.place(player, Position{1081, 700, 7});
	auto monster = makeMonster();
	world.place(monster, Position{1100, 700, 7});
	CHECK(monster->hasPlayerNearby(20));
}

TEST_CASE(npc_activity_spectators_preserve_local_floor_range_and_instance)
{
	for (const auto& [floor, instance, expected] : {
	         std::tuple<uint8_t, uint32_t, bool>{7, 0, true}, {6, 0, true}, {4, 0, false}, {8, 0, false}, {7, 2, false}}) {
		WorldFixture world;
		auto player = makePlayer();
		player->setInstanceID(instance);
		world.place(player, Position{1200, 700, floor});
		auto npc = std::make_shared<Npc>("Proximity regression");
		world.place(npc, Position{1200, 700, 7});
		CHECK(!npc->getSpectators().empty() == expected);
	}
}

TEST_CASE(npc_activity_spectators_preserve_the_existing_horizontal_viewport)
{
	WorldFixture world;
	auto player = makePlayer();
	world.place(player, Position{static_cast<uint16_t>(1300 + Npcs::ViewportX - 1), 700, 7});
	auto npc = std::make_shared<Npc>("Proximity range regression");
	world.place(npc, Position{1300, 700, 7});
	CHECK(!npc->canSee(player->getPosition()));
	CHECK(npc->getSpectators().size() == 1);
}

TEST_CASE(monster_reuses_remaining_follow_steps_between_its_own_moves)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1500, 1500, 7});
	world.place(target, Position{1508, 1500, 7});
	selectTarget(monster, target);
	CreatureWalkTestAccess::pathReady(*monster);
	ensureTile(Position{1501, 1500, 7});
	CreatureWalkTestAccess::walkStep(*monster);
	CHECK(monster->getPosition() == (Position{1501,1500,7}));
	CHECK(!CreatureWalkTestAccess::pending(*monster));
	CHECK(monster->getFollowCreatureShared() == target);
}

TEST_CASE(monster_refreshes_path_when_target_moves)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1540, 1500, 7});
	world.place(target, Position{1548, 1500, 7});
	selectTarget(monster, target);
	CreatureWalkTestAccess::pathReady(*monster);
	moveCreatureForMonster(target, Position{1548, 1501, 7});
	CHECK(CreatureWalkTestAccess::pending(*monster));
}

TEST_CASE(monster_refreshes_invalidated_or_externally_moved_paths)
{
	for (int kind = 0; kind < 4; ++kind) {
		WorldFixture world;
		auto monster = makeMonster();
		auto target = makeMonster(true);
		const auto x = static_cast<uint16_t>(1580 + kind * 40);
		world.place(monster, Position{x, 1500, 7});
		world.place(target, Position{static_cast<uint16_t>(x + 8), 1500, 7});
		selectTarget(monster, target);
		CreatureWalkTestAccess::pathReady(*monster, kind == 0 ? 0 : 8);
		if (kind == 1) CreatureWalkTestAccess::forceRefresh(*monster);
		moveCreatureForMonster(monster, Position{static_cast<uint16_t>(x + (kind == 2 ? 2 : 1)), 1500, 7});
		CHECK(CreatureWalkTestAccess::pending(*monster));
	}
}

TEST_CASE(arrived_melee_wakes_on_target_movement_and_forced_refresh)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1710, 1500, 7});
	world.place(target, Position{1711, 1500, 7});
	selectTarget(monster, target);
	CreatureWalkTestAccess::pathReady(*monster, 0);
	monster->Creature::onThink(2000);
	CHECK(CreatureWalkTestAccess::pending(*monster)); // off: it asks again even though it arrived

	struct Restore
	{
		~Restore() { ConfigManager::setBoolean(ConfigManager::MONSTER_EVENT_FOLLOW, false); }
	} restore;
	ConfigManager::setBoolean(ConfigManager::MONSTER_EVENT_FOLLOW, true);
	CreatureWalkTestAccess::pathReady(*monster, 0);
	monster->Creature::onThink(2000);
	CHECK(!CreatureWalkTestAccess::pending(*monster));
	CreatureWalkTestAccess::forceRefresh(*monster);
	monster->Creature::onThink(10);
	CHECK(CreatureWalkTestAccess::pending(*monster));
	CreatureWalkTestAccess::pathReady(*monster, 0);
	moveCreatureForMonster(target, Position{1712, 1500, 7});
	CHECK(CreatureWalkTestAccess::pending(*monster));
}

TEST_CASE(arrived_melee_asks_for_no_route_from_the_walk_callback)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1720, 1500, 7});
	world.place(target, Position{1721, 1500, 7});
	selectTarget(monster, target);
	struct Restore
	{
		~Restore() { ConfigManager::setBoolean(ConfigManager::MONSTER_EVENT_FOLLOW, false); }
	} restore;

	CreatureWalkTestAccess::pathReady(*monster, 0);
	CreatureWalkTestAccess::walkStep(*monster);
	CHECK(CreatureWalkTestAccess::pending(*monster)); // off: every walk callback asks again

	ConfigManager::setBoolean(ConfigManager::MONSTER_EVENT_FOLLOW, true);
	CreatureWalkTestAccess::pathReady(*monster, 0);
	CreatureWalkTestAccess::walkStep(*monster);
	CHECK(!CreatureWalkTestAccess::pending(*monster));

	moveCreatureForMonster(target, Position{1723, 1500, 7});
	CreatureWalkTestAccess::pathReady(*monster, 0);
	CreatureWalkTestAccess::walkStep(*monster);
	CHECK(CreatureWalkTestAccess::pending(*monster)); // the target left: follow it again
}

TEST_CASE(monster_keeps_periodic_follow_refresh)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1700, 1500, 7});
	world.place(target, Position{1708, 1500, 7});
	selectTarget(monster, target);
	CreatureWalkTestAccess::pathReady(*monster);
	monster->onThink(2000);
	CHECK(CreatureWalkTestAccess::pending(*monster));
}

TEST_CASE(monster_refreshes_after_a_step_event_moves_it_again)
{
	for (const auto direction : {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_WEST}) {
		WorldFixture world;
		auto monster = makeMonster();
		auto target = makeMonster(true);
		const Position start{1800, 1500, 7};
		const Position planned{1801, 1500, 7};
		const Position redirected = getNextPosition(direction, planned);
		world.place(monster, start);
		world.place(target, Position{1808, 1500, 7});
		selectTarget(monster, target);
		CreatureWalkTestAccess::pathReady(*monster);
		ensureTile(planned);
		ensureTile(redirected);
		bool callbackRan = false;
		auto movement = std::make_unique<MoveEvent>(g_moveEvents->getScriptInterfacePtr());
		movement->setEventType(MOVE_EVENT_STEP_IN);
		movement->addPosList(planned);
		movement->stepFunction = [&](Creature* creature, Item*, const Position&) -> uint32_t {
			CHECK(creature == monster.get());
			CHECK(!callbackRan);
			callbackRan = true;
			CHECK(!CreatureWalkTestAccess::pending(*monster));
			CHECK(g_game.internalMoveCreature(creature, direction, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
			return 1;
		};
		CHECK(g_moveEvents->registerLuaEvent(movement.release()));
		CreatureWalkTestAccess::walkStep(*monster);
		CHECK(callbackRan);
		CHECK(monster->getPosition() == redirected);
		CHECK(monster->getFollowCreatureShared() == target);
		CHECK(CreatureWalkTestAccess::pending(*monster));
	}
}

TEST_CASE(monster_does_not_reuse_a_planned_notification_for_a_nested_round_trip)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto target = makeMonster(true);
	world.place(monster, Position{1840, 1500, 7});
	world.place(target, Position{1848, 1500, 7});
	selectTarget(monster, target);
	CreatureWalkTestAccess::pathReady(*monster);
	const Position planned{1841, 1500, 7};
	ensureTile(planned);
	bool callbackRan = false;
	auto movement = std::make_unique<MoveEvent>(g_moveEvents->getScriptInterfacePtr());
	movement->setEventType(MOVE_EVENT_STEP_IN);
	movement->addPosList(planned);
	movement->stepFunction = [&](Creature* creature, Item*, const Position&) -> uint32_t {
		if (callbackRan) return 1;
		callbackRan = true;
		CHECK(g_game.internalMoveCreature(creature, DIRECTION_WEST, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
		CHECK(CreatureWalkTestAccess::pending(*monster));
		// Observe the second notification independently of the first request.
		CreatureWalkTestAccess::clearPending(*monster);
		CHECK(g_game.internalMoveCreature(creature, DIRECTION_EAST, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
		CHECK(CreatureWalkTestAccess::pending(*monster));
		return 1;
	};
	CHECK(g_moveEvents->registerLuaEvent(movement.release()));
	CreatureWalkTestAccess::walkStep(*monster);
	CHECK(callbackRan);
	CHECK(monster->getPosition() == planned);
	CHECK(monster->getFollowCreatureShared() == target);
}

TEST_CASE(crowd_100_monsters_does_not_request_500_redundant_paths)
{
	WorldFixture world;
	size_t redundant = 0;
	for (uint16_t i = 0; i < 100; ++i) {
		auto monster = makeMonster();
		auto target = makeMonster(true);
		const auto x = static_cast<uint16_t>(2000 + (i % 10) * 40);
		const auto y = static_cast<uint16_t>(2000 + (i / 10) * 40);
		world.place(monster, Position{x, y, 7});
		world.place(target, Position{static_cast<uint16_t>(x + 8), y, 7});
		selectTarget(monster, target);
		CreatureWalkTestAccess::pathReady(*monster);
		for (uint16_t step = 1; step <= 5; ++step) {
			const Position expected{static_cast<uint16_t>(x + step), y, 7};
			ensureTile(expected);
			CreatureWalkTestAccess::walkStep(*monster);
			CHECK(monster->getPosition() == expected);
			if (CreatureWalkTestAccess::pending(*monster)) ++redundant;
			CreatureWalkTestAccess::clearPending(*monster);
		}
	}
	std::cout << "CROWD_FOLLOW monsters=100 moves=500 redundant_path_requests=" << redundant << '\n';
	CHECK(redundant == 0);
}


// A melee monster whose path to its target is blocked attacks the creature in the way
// only if that creature is an opponent; it never switches to an ally or to the target
// it already follows.
TEST_CASE(monster_attacks_an_opponent_blocking_its_way_but_never_an_ally)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto followed = makeMonster(true);
	auto ally = makeMonster();
	auto enemy = makeMonster(true);
	const Position start{960, 500, 7};
	const Position between{961, 500, 7};
	world.place(monster, start);
	world.place(followed, Position{962, 500, 7});
	selectTarget(monster, followed);

	// Nothing in the way: no switch.
	ensureTile(between);
	CHECK(!MonsterTestAccess::selectBlocker(*monster));
	CHECK(monster->getAttackedCreatureShared() == followed);

	// An ally in the way is never attacked.
	world.place(ally, between);
	monster->addTarget(ally.get()); // even if listed, an ally is no opponent
	CHECK(!MonsterTestAccess::selectBlocker(*monster));
	CHECK(monster->getAttackedCreatureShared() == followed);
	g_game.removeCreature(ally.get(), false);

	// An opponent in the way becomes the target.
	world.place(enemy, between);
	monster->addTarget(enemy.get()); // a known target, as after discovery
	CHECK(hasTarget(monster, enemy.get()));
	CHECK(MonsterTestAccess::selectBlocker(*monster));
	CHECK(monster->getAttackedCreatureShared() == enemy);
}

TEST_CASE(monster_does_not_treat_its_followed_target_as_a_blocker)
{
	WorldFixture world;
	auto monster = makeMonster();
	auto followed = makeMonster(true);
	world.place(monster, Position{970, 500, 7});
	world.place(followed, Position{971, 500, 7}); // the target itself is the next tile
	selectTarget(monster, followed);
	CHECK(!MonsterTestAccess::selectBlocker(*monster));
	CHECK(monster->getAttackedCreatureShared() == followed);
}

TEST_CASE(creature_step_queries_spectators_only_for_what_they_need)
{
	WorldFixture world;
	auto npc = std::make_shared<TestCreature>();
	const Position from{760, 500, 7};
	const Position to{761, 500, 7};
	world.place(npc, from);
	ensureTile(to);

	struct MetricsScope
	{
		bool previous = g_performanceMetrics.isEnabled();
		MetricsScope() { g_performanceMetrics.setEnabled(true); }
		~MetricsScope() { g_performanceMetrics.setEnabled(previous); }
	} metricsScope;
	const auto queriesOf = [](const auto& step) {
		const auto before = g_performanceMetrics.getMetricCalls(PerformanceMetric::MapGetSpectators);
		step();
		return g_performanceMetrics.getMetricCalls(PerformanceMetric::MapGetSpectators) - before;
	};

	// One query: the spectators of the step itself.
	CHECK(queriesOf([&] { moveCreatureForMonster(npc, to); }) == 1);

	// A source tile over the update threshold still refreshes its viewers.
	Tile* crowded = g_game.map.getTile(to);
	for (size_t i = 0; i <= TILE_UPDATE_THRESHOLD; ++i) {
		crowded->internalAddThing(std::make_shared<Item>(0).get());
	}
	CHECK(queriesOf([&] { moveCreatureForMonster(npc, from); }) == 2);
}

TEST_CASE(player_step_closes_containers_out_of_reach)
{
	WorldFixture world;
	static const uint16_t containerId = [] {
		for (size_t id = 1; id < Item::items.size(); ++id) {
			if (Item::items[id].id != 0 && Item::items[id].isContainer()) {
				return static_cast<uint16_t>(id);
			}
		}
		return uint16_t{0};
	}();
	CHECK(containerId != 0);

	auto player = makePlayer();
	auto bystander = makePlayer();
	world.place(player, Position{770, 500, 7});
	world.place(bystander, Position{771, 500, 7});
	auto container = Item::CreateItemAsContainer(containerId, 1);
	CHECK(container);
	g_game.map.getTile(Position{770, 500, 7})->internalAddThing(container.get());
	player->addContainer(0, container.get());
	bystander->addContainer(0, container.get());
	CHECK(player->getOpenContainers().size() == 1);

	moveCreatureForMonster(player, Position{770, 501, 7});
	CHECK(player->getOpenContainers().size() == 1);
	moveCreatureForMonster(player, Position{770, 502, 7});
	CHECK(player->getOpenContainers().empty());
	// Somebody else's step does not touch a player who stayed in reach.
	CHECK(bystander->getOpenContainers().size() == 1);
}

TFS_TEST_MAIN()
