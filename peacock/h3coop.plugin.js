// h3coop: sniper co-op lobby support for HITMAN 3 on Peacock.
//
// - serves HITMAN 3's sniper page with HITMAN 2's single player / co-op choice
// - adds co-op multiplayer presets for the three sniper contracts
// - answers multiplayer menu requests for game modes other than versus
// - matchmaking by game mode (RegisterToMode), which Peacock lacks: players
//   looking for the same mode are paired, the first one hosts
// - adds a co-op Final Test to the sniper page: The Final Test with a
//   second Hitman (the h3coop mod's brick) in its multiplayer mode
// - logs every multiplayer request and response, to map the co-op flow
// - a co-op version of every contract, and a "Play co-op" button on the
//   planning page that opens its multiplayer planning (see coopContract)

const { menuSystemDatabase } = require("@peacockproject/core/menus/menuSystem")
const { menuDataRouter } = require("@peacockproject/core/menuData")
const { configs } = require("@peacockproject/core/configSwizzleManager")
const { multiplayerRouter } = require("@peacockproject/core/multiplayer/multiplayerService")
const { multiplayerMenuDataRouter } = require("@peacockproject/core/multiplayer/multiplayerMenuData")
const { getMultiplayerLoadoutData } = require("@peacockproject/core/multiplayer/multiplayerUtils")
const { generateUserCentric } = require("@peacockproject/core/contracts/dataGen")
const { getUserData } = require("@peacockproject/core/databaseHandler")
const { enqueuePushMessage, getSession, eventRouter } = require("@peacockproject/core/eventHandler")
const { contractRoutingRouter } = require("@peacockproject/core/contracts/contractRouting")
const { getModernStashData } = require("@peacockproject/core/menus/stashpoints")
const { loadouts } = require("@peacockproject/core/loadouts")
const { getFlag } = require("@peacockproject/core/flags")
const { writeUserData } = require("@peacockproject/core/databaseHandler")
const { hitsCategoryService } = require("@peacockproject/core/contracts/hitsCategoryService")
const { log, LogLevel } = require("@peacockproject/core/loggingInterop")
const { randomUUID } = require("crypto")
const fs = require("fs")
const path = require("path")

const TAG = "h3coop"

const SNIPER_PAGE = "menusystem/pages/gamemodes/gamemodesniper_page.json"
const SNIPER_PAGE_JSON = {"id":"gamemodesniper_root","controller":"list","children":[{"controller":"category","id":"category_controller","view":"menu3.containers.ScrollingTabsContainer","direction":"horizontal","data":{"direction":"horizontal","topnavigation":{"title":"$loc UI_MENU_PAGE_HUB_GAMEMODES","icon":"mission"}},"children":[{"view":"menu3.basic.CategoryElement","controller":"categoryitem","data":{"title":"$loc UI_SNIPER_CHALLENGE_TITLE","icon":"sniperrifle"},"children":[{"controller":"container","id":"statusline_container","view":"menu3.containers.ListContainer","direction":"horizontal","data":{"direction":"horizontal"},"row":4.92,"col":0,"selectable":false,"pressable":false,"children":[]},{"id":"hitscategory_container","controller":"context","view":"menu3.containers.SimpleButtonTileScrollingListContainer","row":4.25,"nrows":0.5,"ncols":10,"direction":"horizontal","data":{"direction":"horizontal","scrollbarspaceoffset":-440},"children":{"$each $.data.Data.Hits":{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.UserCentricContract.Contract","ResourceAvailability":"$availabilityofusercentriccontract $.UserCentricContract","ShowFlatWarning":{"$and":["$isvractive","$not $isvrsupportedincontract $.UserCentricContract.Contract"]},"ShowVRIcon":{"$and":["$isvractive","$isvrsupportedincontract $.UserCentricContract.Contract"]},"ShowNoVRIcon":{"$and":["$isvractive","$not $isvrsupportedincontract $.UserCentricContract.Contract"]}},"do":{"id":"$formatstring {$.UserCentricContract.Contract.Metadata.Title}_button","view":"menu3.basic.SimpleButtonTile","controller":"contextitem","nrows":0.5,"ncols":2,"data":{"title":"$loc $formatstring UI_{$.UserCentricContract.Contract.Metadata.Location}_CITY","header":"$loc $.UserCentricContract.Contract.Metadata.Title","_icon":{"$include":{"$path":"menusystem/elements/contract/data/contract_icon.json"}},"availability":"$.ResourceAvailability.Availability"},"actions":{"select":{"replace-children":{"target":"statusline_container","children":{"$include":{"$path":"menusystem/elements/contract/data/contract_statusline.json"}}},"call":{"onmenuframe":true,"method":"setBackground","args":{"$include":{"$path":"menusystem/elements/contract/data/contract_backgroundimage.json"}}}},"deselect":{"replace-children":{"target":"statusline_container","children":[]}},"accept":{"$if":{"$condition":{"$include":{"$path":"menusystem/data/issnipermultiplayeravailable.json"}},"$then":{"$if $not $eq($.ResourceAvailability.State,available)":{"$then":{"$include":{"$path":"menusystem/actions/availability/not_available_action.json"}}}},"$else":{"$include":{"$path":"menusystem/elements/contract/actions/contract_gotoplanning.json"}}}}},"children":[{"id":"sub_list","controller":"list","view":"menu3.containers.ScrollingListContainer","nrows":0.5,"ncols":10,"direction":"horizontal","data":{"direction":"horizontal","scrollbarspaceoffset":-440},"children":[{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.Contract","ResourceAvailability":"$.ResourceAvailability","EngineMode":"$.Contract.Metadata.Enginemodes[0]"},"do":{"$include":{"$path":"menusystem/pages/gamemodes/contentsniper/button_contractmode.json"}}}},{"$datacontext":{"in":"$.","datavalues":{"Contract":"$.Contract","ResourceAvailability":"$.ResourceAvailability","EngineMode":"$.Contract.Metadata.Enginemodes[1]"},"do":{"$include":{"$path":"menusystem/pages/gamemodes/contentsniper/button_contractmode.json"}}}}]}]}}}}}]}]}]}

