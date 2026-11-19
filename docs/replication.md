# How HITMAN 3 replicates co-op state

Findings from HITMAN3.exe 3.290.1 (Ghidra project in `.re/`, live checks with
`zhm/cmd.sh`). Addresses are virtual addresses (image base 0x140000000).

## Replicas

Everything synced goes through a replica object. Three virtual methods
define it:

- slot 16 writes the state to send
- slot 17 reads received state and applies it
- slot 19 sets it up; the byte at `+0x30` it sets is "this machine is the
  authority" (it sends; the others receive), `+0x20` the update priority

| Replica | Carries | Authority |
| --- | --- | --- |
| `ZHM5InputReplica` | the local player's whole input: 8 axes, 106 values, button bit sets | the player's own machine |
| `ZHM5MainCameraReplica` | the player's camera (aim) | the machine whose camera it is (`camera+0x780`) |
| `ZPlayerCharacterGhostReplica` | the player's character state | the player's own machine (created only there, `0x140115750`) |
| `ZSpatialGhostReplica` | a transform | where it is created |
| `ZHeroGameStateReplicator` | Hitman flags (`ZHitman5+0xE28`) and a few state bytes | the machine controlling the Hitman (`IControllableCharacter` at `+0x300`, slot 9) |
| `ZSubcontrollerReplica` | Hitman subcontroller state | as above |
| `ZEntityBaseReplica` and its subclasses: `ZActorReplicator` (NPCs), `ZItemReplicator`, `ZAccessoryItemReplicator`, `ZLinkedEntityReplicator` (animation), `ZPhysicsObjectReplica` | world entities | the host (network state bytes `+0x13` and `+0x11 == 1`) |

## What that means in play

The host owns the world (NPCs, items, physics, animation). Every machine
simulates every player's Hitman from that player's replicated input and
camera.

- Aiming and shooting work: the client's input and camera reach the host,
  which fires with its copy of the client's Hitman; NPC reactions are host
  state and reach everyone.
- Walking works both ways once the joining player's Hitman leaves its spawn
  cover (see Movement below).
- Items a client drops do not appear on the host: items are host-owned, so a
  client's change to its own copy is never sent.

## Network systems

`g_NetFeatureMask` (`0x143195250`, 128 bits) is the set of enabled network
systems, indexed by `ENetworkSystemID` (SDK `Enums.h`); message ids are the
same numbers (`0x2A` = 42 = `NSID_INTERACTION_SUBACTION_EXECUTE_REQUEST`). The
active game mode installs its own set when it activates
(`ZGameModeSniper` vf5 `0x140114670`, from its entity's `+0x30/+0x38`, which
come from its template) and restores the old one after. Systems 16 to 47 are
the synchronous multiplayer ones; the sniper mode leaves some of them off.
About 40 functions check single bits; the ones we know:

| Id | System | Effect |
| --- | --- | --- |
| 22 | `PIN_SIGNAL_RPC` | level-placed `ZPinSignalSync*` entities forward their pin (message `0x16`) |
| 42 | `INTERACTION_SUBACTION_EXECUTE_REQUEST` | clients request actions instead of activating subactions (`ZSubaction::Activate` returns early) |
| 43 | `INTERACTION_SUBACTION_EXECUTE_RESOLVE` | the host answers requests (`0x2B`) |
| 44 | `INTERACTION_SUBACTION_EXECUTE_SIGNAL_RESOLVE` | the host broadcasts each executed subaction (`0x2C`: player id, subaction entity path); clients execute it for that player (`0x14035f350` → `ZSubaction::Execute`) |

The sniper mode enables 1 to 14, 16 to 47 and 49 (read live), so all of the
synchronous systems are on.

## Doors

`ZHM5SingleDoor2::Open (door, {opener, iface}*, flip, computeSwing)` and
`Close (door, {ref, iface}*)` take every door change; double doors call them
per leaf. Flags at `[door+0x238]+8` (bit `0x4` open, `0x2` collision
opened), `+0x344` direction state, `+0x26C` swing (its sign is the side;
computed from the opener when `computeSwing` is set). The door manager
(`DAT_1429A0258`, TArray at `+8` of `{door*, flags}`) lists every door and
updates the active ones each frame (`0x1401B6D30`), closing them on a timer
unless the local player stands in them. Every machine ran all of this, so
doors drifted apart. `Doors.cpp`: the host announces each change (message 3:
path key, open, `+0x344`, `+0x26C`); clients drop their own calls and apply
the host's.

