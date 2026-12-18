// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_MAP_H
#define FS_MAP_H

#include "otpch.h"

#include "house.h"
#include "mapcache.h"
#include "position.h"
#include "spawn.h"
#include "town.h"

class Creature;

struct PositionHasher {
	std::size_t operator()(const Position& pos) const {
		std::size_t h = 0;
		hash_combine(h, pos.x);
		hash_combine(h, pos.y);
		hash_combine(h, pos.z);
		return h;
	}
};

inline constexpr int32_t MAP_MAX_LAYERS = 16;

struct FindPathParams;

inline constexpr uint16_t ASTAR_NODE_NONE = 0xFFFFu;

struct AStarNode
{
	uint16_t parent = ASTAR_NODE_NONE;
	int_fast32_t f;       // f = g_score + h_score, used for heap ordering
	int_fast32_t g_score; // actual accumulated cost from start to this node
	uint16_t x, y;
};

inline constexpr int32_t MAX_NODES = 512;
inline constexpr int32_t MAP_NORMALWALKCOST = 10;
inline constexpr int32_t MAP_DIAGONALWALKCOST = 25;

class AStarNodes
{
public:
	AStarNodes(uint32_t x, uint32_t y);
	~AStarNodes();

	uint16_t CreateOpenNode(uint16_t parent, uint32_t x, uint32_t y, int_fast32_t f, int_fast32_t g_score);
	uint16_t GetBestNode() const;
	void CloseNode(uint16_t nodeIdx);
	void OpenNode(uint16_t nodeIdx);
	int_fast32_t GetClosedNodes() const;
	uint16_t GetNodeByPosition(uint32_t x, uint32_t y) const;
	AStarNode& GetNode(uint16_t nodeIdx);
	const AStarNode& GetNode(uint16_t nodeIdx) const;

	static int_fast32_t GetMapWalkCost(const AStarNode &node, const Position &neighborPos);
	static int_fast32_t GetTileWalkCost(const Creature &creature, const Tile* tile);

private:
	void SiftUp(uint16_t pos);
	uint16_t SiftDown(uint16_t pos);
	void Insert(uint32_t key, uint16_t nodeIdx);
	uint16_t Find(uint32_t key) const;

	uint16_t heap_size;
	uint16_t current_node;
	int_fast32_t closed_nodes;
};

inline constexpr int32_t FLOOR_BITS = 3;
inline constexpr int32_t FLOOR_SIZE = (1 << FLOOR_BITS);
inline constexpr int32_t FLOOR_MASK = (FLOOR_SIZE - 1);

struct Floor
{
	Floor() = default;
	~Floor() = default;

	// non-copyable
	Floor(const Floor&) = delete;
	Floor& operator=(const Floor&) = delete;

	// Pair: <Tile (real), stable BasicTile cache id>. A four-byte id replaces
	// one shared_ptr per populated map position.
	std::pair<std::shared_ptr<Tile>, uint32_t> tiles[FLOOR_SIZE][FLOOR_SIZE];

	// Get tile, creating from cache if needed (z is needed for tile creation)
	Tile* getTile(uint16_t x, uint16_t y, uint8_t z);

	// Set tile cache (during map load)
	void setTileCache(uint16_t x, uint16_t y, const BasicTile* basicTile);

	// Get tile cache
	const BasicTile* getTileCache(uint16_t x, uint16_t y) const;
};

class FrozenPathingConditionCall;
class QTreeLeafNode;

class QTreeNode
{
public:
	QTreeNode() = default;
	virtual ~QTreeNode() = default;

	// non-copyable
	QTreeNode(const QTreeNode&) = delete;
	QTreeNode& operator=(const QTreeNode&) = delete;

	bool isLeaf() const { return leaf; }

	[[nodiscard]] QTreeLeafNode* getLeaf(uint32_t x, uint32_t y);

	template <typename Leaf, typename Node>
	static Leaf getLeafStatic(Node node, uint32_t x, uint32_t y)
	{
		do {
			node = node->child[((x & 0x8000) >> 15) | ((y & 0x8000) >> 14)].get();
			if (!node) {
				return nullptr;
			}

			x <<= 1;
			y <<= 1;
		} while (!node->leaf);
		return static_cast<Leaf>(node);
	}

	[[nodiscard]] QTreeLeafNode* createLeaf(uint32_t x, uint32_t y, uint32_t level);

protected:
	bool leaf = false;

private:
	std::unique_ptr<QTreeNode> child[4];
	friend class Map;
};

