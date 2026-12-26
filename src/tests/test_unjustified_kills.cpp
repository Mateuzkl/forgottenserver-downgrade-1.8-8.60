// Kills by day, week and month: moving windows, skulls, revenge, and the numbers the panel shows. The registry runs
// on a manual clock and hands its queries to a fake database worker.

#include "../otpch.h"

#include "../chat.h"
#include "../configmanager.h"
#include "../creatureevent.h"
#include "../events.h"
#include "../game.h"
#include "../logger.h"
#include "../luascript.h"
#include "../monster.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../tile.h"
#include "../unjustifiedkills.h"
#include "../vocation.h"
#include "protocolgame_audit_support.h"
#include "../reactor.h"
#include "test_support.h"

#include <filesystem>

extern Game g_game;
extern LuaEnvironment g_luaEnvironment;
extern Vocations g_vocations;

struct UnjustifiedKillsTestAccess
{
	using Done = std::function<void(bool)>;

	inline static int64_t now = 0;
	inline static bool online = true; // false keeps the answers in `waiting`
	inline static std::vector<std::string> queries;
	inline static std::vector<Done> waiting;

	static void restart(UnjustifiedKills& kills)
	{
		now = 1'800'000'000;
		online = true;
		queries.clear();
		waiting.clear();
		kills = {};
		kills.loaded = true;
		kills.clock = [] { return now; };
		kills.writer = [](const std::string& query, Done done) {
			queries.push_back(query);
			if (online) {
				done(true);
			} else {
				waiting.push_back(std::move(done));
			}
			return true;
		};
	}
	static void answer(bool success)
	{
		auto done = std::move(waiting.front());
		waiting.erase(waiting.begin());
		done(success);
	}
	static void retryNow(UnjustifiedKills& kills)
	{
		kills.writing = false;
		kills.writeNext();
	}
};

struct CombatReentryTestAccess
{
	static void add(const std::shared_ptr<Creature>& creature)
	{
		creature->setID();
		std::unique_lock lock(g_game.creatureRefsMutex);
		g_game.creatureSharedRefs[creature->getID()] = creature;
	}
	static void remove(const Creature& creature)
	{
		std::unique_lock lock(g_game.creatureRefsMutex);
		g_game.creatureSharedRefs.erase(creature.getID());
	}
};

namespace {

using Access = UnjustifiedKillsTestAccess;
constexpr int64_t DAY = UnjustifiedKills::DAY;

struct Config
{
	Config()
	{
		using namespace ConfigManager;
		setBoolean(UNJUSTIFIED_KILLS_BY_PERIOD, true);
		setInteger(RED_SKULL_DAY_KILLS, 3);
		setInteger(RED_SKULL_WEEK_KILLS, 5);
		setInteger(RED_SKULL_MONTH_KILLS, 10);
		setInteger(RED_SKULL_DURATION, 30 * DAY);
		setInteger(BLACK_SKULL_DAY_KILLS, 6);
		setInteger(BLACK_SKULL_WEEK_KILLS, 10);
		setInteger(BLACK_SKULL_MONTH_KILLS, 20);
		setInteger(BLACK_SKULL_DURATION, 45 * DAY);
		setInteger(REVENGE_TIME, 7 * DAY);
		setInteger(FRAG_TIME, DAY);
		setInteger(KILLS_TO_RED, 3);
		setInteger(KILLS_TO_BLACK, 6);
		setInteger(PZ_LOCKED, 60000);
		Access::restart(g_unjustifiedKills);
	}
};

void loadGameData()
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

struct Fighter
{
	std::shared_ptr<ProtocolGame> protocol = std::make_shared<ProtocolGame>(nullptr);
	std::shared_ptr<Player> player = std::make_shared<Player>(protocol);

	Player* operator->() const { return player.get(); }
	void clear() { protocol->getCurrentBuffer() = std::make_shared<OutputMessage>(); }
	std::string sent() const
	{
		const auto& msg = protocol->getCurrentBuffer();
		return {reinterpret_cast<const char*>(msg->getBuffer()) + NetworkMessage::INITIAL_BUFFER_POSITION,
		        msg->getLength()};
	}
};

struct Fixture : Config
{
	Events* previousEvents = g_events;
	CreatureEvents* previousCreatureEvents = g_creatureEvents;
	Chat* previousChat = g_chat;
	std::unique_ptr<Events> events;
	std::unique_ptr<CreatureEvents> creatureEvents;
	std::unique_ptr<Chat> chat;
	Tile* tile = nullptr;
	std::vector<std::unique_ptr<Fighter>> fighters;
	std::vector<std::shared_ptr<Creature>> others;