Locks go through `IHM5Door` (door+0xB8): vf20 `0x1401BA170` locks (sets the
lock entity at [door+0x188], fires the Locked output pin, closes an open
door), vf21 `0x1401BA200` unlocks; single and double doors share them. Level
logic runs them on every machine, actions (lockpicks, keys) only on the
host. The host announces each change (message 5: path key, locked); clients
keep their own calls and apply the host's when the last state they saw for
that door differs (built, not tested live).

## Hitman update

`0x1402e5770` updates a Hitman each frame. It asks the current movement mode
(`ZHitman5+0xAA0`, virtual call `+0x58`) for the new transform and applies it
through `ZSpatialEntity` (`0x140f40750` → `0x140f419f0` →
`ZSpatialEntity::UpdateCachedWorldMat`).

## Movement

Every machine simulates every Hitman from that player's input: the client
runs the host's Hitman from the host's replicated input, the host runs the
client's from the client's. The host also replicates each Hitman's
`m_mTransform` (`ZEntityPropertyReplica`, applied through
`ZInterpolatedProperty`), which blends toward the host's position.

A joining player's Hitman starts in `ZHM5MovementCover` (its spawn by a
car) and on its own machine never switches to `ZHM5MovementLocomotion`,
so local input cannot move it and its local update overwrites the host's
position every frame. The host's copy of it does switch. CoopCore switches
it for the first seconds after spawn through the game's own
`ChangeMovement` (`0x1402f6e60`, `(ZHitman5*, index, ?, bool)`; movement
modes at `ZHitman5+0xAA8`, current one at `+0xAA0`); after that it walks
and stays in sync. Why it never leaves cover on its own is still open.

Movement flags: part of the Hitman flags (`ZHitman5+0xE28`) is derived from
the current movement mode on each mode change (`0x1402EB6C0`: 0x10000000
type 4, 0x8000000 types 2/5/6/7, ...), but `ZHeroGameStateReplicator`'s read
(`0x1400EBD80`) overwrites the whole word on every non-controlling machine.
A remote Hitman's movement bits then described its owner's mode while the
local copy simulated another, and code that pairs the bit with the local
mode object (`GetMode4Entity`, `0x1402E4C30`, used by the overlap check
`0x1402ED580` and the agility check `0x14076E110`) read an empty entity and
faulted on the host. `HitmanUpdate.cpp` re-derives the movement bits from the
local mode after each read (not tested live; the guards stay until it is).

## Actions

World actions (doors, closets, item pickups) are `ZHM5Action`s with
`ZSubaction`s, registered in one global `ZHM5ActionManager`
(`0x142fec660`, `TArray<ZHM5Action*>` at `+0x8`).

Prompts: each frame the action manager raycasts from nearby actions to the
viewer and stores "occluded" at `action+0x192`; the local player's prompt list
(`0x1430ce380`, built by `0x140347bc0`) skips occluded actions. The pass is
two updates every Hitman registers (`0x1402e5640` schedules, `0x1402e5670`
collects; called with the `ZHitman5`). It is written for one hero: with two
Hitmen the second collect drops raycasts in flight and leaks handles, so all
nearby actions stay occluded. CoopCore runs it for the local Hitman only.

Performing an action is networked:

1. The local player asks (`0x14035f020`, `(?, ZEntityRef* hitman, ?,
   {?, action}*)`). A client sends message `0x2A` (player id, action) to the
   host; the host performs it and sends `0x2B`.
2. The host receives `0x2A` (`0x14035e760`), finds the player's Hitman by
   id and performs it; clients receive `0x2B` (`0x14035ec60`) and do the
   same.
3. Performing is `0x1401c4400 (action, ZEntityRef* hitman, ?)`; it activates
   the `ZSubaction` (vf7, `0x1401c5470`), which on a client returns early: only
   the host runs the action's logic.
4. The action's entity graph then fires pins, often seconds later after an
   animation. On a client these pins arrive with the host's replicated entity
   state, before the `0x2B` message.

The pins pick "the local player" with an inlined loop: each player's
`ZNetPlayer` GUID (`+0x58`) against `RakPeer`'s own GUID (vtable slot 50,
`0x1411416c0`). Grep a decompile for `+ 400))` on `DAT_143194fd0 + 8` to spot
it. Known ones: `ZClosetEntity` hide pin (`0x1404f9090`) and get-out pin
(`0x1404f91e0`).

How CoopCore makes them act for the right player (`Actions.cpp`):

- `RunAs(slot, call)`: while the call runs, the GUID getter returns that
  player's GUID, so every inlined lookup inside resolves to that player.
