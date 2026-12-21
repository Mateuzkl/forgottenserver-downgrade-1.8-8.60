# Optional multi-world

Multi-world is disabled by default. With `multiWorld = false`, the server keeps
the legacy single-world login packet, ports, configuration and SQL paths.

When enabled, several independent server processes share one database and each
process selects one row from `worlds` through `worldId`. Every process has its own
map, creatures, NPCs, players, scripts, events, dispatcher and saves: two worlds
never see each other, even at the same position. Only the login service is shared
(world 1 by default), and it sends each character with the address and game port
of its own world, so the game session always goes to that world's process. Accounts remain global while
characters, VIP entries, houses (with their items and access lists), guilds and
guild wars, market offers/history/statistics, deaths, casts and highscores are
scoped to a world. Character and guild names are unique per world, so the same
name can exist once in every world.

The database migrations (71 and 72) are global and runs once, on the first start of any
process after the update. Back up the database first, and start that first
process alone: two processes migrating at once can make one of them fail. A
process whose migration fails stops with the error instead of running on a
partly migrated database; fix the cause and start it again.

## World 1

The migration creates world 1 as a placeholder, so that existing characters,
houses and guilds have a world. The first start with `multiWorld = true` and
`worldId = 1` fills that row from config.lua (`worldName`, `worldType`, `motd`,
`worldLocation`, `worldIp`, `worldGamePort`, `worldStatusPort`). After that the
`worlds` row is the source of truth: change it in the table, not in config.lua.

`worldIp` must be the address players connect to (the public IP of the VPS),
because the character list sends it to the client.

## Add a world (2, 3, 4, ...)

No code change is needed. For world N:

1. Insert its row (a process whose world has no row refuses to start):

   ```sql
   INSERT INTO worlds (id, name, type, motd, location, ip, port, port_status, creation)
   VALUES (3, 'Third World', 'pvp', 'Welcome to Third World', 'South America', '203.0.113.10', 7372, 7371, UNIX_TIMESTAMP());
   ```

   `ip` is the address players connect to, `port` the game port and `port_status`
   the status port. Pick ports no other process uses (a pattern such as 7N72/7N71
   keeps them apart).
2. Copy the server folder (binary, `data/`, `key.pem`) to a new folder, and write
   its `config.lua` from world 1's with:

   ```lua
   multiWorld = true
   multiWorldLoginServer = false
   worldId = 3
   serverName = "Third World"
   adminPort = 7370 -- or 0; never the port of another process
   ```

3. Start it once world 1 has migrated the database. On its first start it creates
   its Account Manager and the rows of its houses.
4. Web client: add a bridge for its game port and a `websocketOverrides` entry
   (see below). Desktop clients need nothing: the character list carries the
   endpoint. In AstraClient's `init.lua`, one entry without `world` lists every
   character as "Name (World)", like the global client; an entry with
   `world = "Third World"` lists only that world's characters.

Character IDs are unique across all worlds, so tables keyed by `player_id`
(items, depot, inbox, storages, bestiary, prey, outfits...) stay with their
character and need no `world_id`.

## Account Manager

Every world has an Account Manager row: account 1, named "Account Manager", with
its `world_id`. World 1's comes from the schema; any other world copies it into
its own world on its first start.

Each Account Manager session is placed in a private instance: it sees no player,
monster or NPC of the world that hosts it, and nobody sees it, even standing on
the same tile. It keeps its position on logout.

### One Account Manager for every world (default)

With `accountManagerWorld = 1` (the default; set the same value in every world's
config) the login service lists a single Account Manager, with "Account Manager"
in place of a world name, and the session goes to world 1's process. It:

- asks, after the vocation (or the sex, without `newPlayerChooseVoc`), in which
  world the character goes: the world number or name, e.g. `2` or `Nexa Server`.
  The name is checked in that world (names are unique per world, so "Sky" can
  exist in world 1 and world 2), and so is the 15-character limit;
- deletes a character of any world; with the same name in more than one world it
  asks from which world;
