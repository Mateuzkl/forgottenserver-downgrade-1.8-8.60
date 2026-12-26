// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "lootcollection.h"

#include "container.h"
#include "party.h"
#include "player.h"

namespace {

Container* findTrackedCorpse(Cylinder* cylinder)
{
	for (; cylinder; cylinder = cylinder->getParent()) {
		Item* item = cylinder->getItem();
		Container* container = item ? item->getContainer() : nullptr;
		if (!container) {
			return nullptr;
		}
		if (container->hasTrackedLoot()) {
			return container;
		}
	}
	return nullptr;
}

} // namespace

LootCollection::LootCollection(Cylinder* from, Cylinder* to, const Item& item, uint32_t count)
{
	Container* source = findTrackedCorpse(from);
	Container* target = findTrackedCorpse(to);
	if (source == target) {
		return; // elsewhere, or moved inside the corpse
	}

	if (source) {
		corpse = std::static_pointer_cast<Container>(source->weak_from_this().lock());
	}
	if (target) {
		destinationCorpse = std::static_pointer_cast<Container>(target->weak_from_this().lock());
	}
	items.emplace_back(item.getID(), item.isStackable() ? count : 1);
	if (const Container* bag = item.getContainer()) {
		for (ContainerIterator it = bag->iterator(); it.hasNext(); it.advance()) {
			const auto content = *it;
			items.emplace_back(content->getID(), content->isStackable() ? content->getItemCount() : 1);
		}
	}
}

void LootCollection::finish(const Cylinder* destination) const
{
	if (destinationCorpse) {
		for (const auto& [itemId, count] : items) {
			destinationCorpse->addToTrackedLoot(itemId, count);
		}
	}
	if (!corpse) {
		return;
	}

	Player* collector = nullptr;
	for (const Cylinder* cylinder = destination; cylinder && !collector; cylinder = cylinder->getParent()) {
		if (const Creature* creature = cylinder->getCreature()) {
			collector = const_cast<Player*>(creature->getPlayer());
		}
	}
	finish(collector);
}

void LootCollection::finish(Player* collector) const
{
	if (!corpse) {
		return;
	}

	Party* party = collector ? collector->getParty() : nullptr;
	for (const auto& [itemId, count] : items) {
		const uint32_t loot = corpse->takeTrackedLoot(itemId, count);
		if (party && loot != 0) {
			party->addCollectedLoot(collector->getID(), itemId, loot);
		}
	}
}
