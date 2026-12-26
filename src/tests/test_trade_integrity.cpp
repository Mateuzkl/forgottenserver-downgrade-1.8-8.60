// A pending trade must close for both sides as soon as an offered item, or
// anything inside an offered container, is changed by a script or by the
// engine. The buyer accepts what it saw, never what the item became later.

#include "../otpch.h"

#include "../configmanager.h"
#include "../container.h"
#include "../events.h"
#include "../game.h"
#include "../imbuement.h"
#include "../item.h"
#include "../logger.h"
#include "../luascript.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../tile.h"
#include "../vocation.h"
#include "protocolgame_audit_support.h"
#include "../reactor.h"
#include "test_support.h"

#include <filesystem>

extern Game g_game;
extern LuaEnvironment g_luaEnvironment;
extern Vocations g_vocations;

struct TradeIntegrityTestAccess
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
	static size_t offers() { return g_game.tradeItems.size(); }
	static void acceptHook(Events& events, const char* code)
	{
		CHECK(luaL_dostring(events.scriptInterface.getLuaState(), code) == LUA_OK);
		events.info.playerOnTradeAccept = events.scriptInterface.getEvent("auditOnTradeAccept");
		CHECK(events.info.playerOnTradeAccept != -1);
	}
};

namespace {

constexpr uint16_t ITEM_SWORD = 3264;
constexpr uint16_t ITEM_AXE = 3274;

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
}

// Counts its cancellations and can act on the world while being cancelled.
struct ProbeItem final : Item
{
	using Item::Item;
	int cancelled = 0;
	std::function<void(Item*)> onCancel;
	void onTradeEvent(TradeEvents_t event, Player*) override
	{
		if (event == ON_TRADE_CANCEL) {
			++cancelled;
			if (onCancel) {
				onCancel(this);
			}
		}
	}
};

struct Trader
{
	std::shared_ptr<ProtocolGame> protocol = std::make_shared<ProtocolGame>(nullptr);
	std::shared_ptr<Player> player = std::make_shared<Player>(protocol);

	void clear() { protocol->getCurrentBuffer() = std::make_shared<OutputMessage>(); }
	// Trade notifications: the "Trade cancelled." text immediately followed by the close opcode.
	int cancelNotices() const
	{
		const auto& msg = protocol->getCurrentBuffer();
		const std::string_view bytes(
		    reinterpret_cast<const char*>(msg->getBuffer()) + NetworkMessage::INITIAL_BUFFER_POSITION, msg->getLength());
		const std::string notice = std::string("Trade cancelled.") + '\x7F';
		int count = 0;
		for (size_t at = bytes.find(notice); at != std::string_view::npos; at = bytes.find(notice, at + 1)) {
			++count;
		}
		return count;
	}
};

struct Fixture
{
	const bool itemsLoaded = (ensureItemsLoaded(), true); // before the items below
	Events* previousEvents = g_events;
	bool previousImbuements = ConfigManager::getBoolean(ConfigManager::IMBUEMENT_SYSTEM_ENABLED);
	bool previousForge = ConfigManager::getBoolean(ConfigManager::FORGE_SYSTEM_ENABLED);
	std::unique_ptr<Events> events;
	std::shared_ptr<StaticTile> tile = std::make_shared<StaticTile>(900, 900, 7);
	Trader a;
	Trader b;
	std::shared_ptr<ProbeItem> sword = std::make_shared<ProbeItem>(ITEM_SWORD);
	std::shared_ptr<ProbeItem> axe = std::make_shared<ProbeItem>(ITEM_AXE);

