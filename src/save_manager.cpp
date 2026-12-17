// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.
// SaveManager - Async save coordination using ThreadPool

#include "otpch.h"

#include "save_manager.h"

#include <thread>
#include <fstream>
#include <iterator>
#include <charconv>

#include "database.h"
#include "game.h"
#include "iomapserialize.h"
#include "logger.h"
#include "thread_pool.h"
#include "tasks.h"
#include "stash.h"
#include "tools.h"
#include "kv/kv.h"

extern Game g_game;

SaveManager g_saveManager;

class SaveManager::DispatcherWalTransaction
{
public:
	explicit DispatcherWalTransaction(SaveManager& manager) : manager(manager) {}
	~DispatcherWalTransaction()
	{
		transaction.rollback(); // no-op once committed
		// Restore only on the session that was capped: after a reconnect the new session
		// already has the server default, and the cached value belongs to the old one.
		Database& db = Database::getInstance();
		if (!capped || db.connectionGeneration() != cappedGeneration) {
			return; // never capped, or that session is gone (the new one has the server default)
		}
		if (manager.dispatcherLockWait &&
		    db.executeSessionCommand(
		        fmt::format("SET SESSION innodb_lock_wait_timeout = {}", manager.dispatcherLockWait->seconds))) {
			return;
		}
		// Restore failed. Lost connection: the clean replacement has the default (the old
		// value is never written onto it). Same session: its timeout is unknown, possibly
		// still 1 s, so it is closed rather than handed to later, unrelated writes.
		manager.dispatcherLockWait.reset();
		if (db.connectionGeneration() == cappedGeneration) {
			db.discardSession();
		}
	}
	DispatcherWalTransaction(const DispatcherWalTransaction&) = delete;
	DispatcherWalTransaction& operator=(const DispatcherWalTransaction&) = delete;

	// False: no transaction was started and nothing was written.
	bool begin()
	{
		Database& db = Database::getInstance();
		// The cached timeout is the value of one session: read it again on a new connection.
		if (!manager.dispatcherLockWait || manager.dispatcherLockWait->connectionGeneration != db.connectionGeneration()) {
			manager.dispatcherLockWait.reset();
			auto result = db.storeQuery("SELECT @@SESSION.innodb_lock_wait_timeout AS `value`");
			if (!result) {
				return false;
			}
			// storeQuery may have reconnected first: the value is the current session's.
			manager.dispatcherLockWait = SessionLockWait{db.connectionGeneration(), result->getNumber<uint32_t>("value")};
		}
		// The NOWAIT probes cover the rows; a gap lock another client holds on the WAL
		// index is invisible to them, so any wait left is capped at 1 s (the minimum).
		if (manager.dispatcherLockWait->seconds > 1) {
			// Not replayed after a reconnect: the cap stays on the session it was read for.
			if (!db.executeSessionCommand("SET SESSION innodb_lock_wait_timeout = 1")) {
				manager.dispatcherLockWait.reset();
				return false;
			}
			if (db.connectionGeneration() != manager.dispatcherLockWait->connectionGeneration) {
				// An idle ping reconnected before the SET: the cap landed on a session whose
				// own value was never read, so nothing could restore it. Close that session.
				manager.dispatcherLockWait.reset();
				db.discardSession();
				return false;
			}
			capped = true;
			cappedGeneration = manager.dispatcherLockWait->connectionGeneration;
		}
		if (!transaction.begin(true)) {
			return false;
		}
		if (capped && db.connectionGeneration() != cappedGeneration) {
			// START TRANSACTION ran on a fresh session without the cap: never write uncapped.
			transaction.rollback();
			return false;
		}
		return true;
	}
	bool commit() { return transaction.commit(); }
	bool rollback() { return transaction.rollback(); }

private:
	SaveManager& manager;
	DBTransaction transaction;
	bool capped = false;
	uint64_t cappedGeneration = 0;
};

void SaveManager::saveWorldState(uint32_t& failures)
{
	// Save game storage values (on dispatcher thread - fast)
	if (!g_game.saveGameStorageValues()) {
		++failures;
		LOG_ERROR("[SaveManager] Failed to save game storage values.");
	}

	if (!g_game.saveAccountStorageValues()) {
		++failures;
		LOG_ERROR("[SaveManager] Failed to save account storage values.");
	}

	// Save KV store
	shutdownWatchdogBeat();
	if (!KVStore::getInstance().saveAll()) {
		++failures;
		LOG_ERROR("[SaveManager] Failed to save KV store.");
	}

	// Save map synchronously on the dispatcher thread (reads g_game.map.houses — not thread-safe).
	const auto mapStart = std::chrono::steady_clock::now();
	bool mapSaved = false;
	for (uint32_t tries = 0; tries < 3; tries++) {
		shutdownWatchdogBeat(); // map serialization also reports progress per house
		if (IOMapSerialize::saveHouseInfo() && IOMapSerialize::saveHouseItems()) {
			mapSaved = true;
			break;
		}
	}
	if (!mapSaved) {
		++failures;
		LOG_ERROR("[SaveManager] Failed to save map data after 3 retries.");
	}
	LOG_INFO(fmt::format("[SaveManager] stage=map elapsed_ms={} result={}",
	    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-mapStart).count(), mapSaved));
}

std::optional<bool> SaveManager::getPeriodicSaveOutcome(uint64_t cycle) const noexcept
{
	if (cycle == 0 || cycle != periodicSaveCycle) {
		return false;
	}
	return periodicSaveOutcome;
}

