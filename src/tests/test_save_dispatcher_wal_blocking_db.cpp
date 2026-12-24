// Regression tests, against a real MySQL/MariaDB server: database row locks
// must never stall the game dispatcher during player saves.
//
// Before the fix, the WAL write (`player_save_async_pending`) ran on the
// dispatcher and waited for row locks: its foreign key needs a shared lock on
// the player's `players` row, which another transaction (or the player's own
// in-flight flush) may hold. The whole game froze for innodb_lock_wait_timeout
// (50 s by default) per attempt, then the player was quarantined.
//
// Every scenario measures how long the dispatcher spent inside the save call,
// checks that it keeps running tasks while the row stays locked, and that the
// final persisted state (experience, bank balance, storage, items) is exact.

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
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <latch>
#include <random>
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
	// The save cycle's per-player save (saveAll): ordered, not required to be durable now.
	static bool orderedSave(Player& player) { return g_saveManager.schedulePlayerFlush(&player); }
	static void preserveVolatile(std::string_view reason) { g_saveManager.preserveVolatileSnapshots(reason); }
	static bool workerWalCommitted(uint32_t guid)
	{
		const auto active = g_saveManager.activeFlushes.find(guid);
		return active != g_saveManager.activeFlushes.end() && active->second.walCommitted->load();
	}
};