	Fixture()
	{
		loadGameData();
		CHECK(g_luaEnvironment.initState());
		events = std::make_unique<Events>();
		g_events = events.get();
		creatureEvents = std::make_unique<CreatureEvents>();
		g_creatureEvents = creatureEvents.get();
		chat = std::make_unique<Chat>();
		g_chat = chat.get();
		g_game.setWorldType(WORLD_TYPE_PVP);
		if (!g_game.map.getTile(900, 900, 7)) {
			g_game.map.setTile(900, 900, 7, std::make_unique<StaticTile>(900, 900, 7));
		}
		tile = g_game.map.getTile(900, 900, 7);
		CHECK(tile);
	}
	~Fixture()
	{
		for (const auto& creature : others) {
			creature->removeMaster();
			CombatReentryTestAccess::remove(*creature);
		}
		for (const auto& fighter : fighters) {
			leave(*fighter);
		}
		tile->resetFlag(TILESTATE_PVPZONE);
		g_events = previousEvents;
		g_creatureEvents = previousCreatureEvents;
		g_chat = previousChat;
		chat.reset();
		creatureEvents.reset();
		events.reset();
		g_luaEnvironment.closeState();
		g_game.setWorldType(WORLD_TYPE_PVP);
	}

	void leave(Fighter& fighter)
	{
		fighter->clearAttacked();
		fighter->clearAttackedBy();
		OutputMessagePool::getInstance().removeProtocolFromAutosend(fighter.protocol);
		if (!fighter->isRemoved()) {
			tile->removeCreature(fighter.player.get());
		}
		fighter->setParent(nullptr);
		ProtocolGameAuditTestAccess::bind(*fighter.protocol, nullptr);
		CombatReentryTestAccess::remove(*fighter.player);
	}
	Fighter& add(uint32_t guid, const std::string& name)
	{
		fighters.push_back(std::make_unique<Fighter>());
		enter(*fighters.back(), guid, name);
		return *fighters.back();
	}
	void enter(Fighter& fighter, uint32_t guid, const std::string& name)
	{
		auto& player = *fighter.player;
		player.setGUID(guid);
		player.setName(name);
		player.setGroup(std::make_shared<Group>());
		CHECK(player.setVocation(0));
		player.setTown(std::make_shared<Town>(1));
		player.setMaxHealth(1000);
		player.setHealth(1000);
		player.setOperatingSystem(CLIENTOS_OTCLIENTV8_WINDOWS);
		CombatReentryTestAccess::add(fighter.player);
		tile->internalAddThing(&player);
		g_game.map.getQTNode(900, 900)->addCreature(&player);
		ProtocolGameAuditTestAccess::bind(*fighter.protocol, fighter.player);
	}
	// The same character with a new session, as the login builds it.
	void relog(Fighter& fighter)
	{
		const uint32_t guid = fighter->getGUID();
		const std::string name = fighter->getName();
		const Skulls_t skull = fighter->getSkull();
		const int64_t skullTicks = fighter->getSkullTicks();
		leave(fighter);
		fighter = Fighter{};
		enter(fighter, guid, name);
		fighter->setSkullTicks(skullTicks);
		if (skull == SKULL_RED || skull == SKULL_BLACK) {
			fighter->setSkull(skull);
		}
	}
	std::shared_ptr<Monster> summon(const Fighter& master)
	{
		auto type = std::make_shared<MonsterType>();
		type->name = "Demon";
		type->nameDescription = "a demon";
		type->info.health = type->info.healthMax = 1000;
		auto monster = std::make_shared<Monster>(type);
		monster->setParent(tile);
		CombatReentryTestAccess::add(monster);
		CHECK(monster->setMaster(master.player.get()));
		others.push_back(monster);
		return monster;
	}

