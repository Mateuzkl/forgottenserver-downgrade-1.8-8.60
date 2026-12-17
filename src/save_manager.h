// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.
// SaveManager - Async save coordination using ThreadPool

#ifndef FS_SAVE_MANAGER_H
#define FS_SAVE_MANAGER_H

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "iologindata.h"

// Player saves never wait for database row locks on the dispatcher (FOR UPDATE NOWAIT).
#define TFS_SAVE_MANAGER_NOWAIT 1

class Player;

class SaveManager
{
public:
	SaveManager() = default;

	// Returns true if a save cycle actually ran/started (false: skipped, throttled, or already in progress).
	bool saveAll(std::string_view reason = "manual", bool mandatory = false);
	// Accessed by the dispatcher, including the periodic Lua save event.
	uint64_t getPeriodicSaveCycle() const noexcept { return periodicSaveCycle; }
	std::optional<bool> getPeriodicSaveOutcome(uint64_t cycle) const noexcept;
	// Durable: the snapshot is in the WAL (written now, or an identical one already is);
	//          a worker applies it, in order. Callers may treat the state as persisted.
	// Busy:    nothing was written and nothing queued, because the player's rows are locked
	//          right now (another transaction, or this player's own flush executing) or a
	//          save cannot start at this moment. The caller may undo the change, or retry later.
	// Failed:  persistence failed; the player is quarantined.
	// The dispatcher never waits for another transaction's lock.
	enum class DurableSaveResult { Durable, Busy, Failed };
	DurableSaveResult savePlayerDurable(Player* player);
	// true only when Durable. Callers rely on it (Supply Stash, Forge via player:saveAsync(),
	// Daily Reward): a true result always has the snapshot in the WAL.
	bool savePlayer(Player* player) { return savePlayerDurable(player) == DurableSaveResult::Durable; }
	// Dispatcher. False when a durable save of this player could not be written right now,
	// so a caller that cannot undo its change can refuse it before changing anything.
	[[nodiscard]] bool canSaveDurableNow(uint32_t guid);
	void saveMapAsync();
	enum class SyncSaveResult { Failed, Committed, Queued };
	// Committed: applied (offline players only; their apply waits for their rows, as it always
	//            did: callers read those rows right after).
	// Queued:    online player's latest state is in the WAL; a worker applies it, in order.
	//            Exception: with orderedFallback (logout) and the rows locked, Queued means
	//            accepted in the per-player ordered queue but NOT yet durable: the worker writes
	//            the WAL before applying it, and relogin waits for it. A crash in that window
	//            restores the previous durable generation.
	// Failed:    nothing durable (rows locked without orderedFallback, or a real failure).
	// Online players: the dispatcher never waits for another transaction's row lock here.
	// Offline players: the WAL write never waits; the synchronous apply after it does.
	SyncSaveResult savePlayerSyncResult(Player* player, bool orderedFallback = false);
	// true only when Committed.
	bool savePlayerSync(Player* player) { return savePlayerSyncResult(player) == SyncSaveResult::Committed; }
	enum class PersistenceState { Healthy, Quarantined };
	PersistenceState getPersistenceState(uint32_t guid) const noexcept
	{
		return hasFailedRecovery(guid) ? PersistenceState::Quarantined : PersistenceState::Healthy;
	}
	void quarantinePlayer(uint32_t guid, std::string_view stage, bool commitUnknown);
	// finalDrain=false: only wait (bounded). On timeout nothing is preserved or quarantined,
	// so the caller can still capture the latest live state; the final drain preserves it.
	bool drainForShutdown(bool finalDrain = true);
	// All-or-nothing synchronous batch. Never queues behind another save.
	bool savePlayersSync(const std::vector<Player*>& players);

	enum class AtomicSaveResult { Failed, Committed, Indeterminate };
	enum class DeliverySaveResult { Failed, Queued, Indeterminate };
	// Delivery is accepted once the affected player snapshots are durable in the WAL.
	DeliverySaveResult queuePlayerDelivery(const std::vector<Player*>& players);
	// Dispatcher only. Refuses stale snapshots/WAL; the callback must contain SQL only.
	[[nodiscard]] bool canSavePlayersSync(const std::vector<Player*>& players) const;
	AtomicSaveResult savePlayersAtomic(const std::vector<Player*>& players,
	                                  const std::function<bool()>& transactionQueries);

	// Dispatcher-thread only, like the save queue bookkeeping itself.
	[[nodiscard]] bool hasPendingPlayerSave(uint32_t guid) const noexcept
	{
		return flushInFlight.contains(guid) || pendingFlushes.contains(guid);
	}

