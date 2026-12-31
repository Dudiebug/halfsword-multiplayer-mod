// Half Sword game adapter: the only place that knows Half Sword class, function, property and bone
// names. Translates between protocol types (hsm_protocol.h) and the running game. Game thread only.
#pragma once
#include "match/hsm_class.h"
#include "match/hsm_input_mode.h"
#include "hsm_drivelean.h"
#include "hsm_protocol.h"
#include "match/hsm_scenarios.h"
#include "match/hsm_team_kit.h"
#include "session/hsm_career.h"
#include "session/hsm_fighter_park.h"
#include "ue/engine.h"
#include <array>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace hsm { struct VitalsMsg; }

namespace hsm::game {

// What one TintKit pass set: material parameters per slot kind (cloth includes the tabard, grip is a weapon's handle),
// and the weapon mesh parts it left alone as blades.
struct KitTally {
    int plate = 0, cloth = 0, shield = 0, grip = 0, skippedBlade = 0;
    int total() const { return plate + cloth + shield + grip; }
};

struct InputBinding { bool isAxis = false; size_t index = 0; bool pressed = false; };

class Adapter {
public:
    bool Resolve(ue::UObject* worldContext);       // per tick; cheap after the first success
    ue::UObject* World() const { return world_; }

    // Players
    ue::UObject* PlayerWillie(int localIndex);     // GameplayStatics.GetPlayerCharacter
    bool ControlRotation(int localIndex, float& yaw, float& pitch);   // the local player's camera/aim rotation
    bool SetControlRotation(int localIndex, float yaw, float pitch);  // turns the local player's camera (host physics lock-on, sync/hsm_lockon.h)

    // Loadouts: the local player's passport (Free Mode or Progression fighter) carried in an SG_GameProgress_C
    // SaveGame serialized to memory, so the engine deep-copies its TMaps/TArrays and reloads classes by path.
    bool ExportPassport(std::vector<uint8_t>& out);
    ue::UObject* LoadPassportSave(const std::vector<uint8_t>& blob);  // nullptr when the bytes are not our SaveGame
    bool SaveToMemory(ue::UObject* saveGame, std::vector<uint8_t>& out);

