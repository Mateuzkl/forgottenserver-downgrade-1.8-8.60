// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "map.h"

#include "bed.h"
#include "combat.h"
#include "creature.h"
#include "game.h"
#include "instance_utils.h"
#include "iomap.h"
#include "iomapserialize.h"
#include "mapcache.h"
#include "monster.h"
#include "performance_metrics.h"
#include "spectators.h"
#include "startup_progress.h"
#include "logger.h"
#include "zones.h"
#include <fmt/format.h>

#ifdef __GLIBC__
#include <malloc.h>
#endif

extern Game g_game;

bool Map::loadMap(const std::string& identifier, bool loadHouses)
{
	const auto loadStart = std::chrono::steady_clock::now();
	Zones::clear();
	houseLoadStatus = MapLoadStatus::SKIPPED;
	spawnLoadStatus = MapLoadStatus::SKIPPED;

	IOMap loader;
	if (!loader.loadMap(this, identifier, loadHouses)) {
		LOG_ERROR(fmt::format("[Fatal - Map::loadMap] {}", loader.getLastErrorString()));
		return false;
	}
#ifdef __GLIBC__
	// glibc keeps the memory of the parsed file, more than 1 GiB for a map of 200 MB.
	// Only at startup: with players online this would stop the game for a moment.
	if (loadHouses) {
		malloc_trim(0);
	}
#endif
	startupProgress().complete("OTBM parsed");
	startupProgress().begin(StartupStage::MAP_AUXILIARY, "houses");

	if (loadHouses) {
		const auto housesStart = std::chrono::steady_clock::now();
		const bool housesLoaded = IOMap::loadHouses(this);
		houseLoadStatus = housesLoaded ? MapLoadStatus::LOADED : MapLoadStatus::FAILED;
		if (!housesLoaded) {
			LOG_WARN("[Warning - Map::loadMap] Failed to load house data.");
		}

		IOMapSerialize::loadHouseInfo();
		IOMapSerialize::loadHouseItems(this);
		
		LOG_INFO(fmt::format(">> Loaded {} towns with {} houses in total", towns.getTowns().size(), houses.getHouses().size()));
		g_logger().info(">> House phase: {:.3f} s.",
		                std::chrono::duration<double>(std::chrono::steady_clock::now() - housesStart).count());
	}
	startupProgress().update(1, 2, houseLoadStatus == MapLoadStatus::LOADED ? "houses loaded" :
	                                  houseLoadStatus == MapLoadStatus::FAILED ? "houses failed" : "houses skipped");

	const auto spawnsStart = std::chrono::steady_clock::now();
	const bool spawnsLoaded = IOMap::loadSpawns(this);
	spawnLoadStatus = spawnsLoaded ? MapLoadStatus::LOADED : MapLoadStatus::FAILED;
	if (!spawnsLoaded) {
		LOG_WARN("[Warning - Map::loadMap] Failed to load spawn data.");
	} else {
		LOG_INFO(fmt::format(">> Loaded definitions for {} npcs and {} monsters", spawns.getNpcCount(), spawns.getMonsterCount()));
	}
	g_logger().info(">> Spawn XML phase: {:.3f} s; complete map load: {:.3f} s.",
	                std::chrono::duration<double>(std::chrono::steady_clock::now() - spawnsStart).count(),
	                std::chrono::duration<double>(std::chrono::steady_clock::now() - loadStart).count());
	startupProgress().update(2, 2, spawnsLoaded ? "spawns loaded" : "spawns failed");
	startupProgress().complete(houseLoadStatus == MapLoadStatus::FAILED || spawnLoadStatus == MapLoadStatus::FAILED ?
	                               "map auxiliary data completed with warnings" : "map auxiliary data ready");
	return true;
}

bool Map::save()
{
	bool saved = false;
	for (uint32_t tries = 0; tries < 3; tries++) {
		if (IOMapSerialize::saveHouseInfo()) {
			saved = true;
			break;
		}
	}

	if (!saved) {
		return false;
	}

	saved = false;
	for (uint32_t tries = 0; tries < 3; tries++) {
		if (IOMapSerialize::saveHouseItems()) {
			saved = true;
			break;
		}
	}
	return saved;
}

Tile* Map::getTile(uint16_t x, uint16_t y, uint8_t z) const
{
	if (z >= MAP_MAX_LAYERS) {
		return nullptr;
	}

	const QTreeLeafNode* leaf = QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, x, y);
	if (!leaf) {
		return nullptr;
	}

	Floor* floor = const_cast<Floor*>(leaf->getFloor(z));
	if (!floor) {
		return nullptr;
	}
	
	// Use lazy loading: get tile from cache if real tile doesn't exist
	return floor->getTile(x, y, z);
}

QTreeLeafNode* Map::getOrCreateLeaf(uint16_t x, uint16_t y)
{
	const uint32_t baseX = x & ~FLOOR_MASK;
	const uint32_t baseY = y & ~FLOOR_MASK;

	if (cachedLeaf && baseX == cachedLeafBaseX && baseY == cachedLeafBaseY) {
		return cachedLeaf;
	}

	QTreeLeafNode::newLeaf = false;
	QTreeLeafNode* leaf = root.createLeaf(x, y, 15);

	if (QTreeLeafNode::newLeaf) {
		// update north
		QTreeLeafNode* northLeaf = root.getLeaf(x, y - FLOOR_SIZE);
		if (northLeaf) {
			northLeaf->leafS = leaf;
		}

		// update west leaf
		QTreeLeafNode* westLeaf = root.getLeaf(x - FLOOR_SIZE, y);
		if (westLeaf) {
			westLeaf->leafE = leaf;
		}

		// update south
		QTreeLeafNode* southLeaf = root.getLeaf(x, y + FLOOR_SIZE);
		if (southLeaf) {
			leaf->leafS = southLeaf;
		}

		// update east
		QTreeLeafNode* eastLeaf = root.getLeaf(x + FLOOR_SIZE, y);
		if (eastLeaf) {
			leaf->leafE = eastLeaf;
		}
	}

	cachedLeaf = leaf;
	cachedLeafBaseX = baseX;
	cachedLeafBaseY = baseY;
	return leaf;
}

void Map::setTile(uint16_t x, uint16_t y, uint8_t z, std::unique_ptr<Tile> newTile)
{
	if (z >= MAP_MAX_LAYERS) {
		LOG_ERROR(fmt::format("ERROR: Attempt to set tile on invalid coordinate {}!", Position(x, y, z)));
		return;
	}

	QTreeLeafNode* leaf = getOrCreateLeaf(x, y);
	Floor* floor = leaf->createFloor(z);
	uint32_t offsetX = x & FLOOR_MASK;
	uint32_t offsetY = y & FLOOR_MASK;

	auto& tilePair = floor->tiles[offsetX][offsetY];
	auto& tile = tilePair.first;
	if (tile) {
		if (!newTile->getZoneIds().empty()) {
			tile->setZoneIds(newTile->getZoneIds());
		}

		TileItemVector* items = newTile->getItemList();
		if (items) {
			for (auto it = items->rbegin(), end = items->rend(); it != end; ++it) {
				tile->addThing(it->get());
			}
			items->clear();
		}

		Item* ground = newTile->getGround();
		if (ground) {
			tile->addThing(ground);
			newTile->setGround(nullptr);
		}
		// newTile is automatically deleted when unique_ptr goes out of scope
	} else {
		tile = std::move(newTile);
		// Clear cache since we now have real tile
		tilePair.second = 0;
	}

	if (tile) {
		if (HouseTile* houseTile = tile->getHouseTile()) {
			if (auto house = houseTile->getHouse()) {
				house->addTile(houseTile);
			}
		}
		Zones::registerPositionZones(Position(x, y, z), tile->getZoneIds());
	}
}

