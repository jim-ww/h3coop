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

The host runs every character, NPCs and remote players alike; a remote
player's Hitman on the host is driven by that player's replicated input and
camera.

- Aiming and shooting work: the client's input and camera reach the host,
  which fires with its copy of the client's Hitman; NPC reactions are host
  state and reach everyone.
- The host sees the client walk: its copy of the client's Hitman moves from
  the client's input.
- The client does not see itself walk: nothing sends the host's copy of the
  client's Hitman back. The client's own copy never leaves its starting
  movement mode (`ZHitman5+0xAA0` is `ZHM5MovementCover` on the client,
  `ZHM5MovementLocomotion` on the host) and stays at the spawn. In sniper
  co-op players never moved, so this was never needed.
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