bool SaveManager::saveAll(std::string_view reason, bool mandatory)
{
	if (!g_dispatcher.isDispatcherThread()) {
		LOG_ERROR("[SaveManager] saveAll must be called on the dispatcher thread.");
		return false;
	}
	if (mandatory) {
		(void)drainForShutdown(false);
		if (isSaving()) {
			// Earlier cycle is still unresolved even after drainForShutdown(), so we cannot
			// start a fresh tracked cycle. Still persist synchronous world state (storages,
			// KV, houses/map) and record every live player's latest generation in durable WAL.
			// Players already tracked by the unresolved cycle stay tracked (schedulePlayerFlush
			// inherits tracking for them); no new tracked flushes are begun for the rest.
			uint32_t degradedFailures = 0;
			saveWorldState(degradedFailures);
			uint32_t queuedCount = 0;
			uint32_t rejectedCount = 0;
			schedulePlayerFlushes(g_game.getPlayers(), false, queuedCount, rejectedCount);
			LOG_CRITICAL(fmt::format(
			    "[SaveManager] mandatory save (degraded): world_failures={} queued_players={} rejected_players={}; earlier cycle still unresolved",
			    degradedFailures, queuedCount, rejectedCount));
			return true;
		}
	}
	if (isSaving() || saving.exchange(true)) {
		followupSaveRequested |= reason != "periodic";
		LOG_INFO(fmt::format(">> {}: {}",
			fmt::format(fg(fmt::color::magenta), "SaveManager"),
			fmt::format(fg(fmt::color::yellow), "Save already in progress, skipping.")));
		return false;
	}

	auto now = std::chrono::steady_clock::now().time_since_epoch();
	int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
	int64_t lastSave = lastSaveTimestamp.load(std::memory_order_relaxed);

	if (!mandatory && reason == "periodic" && lastSave > 0 && (nowMs - lastSave) < MIN_SAVE_INTERVAL_MS) {
		LOG_INFO(fmt::format(">> {}: {}",
			fmt::format(fg(fmt::color::magenta), "SaveManager"),
			fmt::format(fg(fmt::color::yellow), "Save throttled (min {}ms interval).", MIN_SAVE_INTERVAL_MS)));
		saving.store(false);
		return false;
	}

	currentCyclePeriodic = reason == "periodic";
	if (currentCyclePeriodic) {
		++periodicSaveCycle;
		periodicSaveOutcome.reset();
	}
	lastSaveTimestamp.store(nowMs, std::memory_order_relaxed);
	auto startTime = std::chrono::high_resolution_clock::now();
	cycleStarted = std::chrono::steady_clock::now();
	cycleSnapshotUs = cycleWalUs = 0;
	cycleWalDeferred = 0;
	cycleWalBatched = 0;
	cycleFailures = 0;
	beginTrackedFlush(); // sentinel: a fast worker cannot finish this cycle during snapshot construction
	LOG_INFO(fmt::format("[SaveManager] cycle_begin reason={} mandatory={} timestamp_ms={}", reason, mandatory, nowMs));

	LOG_INFO(fmt::format(">> {}: {}",
		fmt::format(fg(fmt::color::magenta), "SaveManager"),
		fmt::format(fg(fmt::color::cyan), "Saving server state...")));

	// Build all online players on dispatcher and flush SQL on the thread pool.
	uint32_t playerCount = 0;
	uint32_t rejectedCount = 0;
	schedulePlayerFlushes(g_game.getPlayers(), true, playerCount, rejectedCount);

	// Persist global storages, account storages, KV store, and house/map state on dispatcher.
	beginTrackedFlush();
	saveWorldState(cycleFailures);
	completeTrackedFlush();

	auto endTime = std::chrono::high_resolution_clock::now();
	auto durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

	cycleFailures += rejectedCount;
	lastSaveDurationMs.store(static_cast<uint64_t>(durationMs), std::memory_order_relaxed);
	lastPlayersSaved.store(playerCount, std::memory_order_relaxed);
	LOG_INFO(fmt::format("[SaveManager] cycle_end_dispatcher reason={} queued={} rejected={} dispatcher_ms={} active={} pending={}",
	    reason, playerCount, rejectedCount, durationMs, activeFlushes.size(), pendingFlushes.size()));
	completeTrackedFlush();

	LOG_INFO(fmt::format(">> {}: Queued {} player save(s) in {} (player SQL flushes may still be pending)",
		fmt::format(fg(fmt::color::magenta), "SaveManager"),
		fmt::format(fg(fmt::color::lime_green), "{}", playerCount),
		fmt::format(fg(fmt::color::cyan), "{}ms", durationMs)));
	return true;
}

SaveManager::DurableSaveResult SaveManager::savePlayerDurable(Player* player)
{
	if (!player) {
		return DurableSaveResult::Failed;
	}

	if (!g_dispatcher.isDispatcherThread()) {
		LOG_ERROR("[SaveManager] savePlayer must be called on the dispatcher thread.");
		return DurableSaveResult::Failed;
	}

	auto startTime = std::chrono::high_resolution_clock::now();
	const bool durable = schedulePlayerFlush(player, false, Durability::Durable);
	auto endTime = std::chrono::high_resolution_clock::now();
	auto durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

	if (durable) {
		LOG_DEBUG(fmt::format(">> {}: Player {} save durable in {}",
			fmt::format(fg(fmt::color::magenta), "SaveManager"),
			fmt::format(fg(fmt::color::lime_green), "{}", player->getName()),
			fmt::format(fg(fmt::color::cyan), "{}ms", durationMs)));
		return DurableSaveResult::Durable;
	}
	return hasFailedRecovery(player->getGUID()) ? DurableSaveResult::Failed : DurableSaveResult::Busy;
}

SaveManager::SyncSaveResult SaveManager::savePlayerSyncResult(Player* player, bool orderedFallback)
{
	using R = SyncSaveResult;
	if (!player || !g_dispatcher.isDispatcherThread() || Stash::isMutating(*player) ||
	    Database::getInstance().isInTransaction() || hasFailedRecovery(player->getGUID())) {
		return R::Failed;
	}
	const uint32_t guid = player->getGUID();
	if (player->isOffline() && g_game.isLoginPending(guid)) {
		LOG_WARN(fmt::format("[SaveManager] Rejected offline savePlayerSync for guid={}: login in progress.", guid));
		return R::Failed;
	}
	if (flushInFlight.contains(guid)) {
		if (!player->isOffline()) {
			// latest live state is durable in the ordered WAL queue
			if (schedulePlayerFlush(player, false, Durability::Durable)) {
				return R::Queued;
			}
			// The rows were locked (nothing written): logout still queues the
			// latest state in order instead of waiting on the dispatcher.
			if (orderedFallback && !hasFailedRecovery(guid) && schedulePlayerFlush(player, false, Durability::Ordered)) {
				return R::Queued;
			}
			return R::Failed;
		}
		LOG_WARN(fmt::format(
		    "[SaveManager] Rejected offline savePlayerSync for guid={} while an async flush is in flight.", guid));
		return R::Failed;
	}
	auto save = IOLoginData::buildPlayerSave(player);
	if (!save) {
		quarantinePlayer(guid, "sync-build", false);
		return R::Failed;
	}
	const auto queue = [&](bool walPersisted) {
		flushInFlight.insert(guid);
		dispatchPlayerFlush(guid, PendingPlayerFlush{player->getName(), std::move(*save), false, walPersisted});
		return hasFailedRecovery(guid) ? R::Failed : R::Queued;
	};
	switch (writeWalNoWait(guid, *save)) {
		case WalWrite::Failed:
			preserveRejectedSnapshot(guid, std::move(*save));
			quarantinePlayer(guid, "sync-wal", true);
			return R::Failed;
		case WalWrite::Busy:
			// Nothing was written and nothing waited. Only a caller that accepts
			// ordered (not yet durable) persistence gets it queued.
			return orderedFallback ? queue(false) : R::Failed;
		case WalWrite::Written:
			break;
	}
	if (!player->isOffline()) {
		// The WAL is durable: a worker applies it, in order. Applying it here would run
		// the snapshot's child-table writes (items, storages...) on the dispatcher, where
		// a lock on any of those rows would stall the game.
		return queue(true);
	}
	// Offline players keep the synchronous apply: callers read the rows right after, so
	// Committed must mean applied. This apply waits for the player's rows like before this
	// change (an offline player's rows are only locked by short admin/script writes); a
	// Busy here would leave a durable WAL behind a Failed result.
	const auto result = IOLoginData::flushPlayerSaveChecked(*save);
	if (result != IOLoginData::FlushResult::Committed) {
		retainedFailures[guid] = std::move(*save);
		quarantinePlayer(guid, "sync-flush", result == IOLoginData::FlushResult::Indeterminate);
		return R::Failed;
	}
	acknowledgePlayerSave(guid, *save);
	return R::Committed;
}

bool SaveManager::savePlayersSync(const std::vector<Player*>& players)
{
	return savePlayersAtomic(players, [] { return true; }) == AtomicSaveResult::Committed;
}

void SaveManager::quarantinePlayer(uint32_t guid, std::string_view stage, bool commitUnknown)
{
	failedRecoveryGuids.insert(guid);
	LOG_CRITICAL(fmt::format("[SaveManager] guid={} stage={} state=quarantined commit={} wal=preserved-or-unknown action=disconnect recovery=restart-required",
	    guid, stage, commitUnknown ? "unknown" : "rolled-back"));
	if (auto player = g_game.getPlayerByGUID(guid)) {
		player->disconnectForPersistenceFailure();
	}
}