bool Map::removeTile(uint16_t x, uint16_t y, uint8_t z)
{
	if (z >= MAP_MAX_LAYERS) {
		return false;
	}

	const QTreeLeafNode* leaf = QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, x, y);
	if (!leaf) {
		return false;
	}

	Floor* floor = const_cast<Floor*>(leaf->getFloor(z));
	if (!floor) {
		return false;
	}

	auto& tilePair = floor->tiles[x & FLOOR_MASK][y & FLOOR_MASK];

	// Callbacks can recursively remove this tile and even recreate its position.
	// Keep the original object alive without holding a reference to its map slot.
	auto tile = tilePair.first;
	if (tile) {
		// Finish occupied sleep sessions before removing any tile contents. A
		// failed offline load/save must not destroy earlier down-items. Do not
		// remove beds in this pass either: another sleeper may still fail.
		{
			std::vector<std::shared_ptr<BedItem>> bedsToWake;
			if (Item* ground = tile->getGround()) {
				if (auto bed = ground->getBed(); bed && bed->getSleeper() != 0) {
					bedsToWake.push_back(std::move(bed));
				}
			}
			if (const TileItemVector* items = tile->getItemList()) {
				for (const auto& item : *items) {
					if (!item) {
						continue;
					}
					if (auto bed = item->getBed(); bed && bed->getSleeper() != 0) {
						bedsToWake.push_back(std::move(bed));
					}
				}
			}
			const bool wokeUp = BedItem::wakeUpAll(bedsToWake);
			// Appearance callbacks may remove/recreate the source tile.
			if (tilePair.first != tile) {
				return true;
			}
			if (!wokeUp) {
				return false;
			}
		}

		if (const CreatureVector* creatures = tile->getCreatures()) {
			const auto snapshot = *creatures;
			for (auto it = snapshot.rbegin(); it != snapshot.rend(); ++it) {
				const auto& creature = *it;
				if (!creature || creature->isRemoved() || creature->getTile() != tile.get()) {
					continue;
				}
				if (Player* player = creature->getPlayer()) {
					g_game.internalTeleport(player, player->getTown()->getTemplePosition(), false, FLAG_NOLIMIT);
				} else {
					g_game.removeCreature(creature.get());
				}
				if (tilePair.first != tile) {
					return true;
				}
			}
		}

		if (TileItemVector* items = tile->getItemList()) {
			std::vector<std::shared_ptr<Item>> itemsToRemove(items->begin(), items->end());
			for (const auto& item : itemsToRemove) {
				if (!item || item->isRemoved() || tile->getThingIndex(item.get()) == -1) {
					continue;
				}
				const auto ret = g_game.internalRemoveItem(item.get(), -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE);
				if (tilePair.first != tile) {
					return true;
				}
				if (ret != RETURNVALUE_NOERROR) {
					// In particular, an offline sleeper's failed save must keep
					// the occupied bed, its tile and zone registrations alive.
					return false;
				}
			}
		}

		Item* ground = tile->getGround();
		if (ground) {
			const auto ret = g_game.internalRemoveItem(ground, -1, false, FLAG_NOLIMIT | FLAG_IGNORECANREMOVE);
			if (tilePair.first != tile) {
				return true;
			}
			if (ret != RETURNVALUE_NOERROR) {
				return false;
			}
			tile->setGround(nullptr);
		}
		// Unregister HouseTile from its House before releasing
		if (HouseTile* houseTile = tile->getHouseTile()) {
			if (auto house = houseTile->getHouse()) {
				house->removeTile(houseTile);
			}
		}

		// Reset shared_ptr to release the tile
		tilePair.first.reset();
	}

	Zones::unregisterPosition(Position(x, y, z));
	// Also clear cache
	tilePair.second = 0;
	return true;
}

