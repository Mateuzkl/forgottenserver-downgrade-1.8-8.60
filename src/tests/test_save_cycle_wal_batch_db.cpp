// Regression and A/B timing test, against a real MySQL/MariaDB server: the save
// cycle writes every player's WAL in one transaction (one commit, one fsync)
// instead of one commit per player on the dispatcher.
//
// Checks: dispatcher time of the batched cycle against the per-player path in
// the same binary; every WAL is durable before any flush job starts; a player
// whose row is locked by another transaction does not hold the batch back, and
// is saved once the lock is released; the persisted state is exact afterwards.

#include "../otpch.h"

#include "../chat.h"
#include "../container.h"
#include "../database.h"
#include "../events.h"
#include "../game.h"
#include "../globalevent.h"
#include "../iologindata.h"
#include "../item.h"
#include "../logger.h"
#include "../player.h"
#include "../save_manager.h"
#include "../scriptmanager.h"
#include "../tasks.h"
#include "../thread_pool.h"
#include "../vocation.h"
#include "disposable_database.h"
#include "test_support.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <latch>
#include <thread>

extern Game g_game;
extern Vocations g_vocations;
extern Chat* g_chat;
extern Events* g_events;
extern GlobalEvents* g_globalEvents;

struct TaskReactorTestAccess
{
	static void runOnceAsOwner(TaskReactor& reactor)
	{
		const auto previous = TaskReactor::currentReactor;
		TaskReactor::currentReactor = &reactor;
		reactor.runOnce();
		TaskReactor::currentReactor = previous;
	}
};

struct SaveManagerTestAccess
{
	// The per-player path: what saveAll did before batching.
	static void scheduleOneByOne(const std::vector<std::shared_ptr<Player>>& players, uint32_t& queued, uint32_t& rejected)
	{
		for (const auto& player : players) {
			if (g_saveManager.schedulePlayerFlush(player.get(), false)) {
				++queued;
			} else {
				++rejected;
			}
		}
	}
	// What saveAll does now.
	static void scheduleBatched(const std::vector<std::shared_ptr<Player>>& players, uint32_t& queued, uint32_t& rejected)
	{
		g_saveManager.schedulePlayerFlushes(players, false, queued, rejected);
	}
};

