#include "../otpch.h"

#include "../container.h"
#include "../game.h"
#include "../item.h"
#include "../logger.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../thread_pool.h"
#include "../tile.h"
#include "../vocation.h"
#include "test_support.h"

#include <filesystem>

extern Game g_game;
extern Vocations g_vocations;

namespace {

constexpr uint16_t ITEM_SLIVER = 37109;
constexpr uint16_t ITEM_EXALTED_CORE = 37110;
constexpr uint16_t ITEM_FILLER_STONE = 3388; // non-stackable filler equipment/item

void ensureItemsLoaded()
{
	if (Item::items.size() != 0) {
		return;
	}

	CHECK(initLogger());
	g_threadPool.shutdown();
	const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
	std::filesystem::current_path(root);
	CHECK(ScriptingManager::getInstance().loadPreItems());
	CHECK(Item::items.loadFromOtb("data/items/items.otb"));
	CHECK(Item::items.loadFromXml());
	CHECK(g_vocations.loadFromXml());
}

struct PlacedPlayerFixture
{
	std::shared_ptr<StaticTile> tile;
	std::shared_ptr<Player> player;

	static uint16_t findGroundItemId()
	{
		static const uint16_t groundId = [] {
			for (size_t id = 1; id < Item::items.size(); ++id) {
				const auto& type = Item::items[id];
				if (type.id != 0 && type.isGroundTile() && !type.blockSolid && !type.blockPathFind) {
					return type.id;
				}
			}
			return uint16_t{0};
		}();
		CHECK(groundId != 0);
		return groundId;
	}

	explicit PlacedPlayerFixture(uint32_t capacityOz = 500000)
	{
		tile = std::make_shared<StaticTile>(1200, 1200, 7);
		auto ground = Item::CreateItem(findGroundItemId());
		CHECK(ground != nullptr);
		tile->internalAddThing(ground.get());

		player = std::make_shared<Player>(nullptr);
		player->setName("ForgeInventoryTester");
		player->setGroup(std::make_shared<Group>());
		CHECK(player->setVocation(0));
		player->setCapacity(capacityOz);
		player->setParent(tile.get());
		CHECK(player->getTile() == tile.get());
	}

	~PlacedPlayerFixture()
	{
		if (player) {
			player->setParent(nullptr);
		}
	}

	uint32_t tileItemCount(uint16_t itemId) const
	{
		uint32_t total = 0;
		const TileItemVector* items = tile->getItemList();
		if (!items) {
			return 0;
		}
		for (const auto& item : *items) {
			if (item && item->getID() == itemId) {
				total += item->getItemCount();
			}
		}
		return total;
	}
};

std::shared_ptr<Item> equipFullEquipmentSlots(Player& player, uint16_t backpackId = ITEM_BAG)
{
	auto backpack = Item::CreateItem(backpackId);
	CHECK(backpack != nullptr);
	CHECK(backpack->getContainer() != nullptr);

	// Occupy every non-backpack slot so general player inventory cannot spill into
	// empty hands or ammo slots during overflow tests.
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		if (slot == CONST_SLOT_BACKPACK) {
			static_cast<Cylinder&>(player).internalAddThing(slot, backpack.get());
		} else {
			auto filler = Item::CreateItem(ITEM_FILLER_STONE);
			CHECK(filler != nullptr);
			static_cast<Cylinder&>(player).internalAddThing(slot, filler.get());
		}
	}
	return backpack;
}

void fillRemainingSlots(Container& container, size_t leaveFree = 0)
{
	while (container.size() + leaveFree < container.capacity()) {
		auto filler = Item::CreateItem(ITEM_FILLER_STONE);
		CHECK(filler != nullptr);
		container.internalAddThing(filler.get());
	}
}

} // namespace

TEST_CASE(test_nearly_full_stack_no_floor_drop_when_dropOnMap_false)
{
	ensureItemsLoaded();
	const ItemType& sliverType = Item::items[ITEM_SLIVER];
	CHECK(sliverType.id == ITEM_SLIVER);
	CHECK(sliverType.stackable);
	const uint16_t stackSize = sliverType.stackSize;
	CHECK(stackSize >= 10);

	PlacedPlayerFixture fx;
	auto bag = equipFullEquipmentSlots(*fx.player);
	Container* container = bag->getContainer();

	// Leave exactly 1 slot containing a nearly full stack (stackSize - 2).
	auto existing = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
	CHECK(existing != nullptr);
	container->internalAddThing(existing.get());
	fillRemainingSlots(*container, 0);
	CHECK(container->size() == container->capacity());

	// Adding 3 slivers with dropOnMap=false MUST fail without dropping 1 on the tile
	// and without leaving the existing stack partially incremented to stackSize.
	auto addedStack = Item::CreateItem(ITEM_SLIVER, 3);
	CHECK(addedStack != nullptr);
	const ReturnValue ret = g_game.internalPlayerAddItem(fx.player.get(), addedStack.get(), false);
	CHECK(ret != RETURNVALUE_NOERROR);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>(stackSize - 2));

	// Exact integral helper must also reject with zero side effects.
	const ReturnValue exactRet = g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 3);
	CHECK(exactRet != RETURNVALUE_NOERROR);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>(stackSize - 2));
}