    // Fighters spawned by the mod (deferred spawn, like BP_SpawnerPoint_Willies).
    struct SpawnOptions {
        const std::vector<uint8_t>* blob = nullptr;   // nullptr = default loadout (GI "Free Mode Player Character 2")
        ue::FVector at; double yawDeg = 0;
        int teamInt = 1;                              // stock: 1 = player side
        bool brain = true;                            // true: plain AIController (host-driven input); false: puppet, no controller
        const void* passport = nullptr;               // raw Str_Passport_Character1 used instead of blob (bots)
        bool stockBrain = false;                      // keep Willie's own NPC brain (bots on the host)
        bool bot = false;                             // a generated bot (SpawnBot): keeps the generator's build, clamped to 0..1, never forced
        double weight = -1.0, height = -1.0;          // a role's build (match/hsm_roles.h; Riot, Juggernaut): the passport Weight / Height this fighter spawns with, 0..1; negative: none (SetBuild's rules)
        const char* fighterClass = nullptr;           // nullptr = the stock Willie_BP_C; else the actor class to spawn as (match/hsm_fighter_class.h: the Zombies format's bots)
        bool careerBody = false;                      // keep the body the passport carries (a career's injuries, session/hsm_career.h CareerBodyAtSpawn); off: the fighter starts whole
        bool bare = false;                            // no equipment at all on this body (a role's: Hide and Seek's hiders), as SetBare does for every body
        bool noArmour = false;                        // no armour on this body, its weapons kept (a role's: the Giants, match/hsm_roles.h)
    };
    ue::UObject* SpawnFighter(const SpawnOptions& o);
    void KeepRemoteFighter(ue::UObject* willie, float yawDeg, float pitchDeg);   // per tick on the host
    // drive_lean (hsm_drivelean.h): the controller is read from the pawn, the rotation is set only when it changed, the
    // game instance is found once. false: as 0.8.0-pre17.
    void SetLean(bool on) { lean_ = on; }
    // Hand-off: a stand-in spawned without a controller gets the plain AIController a host-played fighter has
    // (SpawnFighter's brain), so KeepRemoteFighter can aim it. True when it has one.
    bool EnsureBrain(ue::UObject* willie);
    void RestoreGameInput();                               // game-only input, no cursor (as the stock death screens do)
    // The game's weapon wheel (UI_WeaponSelection_C, match/hsm_input_mode.h kWeaponWheelClass) is on screen. It holds UI-only input
    // until its own Close Widget, so a restore of game input under it leaves it up for good (#3681, #4167). Cheap: one class
    // search, at most ten times a second.
    bool GameScreenOpen();
    // Closes each such screen with its own Close Widget (time dilation, input mode, cursor and RemoveFromParent, as the game's
    // R and click handlers do), to be called before the mod sets an input mode of its own. Returns how many it closed; each is
    // logged with `reason`.
    int CloseGameScreens(const char* reason);
    // The stock pause menu (a UserWidget whose class name contains "UI_Pause") is on screen. Cheap to call every frame: the
    // widgets are only searched for a moment after Esc or a pause, and then at most four times a second.
    // The mod's own panel counts too (SetModPanelOpen), so the input-mode logic that gives the stock menu its cursor gives
    // the panel the same.
    bool PauseMenuOpen();
    // The stock menu or one of its settings screens only (the search PauseMenuOpen is built on).
    bool StockPauseOpen();
    // The pause menu widget StockPauseOpen found (nullptr: none on screen, or it is a settings screen).
    ue::UObject* PauseMenu();
    // The mod's pause panel (ui/pause_panel.h) is up. Counted by PauseMenuOpen.
    void SetModPanelOpen(bool on) { modPanelOpen_ = on; }
    bool ModPanelOpen() const { return modPanelOpen_; }
    // One of the game's settings screens (the ones the panel's SETTINGS opens) is on screen. Its Back and its Esc make a new
    // "Go Back To" widget (the pause class), which SuppressStockScreens can swallow.
    bool SettingsScreenOpen();
    // Opens one of the game's own screens the way its Blueprints do (decomp UI/UI_Pause_Eng.cpp LatentResume_Lf): the class
    // loaded by path, made with WidgetBlueprintLibrary.Create, its "Go Back To" class set when goBackToPath is given, added
    // to the viewport at z 99. Returns the widget; nullptr when a class would not load or the call failed (nothing opened).
    ue::UObject* OpenStockScreen(const std::string& objectPath, const std::string& goBackToPath = {});
    // loadout_trial: a screen OpenStockScreen made. ScreenUp: still a live widget in the viewport. CloseScreen takes it
    // off the screen if it is still there. PossessLocal: player 0's controller possesses `pawn` (the game's inventory
    // screen possesses the Tavern's camera, and with none in an arena that takes the controller off the fighter).
    bool ScreenUp(ue::UObject* w, int32_t index);
    void CloseScreen(ue::UObject* w, int32_t index);
    bool PossessLocal(ue::UObject* pawn);
    // loadout_trial: the inventory screen's own exit makes the Tavern's hub menu (UI_Hub_Tavern_C). While on, that menu's
    // Construct is skipped and it is removed the next tick, as the game's pause screen is in a session match.
    void SwallowTavernHub(bool on);
    uint32_t TakeHubSwallowed() { const uint32_t n = hubSwallowed_; hubSwallowed_ = 0; return n; }
    // The game's pause screen class path, the "Go Back To" of the screens the panel opens.
    static constexpr const char* kStockPauseClassPath = "/Game/UI/UI_Pause_Eng.UI_Pause_Eng_C";
    // Closes the pause menu the way its Continue button does (that button's click handler, found by name on the widget's
    // class); when none is found or the menu stays up, removes it, unpauses and gives the game its input back. True when
    // the menu is gone.
    bool ContinueFromPauseMenu();
    // Game-and-UI input with the mouse cursor shown, so the pause menu can be clicked (the game's own menus do the same).
    void ShowPauseCursor();
    // GameplayStatics.PlaySound2D of a sound asset the game has loaded (by object name), as a UI sound. False: not loaded.
    bool PlayUiSound(const char* name);
    // The player controller's cursor is hidden (something set game-only input under the open pause menu).
    bool PauseCursorLost();
    // What player 0's controller takes after a respawn (#3490): its move and look input ignored, its cursor shown, the
    // chat's capture on. read is false with no controller.
    struct InputState { bool read = false, moveIgnored = false, lookIgnored = false, cursor = false, captured = false; };
    InputState ReadInputState();
    // Player 0's controller takes move and look input again (AController::ResetIgnoreInputFlags, as RespawnLocalPlayer).
    void ResetIgnoreInput();
    // A menu level loaded after the mod took the cursor: game-and-UI input, cursor shown, as ShowPauseCursor. Leaving a
    // session skips the stock flow that gives the menus their input (#19, #23). Does nothing when the mod never touched it.
    bool MenuInputBack();
    // The chat's keyboard: on, UI-only input with the pressed keys flushed (the game's own UI_DeathDoor on open), so the
    // viewport ignores keys while the player types; off, RestoreGameInput.
    void CaptureInput(bool on);
    // The Tavern's chat (#4858): keyboard focus off any button of the game's screen and onto the viewport, so Enter and Space
    // typed into the chat do not click what the screen had focused (WidgetBlueprintLibrary.SetFocusToGameViewport).
    void FocusGameViewport();
    // The mod has set a game-only or UI-only input mode this run (RestoreGameInput, CaptureInput): the next menu level
    // needs its cursor and clicks given back (MenuInputBack).
    // First hit straight down from just above `at`, looking through `ignore`; `hitName` gets the hit actor's name.
    bool FloorZ(const ue::FVector& at, const std::vector<ue::UObject*>& ignore, double& z, std::string* hitName = nullptr);
    // Nothing between `from` and `to` (a fence, a wall), looking through `ignore`; `hitName` gets what is in the way.
    bool LineClear(const ue::FVector& from, const ue::FVector& to, const std::vector<ue::UObject*>& ignore, std::string* hitName = nullptr);
    // One visibility trace: true on a hit, with its impact point and the hit actor's name when asked for.
    bool TraceLine(const ue::FVector& start, const ue::FVector& end, const std::vector<ue::UObject*>& ignore, ue::FVector* impact,
                   std::string* hitName);
    // Where the player's camera is (the game's, or our follow camera while spectating); false when there is none.
    bool CameraLocation(ue::FVector& out);
    // Hide and Seek: the local player's view goes black (the camera manager's manual fade; the HUD stays) or clear again.
    bool SetBlind(bool on);
    // The actors a fighter carries or wears: weapons (held and sheathed), quiver, feet and fists, attached armour.
    std::vector<ue::UObject*> CarriedActors(ue::UObject* willie);
    // Where a bone (socket) of the fighter's Mesh is in the world; false without a Mesh or a finite position.
    bool BoneLocation(ue::UObject* willie, const char* bone, ue::FVector& out);
    // A navmesh point within `tolerance` of `aim` that the navmesh connects to `from`; false: none found.
    bool ReachablePointNear(const ue::FVector& from, const ue::FVector& aim, double tolerance, ue::FVector& out);
    void DestroyActor(ue::UObject* actor);
    // The fighter's vertex-paint queue now (session/hsm_fighter_park.h): only Idle and Absent are safe to change its meshes under.
    hsm::PaintQueueState PaintTasksQueued(ue::UObject* willie);
    // Destroys a fighter (when it is still the object spawned at index) with what it carries: its weapons ("Weapon R",
    // "Weapon L") and quiver are actors of their own and its armour pieces are attached actors, none of which the
    // engine or Willie_BP removes with it. Attached fighters are never destroyed.
    void DestroyFighter(ue::UObject* willie, int32_t index);
    // 0.8.0-pre7: a fighter destroyed while the vertex-paint plugin still had a task queued on its mesh (a splash of blood
    // just applied) left that task's worker reading a freed mesh (#72, a crash at a kill on the host). DestroyFighter
    // parks such a fighter out of sight (hidden, no collision) and this destroys it once the plugin is idle, or after
    // kParkMaxMs after a confirmed idle read, or a hidden quarantine after kPaintParkMaxMs while paint tasks are queued or
    // cannot be read (crash family E1). Called once a frame.
    void TickDeferredDestroys();
    // The game turns a Willie's hair simulation off before it destroys the groom (Willie_BP.cpp:16487-16488); destroying a
    // live, simulating one left Niagara's hair-strands data interface reading freed buffers on a worker thread (public
    // #28, #39, #44). Turns it off, and with `destroy` also destroys the component. Logged once per fighter. False when
    // the fighter has no live groom.
    bool StopHair(ue::UObject* willie, bool destroy);
    // hair_settle=1 (crash family 2): DestroyFighter turns the hair simulation off and destroys the groom and the fighter
    // kHairSettleTicks frames later (shared/session/hsm_fighter_park.h), out of sight until then. 0: in the same call.
    void SetHairSettle(bool on) { hairSettle_ = on; }
    // hair_hide_first=1 (with hair_settle): the fighter is hidden first and its hair simulation goes off kHairHideTicks frames
    // later (the render thread's Niagara hair read crashed 0-34 ms after the simulation went off). 0: off in the same call.
    void SetHairHideFirst(bool on) { hairHideFirst_ = on; }
    // hair_pause_first=1 (with hair_hide_first): the groom's Niagara simulations are paused at the hide and the hair
    // simulation goes off kHairPauseTicks frames later. Hiding alone does not stop them: the 0.9.1-0.9.3-beta1 hair crashes
    // still came 3-103 ms after the delayed simulation-off call. 0: as 0.9.1.
    void SetHairPauseFirst(bool on) { hairPauseFirst_ = on; }
    bool StillValid(ue::UObject* o, int32_t index) const;  // index from ue::ObjectIndex at spawn time
    // Owner sync: StillValid and AllWillies also treat an object the game is destroying (BeingDestroyed) or has destroyed
    // (IsGarbage) as gone, instead of until garbage collection frees its slot. Off in host sync, which keeps its old behaviour.
    void SetDestroyAware(bool on) { destroyAware_ = on; }
    // Owner sync: IsWeapon (and so FighterOf) also counts every Blueprint derived from ModularWeaponBP_C: the forged and
    // premade weapons, shields, fists and feet. Host sync keeps the old test, ModularWeaponBP_C exactly (the level's and
    // the procedural weapons only).
    void SetSubclassWeapons(bool on) { subclassWeapons_ = on; }
    // An actor the game is destroying (AActor::IsActorBeingDestroyed) or a component (UActorComponent::IsBeingDestroyed);
    // false for any other object. Each is asked its own class's function: the actor's reads garbage on a component.
    static bool BeingDestroyed(ue::UObject* o);
    // A modular weapon's holders. Since build 26641406 the weapon lists them in "Parent Actors" (a TArray): every fighter
    // whose hand or sheath has it; a drop removes the fighter. WeaponHolder is the holder added last (the one the single
    // "Parent Actor" of build 26615445 named: each pick-up overwrote it), null when none; WeaponHeldBy asks for one fighter.
    static ue::UObject* WeaponHolder(ue::UObject* weapon);
    static bool WeaponHeldBy(ue::UObject* weapon, ue::UObject* who);
    // BP_SpawnerPoint_Willies actors in the loaded level that the level kept: BP_LevelManager::Spawn_Combatants destroys
    // every spawner not made for the current game, combat and play modes or the number of combatants (the Pit's bridge
    // and outer ring in Free Mode), and a destroyed one reads (0,0,0), the middle of the Pit.
    std::vector<ue::FVector> SpawnCandidates(std::vector<int>* rows = nullptr);   // rows: each point's shared Crypts row (-1: none)
    // Pit Bridge Duels: the world bounds (centre, half extents) of every BP_Structure_Board_Destructible_1X6M_C in the level, the
    // Pit's bridge (shared/match/hsm_pitbridge.h works the ends out). Empty when the level has none.
    struct ActorBox { ue::FVector origin, extent; };
    std::vector<ActorBox> BridgeBoards();
    // role=server spawn anchor fallbacks, tried in this order after the spawners (shared/session/hsm_spawn_anchor.h): the
    // level's PlayerStart actors; a navmesh point (the origin or a NavMeshBoundsVolume projected onto the navmesh); the floor
    // a downward trace finds under the static meshes nearest the origin. The last two return false when there is none.
    std::vector<ue::FVector> PlayerStarts();
    bool NavigablePoint(ue::FVector& out);
    bool StaticMeshFloor(const std::vector<ue::UObject*>& ignore, ue::FVector& out);
    ue::FVector ActorLocation(ue::UObject* actor);
    double ActorYaw(ue::UObject* actor);
    double WorldSeconds();                                 // game seconds since this world began play, -1 unreadable
    void Teleport(ue::UObject* actor, const ue::FVector& to);
    // Rev 42 (the twin's correction): moves an actor's root by delta without a teleport, so the bodies tied to it follow.
    void NudgeActor(ue::UObject* actor, const ue::FVector& delta);
    ue::UObject* ControllerOf(ue::UObject* pawn);