bool SaveManager::drainForShutdown(bool finalDrain)
{
	if (!g_dispatcher.isDispatcherThread()) {
		LOG_ERROR("[SaveManager] drainForShutdown must be called on the dispatcher thread.");
		return false;
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!activeFlushes.empty()) {
		const uint32_t guid = activeFlushes.begin()->first;
		const auto active = activeFlushes.begin()->second;
		if (active.completion.wait_until(deadline) != std::future_status::ready) {
			if (!finalDrain) {
				// The caller captures the latest live state next and drains again: preserving
				// now would quarantine the players before that final snapshot exists.
				LOG_WARN("[SaveManager] Preliminary shutdown drain timed out; the final drain decides.");
				return false;
			}
			LOG_CRITICAL("[SaveManager] Shutdown drain timed out; durable WAL retained. No flush success is reported.");
			preserveVolatileSnapshots("shutdown-timeout");
			return false;
		}
		const auto outcome = active.completion.get();
		onPlayerFlushed(guid, outcome.result, active.save, outcome.walFailed);
		shutdownWatchdogBeat();
	}
	const bool complete = pendingFlushes.empty() && failedRecoveryGuids.empty();
	LOG_INFO(fmt::format("[SaveManager] shutdown_drain={} pending={} quarantined={}",
	    complete ? "complete" : "incomplete", pendingFlushes.size(), failedRecoveryGuids.size()));
	return complete;
}

void SaveManager::preserveVolatileSnapshots(std::string_view reason)
{
	// Accepted snapshots without a WAL row exist only in this process: an Ordered save
	// queued behind an active flush, or a generation whose WAL the worker has not written
	// yet. Put each on disk before giving up, so nothing accepted is lost silently.
	// First take every result a worker already produced: a finished generation is
	// acknowledged (or quarantined) by its real outcome, never preserved as if unknown.
	// Past the deadline nothing new may touch the database from here: no successor WAL.
	const bool previousHold = std::exchange(holdSuccessors, true);
	for (bool progressed = true; progressed;) {
		std::vector<std::pair<uint32_t, ActiveFlush>> finished;
		for (const auto& [guid, active] : activeFlushes) {
			if (active.completion.valid() &&
			    active.completion.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
				finished.emplace_back(guid, active);
			}
		}
		for (const auto& [guid, active] : finished) {
			const auto outcome = active.completion.get();
			onPlayerFlushed(guid, outcome.result, active.save, outcome.walFailed);
		}
		progressed = !finished.empty();
	}
	std::vector<uint32_t> preserved;
	for (auto& [guid, pending] : pendingFlushes) {
		if (!pending.walPersisted) {
			preserveRejectedSnapshot(guid, pending.save);
			preserved.push_back(guid);
		}
	}
	for (const auto& [guid, active] : activeFlushes) {
		// A worker WAL already committed is durable (replayed at startup): preserving it
		// too would block that replay behind a manual reconciliation. A commit racing this
		// read only costs a redundant file, never a lost state.
		if (active.walOnWorker && !active.walCommitted->load(std::memory_order_acquire) &&
		    !pendingFlushes.contains(guid)) {
			preserveRejectedSnapshot(guid, *active.save);
			preserved.push_back(guid);
		}
	}
	for (const uint32_t guid : preserved) {
		quarantinePlayer(guid, reason, true);
	}
	holdSuccessors = previousHold;
}

bool SaveManager::hasWalRow(uint32_t guid) const
{
	auto result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT COUNT(*) AS `total` FROM `player_save_async_pending` WHERE `guid` = {}", guid));
	return !result || result->getNumber<uint64_t>("total") != 0; // unknown DB state counts as busy
}

bool SaveManager::isPlayerPersistenceBusy(uint32_t guid) const
{
	return hasPendingPlayerSave(guid) || hasFailedRecovery(guid) || g_game.isLoginPending(guid) || hasWalRow(guid);
}

bool SaveManager::canSavePlayersSync(const std::vector<Player*>& players) const
{
	if (!g_dispatcher.isDispatcherThread() || Database::getInstance().isInTransaction()) {
		return false;
	}
	for (const Player* player : players) {
		if (!player || !player->getSaveFlag() || Stash::isMutating(*player) ||
		    hasPendingPlayerSave(player->getGUID()) || hasFailedRecovery(player->getGUID())) {
			return false;
		}
		// An offline mutation racing a login would be overwritten by the stale snapshot the login loads.
		if (player->isOffline() && g_game.isLoginPending(player->getGUID())) {
			return false;
		}
		// A failed flush can leave durable WAL even after its in-memory queue drained.
		auto result = Database::getInstance().storeQuery(fmt::format(
		    "SELECT COUNT(*) AS `total` FROM `player_save_async_pending` WHERE `guid` = {}", player->getGUID()));
		if (!result || result->getNumber<uint64_t>("total") != 0) {
			return false;
		}
	}
	return true;
}

SaveManager::AtomicSaveResult SaveManager::savePlayersAtomic(
    const std::vector<Player*>& players, const std::function<bool()>& transactionQueries)
{
	if (!g_dispatcher.isDispatcherThread()) {
		LOG_ERROR("[SaveManager] savePlayersAtomic must be called on the dispatcher thread.");
		return AtomicSaveResult::Failed;
	}
	Database& db = Database::getInstance();
	if (!canSavePlayersSync(players)) {
		return AtomicSaveResult::Failed;
	}

	std::unordered_set<uint32_t> guids;
	std::vector<IOLoginData::PlayerSaveSnapshot> saves;
	saves.reserve(players.size());
	for (Player* player : players) {
		if (!player || hasPendingPlayerSave(player->getGUID()) || hasFailedRecovery(player->getGUID()) ||
		    !guids.insert(player->getGUID()).second) {
			return AtomicSaveResult::Failed;
		}
		auto save = IOLoginData::buildPlayerSave(player);
		if (!save) {
			return AtomicSaveResult::Failed;
		}
		saves.push_back(std::move(*save));
	}

	struct FlushGuard {
		std::unordered_set<uint32_t>& inFlight;
		const std::unordered_set<uint32_t>& guids;
		~FlushGuard()
		{
			for (uint32_t guid : guids) {
				inFlight.erase(guid);
			}
		}
	} guard{flushInFlight, guids};
	flushInFlight.insert(guids.begin(), guids.end());

	// Do not nest flushPlayerSave: snapshots and the Market outbox must commit together.
	DBTransaction transaction;
	if (!transaction.begin()) {
		return AtomicSaveResult::Failed;
	}
	const auto quarantine = [&] {
		failedRecoveryGuids.insert(guids.begin(), guids.end());
		for (uint32_t guid : guids) {
			quarantinePlayer(guid, "atomic-commit", true);
		}
		LOG_CRITICAL("[SaveManager] Atomic commit outcome unknown; affected players must reconnect after restart.");
		return AtomicSaveResult::Indeterminate;
	};
	const auto execute = [&]() {
		if (!transactionQueries()) {
			return false;
		}
		for (const auto& save : saves) {
			for (const auto& query : save.queries) {
				if (!db.executeQuery(query)) {
					return false;
				}
			}
		}
		return true;
	};
	try {
		if (!execute()) {
			return transaction.rollback() ? AtomicSaveResult::Failed : quarantine();
		}
	} catch (const std::exception& e) {
		LOG_ERROR(fmt::format("[SaveManager] Atomic save failed: {}", e.what()));
		return transaction.rollback() ? AtomicSaveResult::Failed : quarantine();
	}
	if (!transaction.commit()) {
		// A lost COMMIT acknowledgement does not prove rollback. Never refund RAM
		// or let a later snapshot overwrite the database in this state.
		return db.lastFailureIndeterminate() ? quarantine() : AtomicSaveResult::Failed;
	}
	for (size_t i = 0; i < players.size(); ++i) {
		const auto& save = saves[i];
		players[i]->acknowledgeStorageDirty(Player::StorageDirtySnapshot{
		    save.storageSnapshotId, save.snapshotModifiedKeys, save.snapshotRemovedKeys});
		players[i]->acknowledgeBestiaryDirty(Player::BestiaryDirtySnapshot{
		    save.bestiarySnapshotId, save.snapshotModifiedBestiaryRaceIds});
		Stash::acknowledgeSaved(*players[i], save.supplyStashRevision);
	}
	return AtomicSaveResult::Committed;
}

