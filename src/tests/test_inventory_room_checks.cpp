// Player::queryMaxCount answers "does this amount fit?". It must stop looking
// once it does, and still report the exact room left when it does not. Many
// changes in one task must produce a single sale list with the final counts.

#include "../otpch.h"

#include "../configmanager.h"
#include "../container.h"
#include "../events.h"
#include "../game.h"
#include "../item.h"
#include "../logger.h"
#include "../npc.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../tile.h"
#include "../vocation.h"
#include "protocolgame_audit_support.h"
#include "../reactor.h"
#include "test_support.h"

#include <filesystem>
#include <random>

extern Game g_game;
extern Vocations g_vocations;

struct PartyLifetimeTestAccess
{
	static void add(const std::shared_ptr<Player>& player)
	{
		player->setID();
		std::unique_lock lock(g_game.creatureRefsMutex);
		g_game.creatureSharedRefs[player->getID()] = player;
		std::unique_lock playersLock(g_game.playersMutex);
		g_game.players[player->getID()] = player;
	}
	static void remove(const Player& player)
	{
		std::unique_lock lock(g_game.creatureRefsMutex);
		g_game.creatureSharedRefs.erase(player.getID());
		std::unique_lock playersLock(g_game.playersMutex);
		g_game.players.erase(player.getID());
	}
};

namespace {

constexpr uint16_t ITEM_SWORD = 3264;
constexpr uint16_t ITEM_GOLD = 3031;

void ensureItemsLoaded()
{
	if (Item::items.size() != 0) {
		return;
	}
	CHECK(initLogger());
	std::filesystem::current_path(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path());
	CHECK(ScriptingManager::getInstance().loadPreItems());
	CHECK(Item::items.loadFromOtb("data/items/items.otb"));
	CHECK(Item::items.loadFromXml());
	CHECK(g_vocations.loadFromXml());
	CHECK(!Item::items[ITEM_SWORD].stackable && Item::items[ITEM_GOLD].stackable);
}

// Room checks of a stack ask each container once per partial stack of the same item it holds.
int visited = 0;

struct CountingBag final : Container
{
	explicit CountingBag(uint16_t slots) : Container(ITEM_BAG, slots) {}
	ReturnValue queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags,
	                     Creature* actor = nullptr) const override
	{
		++visited;
		return Container::queryAdd(index, thing, count, flags, actor);
	}
};

struct Fixture
{
	Events* previousEvents = g_events;
	Events events;
	std::shared_ptr<ProtocolGame> protocol = std::make_shared<ProtocolGame>(nullptr);
	std::shared_ptr<Player> player = std::make_shared<Player>(protocol);
	std::shared_ptr<StaticTile> tile = std::make_shared<StaticTile>(910, 910, 7);
	std::shared_ptr<Npc> npc = std::make_shared<Npc>("Room check merchant");
	std::shared_ptr<CountingBag> backpack = std::make_shared<CountingBag>(20);

