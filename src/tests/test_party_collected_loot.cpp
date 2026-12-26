// Loot counts for whoever takes it out of a monster corpse, once, and only what the monster dropped. Its value follows
// the prices in use, and the report reaches the client in the layout it already reads.

#include "../otpch.h"

#include "../chat.h"
#include "../configmanager.h"
#include "../container.h"
#include "../events.h"
#include "../game.h"
#include "../logger.h"
#include "../luascript.h"
#include "../party.h"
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

struct QuickLootTestAccess
{
	static void autoLootEverything(Player& player)
	{
		player.autolootConfig.enabled = true;
		player.autolootConfig.lootAnything = true;
		player.autolootConfig.goldEnabled = true;
	}
};

namespace {

constexpr uint16_t ITEM_SWORD = 3264;
constexpr uint16_t ITEM_AXE = 3274;
constexpr uint16_t ITEM_GOLD = 3031;
constexpr uint16_t ITEM_PLATINUM = 3035;
constexpr uint16_t ITEM_CRYSTAL = 3043;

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
	CHECK(Item::items[ITEM_CRYSTAL].worth == 10000 && Item::items[ITEM_PLATINUM].worth == 100);
}

struct Hunter
{
	std::shared_ptr<ProtocolGame> protocol = std::make_shared<ProtocolGame>(nullptr);
	std::shared_ptr<Player> player = std::make_shared<Player>(protocol);
	std::shared_ptr<Container> backpack = std::make_shared<Container>(ITEM_BAG, uint16_t{20});

	void clear() { protocol->getCurrentBuffer() = std::make_shared<OutputMessage>(); }
	std::string sent() const
	{
		const auto& msg = protocol->getCurrentBuffer();
		return {reinterpret_cast<const char*>(msg->getBuffer()) + NetworkMessage::INITIAL_BUFFER_POSITION,
		        msg->getLength()};
	}
};

struct Fixture
{
	const bool itemsLoaded = (ensureItemsLoaded(), true); // before the items below
	Events* previousEvents = g_events;
	Chat* previousChat = g_chat;
	std::unique_ptr<Events> events;
	std::unique_ptr<Chat> chat;
	std::shared_ptr<StaticTile> tile = std::make_shared<StaticTile>(930, 930, 7);
	std::shared_ptr<Container> corpse = std::make_shared<Container>(ITEM_BAG, uint16_t{20});
	Hunter leader;
	Hunter member;
	std::shared_ptr<Party> party;

	Fixture()
	{
		CHECK(g_luaEnvironment.initState());
		chat = std::make_unique<Chat>();
		g_chat = chat.get();
		events = std::make_unique<Events>();
		g_events = events.get();
		for (Hunter* hunter : {&leader, &member}) {
			hunter->player->setName(hunter == &leader ? "Leader" : "Member");
			hunter->player->setGroup(std::make_shared<Group>());
			CHECK(hunter->player->setVocation(0));
			hunter->player->setCapacity(100000000);
			PartyLifetimeTestAccess::add(hunter->player);
			tile->internalAddThing(hunter->player.get());
			ProtocolGameAuditTestAccess::bind(*hunter->protocol, hunter->player);
			// Every other slot is taken, so everything goes to the backpack.
			for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
				auto item = slot == CONST_SLOT_BACKPACK ? std::static_pointer_cast<Item>(hunter->backpack)
				                                        : Item::CreateItem(ITEM_AXE);
				static_cast<Cylinder&>(*hunter->player).internalAddThing(slot, item.get());
			}
		}
		party = Party::create(leader.player.get());
		CHECK(party->invitePlayer(*member.player));
		CHECK(party->joinParty(*member.player));
		tile->internalAddThing(corpse.get());
	}
	~Fixture()
	{
		if (party && leader.player->getParty()) {
			party->disband();
		}
		party.reset();
		for (Hunter* hunter : {&leader, &member}) {
			OutputMessagePool::getInstance().removeProtocolFromAutosend(hunter->protocol);
			tile->removeThing(hunter->player.get(), 0);
			hunter->player->setParent(nullptr);
			ProtocolGameAuditTestAccess::bind(*hunter->protocol, nullptr);
			PartyLifetimeTestAccess::remove(*hunter->player);
		}
		g_events = previousEvents;
		g_chat = previousChat;
		events.reset();
		g_luaEnvironment.closeState();
	}

	std::shared_ptr<Item> drop(uint16_t itemId, uint16_t count = 1) { return drop(*corpse, itemId, count); }
	static std::shared_ptr<Item> drop(Container& container, uint16_t itemId, uint16_t count = 1)
	{
		auto item = Item::CreateItem(itemId, count);
		container.internalAddThing(item.get());
		return item;
	}
	static ReturnValue move(Item* item, Cylinder* to, uint32_t count = 0)
	{
		return g_game.internalMoveItem(item->getParent(), to, INDEX_WHEREEVER, item,
		                               count ? count : item->getItemCount(), nullptr);
	}
	static void take(const Hunter& hunter, Item* item, uint32_t count = 0)
	{
		CHECK(move(item, hunter.player.get(), count) == RETURNVALUE_NOERROR);
	}
	uint64_t loot(const Hunter& hunter) const
	{
		return party->getAnalyzerMemberStats(hunter.player->getID()).loot;
	}
};

} // namespace