SaveManager::DeliverySaveResult SaveManager::queuePlayerDelivery(const std::vector<Player*>& players)
{
	if (players.empty() || !canSavePlayersSync(players)) {
		return DeliverySaveResult::Failed;
	}
	std::vector<PendingPlayerFlush> snapshots;
	snapshots.reserve(players.size());
	for (Player* player : players) {
		auto save = IOLoginData::buildPlayerSave(player);
		if (!save) {
			return DeliverySaveResult::Failed;
		}
		snapshots.push_back({player->getName(), std::move(*save), false, true});
	}

	const NoWait noWaitState = noWaitSupport();
	if (noWaitState == NoWait::Unknown) {
		return DeliverySaveResult::Failed; // probe inconclusive: nothing written, never the waiting path
	}
	const bool noWait = noWaitState == NoWait::Supported;
	// Same transaction as the dispatcher's own WAL writes: READ COMMITTED when allowed and
	// any lock wait the NOWAIT probes cannot see capped at 1 s. Legacy servers (no NOWAIT)
	// keep their previous waiting behaviour.
	std::optional<DispatcherWalTransaction> capped;
	std::optional<DBTransaction> plain;
	if (noWait) {
		if (!capped.emplace(*this).begin()) {
			return DeliverySaveResult::Failed;
		}
	} else if (!plain.emplace().begin()) {
		return DeliverySaveResult::Failed;
	}
	const auto commit = [&] { return capped ? capped->commit() : plain->commit(); };
	if (noWait) {
		// Refuse (definitely nothing written) rather than wait on another transaction's lock.
		for (const Player* player : players) {
			bool busy = false;
			if (!lockPlayerRowsNoWait(player->getGUID(), busy)) {
				return DeliverySaveResult::Failed;
			}
		}
	}
	for (size_t index = 0; index < players.size(); ++index) {
		if (!writePendingFlushRows(players[index]->getGUID(), snapshots[index].save)) {
			return DeliverySaveResult::Failed;
		}
	}
	if (!commit()) {
		if (!Database::getInstance().lastFailureIndeterminate()) {
			return DeliverySaveResult::Failed;
		}
		// No player snapshot can be overwritten until the batch outcome is known.
		for (size_t index = 0; index < players.size(); ++index) {
			const auto guid = players[index]->getGUID();
			preserveRejectedSnapshot(guid, std::move(snapshots[index].save));
			quarantinePlayer(guid, "mailbox-wal", true);
		}
		return DeliverySaveResult::Indeterminate;
	}

	for (size_t index = 0; index < players.size(); ++index) {
		const auto guid = players[index]->getGUID();
		flushInFlight.insert(guid);
		dispatchPlayerFlush(guid, std::move(snapshots[index]));
	}
	return DeliverySaveResult::Queued;
}

void SaveManager::drainPlayerFlushAsync(uint32_t guid, std::function<void(bool)> callback)
{
	g_dispatcher.addTask([this, guid, callback = std::move(callback)]() mutable {
		if (hasFailedRecovery(guid)) {
			callback(false);
			return;
		}
		if (flushInFlight.contains(guid) || pendingFlushes.contains(guid)) {
			flushChainCallbacks[guid].push_back(std::move(callback));
		} else {
			// No flush pending, deliver callback on dispatcher
			g_dispatcher.addTask([callback = std::move(callback)]() mutable {
				callback(true);
			});
		}
	});
}

bool SaveManager::schedulePlayerFlush(Player* player, bool trackSaveAll /* = false */,
                                      Durability durability /* = Durability::Ordered */)
{
	if (!player || !g_dispatcher.isDispatcherThread() || Stash::isMutating(*player) ||
	    Database::getInstance().isInTransaction() || hasFailedRecovery(player->getGUID())) {
		return false;
	}
	const uint32_t guid = player->getGUID();
	const auto snapshotStart = std::chrono::steady_clock::now();
	auto save = IOLoginData::buildPlayerSave(player);
	cycleSnapshotUs += std::chrono::duration_cast<std::chrono::microseconds>(
	    std::chrono::steady_clock::now() - snapshotStart).count();
	if (!save) {
		quarantinePlayer(guid, "snapshot-build", false);
		return false;
	}
	if (flushInFlight.contains(guid)) {
		const auto old = pendingFlushes.find(guid);
		const bool oldTracked = old != pendingFlushes.end() && old->second.trackedBySaveAll;
		const auto active = activeFlushes.find(guid);
		const bool trackNext = oldTracked || trackSaveAll ||
		    (active != activeFlushes.end() && active->second.trackedBySaveAll);
		// Same snapshot already queued. A Durable request only matches one whose
		// WAL is already written: an Ordered one may still be RAM-only.
		if (old != pendingFlushes.end() && old->second.save.queries == save->queries &&
		    (durability == Durability::Ordered || old->second.walPersisted)) {
			old->second.save.supplyStashRevision = save->supplyStashRevision;
			if (trackNext && !oldTracked) {
				old->second.trackedBySaveAll = true;
				beginTrackedFlush();
			}
			return true;
		}
		// The active flush holds this player's rows for its whole transaction: an
		// Ordered save never touches the database here. It waits in RAM, in order,
		// and its WAL is written when it is dispatched. The previous durable
		// generation stays in the WAL meanwhile, so a crash rolls back to a whole,
		// older snapshot, never to a mix.
		bool walPersisted = false;
		// A server without NOWAIT keeps the previous contract: the successor's WAL is written
		// (waiting) before the save is accepted. walOnWorker never happens there: every WAL
		// write on such a server completes on the dispatcher.
		const bool legacyServer = noWaitAvailable == std::optional<bool>{false};
		if (durability == Durability::Durable || legacyServer) {
			// The worker may still have to write the active generation's WAL: a
			// newer WAL written now could be overwritten by that older one.
			if (active != activeFlushes.end() && active->second.walOnWorker) {
				return false;
			}
			switch (writeWalNoWait(guid, *save)) {
				case WalWrite::Failed:
					preserveRejectedSnapshot(guid, std::move(*save));
					quarantinePlayer(guid, "pending-wal", true);
					return false;
				case WalWrite::Busy:
					return false; // nothing written, nothing queued
				case WalWrite::Written:
					walPersisted = true;
					break;
			}
		}
		if (trackNext && !oldTracked) {
			beginTrackedFlush();
		}
		pendingFlushes[guid] = PendingPlayerFlush{player->getName(), std::move(*save), trackNext, walPersisted};
		return true;
	}
	bool walPersisted = false;
	if (durability == Durability::Durable) {
		// Write the WAL before anything is queued: when the rows are locked the result
		// is false and nothing is queued, so true always means durable.
		switch (writeWalNoWait(guid, *save)) {
			case WalWrite::Failed:
				preserveRejectedSnapshot(guid, std::move(*save));
				quarantinePlayer(guid, "durable-wal", true);
				return false;
			case WalWrite::Busy:
				return false;
			case WalWrite::Written:
				walPersisted = true;
				break;
		}
	}
	if (walBatch && durability == Durability::Ordered) {
		// Dispatched by schedulePlayerFlushes once the batched WAL commit is done.
		// The entry is stored before the player is marked in flight: if storing it
		// throws, nothing was marked and nothing is left stranded.
		walBatch->push_back({guid, PendingPlayerFlush{player->getName(), std::move(*save), trackSaveAll, false}});
		flushInFlight.insert(guid);
		if (trackSaveAll) {
			beginTrackedFlush();
		}
		return true;
	}
	flushInFlight.insert(guid);
	if (trackSaveAll) {
		beginTrackedFlush();
	}
	dispatchPlayerFlush(guid, PendingPlayerFlush{player->getName(), std::move(*save), trackSaveAll, walPersisted});
	return !hasFailedRecovery(guid);
}