	Fixture()
	{
		ensureItemsLoaded();
		g_events = &events;
		player->setGroup(std::make_shared<Group>());
		CHECK(player->setVocation(0));
		player->setCapacity(100000000);
		PartyLifetimeTestAccess::add(player);
		tile->internalAddThing(player.get());
		ProtocolGameAuditTestAccess::bind(*protocol, player);
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			auto item = slot == CONST_SLOT_BACKPACK ? std::static_pointer_cast<Item>(backpack)
			                                        : Item::CreateItem(ITEM_SWORD);
			static_cast<Cylinder&>(*player).internalAddThing(slot, item.get());
		}
		visited = 0;
	}
	~Fixture()
	{
		player->setShopOwner(nullptr, -1, -1);
		OutputMessagePool::getInstance().removeProtocolFromAutosend(protocol);
		tile->removeThing(player.get(), 0);
		player->setParent(nullptr);
		ProtocolGameAuditTestAccess::bind(*protocol, nullptr);
		PartyLifetimeTestAccess::remove(*player);
		g_events = previousEvents;
	}

	std::pair<ReturnValue, uint32_t> room(const Item& item, uint32_t count, uint32_t flags = 0) const
	{
		uint32_t max = 0;
		const ReturnValue ret =
		    static_cast<const Cylinder&>(*player).queryMaxCount(INDEX_WHEREEVER, item, count, max, flags);
		return {ret, max};
	}

	void openShop()
	{
		player->setShopOwner(npc.get(), -1, -1);
		player->openShopWindow({ShopInfo(ITEM_SWORD, 0, 100, 25)});
	}
	void clearOutput() { protocol->getCurrentBuffer() = std::make_shared<OutputMessage>(); }
	// Sale lists of a legacy client with one sellable item: opcode, 32-bit money, size, item id, 8-bit count.
	std::vector<uint8_t> saleCounts() const
	{
		const auto& msg = protocol->getCurrentBuffer();
		const uint8_t* bytes = msg->getBuffer() + NetworkMessage::INITIAL_BUFFER_POSITION;
		const uint16_t clientId = Item::items[ITEM_SWORD].id;
		std::vector<uint8_t> counts;
		for (size_t i = 0; i + 9 <= msg->getLength(); ++i) {
			if (bytes[i] == 0x7B && bytes[i + 5] == 1 && bytes[i + 6] == (clientId & 0xFF) &&
			    bytes[i + 7] == (clientId >> 8)) {
				counts.push_back(bytes[i + 8]);
				i += 8;
			}
		}
		return counts;
	}
};

// Runs each step as its own dispatcher task, after whatever the previous one scheduled.
void onDispatcher(std::vector<std::function<void()>> steps)
{
	g_dispatcher.start();
	std::exception_ptr failure;
	size_t done = 0;
	std::function<void()> next = [&] {
		try {
			steps[done]();
		} catch (...) {
			failure = std::current_exception();
		}
		if (failure || ++done == steps.size()) {
			g_dispatcher.shutdown();
			return;
		}
		g_dispatcher.addTask([&] { next(); });
	};
	g_dispatcher.addTask([&] { next(); });
	g_reactor.runLoop();
	if (failure) {
		std::rethrow_exception(failure);
	}
	CHECK(done == steps.size());
}

} // namespace

TEST_CASE(room_check_stops_at_the_first_container_with_enough_space)
{
	Fixture f;
	const uint16_t stack = Item::items[ITEM_GOLD].stackSize;
	// Twenty full containers, each with one coin missing in its only stack.
	std::vector<std::shared_ptr<CountingBag>> bags;
	f.backpack->internalAddThing(Item::CreateItem(ITEM_GOLD, stack - 1).get());
	for (int i = 0; i < 19; ++i) {
		bags.push_back(std::make_shared<CountingBag>(1));
		bags.back()->internalAddThing(Item::CreateItem(ITEM_GOLD, stack - 1).get());
		f.backpack->internalAddThing(bags.back().get());
	}
	CHECK(f.backpack->size() == f.backpack->capacity());
	auto gold = Item::CreateItem(ITEM_GOLD, 1);

	for (uint32_t count : {1u, 2u, 15u}) {
		visited = 0;
		CHECK(f.room(*gold, count) == std::pair(RETURNVALUE_NOERROR, count));
		CHECK(visited == static_cast<int>(count));
	}

	// It does not fit: everything is counted and the exact room is reported.
	visited = 0;
	CHECK(f.room(*gold, 50) == std::pair(RETURNVALUE_NOTENOUGHROOM, uint32_t{20}));
	CHECK(visited == 20);
}

