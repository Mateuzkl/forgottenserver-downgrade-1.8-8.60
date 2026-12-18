#include "../otpch.h"

#include "../creature.h"
#include "../map.h"
#include "../performance_metrics.h"
#include "../tile.h"
#include "../tools.h"
#include "test_support.h"

#include <limits>
#include <random>
#include <set>

namespace {

class PathCreature final : public Creature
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
	std::string name = "pathfinding test creature";
};

class PathTile final : public DynamicTile
{
public:
	PathTile(uint16_t x, uint16_t y, uint8_t z, bool walkable) : DynamicTile(x, y, z), walkable(walkable) {}

	ReturnValue queryAdd(int32_t, const Thing&, uint32_t, uint32_t, Creature* = nullptr) const override
	{
		return walkable ? RETURNVALUE_NOERROR : RETURNVALUE_NOTPOSSIBLE;
	}

private:
	bool walkable;
};

class PathMetricsFixture
{
public:
	PathMetricsFixture() : wasEnabled(g_performanceMetrics.isEnabled()) { g_performanceMetrics.setEnabled(true); }
	~PathMetricsFixture() { g_performanceMetrics.setEnabled(wasEnabled); }

	uint64_t getPathSteps() const { return g_performanceMetrics.getPathSteps(); }

private:
	bool wasEnabled;
};

using BlockedPositions = std::set<std::pair<uint16_t, uint16_t>>;

void addGrid(Map& map, uint16_t minX, uint16_t maxX, uint16_t minY, uint16_t maxY, const BlockedPositions& blocked = {})
{
	for (uint16_t y = minY; y <= maxY; ++y) {
		for (uint16_t x = minX; x <= maxX; ++x) {
			const bool walkable = !blocked.contains({x, y});
			map.setTile(x, y, 7, std::make_unique<PathTile>(x, y, 7, walkable));
		}
	}
}

FindPathParams exactPathParams(bool allowDiagonal = true)
{
	FindPathParams params;
	params.clearSight = false;
	params.allowDiagonal = allowDiagonal;
	params.maxSearchDist = 32;
	params.minTargetDist = 0;
	params.maxTargetDist = 0;
	return params;
}

FindPathParams summonPathParams()
{
	FindPathParams params;
	params.fullPathSearch = false;
	params.clearSight = false;
	params.maxSearchDist = 8;
	params.minTargetDist = 1;
	params.maxTargetDist = 2;
	return params;
}

bool findPath(Map& map, const Position& start, const Position& target, const FindPathParams& params,
              std::vector<Direction>& directions)
{
	auto creature = std::make_shared<PathCreature>();
	Tile* startTile = map.getTile(start);
	startTile->internalAddThing(creature.get());
	const bool found = map.getPathMatching(*creature, directions, FrozenPathingConditionCall(target), params);
	startTile->removeThing(creature.get(), 0);
	creature->setParent(nullptr);
	return found;
}

} // namespace

TEST_CASE(pathfinding_crosses_quadtree_leaf_boundaries)
{
	Map map;
	addGrid(map, 96, 112, 96, 104);
	std::vector<Direction> directions;
	CHECK(findPath(map, Position{97, 100, 7}, Position{111, 100, 7}, exactPathParams(false), directions));
	CHECK(directions.size() == 14);
}

TEST_CASE(pathfinding_routes_around_a_wall_through_a_gap)
{
	Map map;
	BlockedPositions wall;
	for (uint16_t y = 96; y <= 104; ++y) {
		if (y != 102) {
			wall.emplace(104, y);
		}
	}
	addGrid(map, 96, 112, 96, 104, wall);

	std::vector<Direction> directions;
	CHECK(findPath(map, Position{100, 100, 7}, Position{108, 100, 7}, exactPathParams(false), directions));
	CHECK(directions.size() > 8);
}

