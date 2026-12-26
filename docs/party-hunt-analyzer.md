# Party Hunt Analyzer

The loot of each member is what that member really took from monster corpses, by hand, Quick Loot or AutoLoot,
including coins that AutoLoot sends to the bank. Items left in the corpse do not count.

- Loot counts once, for whoever carries it when it leaves the corpse. A bag counts with its contents.
- Items a player puts in a corpse, and loot thrown on the ground, count for nobody.
- Rewards from the reward chest and items from player corpses do not count.
- Leaving the party removes the data of that member. The end of the party removes everything.

## Prices

Coins always count by their value. Other items use the average market price, then what NPCs pay, then what they charge.
In leader mode, the leader's own prices come first. They are used only in this report and are forgotten when the
leader changes. The value of everything already collected is worked out again when prices change.

Market averages are read from the market statistics when these are refreshed, and kept in memory.

## Controls

The leader can use the window, in clients that send packet `0x2B`, or these commands:

| Command | Effect |
| --- | --- |
| `!partyloot reset` | Starts the session again |
| `!partyloot market` | Uses the market prices |
| `!partyloot leader` | Uses the leader's prices |
| `!partyloot price <item name>, <gold>` | Sets a price, 0 removes it |
| `!partyloot clear` | Removes all the leader's prices |

The current AstraClient shows the report, but its menu entries for reset, price type and prices send nothing: it
defines `sendPartyResetSession`, `sendPartyLootType` and `sendPartyLootPrice` as empty functions. Until the client
sends them, use the commands.

There is nothing to migrate or configure. To go back, use the previous binary together with the previous
`partytracker.lua`.
