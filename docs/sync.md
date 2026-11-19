# Sync status

What works for each player in the co-op Final Test, and what does not. The
host seems fine; the problems are on the client. See `replication.md` for
who owns what.

Legend: ok, broken, ? (not tested yet).

## Player

| Mechanic | Client | Notes |
| --- | --- | --- |
| walk, run | ok | after the spawn cover switch; a little lag |
| crouch, stand | ok | |
| jump over ledges | ok | |
| take cover | ok | |
| aim, shoot | ok | |
| kill by shooting | ok | |
| "mission points" (watch/listen spots) | probably ok | |
| holding the rifle | broken | hands or stance look wrong; equip/unequip "mirroring" was both games on one PC reading every key (fixed, `Focus.cpp`) |
| pick up items | partly | level items ok; after the host picks an item up the client cannot (see replication.md, Items); the host refuses requests for actions it has off (a living guard's weapon could be taken) |
| drop items | partly | a client's drop shows on the host and both can pick it up; a host's re-picked item shows no model in its hand on the client |
| interact (doors, objects) | partly | prompts work; doors open, close and swing the same way on both (host-authoritative, `Doors.cpp`); lock state: host-authoritative since 2026-11-18, not tested live |
| hide in containers | ok | each player hides and gets out on both screens; the other player's stray get-out prompt is refused |
| disguise | built, not tested | `ZHeroOutfitModifier`'s pins changed the outfit of their template hero (the scene's one Hitman); they now act on the pin actor's Hitman (`Actions.cpp`). Its "outfit changed" timer still goes to the local hero state |
| melee: subdue, kill | built, not tested | victims picked with each Hitman's own camera; NPC-started close combat sent to the player it is against (`Melee.cpp`, replication.md "Melee") |
| drag, dump bodies | ? | |
| throw items | ? | |
| client dies, gets arrested | ? | |

## NPCs and world

| Mechanic | Client | Notes |
| --- | --- | --- |
| NPC state reaches the client | ok | host-owned |
| NPCs see the client | in progress | client trespassing is computed and shown on its HUD; guards do not react yet (`ai.md`) |
| bumping into NPCs | broken | no reaction |
| shots near NPCs | partly | they react, but aggro on the host, not the client |
| distract by shooting | broken | |
| alarms, cameras, guards searching | ? | |
| bodies found | ? | |
| doors opened by the other player | ok | lock state: see above |
| objectives, mission end, scoring | ? | |

## Likely causes

Grouped so one fix may clear several rows. These are guesses to check, not
findings.

Fixed so far: world action prompts (the action manager's occlusion pass ran
once per Hitman), and actions a remote player triggers acting on the local
Hitman (closet hide pin; `Actions.cpp`).

1. The client's own Hitman is not set up as a fully local player. It also
   never left its spawn cover by itself (README, Next 2). Candidates: item
   pickups, interactions, disguises and melee only run where the action
   system treats the Hitman as local. The host's copy of the client does
   pick up the item, so the action runs there.
2. Host world logic only looks at one player. NPC perception, disguise
   checks, bumps and threat attribution probably use the local player
   (`SDK()->GetLocalPlayer()`-like lookups) instead of every Hitman. That
   explains why NPCs aggro on the host when the client shoots.
3. Items are host-owned (`ZItemReplicator`), so a client drop or pickup on
   its own copy is never sent. Either the client asks the host to do it, or
   the host's result must reach the client's inventory.
4. Animation is host-owned (`ZLinkedEntityReplicator`). The rifle hold may
   be the host's animation state fighting the client's local one, or a
   missing IK or attach setup on the client's Hitman.

## Order

1. Cause 1: what makes a Hitman "local" for actions; fix pickups and
   interactions on the client first, since melee and disguises use the same
   path.
2. Cause 3: drop and pickup sync with the host.
3. Cause 2: NPC perception and reactions to every Hitman.
4. Cause 4: rifle hold.
5. Test the ? rows.
