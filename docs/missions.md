# Co-op in any mission

How a normal mission becomes a co-op match, and what is still open. Built
2026-11-19, not tested live yet.

## Flow

1. Both players: the h3coop mod (`out/h3coop.zip`) installed and deployed
   with h3mod, which brings the Peacock plugin and CoopProbe/CoopCore too;
   Peacock restarted.
2. Host: pick any mission in the game's own menus. Its planning page has a
   **Play co-op** button (after Play), which opens the multiplayer planning
   page of that mission's co-op contract. "Invite player" there creates the
   lobby as before.
3. Joiner: SDK menu, "Co-op: join a lobby", Join. The list shows the host's
   name and, if the game puts it into the lobby data, the mission (hover a
   lobby for all of its data).
4. Each picks a character (47 or Knight), start.

## Co-op contracts (Peacock plugin)

- A co-op contract's id is the original's with the last 12 hex digits XORed
  with `0xc0c0a7c0c0a7`. The plugin answers Peacock's contract lookups
  (`getContractManifest`) for such ids by building the co-op contract from the
  original, so every Peacock running the plugin serves the same contract
  without keeping state; the joiner's Peacock too.
- The co-op contract is the original (objectives, location, images, loadout,
  scoring) plus:
  - `Metadata.Enginemodes` `singleplayer` and `multiplayer`
  - `CharacterSetup` multiplayer: the original's single player character (47,
    `44eba719-...`, the id the scene's own Hitman has by default) and Knight
    (`a6e8cd0e-...`, the brick's Hitman)
  - `Data.EngineModesBricks` multiplayer: the original's bricks and
    `assembly:/_pro/scenes/h3coop/h3coop_second_hitman.brick`
  - `Metadata.H3CoopOf`: the original's id
- Which contracts: playable ones (a scene and objectives) of the types
  mission, flashback, elusive, escalation (levels), arcade, featured,
  usercreated, tutorial, campaign, bonus, evergreen, placeholder. Sniper
  contracts keep their own co-op.
- The planning page (`menusystem/pages/planning/planning_page.json`, served by
  the plugin) is the game's own with one more button, shown when the planning
  data has `H3CoopContractId`; the plugin adds that field to Peacock's
  `/Planning` answers for contracts that have a co-op version. The button
  links to page `planning_multiplayer` (as the game's own "go to planning"
  action does when the engine mode is multiplayer).

## The mod (`mods/h3coop`)

- `h3coop_second_hitman.brick`: Knight's Hitman and its hero spawn at the
  scene's origin, nothing else, so one brick serves every scene. In
  multiplayer only spawns flagged for it place a Hitman, and that spawn
  places each machine's local Hitman, so both started at the origin (under
  the world in Paris). `Spawn.cpp` records the level's hero spawns
  (ZHeroSpawn vf6) and, from one to four seconds after the level runs, puts
  every Hitman at the spawn of the contract's chosen entrance
  (`ZContractsManager` `m_EnabledEntranceId`), a metre apart to its right in
  slot order, the way the spawn places one (transform through the spatial
  entity, Hitman and camera reset; setting `m_mTransform` was undone). The
  host places all of them, a client its own. Not tested live.
- The co-op contracts as `.contract.json`: h3mod puts them into the game's
  own contract list (`contracts.ores`), where a joining game looks the
  lobby's contract up; without them the joiner never left its menu and the
  host lost the connection. `mods/gen-coop-missions.sh` writes them from
  Peacock (a second Peacock on a spare port with `H3COOP_EXPORT` set; it also
  checks that every co-op id resolves); 246 contracts. They carry
  `"SMF": {"peacock": false}`, so h3mod leaves them out of Peacock's deploy
  summary: Peacock gets them from the plugin, and as its own contracts they
  had made the menu 6 s slower, long enough for the game to report a
  disconnect. Both players need the mod made from the same Peacock version
  and plugin.
  The plugin's contract lookup hook only resolves co-op ids of contracts
  Peacock lists (map remade at most once a minute; looking up every flipped
  id had made the Hub take 12 s). Freelancer missions are made per run by
  Peacock and are not covered yet.

## Open

- Whether the multiplayer planning page and match start work for non-sniper
  contract types (the Final Test that worked was a sniper-type contract with
  the same scene as the first story mission).
- Per-player loadouts on the multiplayer planning page. Seen 2026-11-27:
  - a pick on the co-op planning page is neither shown there nor used: in
    single player the game saves the loadout at mission start
    (`DefaultLoadoutService/Set`), in a co-op session it sends nothing, so
    the mission starts with the location's saved loadout
  - with `loadoutSaving=PROFILES` Peacock keeps one loadout per location for
    every profile, so with both games on one Peacock the client shows the
    host's saved loadout and outfit; on two PCs each has its own
  - open: where a co-op mission takes each player's loadout from, and who
    creates the client's items (items are host-owned)
- Leaving the co-op planning page for a loadout item list cleared the page
  context, which released the sniper game mode and dropped a joined player
  from the lobby (the host saw a multiplayer error). `Planning.cpp` keeps the
  context for the loadout item pages (0x140BEB6E0, the planning page's game
  mode scope).
- "Replan" on the mission-failed screen in co-op fails on both games with
  "unable to load requested menu" (`UI_MENU_PAGE_OPEN_FAILED`, shown by
  `0x140A72A70`; CoopCore logs the failing page). The failed screen's button
  runs `replan-level`; `0x140A7AA30` then links to `planning_multiplayer`
  (`planning` outside the multiplayer engine mode, `EngineMode` vf `0x70` ==
  2) with `url: planning`, `contractid` (current contract), `backtomainmenu`,
  `replanning`, `trackedOpportunity`, `forcecurrentcontract`. The menu
  coroutine (`ZMenuControllerCoroutine` vf0) loads the page through
  `0x140A79900` and fails before any request reaches Peacock. Not known yet:
  whether replan fails the same way in the sniper co-op, and what the "Play
  co-op" link (`isMultiplayer`, `gamemode: sniper`, `EngineMode`) has that
  this one lacks.
- Progression: a co-op contract's Peacock session counts for the original
  contract (the plugin points the session at `Metadata.H3CoopOf` right after
  `GetForPlay2` and rebuilds its challenges): contract-specific challenges,
  completion, escalation progress and location XP go to the original
  mission. Not tested live.
- The "Play co-op" link passes `gamemode: sniper`: the planning page
  controller takes the session's game mode from that argument, and without it
  the game started a "normal" session with no contract, which failed
  ("error while trying to start the multiplayer session").
- Scoring and the end screen. Agreed: the mission result and the rating
  (silent assassin and its penalties) are shared, challenges and their XP
  count for whoever completed them, progression goes to each player's own
  Peacock profile. Needs Peacock to know who did what.
- The lobby's mission name, if the game's lobby data does not carry it.
- Freelancer: its missions are Peacock-built per run; the host's campaign
  would be the run, the joiner joins each mission from it.

## Tools

- `h3mod extract` reads game resources by path or hash (newest patch wins):
  `nix run .#default -- extract "[assembly:/...].pc_json"` from the h3mod
  folder; `--refs` for a resource's type, archive and named references,
  `-o dir` to save, `--mods` to include deployed mods. Menu JSON lives under
  `[assembly:/_pro/online/default/cloudstorage/resources/menusystem/...]`.
- Entity templates (TEMP) convert to JSON with h3mod's Linux `ResourceTool`
  (`ResourceTool HM3 convert TEMP in out.json`); on NixOS run it through the
  Nix loader with the bundled `tools` directory on the library path.
