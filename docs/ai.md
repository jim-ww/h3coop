# AI and the hero

HITMAN3.exe 3.290.1. Why NPCs and the client's HUD ignore the client, and
what a proper fix has to change.

## Status (2026-11-17)

Working (`Heroes.cpp`, host computes, client displays):

- per-player hero state: the host runs the hitman sensor's gathering, the
  disguise zone manager, the disguise sensor's area and hero passes again for
  every other player, as that player (`Actions::RunAsPlayer`), with their own
  sensor, zone flags, zone list and disguise fields swapped in
- the client's trespassing is computed where the client stands, and its HUD
  shows it (hero conditions sent to the client and set in its own hero's
  condition set)
- per-level reset: all per-player state is dropped when the level's hitman
  sensor changes (it crashed after level restarts before)

In progress:

- NPC focus: each NPC perceives one player (`ChooseFocus`, `PerceiveFor`).
  The rule "keep focus while the NPC has attention" is wrong: attention does
  not say whom it is about (a guard in a stand-off with the host stayed
  focused on the client, and the client got suspicion marks it should not).
  Next: take the focus from the NPC's situation / target (situations carry
  their hero entity at +0x20, e.g. `AIST_StandOff`).
- NPC sight: the visibility result step's hero comparison is patched to use
  the NPC's focus player's perceptible id (`0x14042E55E` stub), but guards
  still do not react to the client: the knowledge record's "sees the Hitman"
  input is not set for the client. Next: watch the guard's `ZKnowledge`
  (`*(actor+0x508)`) while it reacts to the host to find that writer.
- `ActorSpatial` (entity ref at actor+8) gives wrong positions; use the SDK
  `TEntityRef<ZActor>` from `ZActorManager::m_activatedActors` instead.

Not started: NPC behaviour and situations per player (step 3), other
reactions to the client (melee, disguise, bodies), two players near one NPC.

Known: the menu UI crash on mission entry (`0x14955EC`, JSONTemplate data
map) still happens now and then, right after CoopProbe substitutes planning
data built from a destroyed object; the real cause (why co-op planning data
is freed early) is not found yet.

Debug commands (CoopCore, `zhm/cmd.sh`): `heroes`, `nearactors <slot>`,
`nearnpc`, `situations`, `zones`, `herokeywords`, `keywords <slot>`,
`areas <slot>`, `volumes`, `herorefs`, `perceptibles`, `netsystems`,
`guidcallers on|off`, `doors`, `door <addr>`, `items`.

## Facts

- The AI update (`0x14041C980`, from the game loop) runs only on the host
  (56 calls a second there, none on the client): NPCs, situations and the
  hero's AI state are host-owned.
- It is single-hero. Each frame it first gathers one hero's data into a
  shared hero state (`param_1[1]`): `0x14041D170`, `0x14041DE70`,
  `0x14041EE60`, `0x14041EFE0`, `0x14041DBB0`, each finding "the local
  player" (registry loop comparing `ZNetPlayer+0x58` with RakPeer's own
  GUID). Then it updates each actor in its list (`0x1404201A0`, ~1500 lines,
  `DAT_1430D7BA8` + i*0x10), which reads that hero state and also looks up
  the local player itself.
- The HUD's game state (`ZGameStatsManager` at `0x1430CC060`, `ZAIGameState`
  at `+0x48`: trespassing bit 0 of `+0xC1`, disguise, tension, attention) is
  copied from that hero state every frame (`0x140423B70`). On the client
  nothing fills it.