// A sniper-type contract, since that is the type whose co-op flow works. The
// h3coop mod ships a copy (h3coop_final_test.contract.json) because a
// joining game looks the contract up in its own files; keep both the same. Its
// title and description are The Final Test's localization keys: the game's
// rich presence code crashes on contract titles that are not keys. It keeps
// the sniper map's scoring modules, which Peacock's sniper event handling
// needs, and
// keeps the sniper map's location and rifles: Peacock's sniper planning looks
// the rifles up in that location's mastery. "Stone" plays the level's own
// Hitman, which the mod's brick gives Stone's id in multiplayer; "Knight" plays
// the brick's second Hitman.
const COOP_FINAL_TEST = {"Data":{"EnableSaving":false,"Objectives":[{"Definition":{"Context":{"KilledActors":[],"Targets":["579f2544-1970-4865-afa3-ad4566e5f98d"]},"Scope":"hit","States":{"Start":{"Kill":{"Condition":{"$eq":["$Value.RepositoryId","579f2544-1970-4865-afa3-ad4566e5f98d"]},"Transition":"Success"}}}},"Id":"045c7a1b-0324-4cf1-8814-71e893287a41","Primary":true,"BriefingText":"$loc UI_CONTRACT_POLARBEAR_GRADUATION_OBJ_KILL","Type":"statemachine","HUDTemplate":{"display":{"$loc":{"key":"UI_CONTRACT_GENERAL_OBJ_KILL","data":"$($repository 579f2544-1970-4865-afa3-ad4566e5f98d).Name"}}}}],"Bricks":[],"GameChangers":[],"EngineModesBricks":[{"Mode":"singleplayer","Bricks":[]},{"Mode":"multiplayer","Bricks":["assembly:/_pro/scenes/missions/thefacility/h3coop_multiplayer_polarbear_005.brick"]}]},"Metadata":{"CreatorUserId":"fadb923c-e6bb-4283-a537-eb4d1150262e","IsPublished":true,"TileImage":[{"Mode":"singleplayer","Image":"images/contracts/hawk/tile.jpg"},{"Mode":"multiplayer","Image":"images/contracts/hawk/tile_mp.jpg"}],"BriefingVideo":[{"Mode":"singleplayer","VideoId":"briefing_hawk"},{"Mode":"multiplayer","VideoId":"briefing_hawk_stoneknight"}],"BackgroundImage":[{"Mode":"singleplayer","Image":"images/contracts/hawk/tile_background.jpg"},{"Mode":"multiplayer","Image":"images/contracts/hawk/tile_background.jpg"}],"DebriefingVideo":"debriefing_hawk","Location":"LOCATION_AUSTRIA","Title":"UI_CONTRACT_POLARBEAR_GRADUATION_TITLE","CodeName_Hint":"Polarbear Graduation","ScenePath":"assembly:/_PRO/Scenes/Missions/TheFacility/_Scene_Mission_Polarbear_Module_005.entity","Description":"UI_CONTRACT_POLARBEAR_GRADUATION_DESC","Id":"7c0a1d4e-3b2f-4e6a-9c8d-1f2e3a4b5c6d","CreationTimestamp":"2014-04-04T09:41:25.473Z","LastUpdate":"2021-03-16T13:08:04.6617819Z","Type":"sniper","Release":"2.0.x","Gamemodes":["sniper"],"Enginemodes":["singleplayer","multiplayer"],"CharacterSetup":[{"Mode":"singleplayer","Characters":[{"Name":"47","Id":"44eba719-4d3a-4f27-9437-3f29821934b3","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_HM"]}]},{"Mode":"multiplayer","Characters":[{"Name":"Stone","Id":"8d976df0-65b4-4864-86b2-4416b2b059e3","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_STONE"]},{"Name":"Knight","Id":"a6e8cd0e-e991-4765-9fa7-26bca77d5146","MandatoryLoadout":["FIREARMS_SC_HERO_SNIPER_KNIGHT"]}]}],"Modules":[{"Type":"sniper.scoring.timebonus","score":50000,"maxtime":15},{"Type":"sniper.scoring.silentassassin","score":50000,"multiplier":2.0},{"Type":"sniper.scoring.bulletsused","penalty":-0.0},{"Type":"sniper.scoring.challenges","Unlockables":["SCORE_MULTIPLIER_SC_HAWK_BOUQUET","SCORE_MULTIPLIER_SC_HAWK_DUCKS","SCORE_MULTIPLIER_SC_HAWK_ALL_HEADSHOTS","SCORE_MULTIPLIER_SC_HAWK_WALTZ_OF_DEATH","SCORE_MULTIPLIER_SC_HAWK_TOUCH_AND_GO","SCORE_MULTIPLIER_SC_HAWK_WATER_DUMP","SCORE_MULTIPLIER_SC_HAWK_BODYHIDER","SCORE_MULTIPLIER_SC_HAWK_ELECTRIFIED","SCORE_MULTIPLIER_SC_HAWK_KILLER_SHOT","SCORE_MULTIPLIER_SC_HAWK_LABYRINTH","SCORE_MULTIPLIER_SC_HAWK_NO_LOOSE_ENDS","SCORE_MULTIPLIER_SC_HAWK_KILL_ALL_HAWKS","SCORE_MULTIPLIER_SC_HAWK_BONFIRE","SCORE_MULTIPLIER_SC_HAWK_KILL_MICE","SCORE_MULTIPLIER_SC_HAWK_SHOOT_RICE_BAG","SCORE_MULTIPLIER_SC_HAWK_SHOOT_ALL_PIGEONS","SCORE_MULTIPLIER_SC_HAWK_SHOOT_BASE_JUMPER","SCORE_MULTIPLIER_SC_HAWK_FAITHLESS","SCORE_MULTIPLIER_SC_HAWK_AGNOMALY","SCORE_MULTIPLIER_SC_HAWK_HELP_HIKER","SCORE_MULTIPLIER_SC_HAWK_DESTROY_PAINTING","SCORE_MULTIPLIER_SC_HAWK_BLACKOUT","SCORE_MULTIPLIER_SC_HAWK_BOOM_BOOM","SCORE_MULTIPLIER_SC_HAWK_HEAVY_BURDEN","SCORE_MULTIPLIER_SC_HAWK_47_VASES","SCORE_MULTIPLIER_SC_HAWK_BODYGUARDS","SCORE_MULTIPLIER_SC_HAWK_EXPLOSION_TIME"]},{"Type":"sniper.scoring","ScoringDefinitions":[{"ContextListeners":{},"Constants":{"Score_Kill_Bodyshot":500,"Score_Kill_Streak":500,"Score_Kill_Streak_Successive":500,"Score_Kill_Headshot":1500,"Score_Kill_Headshot_Streak":750,"Score_Kill_Headshot_Streak_Successive":750,"Score_Kill_Headshot_Successive":500,"Score_Kill_Multi":2000,"Score_Kill_Multi_Successive":2000,"Score_Kill_Multi_Shot":3000,"Score_Kill_Multi_Shot_Successive":3000,"Score_Kill_Moving":1500,"Score_Kill_Moving_Successive":1000,"Score_Kill_Moving_Streak":1000,"Score_Kill_Moving_Streak_Successive":1000,"Score_Kill_Explosion":4000,"Score_Kill_Explosion_Successive":2000,"Score_Kill_Civilian":-3000,"Score_Kill_Civilian_Successive":-500,"Score_Kill_Accident":5000,"Score_Kill_Accident_Successive":3000,"Score_Kill_Distraction":5000,"Score_Kill_Distraction_Successive":5000,"Score_BodyHidden":2000,"Score_BodyHidden_Successive":1000,"Targets":["2d241583-bce0-4822-822b-b2f7f155207c","2e51798e-bbf2-4872-adc6-d40d847962e4","4b4044da-5495-49b6-b624-97606e57ff3a","7b108fd9-e385-4766-b428-8bef36e34cae","b00f75a8-5ba8-4178-84ba-5458310eb780","29cdbd3d-7879-4fea-b8fb-246f9800504e","2c7cf854-9027-479e-a7a9-ad5b3142229f","c3bfa937-56cd-468e-8b4e-dbbed662e0ca","8b5dfea4-7278-4f1b-8e57-1cbcef0dc29b","f2512414-e04f-46b3-96ec-bedb6e6aeb88","dd0071eb-0a49-4759-86ae-92581fd9dce6","47de9521-bd32-4306-a070-0418cd20cfcb","d99e8574-63a0-43ca-8943-ac7dfdd5b815","a245e588-c084-4464-89c8-acb0ae73e337","c90f9a15-b42e-4b00-86de-fc8808159c99","d81e6d6c-d10b-4ee3-b313-b4e296464e87","b5a423f5-7f02-4ddc-8dc6-fdb64c1ebfcf","a95228f3-14ac-4305-8993-24a7f73ec4b6"]},"ScoreEvents":{"ScoreEvent_BODYSHOT":{"type":0,"text":"UI_HUD_SCORING_SCORE_KILL_BODYSHOT"},"ScoreEvent_HEADSHOT":{"type":1,"text":"UI_HUD_SCORING_SCORE_KILL_HEADSHOT"},"ScoreEvent_MOVINGKILL":{"type":2,"text":"UI_HUD_SCORING_SCORE_KILL_MOVINGKILL"},"ScoreEvent_CIVILIANKILL":{"type":3,"text":"UI_HUD_SCORING_SCORE_KILL_CIVILIANKILL"},"ScoreEvent_EXPLOSIONKILL":{"type":4,"text":"UI_HUD_SCORING_SCORE_KILL_EXPLOSIONKILL"},"ScoreEvent_ENVIRONMENTKILL":{"type":5,"text":"UI_HUD_SCORING_SCORE_KILL_ENVIRONMENTKILL"},"ScoreEvent_BODYHIDDEN":{"type":6,"text":"UI_HUD_SCORING_SCORE_KILL_BODYHIDDEN"},"ScoreEvent_HEADSHOTSTREAK":{"type":7,"text":"UI_HUD_SCORING_SCORE_KILL_HEADSHOTSTREAK"},"ScoreEvent_MOVINGSTREAK":{"type":8,"text":"UI_HUD_SCORING_SCORE_KILL_MOVINGSTREAK"},"ScoreEvent_KILLSTREAK":{"type":9,"text":"UI_HUD_SCORING_SCORE_KILL_KILLSTREAK"},"ScoreEvent_MULTISHOTKILL":{"type":10,"text":"UI_HUD_SCORING_SCORE_KILL_MULTISHOTKILL"},"ScoreEvent_MULTIKILL":{"type":11,"text":"UI_HUD_SCORING_SCORE_KILL_MULTIKILL"},"ScoreEvent_StreakStarted":{"type":12,"text":""}},"Context":{"Targets":["2d241583-bce0-4822-822b-b2f7f155207c","2e51798e-bbf2-4872-adc6-d40d847962e4","4b4044da-5495-49b6-b624-97606e57ff3a","7b108fd9-e385-4766-b428-8bef36e34cae","b00f75a8-5ba8-4178-84ba-5458310eb780","29cdbd3d-7879-4fea-b8fb-246f9800504e","2c7cf854-9027-479e-a7a9-ad5b3142229f","c3bfa937-56cd-468e-8b4e-dbbed662e0ca","8b5dfea4-7278-4f1b-8e57-1cbcef0dc29b","f2512414-e04f-46b3-96ec-bedb6e6aeb88","dd0071eb-0a49-4759-86ae-92581fd9dce6","47de9521-bd32-4306-a070-0418cd20cfcb","d99e8574-63a0-43ca-8943-ac7dfdd5b815","a245e588-c084-4464-89c8-acb0ae73e337","c90f9a15-b42e-4b00-86de-fc8808159c99","d81e6d6c-d10b-4ee3-b313-b4e296464e87","b5a423f5-7f02-4ddc-8dc6-fdb64c1ebfcf","a95228f3-14ac-4305-8993-24a7f73ec4b6"],"TotalScore":0,"Events":[],"BulletsUsed":0,"HeadShot_Successive_Count":0,"HeadShot_Successive_CurrentScore":0,"HeadShot_CurrentScore":0,"HeadShot_Streak_Count":0,"HeadShot_Streak_Count_Temp":0,"HeadShot_Streak_CurrentScore":0,"Moving_Successive_Count":0,"Moving_Successive_CurrentScore":0,"Moving_CurrentScore":0,"Moving_Streak_Count":0,"Moving_Streak_Count_Temp":0,"Moving_Streak_CurrentScore":0,"Kill_Streak_Count":0,"Kill_Streak_Count_Temp":0,"Kill_Streak_CurrentScore":0,"Accident_Successive_Count":0,"Accident_Successive_CurrentScore":0,"Explosion_Successive_Count":0,"Explosion_Successive_CurrentScore":0,"BodyHidden_Successive_Count":0,"BodyHidden_Successive_CurrentScore":0,"BodyHidden_CurrentScore":0,"CivilianKill_Successive_Count":0,"CivilianKill_Successive_CurrentScore":0,"CivilianKill_CurrentScore":0,"MultiKill_CurrentScore":0,"MultiKill_Shot_CurrentScore":0,"ReInitialiseTimer":0,"StreakTime":8,"PlayerId":-1},"States":{"Start":{"Kill":[{"Condition":{"$or":[{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.Projectile",true]}]},{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.ExplosionType",2]}]}]},"Actions":{"$inc":["TotalScore","$.Score_Kill_Bodyshot"],"$push":["Events",{"Type":"ScoreEvent_BODYSHOT","Points":"$.Score_Kill_Bodyshot"}]}},{"Condition":{"$and":[{"$eq":["$Value.IsHeadshot",true]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Headshot_Successive","$.HeadShot_Successive_Count","HeadShot_Successive_CurrentScore"],"$inc":"HeadShot_Successive_Count"},{"$set":["HeadShot_CurrentScore","$.Score_Kill_Headshot"],"$inc":["HeadShot_CurrentScore","$.HeadShot_Successive_CurrentScore"]},{"$inc":["TotalScore","$.HeadShot_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_HEADSHOT","Points":"$.HeadShot_CurrentScore"}]},{"$inc":"HeadShot_Streak_Count"}]},{"Condition":{"$and":[{"$eq":["$Value.IsMoving",true]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Moving_Successive","$.Moving_Successive_Count","Moving_Successive_CurrentScore"],"$inc":"Moving_Successive_Count"},{"$set":["Moving_CurrentScore","$.Score_Kill_Moving"],"$inc":["Moving_CurrentScore","$.Moving_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Moving_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MOVINGKILL","Points":"$.Moving_CurrentScore"}]},{"$inc":"Moving_Streak_Count"}]},{"Condition":{"$and":[{"$eq":["$Value.ExplosionType",1]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Explosion_Successive","$.Explosion_Successive_Count","Explosion_Successive_CurrentScore"],"$inc":"Explosion_Successive_Count"},{"$set":["Explosion_CurrentScore","$.Score_Kill_Explosion"],"$inc":["Explosion_CurrentScore","$.Explosion_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Explosion_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_EXPLOSIONKILL","Points":"$.Explosion_CurrentScore"}]}]},{"Condition":{"$and":[{"$eq":["$Value.Accident",true]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.Explosive",false]}]},"Actions":[{"$mul":["Score_Kill_Accident_Successive","$.Accident_Successive_Count","Accident_Successive_CurrentScore"],"$inc":"Accident_Successive_Count"},{"$set":["Accident_CurrentScore","$.Score_Kill_Accident"],"$inc":["Accident_CurrentScore","$.Accident_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Accident_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_ENVIRONMENTKILL","Points":"$.Accident_CurrentScore"}]}]},{"Condition":{"$and":[{"$eq":["$Value.IsTarget",false]},{"$not":{"$eq":["$Value.KillContext",1]}}]},"Actions":[{"$mul":["Score_Kill_Civilian_Successive","$.CivilianKill_Successive_Count","CivilianKill_Successive_CurrentScore"],"$inc":"CivilianKill_Successive_Count"},{"$set":["CivilianKill_CurrentScore","$.Score_Kill_Civilian"],"$inc":["CivilianKill_CurrentScore","$.CivilianKill_Successive_CurrentScore"]},{"$inc":["TotalScore","$.CivilianKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_CIVILIANKILL","Points":"$.CivilianKill_CurrentScore"}]}]},{"Condition":{"$eq":["$Value.IsTarget",true]},"Actions":{"$inc":"Kill_Streak_Count"},"Transition":"State_Kill_Streak"}],"CrowdNPC_Died":[{"Actions":[{"$mul":["Score_Kill_Civilian_Successive","$.CivilianKill_Successive_Count","CivilianKill_Successive_CurrentScore"],"$inc":"CivilianKill_Successive_Count"},{"$set":["CivilianKill_CurrentScore","$.Score_Kill_Civilian"],"$inc":["CivilianKill_CurrentScore","$.CivilianKill_Successive_CurrentScore"]},{"$inc":["TotalScore","$.CivilianKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_CIVILIANKILL","Points":"$.CivilianKill_CurrentScore"}]}]}],"BodyHidden":[{"Condition":{"$inarray":{"in":"$.Targets","?":{"$eq":["$.#","$Value.RepositoryId"]}}},"Actions":[{"$mul":["Score_BodyHidden_Successive","$.BodyHidden_Successive_Count","BodyHidden_Successive_CurrentScore"],"$inc":"BodyHidden_Successive_Count"},{"$set":["BodyHidden_CurrentScore","$.Score_BodyHidden"],"$inc":["BodyHidden_CurrentScore","$.BodyHidden_Successive_CurrentScore"]},{"$inc":["TotalScore","$.BodyHidden_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_BODYHIDDEN","Points":"$.BodyHidden_CurrentScore"}]}]}]},"State_Kill_Streak_ResetTimer":{"-":[{"Transition":"State_Kill_Streak"}]},"State_Kill_Streak":{"-":[{"$push":["Events",{"Type":"ScoreEvent_StreakStarted"}]}],"MissedShot":[{"Transition":"Start"}],"MultiShotKillTargets":[{"Actions":[{"$mul":["Score_Kill_Multi_Shot","$Value.KillCount","MultiKill_Shot_CurrentScore"]},{"$mul":["MultiKill_Shot_CurrentScore","$Value.KillCount"]},{"$inc":["TotalScore","$.MultiKill_Shot_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MULTISHOTKILL","Points":"$.MultiKill_Shot_CurrentScore"}]}]}],"MultiKillTargets":[{"Actions":[{"$mul":["Score_Kill_Multi","$Value.KillCount","MultiKill_CurrentScore"]},{"$inc":["TotalScore","$.MultiKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MULTIKILL","Points":"$.MultiKill_CurrentScore"}]}]}],"Kill":[{"Condition":{"$or":[{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.Projectile",true]}]},{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.ExplosionType",2]}]}]},"Actions":{"$inc":["TotalScore","$.Score_Kill_Bodyshot"],"$push":["Events",{"Type":"ScoreEvent_BODYSHOT","Points":"$.Score_Kill_Bodyshot"}]}},{"Condition":{"$and":[{"$eq":["$Value.IsHeadshot",true]},{"$eq":["$Value.IsMoving",true]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Headshot_Successive","$.HeadShot_Successive_Count","HeadShot_Successive_CurrentScore"],"$inc":"HeadShot_Successive_Count"},{"$set":["HeadShot_CurrentScore","$.Score_Kill_Headshot"],"$inc":["HeadShot_CurrentScore","$.HeadShot_Successive_CurrentScore"]},{"$inc":["TotalScore","$.HeadShot_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_HEADSHOT","Points":"$.HeadShot_CurrentScore"}]},{"$mul":["Score_Kill_Moving_Successive","$.Moving_Successive_Count","Moving_Successive_CurrentScore"],"$inc":"Moving_Successive_Count"},{"$set":["Moving_CurrentScore","$.Score_Kill_Moving"],"$inc":["Moving_CurrentScore","$.Moving_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Moving_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MOVINGKILL","Points":"$.Moving_CurrentScore"}]},{"$inc":"Moving_Streak_Count"},{"$inc":"HeadShot_Streak_Count"}]},{"Condition":{"$and":[{"$eq":["$Value.IsHeadshot",true]},{"$eq":["$Value.IsMoving",false]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Headshot_Successive","$.HeadShot_Successive_Count","HeadShot_Successive_CurrentScore"],"$inc":"HeadShot_Successive_Count"},{"$set":["HeadShot_CurrentScore","$.Score_Kill_Headshot"],"$inc":["HeadShot_CurrentScore","$.HeadShot_Successive_CurrentScore"]},{"$inc":["TotalScore","$.HeadShot_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_HEADSHOT","Points":"$.HeadShot_CurrentScore"}]},{"$inc":"HeadShot_Streak_Count"},{"$set":["Moving_Streak_Count",0]}]},{"Condition":{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsMoving",true]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Moving_Successive","$.Moving_Successive_Count","Moving_Successive_CurrentScore"],"$inc":"Moving_Successive_Count"},{"$set":["Moving_CurrentScore","$.Score_Kill_Moving"],"$inc":["Moving_CurrentScore","$.Moving_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Moving_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MOVINGKILL","Points":"$.Moving_CurrentScore"}]},{"$inc":"Moving_Streak_Count"},{"$set":["HeadShot_Streak_Count",0]}]},{"Condition":{"$and":[{"$eq":["$Value.ExplosionType",1]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$mul":["Score_Kill_Explosion_Successive","$.Explosion_Successive_Count","Explosion_Successive_CurrentScore"],"$inc":"Explosion_Successive_Count"},{"$set":["Explosion_CurrentScore","$.Score_Kill_Explosion"],"$inc":["Explosion_CurrentScore","$.Explosion_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Explosion_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_EXPLOSIONKILL","Points":"$.Explosion_CurrentScore"}]}]},{"Condition":{"$and":[{"$eq":["$Value.Accident",true]},{"$eq":["$Value.IsTarget",true]},{"$eq":["$Value.Explosive",false]}]},"Actions":[{"$mul":["Score_Kill_Accident_Successive","$.Accident_Successive_Count","Accident_Successive_CurrentScore"],"$inc":"Accident_Successive_Count"},{"$set":["Accident_CurrentScore","$.Score_Kill_Accident"],"$inc":["Accident_CurrentScore","$.Accident_Successive_CurrentScore"]},{"$inc":["TotalScore","$.Accident_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_ENVIRONMENTKILL","Points":"$.Accident_CurrentScore"}]}]},{"Condition":{"$and":[{"$eq":["$Value.IsTarget",false]},{"$not":{"$eq":["$Value.KillContext",1]}}]},"Actions":[{"$mul":["Score_Kill_Civilian_Successive","$.CivilianKill_Successive_Count","CivilianKill_Successive_CurrentScore"],"$inc":"CivilianKill_Successive_Count"},{"$set":["CivilianKill_CurrentScore","$.Score_Kill_Civilian"],"$inc":["CivilianKill_CurrentScore","$.CivilianKill_Successive_CurrentScore"]},{"$inc":["TotalScore","$.CivilianKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_CIVILIANKILL","Points":"$.CivilianKill_CurrentScore"}]},{"$set":["HeadShot_Streak_Count",0]},{"$set":["Moving_Streak_Count",0]},{"$set":["Kill_Streak_Count",0]}],"Transition":"Start"},{"Condition":{"$eq":["$Value.IsTarget",true]},"Actions":{"$inc":"Kill_Streak_Count","$set":["ReInitialiseTimer",1]}},{"Condition":{"$and":[{"$eq":["$Value.IsHeadshot",false]},{"$eq":["$Value.IsMoving",false]},{"$eq":["$Value.IsTarget",true]}]},"Actions":[{"$set":["HeadShot_Streak_Count",0]},{"$set":["Moving_Streak_Count",0]}]},{"Condition":{"$ge":["$.HeadShot_Streak_Count",2]},"Actions":[{"$set":["HeadShot_Streak_Count_Temp","$.HeadShot_Streak_Count"],"$dec":"HeadShot_Streak_Count_Temp","$mul":["Score_Kill_Headshot_Streak_Successive","$.HeadShot_Streak_Count_Temp","HeadShot_Streak_CurrentScore"],"$inc":["TotalScore","$.HeadShot_Streak_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_HEADSHOTSTREAK","Points":"$.HeadShot_Streak_CurrentScore"}]}]},{"Condition":{"$ge":["$.Moving_Streak_Count",2]},"Actions":[{"$set":["Moving_Streak_Count_Temp","$.Moving_Streak_Count"],"$dec":"Moving_Streak_Count_Temp","$mul":["Score_Kill_Moving_Streak_Successive","$.Moving_Streak_Count_Temp","Moving_Streak_CurrentScore"],"$inc":["TotalScore","$.Moving_Streak_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_MOVINGSTREAK","Points":"$.Moving_Streak_CurrentScore"}]}]},{"Condition":{"$ge":["$.Kill_Streak_Count",2]},"Actions":[{"$set":["Kill_Streak_Count_Temp","$.Kill_Streak_Count"],"$dec":"Kill_Streak_Count_Temp","$mul":["Score_Kill_Streak_Successive","$.Kill_Streak_Count_Temp","Kill_Streak_CurrentScore"],"$inc":["TotalScore","$.Kill_Streak_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_KILLSTREAK","Points":"$.Kill_Streak_CurrentScore"}]}]},{"Condition":{"$eq":["$.ReInitialiseTimer",1]},"Actions":{"$set":["ReInitialiseTimer",0]},"Transition":"State_Kill_Streak_ResetTimer"}],"$timer":[{"Condition":{"$after":"$.StreakTime"},"Actions":[{"$set":["HeadShot_Streak_Count",0]},{"$set":["Moving_Streak_Count",0]},{"$set":["Kill_Streak_Count",0]}],"Transition":"Start"}],"CrowdNPC_Died":[{"Actions":[{"$mul":["Score_Kill_Civilian_Successive","$.CivilianKill_Successive_Count","CivilianKill_Successive_CurrentScore"],"$inc":"CivilianKill_Successive_Count"},{"$set":["CivilianKill_CurrentScore","$.Score_Kill_Civilian"],"$inc":["CivilianKill_CurrentScore","$.CivilianKill_Successive_CurrentScore"]},{"$inc":["TotalScore","$.CivilianKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_CIVILIANKILL","Points":"$.CivilianKill_CurrentScore"}]},{"$set":["HeadShot_Streak_Count",0]},{"$set":["Moving_Streak_Count",0]},{"$set":["Kill_Streak_Count",0]}],"Transition":"Start"}],"BodyHidden":[{"Condition":{"$inarray":{"in":"$.Targets","?":{"$eq":["$.#","$Value.RepositoryId"]}}},"Actions":[{"$mul":["Score_BodyHidden_Successive","$.BodyHidden_Successive_Count","BodyHidden_Successive_CurrentScore"],"$inc":"BodyHidden_Successive_Count"},{"$set":["BodyHidden_CurrentScore","$.Score_BodyHidden"],"$inc":["BodyHidden_CurrentScore","$.BodyHidden_Successive_CurrentScore"]},{"$inc":["TotalScore","$.BodyHidden_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_BODYHIDDEN","Points":"$.BodyHidden_CurrentScore"}]}]}]}}},{"ScoreEvents":{"ScoreEvent_SYNCHRONISEDKILL":{"type":13,"text":"UI_HUD_SCORING_SCORE_KILL_SYNCHRONIZEDKILL"},"ScoreEvent_SYNCHRONISEDKILL_SUCCESSIVE":{"type":14,"text":"UI_HUD_SCORING_SCORE_KILL_SYNCHRONIZEDKILLSUCCESSIVE"}},"Constants":{"Score_Synchronised_Kill":4000,"Score_Synchronised_Kill_Successive":2000,"SynchronisedKillTimerLength":1},"Context":{"PlayerIds":[],"SuccessivePlayerIds":[],"Events":[],"TotalScore":0,"SynchronisedKill_Count":0,"SynchronisedKill_Successive_CurrentScore":0,"SynchronisedKill_CurrentScore":0},"States":{"Start":{"-":{"Actions":[{"$reset":"PlayerIds"},{"$reset":"SuccessivePlayerIds"}]},"Kill":[{"Condition":{"$and":[{"$eq":["$Value.IsTarget",true]},{"$pushunique":["PlayerIds","$Value.PlayerId"]}]},"Transition":"EnterCoopState"}]},"EnterCoopState":{"$timer":[{"Condition":{"$after":"$.SynchronisedKillTimerLength"},"Transition":"Start"}],"Kill":[{"Condition":{"$eq":["$Value.IsTarget",false]},"Transition":"Start"},{"Condition":{"$and":[{"$eq":["$Value.IsTarget",true]},{"$pushunique":["PlayerIds","$Value.PlayerId"]}]},"Actions":[{"$mul":["Score_Synchronised_Kill_Successive","$.SynchronisedKill_Count","SynchronisedKill_Successive_CurrentScore"],"$inc":"SynchronisedKill_Count"},{"$set":["SynchronisedKill_CurrentScore","$.Score_Synchronised_Kill"],"$inc":["SynchronisedKill_CurrentScore","$.SynchronisedKill_Successive_CurrentScore"]},{"$inc":["TotalScore","$.SynchronisedKill_CurrentScore"],"$push":["Events",{"Type":"ScoreEvent_SYNCHRONISEDKILL","Points":"$.SynchronisedKill_CurrentScore"}]}],"Transition":"Start"}]}}}]}],"Entitlements":["LOCATION_AUSTRIA"]},"UserData":{}}

// Co-op versions of contracts. A co-op contract's id is the original's with
// its last 12 hex digits XORed with COOP_ID_KEY, so any Peacock running this
// plugin (the joiner's too) maps the two both ways without keeping state.
// The co-op contract is the original with a multiplayer engine mode: the
// scene's own Hitman is the first player (the contract's single player
// character, 47), and the h3coop mod's brick adds a second Hitman (Knight's
// character id), which CoopCore places next to the first at the start.
const COOP_ID_KEY = 0xc0c0a7c0c0a7n
const COOP_BRICK = "assembly:/_pro/scenes/h3coop/h3coop_second_hitman.brick"
const HERO_47 = { Name: "47", Id: "44eba719-4d3a-4f27-9437-3f29821934b3", MandatoryLoadout: [] }
const SECOND_HERO_ID = "a6e8cd0e-e991-4765-9fa7-26bca77d5146" // Knight, the brick's Hitman
// Contract types that get a co-op version. Sniper contracts have their own
// co-op, creation is the contract editor.
const COOP_TYPES = new Set(["mission", "flashback", "elusive", "escalation", "arcade", "featured", "usercreated", "tutorial", "campaign", "bonus", "vsrace", "evergreen", "placeholder"])

function flipId(id) {
    const m = /^([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-)([0-9a-f]{12})$/i.exec(id ?? "")
    if (!m) {
        return undefined
    }
    return m[1].toLowerCase() + (BigInt("0x" + m[2]) ^ COOP_ID_KEY).toString(16).padStart(12, "0")
}

// Playable contracts only: escalation group containers (no objectives of
// their own) are left out, their levels get co-op versions.
function canCoop(contract) {
    return (
        !!contract?.Metadata?.ScenePath &&
        Array.isArray(contract.Data?.Objectives) &&
        COOP_TYPES.has(contract.Metadata.Type) &&
        !contract.Metadata.H3CoopOf
    )
}

function coopContract(original) {
    const contract = JSON.parse(JSON.stringify(original))
    const meta = contract.Metadata
    meta.H3CoopOf = original.Metadata.Id
    meta.Id = flipId(original.Metadata.Id)
    meta.Enginemodes = ["singleplayer", "multiplayer"]
    const single = (original.Metadata.CharacterSetup ?? []).find((s) => s.Mode === "singleplayer")
    const hero = { ...HERO_47, ...(single?.Characters?.[0] ?? {}) }
    meta.CharacterSetup = [
        { Mode: "singleplayer", Characters: [hero] },
        {
            Mode: "multiplayer",
            Characters: [hero, { Name: "Knight", Id: SECOND_HERO_ID, MandatoryLoadout: hero.MandatoryLoadout ?? [] }],
        },
    ]
    const bricks = contract.Data.Bricks ?? []
    const modes = contract.Data.EngineModesBricks ?? []
    const singleBricks = modes.find((m) => m.Mode === "singleplayer")?.Bricks ?? bricks
    const multiBricks = modes.find((m) => m.Mode === "multiplayer")?.Bricks ?? bricks
    contract.Data.EngineModesBricks = [
        { Mode: "singleplayer", Bricks: singleBricks },
        { Mode: "multiplayer", Bricks: [...multiBricks.filter((b) => b !== COOP_BRICK), COOP_BRICK] },
    ]
    return contract
}

const PLANNING_PAGE = "menusystem/pages/planning/planning_page.json"
// The game's planning page with a "Play co-op" button after Play, shown when
// the planning data carries H3CoopContractId (see the /Planning route below).
// The button opens the co-op contract's multiplayer planning page in the
// sniper game mode: the planning page controller takes the session's game
// mode from the link's "gamemode" argument, and without it the game starts a
// "normal" session with no contract, which fails ("error while trying to
// start the multiplayer session"). The sniper co-op that works uses "sniper".
const PLANNING_PAGE_JSON = {"$databinding menusystem/pages/planning/data/data_planningpage.json":{"controller":"container","actions":{"$include":"menusystem/pages/planning/actions/actions_planningpage.json"},"children":[{"$include":{"$path":"menusystem/elements/general/general_headline.json"}},{"controller":"category","id":"category_controller","view":"menu3.containers.ScrollingTabsContainer","direction":"horizontal","data":{"direction":"horizontal","buttonprompts":[{"actiontype":["lb","rb"],"actionlabel":"$loc UI_BUTTON_PROMPTS_BROWSE_CATEGORIES"}],"topnavigation":{"header":"$loc $formatstring UI_{$.Location.Id}_COUNTRY","title":"$loc $formatstring UI_{$.Location.Id}_CITY","icon":"location"}},"children":[{"view":"menu3.basic.CategoryElement","controller":"categoryitem","id":"category_background","showpressableprompt":false,"data":{"header":"$loc $.Contract.Metadata.Title","title":"$loc UI_BRIEFING_TITLE","icon":"background"},"children":[{"id":"escalation_headline_addon","controller":"container","selectable":false,"pressable":false,"children":[{"$if":{"$condition":{"$or":["$eq($.Contract.Metadata.Type,escalation)","$eq($.Contract.Metadata.Type,arcade)"]},"$then":{"view":"menu3.basic.HeadlineEscalationLevelAddon","row":4.25,"col":0,"selectable":false,"pressable":false,"data":{"completedlevels":"$.GroupData.CompletedLevels","totallevels":"$.GroupData.TotalLevels","completed":"$.GroupData.Completed"}}}}]},{"controller":"list","id":"planning_scroll_container","view":"menu3.containers.ScrollingListContainer","row":1,"nrows":3,"ncols":10.1,"direction":"horizontal","data":{"direction":"horizontal"},"actions":{"$include":{"$path":"menusystem/pages/planning/actions/actions_briefing.json"}},"children":[{"$if $.ShowContextButtons":{"$then":{"id":"button_container","view":"menu3.containers.ListContainer","ncols":2,"nrows":3,"controller":"list","layoutchildren":true,"direction":"vertical","data":{"direction":"vertical"},"children":[{"$databinding menusystem/pages/planning/data/data_contextbutton_objectives.json":{"id":"briefing_button","view":"$.View","pressable":false,"selectable":true,"data":{"title":"$loc UI_MAP_LEGEND_LABEL_GENERAL_OBJECTIVES","buttonnumber":"1","icon":"objective"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_common.json"}}},{"$databinding menusystem/pages/planning/data/data_contextbutton_planning.json":{"id":"planning_button","view":"$.View","pressable":false,"selectable":"$.Selectable","visible":"$.Visible","data":{"title":"$loc UI_MENU_PAGE_TITLE_PLANNING","buttonnumber":"2","icon":"planning"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_common.json"}}},{"$databinding menusystem/pages/planning/data/data_contextbutton_sniper_agentandunlocks.json":{"id":"sniper_agentandunlocks_button","view":"$.View","pressable":false,"selectable":"$.Selectable","visible":"$.Visible","data":{"title":"$loc UI_MENU_PAGE_TITLE_PLANNING_SNIPER","buttonnumber":"2","icon":"planning"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_common.json"}}},{"$databinding menusystem/pages/planning/data/data_contextbutton_play.json":{"id":"PLANNING_BUTTON_PLAY","view":"$.View","pressable":true,"selectable":"$.Selectable","visible":"$.Visible","data":{"header":"$.LocalizedHeader","title":"$.LocalizedTitle","buttonnumber":"$.ButtonNumber","icon":"play"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_play.json"}}},{"$if $not $isnullorempty $.H3CoopContractId":{"$then":{"id":"H3COOP_BUTTON_COOP","view":"menu3.basic.ButtonTileSmall","pressable":true,"selectable":true,"data":{"header":"h3coop","title":"Play co-op","icon":"multiplayer"},"actions":{"accept":{"$datacontext":{"in":"$.","datavalues":{"S2":"$loadoutslot 2","S3":"$loadoutslot 3","S4":"$loadoutslot 4","S5":"$loadoutslot 5"},"do":{"$datacontext":{"in":"$.","datavalues":{"I2":"{$item $.S2.Item.unlockable}.id","I3":"{$item $.S3.Item.unlockable}.id","I4":"{$item $.S4.Item.unlockable}.id","I5":"{$item $.S5.Item.unlockable}.id"},"do":{"link":{"page":"planning_multiplayer","isMultiplayer":true,"args":{"url":"planning","args":{"contractid":"$formatstring {$.H3CoopContractId}~{$.I2}~{$.I3}~{$.I4}~{$.I5}","resetescalation":false},"contractid":"$.H3CoopContractId","gamemode":"sniper","EngineMode":"multiplayer"}}}}}}}}}}},{"$databinding menusystem/pages/planning/data/data_contextbutton_reset.json":{"id":"PLANNING_BUTTON_RESET","view":"$.View","pressable":true,"selectable":"$.Selectable","visible":"$.Visible","data":{"header":"$.LocalizedHeader","title":"$.LocalizedTitle","buttonnumber":"$.ButtonNumber","icon":"play"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_reset.json"}}},{"$databinding menusystem/pages/planning/data/data_contextbutton_exit.json":{"view":"$.View","selectable":"$.Selectable","visible":"$.Visible","data":{"showningame":true,"title":"$loc UI_DIALOG_ACTION_EXIT_TO_MAIN_MENU_TITLE","icon":"exit"},"actions":{"$include":"menusystem/pages/planning/actions/actions_contextbutton_exit.json"}}}]},"$else":{"id":"activate_objective_page","pressable":false,"selectable":false,"actions":{"activated":{"activate-context":{"target":"objective_page","selectcontent":false,"forcereactivation":false}}}}}},{"id":"planning_context","view":"menu3.containers.ListContainer","controller":"headless-context","attachcontentonlyonactivate":false,"deactivatechildondeselect":false,"resetpreviouschildselectiononactivate":true,"manualactivechild":{"$if $not $.ShowContextButtons":{"$then":"objective_page"}},"pressable":false,"selectable":true,"data":{"direction":"horizontal"},"children":[{"id":"objective_page","controller":"headless-contextitem","pressable":false,"selectable":true,"col":0,"row":0,"children":[{"controller":"container","actions":{"$datacontext":{"in":"$.","datavalues":{"ButtonId":"briefing_button"},"do":{"$include":{"$path":"menusystem/pages/planning/actions/actions_context_common.json"}}}},"children":[{"$include":{"$path":"menusystem/pages/planning/content/context_objectives.json"}}]}]},{"$if $not $.IsSniperPlanning":{"$then":{"id":"planning_page","controller":"headless-contextitem","pressable":false,"selectable":true,"col":0,"row":0,"children":[{"controller":"container","pressable":false,"selectable":true,"actions":{"$datacontext":{"in":"$.","datavalues":{"ButtonId":"planning_button"},"do":{"$include":{"$path":"menusystem/pages/planning/actions/actions_context_common.json"}}}},"children":[{"$include":{"$path":"menusystem/pages/planning/content/context_loadout.json"}}]}]}}},{"$if $.IsSniperPlanning":{"$then":{"id":"sniper_agentandunlocks_page","controller":"headless-contextitem","pressable":false,"selectable":true,"col":0,"row":0,"children":[{"controller":"container","pressable":false,"selectable":true,"actions":{"$datacontext":{"in":"$.","datavalues":{"ButtonId":"sniper_agentandunlocks_button"},"do":{"$include":{"$path":"menusystem/pages/planning/actions/actions_context_common.json"}}}},"children":[{"$include":{"$path":"menusystem/pages/planning/content/context_sniper_agentandunlocks.json"}}]}]}}},{"id":"play_page","controller":"headless-contextitem","pressable":false,"selectable":true,"col":0,"row":0,"children":[{"controller":"container","pressable":false,"selectable":true,"actions":{"$datacontext":{"in":"$.","datavalues":{"ButtonId":"PLANNING_BUTTON_PLAY"},"do":{"$include":{"$path":"menusystem/pages/planning/actions/actions_context_common.json"}}}},"children":[{"$include":{"$path":"menusystem/pages/planning/content/context_play.json"}}]}]},{"id":"empty_page","controller":"headless-contextitem","pressable":false,"selectable":false,"col":0,"row":0}]}]}]},{"$if $not $isnull $.ChallengeData":{"$then":{"$include":{"$path":"menusystem/elements/challenges/challengestab.json"}}}},{"$if $not $eq ($.Contract.Metadata.Type,creation)":{"$then":{"$include":{"$path":"menusystem/elements/opportunities/opportunitiestab.json"}}}},{"$if":{"$condition":{"$and":["$not $eq ($.Contract.Metadata.Type,creation)","$not $eq ($.Contract.Metadata.Type,evergreen)"]},"$then":{"controller":"categoryitem","view":"menu3.basic.CategoryElement","id":"category_leaderboard","data":{"title":"$loc UI_MENU_ELEMENT_LEADERBOARDS","icon":"leaderboard"},"children":[{"$if":{"$condition":{"$or":["$eq ($.Contract.Metadata.Type,tutorial)","$eq ($.Contract.Metadata.Type,vsrace)"]},"$then":{"$include":{"$path":"menusystem/elements/leaderboard/data/leaderboard_notavailable.json"}},"$else":{"$datacontext":{"in":"$.","datavalues":{"InContractId":"$.Contract.Metadata.Id","Difficulties":"$.Difficulties","LeaderboardType":{"$if $eq ($currentenginemode,multiplayer)":{"$then":"multiplayer","$else":"singleplayer"}}},"do":{"$include":{"$path":"menusystem/elements/leaderboard/leaderboardasync.json"}}}}}}]}}}]}]}}

// The game's item list of a loadout slot. After picking an item it goes back
// to the nearest page of a target list in history, which lacks the multiplayer
// planning page: co-op planning fell back to the single player page. In
// multiplayer it goes back to planning_multiplayer (a joined player's lobby
// page; going back like Esc made them leave the lobby). The host's co-op page
// is not kept in history, so for the host this opens it again (CoopCore then
// sets up a fresh lobby while nobody has joined).
const STASHPOINT_SLOT = "menusystem/pages/stashpoint/stashpointslot.json"
const STASHPOINT_SLOT_JSON = {"$if $isnullorempty $.Items":{"$then":{"$include":{"$path":"menusystem/elements/challenges/challenges_notavailable.json"}},"$else":{"$datacontext":{"in":"$.","datavalues":{"GroupedItems":{"$arraygroupby":{"source":{"$arraysort":{"source":"$.Items","property":"Item.Unlockable.Subtype","order":["container","pistol","smg","shotgun","assaultrifle","sniperrifle","melee","tool","distraction","poison","explosive","classic","formal","coats","casual","tactical","themed","celebrity","deluxe","sins","evergreen"]}},"property":"Item.Unlockable.Subtype"}}},"do":{"controller":"category","id":"sub_category_controller","container":"sub_category_container","view":"menu3.containers.ScrollingTabsContainer","ncols":10,"direction":"horizontal","submenunavigation":true,"loopedselection":false,"data":{"direction":"horizontal","submenu":true},"children":{"$each":{"in":"$.GroupedItems","do":{"id":"$formatstring {$.by}_container","view":"menu3.basic.SubCategoryElement","controller":"categoryitem","data":{"title":"$loc $formatstring UI_ITEM_SUBTYPE_IN_PLURAL_{$.by}"},"children":[{"controller":"group","view":"menu3.containers.ScrollingListContainer","id":"$formatstring scroll_container_{$.by}","layoutchildren":true,"row":1,"nrows":3,"ncols":10,"direction":"horizontal","data":{"direction":"horizontal"},"children":{"$each":{"in":{"$arraysort":{"source":"$.group","condition":{"$if $eq ($.Item.Unlockable.Type,disguise)":{"$then":{"$if $not $isnull $.Item.Unlockable.Properties.OrderIndex":{"$then":"$.Item.Unlockable.Properties.OrderIndex","$else":10000}},"$else":"$loc {$item $.Item.Unlockable}.name"}}}},"do":{"$if":{"$condition":{"$or":["$not $eq ($.Item.Unlockable.Id,TOKEN_OUTFIT_WET_SUIT)","$not $eq ($.@global.args.location,LOCATION_NEWZEALAND)"]},"$then":{"$mergeobjects":[{"$if $.@global.args.usetalltile":{"$then":{"view":"menu3.basic.ItemTileTall","nrows":3},"$else":{"view":"menu3.basic.ItemTileSmall","nrows":1.5}}},{"$datacontext":{"in":"$.","datavalues":{"LocalizedReproItem":"$item $.Item.Unlockable"},"do":{"ncols":2,"id":"$.LocalizedReproItem.id","data":{"_header":"$loc $formatstring UI_ITEM_SUBTYPE_{$.Item.Unlockable.Subtype}","mousemode":{"$if $eq($inputcontrollertype,touchinput)":{"$then":"onover-hover-onup-select"}},"title":"$loc $.LocalizedReproItem.name","image":"$.LocalizedReproItem.image","rarity":"$.LocalizedReproItem.rarity","icon":{"$if $eq ($.Item.Unlockable.Type,disguise)":{"$then":"disguise","$else":"$.Item.Unlockable.Subtype"}},"perks":"$.LocalizedReproItem.perks","itemcount":"$.LocalizedReproItem.itemcount","header":{"$if $isinloadout $.LocalizedReproItem.repositoryid":{"$then":"$loc UI_MENU_PAGE_LOADOUT_ALREADY_IN_USE","$else":"$loc $formatstring UI_ITEM_SUBTYPE_{$.Item.Unlockable.Subtype}"}}},"actions":{"select":{"replace-children":{"target":"headline_container","children":[{"view":"menu3.basic.ItemHeadlineElement","data":{"header":{"$if $isinloadout $.LocalizedReproItem.repositoryid":{"$then":"$loc UI_MENU_PAGE_LOADOUT_ALREADY_IN_USE","$else":"$loc $formatstring UI_ITEM_SUBTYPE_{$.Item.Unlockable.Subtype}"}},"title":"$loc {$item $.Item.Unlockable}.name","typeicon":{"$if $eq ($.Item.Unlockable.Type,disguise)":{"$then":"disguise","$else":"$.Item.Unlockable.Subtype"}},"rarity":"{$item $.Item.Unlockable}.rarity","perks":"{$repository $.Item.Unlockable.Properties.RepositoryId}.Perks"}}]}},"deselect":{"replace-children":{"target":"headline_container","children":[]}},"actiony":{"prompt_label":"$loc UI_DIALOG_SHOW_DETAILS","prompt_alticon":"info","show-modal":{"config":{"priority":"low","view":"menu3.modal.ModalDialogItemDetails","buttons":["$loc UI_DIALOG_OK",{"type":"cancel"}],"data":{"type":"$.Item.Unlockable.Type","subtype":{"$if $eq ($.Item.Unlockable.Type,disguise)":{"$then":"disguise","$else":"$.Item.Unlockable.Subtype"}},"name":"$loc {$item $.Item.Unlockable}.name","description":"$loc {$item $.Item.Unlockable}.desc","rarity":"$.Item.Unlockable.Properties.Rarity","item":"$repository $.Item.Unlockable.Properties.RepositoryId","image":"{$item $.Item.Unlockable}.image","displaybuttons":[{"actiontype":"cancel","actionlabel":"$loc UI_BUTTON_PROMPTS_ACTION_BACK","hideIndicator":true}],"actionAndKillTypes":{"$datacontext":{"in":"$.","datavalues":{"ItemRepositoryId":"$repository $.Item.Unlockable.Properties.RepositoryId"},"do":{"$include":{"$path":"menusystem/elements/items/items_actionandkilltypedata.json"}}}}}}}},"accept":[{"$if $.@global.args.set-stashpoint":{"$then":{"set-loadout-agencypickup":{"id":"$.@global.args.stashpoint"}}}},{"loadout":{"mode":"equip","slotid":"$.SlotId","instance":"$.Item"}},{"$if $eq ($currentenginemode,multiplayer)":{"$then":{"request-back":{"target":["planning_multiplayer"],"usecache":{"$if $isnull $.@global.args.usecacheonreturn":{"$then":false,"$else":"$.@global.args.usecacheonreturn"}}}},"$else":{"request-back":{"target":["contractcreation_planning","planning","multiplayer","gamemode_versus"],"usecache":{"$if $isnull $.@global.args.usecacheonreturn":{"$then":false,"$else":"$.@global.args.usecacheonreturn"}}}}}}]}}}}]}}}}}}]}}}}}}}}

// The planning page's loadout tiles, opening their item, agency pickup and
// entrance pages with "clearcurrentpagecontext": false (as the sniper
// planning's weapon tile does): otherwise the planning page is dropped from
// history, and in multiplayer coming back closed the co-op planning page and
// with it the lobby (a joined player left it).
const LOADOUT_ACTIONS = {
    "menusystem/pages/planning/actions/actions_loadoutslot.json": {"accept":{"link":{"page":"stashpoint","args":{"url":"stashpoint","args":{"gatemode":"","contractid":"$.ContractId","location":"$.Location","stashpoint":"","allowlargeitems":true,"allowcontainers":"$not $.IsContainer","slotid":"$.SlotId","slotname":"$formatstring {$.SlotName}{$formatstring $.SlotId}","usecacheonreturn":true},"gatemode":"","contractid":"$.ContractId","location":"$.Location","stashpoint":"","allowlargeitems":true,"allowcontainers":"$not $.IsContainer","slotid":"$.SlotId","slotname":"$formatstring {$.SlotName}{$formatstring $.SlotId}","icon":"$.SlotName","selecteditem":"$.ItemId","selectedtype":"$.ItemSubType","usetalltile":"$.Actions.Link.UseTallTile","usewhitelineheader":"$.Actions.Link.UseWhiteLineHeader","usecacheonreturn":true},"clearcurrentpagecontext":false}},"actiony":{"$if":{"$condition":{"$and":["$.Item.equipped","$not $.Actions.Unequip.Disabled"]},"$then":{"prompt_label":"$loc UI_BUTTON_PROMPTS_ACTION_LOADOUT_UNEQUIP","prompt_alticon":"trashbin","loadout":{"mode":"unequip","slotid":"$.SlotId"}}}},"select":{"replace-children":{"target":"headline_container","children":[{"id":"headline-element","view":"menu3.basic.ItemHeadlineElement","data":{"header":"$.Header","title":"$.Title","icon":"$.Icon","rarity":"$.Rarity","perks":"$.Perks"}}]}},"deselect":{"replace-children":{"target":"headline_container","children":[]}}},
    "menusystem/pages/planning/actions/actions_loadoutslot_agencypickup.json": {"accept":{"link":{"page":"selectagencypickup","args":{"url":"selectagencypickup","args":{"gatemode":"","contractId":"$.ContractId","usecacheonreturn":true},"gatemode":"","contractId":"$.ContractId","selectedagencypickup":"$loadoutagencypickup","selecteditem":"$.ItemId","selectedtype":"$.ItemSubType","usecacheonreturn":true},"clearcurrentpagecontext":false}},"actiony":{"$if":{"$condition":{"$and":["$.Item.equipped","$not $.Actions.Unequip.Disabled"]},"$then":{"prompt_label":"$loc UI_BUTTON_PROMPTS_ACTION_LOADOUT_UNEQUIP","prompt_alticon":"trashbin","loadout":{"mode":"unequip","slotid":"6"}}}},"select":{"replace-children":{"target":"headline_container","children":[{"id":"headline-element","view":"menu3.basic.ItemHeadlineElement","data":{"header":"$.Header","title":"$.Title","icon":"$.Icon","rarity":"$.Rarity","perks":"$.Perks"}}]}},"deselect":{"replace-children":{"target":"headline_container","children":[]}}},
    "menusystem/pages/planning/actions/actions_loadoutslot_entrance.json": {"accept":{"link":{"page":"selectentrance","args":{"url":"selectentrance","args":{"gatemode":"","contractId":"$.ContractId","usecacheonreturn":true},"gatemode":"","contractId":"$.ContractId","selectedentrance":"{$loadoutselectedentrance}.RepositoryId","usecacheonreturn":true},"clearcurrentpagecontext":false}},"select":{"replace-children":{"target":"headline_container","children":[{"id":"headline-element","view":"menu3.basic.HeadlineElement","data":{"header":"$.Header","title":"$.Title","icon":"$.Icon"}}]}},"deselect":{"replace-children":{"target":"headline_container","children":[]}}},
}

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

// Every contract id Peacock lists by location (main missions, special
// assignments, escalations, ...), every elusive target and elusive arcade.
function knownContractIds(controller) {
    const ids = new Set()
    const collect = (value) => {
        if (typeof value === "string") {
            ids.add(value)
        } else if (Array.isArray(value)) {
            value.forEach(collect)
        } else if (value && typeof value === "object") {
            Object.values(value).forEach(collect)
        }
    }
    try {
        const { missionsInLocation } = require("@peacockproject/core/contracts/missionsInLocation")
        collect(missionsInLocation.h3)
    } catch (e) {
        log(LogLevel.WARN, `no missionsInLocation module: ${e}`, TAG)
    }
    for (const [module, name] of [
        ["@peacockproject/core/contracts/elusiveTargets", "orderedETs"],
        ["@peacockproject/core/contracts/elusiveTargetArcades", "orderedETAs"],
    ]) {
        try {
            collect(require(module)[name])
        } catch (e) {
            log(LogLevel.WARN, `no ${name}: ${e}`, TAG)
        }
    }
    return [...ids].filter((id) => flipId(id))
}

function exportCoopContracts(controller, dir) {
    fs.mkdirSync(dir, { recursive: true })
    let written = 0
    for (const id of knownContractIds(controller)) {
        const original = controller.resolveContract(id, "h3")
        if (!canCoop(original)) {
            continue
        }
        const contract = coopContract(original)
        // For the game's files only: Peacock gets co-op contracts from this
        // plugin (h3mod keeps "peacock": false contracts out of Peacock).
        const file = { ...contract, SMF: { ...contract.SMF, peacock: false } }
        fs.writeFileSync(path.join(dir, `${contract.Metadata.Id}.contract.json`), JSON.stringify(file, null, "\t"))
        written++
        // What the game will be served for the co-op id must be this.
        const served = controller.resolveContract(contract.Metadata.Id, "h3")
        if (served?.Metadata?.Id !== contract.Metadata.Id || served?.Metadata?.H3CoopOf !== id) {
            log(LogLevel.WARN, `co-op contract ${contract.Metadata.Id} of ${id} does not resolve`, TAG)
        }
    }
    log(LogLevel.INFO, `exported ${written} co-op contracts to ${dir}`, TAG)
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

    // Co-op contracts are resolved on demand from the original's id.
    let resolvingCoop = false
    // Peacock runs this hook on every contract lookup (the Hub page makes
    // hundreds); flipping and looking up every id made the Hub take over 10 s
    // and the game time out. Only ids of known contracts' co-op versions are
    // looked up, from a map remade at most once a minute (Peacock fills its
    // lists after plugins load, elusive targets later still).
    let coopIds = new Map()
    let coopIdsAt = 0
    controller.hooks.getContractManifest.tap(TAG, (id, gameVersion) => {
        if (resolvingCoop) {
            return undefined
        }
        if (!coopIds.has(id?.toLowerCase()) && Date.now() - coopIdsAt > 60_000) {
            coopIds = new Map(knownContractIds(controller).map((original) => [flipId(original), original]))
            coopIdsAt = Date.now()
        }
        const originalId = coopIds.get(id?.toLowerCase())
        if (!originalId) {
            return undefined
        }
        resolvingCoop = true
        try {
            const original = controller.resolveContract(originalId, gameVersion ?? "h3")
            return canCoop(original) ? coopContract(original) : undefined
        } finally {
            resolvingCoop = false
        }
    })

    // The multiplayer planning page's loadout slots ask for their items with
    // the slot number glued to the name and no slot id
    // ("slotid=&slotname=concealedweapon2"). Peacock picks the slot type from
    // the id and the game equips a picked item into the SlotId of the answer,
    // so the list was empty and picks went nowhere. Answered here as Peacock
    // would (H3: no template) with the slot id from the name.
    override(menuDataRouter, "get", "/stashpoint", (req, res, next) => {
        const slot = /^([a-z_]+?)(\d+)$/i.exec(req.query?.slotname ?? "")
        if (req.gameVersion !== "h3" || req.query?.slotid || !slot) {
            return next()
        }
        res.json({
            template: null,
            data: getModernStashData({ ...req.query, slotid: slot[2] }, req.jwt.unique_name, req.gameVersion),
        })
    })

    // The planning page learns its contract's co-op id.
    // "Play co-op" passes the items equipped on the planning page it leaves:
    // the game keeps loadout changes to itself until a mission starts, and the
    // co-op page loads the location's saved loadout, which they are saved to
    // here, as the game's own save does. The game builds planning requests
    // from a fixed set of arguments and refuses unknown data routes, so the
    // item ids ride on the request's contract id ("<id>~<slot 2>~...~<slot 5>")
    // and are taken off here.
    override(menuDataRouter, "get", "/Planning", (req, res, next) => {
        const parts = String(req.query?.contractid ?? "").split("~")
        if (parts.length < 2) {
            return next()
        }
        const picks = {}
        parts.slice(1).forEach((id, i) => {
            if (/^[A-Za-z0-9_]+$/.test(id)) {
                picks[String(i + 2)] = id
            }
        })
        const location = Object.keys(picks).length && controller.resolveContract(parts[0], req.gameVersion)?.Metadata?.Location
        if (location) {
            if (getFlag("loadoutSaving") === "PROFILES") {
                const set = loadouts.getLoadoutFor(req.gameVersion) ?? loadouts.createDefault(req.gameVersion)
                set.data[location] = { ...set.data[location], ...picks }
                loadouts.save().catch((e) => log(LogLevel.WARN, `loadout not saved: ${e}`, TAG))
            } else {
                const user = getUserData(req.jwt.unique_name, req.gameVersion)
                user.Extensions.defaultloadout ??= {}
                user.Extensions.defaultloadout[location] = { ...user.Extensions.defaultloadout[location], ...picks }
                writeUserData(req.jwt.unique_name, req.gameVersion)
            }
            log(LogLevel.INFO, `co-op planning loadout for ${location}: ${JSON.stringify(picks)}`, TAG)
        }
        req.url = req.url.replace(/([?&]contractid=)[^&]*/, `$1${encodeURIComponent(parts[0])}`)
        try {
            req.query.contractid = parts[0]
        } catch {}
        next()
    })

    override(menuDataRouter, "get", "/Planning", (req, res, next) => {
        const json = res.json.bind(res)
        res.json = (body) => {
            const contract = body?.data?.Contract
            if (canCoop(contract)) {
                body.data.H3CoopContractId = flipId(contract.Metadata.Id)
            }
            return json(body)
        }
        next()
    })

    // H3COOP_EXPORT=<dir>: write the co-op contract of every contract listed
    // in a location (and every elusive target) there, as .contract.json files
    // for the h3coop mod: a joining game looks contracts up in its own files
    // (h3mod puts them into the game's contract list).
    // Only the copy mods/gen-coop-missions.sh marks with H3COOP_EXPORTER
    // does, not a deployed mod's.
    if (process.env.H3COOP_EXPORT && typeof H3COOP_EXPORTER !== "undefined") {
        require("timers").setTimeout(() => exportCoopContracts(controller, process.env.H3COOP_EXPORT), 5000)
    }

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
            list.push(SNIPER_PAGE, PLANNING_PAGE, STASHPOINT_SLOT, ...Object.keys(LOADOUT_ACTIONS))
        }
    })

    menuSystemDatabase.hooks.getConfig.tap(TAG, (name, gameVersion) => {
        if (gameVersion !== "h3") {
            return undefined
        }
        if (name === "/" + SNIPER_PAGE.slice("menusystem/".length)) {
            return SNIPER_PAGE_JSON
        }
        if (name === "/" + PLANNING_PAGE.slice("menusystem/".length)) {
            return PLANNING_PAGE_JSON
        }
        if (name === "/" + STASHPOINT_SLOT.slice("menusystem/".length)) {
            return STASHPOINT_SLOT_JSON
        }
        for (const [file, json] of Object.entries(LOADOUT_ACTIONS)) {
            if (name === "/" + file.slice("menusystem/".length)) {
                return json
            }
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

    // A co-op contract's session counts for the original contract: the game
    // plays the co-op contract GetForPlay2 serves, while challenges (picked
    // from the session's contract id when the session starts, including
    // those for specific contracts), completion, escalation progress and XP
    // go to the original. GetForPlay2 creates the session right after its
    // answer is sent.
    // The game tags its events with the contract it plays (the co-op one),
    // and Peacock drops events whose contract is not their session's, with a
    // dump of every session each time (thousands per mission). Events of a
    // co-op contract are retagged with the original, as their session is.
    const originals = new Map()
    const originalOf = (id) => {
        if (!originals.has(id)) {
            originals.set(id, controller.resolveContract(id, "h3")?.Metadata?.H3CoopOf ?? null)
        }
        return originals.get(id)
    }
    for (const route of ["/SaveAndSynchronizeEvents3", "/SaveAndSynchronizeEvents4", "/SaveEvents2"]) {
        override(eventRouter, "post", route, async (req, res, next) => {
            const encoding = req.headers?.["content-encoding"]
            if (encoding && encoding !== "identity") {
                return next()
            }
            const body = await readBody(req)
            for (const event of Array.isArray(body?.values) ? body.values : []) {
                const original = typeof event?.ContractId === "string" && originalOf(event.ContractId)
                if (original) {
                    event.ContractId = original
                }
            }
            next()
        })
    }

    override(contractRoutingRouter, "post", "/GetForPlay2", (req, res, next) => {
        res.on("finish", () => {
            const session = getSession(req.jwt?.unique_name)
            const coop = session && controller.resolveContract(session.contractId, session.gameVersion)
            const original = coop?.Metadata?.H3CoopOf
            if (!original || !controller.resolveContract(original, session.gameVersion)) {
                return
            }
            session.contractId = original
            session.challengeContexts = {}
            controller.challengeService.startContract(session)
            log(LogLevel.INFO, `session ${session.Id} of co-op contract ${coop.Metadata.Id} counts for ${original}`, TAG)
        })
        next()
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
