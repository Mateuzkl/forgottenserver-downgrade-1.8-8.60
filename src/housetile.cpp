// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "housetile.h"

#include "configmanager.h"
#include "game.h"
#include "house.h"
#include "logger.h"
#include <fmt/format.h>

extern Game g_game;

HouseTile::HouseTile(uint16_t x, uint16_t y, uint8_t z, const std::shared_ptr<House>& house) : DynamicTile(x, y, z), house(house) {}

void HouseTile::addThing(int32_t index, Thing* thing)
{
	Tile::addThing(index, thing);

	if (!thing->getParent()) {
		return;
	}

	if (Item* item = thing->getItem()) {
		updateHouse(item);
	}
}

void HouseTile::internalAddThing(uint32_t index, Thing* thing)
{
	Tile::internalAddThing(index, thing);

	if (!thing->getParent()) {
		return;
	}

	if (Item* item = thing->getItem()) {
		updateHouse(item);
	}
}

void HouseTile::updateHouse(Item* item)
{
	if (item->getParent() != this) {
		return;
	}

	auto house = getHouse();
	if (!house) {
		return;
	}

	auto door = item->getDoor();
	if (door) {
		if (door->getDoorId() != 0) {
			house->addDoor(door.get());
		}
	} else {
		auto bed = item->getBed();
		if (bed) {
			house->addBed(bed.get());
		}
	}
}

ReturnValue HouseTile::queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags,
                                Creature* actor /* = nullptr*/) const
{
	auto house = getHouse();
	if (!house) {
		// A HouseTile whose House has expired must not silently become a normal,
		// unrestricted tile. Actor-less item operations are kept available for
		// internal maintenance; creature and actor-driven operations fail closed.
		if (thing.getCreature() || actor) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
		return Tile::queryAdd(index, thing, count, flags, actor);
	}

	// Commit outcome unknown: freeze item movement so nothing diverges from the DB.
	if (thing.getItem() && actor && house->isPersistenceBlocked()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (hasBitSet(FLAG_NOLIMIT, flags)) {
		return RETURNVALUE_NOERROR;
	}

	if (const Creature* creature = thing.getCreature()) {
		if (const Player* player = creature->getPlayer()) {
			if (!house->isInvited(player)) {
				if (house->getType() == HOUSE_TYPE_GUILDHALL) {
					return RETURNVALUE_ONLYGUILDMEMBERSMAYENTER;
				}
				return RETURNVALUE_PLAYERISNOTINVITED;
			}
		} else {
			return RETURNVALUE_NOTPOSSIBLE;
		}
	} else if (const Item* item = thing.getItem()) {
		if (item->isStoreItem() && !item->hasAttribute(ITEM_ATTRIBUTE_WRAPID)) {
			return RETURNVALUE_ITEMCANNOTBEMOVEDTHERE;
		}

		if (actor) {
			if (house->getProtected() && !house->canModifyItems(actor->getPlayer())) {
				return RETURNVALUE_CANNOTMOVEITEMISPROTECTED;
			}
			Player* actorPlayer = actor->getPlayer();
			if (!house->isInvited(actorPlayer)) {
				return RETURNVALUE_CANNOTTHROW;
			}
		}
	}
	return Tile::queryAdd(index, thing, count, flags, actor);
}

Tile* HouseTile::queryDestination(int32_t& index, const Thing& thing, Item** destItem, uint32_t& flags,
                                  uint32_t destinationInstanceId)
{
	if (const Creature* creature = thing.getCreature()) {
		if (const Player* player = creature->getPlayer()) {
			auto house = getHouse();
			if (!house) {
				index = -1;
				*destItem = nullptr;
				return &Tile::nullptr_tile;
			}

			if (!house->isInvited(player)) {
				const Position& entryPos = house->getEntryPosition();
				Tile* destTile = g_game.map.getTile(entryPos);
				if (!destTile) {
					LOG_ERROR(fmt::format("[HouseTile::queryDestination] House entry not correct - Name: {} - House id: {} - Tile not found: {}", house->getName(), house->getId(), entryPos));

					destTile = g_game.map.getTile(player->getTemplePosition());
					if (!destTile) {
						destTile = &(Tile::nullptr_tile);
					}
				}

				index = -1;
				*destItem = nullptr;
				return destTile;
			}
		}
	}

	return Tile::queryDestination(index, thing, destItem, flags, destinationInstanceId);
}

ReturnValue HouseTile::queryRemove(const Thing& thing, uint32_t count, uint32_t flags,
                                   Creature* actor /*= nullptr*/) const
{
	const Item* item = thing.getItem();
	if (!item) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (const auto blockedHouse = getHouse(); actor && blockedHouse && blockedHouse->isPersistenceBlocked()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (actor) {
		auto house = getHouse();
		if (!house) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		if (house->getProtected() && !house->canModifyItems(actor->getPlayer())) {
			return RETURNVALUE_CANNOTMOVEITEMISPROTECTED;
		}

		if (getBoolean(ConfigManager::ONLY_INVITED_CAN_MOVE_HOUSE_ITEMS)) {
			if (!house->isInvited(actor->getPlayer())) {
				return RETURNVALUE_PLAYERISNOTINVITED;
			}
		}
	}

	const auto result = Tile::queryRemove(thing, count, flags);
	// Map beds are permanent fixtures even when their OTB flags say moveable.
	// Moving one would respawn the map original alongside its persisted copy.
	if (result == RETURNVALUE_NOERROR && !hasBitSet(FLAG_IGNORECANREMOVE, flags) &&
	    item->isLoadedFromMap() && item->getBed()) {
		return RETURNVALUE_NOTMOVEABLE;
	}
	return result;
}
