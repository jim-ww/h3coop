# AI and the hero

HITMAN3.exe 3.290.1. Why NPCs and the client's HUD ignore the client, and
what a proper fix has to change.

## Status (2026-11-18)

Working (`Heroes.cpp`, host computes, client displays; live-tested before
2026-11-18):

- per-player hero state: the host runs the hitman sensor's gathering, the
  disguise zone manager, the disguise sensor's area and hero passes again for
  every other player, as that player (`Actions::RunAsPlayer`), with their own
  sensor, zone flags, zone list and disguise fields swapped in
- the client's trespassing is computed where the client stands, and its HUD
  shows it (hero conditions sent to the client and set in its own hero's
  condition set)
- per-level reset: all per-player state is dropped when the level's hitman
  sensor changes (it crashed after level restarts before)

Built from the code, not tested live yet (2026-11-18), see Knowledge below:

- NPC perception of the client: an NPC focused on another player perceives
  with that player's knowledge node as "the Hitman" (their sensor in the
  actor manager) and with its relation to that player as its hero relation
  (`ZKnowledge+0x48`). Before, perception always read and wrote the NPC's
  relation to the host, which is why a guard 0.9 m from the trespassing
  client built no attention.
- NPC focus: kept while the NPC has attention (now about its focus);
  otherwise the player it sees (`AIET_InSight` on its relation to them),
  else the one with the newest active fact (shots heard, ...), else the
  nearest.
- the sight comparison patch (`0x14042E55E`) is gone: that comparison only
  feeds the visibility sensor's +0x200 (highest attention of NPCs that see
  the hero), so the client's sightings raised the host's value.
- the other players' passes start from the same NPC batch index as the
  host's, so their per-cycle totals complete in the same frame on maps
  with more than 100 NPCs.
- sight rays to each player are culled by that player's own cover and
  agility pose, as the game does for the hero (see Knowledge, "Sight and
  cover").

- behaviour: each NPC's behaviour tree evaluation (`0x14043BC20`) and every
  resume of its behaviour fiber run as its focus player (same swap as
  perception); a running behaviour keeps the player it started with.
- situations: each situation's update runs as the player most of its member
  NPCs focus on, fixed while the situation lasts (situation classes' update
  slot is patched when first seen, restored on unload).
- fix: the other players' hero passes left the disguise sensor's keyword
  set (+0x40) holding their outfit until the next local area pass, so the
  NPC enforcer check judged the host by the client's outfit; the local
  area pass now runs again after them.

To test: client trespasses in front of a guard with the host away (attention
should build, a situation should start); client shoots near NPCs (they should
focus the client). `heroes` shows how many NPCs focus each player and how many
of them see their focus.

- disguise: the disguise sensor's NPC batch (`ZDisguiseSensor::Update_maybe`)
  sets `AISET_HMTrespassing` (`0x8C`) inline from the sensor's in-area flags
  and runs the enforcer check (`0x1405AE980`) against its outfit keyword
  set. The batch loop's first call for each NPC (IHumanBody vf17,
  `ZActor+0x358`, vtable `0x141D67B08` slot 0x88, returning to
  `0x1405AD774`) is patched to load that NPC's focus player's disguise
  fields, zones and keyword set (area pass as them); the enforcer check runs
  as that player; the local state is back before the cycle's own area pass
  and after the update. Each switch costs one area pass.

- Hitman updates: on the host another player's Hitman update
  (`0x1402E5770`) runs with their knowledge node as the AI's hero (sensor
  field only, identity unchanged), so what it writes to "the hero" (close
  combat's AISET `0x138`, ...) lands on that player.

Live test 2026-11-19: NPCs warned the client, went to arrest it and fought
it; then:

- after killing the client they shot the host, who had done nothing: their
  focus moved to the host while they were still in combat (an NPC's alert
  state is its own conditions, not per player). Fixed: an NPC with an
  engagement condition on its own node (`AISET_InCombat`, `AISET_InArrest`,
  `AISET_Arrestor`, `AISET_CloseCombat`, `AISET_StandOffEscalated`,
  `AISET_Shooting`, `AISET_EscortingOut`, ...; `ZKnowledge+0x10` → +0x10)
  keeps its focus, dead player or not, until it calms down.
- an NPC walking to arrest the client glanced at the host a few times: some
  NPC code outside the swapped steps still finds "the local player"
  (`Hero_GetPosition_maybe` `0x140159930` has ~18 callers; look-at is not
  found). Next: `guidcallers on` during an arrest of the client to list the
  remaining lookups.
- close combat: the client got no button prompts. The NPC's close combat
  runs on the host and puts the host's copy of the client's Hitman into
  `ZHM5MovementCloseCombat`; movement modes are not replicated, so the
  client's own Hitman never enters it and shows nothing. Needs: the host
  sends AI-started movement changes of a player's Hitman (mode and its
  request context: attacker, QTE setup) to that player, who applies them to
  their own Hitman. The request context's layout has to be read live.