TEST_CASE(answers_match_an_exhaustive_count_for_random_inventories)
{
	std::mt19937 random(20261226);
	auto pick = [&](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
	ensureItemsLoaded();
	const uint32_t stack = Item::items[ITEM_GOLD].stackSize;

	for (int round = 0; round < 300; ++round) {
		Fixture f;
		std::vector<std::shared_ptr<CountingBag>> bags{f.backpack};
		uint32_t freeSlots = 0;
		uint32_t stackRoom = 0;
		for (int i = pick(0, 12); i > 0; --i) {
			auto& parent = bags[pick(0, static_cast<int>(bags.size()) - 1)];
			if (parent->size() < parent->capacity()) {
				auto bag = std::make_shared<CountingBag>(pick(1, 8));
				parent->internalAddThing(bag.get());
				bags.push_back(bag);
			}
		}
		for (const auto& bag : bags) {
			for (int i = pick(0, static_cast<int>(bag->capacity() - bag->size())); i > 0; --i) {
				if (pick(0, 1) == 0) {
					bag->internalAddThing(Item::CreateItem(ITEM_SWORD).get());
				} else {
					const auto count = static_cast<uint16_t>(pick(1, static_cast<int>(stack)));
					bag->internalAddThing(Item::CreateItem(ITEM_GOLD, count).get());
					stackRoom += stack - count;
				}
			}
			freeSlots += bag->capacity() - bag->size();
		}

		auto sword = Item::CreateItem(ITEM_SWORD);
		auto gold = Item::CreateItem(ITEM_GOLD, 1);
		const uint32_t goldRoom = freeSlots * stack + stackRoom;
		for (const auto& [item, room] : {std::pair{sword, freeSlots}, std::pair{gold, goldRoom}}) {
			for (uint32_t count : {0u, 1u, 2u, room / 2, room, room + 1, room + 500}) {
				const auto [ret, max] = f.room(*item, count);
				if (count <= room) {
					CHECK(ret == RETURNVALUE_NOERROR);
					CHECK(max >= count && max <= room);
					CHECK(count != 0 || (max == 0) == (room == 0));
				} else {
					CHECK(ret == RETURNVALUE_NOTENOUGHROOM);
					CHECK(max == room);
				}
			}
		}
	}
}

TEST_CASE(missing_capacity_is_told_apart_from_missing_room)
{
	Fixture f;
	auto sword = Item::CreateItem(ITEM_SWORD);
	const uint32_t carried = f.player->getCapacity() - f.player->getFreeCapacity();
	f.player->setCapacity(carried + sword->getWeight() * 3);

	CHECK(f.room(*sword, 3).first == RETURNVALUE_NOERROR);
	CHECK(f.room(*sword, 5) == std::pair(RETURNVALUE_NOTENOUGHCAPACITY, uint32_t{3}));
	CHECK(f.room(*sword, 21) == std::pair(RETURNVALUE_NOTENOUGHROOM, uint32_t{3}));
	CHECK(f.room(*sword, 20, FLAG_NOLIMIT).first == RETURNVALUE_NOERROR);
}

TEST_CASE(offered_bag_is_never_used_as_room)
{
	Fixture f;
	auto offered = std::make_shared<CountingBag>(20);
	auto child = std::make_shared<CountingBag>(20);
	offered->internalAddThing(child.get());
	f.backpack->internalAddThing(offered.get());
	while (f.backpack->size() < f.backpack->capacity()) {
		f.backpack->internalAddThing(Item::CreateItem(ITEM_SWORD).get());
	}
	auto sword = Item::CreateItem(ITEM_SWORD);
	CHECK(f.room(*sword, 1).first == RETURNVALUE_NOERROR);
	f.player->setTradeItem(offered);
	CHECK(f.room(*sword, 1) == std::pair(RETURNVALUE_NOTENOUGHROOM, uint32_t{0}));
	f.player->setTradeItem(nullptr);
}

TEST_CASE(partial_and_whole_stack_moves_keep_their_amounts)
{
	Fixture f;
	const uint16_t stack = Item::items[ITEM_GOLD].stackSize;
	while (f.backpack->size() + 1 < f.backpack->capacity()) {
		f.backpack->internalAddThing(Item::CreateItem(ITEM_SWORD).get());
	}
	auto held = Item::CreateItem(ITEM_GOLD, stack - 10);
	f.backpack->internalAddThing(held.get());
	auto ground = Item::CreateItem(ITEM_GOLD, 40);
	f.tile->internalAddThing(ground.get());

	g_game.internalMoveItem(f.tile.get(), f.player.get(), INDEX_WHEREEVER, ground.get(), 40, nullptr);
	CHECK(f.player->getItemTypeCount(ITEM_GOLD) == stack);
	CHECK(ground->getItemCount() == 30 && ground->getParent() == f.tile.get());

	CHECK(g_game.internalRemoveItem(held.get(), 30) == RETURNVALUE_NOERROR);
	CHECK(g_game.internalMoveItem(f.tile.get(), f.player.get(), INDEX_WHEREEVER, ground.get(), 30, nullptr) ==
	      RETURNVALUE_NOERROR);
	CHECK(f.player->getItemTypeCount(ITEM_GOLD) == stack);
	CHECK(ground->isRemoved());
}

TEST_CASE(many_changes_in_one_task_send_one_final_sale_list)
{
	std::unique_ptr<Fixture> f;
	onDispatcher({
	    [&] {
		    f = std::make_unique<Fixture>();
		    f->openShop();
		    CHECK(f->saleCounts() == std::vector<uint8_t>{9}); // the window opens with its list right away
		    f->clearOutput();
		    for (int i = 0; i < 15; ++i) {
			    CHECK(g_game.internalPlayerAddItem(f->player.get(), Item::CreateItem(ITEM_SWORD).get(), false) ==
			          RETURNVALUE_NOERROR);
		    }
		    CHECK(g_game.internalRemoveItem(f->backpack->getItemByIndex(0).get()) == RETURNVALUE_NOERROR);
		    CHECK(f->saleCounts().empty());
	    },
	    [&] {
		    CHECK(f->saleCounts() == std::vector<uint8_t>{23});
		    f->clearOutput();
		    // A list sent right away replaces the pending one.
		    CHECK(g_game.internalRemoveItem(f->backpack->getItemByIndex(0).get()) == RETURNVALUE_NOERROR);
		    f->player->sendSaleItemList();
		    CHECK(f->saleCounts() == std::vector<uint8_t>{22});
	    },
	    [&] {
		    CHECK(f->saleCounts() == std::vector<uint8_t>{22});
		    f.reset();
	    },
	});
}

TEST_CASE(pending_sale_list_is_dropped_with_its_shop_npc_or_player)
{
	std::unique_ptr<Fixture> f;
	auto change = [&] {
		f->openShop();
		f->clearOutput();
		CHECK(g_game.internalRemoveItem(f->backpack->getItemByIndex(0).get()) == RETURNVALUE_NOERROR);
	};
	auto silent = [&] { CHECK(f->saleCounts().empty()); };
	onDispatcher({
	    [&] {
		    f = std::make_unique<Fixture>();
		    for (int i = 0; i < 10; ++i) {
			    f->backpack->internalAddThing(Item::CreateItem(ITEM_SWORD).get());
		    }
		    change();
		    f->player->setShopOwner(nullptr, -1, -1); // closed, as closeShopWindow leaves it
	    },
	    [&] {
		    silent();
		    change();
		    f->npc.reset(); // the merchant is gone
	    },
	    [&] {
		    silent();
		    f->npc = std::make_shared<Npc>("Another merchant");
		    change();
		    PartyLifetimeTestAccess::remove(*f->player); // logged out
	    },
	    [&] {
		    silent();
		    PartyLifetimeTestAccess::add(f->player);
		    f.reset();
	    },
	});
}

// Debug builds check that the game runs on the dispatcher thread.
struct TaskReactorTestAccess
{
	TaskReactorTestAccess() { TaskReactor::currentReactor = &g_reactor; }
	~TaskReactorTestAccess() { TaskReactor::currentReactor = nullptr; }
};

int main()
{
	const TaskReactorTestAccess onDispatcher;
	return ::tfs::tests::run();
}