TEST_CASE(test_nearly_full_stack_with_traded_bag_never_drops_remainder_on_floor)
{
	ensureItemsLoaded();
	const uint16_t stackSize = Item::items[ITEM_SLIVER].stackSize;

	PlacedPlayerFixture fx;
	auto mainBag = equipFullEquipmentSlots(*fx.player);
	Container* container = mainBag->getContainer();

	// Slot 0: nearly full stack (room for 2). Slot 1: sub-bag currently locked in trade
	// (has free slots, so queryDestination skips it). All other slots full.
	auto existing = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
	auto tradedBag = Item::CreateItem(ITEM_BAG);
	CHECK(existing != nullptr);
	CHECK(tradedBag != nullptr);
	container->internalAddThing(existing.get());
	container->internalAddThing(tradedBag.get());
	fillRemainingSlots(*container, 0);

	fx.player->setTradeItem(tradedBag);

	// Player::queryMaxCount must ignore tradedBag and report room for only 2 slivers.
	auto probe = Item::CreateItem(ITEM_SLIVER, 3);
	uint32_t maxCount = 0;
	CHECK(static_cast<const Cylinder&>(*fx.player).queryMaxCount(INDEX_WHEREEVER, *probe, 3, maxCount, 0) ==
	      RETURNVALUE_NOTENOUGHROOM);
	CHECK(maxCount == 2);

	// Both internalPlayerAddItem(..., false) and internalPlayerAddItemsExact must fail cleanly.
	CHECK(g_game.internalPlayerAddItem(fx.player.get(), probe.get(), false) != RETURNVALUE_NOERROR);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>(stackSize - 2));

	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 3) == RETURNVALUE_NOTENOUGHROOM);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>(stackSize - 2));

	// Adding 2 slivers (exact remaining capacity in the existing stack) must succeed cleanly.
	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 2) == RETURNVALUE_NOERROR);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == stackSize);

	fx.player->setTradeItem(nullptr);
}

TEST_CASE(test_completely_full_inventory_and_multi_stack_partial_rejection)
{
	ensureItemsLoaded();
	const uint16_t stackSize = Item::items[ITEM_SLIVER].stackSize;

	PlacedPlayerFixture fx;
	auto bag = equipFullEquipmentSlots(*fx.player);
	Container* container = bag->getContainer();

	// Completely full inventory: reject 1 sliver with zero floor drops.
	fillRemainingSlots(*container, 0);
	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 1) == RETURNVALUE_NOTENOUGHROOM);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 0);

	// Free exactly 1 slot: room for 1 full stack, NOT stackSize + 10.
	CHECK(g_game.internalRemoveItem(container->getItemByIndex(0).get()) == RETURNVALUE_NOERROR);
	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, static_cast<uint32_t>(stackSize) + 10) ==
	      RETURNVALUE_NOTENOUGHROOM);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 0);

	// Exact fit of 1 full stack succeeds cleanly.
	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, stackSize) == RETURNVALUE_NOERROR);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == stackSize);
}

TEST_CASE(test_insufficient_capacity_rejected_without_partial_insert_or_floor_drop)
{
	ensureItemsLoaded();
	const uint32_t sliverWeight = Item::items[ITEM_SLIVER].weight;
	CHECK(sliverWeight > 0);

	PlacedPlayerFixture fx;
	auto bag = equipFullEquipmentSlots(*fx.player);
	fx.player->postAddNotification(bag.get(), nullptr, CONST_SLOT_BACKPACK, LINK_TOPPARENT);

	// Set total capacity so free capacity fits only 2 slivers, not 3.
	const uint32_t currentWeight = fx.player->getCapacity() - fx.player->getFreeCapacity();
	fx.player->setCapacity(currentWeight + sliverWeight * 2);
	CHECK(fx.player->getFreeCapacity() == sliverWeight * 2);

	const ReturnValue ret = g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 3);
	CHECK(ret == RETURNVALUE_NOTENOUGHCAPACITY);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 0);

	// Exact capacity for 2 slivers succeeds.
	CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 2) == RETURNVALUE_NOERROR);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 2);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
}

TEST_CASE(test_dropOnMap_true_preserves_legacy_floor_fallback)
{
	ensureItemsLoaded();
	PlacedPlayerFixture fx;
	auto bag = equipFullEquipmentSlots(*fx.player);
	fillRemainingSlots(*bag->getContainer(), 0);

	auto item = Item::CreateItem(ITEM_SLIVER, 3);
	CHECK(g_game.internalPlayerAddItem(fx.player.get(), item.get(), true) == RETURNVALUE_NOERROR);
	CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 0);
	CHECK(fx.tileItemCount(ITEM_SLIVER) == 3);
}