Second live test 2026-11-19, fixed after:

- host crash after death/restart: the fact pool's free list was corrupted.
  CoopCore held NPCs' relations to other players across frames and released
  them at actor deactivation, right before the game freed the same
  relations. Now a relation is found or made per call, holds one reference
  for that call only (relation +8, put back without freeing) and no
  pointer to it is kept.
- the host's HUD went to "searching" over the client's trespass: the HUD
  status (`ZHM5IngameMessageBarManager` vf2 → `0x14046FCF0`) picks its state
  from the active situations (types 0xF, 9, 7) without asking whose they
  are. A situation group names its hero's knowledge node at +0x18 (the
  stand-off count `0x14046F560` already compares it with the local hero's);
  on the host the status now sees only situations about the host or about
  no player. The same node now decides a situation's owner (members' vote
  only as a fallback). Its other input, the dynamic enforcer service's list
  (`ZActorManager+0x10670`, `ZDynamicEnforcerService`), is still one list.
- a guard that had watched the host ignored the client walking into the
  restricted area: its attention on the host kept its focus. An NPC's
  perception state (`ZKnowledge+0x60..+0x88`: attention, its state, build-up
  and time) is now kept per player and swapped with the focus, so switching
  carries nothing over; a player the NPC sees trespassing (`AISET_Trespassing`
  on their node) goes first, and an NPC with attention switches when it sees
  another player but no longer its own.
- enforcer marks showing on one guard and later on the next as the client
  came closer: the disguise sensor checks 10 to 50 NPCs a frame in turn, and
  the HUD shows enforcer marks by distance; not changed.

All of it runs only while the level runs (the AI tick's own gate: level
state `*(*0x1430CBCE8)` above 2 and not 5), so dying, restarting and loading
run the game's code untouched. The references CoopCore holds on NPCs'
relations to other players are released through the game's release
(`0x1400DAB80`) when the actor is deactivated (`0x14016A8C0`), not left in the
relation map past the level.

Next: test all of it live. `zhm/cmd.sh 1 heroes` counts NPC focus, sight,
behaviour runs, situation updates and disguise loads per player;
`heroes <part> off|on` (perception, cover, behaviour, situations, disguise,
hitman)
switches one part back to host-only behaviour while the game runs, to find
which part a problem comes from (the command lives in the uncommitted
`Commands.cpp` with the items work).

Debug commands (CoopCore, `zhm/cmd.sh`): `heroes`, `nearactors <slot>`,
`nearnpc`, `situations`, `zones`, `herokeywords`, `keywords <slot>`,
`areas <slot>`, `volumes`, `herorefs`, `perceptibles`, `netsystems`,
`guidcallers on|off`, `doors`, `door <addr>`, `items`.

### Live test 2026-11-27/28 (Paris, any-mission co-op)

Fixed:

- one combat situation for everyone: an NPC joining combat (0x1407A9B70,
  NPC actor at record+0x88) takes the first unfinished `ZCombatSituation`
  (group type 0x15 at +0x28, finished flag +0x1448) in the list
  (0x143154B30, count 0x143154E10) about whoever, and creates one (0x140140CC0)
  only when there is none, about the hero of the NPC's hero relation. Guards
  fighting the client joined a fight about the host. Now combat situations
  about other heroes are hidden from the search while an NPC joins, and the
  join runs as the NPC's focus player outside the per-player steps.
- NPCs in a situation about a player (combat, close combat, stand-off,
  arrest, trespassing, disguise; dead body and investigation situations also
  name a hero but are not about one) take that player as their focus before
  any other rule, and their running behaviour switches with them.