TEST_CASE(pathfinding_fails_when_a_wall_has_no_gap)
{
	Map map;
	BlockedPositions wall;
	for (uint16_t y = 96; y <= 104; ++y) {
		wall.emplace(104, y);
	}
	addGrid(map, 96, 112, 96, 104, wall);

	std::vector<Direction> directions;
	CHECK(!findPath(map, Position{100, 100, 7}, Position{108, 100, 7}, exactPathParams(false), directions));
	CHECK(directions.empty());
}

TEST_CASE(pathfinding_respects_diagonal_setting)
{
	Map map;
	addGrid(map, 200, 202, 200, 202, {{201, 200}, {200, 201}});

	std::vector<Direction> diagonalDirections;
	CHECK(findPath(map, Position{200, 200, 7}, Position{201, 201, 7}, exactPathParams(true), diagonalDirections));
	CHECK(diagonalDirections.size() == 1);

	std::vector<Direction> cardinalDirections;
	// The existing algorithm always checks all eight neighbors for the start
	// node; allowDiagonal only narrows later expansions. Preserve that behavior.
	CHECK(findPath(map, Position{200, 200, 7}, Position{201, 201, 7}, exactPathParams(false), cardinalDirections));
	CHECK(cardinalDirections.size() == 1);
}

TEST_CASE(pathfinding_same_start_and_target_returns_empty_path)
{
	Map map;
	addGrid(map, 300, 300, 300, 300);
	std::vector<Direction> directions;
	CHECK(findPath(map, Position{300, 300, 7}, Position{300, 300, 7}, exactPathParams(), directions));
	CHECK(directions.empty());
}

TEST_CASE(pathfinding_cross_floor_preserves_clear_sight_semantics)
{
	Map map;
	addGrid(map, 400, 410, 400, 404);

	auto params = exactPathParams(false);
	std::vector<Direction> clearSightDirections = {DIRECTION_NORTH};
	params.clearSight = true;
	CHECK(!findPath(map, Position{401, 402, 7}, Position{405, 402, 8}, params, clearSightDirections));
	CHECK(clearSightDirections == std::vector<Direction>{DIRECTION_NORTH});

	std::vector<Direction> noClearSightDirections;
	params.clearSight = false;
	CHECK(findPath(map, Position{401, 402, 7}, Position{405, 402, 8}, params, noClearSightDirections));
	CHECK(noClearSightDirections.size() == 4);

	std::vector<Direction> summonDirections;
	CHECK(findPath(map, Position{401, 402, 7}, Position{407, 402, 8}, summonPathParams(), summonDirections));
	CHECK(!summonDirections.empty());
}

TEST_CASE(pathfinding_handles_search_distance_boundaries_without_overflow)
{
	Map map;
	addGrid(map, 500, 508, 500, 504);

	auto params = exactPathParams(false);
	params.maxSearchDist = 0;
	std::vector<Direction> unlimitedDirections;
	CHECK(findPath(map, Position{501, 502, 7}, Position{505, 502, 7}, params, unlimitedDirections));

	params.maxSearchDist = 1;
	std::vector<Direction> limitedDirections;
	CHECK(!findPath(map, Position{501, 502, 7}, Position{503, 502, 7}, params, limitedDirections));

	params.maxSearchDist = -1;
	std::vector<Direction> negativeDirections;
	CHECK(!findPath(map, Position{501, 502, 7}, Position{502, 502, 7}, params, negativeDirections));

	params.maxSearchDist = 0;
	params.maxTargetDist = -1;
	std::vector<Direction> invalidTargetDistanceDirections;
	CHECK(!findPath(map, Position{501, 502, 7}, Position{502, 502, 7}, params,
	                invalidTargetDistanceDirections));

	params.maxSearchDist = std::numeric_limits<int32_t>::max();
	params.minTargetDist = 1;
	params.maxTargetDist = 1;
	std::vector<Direction> overflowBoundaryDirections;
	CHECK(findPath(map, Position{501, 502, 7}, Position{502, 502, 7}, params, overflowBoundaryDirections));
	CHECK(overflowBoundaryDirections.empty());
}

