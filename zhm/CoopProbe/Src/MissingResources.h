#pragma once

// Logs the resources the game reports missing when it refuses a multiplayer
// match (it then shows UI_CONTRACT_LOAD_ERROR_CONTENT_MISSING_GAMEMODE), and
// which check reported them.
namespace MissingResources {
    void Install();
}