- the client's HUD status flickered once a second: its own hitman sensor
  completing a cycle copied its local hero state to the HUD between the
  copies of the host's state. The client now copies only the host's state.

Still wrong: with every engaged NPC focused on the client and every
situation about the client, guards shoot the host, far away and doing
nothing. The host's Hitman really is hit (hit handler `ZHitman5` vf5
0x1402EE470 on the host's Hitman, through bullet impact processing
0x1406EA610 <- 0x1406E5D10 <- 0x1406E5830 from a frame update): the bullets
fly at the host. Hits apply to the Hitman struck (`FUN_1402EE360` on itself);
the same handler sets `AISET_HMTakingDamage` (0x8E) on the AI's one hero
(the host) whoever is hit. Most of those NPCs "see" no player or only the
host (`engaged` command): sight facts about the client are rare even in its
fight. Leads: the aim target is taken outside the swapped steps (from the
NPC's hero relation `ZKnowledge+0x48`, which is the host's there, or from the
visibility sensor's one hero perceptible, +0x1A8), and the client is not
seen as the hero. `engaged` (host) lists engaged NPCs with focus, situation
player, conditions and who they see; `situations` now prints each
situation's class and member count.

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

The per-NPC perception (`0x1404201A0`) works on the NPC's `ZKnowledge`
(`actor+0x2E8` vf `0xA0`: attention `+0x64`/`+0x68`, perception state
`+0x6C`, last values and time `+0x74` to `+0x80`) and its relation to the
hero (`ZKnowledge+0x48`), and sets or clears facts by id (`0x14017D440` set,
`0x14017D680` clear; ids are `EAIEventType`). Behaviour reasons from those.
The attention fields are one per NPC; the facts are per relation, so per
known character (see Knowledge).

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

### NPC focus (step 2)

Superseded by Knowledge below; kept for what was learned along the way.

Sight facts (live, `perceptibles` command): every character has a perceptible id (hero interface `0x144628D48`
vf `0x28`). The registry `DAT_1430CBC80` (+0x38 list: groups with a range into
an array of 0x10-byte entries, id at +0xC) holds rays for every perceptible,
and the client's Hitman is in it: rays from NPCs to the client are cast. The
result step (`0x14042E400`) turns sightings of any perceptible into
`AIET_InSight` facts on the NPC's relation to it; its comparison with the
hero id (+0x1A8) only feeds +0x200.

Situations carry their hero: a stand-off against the host (type 17,
`AIST_StandOff`) had the host's Hitman entity at +0x20 and its knowledge node
at +0x18.

`ActorSpatial` (entity ref at actor+8) gives wrong positions: use the SDK
`TEntityRef<ZActor>`.

The trespassing situation UI below is a different indicator: `ZTrespassingUIEntity`
(`0x1401F99D0`) looks for an active trespassing situation (type 7 in the
situation list `DAT_143154B30`) and checks its hero's condition `0x14` and
distance. Situations are host-only AI objects for the one hero: the next
layer.

## Knowledge: how the AI knows the Hitman

The AI does not keep "the Hitman" in each NPC. It keeps knowledge nodes and
relations between them (names in `re/findings.tsv`):

- Knowledge node: one per known entity (characters, items, ...), pool
  `*0x14307B868`, 0x200 bytes, index = offset >> 9, refcount +0x1F0. Kind at
  +0 (1 hero, 2 actor, 3 item, ...), the entity at +8, its conditions (the
  "condition set" `ConditionSet_*` works on) at +0x18/+0x9C, last transform
  +0x1A0. Nodes are listed in `DAT_14305D3E8`; non-hero nodes are also in an
  entity -> node map (`DAT_14305D3F8`). Hero nodes are found by their
  entity in the list (`0x140179B70`) or made (`0x140179520`).
- Relation: what one node knows about another, 0xA0 bytes, in a map keyed by
  both node indices (`DAT_1429AA4E0`, find `0x14012E480`, get-or-make
  `0x140179F40`). Refcount +8 (freed at 0, `0x1400DAB80`), target node
  +0x10, facts +0x18 (bits for ids < 6) and +0x20 (u16 indices into the fact
  pool `*0x1430DDBA0`, count +0x40), last known transform +0x50, its time
  +0x90.
- Conditions on a node (`ConditionSet_Has` / `ConditionSet_Set`) are
  `EAISharedEventType` (SDK `Enums.h`): `0x14` `AISET_Trespassing`, `0x8C`
  `AISET_HMTrespassing`, `0x8D` `AISET_HMInEntryArea`, `0x89`
  `AISET_BeingEscortedOut`, `0x2D` `AISET_InCover`, `0x0F` `AISET_Agility`,
  `0x0C` `AISET_BeingWatched`, `0xB1` `AISET_Hunted`, `0xAF`
  `AISET_InCombat`, `0x31` `AISET_WeaponEquipped`, `0x139`..`0x13B` gunshot
  sounds, ...
- Facts: 12 bytes `{id, start, end}` (times = game time `0x143C1C8A0` >> 12,
  end -1 = never; top bit of id = inactive). Fact ids are `EAIEventType`
  (SDK `Enums.h`): `0x42` `AIET_InSight`, `0x31`/`0x32` gunshot / Hitman
  gunshot, `0x1B`..`0x1E` silenced shots, `0x11` `AIET_DisguiseSuspicious`,
  `0x55` `AIET_ForcedIllegal`, `0x12` `AIET_DamagingMe`, ...
- An NPC's `ZKnowledge` (`IActor` vf `0xA0` at actor+0x2E8, the SDK's
  `ZActor::m_pKnowledge`): its node at +0x18, attention +0x64, perception
  state +0x6C..+0x90, and its relation to the hero at +0x48 (set by
  `0x14017ABC0` on actor setup and revive).

