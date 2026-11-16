#pragma once

// Commands for poking at the running game without rebuilding: the game reads
// coop-<Steam ID>.cmd next to HITMAN3.exe, runs each line and appends the
// results to coop-<Steam ID>.out, ending with "-- done". zhm/cmd.sh writes and
// waits for these.
//
//   players                     the player overview
//   freeze                      hold the game until coop-<Steam ID>.thaw
//                               appears (cmd.sh N --thaw); zhm/build.sh does
//                               this around a build
//   types                       the type registry to coop-<Steam ID>-types.json
//   read <addr> [bytes]         hex dump (default 64 bytes)
//   write <addr> <hex bytes>    write bytes, e.g. "write hitman1+0xe28 00000010"
//   class <addr>                RTTI class of the object at addr
//   move <slot> <x> <y> <z>     put a player's Hitman somewhere
//   updates [slot]              Hitman updates per slot since last asked;
//                               with a slot, skip its updates (-1: none)
//   transforms <slot>           skip only the transform the Hitman update
//                               writes for a slot (-1: none)
//   movement <slot> [index]     a Hitman's movement modes; with an index,
//                               switch to that one
//   snap <slot>                 apply a slot's replicated properties as
//                               received, without blending (-1: none)
//   trace <slot>                record call stacks changing a slot's
//                               transform; shown by "updates" (-1: stop)
//   watch <addr> [bytes]        log every instruction writing there (8 bytes)
//   unwatch                     stop, and list the writers with call stacks
//   where <addr>                module+offset of an address
//   actions <slot> [radius]     registered actions near a player's Hitman
//                               (default 5 m) with their prompt flags
//   hook <addr>                 count calls to a function, the objects it
//                               runs on and its callers (see Probe.h)
//   hooks                       what the hooks saw since last asked
//   unhook <addr>|all           remove hooks
//   scan <value>                where the game's writable data holds a
//                               pointer-sized value (first 64)
//   path <entity>               an entity's path (root id, then child ids)
//                               from its IEntity interface, e.g. a replica's
//                               +0x48; replicas hash it into their id
//   call <addr> [args...]       call a function with up to four integer
//                               arguments (address expressions), print rax
//
// Addresses add and subtract terms: numbers (0x.. hex or decimal), "exe" (the
// game's base), "registry" (ZPlayerRegistry), "hitmanN" (player slot N's
// ZHitman5), "entityN" (its entity), "spatialN" (its ZSpatialEntity;
// position at +0x44) and "[expr]" (the pointer
// stored at expr).
namespace Commands {
    // Checks for coop.cmd now and then. Call on the game's main thread.
    void Update(float p_Seconds);
}