TEST_CASE(pathfinding_preserves_prefilled_direction_output_contract)
{
	Map map;
	addGrid(map, 600, 608, 600, 608, {{604, 600}, {604, 601}, {604, 602}, {604, 603}, {604, 604},
	                                                {604, 605}, {604, 606}, {604, 607}, {604, 608}});
	const std::vector<Direction> prefix = {DIRECTION_NORTH, DIRECTION_EAST};

	std::vector<Direction> successDirections = prefix;
	CHECK(findPath(map, Position{601, 601, 7}, Position{603, 601, 7}, exactPathParams(false), successDirections));
	CHECK(successDirections.size() == prefix.size() + 2);
	CHECK(std::equal(prefix.begin(), prefix.end(), successDirections.begin()));

	std::vector<Direction> searchFailureDirections = prefix;
	CHECK(!findPath(map, Position{601, 604, 7}, Position{607, 604, 7}, exactPathParams(false),
	                searchFailureDirections));
	CHECK(searchFailureDirections == prefix);

	std::vector<Direction> inRangeDirections = prefix;
	CHECK(findPath(map, Position{601, 601, 7}, Position{601, 601, 7}, exactPathParams(), inRangeDirections));
	CHECK(inRangeDirections == prefix);
}

TEST_CASE(pathfinding_metrics_count_only_steps_appended_by_successful_search)
{
	PathMetricsFixture metrics;
	const uint64_t initialPathSteps = metrics.getPathSteps();
	Map map;
	addGrid(map, 650, 654, 650, 652);
	std::vector<Direction> directions = {DIRECTION_NORTH, DIRECTION_EAST};

	CHECK(findPath(map, Position{651, 651, 7}, Position{653, 651, 7}, exactPathParams(false), directions));
	CHECK(directions.size() == 4);
	CHECK(metrics.getPathSteps() == initialPathSteps + 2);
}

TEST_CASE(pathfinding_metrics_count_zero_new_steps_when_already_in_range)
{
	PathMetricsFixture metrics;
	const uint64_t initialPathSteps = metrics.getPathSteps();
	Map map;
	addGrid(map, 660, 660, 660, 660);
	std::vector<Direction> directions = {DIRECTION_NORTH, DIRECTION_EAST};

	CHECK(findPath(map, Position{660, 660, 7}, Position{660, 660, 7}, exactPathParams(), directions));
	CHECK(directions.size() == 2);
	CHECK(metrics.getPathSteps() == initialPathSteps);
}

TEST_CASE(pathfinding_keeps_origin_tile_alive_for_const_creature_search)
{
	Map map;
	addGrid(map, 700, 702, 700, 702);
	auto creature = std::make_shared<PathCreature>();
	Tile* startTile = map.getTile(Position{700, 700, 7});
	startTile->internalAddThing(creature.get());

	const Creature& constCreature = *creature;
	const std::shared_ptr<const Tile> tileRef = constCreature.getTileShared();
	CHECK(tileRef.get() == startTile);

	std::vector<Direction> directions;
	CHECK(map.getPathMatching(constCreature, directions, FrozenPathingConditionCall(Position{702, 700, 7}),
	                          exactPathParams(false)));
	startTile->removeThing(creature.get(), 0);
	creature->setParent(nullptr);
}

TEST_CASE(pathfinding_map_walk_cost_keeps_generic_semantics)
{
	AStarNode node;
	node.x = 800;
	node.y = 800;
	CHECK(AStarNodes::GetMapWalkCost(node, Position{802, 802, 7}) == MAP_DIAGONALWALKCOST);
	CHECK(AStarNodes::GetMapWalkCost(node, Position{802, 801, 7}) == MAP_NORMALWALKCOST);
	CHECK(AStarNodes::GetMapWalkCost(node, Position{800, 802, 7}) == MAP_NORMALWALKCOST);
}