	static void hit(const std::shared_ptr<Creature>& attacker, const Fighter& victim, int32_t damage)
	{
		attacker->onAttackedCreature(victim.player);
		victim.player->addDamagePoints(attacker, damage);
	}
	// The whole death of the victim, with the attackers that hit it so far, and its next login.
	void die(Fighter& victim)
	{
		victim->setDropLoot(false);
		victim->onDeath();
		relog(victim);
	}
	void murder(Fighter& killer, Fighter& victim)
	{
		hit(killer.player, victim, 100);
		die(victim);
		killer.player->removeCondition(CONDITION_INFIGHT);
	}
	static uint32_t dayKills(const Fighter& killer)
	{
		return g_unjustifiedKills.getCounts(killer.player->getGUID()).day;
	}
};

struct Panel
{
	uint8_t day, dayLeft, week, weekLeft, month, monthLeft;
	uint32_t skullTime;
	uint8_t situations, skull;
};

Panel readPanel(Fighter& fighter)
{
	fighter.clear();
	fighter->sendUnjustifiedPoints();
	const std::string sent = fighter.sent();
	CHECK(sent.size() == 13);
	const auto* bytes = reinterpret_cast<const uint8_t*>(sent.data());
	CHECK(bytes[0] == 0x2F);
	const uint32_t skullTime = bytes[7] | bytes[8] << 8 | bytes[9] << 16 | uint32_t{bytes[10]} << 24;
	return {bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], skullTime, bytes[11], bytes[12]};
}

} // namespace

TEST_CASE(windows_move_with_each_kill_and_end_exactly_on_time)
{
	Config config;
	const int64_t start = Access::now;
	g_unjustifiedKills.addKill(1, "Killer", 2);

	const auto at = [&](int64_t age) {
		Access::now = start + age;
		return g_unjustifiedKills.getCounts(1);
	};
	CHECK(at(DAY - 1).day == 1);
	CHECK(at(DAY).day == 0 && at(DAY).week == 1);
	CHECK(at(DAY + 1).day == 0);
	CHECK(at(7 * DAY - 1).week == 1);
	CHECK(at(7 * DAY).week == 0 && at(7 * DAY).month == 1);
	CHECK(at(7 * DAY + 1).week == 0);
	CHECK(at(30 * DAY - 1).month == 1);
	CHECK(at(30 * DAY).month == 0);
	CHECK(at(30 * DAY + 1).month == 0);
}

TEST_CASE(revenge_ends_exactly_on_time_and_the_oldest_valid_one_goes_first)
{
	Config config;
	const int64_t start = Access::now;
	g_unjustifiedKills.addKill(1, "Killer", 2);
	Access::now = start + DAY;
	g_unjustifiedKills.addKill(1, "Killer", 2);
	CHECK(g_unjustifiedKills.getRevenges(2).size() == 2);
	CHECK(!g_unjustifiedKills.canTakeRevenge(1, 2));

	Access::now = start + 7 * DAY - 1;
	const auto rights = g_unjustifiedKills.getRevenges(2);
	CHECK(rights.size() == 2 && rights[0].time == start);
	CHECK(g_unjustifiedKills.takeRevenge(2, 1));
	CHECK(g_unjustifiedKills.getRevenges(2).size() == 1 && g_unjustifiedKills.getRevenges(2)[0].id == rights[1].id);
	CHECK(Access::queries.back().find(fmt::format("WHERE `id` = {:d} AND `avenged_at` = 0", rights[0].id)) !=
	      std::string::npos);

	Access::now = start + 8 * DAY - 1;
	CHECK(g_unjustifiedKills.canTakeRevenge(2, 1));
	Access::now = start + 8 * DAY;
	CHECK(!g_unjustifiedKills.canTakeRevenge(2, 1));
	CHECK(!g_unjustifiedKills.takeRevenge(2, 1));
	CHECK(g_unjustifiedKills.removeExpiredRevenges(2).size() == 1);
	CHECK(g_unjustifiedKills.removeExpiredRevenges(2).empty());
	// The kills themselves stay in the count.
	CHECK(g_unjustifiedKills.getCounts(1).month == 2);
}

