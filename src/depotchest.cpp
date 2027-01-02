// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "depotchest.h"

#include "tools.h"

DepotChest::DepotChest(ItemId type) : Container(type) {}

bool DepotChest::exceedsDepotLimit(const Item& item, uint32_t count) const
{
	uint32_t addCount = 0;
	if (item.isStackable() && item.getItemCount() != count) {
		addCount = 1;
	}

	bool alreadyStored = false;
	for (const Cylinder* cylinder = item.getParent(); cylinder; cylinder = cylinder->getParent()) {
		if (cylinder == this) {
			alreadyStored = true;
			break;
		}
	}

	if (!alreadyStored) {
		const Container* container = item.getContainer();
		addCount = container ? container->getItemHoldingCount() + 1 : 1;
	}

	// Rearranging items that are already stored never grows the depot.
	return addCount != 0 && getItemHoldingCount() + addCount > maxDepotItems;
}

ReturnValue DepotChest::queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags,
                                 Creature* actor /* = nullptr*/) const
{
	const Item* item = thing.getItem();
	if (item == nullptr) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (!hasBitSet(FLAG_NOLIMIT, flags) && exceedsDepotLimit(*item, count)) {
		return RETURNVALUE_DEPOTISFULL;
	}

	return Container::queryAdd(index, thing, count, flags, actor);
}

ReturnValue DepotChest::queryRemove(const Thing& thing, uint32_t count, uint32_t flags,
                                    Creature* actor /* = nullptr */) const
{
	const Item* item = thing.getItem();
	if (item && item->getID() >= ITEM_DEPOT_BOX_1 && item->getID() <= ITEM_DEPOT_BOX_17) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	return Container::queryRemove(thing, count, flags, actor);
}

Cylinder* DepotChest::queryDestination(int32_t& index, const Thing& thing, Item** destItem, uint32_t& flags,
                                       uint32_t destinationInstanceId)
{
	const Item* item = thing.getItem();
	if (item && item->getID() >= ITEM_DEPOT_BOX_1 && item->getID() <= ITEM_DEPOT_BOX_17) {
		return Container::queryDestination(index, thing, destItem, flags, destinationInstanceId);
	}

	if (index == INDEX_WHEREEVER) {
		for (const auto& it : itemlist) {
			if (it->getID() >= ITEM_DEPOT_BOX_1 && it->getID() <= ITEM_DEPOT_BOX_17) {
				Container* box = it->getContainer();
				if (box && box->getItemHoldingCount() < box->capacity()) {
					index = INDEX_WHEREEVER;
					*destItem = nullptr;
					return box->queryDestination(index, thing, destItem, flags, destinationInstanceId);
				}
			}
		}
	}

	return Container::queryDestination(index, thing, destItem, flags, destinationInstanceId);
}

void DepotChest::postAddNotification(Thing* thing, const Cylinder* oldParent, int32_t index, cylinderlink_t)
{
	Cylinder* parent = getParent();
	if (parent != nullptr) {
		parent->postAddNotification(thing, oldParent, index, LINK_PARENT);
	}

	markForSave();
}

void DepotChest::postRemoveNotification(Thing* thing, const Cylinder* newParent, int32_t index, cylinderlink_t)
{
	Cylinder* parent = getParent();
	if (parent != nullptr) {
		parent->postRemoveNotification(thing, newParent, index, LINK_PARENT);
	}

	markForSave();
}

DepotBox::DepotBox(ItemId type) : Container(type) { pagination = true; }

ReturnValue DepotBox::queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags,
                               Creature* actor /* = nullptr*/) const
{
	// Pages remove the per-box slot cap, so the depot-wide limit has to be enforced here.
	const Item* item = thing.getItem();
	const auto* chest = dynamic_cast<const DepotChest*>(getParent());
	if (item && chest && !hasBitSet(FLAG_NOLIMIT, flags) && !hasBitSet(FLAG_CHILDISOWNER, flags) &&
	    chest->exceedsDepotLimit(*item, count)) {
		return RETURNVALUE_DEPOTISFULL;
	}

	return Container::queryAdd(index, thing, count, flags, actor);
}

/*Cylinder* DepotChest::getParent() const
{
    if (parent) {
        return parent->getParent();
    }
    return nullptr;
}*/