bool Map::placeCreature(const Position& centerPos, Creature* creature, bool extendedPos /* = false*/,
                        bool forceLogin /* = false*/)
{
	bool foundTile;
	bool placeInPZ;

	Tile* tile = getTile(centerPos.x, centerPos.y, centerPos.z);
	if (tile) {
		placeInPZ = tile->hasFlag(TILESTATE_PROTECTIONZONE);
        uint32_t flags = FLAG_IGNOREBLOCKITEM | FLAG_IGNOREFIELDDAMAGE;
    ReturnValue ret = tile->queryAdd(0, *creature, 1, flags);
    foundTile = forceLogin || ret == RETURNVALUE_NOERROR || ret == RETURNVALUE_PLAYERISNOTINVITED || ret == RETURNVALUE_ONLYGUILDMEMBERSMAYENTER;
	} else {
		placeInPZ = false;
		foundTile = false;
	}

	if (!foundTile) {
		static std::vector<std::pair<int32_t, int32_t>> extendedRelList{
		    {0, -2}, {2, 0}, {0, 2}, {-2, 0}, {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};

		static std::vector<std::pair<int32_t, int32_t>> normalRelList{{-1, -1}, {0, -1}, {1, -1}, {-1, 0},
		                                                              {1, 0},   {-1, 1}, {0, 1},  {1, 1}};

		std::vector<std::pair<int32_t, int32_t>>& relList = (extendedPos ? extendedRelList : normalRelList);

		if (extendedPos) {
			std::shuffle(relList.begin(), relList.begin() + 4, getRandomGenerator());
			std::shuffle(relList.begin() + 4, relList.end(), getRandomGenerator());
		} else {
			std::shuffle(relList.begin(), relList.end(), getRandomGenerator());
		}

		for (const auto& it : relList) {
			Position tryPos(centerPos.x + it.first, centerPos.y + it.second, centerPos.z);

			tile = getTile(tryPos.x, tryPos.y, tryPos.z);
			if (!tile || (placeInPZ && !tile->hasFlag(TILESTATE_PROTECTIONZONE))) {
				continue;
			}

			uint32_t flags = FLAG_IGNOREBLOCKITEM | FLAG_IGNOREFIELDDAMAGE;
			if (tile->queryAdd(0, *creature, 1, flags) == RETURNVALUE_NOERROR) {
				if (!extendedPos || isSightClear(centerPos, tryPos, false)) {
					foundTile = true;
					break;
				}
			}
		}

		if (!foundTile) {
			return false;
		}
	}

	int32_t index = 0;
	uint32_t flags = 0;
	Item* toItem = nullptr;

	Cylinder* toCylinder = tile->queryDestination(index, *creature, &toItem, flags, creature->getInstanceID());
	if (!toCylinder || toCylinder == &Tile::nullptr_tile) {
		return false;
	}
	toCylinder->internalAddThing(creature);

	const Position& dest = toCylinder->getPosition();
	getQTNode(dest.x, dest.y)->addCreature(creature);
	return true;
}

void Map::moveCreature(Creature& creature, Tile& newTile, bool forceTeleport /* = false*/)
{
	PerformanceScope performanceScope(PerformanceMetric::MapMoveCreature);
	Tile& oldTile = *creature.getTile();

	// If the tile does not have the creature it means that the creature is ready for elimination, we skip the move.
	if (!oldTile.hasCreature(&creature)) {
		return;
	}

	Position oldPos = oldTile.getPosition();
	Position newPos = newTile.getPosition();

	bool teleport = forceTeleport || !newTile.getGround() || !oldPos.isInRange(newPos, 1, 1, 0);

	SpectatorVec spectators;
	getMoveSpectators(spectators, oldPos, newPos);

	std::vector<int32_t> oldStackPosVector;
	oldStackPosVector.reserve(spectators.size());
	for (const auto& spectator : spectators.players()) {
		Player* tmpPlayer = static_cast<Player*>(spectator.get());
		if (tmpPlayer->canSeeCreature(&creature)) {
			oldStackPosVector.push_back(oldTile.getClientIndexOfCreature(tmpPlayer, &creature));
		} else {
			oldStackPosVector.push_back(-1);
		}
	}

	// remove the creature
	oldTile.removeThing(&creature, 0);

	QTreeLeafNode* leaf = getQTNode(oldPos.x, oldPos.y);
	QTreeLeafNode* new_leaf = getQTNode(newPos.x, newPos.y);

	// Switch the node ownership
	if (leaf != new_leaf) {
		leaf->removeCreature(&creature);
		new_leaf->addCreature(&creature);
	}

	// add the creature
	newTile.addThing(&creature);

	if (!teleport) {
		if (oldPos.y > newPos.y) {
			creature.setDirection(DIRECTION_NORTH);
		} else if (oldPos.y < newPos.y) {
			creature.setDirection(DIRECTION_SOUTH);
		}

		if (oldPos.x < newPos.x) {
			creature.setDirection(DIRECTION_EAST);
		} else if (oldPos.x > newPos.x) {
			creature.setDirection(DIRECTION_WEST);
		}
	}

	// send to client
	size_t i = 0;
	for (const auto& spectator : spectators.players()) {
		Player* tmpPlayer = static_cast<Player*>(spectator.get());
		// Use the correct stackpos
		int32_t oldStackPos = oldStackPosVector[i++];
		if (oldStackPos != -1) {
			tmpPlayer->sendCreatureMove(&creature, newPos, newTile.getClientIndexOfCreature(tmpPlayer, &creature),
			                            oldPos, oldStackPos, teleport);
		}
	}

	// event method
	for (const auto& spectator : spectators) {
		if (!spectator || !spectator->compareInstance(creature.getInstanceID())) {
			continue;
		}

		spectator->onCreatureMove(&creature, &newTile, newPos, &oldTile, oldPos, teleport);
	}

	oldTile.postRemoveNotification(&creature, &newTile, 0);
	newTile.postAddNotification(&creature, &oldTile, 0);
}

void Map::getSpectatorsInternal(SpectatorVec& spectators, const Position& centerPos, int32_t minRangeX,
                                int32_t maxRangeX, int32_t minRangeY, int32_t maxRangeY, int32_t minRangeZ,
                                int32_t maxRangeZ, bool onlyPlayers, bool onlyMonsters, bool onlyNpcs,
                                const Position* secondCenter /*= nullptr*/) const
{
	assert(!secondCenter || secondCenter->z == centerPos.z);

	// The leaves to scan cover both centers; each creature is then tested against each.
	const int32_t lowX = secondCenter ? std::min(centerPos.x, secondCenter->x) : centerPos.x;
	const int32_t lowY = secondCenter ? std::min(centerPos.y, secondCenter->y) : centerPos.y;
	const int32_t highX = secondCenter ? std::max(centerPos.x, secondCenter->x) : centerPos.x;
	const int32_t highY = secondCenter ? std::max(centerPos.y, secondCenter->y) : centerPos.y;
	const int32_t min_y = lowY + minRangeY;
	const int32_t min_x = lowX + minRangeX;
	const int32_t max_y = highY + maxRangeY;
	const int32_t max_x = highX + maxRangeX;

	const auto inRangeOf = [=](const Position& center, const Position& cpos, int32_t offsetZ) {
		const int32_t x = cpos.x;
		const int32_t y = cpos.y;
		return center.y + minRangeY + offsetZ <= y && y <= center.y + maxRangeY + offsetZ &&
		       center.x + minRangeX + offsetZ <= x && x <= center.x + maxRangeX + offsetZ;
	};

	const bool surfaceCenter = centerPos.z <= 7 && minRangeZ != maxRangeZ;

	int32_t minoffset = centerPos.getZ() - maxRangeZ;
	uint16_t x1 = static_cast<uint16_t>(std::min<uint32_t>(0xFFFF, std::max<int32_t>(0, (min_x + minoffset))));
	uint16_t y1 = static_cast<uint16_t>(std::min<uint32_t>(0xFFFF, std::max<int32_t>(0, (min_y + minoffset))));

	int32_t maxoffset = centerPos.getZ() - minRangeZ;
	uint16_t x2 = static_cast<uint16_t>(std::min<uint32_t>(0xFFFF, std::max<int32_t>(0, (max_x + maxoffset))));
	uint16_t y2 = static_cast<uint16_t>(std::min<uint32_t>(0xFFFF, std::max<int32_t>(0, (max_y + maxoffset))));

	int32_t startx1 = x1 - (x1 % FLOOR_SIZE);
	int32_t starty1 = y1 - (y1 % FLOOR_SIZE);
	int32_t endx2 = x2 - (x2 % FLOOR_SIZE);
	int32_t endy2 = y2 - (y2 % FLOOR_SIZE);

	const QTreeLeafNode* startLeaf =
	    QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, startx1, starty1);
	const QTreeLeafNode* leafS = startLeaf;
	const QTreeLeafNode* leafE;

	for (int_fast32_t ny = starty1; ny <= endy2; ny += FLOOR_SIZE) {
		leafE = leafS;
		for (int_fast32_t nx = startx1; nx <= endx2; nx += FLOOR_SIZE) {
			if (leafE) {
				const CreatureVector& node_list = (onlyPlayers ? leafE->player_list : leafE->creature_list);
				for (const auto& creature : node_list) {
					if (!creature || creature->isRemoved()) {
						continue;
					}

					if (onlyMonsters && !creature->isMonster()) {
						continue;
					}

					if (onlyNpcs && !creature->isNpc()) {
						continue;
					}

					const Position& cpos = creature->getPosition();
					if (minRangeZ > cpos.z || maxRangeZ < cpos.z) {
						continue;
					}

					// The widened surface range (0..7, plus 8/9 for events on 6/7) only
					// exists so client packets reach every viewer the protocol can show
					// the event to. Monsters and NPCs keep the +/-2 surface range: their
					// canSee() rejects anything farther, so notifying them is wasted work.
					if (surfaceCenter && !onlyPlayers && !creature->isPlayer() &&
					    (cpos.z > 7 || std::abs(static_cast<int32_t>(cpos.z) - centerPos.getZ()) > 2)) {
						continue;
					}

					const int32_t offsetZ = centerPos.getOffsetZ(cpos);
					if (!inRangeOf(centerPos, cpos, offsetZ) &&
					    (!secondCenter || !inRangeOf(*secondCenter, cpos, offsetZ))) {
						continue;
					}

					spectators.emplace_back(creature);
				}
				leafE = leafE->leafE;
			} else {
				leafE = QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, nx + FLOOR_SIZE, ny);
			}
		}

		if (leafS) {
			leafS = leafS->leafS;
		} else {
			leafS = QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, startx1, ny + FLOOR_SIZE);
		}
	}
}

namespace {

// The floors a spectator query centered on centerPos scans.
std::pair<int32_t, int32_t> spectatorFloorRange(const Position& centerPos, bool multifloor, bool onlyMonsters,
                                                bool onlyNpcs)
{
	if (!multifloor) {
		return {centerPos.z, centerPos.z};
	}

	if (centerPos.z > 7) {
		// underground (8->15) — ±2 floors
		return {std::max(centerPos.getZ() - 2, 0), std::min(centerPos.getZ() + 2, MAP_MAX_LAYERS - 1)};
	}

	// This is centered on the event, not on the viewer. Surface clients
	// see all floors 0..7; viewers on 8/9 can also see events on 6/7.
	if (onlyMonsters || onlyNpcs) {
		// No client is involved: keep the cheaper +/-2 surface scan.
		return {std::max(centerPos.getZ() - 2, 0), std::min(centerPos.getZ() + 2, 7)};
	}
	return {0, centerPos.z < 6 ? 7 : centerPos.getZ() + 2};
}

} // namespace

void Map::getSpectators(SpectatorVec& spectators, const Position& centerPos, bool multifloor /*= false*/,
                        bool onlyPlayers /*= false*/, int32_t minRangeX /*= 0*/, int32_t maxRangeX /*= 0*/,
                        int32_t minRangeY /*= 0*/, int32_t maxRangeY /*= 0*/, bool onlyMonsters /*= false*/, bool onlyNpcs /*= false*/)
{
	PerformanceScope performanceScope(PerformanceMetric::MapGetSpectators);
	if (centerPos.z >= MAP_MAX_LAYERS) {
		return;
	}

	minRangeX = (minRangeX == 0 ? -maxViewportX : -minRangeX);
	maxRangeX = (maxRangeX == 0 ? maxViewportX : maxRangeX);
	minRangeY = (minRangeY == 0 ? -maxViewportY : -minRangeY);
	maxRangeY = (maxRangeY == 0 ? maxViewportY : maxRangeY);

	const auto [minRangeZ, maxRangeZ] = spectatorFloorRange(centerPos, multifloor, onlyMonsters, onlyNpcs);
	getSpectatorsInternal(spectators, centerPos, minRangeX, maxRangeX, minRangeY, maxRangeY, minRangeZ, maxRangeZ,
	                      onlyPlayers, onlyMonsters, onlyNpcs);

	spectators.partitionByType();
}