class SaveManager::DispatcherWalTransaction
{
public:
	explicit DispatcherWalTransaction(SaveManager& manager) : manager(manager) {}
	~DispatcherWalTransaction()
	{
		transaction.rollback(); // no-op once committed
		if (capped) {
			Database::getInstance().executeQuery(
			    fmt::format("SET SESSION innodb_lock_wait_timeout = {}", *manager.dispatcherLockWaitSeconds));
		}
	}
	DispatcherWalTransaction(const DispatcherWalTransaction&) = delete;
	DispatcherWalTransaction& operator=(const DispatcherWalTransaction&) = delete;

	bool begin()
	{
		Database& db = Database::getInstance();
		if (!manager.dispatcherLockWaitSeconds) {
			auto result = db.storeQuery("SELECT @@SESSION.innodb_lock_wait_timeout AS `value`");
			if (!result) {
				return false;
			}
			manager.dispatcherLockWaitSeconds = result->getNumber<uint32_t>("value");
		}
		// The NOWAIT probes cover the rows; a gap lock another client holds on the WAL
		// index is invisible to them, so any wait left is capped at 1 s (the minimum).
		if (*manager.dispatcherLockWaitSeconds > 1) {
			if (!db.executeQuery("SET SESSION innodb_lock_wait_timeout = 1")) {
				return false;
			}
			capped = true;
		}
		return transaction.begin(true);
	}
	bool commit() { return transaction.commit(); }
	bool rollback() { return transaction.rollback(); }

private:
	SaveManager& manager;
	DBTransaction transaction;
	bool capped = false;
};

void SaveManager::schedulePlayerFlushes(const std::vector<std::shared_ptr<Player>>& players, bool trackSaveAll,
                                        uint32_t& queued, uint32_t& rejected)
{
	std::vector<BatchedFlush> batch;
	// Batching needs NOWAIT (a locked row must not hold the whole batch) and its own transaction.
	const bool batching = players.size() > 1 && !walBatch && noWaitSupported() &&
	                      !Database::getInstance().isInTransaction();
	// Every collected entry is already marked in flight, so each must be dispatched
	// exactly once whatever happens: on an exception (while collecting, writing the
	// batch or dispatching), the guard dispatches the entries not dispatched yet,
	// unbatched. Their walPersisted is only set after the batch committed.
	struct Collecting
	{
		SaveManager& manager;
		std::vector<BatchedFlush>& batch;
		size_t dispatched = 0;
		~Collecting()
		{
			manager.walBatch = nullptr;
			while (dispatched < batch.size()) {
				auto& entry = batch[dispatched++];
				try {
					manager.dispatchPlayerFlush(entry.guid, std::move(entry.pending));
				} catch (const std::exception& e) {
					LOG_ERROR(fmt::format("[SaveManager] guid={} dispatch after a failed batch: {}", entry.guid, e.what()));
				}
			}
		}
	} collecting{*this, batch};
	if (batching) {
		batch.reserve(players.size()); // push_back never reallocates while collecting
		walBatch = &batch;
	}
	for (const auto& player : players) {
		if (schedulePlayerFlush(player.get(), trackSaveAll)) {
			++queued;
		} else {
			++rejected;
		}
	}
	if (!batching) {
		return;
	}
	walBatch = nullptr;

	try {
		writeWalBatch(batch);
	} catch (const std::exception& e) {
		// Rolled back by the transaction's destructor; nothing was marked durable,
		// so each player writes its own WAL on dispatch.
		LOG_ERROR(fmt::format("[SaveManager] batched WAL write failed: {}", e.what()));
	}
	while (collecting.dispatched < batch.size()) {
		auto& entry = batch[collecting.dispatched++];
		dispatchPlayerFlush(entry.guid, std::move(entry.pending));
		if (hasFailedRecovery(entry.guid)) {
			// Same accounting as an unbatched schedulePlayerFlush: its WAL failed on dispatch.
			--queued;
			++rejected;
		}
	}
}

void SaveManager::writeWalBatch(std::vector<BatchedFlush>& batch)
{
	if (batch.empty()) {
		return;
	}
	Database& db = Database::getInstance();
	const auto start = std::chrono::steady_clock::now();
	std::vector<size_t> written;
	written.reserve(batch.size());
	{
		// READ COMMITTED and a 1 s lock wait cap, like every dispatcher WAL write.
		DispatcherWalTransaction transaction(*this);
		if (!transaction.begin()) {
			return;
		}
		// Any early return rolls the whole batch back (the transaction's destructor):
		// nothing is marked durable, and each player writes its own WAL on dispatch.
		for (size_t index = 0; index < batch.size(); ++index) {
			auto& entry = batch[index];
			if (!db.executeQuery("SAVEPOINT `tfs_wal_batch`")) {
				return;
			}
			bool busy = false;
			if (lockPlayerRowsNoWait(entry.guid, busy)) {
				if (writePendingFlushRows(entry.guid, entry.pending.save)) {
					written.push_back(index);
					continue;
				}
				// The insert hit the capped wait (another client's gap lock): handled
				// like locked rows. Any other error rolls the whole batch back.
				busy = db.lastQueryWasLockBusy();
			}
			// Another transaction holds this player's rows. Undo only this player; on
			// dispatch it tries again, and a worker writes its WAL if still locked.
			if (!busy || !db.executeQuery("ROLLBACK TO SAVEPOINT `tfs_wal_batch`")) {
				return;
			}
		}
		if (!transaction.commit()) {
			// Possibly committed: a WAL written again on dispatch replaces it as a whole.
			return;
		}
	}
	for (const size_t index : written) {
		batch[index].pending.walPersisted = true;
	}
	cycleWalBatched += static_cast<uint32_t>(written.size());
	LOG_DEBUG(fmt::format("[SaveManager] stage=wal-batch players={} written={} elapsed_us={}", batch.size(),
	                      written.size(), std::chrono::duration_cast<std::chrono::microseconds>(
	                                          std::chrono::steady_clock::now() - start).count()));
}