	Fixture()
	{
		CHECK(g_luaEnvironment.initState());
		events = std::make_unique<Events>();
		g_events = events.get();
		ConfigManager::setBoolean(ConfigManager::IMBUEMENT_SYSTEM_ENABLED, true);
		ConfigManager::setBoolean(ConfigManager::FORGE_SYSTEM_ENABLED, true);
		for (Trader* trader : {&a, &b}) {
			trader->player->setName(trader == &a ? "Seller" : "Buyer");
			trader->player->setGroup(std::make_shared<Group>());
			CHECK(trader->player->setVocation(0));
			trader->player->setCapacity(1000000);
			TradeIntegrityTestAccess::add(trader->player);
			tile->internalAddThing(trader->player.get());
			ProtocolGameAuditTestAccess::bind(*trader->protocol, trader->player);
		}
	}
	~Fixture()
	{
		for (Trader* trader : {&a, &b}) {
			if (trader->player->getTradeState() != TRADE_NONE) {
				g_game.internalCloseTrade(trader->player.get());
			}
			OutputMessagePool::getInstance().removeProtocolFromAutosend(trader->protocol);
			tile->removeThing(trader->player.get(), 0);
			trader->player->setParent(nullptr);
			ProtocolGameAuditTestAccess::bind(*trader->protocol, nullptr);
			TradeIntegrityTestAccess::remove(*trader->player);
		}
		ConfigManager::setBoolean(ConfigManager::IMBUEMENT_SYSTEM_ENABLED, previousImbuements);
		ConfigManager::setBoolean(ConfigManager::FORGE_SYSTEM_ENABLED, previousForge);
		g_events = previousEvents;
		events.reset();
		g_luaEnvironment.closeState();
	}

	static void hold(Player& player, slots_t slot, Item* item)
	{
		static_cast<Cylinder&>(player).internalAddThing(slot, item);
	}
	void offer(Item* fromA, Item* fromB)
	{
		CHECK(g_game.internalStartTrade(a.player.get(), b.player.get(), fromA));
		CHECK(g_game.internalStartTrade(b.player.get(), a.player.get(), fromB));
		CHECK(TradeIntegrityTestAccess::offers() == 2);
		a.clear();
		b.clear();
	}
	// Both sides hold their item in the left hand and offer it.
	void offerHeld()
	{
		hold(*a.player, CONST_SLOT_LEFT, sword.get());
		hold(*b.player, CONST_SLOT_LEFT, axe.get());
		// The items received go to a bag, a second weapon does not fit in the other hand.
		for (const Trader* trader : {&a, &b}) {
			hold(*trader->player, CONST_SLOT_BACKPACK, Item::CreateItem(ITEM_BAG).get());
		}
		offer(sword.get(), axe.get());
	}
	void accept(Trader& trader) { g_game.playerAcceptTrade(trader.player->getID()); }

	std::string run(const std::shared_ptr<Item>& item, const std::string& code)
	{
		lua_State* L = g_luaEnvironment.getLuaState();
		const int top = lua_gettop(L);
		Lua::pushSharedPtr(L, item);
		Lua::setItemMetatable(L, -1, item.get());
		lua_setglobal(L, "item");
		if (luaL_dostring(L, code.c_str()) != LUA_OK) {
			throw std::runtime_error(lua_tostring(L, -1));
		}
		std::string result = luaL_tolstring(L, -1, nullptr);
		lua_settop(L, top);
		CHECK(luaL_dostring(L, "item = nil; collectgarbage()") == LUA_OK);
		return result;
	}

	bool open() const
	{
		return a.player->getTradeState() != TRADE_NONE && b.player->getTradeState() != TRADE_NONE &&
		       TradeIntegrityTestAccess::offers() == 2;
	}
	// Closed once, on both sides, with the registry clean and both items where they were.
	void checkClosedOnce() const
	{
		for (const Trader* trader : {&a, &b}) {
			CHECK(trader->player->getTradeState() == TRADE_NONE);
			CHECK(trader->player->getTradePartner() == nullptr);
			CHECK(trader->player->getTradeItemRef() == nullptr);
			CHECK(trader->cancelNotices() == 1);
		}
		CHECK(TradeIntegrityTestAccess::offers() == 0);
	}
};

} // namespace

TEST_CASE(untouched_offers_are_exchanged)
{
	Fixture f;
	f.offerHeld();
	f.accept(f.a);
	CHECK(f.open());
	f.accept(f.b);
	CHECK(f.sword->getTopParent() == f.b.player.get());
	CHECK(f.axe->getTopParent() == f.a.player.get());
	CHECK(f.sword->cancelled == 0 && f.axe->cancelled == 0);
	CHECK(TradeIntegrityTestAccess::offers() == 0);
	CHECK(f.a.player->getTradeState() == TRADE_NONE && f.b.player->getTradeState() == TRADE_NONE);
}