"The Hitman" is one node: word 0 of the actor manager's hitman sensor
(`*(*0x1430DF5B0)`, the same "condition set" `Heroes.cpp` sets per player).
About 250 functions read it: situations (trespassing, combat, close combat,
sentry, sniper combat), behaviours (escort, aim reaction, deliver weapon),
the security cameras, crowd events, items, movement modes (close combat,
frisk, surrender, show item), disguise sensor, sight setup.

How events reach NPCs, per player:

- Sight (`0x14042E400` → `0x14042FA40`): `AIET_InSight` on the NPC's relation
  to whatever it sees, the client's Hitman included, on the host.
- Sounds and AI events (`0x14042B7E0`): the emitter's node is the hero node
  when the emitter is a Hitman controlled on this machine
  (`IControllableCharacter` vf9 `0x1402E0640`; any Hitman while running as its
  player), else the emitter's own node. So the client's shots land on NPCs'
  relations to the client's node.
- Perception (`0x1404201A0`, `0x1404228B0`): reads the NPC's hero relation
  (+0x48) for sight and events, builds attention on `ZKnowledge`, sets
  knowledge facts and conditions, adds to the sensor's hero state.

Checked in the code (2026-11-18): a Hitman's perceptible aspect
(`ZPerceptibleAspect::vf6`) gets its node through the same entity search
(`0x140179B70`) as `SetHero`, and hero nodes carry the id `SetHero` matches
on (`KnowledgeNode_Create` sets +0x1E0 from the hero interface), so the node
the client's sight facts go to is the node of the client's sensor.
`ZActor::ReviveActor` passes `IActor::Knowledge()` (vf `0xA0`) to
`ZKnowledge_SetHeroRelation`: the +0x48 perception reads is the one the game
sets.

### Sight and cover

The visibility sensor (`0x14042CBB0`) casts rays from NPCs to every
perceptible, but drops rays to the hero (+0x1A8, the local player's
perceptible id) that its cover (`0x1404301E0`, `AISET_InCover`) or agility
pose (`0x140430500`, `AISET_Agility`) shields, from a block the cover step
(`0x14042FEF0`) fills each frame (+0x1B0 cover, +0x1C0 flags, +0x1C4
position, +0x1D0 facing). Other characters get no such culling, so the
client was easier to see in cover than the host. `Heroes.cpp` runs the cover
step as each other player (their sensor in the actor manager, their
perceptible id in the block) and, from a stub at both target comparisons
(`0x14042D878`, `0x14042DAB9`: `CMP [RBX+0xC],EAX`), swaps in the block of
the player the ray goes to.