TEST_CASE(failed_writes_are_repeated_in_order_and_late_answers_undo_nothing)
{
	Config config;
	Access::online = false;
	g_unjustifiedKills.addKill(1, "Killer", 2);
	CHECK(g_unjustifiedKills.takeRevenge(2, 1));
	CHECK(!g_unjustifiedKills.takeRevenge(2, 1));
	// The revenge waits for its kill.
	CHECK(Access::queries.size() == 1 && g_unjustifiedKills.getPendingWrites() == 2);

	Access::answer(false);
	CHECK(g_unjustifiedKills.getPendingWrites() == 2);
	Access::retryNow(g_unjustifiedKills);
	CHECK(Access::queries.size() == 2 && Access::queries[1] == Access::queries[0]);
	Access::answer(true);
	CHECK(Access::queries.size() == 3 && Access::queries[2].starts_with("UPDATE"));
	CHECK(!g_unjustifiedKills.canTakeRevenge(2, 1));
	Access::answer(true);
	CHECK(g_unjustifiedKills.getPendingWrites() == 0);
	CHECK(g_unjustifiedKills.getCounts(1).day == 1);
}

TEST_CASE(two_kills_in_the_same_second_are_two_kills)
{
	Config config;
	g_unjustifiedKills.addKill(1, "Killer", 2);
	g_unjustifiedKills.addKill(1, "Killer", 2);
	CHECK(g_unjustifiedKills.getCounts(1).day == 2);
	CHECK(g_unjustifiedKills.getRevenges(2)[0].id != g_unjustifiedKills.getRevenges(2)[1].id);
}

TEST_CASE(more_than_five_deaths_of_one_victim_all_count_from_red_to_black)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	for (uint32_t kill = 1; kill <= 7; ++kill) {
		f.murder(killer, victim);
		CHECK(f.dayKills(killer) == kill);
		const Skulls_t expected = kill >= 6 ? SKULL_BLACK : kill >= 3 ? SKULL_RED : SKULL_NONE;
		const Skulls_t skull = killer->getSkull();
		CHECK(expected == SKULL_NONE ? skull != SKULL_RED && skull != SKULL_BLACK : skull == expected);

		const Panel panel = readPanel(killer);
		const uint32_t limit = kill >= 3 ? 6 : 3;
		CHECK(panel.day == std::min<uint32_t>(100, kill * 100 / limit));
		CHECK(panel.dayLeft == limit - std::min(kill, limit));
		CHECK(panel.week == std::min<uint32_t>(100, kill * 100 / (kill >= 3 ? 10 : 5)));
		CHECK(panel.month == kill * 100 / (kill >= 3 ? 20 : 10));
		CHECK(panel.skullTime == killer->getSkullTicks());
		CHECK(panel.skull == skull);
	}
	CHECK(killer->getSkullTicks() == 45 * DAY);
	CHECK(g_unjustifiedKills.getRevenges(2).size() == 7);
}

TEST_CASE(a_new_kill_renews_the_skull_and_never_shortens_it)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	for (int kill = 0; kill < 3; ++kill) {
		f.murder(killer, victim);
	}
	CHECK(killer->getSkull() == SKULL_RED && killer->getSkullTicks() == 30 * DAY);

	// Ten days later only the month still counts them: below the limits, but the red skull starts again.
	Access::now += 10 * DAY;
	killer->checkSkullTicks(10 * DAY);
	CHECK(killer->getSkullTicks() == 20 * DAY);
	f.murder(killer, victim);
	CHECK(g_unjustifiedKills.getCounts(1).month == 4);
	CHECK(killer->getSkull() == SKULL_RED && killer->getSkullTicks() == 30 * DAY);

	// A longer penalty, from the frag timer for example, is kept.
	killer->setSkullTicks(60 * DAY);
	f.murder(killer, victim);
	CHECK(killer->getSkull() == SKULL_RED && killer->getSkullTicks() == 60 * DAY);

	killer->checkSkullTicks(60 * DAY - 1);
	CHECK(killer->getSkull() == SKULL_RED);
	killer->checkSkullTicks(1);
	CHECK(killer->getSkull() == SKULL_NONE && killer->getSkullTicks() == 0);
}