- 476 functions do the local-player lookup (functions that read both
  `PlayerRegistry.m_PlayerData` and `g_NetworkComponent`). Most are right as
  they are (HUD, camera, input, audio listener: this machine's player). The
  ones that are not are the simulation the host runs for everyone: AI and
  situations (trespassing `ZTrespassingSituation::vf34`, escort, close
  combat, arrest), security cameras, crowd reactions, closets, doors,
  illegal-action entities.
- Every lookup goes through RakPeer's `GetMyGUID` (vtable slot 50,
  `0x1411416C0`), which CoopCore already hooks (`Actions.cpp`: it returns the
  acting player's GUID while an action runs as that player).

## The hitman sensor

`ZActorManager` (SDK `ZActor.h`) owns shared sensors that process every NPC
together: visibility `+0x10700`, sound `+0x10708`, hitman `+0x10710`,
dead body, disguise and more. The hitman sensor (constructor `0x14041C7D0`,
0x18 bytes) holds the hero state at `+0x8` (0x530 bytes). Its update
(`0x14041C980`, called from the actor manager's frame update `0x14016FCC0`)
is the AI update above: it gathers the hero into that state, then runs each
NPC's perception of the hero (`0x1404201A0`, then `0x1404228B0`) for 75 to
100 NPCs a frame in rotation (`DAT_144639A28`, actor list `DAT_1430D7BA8`).
So the whole AI has one "Hitman": one sensor, one hero state, and per NPC one
set of perception results about it.

Frame order (`ZActorManager::FrameUpdate_maybe`, `0x14016FCC0`):
visibility sensor (`0x14042CBB0`), hitman sensor, sound sensor, dead body
sensor (`0x1404169B0`), social sensor (`+0x10728`, finds the local player
itself), danger sensor (`+0x10730`), then passes over actors by type.
Behaviour runs after the sensors: the situation manager
(`ZActorManager+0x10810`) and each actor's own update.

## What an NPC remembers

The per-NPC perception (`0x1404201A0`) writes one "knowledge of the Hitman"
record per NPC (`actor+0x2E8` vf `0xA0`: attention `+0x64`/`+0x68`,
perception state `+0x6C`, last values and time `+0x74` to `+0x80`) and sets or
clears the NPC's knowledge conditions by id (`0x14017D440` set,
`0x14017D680` clear; ids seen: `0x13`, `0x14`, `0x4E`, `0x50`, the list at
hero state `+0x480`). Behaviour reasons from those. So NPC memory is about
"the" Hitman: one record per NPC, not one per hero.

## Who asks for the local player, live

`guidcallers on|off` (CoopCore command) counts calls to RakPeer's
`GetMyGUID` by caller (calls from the helpers `0x140D43B30`,
`0x140D43CA0` count for the helper's caller). Host, 5 seconds, Final Test:

| calls | function | what |
| --- | --- | --- |
| 9657 | `ZHitman5` vf10 | a Hitman asking whether it is the local one |
| 8613 | `0x140159930` | hero: the Hitman's position, for AI distance checks |
| 7743 | `ZHitman5` vf9 | identity: does one of this Hitman's controlling players have my GUID |
| 5742 | hitman sensor perception, `0x1400DD740` (returns the Hitman `{ref, ZHitman5}`) | hero: per-NPC perception |
| 3741 | `0x1400BB590` | this machine: the local input device (+0x220) |
| 3045 | `0x140509A10` | hero: the Hitman's flags (`+0xE28`), closets and body containers |
| 2871 | `0x1404244B0` | hero: per-NPC perception helper (clients return early) |
| ~174 each | input gates (`ZInputCan*`), HUD data, audio listener, doors | this machine's player: right as is |

Two kinds of lookup: "who is the hero" (the AI, situations) and "is this
Hitman the local one" (identity checks such as `ZHitman5` vf9/vf10). Running
an NPC as another player must change the first kind only; identity checks
have to keep answering the truth.

## Per-player hero state (`Heroes.cpp`, step 1)

The host builds a hitman sensor per other player (`0x14041C7D0`), points it
at that player's condition set (`0x1404263D0 (sensor, {Hitman ref,
interface 0x144628EC8})`; the update returns early without one) and every
frame runs, as that player: the hitman sensor update into their sensor (NPC
perception and the HUD copy skipped, the NPC batch index restored), then the
disguise sensor's hero pass (`0x1405ADAC0`, `ZActorManager+0x10738`) with
their sensor in the actor manager (`+0x10710`, which that pass reads
directly) and their copy of its hero fields (`+0x30..+0x40`,
`+0x8C..+0x8E`). That pass is what sets trespassing (condition `0x14`) in the
hero's condition set. The fields the HUD copy reads go to the player
(message 4) and the client runs the game's HUD copy with them: its
`ZAIGameState` now shows its own trespassing and disguise.

Trespassing itself comes from the disguise sensor's area pass
(`0x1405AE5F0`): it builds the hero's keyword set (+0x40; the keywords the
hero's entity holds in `ZGameKeywordManager`, through the hero's interface
`0x144628D00` vf `0x130`) and tests every active zone (`ZDisguiseZoneEntity`,
registered in the sensor's list at +0x20 when enabled) against it
(`0x1401E0790`: the zone's rules compare keyword ids, no positions). Being in
an area means holding that area's keyword. Keywords are given to "the hero"
by level entities (`ZHeroKeywordProxyEntity` and others) driven by area
volumes; they reference the hero through hero reference entities
(`ZHeroReferenceSpatial` is on the local player list), so on the host only
the host's Hitman ever holds area keywords. The client's Hitman holds only
its base keywords (same four hashes as the host's outside).

Which zones the hero is in comes from `ZDisguiseZoneManager` (static,
`0x1430CC520`): its update (`0x1401E1740`, a frame delegate, finds "the local
player") queries the zones' volumes at the hero's position into each zone
node's flags (inside now `+0x3C`, before `+0x3D`), then fires enter/leave
(`0x1401E1970`), which add and remove the zone in the disguise sensor's list
(sentinel `+0x20`, count `+0x18`). The zones' rules then only check the
hero's outfit keywords (`PROF_*`). The per-player pass runs this zone update
too, with the player's own zone flags and zone list swapped in: the client is
now computed as trespassing exactly where it stands (verified live with the
host outside and inside).

Earlier wrong turns, for the record: area membership is not in the hero's keyword
set (it stays at four keywords inside and out). The disguise sensor's zone
list (+0x20) holds the enabled `ZDisguiseZoneEntity`s; zones are enabled and
disabled through their pins (`pin_Enable` `0x1401DFF20`, `pin_Disable`
`0x1401DFFB0`). Volumes: `ZVolumeTriggerManager` (`DAT_142FEBE80`,
update `0x1403253A0`) keeps listeners (`+0x230`) and their inside state
(`+0x218`, 0x50 entries, now/before at +0x14/+0x15); a listener names its
volumes and a category of entities to detect (+0x80.., set up in
`0x1405680D0`). Live: listeners change state when only the client moves, so
volumes see the client's Hitman. No `ZHeroReferenceSpatial` is active in the
Final Test (`herorefs`). Next: which pins the client's volume events reach,
and why its zones do not count (CoopCore commands `volumes`, `herorefs`,
`areas`, `situations`, `heroes`).

The client's HUD reads its hero's condition set, not `ZAIGameState`
(`0x1401ED750` reads condition 0x14 from the actor manager's hitman sensor's
set). The host sends the active condition ids of each player's set with the
hero state; the client sets them in its own hero's set for 0.3 s each update
(`ConditionSet_Set`), so dropped ones expire. Verified live: the client's HUD
shows trespassing in restricted areas and clears outside, the host's is
unaffected.

### NPC focus (step 2, in progress)

`Heroes.cpp` gives each NPC a focus player: it keeps its focus while its
knowledge record has attention (`actor+0x2E8` vf `0xA0`, `+0x64`), otherwise
takes the nearest player. The per-NPC perception (`0x1404201A0`,
`0x1404228B0`) runs for that player's sensor, as that player. Live: NPCs near
the client focus on it, but get no attention: whether an NPC can see "the
hero" comes from the visibility sensor (`ZActorManager+0x10700`, update
`0x14042CBB0`), which takes the local player's perceptible id (hero interface
`0x144628D48` vf `0x28`, stored at `+0x1A8`) and runs its sight steps
(`0x14042DCD0`, `0x14042E400`, `0x14042CF50`, `0x14042FEF0`, `0x14042FD60`,
`0x14042DC40`, `0x14042D710`, then batched raycasts through the collision
manager). Running that whole update a second time per frame (as the client)
crashed the host: it leaves the sensor half updated. Not again.

Sight facts (live, `perceptibles` command): every character has a
perceptible id (hero interface `0x144628D48` vf `0x28`; host 5308418, client
5177346 in one run). The registry `DAT_1430CBC80` (+0x38 list: groups with a
range into an array of 0x10-byte entries, id at +0xC) holds rays for every
perceptible, and the client's Hitman is in it (10 entries): rays from NPCs to
the client are cast. Only the hero's entry is special-cased
(`0x14042D710` skips its rays when `0x1404301E0`/`0x140430500` pass), and the
results for "the hero" are read back through the hero id (+0x1A8) in the
result steps (`0x14042DCD0`, `0x14042E400`). `0x14042E400` walks each
NPC's sight results: a sighted perceptible becomes the NPC's "sees the
Hitman" knowledge (its record from `actor+0x2E8` vf `0xA0`, facts in the
pool `DAT_14307B868`) only when its id equals the sensor's single hero id
(+0x1A8). With per-NPC focus that comparison has to use the NPC's focus
player's perceptible id: either patch the comparisons in that loop to look
the id up per NPC, or run only that step again for NPCs focused on another
player (not the whole update).

Done (`Heroes.cpp`): the load at `0x14042E55E` (MOV EAX,[RBP+0x1A8]) jumps to
a stub that calls `FocusHeroId(sensor, NPC entry)` and returns to
`0x14042E564`; NPCs focused on another player compare against that
player's perceptible id. Live: most sight checks redirect to the client's
id.

Situations carry their hero: a stand-off against the host (type 17,
`AIST_StandOff`) had the host's Hitman entity at +0x20. So the situation
system holds a hero per situation; what creates them picks the local player.

Knowledge record: `actor+0x2E8` is an embedded object (vtable first), not a
pointer; vf `0xA0` on it gives the record (attention +0x64).

Live (client trespassing 0.9 m in front of a guard, host far away): the
guard is focused on the client, sight checks use the client's perceptible
id, the guard's record changes (+0x78 = 0.029, time at +0x80) but attention
(+0x64) stays 0 and no situation appears. Something in the attention score
still comes from the host side. Next: the inputs of the attention build-up in
`0x1404201A0` (the `local_158` source and the +0x74/+0x78 accumulation).
CoopCore commands: `nearactors <slot>` (SDK actor list near a player: focus,
record bytes), `nearnpc`, `heroes` (sight checks redirected). `ActorSpatial`
(entity ref at actor+8) gives wrong positions: use the SDK `TEntityRef`.

The trespassing situation UI below is a different indicator: `ZTrespassingUIEntity`
(`0x1401F99D0`) looks for an active trespassing situation (type 7 in the
situation list `DAT_143154B30`) and checks its hero's condition `0x14` and
distance. Situations are host-only AI objects for the one hero: the next
layer.

## Direction

The AI needs a hero per computation instead of one per machine:

1. Hero data per player: a hero state per player (the game's own
   constructor `0x14041C7D0`), filled by running the hero-gathering steps
   with that player as "the local player" (GetMyGUID returning their GUID).
2. Per NPC, per hero: keep a copy of the NPC's Hitman record and
   conditions for each player and run its perception once per player, with
   that player's hero state and identity in place.
3. Each NPC deals with its dominant hero (highest attention or threat):
   that hero's record is the live one, and the NPC's behaviour runs with that
   player as "the Hitman", so arrests, shooting and following target the
   right player.
4. Per player HUD state: the client's copy of its own hero state goes to the
   client (it is host-computed, like everything else in the AI).

To find out before building: the NPC behaviour update's entry and how
behaviours find their target (hero state, local player, or an entity
reference); the full list of knowledge conditions to copy; the situations
(trespassing, escort, combat, arrest) and whether they keep their own hero
reference; the other shared sensors (visibility, disguise) that may cache
the hero.
