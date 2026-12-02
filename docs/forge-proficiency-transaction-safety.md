# Forge & Weapon Proficiency Transaction Safety — Technical Review and Remediation

**Base Reference:** PR [#331](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/331) (`main` merge commit `1d69fc63`)  
**Target Branch:** `fix/forge-proficiency-transaction-safety`  
**Engine:** TFS 1.8 Downgrade 8.60 (C++23 / Lua 5.5 / MariaDB / AstraClient)

---

## 1. Confirmed Issues

Deep review of PR #331, automated review findings (Sourcery and CodeRabbit), and engine source code confirmed the following production-impacting defects:

1. **Non-atomic Forge conversions (TalkAction & Network Protocol):**
   - `data/scripts/actions/systems/forge.lua` (`/forge dust`, `/forge sliver`) and `data/scripts/network/forge/forge.lua` (`REQUEST_CONVERT` actions `2` and `3`) implemented divergent, non-transactional conversion paths.
   - `/forge` relied on `player:addItem(id, count, false)` and inspected the returned `Item` count to infer integral delivery, which failed to detect partial merges, floor drops, or stack splits and could leave players with duplicated or missing resources if rollback failed.
   - Network conversions debited Dust or Slivers before delivery, used `player:addItem` with default `canDropOnMap = true` (silently dropping overflow on the ground or losing items on failure), did not share a per-player lock with `/forge`, and did not flush player state through a consistent persistence path.
2. **C++ partial stack insertion & floor-drop bug (`dropOnMap == false`):**
   - `Game::internalPlayerAddItem` (`src/game.cpp`) unconditionally dropped non-zero `remainderCount` onto `player->getTile()` even when `dropOnMap == false` and returned `RETURNVALUE_NOERROR`, violating the contract expected by Lua `player:addItem(..., false)` and C++ callers requiring all-or-nothing inventory delivery.
   - `Game::internalAddItem` (`src/game.cpp`) recursively invoked the 5-argument overload instead of forwarding `subRemainder` into the 6-argument overload, silently losing nested remainders across multiple partial stacks, and truncated `count` with `static_cast<uint8_t>` instead of `uint16_t`.
   - `Player::queryMaxCount` (`src/player.cpp`) did not exclude items/containers locked in an active safe trade (`tradeItem`) and did not bound `maxQueryCount` by the player's free capacity.
   - `Player::queryDestination` (`src/player.cpp`) contained a slot-index off-by-one bug: skipping `tradeItem` or `item` inside container iteration skipped `n++`, causing `Container::queryAdd(index, ...)` to inspect the wrong slot and `n < tmpContainer->capacity()` to misreport full containers as having room. Non-stackable container traversal also failed to skip traded sub-containers.
3. **Unchecked Dust limit increase (`action == 4`):**
   - `data/scripts/network/forge/forge.lua` debited Forge Dust before executing `player:setStorageValue(FORGE_STORAGE.dustLimit, limit + 1)` without checking its boolean return value, leaving Dust permanently deducted if the storage update failed or threw inside an `onUpdateStorage` callback.
4. **Non-durable Lunar Ascension Orb Store purchase (CodeRabbit `#discussion_r4315903610`):**
   - `StoreService::purchase` (`src/store/store_service.cpp`) debited `accounts.tibia_coins` synchronously in SQL, then credited `PlayerStorageKeys.lunarAscensionOrbs` (`90760`) only in RAM via the Lua `StoreDeliverLuaOffer` callback (`data/scripts/network/proficiency/proficiency.lua`).
   - A server crash, restart, or failed player save before the next `SaveManager` flush permanently lost the player's Tibia Coins without delivering the Orb. Conversely, relying solely on `player:save()` would not be atomic with the prior `AccountCoins::debit` and would risk stale asynchronous save snapshots overwriting newer Orb balances.
5. **Split persistence and stale async overwrites on Lunar Ascension Orb consumption (CodeRabbit `#discussion_r4315903617`):**
   - `maximiseSlot` (`data/scripts/network/proficiency/proficiency.lua`) decremented `PlayerStorageKeys.lunarAscensionOrbs` in RAM storage, then mutated the proficiency cache and persisted `player_weapon_proficiency` separately via `queueSave` -> `db.asyncQuery`.
   - A crash or failed async write could consume the Orb without saving the rank-10 upgrade, or persist the rank-10 upgrade without saving the Orb debit.
   - Furthermore, any previously queued `db.asyncQuery` write for the same `(player_id, item_id)` running on the separate `DatabaseTasks` worker connection could execute after a synchronous commit and overwrite newer proficiency state, and `db.asyncQuery` did not report rejection to Lua during worker shutdown.

---

## 2. Root Cause Analysis

| Subsystem | Root Cause |
| :--- | :--- |
| **C++ Inventory Delivery** | `Game::internalPlayerAddItem` ignored `dropOnMap` when handling `remainderCount != 0`; `Game::internalAddItem` discarded nested `subRemainder` on recursive merge and narrowed count to `uint8_t`; `Player::queryMaxCount` omitted trade exclusions and free capacity checks; `Player::queryDestination` failed to advance slot index `n` on `continue`. |
| **Forge Conversions & Dust Limit** | Logic was duplicated across TalkAction and Network scripts with inconsistent lock scopes, `canDropOnMap = true` defaults, unchecked `setStorageValue` returns, and rollback paths vulnerable to re-entrant `Creature::setStorageValue` -> `eventCreatureOnUpdateStorage` callbacks. |
| **Orb Store Purchase** | Two-phase split across immediate SQL coin debit (`accounts.tibia_coins`) and deferred in-memory storage mutation (`player_storage` flushed asynchronously by `SaveManager`). |
| **Orb Consumption & Proficiency Save** | Storage (`player_storage`) and proficiency rows (`player_weapon_proficiency`) were persisted through completely separate pipelines (deferred `SaveManager` vs. asynchronous `DatabaseTasks` FIFO worker on an independent MySQL connection), with no shared transaction and no coordination against in-flight async writes. |

---

## 3. Implemented Solutions

### 3.1 C++ Partial Insertion Safety & Exact Inventory APIs

- **`src/game.cpp` / `src/game.h`:**
  - `Game::internalAddItem`: Resets `remainderCount = 0` on entry, casts remainder count to `uint16_t`, and forwards `subRemainder` through the recursive 6-argument `internalAddItem` call so nested remainders propagate accurately.
  - `Game::internalPlayerAddItem`: Captures an inventory item-count snapshot when `!dropOnMap && item->isStackable()`. If managed loot routing (`internalCollectManagedItems`) leaves a remainder, it retries general player inventory first. If `remainderCount != 0` remains and `!dropOnMap`, it **never drops items on `player->getTile()`**, rolls back all partial stack merges via `rollbackPlayerInventoryAdditions`, and returns `RETURNVALUE_NOTENOUGHROOM`. Legacy `dropOnMap == true` floor-drop behavior is preserved (with null-tile safety).
  - Added `Game::internalPlayerAddItemsExact(Player*, uint16_t itemId, uint32_t count, int32_t subType = -1)`: Pre-validates exact room and capacity via `Player::queryMaxCount`, captures a pre-snapshot, adds all batches with `dropOnMap = false`, verifies exact post-count delta, and rolls back completely on any failure.
  - Added `Game::internalPlayerExchangeItemsExact(Player*, removeItemId, removeCount, addItemId, addCount, removeSubType, addSubType)`: Plans exact removable slices (cloning backups before mutation), executes removals so freed slots and capacity become available for the reward (e.g., converting a single full-bag stack of 50 Slivers into 1 Exalted Core), delivers via `internalPlayerAddItemsExact`, and restores exact removed slices (including container weight and client stats via `postAddNotification` + `updateInventoryWeight()` / `sendStats()`) if delivery fails.
- **`src/player.cpp`:**
  - `Player::queryMaxCount`: Excludes `tradeItem` (both top-level and inside containers) to match `Player::queryDestination`, passes bounded `probeCount`, and enforces free capacity (`getFreeCapacity() / unitWeight`), returning `RETURNVALUE_NOTENOUGHCAPACITY` vs. `RETURNVALUE_NOTENOUGHROOM`.
  - `Player::queryDestination`: Fixes the container slot index off-by-one (`const uint32_t slotIndex = n++;` before `continue`) and skips `tradeItem` in non-stackable sub-container traversal.
- **`src/luaplayer.cpp`:**
  - Exposed `player:addItemExact(itemId, count[, subType])`, `player:exchangeItemsExact(removeItemId, removeCount, addItemId, addCount[, removeSubType, addSubType])`, `player:isPersistenceQuarantined()`, and `player:consumeLunarAscensionOrbForProficiency(itemId, experience, perks, modifiers)`.

### 3.2 Shared Transactional Forge Conversions & Dust Limit Hardening

- **`data/lib/core/forge_transactions.lua` (loaded in `data/lib/core/core.lua`):**
  - Centralizes `convertDustToSlivers`, `convertSliversToCores`, `increaseDustLimit`, and a shared per-player re-entrancy lock (`withPlayerLock` / `clearPlayerLock`) used by both `/forge` TalkAction and the Forge network protocol handler.
  - Rejects operations when the player is persistence-quarantined.
  - Uses `player:addItemExact` for Dust -> Slivers and `player:exchangeItemsExact` for Slivers -> Exalted Cores, verifies postconditions, and executes unconditional `pcall`-guarded rollback even if an `onUpdateStorage` callback throws after mutating storage.
  - Verifies `setStorageValue` return values on both Dust debit and Dust limit update (`action == 4`), restoring Dust if the limit update fails.
  - Persists Forge mutations via `player:saveAsync()`, rolling back if persistence is rejected without quarantine, and syncs Dust, Dust Limit (`0xEE/23`, `0xEE/88`), and Forge UI without duplicate refresh packets.
- **`data/scripts/actions/systems/forge.lua` & `data/scripts/network/forge/forge.lua`:**
  - Migrated `/forge dust`, `/forge sliver`, and network `REQUEST_CONVERT` actions `2`, `3`, and `4` onto `ForgeTransactions`.
  - Hardened `Player:removeForgeDust` against invalid amounts and persistence quarantine.
  - Kept all existing Forge constants untouched (60 Dust -> 3 Slivers, 50 Slivers -> 1 Exalted Core, default Dust limit 100, maximum Dust limit 325).

### 3.3 Durable Atomic Lunar Ascension Orb Store Purchase

- **`src/enums.h`:** Added `STORAGE_LUNAR_ASCENSION_ORBS = 90760` and `MAX_LUNAR_ASCENSION_ORBS = 1'000'000`.
- **`src/store/store_repository.h` / `src/store/store_repository.cpp`:**
  - Implemented `StoreRepository::purchaseLunarAscensionOrb` executing inside a single `DBTransaction` (with bounded deadlock retries):
    1. `UPDATE accounts SET tibia_coins = tibia_coins - price WHERE id = ? AND tibia_coins >= ?`
    2. `SELECT value FROM player_storage WHERE player_id = ? AND key = 90760 FOR UPDATE` and cap enforcement (`<= MAX_LUNAR_ASCENSION_ORBS`)
    3. `INSERT INTO player_storage ... ON DUPLICATE KEY UPDATE value = VALUES(value)`
    4. `INSERT INTO shop_history ...`
  - Returns an explicit 5-state outcome (`Committed`, `InsufficientCoins`, `BalanceFull`, `DatabaseError`, `Indeterminate`). Never retries an indeterminate commit acknowledgement.
- **`src/store/store_service.cpp`:**
  - Rejects purchases from persistence-quarantined players.
  - Routes `StoreOfferType::LunarAscensionOrb` (AstraClient/FonticakClient, `value == 1`) directly through `StoreRepository::purchaseLunarAscensionOrb`, syncs RAM via `player.loadStorageValue` (without marking dirty), sends the `0xEE / 73` balance packet, and quarantines the player via `g_saveManager.quarantinePlayer(..., true)` on `Indeterminate`.
  - Blocks non-transactional delivery in `StoreService::deliverOffer`.
- **`src/iologindata.cpp`:**
  - Excludes `STORAGE_LUNAR_ASCENSION_ORBS` (`90760`) from `savePlayerQueries` (`DELETE` and `INSERT ... ON DUPLICATE KEY UPDATE` on `player_storage`), guaranteeing periodic, logout, async, or WAL player saves can **never** overwrite or delete a transactionally committed Orb balance. Login continues loading key `90760` via `loadStorageValue`.

### 3.4 Atomic Orb Consumption & Async Proficiency Write Coordination

- **`src/iologindata.h` / `src/iologindata.cpp`:**
  - Implemented `IOLoginData::consumeLunarAscensionOrbForProficiency`: single `DBTransaction` with deadlock retries that locks `player_storage (player_id, 90760) FOR UPDATE`, verifies `value >= 1`, decrements `value = value - 1`, and upserts `player_weapon_proficiency` (`experience`, `perks`, `modifiers`) atomically. Returns `Committed`, `InsufficientOrbs`, `DatabaseError`, or `Indeterminate`.
- **`src/luascript.cpp`:**
  - Updated `db.asyncQuery` (`LuaScriptInterface::luaDatabaseAsyncExecute`) to return a boolean indicating whether `DatabaseTasks` accepted the task.
- **`data/scripts/network/proficiency/proficiency.lua`:**
  - Removed the legacy RAM-only `StoreDeliverLuaOffer` wrapper.
  - Added per-`(guid, itemId)` in-flight async save tracking (`inFlightAsyncSavesByGuid` and `pendingAsyncStatesByGuid`) and per-player `proficiencyLocks`.
  - `saveState` tracks async callbacks, re-marks dirty on failure, and falls back to synchronous `db.query` if `db.asyncQuery` returns `false` (e.g., during server shutdown).
  - `loadProfile` overlays draining async states so rapid logout/relogin never hydrates stale DB rows.
  - `System.clearPlayerCache` flushes synchronously on logout when no async save is in flight for a weapon, or preserves strict FIFO ordering on the `DatabaseTasks` worker otherwise.
  - `maximiseSlot` rejects quarantined players, concurrent operations, and weapons with in-flight async saves; builds candidate modifiers without mutating the in-memory cache beforehand; invokes `player:consumeLunarAscensionOrbForProficiency`; and only updates the in-memory cache, spell augments, and client UI after durable commit.
  - Sends the authoritative Lunar Ascension Orb balance (`0xEE / 73`) on login, and preserves all PR #331 costs and limits (250 first modify, 325 second modify, refinement capped at 325, 250 reshape, max rank 10).

---

## 4. Modified and Added Files

| File | Summary of Changes |
| :--- | :--- |
| `src/enums.h` | Defined `STORAGE_LUNAR_ASCENSION_ORBS` (`90760`) and `MAX_LUNAR_ASCENSION_ORBS` (`1'000'000`). |
| `src/game.h`, `src/game.cpp` | Fixed `internalAddItem` recursive remainder propagation & `uint16_t` cast; fixed `internalPlayerAddItem` `dropOnMap == false` rollback; added `internalPlayerAddItemsExact` and `internalPlayerExchangeItemsExact`. |
| `src/player.cpp` | Fixed `Player::queryMaxCount` (trade exclusion + free capacity limit) and `Player::queryDestination` (slot index off-by-one + non-stackable traded container exclusion). |
| `src/iologindata.h`, `src/iologindata.cpp` | Excluded key `90760` from `savePlayerQueries`; added atomic `consumeLunarAscensionOrbForProficiency`. |
| `src/store/store_repository.h`, `src/store/store_repository.cpp` | Added single-transaction `purchaseLunarAscensionOrb`. |
| `src/store/store_service.cpp` | Routed `LunarAscensionOrb` checkout through `StoreRepository::purchaseLunarAscensionOrb` with quarantine and AstraClient checks. |
| `src/luaplayer.cpp` | Bound `addItemExact`, `exchangeItemsExact`, `isPersistenceQuarantined`, and `consumeLunarAscensionOrbForProficiency`. |
| `src/luascript.cpp` | Returned boolean task-acceptance result from `db.asyncQuery`. |
| `data/lib/core/forge_transactions.lua` | New shared transactional Forge conversion and Dust limit module. |
| `data/lib/core/core.lua` | Loaded `forge_transactions.lua` after `storages.lua`. |
| `data/scripts/actions/systems/forge.lua` | Migrated `/forge dust` and `/forge sliver` to `ForgeTransactions`; hardened `removeForgeDust`. |
| `data/scripts/network/forge/forge.lua` | Shared lock with `ForgeTransactions`; migrated `REQUEST_CONVERT` actions `2`, `3`, and `4`; exposed `CustomForge.invalidateCache`. |
| `data/scripts/network/proficiency/proficiency.lua` | Atomic `maximiseSlot` commit, async-save in-flight coordination, shutdown fallback, rapid relogin overlay, login balance sync. |
| `src/tests/test_forge_inventory_safety.cpp` | New C++ unit test suite covering partial stacks, full inventory, trade-locked bags, capacity limits, legacy floor drops, and exact item exchange rollback. |
| `src/tests/test_lunar_orb_transactions_db.cpp` | New real MariaDB integration test suite covering atomic Store checkout, trigger-injected SQL failures, cap enforcement, crash reload + `SaveManager` non-overwrite, and atomic Orb consume + proficiency rollback. |
| `src/tests/CMakeLists.txt`, `src/tests/test_store_service.cpp` | Registered `test_lunar_orb_transactions_db` (`SKIP_RETURN_CODE 77`, `RESOURCE_LOCK disposable_database`) and added `LunarAscensionOrb` enum roundtrip assertions. |
| `.github/tests/forge_proficiency_transactions.lua`, `.github/workflows/lua-check.yml` | New Lua regression suite wired into CI covering Forge conversions, Dust limit rollback, storage callback exceptions, quarantine/persistence failures, Proficiency Orb atomicity/async guard, and Influenced spawn interval/summon attribution preservation. |

---

## 5. Atomicity Guarantees

- **Forge Conversions (`Dust -> Slivers`, `Slivers -> Exalted Cores`, `Dust Limit +1`):**
  - Serialized per character via a shared re-entrancy lock across both TalkAction and network protocol entry points.
  - Inventory additions use `dropOnMap = false` with pre-check, snapshot, and post-count verification; exchanges capture exact removable slices so a failed delivery restores the exact pre-exchange stacks and player weight.
  - Both storage and inventory mutations are flushed together through `player:saveAsync()` (`SaveManager` single player transaction + WAL), with rollback if persistence is rejected while non-quarantined.
- **Lunar Ascension Orb Store Checkout:**
  - Coin debit (`accounts.tibia_coins`), Orb credit (`player_storage`), and `shop_history` insertion commit or roll back as a single InnoDB transaction.
  - Exclusion of key `90760` from `IOLoginData::savePlayerQueries` guarantees asynchronous player saves can never revert a committed purchase or consume.
- **Lunar Ascension Orb Consumption + Weapon Proficiency Rank 10:**
  - Orb decrement (`player_storage`) and rank-10 persistence (`player_weapon_proficiency`) commit or roll back as a single InnoDB transaction.
  - Blocking `maximiseSlot` while an asynchronous `DatabaseTasks` write is in flight for the same `(player_id, item_id)` guarantees no older async query can overwrite the newly committed rank-10 row.

---

## 6. Rollback and Recovery Strategies

1. **Inventory Partial-Merge Rollback:** `rollbackPlayerInventoryAdditions` trims newly merged stack deltas and removes newly created stacks when `dropOnMap == false` and any remainder occurs.
2. **Exact Slice Exchange Rollback:** `internalPlayerExchangeItemsExact` clones removed items prior to removal, restores partial stacks via `updateThing` + `postAddNotification` and full stacks via `FLAG_NOLIMIT`, and refreshes `updateInventoryWeight()` and `sendStats()`.
3. **Callback-Safe Lua Rollback:** `ForgeTransactions` checks actual current storage and item deltas unconditionally inside `pcall`-wrapped rollback steps, preventing leaked state if `eventCreatureOnUpdateStorage` raises an error after mutating `storageMap`.
4. **Indeterminate DB Commit Containment:** If a SQL `COMMIT` or `ROLLBACK` acknowledgement is lost (network drop or non-deadlock commit error), neither `purchaseLunarAscensionOrb` nor `consumeLunarAscensionOrbForProficiency` retries blindly; instead, the character is immediately placed under `g_saveManager.quarantinePlayer(..., true)` so no stale RAM snapshot can overwrite the database and the player must reconnect to load authoritative DB state.
5. **Shutdown / Worker Rejection Recovery:** When `db.asyncQuery` returns `false` (worker stopped), `proficiency.lua` falls back immediately to synchronous `db.query` so unsaved proficiency progression is not silently dropped.

---

## 7. Performance Impact

- **Zero extra SQL on normal gameplay paths:** `STORAGE_LUNAR_ASCENSION_ORBS` is loaded as part of the existing login `player_storage` query and skipped by `savePlayerQueries`.
- **No unnecessary work on hot `dropOnMap == true` adds:** Inventory snapshotting in `Game::internalPlayerAddItem` runs only when `!dropOnMap && item->isStackable()`.
- **Bounded transactions, no artificial delays:** Store Orb purchases and Proficiency Orb upgrades are low-frequency, explicit user-initiated actions that execute short primary-key row-locked InnoDB transactions with standard `DBTransaction::TRANSACTION_MAX_ATTEMPTS` deadlock retries and zero sleeps or polling loops.
- **Reduced network chatter:** Passing `{ skipRefresh = true }` from `handleConvert` eliminates duplicate `RESPONSE_DATA` Forge refreshes while keeping UI Dust, Dust Limit, Slivers, and Exalted Cores fully synchronized.

---

## 8. Executed Tests and Validation Results

All checks below were executed locally in WSL2 Ubuntu 24.04 (`g++ 13.3.0`, `CMake 3.28.3`, `Ninja`, `Lua 5.5`, disposable `MariaDB`) via `./build.sh --non-interactive --skip-deps --profile balanced`:

| Suite / Check | Result | Scope Verified |
| :--- | :--- | :--- |
| `tfs` engine build (`-Werror -Wall -Wextra -pedantic`) | **Passed** | Full engine compilation and linking with zero warnings/errors (`ldd` clean). |
| `check_source_list_parity`, `check_manual_delete`, `check_shared_get_escapes`, `check_protocolgame_handshake`, `check_shop_podium_protocol` | **Passed (5/5)** | CMake/`vc18` parity, memory/ownership invariants, protocol contracts. |
| `test_forge_inventory_safety` | **Passed** | Full bag, nearly full stacks, multi-stack recursive merge, trade-locked bag exclusion, capacity limit (`RETURNVALUE_NOTENOUGHCAPACITY`), legacy `dropOnMap=true` floor drop, exact exchange slot-freeing & full-weight rollback. |
| `test_lunar_orb_transactions_db` (real disposable MariaDB) | **Passed** | Repeated purchases, insufficient coins, trigger-injected `shop_history` & `player_storage` failures rolling back coins, max-balance cap enforcement, crash reload without `savePlayer`, `SaveManager` save snapshot non-overwrite of key `90760`, atomic Orb consume + rank-10 commit, trigger-injected `player_weapon_proficiency` failure rolling back Orb debit, repeated consume rejection. Also verified clean CTest `Skipped` (exit `77`) when `TFS_TEST_DB_NAME` is unset. |
| `test_market_delivery_db` (real disposable MariaDB) | **Passed** | Regression verification of `SaveManager`, `db_version == 71`, quarantine, and atomic delivery transactions. |
| `test_store_service`, `test_storage_maps`, `test_database_task_rejection`, `test_lua_callback_contract`, `test_item_lifetime` | **Passed (5/5)** | Store offer enum roundtrip, storage dirty tracking, `DatabaseTasks` rejection semantics, Lua callback safety, item lifetime regressions. |
| `luac -p` across `config.lua.dist` + all 4,296 `data/**/*.lua` files | **Passed** | Full Lua syntax check. |
| `.github/tests/forge_proficiency_transactions.lua` | **Passed** | Shared lock, Dust->Sliver and Sliver->Core TalkAction & Network paths, Dust limit failure & rollback, `onUpdateStorage` callback exceptions, quarantine & `saveAsync` rejection rollback, Proficiency Orb atomicity, in-flight async guard, rapid relogin overlay, shutdown sync fallback, PR #331 Influenced 270s spawn interval & summon attribution checks. |
| Existing Lua regression suites (`market_save_regressions.lua`, `npc_travel_keywords.lua`, `bestiary_kill_cache.lua`, `npc_conversation_timeout.lua`, `tools/test_step_tile_callbacks.lua`, `src/tests/test_sound_port.lua`) | **Passed (6/6)** | Zero regressions across existing Lua subsystems. |
| XML validation (`data/store/gamestore.xml`) | **Passed** | Well-formed Store catalog XML with Lunar Ascension Orb offer (`id=9301`, `price=100`, `value=1`). |

> **Note on local lint/formatting tools:** `clang-format`, `luacheck`, and `lua-format` were not installed in the local WSL2 environment, so formatting and lint hygiene were verified manually against repository conventions and `git diff --check`; GitHub Actions CI workflows will execute `luacheck` and formatting checks on the pull request.

---

## 9. Limitations, Remaining Risks, and Follow-Up Items

1. **AstraClient Price Synchronization (External Repository Follow-Up):**
   - The AstraClient client source code is not present in this repository (only server-side protocol helpers in `src/astraclient.h` and `data/lib/functions/astra_helper.lua`).
   - Verify in the AstraClient repository that client-side Forge Dust cap display (`325`) and Weapon Proficiency UI cost labels (`250` first modify, `325` second modify, refinement capped at `325`, `250` reshape) match the server-side values introduced in PR #331 so players never see mismatched prices before submitting requests.
2. **Synchronous DB Calls on Dispatcher for Orb Checkout / Maximise:**
   - `StoreRepository::purchaseLunarAscensionOrb` and `IOLoginData::consumeLunarAscensionOrbForProficiency` execute short primary-key transactions synchronously on the dispatcher thread (consistent with existing `AccountCoins::debit` and `StoreRepository::renameCharacter`). Under severe database latency spikes, these infrequent user-initiated transactions will wait for the DB round-trip rather than risking split-brain state.
3. **Non-Transactional Forge History Logging:**
   - `player_forge_history` entries in `data/scripts/network/forge/forge.lua` remain best-effort after a conversion succeeds (warning the player if history insertion fails) to avoid rolling back a legitimate conversion solely due to auxiliary history table errors.
4. **Lua Dust-Based Proficiency Operations (`modifySlot` / `refineSlot` / `reshapeSlot`):**
   - These operations consume Forge Dust (`player_storage`) rather than Lunar Ascension Orbs and continue using the existing `queueSave` persistence model (with hardened `removeForgeDust` quarantine and `setStorageValue` checks). Unifying Dust-based proficiency mutations into single-transaction SQL writes can be evaluated separately if desired.