- Who to run a pin as: on the host, the player who last performed an action
  (it performs them all); on a client, the local player if it asked for an
  action in the last seconds, otherwise the other player.
- Requests that make no sense for the asking player (the get-out prompt of a
  closet someone else hides in) are refused in the request function, before
  anything is sent; refusing later still broadcasts `0x2B`.

Outfits: `ZHeroOutfitModifier` (pin `0x58f18a91` at `0x140626ED0` drops the
hero's outfit as a bundle and calls `ZHitman5::SetOutfit` (`0x1402F2D20`);
pin `0x26fc050f` at `0x1406270A0` reads the hero's outfit) acts on its
template property hero (`TEntityRef<ZHitman5>`: entity +0x18, pointer +0x20),
the scene's one Hitman. CoopCore swaps in the pin actor's Hitman for both
pins (`Actions.cpp`), as for the closets.

## Loadout

The co-op contract keeps the sniper maps' character setup (Peacock's sniper
planning needs it), which hands both players the sniper co-op rifles; the
inventory replica also made them again as stand-ins. `Loadout.cpp` refuses
world inventory requests (`0x140DE8430`; refused = the invalid ticket
`*0x1430CE4D4`, which every caller handles) for the nine `FIREARMS_SC_*`
rifles in scenes other than the sniper maps.

## Items

`ZItemReplicator` (host authority) carries an item's inventory flag, slot,
holder, physics flag and transform; clients apply it in vf17
(`0x14032ce30`). A replica's network id (`+0x28`, set in
`ZEntityBaseReplica` vf19, `0x141000e40`) is a CRC32 of the entity's path
(`0x140f1e1b0`: root id, up to ten child ids, count at `+0x58`); entities
without a path get -1 and are not replicated.

Level items have the same path everywhere and sync. Items created at runtime
(loadouts, `ZCharacterSubcontrollerInventory::CreateItem`, `0x14074daf0`) get
a root id of a fixed base, a per-character nibble and a per-character counter
(`0514f1c703b4…5`, `…b5…5`). Each machine creates a different set of items
for the same Hitman, so the counters and ids differ and those items never
sync: a dropped loadout item exists only on the machine that dropped it.

CoopCore now takes an item's count from its repository id (`Items.cpp`), so
the same item gets the same id everywhere and its replica pairs up. Each
owner still creates one extra local-only weapon per Hitman; that is harmless
now.

A character's inventory is a replica too (`ZCharacterSubcontrollerInventory`
vf28 writes, vf29 `0x140748830` reads; the controlling machine is the
authority), but it only carries the repository id of the item in the hand.
On a change the reader takes the old hand item out (`0x1408c7e60`) and, if
the new one is not in the inventory, creates it (`CreateItem`, type 2). It
cannot tell a drop from putting the item away.

Dropping is `0x1408c31f0 ({inventory, ?, hand list*}*, TArray<{ZEntityRef,
IItem}>*)`, started by an animation event of the character's state machine
(`ZState…` states fed by `SCharacterRequestContext…` requests; there is no
drop state). A copy of a remote Hitman runs it from the replicated input most
of the time, not always. Putting an item in a hand is `0x1402ef2d0 (hitman,
{ZEntityRef, IItem}*, hand)`: add to the inventory (`0x1408d0650` on
`[inventory+0x40]`), then equip (`0x1408ce220 ([inventory+0x40], item, right
hand, 0, 0)`). A Hitman's inventory: QueryInterface (`0x140f12dd0`) of
`[[ZHitman5+0xf28]+0xb8]` for type `0x1446310d0`. An item's entity ref is its
object +0x8 and its IItem +0x20 (`ZHM5ItemWeapon`).

### What CoopCore does (`Items.cpp`, `Net.cpp`)

- Item ids from the repository id: replicas of runtime items pair up.
- `Net`: our own RPC4 slot `H3COOP_CORE` on the game's connection (register
  `0x14117c070 (rpc4, name, callback, 0, ctx)` on `ZNetworkComponent+0x18`,
  send with Signal `0x14117c6c0`; callbacks get `(BitStream*, Packet*, name,
  ctx)`); messages are a type byte and a payload.
