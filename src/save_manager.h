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
	bool savePlayer(Player* player);
	void saveMapAsync();
	enum class SyncSaveResult { Failed, Committed, Queued };
	// Queued: online player's latest state durably queued behind an in-flight flush (WAL); will be applied.
	SyncSaveResult savePlayerSyncResult(Player* player);
	// true only when Committed.
	bool savePlayerSync(Player* player) { return savePlayerSyncResult(player) == SyncSaveResult::Committed; }
	enum class PersistenceState { Healthy, Quarantined };
	PersistenceState getPersistenceState(uint32_t guid) const noexcept
	{
		return hasFailedRecovery(guid) ? PersistenceState::Quarantined : PersistenceState::Healthy;
	}
	void quarantinePlayer(uint32_t guid, std::string_view stage, bool commitUnknown);
	bool drainForShutdown();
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

	// Player state snapshots and flush queue bookkeeping must run on the dispatcher thread.
	void saveWorldState(uint32_t& failures);
	bool schedulePlayerFlush(Player* player, bool trackSaveAll = false);
	void onPlayerFlushed(uint32_t guid, IOLoginData::FlushResult result,
	                     const std::shared_ptr<IOLoginData::PlayerSaveSnapshot>& save);
	void acknowledgePlayerSave(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save);
	void beginTrackedFlush() noexcept;
	void completeTrackedFlush() noexcept;
	void dispatchPlayerFlush(uint32_t guid, PendingPlayerFlush pending);

	// WAL helpers for crash-safe async saves
	bool savePendingFlushToDB(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
	bool writePendingFlushRows(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save);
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
	uint32_t cycleFailures = 0;
	uint64_t nextWalGeneration = 0;
	std::unordered_set<uint32_t> flushInFlight;
	std::unordered_map<uint32_t, PendingPlayerFlush> pendingFlushes;
	struct ActiveFlush {
		std::shared_ptr<IOLoginData::PlayerSaveSnapshot> save;
		std::shared_future<IOLoginData::FlushResult> completion;
		bool trackedBySaveAll;
	};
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