TEST_CASE(only_what_was_taken_counts)
{
	Fixture f;
	auto crystal = f.drop(ITEM_CRYSTAL);
	auto gold = f.drop(ITEM_GOLD, 40);
	f.drop(ITEM_SWORD);
	f.corpse->trackLoot();
	CHECK(f.loot(f.leader) == 0 && f.loot(f.member) == 0);

	f.take(f.member, crystal.get());
	f.take(f.member, gold.get());
	CHECK(f.loot(f.member) == 10040);
	CHECK(f.loot(f.leader) == 0);
}

TEST_CASE(parts_of_a_stack_count_as_they_leave)
{
	Fixture f;
	auto gold = f.drop(ITEM_GOLD, 100);
	f.corpse->trackLoot();
	f.take(f.leader, gold.get(), 30);
	CHECK(f.loot(f.leader) == 30);
	// Merges into the stack the leader already has.
	f.take(f.leader, gold.get(), 20);
	CHECK(f.leader.backpack->size() == 1 && f.loot(f.leader) == 50);
	f.take(f.member, gold.get());
	CHECK(f.loot(f.leader) == 50 && f.loot(f.member) == 50);
}

TEST_CASE(a_full_backpack_counts_only_what_fitted)
{
	Fixture f;
	const uint16_t stack = Item::items[ITEM_GOLD].stackSize;
	while (f.leader.backpack->size() + 1 < f.leader.backpack->capacity()) {
		f.drop(*f.leader.backpack, ITEM_AXE);
	}
	f.drop(*f.leader.backpack, ITEM_GOLD, stack - 10);
	auto gold = f.drop(ITEM_GOLD, 40);
	auto sword = f.drop(ITEM_SWORD);
	f.corpse->trackLoot();

	CHECK(f.move(sword.get(), f.leader.player.get()) != RETURNVALUE_NOERROR);
	f.move(gold.get(), f.leader.player.get());
	CHECK(gold->getItemCount() == 30);
	CHECK(f.loot(f.leader) == 10);
}

TEST_CASE(a_bag_counts_with_its_contents_whichever_way_it_is_emptied)
{
	Fixture f;
	const uint64_t bagPrice = f.party->getAnalyzerPrice(ITEM_BAG);
	auto whole = std::static_pointer_cast<Container>(f.drop(ITEM_BAG));
	auto emptied = std::static_pointer_cast<Container>(f.drop(ITEM_BAG));
	f.drop(*whole, ITEM_PLATINUM, 3);
	auto platinum = f.drop(*emptied, ITEM_PLATINUM, 5);
	f.corpse->trackLoot();

	f.take(f.leader, whole.get());
	CHECK(f.loot(f.leader) == 300 + bagPrice);
	// Taking them out of the bag afterwards is not loot again.
	f.take(f.member, whole->getItemByIndex(0).get());
	CHECK(f.loot(f.member) == 0);

	f.take(f.member, platinum.get());
	CHECK(f.loot(f.member) == 500);
	f.take(f.member, emptied.get());
	CHECK(f.loot(f.member) == 500 + bagPrice);
}