namespace {

bool orderedSave(Player& player) { return SaveManagerTestAccess::orderedSave(player); }
bool noWaitUnsupported = false;

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr uint32_t ACCOUNT_ID = 930001;
constexpr uint32_t PLAYER_ROW_LOCK = 930011;
constexpr uint32_t PLAYER_OTHER = 930012;
constexpr uint32_t PLAYER_SELF = 930013;
constexpr uint32_t PLAYER_DURABLE = 930014;
constexpr uint32_t PLAYER_CRASH = 930015;
constexpr uint32_t PLAYER_SHUTDOWN = 930016;
constexpr uint32_t PLAYER_WAL_FAIL = 930017;
constexpr uint32_t PLAYER_GAP = 930018;
constexpr uint32_t PLAYER_VOLATILE = 930019;
constexpr uint32_t MASS_FIRST = 930100;
constexpr uint32_t MASS_COUNT = 40;
constexpr uint32_t STORAGE_KEY = 47101;
constexpr int LOCK_WAIT_TIMEOUT_SECONDS = 2;
constexpr int WORKER_LOCK_WAIT_SECONDS = 30;
constexpr int WORKERS = 2;
// Half the lock wait the dispatcher used to sit through (2 s here, 50 s by
// default): a lock wait always exceeds it. A tighter budget measures disk speed
// instead, because the WAL commit still fsyncs on the dispatcher: on a WSL2
// virtual disk a single commit took up to 418 ms with no lock involved, and
// under 3 ms with innodb_flush_log_at_trx_commit=2.
constexpr milliseconds DISPATCHER_BUDGET{LOCK_WAIT_TIMEOUT_SECONDS * 1000 / 2};

double msSince(Clock::time_point start)
{
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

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

// Milliseconds the dispatcher spent running `callback`.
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

// Stand-in for the game loop (movement, combat, monsters, Lua events, scheduler
// tasks all run as dispatcher tasks): posts a task every 2 ms for `window` and
// returns the worst time one took to be picked up and run.
double worstDispatcherLatency(milliseconds window)
{
	double worst = 0;
	uint32_t ran = 0;
	const auto deadline = Clock::now() + window;
	while (Clock::now() < deadline) {
		const auto posted = Clock::now();
		double latency = -1;
		CHECK(g_dispatcher.addTask([&] {
			latency = msSince(posted);
			++ran;
		}));
		TaskReactorTestAccess::runOnceAsOwner(g_reactor);
		worst = std::max(worst, latency < 0 ? msSince(posted) : latency);
		std::this_thread::sleep_for(milliseconds(2));
	}
	CHECK(ran > 0);
	return worst;
}

void report(std::string_view what, double ms) { std::cout << "[wal-blocking] " << what << " ms=" << ms << '\n'; }

class Connection
{
public:
	Connection()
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
	}
	~Connection() { mysql_close(handle); }
	Connection(const Connection&) = delete;
	Connection& operator=(const Connection&) = delete;
	void run(const std::string& query) { CHECK(tryRun(query)); }
	bool tryRun(const std::string& query)
	{
		const bool ok = mysql_query(handle, query.c_str()) == 0;
		if (MYSQL_RES* result = mysql_store_result(handle)) {
			mysql_free_result(result);
		}
		return ok;
	}
	unsigned int lastErrno() { return mysql_errno(handle); }

private:
	MYSQL* handle = nullptr;
};
// For code outside this namespace, where ::Connection (the server's) makes the name ambiguous.
using TestConnection = Connection;

// Another client (an AAC, a tool, a slow statement) holding an exclusive lock
// on some rows until released.
class RowLockHolder
{
public:
	// isolation: e.g. "REPEATABLE READ" for a gap lock, which the server default may not give.
	explicit RowLockHolder(const std::string& lockingSelect, std::string_view isolation = {})
	{
		if (!isolation.empty()) {
			connection.run(fmt::format("SET TRANSACTION ISOLATION LEVEL {}", isolation));
		}
		connection.run("START TRANSACTION");
		connection.run(lockingSelect);
	}
	explicit RowLockHolder(uint32_t guid) :
	    RowLockHolder(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE", guid))
	{}
	~RowLockHolder()
	{
		try {
			release();
		} catch (...) {
			std::cerr << "[wal-blocking] row lock release failed during cleanup\n";
		}
	}
	void release()
	{
		if (!released) {
			released = true;
			connection.run("COMMIT");
		}
	}
	// Releases from another thread after `delay` (mysql client calls need a
	// per-thread init).
	std::jthread releaseAfter(milliseconds delay)
	{
		return std::jthread([this, delay] {
			mysql_thread_init();
			std::this_thread::sleep_for(delay);
			release();
			mysql_thread_end();
		});
	}

private:
	Connection connection;
	bool released = false;
};

// True once some other session holds this player's `players` row: a NOWAIT
// locking read from a fresh session is refused (MySQL 3572, MariaDB 1205).
bool playersRowLockedElsewhere(Connection& probe, uint32_t guid)
{
	probe.run("START TRANSACTION");
	const bool free = probe.tryRun(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE NOWAIT", guid));
	const unsigned int error = free ? 0 : probe.lastErrno();
	probe.run("ROLLBACK");
	return error == 3572 || error == 1205;
}

// Polls until the player's own flush holds its `players` row, instead of
// sleeping a fixed time and hoping the worker got there.
bool waitForFlushHoldingRow(uint32_t guid, milliseconds limit)
{
	Connection probe;
	const auto deadline = Clock::now() + limit;
	while (Clock::now() < deadline) {
		if (playersRowLockedElsewhere(probe, guid)) {
			return true;
		}
		std::this_thread::sleep_for(milliseconds(5));
	}
	return false;
}

// Sets innodb_lock_wait_timeout on every worker's own session (one task per worker).
void setWorkerLockWait(int seconds)
{
	const std::string query = fmt::format("SET SESSION innodb_lock_wait_timeout={}", seconds);
	std::latch everyWorker(WORKERS);
	std::vector<std::future<bool>> sessions;
	for (int i = 0; i < WORKERS; ++i) {
		sessions.push_back(g_threadPool.submit_task([&] {
			const bool ok = Database::getInstance().executeQuery(query);
			everyWorker.arrive_and_wait();
			return ok;
		}));
	}
	for (auto& session : sessions) {
		CHECK(session.get());
	}
}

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
		started.wait(); // every worker is parked here, none is free to run a save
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
};

std::shared_ptr<Player> makeOnlinePlayer(uint32_t guid)
{
	auto player = std::make_shared<Player>(nullptr);
	player->setGUID(guid);
	player->setName(fmt::format("WalBlock{}", guid));
	player->setGroup(g_game.groups.getSharedGroup(1));
	player->setTown(g_game.map.towns.getSharedTown(1));
	CHECK(player->setVocation(0));
	player->setLastDepotId(1);
	player->setID();
	return player;
}

PersistedState mutate(Player& player, uint64_t seed)
{
	player.addExperience(nullptr, 10 + seed % 40); // never reaches level 2
	player.setBankBalance(60000 + seed);
	player.setStorageValue(STORAGE_KEY, static_cast<int64_t>(8000 + seed));
	if (!player.getInventoryItem(CONST_SLOT_BACKPACK)) {
		auto bag = Item::CreateItem(ITEM_BAG);
		CHECK(bag != nullptr);
		static_cast<Cylinder&>(player).internalAddThing(CONST_SLOT_BACKPACK, bag.get());
	}
	auto* bag = player.getInventoryItem(CONST_SLOT_BACKPACK)->getContainer();
	CHECK(bag != nullptr);
	auto coins = Item::CreateItem(ITEM_GOLD_COIN, static_cast<uint16_t>(1 + seed % 90));
	CHECK(coins != nullptr);
	bag->internalAddThing(coins.get());
	return PersistedState{player.getExperience(), player.getBankBalance(),
	                      player.getStorageValue(STORAGE_KEY).value_or(0), player.getItemTypeCount(ITEM_GOLD_COIN)};
}

PersistedState loadAsNewSession(uint32_t guid)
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

bool sameState(const PersistedState& a, const PersistedState& b)
{
	if (a.experience != b.experience || a.bankBalance != b.bankBalance || a.storage != b.storage ||
	    a.coins != b.coins) {
		std::cerr << "  expected exp=" << a.experience << " bank=" << a.bankBalance << " storage=" << a.storage
		          << " coins=" << a.coins << "\n  actual   exp=" << b.experience << " bank=" << b.bankBalance
		          << " storage=" << b.storage << " coins=" << b.coins << '\n';
		return false;
	}
	return true;
}

bool flushed(uint32_t guid) { return !g_saveManager.hasPendingPlayerSave(guid); }

struct BarrierProbe
{
	std::atomic<bool> fired{false};
	std::atomic<bool> drained{false};
	void attach(uint32_t guid)
	{
		g_saveManager.drainPlayerFlushAsync(guid, [this](bool ok) {
			drained.store(ok, std::memory_order_release);
			fired.store(true, std::memory_order_release);
		});
	}
};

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

void seedCharacters()
{
	execSql(fmt::format("INSERT IGNORE INTO `accounts` (`id`, `name`, `password`) VALUES ({}, 'walblock_acc', 'x')",
	                    ACCOUNT_ID));
	std::vector<uint32_t> guids{PLAYER_ROW_LOCK, PLAYER_OTHER,    PLAYER_SELF,    PLAYER_DURABLE,
	                            PLAYER_CRASH,    PLAYER_SHUTDOWN, PLAYER_WAL_FAIL, PLAYER_GAP, PLAYER_VOLATILE};
	for (uint32_t i = 0; i < MASS_COUNT; ++i) {
		guids.push_back(MASS_FIRST + i);
	}
	for (uint32_t guid : guids) {
		execSql(fmt::format("INSERT IGNORE INTO `players` (`id`, `name`, `account_id`, `town_id`, `conditions`) "
		                    "VALUES ({}, 'WalBlock{}', {}, 1, '')",
		                    guid, guid, ACCOUNT_ID));
	}
	// The in-flight flush of PLAYER_SELF updates this row after `players`.
	execSql(fmt::format("INSERT IGNORE INTO `player_storage` (`player_id`, `key`, `value`) VALUES ({}, {}, 1)",
	                    PLAYER_SELF, STORAGE_KEY));
}

} // namespace

TEST_CASE(row_locks_never_stall_the_dispatcher_during_saves)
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
	town->setName("WalBlockTown");
	town->setTemplePos(Position(100, 100, 7));
	g_game.map.towns.addTown(1, town);

