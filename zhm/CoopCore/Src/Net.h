#pragma once

#include <cstddef>
#include <cstdint>

// CoopCore's own messages, sent over the game's connection: an RPC4 slot
// registered next to the game's (RakNet's RPC4 plugin, by name). Messages
// are a type byte and a payload of up to 1000 bytes, reliable and ordered.
namespace Net {
    using Handler = void (*)(const uint8_t* p_Payload, size_t p_Size);

    // Registers the slot once the session's network is up. Call each frame
    // on the main thread.
    void Update();

    // Stops handling messages (the core is being unloaded).
    void Stop();

    // Sends to every other machine in the session (a client reaches the
    // host). False when there is no session.
    bool Send(uint8_t p_Type, const void* p_Payload, size_t p_Size);

    // One handler per message type.
    void Listen(uint8_t p_Type, Handler p_Handler);
}
