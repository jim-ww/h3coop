#pragma once

// Commands for poking at the running game without rebuilding: the game reads
// coop.cmd from its working directory (Retail/ for the first instance, p2/ for
// the second), runs each line and appends the results to coop.out, ending with
// "-- done". zhm/cmd.sh writes and waits for these.
//
//   players                     the player overview
//   types                       the type registry to coop-types.json
//   read <addr> [bytes]         hex dump (default 64 bytes)
//   write <addr> <hex bytes>    write bytes, e.g. "write hitman1+0xe28 00000010"
//   class <addr>                RTTI class of the object at addr
//   where <addr>                module+offset of an address
//
// Addresses add and subtract terms: numbers (0x.. hex or decimal), "exe" (the
// game's base), "hitmanN" (player slot N's ZHitman5), "entityN" (its entity)
// and "[expr]" (the pointer stored at expr).
namespace Commands {
    // Checks for coop.cmd now and then. Call on the game's main thread.
    void Update(float p_Seconds);
}
