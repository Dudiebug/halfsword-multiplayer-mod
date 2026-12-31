// HSMMod.ini next to the game exe. Missing file or role=off keeps the game fully vanilla.
#pragma once
#include "match/hsm_class.h"
#include "match/hsm_hud_style.h"
#include "combat/hsm_claimcheck.h"
#include "hsm_chat.h"
#include "hsm_inputdelay.h"
#include "session/hsm_region.h"
#include "session/hsm_structure.h"
#include "voice/hsm_voice_ui.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hsm {
// Steam: lobby-driven (Multiplayer button on the main menu; lobby owner hosts). Server: below.
enum class Role { Off, Steam, Server };   // Server: a hosted retail instance with no fighter of its own, auto-starting matches

struct Config {
    Role role = Role::Steam;
    std::string playerName = "Player";
    // Names (session/hsm_player_names.h). nickname=: what other players see instead of your Steam name, 24 characters at most
    // (empty: the Steam name). lobbyName=: the name of the lobby you host, 32 characters (empty: "<you>'s fight"). hideNames=1:
    // every other player shows as "Player N" by slot on this screen only (name tags, chat, scores, kill feed, lobby page).
    // region=: the lobby browser's region pick (Auto guesses it from the nearest Steam relay; session/hsm_region.h).
    // All four are set on the multiplayer page and written back (SaveIniValues).
    std::string nickname;
    std::string lobbyName;
    bool hideNames = false;
    Region region = Region::Auto;
    int snapshotHz = 30;
    int inputHz = 60;
    // 1: send input only for host physics or hand-off; capture still drains in owner mode. 0 restores the always-on uplink.
    bool inputOnDemand = true;
    // role=server only (0.9.0): sync_mode=host runs host physics (the server simulates every fighter, SyncMode::Host);
    // owner (the default) is per player. A Steam lobby host picks it on the lobby page (the Sync row) instead.
    bool hostPhysics = false;
    // true: clients also send Pose and Vitals straight to each other (Steam lobbies only; session/hsm_mesh.h), and the host
    // stops relaying what a client already hears directly (default from 0.7.0-pre6). false (mesh=0): every stream goes
    // through the host, as in 0.6.5. Used where the host and the client both have it on.
    bool mesh = true;
    // false (the default after 0.8.0-pre14): no hand-off (sync/hsm_handoff.h, rev 32). Every fighter stays with its own player,
    // grabs included, as in 0.8.0-pre7. hand_off=1 turns it back on; it happens only where the host and both players have it.
    bool handOff = false;
    // true (default from 0.8.0-pre17): a grab on any bone drags the way a down body's foot did in 0.8.0-pre7: the held
    // limb or torso part left to the hold on the grabber's screen, part of the pull on the held player's pelvis and
    // chest, and no snap of a held stand-in (sync/hsm_grab.h DragYieldBones). grab_drag=0: as 0.8.0-pre16. Per machine.
    bool grabDrag = true;
    // How a level prop built of several bodies joined by physics constraints (the Pit's bridge, a chain) is synced
    // (session/hsm_structure.h). soft (default from 0.8.0-pre18): the host streams all its bodies as one snapshot at 20 Hz and
    // the others steer their copy toward it with velocity, never teleporting a body; the map reset leaves it be. local: every
    // machine simulates its own copy, nothing streams it. full: as 0.8.0-pre17 (streamed and teleported). The old 0 reads as
    // soft, 1 as full. Per machine.
    StructureMode syncStructures = StructureMode::Soft;
    // true (default): under soft, a barrel, crate or plank that broke on this machine alone follows the host's, piece by piece.
    // structure_follow_broken=0: it is left to the physics here, as 0.8.0-pre30. Per machine.
    bool structureFollowBroken = true;
    // A break of a structure that could not go to the host at once (just after a snap, or over the report budget) waits and is
    // passed on, so every copy breaks alike. structure_share_held_breaks=0: it stays on this screen, as 0.8.0-pre30. Per machine.
    bool structureShareHeld = true;
    // true (default from 0.8.0-pre35): under soft, while the host's copy of a late-found barrel, crate or plank moves, this machine's
    // copy is placed from the host's states as a rock is, not only steered by velocity. structure_follow_moving=0: steered, as
    // 0.8.0-pre34. Per machine.
    bool structureFollowMoving = true;
    // true (default from 0.8.0-pre36): a hanging bridge takes the rest lock's placing and the moving follow too, all its bodies at
    // once. structure_bridges_follow=0: it is steered, as 0.8.0-pre35. Per machine.
    bool structureBridgesFollow = true;
    // true (default from 0.8.0-pre36): a barrel plank that came off on another machine comes off here by the barrel's own code, so
    // its collision, sound and Health match. structure_game_break=0: only taken off, as 0.8.0-pre35. Per machine.
    bool structureGameBreak = true;
    // true (default): a client records where each free physics prop lay early in a fight level and matches the census on that
    // place, so a roll before the first match does not cost a home (ObjectSync). prop_census_snapshot=0: the place at the first
    // match, as 0.8.0-pre34. Per machine.
    bool propCensusSnapshot = true;
    // A soft structure at rest (sync/hsm_rest_lock.h): a copy far from the host's rest pose is placed once to it, then held still
    // until something touches it here or the host's root moves. structure_rest_lock=0: steered as 0.8.0-pre34. Per machine.
    bool structureRestLock = true;
    // true (default from 0.8.0-pre19): under host physics a client's camera lock-on works again (sync/hsm_lockon.h): the client
    // aims at its target itself, as the game's lock-on does, and tells the host which fighter it holds. host_lock_on=0: no lock-on
    // for a client under host physics, as up to 0.8.0-pre18. Per machine (the client's).
    bool hostLockOn = true;
    bool hostInputRecovery = true;   // client fallback for a stalled native camera under host physics
    // true (default from 0.8.0-pre19): the host plays other players' input on their fighters with fewer game calls
    // (sync/hsm_drivelean.h: a held guard is fed once, an unchanged aim is not set again, the game instance is found
    // once). drive_lean=0: fed as in 0.8.0-pre17. Host only.
    bool driveLean = true;
    // true (default from 0.8.0-pre20): every player's build (the passport's Weight: body mass and grip strength) is forced to
    // the lobby tier's, as a bot of that tier is built (shared match/hsm_match.h ForcedWeight; Brawl: the default 0.5), so no
    // player is heavier or stronger-gripped than another because of their Free Mode passport (#294 #295 #301). force_strength=0:
    // each keeps their own build, clamped to 0..1. The host's value rules the match (MatchInfo.forceStrength).
    bool forceStrength = true;
    // Host physics, the host's own input (hsm_inputdelay.h): auto (default) delays its fighter's buttons and movement by
    // the clients' median input lag so the fight is even; 0 off; <ms> fixed (0-200). INI only, never in the lobby. Host only.
    HostDelaySetting hostInputDelay;
    // true (default from 0.8.0-pre19): a sheathed weapon that hangs in a scabbard has the scabbard's own joint moved to the
    // Mesh (not the slot constraint) and a watchdog puts a slot weapon that stays 40 cm from its socket back
    // (standin_slots.h). scabbard_fix=0: as 0.8.0-pre18. Per machine; owner sync too.
    bool scabbardFix = true;
    // true (default): collision between a stand-in and other fighters' Box1, the invisible box behind a fighter's back, is
    // turned off as the game does between live fighters (gameplay/fighter_boxes.h). standin_box_fix=0 leaves it on. Per machine.
    bool standInBoxFix = true;
    // hair_settle=1 (crash family 2, exe+0x4DF1614): a fighter the mod destroys has its hair simulation turned off, and is
    // destroyed with its groom a few frames later, out of sight (Adapter::DestroyFighter). 0: all in the same call, as in
    // 0.8.2-beta1. Per machine.
    bool hairSettle = true;
    // hair_hide_first=1 (with hair_settle, exe+0x4DF161E): the removed fighter is hidden first and its hair simulation goes off 3
    // frames later, not in the same call (the 0.8.3-0.9.0 render-thread hair crashes came 0-34 ms after that call). 0: as 0.9.0. Per machine.
    bool hairHideFirst = true;
    // hair_pause_first=1 (with hair_hide_first, exe+0x4DF1614/161E): the removed fighter's hair simulations are also paused at
    // the hide, and the simulation goes off 4 frames later. Hiding alone does not stop them (the 0.9.1-0.9.3-beta1 hair
    // crashes came 3-103 ms after the delayed call). 0: as 0.9.1. Per machine.
    bool hairPauseFirst = true;
    // spawn_gap_ms (crash family J, exe+0x21E5CA4; shared/session/hsm_spawn_pace.h): a stand-in spawn here waits this
    // long after the last fighter spawn here, and so does a host's queued respawn. 0-500; 0: one a frame, as in
    // 0.8.2-beta1. Per machine.
    int spawnGapMs = 120;
    // standin_blob_wait_ms (#4496): a stand-in whose Spawn names a loadout that has not arrived here appears after this
    // long in the newest loadout this machine has for that player (or the default one), and is made again in its own
    // when that arrives. 0-60000; 0: waits for the loadout however long it takes, as before. Per machine.
    int standInBlobWaitMs = 2000;
    // How far a stand-in's arm joints open past the game's own limits, degrees (sync/hsm_joint_limits.h): an owner's arm posed past
    // one stopped short here. 0-60; 0: the game's own. Per machine; owner sync.
    int standInArmLimits = 25;
    // A test switch, off by default: every stand-in here has Box1 stop blocking bodies, and its DriverSkeleton and
    // CharacterMesh_Head lose collision, all back when it becomes a live fighter (standin_rig.cpp). standin_parts_off=1.
    // Per machine; owner sync.
    bool standInPartsOff = false;
    // true (default from 0.8.0-pre24): the Fenced-ring scenario keeps its BP_Fence_Bags: the level manager's own
    // level-load reset of "Current Lose Condition" is followed by the mod setting it back to 3 before the level script
    // destroys the bags (#706). fence_fix=0: as 0.8.0-pre23 (the fence never survives a level load). Per machine:
    // every machine's level manager wipes its own game instance, so every player in the fight needs it on.
    bool fenceFix = true;
    // true (default from 0.8.0, #3199): in a Crypts gather's run the world keeps running under the pause menu (a paused
    // world stops the 1 s keep-alive and the host drops the player after 15 s). crypts_pause_lift=0: the stock pause.
    // Per machine.
    bool cryptsPauseLift = true;
    // true (default from 0.8.0, #3199): every Crypts run starts as a new random character of the lobby's tier, made by the
    // game's own fighter generator (the rank's build and gear, the Weapons row's filter), and a player who brought no kit
    // fights as one. crypts_random_character=0: the run starts as the game's blank peasant, and so does a player with no kit.
    // Per machine (the host decides the no-kit fighters).
    bool cryptsRandomCharacter = true;
    // true (default from 0.8.0-pre50): the host kills a wave bot that fell far below its spawn height or stood still for 90 s
    // with no player near, and the bots left of a wave in which nothing spawned or died for 5 minutes (#2413;
    // match/hsm_bot_watchdog.h). bot_watchdog=0: a stuck bot holds its wave. Host only.
    bool botWatchdog = true;
    // max_bots_alive (#4502): a host running Survival or Zombies keeps at most this many bots alive at once (1-10; Zombies
    // also one per player). The wave sizes do not change: its other bots come as these fall. MatchConfig::maxBotsAlive.
    int maxBotsAlive = 10;
    // true (default from 0.8.0-pre50): a client removes the fighters only its own copy of the level has (the level starts
    // its stock foes on every machine) every frame for 6 s after the level's start-up, and once a second after that, match or
    // no match (#2754; match/hsm_foreign_purge.h). purge_early=0: once a second, only while a match runs. Client only.
    bool purgeEarly = true;
    // true (default from 0.8.0-pre26): a blade lodged in my fighter on the attacker's screen does no stuck damage here where
    // my own replay of that blow found my armour stopped the whole cut (combat/hsm_armor_gate.h): the attacker's copy of my
    // fighter lags mine, so a blade could lodge there through armour that held here. stuck_armor_gate=0: every stuck
    // blade is replayed, as 0.8.0-pre25. Per machine: the victim's setting applies.
    bool stuckArmorGate = true;
    // true (default from 0.7.0-pre6): with the mesh on, the host also plans each client pair's fastest path from the
    // measured pings and a client may pass another pair's Pose and Vitals on (detours, session/hsm_detour.h). detour=0
    // turns it off; nothing happens with mesh=0.
    bool detour = true;
    // true (default): on a Steam lobby every client pings the host and every other client every 2 s and reports the
    // results to the host every 10 s; both log them in the health window ("ping:" lines). Measures what a mesh would get
    // without turning it on. Host and clients both need it; mesh=1 is not needed.
    bool peerPing = true;
    // true (default): when a Steam lobby's host leaves, the member Steam makes the new lobby owner hosts the same lobby
    // and the others follow it (session/hsm_migration.h) instead of everyone going back to the menu.
    bool hostMigration = true;
    // true (default): the host resets the map at each Duel round and each rematch (props back to their start, objects spawned
    // in the round gone, the level's own weapons back on their spots); 0 sends no MapReset. Read on the host only.
    bool mapReset = true;
    // true (default): when its match begins in a level the host sends the level's loose weapons (class, place, passport) and
    // every client replaces its own with them, so a weapon one player sees lying there is there for everyone (#4297); 0
    // leaves each machine the weapons its own level placed. Read on the host only.
    bool levelWeaponsSync = true;
    // true (default): in the Tavern hub of a hosted Progression session the host puts the game's next fights to a vote
    // (chat /fight <number>, 30 s) and starts the winner; 0 leaves the choice to the host's own hub UI. Read on the host only.
    bool progressionVote = true;
    // true (default): a hosted Progression fight pays the host's career money in-session (#620): a win adds the purse the
    // suppressed win screen would have paid, a loss keeps the bet lost (stock), and either way the pending reward is spent.
    // 0: money never moves. Read on the host only; it lands in the multiplayer career (progressionSave).
    bool progressionPayout = true;
    // true (default): a session's Progression plays on this machine's multiplayer career, HSMMP_Progression.sav beside the
    // game's GameProgress.sav (session/hsm_mp_career.h): a new one the first time (character creation in the Tavern), and
    // what the session does to it is kept: written in the Tavern after each fight, when the session leaves Progression and
    // when it ends. The player's own single-player save is never touched. 0: the session plays on the career in memory
    // and nothing it does is kept (the behaviour up to 0.8.0-pre27). Each machine's own setting, under [net].
    bool progressionSave = true;
    // Host only. Keep the Innkeeper's Cellar objective on an ordinary multiplayer career trip.
    // Set progression_barrel=0 under [net] to use the previous arena fallback.
    bool progressionBarrel = true;
    // true (default): a Progression co-op fight's end does to this machine's career what the stock end screens would have
    // (session/hsm_career.h, ProgressionResult 69): the game's own capture (each limb heals 10, between 25 and 100; a clean
    // win keeps the gear held and worn), on a win the whole purse and half of it as reputation, a Tourney won ranks up, and
    // the time moves one step (the host's clock). A fight then starts with the career's injuries. 0: only the host's purse
    // is paid (progressionPayout), as up to 0.8.0-pre27. Each machine's own setting, under [net].
    bool progressionFightEnd = true;
    // A Progression co-op fight won (every opponent dead, given up or downed) waits for a player to hold G, as the stock Talk
    // key after a win, at most 2 min (session/hsm_career.h CoopResultsMs). 0: back after 3 s, as up to pre27. The host's setting.
    bool progressionClaimG = true;
    // A multi-round contest (a Tourney's 7 rounds, a Duel's 3 to 6) plays its rounds in the same arena, the purse paid after
    // the last (ContestAfterFight). 0: one fight pays the whole purse, as up to pre27. The host's setting.
    bool progressionRounds = true;
    // Voice chat (gameplay/voice.h). Each player's own setting (0.7.1): voice and voiceReach are off (the default), by
    // distance (proximity: full volume within voiceNearM, silent past voiceFarM) or every living player hears every
    // living one (everyone); two players hear each other at the narrower of their settings. A fighter below voiceCutoff
    // of full consciousness (or knocked out, or dead) is cut off unless its voiceCut is false; the dead hear only the
    // dead. Also each player's own: voiceMic (off by default, push to talk on voiceKey, or an open microphone above voiceLevelDb), voiceDevice (a
    // Windows recording device by name; empty: the Windows default, recorded by Steam) and voiceVolume. The multiplayer
    // page and the in-match menu change them and write them back (SaveIniValues).
    bool voice = true;           // on, with the microphone off (public #1431; voice::StartVoiceFromIni)
    voice::Reach voiceReach = voice::Reach::Proximity;   // when voice is on
    bool voiceCut = true;        // false: keep talking when knocked out or low on consciousness
    voice::Mic voiceMic = voice::Mic::Off;
    std::string voiceDevice;
    float voiceLevelDb = -40.f;
    int voiceKey = 'V';          // a virtual-key code
    float voiceNearM = 5.f, voiceFarM = 30.f;
    float voiceCutoff = 0.3f;
    float voiceVolume = 1.f;
    ChatKey chatKey = ChatKey::Enter;
    // true: a stand-in's hands lock their grip joints and carry the weapon (the game's own firm grip); false: the grips
    // are freed and each weapon is servoed on its own (pre7 behaviour). Each machine's own setting applies to its stand-ins.
    bool standInGripLock = true;   // opens the chat (enter, t, y or u); the game's Talk is very likely T
    // true: replay a stand-in's two-handed weapon and arm targets together when both hands can follow the pose.
    // 0 restores the earlier two-handed playback. Receiver only; detailed measurements still require helpImprove.
    bool standInTwoHandPose = true;
    // true: while that playback owns a stand-in's two grip joints, both lock (the hands stay on the shaft). false keeps
    // the game's sliding, turning off-hand hold under it, as before. Receiver only.
    bool standInTwoHandLock = true;
    // true: a stand-in's weapon is seated as its owner holds it in the left hand too, the alt flag seats only a two-handed
    // grip, and a seat guessed from the toggles is checked with both hands on the shaft. 0: as in 0.8.2-beta1. Receiver only.
    bool standInHeldSeat = true;
    // true: a weapon that left a stand-in's hand into one of its slots was sheathed: it is not re-armed or let fall as a
    // dropped weapon (combat::LeftHandIntoSlot). 0: as in 0.8.2. Receiver only.
    bool standInSheatheKept = true;
    // true: a stand-in's Master Stroke Grip, R Two Handed Grip and L Offhand Searching Grip are its owner's (protocol 54; its
    // own blocked ReceiveTick never sets them): its arms pose as the owner's. 0: as in 0.8.2 (always false). Receiver only.
    bool standInAnimFlags = true;
    // true: the owner's master stroke grip re-seats a stand-in's weapon as the game does: turned 90 degrees in the hand at
    // the socket (hsm_grip.h MasterSeatFor). 0: as in 0.8.2 (the weapon stays as it was). Receiver only.
    bool standInMasterSeat = true;
    // true: a stand-in's weapon is seated as its owner holds it with a polearm's hands switched too (FighterRig::ApplyHeld).
    // 0: as in 0.8.2 (not checked while switched). Receiver only.
    bool standInSwitchedSeat = true;
    // true: a shield on a stand-in's forearm (grips 6, 7) is seated as its owner holds it, measured against the forearm
    // (FighterRig::ApplyHeld). 0: as in 0.8.2 (never re-seated). Receiver only.
    bool standInShieldSeat = true;
    // true: a stand-in's right-hand seat uses the build's attach points (hsm_grip.h SeatForBuild: grip 3 at Grip L Hand
    // Default Pos, a one-handed long weapon at Alt Pos, switched hands placed by Grip L Hand Off Hand). 0: as in 0.8.2.
    // Receiver only.
    bool standInSeatPoints = true;
    // true: with both hands on the shaft a stand-in's seat a little off its owner's (under 60 deg / 45 uu) is made again
    // once it has held for 2 s (hsm_held.h HeldTwoHandSettle). 0: as in 0.8.2. Receiver only.
    bool standInTwoHandSettle = true;
    // true: the two-hand pose (standin_two_hand_pose) carries any multipart weapon without a chain: swords, axes, maces
    // and the plain ModularWeaponBP_C, whose parts the game welds (hsm_two_hand_pose.h TwoHandWeaponAccepted). 0: only the
    // listed polearms, as in 0.8.2. Receiver only.
    bool standInTwoHandWelded = true;
    // true: while a hand holds a shield or lantern grip, the rig logs the anim instance's Blueprint variables off their
    // default with each hand-field dump (#3282; standin_rig.cpp LogAnimVars). Logging only. Per machine.
    bool standInAnimDump = true;
    // true: a stand-in's R/L Sheath Slot Concrete is held at 11 (none), the owner's value at rest, so ABP_Willie does not
    // pose its fingers for a reach to a sheath it never finishes (#3282; hsm_grip.h StandInSheathSlot). Receiver only.
    bool standInSheathNone = true;
    // true: the host starts a match even while another player runs a different mod build (testing only).
    bool allowBuildMismatch = false;
    // force_unknown_build (testing only, not in the default file): 1 starts as if this HSMMod did not know the game exe,
    // so the engine layer checks each known address and finds the ones that moved (ue/engine.cpp FindAddresses), as after
    // a game update; 2 also searches for the ones that did not move.
    int forceUnknownBuild = 0;
    // game_check_test=1 (testing only, not in the default file): the game name check (gameplay/game_check.cpp) also looks
    // for two names no Half Sword build has, so its log lines and the multiplayer page's notice can be seen.
    bool gameCheckTest = false;
    // In-game bug reports ("/bug" in the chat; net/report_client.h). Nothing is sent without the player's command.
    // true: other fighters' names float over their heads in a match (name_tags=0 turns them off).
    bool nameTags = true;
    // The multiplayer Progression career slot (public #4660, progression_slot under [net], 1..3): which of the player's
    // careers the next Progression session plays on (session/hsm_mp_career.h). 1 is HSMMP_Progression.sav, the one every
    // earlier build used. Picked on the SETTINGS page; a career already held keeps its slot until it is written back.
    int progressionSlot = 1;
    // Classes lobbies. classTags: a second name tag line with the fighter's class and stats (class_tags=0 hides it). classLook: each
    // fighter's muscles show their class's Strength (class_look=0 leaves the game's own look).
    bool classTags = true;
    bool classLook = true;
    // Tag's Tagger speed row: whoever is "it" runs and walks faster by the lobby's percent (tagger_speed=0 turns it off on this machine).
    bool taggerSpeed = true;
    // Build cards (match/hsm_build_card.h). buildCards: show other players' cards (build_cards=0 hides them; yours is still
    // published). buildName: the build named by a launcher with -hsmbuild=, shown on your card; empty: none.
    bool buildCards = true;
    bool joinSound = true;    // join_sound: the game's menu click sound when a player joins
    // Discord rich presence (net/discord_presence.h, #4162): discord_presence=0 turns it off; discord_app_id is the HSMMod
    // application's Discord id. No valid id: off.
    bool discordPresence = true;
    std::string discordAppId;
    // loadout_trial=1: a trial. LOADOUT shows in the mod's pause menu and opens the game's own inventory screen over the
    // match (match/hsm_pause_panel.h). The screen was made for the Tavern; the trial is there to see what it does in an arena.
    bool loadoutTrial = false;
    bool hideTestMaps = true; // hide_test_maps: leave maps named "test" out of the custom map list
    std::string className;    // class=: the class picked in the mods menu; empty or Fair: the game's own fighter
    bool classWolverine = true;   // class_wolverine=0: leave Half Wolverine's settings alone
    std::string classCustom[kCustomClassSlots];   // class_custom1=..: the Forge's slots (match/hsm_class.h)
    bool wolverineRefresh = true;   // wolverine_refresh=: when a class changes Half Wolverine's settings, reload UE4SS's mods in place. 0: restart instead
    std::string classCustomName[kCustomClassSlots];   // class_custom1_name=..: what the player called it; checked wherever it's read
    bool clawMirror = true;   // claw_mirror=0: don't draw Half Wolverine's claws on other players' fighters, or tell them about yours
    int buildCardKey = 'K';   // build_card_key=: brings cards back, holds them, steps through them, sends them away. One letter, or F1 to F12.
    std::string buildName;
    bool launcherClassPick = false;   // a class chosen for this launch only
    // true: armour swapped out while paint tasks still read it is destroyed later (the T5 crash); paint_defer=0 turns it off.
    bool paintDefer = true;
    // true: a mesh the game merges at run time (loose armour) keeps its vertex copy (gameplay/mesh_merge.h, #855); armor_mesh_copy=0: stock.
    bool armorMeshCopy = true;
    // The Juggernaut role's body scale (juggernaut_scale, 1.0..1.6, default 1.35), written as the passport Height the game
    // maps to it (match/hsm_roles.h HeightForScale). Every machine needs the same value: each builds its own copy.
    double juggernautScale = 1.35;
    bool reports = true;
    // true: your HSMMod log is also sent to the report relay when someone in your lobby files a report or a crash is reported
    // (the multiplayer page's HELP IMPROVE THE MOD toggle; SaveHelpImprove writes the key). Off by default.
    bool helpImprove = false;
    // help_improve_asked=1: the one-time HELP IMPROVE THE MOD question (the first MULTIPLAYER click, 0.8.0-pre7) was
    // answered, or the toggle was used. It never turns help_improve on by itself.
    bool helpImproveAsked = false;
    // ui_style=classic (the default): the mod's opaque dark look from before 0.8.0-pre43; game: the game's own parchment
    // art and typefaces (ui/skin.h); dark: that art shaded dark and almost opaque, light text. Read at start (the widgets
    // are built once); the SETTINGS page writes it (SaveUiStyle). ui_style_moved=1: a ui_style=game is the player's own
    // pick, not the pre43 to pre49 template's (style::ReadStartLook).
    style::MenuLook uiLook = style::MenuLook::Classic;
    // hud_opacity: the match HUD, the chat and the fighter card drawn at this opacity, 0.3 to 1 (the default: 1).
    double hudOpacity = 1.0;
    int hudSize = 100;   // hud_size: HUD SIZE in percent (style::kHudSizes); the match HUD, chat, notices and fighter card
    std::string reportUrl = "https://reports.dudiebug.net";
    // One request to api.github.com at startup, asking whether a newer HSMMod release exists (net/update_check.h).
    bool updateCheck = true;
    // role=server only (see session/hsm_autoflow.h): a public Steam lobby.
    std::string serverFormat = "ffa";          // ffa | duel | lms | teams | teams3 | teams4 | survival | zombies
    int serverTeams = 2;                       // server_teams: the teams of server_format=teams, 2..4 (teams3 / teams4 say it in the word)
    std::string serverMaps = "all";            // comma list of map display names, or all
    int serverScoreLimit = 0;                  // 0: the format's default
    int serverTimeLimitS = 0;                  // 0: none
    int serverDamagePct = -1;                  // player damage for everyone, percent of the rate; -1: the stock rate
    int serverCountdownS = 30;                 // lobby countdown once serverMinPlayers have joined
    int serverMinPlayers = 2;
    // Moderation (session/hsm_moderation.h): on role=server, Steam IDs that may /kick, /ban and /unban from the chat (the
    // console, HSMMod.cmd, always may). serverVoteKick (votekick= or server_votekick=): whether players can vote a
    // player out; since 0.7.0-pre6 in every hosted session, from the chat or the in-match menu.
    std::string serverAdmins;
    bool serverVoteKick = true;
    // [mod] section (ue4ss_load.h): HSMMod's dwmapi.dll chain-loads UE4SS. ue4ss=0 skips it; ue4ss_order=before loads it
    // before HSMMod's ProcessEvent hook is installed, after (default) once the hook is in.
    bool ue4ss = true;
    bool ue4ssBefore = false;
    // hook_relay=legacy: MinHook's stock `jmp [rip]` relay behind each hook, not `mov rax,detour; jmp rax` (shared/session/hsm_relay.h).
    bool hookRelayLegacy = false;
    bool ue4ssConsole = false;   // ue4ss_console=1: leave UE4SS's console mods as mods.txt has them; 0 (default): turn them off at every start
    // ue4ss_wait=1 (default): with order=after, UE4SS loads once the game has made its first ProcessEvent call (at most 60 s;
    // shared/session/hsm_ue4ss_wait.h, public #4221); 0: at once, as soon as HSMMod's hook is in.
    bool ue4ssWait = true;
    // ue4ss_wait=call: the old wait, for the first ProcessEvent call from any thread. By default the wait is for the first
    // actor tick on the game thread: the first call often comes from an asset-loading thread 13-31 s earlier (audit P0-4).
    bool ue4ssWaitAnyCall = false;
    // ---- competitive netcode (protocol rev 42; docs/PLAN_COMPETITIVE_NETCODE.md). On by default: competitive=0 goes back to the old behaviour. ----
    // competitive=1: the competitive preset. Every netcode key below takes its competitive default (playout 0.85 / 4 ms,
    // deflect 1, late_send 1, combat_copies 1, min_fps 60) unless the key itself is in the file.
    bool competitive = true;
    // late_send=1: an owned fighter's pose is read and sent right after the physics step (from the first widget tick of the
    // frame) instead of at the next frame's start, about a frame sooner; a frame with no widget tick sends at the next.
    bool lateSend = false;
    // combat_copies=1: every blow (HitClaim) and blade knock also goes once unreliably, beside the reliable copy: a lost
    // packet then costs nothing instead of a resend round trip. Duplicates are dropped by claim id. Sender's setting.
    bool combatCopies = false;
    // coalesce_sends=1 ([net], default on): the unreliable streams (Pose, Vitals, BodyState, GrabState refreshes, inputs) a tick makes
    // leave together at the end of that tick, one datagram per peer instead of one each (net/steam_transport.h). Nothing waits past
    // its own tick. 0: every one goes at once, as before.
    bool coalesceSends = true;
    // batch_sends=1 ([net], default on, with coalesce_sends): a tick's Pose, Vitals and BodyState for one peer go as rev 57 Batch
    // messages (several in one datagram, protocol/hsm_send_policy.h PackBatches) instead of one Steam message each. 0: phase A only.
    bool batchSends = true;
    // pose_delta=1 ([net], default on; rev 58): each Pose to a player is coded against the frame that player last acknowledged
    // (protocol/hsm_pose_link.h), about a quarter smaller. 0: this machine sends key frames only (it still acknowledges and
    // reads deltas from the others).
    bool poseDelta = true;
    // input_timeline=1: send this machine's input timeline (rev 42 InputBatch: the newest 8 input frames, ~600 bytes, every
    // input frame to the host and every mesh peer, relayed by the host). Receivers only measure it (the netstats line's input
    // margin and predicted share; docs/PLAN_COMPETITIVE_NETCODE.md Phase 4 is not done), and it is ~55% of a player's stream
    // bytes (docs/PLAN_NETCODE_OPT.md), so it is off unless a test needs those numbers. Sender's setting.
    bool inputTimeline = false;
    // min_fps (0 off, else 20..240): warn in the chat when this machine's frame rate stays under it (its pose stream thins).
    int minFps = 0;
    // direct_p2p=1: share this machine's addresses with lobby members (Steam ICE), so players who are not Steam friends
    // can get a direct path instead of the relay when it is faster. Per machine (both ends need it for a direct path).
    bool directP2P = true;
    // lobby_rejoin=1 (public #4296): Steam dropped this machine from its lobby with a lost connection; once Steam is back,
    // leave and join that lobby again. 0: as before (the player leaves and joins by hand).
    bool lobbyRejoin = true;
    // The stand-ins' playout buffer: the share of late poses it waits for (playout_quantile, 0.5-0.99; lower = the
    // opponent shown less in the past, more frames extrapolated) and the margin on top (playout_margin_ms, 0-50). Per machine.
    double playoutQuantile = 0.95;
    double playoutMarginMs = 6.0;
    // standin_lead_ms (0-120): sample the stand-ins this far toward the present (extrapolated, capped). Per machine.
    double standinLeadMs = 0.0;
    // playout_rate_slew (default on): the stand-ins' playback clock follows its target at +-2% of real time instead of jumping or
    // stalling (a miss past 250 ms still resyncs at once). 0: as before. Per machine.
    bool playoutRateSlew = true;
    // input_delay: removed in 0.9.1-beta2 (always off; the key is ignored). Was 0 | auto | 1..4 frames: owner sync, every player's own buttons and movement waited this long
    // (never the look axes), so their inputs reach the other machines before they execute (sync/hsm_inputline.h).
    // Fixed for the match and the same for everyone: the host's value rules (lobby key hsm_delay). Read on the host.
    MatchDelaySetting inputDelay;
    // claim_check = off | log (default) | on: the victim checks each blow against where its fighter really was when the
    // attacker's screen showed it (combat/hsm_claimcheck.h): log counts and logs, on also drops a far one. Victim's.
    combat::ClaimCheckMode claimCheck = combat::ClaimCheckMode::Log;
    // blow_speed_cap = cm/s (default 3500, 0 = off): a blow whose hit velocity on a stand-in is faster than this is sent
    // at this speed (combat::kMaxBlowSpeed, #3845). Sender's setting.
    double blowSpeedCap = combat::kMaxBlowSpeed;
    // deflect=1: a blade clash on my screen is sent to the other weapon's owner, who gives its real weapon the knock
    // (sync/hsm_remote.h Deflect). Sender's setting; the receiver applies what comes.
    bool deflect = false;
    // [mod] record=1: the recorder (gameplay/recorder.h) writes each fight level to HSMRec-<date>-<time>.hsmrec. Dev only.
    bool record = false;
    // [mod] crypts_max_tier: the highest tier the Crypts reach during this machine's gather runs (Enum_Ranks 0 Beggar .. 8 Lord;
    // match/hsm_crypts.h), over the lobby's Dungeon tier row (#3350). -1 (not set): the row's; 8 leaves the game's own tiers.
    int cryptsMaxTier = -1;
    // [mod] crypts_probe=1: logs how the Crypts are built (gameplay/crypts_probe.h), for the shared Crypts map. Dev only.
    bool cryptsProbe = false;
    // [mod] crypts_coop=1 (the default): offers Grave Robbers and the Crypts run's Together choice in the lobby (hsm::g_cryptsCoopOffered, match/hsm_match.h).
    // START opens them (the shared run: the host's dungeon rooms, enemies, loot and doors on every machine, and the run's end);
    // =0: neither shows and START refuses them.
    bool cryptsCoop = true;
    // [mod] crypts_host_spawns=1 (the default): in the shared Crypts the host fills a room with enemies when any player first walks
    // into it, choosing spawner points away from every player (gameplay/crypts_coop.h, session/hsm_crypt_spawn.h). =0: the 0.8.0 way,
    // the room's own event (it skips every point near or in sight of the host, so a room a client opens often stays empty).
    bool cryptsHostSpawns = true;
    // [mod] armor_on_spawn=1 (the default): when another player puts on armour and this machine has no loose piece of that class
    // near them (the Crypts loot sync already removed it here, #4237), a piece of the class is spawned and put on their stand-in
    // (combat::PlanArmorOn). =0: the old way, the stand-in gets nothing ("fx: no loose ... (armor_on_spawn=0)").
    bool armorOnSpawn = true;
    // [mod] crypts_locked_gates=1 (the default): in the shared Crypts the host sends a gate the game locks after it was first seen
    // open (a Shortcut or Treasury room's entrance gate), and a client keeps that gate locked with its key plaque instead of
    // taking it out of play (gameplay/crypts_loot.h, session/hsm_crypt_loot.h DoorBook::Lock). =0: such a gate is an open archway
    // on a client, as in 0.8.3.
    bool cryptsLockedGates = true;
    // [mod] crypts_spawns_like_game=1 (the default): with crypts_host_spawns, a room's points are those in its boxes and every
    // point in its front half (the game's own set), each room rolls its points' Spawn Chance (a point ahead is rolled again by the
    // next room, as in the game), and a boss arena whose boss is due gets one point for the boss even when no roll passed
    // (session/hsm_crypt_spawn.h PlanBossRoom). =0: the 0.8.3 way (box points only, one roll per point for the whole run).
    bool cryptsSpawnsLikeGame = true;
    // [mod] weapon_pick_guard=1 (the default): a stand-in's hand takes a loose weapon for the owner's pose only when it is
    // unambiguous (sync::PickGuarded: no two copies of the class about as near, and a copy beyond 150 uu only when it is the
    // only one within 600 uu); the refusals are logged. =0: the old picks (nearest within 150 uu, then nearest within 600 uu).
    bool weaponPickGuard = true;
    // [mod] weapon_refused_spawn=1 (the default, with the guard): a refusal of "no copy near the owner's weapon, several far" that
    // holds 4 s gives the stand-in's hand a weapon of its own (sync::SpawnAfterRefusal). =0: the hand waits as in 0.9.0.
    bool weaponRefusedSpawn = true;
    // [mod] weapon_prop_id=1 (the default): the pose carries the held weapon's object id (protocol 52) and the other machine's stand-in
    // takes that very weapon when it has it free; otherwise (no id, no such actor here, held, another class) the class pick above decides.
    // =0: no id is sent and none is used.
    bool weaponPropId = true;
    // [mod] crypts_layout_names=auto|short|long|engine: the form of the instance name each shared Crypts map level loads under
    // (gameplay/crypts_layout.h SetNameForm). Dev only; auto (the default) finds it on each build's first level.
    std::string cryptsLayoutNames = "auto";
    // [mod] pack=<name>: the modpack in Paks/~mods/<name>/ (HSMPack.ini) a host announces in its lobby; off: none; empty: the only
    // valid one installed (gameplay/mod_pack.h, docs/MODPACK.md).
    std::string modPack;
    // [mod] mod rules (gameplay/mod_rules.h, session/hsm_mod_rules.h). modRules=0 (mod_rules=0): no mod report, no lobby
    // rule, no host check, no HSMMod build gate. modChallenge=0: the host sends no code challenges. The host's rule:
    // mod_rule= vanilla (default) | maps | bundle | custom | anything, mod_classes= off (default) | on | unrestricted (the Classes
    // row, with any mod_rule; the older words mod_rule=classes and =unrestricted still mean Anything with that row),
    // block_hse=1 (default; HS Enhancer refused) | 0, mod_official=1 (default: official builds only) | 0, mod_allow= the
    // Custom list ("A, B*1a2b3c4d, +Required"; empty: what the host runs).
    bool modRules = true;
    bool modChallenge = true;
    std::string modRule = "vanilla";
    std::string modClasses = "off";
    bool blockHse = true;     // in lobbies you host, HS Enhancer is refused. Guests go by the host
    bool hseShareKeys = true; // [mod] hse_share_keys (#1290): HS Enhancer gets no input while an HSMMod text box is open; an open HS Enhancer menu holds HSMMod's keys
    bool modOfficialOnly = true;
    std::string modAllow;
};

Config LoadConfig();          // writes a commented default file if none exists
// Re-reads only the lobby mod rule keys ([mod] mod_rule, mod_classes, block_hse, mod_official, mod_allow) into c: the host may edit
// them while the game runs (gameplay/mod_rules.cpp).
void ReadModRuleKeys(Config& c);
const char* RoleName(Role r);
bool SaveHelpImprove(bool on);   // writes help_improve= (and help_improve_asked=1) under [net] in HSMMod.ini, the rest untouched; false: could not
const char* UiStyleName(style::MenuLook look);   // dark, game or classic: the ui_style value
void SetHudSize(int pct, const char* from);   // HUD SIZE: used at once (style::UseHudSize), written as hud_size=, logged
bool SaveUiStyle(style::MenuLook look);  // writes ui_style= and ui_style_moved=1 under [net] in HSMMod.ini (used from the next start); false: could not
// Writes these keys under [section] (default [net]) in HSMMod.ini in one replace, the rest of the file untouched; false: could not.
bool SaveIniValues(const std::vector<std::pair<std::string, std::string>>& keys, const char* section = "net");
}  // namespace hsm
