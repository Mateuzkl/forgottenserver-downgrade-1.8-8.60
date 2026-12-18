# TFS 1.8 (8.60 downgrade) — full engine performance audit

- **Baseline:** `main` at `e12b5461` ("[Experimental] Add Lua creature userdata cache (#360)").
- **Final:** `main` at `c1af7c12` (after #362–#368 and #370) for the final A/B; #371 was merged afterwards as `ca46287a` and measured on its own (§5.4).
- **Date:** 2026-12-17 / 2026-12-18.
- **Environment:** WSL2 Ubuntu 24.04 on the developer workstation, `./build.sh` profiles from `AGENTS.md`, a disposable MySQL 8.0.46 per run. No production database or VPS was used.

Every number below was measured. Where a phase was not done, this report says so instead of estimating. §9 separates what is proven from what is still a hypothesis.

## 1. Summary

| PR | Area | Measured effect | State |
| --- | --- | --- | --- |
| [#362](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/362) | SQL / save WAL | On servers with `FOR UPDATE NOWAIT` (MySQL 8.0.1+, MariaDB 10.3+) the dispatcher no longer waits on the player's row locks during saves. A gap lock held by another client on the WAL table can still cost a wait, capped at 1 s (the InnoDB minimum). Servers without NOWAIT keep the old waiting behaviour. A durable save against a locked row answers Busy in 2.2 ms instead of waiting; the slowest of 40 saves took 16.4 ms | **merged** `0ae0242f` |
| [#363](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/363) | SQL / save cycle | The WALs of a save cycle go in one commit. A cycle of 200 players held the dispatcher 1.4–1.8 s before and 0.16–0.22 s after (6 runs, about 8×) | **merged** `7698a1e9` |
| [#364](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/364) | Load testing | Protocol 8.60 load bot (login, walk, talk, XTEA/RSA) and a measured run script (CPU per thread, RSS, perf flamegraph) | **merged** `ca63c0b3` |
| [#365](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/365) | Monster AI | `Monster::onCreatureMove` 22.1% → 12.5% of samples. Friend revalidation 8.6% → 1.9% | **merged** `22202c8a` |
| [#366](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/366) | Network | Pooled `OutputMessage`: 2433 ns → 24 ns. `memset` 4.47% → 0.61%. RSS about 7 MB lower | **merged** `01898aef` |
| [#367](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/367) | Spectators | A step's spectators in one scan: about 36% fewer cycles gathering them | **merged** `e54270a2` |
| [#368](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/368) | Pathfinding | `getPathMatching` 7.00% → 0.99%. Search time 120–137 → 15–17 ms per 5 s. About 25× fewer A* nodes. Same results | **merged** `66262a85` |
| [#370](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/370) | Tests | Fixes the flaky `test_lua_stats_gate` (§8): 9 failures in 60 runs before, 0 in 80 after | **merged** `c1af7c12` |
| [#371](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/371) | Monster AI | `selectBlockerTarget` checks the blocking creature before taking the registry lock. See §5.4 | **merged** `ca46287a` |

**Final result, original `main` against final `main`** (§5): process CPU median **12.4% → 9.1% (−27%)**, dispatcher thread **9.1% → 6.0% (−34%)**, RSS **201.4 → 196.3 MB**. TSan: 79/79 and 7/7 database tests with no report. ASan + UBSan + LSan: 79/79 with no report.

## 2. Merge record

The PRs were merged one at a time, in order, each only after its CI was green (GCC, Clang, Windows, Docker) and its review findings were handled. Nothing was force-pushed to `main` and no check was bypassed.

| PR | Merged (UTC) | Review rounds and fixes before merge |
| --- | --- | --- |
| #362 | 2026-12-18 00:06 | Four rounds (CodeRabbit + manual). Fixes: a session `SET` is never replayed on a reconnected session; offline blob escaping is refused under `NO_BACKSLASH_ESCAPES` or an unknown charset, and the snapshot is then refused instead of being saved wrongly; a WAL the worker already committed is not quarantined again; a successor flush waits while snapshots are being preserved. One CI failure (a test string broken by a script) was fixed before merge |
| #363 | 2026-12-18 01:02 | Fixes: the in-flight mark is taken before the batch push and undone if the push throws; the database test skips with code 77 (not a pass) on servers without NOWAIT. The test exposed that deleting #362's branch closes #363; it was reopened and retargeted to `main` |
| #364 | 2026-12-18 01:03 | Manual review (tools only; shell and Python syntax-checked) |
| #365 | 2026-12-18 01:42 | Manual review. Comments added on the per-monster memory bound of the friend set |
| #366 | 2026-12-18 01:42 | Review fix pushed earlier (the type made non-movable) |
| #367 | 2026-12-18 01:42 | Manual review |
| #368 | 2026-12-18 01:43 | Added a differential test against a plain BFS: 24,000 searches, 2,912 fast-fails, 0 reachable goals dropped; a mutant is caught |
| #370 | 2026-12-18 01:44 | New PR, from the flaky test found during review |
| #371 | 2026-12-18 03:07 | New PR. Behaviour tests pass on the old and the new code, a mutant is caught; CodeRabbit had no findings; merged after the measurement in §5.4 |

Automatic reviewers (Sourcery, Qodo, Mergestorm) were out of quota for most of the audit, and CodeRabbit was rate-limited part of the time. Where a tool did not review, a manual review was posted on the PR; missing comments were never taken as approval.

Before the four engine PRs were merged, `main` plus #365–#368 was built and tested as one tree: 79/79, database tests 7/7 twice. The final `main` is the same tree plus #370.

## 3. Method

**Load scenario** (`tools/loadbot`, #364):
- Protocol-8.60 bots log in, then walk and talk; monsters are spawned around them by `load_scenario.lua`.
- Two sizes were used: 200 bots / 2000 monsters for the per-PR profiles (§4), and 50 bots / 1000 monsters for 90 s for the final A/B (§5). Monster and player activity were never reduced to improve a number.
- Server: full-performance build (`-O3`, LTO, `-march=native`).

**Measurements:**
- CPU per thread from `/proc` over the steady-state window (60 s in the final A/B), RSS and PSS from `smaps_rollup`.
- `perf record -g` on the server for profiled runs, folded stacks, inclusive share per function.
- The server's own `[Perf]` metrics (path requests, nodes, tiles, timings).

**Comparisons:**
- Before/after binaries built from the same profile on the same machine, with runs alternating between the two.
- WSL2 run-to-run CPU noise is several percentage points at 200 bots. Single-run deltas are not claimed.

**Allocator:** the per-PR measurements (§4, and the 200-bot combined run in §5.2) used glibc `malloc`, because `libmimalloc-dev` was missing and the build fell back silently (§8). The package was installed before the final A/B (§5.1, §5.3), so those binaries link mimalloc, except the glibc side of the allocator comparison. Each comparison is like for like.

**Tests:**
- Every PR ran the full CTest suite without a database (79 targets, low-memory build). Database tests ran against a disposable MySQL 8 instance.
- New tests were checked by mutation: reintroducing the defect makes them fail.

## 4. Baseline profile and findings

### 4.1 Baseline (`e12b5461`, 200 bots + 2000 monsters, glibc)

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
| `Monster::selectBlockerTarget` | 4.0% | #371 |

### 4.2 SQL: dispatcher blocked by row locks during saves (#362, #363)

`player_save_async_pending` has a foreign key to `players`. An insert takes a shared lock on the player row. When a worker transaction held that row, a save on the dispatcher waited up to `innodb_lock_wait_timeout`, freezing the game loop.

#362 fixes it this way, on servers that support `FOR UPDATE NOWAIT` (MySQL 8.0.1+, MariaDB 10.3+):
- WAL writes run under READ COMMITTED (when the binlog format allows it) with the lock wait capped at 1 s.
- A `FOR UPDATE NOWAIT` probe answers "Busy" instead of waiting.

On servers without NOWAIT neither applies: the save keeps the previous waiting behaviour, up to `innodb_lock_wait_timeout`, and a warning is logged. In both cases:
- An ordered per-player queue keeps saves in order.
- Unsaved snapshots go to `data/save-quarantine` instead of being lost on shutdown timeout.

The foreign key was kept on purpose: removing it is a schema decision left to the maintainer, and it would not lift the remaining limit (§9). The design and the database scenario tests are in `docs/audits/SAVE_MANAGER_DISPATCHER_WAL_BLOCKING.md`.

#363 writes all WALs of a save cycle in one transaction, with one savepoint per player. A player whose rows are locked is rolled back to its savepoint and saved through #362's path, so one locked row does not hold the batch back.

### 4.3 Monster friend bookkeeping (#365)

- **Cause:** each move in view made each watching monster walk its whole `std::set<weak_ptr>` friend set linearly to remove one entry, then revalidate every friend (weak locks, `canSee`, `isFriend`). Every non-summon monster in view is a friend, so the cost was spectators × friends per move.
- **Fix:** keyed removal in O(log n). Friends are revalidated only on read (Lua) and on insert once the set has doubled (bounded at twice the valid size).
- **Profile:** `onCreatureMove` 22.06% → 12.47%. `pruneInvalidTargetState` 8.55% → 1.56%. `_Rb_tree_increment` 5.26% → 0.43%. Cycles in the window 144.2e9 → 110.9e9.

### 4.4 OutputMessage zero-fill (#366)

- **Cause:** every pooled `OutputMessage` value-initialized its 65,500-byte buffer, a 64 KB `memset` per message even for 8-byte packets.
- **Fix:** the buffer is left indeterminate. Every sent byte is written before sending (payload, headers, `0x33` XTEA padding). A test proves that frames built over a stale `0xA5` buffer are byte-for-byte equal to frames built over a zeroed one, for every alignment, with and without XTEA and checksum.
- **Benchmark:** 2433 ns → 24.3 ns per pooled message. **Profile:** `memset` 4.47% → 0.61%. RSS lower in all 3 pairs.

Protocol bytes are unchanged.

### 4.5 Spectators of a step (#367)

- **Cause:** `Map::moveCreature` ran two multifloor queries (old and new position) and merged them with `sort` + `unique`.
- **Fix:** one scan over both areas for same-floor adjacent steps, keeping creatures in range of either end. Teleports and floor changes keep the old path. A test compares the result with the union of the two old queries over 504 moves around 2500 creatures.
- **Effect:** spectator gathering ≈15.1e9 → ≈9.6e9 cycles. `addSpectators` 2.18% → 0.10%.

### 4.6 Pathfinding to a surrounded target (#368)

- **Cause:** about 1400 searches/s failed, 99.6% of all searches. Monsters outside the ring around a player repeated the full A* (≈50 nodes, ≈155 `queryAdd`s) on each repath.
- **Fix:** melee searches first check the ≤8 goal tiles with the same `canWalkToForPath` the A* uses. If none is walkable, the A* cannot succeed, so the search fails at once.
- **Effect:** `getPathMatching` 7.00% → 0.99%; search time per report 120–137 ms → 15–17 ms; nodes ≈370 k → ≈15 k; success counts unchanged in pattern. The BFS differential test (§2) shows that no reachable goal is dropped.

## 5. Final measurements

### 5.1 Original `main` against final `main` (50 bots, 1000 monsters, 90 s, mimalloc on both)

Full-performance binaries built from `e12b5461` and `c1af7c12` with the same profile, both linking mimalloc 2.1.2 (checked with `ldd`). Runs alternate base, final, base, final…

| Run | base process CPU | final process CPU | base dispatcher | final dispatcher | base RSS | final RSS |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 12.4% | 8.5% | 9.1% | 5.6% | 201.4 MB | 196.4 MB |
| 2 | 12.3% | 9.1% | 9.1% | 6.0% | 201.0 MB | 195.2 MB |
| 3 | 12.4% | 9.6% | 9.2% | 6.5% | 202.1 MB | 196.3 MB |
| **median** | **12.4%** | **9.1%** | **9.1%** | **6.0%** | **201.4 MB** | **196.3 MB** |

- Every final run is below every base run, on all three measures.
- Process CPU −27%, dispatcher thread −34%, RSS about 5 MB lower (startup RSS 168.9 → 163.1 MB).
- All six runs: 50/50 logins, 0 login failures, 0 disconnects, 0 stalls, same packet counts (≈8855 sent).

The base side varies by 0.1 point; the final side by 1.1 points. The improvement is still larger than the spread of either side.

### 5.2 Combined engine PRs at 200 bots / 2000 monsters (glibc, before merge)

Measured on the local integration branch (`main` + #365–#368, the same engine code as the final `main`), glibc on both sides:

| Pair | main process CPU | combined process CPU | main dispatcher | combined dispatcher | main RSS | combined RSS |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 38.0% | 28.6% | 28.6% | 19.6% | 263.9 MB | 258.5 MB |
| 2 | 39.8% | 25.3% | 30.0% | 16.8% | 261.2 MB | 257.6 MB |
| 3 | 45.8% | 30.4% | 35.0% | 20.7% | 267.4 MB | 257.5 MB |
| **median** | **39.8%** | **28.6%** | **30.0%** | **19.6%** | **263.9 MB** | **257.6 MB** |

| Inclusive share of samples (one perf run each) | main | combined |
| --- | --- | --- |
| `Map::moveCreature` | 36.20% | 28.62% |
| `Monster::onCreatureMove` | 22.06% | 13.92% |
| `Map::getSpectatorsInternal` | 9.73% | 3.64% |
| `Monster::pruneInvalidTargetState` | 8.55% | 1.60% |
| `Map::getPathMatching` | 7.24% | 1.56% |
| `memset` | 4.47% | 1.01% |
| total cycles in the window | 144.2e9 | 106.8e9 (−26%) |

The two loads agree: about −35% dispatcher CPU at 200 bots and −34% at 50 bots.

### 5.3 mimalloc against glibc (final `main`, 50 bots, 1000 monsters)

The same source (`c1af7c12`) built twice with the full-performance profile, once with mimalloc and once with `--no-mimalloc`. Alternating runs.

| Run | mimalloc process CPU | glibc process CPU | mimalloc dispatcher | glibc dispatcher | mimalloc RSS | glibc RSS |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 9.6% | 9.9% | 6.4% | 6.7% | 195.3 MB | 202.7 MB |
| 2 | 9.8% | 10.0% | 6.6% | 6.7% | 195.7 MB | 203.0 MB |
| 3 | 9.6% | 10.0% | 6.5% | 6.8% | 195.3 MB | 202.8 MB |
| **median** | **9.6%** | **10.0%** | **6.5%** | **6.7%** | **195.3 MB** | **202.8 MB** |

- mimalloc was lower in every pair: about −4% process CPU, −3% dispatcher, and **about 7.5 MB less RSS** (−3.7%).
- The CPU gain is small at this load. The glibc allocator share was 7.8% of samples at 200 bots (§5.2 profile), so the gain may be larger under heavier load; that was **not measured**.
- This confirms the recommendation in §8: a production build that silently falls back to glibc loses this.

### 5.4 #371: blocker target check (50 bots, 1000 monsters)

Full-performance builds of `c1af7c12` and of #371 (`b24a284d`), both with mimalloc, alternating runs, then one perf run each.

| Run | main process CPU | #371 process CPU | main dispatcher | #371 dispatcher |
| --- | --- | --- | --- | --- |
| 1 | 9.3% | 9.2% | 6.2% | 6.0% |
| 2 | 9.4% | 8.0% | 6.3% | 5.1% |
| 3 | 9.3% | 9.2% | 6.2% | 6.1% |
| **median** | **9.3%** | **9.2%** | **6.2%** | **6.0%** |

| perf (one run each) | main | #371 |
| --- | --- | --- |
| `Monster::selectBlockerTarget` inclusive | 4.89% | 3.17% |
| `Monster::selectBlockerTarget` self | 2.54% | 1.89% |
| creature-ID hash lookup (`_M_find_before_node`) self | 1.52% | 0.95% |
| `pthread_rwlock_rdlock` + `unlock` | 0.34% | below 0.1% |

- **Proven:** the function costs about a third less in the profile, and the registry lock disappears from it.
- **Not proven:** a CPU gain. The process CPU difference (median 9.3% → 9.2%) is inside the run-to-run noise, so no CPU gain is claimed.
- Behaviour: tests for an opponent, an ally and the followed target in the way pass on the old and the new code; a mutant without the opponent check fails them.

### 5.5 Sanitizers

- **TSan** on the final `main` (`c1af7c12`), preset `tsan-linux-tests`: **79/79 tests and 7/7 database tests passed, 0 ThreadSanitizer warnings.** It was also run on the pre-merge integration of #362–#368: the same result.
  - GCC 13 needed `-Wno-error=array-bounds -Wno-error=tsan` (a known `fmt` false positive and asio's `atomic_thread_fence`). Neither silences a TSan report at runtime.
  - The TSan runtime refuses to start under the kernel's `vm.mmap_rnd_bits=32`; the tests ran under `setarch -R` (address randomization off for the test process only).
- **ASan + UBSan + LSan** on the integration of #365–#368: 79/79, no AddressSanitizer, LeakSanitizer or UBSan report. `-fsanitize=address` and `-fsanitize=undefined` confirmed on all 305 objects.

## 6. Comparison with other engines

Source read on 2026-12-17 from `opentibiabr/canary` (main) and `otland/forgottenserver` (master). No code was copied from either; the fixes here are independent implementations.

| Point | Canary | TFS upstream | This audit |
| --- | --- | --- | --- |
| OutputMessage buffer | `buffer = {}`: zero-filled; pooled `allocate_shared` | `buffer;`: not zero-filled; pooled | #366: not zero-filled, like upstream TFS, with a wire-equality test |
| Spectators of a step | One widened query for adjacent same-floor moves; two otherwise | Two queries + `addSpectators` merge (same as our baseline) | #367: one scan for adjacent same-floor moves, exact union, two queries otherwise |
| Monster friends | `unordered_map<id, weak_ptr>`, keyed erase, swept on own moves | `unordered_set<shared_ptr>`, linear erase, swept on own moves | #365: keyed erase; swept on read and amortized on insert |
| Path fast-fail for blocked goals | none (only `isRemoved` pre-check) | none (speed, floor, distance early exits; iteration cap) | #368: checks the ≤8 goal tiles before A* |

**Not compared:** Crystal Server, BlackTek, Atlas and other OTLand forks. Their sources were not read, so nothing is claimed about them.

## 7. Phase status

| Phase | Status |
| --- | --- |
| 0 Baseline | done: `e12b5461`, profile in §4.1 |
| 1 SQL / WAL dispatcher blocking | done, merged: #362, #363 |
| 2 Pathfinding | done for the dominant case, merged: #368. Ranged-monster searches (`maxTargetDist > 1`) **not optimized** |
| 3 Monster AI | #365 merged; `selectBlockerTarget`: #371 |
| 4 Spectators | #367 merged. Spectator vector growth (`operator new`, ≈1.7% of samples) **not addressed** |
| 5 Smart pointers | no separate audit. The repository checks (`check_shared_get_escapes`, `check_manual_delete`) stay green; no raw owning pointers were added. #371 uses a raw non-owning tile pointer only within one dispatcher call |
| 6 Reactor / threads | TSan done, clean (§5.5). No separate reactor redesign |
| 7 Network | #366 merged |
| 8 Lua / GC | Measured in §10, no tuning needed; the step below was removed by #373. Originally only read: the server runs a `LUA_GCSTEP` of 50 every 100 `onStepTile` events and full collections on reload and shutdown. Lua userdata lifetime was covered earlier by #357/#358/#360 |
| 9 Map cache | **not done** |
| 10 Leaks | LeakSanitizer through the ASan run: no leaks reported. RSS stable over 90 s runs. **No long soak test** |
| 11 Load tests | tool merged (#364). Two sizes measured (200/2000 and 50/1000). A full bot × monster matrix **not done** |
| 12 Build / PGO | mimalloc measured (§5.3). **PGO not done** |
| 13 Sanitizers / soak | TSan, ASan, UBSan, LSan done and clean. **MSan not done** (it needs every dependency built with MSan). A 40-minute soak was clean (§10); **a soak of many hours is not done** |

## 8. Known issues found along the way

- **mimalloc can be silently missing.** `USE_MIMALLOC=ON` (the full-performance default) only prints a CMake `WARNING` and falls back to glibc `malloc` when `libmimalloc-dev` is not installed (`CMakeLists.txt` lines 305–318). The audit machine lacked the package at first. §5.3 measures what is lost: about 7.5 MB of RSS and a few percent of CPU at 50 bots. Recommendation: make `build.sh --profile full-performance` fail without it, or print the fallback in its final summary. This audit did not change it.
- **`test_lua_stats_gate` was flaky (fixed by #370).** Cause: the profiler report lists only entries above 0.1% of total time. The timer-origin check shared one interval with other Lua calls, so its entry sometimes fell under the cutoff (9 failures in 60 runs). #370 moves that check into its own test case, where it is the interval's only Lua call: 0 failures in 80 runs.
- **Deleting a PR's base branch closes the PRs stacked on it.** It happened to #363 and was recovered; dependent PRs must be retargeted before a merged branch is deleted.

## 9. Proven results and open hypotheses

**Proven (measured, repeatable, tested):**
- The final `main` uses about 27% less process CPU and 34% less dispatcher CPU than the original `main` under the same load, with about 5 MB less RSS (§5.1). At 200 bots the engine PRs gave about −35% dispatcher CPU (§5.2).
- A save cycle of 200 players holds the dispatcher about 8× less (#363). A durable save against a locked row no longer waits on servers with NOWAIT (#362).
- No sanitizer report: TSan, ASan, UBSan and LSan (§5.5).
- Gameplay and the 8.60 protocol are unchanged: wire-equality test for #366, union test for #367, BFS differential test for #368, behaviour tests for #365 and #371, and the full suite on every PR. No change touches the CIP client, the DLL or OTC.

**Not proven (hypotheses or untested):**
- Gains on production hardware: everything was measured on WSL2. A production NVMe makes each fsync cheaper, so #363's absolute gain will be smaller there.
- Behaviour under much heavier load than 200 bots / 2000 monsters, and over many hours (only a 40-minute soak, §10).
- PGO, MSan and map cache: not done.
- The remaining save limit: a durable save is refused (Busy) while that player's own flush holds the row. Removing the foreign key alone would **not** lift it (the NOWAIT probe and the `walOnWorker` guard would still refuse); it needs a different WAL design.

**GO / NO-GO:** the merged PRs met the criteria (green CI on all platforms, review findings handled, full suite and database tests, sanitizers clean, measured gain). Before claiming production readiness under heavier load, a long soak test on production-like hardware is still needed. Nothing was deployed to the production VPS.

## 10. Second round (2026-12-18)

After the report above was merged, `main` was profiled again at 200 bots / 2000 monsters (mimalloc), and the phases still open were continued.

| PR | Change | Measured effect |
| --- | --- | --- |
| [#372](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/372) | A monster's friends are computed when a script asks, not tracked on every move | Dispatcher 15.7% → 15.0%, process CPU 24.8% → 24.0%, RSS 240.8 → 231.3 MB (medians, 3 alternating pairs, ranges do not overlap) |
| [#373](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/373) | Removed the manual `LUA_GCSTEP` of 50 in `onStepTile` | None claimed. In Lua 5.5 the argument is a `size_t` in bytes, so the call did practically nothing, and passing an `int` was undefined behaviour |
| [#374](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/374) | The load-run scripts are executable | Tooling only |
| [#375](https://github.com/Mateuzkl/forgottenserver-downgrade-1.8-8.60/pull/375) | A creature step no longer runs two spectator queries for notifications nobody uses | `Map::getSpectators` calls per move 9.0 → 7.2. CPU was lower in all 4 pairs but the ranges overlap: no CPU gain claimed |

- **Lua GC:** the collector took 2.3% of the samples in one profile, so its pacing was left at the defaults.
- **Soak, 40 minutes** (200 bots, 2000 monsters, #372, #373 and #375 together, before #372's last test-only commit): 200/200 logins, 0 disconnects, RSS between 242 and 252 MB after warm-up with no upward trend, a constant 217 open files, no deferred or dropped reactor task. This does not replace a run of many hours on production-like hardware.
- **Profile now:** no single function dominates. The largest self time is `Map::moveCreature` at 7.8%; everything else is below 3%.
- **Still not done:** PGO, MSan, map cache, ranged-monster path searches, the full load matrix.