So everything an NPC learns about the client is already recorded on the
host, on its relation to the client's node; what was missing was perception
looking at that relation. `Heroes.cpp` now runs an NPC's perception with the
focus player's node in the hitman sensor field and the NPC's relation to
them at +0x48 (a held reference keeps that relation alive, as +0x48 does).

Threading: the swaps (hitman sensor field, +0x48, the visibility sensor's
hero block) last only for one call inside the actor manager's frame update
(`0x14016FCC0`), which runs the sensors one after another. Code running at
the same time on job threads would see them; the per-actor job seen so far
(`0x14014A260`, from a `JqCallable`) does not read the hero node.

### What is still single-hero

- Behaviours and situations run as their focus player since 2026-11-18
  (`Heroes.cpp`): behaviour tree evaluation and behaviour fibers per NPC,
  situation updates per situation (as the player most members focus on).
  A situation is one entity per type and area: two players trespassing in
  the same area share one, which then follows one of them.
- The client's "being watched" HUD value (below).
  What the code shows so far (2026-11-18):
  - Situations are level entities (`ZTrespassingSituation`,
    `ZStandOffSituation`, `ZArrestSituation`, ... constructors at
    `0x140619320`..`0x1406199B0`), one per type and brick, not one per
    hero. Active ones are listed in `DAT_143154B30` (count `DAT_143154E10`,
    type +0x28, done +0x1448); about 40 functions read that list, and the
    actor manager's frame update looks types 0x15, 9 and 8 up in it.
  - `ZTrespassingSituation::vf34` (`0x140604690`, its update) reads the hero
    node from `*0x1430DF5B0` (conditions `0x14` trespassing, `0x89`,
    `0x8D`) and does its own local player lookup; +0x20 is its group (member
    list at +0x38, count +0x1038), not a hero. The earlier reading of +0x20
    as the situation's Hitman needs rechecking.
  - So one situation instance serves one hero at a time. Two players
    trespassing in front of different guards need two instances; running a
    single instance as different players would mix their state.
- The AI tick (`0x14016D2F0`, host; clients return early) in order:
  behaviour scheduling (`0x140170740` / `0x140170340`: which actors get
  their behaviour tree re-evaluated this frame, flags in the behaviour
  slot), the sensors (`ZActorManager::FrameUpdate_maybe`), the situation
  manager (`0x140141440`, `ZActorManager+0x10FB0`: each situation's update,
  vf `0x110`, list `+0x74CE0` = `ZActorManager+0x85C90`), then behaviour tree
  evaluation for the scheduled actors (`0x14043B2E0` → `0x14043BC20` per
  actor). All of it runs one after another on the calling thread.
- Behaviour service (`Globals::BehaviorService`, `0x14305D400`): a 0xF8-byte
  slot per actor index (`ZActor+0x119C`) from +8: actor +8, re-evaluate
  flag +0x20, flags +0x2C, chosen behaviour +0x78, active behaviour object
  +0xE0 (a `ZActiveBehavior`: vf1 its update, vf2 animation events, vf5 its
  output for the animation job). `0x14043BC20` evaluates the actor's
  compiled behaviour tree and picks the next behaviour.
- Per-actor animation work runs in job-system lambdas (`0x1404384A0`
  schedules them; `0x14014A260` reads each actor's active behaviour output),
  so those parts may run on several threads at once. A global swap (hitman
  sensor field, `ZKnowledge+0x48`) is only safe in the sequential steps
  above (perception, situation updates, behaviour tree evaluation), not
  inside those jobs.
- Behaviours run as fibers: `0x14043B3C0` (in the AI tick, for the actors in
  `ZActorManager+0x8530`) makes the chosen behaviour (factory `0x1404A9A80`)
  the slot's active one (+0xE0) and runs it in a `ZFiber` (entry
  `0x14043BBD0`: the behaviour's vf1, which yields between frames; slot at
  fiber+0x10) resumed by `0x140E4DC10` (boost `jump_fcontext` on the calling
  thread). Behaviour tree evaluation makes temporary behaviours and asks
  their vf1 too. Both are sequential, so both can run as the NPC's focus
  player.
- The client's "being watched" HUD value (visibility sensor +0x200) is only
  computed for the host.
- `ZKnowledge` attention is one per NPC: a focus switch keeps it (focus only
  switches when it is 0).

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