namespace {

FindPathParams meleePathParams(bool fullPathSearch, bool allowDiagonal)
{
	FindPathParams params;
	params.fullPathSearch = fullPathSearch;
	params.allowDiagonal = allowDiagonal;
	params.clearSight = false;
	params.maxSearchDist = 12;
	params.minTargetDist = 1;
	params.maxTargetDist = 1;
	return params;
}

BlockedPositions ringAround(const Position& center)
{
	BlockedPositions ring;
	for (int dy = -1; dy <= 1; ++dy) {
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx != 0 || dy != 0) {
				ring.emplace(center.x + dx, center.y + dy);
			}
		}
	}
	return ring;
}

} // namespace

// Every tile around the target is taken (the target is surrounded): no melee
// search can succeed, and it fails without opening a single A* node.
TEST_CASE(pathfinding_fails_without_searching_when_every_melee_goal_is_blocked)
{
	PathMetricsFixture metrics;
	const Position target{905, 900, 7};
	Map map;
	addGrid(map, 890, 920, 890, 910, ringAround(target));

	for (const bool fullPathSearch : {true, false}) {
		for (const bool allowDiagonal : {true, false}) {
			const uint64_t nodesBefore = g_performanceMetrics.getPathNodesVisited();
			const uint64_t tilesBefore = g_performanceMetrics.getPathTilesRead();
			std::vector<Direction> directions;
			CHECK(!findPath(map, Position{898, 900, 7}, target, meleePathParams(fullPathSearch, allowDiagonal),
			                directions));
			CHECK(directions.empty());
			CHECK(g_performanceMetrics.getPathNodesVisited() == nodesBefore);
			CHECK(g_performanceMetrics.getPathTilesRead() - tilesBefore <= 8);
		}
	}
}

// One free tile around the target, in each of the 8 places: the search still
// finds it and the path ends on it.
TEST_CASE(pathfinding_reaches_the_only_free_melee_goal)
{
	const Position target{905, 900, 7};
	for (int dy = -1; dy <= 1; ++dy) {
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			const Position freeGoal{static_cast<uint16_t>(target.x + dx), static_cast<uint16_t>(target.y + dy), 7};
			BlockedPositions blocked = ringAround(target);
			blocked.erase({freeGoal.x, freeGoal.y});
			Map map;
			addGrid(map, 890, 920, 890, 910, blocked);

			for (const bool allowDiagonal : {true, false}) {
				const Position start{898, 900, 7};
				std::vector<Direction> directions;
				CHECK(findPath(map, start, target, meleePathParams(true, allowDiagonal), directions));
				Position end = start;
				for (auto it = directions.rbegin(); it != directions.rend(); ++it) {
					end = getNextPosition(*it, end);
				}
				CHECK(end == freeGoal);
			}
		}
	}
}

// Already next to a surrounded target: the only goal is the start tile, which
// is reported as reached with an empty path.
TEST_CASE(pathfinding_succeeds_in_place_next_to_a_surrounded_target)
{
	const Position target{905, 900, 7};
	const Position start{904, 900, 7};
	BlockedPositions blocked = ringAround(target);
	blocked.erase({start.x, start.y});
	Map map;
	addGrid(map, 890, 920, 890, 910, blocked);

	for (const bool fullPathSearch : {true, false}) {
		std::vector<Direction> directions;
		CHECK(findPath(map, start, target, meleePathParams(fullPathSearch, true), directions));
		CHECK(directions.empty());
	}
}