void Map::getMoveSpectators(SpectatorVec& spectators, const Position& oldPos, const Position& newPos)
{
	if (oldPos.z != newPos.z || oldPos.z >= MAP_MAX_LAYERS || !oldPos.isInRange(newPos, 1, 1, 0)) {
		// Floor changes and teleports: the two areas can be far apart.
		SpectatorVec newPosSpectators;
		getSpectators(spectators, oldPos, true);
		getSpectators(newPosSpectators, newPos, true);
		spectators.addSpectators(newPosSpectators);
		spectators.partitionByType();
		return;
	}

	PerformanceScope performanceScope(PerformanceMetric::MapGetSpectators);
	// Same ranges as getSpectators(pos, true): viewport on x/y, multifloor on z.
	const auto [minRangeZ, maxRangeZ] = spectatorFloorRange(oldPos, true, false, false);
	getSpectatorsInternal(spectators, oldPos, -maxViewportX, maxViewportX, -maxViewportY, maxViewportY, minRangeZ,
	                      maxRangeZ, false, false, false, &newPos);
	spectators.partitionByType();
}

bool Map::canThrowObjectTo(const Position& fromPos, const Position& toPos, bool checkLineOfSight /*= true*/,
                           bool sameFloor /*= false*/, int32_t rangex /*= Map::maxClientViewportX*/,
                           int32_t rangey /*= Map::maxClientViewportY*/) const
{
	if (fromPos.getDistanceX(toPos) > rangex || fromPos.getDistanceY(toPos) > rangey) {
		return false;
	}

	return !checkLineOfSight || isSightClear(fromPos, toPos, sameFloor);
}

bool Map::isTileClear(uint16_t x, uint16_t y, uint8_t z, bool blockFloor /*= false*/) const
{
	const Tile* tile = getTile(x, y, z);
	if (!tile) {
		return true;
	}

	if (blockFloor && tile->getGround()) {
		return false;
	}

	return !tile->hasProperty(CONST_PROP_BLOCKPROJECTILE);
}

namespace {

[[maybe_unused]] bool checkSteepLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z)
{
	float dx = x1 - x0;
	float slope = (dx == 0) ? 1 : (y1 - y0) / dx;
	float yi = y0 + slope;

	for (uint16_t x = x0 + 1; x < x1; ++x) {
		// 0.1 is necessary to avoid loss of precision during calculation
		if (!g_game.map.isTileClear(std::floor(yi + 0.1), x, z)) {
			return false;
		}
		yi += slope;
	}

	return true;
}

[[maybe_unused]] bool checkSlightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z)
{
	float dx = x1 - x0;
	float slope = (dx == 0) ? 1 : (y1 - y0) / dx;
	float yi = y0 + slope;

	for (uint16_t x = x0 + 1; x < x1; ++x) {
		// 0.1 is necessary to avoid loss of precision during calculation
		if (!g_game.map.isTileClear(x, std::floor(yi + 0.1), z)) {
			return false;
		}
		yi += slope;
	}

	return true;
}

} // namespace

bool Map::checkSightLine(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint8_t z) const
{
    if (x0 == x1 && y0==y1) {
        return true;
    }

    Position start(x0,y0,z);
    Position destination(x1,y1,z);

    const int8_t mx = start.x < destination.x ? 1 : start.x == destination.x ? 0
        : -1;
    const int8_t my = start.y < destination.y ? 1 : start.y == destination.y ? 0
        : -1;

    int32_t A = destination.getOffsetY(start);
    int32_t B = start.getOffsetX(destination);
    int32_t C = -(A * destination.x + B * destination.y);

    while (start.x != destination.x || start.y != destination.y) {
        int32_t move_hor = std::abs(A * (start.x + mx) + B * (start.y) + C);
        int32_t move_ver = std::abs(A * (start.x) + B * (start.y + my) + C);
        int32_t move_cross = std::abs(A * (start.x + mx) + B * (start.y + my) + C);

        if (start.y != destination.y && (start.x == destination.x || move_hor > move_ver || move_hor > move_cross)) {
            start.y += my;
        }

        if (start.x != destination.x && (start.y == destination.y || move_ver > move_hor || move_ver > move_cross)) {
            start.x += mx;
        }

        if (!g_game.map.isTileClear(start.x, start.y, start.z)) {
            return false;
        }
    }

    return true;
}

bool Map::isSightClear(const Position& fromPos, const Position& toPos, bool sameFloor /*= false*/) const
{
	// target is on the same floor
	if (fromPos.z == toPos.z) {
		// skip checks if toPos is next to us
		if (fromPos.getDistanceX(toPos) < 2 && fromPos.getDistanceY(toPos) < 2) {
			return true;
		}

		// sight is clear or sameFloor is enabled
		bool sightClear = checkSightLine(fromPos.x, fromPos.y, toPos.x, toPos.y, fromPos.z) || checkSightLine(toPos.x, toPos.y, fromPos.x, fromPos.y, fromPos.z);
		if (sightClear || sameFloor) {
			return sightClear;
		}

		// no obstacles above floor 0 so we can throw above the obstacle
		if (fromPos.z == 0) {
			return true;
		}

		// check if tiles above us and the target are clear and check for a clear sight between them
		uint8_t newZ = fromPos.z - 1;
		return isTileClear(fromPos.x, fromPos.y, newZ, true) && isTileClear(toPos.x, toPos.y, newZ, true) &&
		       checkSightLine(fromPos.x, fromPos.y, toPos.x, toPos.y, newZ);
	}

	// target is on a different floor
	if (sameFloor) {
		return false;
	}

	// skip checks for sight line in case fromPos and toPos cross the ground floor
	if ((fromPos.z < 8 && toPos.z > 7) || (fromPos.z > 7 && toPos.z < 8)) {
		return false;
	}

	// target is above us
	if (fromPos.z > toPos.z) {
		if (fromPos.getDistanceZ(toPos) > 1) {
			return false;
		}

		// check a tile above us and the path to the target
		uint8_t newZ = fromPos.z - 1;
		return isTileClear(fromPos.x, fromPos.y, newZ, true) &&
		       checkSightLine(fromPos.x, fromPos.y, toPos.x, toPos.y, newZ);
	}

	// target is below us check if tiles above the target are clear
	for (uint8_t z = fromPos.z; z < toPos.z; ++z) {
		if (!isTileClear(toPos.x, toPos.y, z, true)) {
			return false;
		}
	}

	// check if we can throw to the tile above the target
	return checkSightLine(fromPos.x, fromPos.y, toPos.x, toPos.y, fromPos.z);
}

const Tile* Map::canWalkTo(const Creature& creature, const Position& pos) const
{
	Tile* tile = getTile(pos.x, pos.y, pos.z);
	if (creature.getTile() != tile) {
		if (!tile) {
			return nullptr;
		}

		uint32_t flags = FLAG_PATHFINDING | FLAG_IGNOREFIELDDAMAGE;

		if (tile->queryAdd(0, creature, 1, flags) != RETURNVALUE_NOERROR) {
			return nullptr;
		}
	}
	return tile;
}

namespace
{
static constexpr uint32_t ASTAR_HASH_BITS = 10u;
static constexpr uint32_t ASTAR_HASH_SIZE = (1u << ASTAR_HASH_BITS); // 1024
static constexpr uint32_t ASTAR_HASH_MASK = ASTAR_HASH_SIZE - 1u;
static constexpr uint32_t FIB_MULT = 2654435761u;
static constexpr uint16_t ASTAR_INVALID = ASTAR_NODE_NONE;

struct AStarWorkspace
{
	AStarNode nodes[MAX_NODES];
	uint16_t heap[MAX_NODES];
	uint16_t node_to_heap[MAX_NODES];
	uint32_t h_table_keys[ASTAR_HASH_SIZE];
	uint16_t h_table_values[ASTAR_HASH_SIZE];
	uint16_t used_nodes[MAX_NODES];
	uint16_t used_count = 0;
	uint16_t previous_node = 0;