	seedCharacters();

	g_dispatcher.start();
	g_threadPool.start(WORKERS);
	RuntimeGuard runtime;
	WorldEventsGuard world;

	// Shorten the lock wait on this test's own sessions only (Database keeps one
	// connection per thread): this thread, the dispatcher and every worker.
	const std::string shortLockWait =
	    fmt::format("SET SESSION innodb_lock_wait_timeout={}", LOCK_WAIT_TIMEOUT_SECONDS);
	execSql(shortLockWait);
	dispatch([&] { execSql(shortLockWait); });
	// The workers wait long enough that no scenario's worker gives up while the
	// test still holds a lock on purpose (scenario 7 shortens it again).
	setWorkerLockWait(WORKER_LOCK_WAIT_SECONDS);

	bool noWait = false;
	unsigned probeError = 0;
	dispatch([&] {
		noWait = Database::getInstance().executeQuery("SELECT `id` FROM `players` WHERE 1=0 FOR UPDATE NOWAIT");
		probeError = Database::getInstance().getLastErrno();
	});
	if (!noWait) {
		// Only the missing syntax is a skip; any other probe error is a failure.
		if (probeError != 1064 /* ER_PARSE_ERROR */) {
			CHECK(probeError == 1064);
			return;
		}
		// Without NOWAIT (MySQL < 8.0.1, MariaDB < 10.3) the save waits for locks, as before.
		std::cout << "[SKIP] the database server does not support FOR UPDATE NOWAIT\n";
		noWaitUnsupported = true;
		return;
	}