TEST_CASE(revenge_gives_no_white_skull_no_frag_and_works_once_per_kill)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	f.murder(killer, victim);
	f.murder(killer, victim);
	killer->setSkull(SKULL_NONE);

	for (int revenge = 0; revenge < 2; ++revenge) {
		CHECK(victim->canTakeRevenge(killer.player.get()));
		f.hit(victim.player, killer, 100);
		CHECK(victim->getSkull() == SKULL_NONE);
		f.die(killer);
		victim->removeCondition(CONDITION_INFIGHT);
		CHECK(f.dayKills(victim) == 0);
		CHECK(g_unjustifiedKills.getRevenges(2).size() == static_cast<size_t>(1 - revenge));
	}
	CHECK(f.dayKills(killer) == 2);
	// Avenging a kill is not a kill to avenge.
	CHECK(!killer->canTakeRevenge(victim.player.get()));

	// The third time is a murder like any other.
	f.hit(victim.player, killer, 100);
	CHECK(victim->getSkull() == SKULL_WHITE);
	f.die(killer);
	CHECK(f.dayKills(victim) == 1);
	CHECK(killer->canTakeRevenge(victim.player.get()));
}

TEST_CASE(revenge_does_not_cover_other_players)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	auto& stranger = f.add(3, "Stranger");
	f.murder(killer, victim);
	f.hit(victim.player, stranger, 100);
	CHECK(victim->getSkull() == SKULL_WHITE);
	f.die(stranger);
	CHECK(f.dayKills(victim) == 1);
	CHECK(g_unjustifiedKills.getRevenges(2).size() == 1);
}

TEST_CASE(only_the_victim_sees_the_orange_skull_and_only_astra_receives_it)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	auto& stranger = f.add(3, "Stranger");
	f.murder(killer, victim);
	killer->setSkull(SKULL_NONE);
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_ORANGE);
	CHECK(victim->getSkullWithoutRevenge(killer.player.get()) == SKULL_NONE);
	CHECK(stranger->getSkullClient(killer.player.get()) == SKULL_NONE);
	CHECK(killer->getSkullClient(killer.player.get()) == SKULL_NONE);

	// Priorities: red and black, then yellow, then orange, then white.
	killer->setSkull(SKULL_WHITE);
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_ORANGE);
	killer->setSkull(SKULL_NONE);
	killer->addAttacked(victim.player.get());
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_YELLOW);
	killer->clearAttacked();
	for (const Skulls_t skull : {SKULL_RED, SKULL_BLACK}) {
		killer->setSkull(skull);
		CHECK(victim->getSkullClient(killer.player.get()) == skull);
	}
	killer->setSkull(SKULL_NONE);

	g_game.setWorldType(WORLD_TYPE_NO_PVP);
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_NONE);
	g_game.setWorldType(WORLD_TYPE_PVP);

	for (const bool astra : {true, false}) {
		ProtocolGameAuditTestAccess::effectSource(*victim.protocol, false, astra, false);
		(void)ProtocolGameAuditTestAccess::remember(*victim.protocol, killer->getID());
		victim.clear();
		victim->sendCreatureSkull(killer.player.get());
		const std::string sent = victim.sent();
		CHECK(sent.size() == 6 && static_cast<uint8_t>(sent[0]) == 0x90);
		CHECK(sent[5] == (astra ? SKULL_ORANGE : SKULL_NONE));
	}
}

TEST_CASE(revenge_expires_with_both_players_online)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");
	f.murder(killer, victim);
	killer->setSkull(SKULL_NONE);

	Access::now += 7 * DAY - 1;
	victim.clear();
	victim->onThink(1000);
	CHECK(victim.sent().find("no longer take revenge") == std::string::npos);
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_ORANGE);

	Access::now += 1;
	victim->onThink(1000);
	CHECK(victim.sent().find("You can no longer take revenge on Killer") != std::string::npos);
	CHECK(victim->getSkullClient(killer.player.get()) == SKULL_NONE);
	victim.clear();
	victim->onThink(1000);
	CHECK(victim.sent().find("no longer take revenge") == std::string::npos);

	f.hit(victim.player, killer, 100);
	CHECK(victim->getSkull() == SKULL_WHITE);
}