TEST_CASE(test_two_partial_stacks_propagate_nested_remainder_safely)
{
	ensureItemsLoaded();
	const uint16_t stackSize = Item::items[ITEM_SLIVER].stackSize;
	CHECK(stackSize >= 10);

	// Case 1: dropOnMap=false across two nearly full stacks (room for 2 + 2 = 4) when adding 5.
	// Must NOT drop 1 on the floor and must roll back BOTH stacks to stackSize - 2.
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		Container* container = bag->getContainer();

		auto stackA = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		auto stackB = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		container->internalAddThing(stackA.get());
		container->internalAddThing(stackB.get());
		fillRemainingSlots(*container, 0);

		auto added = Item::CreateItem(ITEM_SLIVER, 5);
		CHECK(g_game.internalPlayerAddItem(fx.player.get(), added.get(), false) == RETURNVALUE_NOTENOUGHROOM);
		CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>((stackSize - 2) * 2));
	}

	// Case 2: Exact fit of 4 across two nearly full stacks (room for 2 + 2 = 4) exercises
	// recursive remainder merging across both stacks with zero floor drops.
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		Container* container = bag->getContainer();

		auto stackA = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		auto stackB = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		container->internalAddThing(stackA.get());
		container->internalAddThing(stackB.get());
		fillRemainingSlots(*container, 0);

		CHECK(g_game.internalPlayerAddItemsExact(fx.player.get(), ITEM_SLIVER, 4) == RETURNVALUE_NOERROR);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == static_cast<uint32_t>(stackSize) * 2);
		CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
	}

	// Case 3: dropOnMap=true across two nearly full stacks (room for 4) when adding 5
	// preserves total item conservation without silently dropping items.
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		Container* container = bag->getContainer();

		auto stackA = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		auto stackB = Item::CreateItem(ITEM_SLIVER, static_cast<uint16_t>(stackSize - 2));
		container->internalAddThing(stackA.get());
		container->internalAddThing(stackB.get());
		fillRemainingSlots(*container, 0);

		const uint32_t before = fx.player->getItemTypeCount(ITEM_SLIVER);
		auto added = Item::CreateItem(ITEM_SLIVER, 5);
		CHECK(g_game.internalPlayerAddItem(fx.player.get(), added.get(), true) == RETURNVALUE_NOERROR);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) + fx.tileItemCount(ITEM_SLIVER) == before + 5);
		CHECK(fx.tileItemCount(ITEM_SLIVER) > 0);
	}
}

TEST_CASE(test_exchange_items_exact_frees_slot_and_rolls_back_on_overflow)
{
	ensureItemsLoaded();

	// Case 1: Full bag with exactly 50 slivers in one slot -> removing 50 frees the slot
	// so 1 Exalted Core fits cleanly with zero floor drops.
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		Container* container = bag->getContainer();

		auto slivers = Item::CreateItem(ITEM_SLIVER, 50);
		container->internalAddThing(slivers.get());
		fillRemainingSlots(*container, 0);

		const ReturnValue ret = g_game.internalPlayerExchangeItemsExact(
		    fx.player.get(), ITEM_SLIVER, 50, ITEM_EXALTED_CORE, 1);
		CHECK(ret == RETURNVALUE_NOERROR);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 0);
		CHECK(fx.player->getItemTypeCount(ITEM_EXALTED_CORE) == 1);
		CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
		CHECK(fx.tileItemCount(ITEM_EXALTED_CORE) == 0);
	}

	// Case 2: Full bag with 60 slivers in one slot -> removing 50 leaves 10 in that slot,
	// so Exalted Core has no room -> MUST fail and restore all 60 slivers cleanly!
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		Container* container = bag->getContainer();

		auto slivers = Item::CreateItem(ITEM_SLIVER, 60);
		container->internalAddThing(slivers.get());
		fillRemainingSlots(*container, 0);
		fx.player->postAddNotification(bag.get(), nullptr, CONST_SLOT_BACKPACK, LINK_TOPPARENT);
		const uint32_t freeCapBefore = fx.player->getFreeCapacity();

		const ReturnValue ret = g_game.internalPlayerExchangeItemsExact(
		    fx.player.get(), ITEM_SLIVER, 50, ITEM_EXALTED_CORE, 1);
		CHECK(ret == RETURNVALUE_NOTENOUGHROOM);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 60);
		CHECK(fx.player->getItemTypeCount(ITEM_EXALTED_CORE) == 0);
		CHECK(fx.tileItemCount(ITEM_SLIVER) == 0);
		CHECK(fx.tileItemCount(ITEM_EXALTED_CORE) == 0);
		CHECK(fx.player->getFreeCapacity() == freeCapBefore);
	}

	// Case 3: Insufficient slivers fails with zero mutations.
	{
		PlacedPlayerFixture fx;
		auto bag = equipFullEquipmentSlots(*fx.player);
		bag->getContainer()->internalAddThing(Item::CreateItem(ITEM_SLIVER, 49).get());

		const ReturnValue ret = g_game.internalPlayerExchangeItemsExact(
		    fx.player.get(), ITEM_SLIVER, 50, ITEM_EXALTED_CORE, 1);
		CHECK(ret == RETURNVALUE_NOTPOSSIBLE);
		CHECK(fx.player->getItemTypeCount(ITEM_SLIVER) == 49);
		CHECK(fx.player->getItemTypeCount(ITEM_EXALTED_CORE) == 0);
	}
}

TFS_TEST_MAIN()