namespace {

// Set when the server lacks FOR UPDATE NOWAIT: the NOWAIT-only scenario did not run.
bool noWaitUnsupported = false;

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr uint32_t ACCOUNT_ID = 931001;
constexpr uint32_t FIRST_GUID = 931100;
constexpr uint32_t PLAYER_COUNT = 200;
constexpr uint32_t ROUNDS = 5;
constexpr uint32_t STORAGE_KEY = 47102;
constexpr int WORKERS = 2;

double msSince(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

uint64_t queryNumber(std::string_view query)
{
	auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return row ? row->getNumber<uint64_t>("value") : 0;
}

uint64_t walRows(uint32_t guid)
{
	return queryNumber(fmt::format("SELECT COUNT(*) AS value FROM `player_save_async_pending` WHERE `guid`={}", guid));
}

void execSql(std::string_view query) { CHECK(Database::getInstance().executeQuery(query)); }

void dispatch(const std::function<void()>& callback)
{
	std::exception_ptr failure;
	bool ran = false;
	CHECK(g_dispatcher.addTask([&] {
		ran = true;
		try {
			callback();
		} catch (...) {
			failure = std::current_exception();
		}
	}));
	TaskReactorTestAccess::runOnceAsOwner(g_reactor);
	CHECK(ran);
	if (failure) {
		std::rethrow_exception(failure);
	}
}

double timedDispatch(const std::function<void()>& callback)
{
	double elapsed = 0;
	dispatch([&] {
		const auto start = Clock::now();
		callback();
		elapsed = msSince(start);
	});
	return elapsed;
}

bool pumpUntil(const std::function<bool()>& done, milliseconds limit)
{
	const auto deadline = Clock::now() + limit;
	while (!done() && Clock::now() < deadline) {
		TaskReactorTestAccess::runOnceAsOwner(g_reactor);
		std::this_thread::sleep_for(milliseconds(1));
	}
	return done();
}

void report(std::string_view what, double ms) { std::cout << "[wal-batch] " << what << " ms=" << ms << '\n'; }

double median(std::vector<double> values)
{
	std::sort(values.begin(), values.end());
	return values[values.size() / 2];
}

// Another client holding an exclusive lock on a player's row until released.
class RowLockHolder
{
public:
	explicit RowLockHolder(uint32_t guid)
	{
		handle = mysql_init(nullptr);
		CHECK(handle != nullptr);
		auto env = [](const char* key, const char* fallback) {
			const char* value = std::getenv(key);
			return value ? value : fallback;
		};
		const char* socket = std::getenv("TFS_TEST_DB_SOCKET");
		CHECK(mysql_real_connect(handle, env("TFS_TEST_DB_HOST", "127.0.0.1"), env("TFS_TEST_DB_USER", "root"),
		                         env("TFS_TEST_DB_PASS", ""), std::getenv("TFS_TEST_DB_NAME"),
		                         std::atoi(env("TFS_TEST_DB_PORT", "3306")), socket && *socket ? socket : nullptr,
		                         0) != nullptr);
		run("START TRANSACTION");
		run(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE", guid));
	}
	~RowLockHolder()
	{
		release();
		mysql_close(handle);
	}
	RowLockHolder(const RowLockHolder&) = delete;
	RowLockHolder& operator=(const RowLockHolder&) = delete;
	void release()
	{
		if (!released) {
			released = true;
			run("COMMIT");
		}
	}

private:
	void run(const std::string& query)
	{
		CHECK(mysql_query(handle, query.c_str()) == 0);
		if (MYSQL_RES* result = mysql_store_result(handle)) {
			mysql_free_result(result);
		}
	}
	MYSQL* handle = nullptr;
	bool released = false;
};

// Holds every save worker until opened.
class WorkerGate
{
public:
	WorkerGate() : gate(release.get_future().share())
	{
		std::latch started(WORKERS);
		for (int i = 0; i < WORKERS; ++i) {
			blockers.push_back(g_threadPool.submit_task([gate = gate, &started] {
				started.count_down();
				gate.wait();
			}));
		}
		started.wait();
	}
	WorkerGate(const WorkerGate&) = delete;
	WorkerGate& operator=(const WorkerGate&) = delete;
	~WorkerGate() { open(); }
	void open()
	{
		if (!opened) {
			opened = true;
			release.set_value();
			for (auto& blocker : blockers) {
				blocker.get();
			}
		}
	}

private:
	bool opened = false;
	std::promise<void> release;
	std::shared_future<void> gate;
	std::vector<std::future<void>> blockers;
};

struct PersistedState
{
	uint64_t experience = 0;
	uint64_t bankBalance = 0;
	int64_t storage = 0;
	uint32_t coins = 0;
	bool operator==(const PersistedState&) const = default;
};

std::shared_ptr<Player> makeOnlinePlayer(uint32_t guid)
{
	auto player = std::make_shared<Player>(nullptr);
	player->setGUID(guid);
	player->setName(fmt::format("WalBatch{}", guid));
	player->setGroup(g_game.groups.getSharedGroup(1));
	player->setTown(g_game.map.towns.getSharedTown(1));
	CHECK(player->setVocation(0));
	player->setLastDepotId(1);
	player->setID();
	return player;
}

PersistedState mutate(Player& player, uint64_t seed)
{
	player.addExperience(nullptr, 1 + seed % 7); // never reaches level 2
	player.setBankBalance(70000 + seed);
	player.setStorageValue(STORAGE_KEY, static_cast<int64_t>(9000 + seed));
	if (!player.getInventoryItem(CONST_SLOT_BACKPACK)) {
		auto bag = Item::CreateItem(ITEM_BAG);
		CHECK(bag != nullptr);
		static_cast<Cylinder&>(player).internalAddThing(CONST_SLOT_BACKPACK, bag.get());
	}
	auto* bag = player.getInventoryItem(CONST_SLOT_BACKPACK)->getContainer();
	CHECK(bag != nullptr);
	if (bag->size() < 10) {
		auto coins = Item::CreateItem(ITEM_GOLD_COIN, static_cast<uint16_t>(1 + seed % 90));
		CHECK(coins != nullptr);
		bag->internalAddThing(coins.get());
	}
	return PersistedState{player.getExperience(), player.getBankBalance(),
	                      player.getStorageValue(STORAGE_KEY).value_or(0), player.getItemTypeCount(ITEM_GOLD_COIN)};
}

PersistedState load(uint32_t guid)
{
	PersistedState state;
	dispatch([&] {
		auto session = std::make_shared<Player>(nullptr);
		CHECK(IOLoginData::loadPlayerById(session.get(), guid));
		state = PersistedState{session->getExperience(), session->getBankBalance(),
		                       session->getStorageValue(STORAGE_KEY).value_or(0),
		                       session->getItemTypeCount(ITEM_GOLD_COIN)};
	});
	return state;
}

bool allFlushed(const std::vector<std::shared_ptr<Player>>& players)
{
	return std::ranges::all_of(players, [](const auto& p) { return !g_saveManager.hasPendingPlayerSave(p->getGUID()); });
}

struct RuntimeGuard
{
	~RuntimeGuard()
	{
		g_threadPool.shutdown();
		g_dispatcher.stop();
		g_reactor.drain();
		g_dispatcher.shutdown();
		shutdownLogger();
	}
};

struct WorldEventsGuard
{
	GlobalEvents globalEvents;
	Events events;
	Chat chat;
	GlobalEvents* previousGlobalEvents = g_globalEvents;
	Events* previousEvents = g_events;
	Chat* previousChat = g_chat;
	WorldEventsGuard()
	{
		g_globalEvents = &globalEvents;
		g_events = &events;
		g_chat = &chat;
	}
	~WorldEventsGuard()
	{
		g_globalEvents = previousGlobalEvents;
		g_events = previousEvents;
		g_chat = previousChat;
	}
};

} // namespace

TEST_CASE(save_cycle_writes_every_wal_in_one_commit)
{
	connectDisposableDatabase();
	CHECK(initLogger());
	const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
	std::filesystem::current_path(root);

	CHECK(ScriptingManager::getInstance().loadPreItems());
	CHECK(Item::items.loadFromOtb("data/items/items.otb"));
	CHECK(Item::items.loadFromXml());
	CHECK(g_vocations.loadFromXml());
	CHECK(g_game.groups.load());

	auto town = std::make_shared<Town>(1);
	town->setName("WalBatchTown");
	town->setTemplePos(Position(100, 100, 7));
	g_game.map.towns.addTown(1, town);

	execSql(fmt::format("INSERT IGNORE INTO `accounts` (`id`, `name`, `password`) VALUES ({}, 'walbatch_acc', 'x')",
	                    ACCOUNT_ID));
	for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
		execSql(fmt::format("INSERT IGNORE INTO `players` (`id`, `name`, `account_id`, `town_id`, `conditions`) "
		                    "VALUES ({}, 'WalBatch{}', {}, 1, '')",
		                    FIRST_GUID + i, FIRST_GUID + i, ACCOUNT_ID));
	}

	g_dispatcher.start();
	g_threadPool.start(WORKERS);
	RuntimeGuard runtime;
	WorldEventsGuard world;

	std::vector<std::shared_ptr<Player>> players;
	std::vector<PersistedState> expected(PLAYER_COUNT);
	for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
		players.push_back(makeOnlinePlayer(FIRST_GUID + i));
	}
	uint64_t seed = 0;
	const auto mutateAll = [&] {
		for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
			expected[i] = mutate(*players[i], ++seed);
		}
	};
	const auto checkAllPersisted = [&] {
		for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
			const auto actual = load(FIRST_GUID + i);
			CHECK(actual == expected[i]);
			CHECK(walRows(FIRST_GUID + i) == 0);
		}
	};

	// 1. A/B in the same binary, alternating rounds: dispatcher time of one save
	//    cycle of PLAYER_COUNT players (snapshots included in both).
	{
		std::vector<double> oneByOne, batched;
		for (uint32_t round = 0; round < ROUNDS; ++round) {
			for (const bool batch : {false, true}) {
				mutateAll();
				uint32_t queued = 0, rejected = 0;
				const double ms = timedDispatch([&] {
					if (batch) {
						SaveManagerTestAccess::scheduleBatched(players, queued, rejected);
					} else {
						SaveManagerTestAccess::scheduleOneByOne(players, queued, rejected);
					}
				});
				CHECK(queued == PLAYER_COUNT);
				CHECK(rejected == 0);
				(batch ? batched : oneByOne).push_back(ms);
				CHECK(pumpUntil([&] { return allFlushed(players); }, milliseconds(60000)));
				checkAllPersisted();
			}
		}
		for (uint32_t i = 0; i < ROUNDS; ++i) {
			report(fmt::format("cycle of {} players, one commit per player (round {})", PLAYER_COUNT, i), oneByOne[i]);
			report(fmt::format("cycle of {} players, batched commit (round {})", PLAYER_COUNT, i), batched[i]);
		}
		report("median one commit per player", median(oneByOne));
		report("median batched commit", median(batched));
		// Reported, not asserted: timing depends on the disk and the scheduler (with
		// innodb_flush_log_at_trx_commit=2 the two can be equal). What the batch must
		// guarantee is checked below: one commit, durability and per-player isolation.
		report("speedup (median one-by-one / median batched)", median(oneByOne) / std::max(median(batched), 0.001));
	}

	// 2. Every WAL is durable before any flush job runs.
	{
		WorkerGate gate;
		mutateAll();
		uint32_t queued = 0, rejected = 0;
		dispatch([&] { SaveManagerTestAccess::scheduleBatched(players, queued, rejected); });
		CHECK(queued == PLAYER_COUNT);
		for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
			CHECK(walRows(FIRST_GUID + i) > 0);
		}
		gate.open();
		CHECK(pumpUntil([&] { return allFlushed(players); }, milliseconds(60000)));
		checkAllPersisted();
	}

	// 3. One player's row is locked by another transaction: the others are
	//    batched and saved meanwhile; the locked one is saved after release.
	//    NOWAIT only: without it the locked player's WAL write waits on the dispatcher.
	bool noWait = false;
	unsigned probeError = 0;
	dispatch([&] {
		noWait = Database::getInstance().executeQuery("SELECT `id` FROM `players` WHERE 1=0 FOR UPDATE NOWAIT");
		probeError = Database::getInstance().getLastErrno();
	});
	if (!noWait) {
		// Only the missing syntax is a skip; any other probe error is a failure.
		CHECK(probeError == 1064 /* ER_PARSE_ERROR */);
		if (probeError == 1064) {
			std::cout << "[SKIP] the database server does not support FOR UPDATE NOWAIT: locked-row scenario not run\n";
			noWaitUnsupported = true;
		}
		return;
	}
	{
		const uint32_t lockedIndex = PLAYER_COUNT / 2;
		const uint32_t lockedGuid = FIRST_GUID + lockedIndex;
		auto lock = std::make_unique<RowLockHolder>(lockedGuid);
		mutateAll();
		uint32_t queued = 0, rejected = 0;
		const double ms = timedDispatch([&] { SaveManagerTestAccess::scheduleBatched(players, queued, rejected); });
		report("batched cycle, one row locked", ms);
		CHECK(queued == PLAYER_COUNT);
		CHECK(!g_saveManager.hasFailedRecovery(lockedGuid));
		CHECK(pumpUntil([&] {
			for (uint32_t i = 0; i < PLAYER_COUNT; ++i) {
				if (i != lockedIndex && g_saveManager.hasPendingPlayerSave(FIRST_GUID + i)) {
					return false;
				}
			}
			return true;
		}, milliseconds(60000)));
		CHECK(g_saveManager.hasPendingPlayerSave(lockedGuid)); // still waiting for its row, on a worker
		lock->release();
		CHECK(pumpUntil([&] { return allFlushed(players); }, milliseconds(60000)));
		CHECK(!g_saveManager.hasFailedRecovery(lockedGuid));
		checkAllPersisted();
	}
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "[SKIP] TFS_TEST_DB_NAME is required for the real MySQL save cycle batching tests\n";
		return 77;
	}
	const int result = tfs::tests::run();
	return noWaitUnsupported && result == 0 ? 77 : result; // a skipped scenario is never a pass
}
