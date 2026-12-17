# Experimental RCU feasibility audit — 2026-12-17

Baseline: e12b546117d32a86aaa07f74718ebb7b8e4afe7d. C++23 remains unchanged.

**GO for further isolated snapshot experiments; NO-GO for production RCU.**

Static review: map.cpp:826–934 already hoists origin tile ownership and caches leaf/floor lookups; Floor::getTile (1485–1515) materializes live tiles, so cannot be used by concurrent workers. Monster::onThink (monster.cpp:1855+) executes Lua and mutates world state. Quadtree creature vectors are mutated on movement. Config scalars already use relaxed atomics; strings and stages remain dispatcher-only. Items and MonsterType need transitively immutable DTOs, not a global ownership replacement. game.cpp:1452–1655 exposes playersMutex and creatureRefsMutex candidates for profiling; pending login reservation must retain atomic check/insert semantics.

Independent C++23 microbenchmark (Linux GCC 14.2, Xeon 8573C, CPU quota 4, 160 final runs, 70 ms per case, two repetitions): 4 threads / 99% read: serial mutex proxy 16.18 Mops/s, shared_mutex 7.20, atomic shared_ptr 7.20, conventional snapshot 9.27, experimental RCU-style epoch 26.69. RCU writer p99 124.1 us vs conventional snapshot 17.6 us. With 10% writes RCU 4.10 Mops/s at four threads. Slow-reader experiment produced approximately 10.6 MiB median peak retired payload at four threads. Separate ASan, UBSan, LSan, TSan deterministic regression plus concurrent smoke each exited 0.

Limitations: not actual TFS benchmark; serial mutex is a synthetic proxy only. No native std::rcu or liburcu execution, Windows build, cache-miss hardware counters or integrated gameplay tests. Full server clone/build was blocked in the isolated environment. Raw CSV, C++ prototype, reproducibility scripts and HTML report delivered separately to requester. No implementation is committed to this branch; this commit documents the audit only.

Next: instrument baseline server lock wait and call frequencies, snapshot immutable terrain chunks and occupancy DTOs with conventional ownership first, compute pure paths in workers, validate ID+generation, instance, origin, destination and chunk versions on dispatcher. Never call rcu_synchronize/barrier on dispatcher; bound retired bytes; join workers and drain callbacks before destroying dependencies. Do not change existing Lua lifetime tokens or globally replace smart pointers.

Production gate: measured improvement on representative server workload and equivalent protocol/gameplay, sanitizer runs, Linux/Windows CI, reproducible long runs, memory/queue limits, safe shutdown. Feature default off; no automatic merge.