	// Dispatcher thread. True when an offline write to this GUID's row is unsafe: pending/in-flight flush, WAL row
	// persisted in the DB, failed-recovery quarantine, or login in progress.
	[[nodiscard]] bool isPlayerPersistenceBusy(uint32_t guid) const;

	/**
	 * @brief Non-blocking: invokes callback(bool) when pending save operations for
	 * the given GUID have been fully persisted to the database (or on timeout).
	 *
	 * Called from the login flow (thread pool worker) before loadPlayerById.
	 * The callback is delivered on the dispatcher thread. The callback should
	 * schedule any heavy work (e.g. loadPlayerById) on the thread pool to
	 * avoid blocking the dispatcher.
	 */
	void drainPlayerFlushAsync(uint32_t guid, std::function<void(bool)> callback);

	/**
	 * @brief Replay any pending async saves that were lost due to a server crash.
	 * Must be called once during server startup after database is connected.
	 */
	void recoverPendingFlushes();

	[[nodiscard]] bool isSaving() const noexcept
	{
		return saving.load(std::memory_order_acquire) || pendingSaveFlushes.load(std::memory_order_acquire) != 0;
	}
	[[nodiscard]] uint64_t getLastSaveTime() const noexcept { return lastSaveDurationMs.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t getLastPlayerCount() const noexcept { return lastPlayersSaved.load(std::memory_order_acquire); }

	// Returns true if the given GUID's WAL recovery failed at startup;
	// saves will be rejected and login should be blocked pending manual resolution.
	[[nodiscard]] bool hasFailedRecovery(uint32_t guid) const noexcept
	{
		return failedRecoveryGuids.contains(guid);
	}

private:
	friend struct SaveManagerTestAccess;
	static bool normalizeLegacyOnlineTimeQuery(std::string& query);
	struct PendingPlayerFlush
	{
		std::string name;
		IOLoginData::PlayerSaveSnapshot save;
		bool trackedBySaveAll = false;
		bool walPersisted = false;
	};

	using FlushCallback = std::function<void(bool)>;

	// Ordered: queued in the per-player order; durable once its WAL is written, by the
	// dispatcher when the rows are free, otherwise by the worker before the flush.
	// Durable: the WAL must be written before returning, or nothing is queued.
	enum class Durability { Ordered, Durable };
	enum class WalWrite { Written, Busy, Failed };
	struct FlushOutcome
	{
		IOLoginData::FlushResult result = IOLoginData::FlushResult::Indeterminate;
		bool walFailed = false; // the worker could not write the WAL: the snapshot was never durable
	};

	// Player state snapshots and flush queue bookkeeping must run on the dispatcher thread.
	void saveWorldState(uint32_t& failures);
	bool schedulePlayerFlush(Player* player, bool trackSaveAll = false, Durability durability = Durability::Ordered);
	// Save cycle: snapshots every player, then writes all their WALs in one transaction
	// (one commit, one fsync) before any of their flush jobs starts.
	void schedulePlayerFlushes(const std::vector<std::shared_ptr<Player>>& players, bool trackSaveAll,
	                           uint32_t& queued, uint32_t& rejected);
	struct BatchedFlush
	{
		uint32_t guid;
		PendingPlayerFlush pending;
	};
	// Writes the WALs of `batch` in one transaction, each player under its own savepoint
	// with NOWAIT. Marks walPersisted only after the commit. Players whose rows are
	// locked, or the whole batch on any other error, keep walPersisted == false and
	// write their WAL on dispatch, exactly as an unbatched save.
	void writeWalBatch(std::vector<BatchedFlush>& batch);
	void onPlayerFlushed(uint32_t guid, IOLoginData::FlushResult result,
	                     const std::shared_ptr<IOLoginData::PlayerSaveSnapshot>& save, bool walFailed = false);
	void acknowledgePlayerSave(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save);
	void beginTrackedFlush() noexcept;
	void completeTrackedFlush() noexcept;
	void dispatchPlayerFlush(uint32_t guid, PendingPlayerFlush pending);

	// WAL helpers for crash-safe async saves
	bool savePendingFlushToDB(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
	bool writePendingFlushRows(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
	// Dispatcher: writes the WAL only if the player's `players` row and WAL rows can be
	// locked without waiting (FOR UPDATE NOWAIT); Busy means nothing was written.
	WalWrite writeWalNoWait(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
	// Inside an open transaction: locks the player's row and WAL rows without waiting.
	static bool lockPlayerRowsNoWait(uint32_t guid, bool& busy);
	// Unknown: the probe failed transiently; callers must not take the waiting path then.
	enum class NoWait { Supported, Unsupported, Unknown };
	NoWait noWaitSupport();
	bool noWaitSupported() { return noWaitSupport() == NoWait::Supported; }
	// Dispatcher WAL transaction: READ COMMITTED when the server allows it (no gap locks, so a
	// concurrent save's WAL delete never stalls this insert) and a 1 s lock wait cap for any
	// lock a probe cannot see (gap locks of other clients on the WAL table). Restores the
	// session's lock wait timeout when destroyed, on that same connection only (a reconnect
	// starts with the server default; the cached value is then read again).
	class DispatcherWalTransaction;
	// Dispatcher shutdown: keeps on disk every accepted snapshot that has no WAL yet.
	void preserveVolatileSnapshots(std::string_view reason);
	// Dispatcher: assigns the next WAL generation (header and clear query) to the snapshot.
	void prepareWal(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
	// Any thread with its own connection, inside a transaction.
	static bool insertWalRows(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save);
	// Worker: the WAL write the dispatcher could not do without waiting.
	static IOLoginData::FlushResult writeWalOnWorker(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save);
	void preserveRejectedSnapshot(uint32_t guid, IOLoginData::PlayerSaveSnapshot save);

	std::atomic<bool> saving{false};
	std::atomic<uint32_t> pendingSaveFlushes{0};
	std::atomic<uint64_t> lastSaveDurationMs{0};
	std::atomic<uint32_t> lastPlayersSaved{0};
	std::atomic<int64_t> lastSaveTimestamp{0};
	bool followupSaveRequested = false;
	bool currentCyclePeriodic = false;
	uint64_t periodicSaveCycle = 0;
	std::optional<bool> periodicSaveOutcome;
	bool hasWalRow(uint32_t guid) const;
	std::chrono::steady_clock::time_point cycleStarted;
	uint64_t cycleSnapshotUs = 0, cycleWalUs = 0;
	// WAL writes the dispatcher handed to a worker because the rows were locked.
	uint32_t cycleWalDeferred = 0;
	// WALs written by the save cycle's single batched commit.
	uint32_t cycleWalBatched = 0;
	// Set while schedulePlayerFlushes collects: new flushes are batched instead of dispatched.
	std::vector<BatchedFlush>* walBatch = nullptr;
	std::optional<bool> noWaitAvailable;
	// The dispatcher connection's own innodb_lock_wait_timeout, restored after each capped WAL
	// write. Valid only for the connection (Database::connectionGeneration) it was read on.
	struct SessionLockWait
	{
		uint64_t connectionGeneration = 0;
		uint32_t seconds = 0;
	};
	std::optional<SessionLockWait> dispatcherLockWait;
	uint32_t cycleFailures = 0;
	uint64_t nextWalGeneration = 0;
	std::unordered_set<uint32_t> flushInFlight;
	std::unordered_map<uint32_t, PendingPlayerFlush> pendingFlushes;
	struct ActiveFlush {
		std::shared_ptr<IOLoginData::PlayerSaveSnapshot> save;
		std::shared_future<FlushOutcome> completion;
		bool trackedBySaveAll;
		// The worker writes this generation's WAL itself: no newer WAL may be
		// written from the dispatcher until it completes.
		bool walOnWorker = false;
		// Set by the worker once that WAL is committed, before it applies the snapshot:
		// from then on the generation is durable even while its apply still waits.
		std::shared_ptr<std::atomic<bool>> walCommitted = std::make_shared<std::atomic<bool>>(false);
	};
	// Set while the expired final drain preserves snapshots: a finished generation does
	// not dispatch its successor (that would write a WAL on the dispatcher, possibly
	// waiting); the successor stays queued and is preserved like any RAM-only state.
	bool holdSuccessors = false;
	std::unordered_map<uint32_t, ActiveFlush> activeFlushes;
	// Retain failed states in RAM as well as durable WAL; never silently discard
	// a latest snapshot after WAL insertion itself fails.
	std::unordered_map<uint32_t, IOLoginData::PlayerSaveSnapshot> retainedFailures;

	// Non-blocking callback registry for login barrier
	std::unordered_map<uint32_t, std::vector<FlushCallback>> flushChainCallbacks;

	// GUIDs whose WAL recovery failed at startup; savePendingFlushToDB will refuse to
	// overwrite their WAL entries until manually resolved (prevents silent data loss)
	std::unordered_set<uint32_t> failedRecoveryGuids;

	static constexpr int64_t MIN_SAVE_INTERVAL_MS = 2000;
};

extern SaveManager g_saveManager;

#endif // FS_SAVE_MANAGER_H