TEST_CASE(moving_inside_the_corpse_is_not_taking)
{
	Fixture f;
	auto bag = f.drop(ITEM_BAG);
	auto gold = f.drop(ITEM_GOLD, 25);
	f.corpse->trackLoot();
	CHECK(f.move(gold.get(), bag->getContainer()) == RETURNVALUE_NOERROR);
	CHECK(f.loot(f.leader) == 0 && f.loot(f.member) == 0);
	f.take(f.leader, bag->getContainer()->getItemByIndex(0).get());
	CHECK(f.loot(f.leader) == 25);
}

TEST_CASE(own_items_put_in_a_corpse_never_become_loot)
{
	Fixture f;
	auto gold = f.drop(ITEM_GOLD, 10);
	f.corpse->trackLoot();
	auto own = f.drop(*f.leader.backpack, ITEM_CRYSTAL, 5);
	CHECK(f.move(own.get(), f.corpse.get()) == RETURNVALUE_NOERROR);
	for (const auto& item : ItemVector(f.corpse->getItemList().begin(), f.corpse->getItemList().end())) {
		f.take(f.leader, item.get());
	}
	CHECK(f.loot(f.leader) == 10);

	// Loot put back and taken again counts once, also for someone else.
	auto taken = f.leader.backpack->getItemByIndex(0);
	CHECK(f.move(taken.get(), f.corpse.get()) == RETURNVALUE_NOERROR);
	f.take(f.member, f.corpse->getItemByIndex(0).get());
	CHECK(f.loot(f.member) == 0 && f.loot(f.leader) == 10);
}

TEST_CASE(returned_loot_is_credited_once_while_more_of_it_remains)
{
	Fixture f;
	auto bag = std::static_pointer_cast<Container>(f.drop(ITEM_BAG));
	auto sword = f.drop(*bag, ITEM_SWORD);
	f.drop(*bag, ITEM_SWORD);
	f.drop(*bag, ITEM_GOLD, 50);
	f.corpse->trackLoot();
	const uint64_t price = 1000;
	f.party->setAnalyzerPriceType(Party::AnalyzerPrices::Leader);
	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_SWORD, price));

	f.take(f.leader, sword.get());
	CHECK(f.move(sword.get(), bag.get()) == RETURNVALUE_NOERROR);
	f.take(f.member, sword.get());
	CHECK(f.loot(f.leader) == price && f.loot(f.member) == 0);

	// Own coins mixed with the loot do not add to it either.
	auto own = f.drop(*f.leader.backpack, ITEM_GOLD, 20);
	CHECK(f.move(own.get(), bag.get()) == RETURNVALUE_NOERROR);
	for (const auto& item : ItemVector(bag->getItemList().begin(), bag->getItemList().end())) {
		f.take(f.member, item.get());
	}
	CHECK(f.loot(f.member) == price + 50);
}

TEST_CASE(loot_thrown_on_the_ground_belongs_to_nobody)
{
	Fixture f;
	uint16_t groundId = 1;
	while (!Item::items[groundId].isGroundTile() || Item::items[groundId].blockSolid) {
		CHECK(++groundId < Item::items.size());
	}
	auto ground = Item::CreateItem(groundId);
	f.tile->internalAddThing(ground.get());
	f.drop(ITEM_SWORD);
	auto gold = f.drop(ITEM_GOLD, 10);
	f.corpse->trackLoot();
	CHECK(f.move(gold.get(), f.tile.get()) == RETURNVALUE_NOERROR);
	Item* onGround = f.tile->getTopDownItem();
	CHECK(onGround && onGround->getID() == ITEM_GOLD);
	f.take(f.leader, onGround);
	CHECK(f.loot(f.leader) == 0);
}

TEST_CASE(player_corpses_and_ordinary_containers_do_not_count)
{
	Fixture f;
	auto crystal = f.drop(ITEM_CRYSTAL); // never tracked: not a monster's
	f.take(f.leader, crystal.get());
	CHECK(f.loot(f.leader) == 0);
	CHECK(!f.corpse->hasTrackedLoot());
}

