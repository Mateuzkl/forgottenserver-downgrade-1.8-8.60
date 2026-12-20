# Optional multi-world

Multi-world is disabled by default. With `multiWorld = false`, the server keeps
the legacy single-world login packet, ports, configuration and SQL paths.

When enabled, several server processes share one database and each process
selects one row from `worlds` through `worldId`. Accounts remain global while
characters, VIP entries, houses (with their items and access lists), guilds and
guild wars, market offers/history/statistics, deaths, casts and highscores are
scoped to a world. Character and guild names are unique per world, so the same
name can exist once in every world.

The database migration (71) is global and runs once, on the first start of any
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

## Add a second world

Insert the world row (the process of an absent world refuses to start):

```sql
INSERT INTO worlds (id, name, type, motd, location, ip, port, port_status, creation)
VALUES (2, 'NexaServer 2', 'pvp', 'Welcome to NexaServer 2', 'South America', '203.0.113.10', 7272, 7271, UNIX_TIMESTAMP());
```

Characters assigned to that server need `world_id = 2`. Character IDs remain
globally unique, so child tables such as `player_items`, depot and inbox data
continue to be isolated through `player_id`.

### Choosing the world in the Account Manager

When `multiWorld = true` and more than one row exists in `worlds`, the in-game
Account Manager adds an extra step to character creation: after the name, sex
and (optional) vocation are confirmed it asks *"In which world should this
character be created?"* and lists the available worlds by id and name. The
answer (id number or world name) is stored as the new character's `world_id`,
so a player connected to the world 1 login service can create a character
directly on world 2, 3, etc. With a single world (or `multiWorld = false`) the
step is skipped and the legacy flow is preserved.

The per-account character limit and the name-availability prompt during name
entry are still evaluated against the world hosting the Account Manager; the
authoritative per-world name check happens at creation time, so a duplicate
name in the chosen world fails the creation safely.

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
instance; their effective values come from the selected `worlds` row. The
startup banner shows the ports the process really binds (`- / 7272` for a world
without the login service).

## Running the processes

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
- A process reads its row of `worlds` at startup. After changing a world's IP or
  ports, restart that world: the login list sends the new values at once.
- A world without house rows (a new world) writes the rows of its map's houses
  at startup, so its houses can be bought right away.

## Limitations

- Casts are listed per world: the cast list of the login service (world 1)
  shows only world 1's casts.
- The Account Manager lists every world when it creates a character, and asks
  for the world when an account has the same character name in more than one.
  The 15-character limit counts the world the character is created in.
- `onePlayerOnlinePerAccount` applies per world: an account can have one
  character online in each world at the same time.
- With `allowClones = true`, the Account Manager deletes only characters of its
  own world: another world keeps no online row for clones, so it cannot tell
  whether that character is online there.
- Tibia Coin transfers and `/coins` find the character by name in the world of
  the sender (or of the gamemaster).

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
