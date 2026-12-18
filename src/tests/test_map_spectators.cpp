#include "../otpch.h"

#include "../creature.h"
#include "../map.h"
#include "../player.h"
#include "../instance_utils.h"
#include "../tile.h"
#include "protocolgame_audit_support.h"
#include "test_support.h"

#include <random>
#include <set>

namespace {

class TestCreature : public Creature
{
public:
	const std::string& getName() const override { return name; }
	const std::string& getNameDescription() const override { return name; }
	std::string getDescription(int32_t) const override { return name; }
	CreatureType_t getType() const override { return CREATURETYPE_MONSTER; }
	void setID() override {}
	void removeList() override {}
	void addList() override {}

private:
	std::string name = "map spectator test creature";
};

class TestPlayer final : public TestCreature
{
public:
	CreatureType_t getType() const override { return CREATURETYPE_PLAYER; }
	Player* getPlayer() override { return reinterpret_cast<Player*>(this); }
	const Player* getPlayer() const override { return reinterpret_cast<const Player*>(this); }
};

class TestMonster final : public TestCreature
{
public:
	Monster* getMonster() override { return reinterpret_cast<Monster*>(this); }
	const Monster* getMonster() const override { return reinterpret_cast<const Monster*>(this); }
};

class TestNpc final : public TestCreature
{
public:
	CreatureType_t getType() const override { return CREATURETYPE_NPC; }
	Npc* getNpc() override { return reinterpret_cast<Npc*>(this); }
	const Npc* getNpc() const override { return reinterpret_cast<const Npc*>(this); }
};

void addCreature(Map& map, const Position& position, const std::shared_ptr<Creature>& creature)
{
	if (!map.getTile(position)) {
		map.setTile(position.x, position.y, position.z,
		            std::make_unique<StaticTile>(position.x, position.y, position.z));
	}

	Tile* tile = map.getTile(position);
	tile->internalAddThing(creature.get());
	map.getQTNode(position.x, position.y)->addCreature(creature.get());
}

void removeCreature(Map& map, const std::shared_ptr<Creature>& creature)
{
	Tile* tile = creature->getTile();
	const Position position = tile->getPosition();
	map.getQTNode(position.x, position.y)->removeCreature(creature.get());
	tile->removeThing(creature.get(), 0);
	creature->setParent(nullptr);
}

bool contains(const SpectatorVec& spectators, const Creature* expected)
{
	return std::ranges::any_of(spectators, [expected](const auto& spectator) { return spectator.get() == expected; });
}

} // namespace

TEST_CASE(spectator_queries_are_live_after_add_and_remove)
{
	Map map;
	const Position center{100, 100, 7};

	SpectatorVec beforeAdd;
	map.getSpectators(beforeAdd, center);
	CHECK(beforeAdd.empty());

	auto creature = std::make_shared<TestMonster>();
	addCreature(map, center, creature);

	SpectatorVec afterAdd;
	map.getSpectators(afterAdd, center);
	CHECK(contains(afterAdd, creature.get()));

	afterAdd = {};
	std::weak_ptr<TestMonster> weakCreature = creature;
	removeCreature(map, creature);

	SpectatorVec afterRemove;
	map.getSpectators(afterRemove, center);
	CHECK(!contains(afterRemove, creature.get()));

	creature.reset();
	CHECK(weakCreature.expired());
}

TEST_CASE(spectator_floor_rules_match_surface_and_underground_visibility)
{
	Map map;
	auto surfaceAbove = std::make_shared<TestMonster>();
	auto surfaceSame = std::make_shared<TestMonster>();
	auto underground = std::make_shared<TestMonster>();
	addCreature(map, Position{120, 120, 6}, surfaceAbove);
	addCreature(map, Position{120, 120, 7}, surfaceSame);
	addCreature(map, Position{120, 120, 8}, underground);

	SpectatorVec sameFloor;
	map.getSpectators(sameFloor, Position{120, 120, 7});
	CHECK(!contains(sameFloor, surfaceAbove.get()));
	CHECK(contains(sameFloor, surfaceSame.get()));
	CHECK(!contains(sameFloor, underground.get()));

	SpectatorVec surfaceMultiFloor;
	map.getSpectators(surfaceMultiFloor, Position{120, 120, 7}, true);
	CHECK(contains(surfaceMultiFloor, surfaceAbove.get()));
	CHECK(contains(surfaceMultiFloor, surfaceSame.get()));
	// Only player viewers on z8 are told about a z7 event (protocol visibility);
	// monsters and NPCs keep the surface +/-2 range and never cross below z7.
	CHECK(!contains(surfaceMultiFloor, underground.get()));

	SpectatorVec undergroundMultiFloor;
	map.getSpectators(undergroundMultiFloor, Position{120, 120, 8}, true);
	CHECK(contains(undergroundMultiFloor, surfaceAbove.get()));
	CHECK(contains(undergroundMultiFloor, surfaceSame.get()));
	CHECK(contains(undergroundMultiFloor, underground.get()));

	removeCreature(map, surfaceAbove);
	removeCreature(map, surfaceSame);
	removeCreature(map, underground);
}