void SaveManager::onPlayerFlushed(uint32_t guid, IOLoginData::FlushResult result,
    const std::shared_ptr<IOLoginData::PlayerSaveSnapshot>& save, bool walFailed /* = false */)
{
	auto active = activeFlushes.find(guid);
	if (active == activeFlushes.end() || active->second.save != save) {
		return; // already consumed by the shutdown barrier, never acknowledge twice
	}
	const bool tracked = active->second.trackedBySaveAll;
	activeFlushes.erase(active);
	if (tracked) {
		if (result != IOLoginData::FlushResult::Committed) { ++cycleFailures; }
		completeTrackedFlush();
	}
	if (result == IOLoginData::FlushResult::Committed) {
		acknowledgePlayerSave(guid, *save);
	}
	auto pending = pendingFlushes.find(guid);
	const bool unknown = result == IOLoginData::FlushResult::Indeterminate;
	if (holdSuccessors && !unknown && !walFailed && !hasFailedRecovery(guid) && pending != pendingFlushes.end()) {
		return; // the expired final drain: the successor stays queued for preservation
	}
	// A failed worker WAL write quarantines the player like any WAL failure: the
	// successor is never dispatched past it.
	if (!unknown && !walFailed && !hasFailedRecovery(guid) && pending != pendingFlushes.end()) {
		auto next = std::move(pending->second);
		pendingFlushes.erase(pending);
		dispatchPlayerFlush(guid, std::move(next));
		return;
	}
	flushInFlight.erase(guid);
	std::optional<PendingPlayerFlush> successor;
	if (pending != pendingFlushes.end()) {
		successor = std::move(pending->second);
		pendingFlushes.erase(pending);
		if (successor->trackedBySaveAll) {
			completeTrackedFlush();
		}
	}
	const bool success = result == IOLoginData::FlushResult::Committed && !hasFailedRecovery(guid);
	if (!success) {
		// Keep the newest state. If it has no WAL (an Ordered successor still in RAM, or
		// this generation's WAL failed on the worker), write it to disk for
		// reconciliation, exactly like a failed WAL write on the dispatcher.
		if (successor && !successor->walPersisted) {
			preserveRejectedSnapshot(guid, std::move(successor->save));
		} else if (successor) {
			if (!retainedFailures.contains(guid)) { retainedFailures[guid] = std::move(successor->save); }
		} else if (walFailed) {
			preserveRejectedSnapshot(guid, retainedFailures.contains(guid) ? retainedFailures.at(guid) : *save);
		} else if (!retainedFailures.contains(guid)) {
			retainedFailures[guid] = *save;
		}
		quarantinePlayer(guid, walFailed ? "worker-wal" : "async-flush", unknown);
	}
	if (auto callbacks = flushChainCallbacks.find(guid); callbacks != flushChainCallbacks.end()) {
		for (auto& callback : callbacks->second) {
			g_dispatcher.addTask([callback = std::move(callback), success]() mutable { callback(success); });
		}
		flushChainCallbacks.erase(callbacks);
	}
}

void SaveManager::dispatchPlayerFlush(uint32_t guid, PendingPlayerFlush pending)
{
	bool walOnWorker = false;
	WalWrite wal = WalWrite::Written;
	if (!pending.walPersisted) {
		wal = writeWalNoWait(guid, pending.save);
		if (wal == WalWrite::Busy) {
			// Never wait on the dispatcher: the worker writes this WAL generation,
			// still before applying any of it, and nothing else of this player runs
			// until the job completes.
			prepareWal(guid, pending.save);
			walOnWorker = true;
			++cycleWalDeferred;
		}
	}
	if (wal == WalWrite::Failed) {
		preserveRejectedSnapshot(guid, std::move(pending.save));
		flushInFlight.erase(guid);
		if (pending.trackedBySaveAll) {
			completeTrackedFlush();
		}
		quarantinePlayer(guid, "dispatch-wal", true);
		if (auto callbacks = flushChainCallbacks.find(guid); callbacks != flushChainCallbacks.end()) {
			for (auto& callback : callbacks->second) {
				g_dispatcher.addTask([callback = std::move(callback)]() mutable { callback(false); });
			}
			flushChainCallbacks.erase(callbacks);
		}
		return;
	}
	auto save = std::make_shared<IOLoginData::PlayerSaveSnapshot>(std::move(pending.save));
	auto walCommitted = std::make_shared<std::atomic<bool>>(!walOnWorker);
	try {
		auto future = g_threadPool.submit_task([this, guid, save, walOnWorker, walCommitted] {
			const auto start = std::chrono::steady_clock::now();
			FlushOutcome outcome;
			bool walWritten = !walOnWorker;
			try {
				if (!walWritten) {
					const auto walResult = writeWalOnWorker(guid, *save);
					walWritten = walResult == IOLoginData::FlushResult::Committed;
					walCommitted->store(walWritten, std::memory_order_release);
					if (!walWritten) {
						outcome = FlushOutcome{walResult, true};
					}
				}
				if (walWritten) {
					outcome = FlushOutcome{IOLoginData::flushPlayerSaveChecked(*save), false};
				}
			} catch (const std::exception&) {
				LOG_ERROR("[SaveManager] Worker exception; commit outcome treated as unknown");
				outcome = FlushOutcome{IOLoginData::FlushResult::Indeterminate, !walWritten};
			}
			LOG_DEBUG(fmt::format("[SaveManager] guid={} stage=worker-flush wal_on_worker={} result={} elapsed_ms={}", guid,
			    walOnWorker, static_cast<int>(outcome.result), std::chrono::duration_cast<std::chrono::milliseconds>(
			    std::chrono::steady_clock::now() - start).count()));
			g_dispatcher.addTask([this, guid, outcome, save] { onPlayerFlushed(guid, outcome.result, save, outcome.walFailed); });
			return outcome;
		}).share();
		activeFlushes.emplace(guid, ActiveFlush{save, std::move(future), pending.trackedBySaveAll, walOnWorker, walCommitted});
	} catch (const std::exception&) {
		activeFlushes.emplace(guid, ActiveFlush{save, {}, pending.trackedBySaveAll, walOnWorker, walCommitted});
		// No job started. A WAL that was never written means the snapshot exists only here.
		onPlayerFlushed(guid, IOLoginData::FlushResult::Failed, save, walOnWorker);
	}
}

void SaveManager::acknowledgePlayerSave(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save)
{
	if (auto player = g_game.getPlayerByGUID(guid)) {
		player->acknowledgeStorageDirty(Player::StorageDirtySnapshot{
			save.storageSnapshotId,
			save.snapshotModifiedKeys,
			save.snapshotRemovedKeys
		});
		player->acknowledgeBestiaryDirty(Player::BestiaryDirtySnapshot{
			save.bestiarySnapshotId,
			save.snapshotModifiedBestiaryRaceIds
		});
		Stash::acknowledgeSaved(*player, save.supplyStashRevision);
	}
}

void SaveManager::beginTrackedFlush() noexcept
{
	pendingSaveFlushes.fetch_add(1, std::memory_order_release);
}

void SaveManager::completeTrackedFlush() noexcept
{
	uint32_t prev = pendingSaveFlushes.fetch_sub(1, std::memory_order_acq_rel);
	if (prev == 0) {
		pendingSaveFlushes.fetch_add(1, std::memory_order_relaxed);
		LOG_ERROR("[SaveManager] completeTrackedFlush underflow detected! begin/complete call mismatch.");
		saving.store(false, std::memory_order_release);
		return;
	}
	if (prev == 1) {
		if (currentCyclePeriodic) {
			periodicSaveOutcome = cycleFailures == 0;
		}
		saving.store(false, std::memory_order_release);
		LOG_INFO(fmt::format("[SaveManager] cycle_flush_complete status={} elapsed_ms={} snapshot_us={} wal_us={} wal_batched={} wal_deferred={} failures={}",
		    cycleFailures ? "partial" : "complete", std::chrono::duration_cast<std::chrono::milliseconds>(
		    std::chrono::steady_clock::now() - cycleStarted).count(), cycleSnapshotUs, cycleWalUs, cycleWalBatched,
		    cycleWalDeferred, cycleFailures));
		if (std::exchange(followupSaveRequested, false) && g_game.getGameState() != GAME_STATE_SHUTDOWN) {
			g_dispatcher.addTask([this] { saveAll("coalesced-manual"); });
		}
	}
}

