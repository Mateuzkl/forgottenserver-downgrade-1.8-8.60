# loadbot: protocol 8.60 load client (local test servers only)

`loadbot.py` logs N characters into a local server and keeps them active: they walk in random directions, talk now and then and answer pings. The server therefore does real player work: movement, spectators, packet fan-out, and monster targeting, pathfinding and combat wherever monsters are around. Only the first game packet is decrypted: a login counts only when it is the login packet (opcode `0x0A`). A refusal (`0x14` disconnect message, `0x16` waiting list) counts as a failed login. Every later packet is read and thrown away without being decrypted, so the bots cost very little CPU and nearly all of it stays in the server.

Use it only against a server you run yourself, with a disposable database.

## 1. Accounts

```bash
python3 tools/loadbot/seed_accounts.py --count 500 | mysql --socket=<sock> -uroot <test_db>
```

This creates the accounts `loadbot1..N` (password `loadbot`) and the level-100 characters `Loadbot1..N` at the temple of town 1. The prefixes must be plain letters/digits, and the password is escaped as an SQL literal. The inserts are plain `INSERT`s in one transaction. If an account id, account name or character name already exists, `mysql` stops with a duplicate-key error and nothing is committed, so a character is never attached to someone else's account.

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

At the end it prints:

- `logins`, and `login_failures` (of which `login_refused` are explicit refusals);
- `disconnects`: sessions lost before the end, including a failed send (of which `stalls` are no data for 60 s);
- packets sent, megabytes received;
- the p50/p95/max login latency.

A failure is counted against the bot it happened to, before or after that bot's own login. The exit code is 0 only if every bot logged in **and** none was disconnected.

Every packet read and write is bounded (30 s per packet, 60 s of silence), so a stalled server ends the run with a counted failure instead of hanging it. `--count` is capped at 1000; pass `--allow-large` to go above that.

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
- starts the given server binary with `performanceMetricsEnabled = true`, listening on **loopback only** (`ip = "127.0.0.1"`, `bindOnlyGlobalAddress = true`, because the run lifts every connection limit and uses predictable accounts);
- runs the bots.

Guards:

- `LABEL` must be one plain name (letters, digits, `.`, `_`, `-`), because its directories are deleted and recreated. Only one run per label at a time (`flock`).
- `BOTS <= 1000` and `MONSTERS <= 5000` unless `LOADBOT_ALLOW_LARGE=1`.
- `DURATION_S >= 45`, so the measured window (`DURATION_S - 30`) is at least 15 s.
- The exit status is nonzero when the bots did not all log in and stay connected, or when `PERF=1` and the profile could not be recorded (`PROFILE FAILED` in `summary.txt`). `perf` is looked up on `PATH`, then in `/usr/lib/linux-tools-*`.

```bash
tools/loadbot/run_load.sh LABEL SERVER_BIN SOURCE_DIR BOTS MONSTERS [DURATION_S] [PERF=1]
# e.g. tools/loadbot/run_load.sh main-200b-2000m ./tfs . 200 2000 120 1
```

It measures a steady-state window (after the ramp plus 15 s), and writes the results to `~/loadres/LABEL/`:

| File | Contents |
| --- | --- |
| `summary.txt` | process and per-thread CPU (by thread id), RSS/PSS, context switches summed over all server threads, the bot summary |
| `server.log` | the server log, with the engine's 5 s `[Perf]` reports (dispatcher latency, path requests, spectators, network) |
| `perf.data` | the profile, with `PERF=1` |

With `PERF=1` (needs `perf`), `perf_report.sh ~/loadres/LABEL TITLE` writes `flamegraph.svg`, `self.txt` and `children.txt`. It needs [FlameGraph](https://github.com/brendangregg/FlameGraph) in `$FLAMEGRAPH_DIR`, by default `~/FlameGraph`.

Compare two binaries with the same `BOTS`, `MONSTERS` and duration, one after the other on an otherwise idle machine. The scenario uses a fixed random seed, but the bots' moves are random, so repeat a run before trusting a difference of a few percent.

## 5. Walk timing under latency (Linux, root)

`walkprobe.py` logs one character in and walks it back and forth (`--pattern E,W` by default, so the path stays free). It decrypts every packet and records, per step, when the step was sent and when the server confirmed it (creature move `0x6D` with the exact old and new position).

- `--mode client` behaves like the 8.60 clients (CIP, OTClient and AstraClient without `GameNewWalking`): the next step leaves only when the previous local step is over **and** the server confirmed it. `stall_ms` is how long the character stands still waiting for that confirmation. Clients show the idle frame after about 50 ms stopped, so stalls above that look like jumps.
- `--mode calibrate` sends the next step as soon as the previous one is confirmed. On a fast link the confirmations then arrive at the server's real step cadence.
- `--step-ms` is the client's orthogonal step: `1000 * groundSpeed / stepSpeed`, at least 50 ms; diagonal steps use `--diagonal-factor` (3 for 8.60).

`walklab.sh` runs the probe against a throwaway server on loopback for several levels and `tc netem` delays (one-way, so RTT is twice the value; `D/J/L` adds jitter and loss). The level `god` seeds a character in the god group, which steps at `maxGodSpeed`.

```bash
sudo GROUND=100 tools/loadbot/walklab.sh ./tfs . ~/walkres/run "8 300 600 god" "0 30 75 150 75/20" --steps 40
```

## 6. Two worlds on one database (Linux)

`multiworld_lab.sh` starts a disposable MySQL/MariaDB and two servers that share
it: world 1 "Astra Server" (login 7171, game 7172) and world 2 "NexaServer 2"
(game 7272, status 7271, no login port). It checks the migration, the character
list of the login service (each character with the name and port of its world),
game logins on the right and the wrong world, equal names in two worlds, and that
a house save of world 1 leaves the houses, house items and access lists of
world 2 alone. Each check prints PASS or FAIL; the exit code is the result.

```bash
./build.sh --non-interactive --skip-deps --profile balanced --target tfs
tools/loadbot/multiworld_lab.sh ./tfs
```

The two pid-namespace checks need `unshare --pid` (root, or unprivileged user
namespaces); without it they are reported as `SKIP` and the rest runs.

It needs MySQL or MariaDB (`mysqld`/`mysql` or `mariadbd`/`mariadb`) and the
ports 7170-7172 and 7271-7272 free. Everything it creates lives under
`/tmp/mwlab-*` and is removed on exit.

`multiworld_upgrade_check.sh` checks the migration on an existing database: it
loads an older `schema.sql` with a character, VIP entry, guild and a house with
items, access list and guest, starts the server once and checks that the
database reached the current version with all of it in world 1.

```bash
git show <older commit>:schema.sql > /tmp/old-schema.sql
tools/loadbot/multiworld_upgrade_check.sh /tmp/old-schema.sql ./tfs false
tools/loadbot/multiworld_upgrade_check.sh /tmp/old-schema.sql ./tfs true
```