	// 1. Another transaction holds the player's `players` row (the original
	//    report: the WAL insert's foreign key waited for it on the dispatcher).
	//    Other players keep saving meanwhile.
	{
		std::cout << "[wal-blocking] external row lock\n";
		auto online = makeOnlinePlayer(PLAYER_ROW_LOCK);
		auto other = makeOnlinePlayer(PLAYER_OTHER);
		PersistedState expected, otherExpected;
		auto lock = std::make_unique<RowLockHolder>(PLAYER_ROW_LOCK);
#ifdef TFS_SAVE_MANAGER_NOWAIT
		// savePlayer() promises a durable WAL: with the row locked it refuses at
		// once, writes and queues nothing, and does not quarantine.
		SaveManager::DurableSaveResult durable{};
		const double durableMs = timedDispatch([&] {
			mutate(*online, 1);
			durable = g_saveManager.savePlayerDurable(online.get());
		});
		report("savePlayer (durable), row locked by another transaction", durableMs);
		CHECK(durable == SaveManager::DurableSaveResult::Busy);
		CHECK(durableMs < DISPATCHER_BUDGET.count());
		CHECK(!g_saveManager.hasPendingPlayerSave(PLAYER_ROW_LOCK));
		CHECK(walRows(PLAYER_ROW_LOCK) == 0);
		dispatch([&] { CHECK(!g_saveManager.canSaveDurableNow(PLAYER_ROW_LOCK)); });
		dispatch([&] { CHECK(g_saveManager.canSaveDurableNow(PLAYER_OTHER)); });
#endif
		// The save cycle's save is ordered: queued now, written by a worker.
		bool queued = false;
		const double saveMs = timedDispatch([&] {
			expected = mutate(*online, 1);
			queued = orderedSave(*online);
		});
		report("save cycle save, row locked by another transaction", saveMs);
		CHECK(queued);
		CHECK(saveMs < DISPATCHER_BUDGET.count());
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_ROW_LOCK));

		const double latency = worstDispatcherLatency(milliseconds(400));
		report("worst dispatcher task latency while the row stays locked", latency);
		CHECK(latency < DISPATCHER_BUDGET.count());

		const double otherMs = timedDispatch([&] {
			otherExpected = mutate(*other, 2);
			CHECK(g_saveManager.savePlayer(other.get())); // durable: its WAL is written now
		});
		report("savePlayer of another player meanwhile", otherMs);
		CHECK(walRows(PLAYER_OTHER) > 0 || flushed(PLAYER_OTHER));
		CHECK(otherMs < DISPATCHER_BUDGET.count());
		CHECK(pumpUntil([] { return flushed(PLAYER_OTHER); }, milliseconds(5000)));
		CHECK(sameState(otherExpected, loadAsNewSession(PLAYER_OTHER)));
		CHECK(!flushed(PLAYER_ROW_LOCK)); // still waiting for its row, on a worker

		lock->release();
		CHECK(pumpUntil([] { return flushed(PLAYER_ROW_LOCK); }, milliseconds(10000)));
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_ROW_LOCK));
		CHECK(walRows(PLAYER_ROW_LOCK) == 0);
		CHECK(sameState(expected, loadAsNewSession(PLAYER_ROW_LOCK)));
	}

	// 2. The player's own flush is in flight and holds its `players` row while it
	//    waits on another lock (a slow statement): a newer save of the same
	//    player must not queue behind that transaction on the dispatcher.
	{
		std::cout << "[wal-blocking] save behind the player's own in-flight flush\n";
		auto online = makeOnlinePlayer(PLAYER_SELF);
		PersistedState expected;
		auto childLock = std::make_unique<RowLockHolder>(
		    fmt::format("SELECT * FROM `player_storage` WHERE `player_id`={} AND `key`={} FOR UPDATE", PLAYER_SELF,
		                STORAGE_KEY));
		dispatch([&] {
			mutate(*online, 3);
			CHECK(orderedSave(*online));
		});
		// The worker has updated `players` and now waits for the storage row:
		// proven by polling, from another session, until that row is locked.
		CHECK(waitForFlushHoldingRow(PLAYER_SELF, milliseconds(10000)));
		CHECK(!flushed(PLAYER_SELF));

		bool queued = false;
		const double coalescedMs = timedDispatch([&] {
			expected = mutate(*online, 4);
			queued = orderedSave(*online);
		});
		report("save cycle save behind the in-flight flush", coalescedMs);
		CHECK(queued);
		CHECK(coalescedMs < DISPATCHER_BUDGET.count());

#ifdef TFS_SAVE_MANAGER_NOWAIT
		// savePlayer() (Supply Stash, Forge, Daily Reward) needs a durable WAL:
		// refused at once, nothing quarantined, the queued state untouched.
		SaveManager::DurableSaveResult stash{};
		const double stashMs = timedDispatch([&] { stash = g_saveManager.savePlayerDurable(online.get()); });
		report("savePlayer (durable) behind the in-flight flush", stashMs);
		CHECK(stash == SaveManager::DurableSaveResult::Busy);
		CHECK(stashMs < DISPATCHER_BUDGET.count());
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SELF));

		// player:save() needs the WAL durable now: it reports failure at once
		// (nothing written, nothing quarantined) instead of waiting.
		SaveManager::SyncSaveResult durable{};
		const double durableMs = timedDispatch([&] { durable = g_saveManager.savePlayerSyncResult(online.get()); });
		report("player:save() behind the in-flight flush", durableMs);
		CHECK(durable == SaveManager::SyncSaveResult::Failed);
		CHECK(durableMs < DISPATCHER_BUDGET.count());
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SELF));

		// Logout accepts the ordered queue.
		SaveManager::SyncSaveResult logout{};
		const double logoutMs = timedDispatch([&] {
			expected = mutate(*online, 5);
			logout = g_saveManager.savePlayerSyncResult(online.get(), true);
		});
		report("logout save behind the in-flight flush", logoutMs);
		CHECK(logout == SaveManager::SyncSaveResult::Queued);
		CHECK(logoutMs < DISPATCHER_BUDGET.count());
#endif

		const double latency = worstDispatcherLatency(milliseconds(300));
		report("worst dispatcher task latency while the flush is blocked", latency);
		CHECK(latency < DISPATCHER_BUDGET.count());

		BarrierProbe relogin;
		dispatch([&] { relogin.attach(PLAYER_SELF); });
		childLock->release();
		CHECK(pumpUntil([&] { return relogin.fired.load(); }, milliseconds(10000)));
		CHECK(relogin.drained.load());
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SELF));
		CHECK(walRows(PLAYER_SELF) == 0);
		CHECK(sameState(expected, loadAsNewSession(PLAYER_SELF)));
	}

#ifdef TFS_SAVE_MANAGER_NOWAIT
	// 3. Durable save and logout with the row locked and nothing in flight.
	{
		std::cout << "[wal-blocking] durable save and logout with the row locked\n";
		auto online = makeOnlinePlayer(PLAYER_DURABLE);
		const PersistedState before = loadAsNewSession(PLAYER_DURABLE);
		PersistedState expected;
		auto lock = std::make_unique<RowLockHolder>(PLAYER_DURABLE);

		SaveManager::SyncSaveResult durable{};
		const double durableMs = timedDispatch([&] {
			mutate(*online, 6);
			durable = g_saveManager.savePlayerSyncResult(online.get());
		});
		report("player:save(), row locked", durableMs);
		CHECK(durable == SaveManager::SyncSaveResult::Failed);
		CHECK(durableMs < DISPATCHER_BUDGET.count());
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_DURABLE));
		CHECK(!g_saveManager.hasPendingPlayerSave(PLAYER_DURABLE));
		CHECK(walRows(PLAYER_DURABLE) == 0);

		SaveManager::SyncSaveResult logout{};
		BarrierProbe relogin;
		const double logoutMs = timedDispatch([&] {
			expected = mutate(*online, 7);
			logout = g_saveManager.savePlayerSyncResult(online.get(), true);
			relogin.attach(PLAYER_DURABLE);
		});
		report("logout save, row locked", logoutMs);
		CHECK(logout == SaveManager::SyncSaveResult::Queued);
		CHECK(logoutMs < DISPATCHER_BUDGET.count());
		online.reset(); // the session is gone; the snapshot is self-contained

		// Relogin waits for the queued save; it never loads the stale row.
		CHECK(!pumpUntil([&] { return relogin.fired.load(); }, milliseconds(300)));
		CHECK(sameState(before, loadAsNewSession(PLAYER_DURABLE)));
		lock->release();
		CHECK(pumpUntil([&] { return relogin.fired.load(); }, milliseconds(10000)));
		CHECK(relogin.drained.load());
		CHECK(sameState(expected, loadAsNewSession(PLAYER_DURABLE)));
	}
