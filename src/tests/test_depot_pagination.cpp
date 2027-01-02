#include "../otpch.h"

#include "../container.h"
#include "../depotchest.h"
#include "../game.h"
#include "../inbox.h"
#include "../item.h"

#include "test_support.h"

namespace {

void ensureItemTypesLoaded()
{
	if (Item::items.size() != 0) {
		return;
	}
	const auto itemsPath = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
	                       "data/items/items.otb";
	CHECK(Item::items.loadFromOtb(itemsPath.string()));
}

struct Depot
{
	Depot()
	{
		ensureItemTypesLoaded();
		chest = std::make_shared<DepotChest>(ITEM_DEPOT);
		box = std::make_shared<DepotBox>(ITEM_DEPOT_BOX_1);
		chest->internalAddThing(box.get());
	}

	void fill(size_t count)
	{
		for (size_t i = 0; i < count; ++i) {
			auto item = Item::CreateItem(ITEM_BAG);
			CHECK(item != nullptr);
			box->internalAddThing(item.get());
		}
	}

	std::shared_ptr<DepotChest> chest;
	std::shared_ptr<DepotBox> box;
};

} // namespace

TEST_CASE(depot_box_accepts_items_past_its_first_page)
{
	Depot depot;
	CHECK(depot.box->hasPagination());
	depot.fill(depot.box->capacity());

	auto item = Item::CreateItem(ITEM_BAG);
	CHECK(depot.box->queryAdd(INDEX_WHEREEVER, *item, 1, 0) == RETURNVALUE_NOERROR);

	// An index on a later page must never make the item vanish.
	const size_t before = depot.box->size();
	depot.box->addThing(static_cast<int32_t>(depot.box->capacity()), item.get());
	CHECK(depot.box->size() == before + 1);
	CHECK(item->getParent() == depot.box.get());
}

TEST_CASE(depot_box_enforces_the_depot_wide_limit)
{
	Depot depot;
	depot.fill(40);
	// 40 items plus the box itself.
	depot.chest->setMaxDepotItems(41);

	auto item = Item::CreateItem(ITEM_BAG);
	CHECK(depot.box->queryAdd(INDEX_WHEREEVER, *item, 1, 0) == RETURNVALUE_DEPOTISFULL);
	CHECK(depot.box->queryAdd(INDEX_WHEREEVER, *item, 1, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);

	// Items that are already stored can still be rearranged in a full depot.
	auto stored = depot.box->getItemByIndex(39);
	CHECK(depot.box->queryAdd(INDEX_WHEREEVER, *stored, 1, 0) == RETURNVALUE_NOERROR);

	depot.chest->setMaxDepotItems(42);
	CHECK(depot.box->queryAdd(INDEX_WHEREEVER, *item, 1, 0) == RETURNVALUE_NOERROR);
}

TEST_CASE(depot_box_resolves_drop_targets_on_later_pages)
{
	Depot depot;
	depot.fill(depot.box->capacity() + 5);

	auto item = Item::CreateItem(ITEM_GOLD_COIN, 1);
	const int32_t targetIndex = static_cast<int32_t>(depot.box->capacity()) + 3;
	const auto target = depot.box->getItemByIndex(targetIndex);

	int32_t index = targetIndex;
	Item* destItem = nullptr;
	uint32_t flags = 0;
	CHECK(depot.box->queryDestination(index, *item, &destItem, flags, 0) == target->getContainer());
}

TEST_CASE(depot_box_reports_its_parent)
{
	Depot depot;
	CHECK(containerHasParent(depot.box.get()));
}


TEST_CASE(inbox_has_pages_and_keeps_its_delivery_rules)
{
	ensureItemTypesLoaded();
	auto inbox = std::make_shared<Inbox>(ITEM_INBOX);
	CHECK(inbox->hasPagination());

	for (size_t i = 0; i < inbox->capacity() + 5; ++i) {
		auto item = Item::CreateItem(ITEM_BAG);
		CHECK(inbox->queryAdd(INDEX_WHEREEVER, *item, 1, FLAG_NOLIMIT) == RETURNVALUE_NOERROR);
		inbox->addThing(INDEX_WHEREEVER, item.get());
	}
	CHECK(inbox->size() == inbox->capacity() + 5);
	CHECK(inbox->getItemByIndex(inbox->capacity() + 4) != nullptr);

	// Only deliveries may add items, paginated or not.
	auto item = Item::CreateItem(ITEM_BAG);
	CHECK(inbox->queryAdd(INDEX_WHEREEVER, *item, 1, 0) != RETURNVALUE_NOERROR);
}

TFS_TEST_MAIN()