- reads the worlds from the `worlds` table at each `character` or `delete`
  request: a world added meanwhile is offered on the next one, no restart needed;
- gives a character of another world that world's starting town, position, level
  and stats (`newPlayer*` of its own `config.lua`). Each world publishes them at
  startup (`server_config` row `new_player_<id>`); a world that has not started
  with this version yet is "not ready for new characters".

### One Account Manager per world

With `accountManagerWorld = 0` the login service lists one Account Manager per
world, each with the address and game port of its world, so:

- choosing the Account Manager of world 2 opens a session on world 2's process;
- it creates characters in world 2 only, with names checked in world 2;
- it lists, deletes and counts (15-character limit) world 2's characters only:
  it cannot see or touch the characters of another world;
- account changes (password, recovery key) are account-wide, as before.

A world that has not started yet has no Account Manager in the list.

## Example configurations

World 1 owns the shared login service and lists the characters of every world,
each with the name, IP and game port of its own world:

```lua
multiWorld = true
multiWorldLoginServer = true
worldId = 1
worldName = "Astra Server"
worldIp = "203.0.113.10"
loginProtocolPort = 7171
adminPort = 7170
```

World 2 uses a distinct game/status endpoint and does not bind the shared
login port:

```lua
multiWorld = true
multiWorldLoginServer = false
worldId = 2
adminPort = 0 -- or another free port: two processes cannot share one
```

`gameProtocolPort` and `statusProtocolPort` are not used for a multi-world
instance; their effective values come from the selected `worlds` row (`port`,
`port_status`). The status protocol can share a port with the login protocol, as
classic TFS does (7171 for both), but not with the game port: world 1 answers
status on 7171, world 2 on 7271. The
startup banner shows the ports the process really binds (`- / 7272` for a world
without the login service).

## Running the processes

- One process per world: a running process keeps a lock row `world_lock_<id>` in
  `server_config` (host name, pid, heartbeat every 30 s, boot id, machine id, pid
  namespace and a random nonce) and deletes it on shutdown, including a failed
  startup. A second process with the same `worldId` refuses to start unless the
  process that holds the lock is proven gone; a missed heartbeat proves nothing.
  - The lock is taken over at once only when it comes from the same machine (same
    host name and machine id: `/etc/machine-id` on Linux, `MachineGuid` on Windows)
    and either that machine rebooted since (Linux boot id), or the lock comes from
    the same boot and pid namespace and its pid no longer exists. A process that
    still exists keeps its lock, even when stalled or renamed.
  - Anything else is refused: another machine, a container with its own pid
    namespace (two containers can both run as pid 1), a machine without a machine id,
    or a lock written by an older version. Once that process is known to be gone,
    remove the lock by hand: `DELETE FROM server_config WHERE config = 'world_lock_<id>'`.
  - The process matches its own lock by the exact value it wrote (nonce included), so
    a process with the same host name and pid never refreshes or deletes it.
  - Two machines cloned with the same host name and machine id cannot be told apart.
    `systemd-machine-id-setup` keeps an existing id, so on a clone remove the ids
    first, then create a new one and reboot:
    `rm -f /etc/machine-id /var/lib/dbus/machine-id && systemd-machine-id-setup`.
    Check that `cat /etc/machine-id` differs on every machine before starting the
    servers.
  - A process whose lock was removed and taken by another one stops by itself; it
    saves its online characters, but not the world's houses and global storages.
- Run every world from its own folder (its own copy of the server, or at least
  of `data/`): crash-recovery files (`data/save-quarantine`) and logs are local
  to the process.
- Each process keeps its own houses: a house save only writes and deletes the
  rows of its world, and crash recovery only replays pending saves of its own
  characters.
- Stopping world 1 stops the login service; characters already logged in on
  other worlds keep playing.
- `multiWorld`, `multiWorldLoginServer` and `worldId` are read only at startup;
  `/reload config` does not change them.
- Once the database holds a second world, every process must run with
  `multiWorld = true`: a process with `multiWorld = false` refuses to start,
  because its house saves are not scoped by world. Do not run a build older than
  migration 71 against such a database either; it deletes house items by house
  id and would remove the other worlds' items.