TEST_CASE(last_hit_and_most_damage_are_judged_once_each)
{
	Fixture f;
	auto& lastHit = f.add(1, "Last Hit");
	auto& mostDamage = f.add(2, "Most Damage");
	auto& helper = f.add(3, "Helper");
	auto& victim = f.add(4, "Victim");
	f.hit(mostDamage.player, victim, 500);
	f.hit(helper.player, victim, 50);
	f.hit(lastHit.player, victim, 100);
	f.die(victim);
	CHECK(f.dayKills(lastHit) == 1);
	CHECK(f.dayKills(mostDamage) == 1);
	CHECK(f.dayKills(helper) == 0);
	// Nobody stays marked as attacker of a dead player.
	for (const auto* attacker : {&lastHit, &mostDamage, &helper}) {
		CHECK(!attacker->player->hasAttacked(victim.player.get()));
	}
}

TEST_CASE(a_summon_counts_for_its_master_and_only_once)
{
	Fixture f;
	auto& master = f.add(1, "Master");
	auto& victim = f.add(2, "Victim");
	const auto first = f.summon(master);
	const auto second = f.summon(master);

	master->onAttackedCreature(victim.player);
	victim->addDamagePoints(master.player, 300);
	victim->addDamagePoints(second, 200);
	victim->addDamagePoints(first, 100);
	CHECK(first->onKilledCreature(victim.player));
	// Any other callback for the same death adds nothing.
	CHECK(!second->onKilledCreature(victim.player));
	CHECK(!master->onKilledCreature(victim.player, false));
	CHECK(f.dayKills(master) == 1);

	f.die(victim);
	CHECK(f.dayKills(master) == 1);
	f.murder(master, victim);
	CHECK(f.dayKills(master) == 2);
}

TEST_CASE(fights_that_never_counted_still_do_not)
{
	Fixture f;
	auto& killer = f.add(1, "Killer");
	auto& victim = f.add(2, "Victim");

	victim->setSkull(SKULL_WHITE);
	f.murder(killer, victim);
	CHECK(f.dayKills(killer) == 0);

	victim->setSkull(SKULL_NONE);
	f.hit(killer.player, victim, 100);
	victim->addAttacked(killer.player.get());
	f.die(victim);
	CHECK(f.dayKills(killer) == 0);

	g_game.setWorldType(WORLD_TYPE_PVP_ENFORCED);
	f.murder(killer, victim);
	CHECK(f.dayKills(killer) == 0);
	g_game.setWorldType(WORLD_TYPE_PVP);

	f.tile->setFlag(TILESTATE_PVPZONE);
	f.murder(killer, victim);
	CHECK(f.dayKills(killer) == 0);
	CHECK(Access::queries.empty());
}

TEST_CASE(a_new_name_keeps_the_kills_and_is_the_one_shown)
{
	Fixture f;
	auto& killer = f.add(1, "Old Name");
	auto& victim = f.add(2, "Victim");
	f.murder(killer, victim);
	killer->setName("New Name");
	g_unjustifiedKills.updateKillerName(1, killer->getName());
	CHECK(f.dayKills(killer) == 1);
	CHECK(g_unjustifiedKills.getKillerName(1) == "New Name");
	CHECK(victim->canTakeRevenge(killer.player.get()));
}

TEST_CASE(the_frag_timer_mode_keeps_its_skulls_and_only_records)
{
	Fixture f;
	ConfigManager::setBoolean(ConfigManager::UNJUSTIFIED_KILLS_BY_PERIOD, false);
	auto& killer = f.add(1, "Killer");
	auto& mostDamage = f.add(3, "Most Damage");
	auto& victim = f.add(2, "Victim");
	for (int kill = 1; kill <= 6; ++kill) {
		f.murder(killer, victim);
		CHECK(killer->getSkullTicks() == kill * DAY);
		const Skulls_t skull = killer->getSkull();
		CHECK(kill >= 6 ? skull == SKULL_BLACK : kill >= 3 ? skull == SKULL_RED : skull != SKULL_RED);
		CHECK(readPanel(killer).situations == kill);
	}
	CHECK(f.dayKills(killer) == 6);
	CHECK(g_unjustifiedKills.getRevenges(2).empty());
	CHECK(!victim->canTakeRevenge(killer.player.get()));

	f.hit(mostDamage.player, victim, 500);
	f.hit(killer.player, victim, 100);
	f.die(victim);
	CHECK(f.dayKills(mostDamage) == 0);
	CHECK(mostDamage->getSkullTicks() == 0);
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