#endif

	// 4. A save cycle of many players while one row is locked: queuing them all
	//    costs the dispatcher the same as with no lock at all.
	{
		std::cout << "[wal-blocking] many saves, one row locked\n";
		std::vector<std::shared_ptr<Player>> players;
		std::vector<PersistedState> expected(MASS_COUNT);
		for (uint32_t i = 0; i < MASS_COUNT; ++i) {
			players.push_back(makeOnlinePlayer(MASS_FIRST + i));
		}
		const double freeMs = timedDispatch([&] {
			for (uint32_t i = 0; i < MASS_COUNT; ++i) {
				mutate(*players[i], 100 + i);
				CHECK(orderedSave(*players[i]));
			}
		});
		CHECK(pumpUntil([&] {
			for (uint32_t i = 0; i < MASS_COUNT; ++i) {
				if (!flushed(MASS_FIRST + i)) {
					return false;
				}
			}
			return true;
		}, milliseconds(20000)));
		report(fmt::format("queue {} saves, no lock", MASS_COUNT), freeMs);

		auto lock = std::make_unique<RowLockHolder>(MASS_FIRST);
		// Each save is timed on its own: a lock wait shows up as one save that
		// lasts the whole lock wait timeout. The totals of the two loops are not
		// compared, because both depend on commit (fsync) latency, which varies
		// between runs by more than the budget.
		double slowestMs = 0.0;
		const double lockedMs = timedDispatch([&] {
			for (uint32_t i = 0; i < MASS_COUNT; ++i) {
				expected[i] = mutate(*players[i], 200 + i);
				const auto saveStart = std::chrono::steady_clock::now();
				CHECK(orderedSave(*players[i]));
				slowestMs = std::max(slowestMs, std::chrono::duration<double, std::milli>(
				                                    std::chrono::steady_clock::now() - saveStart).count());
			}
		});
		report(fmt::format("queue {} saves, first row locked", MASS_COUNT), lockedMs);
		report(fmt::format("slowest of {} saves, first row locked", MASS_COUNT), slowestMs);
		CHECK(slowestMs < DISPATCHER_BUDGET.count());
		// Every other player commits while the first row is still locked
		// (one worker waits for it, the other carries on).
		CHECK(pumpUntil([&] {
			for (uint32_t i = 1; i < MASS_COUNT; ++i) {
				if (!flushed(MASS_FIRST + i)) {
					return false;
				}
			}
			return true;
		}, milliseconds(20000)));
		CHECK(!flushed(MASS_FIRST));
		lock->release();
		CHECK(pumpUntil([] { return flushed(MASS_FIRST); }, milliseconds(10000)));
		for (uint32_t i = 0; i < MASS_COUNT; ++i) {
			CHECK(!g_saveManager.hasFailedRecovery(MASS_FIRST + i));
			CHECK(sameState(expected[i], loadAsNewSession(MASS_FIRST + i)));
		}
	}

	// 5. Shutdown with a deferred save still pending: the drain waits for the
	//    worker to write the WAL and the snapshot, and only then reports success.
	{
		std::cout << "[wal-blocking] shutdown with a deferred save\n";
		auto online = makeOnlinePlayer(PLAYER_SHUTDOWN);
		PersistedState expected;
		auto lock = std::make_unique<RowLockHolder>(PLAYER_SHUTDOWN);
		dispatch([&] {
			expected = mutate(*online, 8);
			CHECK(orderedSave(*online));
		});
		auto releaser = lock->releaseAfter(milliseconds(800));
		bool drained = false;
		const auto start = Clock::now();
		dispatch([&] { drained = g_saveManager.drainForShutdown(); });
		const double elapsed = msSince(start);
		releaser.join();
		report("shutdown drain with a deferred save", elapsed);
		CHECK(drained);
		CHECK(elapsed >= 700);
		CHECK(pumpUntil([] { return flushed(PLAYER_SHUTDOWN); }, milliseconds(5000)));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_SHUTDOWN)));
	}

	// 6. Crash before the deferred WAL is durable: recovery finds the previous
	//    whole state (never a partial one), and the save completes if the
	//    process survives after all.
	{
		std::cout << "[wal-blocking] crash before the deferred WAL is written\n";
		auto online = makeOnlinePlayer(PLAYER_CRASH);
		const PersistedState committed = loadAsNewSession(PLAYER_CRASH);
		PersistedState expected;
		auto lock = std::make_unique<RowLockHolder>(PLAYER_CRASH);
		WorkerGate workers; // the "crashed" process never runs its save
		const double saveMs = timedDispatch([&] {
			expected = mutate(*online, 9);
			CHECK(orderedSave(*online));
		});
		CHECK(saveMs < DISPATCHER_BUDGET.count());
		CHECK(walRows(PLAYER_CRASH) == 0);
		lock->release();
		dispatch([&] {
			SaveManager restarted;
			restarted.recoverPendingFlushes();
			CHECK(!restarted.hasFailedRecovery(PLAYER_CRASH));
		});
		CHECK(sameState(committed, loadAsNewSession(PLAYER_CRASH)));
		workers.open();
		CHECK(pumpUntil([] { return flushed(PLAYER_CRASH); }, milliseconds(5000)));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_CRASH)));
	}

