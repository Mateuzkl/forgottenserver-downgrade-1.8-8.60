# Forge & Weapon Proficiency Transaction Safety — Technical Review and Remediation

- **Base Reference:** PR [#331](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/331) (`main` merge commit `1d69fc63`)
- **Pull Request:** PR [#355](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/355)
- **Branch:** `fix/forge-proficiency-transaction-safety`
- **Engine:** TFS 1.8 Downgrade 8.60 (C++23 / Lua 5.5 / MariaDB / AstraClient)

---

## 1. Confirmed Issues

Deep review of PR #331, automated review findings from PR #331 and PR #355 (Sourcery, CodeRabbit, Greptile), and engine source code confirmed the following defects:

### Initial PR #331 Remediation (Commit `a93bf5f0`)
1. **Non-atomic Forge conversions (TalkAction & Network Protocol):**
   - `data/scripts/actions/systems/forge.lua` (`/forge dust`, `/forge sliver`) and `data/scripts/network/forge/forge.lua` (`REQUEST_CONVERT` actions `2` and `3`) implemented divergent, non-transactional conversion paths, relied on `player:addItem(..., false)` return counts or `canDropOnMap = true` defaults, lacked a shared per-player lock, and had incomplete callback-unsafe rollbacks.
2. **C++ partial stack insertion & floor-drop bug (`dropOnMap == false`):**
   - `Game::internalPlayerAddItem` unconditionally dropped non-zero `remainderCount` onto `player->getTile()` even when `dropOnMap == false` and returned `RETURNVALUE_NOERROR`.
   - `Game::internalAddItem` lost nested `subRemainder` on recursive stack merges and truncated remainder counts to `uint8_t`.
   - `Player::queryMaxCount` omitted active safe-trade exclusions and free capacity limits; `Player::queryDestination` had a slot-index off-by-one when skipping `tradeItem` or `item` and failed to skip traded sub-containers in non-stackable traversal.
3. **Unchecked Dust limit increase (`action == 4`):**
   - `data/scripts/network/forge/forge.lua` deducted Forge Dust before calling `player:setStorageValue(FORGE_STORAGE.dustLimit, limit + 1)` without validating its return value or rolling back Dust on failure.
4. **Non-durable Lunar Ascension Orb Store purchase (`#discussion_r4315903610`):**
   - `StoreService::purchase` debited `accounts.tibia_coins` synchronously in SQL while crediting `PlayerStorageKeys.lunarAscensionOrbs` (`90760`) only in RAM via Lua, risking permanent coin loss on crash/restart or stale overwrites from asynchronous `SaveManager` saves.
5. **Split persistence & stale async overwrites on Lunar Ascension Orb consumption (`#discussion_r4315903617`):**
   - `maximiseSlot` decremented Orb storage in RAM and persisted `player_weapon_proficiency` separately via `db.asyncQuery`, risking split-brain outcomes and stale async writes overwriting rank-10 commits.

### Follow-Up Hardening (PR #355 Post-Review Audit)
6. **HIGH — Weapon Proficiency progress loss after logout, sync logout failure, shutdown ordering, and lost callbacks:**
   - In `data/scripts/network/proficiency/proficiency.lua`, `System.clearPlayerCache` called `flushProfile(guid, true)` and immediately evicted `playerCache[guid] = nil`. If an async write failed after logout (or a synchronous logout `db.query` failed), `decrementInFlightAsyncSave` cleared `pendingAsyncStatesByGuid` before failure recovery and the callback saw `playerCache[guid] == nil`, permanently losing progress.
   - When `db.asyncQuery` returned `false` during `DatabaseTasks` shutdown, `DatabaseTasks::threadMain` could still be draining older queued tasks; running synchronous `db.query` without first calling `g_databaseTasks.flush()` risked the synchronous fallback being overwritten by an older draining async task.
   - Additionally (identified by Greptile P1 and CodeRabbit Major on PR #355), if `maximiseSlot` received an `indeterminate` commit while a dirty weapon had a scheduled `saveEvent` timer (`hasInFlightAsyncSave == false`), quarantine bypassed `playerLogout()` (`System.clearPlayerCache`), allowing the pending `saveEvent` timer to later invoke `flushProfile` and overwrite the committed rank-10 database row with stale cached rank-1 state.
7. **HIGH — Incomplete rollbacks without effective containment:**
   - Several failure paths in `data/lib/core/forge_transactions.lua` and `src/game.cpp` (`rollbackPlayerInventoryAdditions`, `restoreRemovals`) logged `CRITICAL` on failed rollbacks without verifying exact post-rollback balances/counts or isolating the character via `SaveManager::quarantinePlayer`, leaving an inconsistent session able to execute further economic actions or report misleading error messages (e.g., claiming Dust was restored).
8. **MEDIUM — C++ rollback `remainderCount`, safe-trade exclusion, lifetime safety, and repeated scans:**
   - Inside `restoreRemovals` (`src/game.cpp`), calls to the 5-argument `Game::internalAddItem` ignored `remainderCount`: an insertion returning `RETURNVALUE_NOERROR` with `remainderCount > 0` (partial stack merge) was mistakenly treated as complete rollback, silently losing the unmerged remainder.
   - `RemovalSlice` stored a raw `Cylinder* parent` across callbacks that could mutate containers, and `internalPlayerExchangeItemsExact` did not skip items locked inside an active safe trade (`player->getTradeItem()`, also flagged by CodeRabbit on PR #355).
   - `Game::internalPlayerAddItemsExact` captured a full inventory snapshot before the loop and then called `internalPlayerAddItem`, which redundantly re-scanned the entire inventory on every stackable batch.

---

## 2. Root Cause Analysis

| Subsystem | Root Cause |
| :--- | :--- |
| **Proficiency Offline/Shutdown Persistence** | Unconfirmed proficiency state was tied to `playerCache[guid]` (evicted on logout) and cleared unconditionally when `inFlight` hit zero; accepted, executed, and confirmed states were conflated; `DatabaseTasks` drain order was not enforced before sync fallback; quarantined GUIDs were not blocked from executing previously scheduled `saveEvent` timers. |
| **Incomplete Rollback Protection** | Rollback paths trusted individual return flags without asserting final pre-operation state and relied on logging instead of reusing `SaveManager::quarantinePlayer` to prevent corrupted RAM state from persisting or permitting subsequent economic mutations. |
| **C++ Rollback `remainderCount` & Safe Trade** | `restoreRemovals` used the 5-arg `internalAddItem` overload (discarding `remainderCount`), reused a mutable clone across attempts, held a raw `Cylinder*`, and did not apply `isItemExcludedByActiveTrade` during exchange candidate collection or managed-container routing. |
| **C++ Inventory Delivery & Query Parity** | `Game::internalPlayerAddItem` ignored `dropOnMap` on `remainderCount != 0`; `Game::internalAddItem` dropped nested `subRemainder` and capped `unmerged` remainders; `Player::queryMaxCount` lacked trade/capacity checks; `Player::queryDestination` skipped `n++` on `continue`. |
| **Lunar Ascension Orb Checkout & Consume** | Previously split across synchronous SQL coin debit, deferred `SaveManager` storage flush, and asynchronous `DatabaseTasks` proficiency upsert without a shared InnoDB transaction or `SaveManager` exclusion for key `90760`. |

---

## 3. Implemented Solutions

### 3.1 Weapon Proficiency Confirmed-State Tracker, Offline Retry, Shutdown Drain, and Quarantine Guard
- **`src/luascript.h` / `src/luascript.cpp`:** Added `db.flushAsyncTasks()`, calling `g_databaseTasks.flush()` (refusing if inside an active SQL transaction to avoid deadlocks).
- **`src/luagame.cpp` / `src/luaplayer.cpp`:** Exposed `Game.quarantinePlayer(guid, stage[, commitUnknown])`, `Game.isPlayerQuarantined(guid)`, and `player:quarantinePersistence(stage[, commitUnknown])`, reusing `g_saveManager.quarantinePlayer` and `g_saveManager.hasFailedRecovery` without introducing any parallel quarantine system.
- **`data/scripts/network/proficiency/proficiency.lua`:**
  - Replaced the bare counter with `persistenceTrackers[guid][itemId]` tracking `latestSeq`, `confirmedSeq`, immutable `latestSnapshot`, per-dispatch `activeDispatches[dispatchId] = { seq, dispatchedAt }`, `retryCount`, `retryEvent`, and `exhausted`, bounded by `MAX_TRACKED_PERSISTENCE_ENTRIES = 1024`.
  - Clearly distinguishes **accepted** (dispatched to `DatabaseTasks`), **executed/failed** (retains `latestSnapshot` and schedules bounded exponential-backoff offline retry `2s -> 4s -> 8s -> 16s -> 32s`, max `5` attempts, without retrying obsolete `sentSeq < latestSeq` writes), and **confirmed** (`confirmedSeq >= latestSeq` and `activeCount == 0`, only then evicting the tracker).
  - Preserves failed synchronous and asynchronous logout saves outside `playerCache[guid]`, overlays any unconfirmed state (`confirmedSeq < latestSeq`) on `loadProfile(player)`, and quarantines the GUID via `Game.quarantinePlayer` if all bounded retries exhaust.
  - When `db.asyncQuery` returns `false`, drains `db.flushAsyncTasks()` before running the synchronous `db.query` fallback so synchronous writes can never be overtaken by draining older async tasks.
  - Registers `WeaponProficiencySave` (`onSave`) and `WeaponProficiencyShutdown` (`onShutdown`), which calls `db.flushAsyncTasks()` before synchronously persisting all dirty online profiles and unconfirmed offline snapshots (quarantining any GUID that still fails on shutdown).
  - Adds a 30-second lost-callback watchdog (`IN_FLIGHT_TIMEOUT_MS = 30000`) pruning timed-out dispatches safely via unique `dispatchId` so a dropped callback can never wedge `maximiseSlot` permanently.
  - **Quarantine Protection (Greptile P1 / CodeRabbit Major):** `cancelPendingPersistenceForQuarantinedGuid(guid)` stops pending `saveEvent` and `retryEvent` timers, clears cached dirty entries, and prevents `queueSave`, `flushProfile`, `saveState`, `dispatchTrackedSave`, `onSave`, and `onShutdown` from writing stale pre-commit proficiency state for any quarantined GUID (including after an `indeterminate` Lunar Orb commit).

### 3.2 Rollback Verification & SaveManager Quarantine Integration
- **`data/lib/core/forge_transactions.lua`:**
  - Every rollback path in `convertDustToSlivers`, `convertSliversToCores`, and `increaseDustLimit` (operation failure, callback exception, postcondition mismatch, and non-quarantined persistence rejection) executes inside `pcall`, verifies exact final storage and inventory counts against pre-operation snapshots, and immediately quarantines the character via `player:quarantinePersistence` / `Game.quarantinePlayer` if recovery is incomplete—returning `false, "rollback_failed", { rollbackOk = false, quarantined = true }`.
  - Indeterminate `SaveManager` quarantines (`commitUnknown = true`) never refund or roll back RAM, preventing duplicate grants or refunds.
- **`data/scripts/actions/systems/forge.lua` & `data/scripts/network/forge/forge.lua`:**
  - Updated `getForgeConversionErrorMessage` and `getNetworkConvertError` so `reason == "rollback_failed"` or `details.rollbackOk == false` always displays an honest isolation/incomplete-recovery message and never claims resources were cleanly restored or cancelled.

### 3.3 C++ Exact Inventory Delivery, `remainderCount`-Aware Rollback, Safe Trade, and Snapshot Deduplication
- **`src/game.cpp` / `src/game.h`:**
  - `Game::internalAddItem`: Tracks `unmerged = item->getItemCount() - m` in addition to recursive `subRemainder`, guaranteeing mathematical conservation across every stack-merge branch.
  - `internalPlayerAddItemCore`: Separates single-item rollback snapshotting from multi-batch `Game::internalPlayerAddItemsExact`, eliminating repeated full-inventory scans (`O(1)` snapshot per exact delivery instead of `O(batches * inventory)`).
  - `Game::internalPlayerAddItem` & `Game::internalPlayerAddItemsExact`: Verify both `rollbackPlayerInventoryAdditions` return value and exact post-rollback count (`beforeCount`), refresh weight/stats, refuse quarantined players in exact APIs, and quarantine via `quarantinePlayerForRollbackFailure` on any incomplete rollback.
  - `Game::internalPlayerExchangeItemsExact`:
    - Refuses quarantined players and skips items/containers locked in an active safe trade (`isItemExcludedByActiveTrade`), applied equally to managed-container routing (`depositItemInManagedContainers`).
    - Replaces raw `Cylinder* parent` with `bool parentIsPlayer` + `std::weak_ptr<Container> parentContainer` to eliminate dangling parent pointers across callbacks.
    - Keeps `slice.backupClone` immutable (preserving charges, actionId, description, subtype, tier, and custom attributes) and clones fresh items for each restore attempt.
    - Uses the **6-argument** `internalAddItem(..., FLAG_NOLIMIT, false, remainder)` for both original-parent and general-inventory fallback attempts: if `RETURNVALUE_NOERROR` returns `remainder > 0`, advances `pendingRestore = remainder` (never treating partial recovery as complete, never duplicating already-restored units, and never dropping on the ground).
    - Verifies partial-stack `updateThing` counts, refreshes `updateInventoryWeight()` + `sendStats()`, asserts exact final inventory counts for both `removeItemId` and `addItemId`, and immediately quarantines via `SaveManager` on any unrecovered remainder or count mismatch.
- **`src/player.cpp`:** Preserves `Player::queryMaxCount` trade exclusion + capacity enforcement and `Player::queryDestination` slot-index off-by-one + non-stackable traded-container fixes.

### 3.4 Durable Atomic Lunar Ascension Orb Store Purchase & Proficiency Commit
- Unchanged from the verified single-transaction InnoDB design:
  - `StoreRepository::purchaseLunarAscensionOrb` (`accounts.tibia_coins` debit + `player_storage` key `90760` cap check & credit + `shop_history` insert in one transaction).
  - `IOLoginData::consumeLunarAscensionOrbForProficiency` (`player_storage` key `90760` `FOR UPDATE` debit + `player_weapon_proficiency` upsert in one transaction).
  - `STORAGE_LUNAR_ASCENSION_ORBS` (`90760`) excluded from `IOLoginData::savePlayerQueries` so periodic/async/WAL player saves can never overwrite transactional Orb commits.

---

## 4. Modified and Added Files

| File | Summary of Changes |
| :--- | :--- |
| `src/enums.h` | Defined `STORAGE_LUNAR_ASCENSION_ORBS` (`90760`) and `MAX_LUNAR_ASCENSION_ORBS` (`1'000'000`). |
| `src/game.h`, `src/game.cpp` | Fixed `internalAddItem` remainder conservation; fixed `internalPlayerAddItem` `dropOnMap == false` rollback & quarantine; added `internalPlayerAddItemCore` single-snapshot path, `internalPlayerAddItemsExact`, `internalPlayerExchangeItemsExact` (`weak_ptr` parent, safe-trade exclusion, 6-arg `remainderCount`-checked `restoreRemovals`, quarantine on incomplete rollback), and safe-trade guard in `depositItemInManagedContainers`. |
| `src/player.cpp` | Fixed `Player::queryMaxCount` (trade exclusion + free capacity limit) and `Player::queryDestination` (slot index off-by-one + non-stackable traded container exclusion). |
| `src/iologindata.h`, `src/iologindata.cpp` | Excluded key `90760` from `savePlayerQueries`; added atomic `consumeLunarAscensionOrbForProficiency`. |
| `src/store/store_repository.h`, `src/store/store_repository.cpp`, `src/store/store_service.cpp` | Single-transaction `purchaseLunarAscensionOrb`, AstraClient/FonticakClient eligibility, quarantine enforcement. |
| `src/luascript.h`, `src/luascript.cpp` | Returned boolean task-acceptance from `db.asyncQuery`; added `db.flushAsyncTasks()`. |
| `src/luaplayer.cpp`, `src/luagame.cpp` | Bound `player:addItemExact`, `player:exchangeItemsExact`, `player:isPersistenceQuarantined`, `player:quarantinePersistence`, `player:consumeLunarAscensionOrbForProficiency`, `Game.quarantinePlayer`, and `Game.isPlayerQuarantined`. |
| `data/lib/core/forge_transactions.lua`, `data/lib/core/core.lua` | Shared transactional Forge conversions and Dust limit upgrades with post-rollback invariant verification and `SaveManager` quarantine integration. |
| `data/scripts/actions/systems/forge.lua`, `data/scripts/network/forge/forge.lua` | Unified conversions on `ForgeTransactions` with accurate incomplete-rollback/quarantine error reporting. |
| `data/scripts/network/proficiency/proficiency.lua` | Confirmed-state tracker (`latestSeq`/`confirmedSeq`), post-logout offline bounded retries, shutdown/save GlobalEvents with `db.flushAsyncTasks()` drain, 30s lost-callback watchdog, quarantined-GUID save cancellation, atomic Orb `maximiseSlot`. |
| `src/tests/test_forge_inventory_safety.cpp` | C++ unit suite covering partial stacks, full bags, capacity limits, trade-locked bags/stacks (insertion + exchange), `RETURNVALUE_NOERROR` with `remainderCount > 0` partial restore & quarantine, incomplete add-rollback quarantine, and attribute/charge preservation on rollback. |
| `src/tests/test_lunar_orb_transactions_db.cpp`, `src/tests/CMakeLists.txt`, `src/tests/test_store_service.cpp` | Real MariaDB integration suite covering atomic Store checkout, trigger-injected rollbacks, cap enforcement, crash reload + `SaveManager` non-overwrite, atomic Orb consume, real `DatabaseTasks::flush()` ordering + shutdown rejection, and `SaveManager` quarantine integration. |
| `.github/tests/forge_proficiency_transactions.lua`, `.github/workflows/lua-check.yml` | Comprehensive Lua regression suite wired into CI covering Forge conversions, Dust limit rollback, callback exceptions, incomplete-rollback quarantine, post-logout async & sync save recovery, retry exhaustion quarantine, lost-callback watchdog, shutdown drain, indeterminate-commit quarantine cancellation, and PR #331 gameplay invariants. |

---

## 5. Atomicity Guarantees

- **Forge Conversions & Dust Limit Upgrades:** Per-character shared lock across TalkAction and Network entry points; all-or-nothing C++ inventory operations (`dropOnMap = false`); post-rollback invariant verification; unified `SaveManager` WAL persistence (`player:saveAsync()`); immediate `SaveManager` quarantine if any rollback fails so corrupted RAM can neither persist nor accept further economic actions.
- **Lunar Ascension Orb Checkout & Consumption:** Single InnoDB transactions (`accounts.tibia_coins` + `player_storage(90760)` + `shop_history`; `player_storage(90760)` + `player_weapon_proficiency`), with key `90760` excluded from `savePlayerQueries`.
- **Weapon Proficiency Async/Sync Ordering:** Strict separation of accepted vs. executed vs. confirmed revisions; `maximiseSlot` refuses in-flight weapons; `db.flushAsyncTasks()` drains older `DatabaseTasks` before any shutdown/rejected-worker synchronous write; quarantined players (including indeterminate Orb commits) immediately cancel all pending proficiency timers and reject subsequent writes.

---

## 6. Performance Impact

- **Hot Path (`dropOnMap == true`):** Zero inventory snapshotting, zero extra SQL queries, zero extra locks.
- **Multi-Batch Exact Delivery (`internalPlayerAddItemsExact`):** Reduced from `O(batches * inventory_size)` scans to a single `O(inventory_size)` snapshot per call via `internalPlayerAddItemCore`.
- **Synchronous WAL Cost of `player:saveAsync()`:** `SaveManager::savePlayer` writes a compact `player_save_async_pending` WAL transaction synchronously on the dispatcher thread before dispatching the full multi-table player flush to `g_threadPool` (with built-in query-equality deduplication and per-GUID coalescing). In Forge conversions, `player:saveAsync()` is invoked **only** on successful, discrete user-triggered conversions—never on failed attempts and never on combat/movement hot paths—preserving crash durability without degrading server tick throughput.
- **Bounded Memory & Retries:** `persistenceTrackers` removes confirmed entries immediately upon confirmation, caps offline retries at `MAX_SAVE_RETRIES = 5` with exponential backoff (`2s`–`32s`), quarantines exhausted GUIDs, and bounds table growth via `MAX_TRACKED_PERSISTENCE_ENTRIES = 1024`.
- **Zero Blocking on Normal Gameplay:** `db.flushAsyncTasks()` is invoked exclusively on `DatabaseTasks` rejection (worker stopped) or server `onShutdown`, never during regular online gameplay.

---

## 7. Executed Tests and Validation Results

Before implementing the PR #355 hardening fixes, the newly added Lua failure tests were executed against commit `a93bf5f0` and confirmed to fail on the unquarantined incomplete rollback (`line 423`), proving reproduction prior to remediation.

All checks below were executed after the final hardening changes in WSL2 Ubuntu 24.04 (`g++ 13.3.0`, `CMake 3.28.3`, `Ninja`, `Lua 5.5`, disposable `MariaDB`) via `./build.sh --non-interactive --skip-deps --profile balanced`:

| Suite / Check | Result | Scope Verified |
| :--- | :--- | :--- |
| `tfs` engine build (`-Werror -Wall -Wextra -pedantic`) | **Passed** | Full engine compilation and linking with zero warnings/errors (`ldd` clean). |
| Repository Invariants (`check_source_list_parity`, `check_manual_delete`, `check_shared_get_escapes`, `check_protocolgame_handshake`, `check_shop_podium_protocol`) | **Passed (5/5)** | CMake/`vc18` parity, no manual `delete`, no unsafe `.get()` escapes, protocol contracts. |
| `test_forge_inventory_safety` | **Passed** | Full inventory, partial stacks, multi-stack merge, capacity enforcement, legacy `dropOnMap=true`, trade-locked bag/item exclusion (insert + exchange), `RETURNVALUE_NOERROR` + `remainderCount=40` partial restore (exact 40-unit fallback + unrecoverable quarantine), incomplete add-rollback quarantine, non-stackable chargeable relic attribute/actionId/description/charges preservation. |
| `test_lunar_orb_transactions_db` (real disposable MariaDB) | **Passed** | Repeated purchases, insufficient coins, trigger-injected `shop_history`/`player_storage`/`player_weapon_proficiency` rollbacks, cap enforcement, crash reload + `SaveManager` non-overwrite of key `90760`, atomic Orb consume, real `DatabaseTasks::flush()` ordering + shutdown rejection, `SaveManager` quarantine integration. Also verified clean CTest `Skipped` (exit `77`) without `TFS_TEST_DB_NAME`. |
| `test_market_delivery_db` (real disposable MariaDB) | **Passed** | Full regression of `SaveManager`, WAL recovery, `db_version == 71`, quarantine, and atomic Market delivery. |
| C++ Regression Suites (`test_loot_highlight_lifecycle`, `test_market_delivery`, `test_storage_maps`, `test_store_service`, `test_lua_callback_contract`, `test_database_task_rejection`, `test_item_lifetime`) | **Passed (7/7)** | Zero regressions across Loot, Market, Storage, Store, Lua callbacks, `DatabaseTasks`, and Item lifetime. |
| `luac -p` across `config.lua.dist` + all 4,296 `data/**/*.lua` files | **Passed** | Complete Lua 5.5 syntax validation. |
| `.github/tests/forge_proficiency_transactions.lua` | **Passed** | Forge TalkAction & Network conversions, Dust limit rollback, callback exceptions, incomplete-rollback quarantine (`1i`–`1l`), post-logout async & sync save recovery (`2i`–`2j`), bounded retry exhaustion quarantine (`2k`), lost-callback 30s watchdog (`2l`), shutdown drain (`2m`), indeterminate-commit quarantine cancellation (`2n`), Influenced 270s spawn & summon attribution. |
| Existing Lua Regression Suites (`market_save_regressions.lua`, `bestiary_kill_cache.lua`, `npc_travel_keywords.lua`, `npc_conversation_timeout.lua`, `tools/test_step_tile_callbacks.lua`, `src/tests/test_sound_port.lua`) | **Passed (6/6)** | Zero regressions across Market, Bestiary, NPCs, Step-Tile callbacks, and Sound registration. |
| XML Validation (`data/store/gamestore.xml`) | **Passed** | Well-formed Store catalog XML. |
| GitHub Actions CI on PR #355 (`a93bf5f0`) | **Passed** | Clang Ubuntu, GCC Ubuntu, Windows MSVC, Docker, Lua syntax/lint/format checks all green prior to this hardening commit; will re-run automatically on push. |

> **Note on local lint/formatting tools:** `clang-format`, `luacheck`, and `lua-format` are not installed in the local WSL2 environment; whitespace and style were verified via `git diff --check` and manual inspection, and GitHub Actions CI runs `luacheck` and `lua-format` on PR #355.

---

## 8. Limitations, Remaining Risks, and Follow-Up Items

1. **AstraClient Price Synchronization (External Repository):**
   - AstraClient client source code is outside this repository. Verify in the AstraClient repository that UI displays match PR #331 server values (`325` Dust cap; `250` / `325` / `<= 325` / `250` Weapon Proficiency Dust costs).
2. **Process Crash (SIGKILL/Power Loss) During Unconfirmed Proficiency Async Window:**
   - Offline retry tracking (`persistenceTrackers`) recovers from transient database failures, logout, relogin, and graceful shutdown (`onShutdown` + `db.flushAsyncTasks()`). An abrupt process kill (`SIGKILL`) occurring between a Lua XP tick and `DatabaseTasks` execution can still lose up to `SAVE_DELAY_MS` (5 seconds) of unqueued/in-flight XP (Lunar Ascension Orb purchases and rank-10 upgrades are unaffected because they commit synchronously in InnoDB transactions).
3. **Synchronous DB Round-Trips for Orb Checkout / Maximise & WAL:**
   - `StoreRepository::purchaseLunarAscensionOrb`, `IOLoginData::consumeLunarAscensionOrbForProficiency`, and `SaveManager::savePendingFlushToDB` execute short primary-key transactions synchronously on the dispatcher thread to uphold strict atomicity and crash durability.
4. **Non-Transactional Forge History Logging:**
   - `player_forge_history` writes remain best-effort after successful conversions (with a player warning on failure) so auxiliary history errors never roll back a valid conversion.