- A world process binds the ports of its `worlds` row at startup, but the login
  list reads the table on every login. Change a world's IP or ports and restart
  that world together: in between, the list already sends the new values while the
  process still listens on the old ones.
- A world without house rows (a new world) writes the rows of its map's houses
  at startup, so its houses can be bought right away.

## What is per world and what is per account

| Data | Scope |
| --- | --- |
| `accounts`: password, premium, Tibia Coins, `account_storage`, bans | account (every world) |
| Store purchases and `shop_history` | account; items go to the buying character |
| `players` and every `player_*` table, `player_storage` (Daily Reward, Battle Pass and quest storages) | character, so its world |
| `players_online`, `player_deaths` | world |
| `houses`, `house_lists`, `house_guests`, `tile_store` | world |
| `guilds`, `guild_wars`, `guild_war_kills` (ranks, members, invites through the guild id) | world |
| `account_viplist` | world |
| `market_offers`, `market_history`, `market_statistics` | world |
| `game_storage` (global storages) | world (migration 72) |
| Character Bazaar | character (moves the character with its world) |
| `kv_store` | `player.<id>` keys follow the character; other keys are shared by every world (no script uses them today) |
| Highscores, online lists, casts | world |

A coin write whose connection drops before the database answers may or may not
have been applied. `player:addTibiaCoins` and `player:removeTibiaCoins` then return
`false, "indeterminate"` and log the case; the bundled scripts never retry it (a
redeemed coin item is consumed, a paid Prey slot or Battle Pass is delivered, and a
refund is only made for a confirmed payment), and the staff reconciles the balance
from the log. Scripts that sell for coins can use `CoinPurchase.pay(player, cost,
deliver, label)` (`data/lib/core/coin_purchase.lua`), which follows these rules.

Coins are account-wide on purpose (like premium): an account spends the same
balance in every world. `player:addTibiaCoins`, `player:removeTibiaCoins`, the store
and transfers change it with one relative update in the database, and `/coins` reads
the balance under a row lock (`SELECT ... FOR UPDATE`) in the same transaction as its
write, so worlds that change the balance at the same time never undo each other.
`player:setTibiaCoins` writes an absolute value without that lock and is not safe
across worlds.
Coin transfers and `/coins` find the target character by name in the world of the
sender (or of the gamemaster).

Account storages are shared too: each process saves only the keys it changed, and
reloads an account's keys when one of its characters logs in. The same key changed
in two worlds at the same time keeps the last save.

## Limitations

- Casts are listed per world: the cast list of the login service (world 1)
  shows only world 1's casts.
- The Account Manager limits failed recovery key attempts per process: with an
  Account Manager in each world, each world counts its own attempts. The recovery
  key is still required.
- `onePlayerOnlinePerAccount` applies per world: an account can have one
  character online in each world at the same time.

## Website (MyAAC and others)

The game server owns the schema: start it once so the migrations run, and add
worlds as above. A website reads `worlds` for the list of worlds and each world's
status (`ip`, `port_status`), and filters by `players.world_id` for online lists,
highscores, character pages and character creation; `houses`, `guilds` and
`players_online` carry `world_id` too. A character created by a website must get
the `world_id` the player chose and a name unique in that world
(`UNIQUE (name, world_id)`).

## Web client (AstraClient)

The browser client reaches the game through a WebSocket-to-TCP bridge, one per
TCP port. Every world needs its own bridge and an entry in `websocketOverrides`
of `config.js`, keyed by the IP and game port the character list sends:

```js
window.ASTRA_CONFIG = {
  websocketOverrides: {
    '203.0.113.10:7171': '/login', // login service (world 1)
    '203.0.113.10:7172': '/game',  // Astra Server
    '203.0.113.10:7272': '/game2'  // NexaServer 2
  }
};
```

Do not set a global `game.host`: it would send every world's game session to the
same server. Each bridge forwards to one TCP port (`/game` to 7172, `/game2` to
7272).
