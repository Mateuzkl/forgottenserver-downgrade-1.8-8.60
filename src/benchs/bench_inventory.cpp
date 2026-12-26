// Cost of giving many items to a player with a shop open: time on the
// dispatcher and sale lists sent.
// Uses only interfaces older revisions also have, so both can be compared.

#include "../otpch.h"

#include "../configmanager.h"
#include "../container.h"
#include "../events.h"
#include "../game.h"
#include "../item.h"
#include "../logger.h"
#include "../npc.h"
#include "../outputmessage.h"
#include "../player.h"
#include "../protocolgame.h"
#include "../scriptmanager.h"
#include "../tile.h"
#include "../vocation.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>

extern Game g_game;
extern Vocations g_vocations;

struct ProtocolGameAuditTestAccess
{
	static void bind(ProtocolGame& protocol, const std::shared_ptr<Player>& player)
	{
		protocol.player = player;
		protocol.getCurrentBuffer() = std::make_shared<OutputMessage>();
	}
};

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
};

namespace {

constexpr uint16_t ITEM_SWORD = 3264;
constexpr int WARMUP = 50;
constexpr int SAMPLES = 400;

struct Scenario
{
	const char* name;
	int items;
	std::function<void(Container&)> fill;
};

void addBags(Container& parent, int bags, int itemsEach, int depth)
{
	for (int i = 0; i < bags; ++i) {
		auto bag = std::make_shared<Container>(ITEM_BAG, uint16_t{20});
		parent.internalAddThing(bag.get());
		if (depth > 1) {
			addBags(*bag, bags, itemsEach, depth - 1);
		}
		for (int n = 0; n < itemsEach && bag->size() < bag->capacity(); ++n) {
			bag->internalAddThing(Item::CreateItem(ITEM_SWORD).get());
		}
	}
}

size_t saleLists(const ProtocolGame& protocol)
{
	const auto& msg = const_cast<ProtocolGame&>(protocol).getCurrentBuffer();
	const uint8_t* bytes = msg->getBuffer() + NetworkMessage::INITIAL_BUFFER_POSITION;
	const uint16_t clientId = Item::items[ITEM_SWORD].id;
	size_t lists = 0;
	for (size_t i = 0; i + 9 <= msg->getLength(); ++i) {
		if (bytes[i] == 0x7B && bytes[i + 5] == 1 && bytes[i + 6] == (clientId & 0xFF) && bytes[i + 7] == (clientId >> 8)) {
			++lists;
			i += 8;
		}
	}
	return lists;
}

} // namespace

int main()
{
	std::filesystem::current_path(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path());
	if (!initLogger() || !ScriptingManager::getInstance().loadPreItems() ||
	    !Item::items.loadFromOtb("data/items/items.otb") || !Item::items.loadFromXml() || !g_vocations.loadFromXml()) {
		return 1;
	}
	Events events;
	g_events = &events;

	const std::vector<Scenario> scenarios{
	    {"small", 1, [](Container& bag) { bag.internalAddThing(Item::CreateItem(ITEM_SWORD).get()); }},
	    {"large, 19 bags with 10 items", 1, [](Container& bag) { addBags(bag, 19, 10, 1); }},
	    {"large, 19 bags with 10 items", 100, [](Container& bag) { addBags(bag, 19, 10, 1); }},
	    {"nested, 7 x 7 bags", 1, [](Container& bag) { addBags(bag, 7, 6, 2); }},
	    {"nested, 7 x 7 bags", 100, [](Container& bag) { addBags(bag, 7, 6, 2); }},
	    {"full, 19 full bags", 1, [](Container& bag) {
		     addBags(bag, 19, 20, 1);
		     bag.internalAddThing(Item::CreateItem(ITEM_SWORD).get());
	     }},
	};

	std::printf("%-32s %5s %10s %10s %6s\n", "inventory", "items", "median us", "p95 us", "lists");
	for (const Scenario& scenario : scenarios) {
		auto protocol = std::make_shared<ProtocolGame>(nullptr);
		auto player = std::make_shared<Player>(protocol);
		auto tile = std::make_shared<StaticTile>(920, 920, 7);
		auto npc = std::make_shared<Npc>("Bench merchant");
		player->setGroup(std::make_shared<Group>());
		player->setVocation(0);
		player->setCapacity(2000000000);
		PartyLifetimeTestAccess::add(player);
		ProtocolGameAuditTestAccess::bind(*protocol, player);
		tile->internalAddThing(player.get());

		std::vector<double> times;
		size_t lists = 0;
		std::shared_ptr<Container> backpack;
		std::chrono::steady_clock::time_point begin;
		int sample = 0;

		std::function<void()> start;
		std::function<void()> finish = [&] {
			const auto elapsed = std::chrono::steady_clock::now() - begin;
			if (sample >= WARMUP) {
				times.push_back(std::chrono::duration<double, std::micro>(elapsed).count());
			}
			lists = saleLists(*protocol);
			if (++sample == WARMUP + SAMPLES) {
				g_dispatcher.shutdown();
			} else {
				g_dispatcher.addTask([&] { start(); });
			}
		};
		start = [&] {
			player->setShopOwner(nullptr, -1, -1);
			for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
				if (Item* old = player->getInventoryItem(static_cast<slots_t>(slot))) {
					static_cast<Cylinder&>(*player).removeThing(old, 1);
				}
			}
			backpack = std::make_shared<Container>(ITEM_BAG, uint16_t{20});
			scenario.fill(*backpack);
			for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
				auto item = slot == CONST_SLOT_BACKPACK ? std::static_pointer_cast<Item>(backpack)
				                                        : Item::CreateItem(ITEM_SWORD);
				static_cast<Cylinder&>(*player).internalAddThing(slot, item.get());
			}
			player->setShopOwner(npc.get(), -1, -1);
			player->openShopWindow({ShopInfo(ITEM_SWORD, 0, 100, 25)});
			std::vector<std::shared_ptr<Item>> bought;
			for (int i = 0; i < scenario.items; ++i) {
				bought.push_back(Item::CreateItem(ITEM_SWORD));
			}
			ProtocolGameAuditTestAccess::bind(*protocol, player);

			begin = std::chrono::steady_clock::now();
			for (const auto& item : bought) {
				g_game.internalPlayerAddItem(player.get(), item.get(), false);
			}
			// Queued after anything the additions deferred, so that work is measured too.
			g_dispatcher.addTask([&] { finish(); });
		};

		g_dispatcher.start();
		g_dispatcher.addTask([&] { start(); });
		g_reactor.runLoop();
		OutputMessagePool::getInstance().removeProtocolFromAutosend(protocol);

		std::sort(times.begin(), times.end());
		std::printf("%-32s %5d %10.2f %10.2f %6zu\n", scenario.name, scenario.items, times[times.size() / 2],
		            times[times.size() * 95 / 100], lists);
		tile->removeThing(player.get(), 0);
		player->setParent(nullptr);
	}
	return 0;
}
