# h3coop

Co-op for HITMAN 3, built on the game's own sniper co-op code.

## Peacock plugin

`peacock/h3coop.plugin.js`:

- serves HITMAN 3's sniper page with HITMAN 2's single player / co-op choice
- adds co-op multiplayer presets for the three sniper contracts
- answers multiplayer menu requests for game modes other than versus
- logs every multiplayer request and response (tag `h3coop`)

Install: copy it into Peacock's `plugins` folder and restart Peacock.
