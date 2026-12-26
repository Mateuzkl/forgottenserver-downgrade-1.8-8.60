# Unjustified kills by day, week and month

Optional rules for red and black skulls. They are off by default, and while they are off the frag timer
(`timeToDecreaseFrags`, `killsToRedSkull`, `killsToBlackSkull`) works as before.

## Rules

- A skull is given when the kills of the last 24 hours, 7 days or 30 days reach any of its limits. Each kill leaves a
  window exactly 1, 7 or 30 days after it happened. There is no reset at midnight. A limit of `0` is disabled.
- The skull lasts for its duration, counted from the last unjustified kill. It runs down while the player is offline
  and in a protection zone. A new kill renews it and never shortens it.
- When a player dies, the last hit and the most damage are judged once each. A summon counts for its master.
- Wars, parties, PvP zones, enforced PvP and victims that were skulled or hit back never count, as before.
- Each unjustified kill gives the victim one revenge on the murderer, valid for `revengeTime`. Attacking the murderer
  with it gives no white skull, and killing the murderer is not unjustified. Any kill of the murderer in a normal
  fight uses the oldest revenge, even if it would have been justified anyway.
- Clearing a skull by command does not clear the counts: the next kill is judged with all of them.

| Setting | Default | Unit |
| --- | --- | --- |
| `unjustifiedKillsByPeriod` | `false` | |
| `redSkullDayKills`, `redSkullWeekKills`, `redSkullMonthKills` | 3, 5, 10 | kills |
| `redSkullDuration` | 30 days | seconds |
| `blackSkullDayKills`, `blackSkullWeekKills`, `blackSkullMonthKills` | 6, 10, 20 | kills |
| `blackSkullDuration` | 45 days | seconds |
| `revengeTime` | 7 days | seconds |

## What the player sees

- `!frags` and `!kills` show the three counts and the limits. `!frags` also lists the revenges left. The login shows
  them again. This works in every client.
- AstraClient shows the murderer with an orange skull, only to its victim. Red, black and yellow skulls are shown
  instead when they apply. Other clients have no image for it and keep showing the normal skull.
- The frag panel of the OTClient family (packet `0x2F`) keeps its layout. A disabled limit shows 0% and 255 kills left.

## Turning it on

1. Back up the database.
2. Start the new binary once. Migration 75 creates `player_unjustified_kills` and sets `db_version` to 76. With the
   setting off, kills are only recorded, without giving a revenge.
3. Copy the settings from `config.lua.dist` to `config.lua`, set `unjustifiedKillsByPeriod = true` and restart.

Counts start at zero: `player_deaths` keeps only the last deaths of each victim, by name, so it cannot be converted.
Skulls that players already have stay until their time ends. If the table cannot be read at startup the server does not
start in this mode, instead of forgetting kills.

Kills are kept in memory and written in order by the database thread. A failed write is repeated until it succeeds,
and the shutdown writes the pending ones. If the database is down even then, the log lists them, ready to run by hand. In a multi-world setup each world counts its own kills.

## Going back

Set `unjustifiedKillsByPeriod = false` and restart. Keep the table: an older binary ignores it, and the counts are still
there if the mode is turned on again. Do not lower `db_version`.

A skull given by these rules has a long time left, and the frag timer reads that time as frags. Before going back,
decide what to do with players who have one: with a 30-day red skull the next unjustified kill gives a black skull.