	AStarWorkspace()
	{
		std::memset(h_table_values, 0xFF, sizeof(h_table_values));
		std::memset(node_to_heap, 0xFF, sizeof(node_to_heap));
	}
};

thread_local AStarWorkspace threaded_workspace;

struct PathSearchMetrics
{
	uint32_t nodesVisited = 0;
	uint32_t tilesRead = 0;
};
} // namespace

bool Map::getPathMatching(const Creature& creature, std::vector<Direction>& dirList,
                          const FrozenPathingConditionCall& pathCondition, const FindPathParams& fpp) const
{
	const size_t initialDirListSize = dirList.size();
	PerformanceScope performanceScope(PerformanceMetric::MapGetPathMatching);
	PathSearchMetrics searchMetrics;
	const auto finish = [&](bool success) {
		g_performanceMetrics.recordPathRequest(success, searchMetrics.nodesVisited, searchMetrics.tilesRead,
		                                       success ? dirList.size() - initialDirListSize : 0);
		return success;
	};
	const Position start_position = creature.getPosition();
	const Position& target_position = pathCondition.targetPos;

	// --- Fast rejects: the A* below only walks a single floor (z never
	// changes) and is bounded by maxSearchDist around the start. Failing fast
	// here avoids exploring up to MAX_NODES tiles with queryAdd on every
	// neighbor, which is the dominant pathfinder CPU cost when monsters chase
	// distant/off-floor targets.
	if (fpp.clearSight && start_position.z != target_position.z) {
		return finish(false);
	}
	const int32_t startDx = start_position.getDistanceX(target_position);
	const int32_t startDy = start_position.getDistanceY(target_position);
	if (fpp.maxSearchDist > 0 && fpp.maxTargetDist >= 0) {
		const int32_t startChebyshev = std::max(startDx, startDy);
		const int64_t maxReach = static_cast<int64_t>(fpp.maxSearchDist) +
		                         static_cast<int64_t>(fpp.maxTargetDist);
		if (static_cast<int64_t>(startChebyshev) > maxReach) {
			return finish(false);
		}
	}

	int32_t best_match = 0;
	// Already exactly at the preferred target (e.g. monster adjacent to target
	// re-pathing every tick): same result the A* would produce (empty path)
	// without touching the thread-local workspace (which costs O(used nodes)
	// to reset). Only valid when best_match == 0, i.e. the search would stop
	// at the start node; otherwise the A* keeps looking for a better match.
	if (pathCondition(start_position, start_position, fpp, best_match) && best_match == 0) {
		return finish(true);
	}
	// The probe above may have touched best_match (non-zero = "acceptable but
	// not ideal"); the search below must start from a clean state.
	best_match = 0;

	Position end_position;
	auto position = start_position;
	const QTreeLeafNode* pathLeaf = nullptr;
	Floor* pathFloor = nullptr;
	uint16_t pathLeafBaseX = 0;
	uint16_t pathLeafBaseY = 0;
	uint8_t pathFloorZ = MAP_MAX_LAYERS;
	const auto getPathTile = [&](const Position& tilePosition) -> const Tile* {
		if (tilePosition.z >= MAP_MAX_LAYERS) {
			return nullptr;
		}

		const uint16_t leafBaseX = tilePosition.x & ~FLOOR_MASK;
		const uint16_t leafBaseY = tilePosition.y & ~FLOOR_MASK;
		if (!pathLeaf || leafBaseX != pathLeafBaseX || leafBaseY != pathLeafBaseY) {
			pathLeaf = QTreeNode::getLeafStatic<const QTreeLeafNode*, const QTreeNode*>(&root, tilePosition.x,
			                                                                         tilePosition.y);
			pathLeafBaseX = leafBaseX;
			pathLeafBaseY = leafBaseY;
			pathFloorZ = MAP_MAX_LAYERS;
		}

		if (pathFloorZ != tilePosition.z) {
			pathFloor = pathLeaf ? pathLeaf->getFloor(tilePosition.z) : nullptr;
			pathFloorZ = tilePosition.z;
		}

		return pathFloor ? pathFloor->getTile(tilePosition.x, tilePosition.y, tilePosition.z) : nullptr;
	};
	// Pin the origin tile once for the complete search, then use its raw pointer
	// in the hot loop without repeated weak_ptr locks or reference-count traffic.
	const auto creatureTileRef = creature.getTileShared();
	const Tile* const creatureTile = creatureTileRef.get();
	const auto canWalkToForPath = [&](const Position& tilePosition) -> const Tile* {
		const Tile* tile = getPathTile(tilePosition);
		// Hoisted: Creature::getTile() locks a weak_ptr (atomic refcount) per
		// call; the creature tile cannot change during the search.
		if (creatureTile != tile) {
			if (!tile) {
				return nullptr;
			}

			const uint32_t flags = FLAG_PATHFINDING | FLAG_IGNOREFIELDDAMAGE;
			if (tile->queryAdd(0, creature, 1, flags) != RETURNVALUE_NOERROR) {
				return nullptr;
			}
		}
		return tile;
	};
	// Melee goals are the at most 9 tiles of the box around the target, on the
	// floor of the search. The A* only ever opens tiles canWalkToForPath accepts,
	// and a start tile that is a goal already returned above (for maxTargetDist <= 1
	// a goal never leaves best_match non-zero). So when no goal tile is walkable
	// the search cannot succeed: fail now instead of exploring up to MAX_NODES
	// tiles. That is a target surrounded by other creatures, where every monster
	// outside the ring repeated the whole search on each repath.
	if (fpp.maxTargetDist >= 0 && fpp.maxTargetDist <= 1) {
		bool goalWalkable = false;
		for (int32_t dy = -fpp.maxTargetDist; dy <= fpp.maxTargetDist && !goalWalkable; ++dy) {
			for (int32_t dx = -fpp.maxTargetDist; dx <= fpp.maxTargetDist; ++dx) {
				if (std::max(std::abs(dx), std::abs(dy)) < fpp.minTargetDist) {
					continue;
				}
				const int32_t goalX = static_cast<int32_t>(target_position.x) + dx;
				const int32_t goalY = static_cast<int32_t>(target_position.y) + dy;
				if (goalX < 0 || goalY < 0 || goalX > std::numeric_limits<uint16_t>::max() ||
				    goalY > std::numeric_limits<uint16_t>::max()) {
					continue;
				}
				const Position goal{static_cast<uint16_t>(goalX), static_cast<uint16_t>(goalY), start_position.z};
				if (goal == start_position) {
					continue;
				}
				++searchMetrics.tilesRead;
				if (canWalkToForPath(goal)) {
					goalWalkable = true;
					break;
				}
			}
		}
		if (!goalWalkable) {
			return finish(false);
		}
	}

	auto nodes = AStarNodes(position.x, position.y);

	// Hoisted loop invariants.
	const bool allowDiagonal = fpp.allowDiagonal;
	const bool keepDistance = fpp.keepDistance;
	const int32_t maxSearchDist = fpp.maxSearchDist;
	const int32_t targetX = static_cast<int32_t>(target_position.x);
	const int32_t targetY = static_cast<int32_t>(target_position.y);
	const int32_t startX = static_cast<int32_t>(start_position.x);
	const int32_t startY = static_cast<int32_t>(start_position.y);

	uint16_t found = ASTAR_NODE_NONE;
	while (maxSearchDist != 0 || nodes.GetClosedNodes() < 100) {
		const uint16_t nodeIdx = nodes.GetBestNode();
		if (nodeIdx == ASTAR_NODE_NONE) {
			if (found != ASTAR_NODE_NONE) {
				break;
			}
			return finish(false);
		}
		++searchMetrics.nodesVisited;

		const AStarNode& node = nodes.GetNode(nodeIdx);
		const int_fast32_t x = node.x;
		const int_fast32_t y = node.y;
		position.x = x;
		position.y = y;

		if (pathCondition(start_position, position, fpp, best_match)) {
			found = nodeIdx;
			end_position = position;
			if (best_match == 0) {
				break;
			}
		}

		// JPS-style pruning: same expansion order as before, but indexed
		// instead of pointer-chasing through int_fast32_t*.
		static constexpr int8_t dirNeighbors[8][5][2] = {
			{{-1, 0}, {0, 1}, {1, 0}, {1, 1}, {-1, 1}},
			{{-1, 0}, {0, 1}, {0, -1}, {-1, -1}, {-1, 1}},
			{{-1, 0}, {1, 0}, {0, -1}, {-1, -1}, {1, -1}},
			{{0, 1}, {1, 0}, {0, -1}, {1, -1}, {1, 1}},
			{{1, 0}, {0, -1}, {-1, -1}, {1, -1}, {1, 1}},
			{{-1, 0}, {0, -1}, {-1, -1}, {1, -1}, {-1, 1}},
			{{0, 1}, {1, 0}, {1, -1}, {1, 1}, {-1, 1}},
			{{-1, 0}, {0, 1}, {-1, -1}, {1, 1}, {-1, 1}},
		};
		static constexpr int8_t allNeighbors[8][2] = {
			{-1, 0}, {0, 1}, {1, 0}, {0, -1}, {-1, -1}, {1, -1}, {1, 1}, {-1, 1},
		};

		uint_fast32_t direction_count;
		const int8_t(*neighbors)[2];
		if (node.parent != ASTAR_NODE_NONE) {
			const AStarNode& parent = nodes.GetNode(node.parent);
			const int_fast32_t x_offset = parent.x - x;
			const int_fast32_t y_offset = parent.y - y;

			uint_fast32_t dirIdx;
			if (y_offset == 0) {
				dirIdx = (x_offset == -1) ? DIRECTION_WEST : DIRECTION_EAST;
			} else if (!allowDiagonal || x_offset == 0) {
				dirIdx = (y_offset == -1) ? DIRECTION_NORTH : DIRECTION_SOUTH;
			} else if (y_offset == -1) {
				dirIdx = (x_offset == -1) ? DIRECTION_NORTHWEST : DIRECTION_NORTHEAST;
			} else {
				dirIdx = (x_offset == -1) ? DIRECTION_SOUTHWEST : DIRECTION_SOUTHEAST;
			}
			neighbors = dirNeighbors[dirIdx];

			direction_count = allowDiagonal ? 5 : 3;
		} else {
			direction_count = 8;
			neighbors = allNeighbors;
		}

		const int_fast32_t parent_g_score = node.g_score;

		for (uint_fast32_t i = 0; i < direction_count; ++i) {
			const int_fast32_t dx = neighbors[i][0];
			const int_fast32_t dy = neighbors[i][1];
			position.x = x + dx;
			position.y = y + dy;

			if (maxSearchDist != 0) {
				int32_t adx = static_cast<int32_t>(position.x) - startX;
				if (adx < 0) {
					adx = -adx;
				}
				int32_t ady = static_cast<int32_t>(position.y) - startY;
				if (ady < 0) {
					ady = -ady;
				}
				if (adx > maxSearchDist || ady > maxSearchDist) {
					continue;
				}
			}

			if (keepDistance &&
					!pathCondition.isInRange(start_position, position, fpp)) {
				continue;
			}

			const uint16_t neighborNodeIdx = nodes.GetNodeByPosition(position.x, position.y);
			const bool hasNeighborNode = neighborNodeIdx != ASTAR_NODE_NONE;
			++searchMetrics.tilesRead;
			const Tile* tile = hasNeighborNode ? getPathTile(position) : canWalkToForPath(position);

			if (!tile) {
				continue;
			}

			// Inline GetMapWalkCost: orthogonal vs diagonal without abs().
			const int_fast32_t cost = (dx != 0 && dy != 0) ? MAP_DIAGONALWALKCOST : MAP_NORMALWALKCOST;
			const int_fast32_t extra_cost =
					AStarNodes::GetTileWalkCost(creature, tile);
			const int_fast32_t neighbor_g_score = parent_g_score + cost + extra_cost;
			int32_t hdx = static_cast<int32_t>(position.x) - targetX;
			if (hdx < 0) {
				hdx = -hdx;
			}
			int32_t hdy = static_cast<int32_t>(position.y) - targetY;
			if (hdy < 0) {
				hdy = -hdy;
			}
			const int_fast32_t neighbor_f_score = neighbor_g_score + (hdx + hdy) * MAP_NORMALWALKCOST;

			if (hasNeighborNode) {
				AStarNode& neighborNode = nodes.GetNode(neighborNodeIdx);
				if (neighborNode.f <= neighbor_f_score) {
					// Existing path is at least as cheap so lets skip it
					continue;
				}
				neighborNode.f = neighbor_f_score;
				neighborNode.g_score = neighbor_g_score;
				neighborNode.parent = nodeIdx;
				// Sifts the node up in the min-heap
				nodes.OpenNode(neighborNodeIdx);
			} else {
				const uint16_t createdNodeIdx = nodes.CreateOpenNode(nodeIdx, position.x, position.y, neighbor_f_score, neighbor_g_score);
				if (createdNodeIdx == ASTAR_NODE_NONE) {
					if (found != ASTAR_NODE_NONE) {
						break;
					}
					return finish(false);
				}
			}
		}

		nodes.CloseNode(nodeIdx);
	}

	if (found == ASTAR_NODE_NONE) {
		return finish(false);
	}

	int_fast32_t prevx = end_position.x;
	int_fast32_t prevy = end_position.y;
	found = nodes.GetNode(found).parent;

	while (found != ASTAR_NODE_NONE) {
		const AStarNode& node = nodes.GetNode(found);
		position.x = node.x;
		position.y = node.y;

		const int_fast32_t dx = position.getX() - prevx;
		const int_fast32_t dy = position.getY() - prevy;

		prevx = position.x;
		prevy = position.y;

		if (dx == 1 && dy == 1) {
			dirList.push_back(DIRECTION_NORTHWEST);
		} else if (dx == -1 && dy == 1) {
			dirList.push_back(DIRECTION_NORTHEAST);
		} else if (dx == 1 && dy == -1) {
			dirList.push_back(DIRECTION_SOUTHWEST);
		} else if (dx == -1 && dy == -1) {
			dirList.push_back(DIRECTION_SOUTHEAST);
		} else if (dx == 1) {
			dirList.push_back(DIRECTION_WEST);
		} else if (dx == -1) {
			dirList.push_back(DIRECTION_EAST);
		} else if (dy == 1) {
			dirList.push_back(DIRECTION_NORTH);
		} else if (dy == -1) {
			dirList.push_back(DIRECTION_SOUTH);
		}

		found = node.parent;
	}
	return finish(true);
}

