# Voice chat

Voice rooms for the party, the guild, the whole server and the staff. The client with voice is Astra Client Blood.
Other clients never receive anything from it.

Turn it on in `config.lua`:

```lua
voiceChatEnabled = true
```

There is no other service to install, no extra port and no key: the sound goes through the game connection.

## Rooms

| Room | Who enters | Who leads |
|---|---|---|
| Party | Members of a party with at least one member besides the leader | The party leader |
| Guild | Members of the guild | Ranks of level 3 or more |
| Server | Everybody | Group 2 (tutor) or higher |
| Staff | Group 2 (tutor) or higher | The same |

Who leads can mute a player, a vocation or the whole room. A muted player who leaves and comes back stays muted while the room exists.
Who leaves the party or the guild is not heard from that moment on.

## Limits

60 players in a room, 5 voices at the same time and 20 packets per second from each player. With voice on, a connection may send 20 packets
per second more than `maxPacketsPerSecond`. While somebody talks, each listener receives about 9 KB/s. A silent room costs nothing but a ping every 5 seconds.

The server never decodes, stores or logs the sound. Who watches a cast does not hear the room.

## Messages

Extended opcode `86` (`0x32`) both ways, little endian. The first byte says what it is.

| From the client | Body |
|---|---|
| `1` join | `u8 room` (1 party, 2 guild, 3 server, 4 staff) |
| `2` sound | `u16 sequence`, `u8 codec`, data |
| `3` own switches | `u8 flags` (2 microphone off, 4 sound off) |
| `4` leader | `u8 action` (1 player, 2 everybody, 3 vocation), `u32 target`, `u8 on` |
| `5` ping | `u32` |
| `6` leave, `7` query | |

| From the server | Body |
|---|---|
| `0x81` welcome | `u8 room`, `u32 own id` |
| `0x82` sound | `u32 speaker`, then the same as `2` |
| `0x83` room | `u8 all muted`, `u8 muted vocations`, `u8 count`, and for each one `u32 id`, `u16 level`, `u8 vocation`, `u8 flags`, `u8 size`, name |
| `0x84` pong | `u32` |
| `0x85` closed | `u8 reason` (1 no room, 2 off, 3 full) |
| `0x86` status | `u8 flags` (1 on, 2 staff), `u8 has party`, `u8 has guild` |

Codec `1` is IMA ADPCM, 16 kHz, mono: `i16 first value`, `u8 step`, and two samples in each byte, the first one in the low half.

The rules are in `src/voice_rooms.cpp`, with tests in `src/tests/test_voice_rooms.cpp`. `src/voice_chat.cpp` connects them to the game.
