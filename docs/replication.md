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

Dropping (`0x1408c31f0`, the hand controller and its hand items) is started
by an animation event of the character's state machine (`ZState…` states fed
by `SCharacterRequestContext…` requests; there is no drop state, it is part of
holding/empty-handed). A copy of a remote Hitman sometimes runs it from the
replicated input, sometimes not, so drops are not reliable that way.

Where items stand:

- level items and the host's drops show on the client
- a client's drop: the host's copy usually keeps the item in hand, and the
  host's item state then overrides the client's dropped item (no model, no
  pickup prompt)
- remote hand changes can create duplicates when the inventory update comes
  before the pickup action finishes

Plan: the host owns every inventory change. Drops become requests (an RPC4
slot of our own: register with `0x14117c070 (rpc4, name, callback, 0, ctx)`
on `ZNetworkComponent+0x18`, send with Signal `0x14117c6c0`; callbacks get
`(BitStream*, Packet*, name, ctx)`), the host drops through the character
request system, and remote copies stop creating and removing hand items on
their own.