// AStarNodes

AStarNodes::AStarNodes(uint32_t x, uint32_t y) : heap_size(1), current_node(1), closed_nodes(0) {
	auto &workspace = threaded_workspace;

	// We only clear slots touched by the previous call to avoid memsetting the
	// workspace everytime
	for (uint16_t i = 0; i < workspace.used_count; ++i) {
		workspace.h_table_values[workspace.used_nodes[i]] = ASTAR_INVALID;
	}
	for (uint16_t i = 0; i < workspace.previous_node; ++i) {
		workspace.node_to_heap[i] = ASTAR_INVALID;
	}

	workspace.used_count = 0;

	auto &start = workspace.nodes[0];
	start.parent = ASTAR_NODE_NONE;
	start.x = static_cast<uint16_t>(x);
	start.y = static_cast<uint16_t>(y);
	start.f = 0;
	start.g_score = 0;
	workspace.heap[0] = 0;
	workspace.node_to_heap[0] = 0;
	Insert((x << 16) | y, 0);
}

AStarNodes::~AStarNodes()
{
	// We record how many nodes were used so the next call can reset cheaply.
	threaded_workspace.previous_node = current_node;
}

void AStarNodes::SiftUp(uint16_t pos)
{
	auto &workspace = threaded_workspace;
	const uint16_t node_index = workspace.heap[pos];
	const int_fast32_t f = workspace.nodes[node_index].f;

	while (pos > 0) {
		const uint16_t parentPos = (pos - 1u) / 2u;
		if (workspace.nodes[workspace.heap[parentPos]].f <= f) {
			break;
		}
		workspace.heap[pos] = workspace.heap[parentPos];
		workspace.node_to_heap[workspace.heap[pos]] = pos;
		pos = parentPos;
	}

	workspace.heap[pos] = node_index;
	workspace.node_to_heap[node_index] = pos;
}