void SaveManager::preserveRejectedSnapshot(uint32_t guid, IOLoginData::PlayerSaveSnapshot save)
{
	retainedFailures[guid] = std::move(save);
	// A DB outage may prevent recording the latest WAL generation. Keep an
	// emergency SQL snapshot on disk and block startup replay/login for this GUID
	// until an operator reconciles it. Never automatically execute this file.
	try {
		const auto directory = std::filesystem::path("data/save-quarantine");
		std::filesystem::create_directories(directory);
#ifndef _WIN32
		// Restrict traversal before creating a file containing private player SQL.
		std::filesystem::permissions(directory, std::filesystem::perms::owner_all,
		    std::filesystem::perm_options::replace);
#endif
		const auto destination = directory / (std::to_string(guid) + ".sql");
		const auto temporary = directory / (std::to_string(guid) + ".tmp");
		std::string content = "-- Emergency player snapshot; reconcile offline with SQL WAL before deleting.\n";
		for (const auto& query : retainedFailures.at(guid).queries) { content += query + ";\n"; }
		if (std::filesystem::exists(destination)) {
			// The same snapshot may be preserved twice (shutdown timeout, then its flush
			// completing); only a different one must not overwrite the file.
			std::ifstream existing(destination, std::ios::binary);
			const std::string previous{std::istreambuf_iterator<char>(existing), std::istreambuf_iterator<char>()};
			if (previous == content) {
				return;
			}
			throw std::runtime_error("quarantine file already exists");
		}
		std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
		output.exceptions(std::ios::failbit | std::ios::badbit);
#ifndef _WIN32
		std::filesystem::permissions(temporary,
		    std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
		    std::filesystem::perm_options::replace);
#endif
		output << content;
		output.flush();
		output.close();
		std::filesystem::rename(temporary, destination);
		LOG_CRITICAL(fmt::format("[SaveManager] guid={} emergency_snapshot={} action=manual-reconciliation-required", guid, destination.string()));
	} catch (const std::exception& error) {
		LOG_CRITICAL(fmt::format("[SaveManager] guid={} emergency_snapshot_failed={} latest_state=RAM-only do_not_restart_until_reconciled=true", guid, error.what()));
	}
}

bool SaveManager::savePendingFlushToDB(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save)
{
	if (Database::getInstance().isInTransaction()) {
		LOG_ERROR(fmt::format("[SaveManager] guid={} WAL write refused: database already in a transaction.", guid));
		return false;
	}
	DBTransaction transaction;
	return transaction.begin() && writePendingFlushRows(guid, save) && transaction.commit();
}