- A player's own drops are announced (message 1: slot, item path hash).
  Other machines drop that item from their copy: when its hand empties (the
  hand removal from the inventory update is held back and replaced by the
  drop), or after a second by looking the item up by key (a registry of
  items from the item replicas' tick methods).
- Hand removals from the inventory update wait 1.5 s and are skipped for
  items dropped in the last 15 s (matched by either pointer the game passes:
  the drop hook gets the entity ref, the removal the other one).

### Where items stand (2026-11-17)

- level items sync; a client's drop shows on the host and both can pick it
  up; the host's drops and pickups work for the host
- after the host picks an item up, the client cannot pick it up any more
- the host's drop reaches the client (replayed by key), but when the host
  picks its item up again the client's copy of the host holds nothing (holding
  animation, no model): the item replica puts the synced item in the copy's
  inventory (`0x140e1d050` from the replica's vf17) and the hand-only
  inventory update finds it there, so nothing equips it

### Work in progress (uncommitted in `Items.cpp`)

Still uncommitted (jj working copy): `Items.cpp`/`Items.h` (item registry,
replay by key, destroy sync, client-side detach after drops, the `items`,
`drop`, `detach` debug commands) and `Commands.cpp` (all newer debug
commands; it includes `Items.h`, so it is committed together with the item
work). Several earlier item tests were misread because both games on one PC
read every key (fixed since, `Focus.cpp`), so the item tests need redoing.
The item model and the plan (host owns every item change) are in
`docs/items.md`; items wait for the multi-hero AI, since pickups and drops
involve NPCs (illegal items, witnesses).

## Melee (built 2026-11-19 in `Melee.cpp`, not tested live)

Movement modes: each frame `0x1402EB2E0` asks the 37 modes at `ZHitman5+0xAA8`
in order whether they want to start (vf6) and whether the current one can be
left (vf15, `+0x78`); vf5 (`+0x28`, called with the current mode) evaluates
requests. Every machine runs this for every Hitman from that player's
replicated input (`IControllableCharacter` vf10, per-player input buffers).

Player-started melee (takedown, snap neck, push, kick, context kills): the
victim comes from a per-Hitman struct at `ZHitman5+0xE90` (0xE0 bytes; victim
`{ref +0x90, ZActor* +0x98}`, Hitman at `+0xD8`), filled each update by
`0x1400F1190`. It and the takedown start (`0x14066A3A0`, from
`ZMovementTakeDown` vf5) take position and direction from
`ZCameraManager::GetActiveRenderDestinationEntity` (`0x14119CF10`, then
`IRenderDestinationEntity::GetSource`, slot 5): this machine's own camera. So
the host's copy of the client's Hitman picks victims from the host's view.
Each Hitman's own camera is `TEntityRef<ZHM5MainCamera>` at `ZHitman5+0x13A8`
(`+0x780` on the camera: controlled here). `Melee.cpp`: while those two run
for a Hitman controlled elsewhere, the camera lookup returns a stand-in whose
`GetSource` gives that Hitman's camera ref (other slots forwarded to the real
one by small thunks). Other callers left as they are: `ZHM5MovementLocomotion`
vf26, `0x1406D2910`, `ZHM5MovementHideInCloset` vf10 (walking already stays
in sync).

NPC-started close combat: the AI posts `(actor {ref, ZActor*}, type)` into the
Hitman's close combat queue, `0x1403FB0D0 (consumer, actor*, type)`; consumer
= `*(ZHitman5+0x800)+0x58` (its Hitman at `+0x2D8`), four 0x60-byte slots at
`+0x30` (actor ref, `+0x38` actor, `+0x44` type, `+0x78` done). `ZHitman5`
vf34 posts type 0x1A; `ZHM5MovementCloseCombat` vf6 starts when the queue has
an event. Only the host runs AI, so the client's own Hitman never gets one
(no prompts). `Melee.cpp`: the host sends each event taken for another
player's Hitman (message 6: slot, the actor's entity key, type; repeats of
the same event at most every 0.5 s); that player posts it on its own
Hitman's queue (the actor found by key among the active actors). Their
button input then reaches the host's copy, which resolves the fight.

Throws: NPC targets (`ZThrowTargetNPC` vf23) only check the NPC.
`ZThrowTargetGeneric` vf23 (level throw targets) judges against the local
Hitman (inlined GUID loop), so a remote Hitman's throw at one is checked
against the wrong Hitman; its caller is not found yet. A throw on the host
also needs the item in the host's copy of the thrower's hand (Items, open).
Distractions (shots, drops, throws) not traced yet.

The local player's prompt pass `0x1403477F0` (prompt builders `0x140470F90`,
`0x1404718B0`, `0x140472350` melee prompts, `0x140472820`, then
`0x1402FEC10` asking each mode for prompts) is HUD only and right as is.
