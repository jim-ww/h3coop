# AI and the hero

HITMAN3.exe 3.290.1. Why NPCs and the client's HUD ignore the client, and
what a proper fix has to change.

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

## Direction

The AI needs a hero per computation instead of one per machine:

1. Hero data per player: a hero state per player (the game's own
   constructor `0x14041C7D0`), filled by running the hero-gathering steps
   with that player as "the local player" (GetMyGUID returning their GUID).
2. Per NPC: decide which player the NPC is dealing with, then run its update
   with that player's hero state in place and that player as the local
   player.
3. Per player HUD state: the client's copy of its own hero state goes to the
   client (it is host-computed, like everything else in the AI).

To find out before building: what the hero state holds and who else reads
it; whether NPC memory (suspicion, disguise, sightings) is per hero or for
"the" hero; how an NPC's update picks targets; which situations keep their
own hero reference.
