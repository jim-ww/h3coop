// h3coop: sniper co-op lobby support for HITMAN 3 on Peacock.
//
// - serves HITMAN 3's sniper page with HITMAN 2's single player / co-op choice
// - adds co-op multiplayer presets for the three sniper contracts
// - answers multiplayer menu requests for game modes other than versus
// - matchmaking by game mode (RegisterToMode), which Peacock lacks: players
//   looking for the same mode are paired, the first one hosts
// - adds a co-op Final Test to the sniper page: The Final Test with a
//   second Hitman (the CoopFinalTest mod) in its multiplayer mode
// - logs every multiplayer request and response, to map the co-op flow

const { menuSystemDatabase } = require("@peacockproject/core/menus/menuSystem")
const { configs } = require("@peacockproject/core/configSwizzleManager")
const { multiplayerRouter } = require("@peacockproject/core/multiplayer/multiplayerService")
const { multiplayerMenuDataRouter } = require("@peacockproject/core/multiplayer/multiplayerMenuData")
const { getMultiplayerLoadoutData } = require("@peacockproject/core/multiplayer/multiplayerUtils")
const { generateUserCentric } = require("@peacockproject/core/contracts/dataGen")
const { getUserData } = require("@peacockproject/core/databaseHandler")
const { enqueuePushMessage } = require("@peacockproject/core/eventHandler")
const { hitsCategoryService } = require("@peacockproject/core/contracts/hitsCategoryService")
const { log, LogLevel } = require("@peacockproject/core/loggingInterop")
const { randomUUID } = require("crypto")

const TAG = "h3coop"