// We return the final position of the element, so the caller can decide
// whether a siftUp is also needed (element didn't move downward).
uint16_t AStarNodes::SiftDown(uint16_t pos)
{
	auto &workspace = threaded_workspace;
	const uint16_t node_index = workspace.heap[pos];
	const int_fast32_t f = workspace.nodes[node_index].f;

	while (true) {
		uint16_t child = 2u* pos + 1u;

		if (child >= heap_size) {
			break;
		}

		if (child + 1u < heap_size &&
				workspace.nodes[workspace.heap[child + 1u]].f <
						workspace.nodes[workspace.heap[child]].f) {
			++child;
		}
		if (workspace.nodes[workspace.heap[child]].f >= f) {
			break;
		}
		workspace.heap[pos] = workspace.heap[child];
		workspace.node_to_heap[workspace.heap[pos]] = pos;
		pos = child;
	}

	workspace.heap[pos] = node_index;
	workspace.node_to_heap[node_index] = pos;
	return pos;
}

void AStarNodes::Insert(uint32_t key, uint16_t node_index)
{
	auto &workspace = threaded_workspace;
	uint32_t slot = (key* FIB_MULT) >> (32u - ASTAR_HASH_BITS);

	while (workspace.h_table_values[slot] != ASTAR_INVALID) {
		slot = (slot + 1u)& ASTAR_HASH_MASK;
	}

	workspace.h_table_keys[slot] = key;
	workspace.h_table_values[slot] = node_index;
	// Track which slots are occupied so they can be cleared cheaply next call.
	workspace.used_nodes[workspace.used_count++] = static_cast<uint16_t>(slot);
}

uint16_t AStarNodes::Find(uint32_t key) const
{
	const auto &workspace = threaded_workspace;
	uint32_t slot = (key* FIB_MULT) >> (32u - ASTAR_HASH_BITS);

	while (workspace.h_table_values[slot] != ASTAR_INVALID) {
		if (workspace.h_table_keys[slot] == key) {
			return workspace.h_table_values[slot];
		}
		slot = (slot + 1u)& ASTAR_HASH_MASK;
	}
	return ASTAR_INVALID;
}

uint16_t AStarNodes::CreateOpenNode(uint16_t parent, uint32_t x, uint32_t y, int_fast32_t f,
                                    int_fast32_t g_score)
{
	if (current_node >= MAX_NODES) {
		return ASTAR_NODE_NONE;
	}

	auto &workspace = threaded_workspace;
	const uint16_t node_index = current_node++;
	auto &node = workspace.nodes[node_index];
	node.parent = parent;
	node.x = static_cast<uint16_t>(x);
	node.y = static_cast<uint16_t>(y);
	node.f = f;
	node.g_score = g_score;
	Insert((x << 16) | y, node_index);
	workspace.heap[heap_size] = node_index;
	workspace.node_to_heap[node_index] = heap_size;
	++heap_size;
	SiftUp(heap_size - 1u);
	return node_index;
}

// This should now be O(1) since the best node should always be at the root of
// the heap.
uint16_t AStarNodes::GetBestNode() const
{
	if (heap_size == 0) {
		return ASTAR_NODE_NONE;
	}
	auto &workspace = threaded_workspace;
	return workspace.heap[0];
}

void AStarNodes::CloseNode(uint16_t node_index)
{
	auto &workspace = threaded_workspace;
	const uint16_t position = workspace.node_to_heap[node_index];

	assert(position != ASTAR_INVALID);

	workspace.node_to_heap[node_index] = ASTAR_INVALID;
	++closed_nodes;
	--heap_size;

	if (position == heap_size) {
		return;
	}

	// Replace the removed slot with the current last element and reheapify.
	const uint16_t last_index = workspace.heap[heap_size];
	workspace.heap[position] = last_index;
	workspace.node_to_heap[last_index] = position;
	const uint16_t new_position = SiftDown(position);

	if (new_position == position) {
		SiftUp(position);
	}
}

void AStarNodes::OpenNode(uint16_t node_index)
{
	auto &workspace = threaded_workspace;

	if (workspace.node_to_heap[node_index] == ASTAR_INVALID) {
		workspace.heap[heap_size] = node_index;
		workspace.node_to_heap[node_index] = heap_size;
		++heap_size;
		SiftUp(heap_size - 1u);
		--closed_nodes;
	} else {
		// The node is already open and its f decreased so we sift up to restore
		// order
		SiftUp(workspace.node_to_heap[node_index]);
	}
}

int_fast32_t AStarNodes::GetClosedNodes() const { return closed_nodes; }

uint16_t AStarNodes::GetNodeByPosition(uint32_t x, uint32_t y) const
{
	return Find((x << 16) | y);
}

AStarNode& AStarNodes::GetNode(uint16_t nodeIdx)
{
	assert(nodeIdx != ASTAR_NODE_NONE);
	return threaded_workspace.nodes[nodeIdx];
}

const AStarNode& AStarNodes::GetNode(uint16_t nodeIdx) const
{
	assert(nodeIdx != ASTAR_NODE_NONE);
	return threaded_workspace.nodes[nodeIdx];
}

int_fast32_t AStarNodes::GetMapWalkCost(const AStarNode& node, const Position& neighborPos)
{
	if (std::abs(node.x - neighborPos.x) == std::abs(node.y - neighborPos.y)) {
		// diagonal movement extra cost
		return MAP_DIAGONALWALKCOST;
	}
	return MAP_NORMALWALKCOST;
}

int_fast32_t AStarNodes::GetTileWalkCost(const Creature& creature, const Tile* tile)
{
	int_fast32_t cost = 0;

	// Fast path: most tiles are empty and field-free. A single virtual
	// getCreatures() + flag check avoids getTopVisibleCreature() (which loops
	// with canSeeCreature) and getFieldItem() (which scans items) entirely.
	const CreatureVector* creatures = tile->getCreatures();
	if (creatures && !creatures->empty()) {
		if (tile->getTopVisibleCreature(&creature)) {
			cost += MAP_NORMALWALKCOST* 3;
		}
	}

	if (!tile->hasFlag(TILESTATE_MAGICFIELD)) {
		return cost;
	}

	if (const MagicField* field = tile->getFieldItem(creature.getInstanceID())) {
		CombatType_t combatType = field->getCombatType();
		const Monster* monster = creature.getMonster();
		if (!creature.isImmune(combatType) &&
				!creature.hasCondition(Combat::DamageToConditionType(combatType)) &&
				(monster && !monster->canWalkOnFieldType(combatType))) {
			cost += MAP_NORMALWALKCOST* 18;
		}
	}

	return cost;
}

// Floor destructor removed - unique_ptr handles cleanup automatically

// QTreeNode destructor removed - unique_ptr handles cleanup automatically

QTreeLeafNode* QTreeNode::getLeaf(uint32_t x, uint32_t y)
{
	if (leaf) {
		return static_cast<QTreeLeafNode*>(this);
	}

	QTreeNode* node = child[((x & 0x8000) >> 15) | ((y & 0x8000) >> 14)].get();
	if (!node) {
		return nullptr;
	}
	return node->getLeaf(x << 1, y << 1);
}

QTreeLeafNode* QTreeNode::createLeaf(uint32_t x, uint32_t y, uint32_t level)
{
	if (!isLeaf()) {
		uint32_t index = ((x & 0x8000) >> 15) | ((y & 0x8000) >> 14);
		if (!child[index]) {
			if (level != FLOOR_BITS) {
				child[index] = std::make_unique<QTreeNode>();
			} else {
				child[index] = std::make_unique<QTreeLeafNode>();
				QTreeLeafNode::newLeaf = true;
			}
		}
		return child[index]->createLeaf(x * 2, y * 2, level - 1);
	}
	return static_cast<QTreeLeafNode*>(this);
}

