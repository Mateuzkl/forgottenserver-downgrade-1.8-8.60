// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include <limits>
#include <atomic>
#include <chrono>
#include <thread>

#include "game.h"
#include "event_schedule.h"
#include "spell_effect_source.h"

#include "actions.h"
#include "bed.h"
#include "character_bazaar.h"
#include "configmanager.h"
#include "creature.h"
#include "creatureevent.h"
#include "databasetasks.h"
#include "enums.h"
#include "equipment_combat_bonus.h"
#include "echo_raid.h"
#include "events.h"
#include "globalevent.h"
#include "housetile.h"
#include "instance_utils.h"
#include "iologindata.h"
#include "items.h"
#include "monster.h"
#include "movement.h"
#include "outputmessage.h"
#include "performance_metrics.h"
#include "pugicast.h"
#include "decay.h"
#include "scheduler.h"
#include "script.h"
#include "server.h"
#include "stats.h"
#include "startup_progress.h"
#include "spells.h"
#include "spy.h"
#include "storeinbox.h"
#include "talkaction.h"
#include "scriptmanager.h"
#include "tools.h"
#include "unjustifiedkills.h"
#include "weapons.h"
#include "logger.h"
#include "lootcollection.h"
#include "loyalty.h"
#include "mailbox.h"
#include <fmt/format.h>
#include <fmt/color.h>
#include "luascript.h"
#include "save_manager.h"

extern Vocations g_vocations;
extern Monsters g_monsters;
extern LuaEnvironment g_luaEnvironment;

namespace {

bool areDifferentNonZeroInstances(const Creature* first, const Creature* second)
{
	if (!first || !second) {
		return false;
	}

	const uint32_t firstInstanceId = first->getInstanceID();
	const uint32_t secondInstanceId = second->getInstanceID();
	return firstInstanceId != 0 && secondInstanceId != 0 && firstInstanceId != secondInstanceId;
}

bool isLocalPositionTalk(SpeakClasses type)
{
	return type == TALKTYPE_SAY || type == TALKTYPE_WHISPER || type == TALKTYPE_YELL ||
	       type == TALKTYPE_MONSTER_SAY || type == TALKTYPE_MONSTER_YELL ||
	       type == TALKTYPE_PRIVATE_NP || type == TALKTYPE_PRIVATE_PN;
}

bool isInsideStoreInbox(const Cylinder* cylinder)
{
	while (cylinder) {
		if (dynamic_cast<const StoreInbox*>(cylinder)) {
			return true;
		}
		cylinder = cylinder->getParent();
	}
	return false;
}

ItemId getWrapTargetId(const Item* item)
{
	if (!item) {
		return 0;
	}

	if (item->hasAttribute(ITEM_ATTRIBUTE_WRAPID)) {
		const int64_t wrapId = item->getIntAttr(ITEM_ATTRIBUTE_WRAPID);
		if (wrapId > 0 && wrapId <= std::numeric_limits<ItemId>::max()) {
			return static_cast<ItemId>(wrapId);
		}
	}

	if (const auto* unwrapId = item->getCustomAttribute("unWrapId")) {
		if (const auto* value = std::get_if<int64_t>(&unwrapId->value);
		    value && *value > 0 && *value <= std::numeric_limits<ItemId>::max()) {
			return static_cast<ItemId>(*value);
		}
	}

	return 0;
}

bool isCarriedByCreature(const Cylinder* cylinder)
{
	if (!cylinder) {
		return false;
	}

	if (cylinder->getCreature()) {
		return true;
	}

	const Item* item = cylinder->getItem();
	if (!item) {
		return false;
	}

	const Cylinder* topParent = item->getTopParent();
	return topParent && topParent->getCreature();
}

uint32_t getDestinationInstanceId(const Player* actor, const Cylinder* destination, uint32_t sourceInstanceId)
{
	if (!destination || isCarriedByCreature(destination) || !destination->getTile()) {
		return 0;
	}
	return actor ? actor->getInstanceID() : sourceInstanceId;
}

std::string getDamageAnimatedText(int32_t value)
{
	if (getBoolean(ConfigManager::MODIFY_DAMAGE_IN_K)) {
		return formatValueK(value);
	}
	return fmt::format("{:d}", value);
}

std::string getDamageStatusValue(int32_t value)
{
	if (getBoolean(ConfigManager::MODIFY_DAMAGE_IN_K)) {
		return formatValueK(value);
	}
	return std::to_string(value);
}

std::string getHitpointStatusString(int32_t value)
{
	return fmt::format("{:s} hitpoint{:s}", getDamageStatusValue(value), value != 1 ? "s" : "");
}

ReturnValue getStoreInboxLockedItemMoveReturn(const Item* item)
{
	if (!item || !isInsideStoreInbox(item->getParent())) {
		return RETURNVALUE_NOERROR;
	}

	if (item->isExerciseWeapon()) {
		return RETURNVALUE_CANNOTMOVEEXERCISEWEAPON;
	}

	const auto container = item->getContainer();
	if (!container) {
		return RETURNVALUE_NOERROR;
	}

	for (const auto& child : container->getItemList()) {
		const ReturnValue ret = getStoreInboxLockedItemMoveReturn(child.get());
		if (ret != RETURNVALUE_NOERROR) {
			return ret;
		}
	}
	return RETURNVALUE_NOERROR;
}

bool isMonsterPodiumId(ItemId itemId)
{
	return itemId == 38707 || itemId == 42367 || itemId == 42368;
}

int64_t getMoveItemExhaustionDelay(const Position& toPos)
{
	if (ConfigManager::getBoolean(ConfigManager::SEPARATE_RING_NECKLACE_EXHAUSTION) && toPos.x == 0xFFFF &&
	    (toPos.y & 0x40) == 0) {
		if (toPos.y == CONST_SLOT_NECKLACE) {
			return getInteger(ConfigManager::NECKLACE_DELAY_INTERVAL);
		}
		if (toPos.y == CONST_SLOT_RING) {
			return getInteger(ConfigManager::RING_DELAY_INTERVAL);
		}
	}
	return getInteger(ConfigManager::ACTIONS_DELAY_INTERVAL);
}

bool hasNotMoveableActionId(const Item& item)
{
	return item.getActionId() == ACTIONID_NOT_MOVEABLE;
}

void closeContainersFromOtherInstances(Player* player)
{
	if (!player) {
		return;
	}

	std::vector<uint8_t> closeList;
	for (const auto& it : player->getOpenContainers()) {
		auto container = it.second.container.lock();
		if (container && container->getInstanceID() != 0 &&
		    container->getInstanceID() != player->getInstanceID()) {
			closeList.push_back(it.first);
		}
	}

	for (uint8_t cid : closeList) {
		player->closeContainer(cid);
		player->sendCloseContainer(cid);
	}
}

struct QuickLootResult
{
	uint32_t movedItems = 0;
	uint32_t totalLootedGold = 0;
	uint32_t totalLootedItems = 0;
	bool hadLoot = false;
	bool missedAnyGold = false;
	bool missedAnyItem = false;
	bool shouldNotifyCapacity = false;
	bool shouldNotifyNotEnoughRoom = false;
	ReturnValue failure = RETURNVALUE_NOERROR;
};

constexpr MessageClasses QUICK_LOOT_MESSAGE_TYPE = MESSAGE_STATUS_SMALL;

bool hasQuickLootFeedback(const QuickLootResult& result)
{
	return result.movedItems > 0 || result.hadLoot || result.missedAnyGold || result.missedAnyItem;
}

void mergeQuickLootResult(QuickLootResult& aggregate, const QuickLootResult& result)
{
	aggregate.movedItems += result.movedItems;
	aggregate.totalLootedGold += result.totalLootedGold;
	aggregate.totalLootedItems += result.totalLootedItems;
	aggregate.hadLoot = aggregate.hadLoot || result.hadLoot;
	aggregate.missedAnyGold = aggregate.missedAnyGold || result.missedAnyGold;
	aggregate.missedAnyItem = aggregate.missedAnyItem || result.missedAnyItem;
	aggregate.shouldNotifyCapacity = aggregate.shouldNotifyCapacity || result.shouldNotifyCapacity;
	aggregate.shouldNotifyNotEnoughRoom = aggregate.shouldNotifyNotEnoughRoom || result.shouldNotifyNotEnoughRoom;
	if (result.failure != RETURNVALUE_NOERROR && aggregate.failure == RETURNVALUE_NOERROR) {
		aggregate.failure = result.failure;
	}
}

void sendQuickLootResultMessage(Player* player, const QuickLootResult& result)
{
	if (!player) {
		return;
	}

	std::ostringstream ss;
	if (result.totalLootedGold != 0 || result.missedAnyGold || result.totalLootedItems != 0 || result.missedAnyItem) {
		const bool lootedAllGold = result.totalLootedGold != 0 && !result.missedAnyGold;
		const bool lootedAllItems = result.totalLootedItems != 0 && !result.missedAnyItem;
		if (lootedAllGold) {
			if (result.totalLootedItems != 0 || result.missedAnyItem) {
				ss << "You looted the complete " << result.totalLootedGold << " gold";
				if (lootedAllItems) {
					ss << " and all dropped items";
				} else if (result.totalLootedItems != 0) {
					ss << ", but you only looted some of the items";
				} else if (result.missedAnyItem) {
					ss << " but none of the dropped items";
				}
			} else {
				ss << "You looted " << result.totalLootedGold << " gold";
			}
		} else if (lootedAllItems) {
			if (result.totalLootedItems == 1) {
				ss << "You looted 1 item";
			} else if (result.totalLootedGold != 0 || result.missedAnyGold) {
				ss << "You looted all of the dropped items";
			} else {
				ss << "You looted all items";
			}

			if (result.totalLootedGold != 0) {
				ss << ", but you only looted " << result.totalLootedGold << " of the dropped gold";
			} else if (result.missedAnyGold) {
				ss << " but none of the dropped gold";
			}
		} else if (result.totalLootedGold != 0) {
			ss << "You only looted " << result.totalLootedGold << " of the dropped gold";
			if (result.totalLootedItems != 0) {
				ss << " and some of the dropped items";
			} else if (result.missedAnyItem) {
				ss << " but none of the dropped items";
			}
		} else if (result.totalLootedItems != 0) {
			ss << "You looted some of the dropped items";
			if (result.missedAnyGold) {
				ss << " but none of the dropped gold";
			}
		} else if (result.missedAnyGold) {
			ss << "You looted none of the dropped gold";
			if (result.missedAnyItem) {
				ss << " and none of the items";
			}
		} else if (result.missedAnyItem) {
			ss << "You looted none of the dropped items";
		}
	} else {
		ss << "No loot";
	}
	ss << '.';
	player->sendTextMessage(QUICK_LOOT_MESSAGE_TYPE, ss.str());

	if (result.shouldNotifyCapacity) {
		player->sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                        "Attention! The loot you are trying to pick up is too heavy for you to carry.");
	} else if (result.shouldNotifyNotEnoughRoom) {
		player->sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                        "Attention! One of your assigned loot containers is full.");
	}
}

void dispatchQuickLootFeedback(Player* player, const QuickLootResult& result)
{
	if (!player) {
		return;
	}

	if (!hasQuickLootFeedback(result) && result.failure != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(result.failure);
	} else if (hasQuickLootFeedback(result)) {
		sendQuickLootResultMessage(player, result);
	}
}

bool shouldUseContainerInsteadOfQuickLoot(const Container* container)
{
	return container && (container->getRewardChest() || container->getID() == ITEM_REWARD_CONTAINER ||
	                     container->isRewardCorpse() || container->isQuickLootDisabled());
}

bool isQuickLootCorpseType(const Container* container)
{
	if (!container) {
		return false;
	}

	if (shouldUseContainerInsteadOfQuickLoot(container)) {
		return false;
	}

	const ItemType& type = Item::items[container->getID()];
	return type.corpseType != RACE_NONE || container->getCorpseOwner() != 0;
}

const Container* getQuickLootCorpseContainer(const Container* container)
{
	for (auto* current = container; current; current = dynamic_cast<const Container*>(current->getParent())) {
		if (isQuickLootCorpseType(current)) {
			return current;
		}
	}
	return nullptr;
}

ReturnValue getQuickLootContainerReturn(const Player* player, const Container* container)
{
	const Container* corpseContainer = getQuickLootCorpseContainer(container);
	if (!player || !corpseContainer) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (corpseContainer->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID) || corpseContainer->hasAttribute(ITEM_ATTRIBUTE_ACTIONID)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (corpseContainer->isRewardCorpse()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const uint32_t owner = corpseContainer->getCorpseOwner();
	if (owner != 0 && !player->canOpenCorpse(owner) && !player->hasFlag(PlayerFlag_CanEditHouses)) {
		return RETURNVALUE_YOUARENOTTHEOWNER;
	}
	return RETURNVALUE_NOERROR;
}

bool shouldQuickLootItem(const Player* player, const Item* item)
{
	if (!player || !item || !item->isPickupable()) {
		return false;
	}

	const bool listed = player->isQuickLootListedItem(item);
	if (player->getQuickLootFilter() == QUICKLOOTFILTER_ACCEPTEDLOOT) {
		return listed;
	}
	return !listed;
}

bool isValidObjectCategory(ObjectCategory_t category)
{
	const uint8_t value = static_cast<uint8_t>(category);
	return value >= OBJECTCATEGORY_FIRST && value <= OBJECTCATEGORY_LAST;
}

std::optional<ObjectCategory_t> getQuickLootCategoryFromPrimaryType(const ItemType& itemType)
{
	if (itemType.primaryType.empty()) {
		return std::nullopt;
	}

	static const std::unordered_map<std::string, ObjectCategory_t> categoryByPrimaryType = {
	    {"food", OBJECTCATEGORY_FOOD},
	    {"potion", OBJECTCATEGORY_POTIONS},
	    {"potions", OBJECTCATEGORY_POTIONS},
	    {"creatureproduct", OBJECTCATEGORY_CREATUREPRODUCTS},
	    {"creature products", OBJECTCATEGORY_CREATUREPRODUCTS},
	    {"valuable", OBJECTCATEGORY_VALUABLES},
	    {"valuables", OBJECTCATEGORY_VALUABLES},
	    {"tool", OBJECTCATEGORY_TOOLS},
	    {"tools", OBJECTCATEGORY_TOOLS},
	    {"decoration", OBJECTCATEGORY_DECORATION},
	    {"soul cores", OBJECTCATEGORY_SOULCORES},
	};

	const auto it = categoryByPrimaryType.find(itemType.primaryType);
	if (it == categoryByPrimaryType.end()) {
		return std::nullopt;
	}
	return it->second;
}

std::optional<ObjectCategory_t> getQuickLootCategoryFromItemType(ItemTypes_t type)
{
	switch (type) {
		case ITEM_TYPE_CREATUREPRODUCT:
			return OBJECTCATEGORY_CREATUREPRODUCTS;
		case ITEM_TYPE_FOOD:
			return OBJECTCATEGORY_FOOD;
		case ITEM_TYPE_VALUABLE:
			return OBJECTCATEGORY_VALUABLES;
		case ITEM_TYPE_POTION:
			return OBJECTCATEGORY_POTIONS;
		case ITEM_TYPE_TOOL:
			return OBJECTCATEGORY_TOOLS;
		case ITEM_TYPE_DECORATION:
			return OBJECTCATEGORY_DECORATION;
		default:
			return std::nullopt;
	}
}

bool isQuickLootPotionByName(const ItemType& itemType)
{
	const std::string& name = asLowerCaseString(itemType.name);
	return name.find("potion") != std::string::npos || name.find("antidote") != std::string::npos;
}

bool isQuickLootFoodByUseAction(const Item* item, const ItemType& itemType)
{
	if (!item || !g_actions || itemType.isRune() || itemType.type == ITEM_TYPE_POTION ||
	    itemType.lootType == ITEM_TYPE_POTION || !itemType.useable) {
		return false;
	}

	if (isQuickLootPotionByName(itemType)) {
		return false;
	}

	return g_actions->hasRegisteredUseAction(item->getID());
}

bool isQuickLootCreatureProductByWareId(const ItemType& itemType)
{
	if (!itemType.isPickupable() || itemType.weaponType != WEAPON_NONE || itemType.useable) {
		return false;
	}

	if (itemType.type == ITEM_TYPE_RUNE || itemType.type == ITEM_TYPE_CONTAINER || itemType.isRune()) {
		return false;
	}

	if (itemType.slotPosition != 0 && itemType.slotPosition != SLOTP_HAND) {
		return false;
	}

	if (itemType.armor != 0 || itemType.attack != 0 || itemType.defense != 0) {
		return false;
	}

	return itemType.wareId != 0;
}

ObjectCategory_t getQuickLootObjectCategory(const Item* item)
{
	if (!item) {
		return OBJECTCATEGORY_NONE;
	}

	const ItemType& itemType = Item::items[item->getID()];
	if (item->getWorth() > 0) {
		return OBJECTCATEGORY_GOLD;
	}

	switch (itemType.weaponType) {
		case WEAPON_FIST:
			return OBJECTCATEGORY_FISTWEAPONS;
		case WEAPON_SWORD:
			return OBJECTCATEGORY_SWORDS;
		case WEAPON_CLUB:
			return OBJECTCATEGORY_CLUBS;
		case WEAPON_AXE:
			return OBJECTCATEGORY_AXES;
		case WEAPON_SHIELD:
			return OBJECTCATEGORY_SHIELDS;
		case WEAPON_DISTANCE:
			return OBJECTCATEGORY_DISTANCEWEAPONS;
		case WEAPON_WAND:
			return OBJECTCATEGORY_WANDS;
		case WEAPON_AMMO:
			return OBJECTCATEGORY_AMMO;
		case WEAPON_QUIVER:
			return OBJECTCATEGORY_QUIVERS;
		default:
			break;
	}

	if ((itemType.slotPosition & SLOTP_HEAD) != 0) {
		return OBJECTCATEGORY_HELMETS;
	}
	if ((itemType.slotPosition & SLOTP_NECKLACE) != 0) {
		return OBJECTCATEGORY_NECKLACES;
	}
	if ((itemType.slotPosition & SLOTP_BACKPACK) != 0) {
		return OBJECTCATEGORY_CONTAINERS;
	}
	if ((itemType.slotPosition & SLOTP_ARMOR) != 0) {
		return OBJECTCATEGORY_ARMORS;
	}
	if ((itemType.slotPosition & SLOTP_LEGS) != 0) {
		return OBJECTCATEGORY_LEGS;
	}
	if ((itemType.slotPosition & SLOTP_FEET) != 0) {
		return OBJECTCATEGORY_BOOTS;
	}
	if ((itemType.slotPosition & SLOTP_RING) != 0) {
		return OBJECTCATEGORY_RINGS;
	}
	if (itemType.type == ITEM_TYPE_RUNE) {
		return OBJECTCATEGORY_RUNES;
	}
	if (itemType.type == ITEM_TYPE_CONTAINER) {
		return OBJECTCATEGORY_CONTAINERS;
	}

	if (itemType.lootType != ITEM_TYPE_NONE) {
		if (const auto category = getQuickLootCategoryFromItemType(itemType.lootType); category.has_value()) {
			return *category;
		}
	} else if (const auto category = getQuickLootCategoryFromItemType(itemType.type); category.has_value()) {
		return *category;
	}

	if (itemType.lootType == ITEM_TYPE_NONE) {
		if (const auto category = getQuickLootCategoryFromPrimaryType(itemType); category.has_value()) {
			return *category;
		}
	}

	if (isQuickLootPotionByName(itemType)) {
		return OBJECTCATEGORY_POTIONS;
	}
	if (isQuickLootFoodByUseAction(item, itemType)) {
		return OBJECTCATEGORY_FOOD;
	}
	if (isQuickLootCreatureProductByWareId(itemType)) {
		return OBJECTCATEGORY_CREATUREPRODUCTS;
	}

	return OBJECTCATEGORY_DEFAULT;
}

ContainerPtr getMainBackpackRef(Game& game, Player* player)
{
	if (!player || !player->getQuickLootFallbackToMainContainer()) {
		return nullptr;
	}

	Item* backpackItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
	return game.getContainerSharedRef(backpackItem ? backpackItem->getContainer() : nullptr);
}

ContainerPtr getQuickLootDestinationRef(Game& game, Player* player, ObjectCategory_t category, bool isLootContainer)
{
	if (!player) {
		return nullptr;
	}

	player->ensureQuickLootStateLoaded();
	if (ContainerPtr container = player->getManagedLootContainerRef(category, isLootContainer)) {
		return container;
	}
	// Obtain routing (NPC buy, etc.) must not use the loot "fallback to main" bag.
	if (!isLootContainer) {
		return nullptr;
	}
	return getMainBackpackRef(game, player);
}

void collectManagedContainerDestinations(Game& game, const ContainerPtr& root, std::vector<ContainerPtr>& destinations)
{
	destinations.clear();
	if (!root) {
		return;
	}

	destinations.push_back(root);
	for (size_t index = 0; index < destinations.size(); ++index) {
		Container* current = destinations[index].get();
		if (!current) {
			continue;
		}

		for (ContainerIterator it = current->iterator(); it.hasNext(); it.advance()) {
			auto child = *it;
			if (Container* childContainer = child ? child->getContainer() : nullptr) {
				if (ContainerPtr childRef = game.getContainerSharedRef(childContainer)) {
					destinations.push_back(childRef);
				}
			}
		}
	}
}

bool isItemExcludedByActiveTrade(Player* player, const Item* candidate)
{
	if (!player || !candidate) {
		return false;
	}
	const Item* activeTradeItem = player->getTradeItem();
	if (!activeTradeItem) {
		return false;
	}
	if (candidate == activeTradeItem) {
		return true;
	}
	const Container* activeTradeContainer = activeTradeItem->getContainer();
	return activeTradeContainer != nullptr && activeTradeContainer->isHoldingItem(candidate);
}

ReturnValue depositItemInManagedContainers(Game& game, Player* player, const std::shared_ptr<Item>& itemRef,
                                           const ContainerPtr& destination, uint32_t& remainderCount)
{
	Item* item = itemRef.get();
	if (!player || !item || !destination) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	remainderCount = 0;
	std::vector<ContainerPtr> destinations;
	collectManagedContainerDestinations(game, destination, destinations);

	ReturnValue lastRet = RETURNVALUE_CONTAINERNOTENOUGHROOM;
	for (const ContainerPtr& targetRef : destinations) {
		Container* target = targetRef.get();
		if (!target || target == item->getParent() || isItemExcludedByActiveTrade(player, target)) {
			continue;
		}

		if (Container* itemContainer = item->getContainer()) {
			if (itemContainer == target || itemContainer->isHoldingItem(target)) {
				continue;
			}
		}

		Creature* actor = target->getID() == ITEM_GOLD_POUCH ? nullptr : player;
		Cylinder* itemParent = item->getParent();
		const bool fromLuaTempItem = itemParent == VirtualCylinder::virtualCylinder;
		ReturnValue ret;
		if (itemParent && !fromLuaTempItem) {
			ret = game.internalMoveItem(itemParent, target, INDEX_WHEREEVER, item, item->getItemCount(), nullptr, 0,
			                            actor);
		} else {
			uint32_t addRemainder = 0;
			ret = game.internalAddItem(target, item, INDEX_WHEREEVER, 0, false, addRemainder);
			if (ret == RETURNVALUE_NOERROR || item->isRemoved()) {
				remainderCount = addRemainder;
				return RETURNVALUE_NOERROR;
			}
		}

		if (ret == RETURNVALUE_NOERROR || item->isRemoved()) {
			return RETURNVALUE_NOERROR;
		}
		lastRet = ret;
		if (ret != RETURNVALUE_CONTAINERNOTENOUGHROOM) {
			return ret;
		}
	}

	return lastRet;
}

ReturnValue moveQuickLootItem(Game& game, Player* player, const std::shared_ptr<Item>& itemRef,
                              const ContainerPtr& destination)
{
	uint32_t unusedRemainder = 0;
	return depositItemInManagedContainers(game, player, itemRef, destination, unusedRemainder);
}

ReturnValue internalCollectManagedItems(Game& game, Player* player, Item* item, ObjectCategory_t category,
                                        bool isLootContainer, uint32_t& remainderCount)
{
	if (!player || !item) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (isLootContainer && !shouldQuickLootItem(player, item)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const ContainerPtr destination = getQuickLootDestinationRef(game, player, category, isLootContainer);
	if (!destination) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const std::shared_ptr<Item> itemRef = game.getItemSharedRef(item);
	if (!itemRef) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	return depositItemInManagedContainers(game, player, itemRef, destination, remainderCount);
}

QuickLootResult collectQuickLootContainer(Game& game, Player* player, const ContainerPtr& containerRef)
{
	QuickLootResult result;
	Container* container = containerRef.get();
	const ReturnValue containerRet = getQuickLootContainerReturn(player, container);
	if (containerRet != RETURNVALUE_NOERROR) {
		result.failure = containerRet;
		return result;
	}

	std::vector<std::shared_ptr<Item>> lootItems;
	for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
		auto item = *it;
		if (!item || item->isRemoved()) {
			continue;
		}

		if (!shouldQuickLootItem(player, item.get())) {
			if (item->getWorth() > 0) {
				result.missedAnyGold = true;
			} else if (item->isPickupable()) {
				result.missedAnyItem = true;
			}
			continue;
		}

		result.hadLoot = true;
		lootItems.push_back(std::move(item));
	}

	for (const std::shared_ptr<Item>& itemRef : lootItems) {
		Item* item = itemRef.get();
		if (!item || item->isRemoved() || container->isRemoved() || player->isRemoved()) {
			continue;
		}
		const Cylinder* parent = item->getParent();
		// A selected bag can be moved before its contents are routed to their
		// own categories. Continue only inside the corpse or this player.
		while (parent && parent != container && parent != player) {
			parent = parent->getParent();
		}
		if (!parent) {
			continue;
		}

		ObjectCategory_t category = getQuickLootObjectCategory(item);
		ContainerPtr destination = getQuickLootDestinationRef(game, player, category, true);
		if (!destination) {
			if (result.failure == RETURNVALUE_NOERROR) {
				result.failure = RETURNVALUE_CONTAINERNOTENOUGHROOM;
			}
			result.shouldNotifyNotEnoughRoom = true;
			if (item->getWorth() > 0) {
				result.missedAnyGold = true;
			} else {
				result.missedAnyItem = true;
			}
			continue;
		}

		Cylinder* fromCylinder = item->getParent();
		if (!fromCylinder || fromCylinder == destination.get()) {
			continue;
		}

		const uint16_t originalCount = item->getItemCount();
		const uint32_t originalWorth = item->getWorth();
		ReturnValue ret = moveQuickLootItem(game, player, itemRef, destination);
		if (ret == RETURNVALUE_NOERROR) {
			++result.movedItems;
			if (originalWorth > 0) {
				result.totalLootedGold += originalWorth;
			} else {
				++result.totalLootedItems;
			}
			continue;
		}

		const uint16_t remainingCount = item->isRemoved() ? 0 : item->getItemCount();
		if (remainingCount < originalCount) {
			++result.movedItems;
			if (originalWorth > 0) {
				const uint32_t remainingWorth = item->isRemoved() ? 0 : item->getWorth();
				result.totalLootedGold += originalWorth - remainingWorth;
				if (remainingWorth > 0) {
					result.missedAnyGold = true;
				}
			} else {
				++result.totalLootedItems;
				if (!item->isRemoved()) {
					result.missedAnyItem = true;
				}
			}
			if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
				result.shouldNotifyCapacity = true;
			} else if (ret == RETURNVALUE_CONTAINERNOTENOUGHROOM) {
				result.shouldNotifyNotEnoughRoom = true;
			}
			continue;
		}

		if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
			result.shouldNotifyCapacity = true;
		} else if (ret == RETURNVALUE_CONTAINERNOTENOUGHROOM) {
			result.shouldNotifyNotEnoughRoom = true;
		}

		if (originalWorth > 0) {
			result.missedAnyGold = true;
		} else {
			result.missedAnyItem = true;
		}
		if (result.failure == RETURNVALUE_NOERROR) {
			result.failure = ret;
		}
	}

	if (!container->isRemoved()) {
		game.stopLootHighlight(container);
	}

	return result;
}

uint32_t collectQuickLootTile(Game& game, Player* player, const Position& pos, uint32_t maxCorpses,
                              bool& foundCorpse, ReturnValue& firstFailure, QuickLootResult& aggregate)
{
	const auto tile = game.getTileSharedRef(game.map.getTile(pos));
	if (!tile) {
		firstFailure = RETURNVALUE_NOTPOSSIBLE;
		return 0;
	}

	const TileItemVector* itemList = tile->getItemList();
	if (!itemList) {
		return 0;
	}

	uint32_t lootedCorpses = 0;
	const std::vector<std::shared_ptr<Item>> snapshot(itemList->begin(), itemList->end());
	for (const auto& itemRef : snapshot) {
		if (lootedCorpses >= maxCorpses) {
			break;
		}
		if (game.map.getTile(pos) != tile.get()) {
			break;
		}
		if (!itemRef || itemRef->isRemoved() || tile->getThingIndex(itemRef.get()) == -1) {
			continue;
		}

		Container* container = itemRef ? itemRef->getContainer() : nullptr;
		if (!isQuickLootCorpseType(container)) {
			continue;
		}

		ContainerPtr containerRef = game.getContainerSharedRef(container);
		if (!containerRef) {
			continue;
		}

		foundCorpse = true;
		QuickLootResult result = collectQuickLootContainer(game, player, containerRef);
		mergeQuickLootResult(aggregate, result);
		if (result.movedItems > 0) {
			++lootedCorpses;
		} else if (result.failure != RETURNVALUE_NOERROR && firstFailure == RETURNVALUE_NOERROR) {
			firstFailure = result.failure;
		}
	}
	return lootedCorpses;
}

} // namespace

static void applyEventRates()
{
	if (const auto now = std::time(nullptr); now != static_cast<std::time_t>(-1)) {
		const auto rates = EventSchedule::calendar.ratesAt(EventSchedule::Time{std::chrono::seconds{now}});
		if (rates != EventSchedule::active) {
			const bool faster = rates.respawn > EventSchedule::active.respawn;
			EventSchedule::active = rates;
			if (faster) {
				for (const auto& spawn : g_game.map.spawns.getSpawnList()) {
					spawn->refreshSpawnCheck();
				}
			}
			LOG_INFO("[Event Schedule] XP x{}, loot x{}, skill x{}, respawn x{}, bestiary x{}, bosstiary x{}, proficiency x{}, task points x{}",
			         rates.xp, rates.loot, rates.skill, rates.respawn, rates.bestiary, rates.bosstiary,
			         rates.proficiency, rates.taskPoints);
		}
	}
}

static void reloadEventSchedule()
{
	// Only the dispatcher publishes the snapshot. Schedule the next read after
	// completion so a slow disk cannot produce overlapping or stale reloads.
	g_dispatcher.asyncTask(
	    []() -> std::optional<EventSchedule::Schedule> {
		    pugi::xml_document doc;
		    EventSchedule::Schedule next;
		    if (!doc.load_file("data/XML/event_schedule.xml") || !next.load(doc.child("schedule"))) {
			    return std::nullopt;
		    }
		    return next;
	    },
	    [](std::optional<EventSchedule::Schedule> next) {
		    if (next) {
			    EventSchedule::calendar = std::move(*next);
			    applyEventRates();
		    } else {
			    LOG_WARN("Cannot load data/XML/event_schedule.xml (check XML, dates and Latin-1 text), keeping the last valid schedule");
		    }
		    g_scheduler.addEvent(createSchedulerTask(60000, reloadEventSchedule));
	    });
}

static void updateEventSchedule()
{
	applyEventRates();
	g_scheduler.addEvent(createSchedulerTask(1000, updateEventSchedule));
}

void Game::start(const std::shared_ptr<ServiceManager>& manager)
{
	serviceManager = manager;
	reloadEventSchedule();
	updateEventSchedule();
	updateWorldTime();
	Loyalty::start();

	// Initialize offline training window
	offlineTrainingWindow.choices.emplace_back("Sword Fighting and Shielding", SKILL_SWORD);
	offlineTrainingWindow.choices.emplace_back("Axe Fighting and Shielding", SKILL_AXE);
	offlineTrainingWindow.choices.emplace_back("Club Fighting and Shielding", SKILL_CLUB);
	offlineTrainingWindow.choices.emplace_back("Distance Fighting and Shielding", SKILL_DISTANCE);
	offlineTrainingWindow.choices.emplace_back("Magic Level and Shielding", SKILL_MAGLEVEL);
	offlineTrainingWindow.buttons.emplace_back("Start", 1);
	offlineTrainingWindow.buttons.emplace_back("Cancel", 0);

	if (ConfigManager::getBoolean(ConfigManager::DEFAULT_WORLD_LIGHT)) {
		g_scheduler.addEvent(createSchedulerTask(EVENT_LIGHTINTERVAL, [this]() { checkLight(); }));
	}
	g_scheduler.addEvent(createSchedulerTask(EVENT_CREATURE_THINK_INTERVAL, [this]() { checkCreatures(0); }));
	g_scheduler.addEvent(createSchedulerTask(1000, [this]() { checkSereneStatus(); }));
	if (isMultiWorldEnabled()) {
		g_scheduler.addEvent(createSchedulerTask(GameWorlds::WORLD_CLAIM_REFRESH_MS, [this]() { refreshWorldClaim(); }));
	}
	CharacterBazaar::finalizeExpiredAuctions();
	CharacterBazaar::scheduleFinalization();
}

GameState_t Game::getGameState() const { return gameState.load(std::memory_order_acquire); }

void Game::setWorldType(WorldType_t type) { worldType = type; }

// Startup sets the type from the selected world's row; Game.setWorldType can change it later.
WorldType_t Game::getWorldType() const { return worldType; }

const WorldInfo* Game::getCurrentWorld() const
{
	return worlds.getCurrentWorld();
}

uint16_t Game::getCurrentWorldId() const
{
	return isMultiWorldEnabled() ? worlds.getCurrentWorldId() : 1;
}

bool Game::isMultiWorldEnabled() const
{
	return ConfigManager::getBoolean(ConfigManager::MULTI_WORLD_ENABLED);
}

uint16_t Game::getSharedAccountManagerWorldId() const
{
	if (!isMultiWorldEnabled()) {
		return 0;
	}
	return static_cast<uint16_t>(ConfigManager::getInteger(ConfigManager::ACCOUNT_MANAGER_WORLD));
}

void Game::registerInstanceArea(uint32_t instanceId, const Position& fromPos, const Position& toPos)
{
	if (instanceId == 0) {
		return;
	}

	instanceAreas[instanceId] = {fromPos, toPos};
}

void Game::unregisterInstanceArea(uint32_t instanceId)
{
	instanceAreas.erase(instanceId);
}

const Game::InstanceArea* Game::getInstanceArea(uint32_t instanceId) const
{
	const auto it = instanceAreas.find(instanceId);
	return it != instanceAreas.end() ? &it->second : nullptr;
}

bool Game::isPositionInArea(const Position& pos, const Position& fromPos, const Position& toPos)
{
	const int32_t minX = std::min<int32_t>(fromPos.x, toPos.x);
	const int32_t maxX = std::max<int32_t>(fromPos.x, toPos.x);
	const int32_t minY = std::min<int32_t>(fromPos.y, toPos.y);
	const int32_t maxY = std::max<int32_t>(fromPos.y, toPos.y);
	const int32_t minZ = std::min<int32_t>(fromPos.z, toPos.z);
	const int32_t maxZ = std::max<int32_t>(fromPos.z, toPos.z);
	return pos.x >= minX && pos.x <= maxX && pos.y >= minY && pos.y <= maxY && pos.z >= minZ && pos.z <= maxZ;
}

void Game::setGameState(GameState_t newState)
{
	if (gameState.load(std::memory_order_acquire) == GAME_STATE_SHUTDOWN) {
		return; // this cannot be stopped
	}

	if (gameState.load(std::memory_order_acquire) == newState) {
		return;
	}

	if (newState == GAME_STATE_SHUTDOWN && isSavingGameState()) {
		// Called from inside a save (e.g. an onSave global event). Running the shutdown sequence now would hit the
		// reentrancy guard and skip the mandatory save/drain, so run it after the current save unwinds.
		g_dispatcher.addTask([this]() { setGameState(GAME_STATE_SHUTDOWN); });
		return;
	}

	gameState.store(newState, std::memory_order_release);
	switch (newState) {
		case GAME_STATE_INIT: {
			const auto initStart = std::chrono::steady_clock::now();
			auto logStartupPhase = [](std::string_view name, std::chrono::steady_clock::time_point start) {
				g_logger().info(">> Startup phase '{}': {:.3f} s.", name,
				                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
			};

			auto phaseStart = std::chrono::steady_clock::now();
			groups.load();
			g_chat->load();
			logStartupPhase("groups and chat", phaseStart);
			startupProgress().update(1, 6, "groups and chat");

			const auto spawnsStart = std::chrono::steady_clock::now();
			map.spawns.startup();
			g_logger().info(">> Spawn creation phase: {:.3f} s.",
			                std::chrono::duration<double>(std::chrono::steady_clock::now() - spawnsStart).count());
			startupProgress().update(2, 6, "spawn creatures");

			phaseStart = std::chrono::steady_clock::now();
			mounts.loadFromXml();
			logStartupPhase("mounts", phaseStart);
			startupProgress().update(3, 6, "mounts");

			phaseStart = std::chrono::steady_clock::now();
			raids.loadFromXml();
			raids.startup();
			logStartupPhase("raids", phaseStart);
			startupProgress().update(4, 6, "raids");

			phaseStart = std::chrono::steady_clock::now();
			loadMotdNum();
			loadPlayersRecord();
			loadGameStorageValues();
			loadAccountStorageValues();
			logStartupPhase("startup storage", phaseStart);
			startupProgress().update(5, 6, "storage");

			phaseStart = std::chrono::steady_clock::now();
			map.houses.settleAuctions();
			g_globalEvents->startup();
			logStartupPhase("global events", phaseStart);
			startupProgress().update(6, 6, "global events");
			g_logger().info(">> GAME_STATE_INIT phase: {:.3f} s.",
			                std::chrono::duration<double>(std::chrono::steady_clock::now() - initStart).count());
			break;
		}

		case GAME_STATE_SHUTDOWN: {
			LOG_INFO("─────────────────────────────────────────────────────────");
			LOG_INFO("SHUTTING DOWN");
			LOG_INFO("─────────────────────────────────────────────────────────");
			std::fflush(stdout);

			LOG_INFO(">> Starting shutdown sequence...");

			// Shutdown work (kicks, save, drain) runs inside the reactor loop, so the watchdog must start here
			// rather than after runLoop() returns. Detached: it dies with the process on a normal exit.
			// Progress-based: only fires after 120 s without any shutdown step (kick, save, drain) reporting a beat,
			// so a slow but advancing save is never killed mid-commit. Uses only static atomics (detached-safe).
			shutdownWatchdogBeat();
			std::thread([]() {
				constexpr int64_t stallLimitMs = 120'000;
				while (true) {
					std::this_thread::sleep_for(std::chrono::seconds(1));
					if (shutdownWatchdogNowMs() - shutdownWatchdogLastBeatMs() >= stallLimitMs) {
						LOG_ERROR("[Watchdog] Shutdown made no progress for 120 seconds. Forcing termination.");
						std::_Exit(EXIT_FAILURE);
					}
				}
			}).detach();

			saveGlobalEvents();
			g_globalEvents->shutdown();
			LOG_INFO(">> Global events saved and shutdown.");
			g_echoRaidManager.cleanupAll();

			// kick all players that are still online
			{
				size_t lastCount = std::numeric_limits<size_t>::max();
				uint32_t stalled = 0;
				while (true) {
					auto onlinePlayers = getPlayers();
					if (onlinePlayers.empty()) {
						break;
					}
					if (onlinePlayers.size() >= lastCount) {
						// kickPlayer did not remove anyone last round; bound the retries.
						if (++stalled > onlinePlayers.size() * 3 + 10) {
							LOG_ERROR(fmt::format(
							    "[Game] Shutdown kick made no progress with {} player(s) online; continuing.",
							    onlinePlayers.size()));
							break;
						}
					} else {
						stalled = 0;
					}
					lastCount = onlinePlayers.size();
					shutdownWatchdogBeat();
					onlinePlayers.front()->kickPlayer(true);
					shutdownWatchdogBeat();
				}
			}
			LOG_INFO(">> All players kicked.");

			// Stop spawn scheduler events to prevent new spawns during shutdown.
			// Actual spawn cleanup (refcount decrements) is deferred to
			// Game::shutdown() where it runs AFTER all creatures are removed,
			// avoiding a race where scheduler-dispatched checkSpawn tasks
			// could access destroyed Spawn objects.
			for (const auto& spawn : map.spawns.getSpawnList()) {
				spawn->stopEvent();
			}

			saveMotdNum();
			saveGameState();

			g_scheduler.stop();
			g_databaseTasks.stop();
			g_dispatcher.stop();
#ifdef STATS_ENABLED
			g_stats.stop();
#endif
			shutdown();
			LOG_INFO(">> Shutdown complete.");
			break;
		}

		case GAME_STATE_CLOSED: {
			saveGlobalEvents();

			/* kick all players without the CanAlwaysLogin flag */
			for (const auto& player : getPlayers()) {
				if (!player->hasFlag(PlayerFlag_CanAlwaysLogin)) {
					player->kickPlayer(true);
				}
			}

			saveGameState();
			break;
		}

		default:
			break;
	}
}

void Game::saveGlobalEvents()
{
	if (saveGlobalEventsInProgress) {
		return;
	}
	saveGlobalEventsInProgress = true;
	struct SaveEventsGuard {
		bool& active;
		~SaveEventsGuard() { active = false; }
	} guard{saveGlobalEventsInProgress};
	g_globalEvents->save();
}

bool Game::saveGameState(bool crash, std::string_view reason, bool notifyGlobalEvents)
{
	if (!g_dispatcher.isDispatcherThread()) {
		LOG_ERROR("[Game::saveGameState] Must be called on the dispatcher thread.");
		return false;
	}
	if (saveGameStateInProgress || saveGlobalEventsInProgress) {
		LOG_WARN("[Game::saveGameState] Reentrant saveGameState call ignored.");
		return false;
	}
	if (!crash && gameState != GAME_STATE_SHUTDOWN && gameState != GAME_STATE_CLOSED && g_saveManager.isSaving()) {
		// An async flush of the previous cycle is still pending: do not fire onSave without saving, and do not
		// queue a silent second full cycle.
		LOG_WARN(fmt::format("[Game::saveGameState] Save '{}' skipped: previous save still flushing.", reason));
		return false;
	}
	saveGameStateInProgress = true;
	struct SaveStateGuard {
		bool& active;
		~SaveStateGuard() { active = false; }
	} saveGuard{saveGameStateInProgress};
	if (notifyGlobalEvents) {
		saveGlobalEvents();
	}

	AutoStat stat("Game::saveGameState", crash ? "crash" : "full");
	if (gameState == GAME_STATE_NORMAL) {
		setGameState(GAME_STATE_MAINTAIN);
	}

	if (crash) {
		LOG_WARN("[Anti-Rollback] Server crash detected — emergency save initiated.");
	}

	uint32_t savedCount = 0;
	for (const auto& player : getPlayers()) {
		if (crash) {
			const Town* town = player->getTown();
			if (town) {
				player->loginPosition = town->getTemplePosition();
			} else {
				player->loginPosition = player->getPosition();
			}
		} else {
			player->loginPosition = player->getPosition();
		}
		++savedCount;
	}

	const bool mandatory = crash || gameState == GAME_STATE_SHUTDOWN || gameState == GAME_STATE_CLOSED;
	if (crash) {
		reason = "crash-recovery";
	} else if (gameState == GAME_STATE_SHUTDOWN) {
		reason = "shutdown";
	} else if (gameState == GAME_STATE_CLOSED) {
		reason = "scheduled-close";
	}
	shutdownWatchdogBeat();
	const bool started = g_saveManager.saveAll(reason, mandatory);
	shutdownWatchdogBeat();
	g_databaseTasks.flush();
	shutdownWatchdogBeat();
	if (gameState == GAME_STATE_SHUTDOWN || crash) {
		if (!g_saveManager.drainForShutdown()) {
			LOG_CRITICAL("[Game] Final player flush incomplete; unresolved WAL must be recovered before login.");
		}
		shutdownWatchdogBeat();
	}

	if (crash && savedCount > 0) {
		LOG_WARN(fmt::format("[Anti-Rollback] Emergency save completed — {} player(s) saved at temple.", savedCount));
	}

	if (gameState == GAME_STATE_MAINTAIN) {
		setGameState(GAME_STATE_NORMAL);
	}
	return started;
}

bool Game::loadMainMap(std::string_view filename)
{
	return map.loadMap(fmt::format("data/world/{}.otbm", filename), true);
}

void Game::loadMap(const std::string& path) { map.loadMap(path, false); }

Cylinder* Game::internalGetCylinder(Player* player, const Position& pos) const
{
	if (pos.x != 0xFFFF) {
		return map.getTile(pos);
	}

	// container
	if (pos.y & 0x40) {
		uint8_t from_cid = pos.y & 0x0F;
		return player->getContainerByID(from_cid);
	}

	// inventory
	return player;
}

Thing* Game::internalGetThing(Player* player, const Position& pos, int32_t index, uint32_t spriteId,
                              stackPosType_t type) const
{
	if (pos.x != 0xFFFF) {
		Tile* tile = map.getTile(pos);
		if (!tile) {
			return nullptr;
		}

		Thing* thing;
		switch (type) {
			case STACKPOS_LOOK: {
				return tile->getTopVisibleThing(player);
			}

			case STACKPOS_MOVE: {
				Item* item = tile->getTopDownItem(player->getInstanceID());
				if (item && item->isMoveable()) {
					thing = item;
				} else {
					thing = tile->getTopVisibleCreature(player);
				}
				break;
			}

			case STACKPOS_USEITEM: {
				thing = tile->getUseItem(index, player);
				break;
			}

			case STACKPOS_TOPDOWN_ITEM: {
				thing = tile->getTopDownItem(player->getInstanceID());
				break;
			}

			case STACKPOS_USETARGET: {
				thing = tile->getTopVisibleCreature(player);
				if (!thing) {
					thing = tile->getUseItem(index, player);
				}
				break;
			}

			default: {
				thing = nullptr;
				break;
			}
		}

		if (player && player->getPosition().z == tile->getPosition().z) {
			const Position& playerPos = player->getPosition();
			const Position& tilePos = tile->getPosition();

			if (playerPos.y < tilePos.y && tile->hasProperty(CONST_PROP_ISHORIZONTAL) && tile->hasProperty(CONST_PROP_BLOCKPROJECTILE)) {
				thing = nullptr;
			} else if (playerPos.x < tilePos.x && tile->hasProperty(CONST_PROP_ISVERTICAL) && tile->hasProperty(CONST_PROP_BLOCKPROJECTILE)) {
				thing = nullptr;
			} else {
				if (const Tile* playerTile = player->getTile()) {
					if (tilePos.y < playerPos.y && playerTile->hasProperty(CONST_PROP_ISHORIZONTAL) && playerTile->hasProperty(CONST_PROP_BLOCKPROJECTILE)) {
						thing = nullptr;
					} else if (tilePos.x < playerPos.x && playerTile->hasProperty(CONST_PROP_ISVERTICAL) && playerTile->hasProperty(CONST_PROP_BLOCKPROJECTILE)) {
						thing = nullptr;
					}
				}
			}
		}
		return thing;
	}

	// container
	if (pos.y & 0x40) {
		uint8_t fromCid = pos.y & 0x0F;

		Container* parentContainer = player->getContainerByID(fromCid);
		if (!parentContainer) {
			return nullptr;
		}

		uint8_t slot = pos.z;
		return parentContainer->getItemByIndex(player->getContainerIndex(fromCid) + slot).get();
	} else if (pos.y == 0 && pos.z == 0) {
		const ItemType& it = Item::items[static_cast<ItemId>(spriteId)];
		if (it.id == 0) {
			return nullptr;
		}

		int32_t subType;
		if (it.isFluidContainer() && index < static_cast<int32_t>(sizeof(reverseFluidMap) / sizeof(uint8_t))) {
			subType = reverseFluidMap[index];
		} else {
			subType = -1;
		}

		return findItemOfType(player, it.id, true, subType);
	}

	// inventory
	slots_t slot = static_cast<slots_t>(pos.y);
	if (slot == CONST_SLOT_STORE_INBOX) {
		return player->getStoreInbox();
	}
	return player->getInventoryItem(slot);
}

void Game::internalGetPosition(Item* item, Position& pos, uint8_t& stackpos)
{
	pos.x = 0;
	pos.y = 0;
	pos.z = 0;
	stackpos = 0;

	Cylinder* topParent = item->getTopParent();
	if (topParent) {
		if (Player* player = dynamic_cast<Player*>(topParent)) {
			pos.x = 0xFFFF;

			Container* container = dynamic_cast<Container*>(item->getParent());
			if (container) {
				pos.y = static_cast<uint16_t>(0x40) | static_cast<uint16_t>(player->getContainerID(container));
				pos.z = static_cast<uint8_t>(container->getThingIndex(item));
				stackpos = pos.z;
			} else {
				pos.y = static_cast<uint16_t>(player->getThingIndex(item));
				stackpos = pos.y;
			}
		} else if (Tile* tile = topParent->getTile()) {
			pos = tile->getPosition();
			stackpos = static_cast<uint16_t>(tile->getThingIndex(item));
		}
	}
}

Creature* Game::getCreatureByID(uint32_t id)
{
	if (id <= Player::playerAutoID) {
		return getPlayerByID(id).get();
	} else if (id <= Monster::monsterAutoID) {
		return getMonsterByID(id);
	} else if (id <= Npc::npcAutoID) {
		return getNpcByID(id);
	}
	return nullptr;
}

Monster* Game::getMonsterByID(uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	auto it = monsters.find(id);
	if (it == monsters.end()) {
		return nullptr;
	}
	auto monster = it->second.lock();
	return monster.get();
}

Npc* Game::getNpcByID(uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	auto it = npcs.find(id);
	if (it == npcs.end()) {
		return nullptr;
	}
	auto npc = it->second.lock();
	return npc.get();
}

std::shared_ptr<Creature> Game::getCreatureByIDShared(uint32_t id) const
{
	return getCreatureSharedRef(id);
}

std::shared_ptr<Monster> Game::getMonsterByIDShared(uint32_t id) const
{
	return std::dynamic_pointer_cast<Monster>(getCreatureSharedRef(id));
}

std::shared_ptr<Npc> Game::getNpcByIDShared(uint32_t id) const
{
	return std::dynamic_pointer_cast<Npc>(getCreatureSharedRef(id));
}

std::shared_ptr<Player> Game::getPlayerByID(uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	std::shared_lock<std::shared_mutex> lock(playersMutex);
	auto it = players.find(id);
	if (it == players.end()) {
		return nullptr;
	}
	return it->second.lock();
}

std::shared_ptr<Creature> Game::getCreatureByNameShared(std::string_view s)
{
	if (s.empty()) {
		return nullptr;
	}

	const std::string lowerCaseName = asLowerCaseString(std::string{s});

	{
		std::shared_lock<std::shared_mutex> lock(playersMutex);
		auto it = mappedPlayerNames.find(lowerCaseName);
		if (it != mappedPlayerNames.end()) {
			return it->second.lock();
		}
	}

	auto equalCreatureName = [&](const auto& it) {
		auto creature = it.second.lock();
		if (!creature) {
			return false;
		}

		return caseInsensitiveEqual(lowerCaseName, creature->getName());
	};

	{
		auto it = std::find_if(npcs.begin(), npcs.end(), equalCreatureName);
		if (it != npcs.end()) {
			return it->second.lock();
		}
	}

	{
		auto it = std::find_if(monsters.begin(), monsters.end(), equalCreatureName);
		if (it != monsters.end()) {
			return it->second.lock();
		}
	}

	return nullptr;
}

Npc* Game::getNpcByName(std::string_view npcName)
{
	if (npcName.empty()) {
		return nullptr;
	}

	for (const auto& it : npcs) {
		auto npc = it.second.lock();
		if (npc && caseInsensitiveEqual(npcName, npc->getName())) {
			return npc.get();
		}
	}
	return nullptr;
}

std::shared_ptr<Player> Game::getPlayerByName(std::string_view s)
{
	if (s.empty()) {
		return nullptr;
	}

	std::shared_lock<std::shared_mutex> lock(playersMutex);
	auto it = mappedPlayerNames.find(asLowerCaseString(std::string{s}));
	if (it == mappedPlayerNames.end()) {
		return nullptr;
	}
	return it->second.lock();
}

std::shared_ptr<Player> Game::getPlayerByGUID(const uint32_t& guid)
{
	if (guid == 0) {
		return nullptr;
	}

	std::shared_lock<std::shared_mutex> lock(playersMutex);
	auto it = mappedPlayerGuids.find(guid);
	if (it == mappedPlayerGuids.end()) {
		return nullptr;
	}
	return it->second.lock();
}

ReturnValue Game::getPlayerByNameWildcard(std::string_view s, std::shared_ptr<Player>& player)
{
	size_t strlen = s.length();
	if (strlen == 0 || strlen > PLAYER_NAME_LENGTH) {
		return RETURNVALUE_PLAYERWITHTHISNAMEISNOTONLINE;
	}

	if (s.back() == '~') {
		auto query = asLowerCaseString(std::string{s.substr(0, strlen - 1)});
		std::string result;
		ReturnValue ret;
		
		{
			std::shared_lock<std::shared_mutex> lock(playersMutex);
			ret = wildcardTree.findOne(query, result);
		}
		
		if (ret != RETURNVALUE_NOERROR) {
			return ret;
		}

		player = getPlayerByName(result);
	} else {
		player = getPlayerByName(s);
	}

	if (!player) {
		return RETURNVALUE_PLAYERWITHTHISNAMEISNOTONLINE;
	}

	return RETURNVALUE_NOERROR;
}

std::shared_ptr<Player> Game::getPlayerByAccount(uint32_t acc)
{
	std::shared_lock<std::shared_mutex> lock(playersMutex);
	for (const auto& it : players) {
		auto player = it.second.lock();
		if (player && player->getAccount() == acc) {
			return player;
		}
	}
	return nullptr;
}

bool Game::reserveLogin(uint32_t guid)
{
	std::unique_lock<std::shared_mutex> lock(pendingLoginsMutex);
	return pendingLogins.emplace(guid).second;
}

void Game::releaseLogin(uint32_t guid)
{
	std::unique_lock<std::shared_mutex> lock(pendingLoginsMutex);
	pendingLogins.erase(guid);
}

bool Game::isLoginPending(uint32_t guid) const
{
	std::shared_lock<std::shared_mutex> lock(pendingLoginsMutex);
	return pendingLogins.contains(guid);
}

std::vector<std::shared_ptr<Player>> Game::getPlayers() const
{
	std::vector<std::shared_ptr<Player>> onlinePlayers;
	std::shared_lock<std::shared_mutex> lock(playersMutex);
	onlinePlayers.reserve(players.size());
	for (const auto& [id, weakPlayer] : players) {
		if (auto player = weakPlayer.lock()) {
			onlinePlayers.emplace_back(std::move(player));
		}
	}
	return onlinePlayers;
}

bool Game::internalPlaceCreature(Creature* creature, const Position& pos, bool extendedPos /*=false*/,
                                 bool forced /*= false*/)
{
	if (creature->getParent() != nullptr) {
		return false;
	}

	creature->setID();
	std::shared_ptr<Creature> creatureRef = creature->weak_from_this().lock();
	if (!creatureRef) {
		// The caller must already hold a shared_ptr to this creature.
		// Creating a new shared_ptr here would produce a second control block
		// for the same raw pointer, leading to double-free / use-after-free.
		return false;
	}
	
	{
		std::unique_lock<std::shared_mutex> lock(creatureRefsMutex);
		creatureSharedRefs[creature->getID()] = creatureRef;
	}

	if (!map.placeCreature(pos, creature, extendedPos, forced)) {
		std::unique_lock<std::shared_mutex> lock(creatureRefsMutex);
		creatureSharedRefs.erase(creature->getID());
		return false;
	}

	creature->addList();

	return true;
}

bool Game::placeCreature(Creature* creature, const Position& pos, bool extendedPos /*=false*/, bool forced /*= false*/,
                         MagicEffectClasses magicEffect /*= CONST_ME_TELEPORT*/)
{
	if (!internalPlaceCreature(creature, pos, extendedPos, forced)) {
		return false;
	}

	auto creatureRef = getCreatureSharedRef(creature);

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true);
	for (const auto& spectator : spectators.players()) {
		Player* tmpPlayer = static_cast<Player*>(spectator.get());
		if (!tmpPlayer->compareInstance(creature->getInstanceID())) {
			continue;
		}

		if (tmpPlayer->canSeeCreature(creature)) {
			tmpPlayer->sendCreatureAppear(creature, creature->getPosition(), magicEffect);
		}
	}

	for (const auto& spectator : spectators) {
		if (!spectator || !spectator->compareInstance(creature->getInstanceID())) {
			continue;
		}

		spectator->onCreatureAppear(creature, true);
	}

	creature->getParent()->postAddNotification(creature, nullptr, 0);

	addCreatureCheck(creature);
	creature->onPlacedCreature();
	return true;
}

bool Game::removeCreature(Creature* creature, bool isLogout /* = true*/)
{
	if (!creature || creature->isRemoved()) {
		return false;
	}

	auto creatureRef = getCreatureSharedRef(creature);
	if (!creatureRef) {
		return false;
	}

	auto tileRef = creature->getTileShared();
	if (tileRef) {
		Tile* tile = tileRef.get();
		const Position tilePosition = tile->getPosition();

		SpectatorVec spectators;
		map.getSpectators(spectators, tilePosition, true);

		std::vector<int32_t> oldStackPosVector;
		oldStackPosVector.reserve(spectators.size());
		for (const auto& spectator : spectators.players()) {
			Player* player = static_cast<Player*>(spectator.get());
			oldStackPosVector.push_back(
			    player->canSeeCreature(creature) ? tile->getClientIndexOfCreature(player, creature) : -1);
		}

		tile->removeCreature(creature);

		// send to client
		size_t i = 0;
		for (const auto& spectator : spectators.players()) {
			Player* player = static_cast<Player*>(spectator.get());
			if (player->canSeeCreature(creature)) {
				player->sendRemoveTileThing(tilePosition, oldStackPosVector[i]);
			}
			++i;
		}

		// event method
		for (const auto& spectator : spectators) {
			if (!spectator || !spectator->compareInstance(creature->getInstanceID())) {
				continue;
			}

			spectator->onRemoveCreature(creature, isLogout);
		}

		if (Cylinder* parent = creature->getParent()) {
			parent->postRemoveNotification(creature, nullptr, 0);
		} else {
			LOG_ERROR("[Game::removeCreature] Creature '{}' id={} lost its parent during tile removal.",
			          creature->getName(), creature->getID());
		}
	} else {
		LOG_ERROR("[Game::removeCreature] Creature '{}' id={} has no valid tile; continuing global cleanup.",
		          creature->getName(), creature->getID());
	}

	auto master = creature->getMaster();
	if (master) {
		creature->setMaster(nullptr);
	}

	creature->removeList();
	creature->setRemoved();

	removeCreatureCheck(creature);
	g_echoRaidManager.onCreatureRemoved(creature->getID());

	// Explicitly clear each summon master before recursive removal so the
	// relationship is detached while both shared references are still held.
	std::vector<std::shared_ptr<Creature>> summonRefs;
	summonRefs.reserve(creature->summons.size());
	for (const auto& summonRef : creature->summons) {
		if (auto summon = summonRef.lock()) {
			summonRefs.push_back(std::move(summon));
		}
	}
	creature->summons.clear();

	for (const auto& summon : summonRefs) {
		summon->setSkillLoss(false);
		if (summon->getMaster().get() == creature) {
			summon->removeMaster();
		}
		removeCreature(summon.get());
	}

	// Eagerly release internal structures AFTER all callbacks and removal logic.
	// These would be cleaned by the destructor eventually, but releasing now
	// prevents the allocations from being reported as leaked if the
	// destructor runs late due to refcount chain dependencies.
	creature->damageMap.clear();

	// Drop the shared_ptr anchor from the global creature registry.
	{
		std::unique_lock<std::shared_mutex> lock(creatureRefsMutex);
		creatureSharedRefs.erase(creature->getID());
	}

	ReleaseCreature(std::move(creatureRef));
	return true;
}

void Game::executeDeath(uint32_t creatureId)
{
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (creature && !creature->isRemoved()) {
		creature->onDeath();
	}
}

std::shared_ptr<Container> Game::getBrowseFieldContainer(Tile* tile, uint32_t instanceId)
{
	auto tileRef = getTileSharedRef(tile);
	if (!tileRef) {
		return nullptr;
	}

	auto it = browseFields.find(BrowseFieldKey{tileRef, instanceId});
	if (it == browseFields.end()) {
		return nullptr;
	}

	if (!it->second) {
		browseFields.erase(it);
		return nullptr;
	}

	return it->second;
}

std::shared_ptr<Container> Game::getBrowseFieldContainer(Tile* tile)
{
	auto tileRef = getTileSharedRef(tile);
	if (!tileRef) {
		return nullptr;
	}

	for (const auto& [key, browseField] : browseFields) {
		if (key.tile == tileRef) {
			return browseField;
		}
	}
	return nullptr;
}

std::shared_ptr<Tile> Game::getBrowseFieldTile(const Cylinder* cylinder)
{
	const Item* item = cylinder ? cylinder->getItem() : nullptr;
	const Container* container = item ? item->getContainer() : nullptr;
	if (!container || container->getID() != ITEM_BROWSEFIELD) {
		return nullptr;
	}

	Cylinder* parent = container->getParent();
	Tile* tile = parent ? parent->getTile() : nullptr;
	auto tileRef = getTileSharedRef(tile);
	if (!tileRef) {
		return nullptr;
	}

	for (const auto& [key, browseField] : browseFields) {
		if (key.tile == tileRef && browseField.get() == container) {
			return tileRef;
		}
	}
	return nullptr;
}

void Game::cleanupBrowseFields()
{
	if (browseFields.empty()) {
		return;
	}

	// Collect every open container once, then filter. This used to ask "is this
	// browse field open by anyone?" per entry, and each of those questions called
	// getPlayers() - which returns std::vector<std::shared_ptr<Player>> by value,
	// so every browse field allocated a fresh vector and touched the refcount of
	// every player online. That made the scan O(fields x players x containers) in
	// atomic operations, and removePlayer() runs it on every single logout, so the
	// cost grew quadratically with population exactly when the server was busiest.
	std::unordered_set<const Container*> openContainers;
	for (const auto& onlinePlayer : getPlayers()) {
		for (const auto& [cid, openContainer] : onlinePlayer->getOpenContainers()) {
			(void)cid;
			if (const auto container = openContainer.container.lock()) {
				openContainers.insert(container.get());
			}
		}
	}

	for (auto it = browseFields.begin(); it != browseFields.end();) {
		if (!it->second || !openContainers.contains(it->second.get())) {
			it = browseFields.erase(it);
			continue;
		}
		++it;
	}
}

void Game::releaseBrowseFieldContainer(const Container* container)
{
	if (!container || container->getID() != ITEM_BROWSEFIELD) {
		return;
	}
	cleanupBrowseFields();
}

void Game::playerMoveThing(uint32_t playerId, const Position& fromPos, ItemId spriteId, uint8_t fromStackPos,
                           const Position& toPos, uint8_t count)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	uint8_t fromIndex = 0;
	if (fromPos.x == 0xFFFF) {
		if (fromPos.y & 0x40) {
			fromIndex = fromPos.z;
		} else {
			fromIndex = static_cast<uint8_t>(fromPos.y);
		}
	} else {
		fromIndex = fromStackPos;
	}

	Thing* thing = internalGetThing(player, fromPos, fromIndex, 0, STACKPOS_MOVE);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (Creature* movingCreature = thing->getCreature()) {
		Tile* tile = map.getTile(toPos);
		if (!tile) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}

		if (movingCreature->getPosition().isInRange(player->getPosition(), 1, 1, 0)) {
			auto task =
			    createSchedulerTask(static_cast<uint32_t>(getInteger(ConfigManager::RANGE_MOVE_CREATURE_INTERVAL)),
			                        ([=, this, playerID = player->getID(), creatureID = movingCreature->getID()]() {
				                        playerMoveCreatureByID(playerID, creatureID, fromPos, toPos);
			                        }));
			player->setNextActionTask(std::move(task));
		} else {
			playerMoveCreature(player, movingCreature, movingCreature->getPosition(), tile);
		}
	} else if (thing->getItem()) {
		Cylinder* toCylinder = internalGetCylinder(player, toPos);
		if (!toCylinder) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}

		playerMoveItem(player, fromPos, spriteId, fromStackPos, toPos, count, thing->getItem(), toCylinder);
	}
}

void Game::playerMoveCreatureByID(uint32_t playerId, uint32_t movingCreatureId, const Position& movingCreatureOrigPos,
                                  const Position& toPos)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto movingCreatureRef = getCreatureByIDShared(movingCreatureId);
	Creature* movingCreature = movingCreatureRef.get();
	if (!movingCreature) {
		return;
	}

	Tile* toTile = map.getTile(toPos);
	if (!toTile) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	playerMoveCreature(player, movingCreature, movingCreatureOrigPos, toTile);
}

void Game::playerMoveCreature(Player* player, Creature* movingCreature, const Position& movingCreatureOrigPos,
                              Tile* toTile)
{
	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		if (g_events->eventPlayerOnMoveCreature(player, movingCreature, movingCreature->getPosition(),
		                                        toTile->getPosition())) {
			ReturnValue ret = internalMoveCreature(*movingCreature, *toTile, FLAG_NOLIMIT);
			if (ret != RETURNVALUE_NOERROR) {
				player->sendCancelMessage(ret);
			}
		}

		return;
	}

	if (!player->canDoAction()) {
		uint32_t delay = player->getNextActionTime();
		auto task =
		    createSchedulerTask(delay, ([=, this, playerID = player->getID(), movingCreatureID = movingCreature->getID(),
		                                toPos = toTile->getPosition()]() {
			    playerMoveCreatureByID(playerID, movingCreatureID, movingCreatureOrigPos, toPos);
		    }));
		player->setNextActionTask(std::move(task));
		return;
	}

	if (movingCreature->isMovementBlocked()) {
		player->sendCancelMessage(RETURNVALUE_CREATURENOTMOVEABLE);
		return;
	}

	player->setNextActionTask(nullptr);

	if (!movingCreatureOrigPos.isInRange(player->getPosition(), 1, 1, 0)) {
		// need to walk to the creature first before moving it
		std::vector<Direction> listDir;
		if (player->getPathTo(movingCreatureOrigPos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});
			auto task = createSchedulerTask(
			    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_MOVE_CREATURE_INTERVAL)),
			    ([=, this, playerID = player->getID(), movingCreatureID = movingCreature->getID(),
			     toPos = toTile->getPosition()] {
				    playerMoveCreatureByID(playerID, movingCreatureID, movingCreatureOrigPos, toPos);
			    }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	if ((!movingCreature->isPushable() && !player->hasFlag(PlayerFlag_CanPushAllCreatures)) ||
	    (movingCreature->isInGhostMode() && !player->canSeeGhostMode(movingCreature))) {
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	// check throw distance
	const Position& movingCreaturePos = movingCreature->getPosition();
	const Position& toPos = toTile->getPosition();
	if ((movingCreaturePos.getDistanceX(toPos) > movingCreature->getThrowRange()) ||
	    (movingCreaturePos.getDistanceY(toPos) > movingCreature->getThrowRange()) ||
	    (movingCreaturePos.getDistanceZ(toPos) * 4 > movingCreature->getThrowRange())) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (!movingCreaturePos.isInRange(player->getPosition(), 1, 1, 0)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (player != movingCreature) {
		if (getBoolean(ConfigManager::PUSH_CREATURE_ZONE)) {
			if (player->getZone() == ZONE_PROTECTION && movingCreature->isPlayer()) {
				player->sendCancelMessage("You cannot move players who are in a Protection Zone.");
				return;
			}

			if (player->getZone() == ZONE_NOPVP && movingCreature->isPlayer()) {
				player->sendCancelMessage("You cannot move players who are in a Zone No-PvP.");
				return;
			}

			if (movingCreature->getZone() == ZONE_PROTECTION && movingCreature->isPlayer()) {
				player->sendCancelMessage("You cannot move players who are in a Protection Zone.");
				return;
			}

			if (movingCreature->getZone() == ZONE_NOPVP && movingCreature->isPlayer()) {
				player->sendCancelMessage("You cannot move players who are in a Zone No-PvP.");
				return;
			}
		}

		if (toTile->hasFlag(TILESTATE_BLOCKPATH)) {
			player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
			return;
		} else if ((movingCreature->getZone() == ZONE_PROTECTION && !toTile->hasFlag(TILESTATE_PROTECTIONZONE)) ||
		           (movingCreature->getZone() == ZONE_NOPVP && !toTile->hasFlag(TILESTATE_NOPVPZONE))) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		} else {
			if (CreatureVector* tileCreatures = toTile->getCreatures()) {
				for (const auto& tileCreature : *tileCreatures) {
					if (!tileCreature->isInGhostMode() && movingCreature->compareInstance(tileCreature->getInstanceID())) {
						player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
						return;
					}
				}
			}

			Npc* movingNpc = movingCreature->getNpc();
			if (movingNpc && !Spawns::isInZone(movingNpc->getMasterPos(), movingNpc->getMasterRadius(), toPos)) {
				player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
				return;
			}
		}
	}

	if (!g_events->eventPlayerOnMoveCreature(player, movingCreature, movingCreaturePos, toPos)) {
		return;
	}

	ReturnValue ret = internalMoveCreature(*movingCreature, *toTile, 0);
	if (ret != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(ret);
	}
}

ReturnValue Game::internalMoveCreature(Creature* creature, Direction direction, uint32_t flags /*= 0*/)
{
	PerformanceScope performanceScope(PerformanceMetric::GameInternalMoveCreature);
	creature->setLastPosition(creature->getPosition());
	const Position& currentPos = creature->getPosition();
	Position destPos = getNextPosition(direction, currentPos);
	Player* player = creature->getPlayer();
	if (player && player->isTokenLocked()) {
		player->sendCancelMessage("You are locked by Token Protection.");
		return RETURNVALUE_NOTPOSSIBLE;
	}

	bool diagonalMovement = (direction & DIRECTION_DIAGONAL_MASK) != 0;
	if (player && !diagonalMovement) {
		// try to go up
		if (currentPos.z != 8 && creature->getTile()->hasHeight(3)) {
			Tile* tmpTile = map.getTile(currentPos.x, currentPos.y, currentPos.getZ() - 1);
			if (tmpTile == nullptr || (tmpTile->getGround() == nullptr && !tmpTile->hasFlag(TILESTATE_BLOCKSOLID))) {
				tmpTile = map.getTile(destPos.x, destPos.y, destPos.getZ() - 1);
				if (tmpTile && tmpTile->getGround() && !tmpTile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) {
					flags |= FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE;

					if (!tmpTile->hasFlag(TILESTATE_FLOORCHANGE)) {
						player->setDirection(direction);
						destPos.z--;
					}
				}
			}
		}

		// try to go down
		if (currentPos.z != 7 && currentPos.z == destPos.z) {
			Tile* tmpTile = map.getTile(destPos.x, destPos.y, destPos.z);
			if (tmpTile == nullptr || (tmpTile->getGround() == nullptr && !tmpTile->hasFlag(TILESTATE_BLOCKSOLID))) {
				tmpTile = map.getTile(destPos.x, destPos.y, destPos.z + 1);
				if (tmpTile && tmpTile->hasHeight(3) && !tmpTile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) {
					flags |= FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE;
					player->setDirection(direction);
					destPos.z++;
				}
			}
		}
	}

	Tile* toTile = map.getTile(destPos);
	if (!toTile) {
		return RETURNVALUE_NOTPOSSIBLE;
	}
	return internalMoveCreature(*creature, *toTile, flags);
}

ReturnValue Game::internalMoveCreature(Creature& creature, Tile& toTile, uint32_t flags /*= 0*/)
{
	if (creature.hasCondition(CONDITION_ROOTED)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	// check if we can move the creature to the destination
	ReturnValue ret = toTile.queryAdd(0, creature, 1, flags);
	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	map.moveCreature(creature, toTile);
	if (creature.getParent() != &toTile) {
		return RETURNVALUE_NOERROR;
	}

	int32_t index = 0;
	Item* toItem = nullptr;
	Tile* subCylinder = nullptr;
	Tile* toCylinder = &toTile;
	Tile* fromCylinder = nullptr;
	uint32_t n = 0;

	while ((subCylinder = toCylinder->queryDestination(index, creature, &toItem, flags,
	                                                    creature.getInstanceID())) != toCylinder) {
		map.moveCreature(creature, *subCylinder);

		if (creature.getParent() != subCylinder) {
			// could happen if a script move the creature
			fromCylinder = nullptr;
			break;
		}

		fromCylinder = toCylinder;
		toCylinder = subCylinder;
		flags = 0;

		// to prevent infinite loop
		if (++n >= MAP_MAX_LAYERS) {
			break;
		}
	}

	if (fromCylinder) {
		const Position& fromPosition = fromCylinder->getPosition();
		const Position& toPosition = toCylinder->getPosition();
		if (fromPosition.z != toPosition.z && (fromPosition.x != toPosition.x || fromPosition.y != toPosition.y)) {
			Direction dir = getDirectionTo(fromPosition, toPosition);
			if ((dir & DIRECTION_DIAGONAL_MASK) == 0) {
				internalCreatureTurn(&creature, dir);
			}
		}
	}

	return RETURNVALUE_NOERROR;
}

void Game::playerMoveItemByPlayerID(uint32_t playerId, const Position& fromPos, ItemId spriteId, uint8_t fromStackPos,
                                    const Position& toPos, uint8_t count)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}
	playerMoveItem(player, fromPos, spriteId, fromStackPos, toPos, count, nullptr, nullptr);
}

// The client sends the slot within the visible page; translate it to the real item index.
static int32_t getContainerDropIndex(const Player* player, const Position& toPos, Cylinder*& toCylinder)
{
	constexpr int32_t moveUp = 254;
	constexpr int32_t addWherever = 255;

	const int32_t slot = toPos.z;
	const auto* container = dynamic_cast<const Container*>(toCylinder);
	if (!container || !container->hasPagination() || container->getID() == ITEM_BROWSEFIELD || slot == moveUp) {
		return slot;
	}

	if (slot >= static_cast<int32_t>(container->capacity())) {
		return addWherever;
	}

	const int32_t index = player->getContainerIndex(static_cast<uint8_t>(toPos.y & 0x0F)) + slot;
	const auto target = container->getItemByIndex(index);
	if (!target) {
		return addWherever;
	}

	// These two real indexes collide with the protocol's special values.
	if (index == moveUp || index == addWherever) {
		if (Container* targetContainer = target->getContainer()) {
			toCylinder = targetContainer;
		}
		return addWherever;
	}
	return index;
}

void Game::playerMoveItem(Player* player, const Position& fromPos, ItemId spriteId, uint8_t fromStackPos,
                          const Position& toPos, uint8_t count, Item* item, Cylinder* toCylinder)
{
	if (player->hasCondition(CONDITION_EXHAUST_WEAPON, EXHAUST_MOVEITEM)) {
		uint32_t delay = MIN_TASK_INTERVAL;
		if (auto cond = player->getCondition(CONDITION_EXHAUST_WEAPON, CONDITIONID_DEFAULT, EXHAUST_MOVEITEM)) {
			int64_t remaining = cond->getEndTime() - OTSYS_TIME();
			if (remaining > 0) {
				delay = static_cast<uint32_t>(remaining);
			}
		}
		auto task = createSchedulerTask(delay, ([=, this, playerID = player->getID()]() {
			playerMoveItemByPlayerID(playerID, fromPos, spriteId, fromStackPos, toPos, count);
		}));
		player->setNextActionTask(std::move(task));
		return;
	}

	player->setNextActionTask(nullptr);

	if (item == nullptr) {
		uint8_t fromIndex = 0;
		if (fromPos.x == 0xFFFF) {
			if (fromPos.y & 0x40) {
				fromIndex = fromPos.z;
			} else {
				fromIndex = static_cast<uint8_t>(fromPos.y);
			}
		} else {
			fromIndex = fromStackPos;
		}

		Thing* thing = internalGetThing(player, fromPos, fromIndex, 0, STACKPOS_MOVE);
		if (!thing || !thing->getItem()) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}

		item = thing->getItem();
	}

	if (item->getClientID() != spriteId) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (item->getTopParent() == player) {
		item->setInstanceID(0);
	}
	if (!InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (hasNotMoveableActionId(*item)) {
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	Cylinder* fromCylinder = internalGetCylinder(player, fromPos);
	if (fromCylinder == nullptr) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (toCylinder == nullptr) {
		toCylinder = internalGetCylinder(player, toPos);
		if (toCylinder == nullptr) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
	}

	// hangable item specific code
	const auto playerMoveHangableItem = [&](const Position& playerPos, const Position& mapFromPos,
	                                              const Tile* toCylinderTile, const Position& mapToPos) -> bool {
		if (!item->isHangable() || !toCylinderTile->hasFlag(TILESTATE_SUPPORTS_HANGABLE)) {
			return false;
		}

		// destination supports hangable objects so need to move there first
		bool vertical = toCylinderTile->hasProperty(CONST_PROP_ISVERTICAL);
		if (vertical) {
			if (playerPos.x + 1 == mapToPos.x) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return true;
			}
		} else { // horizontal
			if (playerPos.y + 1 == mapToPos.y) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return true;
			}
		}

		if (!playerPos.isInRange(mapToPos, 1, 1, 0)) {
			Position walkPos = mapToPos;
			if (vertical) {
				walkPos.x++;
			} else {
				walkPos.y++;
			}

			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF && mapFromPos.isInRange(playerPos, 1, 1) &&
			    !mapFromPos.isInRange(walkPos, 1, 1, 0)) {
				// need to pickup the item first
				Item* moveItem = nullptr;

				ReturnValue ret = internalMoveItem(fromCylinder, player, INDEX_WHEREEVER, item, count, &moveItem, 0,
				                                   player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return true;
				}

				// changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			std::vector<Direction> listDir;
			if (player->getPathTo(walkPos, listDir, 0, 0, true, true)) {
				g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
					playerAutoWalk(playerID, listDir);
				});

				auto task = createSchedulerTask(
				    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_MOVE_ITEM_INTERVAL)),
				    ([this, playerID = player->getID(), itemPos, spriteId, itemStackPos, toPos, count]() {
					    playerMoveItemByPlayerID(playerID, itemPos, spriteId, itemStackPos, toPos, count);
				    }));
				player->setNextWalkActionTask(std::move(task));
			} else {
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}

			return true;
		}

		return false;
	};

	if (player->isTokenProtected()) {
		bool fromPlayer = false;
		Cylinder* current = fromCylinder;
		while (current) {
			if (current == player) {
				fromPlayer = true;
				break;
			}
			current = current->getParent();
		}

		if (fromPlayer) {
			if (!player->canMoveOwnItems(item)) {
				player->sendTextMessage(MESSAGE_EVENT_ADVANCE, "[TOKEN]: To move your items out, disable token security!");
				player->sendCancelMessage(RETURNVALUE_ITEMSTOKENPROTECTED);
				return;
			}
		}
	}

	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		const Tile* toCylinderTile = toCylinder->getTile();
		if (playerMoveHangableItem(player->getPosition(), fromCylinder->getTile()->getPosition(), toCylinderTile,
		                           toCylinderTile->getPosition())) {
			return;
		}

		int32_t toIndex = 0;
		if (toPos.x == 0xFFFF) {
			if (toPos.y & 0x40) {
				toIndex = getContainerDropIndex(player, toPos, toCylinder);
			} else {
				toIndex = static_cast<uint8_t>(toPos.y);
			}
		}

		ReturnValue ret = internalMoveItem(fromCylinder, toCylinder, toIndex, item, count, nullptr, FLAG_NOLIMIT,
		                                   player, nullptr, &fromPos, &toPos);
		if (ret != RETURNVALUE_NOERROR) {
			player->sendCancelMessage(ret);
		} else {
			if (Container* srcContainer = dynamic_cast<Container*>(fromCylinder)) {
				for (const auto& [cid, openCont] : player->getOpenContainers()) {
					auto openContPtr = openCont.container.lock();
					if (openContPtr && openContPtr.get() == srcContainer) {
						player->sendContainer(cid, srcContainer, containerHasParent(srcContainer, player), openCont.index);
						break;
					}
				}
			} else if (Tile* srcTile = fromCylinder->getTile()) {
				player->sendUpdateTile(srcTile, srcTile->getPosition());
			}

			if (Container* dstContainer = dynamic_cast<Container*>(toCylinder)) {
				for (const auto& [cid, openCont] : player->getOpenContainers()) {
					auto openContPtr = openCont.container.lock();
					if (openContPtr && openContPtr.get() == dstContainer) {
						player->sendContainer(cid, dstContainer, containerHasParent(dstContainer, player), openCont.index);
						break;
					}
				}
			} else if (Tile* dstTile = toCylinder->getTile()) {
				player->sendUpdateTile(dstTile, dstTile->getPosition());
			}
		}

		return;
	}

	if (!item->isPushable() || item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	const Position& playerPos = player->getPosition();
	const Position& mapFromPos = fromCylinder->getTile()->getPosition();
	if (playerPos.z != mapFromPos.z) {
		player->sendCancelMessage(playerPos.z > mapFromPos.z ? RETURNVALUE_FIRSTGOUPSTAIRS
		                                                     : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (!playerPos.isInRange(mapFromPos, 1, 1)) {
		// need to walk to the item first before using it
		std::vector<Direction> listDir;
		if (player->getPathTo(item->getPosition(), listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});

			auto task = createSchedulerTask(
			    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_MOVE_ITEM_INTERVAL)),
			    ([=, this, playerID = player->getID()]() {
				    playerMoveItemByPlayerID(playerID, fromPos, spriteId, fromStackPos, toPos, count);
			    }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	const Tile* toCylinderTile = toCylinder->getTile();
	const Position& mapToPos = toCylinderTile->getPosition();
	if (playerMoveHangableItem(playerPos, mapFromPos, toCylinderTile, mapToPos)) {
		return;
	}

	if (!item->isPickupable() && playerPos.z != mapToPos.z) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	int32_t throwRange = item->getThrowRange();
	if ((playerPos.getDistanceX(mapToPos) > throwRange) || (playerPos.getDistanceY(mapToPos) > throwRange)) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (!canThrowObjectTo(mapFromPos, mapToPos, true, false, throwRange, throwRange)) {
		player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
		return;
	}

	int32_t toIndex = 0;
	if (toPos.x == 0xFFFF) {
		if (toPos.y & 0x40) {
			toIndex = getContainerDropIndex(player, toPos, toCylinder);
		} else {
			toIndex = static_cast<uint8_t>(toPos.y);
		}
	}

	ReturnValue ret =
	    internalMoveItem(fromCylinder, toCylinder, toIndex, item, count, nullptr, 0, player, nullptr, &fromPos, &toPos);
	if (ret != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(ret);
	} else {
		if (auto c = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_EXHAUST_WEAPON,
		            getMoveItemExhaustionDelay(toPos), 0, false, EXHAUST_MOVEITEM)) {
			player->addCondition(std::move(c));
		}
	}
}

ReturnValue Game::internalMoveItem(Cylinder* fromCylinder, Cylinder* toCylinder, int32_t index, Item* item,
                                   uint32_t count, Item** _moveItem, uint32_t flags /*= 0*/,
                                   Creature* actor /* = nullptr*/, Item* tradeItem /* = nullptr*/,
                                   const Position* fromPos /*= nullptr*/, const Position* toPos /*= nullptr*/)
{
	if (!fromCylinder || !toCylinder || !item) {
		return RETURNVALUE_NOTPOSSIBLE;
	}
	const auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		return RETURNVALUE_NOTPOSSIBLE;
	}
	// Removal/equip callbacks may release either cylinder while the rest of
	// this move still needs it. Stack-owned internal cylinders have no anchor.
	auto retainCylinder = [](Cylinder* cylinder) -> std::shared_ptr<Thing> {
		if (Item* owner = cylinder->getItem()) {
			return owner->weak_from_this().lock();
		}
		if (Creature* owner = cylinder->getCreature()) {
			return owner->weak_from_this().lock();
		}
		if (auto tile = dynamic_cast<Tile*>(cylinder)) {
			return tile->weak_from_this().lock();
		}
		return nullptr;
	};
	const auto sourceRef = retainCylinder(fromCylinder);
	const auto originalDestinationRef = retainCylinder(toCylinder);
	const auto actorRef = actor ? actor->weak_from_this().lock() : nullptr;
	std::shared_ptr<Tile> browseFieldTile = getBrowseFieldTile(fromCylinder);
	if (browseFieldTile) {
		fromCylinder = browseFieldTile.get();
	}
	std::shared_ptr<Tile> toBrowseFieldTile = getBrowseFieldTile(toCylinder);
	if (toBrowseFieldTile) {
		toCylinder = toBrowseFieldTile.get();
	}

	Player* actorPlayer = actor ? actor->getPlayer() : nullptr;
	const uint32_t sourceInstanceId = isCarriedByCreature(item->getParent()) ? 0 : item->getInstanceID();
	if (item->getInstanceID() != sourceInstanceId) {
		item->setInstanceID(0);
	}
	if (actorPlayer && !InstanceUtils::isPlayerInSameInstance(actorPlayer, sourceInstanceId)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (actorPlayer && fromPos && toPos) {
		const ReturnValue ret = g_events->eventPlayerOnMoveItem(actorPlayer, item, static_cast<uint16_t>(count),
		                                                        *fromPos, *toPos, fromCylinder, toCylinder);
		if (ret != RETURNVALUE_NOERROR) {
			return ret;
		}
		if (item->isRemoved() || fromCylinder->getThingIndex(item) == -1 || toCylinder->isRemoved()) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		if (!actorPlayer->hasFlag(PlayerFlag_CanEditHouses)) {
			if (Tile* fromTile = fromCylinder->getTile()) {
				if (HouseTile* fromHouseTile = dynamic_cast<HouseTile*>(fromTile)) {
					auto fromHouse = fromHouseTile->getHouse();
					if (fromHouse && !fromHouse->canModifyItems(actorPlayer)) {
						return RETURNVALUE_CANNOTMOVEITEMISPROTECTED;
					}
				}
			}
			if (dynamic_cast<const Tile*>(toCylinder)) {
				if (const Tile *toTile = toCylinder->getTile()) {
					if (const TileItemVector *items = toTile->getItemList()) {
						if (items->size() >= TILE_MAX_ITEMS) {
							return RETURNVALUE_CANNOTADDMOREITEMSONTILE;
						}
					}
				}
			}

			if (Tile* toTile = toCylinder->getTile()) {
				if (HouseTile* toHouseTile = dynamic_cast<HouseTile*>(toTile)) {
					auto toHouse = toHouseTile->getHouse();
					if (toHouse && !toHouse->canModifyItems(actorPlayer)) {
						return RETURNVALUE_CANNOTMOVEITEMISPROTECTED;
					}
				}
			}

		}
	}

	Item* toItem = nullptr;

	Cylinder* subCylinder;
	int floorN = 0;
	uint32_t destinationInstanceId = getDestinationInstanceId(actorPlayer, toCylinder, sourceInstanceId);

	while ((subCylinder = toCylinder->queryDestination(index, *item, &toItem, flags,
	                                                    destinationInstanceId)) != toCylinder) {
		toCylinder = subCylinder;
		flags = hasBitSet(FLAG_MOVEWHOLE, flags) ? FLAG_MOVEWHOLE | FLAG_IGNOREAUTOSTACK : 0;
		destinationInstanceId = getDestinationInstanceId(actorPlayer, toCylinder, sourceInstanceId);

		// to prevent infinite loop
		if (++floorN >= MAP_MAX_LAYERS) {
			break;
		}
	}
	const auto destinationRef = retainCylinder(toCylinder);
	const auto destinationItemRef = getItemSharedRef(toItem);

	if (actorPlayer) {
		const ReturnValue storeInboxLockRet = getStoreInboxLockedItemMoveReturn(item);
		if (storeInboxLockRet != RETURNVALUE_NOERROR) {
			return storeInboxLockRet;
		}

		if (isInsideStoreInbox(toCylinder)) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
	}

	// destination is the same as the source?
	if (item == toItem) {
		return RETURNVALUE_NOERROR; // silently ignore move
	}

	// Check if destination has teleport items (blocked teleport IDs)
	if (actorPlayer && toPos) {
		const Tile* toTile = toCylinder->getTile();
		if (toTile) {
			const auto& blockedIds = ConfigManager::getBlockedTeleportIds();

			// Check ground item for teleport
			const Item* ground = toTile->getGround();
			if (ground) {
				const ItemId groundId = ground->getID();
				if (std::find(blockedIds.begin(), blockedIds.end(), groundId) != blockedIds.end()) {
					actorPlayer->sendCancelMessage(RETURNVALUE_CANNOTTHROWONTELEPORT);
					InstanceUtils::sendMagicEffectToInstance(*toPos, actorPlayer->getInstanceID(), CONST_ME_POFF);
					return RETURNVALUE_CANNOTTHROWONTELEPORT;
				}
			}

			// Check all items on the tile for teleports
			const TileItemVector* items = toTile->getItemList();
			if (items) {
				for (const auto& tileItem : *items) {
					if (tileItem) {
						const ItemId itemId = tileItem->getID();
						if (std::find(blockedIds.begin(), blockedIds.end(), itemId) != blockedIds.end()) {
							actorPlayer->sendCancelMessage(RETURNVALUE_CANNOTTHROWONTELEPORT);
							InstanceUtils::sendMagicEffectToInstance(*toPos, actorPlayer->getInstanceID(), CONST_ME_POFF);
							return RETURNVALUE_CANNOTTHROWONTELEPORT;
						}
					}
				}
			}
		}
	}

	// Check for reward containers
	if (Container* toContainer = dynamic_cast<Container*>(toCylinder)) {
		if (toContainer->isRewardCorpse() || toContainer->getID() == ITEM_REWARD_CONTAINER) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		if (actorPlayer && toContainer->getID() == ITEM_GOLD_POUCH) {
			if (isInsideStoreInbox(toContainer)) {
				return RETURNVALUE_NOTPOSSIBLE;
			}
		}
	}

	if (Container* itemContainer = dynamic_cast<Container*>(item)) {
		if (itemContainer->isRewardCorpse() || item->getID() == ITEM_REWARD_CONTAINER) {
			return RETURNVALUE_NOERROR;
		}
	}

	// check if we can add this item
	const bool moveWhole = hasBitSet(FLAG_MOVEWHOLE, flags);
	ReturnValue ret = toCylinder->queryAdd(index, *item, count, flags, actor);
	if (ret == RETURNVALUE_NEEDEXCHANGE && !moveWhole) {
		// Reward containers are read-only destinations. An equipment swap would
		// otherwise move the currently equipped item back into the reward container.
		if (isInsideRewardContainer(fromCylinder)) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		// check if we can add it to source cylinder
		ret = fromCylinder->queryAdd(fromCylinder->getThingIndex(item), *toItem, toItem->getItemCount(), 0);
		if (ret == RETURNVALUE_NOERROR) {
			if (actorPlayer && fromPos && toPos) {
				const ReturnValue eventRet = g_events->eventPlayerOnMoveItem(
				    actorPlayer, toItem, toItem->getItemCount(), *toPos, *fromPos, toCylinder, fromCylinder);
				if (eventRet != RETURNVALUE_NOERROR) {
					return eventRet;
				}
			}

			// check how much we can move
			uint32_t maxExchangeQueryCount = 0;
			ReturnValue retExchangeMaxCount =
			    fromCylinder->queryMaxCount(INDEX_WHEREEVER, *toItem, toItem->getItemCount(), maxExchangeQueryCount, 0);

			if (retExchangeMaxCount != RETURNVALUE_NOERROR && maxExchangeQueryCount == 0) {
				return retExchangeMaxCount;
			}

			if (toCylinder->queryRemove(*toItem, toItem->getItemCount(), flags, actor) == RETURNVALUE_NOERROR) {
				int32_t oldToItemIndex = toCylinder->getThingIndex(toItem);
				auto toItemRef = getItemSharedRef(toItem); // keep alive during exchange
				if (!toItemRef) {
					return RETURNVALUE_NOTPOSSIBLE;
				}
				toCylinder->removeThing(toItem, toItem->getItemCount());
				fromCylinder->addThing(toItem);

				if (oldToItemIndex != -1) {
					toCylinder->postRemoveNotification(toItem, fromCylinder, oldToItemIndex);
				}

				int32_t newToItemIndex = fromCylinder->getThingIndex(toItem);
				if (newToItemIndex != -1) {
					fromCylinder->postAddNotification(toItem, toCylinder, newToItemIndex);
				}

				ret = toCylinder->queryAdd(index, *item, count, flags, actor);

				if (actorPlayer && fromPos && toPos && !toItem->isRemoved()) {
					g_events->eventPlayerOnItemMoved(actorPlayer, toItem, static_cast<uint16_t>(count), *toPos,
					                                 *fromPos, toCylinder, fromCylinder);
				}

				toItem = nullptr;
			}
		}
	}

	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	// check how much we can move
	uint32_t maxQueryCount = 0;
	ReturnValue retMaxCount = toCylinder->queryMaxCount(index, *item, count, maxQueryCount, flags);
	if (retMaxCount != RETURNVALUE_NOERROR && maxQueryCount == 0) {
		return retMaxCount;
	}

	if (moveWhole && (count != item->getItemCount() || maxQueryCount < count ||
	                  (item->isStackable() && toItem))) {
		return retMaxCount != RETURNVALUE_NOERROR ? retMaxCount : RETURNVALUE_NOTENOUGHROOM;
	}

	uint32_t m;
	if (item->isStackable() && !moveWhole) {
		m = std::min<uint32_t>(count, maxQueryCount);
	} else {
		m = moveWhole ? count : maxQueryCount;
	}

	Item* moveItem = item;

	// check if we can remove this item
	ret = fromCylinder->queryRemove(*item, m, flags, actor);
	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	if (tradeItem) {
		if (toCylinder->getItem() == tradeItem) {
			return RETURNVALUE_NOTENOUGHROOM;
		}

		Cylinder* tmpCylinder = toCylinder->getParent();
		while (tmpCylinder) {
			if (tmpCylinder->getItem() == tradeItem) {
				return RETURNVALUE_NOTENOUGHROOM;
			}

			tmpCylinder = tmpCylinder->getParent();
		}
	}

	// The mailbox must stage the delivery while the original cylinder still
	// owns the parcel, so a rejected delivery leaves the source untouched.
	if (auto* mailbox = dynamic_cast<Mailbox*>(toCylinder)) {
		if (!mailbox->sendItem(item)) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
		if (_moveItem) {
			*_moveItem = item;
		}
		return RETURNVALUE_NOERROR;
	}

	const LootCollection loot(fromCylinder, toCylinder, *item, m);

	// remove the item
	int32_t itemIndex = fromCylinder->getThingIndex(item);
	Item* updateItem = nullptr;
	std::shared_ptr<Item> clonedMoveItem;
	fromCylinder->removeThing(item, m);

	// update item(s)
	if (item->isStackable() && !moveWhole) {
		uint32_t n;

		if (toItem && toItem->getInstanceID() == destinationInstanceId &&
		    item->equalsIgnoringInstance(toItem)) {
			n = std::min<uint32_t>(toItem->getStackSize() - toItem->getItemCount(), m);
			toCylinder->updateThing(toItem, toItem->getID(), toItem->getItemCount() + n);
			updateItem = toItem;
		} else {
			n = 0;
		}

		int32_t newCount = m - n;
		if (newCount > 0) {
			clonedMoveItem = item->clone();
			moveItem = clonedMoveItem.get();
			moveItem->setItemCount(static_cast<uint8_t>(newCount));
		} else {
			moveItem = nullptr;
		}

		if (item->isRemoved()) {
			item->stopDecaying();
			ReleaseItem(item);
		}
	}

	// add item
	if (moveItem /*m - n > 0*/) {
		moveItem->setInstanceID(destinationInstanceId);
		toCylinder->addThing(index, moveItem);
	}
	loot.finish(toCylinder);

	if (!moveWhole && itemIndex != -1) {
		if (moveItem == item) {
			item->setInstanceID(sourceInstanceId);
			fromCylinder->postRemoveNotification(item, toCylinder, itemIndex);
			item->setInstanceID(destinationInstanceId);
		} else {
			fromCylinder->postRemoveNotification(item, toCylinder, itemIndex);
		}
	}

	if (moveItem && !moveWhole) {
		int32_t moveItemIndex = toCylinder->getThingIndex(moveItem);
		if (moveItemIndex != -1) {
			toCylinder->postAddNotification(moveItem, fromCylinder, moveItemIndex);
		}
		moveItem->startDecaying();
	}

	if (updateItem) {
		int32_t updateItemIndex = toCylinder->getThingIndex(updateItem);
		if (updateItemIndex != -1) {
			toCylinder->postAddNotification(updateItem, fromCylinder, updateItemIndex);
		}
		updateItem->startDecaying();
	}

	if (_moveItem) {
		if (moveItem) {
			*_moveItem = moveItem;
		} else {
			*_moveItem = item;
		}
	}

	if (actorPlayer) {
		uint16_t soundId = 2794; // default item movement
		const int32_t slot = item->getSlotPosition();
		const Item* destinationItem = toCylinder->getItem();
		const bool personalContainer = destinationItem && destinationItem->getContainer() && destinationItem->getHoldingPlayer();
		if (personalContainer || item->getContainer()) {
			soundId = 2786;
		} else if (Item::items[item->getID()].type == ITEM_TYPE_VALUABLE) {
			soundId = 2793;
		} else if (item->getWeaponType() == WEAPON_DISTANCE) {
			soundId = 2791;
		} else if (item->getWeaponType() == WEAPON_SWORD || item->getWeaponType() == WEAPON_AXE || item->getWeaponType() == WEAPON_CLUB) {
			soundId = 2790;
		} else if (item->getWeaponType() == WEAPON_SHIELD || item->getWeaponType() == WEAPON_WAND ||
		           item->getWeaponType() == WEAPON_AMMO || Item::items[item->getID()].type == ITEM_TYPE_TOOL) {
			soundId = 2792;
		} else if (slot != static_cast<int32_t>(SLOTP_WHEREEVER)) {
			if (slot & SLOTP_HEAD) soundId = 2796;
			else if (slot & SLOTP_NECKLACE) soundId = 2788;
			else if (slot & SLOTP_ARMOR) soundId = 2789;
			else if (slot & SLOTP_LEGS) soundId = 2795;
			else if (slot & SLOTP_FEET) soundId = 2801;
			else if (slot & SLOTP_RING) soundId = 2798;
		}
		const bool personalDestination = toCylinder->getCreature() || personalContainer;
		if (!personalDestination && toCylinder->getTile()) {
			addSoundEffect(toCylinder->getPosition(), soundId, actorPlayer->getInstanceID(), actorPlayer);
		} else {
			actorPlayer->sendSingleSoundEffect(actorPlayer->getPosition(), soundId, 1);
		}
	}

	// we could not move all, inform the player
	if (item->isStackable() && maxQueryCount < count) {
		return retMaxCount;
	}

	if (actorPlayer && fromPos && toPos) {
		if (updateItem && !updateItem->isRemoved()) {
			g_events->eventPlayerOnItemMoved(actorPlayer, updateItem, static_cast<uint16_t>(count), *fromPos, *toPos,
			                                 fromCylinder, toCylinder);
		} else if (moveItem && !moveItem->isRemoved()) {
			g_events->eventPlayerOnItemMoved(actorPlayer, moveItem, static_cast<uint16_t>(count), *fromPos, *toPos,
			                                 fromCylinder, toCylinder);
		} else if (!item->isRemoved()) {
			g_events->eventPlayerOnItemMoved(actorPlayer, item, static_cast<uint16_t>(count), *fromPos, *toPos,
			                                 fromCylinder, toCylinder);
		}
	}

	return ret;
}

ReturnValue Game::internalAddItem(Cylinder* toCylinder, Item* item, int32_t index /*= INDEX_WHEREEVER*/,
                                  uint32_t flags /* = 0*/, bool test /* = false*/)
{
	uint32_t remainderCount = 0;
	return internalAddItem(toCylinder, item, index, flags, test, remainderCount);
}

ReturnValue Game::internalAddItem(Cylinder* toCylinder, Item* item, int32_t index, uint32_t flags, bool test,
                                  uint32_t& remainderCount)
{
	remainderCount = 0;
	if (toCylinder == nullptr || item == nullptr) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	Cylinder* destCylinder = toCylinder;
	Item* toItem = nullptr;
	const uint32_t destinationInstanceId = getDestinationInstanceId(nullptr, toCylinder, item->getInstanceID());
	toCylinder = toCylinder->queryDestination(index, *item, &toItem, flags, destinationInstanceId);

	// check if we can add this item
	ReturnValue ret = toCylinder->queryAdd(index, *item, item->getItemCount(), flags);
	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	/*
	Check if we can move add the whole amount, we do this by checking against the original cylinder,
	since the queryDestination can return a cylinder that might only hold a part of the full amount.
	*/
	uint32_t maxQueryCount = 0;
	ret = destCylinder->queryMaxCount(INDEX_WHEREEVER, *item, item->getItemCount(), maxQueryCount, flags);

	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	if (test) {
		return RETURNVALUE_NOERROR;
	}

	if (item->isStackable() && item->equals(toItem)) {
		uint32_t m = std::min<uint32_t>(item->getItemCount(), maxQueryCount);
		const uint32_t unmerged = item->getItemCount() > m ? item->getItemCount() - m : 0;
		uint32_t n = std::min<uint32_t>(toItem->getStackSize() - toItem->getItemCount(), m);

		toCylinder->updateThing(toItem, toItem->getID(), toItem->getItemCount() + n);

		int32_t count = m - n;
		std::shared_ptr<Item> clonedRemainderItem;
		if (count > 0) {
			if (item->getItemCount() != count) {
				clonedRemainderItem = item->clone();
				Item* remainderItem = clonedRemainderItem.get();
				remainderItem->setItemCount(static_cast<uint16_t>(count));
				uint32_t subRemainder = 0;
				if (internalAddItem(destCylinder, remainderItem, INDEX_WHEREEVER, flags, false, subRemainder) !=
				    RETURNVALUE_NOERROR) {
					ReleaseItem(remainderItem);
					remainderCount = static_cast<uint32_t>(count) + unmerged;
				} else {
					remainderCount = subRemainder + unmerged;
				}

				// The original stackable item only served as the merge source.
				// Once any remainder is handled, the core must retire it so callers
				// do not leak or keep using a consumed object.
				item->onRemoved();
				ReleaseItem(item);
			} else {
				toCylinder->addThing(index, item);
				remainderCount = unmerged;

				int32_t itemIndex = toCylinder->getThingIndex(item);
				if (itemIndex != -1) {
					toCylinder->postAddNotification(item, nullptr, itemIndex);
				}
			}
		} else {
			// fully merged with toItem, item will be destroyed
			item->onRemoved();
			ReleaseItem(item);
			remainderCount = unmerged;

			int32_t itemIndex = toCylinder->getThingIndex(toItem);
			if (itemIndex != -1) {
				toCylinder->postAddNotification(toItem, nullptr, itemIndex);
			}
		}
	} else {
		toCylinder->addThing(index, item);

		int32_t itemIndex = toCylinder->getThingIndex(item);
		if (itemIndex != -1) {
			toCylinder->postAddNotification(item, nullptr, itemIndex);
		}
	}

	return RETURNVALUE_NOERROR;
}

ReturnValue Game::internalRemoveItem(Item* item, int32_t count /*= -1*/, bool test /*= false*/, uint32_t flags /*= 0*/,
                                     Creature* actor /*= nullptr*/)
{
	extern bool isValidItemPointer(Item*);
	if (!isValidItemPointer(item)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	Cylinder* cylinder = item->getParent();
	if (cylinder == nullptr) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	std::shared_ptr<Tile> cylinderTile = getBrowseFieldTile(cylinder);
	if (cylinderTile) {
		cylinder = cylinderTile.get();
	} else if (auto* tile = dynamic_cast<Tile*>(cylinder)) {
		// Bed transforms and removal notifications can remove the source tile.
		cylinderTile = tile->weak_from_this().lock();
	}

	if (count == -1) {
		count = item->getItemCount();
	}

	// check if we can remove this item
	ReturnValue ret = cylinder->queryRemove(*item, count, flags | FLAG_IGNORENOTMOVEABLE, actor);
	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	if (!hasBitSet(FLAG_IGNORECANREMOVE, flags) && !item->canRemove()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (!test) {
		int32_t index = cylinder->getThingIndex(item);

		auto itemRef = getItemSharedRef(item);
		if (!itemRef) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		// End an occupied bed session while the BedItem is still attached to its
		// tile and House. This preserves sleeper regeneration and lets wakeUp()
		// clear the partner bed and registry exactly once before destruction.
		if (auto bed = item->getBed(); bed && bed->getSleeper() != 0) {
			auto sleeper = getPlayerByGUID(bed->getSleeper());
			if (!bed->wakeUp(sleeper.get())) {
				return RETURNVALUE_NOTPOSSIBLE;
			}
			if (item->isRemoved()) {
				return RETURNVALUE_NOERROR;
			}
			// Appearance callbacks may move/remove the bed or reorder tile items.
			index = cylinder->getThingIndex(item);
			if (index == -1) {
				return RETURNVALUE_NOTPOSSIBLE;
			}
		}

		// remove the item
		cylinder->removeThing(item, count);

		if (item->isRemoved()) {
			item->onRemoved();
			item->stopDecaying();
			ReleaseItem(item);
		}

		if (!hasBitSet(FLAG_MOVEWHOLE, flags)) {
			cylinder->postRemoveNotification(item, nullptr, index);
		}
	}

	return RETURNVALUE_NOERROR;
}

namespace {

struct InventoryItemSnapshot
{
	std::unordered_map<const Item*, uint16_t> counts;
};

InventoryItemSnapshot snapshotPlayerInventoryItems(const Player& player, ItemId itemId)
{
	InventoryItemSnapshot snapshot;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* slotItem = player.getInventoryItem(static_cast<slots_t>(slot));
		if (!slotItem) {
			continue;
		}
		if (slotItem->getID() == itemId) {
			snapshot.counts.emplace(slotItem, slotItem->getItemCount());
		}
		if (Container* container = slotItem->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				const auto& containerItem = *it;
				if (containerItem && containerItem->getID() == itemId) {
					snapshot.counts.emplace(containerItem.get(), containerItem->getItemCount());
				}
			}
		}
	}
	return snapshot;
}

void quarantinePlayerForRollbackFailure(Player* player, std::string_view stage)
{
	if (!player) {
		return;
	}
	const uint32_t guid = player->getGUID();
	if (guid != 0) {
		g_saveManager.quarantinePlayer(guid, stage, false);
	}
	if (!player->isPersistenceQuarantined()) {
		player->disconnectForPersistenceFailure();
	}
}

bool rollbackPlayerInventoryAdditions(Game& game, Player& player, ItemId itemId,
                                      const InventoryItemSnapshot& snapshot)
{
	// Collect shared references first because internalRemoveItem mutates containers.
	std::vector<std::shared_ptr<Item>> matchingItems;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* slotItem = player.getInventoryItem(static_cast<slots_t>(slot));
		if (!slotItem) {
			continue;
		}
		if (slotItem->getID() == itemId) {
			if (auto ref = game.getItemSharedRef(slotItem)) {
				matchingItems.push_back(std::move(ref));
			}
		}
		if (Container* container = slotItem->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				const auto& containerItem = *it;
				if (containerItem && containerItem->getID() == itemId) {
					matchingItems.push_back(containerItem);
				}
			}
		}
	}

	bool allRolledBack = true;
	for (const auto& item : matchingItems) {
		if (!item || item->isRemoved()) {
			continue;
		}
		const auto original = snapshot.counts.find(item.get());
		if (original == snapshot.counts.end()) {
			const ReturnValue ret = game.internalRemoveItem(item.get());
			if (ret != RETURNVALUE_NOERROR) {
				allRolledBack = false;
				LOG_ERROR(fmt::format(
				    "[Game::rollbackPlayerInventoryAdditions] CRITICAL: Failed to remove newly inserted item "
				    "id={} (ret={}) for player={}",
				    item->getID(), static_cast<int>(ret), player.getName()));
			}
			continue;
		}
		if (item->isStackable() && item->getItemCount() > original->second) {
			const uint16_t delta = item->getItemCount() - original->second;
			const ReturnValue ret = game.internalRemoveItem(item.get(), delta);
			if (ret != RETURNVALUE_NOERROR) {
				allRolledBack = false;
				LOG_ERROR(fmt::format(
				    "[Game::rollbackPlayerInventoryAdditions] CRITICAL: Failed to trim stack id={} by {} "
				    "(ret={}) for player={}",
				    item->getID(), delta, static_cast<int>(ret), player.getName()));
			}
		}
	}
	return allRolledBack;
}

ReturnValue internalPlayerAddItemCore(Game& game, Player* player, Item* item, bool dropOnMap, slots_t slot,
                                      bool manageOwnRollback, uint32_t& remainderCount)
{
	remainderCount = 0;
	if (!player || !item) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const ItemId itemId = item->getID();
	const bool stackable = item->isStackable();
	const int32_t querySubType = stackable ? -1 : static_cast<int32_t>(item->getSubType());
	std::shared_ptr<Item> itemSnapshot;
	if (slot == CONST_SLOT_WHEREEVER || !dropOnMap) {
		itemSnapshot = item->clone();
	}

	InventoryItemSnapshot preSnapshot;
	uint32_t beforeCount = 0;
	if (manageOwnRollback && !dropOnMap && stackable) {
		beforeCount = player->getItemTypeCount(itemId, querySubType);
		preSnapshot = snapshotPlayerInventoryItems(*player, itemId);
	}

	ReturnValue ret;
	bool usedManagedRouting = false;
	if (slot == CONST_SLOT_WHEREEVER) {
		const ObjectCategory_t category = getQuickLootObjectCategory(item);
		ret = internalCollectManagedItems(game, player, item, category, false, remainderCount);
		if (ret == RETURNVALUE_NOERROR) {
			usedManagedRouting = true;
		} else {
			remainderCount = 0;
			ret = game.internalAddItem(player, item, static_cast<int32_t>(slot), 0, false, remainderCount);
		}
	} else {
		ret = game.internalAddItem(player, item, static_cast<int32_t>(slot), 0, false, remainderCount);
	}

	if (ret == RETURNVALUE_NOERROR && remainderCount != 0 && usedManagedRouting && slot == CONST_SLOT_WHEREEVER) {
		std::shared_ptr<Item> remainderItem =
		    itemSnapshot ? itemSnapshot->clone() : Item::CreateItem(itemId, static_cast<uint16_t>(remainderCount));
		if (remainderItem) {
			remainderItem->setItemCount(static_cast<uint16_t>(remainderCount));
			uint32_t fallbackRemainder = 0;
			const ReturnValue fallbackRet =
			    game.internalAddItem(player, remainderItem.get(), static_cast<int32_t>(slot), 0, false, fallbackRemainder);
			if (fallbackRet == RETURNVALUE_NOERROR) {
				remainderCount = fallbackRemainder;
			}
		}
	}

	if (remainderCount != 0) {
		if (!dropOnMap) {
			if (manageOwnRollback) {
				const bool rollbackOk = rollbackPlayerInventoryAdditions(game, *player, itemId, preSnapshot);
				const uint32_t afterRollbackCount = player->getItemTypeCount(itemId, querySubType);
				if (!rollbackOk || afterRollbackCount != beforeCount) {
					LOG_CRITICAL(fmt::format(
					    "[Game::internalPlayerAddItem] Incomplete partial-merge rollback for player={} guid={} "
					    "itemId={} count={}->{}; quarantining player",
					    player->getName(), player->getGUID(), itemId, beforeCount, afterRollbackCount));
					quarantinePlayerForRollbackFailure(player, "player-add-item-rollback");
				}
			}
			return RETURNVALUE_NOTENOUGHROOM;
		}

		if (Tile* tile = player->getTile()) {
			std::shared_ptr<Item> remainderItem;
			if (itemSnapshot) {
				remainderItem = itemSnapshot->clone();
				remainderItem->setItemCount(static_cast<uint16_t>(remainderCount));
			} else {
				remainderItem = Item::CreateItem(itemId, static_cast<uint16_t>(remainderCount));
			}
			if (remainderItem) {
				game.internalAddItem(tile, remainderItem.get(), INDEX_WHEREEVER, FLAG_NOLIMIT);
			}
		}
	}

	if (ret != RETURNVALUE_NOERROR && dropOnMap) {
		if (Tile* tile = player->getTile()) {
			ret = game.internalAddItem(tile, item, INDEX_WHEREEVER, FLAG_NOLIMIT);
		}
	}

	return ret;
}

} // namespace

ReturnValue Game::internalPlayerAddItem(Player* player, Item* item, bool dropOnMap /*= true*/,
                                        slots_t slot /*= CONST_SLOT_WHEREEVER*/)
{
	uint32_t remainderCount = 0;
	const ReturnValue ret = internalPlayerAddItemCore(*this, player, item, dropOnMap, slot, true, remainderCount);
	if (ret != RETURNVALUE_NOERROR && !dropOnMap && remainderCount != 0 && player) {
		player->updateInventoryWeight();
		player->sendStats();
	}
	return ret;
}

ReturnValue Game::internalPlayerAddItemsExact(Player* player, ItemId itemId, uint32_t count,
                                              int32_t subType, uint8_t tier, const std::function<bool()>& commit)
{
	if (!player || count == 0 || player->isPersistenceQuarantined()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const ItemType& it = Item::items[itemId];
	if (it.id == 0) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const int32_t effectiveSubType = subType >= 0 ? subType : (it.hasSubType() ? 1 : -1);
	const int32_t querySubType = it.stackable ? -1 : effectiveSubType;
	const uint16_t stackLimit = it.stackable ? std::max<uint16_t>(1, it.stackSize) : 1;

	auto probeItem = Item::CreateItem(
	    itemId, it.stackable ? static_cast<uint16_t>(std::min<uint32_t>(count, stackLimit))
	                         : static_cast<uint16_t>(std::max<int32_t>(1, effectiveSubType)));
	if (!probeItem) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (tier != 0) {
		probeItem->setTier(tier);
		if (probeItem->getTier() != tier) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
	}

	uint32_t maxQueryCount = 0;
	const ReturnValue capacityRet = player->queryMaxCount(INDEX_WHEREEVER, *probeItem, count, maxQueryCount, 0);
	if (capacityRet != RETURNVALUE_NOERROR || maxQueryCount < count) {
		return capacityRet != RETURNVALUE_NOERROR ? capacityRet : RETURNVALUE_NOTENOUGHROOM;
	}

	const uint32_t beforeCount = player->getItemTypeCount(itemId, querySubType);
	const InventoryItemSnapshot preSnapshot = snapshotPlayerInventoryItems(*player, itemId);

	ReturnValue failureRet = RETURNVALUE_NOERROR;
	if (it.stackable) {
		uint32_t remaining = count;
		while (remaining > 0) {
			const uint16_t batch = static_cast<uint16_t>(std::min<uint32_t>(remaining, stackLimit));
			auto itemPtr = Item::CreateItem(itemId, batch);
			if (!itemPtr || itemPtr->getItemCount() != batch) {
				failureRet = RETURNVALUE_NOTPOSSIBLE;
				break;
			}
			if (tier != 0) {
				itemPtr->setTier(tier);
			}
			uint32_t batchRemainder = 0;
			const ReturnValue addRet =
			    internalPlayerAddItemCore(*this, player, itemPtr.get(), false, CONST_SLOT_WHEREEVER, false, batchRemainder);
			if (addRet != RETURNVALUE_NOERROR || batchRemainder != 0) {
				failureRet = addRet != RETURNVALUE_NOERROR ? addRet : RETURNVALUE_NOTENOUGHROOM;
				break;
			}
			remaining -= batch;
		}
	} else {
		for (uint32_t i = 0; i < count; ++i) {
			auto itemPtr = Item::CreateItem(itemId, static_cast<uint16_t>(std::max<int32_t>(1, effectiveSubType)));
			if (!itemPtr) {
				failureRet = RETURNVALUE_NOTPOSSIBLE;
				break;
			}
			if (tier != 0) {
				itemPtr->setTier(tier);
			}
			uint32_t batchRemainder = 0;
			const ReturnValue addRet =
			    internalPlayerAddItemCore(*this, player, itemPtr.get(), false, CONST_SLOT_WHEREEVER, false, batchRemainder);
			if (addRet != RETURNVALUE_NOERROR || batchRemainder != 0) {
				failureRet = addRet != RETURNVALUE_NOERROR ? addRet : RETURNVALUE_NOTENOUGHROOM;
				break;
			}
		}
	}

	const uint32_t afterCount = player->getItemTypeCount(itemId, querySubType);
	bool undo = failureRet != RETURNVALUE_NOERROR || afterCount < beforeCount || (afterCount - beforeCount) != count;
	if (!undo && commit && !commit()) {
		// The caller could not make the addition durable: take it back, nothing else changed.
		failureRet = RETURNVALUE_NOTPOSSIBLE;
		undo = true;
	}
	if (undo) {
		const bool rollbackOk = rollbackPlayerInventoryAdditions(*this, *player, itemId, preSnapshot);
		player->updateInventoryWeight();
		player->sendStats();
		const uint32_t afterRollbackCount = player->getItemTypeCount(itemId, querySubType);
		if (!rollbackOk || afterRollbackCount != beforeCount) {
			LOG_CRITICAL(fmt::format(
			    "[Game::internalPlayerAddItemsExact] Incomplete rollback for player={} guid={} itemId={} "
			    "requested={} count={}->{}; quarantining player",
			    player->getName(), player->getGUID(), itemId, count, beforeCount, afterRollbackCount));
			quarantinePlayerForRollbackFailure(player, "player-add-items-exact-rollback");
		}
		return failureRet != RETURNVALUE_NOERROR ? failureRet : RETURNVALUE_NOTENOUGHROOM;
	}

	return RETURNVALUE_NOERROR;
}

ReturnValue Game::internalPlayerExchangeItemsExact(Player* player, ItemId removeItemId, uint32_t removeCount,
                                                   ItemId addItemId, uint32_t addCount,
                                                   int32_t removeSubType /*= -1*/, int32_t addSubType /*= -1*/)
{
	if (!player || removeCount == 0 || addCount == 0 || player->isPersistenceQuarantined()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const ItemType& removeIt = Item::items[removeItemId];
	const ItemType& addIt = Item::items[addItemId];
	if (removeIt.id == 0 || addIt.id == 0) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const int32_t addEffectiveSubType = addSubType >= 0 ? addSubType : (addIt.hasSubType() ? 1 : -1);
	const int32_t addQuerySubType = addIt.stackable ? -1 : addEffectiveSubType;
	const uint32_t beforeRemoveCount = player->getItemTypeCount(removeItemId, removeSubType);
	const uint32_t beforeAddCount = player->getItemTypeCount(addItemId, addQuerySubType);

	struct RemovalSlice
	{
		bool parentIsPlayer = false;
		std::weak_ptr<Container> parentContainer;
		int32_t index = INDEX_WHEREEVER;
		std::shared_ptr<Item> item;
		std::shared_ptr<Item> backupClone;
		uint16_t takeAmount = 0;
		uint16_t originalCount = 0;
		bool fullRemoval = false;
	};

	std::vector<RemovalSlice> plan;
	uint32_t remainingToTake = removeCount;

	auto collectCandidate = [&](const std::shared_ptr<Item>& candidate) {
		if (remainingToTake == 0 || !candidate || candidate->isRemoved() || candidate->getID() != removeItemId) {
			return;
		}
		if (isItemExcludedByActiveTrade(player, candidate.get())) {
			return;
		}
		const uint32_t available = Item::countByType(candidate.get(), removeSubType);
		if (available == 0) {
			return;
		}
		Cylinder* parent = candidate->getParent();
		if (!parent) {
			return;
		}

		bool parentIsPlayer = (parent == player);
		std::weak_ptr<Container> parentContainer;
		if (!parentIsPlayer) {
			Item* parentItem = parent->getItem();
			Container* container = parentItem ? parentItem->getContainer() : nullptr;
			if (!container || isItemExcludedByActiveTrade(player, container)) {
				return;
			}
			ContainerPtr containerRef = getContainerSharedRef(container);
			if (!containerRef) {
				return;
			}
			parentContainer = containerRef;
		}

		const uint32_t take = std::min<uint32_t>(available, remainingToTake);
		const int32_t removeArg = removeIt.stackable ? static_cast<int32_t>(take) : -1;
		if (internalRemoveItem(candidate.get(), removeArg, true) != RETURNVALUE_NOERROR) {
			return;
		}

		const bool isFull = !removeIt.stackable || take >= candidate->getItemCount();
		std::shared_ptr<Item> backup = candidate->clone();
		if (!backup) {
			return;
		}
		if (removeIt.stackable) {
			backup->setItemCount(static_cast<uint16_t>(take));
		}

		plan.push_back(RemovalSlice{
		    parentIsPlayer,
		    std::move(parentContainer),
		    parent->getThingIndex(candidate.get()),
		    candidate,
		    std::move(backup),
		    static_cast<uint16_t>(take),
		    candidate->getItemCount(),
		    isFull,
		});
		remainingToTake -= take;
	};

	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST && remainingToTake > 0; ++slot) {
		Item* slotItem = player->getInventoryItem(static_cast<slots_t>(slot));
		if (!slotItem || isItemExcludedByActiveTrade(player, slotItem)) {
			continue;
		}
		if (slotItem->getID() == removeItemId) {
			if (auto ref = getItemSharedRef(slotItem)) {
				collectCandidate(ref);
			}
		} else if (Container* container = slotItem->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext() && remainingToTake > 0; it.advance()) {
				collectCandidate(*it);
			}
		}
	}

	if (remainingToTake != 0) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	// Execute removals while keeping exact slices for lossless rollback.
	std::vector<RemovalSlice> executedRemovals;
	executedRemovals.reserve(plan.size());

	auto restoreRemovals = [&]() {
		bool restoredAll = true;
		for (auto it = executedRemovals.rbegin(); it != executedRemovals.rend(); ++it) {
			const RemovalSlice& slice = *it;
			uint32_t pendingRestore = removeIt.stackable ? slice.takeAmount : 1;

			if (!slice.fullRemoval && removeIt.stackable && slice.item && !slice.item->isRemoved() &&
			    slice.item->getParent() != nullptr && slice.item->getTopParent() == player) {
				Cylinder* currentParent = slice.item->getParent();
				currentParent->updateThing(slice.item.get(), slice.item->getID(), slice.originalCount);
				const int32_t itemIndex = currentParent->getThingIndex(slice.item.get());
				if (itemIndex != -1) {
					currentParent->postAddNotification(slice.item.get(), nullptr, itemIndex);
				}
				const uint16_t actualCount = slice.item->getItemCount();
				if (actualCount >= slice.originalCount) {
					pendingRestore = 0;
				} else {
					pendingRestore = slice.originalCount - actualCount;
				}
			}

			if (pendingRestore == 0) {
				continue;
			}

			if (!slice.backupClone) {
				restoredAll = false;
				LOG_CRITICAL(fmt::format(
				    "[Game::internalPlayerExchangeItemsExact] Missing backup clone while restoring id={} "
				    "pending={} for player={} guid={}",
				    removeItemId, pendingRestore, player->getName(), player->getGUID()));
				continue;
			}

			bool triedPlayerAnywhere = false;

			// Attempt 1: restore to original parent (equipment slot or live container).
			Cylinder* originalTarget = nullptr;
			int32_t originalIndex = INDEX_WHEREEVER;
			ContainerPtr heldParentContainer;
			if (slice.parentIsPlayer) {
				originalTarget = player;
				originalIndex = slice.index;
				triedPlayerAnywhere = (originalIndex == INDEX_WHEREEVER);
			} else if (auto container = slice.parentContainer.lock()) {
				if (!container->isRemoved() && container->getTopParent() == player &&
				    !isItemExcludedByActiveTrade(player, container.get())) {
					heldParentContainer = std::move(container);
					originalTarget = heldParentContainer.get();
					originalIndex = INDEX_WHEREEVER;
				}
			}

			if (originalTarget) {
				std::shared_ptr<Item> attemptItem = slice.backupClone->clone();
				if (attemptItem) {
					if (removeIt.stackable) {
						attemptItem->setItemCount(static_cast<uint16_t>(pendingRestore));
					}
					uint32_t remainder = 0;
					const ReturnValue restoreRet =
					    internalAddItem(originalTarget, attemptItem.get(), originalIndex, FLAG_NOLIMIT, false, remainder);
					if (restoreRet == RETURNVALUE_NOERROR) {
						pendingRestore = removeIt.stackable ? remainder : 0;
					}
				}
			}

			// Attempt 2: if anything remains (either failure OR RETURNVALUE_NOERROR with remainder > 0),
			// restore ONLY the remaining pendingRestore units into general player inventory (never floor).
			if (pendingRestore > 0 && !triedPlayerAnywhere) {
				std::shared_ptr<Item> fallbackItem = slice.backupClone->clone();
				if (fallbackItem) {
					if (removeIt.stackable) {
						fallbackItem->setItemCount(static_cast<uint16_t>(pendingRestore));
					}
					uint32_t fallbackRemainder = 0;
					const ReturnValue fallbackRet =
					    internalAddItem(player, fallbackItem.get(), INDEX_WHEREEVER, FLAG_NOLIMIT, false, fallbackRemainder);
					if (fallbackRet == RETURNVALUE_NOERROR) {
						pendingRestore = removeIt.stackable ? fallbackRemainder : 0;
					}
				}
			}

			if (pendingRestore > 0) {
				restoredAll = false;
				LOG_CRITICAL(fmt::format(
				    "[Game::internalPlayerExchangeItemsExact] Failed to restore removed item id={} "
				    "remaining={} (originalTake={}) for player={} guid={}",
				    removeItemId, pendingRestore, slice.takeAmount, player->getName(), player->getGUID()));
			}
		}

		player->updateInventoryWeight();
		player->sendStats();

		const uint32_t afterRemoveCount = player->getItemTypeCount(removeItemId, removeSubType);
		const uint32_t afterAddCount = player->getItemTypeCount(addItemId, addQuerySubType);
		if (!restoredAll || afterRemoveCount != beforeRemoveCount || afterAddCount != beforeAddCount) {
			LOG_CRITICAL(fmt::format(
			    "[Game::internalPlayerExchangeItemsExact] Incomplete exchange rollback for player={} guid={} "
			    "removeId={} ({}->{}) addId={} ({}->{}); quarantining player",
			    player->getName(), player->getGUID(), removeItemId, beforeRemoveCount, afterRemoveCount,
			    addItemId, beforeAddCount, afterAddCount));
			quarantinePlayerForRollbackFailure(player, "player-exchange-items-rollback");
			return false;
		}
		return true;
	};

	for (auto& slice : plan) {
		const int32_t removeArg = removeIt.stackable ? static_cast<int32_t>(slice.takeAmount) : -1;
		const ReturnValue remRet = internalRemoveItem(slice.item.get(), removeArg);
		if (remRet != RETURNVALUE_NOERROR) {
			restoreRemovals();
			return remRet;
		}
		executedRemovals.push_back(std::move(slice));
	}

	const ReturnValue addRet = internalPlayerAddItemsExact(player, addItemId, addCount, addSubType);
	if (addRet != RETURNVALUE_NOERROR) {
		restoreRemovals();
		return addRet;
	}

	return RETURNVALUE_NOERROR;
}

Item* Game::findItemOfType(Cylinder* cylinder, ItemId itemId, bool depthSearch /*= true*/,
                           int32_t subType /*= -1*/) const
{
	if (cylinder == nullptr) {
		return nullptr;
	}

	std::vector<Container*> containers;
	for (size_t i = cylinder->getFirstIndex(), j = cylinder->getLastIndex(); i < j; ++i) {
		Thing* thing = cylinder->getThing(i);
		if (!thing) {
			continue;
		}

		Item* item = thing->getItem();
		if (!item) {
			continue;
		}

		if (item->getID() == itemId && (subType == -1 || subType == item->getSubType())) {
			return item;
		}

		if (depthSearch) {
			Container* container = item->getContainer();
			if (container) {
				containers.push_back(container);
			}
		}
	}

	size_t i = 0;
	while (i < containers.size()) {
		Container* container = containers[i++];
		for (const auto& item : container->getItemList()) {
			if (item->getID() == itemId && (subType == -1 || subType == item->getSubType())) {
				return item.get();
			}

			Container* subContainer = item->getContainer();
			if (subContainer) {
				containers.push_back(subContainer);
			}
		}
	}
	return nullptr;
}

bool Game::removeMoney(Cylinder* cylinder, uint64_t money, uint32_t flags)
{
	return removeMoney(cylinder, money, flags, nullptr, nullptr);
}

bool Game::removeMoney(Cylinder* cylinder, uint64_t money, uint32_t flags, HouseItemMoves* moves,
                      uint64_t* bankChange)
{
	if (cylinder == nullptr) {
		return false;
	}

	if (money == 0) {
		return true;
	}

	std::vector<Container*> containers;

	std::multimap<uint64_t, Item*> moneyMap;
	uint64_t moneyCount = 0;

	for (size_t i = cylinder->getFirstIndex(), j = cylinder->getLastIndex(); i < j; ++i) {
		Thing* thing = cylinder->getThing(i);
		if (!thing) {
			continue;
		}

		Item* item = thing->getItem();
		if (!item) {
			continue;
		}

		Container* container = item->getContainer();
		if (container) {
			containers.push_back(container);
		} else {
			const uint32_t worth = item->getWorth();
			if (worth != 0) {
				moneyCount += worth;
				moneyMap.emplace(worth, item);
			}
		}
	}

	size_t i = 0;
	while (i < containers.size()) {
		Container* container = containers[i++];
		for (const auto& item : container->getItemList()) {
			Container* tmpContainer = item->getContainer();
			if (tmpContainer) {
				containers.push_back(tmpContainer);
			} else {
				const uint32_t worth = item->getWorth();
				if (worth != 0) {
					moneyCount += worth;
					moneyMap.emplace(worth, item.get());
				}
			}
		}
	}

	if (moneyCount < money) {
		return false;
	}

	const auto remove = [&](Item* item, uint32_t count) {
		return (moves ? moves->remove(item, count) : internalRemoveItem(item, count)) == RETURNVALUE_NOERROR;
	};
	for (const auto& moneyEntry : moneyMap) {
		Item* item = moneyEntry.second;
		if (moneyEntry.first < money) {
			if (!remove(item, item->getItemCount())) {
				return false;
			}
			money -= moneyEntry.first;
		} else if (moneyEntry.first > money) {
			const uint32_t worth = moneyEntry.first / item->getItemCount();
			const uint32_t removeCount = std::ceil(money / static_cast<double>(worth));

			const auto change = static_cast<uint64_t>(worth) * removeCount - money;
			if (!remove(item, removeCount)) {
				return false;
			}
			if (bankChange) {
				*bankChange = change;
			} else {
				addMoney(cylinder, change, flags);
			}
			break;
		} else {
			return remove(item, item->getItemCount());
		}
	}
	return true;
}

void Game::addMoney(Cylinder* cylinder, uint64_t money, uint32_t flags /*= 0*/)
{
	if (money == 0) {
		return;
	}

	for (const auto& it : Item::items.currencyItems) {
		const uint64_t worth = it.first;

		uint32_t currencyCoins = money / worth;
		if (currencyCoins == 0) {
			continue;
		}

		money -= currencyCoins * worth;
		while (currencyCoins > 0) {
			const uint16_t count = std::min<uint16_t>(100, static_cast<uint16_t>(currencyCoins));

			auto remaindItem = Item::CreateItem(it.second, count);

			ReturnValue ret = internalAddItem(cylinder, remaindItem.get(), INDEX_WHEREEVER, flags);
			if (ret != RETURNVALUE_NOERROR) {
				internalAddItem(cylinder->getTile(), remaindItem.get(), INDEX_WHEREEVER, FLAG_NOLIMIT);
			}

			currencyCoins -= count;
		}
	}
}

Item* Game::transformItem(Item* item, ItemId newId, int32_t newCount, bool notify)
{
	if (item->getID() == newId && (newCount == -1 || (newCount == item->getSubType() &&
	                                                  newCount != 0))) { // chargeless item placed on map = infinite
		return item;
	}

	Cylinder* cylinder = item->getParent();
	if (cylinder == nullptr) {
		return nullptr;
	}

	std::shared_ptr<Tile> browseFieldTile = getBrowseFieldTile(cylinder);
	if (browseFieldTile) {
		cylinder = browseFieldTile.get();
	}

	int32_t itemIndex = cylinder->getThingIndex(item);
	if (itemIndex == -1) {
		return item;
	}

	if (!item->canTransform()) {
		return item;
	}

	const ItemType& newType = Item::items[newId];
	if (newType.id == 0) {
		return item;
	}

	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		return item;
	}

	const ItemType& curType = Item::items[item->getID()];
	if (curType.alwaysOnTop != newType.alwaysOnTop) {
		// This only occurs when you transform items on tiles from a downItem to a topItem (or vice versa)
		// Remove the old, and add the new
		cylinder->removeThing(item, item->getItemCount());
		if (notify) {
			cylinder->postRemoveNotification(item, cylinder, itemIndex);
		}

		item->setID(newId);
		if (newCount != -1) {
			item->setSubType(static_cast<uint16_t>(newCount));
		}
		cylinder->addThing(item);

		Cylinder* newParent = item->getParent();
		if (newParent == nullptr) {
			item->stopDecaying();
			ReleaseItem(item);
			return nullptr;
		}

		if (notify) {
			newParent->postAddNotification(item, cylinder, newParent->getThingIndex(item));
		}
		if (!item->isRemoved()) {
			// Same Container/itemlist safety as the updateThing branch below.
			if (item->getContainer()) {
				g_game.startDecay(item);
			} else {
				item->startDecaying();
			}
		}
		return item;
	}

	if (curType.type == newType.type) {
		// Both items has the same type so we can safely change id/subtype
		if (newCount == 0 && (item->isStackable() || item->hasAttribute(ITEM_ATTRIBUTE_CHARGES))) {
			if (item->isStackable()) {
				internalRemoveItem(item);
				return nullptr;
			} else {
				int32_t newItemId = newId;
				if (curType.id == newType.id) {
					newItemId = curType.decayTo;
				}

				if (newItemId <= 0) {
					internalRemoveItem(item);
					return nullptr;
				} else if (static_cast<ItemId>(newItemId) != newId) {
					// Replacing the the old item with the new while maintaining the old position
					auto newItem = Item::CreateItem(static_cast<ItemId>(newItemId), 1);
					if (!newItem) {
						return nullptr;
					}

					cylinder->replaceThing(itemIndex, newItem.get());
					cylinder->postAddNotification(newItem.get(), cylinder, itemIndex);

					item->setParent(nullptr);
					cylinder->postRemoveNotification(item, cylinder, itemIndex);
					item->stopDecaying();
					ReleaseItem(item);
					// replaceThing may not accept newItem — guard before startDecaying
					// and release the orphaned allocation if it was not added.
					if (cylinder->getThingIndex(newItem.get()) != -1) {
						if (!newItem->isRemoved()) {
							if (newItem->getContainer()) {
								g_game.startDecay(newItem);
							} else {
								newItem->startDecaying();
							}
						}
						return newItem.get();
					}
					ReleaseItem(newItem.get());
					return nullptr;
				}
				return transformItem(item, static_cast<ItemId>(newItemId));
			}
		} else {
			if (notify) {
				cylinder->postRemoveNotification(item, cylinder, itemIndex);
			}
			ItemId itemId = item->getID();
			int32_t count = item->getSubType();

			if (curType.id != newType.id) {
				if (newType.group != curType.group) {
					item->setDefaultSubtype();
				}

				itemId = newId;
			}

			if (newCount != -1 && newType.hasSubType()) {
				count = newCount;
			}

			cylinder->updateThing(item, itemId, count);
			if (notify) {
				cylinder->postAddNotification(item, cylinder, itemIndex);
			}
			if (!item->isRemoved()) {
				if (item->getContainer()) {
					g_game.startDecay(item);
				} else {
					item->startDecaying();
				}
			}
			return item;
		}
	}

	// Replacing the old item with the new while maintaining the old position
	std::shared_ptr<Item> newItem;
	if (newCount == -1) {
		newItem = Item::CreateItem(newId);
	} else {
		newItem = Item::CreateItem(newId, static_cast<uint16_t>(newCount));
	}

	if (!newItem) {
		return nullptr;
	}

	cylinder->replaceThing(itemIndex, newItem.get());
	if (notify) {
		cylinder->postAddNotification(newItem.get(), cylinder, itemIndex);
	}

	item->setParent(nullptr);
	if (notify) {
		cylinder->postRemoveNotification(item, cylinder, itemIndex);
	}
	item->stopDecaying();
	ReleaseItem(item);

	// replaceThing() may reject newItem (e.g. the cylinder is full or the
	// tile rejects the item type).  When that happens getThingIndex() returns
	// -1, meaning newItem was never adopted by the cylinder and has no owner.
	// Without this guard the allocation leaks — Valgrid loss record 2,117.
	if (cylinder->getThingIndex(newItem.get()) != -1) {
		if (!newItem->isRemoved()) {
			if (newItem->getContainer()) {
				g_game.startDecay(newItem);
			} else {
				newItem->startDecaying();
			}
		}
		return newItem.get();
	}

	// newItem was not accepted — release it to avoid a definite memory leak.
	ReleaseItem(newItem.get());
	return nullptr;
}

void Game::refreshItem(Item* item)
{
	if (!item || item->isRemoved()) {
		return;
	}

	Cylinder* cylinder = item->getParent();
	std::shared_ptr<Tile> browseFieldTile = getBrowseFieldTile(cylinder);
	if (browseFieldTile) {
		cylinder = browseFieldTile.get();
	}

	if (!cylinder || cylinder == VirtualCylinder::virtualCylinder || cylinder->getThingIndex(item) == -1) {
		return;
	}

	// Refreshing notifies the owning player/container or map spectators without
	// writing the subtype back into the item. That preserves removed attributes
	// such as charges while still serializing current Astra item state.
	cylinder->refreshThing(item);
}

ReturnValue Game::internalTeleport(Thing* thing, const Position& newPos, bool pushMove /* = true*/,
                                   uint32_t flags /*= 0*/,
                                   MagicEffectClasses magicEffect /*= CONST_ME_TELEPORT*/)
{
	if (newPos == thing->getPosition()) {
		return RETURNVALUE_NOERROR;
	} else if (thing->isRemoved()) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	Tile* toTile = map.getTile(newPos);
	if (!toTile) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (Creature* creature = thing->getCreature()) {
		ReturnValue ret = toTile->queryAdd(0, *creature, 1, FLAG_NOLIMIT);
		if (ret != RETURNVALUE_NOERROR) {
			return ret;
		}

		if (Player* player = creature->getPlayer()) {
			closeContainersFromOtherInstances(player);
		}

		Position origPos = creature->getPosition();
		uint32_t instanceId = creature->getInstanceID();

		if (magicEffect != CONST_ME_NONE) {
			InstanceUtils::sendMagicEffectToInstance(origPos, instanceId, magicEffect);
		}

		map.moveCreature(*creature, *toTile, !pushMove);

		if (magicEffect != CONST_ME_NONE) {
			InstanceUtils::sendMagicEffectToInstance(newPos, instanceId, magicEffect);
		}

		return RETURNVALUE_NOERROR;
	} else if (Item* item = thing->getItem()) {
		return internalMoveItem(item->getParent(), toTile, INDEX_WHEREEVER, item, item->getItemCount(), nullptr, flags);
	}
	return RETURNVALUE_NOTPOSSIBLE;
}

Item* searchForItem(Container* container, ItemId itemId, bool hasTier = false, uint8_t tier = 0)
{
	if (!container) {
		return nullptr;
	}

	for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
		auto item = *it;
		if (item->getID() == itemId && (!hasTier || item->getTier() == tier)) {
			return item.get();
		}
	}

	return nullptr;
}

slots_t getSlotType(const ItemType& it)
{
	slots_t slot = CONST_SLOT_RIGHT;
	if (it.weaponType != WeaponType_t::WEAPON_SHIELD) {
		int32_t slotPosition = it.slotPosition;

		if (slotPosition & SLOTP_HEAD) {
			slot = CONST_SLOT_HEAD;
		} else if (slotPosition & SLOTP_NECKLACE) {
			slot = CONST_SLOT_NECKLACE;
		} else if (slotPosition & SLOTP_ARMOR) {
			slot = CONST_SLOT_ARMOR;
		} else if (slotPosition & SLOTP_LEGS) {
			slot = CONST_SLOT_LEGS;
		} else if (slotPosition & SLOTP_FEET) {
			slot = CONST_SLOT_FEET;
		} else if (slotPosition & SLOTP_RING) {
			slot = CONST_SLOT_RING;
		} else if (slotPosition & SLOTP_AMMO) {
			slot = CONST_SLOT_AMMO;
		} else if (slotPosition & SLOTP_TWO_HAND || slotPosition & SLOTP_LEFT) {
			slot = CONST_SLOT_LEFT;
		}
	}

	return slot;
}

bool isHotkeyEquippedItem(const Item* slotItem, ItemId itemId, bool hasTier, uint8_t tier)
{
	if (!slotItem || (hasTier && slotItem->getTier() != tier)) {
		return false;
	}

	if (slotItem->getID() == itemId) {
		return true;
	}

	const ItemType& hotkeyType = Item::items[itemId];
	const ItemType& equippedType = Item::items[slotItem->getID()];
	return hotkeyType.transformEquipTo == slotItem->getID() || equippedType.transformDeEquipTo == itemId;
}

ReturnValue validateHotkeyEquip(Player* player, Item* item, slots_t slot)
{
	if (!item) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (!item->isPickupable()) {
		return RETURNVALUE_CANNOTPICKUP;
	}

	if (item->isStoreItem()) {
		return RETURNVALUE_ITEMCANNOTBEMOVEDTHERE;
	}

	return g_moveEvents->onPlayerEquip(player, item, slot, true);
}

// Implementation of player invoked events
void Game::playerEquipItem(uint32_t playerId, ItemId itemId, bool hasTier /*= false*/, uint8_t tier /*= 0*/)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (itemId == 0 || itemId >= Item::items.size()) {
		return;
	}

	const ItemType& it = Item::items[itemId];
	slots_t slot = getSlotType(it);

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		auto task = createSchedulerTask(delay, ([this, playerId, itemId, hasTier, tier]() {
			playerEquipItem(playerId, itemId, hasTier, tier);
		}));
		player->setNextActionTask(std::move(task));
		return;
	}

	if (player->hasCondition(CONDITION_FEARED)) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "You are feared.");
		return;
	}

	Item* backpackItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
	Container* backpack = backpackItem ? backpackItem->getContainer() : nullptr;
	Item* slotItem = player->getInventoryItem(slot);
	Item* equipItem = searchForItem(backpack, itemId, hasTier, tier);

	ReturnValue ret = RETURNVALUE_NOERROR;
	Item* restoreRightItem = nullptr;
	Item* restoreLeftItem = nullptr;
	if (isHotkeyEquippedItem(slotItem, itemId, hasTier, tier)) {
		if (!backpack) {
			player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
			return;
		}
		ret = internalMoveItem(slotItem->getParent(), backpack, INDEX_WHEREEVER, slotItem, slotItem->getItemCount(), nullptr, 0, player);
	} else if (equipItem) {
		Item* rightItem = player->getInventoryItem(CONST_SLOT_RIGHT);
		if (it.weaponType == WEAPON_AMMO) {
			if (rightItem && rightItem->getWeaponType() == WEAPON_QUIVER) {
				ret = internalMoveItem(equipItem->getParent(), rightItem->getContainer(), INDEX_WHEREEVER, equipItem, equipItem->getItemCount(), nullptr, 0, player);
			} else {
				ret = internalMoveItem(equipItem->getParent(), player, CONST_SLOT_AMMO, equipItem, equipItem->getItemCount(), nullptr, 0, player);
			}
		} else {
			Item* leftItem = player->getInventoryItem(CONST_SLOT_LEFT);
			const int32_t slotPosition = equipItem->getSlotPosition();
			const bool equipTwoHandedLeft = (slotPosition & SLOTP_LEFT) && (slotPosition & SLOTP_TWO_HAND);
			if (equipTwoHandedLeft && rightItem && rightItem->getWeaponType() != WEAPON_QUIVER) {
				if (!backpack) {
					player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
					return;
				}
				ret = validateHotkeyEquip(player, equipItem, slot);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}
				ret = internalMoveItem(rightItem->getParent(), backpack, INDEX_WHEREEVER, rightItem, rightItem->getItemCount(), nullptr, 0, player);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}
				restoreRightItem = rightItem;
			}

			if (slot == CONST_SLOT_RIGHT && it.weaponType != WEAPON_QUIVER && leftItem &&
			    (leftItem->getSlotPosition() & SLOTP_TWO_HAND)) {
				if (!backpack) {
					player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
					return;
				}
				ret = validateHotkeyEquip(player, equipItem, slot);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}
				ret = internalMoveItem(leftItem->getParent(), backpack, INDEX_WHEREEVER, leftItem, leftItem->getItemCount(), nullptr, 0, player);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}
				restoreLeftItem = leftItem;
			}

			ret = internalMoveItem(equipItem->getParent(), player, slot, equipItem, equipItem->getItemCount(), nullptr, 0, player);
		}
	} else {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (ret != RETURNVALUE_NOERROR) {
		if (restoreLeftItem && !restoreLeftItem->isRemoved()) {
			internalMoveItem(restoreLeftItem->getParent(), player, CONST_SLOT_LEFT, restoreLeftItem,
			                 restoreLeftItem->getItemCount(), nullptr, 0, player);
		}
		if (restoreRightItem && !restoreRightItem->isRemoved()) {
			internalMoveItem(restoreRightItem->getParent(), player, CONST_SLOT_RIGHT, restoreRightItem,
			                 restoreRightItem->getItemCount(), nullptr, 0, player);
		}
		player->sendCancelMessage(ret);
		return;
	}

	player->setNextAction(OTSYS_TIME() + getMoveItemExhaustionDelay(Position(0xFFFF, slot, 0)));
	player->scheduleAstraPlayerInventorySnapshot();
}

void Game::playerMove(uint32_t playerId, Direction direction)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (player->isMovementBlocked()) {
		player->sendCancelWalk();
		return;
	}

	player->resetIdleTime();
	player->setNextWalkActionTask(nullptr);

	player->startAutoWalk(direction);
}

bool Game::playerBroadcastMessage(Player* player, std::string_view text) const
{
	if (!player->hasFlag(PlayerFlag_CanBroadcast)) {
		return false;
	}

	LOG_INFO(fmt::format("> {} broadcasted: \"{}\".", player->getName(), text));

	for (const auto& onlinePlayer : getPlayers()) {
		onlinePlayer->sendPrivateMessage(player, TALKTYPE_BROADCAST, text);
	}

	return true;
}

void Game::playerCreatePrivateChannel(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !player->isPremium()) {
		return;
	}

	if (ChatChannel* channel = g_chat->createChannel(*player, CHANNEL_PRIVATE)) {
		if (!channel->addUser(g_game.getCreatureSharedRef<Player>(player))) {
			return;
		}

		player->sendCreatePrivateChannel(channel->getId(), channel->getName());
		channel->executeOnJoinEvent(*player);
	}
}

void Game::playerChannelInvite(uint32_t playerId, std::string_view name)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	PrivateChatChannel* channel = g_chat->getPrivateChannel(*player);
	if (!channel) {
		return;
	}

	auto invitePlayerRef = getPlayerByName(name);

	Player* invitePlayer = invitePlayerRef.get();
	if (!invitePlayer) {
		return;
	}

	if (player == invitePlayer) {
		return;
	}

	channel->invitePlayer(*player, *invitePlayer);
}

void Game::playerChannelExclude(uint32_t playerId, std::string_view name)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	PrivateChatChannel* channel = g_chat->getPrivateChannel(*player);
	if (!channel) {
		return;
	}

	auto excludePlayerRef = getPlayerByName(name);

	Player* excludePlayer = excludePlayerRef.get();
	if (!excludePlayer) {
		return;
	}

	if (player == excludePlayer) {
		return;
	}

	channel->excludePlayer(*player, *excludePlayer);
}

void Game::playerRequestChannels(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->sendChannelsDialog();
}

void Game::playerOpenChannel(uint32_t playerId, uint16_t channelId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (channelId == CHANNEL_CAST && player->client->isBroadcasting()) {
		player->client->sendCastChannel();
		return;
	}

	if (ChatChannel* channel = g_chat->addUserToChannel(*player, channelId)) {
		player->sendChannel(channel->getId(), channel->getName());
		channel->executeOnJoinEvent(*player);
	}
}

void Game::playerCloseChannel(uint32_t playerId, uint16_t channelId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	g_chat->removeUserFromChannel(*player, channelId);
}

void Game::playerOpenPrivateChannel(uint32_t playerId, std::string receiver)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (!IOLoginData::formatPlayerName(receiver)) {
		player->sendCancelMessage("A player with this name does not exist.");
		return;
	}

	if (player->getName() == receiver) {
		player->sendCancelMessage("You cannot set up a private message channel with yourself.");
		return;
	}

	player->sendOpenPrivateChannel(receiver);
}

void Game::playerCloseNpcChannel(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition());
	for (const auto& spectator : spectators.npcs()) {
		static_cast<Npc*>(spectator.get())->onPlayerCloseChannel(player);
	}
}

void Game::playerReceivePing(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->receivePing();
}

void Game::playerAutoWalk(uint32_t playerId, const std::vector<Direction>& listDir)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->resetIdleTime();

	if (player->getCondition(CONDITION_CLIPORT, CONDITIONID_DEFAULT)) {
		const Position& playerPos = player->getPosition();
		Position nextPos = Position(playerPos.x, playerPos.y, playerPos.z);
		for (const auto dir : listDir) {
			nextPos = getNextPosition(dir, nextPos);
		}

		nextPos = getClosestFreeTile(player, nextPos, true);
		if (nextPos.x == 0 || nextPos.y == 0) {
			return player->sendCancelWalk();
		}

		internalCreatureTurn(player, getDirectionTo(playerPos, nextPos, false));
		internalTeleport(player, nextPos, true);
		return;
	}

	player->setNextWalkTask(nullptr);
	player->startAutoWalk(listDir);
}

Position Game::getClosestFreeTile(Creature* creature, const Position& nextPos, bool extended /* = false*/)
{
	std::vector<std::pair<int8_t, int8_t>> relList{{0, 0}, {-1, -1}, {-1, 0}, {-1, 1}, {0, -1},
	                                               {0, 1}, {1, -1},  {1, 0},  {1, 1}};

	if (extended) {
		relList.push_back(std::pair<int8_t, int8_t>(-2, 0));
		relList.push_back(std::pair<int8_t, int8_t>(0, -2));
		relList.push_back(std::pair<int8_t, int8_t>(0, 2));
		relList.push_back(std::pair<int8_t, int8_t>(2, 0));
	}

	for (const auto& [x, y] : relList) {
		if (const Tile* tile = map.getTile(nextPos.x + x, nextPos.y + y, nextPos.z)) {
			if (tile->getGround() &&
			    tile->queryAdd(0, *creature, 1, FLAG_IGNOREBLOCKITEM, creature) == RETURNVALUE_NOERROR) {
				return tile->getPosition();
			}
		}
	}

	return Position(0, 0, 0);
}

void Game::playerStopAutoWalk(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->stopWalk();
}

void Game::playerUseItemEx(uint32_t playerId, const Position& fromPos, uint8_t fromStackPos, ItemId fromSpriteId,
                           const Position& toPos, uint8_t toStackPos, ItemId toSpriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	bool isHotkey = (fromPos.x == 0xFFFF && fromPos.y == 0 && fromPos.z == 0);
	if (isHotkey && !getBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		return;
	}

	Thing* thing = internalGetThing(player, fromPos, fromStackPos, fromSpriteId, STACKPOS_USEITEM);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	Item* item = thing->getItem();
	if (!item || !item->isUseable()) {
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	if (!InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (Thing* targetThing = internalGetThing(player, toPos, toStackPos, 0, STACKPOS_USETARGET)) {
		if (Item* targetItem = targetThing->getItem()) {
			if (!InstanceUtils::isPlayerInSameInstance(player, targetItem->getInstanceID())) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}
		} else if (Creature* targetCreature = targetThing->getCreature()) {
			if (!InstanceUtils::isPlayerInSameInstance(player, targetCreature->getInstanceID())) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}
		}
	}

	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		player->resetIdleTime();
		player->setNextActionTask(nullptr);

		auto itemRef = getItemSharedRef(item);
		if (!itemRef) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
		g_actions->useItemEx(player, fromPos, toPos, toStackPos, itemRef, isHotkey);
		player->maintainAttackFlow();
		return;
	}

	Position walkToPos = fromPos;
	ReturnValue ret = g_actions->canUse(player, fromPos);
	if (ret == RETURNVALUE_NOERROR) {
		ret = g_actions->canUse(player, toPos, item);
		if (ret == RETURNVALUE_TOOFARAWAY) {
			walkToPos = toPos;
		}
	}

	if (ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF && toPos.x != 0xFFFF && fromPos.isInRange(player->getPosition(), 1, 1, 0) &&
			    !fromPos.isInRange(toPos, 1, 1, 0)) {
				Item* moveItem = nullptr;

				ret = internalMoveItem(item->getParent(), player, INDEX_WHEREEVER, item, item->getItemCount(),
				                       &moveItem, 0, player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}

				// changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			std::vector<Direction> listDir;
			if (player->getPathTo(walkToPos, listDir, 0, 1, true, true)) {
				g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
					playerAutoWalk(playerID, listDir);
				});

				auto task = createSchedulerTask(
				    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_USE_ITEM_EX_INTERVAL)),
						([this, playerId, itemPos, itemStackPos, fromSpriteId, toPos, toStackPos, toSpriteId]()
						{ playerUseItemEx(playerId, itemPos, itemStackPos, fromSpriteId, toPos, toStackPos, toSpriteId); }));
				player->setNextWalkActionTask(std::move(task));
			} else {
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}
			return;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		uint32_t delay = player->getNextActionTime();
		auto task = createSchedulerTask(
			delay, ([this, playerId, fromPos, fromStackPos, fromSpriteId, toPos, toStackPos, toSpriteId]() {
			playerUseItemEx(playerId, fromPos, fromStackPos, fromSpriteId, toPos, toStackPos, toSpriteId);
		}));
		player->setNextActionTask(std::move(task));
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	g_actions->useItemEx(player, fromPos, toPos, toStackPos, itemRef, isHotkey);
	player->maintainAttackFlow();
}

void Game::playerUseItem(uint32_t playerId, const Position& pos, uint8_t stackPos, uint8_t index, ItemId spriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	bool isHotkey = (pos.x == 0xFFFF && pos.y == 0 && pos.z == 0);
	if (isHotkey && !getBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, spriteId, STACKPOS_USEITEM);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	Item* item = thing->getItem();
	if (!item) {
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	// The root reward containers remain accessible, but nested containers stay
	// closed so they cannot be used to bypass the read-only reward behavior.
	Container* container = item->getContainer();
	const bool isRewardRoot = container && (container->getID() == ITEM_REWARD_CONTAINER ||
	                                        container->getRewardChest() || container->isRewardCorpse());
	if (container && !isRewardRoot && isInsideRewardContainer(item->getParent())) {
		player->sendCancelMessage("Nao e possivel abrir containers que estejam dentro de uma recompensa.");
		return;
	}

	if (player->isAstraClient() && isMonsterPodiumId(item->getID())) {
		if (pos.x == 0xFFFF || !pos.isInRange(player->getPosition(), 1, 1, 0)) {
			player->sendCancelMessage(RETURNVALUE_TOOFARAWAY);
			return;
		}
		player->sendMonsterPodiumWindow(item, pos, spriteId, stackPos);
		return;
	}

	if (item->isUseable()) {
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		player->resetIdleTime();
		player->setNextActionTask(nullptr);

		auto itemRef = getItemSharedRef(item);
		if (!itemRef) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
		g_actions->useItem(player, pos, index, itemRef, isHotkey);
		player->maintainAttackFlow();

		for (const auto& [cid, openCont] : player->getOpenContainers()) {
			auto openContPtr = openCont.container.lock();
			if (openContPtr) {
				player->sendContainer(cid, openContPtr.get(), containerHasParent(openContPtr.get(), player),
				                      openCont.index);
			}
		}

		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			player->sendInventoryItem(static_cast<slots_t>(slot),
			                          player->getInventoryItem(static_cast<slots_t>(slot)));
		}

		return;
	}

	if (!InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	ReturnValue ret = g_actions->canUse(player, pos);
	if (ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			std::vector<Direction> listDir;
			if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
				g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
					playerAutoWalk(playerID, listDir);
				});

				auto task =
				    createSchedulerTask(static_cast<uint32_t>(getInteger(ConfigManager::RANGE_USE_ITEM_INTERVAL)),
				                        ([this, playerId, pos, stackPos, index, spriteId]()
				                        { playerUseItem(playerId, pos, stackPos, index, spriteId); }));
				player->setNextWalkActionTask(std::move(task));
				return;
			}

			ret = RETURNVALUE_THEREISNOWAY;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		uint32_t delay = player->getNextActionTime();
		auto task =
		    createSchedulerTask(delay, ([this, playerId, pos, stackPos, index, spriteId]()
		    { playerUseItem(playerId, pos, stackPos, index, spriteId); }));
		player->setNextActionTask(std::move(task));
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	g_actions->useItem(player, pos, index, itemRef, isHotkey);

	if (!ConfigManager::getBoolean(ConfigManager::QUICK_LOOT_ENABLED) &&
	    !itemRef->isRemoved() && itemRef->getCorpseOwner() != 0) {
		player->lootCorpse(itemRef->getContainer());
	}
	player->maintainAttackFlow();
}

void Game::playerBrowseField(uint32_t playerId, const Position& pos)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	const Position& playerPos = player->getPosition();
	if (playerPos.z != pos.z) {
		player->sendCancelMessage(playerPos.z > pos.z ? RETURNVALUE_FIRSTGOUPSTAIRS : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (!playerPos.isInRange(pos, 1, 1)) {
		std::vector<Direction> listDir;
		if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([this, playerId, listDir = std::move(listDir)]() {
				playerAutoWalk(playerId, listDir);
			});

			auto task = createSchedulerTask(
			    static_cast<uint32_t>(RANGE_BROWSE_FIELD_INTERVAL),
			    ([this, playerId, pos]() { playerBrowseField(playerId, pos); }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	auto tileRef = getTileSharedRef(map.getTile(pos));
	if (!tileRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const uint8_t dummyContainerId = 0x0F - static_cast<uint8_t>((pos.x % 3) * 3 + (pos.y % 3));
	if (Container* openContainer = player->getContainerByID(dummyContainerId)) {
		player->onCloseContainer(openContainer);
		player->closeContainer(dummyContainerId);
		player->sendCloseContainer(dummyContainerId);
		releaseBrowseFieldContainer(openContainer);
	}

	const uint32_t playerInstanceId = player->getInstanceID();
	auto container = getBrowseFieldContainer(tileRef.get(), playerInstanceId);
	if (!container) {
		container = Container::createBrowseField(tileRef, playerInstanceId);
		if (!container) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
		browseFields[BrowseFieldKey{tileRef, playerInstanceId}] = container;
	}

	player->addContainer(dummyContainerId, container.get());
	player->sendContainer(dummyContainerId, container.get(), false, 0);
}

void Game::playerSeekInContainer(uint32_t playerId, uint8_t containerId, uint16_t index)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Container* container = player->getContainerByID(containerId);
	if (!container || container->capacity() == 0) {
		return;
	}

	const bool canSeekContainer = container->hasPagination() || (player->isAstraClient() && container->getRewardChest());
	if (!canSeekContainer) {
		return;
	}

	if ((index % container->capacity()) != 0 || index >= container->size()) {
		return;
	}

	const bool hasParent = containerHasParent(container, player);
	player->setContainerIndex(containerId, index);
	player->sendContainer(containerId, container, hasParent, index);
}

void Game::playerInspectItem(uint32_t playerId, const Position& pos)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !(player->isAstraClient() || player->isFonticakClient())) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, 0, 0, STACKPOS_TOPDOWN_ITEM);
	Item* item = thing ? thing->getItem() : nullptr;
	if (!item) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const bool isInventoryOrContainer = pos.x == 0xFFFF;
	if (!isInventoryOrContainer &&
	    !InstanceUtils::canSeeItemInInstance(player->getInstanceID(), item)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const Position thingPos = thing->getPosition();
	if (!isInventoryOrContainer && !player->canSee(thingPos)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	player->sendItemInspection(itemRef, itemRef->getID(), static_cast<uint8_t>(std::min<uint16_t>(0xFF, itemRef->getItemCount())),
	                           INSPECT_NORMALOBJECT);
}

void Game::playerInspectItem(uint32_t playerId, ItemId itemId, uint8_t itemCount, uint8_t inspectionType)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !(player->isAstraClient() || player->isFonticakClient()) || itemId >= Item::items.size() || Item::items[itemId].id == 0) {
		return;
	}
	player->sendItemInspection(nullptr, itemId, itemCount, inspectionType);
}

void Game::playerSetMonsterPodium(uint32_t playerId, uint32_t raceId, const Position& pos, uint8_t stackPos,
                                  ItemId itemId, uint8_t direction, bool podiumVisible, bool creatureVisible)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !player->isAstraClient() || pos.x == 0xFFFF || direction > DIRECTION_WEST) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, itemId, STACKPOS_TOPDOWN_ITEM);
	Item* item = thing ? thing->getItem() : nullptr;
	if (!item || !isMonsterPodiumId(item->getID()) ||
	    !pos.isInRange(player->getPosition(), 1, 1, 0)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	MonsterType* monsterType = raceId == 0 ? nullptr : g_monsters.getMonsterType(raceId);
	if (raceId != 0 && !monsterType) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	PropWriteStream before;
	itemRef->serializeAttr(before);

	if (raceId != 0) {
		itemRef->setCustomAttribute("PodiumMonsterRaceId", static_cast<int64_t>(raceId));
	} else {
		itemRef->removeCustomAttribute("PodiumMonsterRaceId");
	}

	if (monsterType && creatureVisible) {
		const Outfit_t& outfit = monsterType->info.outfit;
		itemRef->setCustomAttribute("LookType", static_cast<int64_t>(outfit.lookType));
		itemRef->setCustomAttribute("LookTypeEx", static_cast<int64_t>(outfit.lookTypeEx));
		itemRef->setCustomAttribute("LookHead", static_cast<int64_t>(outfit.lookHead));
		itemRef->setCustomAttribute("LookBody", static_cast<int64_t>(outfit.lookBody));
		itemRef->setCustomAttribute("LookLegs", static_cast<int64_t>(outfit.lookLegs));
		itemRef->setCustomAttribute("LookFeet", static_cast<int64_t>(outfit.lookFeet));
		itemRef->setCustomAttribute("LookAddons", static_cast<int64_t>(outfit.lookAddons));
	} else {
		itemRef->removeCustomAttribute("LookType");
		itemRef->removeCustomAttribute("LookTypeEx");
		itemRef->removeCustomAttribute("LookHead");
		itemRef->removeCustomAttribute("LookBody");
		itemRef->removeCustomAttribute("LookLegs");
		itemRef->removeCustomAttribute("LookFeet");
		itemRef->removeCustomAttribute("LookAddons");
	}

	itemRef->setCustomAttribute("PodiumVisible", static_cast<int64_t>(podiumVisible));
	itemRef->setCustomAttribute("MonsterVisible", static_cast<int64_t>(creatureVisible));
	itemRef->setCustomAttribute("LookDirection", static_cast<int64_t>(direction));

	PropWriteStream after;
	itemRef->serializeAttr(after);
	if (before.getStream() != after.getStream() && !closeTradeOfChangedItem(itemRef.get())) {
		return;
	}

	if (Tile* tile = map.getTile(pos)) {
		SpectatorVec spectators;
		map.getSpectators(spectators, pos, true, true);
		for (const auto& spectator : spectators.players()) {
			Player* tmpPlayer = static_cast<Player*>(spectator.get());
			if (InstanceUtils::canSeeItemInInstance(tmpPlayer->getInstanceID(), itemRef.get())) {
				tmpPlayer->sendUpdateTileItem(tile, pos, itemRef.get());
			}
		}
	}
}

void Game::playerQuickLoot(uint32_t playerId, const Position& pos, ItemId itemId, uint8_t stackPos,
                           bool lootAllCorpses)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		auto task = createSchedulerTask(delay, ([this, playerId, pos, itemId, stackPos, lootAllCorpses]() {
			playerQuickLoot(playerId, pos, itemId, stackPos, lootAllCorpses);
		}));
		player->setNextActionTask(std::move(task));
		return;
	}

	if (!player->hasFlag(PlayerFlag_CanThrowFar) && pos.x != 0xFFFF &&
	    !pos.isInRange(player->getPosition(), 1, 1, 0)) {
		std::vector<Direction> listDir;
		if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});

			auto task = createSchedulerTask(
			    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_USE_ITEM_INTERVAL)),
			    ([this, playerId, pos, itemId, stackPos, lootAllCorpses]()
			     { playerQuickLoot(playerId, pos, itemId, stackPos, lootAllCorpses); }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	const uint32_t maxQuickLootCorpses = static_cast<uint32_t>(
	    std::max<int64_t>(1, ConfigManager::getInteger(ConfigManager::QUICK_LOOT_MAX_CORPSES)));
	if (lootAllCorpses && pos.x != 0xFFFF) {
		if (Thing* clickedThing = internalGetThing(player, pos, stackPos, itemId, STACKPOS_USEITEM)) {
			if (Item* clickedItem = clickedThing->getItem()) {
				if (Container* clickedContainer = clickedItem->getContainer();
				    shouldUseContainerInsteadOfQuickLoot(clickedContainer)) {
					playerUseItem(playerId, pos, stackPos, 0, itemId);
					return;
				}
			}
		}

		bool foundCorpse = false;
		ReturnValue firstFailure = RETURNVALUE_NOERROR;
		QuickLootResult aggregate;
		const uint32_t lootedCorpses = collectQuickLootTile(*this, player, pos, maxQuickLootCorpses, foundCorpse,
		                                                    firstFailure, aggregate);
		if (foundCorpse) {
			if (hasQuickLootFeedback(aggregate)) {
				sendQuickLootResultMessage(player, aggregate);
			} else if (lootedCorpses == 0 && firstFailure != RETURNVALUE_NOERROR) {
				player->sendCancelMessage(firstFailure);
			} else if (lootedCorpses > 1) {
				player->sendTextMessage(QUICK_LOOT_MESSAGE_TYPE,
				                        fmt::format("You looted {:d} corpses.", lootedCorpses));
			}
			player->maintainAttackFlow();
			return;
		}
	}

	Thing* thing = internalGetThing(player, pos, stackPos, itemId, STACKPOS_USEITEM);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Item* item = thing->getItem();
	if (!item) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	std::shared_ptr<Item> itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (Container* container = item->getContainer()) {
		if (shouldUseContainerInsteadOfQuickLoot(container) || !isQuickLootCorpseType(container)) {
			playerUseItem(playerId, pos, stackPos, 0, itemId);
			return;
		}

		ContainerPtr containerRef = getContainerSharedRef(container);
		if (!containerRef) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}

		dispatchQuickLootFeedback(player, collectQuickLootContainer(*this, player, containerRef));
		player->maintainAttackFlow();
		return;
	}

	auto* sourceContainer = dynamic_cast<Container*>(item->getParent());
	ContainerPtr sourceContainerRef = getContainerSharedRef(sourceContainer);
	if (!sourceContainerRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	ReturnValue containerRet = getQuickLootContainerReturn(player, sourceContainerRef.get());
	if (containerRet != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(containerRet);
		return;
	}

	if (!shouldQuickLootItem(player, item)) {
		return;
	}

	ObjectCategory_t category = getQuickLootObjectCategory(item);
	ContainerPtr destination = getQuickLootDestinationRef(*this, player, category, true);
	if (!destination) {
		player->sendCancelMessage(RETURNVALUE_CONTAINERNOTENOUGHROOM);
		return;
	}

	ReturnValue ret = moveQuickLootItem(*this, player, itemRef, destination);
	if (ret != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(ret);
	}
	player->maintainAttackFlow();
}

void Game::playerLootNearby(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		auto task = createSchedulerTask(delay, ([this, playerId]() { playerLootNearby(playerId); }));
		player->setNextActionTask(std::move(task));
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	const uint32_t maxQuickLootCorpses = static_cast<uint32_t>(
	    std::max<int64_t>(1, ConfigManager::getInteger(ConfigManager::QUICK_LOOT_MAX_CORPSES)));
	const Position& playerPos = player->getPosition();
	uint32_t lootedCorpses = 0;
	bool foundCorpse = false;
	ReturnValue firstFailure = RETURNVALUE_NOERROR;
	QuickLootResult aggregate;

	for (int32_t x = -1; x <= 1 && lootedCorpses < maxQuickLootCorpses; ++x) {
		for (int32_t y = -1; y <= 1 && lootedCorpses < maxQuickLootCorpses; ++y) {
			Position tilePos(
			    static_cast<uint16_t>(static_cast<int32_t>(playerPos.x) + x),
			    static_cast<uint16_t>(static_cast<int32_t>(playerPos.y) + y),
			    playerPos.z);
			lootedCorpses += collectQuickLootTile(*this, player, tilePos,
			                                      maxQuickLootCorpses - lootedCorpses, foundCorpse, firstFailure,
			                                      aggregate);
		}
	}

	if (!foundCorpse) {
		player->sendCancelMessage("No lootable corpses nearby.");
	} else if (hasQuickLootFeedback(aggregate)) {
		sendQuickLootResultMessage(player, aggregate);
	} else if (lootedCorpses == 0 && firstFailure != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(firstFailure);
	} else if (lootedCorpses > 1) {
		player->sendTextMessage(QUICK_LOOT_MESSAGE_TYPE,
		                        fmt::format("You looted {:d} corpses.", lootedCorpses));
	}
	player->maintainAttackFlow();
}

void Game::playerQuickLootCorpse(uint32_t playerId, Container* container)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !container || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!isQuickLootCorpseType(container)) {
		return;
	}

	ContainerPtr containerRef = getContainerSharedRef(container);
	if (!containerRef) {
		return;
	}

	dispatchQuickLootFeedback(player, collectQuickLootContainer(*this, player, containerRef));
}

void Game::playerSetManagedLootContainer(uint32_t playerId, ObjectCategory_t category, const Position& pos,
                                         ItemId itemId, uint8_t stackPos, bool isLootContainer)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!isValidObjectCategory(category)) {
		player->sendLootContainers();
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, itemId, STACKPOS_USEITEM);
	Item* item = thing ? thing->getItem() : nullptr;
	std::shared_ptr<Item> itemRef = getItemSharedRef(item);
	if (!itemRef || (item->getClientID() != itemId && item->getID() != itemId)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		player->sendLootContainers();
		return;
	}

	Container* container = item->getContainer();
	ContainerPtr containerRef = getContainerSharedRef(container);
	if (!containerRef || !item->isPickupable() || item->getTopParent() != player ||
	    !InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		player->sendLootContainers();
		return;
	}

	if (item->getID() == ITEM_GOLD_POUCH) {
		if (!isLootContainer) {
			player->sendCancelMessage("You can only set the gold pouch as a loot container.");
			player->sendLootContainers();
			return;
		}

		if (category != OBJECTCATEGORY_GOLD) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			player->sendLootContainers();
			return;
		}
	}

	if (!item->hasItemUID()) {
		item->setItemUID(Item::generateItemUID());
	}

	const ItemId containerId = item->getClientID() != 0 ? item->getClientID() : item->getID();
	player->setManagedLootContainer(category, containerId, item->getItemUID(), isLootContainer);
	player->sendLootContainers();
}

void Game::playerClearManagedLootContainer(uint32_t playerId, ObjectCategory_t category, bool isLootContainer)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!isValidObjectCategory(category)) {
		player->sendLootContainers();
		return;
	}

	player->clearManagedLootContainer(category, isLootContainer);
	player->sendLootContainers();
}

void Game::playerOpenManagedLootContainer(uint32_t playerId, ObjectCategory_t category, bool isLootContainer)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	if (!isValidObjectCategory(category)) {
		player->sendLootContainers();
		return;
	}

	ContainerPtr containerRef = player->getManagedLootContainerRef(category, isLootContainer);
	Container* container = containerRef.get();
	if (!container) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		player->sendLootContainers();
		return;
	}

	const int8_t openContainerId = player->getContainerID(container);
	if (openContainerId >= 0) {
		player->sendContainer(static_cast<uint8_t>(openContainerId), container,
		                      containerHasParent(container, player),
		                      player->getContainerIndex(static_cast<uint8_t>(openContainerId)));
		return;
	}

	for (uint8_t cid = 0; cid <= 0x0F; ++cid) {
		if (player->getContainerByID(cid)) {
			continue;
		}

		player->addContainer(cid, container);
		player->sendContainer(cid, container, containerHasParent(container, player), 0);
		return;
	}

	player->sendCancelMessage("You cannot open more containers.");
}

void Game::playerSetQuickLootFallback(uint32_t playerId, bool fallback)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	player->setQuickLootFallbackToMainContainer(fallback);
	player->sendLootContainers();
}

void Game::playerQuickLootBlackWhitelist(uint32_t playerId, QuickLootFilter_t filter, std::vector<ItemId> itemIds)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player || !getBoolean(ConfigManager::QUICK_LOOT_ENABLED)) {
		return;
	}

	player->setQuickLootBlackWhitelist(filter, itemIds);
}

void Game::playerUseWithCreature(uint32_t playerId, const Position& fromPos, uint8_t fromStackPos, uint32_t creatureId,
                                 ItemId spriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (!creature) {
		return;
	}
	
	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		if (Thing* thing = internalGetThing(player, fromPos, fromStackPos, spriteId, STACKPOS_USEITEM)) {
			Item* item = thing->getItem();
			if (!item || !item->isUseable()) {
				player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
				return;
			}

			Cylinder* creatureParent = creature->getParent();
			if (!creatureParent) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}

			player->resetIdleTime();
			player->setNextActionTask(nullptr);
			bool isHotkey = (fromPos.x == 0xFFFF && fromPos.y == 0 && fromPos.z == 0);
			auto itemRef = getItemSharedRef(item);
			if (!itemRef) {
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}
			g_actions->useItemEx(player, fromPos, creature->getPosition(),
			                     static_cast<uint8_t>(creatureParent->getThingIndex(creature)),
			                     itemRef, isHotkey, creature);
			player->maintainAttackFlow();
		} else {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		}
		return;
	}

	if (!InstanceUtils::canInteract(player, creature)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!creature->getPosition().isInRange(player->getPosition(), Map::maxClientViewportX - 1,
	                                       Map::maxClientViewportY - 1, 0)) {
		return;
	}

	bool isHotkey = (fromPos.x == 0xFFFF && fromPos.y == 0 && fromPos.z == 0);
	if (!getBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		if (creature->isPlayer() || isHotkey) {
			player->sendCancelMessage(RETURNVALUE_DIRECTPLAYERSHOOT);
			return;
		}
	}

	Thing* thing = internalGetThing(player, fromPos, fromStackPos, spriteId, STACKPOS_USEITEM);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Item* item = thing->getItem();
	if (!item || !item->isUseable()) {
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	if (!InstanceUtils::isPlayerInSameInstance(player, item->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Position toPos = creature->getPosition();
	Position walkToPos = fromPos;
	ReturnValue ret = g_actions->canUse(player, fromPos);
	if (ret == RETURNVALUE_NOERROR) {
		ret = g_actions->canUse(player, toPos, item);
		if (ret == RETURNVALUE_TOOFARAWAY) {
			walkToPos = toPos;
		}
	}

	if (ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF && fromPos.isInRange(player->getPosition(), 1, 1, 0) &&
			    !fromPos.isInRange(toPos, 1, 1, 0)) {
				Item* moveItem = nullptr;
				ret = internalMoveItem(item->getParent(), player, INDEX_WHEREEVER, item, item->getItemCount(),
				                       &moveItem, 0, player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}

				// changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			std::vector<Direction> listDir;
			if (player->getPathTo(walkToPos, listDir, 0, 1, true, true)) {
				g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
					playerAutoWalk(playerID, listDir);
				});

				auto task = createSchedulerTask(
				    static_cast<uint32_t>(getInteger(ConfigManager::RANGE_USE_WITH_CREATURE_INTERVAL)),
				    ([this, playerId, itemPos, itemStackPos, creatureId, spriteId]()
				    { playerUseWithCreature(playerId, itemPos, itemStackPos, creatureId, spriteId); }));
				player->setNextWalkActionTask(std::move(task));
			} else {
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}
			return;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		uint32_t delay = player->getNextActionTime();
		auto task = createSchedulerTask(
		    delay, ([this, playerId, fromPos, fromStackPos, creatureId, spriteId]()
			{ playerUseWithCreature(playerId, fromPos, fromStackPos, creatureId, spriteId); }));
		player->setNextActionTask(std::move(task));
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	g_actions->useItemEx(player, fromPos, creature->getPosition(),
	                     static_cast<uint8_t>(creature->getParent()->getThingIndex(creature)),
	                     itemRef, isHotkey, creature);
	player->maintainAttackFlow();
}

void Game::playerCloseContainer(uint32_t playerId, uint8_t cid)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Container* container = player->getContainerByID(cid);
	player->closeContainer(cid);
	player->sendCloseContainer(cid);
	releaseBrowseFieldContainer(container);
}

void Game::playerMoveUpContainer(uint32_t playerId, uint8_t cid)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Container* container = player->getContainerByID(cid);
	if (!container) {
		return;
	}

	Container* parentContainer = dynamic_cast<Container*>(container->getRealParent());
	if (!parentContainer) {
		return;
	}

	if (!InstanceUtils::isPlayerInSameInstance(player, parentContainer->getInstanceID())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	int8_t test_cid = player->getContainerID(parentContainer);
	if (test_cid != -1) {
		player->closeContainer(test_cid);
		player->sendCloseContainer(test_cid);
		return;
	}

	bool hasParent = containerHasParent(parentContainer, player);
	player->addContainer(cid, parentContainer);
	player->sendContainer(cid, parentContainer, hasParent, player->getContainerIndex(cid));
}

void Game::playerUpdateContainer(uint32_t playerId, uint8_t cid)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Container* container = player->getContainerByID(cid);
	if (!container) {
		return;
	}

	bool hasParent = containerHasParent(container, player);
	player->sendContainer(cid, container, hasParent, player->getContainerIndex(cid));
}

void Game::playerRotateItem(uint32_t playerId, const Position& pos, uint8_t stackPos, const ItemId spriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, 0, STACKPOS_TOPDOWN_ITEM);
	if (!thing) {
		return;
	}

	Item* item = thing->getItem();
	if (!item || item->getClientID() != spriteId || !item->isRotatable() ||
	    item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (player->hasFlag(PlayerFlag_CanThrowFar)) {
		g_events->eventPlayerOnRotateItem(player, item);
		return;
	}

	if (pos.x != 0xFFFF && !pos.isInRange(player->getPosition(), 1, 1, 0)) {
		std::vector<Direction> listDir;
		if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});

			auto task =
			    createSchedulerTask(static_cast<uint32_t>(getInteger(ConfigManager::RANGE_ROTATE_ITEM_INTERVAL)),
			                        ([this, playerId, pos, stackPos, spriteId]()
			                        { playerRotateItem(playerId, pos, stackPos, spriteId); }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	g_events->eventPlayerOnRotateItem(player, item);
}

void Game::playerWrapableItem(uint32_t playerId, const Position& pos, uint8_t stackPos, const ItemId spriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, spriteId, STACKPOS_USEITEM);
	if (!thing) {
		return;
	}

	Item* item = thing->getItem();
	if (!item || item->getClientID() != spriteId || item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID) ||
	    (item->isLoadedFromMap() && item->getBed())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Tile* tile = item->getTile();
	HouseTile* houseTile = tile ? tile->getHouseTile() : nullptr;
	auto house = houseTile ? houseTile->getHouse() : nullptr;
	if (!house) {
		player->sendCancelMessage("You may construct this only inside a house.");
		return;
	}

	if (!house->isInvited(player)) {
		player->sendCancelMessage("You cannot modify items in another person's house.");
		return;
	}

	if (!house->canModifyItems(player)) {
		player->sendCancelMessage("You cannot modify items in this protected house.");
		return;
	}

	if (pos.x != 0xFFFF && !pos.isInRange(player->getPosition(), 1, 1, 0)) {
		std::vector<Direction> listDir;
		if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});

			auto task =
			    createSchedulerTask(static_cast<uint32_t>(getInteger(ConfigManager::RANGE_ROTATE_ITEM_INTERVAL)),
			                        ([this, playerId, pos, stackPos, spriteId]()
			                        { playerWrapableItem(playerId, pos, stackPos, spriteId); }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	if (Container* container = item->getContainer(); container && !container->empty()) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const ItemId previousId = item->getID();
	if (item->getCustomAttribute("__auto_carpet_source")) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}
	ItemId targetId = getWrapTargetId(item);
	if (targetId == 0 && previousId != ITEM_DECORATION_KIT) {
		targetId = Item::items[previousId].wrapableTo;
	}

	if (targetId == 0 || Item::items[targetId].id == 0) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Item* newItem = transformItem(item, targetId);
	if (!newItem) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	newItem->setIntAttr(ITEM_ATTRIBUTE_WRAPID, previousId);
	if (previousId == ITEM_DECORATION_KIT) {
		newItem->removeCustomAttribute("unWrapId");
		newItem->removeAttribute(ITEM_ATTRIBUTE_DESCRIPTION);
	}

	addMagicEffect(pos, CONST_ME_POFF, player->getInstanceID());
}

void Game::playerWriteItem(uint32_t playerId, uint32_t windowTextId, std::string_view text)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (windowTextId == std::numeric_limits<uint32_t>().max()) {
		player->parseAutoLootWindow(std::string(text));
		return;
	}

	uint16_t maxTextLength = 0;
	uint32_t internalWindowTextId = 0;

	Item* writeItem = player->getWriteItem(internalWindowTextId, maxTextLength);
	if (text.length() > maxTextLength || windowTextId != internalWindowTextId) {
		return;
	}

	if (!writeItem || writeItem->isRemoved()) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Cylinder* topParent = writeItem->getTopParent();

	Player* owner = dynamic_cast<Player*>(topParent);
	if (owner && owner != player) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!writeItem->getPosition().isInRange(player->getPosition(), 1, 1, 0)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	for (auto creatureEvent : player->getCreatureEvents(CREATURE_EVENT_TEXTEDIT)) {
		if (!creatureEvent->executeTextEdit(player, writeItem, text, windowTextId)) {
			player->setWriteItem(nullptr);
			return;
		}
	}

	// An empty text also removes the writer and the date.
	const bool changesText = writeItem->getText() != text ||
	                         (text.empty() && (writeItem->hasAttribute(ITEM_ATTRIBUTE_WRITER) ||
	                                           writeItem->hasAttribute(ITEM_ATTRIBUTE_DATE)));
	if (changesText && !closeTradeOfChangedItem(writeItem)) {
		player->setWriteItem(nullptr);
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!text.empty()) {
		if (writeItem->getText() != text) {
			writeItem->setText(text);
			writeItem->setWriter(player->getName());
			writeItem->setDate(time(nullptr));
		}
	} else {
		writeItem->resetText();
		writeItem->resetWriter();
		writeItem->resetDate();
	}

	ItemId newId = Item::items[writeItem->getID()].writeOnceItemId;
	if (newId != 0) {
		transformItem(writeItem, newId);
	}

	player->setWriteItem(nullptr);
}

void Game::playerUpdateHouseWindow(uint32_t playerId, uint8_t listId, uint32_t windowTextId, std::string_view text)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (windowTextId == std::numeric_limits<uint32_t>().max()) {
		player->parseAutoLootWindow(std::string(text));
		return;
	}

	uint32_t internalWindowTextId;
	uint32_t internalListId;

	House* house = player->getEditHouse(internalWindowTextId, internalListId);
	if (house && house->canEditAccessList(internalListId, player) && internalWindowTextId == windowTextId &&
	    listId == 0) {
		house->setAccessList(internalListId, text);
	}

	player->setEditHouse(nullptr);
}

void Game::playerRequestTrade(uint32_t playerId, const Position& pos, uint8_t stackPos, uint32_t tradePlayerId,
                              ItemId spriteId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto tradePartnerRef = getPlayerByID(tradePlayerId);

	Player* tradePartner = tradePartnerRef.get();
	if (!tradePartner || tradePartner == player) {
		player->sendCancelMessage("Select a player to trade with.");
		return;
	}

	if (areDifferentNonZeroInstances(player, tradePartner)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!tradePartner->getPosition().isInRange(player->getPosition(), 2, 2, 0)) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (!canThrowObjectTo(tradePartner->getPosition(), player->getPosition(), true, true)) {
		player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
		return;
	}

	Thing* tradeThing = internalGetThing(player, pos, stackPos, 0, STACKPOS_TOPDOWN_ITEM);
	if (!tradeThing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Item* tradeItem = tradeThing->getItem();
	if (tradeItem->getClientID() != spriteId || !tradeItem->isPickupable() ||
	    tradeItem->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (getBoolean(ConfigManager::ONLY_INVITED_CAN_MOVE_HOUSE_ITEMS)) {
		if (const auto tile = tradeItem->getTile()) {
			if (const auto houseTile = tile->getHouseTile()) {
				auto house = houseTile->getHouse();
				if (!tradeItem->getTopParent()->getCreature() && (!house || !house->isInvited(player))) {
					player->sendCancelMessage(RETURNVALUE_PLAYERISNOTINVITED);
					return;
				}
			}
		}
	}

	const Position& playerPosition = player->getPosition();
	const Position& tradeItemPosition = tradeItem->getPosition();
	if (playerPosition.z != tradeItemPosition.z) {
		player->sendCancelMessage(playerPosition.z > tradeItemPosition.z ? RETURNVALUE_FIRSTGOUPSTAIRS
		                                                                 : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (!tradeItemPosition.isInRange(playerPosition, 1, 1)) {
		std::vector<Direction> listDir;
		if (player->getPathTo(pos, listDir, 0, 1, true, true)) {
			g_dispatcher.addTask([=, this, playerID = player->getID(), listDir = std::move(listDir)]() {
				playerAutoWalk(playerID, listDir);
			});

			auto task = createSchedulerTask(RANGE_REQUEST_TRADE_INTERVAL,
				([this, playerId, pos, stackPos, tradePlayerId, spriteId]()
				{ playerRequestTrade(playerId, pos, stackPos, tradePlayerId, spriteId); }));
			player->setNextWalkActionTask(std::move(task));
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	cleanupExpiredTradeItems();

	Container* tradeItemContainer = tradeItem->getContainer();
	if (tradeItemContainer) {
		for (const auto& [weakItem, _] : tradeItems) {
			auto itemRef = weakItem.lock();
			if (!itemRef) {
				continue;
			}

			Item* item = itemRef.get();
			if (tradeItem == item) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			if (tradeItemContainer->isHoldingItem(item)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			Container* container = item->getContainer();
			if (container && container->isHoldingItem(tradeItem)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}
		}
	} else {
		for (const auto& [weakItem, _] : tradeItems) {
			auto itemRef = weakItem.lock();
			if (!itemRef) {
				continue;
			}

			Item* item = itemRef.get();
			if (tradeItem == item) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			Container* container = item->getContainer();
			if (container && container->isHoldingItem(tradeItem)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}
		}
	}

	Container* tradeContainer = tradeItem->getContainer();
	if (tradeContainer && tradeContainer->getItemHoldingCount() + 1 > 100) {
		player->sendCancelMessage("You can only trade up to 100 objects at once.");
		return;
	}

	if (!g_events->eventPlayerOnTradeRequest(player, tradePartner, tradeItem)) {
		return;
	}

	internalStartTrade(player, tradePartner, tradeItem);
}

bool Game::internalStartTrade(Player* player, Player* tradePartner, Item* tradeItem)
{
	cleanupExpiredTradeItems();

	if (player->tradeState != TRADE_NONE &&
	    !(player->tradeState == TRADE_ACKNOWLEDGE && player->getTradePartner().get() == tradePartner)) {
		player->sendCancelMessage(RETURNVALUE_YOUAREALREADYTRADING);
		return false;
	} else if (tradePartner->tradeState != TRADE_NONE && tradePartner->getTradePartner().get() != player) {
		player->sendCancelMessage(RETURNVALUE_THISPLAYERISALREADYTRADING);
		return false;
	}

	auto tradeItemRef = getItemSharedRef(tradeItem);
	if (!tradeItemRef) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return false;
	}
	player->tradeItem = tradeItemRef;
	player->setTradePartner(std::static_pointer_cast<Player>(getCreatureSharedRef(tradePartner)));
	player->tradeState = TRADE_INITIATED;
	tradeItems[tradeItem->weak_from_this()] = player->getID();

	player->sendTradeItemRequest(player->getName(), tradeItem, true);

	if (tradePartner->tradeState == TRADE_NONE) {
		tradePartner->sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                              fmt::format("{:s} wants to trade with you.", player->getName()));
		tradePartner->tradeState = TRADE_ACKNOWLEDGE;
		tradePartner->setTradePartner(std::static_pointer_cast<Player>(getCreatureSharedRef(player)));
	} else {
		auto counterOfferItemRef = tradePartner->getTradeItemRef();
		Item* counterOfferItem = counterOfferItemRef.get();
		player->sendTradeItemRequest(tradePartner->getName(), counterOfferItem, false);
		tradePartner->sendTradeItemRequest(player->getName(), tradeItem, false);
	}

	return true;
}

void Game::playerAcceptTrade(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (!(player->getTradeState() == TRADE_ACKNOWLEDGE || player->getTradeState() == TRADE_INITIATED)) {
		return;
	}

	auto tradePartnerLock = player->getTradePartner();
	if (!tradePartnerLock) {
		return;
	}
	Player* tradePartner = tradePartnerLock.get();

	if (areDifferentNonZeroInstances(player, tradePartner)) {
		internalCloseTrade(player, false);
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		tradePartner->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	player->setTradeState(TRADE_ACCEPT);

	if (tradePartner->getTradeState() == TRADE_ACCEPT) {
		if (!canThrowObjectTo(tradePartner->getPosition(), player->getPosition(), true, true)) {
			internalCloseTrade(player, false);
			player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
			tradePartner->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
			return;
		}

		auto playerTradeItemRef = player->getTradeItemRef();
		auto partnerTradeItemRef = tradePartner->getTradeItemRef();
		Item* playerTradeItem = playerTradeItemRef.get();
		Item* partnerTradeItem = partnerTradeItemRef.get();
		if (!playerTradeItem || !partnerTradeItem) {
			internalCloseTrade(player, false);
			return;
		}

		const bool accepted = g_events->eventPlayerOnTradeAccept(player, tradePartner, playerTradeItem, partnerTradeItem);

		// The script may have closed this trade, for example by moving or removing an offered item.
		if (player->getTradeState() != TRADE_ACCEPT || tradePartner->getTradeState() != TRADE_ACCEPT ||
		    player->getTradePartner() != tradePartnerLock || tradePartner->getTradePartner() != playerRef ||
		    player->getTradeItemRef() != playerTradeItemRef ||
		    tradePartner->getTradeItemRef() != partnerTradeItemRef) {
			return;
		}

		if (!accepted) {
			internalCloseTrade(player, false);
			return;
		}

		player->setTradeState(TRADE_TRANSFER);
		tradePartner->setTradeState(TRADE_TRANSFER);

		eraseTradeItem(playerTradeItem);
		eraseTradeItem(partnerTradeItem);

		bool isSuccess = false;
		bool persistenceUnconfirmed = false;

		ReturnValue tradePartnerRet = RETURNVALUE_NOERROR;
		ReturnValue playerRet = RETURNVALUE_NOERROR;

		// if player is trying to trade its own backpack
		if (tradePartner->getInventoryItem(CONST_SLOT_BACKPACK) == partnerTradeItem) {
			tradePartnerRet = (tradePartner->getInventoryItem(getSlotType(Item::items[playerTradeItem->getID()]))
			                       ? RETURNVALUE_NOTENOUGHROOM
			                       : RETURNVALUE_NOERROR);
		}

		if (player->getInventoryItem(CONST_SLOT_BACKPACK) == playerTradeItem) {
			playerRet = (player->getInventoryItem(getSlotType(Item::items[partnerTradeItem->getID()]))
			                 ? RETURNVALUE_NOTENOUGHROOM
			                 : RETURNVALUE_NOERROR);
		}

		// both players try to trade equipped backpacks
		if (player->getInventoryItem(CONST_SLOT_BACKPACK) == playerTradeItem &&
		    tradePartner->getInventoryItem(CONST_SLOT_BACKPACK) == partnerTradeItem) {
			playerRet = RETURNVALUE_NOTENOUGHROOM;
		}

		if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
			auto* playerDeed = dynamic_cast<HouseTransferItem*>(playerTradeItem);
			auto* partnerDeed = dynamic_cast<HouseTransferItem*>(partnerTradeItem);
			constexpr uint32_t tradeFlags = FLAG_IGNOREAUTOSTACK;
			if (!playerDeed) {
				tradePartnerRet = internalAddItem(tradePartner, playerTradeItem, INDEX_WHEREEVER, tradeFlags, true);
			}
			if (!partnerDeed) {
				playerRet = internalAddItem(player, partnerTradeItem, INDEX_WHEREEVER, tradeFlags, true);
			}
			if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
				playerRet = internalRemoveItem(playerTradeItem, playerTradeItem->getItemCount(), true);
				tradePartnerRet = internalRemoveItem(partnerTradeItem, partnerTradeItem->getItemCount(), true);
			}
			if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
				HouseItemMoves moves;
				if (!playerDeed) {
					tradePartnerRet = moves.move(playerTradeItem, tradePartner, tradeFlags, partnerTradeItem);
				}
				if (tradePartnerRet == RETURNVALUE_NOERROR && !partnerDeed) {
					playerRet = moves.move(partnerTradeItem, player, tradeFlags);
				}
				if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
					if ((!playerDeed && !partnerDeed) ||
					    HouseTransferItem::executeTrade(playerDeed, partnerDeed, player, tradePartner, moves)) {
						moves.commit();
						playerTradeItem->onTradeEvent(ON_TRADE_TRANSFER, tradePartner);
						partnerTradeItem->onTradeEvent(ON_TRADE_TRANSFER, player);
						isSuccess = true;
					} else {
						persistenceUnconfirmed = player->isPersistenceQuarantined() ||
						                         tradePartner->isPersistenceQuarantined();
						tradePartnerRet = playerRet = RETURNVALUE_NOTPOSSIBLE;
					}
				}
			}
		}

		if (persistenceUnconfirmed) {
			constexpr auto message = "The house trade could not be confirmed. Contact an administrator.";
			player->sendTextMessage(MESSAGE_EVENT_ADVANCE, message);
			tradePartner->sendTextMessage(MESSAGE_EVENT_ADVANCE, message);
			if (auto* deed = dynamic_cast<HouseTransferItem*>(playerTradeItem)) {
				deed->onTradeEvent(ON_TRADE_CANCEL, player);
			}
			if (auto* deed = dynamic_cast<HouseTransferItem*>(partnerTradeItem)) {
				deed->onTradeEvent(ON_TRADE_CANCEL, tradePartner);
			}
		} else if (!isSuccess) {
			std::string errorDescription;

			if (partnerTradeItem) {
				errorDescription = getTradeErrorDescription(tradePartnerRet, playerTradeItem);
				tradePartner->sendTextMessage(MESSAGE_EVENT_ADVANCE, errorDescription);
				partnerTradeItem->onTradeEvent(ON_TRADE_CANCEL, tradePartner);
			}

			if (playerTradeItem) {
				errorDescription = getTradeErrorDescription(playerRet, partnerTradeItem);
				player->sendTextMessage(MESSAGE_EVENT_ADVANCE, errorDescription);
				playerTradeItem->onTradeEvent(ON_TRADE_CANCEL, player);
			}
		}

		if (!persistenceUnconfirmed) {
			g_events->eventPlayerOnTradeCompleted(player, tradePartner, playerTradeItem, partnerTradeItem, isSuccess);
		}

		player->setTradeState(TRADE_NONE);
		player->tradeItem.reset();
		player->setTradePartner(nullptr);
		player->sendTradeClose();

		tradePartner->setTradeState(TRADE_NONE);
		tradePartner->tradeItem.reset();
		tradePartner->setTradePartner(nullptr);
		tradePartner->sendTradeClose();
	}
}

std::string Game::getTradeErrorDescription(ReturnValue ret, Item* item)
{
	if (item) {
		if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
			return fmt::format("You do not have enough capacity to carry {:s}.\n {:s}",
			                   item->isStackable() && item->getItemCount() > 1 ? "these objects" : "this object",
			                   item->getWeightDescription());
		} else if (ret == RETURNVALUE_NOTENOUGHROOM || ret == RETURNVALUE_CONTAINERNOTENOUGHROOM) {
			return fmt::format("You do not have enough room to carry {:s}.",
			                   item->isStackable() && item->getItemCount() > 1 ? "these objects" : "this object");
		}
	}
	return "Trade could not be completed.";
}

void Game::playerLookInTrade(uint32_t playerId, bool lookAtCounterOffer, uint8_t index)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto tradePartnerLock = player->getTradePartner();
	if (!tradePartnerLock) {
		return;
	}
	Player* tradePartner = tradePartnerLock.get();

	std::shared_ptr<Item> tradeItemRef;
	if (lookAtCounterOffer) {
		tradeItemRef = tradePartner->getTradeItemRef();
	} else {
		tradeItemRef = player->getTradeItemRef();
	}

	Item* tradeItem = tradeItemRef.get();
	if (!tradeItem) {
		return;
	}

	const Position& playerPosition = player->getPosition();
	const Position& tradeItemPosition = tradeItem->getPosition();

	int32_t lookDistance =
	    std::max(playerPosition.getDistanceX(tradeItemPosition), playerPosition.getDistanceY(tradeItemPosition));
	if (index == 0) {
		g_events->eventPlayerOnLookInTrade(player, tradePartner, tradeItem, lookDistance);
		return;
	}

	Container* tradeContainer = tradeItem->getContainer();
	if (!tradeContainer) {
		return;
	}

	std::vector<const Container*> containers{tradeContainer};
	size_t i = 0;
	while (i < containers.size()) {
		const Container* container = containers[i++];
		for (const auto& item : container->getItemList()) {
			Container* tmpContainer = item->getContainer();
			if (tmpContainer) {
				containers.push_back(tmpContainer);
			}

			if (--index == 0) {
				g_events->eventPlayerOnLookInTrade(player, tradePartner, item.get(), lookDistance);
				return;
			}
		}
	}
}

void Game::playerCloseTrade(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	internalCloseTrade(player);
}

void Game::internalCloseTrade(Player* player, bool sendCancel /* = true*/)
{
	const auto playerRef = getCreatureSharedRef(player);
	const auto tradePartnerRef = player->getTradePartner();
	Player* tradePartner = tradePartnerRef.get();
	if ((tradePartner && tradePartner->getTradeState() == TRADE_TRANSFER) ||
	    player->getTradeState() == TRADE_TRANSFER) {
		return;
	}

	// Detach both sides before running any callback: whatever onTradeEvent does to the items, this trade is
	// already over, so it can neither be cancelled again nor accepted.
	auto detach = [this](Player* trader) {
		auto itemRef = trader->getTradeItemRef();
		eraseTradeItem(itemRef.get());
		trader->tradeItem.reset();
		trader->setTradeState(TRADE_NONE);
		trader->setTradePartner(nullptr);
		return itemRef;
	};

	const auto playerTradeItem = detach(player);
	const auto partnerTradeItem = tradePartner ? detach(tradePartner) : nullptr;

	auto notify = [sendCancel](Player* trader) {
		if (sendCancel) {
			trader->sendTextMessage(MESSAGE_STATUS_SMALL, "Trade cancelled.");
		}
		trader->sendTradeClose();
	};

	notify(player);
	if (tradePartner) {
		notify(tradePartner);
	}

	if (playerTradeItem) {
		playerTradeItem->onTradeEvent(ON_TRADE_CANCEL, player);
	}
	if (partnerTradeItem) {
		partnerTradeItem->onTradeEvent(ON_TRADE_CANCEL, tradePartner);
	}
}

bool Game::closeTradeOfChangedItem(Item* item)
{
	if (tradeItems.empty() || !item) {
		return true;
	}

	const auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		return true;
	}

	for (Thing* thing = item; thing && thing->getItem(); thing = thing->getParent()) {
		const auto it = tradeItems.find(thing->getItem()->weak_from_this());
		if (it == tradeItems.end()) {
			continue;
		}

		const auto traderRef = getPlayerByID(it->second);
		Player* trader = traderRef.get();
		if (!trader || trader->getTradeItemRef().get() != thing->getItem()) {
			// The owner is gone, nobody can accept this offer anymore.
			tradeItems.erase(it);
			return true;
		}

		// Both sides accepted: this is their own onTradeAccept finishing the exchange. While only one side has
		// accepted, the offer is still pending and stays protected.
		const auto partnerRef = trader->getTradePartner();
		if (trader->getTradeState() == TRADE_ACCEPT && partnerRef && partnerRef->getTradeState() == TRADE_ACCEPT) {
			return true;
		}

		internalCloseTrade(trader);
		return !itemRef->isRemoved();
	}
	return true;
}

void Game::playerPurchaseItem(uint32_t playerId, ItemId spriteId, uint8_t count, uint16_t amount,
                              bool ignoreCap /* = false*/, bool inBackpacks /* = false*/)
{
	if (amount == 0 || amount > 10000) {
		return;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	Npc* merchant = player->getShopOwner(onBuy, onSell);
	if (!merchant) {
		return;
	}

	const ItemType& it = Item::items[spriteId];
	if (it.id == 0) {
		return;
	}

	uint8_t subType;
	if (it.isSplash() || it.isFluidContainer()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	if (!player->hasShopItemForSale(it.id, subType)) {
		return;
	}

	merchant->onPlayerTrade(player, onBuy, it.id, subType, amount, ignoreCap, inBackpacks);
}

void Game::playerSellItem(uint32_t playerId, ItemId spriteId, uint8_t count, uint16_t amount, bool ignoreEquipped)
{
	if (amount == 0 || amount > 10000) {
		return;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	Npc* merchant = player->getShopOwner(onBuy, onSell);
	if (!merchant) {
		return;
	}

	const ItemType& it = Item::items[spriteId];
	if (it.id == 0) {
		return;
	}

	uint8_t subType;
	if (it.isSplash() || it.isFluidContainer()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	merchant->onPlayerTrade(player, onSell, it.id, subType, amount, ignoreEquipped);
}

void Game::playerCloseShop(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->closeShopWindow();
}

void Game::playerLookInShop(uint32_t playerId, ItemId spriteId, uint8_t count)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	Npc* merchant = player->getShopOwner(onBuy, onSell);
	if (!merchant) {
		return;
	}

	const ItemType& it = Item::items[spriteId];
	if (it.id == 0) {
		return;
	}

	int32_t subType;
	if (it.isFluidContainer() || it.isSplash()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	if (!player->hasShopItem(it.id, static_cast<uint8_t>(subType))) {
		return;
	}

	g_events->eventPlayerOnLookInShop(player, &it, static_cast<uint8_t>(subType));
}

void Game::playerLookAt(uint32_t playerId, const Position& pos, uint8_t stackPos)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Thing* thing = internalGetThing(player, pos, stackPos, 0, STACKPOS_LOOK);
	if (!thing) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const bool isInventoryOrContainer = pos.x == 0xFFFF;
	if (const Item* item = thing->getItem();
	    item && !isInventoryOrContainer &&
	    !InstanceUtils::canSeeItemInInstance(player->getInstanceID(), item)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Position thingPos = thing->getPosition();
	// Inventory/container looks use virtual positions; skip viewport checks so
	// a missing tile parent cannot block looking at your own items.
	if (!isInventoryOrContainer && !player->canSee(thingPos)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	Position playerPos = player->getPosition();

	int32_t lookDistance = -1;
	if (thing != player) {
		if (isInventoryOrContainer) {
			// Own inventory/container items are always inspected up close.
			lookDistance = 0;
		} else {
			lookDistance = std::max(playerPos.getDistanceX(thingPos), playerPos.getDistanceY(thingPos));
			if (playerPos.z != thingPos.z) {
				lookDistance += 15;
			}
		}
	}

	g_events->eventPlayerOnLook(player, pos, thing, stackPos, lookDistance);
}

void Game::playerLookInBattleList(uint32_t playerId, uint32_t creatureId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (!creature) {
		return;
	}

	if (!player->canSeeCreature(creature)) {
		return;
	}

	const Position& creaturePos = creature->getPosition();
	if (!player->canSee(creaturePos)) {
		return;
	}

	int32_t lookDistance = -1;
	if (creature != player) {
		const Position& playerPos = player->getPosition();
		lookDistance = std::max(playerPos.getDistanceX(creaturePos), playerPos.getDistanceY(creaturePos));
		if (playerPos.z != creaturePos.z) {
			lookDistance += 15;
		}
	}

	g_events->eventPlayerOnLookInBattleList(player, creature, lookDistance);
}

void Game::playerCancelAttackAndFollow(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	playerSetAttackedCreature(playerId, 0);
	playerFollowCreature(playerId, 0);
	player->stopWalk();
}

void Game::playerSetAttackedCreature(uint32_t playerId, uint32_t creatureId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (player->getAttackedCreatureShared() && creatureId == 0) {
		player->setAttackedCreature(nullptr);
		player->sendCancelTarget();
		return;
	}

	auto attackCreatureRef = getCreatureByIDShared(creatureId);
	Creature* attackCreature = attackCreatureRef.get();
	if (!attackCreature) {
		player->setAttackedCreature(nullptr);
		player->sendCancelTarget();
		return;
	}

	if (!InstanceUtils::canInteract(player, attackCreature)) {
		player->sendCancelMessage(RETURNVALUE_YOUMAYNOTATTACKTHISCREATURE);
		player->sendCancelTarget();
		player->setAttackedCreature(nullptr);
		return;
	}

	ReturnValue ret = Combat::canTargetCreature(player, attackCreature);
	if (ret != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(ret);
		player->sendCancelTarget();
		player->setAttackedCreature(nullptr);
		return;
	}

	player->setAttackedCreature(attackCreature);
}

void Game::playerFollowCreature(uint32_t playerId, uint32_t creatureId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto followCreatureRef = getCreatureByIDShared(creatureId);
	Creature* followCreature = followCreatureRef.get();
	if (followCreature && !InstanceUtils::canInteract(player, followCreature)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		player->sendCancelTarget();
		return;
	}

	player->setAttackedCreature(nullptr);
	player->setFollowCreature(followCreature);
}

void Game::playerRequestAddVip(uint32_t playerId, std::string_view name)
{
	if (name.length() > PLAYER_NAME_LENGTH) {
		return;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto vipPlayerRef = getPlayerByName(name);

	Player* vipPlayer = vipPlayerRef.get();
	if (!vipPlayer) {
		uint32_t guid;
		bool specialVip;
		std::string formattedName{name};
		if (!IOLoginData::getGuidByNameEx(guid, specialVip, formattedName)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name does not exist.");
			return;
		}

		if (specialVip && !player->hasFlag(PlayerFlag_SpecialVIP)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "You can not add this player.");
			return;
		}

		player->addVIP(guid, formattedName, VIPSTATUS_OFFLINE);
	} else {
		if (vipPlayer->hasFlag(PlayerFlag_SpecialVIP) && !player->hasFlag(PlayerFlag_SpecialVIP)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "You can not add this player.");
			return;
		}

		if (!vipPlayer->isInGhostMode() || player->canSeeGhostMode(vipPlayer)) {
			player->addVIP(vipPlayer->getGUID(), vipPlayer->getName(), VIPSTATUS_ONLINE);
		} else {
			player->addVIP(vipPlayer->getGUID(), vipPlayer->getName(), VIPSTATUS_OFFLINE);
		}
	}
}

void Game::playerRequestRemoveVip(uint32_t playerId, uint32_t guid)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->removeVIP(guid);
}

void Game::playerTurn(uint32_t playerId, Direction dir)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (!g_events->eventPlayerOnTurn(player, dir)) {
		return;
	}

	player->resetIdleTime();
	internalCreatureTurn(player, dir);
}

void Game::playerRequestOutfit(uint32_t playerId)
{
	if (!getBoolean(ConfigManager::ALLOW_CHANGEOUTFIT)) {
		return;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->sendOutfitWindow();
}

void Game::playerChangeOutfit(uint32_t playerId, Outfit_t outfit, bool randomizeMount /* = false*/)
{
	if (!getBoolean(ConfigManager::ALLOW_CHANGEOUTFIT)) {
		return;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->randomizeMount = randomizeMount;

	const Outfit* playerOutfit = Outfits::getInstance().getOutfitByLookType(outfit.lookType);
	if (!playerOutfit) {
		outfit.lookMount = 0;
	}

	if (outfit.lookMount != 0) {
		Mount* mount = mounts.getMountByClientID(outfit.lookMount);
		if (!mount) {
			return;
		}

		if (!player->hasMount(mount)) {
			return;
		}

		int32_t speedChange = mount->speed;
		if (player->isMounted()) {
			Mount* prevMount = mounts.getMountByID(player->getCurrentMount());
			if (prevMount) {
				speedChange -= prevMount->speed;
			}
		}

		changeSpeed(player, speedChange);
		player->changeMount(mount->id, true);
		player->setCurrentMount(mount->id);
	} else {
		if (player->isMounted()) {
			player->dismount();
		}

		player->wasMounted = false;
	}

	if (player->canWear(outfit.lookType, outfit.lookAddons)) {
		player->changeOutfit(outfit, false);

		if (player->hasCondition(CONDITION_OUTFIT)) {
			return;
		}

		if (player->randomizeMount && player->hasMounts()) {
			const Mount* mount = mounts.getMountByID(player->getRandomMount());
			outfit.lookMount = mount->clientId;
		}

		internalCreatureChangeOutfit(player, outfit);
	}

	if (player->isMounted()) {
		player->onChangeZone(player->getZone());
	}
}

void Game::playerSay(uint32_t playerId, uint16_t channelId, SpeakClasses type, std::string_view receiver,
                     std::string_view text, bool forceCastOnFoot /* = false */)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->resetIdleTime();

	if (playerSaySpell(player, type, text, forceCastOnFoot)) {
		return;
	}

	if (type == TALKTYPE_PRIVATE_PN) {
		playerSpeakToNpc(player, text);
		return;
	}

	uint32_t muteTime = player->isMuted();
	if (muteTime > 0) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You are still muted for {:d} seconds.", muteTime));
		return;
	}

	if (channelId == CHANNEL_CAST) {
		player->client->sendCastMessage(player->getName(), std::string{text}, TALKTYPE_CHANNEL_Y);
		return;
	}

	if (!text.empty() && text.front() == '/' && player->isAccessPlayer()) {
		return;
	}

	player->removeMessageBuffer();

	switch (type) {
		case TALKTYPE_PRIVATE:
		case TALKTYPE_PRIVATE_RED:
			playerSpeakTo(player, type, receiver, text);
			break;

		case TALKTYPE_SAY:
			internalCreatureSay(player, TALKTYPE_SAY, text, false);
			break;

		case TALKTYPE_WHISPER:
			playerWhisper(player, text);
			break;

		case TALKTYPE_YELL:
			playerYell(player, text);
			break;

		case TALKTYPE_CHANNEL_O:
		case TALKTYPE_CHANNEL_Y:
		case TALKTYPE_CHANNEL_R1:
			g_chat->talkToChannel(*player, type, text, channelId);
			break;

		case TALKTYPE_BROADCAST:
			playerBroadcastMessage(player, text);
			break;

		default:
			break;
	}
}

bool Game::playerSaySpell(Player* player, SpeakClasses type, std::string_view text, bool forceCastOnFoot /* = false */)
{
	TalkActionResult result = g_talkActions->playerSaySpell(player, type, text);
	if (result == TalkActionResult::BREAK) {
		return true;
	}

	std::string words{text};

	result = g_spells->playerSaySpell(player, words, forceCastOnFoot);
	if (result == TalkActionResult::BREAK) {
		return internalCreatureSay(player, TALKTYPE_SAY, words, false, nullptr, nullptr, false, true);

	} else if (result == TalkActionResult::FAILED) {
		return true;
	}

	return false;
}

void Game::playerWhisper(Player* player, std::string_view text)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition(), false, false, Map::maxClientViewportX, Map::maxClientViewportX,
	                  Map::maxClientViewportY, Map::maxClientViewportY);

	// send to client
	for (const auto& spectator : spectators.players()) {
		Player* spectatorPlayer = static_cast<Player*>(spectator.get());
		if (!spectatorPlayer->compareInstance(player->getInstanceID())) {
			continue;
		}
		if (!player->getPosition().isInRange(spectatorPlayer->getPosition(), 1, 1)) {
			spectatorPlayer->sendCreatureSay(player, TALKTYPE_WHISPER, "pspsps");
		} else {
			spectatorPlayer->sendCreatureSay(player, TALKTYPE_WHISPER, text);
		}
	}

	// event method
	for (const auto& spectator : spectators) {
		if (!spectator->compareInstance(player->getInstanceID())) {
			continue;
		}
		spectator->onCreatureSay(player, TALKTYPE_WHISPER, text);
	}
}

bool Game::playerYell(Player* player, std::string_view text)
{
	if (player->hasCondition(CONDITION_YELLTICKS)) {
		player->sendCancelMessage(RETURNVALUE_YOUAREEXHAUSTED);
		return false;
	}

	if (!player->isAccessPlayer() && !player->hasFlag(PlayerFlag_IgnoreYellCheck)) {
		const int64_t minimumLevel = getInteger(ConfigManager::YELL_MINIMUM_LEVEL);
		if (player->getLevel() < minimumLevel) {
			if (getBoolean(ConfigManager::YELL_ALLOW_PREMIUM)) {
				if (!player->isPremium()) {
					player->sendTextMessage(
					    MESSAGE_STATUS_SMALL,
					    fmt::format("You may not yell unless you have reached level {:d} or have a premium account.",
					                minimumLevel));
					return false;
				}
			} else {
				player->sendTextMessage(
				    MESSAGE_STATUS_SMALL,
				    fmt::format("You may not yell unless you have reached level {:d}.", minimumLevel));
				return false;
			}
		}

		auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_YELLTICKS, 30000, 0);
		player->addCondition(std::move(condition));
	}

	internalCreatureSay(player, TALKTYPE_YELL, asUpperCaseString(std::string{text}), false);
	return true;
}

bool Game::playerSpeakTo(Player* player, SpeakClasses type, std::string_view receiver, std::string_view text)
{
	auto toPlayerRef = getPlayerByName(receiver);
	Player* toPlayer = toPlayerRef.get();
	if (!toPlayer) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name is not online.");
		return false;
	}

	if (type == TALKTYPE_PRIVATE_RED &&
	    (player->hasFlag(PlayerFlag_CanTalkRedPrivate) || player->getAccountType() >= ACCOUNT_TYPE_GAMEMASTER)) {
		type = TALKTYPE_PRIVATE_RED;
	} else {
		type = TALKTYPE_PRIVATE;
	}

	if (!player->isAccessPlayer() && !player->hasFlag(PlayerFlag_IgnoreSendPrivateCheck)) {
		const int64_t minimumLevel = getInteger(ConfigManager::MINIMUM_LEVEL_TO_SEND_PRIVATE);
		if (player->getLevel() < minimumLevel) {
			if (getBoolean(ConfigManager::PREMIUM_TO_SEND_PRIVATE)) {
				if (!player->isPremium()) {
					player->sendTextMessage(
					    MESSAGE_STATUS_SMALL,
					    fmt::format(
					        "You may not send private messages unless you have reached level {:d} or have a premium account.",
					        minimumLevel));
					return false;
				}
			} else {
				player->sendTextMessage(
				    MESSAGE_STATUS_SMALL,
				    fmt::format("You may not send private messages unless you have reached level {:d}.", minimumLevel));
				return false;
			}
		}
	}

	toPlayer->sendPrivateMessage(player, type, text);
	toPlayer->onCreatureSay(player, type, text);

	// Spy: Lua-based PM keyword logger
	{
		lua_State* L = g_luaEnvironment.getLuaState();
		if (L) {
			if (g_luaEnvironment.loadFile("data/scripts/spy/spy_pm_logger.lua") == 0) {
				lua_getglobal(L, "checkPrivateMessage");
				if (lua_isfunction(L, -1)) {
					lua_pushlstring(L, player->getName().data(), player->getName().size());
					lua_pushlstring(L, toPlayer->getName().data(), toPlayer->getName().size());
					lua_pushlstring(L, text.data(), text.size());
					if (lua_pcall(L, 3, 0, 0) != 0) {
						lua_pop(L, 1);
					}
				} else {
					lua_pop(L, 1);
				}
			}
		}
	}

	if (toPlayer->isInGhostMode() && !player->canSeeGhostMode(toPlayer)) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name is not online.");
	} else {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("Message sent to {:s}.", toPlayer->getName()));
	}
	return true;
}

void Game::playerSpeakToNpc(Player* player, std::string_view text)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition());
	for (const auto& spectator : spectators.npcs()) {
		if (InstanceUtils::isPlayerInSameInstance(player, spectator->getInstanceID())) {
			spectator->onCreatureSay(player, TALKTYPE_PRIVATE_PN, text);
		}
	}
}

//--
bool Game::canThrowObjectTo(const Position& fromPos, const Position& toPos, bool checkLineOfSight /*= true*/,
                            bool sameFloor /*= false*/, int32_t rangex /*= Map::maxClientViewportX*/,
                            int32_t rangey /*= Map::maxClientViewportY*/) const
{
	return map.canThrowObjectTo(fromPos, toPos, checkLineOfSight, sameFloor, rangex, rangey);
}

bool Game::isSightClear(const Position& fromPos, const Position& toPos, bool sameFloor /*= false*/) const
{
	return map.isSightClear(fromPos, toPos, sameFloor);
}

bool Game::internalCreatureTurn(Creature* creature, Direction dir)
{
	if (creature->getDirection() == dir) {
		return false;
	}

	creature->setDirection(dir);

	// send to client
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	for (const auto& spectator : spectators.players()) {
		Player* tmpPlayer = static_cast<Player*>(spectator.get());
		if (tmpPlayer->canSeeCreature(creature)) {
			tmpPlayer->sendCreatureTurn(creature);
		}
	}
	return true;
}

bool Game::internalCreatureSay(Creature* creature, SpeakClasses type, std::string_view text, bool ghostMode,
                               SpectatorVec* spectatorsPtr /* = nullptr*/, const Position* pos /* = nullptr*/,
                               bool echo /* = false*/, bool emoteSpell /* = false*/)
{
	if (text.empty()) {
		return false;
	}

	if (!pos) {
		pos = &creature->getPosition();
	}

	SpectatorVec spectators;

	if (!spectatorsPtr || spectatorsPtr->empty()) {
		// This somewhat complex construct ensures that the cached SpectatorVec
		// is used if available and if it can be used, else a local vector is
		// used (hopefully the compiler will optimize away the construction of
		// the temporary when it's not used).
		if (type != TALKTYPE_YELL && type != TALKTYPE_MONSTER_YELL) {
			map.getSpectators(spectators, *pos, false, false, Map::maxClientViewportX, Map::maxClientViewportX,
			                  Map::maxClientViewportY, Map::maxClientViewportY);
		} else {
			map.getSpectators(spectators, *pos, true, false, (Map::maxClientViewportX * 2) + 2,
			                  (Map::maxClientViewportX * 2) + 2, (Map::maxClientViewportY * 2) + 2,
			                  (Map::maxClientViewportY * 2) + 2);
		}
	} else {
		spectators = (*spectatorsPtr);
	}

	// send to client
	const bool localPositionTalk = isLocalPositionTalk(type);
	const auto getSpectatorType = [type, emoteSpell](const Player* spectator) {
		if (!emoteSpell) {
			return type;
		}

		if (spectator) {
			const auto emoteSpellsStorage = spectator->getStorageValue(STORAGE_EMOTE_SPELLS);
			// std::optional(0) has a value and means explicitly disabled; -1 means unset.
			if (emoteSpellsStorage && emoteSpellsStorage.value() != -1) {
				return emoteSpellsStorage.value() == 1 ? TALKTYPE_MONSTER_SAY : TALKTYPE_SAY;
			}
		}

		return getBoolean(ConfigManager::EMOTE_SPELLS) ? TALKTYPE_MONSTER_SAY : TALKTYPE_SAY;
	};

	for (const auto& spectator : spectators) {
		Player* tmpPlayer = spectator ? spectator->getPlayer() : nullptr;
		if (!tmpPlayer) {
			continue;
		}
		if (localPositionTalk && areDifferentNonZeroInstances(tmpPlayer, creature)) {
			continue;
		}
		if (!ghostMode || tmpPlayer->canSeeCreature(creature)) {
			tmpPlayer->sendCreatureSay(creature, getSpectatorType(tmpPlayer), text, pos);
		}
	}

	// event method
	if (!echo) {
		for (const auto& spectator : spectators) {
			if (!spectator) {
				continue;
			}
			if (localPositionTalk && areDifferentNonZeroInstances(spectator.get(), creature)) {
				continue;
			}
			const Player* spectatorPlayer = spectator->getPlayer();
			const SpeakClasses spectatorType = getSpectatorType(spectatorPlayer);
			spectator->onCreatureSay(creature, spectatorType, text);
			if (creature != spectator.get()) {
				g_events->eventCreatureOnHear(spectator.get(), creature, text, spectatorType);
			}
		}
	}
	return true;
}

void Game::checkCreatureWalk(uint32_t creatureId, uint32_t walkGeneration)
{
	PerformanceScope performanceScope(PerformanceMetric::GameCheckCreatureWalk);
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (creature && creature->walkGeneration == walkGeneration && !creature->isRemoved() && !creature->isDead()) {
		creature->onWalk();
	}
}

void Game::updateCreatureWalk(uint32_t creatureId)
{
	PerformanceScope performanceScope(PerformanceMetric::GameUpdateCreatureWalk);
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (creature) {
		creature->isUpdatingPath = false;
		if (!creature->isRemoved() && !creature->isDead()) {
			creature->goToFollowCreature();
		}
	}
}

void Game::checkCreatureAttack(uint32_t creatureId)
{
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (creature && !creature->isRemoved() && !creature->isDead()) {
		creature->onAttacking(0);
	}
}

void Game::addCreatureCheck(Creature* creature)
{
	if (!creature || creature->isRemoved()) {
		return;
	}

	if (gameState == GAME_STATE_SHUTDOWN) {
		return;
	}

	const bool wasEnabled = creature->creatureCheck;
	creature->creatureCheck = true;
	if (!wasEnabled && creature->getMonster()) {
		g_performanceMetrics.recordMonsterIdle(MonsterIdleMetric::CreatureCheckAdds);
	}

	if (creature->inCheckCreaturesVector) {
		// already in a vector
		return;
	}

	// Keep the work performed by each periodic callback balanced. Random placement
	// can create a much larger bucket and turn one checkCreatures callback into a
	// long game-thread stall under load. EVENT_CREATURECOUNT is deliberately small,
	// so selecting the shortest bucket is cheaper than the work it evens out.
	auto targetBucket = std::min_element(
	    std::begin(checkCreatureLists), std::end(checkCreatureLists),
	    [](const auto& lhs, const auto& rhs) { return lhs.size() < rhs.size(); });
	creature->inCheckCreaturesVector = true;
	targetBucket->push_back(getCreatureSharedRef(creature));
}

void Game::reserveStartupCreatures(size_t monsterCount, size_t npcCount)
{
	const size_t total = monsterCount + npcCount;
	creatureSharedRefs.reserve(creatureSharedRefs.size() + total);
	monsters.reserve(monsters.size() + monsterCount);
	npcs.reserve(npcs.size() + npcCount);
	const size_t perCheckList = (total + EVENT_CREATURECOUNT - 1) / EVENT_CREATURECOUNT;
	for (auto& list : checkCreatureLists) {
		list.reserve(list.size() + perCheckList);
	}
}

void Game::removeCreatureCheck(Creature* creature)
{
	if (!creature) {
		return;
	}

	if (creature->inCheckCreaturesVector) {
		if (creature->creatureCheck && creature->getMonster()) {
			g_performanceMetrics.recordMonsterIdle(MonsterIdleMetric::CreatureCheckRemoves);
		}
		creature->creatureCheck = false;
	}
}

void Game::checkCreatures(size_t index)
{
	PerformanceScope performanceScope(PerformanceMetric::GameCheckCreatures);
	g_echoRaidManager.tick(static_cast<uint64_t>(OTSYS_TIME()));
	auto& checkCreatureList = checkCreatureLists[index];
	size_t i = 0;

	while (i < checkCreatureList.size()) {
		Creature* creature = checkCreatureList[i].get();

		if (!creature) {
			checkCreatureList[i] = checkCreatureList.back();
			checkCreatureList.pop_back();
			continue;
		}

		if (creature->creatureCheck) {
			if (!creature->isDead() && !creature->isRemoved()) {
				creature->onThink(EVENT_CREATURE_THINK_INTERVAL);
				creature->onAttacking(EVENT_CREATURE_THINK_INTERVAL);
				creature->executeConditions(EVENT_CREATURE_THINK_INTERVAL);
			} else {
				// Dead/removed creatures sitting idle — mark for removal next cycle
				creature->creatureCheck = false;
			}
			++i;
		} else {
			creature->inCheckCreaturesVector = false;
			checkCreatureList[i] = checkCreatureList.back();
			checkCreatureList.pop_back();
		}
	}

	if (!ToReleaseCreatures.empty() || !ToReleaseItems.empty()) {
		cleanup();
	}

#ifdef STATS_ENABLED
	g_stats.playersOnline = getPlayersOnline();
#endif

	g_scheduler.addEvent(createSchedulerTask(EVENT_CHECK_CREATURE_INTERVAL,
	                                         [index]() { g_game.checkCreatures((index + 1) % EVENT_CREATURECOUNT); }));
}

void Game::checkSereneStatus()
{
	// OPTIMIZATION: Increased interval from 1s to 5s - serene status
	// does not need sub-second precision, 5 seconds is more than enough.
	g_scheduler.addEvent(createSchedulerTask(5000, [this]() { checkSereneStatus(); }));

	for (const auto& player : getPlayers()) {
		if (!player || !player->isMonk()) {
			continue;
		}

		// Forced serene via cooldown (Focus Serenity spell)
		if (player->getSereneCooldown() > 0) {
			player->setSerene(true);
			continue;
		}

		// Check natural serene conditions:
		// 1) No nearby party members, OR
		// 2) Fewer than 6 non-summoned monsters around
		const Position &pos = player->getPosition();
		const Party* party = player->getParty();
		bool hasNearbyPartyMembers = false;

		if (party) {
			auto leader = party->getLeader();
			if (leader && leader.get() != player.get()) {
				const Position& lpos = leader->getPosition();
				if (pos.z == lpos.z && std::max(
					std::abs(pos.x - lpos.x), std::abs(pos.y - lpos.y)) <= 10) {
					hasNearbyPartyMembers = true;
				}
			}
			if (!hasNearbyPartyMembers) {
				for (auto& weakMember : const_cast<Party*>(party)->getMembers()) {
					if (auto memberRef = weakMember.lock()) {
						Player* member = memberRef.get();
						if (member == player.get()) continue;
						const Position& mpos = member->getPosition();
						if (pos.z == mpos.z && std::max(
							std::abs(pos.x - mpos.x), std::abs(pos.y - mpos.y)) <= 10) {
							hasNearbyPartyMembers = true;
							break;
						}
					}
				}
			}
		}

		bool notBoxed = true;
		SpectatorVec spectators;
		// OPTIMIZATION: Reduced scan area from 7x7x5x5 to 5x5x5x5
		map.getSpectators(spectators, pos, false, false, 5, 5, 5, 5);
		int monsterCount = 0;
		for (const auto& spec : spectators.monsters()) {
			if (!spec->getMaster()) {
				if (++monsterCount >= 6) {
					notBoxed = false;
					break;
				}
			}
		}

		bool condition1 = !party || !hasNearbyPartyMembers;
		bool condition2 = notBoxed;
		player->setSerene(condition1 && condition2);
	}
}

void Game::changeSpeed(Creature* creature, int32_t varSpeedDelta)
{
	int32_t varSpeed = creature->getSpeed() - creature->getBaseSpeed();
	varSpeed += varSpeedDelta;

	creature->setSpeed(varSpeed);

	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), false, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendChangeSpeed(creature, creature->getStepSpeed());
	}
}

void Game::setCreatureSpeed(Creature* creature, int32_t speed)
{
	creature->setBaseSpeed(speed);

	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), false, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendChangeSpeed(creature, creature->getStepSpeed());
	}
}

void Game::internalCreatureChangeOutfit(Creature* creature, const Outfit_t& outfit)
{
	if (!g_events->eventCreatureOnChangeOutfit(creature, outfit)) {
		return;
	}

	creature->setCurrentOutfit(outfit);

	if (creature->isInvisible()) {
		return;
	}

	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureChangeOutfit(creature, outfit);
	}
}

void Game::internalCreatureChangeVisible(Creature* creature, bool visible)
{
	// The fourth argument is onlyPlayers. It used to be true, which is why only
	// clients were ever updated: monsters never even reached the spectator list.
	// Collect every spectator so the AI below can see them; players() still yields
	// exactly the same set it did before.
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true);
	const uint32_t creatureInstance = creature->getInstanceID();

	// send to clients
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureChangeVisible(creature, visible);
	}

	// Update monster AI too. Only the client was told about the change, so a monster
	// kept attacking a target it could no longer see, and never reacquired one that
	// became visible again while standing next to it.
	//
	// onCreatureInstanceChange() already routes this correctly: leaving drops the
	// target, entering runs onCreatureFound() and clears the idle state. isTarget()
	// gates on canSeeCreature(), so the invisibility check itself already works.
	for (const auto& spectator : spectators.monsters()) {
		if (spectator.get() == creature || !spectator->compareInstance(creatureInstance)) {
			continue;
		}

		if (Monster* monster = spectator->getMonster()) {
			monster->onCreatureInstanceChange(creature, visible);
		}
	}
}

void Game::changeLight(const Creature* creature)
{
	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureLight(creature);
	}
}

namespace {
bool isBossDifficultyTarget(const Creature* target)
{
	if (!target) {
		return false;
	}
	if (target->getPlayer()) {
		return true;
	}
	const auto master = target->getMaster();
	return master && master->getPlayer();
}

Monster* getBossDifficultyAttacker(Creature* attacker)
{
	if (!attacker) {
		return nullptr;
	}
	if (Monster* monster = attacker->getMonster(); monster && monster->hasBossDifficulty()) {
		return monster;
	}
	const auto master = attacker->getMaster();
	Monster* monster = master ? master->getMonster() : nullptr;
	return monster && monster->hasBossDifficulty() ? monster : nullptr;
}

void applyBossDifficultyDamage(CombatDamage& damage, Creature* attacker, Creature* target)
{
	if (damage.bossDifficultyApplied || !isBossDifficultyTarget(target)) {
		return;
	}

	Monster* monster = getBossDifficultyAttacker(attacker);
	if (!monster) {
		return;
	}

	damage.bossDifficultyApplied = true;
	const double multiplier = monster->getBossDifficultyAttackMultiplier();
	const auto scale = [multiplier](int32_t value) {
		return static_cast<int32_t>(std::clamp<double>(std::round(static_cast<double>(value) * multiplier),
		                                               std::numeric_limits<int32_t>::min(),
		                                               std::numeric_limits<int32_t>::max()));
	};
	if (damage.primary.type != COMBAT_NONE && damage.primary.type != COMBAT_HEALING &&
	    damage.primary.type != COMBAT_AGONYDAMAGE) {
		damage.primary.value = scale(damage.primary.value);
	}
	if (damage.secondary.type != COMBAT_NONE && damage.secondary.type != COMBAT_HEALING &&
	    damage.secondary.type != COMBAT_AGONYDAMAGE) {
		damage.secondary.value = scale(damage.secondary.value);
	}
}

void applyEchoRaidDamage(CombatDamage& damage, Creature* attacker)
{
	if (damage.echoRaidDamageApplied || !attacker) {
		return;
	}

	const Monster* monster = attacker->getMonster();
	if (!monster) {
		return;
	}

	const double multiplier = monster->getEchoRaidDamageMultiplier();
	if (multiplier == 1.0) {
		return;
	}
	damage.echoRaidDamageApplied = true;
	if (damage.primary.type != COMBAT_NONE && damage.primary.type != COMBAT_HEALING &&
	    damage.primary.type != COMBAT_AGONYDAMAGE) {
		damage.primary.value = Monster::scaleEchoRaidCombatValue(damage.primary.value, multiplier);
	}
	if (damage.secondary.type != COMBAT_NONE && damage.secondary.type != COMBAT_HEALING &&
	    damage.secondary.type != COMBAT_AGONYDAMAGE) {
		damage.secondary.value = Monster::scaleEchoRaidCombatValue(damage.secondary.value, multiplier);
	}
}

bool tryApplyEchoWardDodge(CombatDamage& damage, Creature* target)
{
	const bool hasDamage =
	    (damage.primary.type != COMBAT_NONE && damage.primary.type != COMBAT_HEALING &&
	     damage.primary.value < 0) ||
	    (damage.secondary.type != COMBAT_NONE && damage.secondary.type != COMBAT_HEALING &&
	     damage.secondary.value < 0);
	const CombatOrigin initialOrigin = damage.initialOriginCaptured ? damage.initialOrigin : damage.origin;
	if (!hasDamage || damage.echoWardDodgeChecked || initialOrigin == ORIGIN_CONDITION ||
	    initialOrigin == ORIGIN_REFLECT) {
		return false;
	}

	damage.echoWardDodgeChecked = true;
	const Monster* targetMonster = target ? target->getMonster() : nullptr;
	if (!targetMonster || !g_echoRaidManager.tryEchoWardDodge(*targetMonster)) {
		return false;
	}

	damage.primary.value = 0;
	damage.secondary.value = 0;
	damage.blockType = BLOCK_DODGE;
	damage.dodge = true;
	g_game.addMagicEffect(target->getPosition(), CONST_ME_DODGE, target->getInstanceID());
	return true;
}
} // namespace

bool Game::combatBlockHit(CombatDamage& damage, Creature* attacker, Creature* target, bool checkDefense,
                          bool checkArmor, bool field, bool ignoreResistances /*= false */)
{
	if (damage.primary.type == COMBAT_NONE && damage.secondary.type == COMBAT_NONE) {
		return true;
	}

	if (target->isPlayer() && target->isInGhostMode()) {
		return true;
	}

	if (attacker && !attacker->compareInstance(target->getInstanceID())) {
		return true;
	}

	std::shared_ptr<Creature> attackerRef;
	if (attacker) {
		attackerRef = attacker->weak_from_this().lock();
		if (!attackerRef) {
			LOG_ERROR(fmt::format("[Game::combatBlockHit] Failed to lock attacker shared reference: {}",
			                      static_cast<const void*>(attacker)));
			return true;
		}
	}
	if (tryApplyEchoWardDodge(damage, target)) {
		return true;
	}

	// Apply the Echo aura once before armor, defense and resistances. The flag is
	// preserved into combatChangeHealth/Mana, which also covers callers that skip
	// combatBlockHit without multiplying direct hits or condition ticks twice.
	applyEchoRaidDamage(damage, attacker);

	uint32_t targetInstanceId = target->getInstanceID();
	const auto sendBlockEffect = [targetInstanceId](BlockType_t blockType, CombatType_t combatType,
	                                                const Position& targetPos) {
		if (blockType == BLOCK_DEFENSE) {
			InstanceUtils::sendMagicEffectToInstance(targetPos, targetInstanceId, CONST_ME_POFF);
		} else if (blockType == BLOCK_ARMOR) {
			InstanceUtils::sendMagicEffectToInstance(targetPos, targetInstanceId, CONST_ME_BLOCKHIT);
		} else if (blockType == BLOCK_IMMUNITY) {
			uint8_t hitEffect = 0;
			switch (combatType) {
				case COMBAT_UNDEFINEDDAMAGE: {
					return;
				}
				case COMBAT_ENERGYDAMAGE:
				case COMBAT_FIREDAMAGE:
				case COMBAT_PHYSICALDAMAGE:
				case COMBAT_ICEDAMAGE:
				case COMBAT_DEATHDAMAGE: {
					hitEffect = CONST_ME_BLOCKHIT;
					break;
				}
				case COMBAT_AGONYDAMAGE: {
					hitEffect = CONST_ME_AGONY;
					break;
				}
				case COMBAT_EARTHDAMAGE: {
					hitEffect = CONST_ME_GREEN_RINGS;
					break;
				}
				case COMBAT_HOLYDAMAGE: {
					hitEffect = CONST_ME_HOLYDAMAGE;
					break;
				}
				default: {
					hitEffect = CONST_ME_POFF;
					break;
				}
			}
			InstanceUtils::sendMagicEffectToInstance(targetPos, targetInstanceId, hitEffect);
		}
	};

	BlockType_t primaryBlockType, secondaryBlockType;
	if (damage.primary.type != COMBAT_NONE) {
		damage.primary.value = std::abs(damage.primary.value);
		primaryBlockType = target->blockHit(attackerRef, damage.primary.type, damage.primary.value, checkDefense,
		                                    checkArmor, field, ignoreResistances, damage.origin);

		if (damage.primary.type != COMBAT_HEALING) {
			damage.primary.value = -damage.primary.value;
			sendBlockEffect(primaryBlockType, damage.primary.type, target->getPosition());
		}
	} else {
		primaryBlockType = BLOCK_NONE;
	}

	if (damage.secondary.type != COMBAT_NONE) {
		damage.secondary.value = std::abs(damage.secondary.value);
		secondaryBlockType = target->blockHit(attackerRef, damage.secondary.type, damage.secondary.value, false, false,
		                                      field, ignoreResistances, damage.origin);
		if (damage.secondary.type != COMBAT_HEALING) {
			damage.secondary.value = -damage.secondary.value;
			sendBlockEffect(secondaryBlockType, damage.secondary.type, target->getPosition());
		}
	} else {
		secondaryBlockType = BLOCK_NONE;
	}

	// Difficulty modifies the damage the character actually receives, after
	// armor, defense and resistances. combatChangeHealth/Mana provides the
	// fallback for direct damage paths that do not call combatBlockHit.
	applyBossDifficultyDamage(damage, attacker, target);

	damage.blockType = primaryBlockType;
	if (primaryBlockType != BLOCK_NONE || secondaryBlockType != BLOCK_NONE) {
		addSoundEffect(target->getPosition(), 20, target->getInstanceID(), attacker);
	}

	return (primaryBlockType != BLOCK_NONE) && (secondaryBlockType != BLOCK_NONE);
}

void Game::combatGetTypeInfo(CombatType_t combatType, Creature* target, TextColor_t& color, uint8_t& effect)
{
	switch (combatType) {
		case COMBAT_PHYSICALDAMAGE: {
			std::shared_ptr<Item> splash;
			// Capture tile once — target may be removed between two getTile()
			// calls, leaving a created splash with nowhere to go (definite leak).
			Tile* targetTile = target->getTile();
			switch (target->getRace()) {
				case RACE_VENOM:
					color = TEXTCOLOR_LIGHTGREEN;
					effect = CONST_ME_HITBYPOISON;
					if (targetTile) {
						splash = Item::CreateItem(ITEM_SMALLSPLASH, FLUID_SLIME);
					}
					break;
				case RACE_BLOOD:
					color = TEXTCOLOR_RED;
					effect = CONST_ME_DRAWBLOOD;
					if (targetTile && !targetTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
						splash = Item::CreateItem(ITEM_SMALLSPLASH, FLUID_BLOOD);
					}
					break;
				case RACE_UNDEAD:
					color = TEXTCOLOR_GREY;
					effect = CONST_ME_HITAREA;
					break;
				case RACE_FIRE:
					color = TEXTCOLOR_ORANGE;
					effect = CONST_ME_DRAWBLOOD;
					break;
				case RACE_ENERGY:
					color = TEXTCOLOR_PURPLE;
					effect = CONST_ME_ENERGYHIT;
					break;
				case RACE_INK:
					color = TEXTCOLOR_DARKGREY;
					effect = CONST_ME_BLACK_BLOOD;
					if (const Tile* tile = target->getTile()) {
						if (tile && !tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
							splash = Item::CreateItem(ITEM_SMALLSPLASH, FLUID_INK);
						}
					}
					break;
				default:
					color = TEXTCOLOR_NONE;
					effect = CONST_ME_NONE;
					break;
			}

			if (splash) {
				splash->setInstanceID(target->getInstanceID());
				// targetTile is captured once and reused — same tile where the
				// PZ check was made; splash is only created when tile != nullptr.
				if (internalAddItem(targetTile, splash.get(), INDEX_WHEREEVER, FLAG_NOLIMIT) == RETURNVALUE_NOERROR) {
					splash->startDecaying();
				} else {
					ReleaseItem(splash.get());
				}
			}

			break;
		}

		case COMBAT_ENERGYDAMAGE: {
			color = TEXTCOLOR_PURPLE;
			effect = CONST_ME_ENERGYHIT;
			break;
		}

		case COMBAT_EARTHDAMAGE: {
			color = TEXTCOLOR_LIGHTGREEN;
			effect = CONST_ME_GREEN_RINGS;
			break;
		}

		case COMBAT_DROWNDAMAGE: {
			color = TEXTCOLOR_LIGHTBLUE;
			effect = CONST_ME_LOSEENERGY;
			break;
		}
		case COMBAT_FIREDAMAGE: {
			color = TEXTCOLOR_ORANGE;
			effect = CONST_ME_HITBYFIRE;
			break;
		}
		case COMBAT_ICEDAMAGE: {
			color = TEXTCOLOR_TEAL;
			effect = CONST_ME_ICEATTACK;
			break;
		}
		case COMBAT_HOLYDAMAGE: {
			color = TEXTCOLOR_YELLOW;
			effect = CONST_ME_HOLYDAMAGE;
			break;
		}
		case COMBAT_DEATHDAMAGE: {
			color = TEXTCOLOR_DARKRED;
			effect = CONST_ME_SMALLCLOUDS;
			break;
		}
		case COMBAT_AGONYDAMAGE: {
			color = TEXTCOLOR_DARKRED;
			effect = CONST_ME_AGONY;
			break;
		}
		case COMBAT_LIFEDRAIN: {
			color = TEXTCOLOR_RED;
			effect = CONST_ME_MAGIC_RED;
			break;
		}
		default: {
			color = TEXTCOLOR_NONE;
			effect = CONST_ME_NONE;
			break;
		}
	}
}

static uint16_t getPreyDamageBoostPercent(Player* player, const std::shared_ptr<Creature>& target)
{
	if (!player || !target) {
		return 0;
	}

	// The shared target keeps this borrowed monster pointer alive.
	Monster* const targetMonster = target->getMonster();
	if (!targetMonster || targetMonster->getMaster()) {
		return 0;
	}

	return player->getPreyDamageBoost(targetMonster->getName());
}

static uint16_t getPreyDamageReductionPercent(Player* player, const std::shared_ptr<Creature>& attacker)
{
	if (!player || !attacker) {
		return 0;
	}

	// The shared attacker keeps this borrowed monster pointer alive.
	Monster* const attackerMonster = attacker->getMonster();
	if (!attackerMonster || attackerMonster->getMaster()) {
		return 0;
	}

	return player->getPreyDamageReduction(attackerMonster->getName());
}

static void applyPreyCombatBonuses(CombatDamage& damage, const std::shared_ptr<Creature>& attacker, const std::shared_ptr<Creature>& target)
{
	if (damage.preyApplied) {
		return;
	}
	damage.preyApplied = true;

	Player* const attackerPlayer = attacker ? attacker->getPlayer() : nullptr;
	if (attackerPlayer) {
		const uint16_t boost = getPreyDamageBoostPercent(attackerPlayer, target);
		damage.primary.value = EquipmentCombatBonus::increaseDamageByPercent(damage.primary.value, boost);
		damage.secondary.value = EquipmentCombatBonus::increaseDamageByPercent(damage.secondary.value, boost);
		return;
	}

	Player* const targetPlayer = target ? target->getPlayer() : nullptr;
	if (targetPlayer) {
		const uint16_t reduction = getPreyDamageReductionPercent(targetPlayer, attacker);
		damage.primary.value = EquipmentCombatBonus::reduceDamageByPercent(damage.primary.value, reduction);
		damage.secondary.value = EquipmentCombatBonus::reduceDamageByPercent(damage.secondary.value, reduction);
	}
}

void Game::applyResetSystemBonuses(CombatDamage& damage, Player* attackerPlayer, Player* targetPlayer)
{
	const bool isHeal = (damage.primary.type == COMBAT_HEALING);
	// Healing returns without recursive reentry and area leech reuses its
	// CombatDamage for separate heals. Only the damage stage needs this guard.
	if (!isHeal) {
		if (damage.resetDamageBonusesApplied) {
			return;
		}
	}
	if (!ConfigManager::getBoolean(ConfigManager::RESET_SYSTEM_ENABLED)) {
		return;
	}

	// Damage bonus: Attacker is player, target is NOT a player (PvE only)
	if (!isHeal && attackerPlayer && !targetPlayer) {
		float dmgPct = attackerPlayer->getResetDamageBonus();
		if (damage.spellResetMultiplier >= 0.0f) {
			dmgPct = damage.spellResetMultiplier;
		}
		if (dmgPct > 0.0f) {
			damage.primary.value += static_cast<int32_t>(damage.primary.value * dmgPct / 100.0f);
			if (damage.secondary.value != 0) {
				damage.secondary.value += static_cast<int32_t>(damage.secondary.value * dmgPct / 100.0f);
			}
			damage.resetDamageBonusesApplied = true;
		}
	}

	// Defense bonus: Target is player, attacker is NOT a player (PvE only)
	if (!isHeal && targetPlayer && !attackerPlayer) {
		float defPct = targetPlayer->getResetDefenseBonus();
		if (defPct > 0.0f) {
			defPct = std::min(defPct, 90.0f);
			damage.primary.value -= static_cast<int32_t>(damage.primary.value * defPct / 100.0f);
			if (damage.secondary.value != 0) {
				damage.secondary.value -= static_cast<int32_t>(damage.secondary.value * defPct / 100.0f);
			}
			damage.resetDamageBonusesApplied = true;
		}
	}

	// Healing bonus: Target is player, any source
	if (isHeal && targetPlayer) {
		float healPct = targetPlayer->getResetHealingBonus();
		if (healPct > 0.0f) {
			damage.primary.value += static_cast<int32_t>(damage.primary.value * healPct / 100.0f);
		}
	}
}

bool Game::combatChangeHealth(Creature* attacker, Creature* target, CombatDamage& damage)
{
	SpellEffectSourceScope effectSource(attacker);
	if (!target || target->isDead() || target->isRemoved()) {
		return false;
	}
	if (!damage.initialOriginCaptured) {
		damage.initialOrigin = damage.origin;
		damage.initialOriginCaptured = true;
	}

	if (attacker && !attacker->compareInstance(target->getInstanceID())) {
		return false;
	}

	applyBossDifficultyDamage(damage, attacker, target);
	applyEchoRaidDamage(damage, attacker);

	auto targetRef = target->weak_from_this().lock();
	if (!targetRef) {
		return false;
	}

	std::shared_ptr<Creature> attackerRef;
	if (attacker) {
		attackerRef = attacker->weak_from_this().lock();
		if (!attackerRef) {
			return false;
		}
	}
	if (tryApplyEchoWardDodge(damage, target)) {
		return true;
	}

	const Position& targetPos = target->getPosition();
	if (damage.primary.type == COMBAT_HEALING) {
		applyResetSystemBonuses(damage, attacker ? attacker->getPlayer() : nullptr, target->getPlayer());
		int32_t healAmount = damage.primary.value + damage.secondary.value;
		if (healAmount > 0) {
			int32_t realHeal = target->getHealth();
			target->gainHealth(attackerRef, healAmount);
			realHeal = target->getHealth() - realHeal;

			if (realHeal > 0) {
				SpectatorVec spectators;
				map.getSpectators(spectators, targetPos, false, true);
				InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());

				if (target->isInGhostMode()) {
					// The animated number would reveal a hidden creature's position.
					SpectatorVec visibleSpectators;
					for (const auto& spectator : spectators) {
						if (static_cast<Player*>(spectator.get())->canSeeCreature(target)) {
							visibleSpectators.emplace_back(spectator);
						}
					}
					addAnimatedText(visibleSpectators, fmt::format("{:d}", realHeal), targetPos,
					                static_cast<TextColor_t>(getInteger(ConfigManager::HEALTH_GAIN_COLOUR)));
				} else {
					addAnimatedText(spectators, fmt::format("{:d}", realHeal), targetPos,
					                static_cast<TextColor_t>(getInteger(ConfigManager::HEALTH_GAIN_COLOUR)));
				}

				Player* attackerPlayer = attacker ? attacker->getPlayer() : nullptr;
				Player* targetPlayer = target->getPlayer();
				if (attackerPlayer) {
					if (Party* party = attackerPlayer->getParty()) {
						party->analyzerMemberStats(attackerPlayer->getID()).healing += realHeal;
					}
				}
				std::string observerMessage;
				for (const auto& spectator : spectators) {
					Player* tmpPlayer = static_cast<Player*>(spectator.get());
					if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
						tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You heal {:s} for {:d} hitpoints.", target->getNameDescription(), realHeal));
					} else if (tmpPlayer == targetPlayer) {
						if (!attacker) {
							tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You gained {:d} hitpoints.", realHeal));
						} else if (targetPlayer == attackerPlayer) {
							tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You healed yourself for {:d} hitpoints.", realHeal));
						} else {
							tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You were healed by {:s} for {:d} hitpoints.", attacker->getNameDescription(), realHeal));
						}
					} else {
						// Never reveal hidden (ghost-mode) creatures to observers, and keep
						// monster self-heals silent as in 8.60 (avoids one packet per viewer).
						if (!tmpPlayer->canSeeCreature(target) || (attacker && !tmpPlayer->canSeeCreature(attacker)) ||
						    (!targetPlayer && attacker == target)) {
							continue;
						}
						if (observerMessage.empty()) {
							if (!attacker) {
								observerMessage = fmt::format("{} was healed for {} hitpoints.", target->getNameDescription(), realHeal);
							} else if (attacker == target) {
								observerMessage = fmt::format("{} healed {} for {} hitpoints.", target->getName(), !targetPlayer ? "itself" : (targetPlayer->getSex() == PLAYERSEX_FEMALE ? "herself" : "himself"), realHeal);
							} else {
								observerMessage = fmt::format("{} healed {} for {} hitpoints.", attacker->getNameDescription(), target->getNameDescription(), realHeal);
							}
							observerMessage[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(observerMessage[0])));
						}
						tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, observerMessage);
					}
				}

				if (auto targetPlayerRef = std::dynamic_pointer_cast<Player>(targetRef)) {
					targetPlayerRef->updateImpactTracker(0, static_cast<uint32_t>(realHeal), COMBAT_HEALING);
				}
			}
		}

		// Fire onHealthChange creature events for healing
		const auto& healEvents = target->getCreatureEvents(CREATURE_EVENT_HEALTHCHANGE);
		if (!healEvents.empty()) {
			for (CreatureEvent* creatureEvent : healEvents) {
				creatureEvent->executeHealthChange(target, attacker, damage);
			}
		}

		return true;
	}

	if (damage.primary.value > 0) {

		Player* attackerPlayer;
		if (attacker) {
			attackerPlayer = attacker->getPlayer();
		} else {
			attackerPlayer = nullptr;
		}

		Player* targetPlayer = target->getPlayer();
		if (attackerPlayer && targetPlayer && attackerPlayer->getSkull() == SKULL_BLACK &&
		    attackerPlayer->getSkullClient(targetPlayer) == SKULL_NONE) {
			return false;
		}

		if (damage.origin != ORIGIN_NONE) {
			const auto& events = target->getCreatureEvents(CREATURE_EVENT_HEALTHCHANGE);
			if (!events.empty()) {
				for (CreatureEvent* creatureEvent : events) {
					creatureEvent->executeHealthChange(target, attacker, damage);
				}
				damage.origin = ORIGIN_NONE;
				return combatChangeHealth(attacker, target, damage);
			}
		}

		int32_t realHealthChange = target->getHealth();
		target->gainHealth(attackerRef, damage.primary.value);
		realHealthChange = target->getHealth() - realHealthChange;

		// rewardboss healing contribution
		if (target->getPlayer()) {
			for (const auto& [monsterId, rewardInfo] : g_game.rewardBossTracking) {
				auto monsterRef = getMonsterByIDShared(monsterId);
				Monster* monster = monsterRef.get();
				if (monster && monster->isRewardBoss()) {
					const Position& playerPos = target->getPosition();
					const Position& monsterPos = monster->getPosition();
					double distBetweenTargetAndBoss = std::sqrt(std::pow(playerPos.x - monsterPos.x, 2) + std::pow(playerPos.y - monsterPos.y, 2));
					if (distBetweenTargetAndBoss < 7) {
						uint32_t playerGuid = target->getPlayer()->getGUID();
						rewardBossTracking[monsterId].playerScoreTable[playerGuid].damageTaken += realHealthChange * ConfigManager::getFloat(ConfigManager::REWARD_RATE_HEALING_DONE);
					}
				}
			}
		}

		if (realHealthChange > 0 && !target->isInGhostMode()) {
			auto damageString = getHitpointStatusString(realHealthChange);

			std::string spectatorMessage;

			TextMessage message;

			SpectatorVec spectators;
			map.getSpectators(spectators, targetPos, false, true);
			InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());

			addAnimatedText(spectators, fmt::format("{:d}", realHealthChange), targetPos,
                      		static_cast<TextColor_t>(getInteger(ConfigManager::HEALTH_GAIN_COLOUR)));
			for (const auto& spectator : spectators) {
				Player* tmpPlayer = static_cast<Player*>(spectator.get());
				if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
					message.type = MESSAGE_STATUS_DEFAULT;
					message.text = fmt::format("You heal {:s} for {:s}.", target->getNameDescription(), damageString);
				} else if (tmpPlayer == targetPlayer) {
					message.type = MESSAGE_STATUS_DEFAULT;
					if (!attacker) {
						message.text = fmt::format("You were healed for {:s}.", damageString);
					} else if (targetPlayer == attackerPlayer) {
						message.text = fmt::format("You healed yourself for {:s}.", damageString);
					} else {
						message.text = fmt::format("You were healed by {:s} for {:s}.", attacker->getNameDescription(),
						                           damageString);
					}
				} else {
					message.type = MESSAGE_STATUS_DEFAULT;
					if (spectatorMessage.empty()) {
						if (!attacker) {
							spectatorMessage =
							    fmt::format("{:s} was healed for {:s}.", target->getNameDescription(), damageString);
						} else if (attacker == target) {
							spectatorMessage = fmt::format(
							    "{:s} healed {:s}self for {:s}.", attacker->getNameDescription(),
							    targetPlayer ? (targetPlayer->getSex() == PLAYERSEX_FEMALE ? "her" : "him") : "it",
							    damageString);
						} else {
							spectatorMessage = fmt::format("{:s} healed {:s} for {:s}.", attacker->getNameDescription(),
							                               target->getNameDescription(), damageString);
						}
						spectatorMessage[0] = static_cast<char>(std::toupper(spectatorMessage[0]));
					}
					message.type = MESSAGE_STATUS_DEFAULT;
					message.text = spectatorMessage;
				}
				tmpPlayer->sendTextMessage(message);
			}
		}
	} else if (damage.primary.type != COMBAT_HEALING) {
		if (!target->isAttackable()) {
			if (!target->isInGhostMode()) {
				InstanceUtils::sendMagicEffectToInstance(targetPos, target->getInstanceID(), CONST_ME_POFF);
			}
			return true;
		}

		Player* attackerPlayer;
		if (attacker) {
			attackerPlayer = attacker->getPlayer();
		} else {
			attackerPlayer = nullptr;
		}

		Player* targetPlayer = target->getPlayer();
		if (attackerPlayer && targetPlayer && attackerPlayer->getSkull() == SKULL_BLACK &&
		    attackerPlayer->getSkullClient(targetPlayer) == SKULL_NONE) {
			return false;
		}

		if (!damage.monsterLevelBonusApplied) {
			Monster* monster = attacker ? attacker->getMonster() : nullptr;
			if (ConfigManager::getBoolean(ConfigManager::MONSTER_LEVEL_ENABLED) && monster && monster->getLevel() > 0) {
				float bonusDmg = monster_level::getBonusDamage() * monster->getLevel();
				if (bonusDmg != 0.0f) {
					damage.primary.value += static_cast<int32_t>(std::round(damage.primary.value * bonusDmg));
					damage.secondary.value += static_cast<int32_t>(std::round(damage.secondary.value * bonusDmg));
					damage.monsterLevelBonusApplied = true;
				}
			}
		}

		damage.primary.value = std::abs(damage.primary.value);
		damage.secondary.value = std::abs(damage.secondary.value);

		if (!damage.equipmentDamageBonusApplied) {
			damage.equipmentDamageBonusApplied = true;
			const bool validOrigin = damage.initialOrigin != ORIGIN_CONDITION && damage.initialOrigin != ORIGIN_REFLECT;
			if (attackerPlayer && attacker != target && validOrigin) {
				const uint32_t percent = attackerPlayer->getEquipmentDamagePercent();
				damage.primary.value =
				    EquipmentCombatBonus::increaseDamageByPercent(damage.primary.value, percent);
				damage.secondary.value =
				    EquipmentCombatBonus::increaseDamageByPercent(damage.secondary.value, percent);
			}
		}

		// Reset system: apply damage/defense bonuses (PvE only)
		applyResetSystemBonuses(damage, attackerPlayer, targetPlayer);

		if (!damage.avatarReductionApplied) {
			if (targetPlayer && targetPlayer->isAvatarActive()) {
				damage.primary.value -= static_cast<int32_t>(std::ceil(damage.primary.value * AVATAR_DAMAGE_REDUCTION_PERCENT / 100.0));
				damage.secondary.value -= static_cast<int32_t>(std::ceil(damage.secondary.value * AVATAR_DAMAGE_REDUCTION_PERCENT / 100.0));
				damage.avatarReductionApplied = true;
			}
		}

		applyPreyCombatBonuses(damage, attackerRef, targetRef);

		if (!damage.equipmentDamageReductionApplied) {
			damage.equipmentDamageReductionApplied = true;
			const bool validOrigin = damage.initialOrigin != ORIGIN_CONDITION && damage.initialOrigin != ORIGIN_REFLECT;
			if (targetPlayer && attacker && attacker != target && validOrigin) {
				const uint32_t percent = targetPlayer->getEquipmentDamageReductionPercent();
				damage.primary.value =
				    EquipmentCombatBonus::reduceDamageByPercent(damage.primary.value, percent);
				damage.secondary.value =
				    EquipmentCombatBonus::reduceDamageByPercent(damage.secondary.value, percent);
			}
		}

		int32_t healthChange = damage.primary.value + damage.secondary.value;
		if (healthChange == 0) {
			return true;
		}
		TextMessage message;

		SpectatorVec spectators;
		if (targetPlayer && target->hasCondition(CONDITION_MANASHIELD) &&
		    damage.primary.type != COMBAT_UNDEFINEDDAMAGE) {
			int32_t manaDamage = std::min<int32_t>(targetPlayer->getMana(), healthChange);
			if (manaDamage != 0) {
				if (damage.origin != ORIGIN_NONE) {
					const auto& events = target->getCreatureEvents(CREATURE_EVENT_MANACHANGE);
					if (!events.empty()) {
						for (CreatureEvent* creatureEvent : events) {
							creatureEvent->executeManaChange(target, attacker, damage);
						}
						healthChange = damage.primary.value + damage.secondary.value;
						if (healthChange == 0) {
							return true;
						}
						manaDamage = std::min<int32_t>(targetPlayer->getMana(), healthChange);
					}
				}

				targetPlayer->drainMana(attackerRef, manaDamage);

				map.getSpectators(spectators, targetPos, true, true);
				InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());
				addMagicEffect(spectators, targetPos, CONST_ME_LOSEENERGY);

				std::string spectatorMessage;

				addAnimatedText(spectators, fmt::format("{:+d}", -manaDamage), targetPos,
				                static_cast<TextColor_t>(getInteger(ConfigManager::MANA_LOSS_COLOUR)));

				const uint16_t preyBoost = getPreyDamageBoostPercent(attackerPlayer, targetRef);
				const uint16_t preyReduction = getPreyDamageReductionPercent(targetPlayer, attackerRef);

				for (const auto& spectator : spectators) {
					Player* tmpPlayer = static_cast<Player*>(spectator.get());
					if (tmpPlayer->getPosition().z != targetPos.z) {
						continue;
					}

					if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
						message.type = MESSAGE_STATUS_DEFAULT;
						message.text = fmt::format("{:s} loses {:d} mana due to your attack.",
						                           target->getNameDescription(), manaDamage);
						message.text[0] = static_cast<char>(std::toupper(message.text[0]));
						if (preyBoost > 0) {
							message.text += fmt::format(" (Prey Damage Boost +{:d}%)", preyBoost);
						}
					} else if (tmpPlayer == targetPlayer) {
						message.type = MESSAGE_STATUS_DEFAULT;
						if (!attacker) {
							message.text = fmt::format("You lose {:d} mana.", manaDamage);
						} else if (targetPlayer == attackerPlayer) {
							message.text = fmt::format("You lose {:d} mana due to your own attack.", manaDamage);
						} else {
							message.text = fmt::format("You lose {:d} mana due to an attack by {:s}.", manaDamage,
							                           attacker->getNameDescription());
							if (preyReduction > 0) {
								message.text += fmt::format(" (Prey Damage Reduction -{:d}%)", preyReduction);
							}
						}
					} else {
						message.type = MESSAGE_STATUS_DEFAULT;
						if (spectatorMessage.empty()) {
							if (!attacker) {
								spectatorMessage =
								    fmt::format("{:s} loses {:d} mana.", target->getNameDescription(), manaDamage);
							} else if (attacker == target) {
								spectatorMessage = fmt::format(
								    "{:s} loses {:d} mana due to {:s} own attack.", target->getNameDescription(),
								    manaDamage, targetPlayer->getSex() == PLAYERSEX_FEMALE ? "her" : "his");
							} else {
								spectatorMessage = fmt::format("{:s} loses {:d} mana due to an attack by {:s}.",
								                               target->getNameDescription(), manaDamage,
								                               attacker->getNameDescription());
							}
							spectatorMessage[0] = static_cast<char>(std::toupper(spectatorMessage[0]));
						}
						message.text = spectatorMessage;
					}
					tmpPlayer->sendTextMessage(message);
				}

				damage.primary.value -= manaDamage;
				if (damage.primary.value < 0) {
					damage.secondary.value = std::max<int32_t>(0, damage.secondary.value + damage.primary.value);
					damage.primary.value = 0;
				}
			}
		}

		int32_t realDamage = damage.primary.value + damage.secondary.value;
		if (realDamage == 0) {
			return true;
		}

		if (damage.origin != ORIGIN_NONE) {
			const auto& events = target->getCreatureEvents(CREATURE_EVENT_HEALTHCHANGE);
			if (!events.empty()) {
				for (CreatureEvent* creatureEvent : events) {
					creatureEvent->executeHealthChange(target, attacker, damage);
				}
				damage.origin = ORIGIN_NONE;
				return combatChangeHealth(attacker, target, damage);
			}
		}

		int32_t targetHealth = target->getHealth();
		if (damage.primary.value >= targetHealth) {
			damage.primary.value = targetHealth;
			damage.secondary.value = 0;
		} else if (damage.secondary.value) {
			damage.secondary.value = std::min<int32_t>(damage.secondary.value, targetHealth - damage.primary.value);
		}

		realDamage = damage.primary.value + damage.secondary.value;
		if (realDamage == 0) {
			return true;
		}

		const auto attackerPlayerRef = std::dynamic_pointer_cast<Player>(attackerRef);
		const auto targetPlayerRef = std::dynamic_pointer_cast<Player>(targetRef);
		if (attackerPlayerRef) {
			if (damage.primary.value > 0) {
				attackerPlayerRef->updateImpactTracker(1, static_cast<uint32_t>(damage.primary.value), damage.primary.type);
			}
			if (damage.secondary.value > 0) {
				attackerPlayerRef->updateImpactTracker(1, static_cast<uint32_t>(damage.secondary.value), damage.secondary.type);
			}
		}
		if (targetPlayerRef) {
			const std::string_view attackerName = attacker ? std::string_view(attacker->getName()) : std::string_view{};
			if (damage.primary.value > 0) {
				targetPlayerRef->updateImpactTracker(2, static_cast<uint32_t>(damage.primary.value), damage.primary.type,
				                                     attackerName);
			}
			if (damage.secondary.value > 0) {
				targetPlayerRef->updateImpactTracker(2, static_cast<uint32_t>(damage.secondary.value), damage.secondary.type,
				                                     attackerName);
			}
		}

		if (spectators.empty()) {
			map.getSpectators(spectators, targetPos, true, true);
			InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());
		}

		message.primary.value = damage.primary.value;
		message.secondary.value = damage.secondary.value;
		uint8_t hitEffect;
		if (message.primary.value) {
			combatGetTypeInfo(damage.primary.type, target, message.primary.color, hitEffect);
			if (hitEffect != CONST_ME_NONE) {
				addMagicEffect(spectators, targetPos, hitEffect);
			}

			if (message.primary.color != TEXTCOLOR_NONE) {
				addAnimatedText(spectators, getDamageAnimatedText(message.primary.value), targetPos, message.primary.color);
			}
		}

		if (message.secondary.value) {
			combatGetTypeInfo(damage.secondary.type, target, message.secondary.color, hitEffect);
			if (hitEffect != CONST_ME_NONE) {
				addMagicEffect(spectators, targetPos, hitEffect);
			}

			if (message.secondary.color != TEXTCOLOR_NONE) {
				addAnimatedText(spectators, getDamageAnimatedText(message.secondary.value), targetPos,
				                message.secondary.color);
			}
		}

		if (message.primary.color != TEXTCOLOR_NONE || message.secondary.color != TEXTCOLOR_NONE) {
			auto damageString = getHitpointStatusString(realDamage);

			std::string spectatorMessage;
			const uint16_t preyBoost = getPreyDamageBoostPercent(attackerPlayer, targetRef);
			const uint16_t preyReduction = getPreyDamageReductionPercent(targetPlayer, attackerRef);

			for (const auto& spectator : spectators) {
				Player* tmpPlayer = static_cast<Player*>(spectator.get());
				if (tmpPlayer->getPosition().z != targetPos.z) {
					continue;
				}

				if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
					message.type = MESSAGE_STATUS_DEFAULT;
					message.text =
					    fmt::format("{:s} loses {:s} due to your attack.", target->getNameDescription(), damageString);
					message.text[0] = static_cast<char>(std::toupper(message.text[0]));
					if (preyBoost > 0) {
						message.text += fmt::format(" (Prey Damage Boost +{:d}%)", preyBoost);
					}
				} else if (tmpPlayer == targetPlayer) {
					message.type = MESSAGE_STATUS_DEFAULT;
					if (!attacker) {
						message.text = fmt::format("You lose {:s}.", damageString);
					} else if (targetPlayer == attackerPlayer) {
						message.text = fmt::format("You lose {:s} due to your own attack.", damageString);
					} else {
						message.text = fmt::format("You lose {:s} due to an attack by {:s}.", damageString,
						                           attacker->getNameDescription());
						if (preyReduction > 0) {
							message.text += fmt::format(" (Prey Damage Reduction -{:d}%)", preyReduction);
						}
					}
				} else {
					message.type = MESSAGE_STATUS_DEFAULT;
					if (spectatorMessage.empty()) {
						if (!attacker) {
							spectatorMessage =
							    fmt::format("{:s} loses {:s}.", target->getNameDescription(), damageString);
						} else if (attacker == target) {
							spectatorMessage = fmt::format(
							    "{:s} loses {:s} due to {:s} own attack.", target->getNameDescription(), damageString,
							    targetPlayer ? (targetPlayer->getSex() == PLAYERSEX_FEMALE ? "her" : "his") : "its");
						} else {
							spectatorMessage =
							    fmt::format("{:s} loses {:s} due to an attack by {:s}.", target->getNameDescription(),
							                damageString, attacker->getNameDescription());
						}
						spectatorMessage[0] = static_cast<char>(std::toupper(spectatorMessage[0]));
					}
					message.text = spectatorMessage;
				}
				tmpPlayer->sendTextMessage(message);
			}
		}

			// rewardboss player attacking boss
			if (target && target->getMonster() && target->getMonster()->isRewardBoss()) {
				uint32_t monsterId = target->getMonster()->getID();
				if (!rewardBossTracking.contains(monsterId)) {
					rewardBossTracking[monsterId] = RewardBossContributionInfo();
				}
				if (attacker && attacker->getPlayer()) {
					uint32_t playerGuid = attacker->getPlayer()->getGUID();
					rewardBossTracking[monsterId].playerScoreTable[playerGuid].damageDone += realDamage * ConfigManager::getFloat(ConfigManager::REWARD_RATE_DAMAGE_DONE);
				}
			}
			// rewardboss boss attacking player
			if (attacker && attacker->getMonster() && attacker->getMonster()->isRewardBoss()) {
				uint32_t monsterId = attacker->getMonster()->getID();
				if (!rewardBossTracking.contains(monsterId)) {
					rewardBossTracking[monsterId] = RewardBossContributionInfo();
				}
				if (target->getPlayer()) {
					uint32_t playerGuid = target->getPlayer()->getGUID();
					rewardBossTracking[monsterId].playerScoreTable[playerGuid].damageTaken += realDamage * ConfigManager::getFloat(ConfigManager::REWARD_RATE_DAMAGE_TAKEN);
				}
			}


		if (realDamage >= targetHealth) {
			for (CreatureEvent* creatureEvent : target->getCreatureEvents(CREATURE_EVENT_PREPAREDEATH)) {
				if (!creatureEvent->executeOnPrepareDeath(target, attacker)) {
					return false;
				}
			}
		}

		target->drainHealth(attackerRef, realDamage);
		if (attackerPlayer) {
			if (Party* party = attackerPlayer->getParty()) {
				party->analyzerMemberStats(attackerPlayer->getID()).damage += realDamage;
			}
		}
		addCreatureHealth(spectators, target);

		// onPlayerAttack callback
		if (attackerPlayer) {
			if (Monster* targetMonster = target->getMonster()) {
				targetMonster->callPlayerAttackEvent(attackerPlayer);
			}
		}
	}

	return true;
}

bool Game::combatChangeHealth(const std::shared_ptr<Creature>& attacker, const std::shared_ptr<Creature>& target,
                              CombatDamage& damage)
{
	return combatChangeHealth(attacker.get(), target.get(), damage);
}

bool Game::combatChangeMana(Creature* attacker, Creature* target, CombatDamage& damage)
{
	SpellEffectSourceScope effectSource(attacker);
	Player* targetPlayer = target->getPlayer();
	if (!targetPlayer) {
		return true;
	}

	if (attacker && !attacker->compareInstance(target->getInstanceID())) {
		return false;
	}

	applyBossDifficultyDamage(damage, attacker, target);
	applyEchoRaidDamage(damage, attacker);

	std::shared_ptr<Creature> attackerRef;
	if (attacker) {
		attackerRef = attacker->weak_from_this().lock();
		if (!attackerRef) {
			LOG_ERROR(fmt::format("[Game::combatChangeMana] Failed to lock attacker shared reference: {}",
			                      static_cast<const void*>(attacker)));
			return false;
		}
	}

	if (!damage.monsterLevelBonusApplied) {
		Monster* monster = attacker ? attacker->getMonster() : nullptr;
		if (ConfigManager::getBoolean(ConfigManager::MONSTER_LEVEL_ENABLED) && monster && monster->getLevel() > 0) {
			float bonusDmg = monster_level::getBonusDamage() * monster->getLevel();
			if (bonusDmg != 0.0f && (damage.primary.value < 0 || damage.secondary.value < 0)) {
				if (damage.primary.value < 0) {
					damage.primary.value += static_cast<int32_t>(std::round(damage.primary.value * bonusDmg));
				}
				if (damage.secondary.value < 0) {
					damage.secondary.value += static_cast<int32_t>(std::round(damage.secondary.value * bonusDmg));
				}
				damage.monsterLevelBonusApplied = true;
			}
		}
	}

	int32_t manaChange = damage.primary.value + damage.secondary.value;
	if (manaChange > 0) {
		if (attacker) {
			const Player* attackerPlayer = attacker->getPlayer();
			if (attackerPlayer && attackerPlayer->getSkull() == SKULL_BLACK &&
			    attackerPlayer->getSkullClient(target) == SKULL_NONE) {
				return false;
			}
		}

		if (damage.origin != ORIGIN_NONE) {
			const auto& events = target->getCreatureEvents(CREATURE_EVENT_MANACHANGE);
			if (!events.empty()) {
				for (CreatureEvent* creatureEvent : events) {
					creatureEvent->executeManaChange(target, attacker, damage);
				}
				damage.origin = ORIGIN_NONE;
				return combatChangeMana(attacker, target, damage);
			}
		}

		// Reset system: mana bonuses (healing bonus intentionally excluded from mana)
		if (targetPlayer && ConfigManager::getBoolean(ConfigManager::RESET_SYSTEM_ENABLED)) {
			if (attacker) {
				float spellPct = targetPlayer->getResetManaSpellBonus();
				if (spellPct > 0.0f) {
					manaChange += static_cast<int32_t>(manaChange * spellPct / 100.0f);
				}
			} else {
				float potionPct = targetPlayer->getResetManaPotionBonus();
				if (potionPct > 0.0f) {
					manaChange += static_cast<int32_t>(manaChange * potionPct / 100.0f);
				}
			}
		}

		int32_t realManaChange = targetPlayer->getMana();
		targetPlayer->changeMana(manaChange);
		realManaChange = targetPlayer->getMana() - realManaChange;

		if (realManaChange > 0) {
			SpectatorVec spectators;
			map.getSpectators(spectators, target->getPosition(), false, true);
			InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());

			addAnimatedText(spectators, fmt::format("{:d}", realManaChange), target->getPosition(),
			                static_cast<TextColor_t>(getInteger(ConfigManager::MANA_GAIN_COLOUR)));

			Player* attackerPlayer = attacker ? attacker->getPlayer() : nullptr;
			for (const auto& spectator : spectators) {
				Player* tmpPlayer = static_cast<Player*>(spectator.get());
				if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
					tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You heal {:s} for {:d} mana.", target->getNameDescription(), realManaChange));
				} else if (tmpPlayer == targetPlayer) {
					if (!attacker) {
						tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You gained {:d} mana.", realManaChange));
					} else if (targetPlayer == attackerPlayer) {
						tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You healed yourself for {:d} mana.", realManaChange));
					} else {
						tmpPlayer->sendTextMessage(MESSAGE_STATUS_DEFAULT, fmt::format("You were healed by {:s} for {:d} mana.", attacker->getNameDescription(), realManaChange));
					}
				}
			}
		}
	} else {
		const Position& targetPos = target->getPosition();
		if (!target->isAttackable()) {
			if (!target->isInGhostMode()) {
				InstanceUtils::sendMagicEffectToInstance(targetPos, target->getInstanceID(), CONST_ME_POFF);
			}
			return false;
		}

		Player* attackerPlayer;
		if (attacker) {
			attackerPlayer = attacker->getPlayer();
		} else {
			attackerPlayer = nullptr;
		}

		if (attackerPlayer && attackerPlayer->getSkull() == SKULL_BLACK &&
		    attackerPlayer->getSkullClient(targetPlayer) == SKULL_NONE) {
			return false;
		}

		int32_t manaLoss = std::min<int32_t>(targetPlayer->getMana(), -manaChange);
		BlockType_t blockType = target->blockHit(attackerRef, COMBAT_MANADRAIN, manaLoss);
		if (blockType != BLOCK_NONE) {
			InstanceUtils::sendMagicEffectToInstance(targetPos, target->getInstanceID(), CONST_ME_POFF);
			return false;
		}

		if (manaLoss <= 0) {
			return true;
		}

		if (damage.origin != ORIGIN_NONE) {
			const auto& events = target->getCreatureEvents(CREATURE_EVENT_MANACHANGE);
			if (!events.empty()) {
				for (CreatureEvent* creatureEvent : events) {
					creatureEvent->executeManaChange(target, attacker, damage);
				}
				damage.origin = ORIGIN_NONE;
				return combatChangeMana(attacker, target, damage);
			}
		}

		targetPlayer->drainMana(attackerRef, manaLoss);

		std::string spectatorMessage;

		TextMessage message;

		SpectatorVec spectators;
		map.getSpectators(spectators, targetPos, false, true);
		InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());

		addAnimatedText(spectators, fmt::format("{:+d}", manaLoss), targetPos,
				static_cast<TextColor_t>(getInteger(ConfigManager::MANA_LOSS_COLOUR)));

		for (const auto& spectator : spectators) {
			Player* tmpPlayer = static_cast<Player*>(spectator.get());
			if (tmpPlayer == attackerPlayer && attackerPlayer != targetPlayer) {
				message.type = MESSAGE_STATUS_DEFAULT;
				message.text =
				    fmt::format("{:s} loses {:d} mana due to your attack.", target->getNameDescription(), manaLoss);
				message.text[0] = static_cast<char>(std::toupper(message.text[0]));
			} else if (tmpPlayer == targetPlayer) {
				message.type = MESSAGE_STATUS_DEFAULT;
				if (!attacker) {
					message.text = fmt::format("You lose {:d} mana.", manaLoss);
				} else if (targetPlayer == attackerPlayer) {
					message.text = fmt::format("You lose {:d} mana due to your own attack.", manaLoss);
				} else {
					message.text = fmt::format("You lose {:d} mana due to an attack by {:s}.", manaLoss,
					                           attacker->getNameDescription());
				}
			} else {
				message.type = MESSAGE_STATUS_DEFAULT;
				if (spectatorMessage.empty()) {
					if (!attacker) {
						spectatorMessage = fmt::format("{:s} loses {:d} mana.", target->getNameDescription(), manaLoss);
					} else if (attacker == target) {
						spectatorMessage =
						    fmt::format("{:s} loses {:d} mana due to {:s} own attack.", target->getNameDescription(),
						                manaLoss, targetPlayer->getSex() == PLAYERSEX_FEMALE ? "her" : "his");
					} else {
						spectatorMessage =
						    fmt::format("{:s} loses {:d} mana due to an attack by {:s}.", target->getNameDescription(),
						                manaLoss, attacker->getNameDescription());
					}
					spectatorMessage[0] = static_cast<char>(std::toupper(spectatorMessage[0]));
				}
				message.text = spectatorMessage;
			}
			tmpPlayer->sendTextMessage(message);
		}
	}

	return true;
}

void Game::addCreatureHealth(const Creature* target)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, target->getPosition(), true, true);
	InstanceUtils::filterByInstanceInPlace(spectators, target->getInstanceID());
	addCreatureHealth(spectators, target);
}

void Game::addCreatureHealth(const SpectatorVec& spectators, const Creature* target)
{
	for (const auto& spectator : spectators) {
		Player* player = spectator ? spectator->getPlayer() : nullptr;
		if (!player) {
			continue;
		}
		player->sendCreatureHealth(target);
	}
}

void Game::addAnimatedText(std::string_view message, const Position& pos, TextColor_t color, uint32_t instanceId)
{
	if (message.empty()) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, pos, true, true);
	InstanceUtils::filterByInstanceInPlace(spectators, instanceId);
	addAnimatedText(spectators, message, pos, color);
}

void Game::addAnimatedText(const SpectatorVec& spectators, std::string_view message, const Position& pos,
                           TextColor_t color)
{
	for (const auto& spectator : spectators) {
		Player* player = spectator ? spectator->getPlayer() : nullptr;
		if (!player) {
			continue;
		}
		player->sendAnimatedText(message, pos, color);
	}
}

void Game::addMagicEffect(const Position& pos, uint16_t effect, uint32_t instanceId, Creature* actor)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, pos, true, true);
	InstanceUtils::filterByInstanceInPlace(spectators, instanceId);
	addMagicEffect(spectators, pos, effect, actor);
}

void Game::addSoundEffect(const Position& pos, uint16_t soundId, uint32_t instanceId, Creature* actor)
{
	addDoubleSoundEffect(pos, soundId, 0, instanceId, actor);
}

void Game::addDoubleSoundEffect(const Position& pos, uint16_t mainSoundId, uint16_t secondarySoundId,
                                uint32_t instanceId, Creature* actor)
{
	if (mainSoundId == 0 && secondarySoundId == 0) {
		return;
	}
	SpectatorVec spectators;
	map.getSpectators(spectators, pos, true, true);
	InstanceUtils::filterByInstanceInPlace(spectators, instanceId);
	for (const auto& spectator : spectators) {
		if (Player* player = spectator ? spectator->getPlayer() : nullptr) {
			const uint8_t source = actor ? (actor == player ? 1 : (actor->getPlayer() ? 2 : 3)) : 0;
			if (secondarySoundId == 0) {
				player->sendSingleSoundEffect(pos, mainSoundId, source);
			} else {
				player->sendDoubleSoundEffect(pos, mainSoundId, secondarySoundId, source);
			}
		}
	}
}

void Game::addMagicEffect(const SpectatorVec& spectators, const Position& pos, uint16_t effect, Creature* actor)
{
	for (const auto& spectator : spectators) {
		Player* player = spectator ? spectator->getPlayer() : nullptr;
		if (!player) {
			continue;
		}
		player->sendMagicEffect(pos, effect, actor ? actor : SpellEffectSourceScope::getActor());
	}
}

void InstanceUtils::sendMagicEffectToInstance(const Position &pos, uint32_t instanceId, uint8_t effect)
{
	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, pos, true, true);
	sendMagicEffectToInstance(spectators, pos, effect, instanceId);
}

void Game::addDistanceEffect(const Position& fromPos, const Position& toPos, uint16_t effect, uint32_t instanceId, Creature* actor)
{
	SpectatorVec spectators, toPosSpectators;
	map.getSpectators(spectators, fromPos, true, true);
	map.getSpectators(toPosSpectators, toPos, true, true);
	spectators.addSpectators(toPosSpectators);

	InstanceUtils::filterByInstanceInPlace(spectators, instanceId);
	addDistanceEffect(spectators, fromPos, toPos, effect, actor);
}

void Game::addDistanceEffect(const SpectatorVec& spectators, const Position& fromPos, const Position& toPos,
                             uint16_t effect, Creature* actor)
{
	for (const auto& spectator : spectators) {
		Player* player = spectator ? spectator->getPlayer() : nullptr;
		if (!player) {
			continue;
		}
		player->sendDistanceShoot(fromPos, toPos, effect, actor ? actor : SpellEffectSourceScope::getActor());
	}
}

void Game::setAccountStorageValue(const uint32_t accountId, const uint32_t key, const int32_t value)
{
	// Saved key by key: every world shares this table, and a save must not replace the
	// keys another world changed.
	accountStorageDirty.emplace(accountId, key);
	if (value == -1) {
		accountStorageMap[accountId].erase(key);
		return;
	}

	accountStorageMap[accountId][key] = value;
}

void Game::reloadAccountStorageValues(const uint32_t accountId)
{
	// Another world may have changed this account's keys since this process loaded them.
	// Keys changed here and not saved yet stay as they are.
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(
	    fmt::format("SELECT `key`, `value` FROM `account_storage` WHERE `account_id` = {:d}", accountId));
	if (!result && db.getLastErrno() != 0) {
		return;
	}
	auto& storages = accountStorageMap[accountId];
	std::erase_if(storages, [&](const auto& entry) { return !accountStorageDirty.contains({accountId, entry.first}); });
	if (result) {
		do {
			const auto key = result->getNumber<uint32_t>("key");
			if (!accountStorageDirty.contains({accountId, key})) {
				storages[key] = result->getNumber<int32_t>("value");
			}
		} while (result->next());
	}
}

int32_t Game::getAccountStorageValue(const uint32_t accountId, const uint32_t key) const
{
	const auto& accountMapIt = accountStorageMap.find(accountId);
	if (accountMapIt != accountStorageMap.end()) {
		const auto& storageMapIt = accountMapIt->second.find(key);
		if (storageMapIt != accountMapIt->second.end()) {
			return storageMapIt->second;
		}
	}
	return -1;
}

void Game::loadAccountStorageValues()
{
	Database& db = Database::getInstance();

	DBResult_ptr result;
	// Loaded values are not changes: only keys set later are saved, so this process never
	// writes back a value another world changed after this load.
	if ((result = db.storeQuery("SELECT `account_id`, `key`, `value` FROM `account_storage`"))) {
		do {
			accountStorageMap[result->getNumber<uint32_t>("account_id")][result->getNumber<uint32_t>("key")] =
			    result->getNumber<int32_t>("value");
		} while (result->next());
	}
}

bool Game::saveAccountStorageValues() const
{
	if (accountStorageDirty.empty()) {
		return true;
	}

	DBTransaction transaction;
	Database& db = Database::getInstance();

	if (!transaction.begin()) {
		return false;
	}

	// Only the keys changed here: the table is shared by every world, so rewriting it
	// from this process's copy would undo what the other worlds saved.
	for (const auto& [accountId, key] : accountStorageDirty) {
		int32_t value = -1;
		if (const auto accountIt = accountStorageMap.find(accountId); accountIt != accountStorageMap.end()) {
			if (const auto it = accountIt->second.find(key); it != accountIt->second.end()) {
				value = it->second;
			}
		}
		const bool ok =
		    value == -1
		        ? db.executeQuery(fmt::format("DELETE FROM `account_storage` WHERE `account_id` = {:d} AND `key` = {:d}",
		                                      accountId, key))
		        : db.executeQuery(fmt::format("INSERT INTO `account_storage` (`account_id`, `key`, `value`) VALUES "
		                                      "({:d}, {:d}, {:d}) ON DUPLICATE KEY UPDATE `value` = VALUES(`value`)",
		                                      accountId, key, value));
		if (!ok) {
			return false;
		}
	}

	if (!transaction.commit()) {
		return false;
	}
	accountStorageDirty.clear();
	return true;
}

void Game::startDecay(Item* item)
{
	if (!item) [[unlikely]] {
		return;
	}

	ItemDecayState_t decayState = item->getDecaying();
	if (decayState == DECAYING_STOPPING || (!item->canDecay() && decayState == DECAYING_TRUE)) {
		stopDecay(item);
		return;
	}

	if (!item->canDecay() || decayState == DECAYING_TRUE) {
		return;
	}

	int32_t duration = item->getIntAttr(ITEM_ATTRIBUTE_DURATION);
	auto itemRef = getItemSharedRef(item);
	if (!itemRef) {
		return;
	}

	if (duration > 0) {
		g_decay.startDecay(std::move(itemRef), duration);
	} else {
		internalDecayItem(std::move(itemRef));
	}
}

void Game::startDecay(std::shared_ptr<Item> item)
{
	if (!item) [[unlikely]] {
		return;
	}

	ItemDecayState_t decayState = item->getDecaying();
	if (decayState == DECAYING_STOPPING || (!item->canDecay() && decayState == DECAYING_TRUE)) {
		stopDecay(item.get());
		return;
	}

	if (!item->canDecay() || decayState == DECAYING_TRUE) {
		return;
	}

	int32_t duration = item->getIntAttr(ITEM_ATTRIBUTE_DURATION);
	if (duration > 0) {
		g_decay.startDecay(std::move(item), duration);
	} else {
		internalDecayItem(std::move(item));
	}
}

void Game::stopDecay(Item* item)
{
	if (!item) [[unlikely]] {
		return;
	}

	if (item->hasAttribute(ITEM_ATTRIBUTE_DECAYSTATE)) {
		if (item->hasAttribute(ITEM_ATTRIBUTE_DURATION_TIMESTAMP)) {
			g_decay.stopDecay(item->weak_from_this(), item->getIntAttr(ITEM_ATTRIBUTE_DURATION_TIMESTAMP));
			item->removeAttribute(ITEM_ATTRIBUTE_DURATION_TIMESTAMP);
		} else {
			item->removeAttribute(ITEM_ATTRIBUTE_DECAYSTATE);
		}
	}
}

void Game::stopDecay(const std::shared_ptr<Item>& item)
{
	stopDecay(item.get());
}

void Game::internalDecayItem(std::shared_ptr<Item> item)
{
	if (!item) [[unlikely]] {
		return;
	}

	Item* itemPtr = item.get();
	const ItemType& it = Item::items[itemPtr->getID()];
	const int32_t decayTo = it.decayTo;
	if (decayTo > 0) {
		transformItem(itemPtr, decayTo);
	} else {
		ReturnValue ret = internalRemoveItem(itemPtr);
		if (ret != RETURNVALUE_NOERROR) {
			LOG_ERROR(fmt::format(
				"[Debug - Game::internalDecayItem] internalDecayItem failed, error code: {}, item id: {}",
				static_cast<uint32_t>(ret), itemPtr->getID()
			));
		}
	}
}

// ============================================================
// Loot Highlight System
// ============================================================

void Game::startLootHighlight(Container* corpse, uint32_t ownerPlayerId)
{
	if (!corpse || corpse->empty() || ownerPlayerId == 0 || corpse->isRewardCorpse() ||
	    corpse->isQuickLootDisabled()) {
		return;
	}

	corpse->setLootHighlightActive(true);
	corpse->notifyTileUpdate();

	auto ownerRef = getPlayerByID(ownerPlayerId);
	Player* owner = ownerRef.get();
	if (owner && (owner->isFonticakClient() || owner->isAstraClient())) {
		return;
	}

	if (owner && InstanceUtils::isPlayerInSameInstance(owner, corpse->getInstanceID())) {
		owner->sendMagicEffect(corpse->getPosition(), CONST_ME_LOOT_HIGHLIGHT);
		if (Party* party = owner->getParty()) {
			if (auto leader = party->getLeader()) {
				if (leader.get() != owner && InstanceUtils::isPlayerInSameInstance(leader.get(), corpse->getInstanceID())) {
					leader->sendMagicEffect(corpse->getPosition(), CONST_ME_LOOT_HIGHLIGHT);
				}
			}
			for (const auto& memberRef : party->getMembers()) {
				if (auto member = memberRef.lock()) {
					if (member.get() != owner && InstanceUtils::isPlayerInSameInstance(member.get(), corpse->getInstanceID())) {
						member->sendMagicEffect(corpse->getPosition(), CONST_ME_LOOT_HIGHLIGHT);
					}
				}
			}
		}
	}

	auto corpseItem = corpse->weak_from_this().lock();
	if (!corpseItem) {
		corpse->clearLootHighlight();
		return;
	}

	std::weak_ptr<Item> weakCorpse = corpseItem;
	auto scheduledEventId = std::make_shared<uint32_t>(0);
	cleanupExpiredLootHighlightEvents();

	uint32_t eventId = g_scheduler.addEvent(createSchedulerTask(
	    LOOT_HIGHLIGHT_PULSE_MS,
	    ([this, weakCorpse, scheduledEventId, ownerPlayerId,
	      ownerTicksLeft = LOOT_HIGHLIGHT_OWNER_MS - static_cast<int32_t>(LOOT_HIGHLIGHT_PULSE_MS),
	      totalTicksLeft = LOOT_HIGHLIGHT_MAX_DURATION_MS - static_cast<int32_t>(LOOT_HIGHLIGHT_PULSE_MS)]() {
		    auto corpseItem = weakCorpse.lock();
		    if (!corpseItem) {
			    eraseLootHighlightEvent(weakCorpse, *scheduledEventId);
			    return;
		    }

		    checkLootHighlight(corpseItem, ownerPlayerId, ownerTicksLeft, totalTicksLeft, *scheduledEventId);
	    })));

	if (eventId == 0) {
		corpse->clearLootHighlight();
		return;
	}

	*scheduledEventId = eventId;
	lootHighlightEvents[weakCorpse] = eventId;
}

void Game::checkLootHighlight(std::shared_ptr<Item> corpseItem, uint32_t ownerPlayerId, int32_t ownerTicksLeft,
                              int32_t totalTicksLeft, uint32_t eventId)
{
	if (!corpseItem) {
		return;
	}

	std::weak_ptr<Item> weakCorpse = corpseItem;

	auto it = lootHighlightEvents.find(weakCorpse);
	if (it == lootHighlightEvents.end() || it->second != eventId) {
		return;
	}
	lootHighlightEvents.erase(it);

	Container* corpse = corpseItem->getContainer();
	if (!corpse) {
		return;
	}

	Tile* tile = corpse->getTile();
	if (!tile || corpse->isRemoved() || corpse->empty() || totalTicksLeft < 0) {
		corpse->clearLootHighlight();
		return;
	}

	const Position& pos = corpse->getPosition();

	if (ownerTicksLeft > 0) {
		auto ownerRef = getPlayerByID(ownerPlayerId);
		Player* owner = ownerRef.get();
		if (owner && InstanceUtils::isPlayerInSameInstance(owner, corpse->getInstanceID())) {
			owner->sendMagicEffect(pos, CONST_ME_LOOT_HIGHLIGHT);
			if (Party* party = owner->getParty()) {
				if (auto leader = party->getLeader()) {
					if (leader.get() != owner && InstanceUtils::isPlayerInSameInstance(leader.get(), corpse->getInstanceID())) {
						leader->sendMagicEffect(pos, CONST_ME_LOOT_HIGHLIGHT);
					}
				}
				for (const auto& memberRef : party->getMembers()) {
					if (auto member = memberRef.lock()) {
						if (member.get() != owner && InstanceUtils::isPlayerInSameInstance(member.get(), corpse->getInstanceID())) {
							member->sendMagicEffect(pos, CONST_ME_LOOT_HIGHLIGHT);
						}
					}
				}
			}
		}
	} else {
		SpectatorVec spectators;
		map.getSpectators(spectators, pos, false, true);
		for (const auto& spec : spectators) {
			if (Player* p = spec->getPlayer()) {
				if (!InstanceUtils::isPlayerInSameInstance(p, corpse->getInstanceID()) ||
				    p->isFonticakClient() || p->isAstraClient()) {
					continue;
				}

				p->sendMagicEffect(pos, CONST_ME_LOOT_HIGHLIGHT);
			}
		}
	}

	auto scheduledEventId = std::make_shared<uint32_t>(0);
	uint32_t newEventId = g_scheduler.addEvent(createSchedulerTask(
	    LOOT_HIGHLIGHT_PULSE_MS,
	    ([this, weakCorpse, scheduledEventId, ownerPlayerId,
	      nextOwnerTicks = ownerTicksLeft - static_cast<int32_t>(LOOT_HIGHLIGHT_PULSE_MS),
	      nextTotalTicks = totalTicksLeft - static_cast<int32_t>(LOOT_HIGHLIGHT_PULSE_MS)]() {
		    auto corpseItem = weakCorpse.lock();
		    if (!corpseItem) {
			    eraseLootHighlightEvent(weakCorpse, *scheduledEventId);
			    return;
		    }

		    checkLootHighlight(corpseItem, ownerPlayerId, nextOwnerTicks, nextTotalTicks, *scheduledEventId);
	    })));

	if (newEventId == 0) {
		corpse->clearLootHighlight();
		return;
	}

	*scheduledEventId = newEventId;
	lootHighlightEvents[weakCorpse] = newEventId;
}

void Game::stopLootHighlight(Container* corpse)
{
	if (!corpse) {
		return;
	}

	corpse->clearLootHighlight();

	auto corpseItem = corpse->weak_from_this().lock();
	if (!corpseItem) {
		return;
	}

	std::weak_ptr<Item> weakCorpse = corpseItem;
	auto it = lootHighlightEvents.find(weakCorpse);
	if (it == lootHighlightEvents.end()) {
		return;
	}

	g_scheduler.stopEvent(it->second);
	lootHighlightEvents.erase(it);
}

// ============================================================

void Game::checkLight()
{
	g_scheduler.addEvent(createSchedulerTask(EVENT_LIGHTINTERVAL, [this]() { checkLight(); }));
	uint8_t previousLightLevel = lightLevel;
	updateWorldLightLevel();

	if (previousLightLevel != lightLevel) {
		LightInfo lightInfo = getWorldLightInfo();

		for (const auto& player : getPlayers()) {
			player->sendWorldLight(lightInfo);
		}
	}
}

void Game::updateWorldLightLevel()
{
	if (getWorldTime() >= GAME_SUNRISE && getWorldTime() <= GAME_DAYTIME) {
		lightLevel = ((GAME_DAYTIME - GAME_SUNRISE) - (GAME_DAYTIME - getWorldTime())) * float(LIGHT_CHANGE_SUNRISE) +
		             LIGHT_NIGHT;
	} else if (getWorldTime() >= GAME_SUNSET && getWorldTime() <= GAME_NIGHTTIME) {
		lightLevel = LIGHT_DAY - ((getWorldTime() - GAME_SUNSET) * float(LIGHT_CHANGE_SUNSET));
	} else if (getWorldTime() >= GAME_NIGHTTIME || getWorldTime() < GAME_SUNRISE) {
		lightLevel = LIGHT_NIGHT;
	} else {
		lightLevel = LIGHT_DAY;
	}
}

LightState_t Game::getLightState() const
{
	if (worldTime >= GAME_SUNRISE && worldTime < GAME_DAYTIME) {
		return LIGHT_STATE_SUNRISE;
	} else if (worldTime >= GAME_DAYTIME && worldTime < GAME_SUNSET) {
		return LIGHT_STATE_DAY;
	} else if (worldTime >= GAME_SUNSET && worldTime < GAME_NIGHTTIME) {
		return LIGHT_STATE_SUNSET;
	}
	return LIGHT_STATE_NIGHT;
}

void Game::updateWorldTime()
{
	g_scheduler.addEvent(createSchedulerTask(EVENT_WORLDTIMEINTERVAL, [this]() { updateWorldTime(); }));
	time_t osTime = time(nullptr);
	struct tm timeInfo;
#if defined(_WIN32)
	localtime_s(&timeInfo, &osTime);
#else
	localtime_r(&osTime, &timeInfo);
#endif
	int16_t baseTime = static_cast<int16_t>((timeInfo.tm_sec + (timeInfo.tm_min * 60)) / 2.5f);
	worldTime = (baseTime + worldTimeOffset) % 1440;
	if (worldTime < 0) {
		worldTime += 1440;
	}

	LightState_t currentLightState = getLightState();
	if (currentLightState != lastLightState) {
		lastLightState = currentLightState;
		g_globalEvents->periodChange(currentLightState);
	}
}

void Game::setWorldTime(int16_t time)
{
	time_t osTime = std::time(nullptr);
	struct tm timeInfo;
#if defined(_WIN32)
	localtime_s(&timeInfo, &osTime);
#else
	localtime_r(&osTime, &timeInfo);
#endif
	int16_t baseTime = static_cast<int16_t>((timeInfo.tm_sec + (timeInfo.tm_min * 60)) / 2.5f);
	worldTimeOffset = (time - baseTime) % 1440;
	updateWorldTime();
}

namespace {
std::atomic<int64_t> g_shutdownHeartbeatMs{0};
}

int64_t shutdownWatchdogNowMs() noexcept
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int64_t shutdownWatchdogLastBeatMs() noexcept { return g_shutdownHeartbeatMs.load(std::memory_order_relaxed); }
void shutdownWatchdogBeat() noexcept { g_shutdownHeartbeatMs.store(shutdownWatchdogNowMs(), std::memory_order_relaxed); }

void Game::refreshWorldClaim()
{
	if (gameState == GAME_STATE_SHUTDOWN) {
		return;
	}
	if (worlds.refreshCurrentWorldClaim() == GameWorlds::ClaimState::Lost) {
		// Another process runs this world now: its lock was removed by hand while this one
		// still ran. Stop at once: the shutdown still saves the characters online here, but
		// no longer the world's own data (houses, global storages), which belong to the new
		// owner.
		worldClaimLost = true;
		LOG_ERROR("[World] Shutting down: world {} is now run by another process.", getCurrentWorldId());
		setGameState(GAME_STATE_SHUTDOWN);
		return;
	}
	g_scheduler.addEvent(createSchedulerTask(GameWorlds::WORLD_CLAIM_REFRESH_MS, [this]() { refreshWorldClaim(); }));
}

void Game::shutdown()
{
	LOG_INFO(">> Shutting down...");
	if (Lua::isCreatureUserdataCacheStatsEnabled()) {
		const auto stats = Lua::getCreatureUserdataCacheStats();
		const std::string summary =
		    fmt::format(">> Lua creature userdata cache: enabled={} hits={} misses={} stale={} inserts={}",
		                Lua::isCreatureUserdataCacheEnabled(), stats.hits, stats.misses, stats.stale, stats.inserts);
		// Explicitly requested counters: written to the console once, past its
		// level, because a SIGINT/SIGTERM shutdown raises it to CRITICAL first.
		if (isLoggerInitialized()) {
			g_logger().writeConsoleBlock([&summary]() { fmt::print("{}\n", summary); });
		}
	}

	{
		auto toRemove = getPlayers();
		for (const auto& player : toRemove) {
			if (!player->isRemoved()) {
				removeCreature(player.get(), true);
			}
		}
	}

	{
		std::vector<Monster*> toRemove;
		toRemove.reserve(monsters.size());
		for (auto& [id, monster] : monsters) {
			if (auto monsterRef = monster.lock()) {
				toRemove.push_back(monsterRef.get());
			}
		}
		for (Monster* monster : toRemove) {
			if (!monster->isRemoved()) {
				removeCreature(monster, false);
			}
		}
	}

	{
		std::vector<Npc*> toRemove;
		toRemove.reserve(npcs.size());
		for (auto& [id, npc] : npcs) {
			if (auto npcRef = npc.lock()) {
				toRemove.push_back(npcRef.get());
			}
		}
		for (Npc* npc : toRemove) {
			if (!npc->isRemoved()) {
				removeCreature(npc, false);
			}
		}
	}

	ScriptEnvironment::clearTempItems();
	cleanup();

	for (auto& checkCreatureList : checkCreatureLists) {
		for (const auto& creatureRef : checkCreatureList) {
			Creature* creature = creatureRef.get();
			if (Creature::isAlive(creature)) {
				creature->attackedCreature.reset();
				creature->followCreature.reset();
				creature->master.reset();
				creature->summons.clear();
			}
		}
	}

	for (auto& checkCreatureList : checkCreatureLists) {
		for (const auto& creatureRef : checkCreatureList) {
			Creature* creature = creatureRef.get();
			if (Creature::isAlive(creature)) {
				creature->inCheckCreaturesVector = false;
			}
		}
		checkCreatureList.clear();
	}

	map.spawns.clear();
	raids.clear();
	guilds.clear();

	cleanup();

	g_decay.clear();
	cleanup();

	g_scheduler.shutdown();
	g_databaseTasks.shutdown();
	g_unjustifiedKills.flush();
	g_dispatcher.shutdown();

#ifdef STATS_ENABLED
	g_stats.shutdown();
#endif

	if (auto manager = serviceManager.lock()) {
		manager->stop();
	}

	{
		std::unique_lock<std::shared_mutex> lock(creatureRefsMutex);
		creatureSharedRefs.clear();
	}

	Item::clearGlobalRegistry();

	OutputMessagePool::drainPool();

	LOG_INFO(">> Shutdown complete.");

	// Let the next process of this world start at once.
	worlds.releaseCurrentWorldClaim();
}

void Game::cleanup()
{
	// free memory
	ToReleaseCreatures.clear();
	ToReleaseCreatureSet.clear();

	ToReleaseItems.clear(); // shared_ptrs destroyed, items freed
}

void Game::ReleaseCreature(Creature* creature)
{
	if (auto creatureRef = getCreatureSharedRef(creature)) {
		ReleaseCreature(std::move(creatureRef));
	}
}

void Game::ReleaseCreature(std::shared_ptr<Creature> creature)
{
	if (!creature) {
		return;
	}

	if (ToReleaseCreatureSet.insert(creature.get()).second) {
		ToReleaseCreatures.push_back(std::move(creature));
	}
}

void Game::ReleaseItem(Item* item)
{
	if (auto itemRef = getItemSharedRef(item)) {
		ToReleaseItems.push_back(std::move(itemRef));
	}
}

void Game::ReleaseItem(std::shared_ptr<Item> item) { ToReleaseItems.push_back(std::move(item)); }

void Game::cleanupExpiredTradeItems()
{
	std::erase_if(tradeItems, [](const auto& entry) { return entry.first.expired(); });
}

void Game::eraseTradeItem(Item* item)
{
	if (!item) {
		return;
	}

	auto it = tradeItems.find(item->weak_from_this());
	if (it != tradeItems.end()) {
		tradeItems.erase(it);
	}
}

void Game::cleanupExpiredLootHighlightEvents()
{
	std::erase_if(lootHighlightEvents, [](const auto& entry) { return entry.first.expired(); });
}

bool Game::eraseLootHighlightEvent(const std::weak_ptr<Item>& corpse, uint32_t eventId)
{
	auto it = lootHighlightEvents.find(corpse);
	if (it == lootHighlightEvents.end() || it->second != eventId) {
		return false;
	}

	lootHighlightEvents.erase(it);
	return true;
}

void Game::broadcastMessage(std::string_view text, MessageClasses type) const
{
	LOG_INFO(fmt::format("> Broadcasted message: \"{}\".", text));
	for (const auto& player : getPlayers()) {
		player->sendTextMessage(type, text);
	}
}

void Game::updateCreatureWalkthrough(const Creature* creature)
{
	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		auto tmpPlayer = static_cast<Player*>(spectator.get());
		if (!tmpPlayer->compareInstance(creatureInstance)) {
			continue;
		}
		tmpPlayer->sendCreatureWalkthrough(creature, tmpPlayer->canWalkthroughEx(creature));
	}
}

void Game::updateKnownCreature(const Creature* creature)
{
	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendUpdateTileCreature(creature);
	}
}

void Game::updateCreatureEmblem(Creature* creature)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureEmblem(creature);
	}
}

void Game::updateCreatureIcon(const Player* spectator, const Creature* creature)
{
	if (!spectator || !creature) {
		return;
	}
	spectator->sendCreatureIcon(creature);
}

void Game::updateCreatureIcon(const Creature* creature)
{
	if (!creature) {
		return;
	}

	const Tile* tile = creature->getTile();
	if (!tile) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, tile->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureIcon(creature);
	}
}

void Game::updateCreatureEchoRaidVisual(const Creature* creature)
{
	if (!creature || !creature->getTile()) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* player = static_cast<Player*>(spectator.get());
		if (player->compareInstance(creatureInstance) && player->canSeeCreature(creature)) {
			player->sendCreatureEchoRaidVisual(creature);
		}
	}
}

void Game::updateCreatureSkull(const Creature* creature)
{
	// Allow influenced/fiendish monsters to show skull in any world type
	bool isForgeMonster = false;
	if (const Monster* monster = creature->getMonster()) {
		isForgeMonster = monster->isInfluenced() || monster->isFiendish();
	}

	if (!isForgeMonster && getWorldType() != WORLD_TYPE_PVP) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureSkull(creature);
	}
}

void Game::updateCreatureSquare(const Creature* creature)
{
	if (!creature) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);
	const uint32_t creatureInstance = creature->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* player = static_cast<Player*>(spectator.get());
		if (!player->compareInstance(creatureInstance) || !player->canSeeCreature(creature)) {
			continue;
		}

		const SquareColor_t color = player->getCreatureSquare(creature);
		if (color != SQ_COLOR_NONE) {
			player->sendCreatureSquare(creature, color);
		}
	}
}

void Game::updatePlayerShield(Player* player)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition(), true, true);
	const uint32_t creatureInstance = player->getInstanceID();
	for (const auto& spectator : spectators.players()) {
		Player* p = static_cast<Player*>(spectator.get());
		if (!p->compareInstance(creatureInstance)) {
			continue;
		}
		p->sendCreatureShield(player);
	}
}

void Game::loadMotdNum()
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery("SELECT `value` FROM `server_config` WHERE `config` = 'motd_num'");
	if (result) {
		motdNum = result->getNumber<uint32_t>("value");
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('motd_num', '0')");
	}

	result = db.storeQuery("SELECT UNHEX(`value`) AS `value` FROM `server_config` WHERE `config` = 'motd_hash'");
	if (result) {
		motdHash = result->getString("value");
		if (motdHash != transformToSHA1(getString(ConfigManager::MOTD))) {
			++motdNum;
		}
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('motd_hash', '')");
	}
}

void Game::saveMotdNum() const
{
	Database& db = Database::getInstance();
	db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = 'motd_num'", motdNum));
	db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = HEX('{:s}') WHERE `config` = 'motd_hash'",
	                            transformToSHA1(getString(ConfigManager::MOTD))));
}

void Game::checkPlayersRecord()
{
	const size_t playersOnline = getPlayersOnline();
	if (playersOnline > playersRecord) {
		uint32_t previousRecord = playersRecord;
		playersRecord = playersOnline;

		for (auto& it : g_globalEvents->getEventMap(GLOBALEVENT_RECORD)) {
			it.second.executeRecord(playersRecord, previousRecord);
		}
		updatePlayersRecord();
	}
}

void Game::updatePlayersRecord() const
{
	Database& db = Database::getInstance();
	db.executeQuery(
	    fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = 'players_record'", playersRecord));
}

void Game::loadPlayersRecord()
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery("SELECT `value` FROM `server_config` WHERE `config` = 'players_record'");
	if (result) {
		playersRecord = result->getNumber<uint32_t>("value");
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('players_record', '0')");
	}
}

bool Game::playerInviteToParty(uint32_t playerId, uint32_t invitedId, bool fromTeam)
{
	if (playerId == invitedId) {
		return false;
	}

	auto playerRef = getPlayerByID(playerId);

	Player* player = playerRef.get();
	if (!player) {
		return false;
	}

	auto invitedPlayerRef = getPlayerByID(invitedId);

	Player* invitedPlayer = invitedPlayerRef.get();
	if (!invitedPlayer || invitedPlayer->isInviting(player)) {
		return false;
	}

	if (invitedPlayer->getParty()) {
		player->sendTextMessage(MESSAGE_INFO_DESCR,
		                        fmt::format("{:s} is already in a party.", invitedPlayer->getName()));
		return false;
	}

	Party* party = player->getParty();
	if (!party) {
		Party::create(player);
		party = player->getParty();
	} else if (party->getLeader().get() != player) {
		return false;
	}

	// The Lua callback can dissolve the group and release its self owner.
	const auto partyRef = party->weak_from_this().lock();
	if (!partyRef) {
		return false;
	}
	if (!g_events->eventPartyOnInvite(party, invitedPlayer)) {
		if (party->empty()) {
			party->disband();
		}
		return false;
	}

	if (player->isRemoved() || invitedPlayer->isRemoved() || player->getParty() != party ||
	    party->getLeader().get() != player || invitedPlayer->getParty()) {
		return false;
	}
	return party->invitePlayer(*invitedPlayer, fromTeam);
}

void Game::playerJoinParty(uint32_t playerId, uint32_t leaderId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	auto leaderRef = getPlayerByID(leaderId);

	Player* leader = leaderRef.get();
	if (!leader || !leader->isInviting(player)) {
		return;
	}

	Party* party = leader->getParty();
	if (!party || party->getLeader().get() != leader) {
		return;
	}

	if (player->getParty()) {
		player->sendTextMessage(MESSAGE_INFO_DESCR, "You are already in a party.");
		return;
	}

	party->joinParty(*player);
}

void Game::playerRevokePartyInvitation(uint32_t playerId, uint32_t invitedId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Party* party = player->getParty();
	if (!party || party->getLeader().get() != player) {
		return;
	}

	auto invitedPlayerRef = getPlayerByID(invitedId);

	Player* invitedPlayer = invitedPlayerRef.get();
	if (!invitedPlayer || !player->isInviting(invitedPlayer)) {
		return;
	}

	party->revokeInvitation(*invitedPlayer);
}

void Game::playerPassPartyLeadership(uint32_t playerId, uint32_t newLeaderId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Party* party = player->getParty();
	if (!party || party->getLeader().get() != player) {
		return;
	}

	auto newLeaderRef = getPlayerByID(newLeaderId);

	Player* newLeader = newLeaderRef.get();
	if (!newLeader || !player->isPartner(newLeader)) {
		return;
	}

	party->passPartyLeadership(newLeader);
}

void Game::playerLeaveParty(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Party* party = player->getParty();
	if (!party || player->hasCondition(CONDITION_INFIGHT)) {
		return;
	}

	party->leaveParty(player);
}

void Game::playerEnableSharedPartyExperience(uint32_t playerId, bool sharedExpActive)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	Party* party = player->getParty();
	if (!party) {
		return;
	}

	if (player->hasCondition(CONDITION_INFIGHT) && player->getZone() != ZONE_PROTECTION) {
		player->sendCancelMessage("You cannot activate shared experience while in a fight.");
		return;
	}

	party->setSharedExperience(player, sharedExpActive);
}

void Game::sendGuildMotd(uint32_t playerId)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (const auto& guild = player->getGuild()) {
		player->sendChannelMessage("Message of the Day", guild->getMotd(), TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
	}
}

void Game::kickPlayer(uint32_t playerId, bool displayEffect)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	player->kickPlayer(displayEffect);
}

void Game::playerReportRuleViolation(uint32_t playerId, std::string_view targetName, uint8_t reportType,
                                     uint8_t reportReason, std::string_view comment, std::string_view translation)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	g_events->eventPlayerOnReportRuleViolation(player, targetName, reportType, reportReason, comment, translation);
}

void Game::playerReportBug(uint32_t playerId, std::string_view message)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	g_events->eventPlayerOnReportBug(player, message);
}

void Game::parsePlayerNetworkMessage(uint32_t playerId, uint8_t recvByte, NetworkMessage_ptr& msg)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	g_events->eventPlayerOnNetworkMessage(player, recvByte, msg);
}

void Game::parsePlayerExtendedOpcode(uint32_t playerId, uint8_t opcode, std::string_view buffer)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	for (CreatureEvent* creatureEvent : player->getCreatureEvents(CREATURE_EVENT_EXTENDED_OPCODE)) {
		creatureEvent->executeExtendedOpcode(player, opcode, buffer);
	}
}

bool Game::playerStartSpy(uint32_t godPlayerId, const std::string& targetName)
{
	auto godRef = getPlayerByID(godPlayerId);
	Player* god = godRef.get();
	if (!god || god->getAccountType() < ACCOUNT_TYPE_GOD) {
		return false;
	}

	auto targetRef = getPlayerByName(targetName);

	Player* target = targetRef.get();
	if (!target || target == god) {
		return false;
	}

	return g_spy.startSpy(god, target);
}

bool Game::playerStopSpy(uint32_t godPlayerId)
{
	auto godRef = getPlayerByID(godPlayerId);
	Player* god = godRef.get();
	if (!god) {
		return false;
	}

	return g_spy.stopSpy(god);
}

bool Game::playerSpyInventory(uint32_t godPlayerId, const std::string& targetName)
{
	auto godRef = getPlayerByID(godPlayerId);
	Player* god = godRef.get();
	if (!god || god->getAccountType() < ACCOUNT_TYPE_GOD) {
		return false;
	}

	auto targetRef = getPlayerByName(targetName);

	Player* target = targetRef.get();
	if (!target) {
		return false;
	}

	return g_spy.spyInventory(god, target);
}

bool Game::playerStopSpyInventory(uint32_t godPlayerId)
{
	auto godRef = getPlayerByID(godPlayerId);
	Player* god = godRef.get();
	if (!god) {
		return false;
	}

	return g_spy.stopSpyInventory(god);
}

void Game::forceAddCondition(uint32_t creatureId, Condition_ptr condition)
{
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (!creature) {
		return;
	}

	creature->addCondition(std::move(condition), true);
}

void Game::forceRemoveCondition(uint32_t creatureId, ConditionType_t type)
{
	auto creatureRef = getCreatureByIDShared(creatureId);
	Creature* creature = creatureRef.get();
	if (!creature) {
		return;
	}

	creature->removeCondition(type, true);
}

void Game::sendOfflineTrainingDialog(Player* player)
{
	if (!player) {
		return;
	}

	if (!player->hasModalWindowOpen(offlineTrainingWindow.id)) {
		player->sendModalWindow(offlineTrainingWindow);
	}
}

void Game::playerAnswerModalWindow(uint32_t playerId, uint32_t modalWindowId, uint8_t button, uint8_t choice)
{
	auto playerRef = getPlayerByID(playerId);
	Player* player = playerRef.get();
	if (!player) {
		return;
	}

	if (!player->hasModalWindowOpen(modalWindowId)) {
		return;
	}

	player->onModalWindowHandled(modalWindowId);

	// offline training, hard-coded
	if (modalWindowId == std::numeric_limits<uint32_t>::max()) {
		if (button != 1) {
			player->sendTextMessage(MESSAGE_EVENT_ADVANCE, "Offline training aborted.\nCome back when you feel tired.");
		}
	} else {
		for (auto creatureEvent : player->getCreatureEvents(CREATURE_EVENT_MODALWINDOW)) {
			creatureEvent->executeModalWindow(player, modalWindowId, button, choice);
		}
	}
}

void Game::addPlayer(Player* player)
{
	auto playerRef = getPlayerSharedByID(player->getID());
	if (!playerRef) {
		return;
	}

	const std::string& lowercase_name = asLowerCaseString(player->getName());
	
	{
		std::unique_lock<std::shared_mutex> lock(playersMutex);
		mappedPlayerNames[lowercase_name] = playerRef;
		mappedPlayerGuids[player->getGUID()] = playerRef;
		wildcardTree.insert(lowercase_name);
		players[player->getID()] = std::move(playerRef);
		playersOnline.store(players.size(), std::memory_order_relaxed);
	}
	
	checkPlayersRecord();
}

void Game::removePlayer(Player* player)
{
	// Spy cleanup: stop any spy sessions involving this player
	g_spy.onPlayerDisconnect(player->getID());

	const std::string& lowercase_name = asLowerCaseString(player->getName());
	
	{
		std::unique_lock<std::shared_mutex> lock(playersMutex);
		mappedPlayerNames.erase(lowercase_name);
		mappedPlayerGuids.erase(player->getGUID());
		wildcardTree.remove(lowercase_name);
		players.erase(player->getID());
		playersOnline.store(players.size(), std::memory_order_relaxed);
	}
	cleanupBrowseFields();
}

void Game::addNpc(Npc* npc)
{
	npcs[npc->getID()] = std::static_pointer_cast<Npc>(getCreatureSharedRef(npc));
	npcsOnline.store(npcs.size(), std::memory_order_relaxed);
}

void Game::removeNpc(Npc* npc)
{
	npcs.erase(npc->getID());
	npcsOnline.store(npcs.size(), std::memory_order_relaxed);
}

void Game::addMonster(Monster* monster)
{
	monsters[monster->getID()] = std::static_pointer_cast<Monster>(getCreatureSharedRef(monster));
	monstersOnline.store(monsters.size(), std::memory_order_relaxed);
}

void Game::removeMonster(Monster* monster)
{
	monsters.erase(monster->getID());
	monstersOnline.store(monsters.size(), std::memory_order_relaxed);
}

Guild_ptr Game::getGuild(uint32_t id) const
{
	auto it = guilds.find(id);
	if (it == guilds.end()) {
		return nullptr;
	}
	return it->second;
}

void Game::addGuild(Guild_ptr guild) 
{
  if (!guild) {
     return;
   }
   
	guilds[guild->getId()] = guild;
}

void Game::removeGuild(uint32_t guildId) { guilds.erase(guildId); }

void Game::internalRemoveItems(std::vector<std::shared_ptr<Item>> itemList, uint32_t amount, bool stackable)
{
	if (stackable) {
		for (const auto& item : itemList) {
			if (!item || item->isRemoved()) {
				continue;
			}
			if (item->getItemCount() > amount) {
				internalRemoveItem(item.get(), amount);
				break;
			} else {
				amount -= item->getItemCount();
				internalRemoveItem(item.get());
			}
		}
	} else {
		for (const auto& item : itemList) {
			if (!item || item->isRemoved()) {
				continue;
			}
			internalRemoveItem(item.get());
		}
	}
}

std::shared_ptr<BedItem> Game::getBedBySleeper(uint32_t guid)
{
	auto it = bedSleepersMap.find(guid);
	if (it == bedSleepersMap.end()) {
		return nullptr;
	}

	auto bed = it->second.lock();
	if (!bed) {
		bedSleepersMap.erase(it);
		return nullptr;
	}
	return bed;
}

void Game::setBedSleeper(BedItem* bed, uint32_t guid)
{
	if (!bed) {
		return;
	}

	auto bedItem = bed->weak_from_this().lock();
	if (!bedItem) {
		return;
	}

	bedSleepersMap[guid] = std::static_pointer_cast<BedItem>(bedItem);
}

void Game::removeBedSleeper(uint32_t guid)
{
	auto it = bedSleepersMap.find(guid);
	if (it != bedSleepersMap.end()) {
		bedSleepersMap.erase(it);
	}
}

Item* Game::getUniqueItem(uint16_t uniqueId)
{
	auto it = uniqueItems.find(uniqueId);
	if (it == uniqueItems.end()) {
		return nullptr;
	}

	auto item = it->second.lock();
	if (!item) {
		uniqueItems.erase(it);
		return nullptr;
	}
	return item.get();
}

bool Game::addUniqueItem(uint16_t uniqueId, Item* item)
{
	if (!item) {
		return false;
	}

	auto itemRef = item->weak_from_this();
	if (itemRef.expired()) {
		LOG_WARN(fmt::format("Unique id {} was not registered because the item is not shared-owned", uniqueId));
		return false;
	}

	auto result = uniqueItems.emplace(uniqueId, std::move(itemRef));
	if (!result.second) {
		LOG_WARN(fmt::format("Duplicate unique id: {}", uniqueId));
	}
	return result.second;
}

void Game::removeUniqueItem(uint16_t uniqueId)
{
	auto it = uniqueItems.find(uniqueId);
	if (it != uniqueItems.end()) {
		uniqueItems.erase(it);
	}
}

void Game::resetDamageTracking(uint32_t monsterId)
{
	rewardBossTracking.erase(monsterId);
}

bool Game::reload(ReloadTypes_t reloadType)
{
	switch (reloadType) {
		case RELOAD_TYPE_ACTIONS: {
			g_actions->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/actions", false, true);
			LOG_INFO("Actions reloaded successfully.");
			return true;
		}
		case RELOAD_TYPE_CHAT: {
			bool result = g_chat->load();
			if (result) LOG_INFO("Chat reloaded successfully.");
			return result;
		}
		case RELOAD_TYPE_CONFIG: {
			bool result = ConfigManager::load();
			if (result && !g_echoRaidManager.isEnabled()) {
				g_echoRaidManager.cleanupAll();
			}
			if (result) {
				Loyalty::onConfigReload();
				LOG_INFO("Config reloaded successfully.");
			}
			return result;
		}
		case RELOAD_TYPE_CREATURESCRIPTS: {
			g_creatureEvents->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/creaturescripts", false, true);
			g_creatureEvents->removeInvalidEvents();
			LOG_INFO("CreatureScripts reloaded successfully.");
			return true;
		}
		case RELOAD_TYPE_EVENTS: {
			bool result = g_events->load();
			if (result) LOG_INFO("Events reloaded successfully.");
			return result;
		}
		case RELOAD_TYPE_GLOBALEVENTS: {
			g_globalEvents->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/globalevents", false, true);
			LOG_INFO("GlobalEvents reloaded successfully.");
			return true;
		}
		case RELOAD_TYPE_ITEMS: {
			g_echoRaidManager.cleanupAll();
			for (const auto& player : getPlayers()) {
				player->reloadEquipmentStats();
			}
			bool result = Item::items.reload();
			if (result && g_echoRaidManager.isConfigured()) {
				result = g_echoRaidManager.configure(g_echoRaidManager.getConfig());
			}
			if (result) LOG_INFO("Items reloaded successfully.");
			for (const auto& player : getPlayers()) {
				player->applyEquipmentStats();
			}
			return result;
		}
		case RELOAD_TYPE_MONSTERS: {
			g_monsters.reload();
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("monsters", false, true);
			LOG_INFO("Monsters reloaded successfully.");
			return true;
		}
		case RELOAD_TYPE_OUTFITS: {
			// First, remove outfit attributes from all online players
			for (const auto& player : getPlayers()) {
				if (player->outfitAttributes) {
					const Outfit_t defaultOutfit = player->getDefaultOutfit();
					PlayerSex_t sex = player->getSex();
					uint32_t outfitId = Outfits::getInstance().getOutfitId(sex, defaultOutfit.lookType);
					if (outfitId != 0) {
						Outfits::getInstance().removeAttributes(player->getID(), outfitId, sex);
					}
					player->outfitAttributes = false;
				}
			}
			
			// Reload the outfit catalog
			bool result = Outfits::getInstance().reload();
			
			// Reapply outfit attributes to online players based on new catalog
			if (result) {
				for (const auto& player : getPlayers()) {
					const Outfit_t defaultOutfit = player->getDefaultOutfit();
					PlayerSex_t sex = player->getSex();
					if (defaultOutfit.lookAddons >= getInteger(ConfigManager::MAX_ADDON_ATTRIBUTES)) {
						const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(defaultOutfit.lookType, sex);
						if (outfit) {
							uint32_t outfitId = Outfits::getInstance().getOutfitId(sex, defaultOutfit.lookType);
							player->outfitAttributes = Outfits::getInstance().addAttributes(player->getID(), outfitId, sex);
						}
					}
				}
				LOG_INFO("Outfits reloaded successfully.");
			}
			
			return result;
		}
		case RELOAD_TYPE_MOUNTS: {
			bool result = mounts.reload();
			if (result) LOG_INFO("Mounts reloaded successfully.");
			return result;
		}
		case RELOAD_TYPE_MOVEMENTS: {
			g_moveEvents->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/movements", false, true);
			LOG_INFO("Movements reloaded successfully.");
			return true;
		}
		case RELOAD_TYPE_NPCS: {
			Npcs::reload();
			LOG_INFO("NPCs reloaded successfully.");
			return true;
		}

		case RELOAD_TYPE_RAIDS: {
			bool result = raids.reload() && raids.startup();
			if (result) LOG_INFO("Raids reloaded successfully.");
			return result;
		}

		case RELOAD_TYPE_SPELLS: {
			g_spells->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/spells", false, true);
			g_monsters.reload();
			g_scripts->loadScripts("monsters", false, true);
			LOG_INFO("Spells reloaded successfully.");
			return true;
		}

		case RELOAD_TYPE_TALKACTIONS: {
			g_talkActions->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/talkactions", false, true);
			LOG_INFO("TalkActions reloaded successfully.");
			return true;
		}

		case RELOAD_TYPE_WEAPONS: {
			g_weapons->clear(true);
			g_weapons->loadDefaults();
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts/weapons", false, true);
			LOG_INFO("Weapons reloaded successfully.");
			return true;
		}

		case RELOAD_TYPE_SCRIPTS: {
			g_actions->clear(true);
			g_creatureEvents->clear(true);
			g_moveEvents->clear(true);
			g_talkActions->clear(true);
			g_globalEvents->clear(true);
			g_weapons->clear(true);
			g_weapons->loadDefaults();
			g_spells->clear(true);
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts", false, true);
			if (!g_chat->load()) {
				LOG_ERROR("Failed to reload chat channels.");
				return false;
			}
			g_monsters.reload();
			g_scripts->loadScripts("monsters", false, true);
			g_creatureEvents->removeInvalidEvents();
			LOG_INFO("Scripts reloaded successfully.");
			return true;
		}

		default: {
			g_actions->clear(true);
			g_creatureEvents->clear(true);
			g_moveEvents->clear(true);
			g_talkActions->clear(true);
			g_globalEvents->clear(true);
			g_spells->clear(true);
			g_weapons->clear(true);
			
			g_spells->reload();
			g_monsters.reload();
			g_actions->reload();
			if (ConfigManager::load()) {
				Loyalty::onConfigReload();
			}
			g_creatureEvents->reload();
			g_moveEvents->reload();
			Npcs::reload();
			raids.reload() && raids.startup();
			g_talkActions->reload();
			Item::items.reload();
			g_weapons->reload();
			g_weapons->loadDefaults();
			mounts.reload();
			g_globalEvents->reload();
			g_events->load();
			g_scripts->clearLoadedFiles();
			g_scripts->loadScripts("scripts", false, true);
			if (!g_chat->load()) {
				LOG_ERROR("Failed to reload chat channels.");
				return false;
			}
			g_monsters.reload();
			g_scripts->loadScripts("monsters", false, true);
			g_creatureEvents->removeInvalidEvents();
			LOG_INFO("All reloaded successfully.");
			return true;
		}
	}
	return true;
}

uint16_t Game::storageWorldId() const { return isMultiWorldEnabled() ? getCurrentWorldId() : 1; }

void Game::loadGameStorageValues()
{
	Database& db = Database::getInstance();

	DBResult_ptr result;
	// Global storages belong to one world (world 1 when multi-world is off).
	if ((result = db.storeQuery(fmt::format("SELECT `key`, `value` FROM `game_storage` WHERE `world_id` = {:d}",
	                                        storageWorldId())))) {
		do {
			g_game.setStorageValue(result->getNumber<uint32_t>("key"), result->getNumber<int32_t>("value"));
		} while (result->next());
	}
}

bool Game::saveGameStorageValues() const
{
	if (!ownsWorldData()) {
		LOG_ERROR("[Game] Global storages not saved: another process runs this world now.");
		return false;
	}

	DBTransaction transaction;
	Database& db = Database::getInstance();

	if (!transaction.begin()) {
		return false;
	}

	// Only this world's rows: the other worlds keep their own global storages.
	const uint16_t worldId = storageWorldId();
	if (!db.executeQuery(fmt::format("DELETE FROM `game_storage` WHERE `world_id` = {:d}", worldId))) {
		return false;
	}

	DBInsert gameStorageQuery("INSERT INTO `game_storage` (`key`, `value`, `world_id`) VALUES");
	for (const auto& [key, value] : g_game.storageMap) {
		if (!gameStorageQuery.addRow(fmt::format("{:d}, {:d}, {:d}", key, value, worldId))) {
			return false;
		}
	}

	if (!gameStorageQuery.execute()) {
		return false;
	}

	return transaction.commit();
}

void Game::setStorageValue(uint32_t key, std::optional<int64_t> value)
{
	if (value && value.value() != -1) {
		storageMap.insert_or_assign(key, value.value());
	} else {
		storageMap.erase(key);
	}
}

std::optional<int64_t> Game::getStorageValue(uint32_t key) const
{
	auto it = storageMap.find(key);
	if (it == storageMap.end()) {
		return std::nullopt;
	}
	return std::make_optional(it->second);
}

std::vector<ObserverPtr<Player>> Game::getLiveCasters(std::string_view name) const
{
	std::vector<ObserverPtr<Player>> casters;
	for (const auto& player : getPlayers()) {
		if (player && player->client && player->client->isBroadcasting()) {
			if (name.empty() || caseInsensitiveContains(player->getName(), name)) {
				casters.push_back(player.get());
			}
		}
	}
	return casters;
}