TEST_CASE(auto_loot_counts_moved_items_and_coins_sent_to_the_bank_once)
{
	Fixture f;
	const bool previousBank = ConfigManager::getBoolean(ConfigManager::AUTOLOOT_AUTO_BANK);
	const bool previousPouch = ConfigManager::getBoolean(ConfigManager::AUTOLOOT_GOLD_POUCH);
	ConfigManager::setBoolean(ConfigManager::AUTOLOOT_GOLD_POUCH, false);
	for (const bool bank : {false, true}) {
		ConfigManager::setBoolean(ConfigManager::AUTOLOOT_AUTO_BANK, bank);
		f.party->resetAnalyzerStats();
		f.corpse->setCorpseOwner(f.member.player->getID());
		f.drop(ITEM_PLATINUM, 7);
		f.drop(ITEM_CRYSTAL, 1);
		f.corpse->trackLoot();
		QuickLootTestAccess::autoLootEverything(*f.member.player);
		f.member.player->lootCorpse(f.corpse.get());
		CHECK(f.corpse->empty());
		CHECK(f.loot(f.member) == 10700);
	}
	ConfigManager::setBoolean(ConfigManager::AUTOLOOT_AUTO_BANK, previousBank);
	ConfigManager::setBoolean(ConfigManager::AUTOLOOT_GOLD_POUCH, previousPouch);
}

TEST_CASE(a_price_change_values_what_was_already_taken_and_coins_keep_theirs)
{
	Fixture f;
	auto sword = f.drop(ITEM_SWORD);
	auto gold = f.drop(ITEM_GOLD, 10);
	f.corpse->trackLoot();
	f.take(f.member, sword.get());
	f.take(f.member, gold.get());
	const uint64_t market = f.party->getAnalyzerPrice(ITEM_SWORD);
	CHECK(f.loot(f.member) == 10 + market);

	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_SWORD, 5000));
	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_GOLD, 5000));
	CHECK(f.loot(f.member) == 10 + market); // the market is still in use
	f.party->setAnalyzerPriceType(Party::AnalyzerPrices::Leader);
	CHECK(f.loot(f.member) == 10 + 5000);
	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_SWORD, 0));
	CHECK(f.loot(f.member) == 10 + market);

	CHECK(!f.party->setAnalyzerLeaderPrice(ITEM_SWORD, Party::MAX_ANALYZER_PRICE + 1));
	CHECK(!f.party->setAnalyzerLeaderPrice(0, 1));
	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_SWORD, Party::MAX_ANALYZER_PRICE));
	for (int i = 0; i < 4; ++i) {
		f.party->addCollectedLoot(f.member.player->getID(), ITEM_SWORD, std::numeric_limits<uint32_t>::max());
	}
	CHECK(f.loot(f.member) == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()));
}

TEST_CASE(reset_leaving_a_new_leader_and_the_end_clear_their_data)
{
	Fixture f;
	const auto takeGold = [&] {
		auto gold = f.drop(ITEM_GOLD, 10);
		f.corpse->trackLoot();
		f.take(f.member, gold.get());
	};
	takeGold();
	f.party->resetAnalyzerStats();
	CHECK(f.loot(f.member) == 0);
	takeGold();
	CHECK(f.loot(f.member) == 10);

	f.party->setAnalyzerPriceType(Party::AnalyzerPrices::Leader);
	CHECK(f.party->setAnalyzerLeaderPrice(ITEM_SWORD, 777777));
	CHECK(f.party->passPartyLeadership(f.member.player.get()));
	CHECK(f.party->getAnalyzerPrice(ITEM_SWORD) != 777777);
	CHECK(f.loot(f.member) == 10);

	const uint32_t memberId = f.member.player->getID();
	CHECK(f.party->passPartyLeadership(f.leader.player.get()));
	f.party->leaveParty(f.member.player.get(), true);
	CHECK(f.party->getAnalyzerMemberStats(memberId).loot == 0);
	takeGold(); // no longer in a party
	CHECK(f.party->getAnalyzerMemberStats(memberId).loot == 0);
}

