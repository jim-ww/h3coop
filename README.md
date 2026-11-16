# h3coop

Co-op for HITMAN 3, built on the game's own (cut) sniper co-op code: the host
simulates the world, the client plays it back and sends its inputs. Every NPC,
item, Agent 47 and the camera already carry IOI's replicators; the sniper maps
ship two-player bricks. h3coop gets two players into one session on other maps.

## Parts

- `peacock/h3coop.plugin.js`: Peacock plugin
  - HITMAN 2's single player / co-op choice on the sniper page
  - co-op presets, and `RegisterToMode` matchmaking (pairs players; the
    matchmaking join itself is not decoded yet, so use invites)
  - the co-op Final Test contract, and a variant without the brick
  - logs multiplayer requests (tag `h3coop`)
- `mods/CoopFinalTest`: h3mod/SMF mod
  - brick with a second Hitman (Knight's character id) and its spawn, loaded
    only in the contract's multiplayer mode
  - the co-op contract itself: a joining game looks it up in its own files
  - `mods/pack.sh` zips mods into `out/` for `h3mod install`
- `zhm/CoopProbe`: ZHMModSDK plugin, stays loaded
  - replaces broken co-op planning data the game builds from freed objects
  - catches the game's lobby join callback at startup
  - loads `mods/coop/CoopCore.dll` and reloads it whenever it changes
- `zhm/CoopCore`: everything else, reloaded while the game runs
  - SDK menu "Co-op: join a lobby": joins another player's lobby through the
    game's invite callback (the host uses "Invite player")
  - SDK menu "Co-op: players": player slots, their Hitman, position, flags
  - guards the character overlap and agility checks that fault with two
    Hitmen
  - logs crashes (each site once), missing match resources
  - command channel: `zhm/cmd.sh 1|2 "read hitman1+0xe28 8"` reads and
    writes the running game's memory (see `Commands.h`)
- `zhm/build.sh` cross-builds against ZHMModSDK 4.2.1 (must match the
  installed SDK) in about 30 s and installs changed DLLs into `Retail/mods`
- `re/`: `analyze.sh` runs a one-time Ghidra analysis of the game into
  `.re/`; `query.sh decompile|xrefs|symbols|field ...` asks it questions
- `p2/`: a second emulated player (Player2) on the same PC: own emulator
  settings (port 47585), own UMU prefix, own log folder, same game files.
  Run `p2/launch-p2.sh` after Peacock and the first instance.

Networking stays local: the gbe_fork emulator carries lobbies and P2P over
LAN/WireGuard (`steam_settings/custom_broadcasts.txt`), Peacock is the server.

## Playing a test

1. Both players: `CoopFinalTest` deployed, `CoopProbe.dll` in `Retail/mods`
   and `CoopCore.dll` in `Retail/mods/coop`,
   FirstPerson off (its camera follows the wrong Hitman in co-op).
2. Host: sniper page → first "The Final Test" after the sniper maps →
   multiplayer → "Invite player".
3. Joiner: SDK menu → "Co-op: join a lobby" → Join.
4. Host picks Stone, joiner Knight, start.

## Status

Works:
- sniper co-op (The Last Yardbird) through a whole level, on two PCs
- the co-op Final Test loads for both players; single player on that
  contract plays as normal Hitman (free movement, disguises, items)
- NPC state reaches the client

- both players registered with their characters; the host sees the
  client's Hitman next to its own

Open:
- the client cannot move: the host runs its Hitman without flag bit
  0x10000000 and keeps pulling it back
- host crashes in movement code for the same reason (guarded for now)

## Next

1. Knowledge import into the Ghidra project, once `re/analyze.sh` finishes
   (one-time, rerun after game updates):
   - ZHMModSDK's ~240 pattern-found functions, hooks and globals, by name
   - class layouts from the SDK headers and ZHMTools' generated HITMAN 3
     types (770 types, 408 enums), as Ghidra structs and enums
   - the game's runtime type registry (entity classes, their properties
     and offsets), dumped through the command channel
   - virtual function names per RTTI class, our own findings, and a
     rename query so new findings stay in the project
2. Player 2's Hitman on the host: the host runs it but it lacks flag bit
   0x10000000, so movement and agility code get an empty entity and the
   client is pulled back. Test setting the bit live, then fix properly.
3. Host crashes (overlap and agility checks are guarded, causes as in 2).
4. Sync audit: movement both ways, NPC reactions to both players, kills,
   bodies, items, doors, disguises, alarms, objectives, mission end.
5. Remove the contract shortcuts (Austria location, sniper rifles and
   scoring), proper characters and loadouts.
6. Automated test start: one command launches both games and the probe
   hosts, joins, picks characters and starts.
7. More maps.