const SNIPER_PAGE = "menusystem/pages/gamemodes/gamemodesniper_page.json"
const SNIPER_PAGE_JSON = {"id":"gamemodesniper_root","controller":"list","children":[{"controller":"category","id":"category_controller","view":"menu3.containers.ScrollingTabsContainer","direction":"horizontal","data":{"direction":"horizontal","topnavigation":{"title":"$loc UI_MENU_PAGE_HUB_GAMEMODES","icon":"mission"}},"children":[{"view":"menu3.basic.CategoryElement","controller":"categoryitem","data":{"title":"$loc UI_SNIPER_CHALLENGE_TITLE","icon":"sniperrifle"},"children":[{"controller":"container","id":"statusline_container","view":"menu3.containers.ListContainer","direction":"horizontal","data":{"direction":"horizontal"},"row":4.92,"col":0,"selectable":false,"pressable":false,"children":[]},{"id":"hitscategory_container","controller":"context","view":"menu3.containers.SimpleButtonTileScrollingListContainer","row":4.25,"nrows":0.5,"ncols":10,"direction":"horizontal","data":{"direction":"horizontal","scrollbarspaceoffset":-440},"children":{"$each $.data.Data.Hits":{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.UserCentricContract.Contract","ResourceAvailability":"$availabilityofusercentriccontract $.UserCentricContract","ShowFlatWarning":{"$and":["$isvractive","$not $isvrsupportedincontract $.UserCentricContract.Contract"]},"ShowVRIcon":{"$and":["$isvractive","$isvrsupportedincontract $.UserCentricContract.Contract"]},"ShowNoVRIcon":{"$and":["$isvractive","$not $isvrsupportedincontract $.UserCentricContract.Contract"]}},"do":{"id":"$formatstring {$.UserCentricContract.Contract.Metadata.Title}_button","view":"menu3.basic.SimpleButtonTile","controller":"contextitem","nrows":0.5,"ncols":2,"data":{"title":"$loc $formatstring UI_{$.UserCentricContract.Contract.Metadata.Location}_CITY","header":"$loc $.UserCentricContract.Contract.Metadata.Title","_icon":{"$include":{"$path":"menusystem/elements/contract/data/contract_icon.json"}},"availability":"$.ResourceAvailability.Availability"},"actions":{"select":{"replace-children":{"target":"statusline_container","children":{"$include":{"$path":"menusystem/elements/contract/data/contract_statusline.json"}}},"call":{"onmenuframe":true,"method":"setBackground","args":{"$include":{"$path":"menusystem/elements/contract/data/contract_backgroundimage.json"}}}},"deselect":{"replace-children":{"target":"statusline_container","children":[]}},"accept":{"$if":{"$condition":{"$include":{"$path":"menusystem/data/issnipermultiplayeravailable.json"}},"$then":{"$if $not $eq($.ResourceAvailability.State,available)":{"$then":{"$include":{"$path":"menusystem/actions/availability/not_available_action.json"}}}},"$else":{"$include":{"$path":"menusystem/elements/contract/actions/contract_gotoplanning.json"}}}}},"children":[{"id":"sub_list","controller":"list","view":"menu3.containers.ScrollingListContainer","nrows":0.5,"ncols":10,"direction":"horizontal","data":{"direction":"horizontal","scrollbarspaceoffset":-440},"children":[{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.Contract","ResourceAvailability":"$.ResourceAvailability","EngineMode":"$.Contract.Metadata.Enginemodes[0]"},"do":{"$include":{"$path":"menusystem/pages/gamemodes/contentsniper/button_contractmode.json"}}}},{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.Contract","ResourceAvailability":"$.ResourceAvailability","EngineMode":"$.Contract.Metadata.Enginemodes[1]"},"do":{"$include":{"$path":"menusystem/pages/gamemodes/contentsniper/button_contractmode.json"}}}}]}]}}}}}]}]}]}

// A sniper-type contract, since that is the type whose co-op flow works. Its
// title and description are The Final Test's localization keys: the game's
// rich presence code crashes on contract titles that are not keys. It
// keeps the sniper map's location and rifles: Peacock's sniper planning looks
// the rifles up in that location's mastery. Player one ("Stone", empty id)
// plays the level's own Hitman; player two ("Knight") the mod's second one.
const COOP_FINAL_TEST = {"Data":{"EnableSaving":false,"Objectives":[{"Definition":{"Context":{"KilledActors":[],"Targets":["579f2544-1970-4865-afa3-ad4566e5f98d"]},"Scope":"hit","States":{"Start":{"Kill":{"Condition":{"$eq":["$Value.RepositoryId","579f2544-1970-4865-afa3-ad4566e5f98d"]},"Transition":"Success"}}}},"Id":"045c7a1b-0324-4cf1-8814-71e893287a41","Primary":true,"BriefingText":"$loc UI_CONTRACT_POLARBEAR_GRADUATION_OBJ_KILL","Type":"statemachine","HUDTemplate":{"display":{"$loc":{"key":"UI_CONTRACT_GENERAL_OBJ_KILL","data":"$($repository 579f2544-1970-4865-afa3-ad4566e5f98d).Name"}}}}],"Bricks":[],"GameChangers":[],"EngineModesBricks":[{"Mode":"singleplayer","Bricks":[]},{"Mode":"multiplayer","Bricks":["assembly:/_pro/scenes/missions/thefacility/h3coop_multiplayer_polarbear_005.brick"]}]},"Metadata":{"CreatorUserId":"fadb923c-e6bb-4283-a537-eb4d1150262e","IsPublished":true,"TileImage":[{"Mode":"singleplayer","Image":"images/contracts/hawk/tile.jpg"},{"Mode":"multiplayer","Image":"images/contracts/hawk/tile_mp.jpg"}],"BriefingVideo":[{"Mode":"singleplayer","VideoId":"briefing_hawk"},{"Mode":"multiplayer","VideoId":"briefing_hawk_stoneknight"}],"BackgroundImage":[{"Mode":"singleplayer","Image":"images/contracts/hawk/tile_background.jpg"},{"Mode":"multiplayer","Image":"images/contracts/hawk/tile_background.jpg"}],"DebriefingVideo":"debriefing_hawk","Location":"LOCATION_AUSTRIA","Title":"UI_CONTRACT_POLARBEAR_GRADUATION_TITLE","CodeName_Hint":"Polarbear Graduation","ScenePath":"assembly:/_PRO/Scenes/Missions/TheFacility/_Scene_Mission_Polarbear_Module_005.entity","Description":"UI_CONTRACT_POLARBEAR_GRADUATION_DESC","Id":"7c0a1d4e-3b2f-4e6a-9c8d-1f2e3a4b5c6d","CreationTimestamp":"2014-04-04T09:41:25.473Z","LastUpdate":"2021-03-16T13:08:04.6617819Z","Type":"sniper","Release":"2.0.x","Gamemodes":["sniper"],"Enginemodes":["singleplayer","multiplayer"],"CharacterSetup":[{"Mode":"singleplayer","Characters":[{"Name":"47","Id":"44eba719-4d3a-4f27-9437-3f29821934b3","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_HM"]}]},{"Mode":"multiplayer","Characters":[{"Name":"Stone","Id":"00000000-0000-0000-0000-000000000000","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_STONE"]},{"Name":"Knight","Id":"a6e8cd0e-e991-4765-9fa7-26bca77d5146","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_KNIGHT"]}]}],"Modules":[],"Entitlements":["LOCATION_AUSTRIA"]},"UserData":{}}

const SNIPER_CONTRACTS = {
    "4c3f0d4c-6c1d-4a0e-9a37-6b8f3d6a1001": ["ff9f46cf-00bd-4c12-b887-eac491c3a96d", "UI_LOCATION_AUSTRIA_CITY"], // The Last Yardbird
    "4c3f0d4c-6c1d-4a0e-9a37-6b8f3d6a1002": ["00e57709-e049-44c9-a2c3-7655e19884fb", "UI_LOCATION_SALTY_SEAGULL_CITY"], // The Pen and the Sword
    "4c3f0d4c-6c1d-4a0e-9a37-6b8f3d6a1003": ["25b20d86-bb5a-4ebd-b6bb-81ed2779c180", "UI_LOCATION_CAGED_FALCON_CITY"], // Crime and Punishment
}

const sniperPresets = Object.entries(SNIPER_CONTRACTS).map(([id, [contract, title]]) => ({
    Id: id,
    GameMode: "sniper",
    Metadata: {
        Title: title,
        Header: "UI_MENU_LOBBY_INVITEPLAYER",
        Image: "images/gamemodes/presets/tile_invite_all.jpg",
        IsDefault: false,
    },
    Data: {
        Contracts: [contract],
        Properties: { mode: "invite", active: true },
    },
}))

function brief(value) {
    const s = JSON.stringify(value)
    return s && s.length > 2000 ? s.slice(0, 2000) + "…" : s
}

// Log requests passing a router, and what was sent back.
function logRequests(router, name, filter) {
    const layerCount = router.stack.length
    router.use((req, res, next) => {
        if (!filter(req.path)) {
            return next()
        }
        const json = res.json.bind(res)
        res.json = (body) => {
            log(LogLevel.INFO, `${name} ${req.method} ${req.originalUrl} -> ${brief(body)}`, TAG)
            return json(body)
        }
        res.on("finish", () => {
            log(LogLevel.INFO, `${name} ${req.method} ${req.originalUrl} [${res.statusCode}] body=${brief(req.body)}`, TAG)
        })
        next()
    })
    // Run before the existing routes.
    router.stack.unshift(...router.stack.splice(layerCount))
}

// Put a route in front of the router's own one of the same path.
function override(router, method, path, handler) {
    const layerCount = router.stack.length
    router[method](path, handler)
    router.stack.unshift(...router.stack.splice(layerCount))
}

// Peacock parses JSON per route, so routes it lacks get no body. Reads it,
// and marks it parsed so Peacock's own parser skips it when passed on.
function readBody(req) {
    if (req._body) {
        return Promise.resolve(req.body)
    }
    return new Promise((resolve) => {
        let raw = ""
        req.setEncoding("utf8")
        req.on("data", (chunk) => (raw += chunk))
        req.on("end", () => {
            try {
                req.body = raw ? JSON.parse(raw) : {}
            } catch {
                req.body = { raw }
            }
            req._body = true
            resolve(req.body)
        })
    })
}

const NIL_UUID = "00000000-0000-0000-0000-000000000000"
const MATCH_FOUND = 3 // push message type with the match data
const PLAYER_JOINED = 1

// Matches made by RegisterToMode, by id. A match waits for players until it
// has two.
const modeMatches = new Map()

function matchResponse(id, match) {
    return {
        MatchId: id,
        PreferedHostIndex: 0,
        Tickets: [],
        MatchMode: null,
        MatchData: match.MatchData,
        MatchStats: {},
        MatchType: 0,
    }
}

function leaveModeMatches(player) {
    for (const [id, match] of modeMatches) {
        match.Players = match.Players.filter((p) => p !== player)
        if (match.Players.length === 0) {
            modeMatches.delete(id)
        }
    }
}

function registerToMode(player, body) {
    // Lobby and NAT details differ per player; the rest names the mode.
    const { lobbyId, reportedNatType, previousFailedMatch, platformBlocklist, ...mode } = body
    const key = JSON.stringify(mode)

    for (const [id, match] of modeMatches) {
        if (match.Key === key && match.Players.includes(player)) {
            // The game makes a new lobby each time it searches again.
            if (match.Players[0] === player) {
                match.MatchData.LobbyId = lobbyId
            }
            return [id, match]
        }
    }

    for (const [id, match] of modeMatches) {
        if (match.Key !== key || match.Players.length >= 2) {
            continue
        }
        for (const other of match.Players) {
            enqueuePushMessage(other, { MatchId: id, Type: PLAYER_JOINED, PlayerId: player, MatchData: null })
        }
        match.Players.push(player)
        enqueuePushMessage(player, { MatchId: id, Type: MATCH_FOUND, PlayerId: NIL_UUID, MatchData: match.MatchData })
        return [id, match]
    }

    leaveModeMatches(player)
    const id = randomUUID()
    const match = { Key: key, Players: [player], MatchData: { ...mode, LobbyId: lobbyId } }
    modeMatches.set(id, match)
    enqueuePushMessage(player, { MatchId: id, Type: MATCH_FOUND, PlayerId: NIL_UUID, MatchData: match.MatchData })
    return [id, match]
}

function presetsFor(gameMode) {
    return configs.MultiplayerPresets.filter((p) => p.GameMode === gameMode)
}

function loadoutData(req) {
    const userData = getUserData(req.jwt.unique_name, req.gameVersion)
    return getMultiplayerLoadoutData(
        userData,
        req.query.disguiseUnlockableId ?? "TOKEN_OUTFIT_HITMANSUIT",
        req.gameVersion,
    )
}

module.exports = function h3coop(controller) {
    configs.MultiplayerPresets.push(...sniperPresets)

    // The same contract without the mod's brick, to tell whether a joining
    // game rejects the match because of the brick. It is listed second.
    const withoutBrick = JSON.parse(JSON.stringify(COOP_FINAL_TEST))
    withoutBrick.Metadata.Id = "7c0a1d4e-3b2f-4e6a-9c8d-1f2e3a4b5c6e"
    withoutBrick.Data.EngineModesBricks = [
        { Mode: "singleplayer", Bricks: [] },
        { Mode: "multiplayer", Bricks: [] },
    ]

    controller.addMission(COOP_FINAL_TEST)
    controller.addMission(withoutBrick)
    hitsCategoryService.hitsCategories.for("Sniper").tap(TAG, (contracts) => {
        contracts.push(COOP_FINAL_TEST.Metadata.Id, withoutBrick.Metadata.Id)
    })

    menuSystemDatabase.hooks.getDatabaseDiff.tap(TAG, (list, gameVersion) => {
        if (gameVersion === "h3") {
            list.push(SNIPER_PAGE)
        }
    })

    menuSystemDatabase.hooks.getConfig.tap(TAG, (name, gameVersion) => {
        if (gameVersion === "h3" && name === "/" + SNIPER_PAGE.slice("menusystem/".length)) {
            return SNIPER_PAGE_JSON
        }
        return undefined
    })

    // Peacock's own route returns every preset, whatever the game mode.
    override(multiplayerMenuDataRouter, "get", "/multiplayerpresets", (req, res) => {
        const presets = presetsFor(req.query.gamemode ?? "versus")
        const contractIds = new Set(presets.flatMap((p) => p.Data.Contracts))
        res.json({
            template: null,
            data: {
                Presets: presets,
                UserCentricContracts: [...contractIds].map((id) =>
                    generateUserCentric(
                        controller.resolveContract(id, req.gameVersion),
                        req.jwt.unique_name,
                        req.gameVersion,
                    ),
                ),
                LoadoutData: loadoutData(req),
            },
        })
    })

    override(multiplayerMenuDataRouter, "get", "/multiplayer", (req, res, next) => {
        if (!req.query.gamemode || req.query.gamemode === "versus") {
            return next()
        }
        res.json({ template: null, data: { LoadoutData: loadoutData(req) } })
    })

    override(multiplayerRouter, "post", "/RegisterToMode", async (req, res) => {
        const body = await readBody(req)
        const [id, match] = registerToMode(req.jwt.unique_name, body)
        log(LogLevel.INFO, `RegisterToMode: ${req.jwt.unique_name} in match ${id} with ${match.Players.length} player(s)`, TAG)
        res.json(matchResponse(id, match))
    })

    override(multiplayerRouter, "post", "/CancelRegistration", async (req, res) => {
        await readBody(req)
        leaveModeMatches(req.jwt.unique_name)
        res.json({})
    })

    override(multiplayerRouter, "post", "/SetMatchData", async (req, res, next) => {
        const body = await readBody(req)
        const match = modeMatches.get(body.matchId)
        if (!match) {
            return next()
        }
        if (!match.Players.includes(req.jwt.unique_name)) {
            return res.status(404).end()
        }
        match.MatchData[body.key] = body.value
        res.json(matchResponse(body.matchId, match))
    })

    // Last, so the logging runs before every route above.
    logRequests(multiplayerRouter, "MultiplayerService", () => true)
    logRequests(multiplayerMenuDataRouter, "page", (path) => /multiplayer|lobby|sniper|planning/i.test(path))

    log(LogLevel.INFO, `loaded, ${sniperPresets.length} sniper co-op presets`, TAG)
}