TEST_CASE(every_lua_change_of_an_offered_item_closes_the_trade)
{
	for (const char* change : {
	         "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)",
	         "return item:setAttribute('description', 'junk')",
	         "return item:setAttribute(ITEM_ATTRIBUTE_DURATION, 5000)",
	         "return item:setCustomAttribute('rarity', 1)",
	         "return item:setCustomAttribute(7, 'x')",
	         "return item:setActionId(1234)",
	         "return item:setStoreItem(true)",
	         "return item:setReflect(COMBAT_FIREDAMAGE, {percent = 5, chance = 10})",
	         "return item:setBoostPercent(COMBAT_FIREDAMAGE, 5)",
	         "return item:setTier(3)",
	         "return item:setClassification(2)",
	         "return item:addImbuementSlots(1)",
	     }) {
		Fixture f;
		f.offerHeld();
		CHECK(f.run(f.sword, change) == "true");
		f.checkClosedOnce();
		CHECK(f.sword->cancelled == 1 && f.axe->cancelled == 1);
		// A late accept finds nothing to complete.
		f.accept(f.a);
		f.accept(f.b);
		CHECK(f.sword->getTopParent() == f.a.player.get());
		CHECK(f.axe->getTopParent() == f.b.player.get());
	}
}

TEST_CASE(removing_existing_data_closes_the_trade)
{
	for (const auto& [prepare, change] : std::vector<std::pair<const char*, const char*>>{
	         {"return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 50)", "return item:removeAttribute(ITEM_ATTRIBUTE_ATTACK)"},
	         {"return item:setCustomAttribute('rarity', 1)", "return item:removeCustomAttribute('Rarity')"},
	         {"return item:addImbuementSlots(2)", "return item:removeImbuementSlots(1)"},
	         {"return item:addImbuementSlots(2)",
	          "return item:addImbuement(Imbuement(IMBUEMENT_TYPE_SWORD_SKILL, 1, 100, IMBUEMENT_DECAY_EQUIPPED))"},
	         {"item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 50); saved = item:serializeAttributes(); "
	          "return item:removeAttribute(ITEM_ATTRIBUTE_ATTACK)", "return item:unserializeAttributes(saved)"},
	         // The boost of one element and the unique id, which serializeAttributes does not return.
	         {"return true", "return item:unserializeAttributes(string.char(43, 1, 0, 8, 0, 10, 0))"},
	         {"return true", "return item:unserializeAttributes(string.char(5, 57, 48))"},
	     }) {
		Fixture f;
		CHECK(f.run(f.sword, prepare) == "true");
		f.offerHeld();
		CHECK(f.run(f.sword, change) == "true");
		f.checkClosedOnce();
	}
}

TEST_CASE(rejected_or_empty_changes_keep_the_trade_open)
{
	Fixture f;
	CHECK(f.run(f.sword, "item:setActionId(10); item:setCustomAttribute('k', 1); "
	                     "item:setAttribute(ITEM_ATTRIBUTE_ATTACK_SPEED, 100); item:addImbuementSlots(1); "
	                     "for _ = 1, item:getImbuementSlots() do "
	                     "item:addImbuement(Imbuement(IMBUEMENT_TYPE_SWORD_SKILL, 1, 100, IMBUEMENT_DECAY_EQUIPPED)) end "
	                     "return item:setTier(2)") == "true");
	f.offerHeld();
	for (const char* change : {
	         "return item:setAttribute('no such attribute', 1)",
	         "return item:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, '')",
	         "return item:removeAttribute(ITEM_ATTRIBUTE_ATTACK)",
	         "return item:setCustomAttribute({}, 1)",
	         "return item:setCustomAttribute('k', {})",
	         "return item:setCustomAttribute('K', 1)",
	         "return item:removeCustomAttribute('missing')",
	         "return item:setActionId(10)",
	         "return item:setStoreItem(false)",
	         "return item:setTier(2)",
	         "return item:setTier('x')",
	         "return item:removeImbuementSlots(9)",
	         "return item:addImbuementSlots(65535)",
	         "return item:addImbuement(Imbuement(IMBUEMENT_TYPE_AXE_SKILL, 1, 100, IMBUEMENT_DECAY_EQUIPPED))", // full
	         "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK_SPEED, 50)",
	         "return item:setAttribute(ITEM_ATTRIBUTE_DECAYSTATE, 1)",
	         "return item:unserializeAttributes('')",
	         "return item:unserializeAttributes(item:serializeAttributes())",
	         "return item:getAttribute(ITEM_ATTRIBUTE_ATTACK)",
	     }) {
		f.run(f.sword, change);
		if (!f.open()) {
			throw std::runtime_error(fmt::format("trade closed by: {}", change));
		}
	}
	CHECK(f.a.cancelNotices() == 0 && f.b.cancelNotices() == 0);
}

