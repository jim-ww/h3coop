# Fixing a sync bug

How the action and closet fixes were found; the same steps fit most "works
for one player, not the other" bugs.

## Tools

- `zhm/cmd.sh 1|2 "..."` (`Commands.h`), on the running games:
  - `players`, `movement <slot>`: who is where, in which movement mode
  - `actions <slot> [radius]`: world actions near a player and their flags
  - `hook <addr>` / `hooks` / `unhook all`: calls, objects (`this`) and call
    stacks of any function; hook the same function in both games and compare
  - `watch <addr> [bytes]` / `unwatch`: who writes a field. Game 1 only; it
    has crashed game 2
  - `read`, `write`, `class`, `call`, `scan`, `path`
  - `watchdrop`: watch the state of the next item another player drops
  - `freeze`: hold a game until `cmd.sh N --thaw`; `zhm/build.sh` freezes
    both games while it compiles (running games slow it to minutes)
- `re/query.sh decompile|xrefs|symbols|functions|disasm|field`: the Ghidra
  project (`disasm` for code Ghidra has no function for).
  `field 0x192` lists every instruction using that offset, handy to find who
  writes a flag. Each query takes about 20 s.
- `re/findings.tsv` + `re/annotate.sh`: name what we figure out in the Ghidra
  project as we go, so later decompiles read better. Plain names are
  confirmed; `_maybe` marks a half-sure name, with the doubt in the comment.
- `zhm/build.sh` reloads CoopCore in both games; no restart needed.

## Steps

1. Reproduce with the user and pin the symptom to state: read the same
   object in both games (`movement`, `actions`, `read`). "Host's Hitman is in
   `HideInCloset`, client's copy is not" says far more than "wrong player
   hides".
2. Find what changes that state: `watch` it on the host, or `field <offset>`
   for writes, then decompile the writer. Movement modes activate through a
   request byte (`+0xC`); closet state is `+0x4C` of `ZHM5MovementHideInCloset`.
3. Walk up the call stack with `hook` until you reach either the network
   (`0x1007fbe`, RakNet message handling) or the local player's input. Entity
   pins show up as repeated `0xf3ebbf` frames: the pin handler itself is the
   interesting function.
4. Check the function for single-player assumptions: a "local player" lookup
   (registry loop + RakPeer GUID), one global object shared by all Hitmen, or
   code run once per Hitman that should run once.
5. Fix at the narrowest point: gate per-Hitman updates to the local Hitman,
   run pins as the acting player (`RunAs`), refuse bad requests before they
   are sent. Keep the game's own networking doing the work.
6. Test both directions (host acts, client acts) and both screens, and the
   "other player presses the prompt" case. Leftover state from a failed test
   breaks the next one: reset with `movement <slot> 36` in both games.

Order of messages matters: on a client, replicated entity state can arrive
before the message saying who acted, so timing heuristics have to look at
what the local player did, not at the last message.

## Worked example: doors

The pattern that fixed doors in one test, and should fit any world object
whose state differs between machines:

1. Read the code first. Find the one or two functions every change of that
   state goes through (`ZHM5SingleDoor2::Open` / `Close`: the door's pins,
   actions and per-frame update all end there). Batch-decompile their callers
   (`query.sh decompile a b c ...`, one Ghidra start).
2. Hook those functions in both games with `hook` and do the action once.
   The call stacks show who calls them on each machine. Doors: the client
   did call `Open`, through the action broadcast and network pin signals, but
   its own update closed it again ("close unless the local player stands in
   it"), and NPCs opened doors on one machine only.
3. Compare the state in both games (`door`, `doors`, `items`: small commands
   that print the fields). Doors: flags `0x87` open on the host, `0x80`
   closed on the client.
4. Make the host the only truth. Host: after the change function runs, send
   our message (`Net::Send`, entity path key from `Entities::Key`, plus every
   field the function reads, here the swing side at `+0x26C`). Clients: skip
   their own calls to that function and call it with the host's values. Find
   the object by key from a list the game keeps (the door manager).
5. If a detail differs (the swing side), read the function again for what it
   computes from local data and send that value too.

Faults (each address once per run, with a stack) are also appended to
`Retail/mods/coop/crashes.log` (and the second game's copy), which a game
restart does not empty, unlike `ZHMModLoader.log`.

Log lines from CoopCore go to `Retail/ZHMModLoader.log` (host) and
`p2/ZHMModLoader.log` (second game); add temporary `Logger::Info` lines with
a common prefix and grep both. Watchpoints and hooks that log call stacks
(`RtlCaptureStackBackTrace`) found the closet pins and the item hide in one
test each.
