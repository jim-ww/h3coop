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
- `re/`: a Ghidra project of the game in `.re/`
  - `import-all.sh` builds it (about 45 min; rerun after game updates):
    analysis, ZHMModSDK's named functions and globals, class layouts and
    enums from the SDK headers and ZHMTools' generated types, SDK
    signatures, virtual functions named by class and slot, our findings
  - `runtime-types.sh [1|2]` adds the running game's type registry:
    property fields, enums, constructors and input pin handlers
  - `query.sh decompile|xrefs|symbols|field ...` asks questions,
    `annotate.sh findings.tsv` saves what we learn (`findings.tsv`)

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
- the co-op Final Test: both players load in, each sees both Hitmen, both
  walk, aim and shoot, the host's NPCs react to both and reach the client
- the client walks in sync with the host (its Hitman is switched out of the
  spawn cover it never left; see `docs/replication.md`)

Open:
- items a client drops or picks up only change on one side (items are
  host-owned; the client's own inventory changes are not applied)
- the host crashes in movement code with two Hitmen; two checks are guarded
- the client has crashed a few times without a logged cause; every
  exception is logged now
- some lag in client movement (possibly just performance)

## Next

1. Sync audit with `docs/replication.md` as the map: for each mechanic, find
   which replica carries it and which machine owns it, then fix what one
   side does not see:
   - items: drop, pick up, throw, inventory
   - NPC reactions to the client (sight, sounds, disguise), alarms
   - knockouts, kills, bodies (drag, dump), disguises taken by the client
   - doors and other interactions, objectives, mission end
2. The cause of the spawn cover, so the switch is not needed.
3. The host crash in movement code (overlap and agility checks).
4. Remove the contract shortcuts (Austria location, sniper rifles and
   scoring), proper characters and loadouts.
5. Automated test start: one command launches both games and the probe
   hosts, joins, picks characters and starts.
6. More maps.

## Tools for the work

- `zhm/cmd.sh 1|2 "..."` talks to a running game: memory, classes,
  players, movement modes, transform traces (see `Commands.h`). Avoid
  `watch` on the second game: it has crashed it.
- `re/query.sh` answers questions from the Ghidra project; new findings go
  into `re/findings.tsv` and `re/annotate.sh`.