TEST_CASE(item_in_nested_containers_closes_the_trade_and_unrelated_items_do_not)
{
	Fixture f;
	auto outer = Item::CreateItem(ITEM_BAG);
	auto inner = Item::CreateItem(ITEM_BAG);
	auto unrelated = Item::CreateItem(ITEM_SWORD);
	inner->getContainer()->internalAddThing(f.sword.get());
	outer->getContainer()->internalAddThing(inner.get());
	Fixture::hold(*f.a.player, CONST_SLOT_BACKPACK, outer.get());
	Fixture::hold(*f.a.player, CONST_SLOT_LEFT, unrelated.get());
	Fixture::hold(*f.b.player, CONST_SLOT_LEFT, f.axe.get());
	f.offer(outer.get(), f.axe.get());

	CHECK(f.run(unrelated, "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)") == "true");
	CHECK(f.open());
	CHECK(f.run(f.sword, "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)") == "true");
	f.checkClosedOnce();
	CHECK(f.sword->getParent() == inner->getContainer());
}

TEST_CASE(container_holding_the_offer_is_not_part_of_it)
{
	Fixture f;
	auto bag = Item::CreateItem(ITEM_BAG);
	bag->getContainer()->internalAddThing(f.sword.get());
	Fixture::hold(*f.a.player, CONST_SLOT_BACKPACK, bag.get());
	Fixture::hold(*f.b.player, CONST_SLOT_LEFT, f.axe.get());
	f.offer(f.sword.get(), f.axe.get());
	CHECK(f.run(bag, "return item:setCustomAttribute('note', 1)") == "true");
	CHECK(f.open());
}

TEST_CASE(change_after_one_accept_cancels_and_a_later_accept_does_nothing)
{
	for (bool acceptedByOwner : {true, false}) {
		Fixture f;
		f.offerHeld();
		f.accept(acceptedByOwner ? f.a : f.b);
		CHECK(f.run(f.sword, "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)") == "true");
		f.checkClosedOnce();
		f.accept(acceptedByOwner ? f.b : f.a);
		CHECK(f.sword->getTopParent() == f.a.player.get());
		CHECK(f.axe->getTopParent() == f.b.player.get());
	}
}

TEST_CASE(on_trade_accept_may_change_the_offers_it_is_finishing)
{
	Fixture f;
	TradeIntegrityTestAccess::acceptHook(*f.events, "function auditOnTradeAccept(player, target, item, targetItem) "
	                                                "item:setCustomAttribute('tradedBy', player:getName()) "
	                                                "targetItem:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, 'traded') "
	                                                "item:setAttribute(ITEM_ATTRIBUTE_CHARGES, 3) " // refreshes the client
	                                                "return true end");
	f.offerHeld();
	f.accept(f.a);
	f.accept(f.b);
	CHECK(f.sword->getTopParent() == f.b.player.get());
	CHECK(f.axe->getTopParent() == f.a.player.get());
	CHECK(f.axe->getCustomAttribute("tradedBy") != nullptr);
	CHECK(f.sword->getSpecialDescription() == "traded");
	CHECK(f.sword->cancelled == 0 && f.axe->cancelled == 0);
}