    // Match support (Phase 3)
    bool IsWillie(ue::UObject* o);
    const ue::UClass* KnownWillieClass() const { return willieClass_; }   // until then IsWillie answers false for everything
    bool FreeModeActive();
    void PrepareFreeModeFight(int foes = -1);
    // Game Mode 2 (the Tavern errands: Alley drunk escort, Cellar barrel) cannot finish in a session (audit item 40):
    // set it to 1, a normal fight. True if it was 2.
    bool EndErrandMode();
    void ClearFreeMode();                       // the stock Progression: Free Mode off
    // Crypts (#3199, match/hsm_crypts.h): a fresh Crypts run, the game instance set as the game's own START OVER sets it
    // (UI_Abyss_StartOver_Sure): the blank passport (an unarmed peasant in "Abyss Character Player 1 FM") at the entrance, no rooms
    // cleared, Game Mode 5, Play Mode 2, Free Mode on. The caller opens the level; the save guard keeps the player's own
    // save (and their own Crypts run) out of it. False when a field it needs is missing.
    bool StartFreshCrypts();
    // The run's player, after StartFreshCrypts: a passport blob (ExportPassport's format, e.g. game::RandomPassportBlob) put
    // into the game instance's "Abyss Character Player 1 FM", which the Crypts director spawns the player from (Play Mode 2).
    // The game instance only: nothing is saved. False (logged) when it cannot be read or the fields do not match.
    bool SetCryptsCharacter(const std::vector<uint8_t>& blob);
    // The kit a fresh Crypts run starts with (the blank passport), serialized like ExportPassport: a player who brought no
    // kit out of the Crypts fights in it.
    bool BlankCryptsKit(std::vector<uint8_t>& out);
    // UI_FadeToSurface constructions since the last call: the screen the Crypts show when an exit is reached.
    uint32_t TakeSurfaceFades() { const uint32_t n = surfaceFades_; surfaceFades_ = 0; return n; }
    // UI_DED constructions since the last call: the death screen (in the Crypts its button opens the main menu).
    uint32_t TakeDeathScreens() { const uint32_t n = deathScreens_; deathScreens_ = 0; return n; }
    // The Crypts held at a tier (match/hsm_crypts.h CappedCryptsTier) during a gather: the dungeon director's "Current Abyss
    // Tier" (the tier it generates every enemy at and picks the next rooms by) and the game instance's copy each call, and
    // with `rooms` each of the director's "Active Levels" "Room Tier" (a room starts at its parent's tier plus its door's
    // modifier, and the director takes the tier of each room the player walks into).
    struct CryptsTierHold { bool director = false; int lowered = -1, rooms = 0; };   // lowered: the highest tier brought down, -1 none
    CryptsTierHold HoldCryptsTier(uint8_t cap, bool rooms);
    // The Crypts key marker (match/hsm_crypts_marker.h): where the Willie holds a Crypts key (IsCryptsKeyClass), as
    // "Weapon R: BP_Weapon_ToolKey_C", or "MyKey: <class>" when the Willie has an object field MyKey that is set; empty
    // when it holds none. A field this build lacks reads as none. handR/handL (optional): the class of what each hand holds.
    std::string HeldCryptsKey(ue::UObject* willie, std::string* handR = nullptr, std::string* handL = nullptr);
    // The Crypts' gate doors live now (BP_Door_Gate_A_001_C): a full object scan, so call it seldom.
    void CryptsDoors(std::vector<ue::UObject*>& out);
    // Combat scenarios (match/hsm_scenarios.h): the world settings on the game instance, set before a travel (they reach the
    // clients with its settings). The host's own values are kept the first time and put back by RestoreScenario.
    // False when none of the fields it needed could be set.
    bool ApplyScenario(const hsm::ScenarioWorld& w);
    void RestoreScenario();
    // The Time of day row: GI "Current FreeMode Time" (an Enum_DayTime, 0..3) for the next level, "FreeMode Time Random" off. The
    // host's own values are kept and come back with RestoreScenario. False when the game instance has no such field.
    bool ApplyDayTime(int dayTime);
    // An older host's Fenced-ring lose condition back on the game instance (hsm::kLoseConditionFence), after the level
    // manager's level-load reset wiped it and before the level script checks it to keep the BP_Fence_Bags (#706).
    // True when the field was set.
    bool KeepFenceLoseCondition();
    // The Fenced ring's BP_Fence_Bags, as the map's own script builds it at Play Mode 0 (match/hsm_scenarios.h
    // FencePlacementFor): spawned with its Radius set before it finishes (its construction lays the bags out). nullptr:
    // the class is not loaded (not a fence map) or the spawn failed.
    ue::UObject* SpawnFenceBags(const ue::FVector& at, double radius);
    bool FenceBagsExist();
    ue::UClass* LoadClassBlocking(const std::string& objectPath);
    // The fighter's pose ticks and its bones refresh even off this machine's screen (as stand-ins do, standin_rig.cpp): the host's
    // adopted Crypts enemies fight clients the host cannot see. False when its mesh or the field cannot be read.
    bool AlwaysTickPose(ue::UObject* willie);
    bool IsZombieBody(ue::UObject* willie);   // of the zombie Willie class (match/hsm_fighter_class.h)
    // The spike: logs the game's combat-event objects (BP_CombatEvent_*_C) with their Scenario Name, Available Combat Modes
    // and Available Lose Conditions, one line each ("scenario: map <name>: combat event ..."). Returns how many lines.
    int LogCombatEvents(const std::string& map);
    // Progression: the names of the next fights the hub offers (the career's "Available Combat Events"), in list order;
    // empty when the list cannot be found. `freshVisit` (the host's first read of a hub visit) logs one line per holder
    // of the list saying why it reads as it does, and when it is empty refills it once through the level's own game
    // manager (BP_GameManager_C's Generate Combat Events, #621) before reading it again. StartOfferedFight(i) starts the
    // i-th through the hub UI's own function; false (and `how` says why) when that cannot be found or called.
    std::vector<std::string> OfferedFights(bool freshVisit = false);
    bool StartOfferedFight(size_t index, std::string& how);
    int FreeModeFoes();                                    // GI "Free Mode Foes Amount", -1 if unreadable
    void SetFreeModeFoes(int foes);
    // 0.8.0-pre20 (#294 #295 #301): every player fighter spawned from now on (own body, stand-ins) gets exactly `forced` as
    // its passport Weight when `on` (hsm::BuildWeight), the lobby tier's build. Off, and for bots: their own, clamped to 0..1.
    // The Weight drives the body's mass and the grip's hold limit, so players must not differ in it. `tier` is for the log.
    void SetBuild(double forced, bool on, int tier) { buildWeight_ = forced; buildOn_ = on; buildTier_ = tier; }
    bool BuildOn() const { return buildOn_; }
    double ForcedBuild() const { return buildWeight_; }
    // 0.8.0-pre21: the forced build on a fighter already in the world (the player's own, which the game spawned from its
    // save): passport Weight, Muscle Rate and every body's mass scale, rescaled so armour and weapon weights stay.
    void ApplyBuildLive(ue::UObject* willie);
    // A class's stats on this machine's own fighter. Called often: each value keeps the game's own as its base (match/hsm_class.h).
    struct ClassPiece { ue::UObject* what = nullptr; int32_t index = -1; ClassStatTrack power; };   // a held weapon
    struct ClassTracks {
        ue::UObject* who = nullptr;
        ClassStatTrack run, walk, strength, gripR, gripL, hands, bones;
        double staminaLast = -1.0, weightSet = -1.0, rateWritten = -1.0;
        std::array<double, 10> recoverLast = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};   // Health, the seven parts, neck, back: each as last left (Recovery)
        bool holding = false;   // Grappler: this fighter's hand is on another fighter
        // Under host physics both fighters are simulated here, so a Grappler's hold can lighten what it holds, for as long as it holds it.
        bool lightenHeld = false; ue::UObject* heldMesh = nullptr; int32_t heldIndex = -1; std::vector<std::pair<ue::FName, float>> heldScales;
        int massCheckIn = 0;    // ticks until the log says what the class's weight came to
        ClassPiece handR, handL;
        bool loggedMissing = false;
    };
    void ApplyClassStats(ue::UObject* willie, const ClassSheet& sheet, ClassTracks& tracks);
    // The class's kick while `fighter`'s leg is out (its Kicking flags), else 1: what Claims multiplies a body hit's Kick Power by.
    double ClassKickNow(ue::UObject* fighter);
    void ApplyClassWeight(ue::UObject* willie, double base, const ClassSheet& sheet, ClassTracks& tracks);   // Strength and Muscle
    ue::UObject* HeldFighterMesh(ue::UObject* willie);
    void LightenHeld(ue::UObject* target, ClassTracks& tracks);
    void ReadLiveStats(ue::UObject* willie, double& run, double& strength);   // what's on the fighter now; 0: couldn't read
    bool SetMusclesLook(ue::UObject* willie, double value);   // skin only (match/hsm_class.h ClassLookMuscles); false: no body material yet
    void HoldNoDislocation(ue::UObject* willie);   // every frame for No Dislocation: the game clears its own block after half a second
    void ClearPain(ue::UObject* willie);   // every frame for a class that feels none: the game flinches the moment a value passes its limit
    // Brawl: every fighter spawned from now on (own body, stand-ins, whatever loadout it was sent) has no armour and
    // holds no weapon. Done on the fighter's own copy of the passport, so no save and no uploaded loadout changes.
    void SetBare(bool on) { bare_ = on; }
    void SetBlossfechten(bool on) { blossfechten_ = on; }   // every body spawns with Blossfechten Gear (a bare one stays bare)
    void QuitGame();
    bool GamePaused();
    void SetGamePaused(bool paused);
    // World time back to normal speed (slow motion and photo mode change it on one machine only). In a session match this
    // also clears the stock local slow-motion state and GI setting; solo callers are not expected to use it. True if any
    // global or local value was changed.
    bool ResetTimeDilation();
    // Stop only the stock looping gurgle/breath currently attached to a confirmed-dead Willie. The one-shot death cue and
    // every other voice/effect remain untouched. confirmedDeath is supplied by an authoritative death/vitals edge; false
    // falls back to the Willie's DED flag.
    bool SilenceDeathAudio(ue::UObject* willie, bool confirmedDeath = false);
    // The game's photo mode on a fighter (its BPC_PhotoMode component; UI/PhotoMode/Blueprints in the game). PhotoMode
    // reads whether its screen or its gallery is up and whether its free camera flies. SetPhotoUnpaused(willie, true)
    // turns the component's two "pause the game" switches off, keeping what they were, and says whether both now read
    // off; (willie, false) puts them back on the component it changed. ClosePhotoMode closes what is open, through the
    // component's own functions: the gallery first, photo mode itself on the next call.
    struct PhotoState { ue::UObject* component = nullptr; bool open = false, gallery = false, freeCam = false; };
    PhotoState PhotoMode(ue::UObject* willie);
    bool SetPhotoUnpaused(ue::UObject* willie, bool unpaused);
    bool ClosePhotoMode(ue::UObject* willie);
    void ConsoleCommand(const std::string& command);      // KismetSystemLibrary.ExecuteConsoleCommand                                 // GI_Settings.Free Mode Activated (false = Progression)
    bool IsDead(ue::UObject* willie);
    ue::UObject* FighterOf(ue::UObject* actor);            // the Willie an actor belongs to (itself, a held weapon, worn armor)
    bool IsWeapon(ue::UObject* actor);
    // Fists and feet: weapon actors a fighter spawns as part of its own body ("Weapon R/L" with an empty hand, "Foot R/L
    // Weapon"), never dropped, picked up or synced as props.
    bool IsBodyWeapon(ue::UObject* actor);
    static constexpr const char* kCellarScriptClass = "Map_Arena_Cellar_C";
    static constexpr const char* kCellarBarrelClass = "BP_Barrel_Destructable_Constraits_C";
    std::vector<ue::UObject*> AllWillies(std::vector<ue::UObject*>* cellar = nullptr);   // optional Cellar script and barrels from the same scan
    std::vector<ue::UObject*> WeaponActors();              // live weapon actors (IsWeapon), sheathed, held and dropped
    // A loose weapon has neither a holder nor a live sheath constraint on a fighter.
    // "Last Parent" is not asked: ModularWeaponBP clears it itself 300 uu from the holder (:1152-1157) and on a re-grab
    // (:1021-1023). levelStart says whether a weapon is one the level placed and still lies at its spot (kept); the
    // rule is session/hsm_ground_clear.h. Counts what was destroyed and what stayed.
    struct DropClear { int destroyed = 0, held = 0, sheathed = 0, level = 0; };
    DropClear DestroyDroppedWeapons(const std::function<bool(ue::UObject*)>& levelStart);
    // Weapons the level itself placed: lying loose (an empty "Parent Actors") and never held ("Last Parent" empty). The map reset
    // records them at the match start (object_sync.h). One pass over the object array.
    std::vector<ue::UObject*> LevelWeapons();
    // A new actor of a class (a Blueprint or native actor class with no setup of its own) at a place, spawned always.
    ue::UObject* SpawnActorAt(ue::UClass* cls, const ue::FVector& at, const ue::FRotator& rot);
    // Crypts co-op loot (docs/PLAN_CRYPTS_COOP.md, PR D2): one weapon (kind 1: "Weapon Passport") or armour piece (kind 2: "Armor Passport")
    // as a save file. ExportItemState copies the actor's passport struct into the weapon or armour array of a fresh SG_GameProgress_C
    // and serializes it (the array header borrows a mod-owned buffer for the save and is reset after); false if it could not.
    // SpawnItemFromState loads such a file through LoadPassportSave (CheckPassportSave first) and spawns `cls` with the struct copied in
    // before the spawn finishes, as the game's loot points do. `cls` must be the class the struct names. nullptr, and `why`, on failure.
    bool ExportItemState(ue::UObject* item, uint8_t kind, std::vector<uint8_t>& out);
    ue::UObject* SpawnItemFromState(const std::vector<uint8_t>& blob, uint8_t kind, ue::UClass* cls, const ue::FVector& at, const ue::FRotator& rot, std::string& why);
    // Crossbows in the lobby (experimental, behind a runtime check): whether this level has the game's crossbow weapon and bolt
    // classes. Logs "crossbow: class <name> found|missing, bolt class <name> found|missing" each time `log` is set. The classes
    // are Blueprint classes, found only while some loaded asset references them; missing ones leave the Crossbows row without effect.
    bool CrossbowAvailable(bool log);
    // One Crossbow's endless bolts (match/hsm_modes.h EndlessBolts): -1 when `willie` holds no crossbow, else the bolts
    // put into its quiver now (0: enough already). A holder without a quiver gets one, as GiveCrossbow gives.
    int KeepQuiverFull(ue::UObject* willie);
    // Hands a living fighter a crossbow: spawns the weapon actor and puts it in the right hand the way the game's own pick-up
    // does ("Set Up Right Hand Weapon"), then makes sure the quiver holds bolts. False (logged) when any step failed.
    bool GiveCrossbow(ue::UObject* willie, bool arm = true);
    // Roulette (match/hsm_modes.h RouletteGame): its crossbow is given unarmed and with an empty quiver
    // (GiveCrossbow(w, false)). TakeCrossbow removes the crossbow(s) `willie` holds (how many). ArmCrossbow draws the
    // string and seats one bolt on the one it holds. CrossbowArmed: -1 with no crossbow in hand, else its String Loaded.
    int TakeCrossbow(ue::UObject* willie);
    bool ArmCrossbow(ue::UObject* willie);
    int CrossbowArmed(ue::UObject* willie);
    // The crossbow's bolt class (BP_Weapon_Ranged_Projectle_Bolt_1_C), found once and kept while it stays loaded; null when
    // no loaded asset references it. Used to seat a bolt on a stand-in's crossbow (fx_sync's crossbow replay).
    ue::UClass* CrossbowBoltClass();
    ue::FRotator ActorRotation(ue::UObject* actor);
    // Armour pieces lying loose (no attach parent): what a strip, a pick-up swap or a fallen bot's loot left. Worn and
    // carried pieces are attached. One pass over the object array.
    std::vector<ue::UObject*> LooseArmor();
    // A fighter wears it: the actor hangs on another actor, or it is the bolt quiver a live fighter names in "Attached Bolt Quiver"
    // (a quiver is not attached but held to the pelvis by a physics constraint; its "MyWillie" names the wearer). #3909.
    bool WornGear(ue::UObject* actor);
    bool QuiverWorn(ue::UObject* actor);   // the second half of WornGear alone: no engine call
    // 0.6.1.5 has no back-pointer on a quiver, so QuiverWorn alone walks the whole object array for the fighters. A loop that
    // asks it of many actors (the level walk, the props clear) holds one of these: while it lives, QuiverWorn answers from the
    // worn quivers read in one pass, made at its first question. Nests; the set is dropped when the outermost one ends.
    class WornQuiverBatch {
    public:
        explicit WornQuiverBatch(Adapter& a) : a_(a) { ++a_.wornQuiverBatches_; }
        ~WornQuiverBatch() { if (--a_.wornQuiverBatches_ == 0) { a_.wornQuivers_.clear(); a_.wornQuiversRead_ = false; } }
        WornQuiverBatch(const WornQuiverBatch&) = delete;
        WornQuiverBatch& operator=(const WornQuiverBatch&) = delete;
    private:
        Adapter& a_;
    };
    // Survival loot: a fallen fighter lets go of what its hands hold and sheds the worn pieces LootPicks(seed) picks
    // through its own Remove Armor (a loose piece each, reported to the other machines like a strip). Returns how many
    // pieces it shed; weapons: how many hands let go.
    bool ShedArmour(ue::UObject* willie, uint32_t seed);   // one worn piece picked by seed; false: nothing came off
    std::vector<ue::UObject*> BodiesAndGear();             // every Willie, what is attached to it (armor, weapons) and every weapon
    // Re-tints the fabric of every armor piece attached to the Willie; returns how many pieces changed.
    int TintArmor(ue::UObject* willie, float r, float g, float b);
    // The team kit (match/hsm_team_kit.h): walks the Willie's attached actors (worn armour and clothing, shield, held and
    // sheathed weapons) and sets every tintable colour parameter of the slots `kit` names to `team`'s colour, through dynamic
    // material instances (made once per mesh slot: the component keeps them). Blades are never touched. Cheap to repeat.
    KitTally TintKit(ue::UObject* willie, int team, TeamKit kit);
    // Infection (match/hsm_modes.h): puts the zombie traits on a fighter simulated here: the zombie flag, the pain fields zeroed, and
    // Consciousness kept above half of `baseline` (the value read when the body was first handled; NaN: read it now and return it).
    // Cheap to repeat every frame (the fields are looked up once per class). What it found comes back for the log line.
    struct InfectedTraits { bool zombieFlag = false; int painFields = 0; std::string consciousness; double baseline = 0; };
    InfectedTraits ApplyInfectedTraits(ue::UObject* willie, double baseline);
    // A hash of what the Willie wears and holds (its attached actors and both hand fields): a change means gear came or went.
    uint64_t GearSignature(ue::UObject* willie);
    // Spawns a fresh fighter for local player 0 and possesses it; the old pawn is destroyed.
    ue::UObject* RespawnLocalPlayer(const SpawnOptions& o);
    // Host: a stock NPC fighter with a passport from the game's random generator (Enum_Ranks tier 0..7).
    ue::UObject* SpawnAbyssNpc(const ue::FVector& at, int tier);   // the Abyss level's own enemy spawner at Enum_Ranks `tier`; null elsewhere
    ue::UObject* SpawnBot(int rank, const ue::FVector& at, double yawDeg, int teamInt, bool zombie = false);   // zombie: the zombie Willie (Zombies off the Abyss)
    int DropHeldWeapons(ue::UObject* willie);   // real weapons out of both hands, as a dropped weapon leaves; fists stay
    // The Willie's own passport serialized like ExportPassport (bots are relayed as blobs too).
    bool ExportPassportOf(ue::UObject* willie, std::vector<uint8_t>& out);
    // Per tick: UI_DED / UI_DeathDoor / UI_WinScreen / UI_WIN never construct while on. ownerMatch (owner sync) also
    // suppresses UI_Lose / UI_GiveUp / UI_NextFIght, the single-player lose flow that pauses the game.
    // Check the mod panel when a stock pause screen constructs. If the HUD is gone, Esc needs the stock menu.
    void SuppressStockScreens(bool on, bool ownerMatch = false, bool (*pausePanelReady)() = nullptr);
    PauseSettingsVisit& SettingsVisit() { return settingsVisit_; }