bool SaveManager::lockPlayerRowsNoWait(uint32_t guid, bool& busy)
{
	// The WAL insert's foreign key needs a shared lock on the `players` row, and
	// replacing the WAL needs its rows: take both now, or fail at once.
	Database& db = Database::getInstance();
	Database::QuietLockBusyScope quiet;
	const bool locked =
	    db.executeQuery(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE NOWAIT", guid)) &&
	    db.executeQuery(fmt::format("SELECT `guid` FROM `player_save_async_pending` WHERE `guid`={} FOR UPDATE NOWAIT", guid));
	busy = !locked && db.lastQueryWasLockBusy();
	return locked;
}

SaveManager::NoWait SaveManager::noWaitSupport()
{
	if (noWaitAvailable) {
		return *noWaitAvailable ? NoWait::Supported : NoWait::Unsupported;
	}
	Database& db = Database::getInstance();
	if (db.isInTransaction()) {
		return NoWait::Unknown; // never probe inside a caller's transaction
	}
	// MySQL 8.0.1+ and MariaDB 10.3+ accept NOWAIT. Older servers keep the previous
	// (waiting) behaviour rather than failing every save.
	if (db.executeQuery("SELECT `id` FROM `players` WHERE 1=0 FOR UPDATE NOWAIT")) {
		noWaitAvailable = true;
	} else if (db.getLastErrno() == 1064 /* ER_PARSE_ERROR */) {
		noWaitAvailable = false;
		LOG_WARN("[SaveManager] The database server does not support FOR UPDATE NOWAIT: WAL writes may wait for row locks on the dispatcher.");
	} else {
		return NoWait::Unknown; // transient failure: decide on a later call
	}
	return *noWaitAvailable ? NoWait::Supported : NoWait::Unsupported;
}

SaveManager::WalWrite SaveManager::writeWalNoWait(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save)
{
	switch (noWaitSupport()) {
		case NoWait::Unsupported:
			return savePendingFlushToDB(guid, save) ? WalWrite::Written : WalWrite::Failed;
		case NoWait::Unknown:
			// Never fall back to the waiting path on a probe error: nothing written,
			// the caller treats it like locked rows.
			return WalWrite::Busy;
		case NoWait::Supported:
			break;
	}
	Database& db = Database::getInstance();
	if (db.isInTransaction()) {
		LOG_ERROR(fmt::format("[SaveManager] guid={} WAL write refused: database already in a transaction.", guid));
		return WalWrite::Failed;
	}
	DispatcherWalTransaction transaction(*this);
	if (!transaction.begin()) {
		// No transaction (connection down, or lost while setting it up): nothing was
		// written. Busy, never a quarantine: the caller undoes or a worker writes it.
		return WalWrite::Busy;
	}
	// A connection lost before COMMIT is rolled back by the server: nothing was written.
	const auto inconclusive = [&] { return db.lastQueryWasLockBusy() || db.lastQueryLostConnection(); };
	bool busy = false;
	if (!lockPlayerRowsNoWait(guid, busy)) {
		// Only locking reads ran: whatever happens to the rollback, nothing was written.
		busy = busy || inconclusive();
		transaction.rollback();
		return busy ? WalWrite::Busy : WalWrite::Failed;
	}
	if (!writePendingFlushRows(guid, save)) {
		// A lock wait capped at 1 s (another client's gap lock) means nothing was written.
		busy = !hasFailedRecovery(guid) && inconclusive();
		transaction.rollback();
		return busy ? WalWrite::Busy : WalWrite::Failed;
	}
	return transaction.commit() ? WalWrite::Written : WalWrite::Failed;
}

bool SaveManager::canSaveDurableNow(uint32_t guid)
{
	if (!g_dispatcher.isDispatcherThread() || hasFailedRecovery(guid)) {
		return false;
	}
	if (const auto active = activeFlushes.find(guid); active != activeFlushes.end() && active->second.walOnWorker) {
		return false; // a durable save is refused until the worker writes the active generation's WAL
	}
	switch (noWaitSupport()) {
		case NoWait::Unsupported:
			return true; // legacy servers wait for the lock, as before
		case NoWait::Unknown:
			return false;
		case NoWait::Supported:
			break;
	}
	if (Database::getInstance().isInTransaction()) {
		return false;
	}
	DispatcherWalTransaction transaction(*this);
	if (!transaction.begin()) {
		return false;
	}
	bool busy = false;
	return lockPlayerRowsNoWait(guid, busy); // the destructor rolls back: only a probe
}

IOLoginData::FlushResult SaveManager::writeWalOnWorker(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save)
{
	Database& db = Database::getInstance();
	for (uint8_t attempt = 0; attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS; ++attempt) {
		DBTransaction transaction;
		// READ COMMITTED: its WAL delete takes no gap locks, so it cannot stall the
		// dispatcher's WAL insert for another player.
		if (!transaction.begin(true)) {
			return IOLoginData::FlushResult::Failed;
		}
		// Wait for the player's row BEFORE touching the WAL table: waiting inside
		// the WAL insert (its foreign key check) would hold gap locks on the WAL
		// index meanwhile and stall other players' WAL inserts on the dispatcher.
		if (!db.executeQuery(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE", guid)) ||
		    !insertWalRows(guid, save)) {
			const bool retryable = db.lastQueryWasDeadlock();
			if (!transaction.rollback()) {
				return IOLoginData::FlushResult::Indeterminate;
			}
			if (retryable && attempt + 1 < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
				continue;
			}
			return IOLoginData::FlushResult::Failed;
		}
		if (transaction.commit()) {
			return IOLoginData::FlushResult::Committed;
		}
		return db.lastFailureIndeterminate() ? IOLoginData::FlushResult::Indeterminate : IOLoginData::FlushResult::Failed;
	}
	return IOLoginData::FlushResult::Failed;
}

bool SaveManager::writePendingFlushRows(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save)
{
	const auto walStart = std::chrono::steady_clock::now();
	struct WalTimer {
		uint64_t& elapsed;
		std::chrono::steady_clock::time_point start;
		~WalTimer() { elapsed += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count(); }
	} timer{cycleWalUs, walStart};
	if (hasFailedRecovery(guid)) {
		return false;
	}
	prepareWal(guid, save);
	return insertWalRows(guid, save);
}

void SaveManager::prepareWal(uint32_t guid, IOLoginData::PlayerSaveSnapshot& save)
{
	std::string fingerprint;
	for (const auto& query : save.queries) {
		fingerprint += std::to_string(query.size()) + ":" + query;
	}
	const uint64_t generation = ++nextWalGeneration;
	// Digits, hex and fixed text only: quoted directly, so it never depends on a live
	// connection (escapeString yields '' without one, which would match no header).
	save.walHeader = fmt::format("'-- tfs-save:{:d}:{}'", generation, transformToSHA1Hex(fingerprint));
	// A worker for an older generation must never delete a newer queued WAL, even under ABA state transitions.
	save.walClearQuery = fmt::format(
	    "DELETE w FROM `player_save_async_pending` w INNER JOIN `player_save_async_pending` h ON h.`guid`=w.`guid` "
	    "AND h.`query_index`=0 AND h.`query_text`={} WHERE w.`guid`={}", save.walHeader, guid);
}

bool SaveManager::insertWalRows(uint32_t guid, const IOLoginData::PlayerSaveSnapshot& save)
{
	Database& db = Database::getInstance();
	if (!db.executeQuery(fmt::format("DELETE FROM `player_save_async_pending` WHERE `guid`={}", guid))) {
		return false;
	}
	DBInsert insert("INSERT INTO `player_save_async_pending` (`guid`,`query_index`,`query_text`,`created_at`) VALUES ");
	if (!insert.addRow(fmt::format("{},0,{},UNIX_TIMESTAMP()", guid, save.walHeader))) {
		return false;
	}
	for (size_t i = 0; i < save.queries.size(); ++i) {
		const auto row = fmt::format("{},{},{},UNIX_TIMESTAMP()", guid, i + 1, db.escapeString(save.queries[i]));
		if (row.size() + 1024 >= db.getMaxPacketSize() || !insert.addRow(row)) {
			return false;
		}
	}
	return insert.execute();
}

bool SaveManager::normalizeLegacyOnlineTimeQuery(std::string& query)
{
	constexpr std::string_view prefix = "UPDATE `players` SET ";
	constexpr std::string_view additive = "`onlinetime` = `onlinetime` + ";
	if (!query.starts_with(prefix)) { return false; }
	char quote = 0;
	for (size_t i = prefix.size(); i < query.size(); ++i) {
		const char c = query[i];
		if (quote) {
			if (c == '\\') { ++i; }
			else if (c == quote) {
				if (i + 1 < query.size() && query[i + 1] == quote) { ++i; }
				else { quote = 0; }
			}
			continue;
		}
		if (std::string_view(query).substr(i).starts_with(additive)) {
			const size_t digits = i + additive.size();
			const size_t end = query.find_first_not_of("0123456789", digits);
			// Captured player snapshots always separate this assignment with a comma.
			if (end != digits && end != std::string::npos && query[end] == ',') {
				query.replace(i, end - i, "`onlinetime` = `onlinetime`");
				return true;
			}
		}
		if (c == '\'' || c == '"' || c == '`') { quote = c; }
	}
	return false;
}

void SaveManager::recoverPendingFlushes()
{
	std::unordered_set<uint32_t> diskQuarantine;
	try {
		const auto directory = std::filesystem::path("data/save-quarantine");
		if (std::filesystem::exists(directory)) {
			for (const auto& entry : std::filesystem::directory_iterator(directory)) {
				if (entry.path().extension() != ".sql" && entry.path().extension() != ".tmp") { continue; }
				const auto stem = entry.path().stem().string();
				uint32_t guid = 0;
				const auto parsed = std::from_chars(stem.data(), stem.data() + stem.size(), guid);
				if (parsed.ec == std::errc{} && parsed.ptr == stem.data() + stem.size() && guid) {
					diskQuarantine.insert(guid);
					quarantinePlayer(guid, "emergency-file-requires-reconciliation", true);
				}
			}
		}
	} catch (const std::exception& error) {
		throw std::runtime_error(fmt::format("Cannot inspect save quarantine: {}", error.what()));
	}
	// Controlled recovery only. Never replay into a live session or while workers
	// can still apply an earlier generation for that GUID.
	Database& db = Database::getInstance();
	auto rows = db.storeQuery("SELECT `guid`,`query_index`,`query_text` FROM `player_save_async_pending` ORDER BY `guid`,`query_index`");
	if (!rows) {
		return;
	}
	std::unordered_map<uint32_t, IOLoginData::PlayerSaveSnapshot> saves;
	do {
		const uint32_t guid = rows->getNumber<uint32_t>("guid");
		std::string query{rows->getString("query_text")};
		if (normalizeLegacyOnlineTimeQuery(query)) {
			LOG_WARN(fmt::format("[SaveManager] guid={} legacy online-time increment omitted during idempotent recovery", guid));
		}
		if (rows->getNumber<uint32_t>("query_index") != 0 || !query.starts_with("-- tfs-save:")) {
			saves[guid].queries.push_back(std::move(query));
		} else {
			saves.try_emplace(guid);
		}
	} while (rows->next());
	for (auto& [guid, save] : saves) {
		if (diskQuarantine.contains(guid)) { continue; }
		if (g_game.getPlayerByGUID(guid) || hasPendingPlayerSave(guid) || save.queries.empty()) {
			quarantinePlayer(guid, "recovery-live-or-empty", true);
			continue;
		}
		save.walClearQuery = fmt::format("DELETE FROM `player_save_async_pending` WHERE `guid`={}", guid);
		const auto result = IOLoginData::flushPlayerSaveChecked(save);
		if (result == IOLoginData::FlushResult::Committed) {
			failedRecoveryGuids.erase(guid);
			retainedFailures.erase(guid);
			LOG_INFO(fmt::format("[SaveManager] guid={} stage=recovery state=healthy queries={}", guid, save.queries.size()));
		} else {
			quarantinePlayer(guid, "recovery", result == IOLoginData::FlushResult::Indeterminate);
		}
	}
}

void SaveManager::saveMapAsync()
{
	LOG_INFO(fmt::format(">> {}: {}",
		fmt::format(fg(fmt::color::magenta), "SaveManager"),
		fmt::format(fg(fmt::color::cyan), "Saving map...")));

	auto startTime = std::chrono::high_resolution_clock::now();

	bool mapSaved = false;
	for (uint32_t tries = 0; tries < 3; tries++) {
		shutdownWatchdogBeat(); // map serialization also reports progress per house
		if (IOMapSerialize::saveHouseInfo() && IOMapSerialize::saveHouseItems()) {
			mapSaved = true;
			break;
		}
	}

	auto endTime = std::chrono::high_resolution_clock::now();
	auto durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

	if (mapSaved) {
		LOG_INFO(fmt::format(">> {}: Map saved in {}",
			fmt::format(fg(fmt::color::magenta), "SaveManager"),
			fmt::format(fg(fmt::color::lime_green), "{}ms", durationMs)));
	} else {
		LOG_ERROR("[SaveManager] Failed to save map after 3 retries.");
	}
}