#ifdef TFS_SAVE_MANAGER_NOWAIT
	// 7. The worker cannot write the deferred WAL (the lock outlives every
	//    retry): exactly like a failed WAL write on the dispatcher, the player is
	//    quarantined, login is refused and the snapshot is kept on disk.
	{
		std::cout << "[wal-blocking] deferred WAL write fails\n";
		setWorkerLockWait(LOCK_WAIT_TIMEOUT_SECONDS);
		auto online = makeOnlinePlayer(PLAYER_WAL_FAIL);
		const PersistedState before = loadAsNewSession(PLAYER_WAL_FAIL);
		const auto emergency = std::filesystem::path("data/save-quarantine") / fmt::format("{}.sql", PLAYER_WAL_FAIL);
		std::filesystem::remove(emergency);
		auto lock = std::make_unique<RowLockHolder>(PLAYER_WAL_FAIL);
		BarrierProbe relogin;
		const double saveMs = timedDispatch([&] {
			mutate(*online, 10);
			CHECK(orderedSave(*online));
			relogin.attach(PLAYER_WAL_FAIL);
		});
		CHECK(saveMs < DISPATCHER_BUDGET.count());
		// A newer save waits behind it in RAM (no WAL yet). When the worker's WAL
		// write fails, that successor must not be dispatched past the failure, and
		// it is the snapshot kept on disk: it is the newest state.
		std::string newestBankBalance;
		dispatch([&] {
			mutate(*online, 11);
			newestBankBalance = std::to_string(online->getBankBalance());
			CHECK(orderedSave(*online));
		});
		const auto retries = milliseconds(1000 * (LOCK_WAIT_TIMEOUT_SECONDS * DBTransaction::TRANSACTION_MAX_ATTEMPTS + 10));
		CHECK(pumpUntil([&] { return relogin.fired.load(); }, retries));
		CHECK(!relogin.drained.load());
		CHECK(g_saveManager.hasFailedRecovery(PLAYER_WAL_FAIL));
		CHECK(!g_saveManager.hasPendingPlayerSave(PLAYER_WAL_FAIL));
		CHECK(std::filesystem::exists(emergency));
		{
			std::ifstream file(emergency, std::ios::binary);
			const std::string sql{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
			CHECK(sql.find(newestBankBalance) != std::string::npos); // 60011, the older one has 60010
		}
		lock->release();
		CHECK(walRows(PLAYER_WAL_FAIL) == 0);
		CHECK(sameState(before, loadAsNewSession(PLAYER_WAL_FAIL)));
		std::error_code ignored;
		std::filesystem::remove(emergency, ignored);
		std::filesystem::remove(emergency.parent_path(), ignored); // only if empty
	}

	// 8. Another client holds a gap lock on the WAL table (a REPEATABLE READ range
	//    read). No NOWAIT probe can see it: the WAL insert's wait is capped at the
	//    server's 1 s minimum, then the write moves to a worker.
	{
		std::cout << "[wal-blocking] gap lock on the WAL table\n";
		setWorkerLockWait(WORKER_LOCK_WAIT_SECONDS);
		auto online = makeOnlinePlayer(PLAYER_GAP);
		PersistedState expected;
		// REPEATABLE READ explicitly: under READ COMMITTED this read takes no gap lock and
		// the scenario would pass without testing anything.
		auto gap = std::make_unique<RowLockHolder>(fmt::format(
		    "SELECT * FROM `player_save_async_pending` WHERE `guid` BETWEEN {} AND {} FOR UPDATE", PLAYER_GAP, PLAYER_GAP),
		    "REPEATABLE READ");
		bool queued = false;
		const double saveMs = timedDispatch([&] {
			expected = mutate(*online, 14);
			queued = orderedSave(*online);
		});
		report("save cycle save, WAL gap locked by another client", saveMs);
		CHECK(queued);
		CHECK(saveMs < 1500.0); // the capped wait (1 s), never the session's lock wait timeout
		CHECK(saveMs >= 900.0); // the gap lock really blocked the insert (the capped wait ran)
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_GAP));
		CHECK(walRows(PLAYER_GAP) == 0); // the dispatcher's insert gave up; the worker waits
		gap->release();
		CHECK(pumpUntil([] { return flushed(PLAYER_GAP); }, milliseconds(10000)));
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_GAP));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_GAP)));
	}

	// 9. Shutdown gives up (drain timeout): an accepted save still waiting in RAM
	//    behind the active flush is written to disk, never silently lost.
	{
		std::cout << "[wal-blocking] shutdown timeout keeps RAM-only saves\n";
		auto online = makeOnlinePlayer(PLAYER_VOLATILE);
		const auto emergency = std::filesystem::path("data/save-quarantine") / fmt::format("{}.sql", PLAYER_VOLATILE);
		std::filesystem::remove(emergency);
		{
			WorkerGate workers; // the active flush cannot finish before the "timeout"
			dispatch([&] {
				mutate(*online, 15);
				CHECK(orderedSave(*online));
				mutate(*online, 16);
				CHECK(orderedSave(*online)); // waits in RAM behind the active flush
				SaveManagerTestAccess::preserveVolatile("test-shutdown-timeout");
			});
			CHECK(g_saveManager.hasFailedRecovery(PLAYER_VOLATILE));
			CHECK(std::filesystem::exists(emergency));
			std::ifstream file(emergency, std::ios::binary);
			const std::string sql{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
			CHECK(sql.find(std::to_string(online->getBankBalance())) != std::string::npos);
		}
		// The active flush completes later: the same snapshot is not reported as lost.
		CHECK(pumpUntil([] { return flushed(PLAYER_VOLATILE); }, milliseconds(10000)));
		CHECK(std::filesystem::exists(emergency));
		std::error_code ignored;
		std::filesystem::remove(emergency, ignored);
		std::filesystem::remove(emergency.parent_path(), ignored); // only if empty
	}

	// 10. The READ COMMITTED decision belongs to one session. The dispatcher's connection
	//     dies while idle and the server now gives new sessions STATEMENT binlog: the
	//     reconnect (the idle ping in the next transaction) must not reuse the earlier ROW
	//     decision. Under STATEMENT, an InnoDB write at READ COMMITTED fails (1665).
	{
		std::cout << "[wal-blocking] isolation decision after a reconnect\n";
		TestConnection admin;
		bool logBin = false;
		std::string originalFormat;
		uint64_t connectionId = 0;
		uint64_t sessionBefore = 0;
		dispatch([&] {
			Database& db = Database::getInstance();
			if (auto result = db.storeQuery(
			        "SELECT @@GLOBAL.log_bin AS `b`, @@GLOBAL.binlog_format AS `f`, CONNECTION_ID() AS `id`")) {
				logBin = result->getNumber<uint32_t>("b") != 0;
				originalFormat = std::string(result->getString("f"));
				connectionId = result->getNumber<uint64_t>("id");
			}
			CHECK(db.readCommittedAllowed()); // ROW: the MySQL 8 default, cached for this session
			sessionBefore = db.connectionGeneration();
		});
		CHECK(connectionId != 0);
		if (!logBin) {
			// Without a binary log every session allows READ COMMITTED: nothing to tell apart.
			std::cout << "[wal-blocking] NOT RUN: binary log disabled on this server\n";
		} else {
			// New sessions only; restored before leaving the scenario, whatever happens.
			admin.run("SET GLOBAL binlog_format = 'STATEMENT'");
			CHECK(originalFormat == "ROW" || originalFormat == "MIXED");
			struct RestoreFormat
			{
				TestConnection& admin;
				std::string format; // the server's own value, read before the change
				~RestoreFormat() { admin.tryRun(fmt::format("SET GLOBAL binlog_format = '{}'", format)); }
			} restore{admin, originalFormat};
			admin.run(fmt::format("KILL {}", connectionId));
			// Past the idle threshold: the next statement pings first and reconnects.
			std::this_thread::sleep_for(std::chrono::seconds(31));
			bool began = false;
			bool wrote = false;
			unsigned writeError = 0;
			std::string sessionFormat;
			dispatch([&] {
				Database& db = Database::getInstance();
				began = db.beginTransaction(true);
				if (began) {
					wrote = db.executeQuery("DELETE FROM `player_save_async_pending` WHERE `guid` = 0");
					writeError = db.getLastErrno();
					if (auto result = db.storeQuery("SELECT @@SESSION.binlog_format AS `f`")) {
						sessionFormat = std::string(result->getString("f"));
					}
					db.rollback();
				}
				CHECK(db.connectionGeneration() != sessionBefore);
			});
			CHECK(began);
			CHECK(sessionFormat == "STATEMENT"); // the new session really is STATEMENT
			CHECK(wrote);                        // so the transaction must not be READ COMMITTED
			CHECK(writeError != 1665);
		}
	}

	// 11. A session setting is never moved onto a replacement session. The connection is
	//     killed while idle (under the ping threshold, so the SET itself meets the dead
	//     connection): the SET fails, the replacement session keeps the server default.
	//     Through executeQuery the SET would be replayed there and report success.
	{
		std::cout << "[wal-blocking] session setting not replayed after a reconnect\n";
		TestConnection admin;
		auto killDispatcherSession = [&] {
			uint64_t id = 0;
			dispatch([&] {
				if (auto result = Database::getInstance().storeQuery("SELECT CONNECTION_ID() AS `id`")) {
					id = result->getNumber<uint64_t>("id");
				}
			});
			CHECK(id != 0);
			admin.run(fmt::format("KILL {}", id));
		};
		uint32_t serverDefault = 0;
		dispatch([&] {
			if (auto result = Database::getInstance().storeQuery("SELECT @@GLOBAL.innodb_lock_wait_timeout AS `v`")) {
				serverDefault = result->getNumber<uint32_t>("v");
			}
		});
		CHECK(serverDefault > 1);

		killDispatcherSession();
		bool sessionSet = true;
		uint32_t after = 0;
		dispatch([&] {
			Database& db = Database::getInstance();
			const uint64_t before = db.connectionGeneration();
			sessionSet = db.executeSessionCommand("SET SESSION innodb_lock_wait_timeout = 1");
			CHECK(db.connectionGeneration() != before); // reconnected
			if (auto result = db.storeQuery("SELECT @@SESSION.innodb_lock_wait_timeout AS `v`")) {
				after = result->getNumber<uint32_t>("v");
			}
		});
		CHECK(!sessionSet);
		CHECK(after == serverDefault);

		// The capped WAL path on a fresh session still restores the default afterwards.
		auto online = makeOnlinePlayer(PLAYER_SELF);
		killDispatcherSession();
		dispatch([&] {
			mutate(*online, 11);
			(void)g_saveManager.savePlayerDurable(online.get());
			if (auto result = Database::getInstance().storeQuery("SELECT @@SESSION.innodb_lock_wait_timeout AS `v`")) {
				after = result->getNumber<uint32_t>("v");
			}
		});
		CHECK(after == serverDefault);
		CHECK(pumpUntil([] { return flushed(PLAYER_SELF); }, milliseconds(10000)));
	}

	// 12. Escaping without a connection (a snapshot captured during an outage) makes the
	//     server read back exactly the original bytes, like mysql_real_escape_string on
	//     this utf8mb4 connection: every byte value, and random binary and UTF-8 strings.
	//     (The literals may differ: the client library also escapes lead bytes of invalid
	//     UTF-8, which the server reads as the byte itself.)
	{
		std::cout << "[wal-blocking] offline escaping matches the server's escaping\n";
		std::vector<std::string> samples;
		std::string everyByte;
		for (int b = 0; b < 256; ++b) {
			everyByte.push_back(static_cast<char>(b));
		}
		samples.push_back(everyByte);
		samples.push_back("plain");
		samples.push_back("O'Brien \\ \"quoted\" \r\n\x1a end");
		samples.push_back("\xc3\xa1\xe2\x82\xac\xf0\x9f\x98\x80'\\"); // multibyte UTF-8 next to specials
		std::mt19937 rng(362);
		for (int i = 0; i < 2000; ++i) {
			std::string value(rng() % 64, '\0');
			for (char& c : value) {
				c = static_cast<char>(rng() % 256);
			}
			samples.push_back(std::move(value));
		}
		const auto toHex = [](std::string_view bytes) {
			std::string hex;
			for (const char c : bytes) {
				hex += fmt::format("{:02X}", static_cast<unsigned char>(c));
			}
			return hex;
		};
		size_t mismatches = 0;
		size_t literalDifferences = 0;
		dispatch([&] {
			Database& db = Database::getInstance();
			for (const std::string& value : samples) {
				const std::string offline = Database::escapeOffline(value);
				literalDifferences += offline != db.escapeBlob(value.data(), static_cast<uint32_t>(value.size())) ? 1 : 0;
				// _binary: the bytes as sent, never converted or validated as utf8mb4.
				auto result = db.storeQuery(fmt::format("SELECT HEX(_binary {}) AS `h`", offline));
				if (!result || std::string(result->getString("h")) != toHex(value)) {
					++mismatches;
				}
			}
		});
		std::cout << "[wal-blocking] offline escaping: samples=" << samples.size() << " read_back_mismatches="
		          << mismatches << " literal_differences=" << literalDifferences << "\n";
		CHECK(mismatches == 0);
	}

	// 13. Shutdown gives up while a worker has already committed a deferred WAL and is
	//     still waiting to apply it: that generation is durable (startup replays it), so
	//     it is neither written to an emergency file nor quarantined.
	{
		std::cout << "[wal-blocking] shutdown timeout with the worker WAL already committed\n";
		auto online = makeOnlinePlayer(PLAYER_SELF);
		const auto emergency = std::filesystem::path("data/save-quarantine") / fmt::format("{}.sql", PLAYER_SELF);
		std::filesystem::remove(emergency);
		auto childLock = std::make_unique<RowLockHolder>(
		    fmt::format("SELECT * FROM `player_storage` WHERE `player_id`={} AND `key`={} FOR UPDATE", PLAYER_SELF,
		                STORAGE_KEY));
		auto rowLock = std::make_unique<RowLockHolder>(PLAYER_SELF); // the dispatcher defers the WAL
		PersistedState expected;
		dispatch([&] {
			expected = mutate(*online, 13);
			CHECK(orderedSave(*online));
		});
		CHECK(walRows(PLAYER_SELF) == 0);
		rowLock->release(); // the worker commits the WAL, then waits for the storage row
		CHECK(pumpUntil([] { return walRows(PLAYER_SELF) > 0; }, milliseconds(10000)));
		// The row is visible slightly before the worker records its commit.
		CHECK(pumpUntil([] {
			bool committed = false;
			dispatch([&] { committed = SaveManagerTestAccess::workerWalCommitted(PLAYER_SELF); });
			return committed;
		}, milliseconds(10000)));
		CHECK(!flushed(PLAYER_SELF));
		dispatch([&] { SaveManagerTestAccess::preserveVolatile("test-shutdown-timeout"); });
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SELF));
		CHECK(!std::filesystem::exists(emergency));
		childLock->release();
		CHECK(pumpUntil([] { return flushed(PLAYER_SELF); }, milliseconds(10000)));
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SELF));
		CHECK(walRows(PLAYER_SELF) == 0);
		CHECK(sameState(expected, loadAsNewSession(PLAYER_SELF)));
	}
#endif
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "[SKIP] TFS_TEST_DB_NAME is required for the real MySQL dispatcher blocking tests\n";
		return 77;
	}
	const int result = tfs::tests::run();
	return noWaitUnsupported && result == 0 ? 77 : result;
}