    // Input (resolved from Willie_BP_C event functions)
    bool BindInputs(ue::UObject* willie);
    const std::unordered_map<ue::UFunction*, InputBinding>& Bindings() const { return bindings_; }
    void ApplyAxis(ue::UObject* willie, Axis a, float value);
    void FireAction(ue::UObject* willie, Action a, bool pressed);
    static float ReadAxisParam(ue::UFunction* fn, void* params);
    static void WriteAxisParam(ue::UFunction* fn, void* params, float value);   // the value the event's own code then reads (#2624)

    // State
    bool ReadState(ue::UObject* willie, uint8_t entity, WillieState& out);
    // Owner-authority vitals (protocol rev 9): dead ("DED"), fallen, knocked out (Consciousness <= 0), the health
    // fields, the severed-part mask; dislocations are not read yet (Phase 4). False without a readable Willie.
    bool ReadVitals(ue::UObject* willie, uint8_t entity, VitalsMsg& out);
    ue::UObject* Mesh(ue::UObject* willie) { return MeshOf(willie); }
    void DriveTowards(ue::UObject* willie, const WillieState& target, float dt);
    bool FirstBodyPosition(ue::UObject* willie, ue::FVector& out);   // world position of the first synced bone (hip)
    void NudgeTowards(ue::UObject* willie, const WillieState& target, float blend);   // blends bone velocities, keeps the local motion
    void ApplyVitals(ue::UObject* willie, const WillieState& s);
    void ApplyStandInVitals(ue::UObject* willie, const VitalsMsg& v);   // owner sync: the owner's state on its stand-in
    // Sync audit T3: what another machine's Blueprint wrote onto this fighter's stand-in, made on the real one.
    void Revive(ue::UObject* willie);                                    // Willie_BP Get_Up_Pal
    bool Push(ue::UObject* willie, const std::string& bone, const ue::FVector& impulse);   // a contact's impulse (kg cm/s) on one body
    // Rev 42 Deflect: an impulse (kg cm/s) on the weapon the fighter holds in slot 0 ("Weapon R") or 1 ("Weapon L").
    bool PushWeapon(ue::UObject* willie, int slot, const ue::FVector& impulse);
    bool PressWound(ue::UObject* willie, const char* bone, const ue::FVector& offset);   // a hold on a wound: Heal and Restore at that bone
    bool TalkAt(ue::UObject* speakerStandIn, ue::UObject* heard, double aggression, double fear);   // Func Talk to Others, on the host
    void TriggerDeath(ue::UObject* willie);
    size_t BoneCount() const { return bones_.size(); }
    ue::UObject* GameInstance();
    bool MouseLook(float& sensitivity, bool& invert);   // GI_Settings' mouse sensitivity and invert
    // My own fighter while its tick is blocked (a replica: host physics, a hand-off): Look Sensiticity moved as its tick
    // would. The look axes multiply by it, and it starts at 0 (#137: no mouse look at all on a replica from its spawn).
    void TickLookSensitivity(ue::UObject* willie, float dt);
    // The actors a blade of this fighter is stuck in now: its held weapons' active Stuck Constraints (hand-offs).
    std::vector<ue::UObject*> StuckTargets(ue::UObject* willie);
    void KeepAudioListener(ue::UObject* mine);          // player 0's audio listener back on my fighter's head
    std::wstring SaveGamesDir();   // <Saved>/SaveGames/ (sweeps temporary slots left by a crash the first time); empty before the engine is up
    // A blank SG_GameProgress_C (CreateSaveGameObject), nullptr when it cannot be made. Unreferenced: use it within the call
    // that made it, before the engine collects garbage (the save guard holds the player's passports in one over a load).
    ue::UObject* NewSaveObject();
    // A Progression fight's end on this machine's career (session/hsm_career.h). Whole-number career fields (Player Funds,
    // Reputation on Rank, Due Reward) are 4 or 8 bytes by the reflected size; false when the field is missing or neither.
    bool GetCareerInt(const char* field, int64_t& out);
    bool SetCareerInt(const char* field, int64_t value);
    bool ReadCareerRank(hsm::CareerRank& out);                // funds, reputation, tier, permanent tier
    bool WriteCareerRank(const hsm::CareerChange& change);    // and on a Tourney won: nemeses cleared, board, merchant and people renewed
    int CareerGameMode();                                     // GI "Current Game Mode enum", -1 unreadable
    int CareerCombatMode();                                   // GI "Current Combat Mode", -1 unreadable
    bool SkipTimeStep();                                      // GI "Skip Time Event" at no price: the time of day one step on
    // Crash family E1 (exe+0x4A872B7). Read the queue's task ID, observed decreases and map sizes for the census.
    // Returns an empty string if the queue is missing. The first successful call logs the queue's members.
    std::string PaintQueueCensus();
    static int ArrayNum(ue::UObject* obj, const char* field);   // the length of an object's array, -1 unreadable
    int CareerArrayNum(const char* field);                    // the length of a GI array (e.g. "Available Combatants"), -1 unreadable
    // A Tourney's final round: the level's game manager generates the champion into Available Combatants (UI_NextFIght NF:97).
    bool GenerateTourneyChampion(int tier);
    // Scale fights (shared/session/hsm_coop_foes.h): one more career opponent from the level's own foe spawner, the way the stock
    // spawn brings one (BP_SpawnerPoint_Willies Spawn Willies: drawn from Available Combatants, Team Int 2, Enemy Count + 1).
    // Only a kept spawner that spawns neither the player nor a mercenary; the farthest from `awayFrom`. One a frame per spawner
    // (its Delay(0)). False when the level has no such spawner or the call failed.
    bool SpawnCareerFoe(const ue::FVector& awayFrom);

private:
    struct Parked {
        ue::UObject* willie = nullptr;
        int32_t index = -1;
        std::vector<std::pair<ue::UObject*, int32_t>> carried;
        double sinceMs = 0;
        int ticks = 0;              // frames since it was parked
        bool hair = false;          // it has a groom that waits for the destroy (hair_settle); its simulation is off, or goes off at hideTicks
        bool simOff = false;        // hair_hide_first: the simulation has been turned off
        int hideTicks = 0;          // hair_hide_first: frames hidden before the simulation goes off (0: it went off in DestroyFighter)
        int pausedSims = 0;         // hair_pause_first: the groom's Niagara simulations paused at the park
        bool paintWaited = false;   // the paint plugin had a task queued on it at some point (history for diagnostics)
        hsm::PaintQueueState paintState = hsm::PaintQueueState::Unknown; // most recent queue reading, including the terminal one
        bool paintQuarantined = false; // a cleanup bound or unavailable reflection entered quarantine
    };
    std::vector<Parked> parked_;
    bool hairSettle_ = true;
    bool hairHideFirst_ = true;
    bool hairPauseFirst_ = true;
    // The Niagara components under the fighter's groom (its hair simulation), paused. The number now paused; 0 when it has
    // none or the calls are missing.
    int PauseHair(ue::UObject* willie);
    ue::UClass* niagaraClass_ = nullptr;
    bool niagaraClassLooked_ = false;
    bool IsParked(ue::UObject* willie) const;    // DestroyFighter has it out of sight: AllWillies leaves it out
    void DestroySettledHair(ue::UObject* willie);
    ue::UClass* paintClass_ = nullptr;
    bool paintClassLooked_ = false;
    void FinishDestroy(Parked& pk, const char* why, double t0Ms, hsm::PaintQueueState paintState);
    double buildWeight_ = 0.5;
    bool buildOn_ = false;
    int buildTier_ = 0;
    bool bare_ = false;
    bool blossfechten_ = false;   // SetBlossfechten: the lobby's Blossfechten scenario
    ue::UClass* boltClass_ = nullptr;               // CrossbowBoltClass
    int32_t boltClassIndex_ = -1;
    struct ScenarioSaved { bool saved = false, carnage = false, brawling = false, hasLose = false; uint8_t lose = 0; } scenarioSaved_;
    struct DaySaved { bool saved = false, random = false; uint8_t time = 0; } daySaved_;   // the GI time of day ApplyDayTime replaced   // the GI values ApplyScenario replaced
    bool ResolveBones(ue::UObject* mesh);
    std::string TempSlot();
    void DeleteSlot(const std::string& slot);
    std::wstring saveDir_;
    uint32_t slotCounter_ = 0;
    bool CopyPassport(ue::UObject* willie, const SpawnOptions& o, double& height);
    void ApplyBuild(ue::UObject* willie, ue::FProperty* passport, bool bot, double roleWeight);
    void StripEquipment(ue::UObject* willie, ue::FProperty* passport);
    void StripArmour(ue::UObject* willie, ue::FProperty* passport);   // the passport's armour map alone (a Giant)
    void WholeBody(uint8_t* passport, bool heal);   // a passport value's saved blood dropped and, with heal, its body made whole
    struct ClassKick { ue::UObject* who; int32_t index; double kick; double atMs; };
    std::vector<ClassKick> classKicks_;
    void NoteClassKick(ue::UObject* willie, double kick);
    bool SavePassportFrom(ue::UObject* owner, ue::FProperty* src, std::vector<uint8_t>& out);
    ue::UObject* MeshOf(ue::UObject* willie);
    ue::UObject* world_ = nullptr;
    ue::UObject* statics_ = nullptr;               // GameplayStatics CDO
    ue::UClass* willieClass_ = nullptr;
    struct FighterClass {
        util::ObjectIdent id;
        int kind = 0;   // 0 other, 1 Willie_BP_C, 2 zombie, 3 Cellar script or barrel
        bool seen = false;
    };
    std::unordered_map<const ue::UClass*, FighterClass> fighterClasses_;
    bool destroyAware_ = false;
    int wornQuiverBatches_ = 0;                        // WornQuiverBatch: how many are alive
    bool wornQuiversRead_ = false;                     // wornQuivers_ was filled for the current batch
    std::unordered_set<ue::UObject*> wornQuivers_;     // every live fighter's Attached Bolt Quiver, for the current batch
    bool lean_ = true;
    std::unordered_map<ue::UObject*, ControlRotationGate> rotationGate_;   // per remote fighter (KeepRemoteFighter)
    ue::UObject* gi_ = nullptr;            // GameInstance(), found once
    int32_t giIndex_ = -1;
    ue::UClass* giClass_ = nullptr;
    bool pauseOpen_ = false, pauseLogged_ = false, pauseIsMenu_ = false;   // pauseIsMenu_: the widget found is the menu, not a settings screen
    ue::UObject* pauseWidget_ = nullptr;           // with its object-array slot: the widget PauseMenuOpen last found on screen
    int32_t pauseWidgetIndex_ = -1;
    uint32_t pauseCheckAt_ = 0, pauseScanAt_ = 0, pauseArmedUntil_ = 0;   // PauseMenuOpen's throttles (GetTickCount ms)
    bool modPanelOpen_ = false;                    // the mod's pause panel is up (SetModPanelOpen)
    ue::UObject* photoComp_ = nullptr;             // the photo mode component whose pause switches SetPhotoUnpaused turned off
    int32_t photoCompIndex_ = -1;
    bool photoPauseWas_ = true, photoGalleryPauseWas_ = true;   // what those switches were
    PauseSettingsVisit settingsVisit_;
    uint32_t hubSwallowed_ = 0;                    // Tavern hub menus kept from constructing (SwallowTavernHub)
    uint32_t surfaceFades_ = 0;                    // UI_FadeToSurface constructions (TakeSurfaceFades)
    uint32_t deathScreens_ = 0;                    // UI_DED constructions (TakeDeathScreens)
    uint32_t gameScreenCheckAt_ = 0;   // GameScreenOpen: when it last searched, and what it found
    bool gameScreenOpen_ = false;
    int gameScreenLogs_ = 0;
    bool inputTouched_ = false;    // RestoreGameInput or CaptureInput ran since the last MenuInputBack
    bool inputCaptured_ = false;   // CaptureInput(true) holds: a respawn keeps the chat's keyboard
    bool subclassWeapons_ = false;
    ue::FName weaponName_{};                       // ModularWeaponBP_C, once a class chain has shown it
    bool weaponNameKnown_ = false;
    std::array<ue::UFunction*, kAxisCount> axisFn_{};
    std::array<ue::UFunction*, kActionCount> pressFn_{}, releaseFn_{};
    std::unordered_map<ue::UFunction*, InputBinding> bindings_;
    std::vector<ue::FName> bones_;
    std::vector<std::string> boneNames_;
    bool bonesResolved_ = false;
    int TintMesh(ue::UObject* mesh, KitSlot slot, TeamKit kit, int team);
    void NoteKitParam(KitSlot slot, const std::string& name, bool tintable);
    std::array<std::set<std::string>, kKitSlotCount> kitParamsSeen_;   // the parameter names logged so far, per slot kind
    std::set<int> kitPushSeen_;                                        // the teams whose armour-passport push was logged (once each)
    ue::UClass* meshClass_ = nullptr;               // MeshComponent
    bool heightLogged_ = false;                     // the past-1.0 fighter spawn (the Juggernaut's INI height) was logged
};

}  // namespace hsm::game