class QTreeLeafNode final : public QTreeNode
{
public:
	QTreeLeafNode()
	{
		leaf = true;
		newLeaf = true;
	}

	~QTreeLeafNode() = default;

	// non-copyable
	QTreeLeafNode(const QTreeLeafNode&) = delete;
	QTreeLeafNode& operator=(const QTreeLeafNode&) = delete;

	[[nodiscard]] Floor* createFloor(uint32_t z);
	[[nodiscard]] Floor* getFloor(uint8_t z) const { return array[z].get(); }

	void addCreature(Creature* c);
	void removeCreature(Creature* c);

private:
	static bool newLeaf;
	QTreeLeafNode* leafS = nullptr;
	QTreeLeafNode* leafE = nullptr;
	std::unique_ptr<Floor> array[MAP_MAX_LAYERS];
	CreatureVector creature_list;
	CreatureVector player_list;

	friend class Map;
	friend class QTreeNode;
};

enum class MapLoadStatus : uint8_t {
	SKIPPED,
	LOADED,
	FAILED,
};

/**
 * Map class.
 * Holds all the actual map-data
 */
class Map
{
public:
	static constexpr int32_t maxViewportX = 11; // min value: maxClientViewportX + 1
	static constexpr int32_t maxViewportY = 11; // min value: maxClientViewportY + 1
	static constexpr int32_t maxClientViewportX = 8;
	static constexpr int32_t maxClientViewportY = 6;


	uint32_t clean() const;

	bool loadMap(const std::string& identifier, bool loadHouses);

	static bool save();

	/**
	 * Get a single tile.
	 * \returns A pointer to that tile.
	 */
	[[nodiscard]] Tile* getTile(uint16_t x, uint16_t y, uint8_t z) const;
	[[nodiscard]] Tile* getTile(const Position& pos) const { return getTile(pos.x, pos.y, pos.z); }

	/**
	 * Set a single tile.
	 */
	void setTile(uint16_t x, uint16_t y, uint8_t z, std::unique_ptr<Tile> newTile);
	void setTile(const Position& pos, std::unique_ptr<Tile> newTile)
	{
		setTile(pos.x, pos.y, pos.z, std::move(newTile));
	}

	// Backward compatibility wrapper - takes ownership of raw pointer
	void setTile(uint16_t x, uint16_t y, uint8_t z, Tile* newTile) { setTile(x, y, z, std::unique_ptr<Tile>(newTile)); }
	void setTile(const Position& pos, Tile* newTile) { setTile(pos.x, pos.y, pos.z, std::unique_ptr<Tile>(newTile)); }

	/**
	 * Set a tile cache (for lazy loading during map load)
	 */

	void setBasicTile(uint16_t x, uint16_t y, uint8_t z, const BasicTile* basicTile);
	void setBasicTile(uint16_t x, uint16_t y, uint8_t z, const std::shared_ptr<BasicTile>& basicTile);
	void setBasicTile(const Position& pos, const BasicTile* basicTile)
	{
		setBasicTile(pos.x, pos.y, pos.z, basicTile);
	}
	void setBasicTile(const Position& pos, const std::shared_ptr<BasicTile>& basicTile)
	{
		setBasicTile(pos.x, pos.y, pos.z, basicTile);
	}

	/**
	 * Removes a single tile. Returns false if removal cannot be completed.
	 */

	bool removeTile(uint16_t x, uint16_t y, uint8_t z);
	bool removeTile(const Position& pos) { return removeTile(pos.x, pos.y, pos.z); }

	/**
	 * Place a creature on the map
	 * \param centerPos The position to place the creature
	 * \param creature Creature to place on the map
	 * \param extendedPos If true, the creature will in first-hand be placed 2 tiles away
	 * \param forceLogin If true, placing the creature will not fail because of obstacles (creatures/chests)
	 */

	bool placeCreature(const Position& centerPos, Creature* creature, bool extendedPos = false,
	                   bool forceLogin = false);

	void moveCreature(Creature& creature, Tile& newTile, bool forceTeleport = false);

	void getSpectators(SpectatorVec& spectators, const Position& centerPos, bool multifloor = false,
	                   bool onlyPlayers = false, int32_t minRangeX = 0, int32_t maxRangeX = 0, int32_t minRangeY = 0,
	                   int32_t maxRangeY = 0, bool onlyMonsters = false, bool onlyNpcs = false);

