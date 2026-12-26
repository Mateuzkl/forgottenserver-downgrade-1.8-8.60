// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_LOOTCOLLECTION_H
#define FS_LOOTCOLLECTION_H

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

class Container;
class Cylinder;
class Item;
class Player;

// One item leaving a monster corpse, for the party analyzer. Create it before the item is moved, since the stack may
// merge, split or disappear, and call finish() once it really arrived. Only what the monster dropped counts, see
// Container::trackLoot. Items that do not come from a corpse cost a walk up their parents and nothing else.
class LootCollection
{
public:
	LootCollection(Cylinder* from, Cylinder* to, const Item& item, uint32_t count);

	// The collector is whoever carries the destination, also when it is a Gold Pouch or the store inbox. Loot that
	// went anywhere else is no longer in the corpse and belongs to nobody.
	void finish(const Cylinder* destination) const;
	void finish(Player* collector) const;

private:
	std::shared_ptr<Container> corpse;
	std::shared_ptr<Container> destinationCorpse; // when it goes into a corpse from elsewhere
	std::vector<std::pair<uint16_t, uint32_t>> items;
};

#endif // FS_LOOTCOLLECTION_H