TEST_CASE(on_trade_accept_that_removes_an_offer_never_completes_the_exchange)
{
	Fixture f;
	TradeIntegrityTestAccess::acceptHook(
	    *f.events, "function auditOnTradeAccept(player, target, item, targetItem) targetItem:remove() return true end");
	f.offerHeld();
	f.accept(f.a);
	f.accept(f.b);
	f.checkClosedOnce();
	CHECK(f.sword->isRemoved());
	CHECK(f.axe->getTopParent() == f.b.player.get());
}

TEST_CASE(cancel_callback_that_removes_the_item_stops_the_change)
{
	Fixture f;
	f.sword->onCancel = [](Item* item) { CHECK(g_game.internalRemoveItem(item) == RETURNVALUE_NOERROR); };
	f.offerHeld();
	CHECK(f.run(f.sword, "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)") == "false");
	f.checkClosedOnce();
	CHECK(f.sword->isRemoved());
	CHECK(!f.sword->hasAttribute(ITEM_ATTRIBUTE_ATTACK));
	CHECK(f.sword->cancelled == 1 && f.axe->cancelled == 1);
}

TEST_CASE(change_reports_failure_when_the_cancel_callback_removes_the_item)
{
	for (const char* change :
	     {"return item:addImbuementSlots(1)", "return item:unserializeAttributes(string.char(5, 58, 48))"}) {
		Fixture f;
		f.sword->onCancel = [](Item* item) { CHECK(g_game.internalRemoveItem(item) == RETURNVALUE_NOERROR); };
		f.offerHeld();
		CHECK(f.run(f.sword, change) == "false");
		f.checkClosedOnce();
		CHECK(f.sword->isRemoved());
	}
}

TEST_CASE(starting_the_decay_of_a_stopping_item_closes_the_trade)
{
	Fixture f;
	f.sword->setDecaying(DECAYING_STOPPING);
	f.offerHeld();
	CHECK(f.run(f.sword, "return item:setAttribute(ITEM_ATTRIBUTE_DECAYSTATE, 1)") == "true");
	f.checkClosedOnce();
	CHECK(f.sword->getDecaying() == DECAYING_FALSE);
}

TEST_CASE(writing_an_empty_text_closes_the_trade_only_when_it_removes_something)
{
	for (bool hasWriter : {false, true}) {
		Fixture f;
		if (hasWriter) {
			f.sword->setWriter("Somebody");
		}
		f.offerHeld();
		uint32_t window = 0;
		uint16_t maxLength = 0;
		f.a.player->setWriteItem(f.sword, 10);
		CHECK(f.a.player->getWriteItem(window, maxLength) == f.sword.get());
		g_game.playerWriteItem(f.a.player->getID(), window, "");
		CHECK(!f.sword->hasAttribute(ITEM_ATTRIBUTE_WRITER));
		CHECK(f.open() == !hasWriter);
	}
}

TEST_CASE(cancel_callback_that_changes_both_items_does_not_cancel_again)
{
	Fixture f;
	auto change = [](Item* item) {
		CHECK(g_game.closeTradeOfChangedItem(item));
		item->setActionId(77);
	};
	f.sword->onCancel = [&](Item* item) {
		change(item);
		change(f.axe.get());
	};
	f.axe->onCancel = change;
	f.offerHeld();
	CHECK(f.run(f.sword, "return item:setAttribute(ITEM_ATTRIBUTE_ATTACK, 1)") == "true");
	f.checkClosedOnce();
	CHECK(f.sword->cancelled == 1 && f.axe->cancelled == 1);
}

TEST_CASE(expiring_imbuement_closes_the_trade)
{
	Fixture f;
	CHECK(f.sword->addImbuementSlots(1));
	CHECK(f.sword->addImbuement(
	    std::make_shared<Imbuement>(IMBUEMENT_TYPE_SWORD_SKILL, 1, 2, IMBUEMENT_DECAY_EQUIPPED), false));
	f.offerHeld();
	CHECK(f.sword->decayImbuements(false));
	CHECK(f.open());
	CHECK(f.sword->decayImbuements(false));
	f.checkClosedOnce();
	CHECK(!f.sword->hasImbuements());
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
