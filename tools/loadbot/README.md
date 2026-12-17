# loadbot: protocol 8.60 load client (local test servers only)

`loadbot.py` logs N characters into a local server and keeps them active: they walk in random directions, talk now and then and answer pings. The server therefore does real player work: movement, spectators, packet fan-out, and monster targeting, pathfinding and combat wherever monsters are around. Incoming packets are read and thrown away without being decrypted, so the bots cost very little CPU and nearly all of it stays in the server.

Use it only against a server you run yourself, with a disposable database.

## 1. Accounts

```bash
python3 tools/loadbot/seed_accounts.py --count 500 | mysql --socket=<sock> -uroot <test_db>
```

This creates the accounts `loadbot1..N` (password `loadbot`) and the level-100 characters `Loadbot1..N` at the temple of town 1.

## 2. Server config for a load run

The defaults protect production from floods, and they also stop a load test from one IP. Change them in the **test** server's `config.lua` only:

```lua
maxPlayers = 0
maxConnectionsPerIP = 0
connectionRateLimitAllowed = 100000
connectionRateLimitMS = 1
bruteForceIpFailures = 100000
```

## 3. Run

```bash
python3 tools/loadbot/loadbot.py --key key.pem --count 200 --ramp 30 --duration 120
```

At the end it prints the logins, login failures, unexpected disconnects, packets sent, megabytes received, and the p50/p95/max login latency. The exit code is 0 only if every bot logged in.

| Option | Meaning |
| --- | --- |
| `--count`, `--first` | how many bots to run, and the first account number |
| `--ramp` | seconds the logins are spread over |
| `--duration` | seconds of activity after the ramp |
| `--step-ms` | mean time between actions of one bot (walk/say) |
| `--say-chance` | share of actions that are a `say` instead of a step |

## 4. Whole load run: server, monsters, measurements (Linux)

`run_load.sh` does a complete run against a throwaway setup:
- starts a disposable MySQL (`mysqld --initialize-insecure` in a temporary directory, socket only, removed at the end);
- seeds the bot accounts;
- copies the datapack of the source tree and adds `load_scenario.lua`, which spawns the monsters around the temple of town 1, places the bots there and keeps them alive;
- starts the given server binary with `performanceMetricsEnabled = true`, then runs the bots.

```bash
tools/loadbot/run_load.sh LABEL SERVER_BIN SOURCE_DIR BOTS MONSTERS [DURATION_S] [PERF=1]
# e.g. tools/loadbot/run_load.sh main-200b-2000m ./tfs . 200 2000 120 1
```

It measures a steady-state window (after the ramp plus 15 s), and writes the results to `~/loadres/LABEL/`:

| File | Contents |
| --- | --- |
| `summary.txt` | process and per-thread CPU (by thread id), RSS/PSS, context switches, the bot summary |
| `server.log` | the server log, with the engine's 5 s `[Perf]` reports (dispatcher latency, path requests, spectators, network) |
| `perf.data` | the profile, with `PERF=1` |

With `PERF=1` (needs `perf`), `perf_report.sh ~/loadres/LABEL TITLE` writes `flamegraph.svg`, `self.txt` and `children.txt`. It needs [FlameGraph](https://github.com/brendangregg/FlameGraph) in `$FLAMEGRAPH_DIR`, by default `~/FlameGraph`.

Compare two binaries with the same `BOTS`, `MONSTERS` and duration, one after the other on an otherwise idle machine. The scenario uses a fixed random seed, but the bots' moves are random, so repeat a run before trusting a difference of a few percent.