TEST_CASE(spectator_type_filters_return_only_requested_categories)
{
	Map map;
	const Position center{140, 140, 7};
	auto player = std::make_shared<TestPlayer>();
	auto monster = std::make_shared<TestMonster>();
	auto npc = std::make_shared<TestNpc>();
	addCreature(map, center, player);
	addCreature(map, center, monster);
	addCreature(map, center, npc);

	SpectatorVec players;
	map.getSpectators(players, center, false, true);
	CHECK(players.size() == 1);
	CHECK(contains(players, player.get()));

	SpectatorVec monsters;
	map.getSpectators(monsters, center, false, false, 0, 0, 0, 0, true);
	CHECK(monsters.size() == 1);
	CHECK(contains(monsters, monster.get()));

	SpectatorVec npcs;
	map.getSpectators(npcs, center, false, false, 0, 0, 0, 0, false, true);
	CHECK(npcs.size() == 1);
	CHECK(contains(npcs, npc.get()));

	removeCreature(map, player);
	removeCreature(map, monster);
	removeCreature(map, npc);
}

TEST_CASE(multifloor_event_queries_include_every_protocol_visible_viewer)
{
	for (uint8_t eventFloor = 0; eventFloor < MAP_MAX_LAYERS; ++eventFloor) {
		const Position event{1000, 1000, eventFloor};
		Map map;
		std::vector<std::shared_ptr<Player>> viewers;
		for (uint8_t floor = 0; floor < MAP_MAX_LAYERS; ++floor) {
			for (const auto& [x, y] : {std::pair{-9, 0}, {8, 0}, {0, -7}, {0, 6}, {0, 0}, {12, 0}, {0, 12}}) {
				auto viewer = std::make_shared<Player>(nullptr);
				viewer->setGroup(std::make_shared<Group>());
				const int delta = eventFloor - floor;
				addCreature(map, Position{static_cast<uint16_t>(1000 + delta + x), static_cast<uint16_t>(1000 + delta + y), floor}, viewer);
				viewers.push_back(std::move(viewer));
			}
		}
		SpectatorVec spectators;
		map.getSpectators(spectators, event, true, true);
		for (const auto& viewer : viewers) {
			ProtocolGame protocol(nullptr);
			ProtocolGameAuditTestAccess::bind(protocol, viewer);
			if (ProtocolGameAuditTestAccess::canSee(protocol, event)) {
				CHECK(contains(spectators, viewer.get()));
			}
			const int delta = eventFloor - viewer->getPosition().z;
			if (std::abs(viewer->getPosition().getX() - event.getX() - delta) > Map::maxViewportX ||
			    std::abs(viewer->getPosition().getY() - event.getY() - delta) > Map::maxViewportY) {
				CHECK(!contains(spectators, viewer.get()));
			}
		}
		for (const auto& viewer : viewers) removeCreature(map, viewer);
	}
}

