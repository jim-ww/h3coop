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
  - a co-op version of every contract and a "Play co-op" button on the
    planning page (`docs/missions.md`)
  - logs multiplayer requests (tag `h3coop`)
- `mods/h3coop`: the h3coop mod, everything a player installs, as one h3mod
  package (`out/h3coop.zip`, made by `mods/pack.sh`):
  - a brick with a second Hitman for every scene and the co-op contract of
    every mission for the game's own contract list (`mods/gen-coop-missions.sh`
    writes them from Peacock; `docs/missions.md`)
  - the co-op Final Test's brick and contract (a joining game looks
    contracts up in its own files)
  - the Peacock plugin (`peacockPlugins`: Peacock runs it from the deployed
    mod)
  - CoopProbe and CoopCore (`sdkMods`: h3mod copies them into `Retail/mods`
    and enables CoopProbe)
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
  - `query.sh decompile|xrefs|symbols|functions|field ...` asks questions,
    `rtti.py` names the class and interface of a vtable,
    `annotate.sh findings.tsv` saves what we learn (`findings.tsv`)

Networking stays local: the gbe_fork emulator carries lobbies and P2P over
LAN/WireGuard (`steam_settings/custom_broadcasts.txt`), Peacock is the server.

## Playing a test

Both players: `h3mod install out/h3coop.zip` (or `--replace` to update),
`h3mod deploy`, Peacock restarted; FirstPerson off (its camera follows the
wrong Hitman in co-op). Making the package: `zhm/build.sh`,
`mods/gen-coop-missions.sh`, `mods/pack.sh`. While developing, `zhm/build.sh`
also copies CoopCore straight into the running game.

Any mission (`docs/missions.md`, not tested yet): host picks a mission,
**Play co-op** on its planning page, "Invite player"; joiner uses the SDK
menu's "Co-op: join a lobby".

The co-op Final Test:

1. Both players: the h3coop mod deployed.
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
- doors open, close and swing the same way on both (host-authoritative,
  `Doors.cpp`)
- the client's restricted-area status is computed by the host for the
  client's position and shown on its HUD (`Heroes.cpp`, `docs/ai.md`)
- each game only reads keyboard and mouse while its window is in front
  (two games on one PC no longer both act on every key)

Open:
- items: drops and pickups half work (see `docs/sync.md` and
  `docs/replication.md`, Items); work in progress
- doors: lock state sync is built but not tested live
- multi-hero AI built but not tested live (`docs/ai.md`, Status): NPC
  perception, sight cover, disguise checks, behaviours and situations run
  per NPC focus player
- the client cannot fight in melee or disguise (not retested)
- the menu UI sometimes crashes on mission entry after the planning data
  substitution (cause not found)
- the host crash in movement code with two Hitmen: cause found and fixed
  (replicated flags described the owner's movement mode, `HitmanUpdate.cpp`),
  not tested live; the two checks stay guarded

## Next

1. Multi-hero AI (`docs/ai.md`, Status): test it live
2. Sync: `docs/sync.md` lists what works and what is broken for the
   client, the likely causes and the order to fix them
   (`docs/replication.md` is the map of who owns what); items model in
   `docs/items.md`
3. The cause of the spawn cover, so the switch is not needed.
4. Retest the movement crash fix; drop the guards once it holds.
5. Any mission in co-op (`docs/missions.md`): test, then loadouts per
   player, scoring and the end screen per player, freelancer.
6. Automated test start: one command launches both games and the probe
   hosts, joins, picks characters and starts.
7. More maps.

## Tools for the work

- `zhm/cmd.sh 1|2 "..."` talks to a running game: memory, classes,
  players, movement modes, transform traces (see `Commands.h`). Avoid
  `watch` on the second game: it has crashed it.
- `re/query.sh` answers questions from the Ghidra project; new findings go
  into `re/findings.tsv` and `re/annotate.sh`.
- `docs/debugging.md`: how to track down and fix a sync bug.