// Differential check of the fast-fail on random layouts. Whenever the search fails
// without opening a single node (the fast-fail fired), an independent breadth-first
// search over the same tiles, with the same goal condition, must find no reachable
// goal either: the fast-fail never drops a valid path. Also covers goals that are
// free but unreachable, start tiles next to a goal, and non-melee ranges as control.
TEST_CASE(pathfinding_fast_fail_never_drops_a_reachable_goal)
{
	PathMetricsFixture metrics;
	std::mt19937 rng(368);
	const Position target{900, 900, 7};
	const uint16_t minX = 890, maxX = 910, minY = 890, maxY = 910;
	uint32_t fastFails = 0, reachable = 0, checked = 0;

	for (int layout = 0; layout < 1500; ++layout) {
		const int densityPercent = 15 + static_cast<int>(rng() % 60);
		BlockedPositions blocked;
		for (uint16_t y = minY; y <= maxY; ++y) {
			for (uint16_t x = minX; x <= maxX; ++x) {
				if (static_cast<int>(rng() % 100) < densityPercent) {
					blocked.emplace(x, y);
				}
			}
		}
		Position start;
		do {
			start = Position{static_cast<uint16_t>(minX + rng() % (maxX - minX + 1)),
			                 static_cast<uint16_t>(minY + rng() % (maxY - minY + 1)), 7};
		} while (start == target);
		blocked.erase({start.x, start.y}); // the creature stands there
		Map map;
		addGrid(map, minX, maxX, minY, maxY, blocked);

		for (const auto& [minDist, maxDist] : {std::pair{1, 1}, std::pair{0, 1}, std::pair{0, 0}, std::pair{1, 2}}) {
			for (const bool fullPathSearch : {true, false}) {
				for (const bool allowDiagonal : {true, false}) {
					FindPathParams params = meleePathParams(fullPathSearch, allowDiagonal);
					params.minTargetDist = minDist;
					params.maxTargetDist = maxDist;
					const FrozenPathingConditionCall condition(target);

					// Reference: every tile reachable from the start through walkable tiles,
					// inside the same search box, checked with the same goal condition.
					bool goalReachable = false;
					std::set<std::pair<uint16_t, uint16_t>> seen{{start.x, start.y}};
					std::vector<Position> frontier{start};
					while (!frontier.empty() && !goalReachable) {
						const Position current = frontier.back();
						frontier.pop_back();
						int32_t bestMatch = 0;
						if (condition(start, current, params, bestMatch)) {
							goalReachable = true;
							break;
						}
						for (int dy = -1; dy <= 1; ++dy) {
							for (int dx = -1; dx <= 1; ++dx) {
								if ((dx == 0 && dy == 0) || (!allowDiagonal && dx != 0 && dy != 0)) {
									continue;
								}
								const int nx = current.x + dx, ny = current.y + dy;
								if (nx < minX || nx > maxX || ny < minY || ny > maxY ||
								    std::abs(nx - start.x) > params.maxSearchDist ||
								    std::abs(ny - start.y) > params.maxSearchDist ||
								    blocked.contains({static_cast<uint16_t>(nx), static_cast<uint16_t>(ny)})) {
									continue;
								}
								if (seen.emplace(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny)).second) {
									frontier.push_back(Position{static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), 7});
								}
							}
						}
					}

					const uint64_t nodesBefore = g_performanceMetrics.getPathNodesVisited();
					std::vector<Direction> directions;
					const bool found = findPath(map, start, target, params, directions);
					const bool fastFailed = !found && g_performanceMetrics.getPathNodesVisited() == nodesBefore;
					++checked;
					reachable += goalReachable ? 1 : 0;
					if (fastFailed) {
						++fastFails;
						CHECK(!goalReachable);
						if (goalReachable) {
							std::cout << "[pathfinding] dropped a reachable goal: layout=" << layout
							          << " start=" << start.x << "," << start.y << " min=" << minDist
							          << " max=" << maxDist << " full=" << fullPathSearch
							          << " diagonal=" << allowDiagonal << "\n";
							return;
						}
					}
					// A non-melee range never takes the fast-fail.
					if (maxDist > 1) {
						CHECK(!fastFailed);
					}
				}
			}
		}
	}
	std::cout << "[pathfinding] differential: searches=" << checked << " fast_fails=" << fastFails
	          << " reference_reachable=" << reachable << "\n";
	CHECK(fastFails > 1000); // the property was really exercised
	CHECK(reachable > 1000);
}

TFS_TEST_MAIN()
