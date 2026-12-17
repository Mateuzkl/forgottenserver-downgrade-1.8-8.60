# TFS 1.8 (8.60 downgrade) — full engine performance audit

- **Baseline:** `main` at `e12b5461` ("[Experimental] Add Lua creature userdata cache (#360)").
- **Date:** 2026-12-17.
- **Environment:** WSL2 Ubuntu 24.04 on the developer workstation, `./build.sh` profiles from `AGENTS.md`, disposable MySQL 8 per run, never a production database.

Every number below was measured. Where a phase was not done, this report says so instead of estimating.

## 1. Summary

| PR | Area | Measured effect | State |
| --- | --- | --- | --- |
| [#362](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/362) | SQL / save WAL | On servers with `FOR UPDATE NOWAIT` (MySQL 8.0.1+, MariaDB 10.3+) the dispatcher no longer waits on the player's row locks during saves; a gap lock held by another client on the WAL table can still cost a wait capped at 1 s (the InnoDB minimum). Servers without NOWAIT keep the previous waiting behaviour. Durable save against a locked row: Busy in 2.2 ms instead of waiting. Slowest of 40 saves: 16.4 ms | open, review fixes pushed |
| [#363](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/363) | SQL / save cycle | WALs of a save cycle in one commit: 2318 ms → 188 ms (12.3×) for the test cycle | open, review fixes pushed |
| [#364](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/364) | Load testing | Protocol 8.60 load bot (login, walk, talk, XTEA/RSA) and a measured run script (CPU per thread, RSS, perf flamegraph) | open |
| [#365](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/365) | Monster AI | `Monster::onCreatureMove` 22.1% → 12.5% of samples. Friend revalidation 8.6% → 1.9% | open, review fixes pushed |
| [#366](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/366) | Network | Pooled `OutputMessage`: 2433 ns → 24 ns. `memset` 4.47% → 0.61%. RSS about 7 MB lower | open, review fix pushed |
| [#367](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/367) | Spectators | A step's spectators in one scan: about 36% less cycles gathering them | open |
| [#368](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/368) | Pathfinding | `getPathMatching` 7.00% → 0.99%. Search time 120–137 → 15–17 ms per 5 s. A* nodes about 25× fewer. Same results | open |

**Combined (#365–#368 together):** dispatcher CPU median 30.0% → 19.6% (−35%), process CPU 39.8% → 28.6%, cycles −26%, RSS about 6 MB lower. ASan + UBSan + LSan 79/79 with no reports (§5).

No PR was merged by the audit; merging is the maintainer's decision. Each PR description has the problem, root cause, tests, before/after numbers, risks and rollback.

## 2. Method

**Load scenario** (`tools/loadbot`, #364):
- 200 protocol-8.60 bots log in over 25 s, then walk and talk for 120 s.
- 2000 monsters are spawned around the bots by `load_scenario.lua`.
- Server: full-performance build (`-O3`, LTO, mimalloc, `-march=native`), as in production.

**Measurements:**
- CPU per thread from `/proc` over the steady-state window (≈95 s), RSS from `smaps_rollup`.
- `perf record -g` on the server for profiled runs, folded stacks, inclusive share per function.
- The server's own `[Perf]` metrics (path requests, nodes, tiles, timings).

**Comparisons:**
- Before/after binaries built from the same tree with the same profile.
- CPU runs alternate between main and the branch, without perf.
- WSL2 run-to-run CPU noise is several percentage points. Single-run CPU deltas are therefore not claimed; the profiles (share of samples per function, cycle counts) are the primary evidence.

**Allocator:** every binary measured here (baseline and branches) used glibc `malloc`, because `libmimalloc-dev` was not installed and the build fell back silently (§8). Comparisons are like for like, but absolute numbers with mimalloc will differ.

**Tests:**
- Every PR runs the full CTest suite without DB (79 targets, low-memory build). DB tests run against a disposable MySQL 8 instance.
- New tests were checked by mutation: the defect reintroduced makes them fail.

## 3. Baseline profile (`main`, 200 bots + 2000 monsters)

Process CPU 39.7%, dispatcher thread 29.7%. RSS 262 MB. 200/200 logins, 0 disconnects.

| Hotspot (inclusive share of samples) | Share | Addressed by |
| --- | --- | --- |
| `Map::moveCreature` | 36.2% | — (container) |
| `Monster::onCreatureMove` | 22.1% | #365 |
| `Map::getSpectatorsInternal` | 9.7% | #367 |
| `Monster::onCreatureLeave` | 9.6% | #365 |
| `Monster::pruneInvalidTargetState` | 8.6% | #365 |
| `Monster::goToFollowCreature` → `Map::getPathMatching` | 8.1% → 7.0% | #368 |
| `memset` (OutputMessage zero-fill) | 4.5% | #366 |
| `Monster::selectBlockerTarget` | 4.0% | not addressed |

## 4. Findings and fixes

### 4.1 SQL: dispatcher blocked by row locks during saves (#362, #363)

`player_save_async_pending` has a foreign key to `players`. An insert takes a shared lock on the player row. When a worker transaction held that row, a save on the dispatcher waited for `innodb_lock_wait_timeout`, freezing the game loop.

#362 fixes it this way:
- WAL writes run under READ COMMITTED (when the binlog format allows it) with the lock wait capped at 1 s.
- A `FOR UPDATE NOWAIT` probe answers "Busy" instead of waiting.
- An ordered per-player queue keeps saves in order.
- Unsaved snapshots go to `data/save-quarantine` instead of being lost on shutdown timeout.

The foreign key was kept on purpose: removing it is a schema decision left to the maintainer. The design and the database scenario tests are in `docs/audits/SAVE_MANAGER_DISPATCHER_WAL_BLOCKING.md` (in #362).

#363 writes all WALs of a save cycle in one transaction with savepoints.

### 4.2 Monster friend bookkeeping (#365)

- **Cause:** each move in view made each watching monster walk its whole `std::set<weak_ptr>` friend set linearly to remove one entry, then revalidate every friend (weak locks, `canSee`, `isFriend`). Every non-summon monster in view is a friend, so the cost was spectators × friends per move.
- **Fix:** keyed removal in O(log n). Friends are revalidated only on read (Lua) and on insert once the set has doubled (bounded at twice the valid size).
- **Profile:** `onCreatureMove` 22.06% → 12.47%. `pruneInvalidTargetState` 8.55% → 1.56%. `_Rb_tree_increment` 5.26% → 0.43%. Cycles in the window 144.2e9 → 110.9e9.

### 4.3 OutputMessage zero-fill (#366)

- **Cause:** every pooled `OutputMessage` value-initialized its 65,500-byte buffer, a 64 KB `memset` per message even for 8-byte packets.
- **Fix:** `OutputMessage` now leaves the buffer indeterminate. Every sent byte is written before sending (payload, headers, `0x33` XTEA padding). A test proves that frames built over a stale `0xA5` buffer are byte-for-byte equal to frames built over a zeroed one, for every alignment, with and without XTEA and checksum. The type is now non-movable.
- **Benchmark:** 2433 ns → 24.3 ns per pooled message.
- **Profile:** `memset` 4.47% → 0.61%.
- **RSS:** lower in all 3 pairs.

Protocol bytes are unchanged.

### 4.4 Spectators of a step (#367)

- **Cause:** `Map::moveCreature` ran two multifloor queries (old and new position) and merged them with `sort` + `unique`.
- **Fix:** one scan over both areas for same-floor adjacent steps, keeping creatures in range of either end. Teleports and floor changes keep the old path. A test compares the result with the union of the two old queries over 504 moves around 2500 creatures.
- **Effect:** spectator gathering ≈15.1e9 → ≈9.6e9 cycles. `addSpectators` 2.18% → 0.10%.

### 4.5 Pathfinding to a surrounded target (#368)

- **Cause:** about 1400 searches/s failed, 99.6% of all searches. Monsters outside the ring around a player repeated the full A* (≈50 nodes, ≈155 `queryAdd`s) on each repath.
- **Fix:** melee searches first check the ≤8 goal tiles with the same `canWalkToForPath` the A* uses. If none is walkable, the A* cannot succeed, so the search fails at once.
- **Effect:**
  - `getPathMatching` 7.00% → 0.99%;
  - search time per report 120–137 ms → 15–17 ms;
  - nodes ≈370 k → ≈15 k;
  - success counts unchanged in pattern.

## 5. Combined result (all four engine PRs on `main`, local integration branch, not pushed)

The four engine PRs (#365–#368) merge cleanly on `main`. That combination (local branch `audit/integration-local`, not pushed) was tested and measured as one binary.

**Sanitizers:** full suite under ASan + UBSan (LeakSanitizer included), low-memory build, `ctest -j 1`. Result: **79/79 passed, no AddressSanitizer, LeakSanitizer or UBSan report** in the test log. Confirmed `-fsanitize=address` and `-fsanitize=undefined` on all 305 compiled objects.

**Load, alternating, no perf** (same scenario, full-performance builds):

| Pair | main process CPU | combined process CPU | main dispatcher | combined dispatcher | main RSS | combined RSS |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 38.0% | 28.6% | 28.6% | 19.6% | 263.9 MB | 258.5 MB |
| 2 | 39.8% | 25.3% | 30.0% | 16.8% | 261.2 MB | 257.6 MB |
| 3 | 45.8% | 30.4% | 35.0% | 20.7% | 267.4 MB | 257.5 MB |
| **median** | **39.8%** | **28.6%** | **30.0%** | **19.6%** | **263.9 MB** | **257.6 MB** |

Unlike the single-PR runs, the combined effect is larger than the WSL2 noise. Every pair improved:
- dispatcher thread CPU **−35%** (median 30.0% → 19.6%);
- process CPU **−28%**;
- RSS about 6 MB lower.

All runs had 200/200 logins and 0 disconnects.

**Profile** (one run each, perf):

| Inclusive share of samples | main | combined |
| --- | --- | --- |
| `Map::moveCreature` | 36.20% | 28.62% |
| `Monster::onCreatureMove` | 22.06% | 13.92% |
| `Map::getSpectatorsInternal` | 9.73% | 3.64% |
| `Monster::pruneInvalidTargetState` | 8.55% | 1.60% |
| `Map::getPathMatching` | 7.24% | 1.56% |
| `memset` | 4.47% | 1.01% |
| total cycles in the window | 144.2e9 | 106.8e9 (−26%) |

**Next hotspots** in the combined profile (self time):
- `Map::moveCreature` 7.6%;
- `getSpectatorsInternal` 3.2%;
- glibc `_int_malloc` / `malloc` / `free` / `malloc_consolidate` ≈ 7.8% together (see §8 on mimalloc);
- `Monster::selectBlockerTarget` 2.5%;
- the creature-ID hash set + `pthread_mutex_lock` behind `Game::getCreatureWeakRef` ≈ 3.6%, partly from `Monster::addFriend`;
- `Map::checkSightLine` 2.1%.


## 6. Comparison with other engines

Source read on 2026-12-17 from `opentibiabr/canary` (main) and `otland/forgottenserver` (master). No code was copied from either; the fixes here are independent implementations.

| Point | Canary | TFS upstream | This audit |
| --- | --- | --- | --- |
| OutputMessage buffer | `buffer = {}`: zero-filled; pooled `allocate_shared` | `buffer;`: not zero-filled; pooled | #366: not zero-filled, like upstream TFS, with a wire-equality test |
| Spectators of a step | One widened query for adjacent same-floor moves; two otherwise | Two queries + `addSpectators` merge (same as our baseline) | #367: one scan for adjacent same-floor moves, exact union, two queries otherwise |
| Monster friends | `unordered_map<id, weak_ptr>`, keyed erase, swept on own moves | `unordered_set<shared_ptr>`, linear erase, swept on own moves | #365: keyed erase; swept on read and amortized on insert |
| Path fast-fail for blocked goals | none (only `isRemoved` pre-check) | none (speed, floor, distance early exits; iteration cap) | #368: checks the ≤8 goal tiles before A* |

BlackTek, Atlas and the OTLand forks were not compared: their sources were not read during this audit, so nothing is claimed about them.

## 7. Phase status

| Phase | Status |
| --- | --- |
| 0 Baseline | done: `e12b5461`, profile above |
| 1 SQL / WAL dispatcher blocking | done: #362, #363 |
| 2 Pathfinding | done for the dominant case: #368. Ranged-monster searches (`maxTargetDist > 1`) not optimized |
| 3 Monster AI | #365. `selectBlockerTarget` (4.0%) **not addressed** |
| 4 Spectators | #367. Spectator vector growth (`operator new`, ≈1.7% of samples) **not addressed** |
| 5 Smart pointers | no separate audit. The PRs keep the repository checks (`check_shared_get_escapes`, `check_manual_delete`) green and use no raw owning pointers |
| 6 Reactor / threads | **not done**. TSan **not run** |
| 7 Network | #366 |
| 8 Lua / GC | **not done** in this audit (Lua userdata lifetime was covered earlier by #357/#358/#360) |
| 9 Map cache | **not done** |
| 10 Leaks | LeakSanitizer through the ASan run: no leaks reported (§5). No soak test |
| 11 Load tests | tool done (#364). One scenario (200 bots / 2000 monsters); the bot/monster matrix **not done** |
| 12 Build / PGO | PGO **not done**. Finding: mimalloc silently falls back to glibc when missing (§8) |
| 13 Sanitizers / soak | ASan + UBSan + LSan on the combined branch: 79/79, no reports (§5). TSan and long soak **not done** |

## 8. Known issues found along the way

- **mimalloc silently missing.** `USE_MIMALLOC=ON` (the full-performance default) only prints a CMake `WARNING` and falls back to glibc `malloc` when `libmimalloc-dev` is not installed (`CMakeLists.txt` lines 305–318). The audit machine lacked the package: its full-performance cache has `MIMALLOC_LIB-NOTFOUND`, and the binary has no `mi_malloc` symbol. A production build on a host without the package silently loses mimalloc. In the combined profile glibc allocation is about 7.8% of samples. Recommendation: have `build.sh --profile full-performance` fail, or print the fallback in its final summary. This audit did not change it.
- `test_lua_stats_gate` is timing-sensitive: a 5 ms sleep against a slow-call threshold. It failed once under `ctest -j 2` on two different branches and passed on every rerun. It is pre-existing and not related to these PRs.

## 9. GO / NO-GO

- **#365, #366, #367, #368: GO for maintainer review and merge.** Each is independent, small, covered by new mutation-checked tests, and passes the full suite. Gameplay rules and the 8.60 protocol bytes are unchanged; the residual risks are listed in each PR.
- **#362, #363: GO after the maintainer's decision on the save design.** One limit remains open: a durable save is refused (Busy) while that player's own flush holds the row. Removing the foreign key alone would **not** lift it: the NOWAIT probe on the player's rows and the guard against a WAL still owed by the worker (`walOnWorker`) would keep refusing. Lifting it needs a different WAL design, not just a schema change.
- **Engine as a whole: no production claim beyond what was measured.** Phases 6, 8, 9, 12 and parts of 11 and 13 were not done. Before calling the engine production-ready under heavier loads, at least the TSan run and a long soak test are still needed.