	// The spectators of a move: every creature that getSpectators(oldPos, true) or
	// getSpectators(newPos, true) returns, each once, partitioned by type. A step to
	// an adjacent tile on the same floor is answered by one scan instead of two.
	void getMoveSpectators(SpectatorVec& spectators, const Position& oldPos, const Position& newPos);

	/**
	 * Checks if you can throw an object to that position
	 * \param fromPos from Source point
	 * \param toPos Destination point
	 * \param rangex maximum allowed range horizontally
	 * \param rangey maximum allowed range vertically
	 * \param checkLineOfSight checks if there is any blocking objects in the way
	 * \param sameFloor checks if the destination is on same floor
	 * \returns The result if you can throw there or not
	 */

	bool canThrowObjectTo(const Position& fromPos, const Position& toPos, bool checkLineOfSight = true,
	                      bool sameFloor = false, int32_t rangex = Map::maxClientViewportX,
	                      int32_t rangey = Map::maxClientViewportY) const;

	/**
	 * Checks if there are no obstacles on that position
	 * \param blockFloor counts the ground tile as an obstacle
	 * \returns The result if there is an obstacle or not
	 */

	bool isTileClear(uint16_t x, uint16_t y, uint8_t z, bool blockFloor = false) const;

	/**
	 * Checks if path is clear from fromPos to toPos
	 * Notice: This only checks a straight line if the path is clear, for pathfinding use getPathTo.
	 * \param fromPos from Source point
	 * \param toPos Destination point
	 * \param sameFloor checks if the destination is on same floor
	 * \returns The result if there is no obstacles
	 */

	bool isSightClear(const Position& fromPos, const Position& toPos, bool sameFloor = false) const;

	bool checkSightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z) const;

	const Tile* canWalkTo(const Creature& creature, const Position& pos) const;

	bool getPathMatching(const Creature& creature, std::vector<Direction>& dirList,
	                     const FrozenPathingConditionCall& pathCondition, const FindPathParams& fpp) const;

	std::map<std::string, Position> waypoints;

	QTreeLeafNode* getQTNode(uint16_t x, uint16_t y)
	{
		return QTreeNode::getLeafStatic<QTreeLeafNode*, QTreeNode*>(&root, x, y);
	}

	Spawns spawns;
	Towns towns;
	Houses houses;

	uint32_t getWidth() const { return width; }
	uint32_t getHeight() const { return height; }
	MapLoadStatus getHouseLoadStatus() const { return houseLoadStatus; }
	MapLoadStatus getSpawnLoadStatus() const { return spawnLoadStatus; }

private:
	QTreeNode root;

	// Single-entry cache of the last leaf touched by setTile/setBasicTile.
	// Protected by the same single-writer discipline as the quadtree itself;
	// leaves are never freed while the Map lives, so cachedLeaf cannot dangle.
	QTreeLeafNode* cachedLeaf = nullptr;
	uint32_t cachedLeafBaseX = 0;
	uint32_t cachedLeafBaseY = 0;

	std::filesystem::path spawnfile;
	std::filesystem::path housefile;
	MapLoadStatus houseLoadStatus = MapLoadStatus::SKIPPED;
	MapLoadStatus spawnLoadStatus = MapLoadStatus::SKIPPED;

	uint32_t width = 0;
	uint32_t height = 0;

	// secondCenter, on the same floor as centerPos: also return every creature in range
	// of it (the union of both queries, each creature once, in a single scan).
	void getSpectatorsInternal(SpectatorVec& spectators, const Position& centerPos, int32_t minRangeX,
	                           int32_t maxRangeX, int32_t minRangeY, int32_t maxRangeY, int32_t minRangeZ,
	                           int32_t maxRangeZ, bool onlyPlayers, bool onlyMonsters, bool onlyNpcs,
	                           const Position* secondCenter = nullptr) const;

	QTreeLeafNode* getOrCreateLeaf(uint16_t x, uint16_t y);
	void forEachBasicFloorBlock(
	    const std::function<void(uint16_t, uint16_t, uint8_t, const std::array<uint32_t, FLOOR_SIZE * FLOOR_SIZE>&)>& visitor) const;
	void setBasicFloorBlock(uint16_t baseX, uint16_t baseY, uint8_t z,
	                        const std::array<uint32_t, FLOOR_SIZE * FLOOR_SIZE>& ids);

	friend class Game;
	friend class IOMap;
	friend class MapCache;
};

#endif // FS_MAP_H