// QTreeLeafNode
bool QTreeLeafNode::newLeaf = false;

// QTreeLeafNode destructor removed - unique_ptr handles cleanup automatically

Floor* QTreeLeafNode::createFloor(uint32_t z)
{
	if (!array[z]) {
		array[z] = std::make_unique<Floor>();
	}
	return array[z].get();
}

void QTreeLeafNode::addCreature(Creature* c)
{
	creature_list.push_back(c->shared_from_this());

	if (c->isPlayer()) {
		player_list.push_back(c->shared_from_this());
	}
}

void QTreeLeafNode::removeCreature(Creature* c)
{
	auto iter = std::find_if(creature_list.begin(), creature_list.end(),
		[c](const auto& sp) { return sp.get() == c; });
	assert(iter != creature_list.end());
	*iter = creature_list.back();
	creature_list.pop_back();

	if (c->isPlayer()) {
		iter = std::find_if(player_list.begin(), player_list.end(),
			[c](const auto& sp) { return sp.get() == c; });
		assert(iter != player_list.end());
		*iter = player_list.back();
		player_list.pop_back();
	}
}

uint32_t Map::clean() const
{
	uint64_t start = OTSYS_TIME();
	size_t tiles = 0;

	if (g_game.getGameState() == GAME_STATE_NORMAL) {
		g_game.setGameState(GAME_STATE_MAINTAIN);
	}

	std::vector<Item*> toRemove;

	for (const Position& tilePos : g_game.getTilesToClean()) {
		Tile* tile = g_game.map.getTile(tilePos);
		if (!tile) {
			continue;
		}

		if (auto items = tile->getItemList()) {
			++tiles;
			for (auto item : *items) {
				if (item->isCleanable()) {
					toRemove.emplace_back(item.get());
				}
			}
		}
	}

	for (auto item : toRemove) {
		g_game.internalRemoveItem(item, -1);
	}

	size_t count = toRemove.size();
	g_game.clearTilesToClean();

	if (g_game.getGameState() == GAME_STATE_MAINTAIN) {
		g_game.setGameState(GAME_STATE_NORMAL);
	}

	LOG_INFO(fmt::format("> CLEAN: Removed {} item{} from {} tile{} in {} seconds.", count, count != 1 ? "s" : "", tiles, tiles != 1 ? "s" : "", (OTSYS_TIME() - start) / (1000.)));
	return count;
}

// ============================================================================
// Floor methods for lazy loading
// ============================================================================

Tile* Floor::getTile(uint16_t x, uint16_t y, uint8_t z) {
	uint32_t offsetX = x & FLOOR_MASK;
	uint32_t offsetY = y & FLOOR_MASK;
	
	auto& tilePair = tiles[offsetX][offsetY];
	
	// If real tile exists, return it
	if (tilePair.first) {
		return tilePair.first.get();
	}
	
	// If no cache, return nullptr
	if (!tilePair.second) {
		return nullptr;
	}
	
	// Lazy loading: create real tile from cache
	const auto basicTile = MapCache::getTileById(tilePair.second);
	
	tilePair.first = MapCacheUtils::createTileFromBasic(basicTile, x, y, z, g_game.map.houses);
	tilePair.second = 0; // Clear cache

	if (tilePair.first) {
		if (HouseTile* houseTile = tilePair.first->getHouseTile()) {
			if (auto house = houseTile->getHouse()) {
				house->addTile(houseTile);
			}
		}
	}
	
	return tilePair.first.get();
}

void Floor::setTileCache(uint16_t x, uint16_t y, const BasicTile* basicTile) {
	uint32_t offsetX = x & FLOOR_MASK;
	uint32_t offsetY = y & FLOOR_MASK;
	tiles[offsetX][offsetY].second = basicTile ? basicTile->cacheId : 0;
}

const BasicTile* Floor::getTileCache(uint16_t x, uint16_t y) const {
	uint32_t offsetX = x & FLOOR_MASK;
	uint32_t offsetY = y & FLOOR_MASK;
	return MapCache::getTileById(tiles[offsetX][offsetY].second);
}

// ============================================================================
// Map::setBasicTile - store tile in cache during map load
// ============================================================================

void Map::setBasicTile(uint16_t x, uint16_t y, uint8_t z, const BasicTile* basicTile) {
	if (z >= MAP_MAX_LAYERS) {
		LOG_ERROR(fmt::format("ERROR: Attempt to set tile cache on invalid coordinate {}!", Position(x, y, z)));
		return;
	}

	QTreeLeafNode* leaf = getOrCreateLeaf(x, y);
	Floor* floor = leaf->createFloor(z);
	floor->setTileCache(x, y, basicTile);
	if (basicTile) {
		if (!basicTile->zoneIds.empty()) {
			Zones::registerPositionZones(Position(x, y, z), basicTile->zoneIds);
		}
	} else {
		Zones::unregisterPosition(Position(x, y, z));
	}
}

void Map::setBasicTile(uint16_t x, uint16_t y, uint8_t z, const std::shared_ptr<BasicTile>& basicTile)
{
	if (!basicTile) {
		setBasicTile(x, y, z, static_cast<const BasicTile*>(nullptr));
		return;
	}

	BasicTile cacheCandidate = *basicTile;
	cacheCandidate.cacheId = 0;
	cacheCandidate.cachedHash = 0;
	cacheCandidate.hashReady = false;
	setBasicTile(x, y, z, MapCache::tryGetTileFromCache(std::move(cacheCandidate)));
}

void Map::forEachBasicFloorBlock(
    const std::function<void(uint16_t, uint16_t, uint8_t, const std::array<uint32_t, FLOOR_SIZE * FLOOR_SIZE>&)>& visitor) const
{
	auto walk = [&](auto&& self, const QTreeNode* node, int32_t level, uint32_t baseX, uint32_t baseY) -> void {
		if (!node) {
			return;
		}

		if (node->isLeaf()) {
			const auto* leaf = static_cast<const QTreeLeafNode*>(node);
			for (uint8_t z = 0; z < MAP_MAX_LAYERS; ++z) {
				const Floor* floor = leaf->getFloor(z);
				if (!floor) {
					continue;
				}

				std::array<uint32_t, FLOOR_SIZE * FLOOR_SIZE> ids{};
				bool hasCachedTile = false;
				for (uint32_t x = 0; x < FLOOR_SIZE; ++x) {
					for (uint32_t y = 0; y < FLOOR_SIZE; ++y) {
						const uint32_t id = floor->tiles[x][y].second;
						ids[x * FLOOR_SIZE + y] = id;
						hasCachedTile |= id != 0;
					}
				}

				if (hasCachedTile) {
					visitor(static_cast<uint16_t>(baseX), static_cast<uint16_t>(baseY), z, ids);
				}
			}
			return;
		}

		for (uint32_t index = 0; index < 4; ++index) {
			const uint32_t childX = baseX | ((index & 1U) ? (1U << level) : 0U);
			const uint32_t childY = baseY | ((index & 2U) ? (1U << level) : 0U);
			self(self, node->child[index].get(), level - 1, childX, childY);
		}
	};

	walk(walk, &root, 15, 0, 0);
}

void Map::setBasicFloorBlock(uint16_t baseX, uint16_t baseY, uint8_t z,
                             const std::array<uint32_t, FLOOR_SIZE * FLOOR_SIZE>& ids)
{
	if (z >= MAP_MAX_LAYERS) {
		return;
	}

	QTreeLeafNode* leaf = getOrCreateLeaf(baseX, baseY);
	Floor* floor = leaf->createFloor(z);
	const bool registerZones = MapCache::hasZoneTemplates();
	for (uint32_t x = 0; x < FLOOR_SIZE; ++x) {
		for (uint32_t y = 0; y < FLOOR_SIZE; ++y) {
			const uint32_t id = ids[x * FLOOR_SIZE + y];
			floor->tiles[x][y].second = id;
			if (registerZones && id != 0) {
				const auto tile = MapCache::getTileById(id);
				if (tile && !tile->zoneIds.empty()) {
					Zones::registerPositionZones(Position(baseX + x, baseY + y, z), tile->zoneIds);
				}
			}
		}
	}
}