TEST_CASE(the_script_sends_one_report_in_the_layout_the_client_reads)
{
	Fixture f;
	for (Hunter* hunter : {&f.leader, &f.member}) {
		hunter->player->setOperatingSystem(CLIENTOS_OTCLIENTV8_WINDOWS);
		ProtocolGameAuditTestAccess::otc(*hunter->protocol, true);
	}
	auto crystal = f.drop(ITEM_CRYSTAL);
	auto gold = f.drop(ITEM_GOLD, 40);
	f.corpse->trackLoot();
	f.take(f.member, crystal.get());
	f.take(f.member, gold.get());

	lua_State* L = g_luaEnvironment.getLuaState();
	const auto run = [&](const char* code) {
		if (luaL_dostring(L, code) != LUA_OK) {
			throw std::runtime_error(lua_tostring(L, -1));
		}
	};
	// The registration objects only keep what the script gives them.
	run("local new = function() return setmetatable({}, {__index = function() return function() end end}) end "
	    "GlobalEvent = function() refresh = new() return refresh end "
	    "PacketHandler = function() handler = new() return handler end "
	    "TalkAction = function() command = new() return command end "
	    "NetworkGuard = {readByte = function(msg) return table.remove(msg, 1) end} "
	    "Player.isUsingOtClient = function() return true end "
	    "string.trim = function(text) return text:match('^%s*(.-)%s*$') end "
	    "dofile('data/scripts/network/party_analyzer/partytracker.lua')");
	for (const auto& [name, hunter] : {std::pair{"leader", &f.leader}, std::pair{"member", &f.member}}) {
		Lua::pushUserdata<Player>(L, hunter->player.get());
		Lua::setMetatable(L, -1, "Player");
		lua_setglobal(L, name);
	}

	f.leader.clear();
	f.member.clear();
	run("refresh.onThink(2000)");
	const std::string report = f.leader.sent();
	CHECK(report == f.member.sent());
	const auto u32 = [](uint32_t value) { return std::string(reinterpret_cast<const char*>(&value), 4); };
	const auto u64 = [](uint64_t value) { return std::string(reinterpret_cast<const char*>(&value), 8); };
	const uint32_t leaderId = f.leader.player->getID();
	const uint32_t memberId = f.member.player->getID();
	const std::string none(8, '\0');
	CHECK(report == '\x2B' + u32(f.party->getAnalyzerStartTime()) + u32(leaderId) + '\0' + '\2' +
	                    u32(leaderId) + '\0' + none + none + none + none +
	                    u32(memberId) + '\0' + u64(10040) + none + none + none +
	                    '\1' + '\2' + u32(leaderId) + std::string("\6\0Leader", 8) + u32(memberId) +
	                    std::string("\6\0Member", 8));

	// Only the leader changes prices or resets, by packet or by command.
	run("handler.onReceive(member, {1}) command.onSay(member, '!partyloot', 'reset')");
	CHECK(f.party->getAnalyzerPriceType() == Party::AnalyzerPrices::Market && f.loot(f.member) == 10040);
	run("handler.onReceive(leader, {1})");
	CHECK(f.party->getAnalyzerPriceType() == Party::AnalyzerPrices::Leader);
	run("command.onSay(leader, '!partyloot', 'price sword, 1234')");
	CHECK(f.party->getAnalyzerPrice(ITEM_SWORD) == 1234);
	run("for _, text in ipairs({'price sword, 99999999999999999999', 'price , 5', 'price sword, -5', 'price nothing "
	    "like this, 5', '', 'other'}) do command.onSay(leader, '!partyloot', text) end");
	CHECK(f.party->getAnalyzerPrice(ITEM_SWORD) == 1234);
	run("local party = leader:getParty() assert(not party:setAnalyzerLeaderPrice(3264)) "
	    "assert(not party:setAnalyzerLeaderPrice(3264, 1.5)) assert(not party:setAnalyzerLeaderPrice(3264, 'x'))");
	CHECK(f.party->getAnalyzerPrice(ITEM_SWORD) == 1234);
	run("command.onSay(leader, '!partyloot', 'market') handler.onReceive(leader, {}) handler.onReceive(leader, {9})");
	CHECK(f.party->getAnalyzerPriceType() == Party::AnalyzerPrices::Market);
	run("handler.onReceive(leader, {0})");
	CHECK(f.loot(f.member) == 0);

	// The end of the party closes the report once.
	CHECK(f.party->disband());
	f.party.reset();
	f.leader.clear();
	run("refresh.onThink(2000)");
	CHECK(f.leader.sent() == '\x2B' + std::string(11, '\0'));
	f.leader.clear();
	run("refresh.onThink(2000) leader = nil member = nil");
	CHECK(f.leader.sent().empty());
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
