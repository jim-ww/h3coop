# Items: how the game moves them, per machine

HITMAN3.exe 3.290.1. What is established from the code and from live state;
open questions at the end. See `replication.md` for replica ownership and
`Items.cpp` for what CoopCore does today.

## Objects

- Item object (`ZHM5Item`, `ZHM5ItemWeapon`): entity ref at `+0x8`, `IItem` at
  `+0x20`. `+0x38C` flags: bit 0 attached to a holder, bit 3 physics off.
  `+0x388` attach slot (-1 in hand, 76 seen on NPC holders, 0 when free).
  `IItem` vf `0x58`: holder (`ZEntityRef*`), vf `0x68`: set holder, vf
  `0x2A0`: `{?, ZSpatialEntity*}` (world matrix via `0x140F42170`, translation
  at `+0x30`).
- Holder attachment: `ZAttachmentHandler`, attach `0x140E1D050 (handler,
  {ref, iface}*, slot)`, detach `0x140E1DC50 (handler, {ref, iface}*)`; detach
  first notifies the item (iface vf `0x3B8`), then clears the slot that holds
  it. `iface` is the item's QueryInterface for `0x1446283E8`.
- A Hitman's handler is `[inventory+0x50]` (the same pointer sits at the
  Hitman entity's `+0x410`). NPCs expose theirs through QueryInterface for
  `0x144627C50` (`ZActor`) `+0x60`; Hitmen do not implement that interface.

## Replicas

- `ZItemReplicator` (host writes vf16 `0x14032CD00`, clients read vf17
  `0x14032CE30`): attached bit, slot, holder, a physics-related bool, the
  physics-off bit, a physics-component bit, transform. The read sets the
  holder (`IItem` vf `0x68`) and the transform always, but changes the
  attachment only through the holder's `ZActor` interface: for items held by
  Hitmen the attached bit and slot are never applied on clients.
- Inventory subcontroller (`ZCharacterSubcontrollerInventory` vf28 write
  `0x140748710`, vf29 read `0x140748830`; authority: the machine controlling
  the Hitman) carries only the repository id of the right-hand item. On a
  change the read looks the id up in a pending list (`inventory[1]+0x30`,
  0x60-byte entries, id at `+0x18`); if absent it takes the old hand item out
  (`0x1408C7E60`) and creates a new local item from the id (`CreateItem` type
  2). So a client's copy of another player's Hitman holds a local stand-in,
  never the synced item.
- Animator subcontroller (vf29 `0x14075A4B0` → `0x140872340`): AimVertical,
  AimHorizontal, ReloadSpeedCoef, State_FullBody, State_RightHand,
  State_LeftHand, CharacterBodyType, Sneaking.

## Who changes items (code map)

Every inventory change goes through a few functions; their callers (one
`xrefs` run over all of them) group into:

- Hero item actions (`ZHeroItemAction`, a level/template entity): its pins
  do the hero's item work. `df1c3780`: add to inventory and equip
  (`Inventory_Add` + `Inventory_Equip`), the pickup into the hand.
  `80d7ed31`: remove from hand. `b3f7bfe7`: `ZWorldInventory::DestroyItem`.
  `b5dc7cc9` / `3649518a`: place the item in the world (world matrices).
  `DetachAndReleaseItem`. None look up "the local player"; they act on the
  hero at `+0x20` (a `ZHitman5`), which is a property from the template.
  `ZHeroItemAttachment::pin_Attach` / `pin_Detach` attach items to the hero.
- Hitman pickup state (`ZStatePickup`): entered with a pickup action request
  (types 10 right hand, 11 left hand) holding the item `{ref, IItem}`; stores
  it as the inventory's pending pickup (`inventory+0x2D8/+0x2E0`), plays the
  animation, then on completion (vf18) either calls
  `ZHitman5_PutItemInHand` or fires the animation event `PICKUP_R` /
  `PICKUP_L`.
- Drops: `Inventory_DropItems` has ~22 callers (animation event, throw,
  place, holster code, lambdas); the animation path is
  `Inventory_OnDropAnimEvent_maybe`.
- Creation: `CreateItem` (loadouts, the inventory replica's stand-ins) and
  `ZWorldInventory::RequestNewItem (repId, callback, entityId, loading,
  parent, creator)` (item spawners, NPC inventories); destruction:
  `ZWorldInventory::DestroyItem` (hero item action, NPC death, consumers).
- `ZAttachmentHandler::Attach` (`0x140E1D050`) is only called by the item
  replica; the hero's own pickups attach through `ZHeroItemAttachment`.

## The model (what each machine does)

1. A world action (pickup, put away, take out the rifle) is performed on the
   host and broadcast; every machine executes it (`0x2C`).
2. Its pins drive `ZHeroItemAction` / `ZHeroItemAttachment`, which change
   the inventory of their template's hero.
3. The host's item replica then sends the item's attached bit, slot, holder
   and transform; clients apply holder and transform but not the attachment
   for Hitmen.
4. The inventory replica sends only the right-hand item id; clients create a
   local stand-in for other players' Hitmen.

If the template's hero is "the local Hitman" (to check), step 2 runs on each
machine's own Hitman: the host's pickup or rifle put-down also happens to the
client's Hitman, which matches the flows below.

## Flows seen live

Taken with both games on one PC reading every key (fixed since,
`Focus.cpp`); retest before relying on them.

- Host drops its item: host detaches it (handler at `inventory+0x50`) and it
  falls; the client's copy gets the transform (same position) but keeps the
  attached bit, so it is not drawn or pickable. Detaching it on the client
  (CoopCore `detach` command) makes it visible.
- Host holsters/puts down the sniper rifle: the drop runs on every machine's
  local Hitman (same stack from the animator's event handling,
  `ZCharacterSubcontrollerAnimator` vf25 `0x140759C70`, reached from the
  Hitman update `0x1402E5770`). The client's own Hitman drops its rifle too;
  the reverse happens when the client holsters. Not the input replica's copy
  into the local device (`0x14032ADC0`): disabling that changed nothing.
- Dropping on a client (its copy's animation, or a replay) does not detach the
  item; only the host's drop does.

## Open

- Which code sets attached bit 0 (no direct writer in the item class; likely
  a whole-byte write in the attach path).
- Why the put-down animation reaches the local Hitman: animator replica
  pairing, or a pin, or a request read from "the local player".
- How a client's pickup request reaches the host for an item the client sees
  only as a local stand-in.