TEST_CASE(surface_event_queries_preserve_instance_filter_and_live_removal)
{
	Map map;
	const Position event{1100, 1100, 4};
	auto viewer = std::make_shared<Player>(nullptr);
	auto otherInstance = std::make_shared<Player>(nullptr);
	viewer->setInstanceID(1);
	otherInstance->setInstanceID(2);
	addCreature(map, Position{1097, 1097, 7}, viewer);
	addCreature(map, Position{1097, 1097, 7}, otherInstance);
	SpectatorVec spectators;
	map.getSpectators(spectators, event, true, true);
	InstanceUtils::filterByInstanceInPlace(spectators, 1);
	CHECK(contains(spectators, viewer.get()));
	CHECK(!contains(spectators, otherInstance.get()));
	removeCreature(map, viewer);
	spectators = {};
	map.getSpectators(spectators, event, true, true);
	CHECK(!contains(spectators, viewer.get()));
	removeCreature(map, otherInstance);
}

// A move asks for the spectators of both ends. getMoveSpectators answers an
// adjacent same-floor step with one scan; it must return exactly the union of
// getSpectators(oldPos, true) and getSpectators(newPos, true): every creature
// once, partitioned by type. Creatures of every type are scattered on every
// floor around centers on the surface, at the 5/6/7/8 floor edges and deep
// underground, next to leaf boundaries (FLOOR_SIZE) and in both leaf halves.
TEST_CASE(move_spectators_equal_the_union_of_both_end_queries)
{
	Map map;
	std::mt19937 rng(20261217);
	std::vector<std::shared_ptr<Creature>> creatures;
	const std::vector<Position> centers = {{1000, 1000, 7}, {1000, 1000, 6}, {1000, 1000, 5}, {1000, 1000, 0},
	                                       {1000, 1000, 8}, {1000, 1000, 9}, {1000, 1000, 15}, {1007, 1007, 7},
	                                       {1008, 1008, 7}, {1003, 1012, 10}};
	std::uniform_int_distribution<int> offset(-20, 20);
	std::uniform_int_distribution<int> floor(0, MAP_MAX_LAYERS - 1);
	std::uniform_int_distribution<int> kind(0, 2);
	for (int i = 0; i < 2500; ++i) {
		std::shared_ptr<Creature> creature;
		switch (kind(rng)) {
			case 0:
				creature = std::make_shared<TestPlayer>();
				break;
			case 1:
				creature = std::make_shared<TestMonster>();
				break;
			default:
				creature = std::make_shared<TestNpc>();
				break;
		}
		addCreature(map,
		            Position{static_cast<uint16_t>(1004 + offset(rng)), static_cast<uint16_t>(1004 + offset(rng)),
		                     static_cast<uint8_t>(floor(rng))},
		            creature);
		creatures.push_back(std::move(creature));
	}

	const auto asSet = [](const SpectatorVec& spectators) {
		std::set<const Creature*> set;
		for (const auto& spectator : spectators) {
			set.insert(spectator.get());
		}
		return set;
	};

	size_t checkedMoves = 0;
	for (const Position& oldPos : centers) {
		for (int dz : {0, -1, 1}) {
			for (int dy = -1; dy <= 1; ++dy) {
				for (int dx = -1; dx <= 1; ++dx) {
					const int z = oldPos.z + dz;
					if (z < 0 || z >= MAP_MAX_LAYERS) {
						continue;
					}
					for (int stride : {1, 4}) { // 4: a teleport, which takes the two-query path (never name it "far": a Windows macro)
						const Position newPos{static_cast<uint16_t>(oldPos.x + dx * stride),
						                      static_cast<uint16_t>(oldPos.y + dy * stride), static_cast<uint8_t>(z)};
						SpectatorVec expected, newPosSpectators;
						map.getSpectators(expected, oldPos, true);
						map.getSpectators(newPosSpectators, newPos, true);
						expected.addSpectators(newPosSpectators);

						SpectatorVec actual;
						map.getMoveSpectators(actual, oldPos, newPos);
						const auto actualSet = asSet(actual);
						CHECK(actualSet == asSet(expected));
						CHECK(actualSet.size() == actual.size());
						CHECK(actual.players().size() + actual.monsters().size() + actual.npcs().size() ==
						      actual.size());
						for (const auto& player : actual.players()) {
							CHECK(player->getPlayer() != nullptr);
						}
						for (const auto& monster : actual.monsters()) {
							CHECK(monster->getMonster() != nullptr);
						}
						++checkedMoves;
					}
				}
			}
		}
	}
	CHECK(checkedMoves > 400);

	for (const auto& creature : creatures) {
		removeCreature(map, creature);
	}
}

TFS_TEST_MAIN()
