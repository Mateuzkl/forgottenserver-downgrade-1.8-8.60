// Experimental validation of the relogin / pending-save barrier against a real
// MySQL/MariaDB server.
//
// Login (ProtocolGame::login) reserves the GUID, then waits on
// SaveManager::drainPlayerFlushAsync() before IOLoginData::loadPlayerById().
// These tests exercise that barrier with a worker that is genuinely blocked
// (a second connection holds a row lock on `players`), not only by reading the
// code:
//   - logout followed by an immediate login,
//   - simultaneous reconnects for the same character,
//   - a slow database (lock held for less than the lock-wait timeout),
//   - a failing save (lock held past every retry),
//   - shutdown and crash with a save still pending,
// and check that inventory, experience, bank balance and storages survive.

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

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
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

namespace {

constexpr uint32_t ACCOUNT_ID = 920001;
constexpr uint32_t PLAYER_RELOGIN = 920011;
constexpr uint32_t PLAYER_CONCURRENT = 920012;
constexpr uint32_t PLAYER_SLOW = 920013;
constexpr uint32_t PLAYER_FAILING = 920014;
constexpr uint32_t PLAYER_SHUTDOWN = 920015;
constexpr uint32_t PLAYER_CRASH = 920016;
constexpr uint32_t STORAGE_KEY = 47001;
constexpr int LOCK_WAIT_TIMEOUT_SECONDS = 2;

uint64_t queryNumber(std::string_view query)
{
	auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return row->getNumber<uint64_t>("value");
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

bool pumpUntil(const std::function<bool()>& done, std::chrono::milliseconds limit)
{
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (!done() && std::chrono::steady_clock::now() < deadline) {
		TaskReactorTestAccess::runOnceAsOwner(g_reactor);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return done();
}

// Pumps the dispatcher for a while and reports whether `fired` ever became true.
bool staysFalseFor(const std::atomic<bool>& fired, std::chrono::milliseconds window)
{
	return !pumpUntil([&] { return fired.load(std::memory_order_acquire); }, window);
}

// An independent client connection (not Database's per-thread pool) that holds
// an exclusive row lock on `players`.`id` = guid until released.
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
		// Never let a failed COMMIT escape a destructor (std::terminate would
		// hide the real failure); closing the connection rolls back anyway.
		try {
			release();
		} catch (...) {
			std::cerr << "[phase6] row lock release failed during cleanup\n";
		}
		mysql_close(handle);
	}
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

// Holds the single save worker so the WAL is written (dispatcher) before the
// row lock is taken; the lock then only ever blocks the worker's flush, which is
// the production situation (a slow flush), not the dispatcher's WAL insert.
class WorkerGate
{
public:
	WorkerGate() : gate(release.get_future().share())
	{
		blocker = g_threadPool.submit_task([gate = gate] { gate.wait(); });
	}
	WorkerGate(const WorkerGate&) = delete;
	WorkerGate& operator=(const WorkerGate&) = delete;
	// A failed check before open() must not leave the only worker blocked:
	// RuntimeGuard's thread-pool shutdown would then wait for it forever.
	~WorkerGate()
	{
		if (!opened) {
			opened = true;
			release.set_value();
			blocker.wait();
		}
	}
	void open()
	{
		opened = true;
		release.set_value();
		blocker.get();
	}

private:
	bool opened = false;
	std::promise<void> release;
	std::shared_future<void> gate;
	std::future<void> blocker;
};

struct PersistedState
{
	uint64_t experience = 0;
	uint64_t bankBalance = 0;
	int64_t storage = 0;
	uint32_t coins = 0;
};

std::shared_ptr<Player> makeOnlinePlayer(uint32_t guid, const std::string& name)
{
	auto player = std::make_shared<Player>(nullptr);
	player->setGUID(guid);
	player->setName(name);
	player->setGroup(g_game.groups.getSharedGroup(1));
	player->setTown(g_game.map.towns.getSharedTown(1));
	CHECK(player->setVocation(0));
	player->setLastDepotId(1);
	player->setID();
	return player;
}

// Mutates every persisted aspect the barrier must protect.
PersistedState mutate(Player& player, uint64_t seed)
{
	// Small enough never to reach level 2 (100 exp), even across two calls,
	// so no level-up callbacks run in this test-only world.
	player.addExperience(nullptr, 10 + seed % 40);
	player.setBankBalance(50000 + seed);
	player.setStorageValue(STORAGE_KEY, static_cast<int64_t>(7000 + seed));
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
	                      player.getStorageValue(STORAGE_KEY).value_or(0),
	                      player.getItemTypeCount(ITEM_GOLD_COIN)};
}

// What a new session sees: exactly the path login takes after the barrier.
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

struct BarrierProbe
{
	std::atomic<bool> fired{false};
	std::atomic<bool> drained{false};
	std::chrono::steady_clock::time_point at;
	void attach(uint32_t guid)
	{
		g_saveManager.drainPlayerFlushAsync(guid, [this](bool ok) {
			at = std::chrono::steady_clock::now();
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
	execSql(fmt::format("INSERT IGNORE INTO `accounts` (`id`, `name`, `password`) VALUES ({}, 'relogin_acc', 'x')",
	                    ACCOUNT_ID));
	for (uint32_t guid : {PLAYER_RELOGIN, PLAYER_CONCURRENT, PLAYER_SLOW, PLAYER_FAILING, PLAYER_SHUTDOWN,
	                      PLAYER_CRASH}) {
		execSql(fmt::format("INSERT IGNORE INTO `players` (`id`, `name`, `account_id`, `town_id`, `conditions`) "
		                    "VALUES ({}, 'Relogin{}', {}, 1, '')",
		                    guid, guid, ACCOUNT_ID));
	}
}

} // namespace

TEST_CASE(relogin_barrier_validation_against_real_database)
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
	town->setName("ReloginTown");
	town->setTemplePos(Position(100, 100, 7));
	g_game.map.towns.addTown(1, town);

	seedCharacters();

	g_dispatcher.start();
	g_threadPool.start(1);
	RuntimeGuard runtime;
	WorldEventsGuard world;

	// Shorten the lock wait only on this test's own sessions (Database keeps
	// one connection per thread): the dispatcher, the single save worker and
	// this thread. Never SET GLOBAL, which would outlive the test and affect
	// every other client of the server.
	const std::string shortLockWait =
	    fmt::format("SET SESSION innodb_lock_wait_timeout={}", LOCK_WAIT_TIMEOUT_SECONDS);
	execSql(shortLockWait);
	dispatch([&] { execSql(shortLockWait); });
	CHECK(g_threadPool.submit_task([&] { return Database::getInstance().executeQuery(shortLockWait); }).get());

	// 1. Logout followed by an immediate login: the save is still in flight
	//    (worker blocked by a row lock) when the new session asks to load.
	{
		std::cout << "[phase6] logout + immediate login\n";
		auto online = makeOnlinePlayer(PLAYER_RELOGIN, "Relogin920011");
		PersistedState expected;
		BarrierProbe barrier;
		WorkerGate gate_PLAYER_RELOGIN;
		dispatch([&] {
			expected = mutate(*online, 11);
			CHECK(g_saveManager.savePlayer(online.get())); // logout save (async)
			CHECK(g_saveManager.hasPendingPlayerSave(PLAYER_RELOGIN));
			CHECK(g_game.reserveLogin(PLAYER_RELOGIN));    // the new login
			barrier.attach(PLAYER_RELOGIN);
		});
		auto lock = std::make_unique<RowLockHolder>(PLAYER_RELOGIN);
		gate_PLAYER_RELOGIN.open();
		online.reset(); // the old session's Player object is gone
		CHECK(staysFalseFor(barrier.fired, std::chrono::milliseconds(500)));
		const auto releasedAt = std::chrono::steady_clock::now();
		lock->release();
		CHECK(pumpUntil([&] { return barrier.fired.load(); }, std::chrono::seconds(10)));
		CHECK(barrier.drained.load());
		CHECK(barrier.at >= releasedAt);
		CHECK(sameState(expected, loadAsNewSession(PLAYER_RELOGIN)));
		dispatch([&] { g_game.releaseLogin(PLAYER_RELOGIN); });
	}

	// 2. Simultaneous reconnects: only one may reserve the GUID; every waiter
	//    is released only after the flush, and all see the same final state.
	{
		std::cout << "[phase6] simultaneous reconnects\n";
		auto online = makeOnlinePlayer(PLAYER_CONCURRENT, "Relogin920012");
		PersistedState expected;
		BarrierProbe first, second, third;
		bool secondReservation = true;
		WorkerGate gate_PLAYER_CONCURRENT;
		dispatch([&] {
			mutate(*online, 21);
			CHECK(g_saveManager.savePlayer(online.get()));
			expected = mutate(*online, 22); // a second save queued behind the first
			CHECK(g_saveManager.savePlayer(online.get()));
			CHECK(g_game.reserveLogin(PLAYER_CONCURRENT));
			secondReservation = g_game.reserveLogin(PLAYER_CONCURRENT);
			first.attach(PLAYER_CONCURRENT);
			second.attach(PLAYER_CONCURRENT);
			third.attach(PLAYER_CONCURRENT);
		});
		auto lock = std::make_unique<RowLockHolder>(PLAYER_CONCURRENT);
		gate_PLAYER_CONCURRENT.open();
		CHECK(!secondReservation);
		online.reset();
		CHECK(staysFalseFor(first.fired, std::chrono::milliseconds(300)));
		CHECK(!second.fired.load() && !third.fired.load());
		lock->release();
		CHECK(pumpUntil([&] { return first.fired && second.fired && third.fired; }, std::chrono::seconds(15)));
		CHECK(first.drained && second.drained && third.drained);
		CHECK(sameState(expected, loadAsNewSession(PLAYER_CONCURRENT)));
		dispatch([&] { g_game.releaseLogin(PLAYER_CONCURRENT); });
	}

	// 3. Slow database: the lock is held for less than the lock-wait timeout.
	//    The flush succeeds late; login must wait for it, not time out early.
	{
		std::cout << "[phase6] slow database\n";
		auto online = makeOnlinePlayer(PLAYER_SLOW, "Relogin920013");
		PersistedState expected;
		BarrierProbe barrier;
		WorkerGate gate_PLAYER_SLOW;
		dispatch([&] {
			expected = mutate(*online, 31);
			CHECK(g_saveManager.savePlayer(online.get()));
			barrier.attach(PLAYER_SLOW);
		});
		auto lock = std::make_unique<RowLockHolder>(PLAYER_SLOW);
		gate_PLAYER_SLOW.open();
		const auto start = std::chrono::steady_clock::now();
		std::jthread releaser([&] {
			mysql_thread_init();
			std::this_thread::sleep_for(std::chrono::milliseconds(LOCK_WAIT_TIMEOUT_SECONDS * 1000 / 2));
			lock->release();
			mysql_thread_end();
		});
		const bool fired = pumpUntil([&] { return barrier.fired.load(); }, std::chrono::seconds(10));
		releaser.join();
		CHECK(fired);
		CHECK(barrier.drained.load());
		CHECK(barrier.at - start >= std::chrono::milliseconds(LOCK_WAIT_TIMEOUT_SECONDS * 1000 / 2));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_SLOW)));
		CHECK(!g_saveManager.hasFailedRecovery(PLAYER_SLOW));
	}

	// 4. Shutdown with a save pending: the shutdown drain waits for the worker
	//    and reports success only after the flush committed. (Runs before the
	//    failing-save case: a quarantined GUID makes the drain report
	//    "incomplete", by design.)
	{
		std::cout << "[phase6] shutdown with pending save\n";
		auto online = makeOnlinePlayer(PLAYER_SHUTDOWN, "Relogin920015");
		PersistedState expected;
		WorkerGate gate_PLAYER_SHUTDOWN;
		dispatch([&] {
			expected = mutate(*online, 51);
			CHECK(g_saveManager.savePlayer(online.get()));
		});
		auto lock = std::make_unique<RowLockHolder>(PLAYER_SHUTDOWN);
		gate_PLAYER_SHUTDOWN.open();
		std::jthread releaser([&] {
			mysql_thread_init();
			std::this_thread::sleep_for(std::chrono::milliseconds(800));
			lock->release();
			mysql_thread_end();
		});
		bool drained = false;
		const auto start = std::chrono::steady_clock::now();
		dispatch([&] { drained = g_saveManager.drainForShutdown(); });
		const auto elapsed = std::chrono::steady_clock::now() - start;
		releaser.join();
		CHECK(drained);
		CHECK(elapsed >= std::chrono::milliseconds(700));
		CHECK(pumpUntil([&] { return !g_saveManager.hasPendingPlayerSave(PLAYER_SHUTDOWN); }, std::chrono::seconds(5)));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_SHUTDOWN)));
	}

	// 5. Failure during save: the lock outlives every retry. Login must be
	//    refused (never load stale data), the GUID quarantined, the WAL kept;
	//    a restart's recovery must then persist the newest state.
	{
		std::cout << "[phase6] failing save\n";
		auto online = makeOnlinePlayer(PLAYER_FAILING, "Relogin920014");
		PersistedState before = loadAsNewSession(PLAYER_FAILING);
		PersistedState expected;
		BarrierProbe barrier;
		WorkerGate gate_PLAYER_FAILING;
		dispatch([&] {
			expected = mutate(*online, 41);
			CHECK(g_saveManager.savePlayer(online.get()));
			barrier.attach(PLAYER_FAILING);
		});
		auto lock = std::make_unique<RowLockHolder>(PLAYER_FAILING);
		gate_PLAYER_FAILING.open();
		const auto retries = std::chrono::seconds(LOCK_WAIT_TIMEOUT_SECONDS * DBTransaction::TRANSACTION_MAX_ATTEMPTS + 10);
		CHECK(pumpUntil([&] { return barrier.fired.load(); }, retries));
		CHECK(!barrier.drained.load());
		CHECK(g_saveManager.hasFailedRecovery(PLAYER_FAILING));
		lock->release();
		lock.reset();
		// Nothing was committed, and the durable WAL row is still there.
		CHECK(sameState(before, loadAsNewSession(PLAYER_FAILING)));
		CHECK(queryNumber(fmt::format("SELECT COUNT(*) AS value FROM `player_save_async_pending` WHERE `guid`={}",
		                              PLAYER_FAILING)) > 0); // one row per query
		// A further login attempt is refused immediately.
		BarrierProbe retry;
		dispatch([&] { retry.attach(PLAYER_FAILING); });
		CHECK(pumpUntil([&] { return retry.fired.load(); }, std::chrono::seconds(2)));
		CHECK(!retry.drained.load());
		// Restart: recovery replays the WAL.
		dispatch([&] {
			SaveManager restarted;
			restarted.recoverPendingFlushes();
			CHECK(!restarted.hasFailedRecovery(PLAYER_FAILING));
		});
		CHECK(sameState(expected, loadAsNewSession(PLAYER_FAILING)));
		CHECK(queryNumber(fmt::format("SELECT COUNT(*) AS value FROM `player_save_async_pending` WHERE `guid`={}",
		                              PLAYER_FAILING)) == 0);
	}

	// 6. Crash with a save pending (the process dies before the worker flushes):
	//    the WAL written before the flush is enough for the next start.
	{
		std::cout << "[phase6] crash with pending save\n";
		auto online = makeOnlinePlayer(PLAYER_CRASH, "Relogin920016");
		PersistedState expected;
		WorkerGate worker; // the "crashed" process never runs its flush
		dispatch([&] {
			expected = mutate(*online, 61);
			CHECK(g_saveManager.savePlayer(online.get()));
			CHECK(queryNumber(fmt::format(
			          "SELECT COUNT(*) AS value FROM `player_save_async_pending` WHERE `guid`={}", PLAYER_CRASH)) > 0);
			// "Next start": a fresh SaveManager recovers from the WAL alone.
			SaveManager restarted;
			restarted.recoverPendingFlushes();
			CHECK(!restarted.hasFailedRecovery(PLAYER_CRASH));
		});
		CHECK(sameState(expected, loadAsNewSession(PLAYER_CRASH)));
		// Let the original (pre-"crash") flush run: it must be a harmless replay.
		// (Current snapshots write absolute values only; the additive legacy
		// online-time form exists only in WAL rows from older binaries.)
		worker.open();
		CHECK(pumpUntil([&] { return !g_saveManager.hasPendingPlayerSave(PLAYER_CRASH); }, std::chrono::seconds(5)));
		CHECK(sameState(expected, loadAsNewSession(PLAYER_CRASH)));
	}
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "[SKIP] TFS_TEST_DB_NAME is required for real MySQL relogin tests\n";
		return 77;
	}
	return tfs::tests::run();
}
