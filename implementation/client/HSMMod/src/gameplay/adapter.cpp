#include "gameplay/adapter.h"
#include <windows.h>
#include "gameplay/combat_sync.h"
#include "gameplay/crypts_layout.h"
#include "gameplay/damage_pin.h"
#include "gameplay/world_context.h"
#include "hsm_chat.h"
#include "hsm_owner.h"
#include "log.h"
#include "match/hsm_crypts.h"
#include "match/hsm_fighter_class.h"
#include "match/hsm_crypts_marker.h"
#include "match/hsm_input_mode.h"
#include "match/hsm_roles.h"
#include "match/hsm_match.h"
#include "match/hsm_modes.h"
#include "match/hsm_team_kit.h"
#include "session/hsm_crypt_loot.h"
#include "session/hsm_fighter_park.h"
#include "session/hsm_ground_clear.h"
#include "session/hsm_gvas.h"
#include "sync/hsm_gore.h"
#include "ue/hook.h"
#include "ue/script_hook.h"
#include "util/hsm_names.h"
#include "session/hsm_death_feedback.h"
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <map>
#include <set>

namespace hsm::game {
using namespace hsm::ue;
namespace {

struct FObjArray { UObject** data = nullptr; int32_t num = 0, max = 0; };

// The fighters holding or carrying a modular weapon. Since build 26641406 the weapon keeps them in "Parent Actors": a hand
// that takes the weapon or a sheath adds its fighter, a drop removes it (Willie_BP.cpp Set_Up_Left_Hand_Weapon:8559, 8475,
// Sheathe_on_Spawn:9835), so two fighters can hold one weapon. Build 26615445 had one "Parent Actor". Null when the
// actor has no such field (not a modular weapon) or the array is not sane.
const FObjArray* WeaponParents(UObject* weapon) {
    const FObjArray* a = Field<FObjArray>(weapon, "Parent Actors");
    if (!a || a->num < 0 || a->num > 64 || (a->num > 0 && !a->data)) return nullptr;
    return a;
}
// The holder added last (the one the single "Parent Actor" named before: every pick-up overwrote it), or null.
UObject* LastWeaponParent(const FObjArray* a) {
    for (int32_t i = a ? a->num - 1 : -1; i >= 0; --i) if (a->data[i]) return a->data[i];
    return nullptr;
}
bool HasWeaponParent(const FObjArray* a, UObject* who) {
    for (int32_t i = 0; a && who && i < a->num; ++i) if (a->data[i] == who) return true;
    return false;
}

constexpr const char* kWillieClass = "Willie_BP_C";
constexpr const char* kSkeletronClass = "Willie_BP_Skeletron_C";   // a class's Skeleton body (#3780) and the Crypts' skeletons
constexpr const char* kZombieClass = "Willie_BP_Zombie_C";   // the Zombies format's bots: a child of Willie_BP_C with the rotten look, no new fields
constexpr const char* kGameInstanceClass = "GI_Settings_C";
constexpr const char* kSaveGameClass = "SG_GameProgress_C";
constexpr const char* kSpawnerClass = "BP_SpawnerPoint_Willies_C";
constexpr const char* kBridgeBoardClass = "BP_Structure_Board_Destructible_1X6M_C";
constexpr const char* kPassportStruct = "Str_Passport_Character1";
constexpr const char* kEquipmentStruct = "Str_SubPassport_Equipment";            // the passport's Equipment member (docs/REVERSE_ENGINEERING.md section 8)
constexpr const char* kPassportFreeMode = "Free Mode Player Character 1";      // GI_Settings, Free Mode
constexpr const char* kPassportProgression = "Player Character";              // GI_Settings, Progression career fighter
constexpr const char* kPassportDefault = "Free Mode Player Character 2";      // GI_Settings, stock player-2 slot
constexpr const char* kSavePassport = "Free Mode Player Character 1";         // SG_GameProgress_C field carrying the blob

// Input event names as generated for Willie_BP from DefaultInput.ini mappings (order = protocol enums).
constexpr const char* kAxisNames[kAxisCount] = {
    "Move Forward / Backward", "Move Right / Left", "Turn Right / Left Mouse", "Look Up / Down Mouse",
    "Turn Right / Left Gamepad", "Look Up / Down Gamepad", "Right Arm Axis", "Left Arm Axis",
    "Right Guard Axis", "Left Guard Axis",
};
constexpr const char* kActionNames[kActionCount] = {
    "Grab Left", "Grab Right", "Guard Left", "Guard Right", "Thrust", "Thrust Gamepad", "Jump", "Crouch Key",
    "Crouch Hold", "Run", "Swap Hands", "Toggle Camera Lock", "Key Forward", "Key Back", "Key Left", "Key Right",
    "Talk", "RightMouseButton", "Chain Attack", "Undress",
};
// Simulated body bones (UE mannequin layout used by the Willie skeleton). Missing bones are skipped.
constexpr const char* kBoneCandidates[] = {
    "pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "neck_01", "neck_02", "head",
    "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l", "clavicle_r", "upperarm_r", "lowerarm_r", "hand_r",
    "thigh_l", "calf_l", "foot_l", "thigh_r", "calf_r", "foot_r",
};
constexpr const char* kPartHealth[7] = { "Head Health", "Body Upper Health", "Body Lower Health", "Arm_R Health", "Arm_L Health", "Leg_R Health", "Leg_L Health" };
// VitalsMsg.state bit i is field i (protocol/hsm_owner.h kVitalsState*). Build 26568321 names: Combat Stance and the two
// hands' own flags are what Any_Guarding and R/L_Guarding were, Is Crouched?? what Is Crouched was.
constexpr const char* kStateBoolFields[] = { "Downed", "Combat Stance", "R Hand Active", "L Hand Active", "Is Crouched??",
                                             "R_Thrusting", "Threatening Stance", "Give Up" };
static_assert(std::size(kStateBoolFields) == 8, "one name per state bit");

// Velocity tracking gains: reach the target over ~tau seconds, with caps so a bad sample cannot fling bodies.
constexpr double kTau = 0.05, kMaxLinear = 3000.0, kMaxAngularDeg = 1500.0;   // 50 ms: puppets keep up with fast swings

int TrailingNumber(const std::string& s) {
    size_t i = s.size(); while (i > 0 && std::isdigit(static_cast<unsigned char>(s[i - 1]))) --i;
    return i < s.size() ? std::atoi(s.c_str() + i) : -1;
}
double Clamp(double v, double lim) { return v > lim ? lim : v < -lim ? -lim : v; }

// The slow-motion fields are Blueprint scalars whose reflected type is allowed to move between game lines. Keep the
// write guarded by both the reflected type and size: a missing/new field leaves the stock value alone instead of writing
// through a guessed layout.
bool SetRealField(UObject* owner, const char* name, double wanted, bool& changed) {
    FProperty* p = owner ? FindProperty(ClassOf(owner), name) : nullptr;
    if (!p || PropertyArrayDim(p) != 1) return false;
    uint8_t* const at = reinterpret_cast<uint8_t*>(owner) + PropertyOffset(p);
    const std::string type = PropertyType(p);
    if (SameNameAscii(type, "DoubleProperty") && PropertySize(p) == int32_t(sizeof(double))) {
        double old = 0;
        std::memcpy(&old, at, sizeof old);
        if (!std::isfinite(old) || std::fabs(old - wanted) > 1e-6) {
            std::memcpy(at, &wanted, sizeof wanted);
            changed = true;
        }
        return true;
    }
    if (SameNameAscii(type, "FloatProperty") && PropertySize(p) == int32_t(sizeof(float))) {
        const float value = float(wanted);
        float old = 0;
        std::memcpy(&old, at, sizeof old);
        if (!std::isfinite(old) || std::fabs(double(old) - wanted) > 1e-5) {
            std::memcpy(at, &value, sizeof value);
            changed = true;
        }
        return true;
    }
    return false;
}

UObject* ObjectFieldValue(UObject* owner, const char* name) {
    FProperty* p = owner ? FindProperty(ClassOf(owner), name) : nullptr;
    if (!p || PropertyArrayDim(p) != 1 || PropertySize(p) != int32_t(sizeof(UObject*))) return nullptr;
    UObject** const at = Field<UObject*>(owner, name);
    return at ? *at : nullptr;
}

FQuat Mul(const FQuat& a, const FQuat& b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
FQuat Conj(const FQuat& q) { return { -q.x, -q.y, -q.z, q.w }; }
}  // namespace

bool Adapter::Resolve(UObject* worldContext) {
    world_ = worldContext;
    if (!statics_) if (UObject* c = FindObject("GameplayStatics", "Class")) statics_ = DefaultObject(reinterpret_cast<UClass*>(c));
    return statics_ != nullptr && world_ != nullptr;
}

UObject* Adapter::PlayerWillie(int localIndex) {
    Call c(statics_, "GetPlayerCharacter");
    c.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", localIndex);
    if (!c.invoke()) return nullptr;
    UObject* ch = c.get<UObject*>("ReturnValue");
    if (!ch) return nullptr;
    if (!willieClass_) {
        UClass* cls = ClassOf(ch);
        if (SameNameAscii(ObjectName(reinterpret_cast<UObject*>(cls)), kWillieClass)) willieClass_ = cls;
    }
    return willieClass_ && IsA(ch, willieClass_) ? ch : nullptr;
}

namespace {
UObject* WidgetLibrary() {
    static UObject* wbl = nullptr;
    if (!wbl) if (UObject* cls = FindObject("WidgetBlueprintLibrary", "Class")) wbl = DefaultObject(reinterpret_cast<UClass*>(cls));
    return wbl;
}
}  // namespace

// Same calls the game makes when a menu closes (decomp UI/UI_DeathDoor.cpp:118-119): our session travel skips the
// stock menu flow that would otherwise leave the menu's UI input mode and cursor behind.
void Adapter::RestoreGameInput() {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) return;
    inputTouched_ = true;
    Call mode(WidgetLibrary(), "SetInputMode_GameOnly");
    mode.set<UObject*>("PlayerController", ctrl).set<bool>("bFlushInput", false).invoke();
    SetBool(ctrl, "bShowMouseCursor", false);
}

namespace {
// The live weapon wheels: every one in the viewport (the game makes a new one on each open and never cleans up a stuck one).
std::vector<UObject*> LiveGameScreens() {
    std::vector<UObject*> out;
    for (UObject* w : FindInstances(kWeaponWheelClass)) {
        if (!w || IsGarbage(w)) continue;
        Call v(w, "IsInViewport");
        if (v.invoke() && v.get<bool>("ReturnValue")) out.push_back(w);
    }
    return out;
}
}  // namespace

bool Adapter::GameScreenOpen() {
    const uint32_t now = GetTickCount();
    if (gameScreenCheckAt_ && now - gameScreenCheckAt_ < 100) return gameScreenOpen_;
    gameScreenCheckAt_ = now;
    gameScreenOpen_ = !LiveGameScreens().empty();
    return gameScreenOpen_;
}

// UI_WeaponSelection's Close Widget (decomp UI/UI_WeaponSelection.cpp:185) is the game's own close: time dilation back to 1,
// SetInputMode_GameOnly, the cursor hidden, RemoveFromParent. Nothing else of the wheel is touched.
int Adapter::CloseGameScreens(const char* reason) {
    int closed = 0;
    for (UObject* w : LiveGameScreens()) {
        if (Call(w, "Close Widget").invoke() || Call(w, "Close_Widget").invoke()) { ++closed; inputTouched_ = true; }
        else if (gameScreenLogs_++ < 3) HSM_LOG("input: the game's weapon wheel (%s) has no Close Widget function; left up before %s", kWeaponWheelClass, reason);
    }
    gameScreenCheckAt_ = 0;
    if (closed && gameScreenLogs_++ < 20)
        HSM_LOG("input: closed the game's weapon wheel (%s) before %s%s", kWeaponWheelClass, reason, closed > 1 ? " (more than one was up)" : "");
    return closed;
}

namespace {
bool InViewportNow(UObject* w) {
    Call v(w, "IsInViewport");
    return v.invoke() && v.get<bool>("ReturnValue");
}
std::vector<std::pair<UObject*, int32_t>> g_suppressed;   // widgets whose Construct was skipped; removed next tick (SuppressStockScreens)
bool IsSuppressedWidget(UObject* o) {
    for (const auto& [w, index] : g_suppressed) if (w == o && ObjectAt(index) == w) return true;
    return false;
}
}  // namespace

// The stock pause menu is UI_Pause_Eng (decomp Willie_BP.cpp:11091). Matched by the substring "UI_Pause" so a different
// Blueprint suffix still works; the class name found is logged once. A closed menu can linger until garbage collection,
// so only a widget IsInViewport counts. Esc or a paused game arms a 2 s window of searches, kept up while the menu is open.
bool Adapter::PauseMenuOpen() { return modPanelOpen_ || StockPauseOpen(); }

bool Adapter::StockPauseOpen() {
    const uint32_t now = GetTickCount();
    if (pauseCheckAt_ && now - pauseCheckAt_ < 100) return pauseOpen_;
    pauseCheckAt_ = now;
    if (pauseOpen_ || (GetAsyncKeyState(VK_ESCAPE) & 0x8000) || GamePaused()) pauseArmedUntil_ = now + 2000;
    if (pauseOpen_ && pauseWidget_ && ObjectAt(pauseWidgetIndex_) == pauseWidget_ && InViewportNow(pauseWidget_)) return true;   // still the one
    if (int32_t(pauseArmedUntil_ - now) <= 0 || (pauseScanAt_ && now - pauseScanAt_ < 250)) return pauseOpen_;
    pauseScanAt_ = now;
    bool found = false;
    pauseWidget_ = nullptr;
    UClass* uw = FindClass("UserWidget");
    for (int32_t i = 0, n = ObjectCount(); i < n && uw && !found; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || IsDefaultObject(o) || !IsA(o, uw)) continue;
        const std::string cls = ObjectName(reinterpret_cast<UObject*>(ClassOf(o)));
        const PauseScreen screen = PauseScreenOf(cls);   // the menu, or a settings screen it opened (match/hsm_input_mode.h)
        if (screen == PauseScreen::None || IsSuppressedWidget(o)) continue;   // a swallowed one is leaving the screen
        Call v(o, "IsInViewport");
        if (!v.invoke() || !v.get<bool>("ReturnValue")) continue;
        found = true;
        pauseWidget_ = o; pauseWidgetIndex_ = i; pauseIsMenu_ = screen == PauseScreen::Menu;
        if (!pauseLogged_) { pauseLogged_ = true; HSM_LOG("adapter: pause menu widget class '%s'", cls.c_str()); }
    }
    pauseOpen_ = found;
    return pauseOpen_;
}

UObject* Adapter::PauseMenu() { return StockPauseOpen() && pauseIsMenu_ && pauseWidget_ && ObjectAt(pauseWidgetIndex_) == pauseWidget_ ? pauseWidget_ : nullptr; }

bool Adapter::SettingsScreenOpen() { return StockPauseOpen() && !pauseIsMenu_ && pauseWidget_ && ObjectAt(pauseWidgetIndex_) == pauseWidget_; }

// The click handler of the stock Continue button is a Blueprint function bound to its OnClicked, named like
// "BndEvt__UI_Pause_Eng_<button>_K2Node_ComponentBoundEvent_N_OnButtonClickedEvent__DelegateSignature". The one whose
// name has Continue (or Resume) and Clicked is run; the names found are logged once so a different build shows what it has.
bool Adapter::ContinueFromPauseMenu() {
    UObject* menu = PauseMenu();
    if (!menu) return true;
    static bool logged = false;
    UFunction* handler = nullptr;
    auto has = [](const std::string& name, const char* word) {
        std::string a = name, b = word;
        for (char& c : a) c = char(tolower(static_cast<unsigned char>(c)));
        for (char& c : b) c = char(tolower(static_cast<unsigned char>(c)));
        return a.find(b) != std::string::npos;
    };
    for (UFunction* f : FunctionsWithPrefix(ClassOf(menu), "BndEvt__")) {
        const std::string name = ObjectName(reinterpret_cast<UObject*>(f));
        if (!logged) HSM_LOG("adapter: pause menu handler %s", name.c_str());
        if (!handler && (has(name, "Continue") || has(name, "Resume")) && has(name, "Click")) handler = f;
    }
    if (!logged) { logged = true; HSM_LOG("adapter: pause menu Continue handler %s", handler ? ObjectName(reinterpret_cast<UObject*>(handler)).c_str() : "not found"); }
    if (handler) Call(menu, handler).invoke();
    if (!handler || InViewportNow(menu)) {
        Call(menu, "RemoveFromParent").invoke();
        if (GamePaused()) SetGamePaused(false);
        RestoreGameInput();
        HSM_LOG("adapter: pause menu removed by the mod (%s)", handler ? "Continue left it up" : "no Continue handler");
    }
    pauseOpen_ = false; pauseWidget_ = nullptr; pauseCheckAt_ = 0; pauseScanAt_ = 0;
    return true;
}

void Adapter::ShowPauseCursor() {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) return;
    Call mode(WidgetLibrary(), "SetInputMode_GameAndUIEx");
    mode.set<UObject*>("PlayerController", ctrl).set<UObject*>("InWidgetToFocus", nullptr).set<uint8_t>("InMouseLockMode", 0)
        .set<bool>("bHideCursorDuringCapture", false).set<bool>("bFlushInput", false).invoke();
    SetBool(ctrl, "bShowMouseCursor", true);
}

bool Adapter::PlayUiSound(const char* name) {
    UObject* sound = FindObject(name, "SoundWave");   // by class: another kind of object may share the name
    if (!sound) sound = FindObject(name, "SoundCue");
    UClass* base = FindClass("SoundBase");
    if (!sound || !base || IsDefaultObject(sound) || !IsA(sound, base)) return false;
    Call c(statics_, "PlaySound2D");
    c.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UObject*>("Sound", sound).set<float>("VolumeMultiplier", 1.f)
        .set<float>("PitchMultiplier", 1.f).set<bool>("bIsUISound", true);
    return c.invoke();
}

bool Adapter::PauseCursorLost() {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    bool shown = true;
    return ctrl && GetBool(ctrl, "bShowMouseCursor", shown) && !shown;
}

Adapter::InputState Adapter::ReadInputState() {
    InputState s;
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) return s;
    s.read = true;
    Call move(ctrl, "IsMoveInputIgnored");
    if (move.invoke()) s.moveIgnored = move.get<bool>("ReturnValue");
    Call look(ctrl, "IsLookInputIgnored");
    if (look.invoke()) s.lookIgnored = look.get<bool>("ReturnValue");
    GetBool(ctrl, "bShowMouseCursor", s.cursor);
    s.captured = inputCaptured_;
    return s;
}

void Adapter::ResetIgnoreInput() {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    if (UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr) Call(ctrl, "ResetIgnoreInputFlags").invoke();
}

bool Adapter::MenuInputBack() {
    if (!inputTouched_) return false;
    inputTouched_ = false;
    inputCaptured_ = false;
    ShowPauseCursor();
    return true;
}

// The call the game makes when its death screen opens (decomp UI/UI_DeathDoor.cpp:226): UI-only, no widget focused, the
// mouse not locked (EMouseLockMode::DoNotLock), the keys held now flushed (a running fighter stops). The viewport then
// ignores keys, so G (inventory), R (slow motion) and Esc (pause) reach neither the fighter nor the pause menu; the
// chat reads the OS key state and is unaffected.
void Adapter::CaptureInput(bool on) {
    inputCaptured_ = on;
    if (!on) { if (PauseMenuOpen()) ShowPauseCursor(); else RestoreGameInput(); return; }   // closing the chat must not take the pause menu's cursor
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    CloseGameScreens("the chat");
    if (!ctrl) return;
    inputTouched_ = true;
    Call mode(WidgetLibrary(), "SetInputMode_UIOnlyEx");
    mode.set<UObject*>("PlayerController", ctrl).set<UObject*>("InWidgetToFocus", nullptr).set<uint8_t>("InMouseLockMode", 0)
        .set<bool>("bFlushInput", true).invoke();
}

void Adapter::FocusGameViewport() {
    if (!Call(WidgetLibrary(), "SetFocusToGameViewport").invoke()) HSM_LOG("input: SetFocusToGameViewport failed; a Tavern button may keep the keyboard focus");
}

// One LineTraceSingle on the visibility channel from `start` to `end`, looking through `ignore`: true on a hit, with
// its impact point and the hit actor's name when asked for.
bool Adapter::TraceLine(const FVector& start, const FVector& end, const std::vector<UObject*>& ignore, FVector* impact, std::string* hitName) {
    static UObject* ksl = nullptr;
    if (!ksl) if (UObject* cls = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(cls));
    struct ActorArray { UObject** data; int32_t num, max; };   // TArray<AActor*> view over our vector; the engine only reads it
    std::vector<UObject*> ignored = ignore;
    ActorArray skip{ignored.data(), int32_t(ignored.size()), int32_t(ignored.size())};
    Call t(ksl, "LineTraceSingle");
    t.set<UObject*>("WorldContextObject", worldctx::For(world_)).set("Start", start).set("End", end)
     .set<uint8_t>("TraceChannel", 0).set<bool>("bTraceComplex", false).set("ActorsToIgnore", skip).set<uint8_t>("DrawDebugType", 0)
     .set<bool>("bIgnoreSelf", true).set<float>("DrawTime", 0.f);
    if (!t.invoke() || !t.get<bool>("ReturnValue")) return false;
    const uint8_t* hit = static_cast<const uint8_t*>(t.paramPtr("OutHit"));
    if (!hit) return false;
    if (impact) std::memcpy(impact, hit + 40, sizeof *impact);   // FHitResult::ImpactPoint
    if (hitName) {
        Call b(statics_, "BreakHitResult");
        b.setFrom("Hit", hit);
        UObject* actor = b.invoke() ? b.get<UObject*>("HitActor") : nullptr;
        *hitName = actor ? ObjectName(actor) : std::string("nothing");
    }
    return true;
}

bool Adapter::FloorZ(const FVector& at, const std::vector<UObject*>& ignore, double& z, std::string* hitName) {
    FVector ip;
    if (!TraceLine(FVector{at.x, at.y, at.z + 150}, FVector{at.x, at.y, at.z - 600}, ignore, &ip, hitName)) return false;
    if (!std::isfinite(ip.z)) return false;
    z = ip.z;
    return true;
}

// Where the player's camera is now: the game's own camera, or our follow camera while spectating.
bool Adapter::CameraLocation(FVector& out) {
    Call pc(statics_, "GetPlayerCameraManager");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* cm = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!cm) return false;
    Call loc(cm, "GetCameraLocation");
    if (!loc.invoke()) return false;
    out = loc.get<FVector>("ReturnValue");
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

bool Adapter::SetBlind(bool on) {
    Call pc(statics_, "GetPlayerCameraManager");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* cm = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!cm) return false;
    if (!on) return Call(cm, "StopCameraFade").invoke();
    Call fade(cm, "SetManualCameraFade");               // the colour and the audio flag stay zero: black, sound on
    fade.set<float>("InFadeAmount", 1.0f);
    return fade.invoke();
}

bool Adapter::LineClear(const FVector& from, const FVector& to, const std::vector<UObject*>& ignore, std::string* hitName) {
    return !TraceLine(from, to, ignore, nullptr, hitName);
}

bool Adapter::BoneLocation(UObject* willie, const char* bone, FVector& out) {
    UObject* mesh = willie ? MeshOf(willie) : nullptr;
    if (!mesh || !bone) return false;
    Call c(mesh, "GetSocketLocation");
    c.setName("InSocketName", MakeName(bone));
    if (!c.invoke()) return false;
    out = c.get<FVector>("ReturnValue");
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

static UObject* NavigationSystem() {
    static UObject* nav = nullptr;
    if (!nav) if (UObject* cls = FindObject("NavigationSystemV1", "Class")) nav = DefaultObject(reinterpret_cast<UClass*>(cls));
    return nav;
}

// A navigable point near `aim` that the navmesh connects to `from` (the host). The Abyss' level script places its
// enemies with K2_GetRandomLocationInNavigableRadius (decomp Maps/Abyss_Map_Open_EA.cpp:997), which also answers on
// navmesh islands the fighters cannot walk to: test 2026-10-25, the Yard's ring spawns landed outside its fence. So
// the points are drawn reachable from `from` within its distance to `aim` plus the tolerance, and the one nearest
// `aim` is kept if it is within `tolerance` of it.
bool Adapter::ReachablePointNear(const FVector& from, const FVector& aim, double tolerance, FVector& out) {
    UObject* nav = NavigationSystem();
    if (!nav || !world_) return false;
    const double reach = std::hypot(aim.x - from.x, aim.y - from.y) + tolerance;
    double best = tolerance * tolerance;
    bool found = false;
    for (int i = 0; i < 24; ++i) {
        Call c(nav, "K2_GetRandomReachablePointInRadius");
        c.set<UObject*>("WorldContextObject", worldctx::For(world_)).set("Origin", from).setReal("Radius", reach)
         .set<UObject*>("NavData", nullptr).set<UObject*>("FilterClass", nullptr);
        if (!c.invoke() || !c.get<bool>("ReturnValue")) return found;
        const FVector v = c.get<FVector>("RandomLocation");
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
        const double d2 = (v.x - aim.x) * (v.x - aim.x) + (v.y - aim.y) * (v.y - aim.y);
        if (d2 <= best) { best = d2; out = v; found = true; }
    }
    return found;
}

// What a floor trace for a spawn must look through (test 5: it hit the fighter already standing at the spot): every
// fighter with its attached actors (armor pieces, held and sheathed weapons) and every weapon lying around.
std::vector<UObject*> Adapter::BodiesAndGear() {
    std::vector<UObject*> out = WeaponActors();
    // A class's Skeleton body (#3780) too. AllWillies leaves the skeleton class out: the Crypts' skeletons are the dungeon's own.
    std::vector<UObject*> bodies = AllWillies();
    for (UObject* w : FindInstances(kSkeletronClass)) if (!IsGarbage(w) && !BeingDestroyed(w) && !IsParked(w)) bodies.push_back(w);
    for (UObject* w : bodies) {
        out.push_back(w);
        Call att(w, "GetAttachedActors");
        att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", true);
        FObjArray* arr = att.invoke() ? static_cast<FObjArray*>(att.paramPtr("OutActors")) : nullptr;
        if (arr && arr->num > 0 && arr->num <= 256)
            for (int32_t i = 0; i < arr->num; ++i) if (arr->data[i]) out.push_back(arr->data[i]);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool Adapter::ControlRotation(int localIndex, float& yaw, float& pitch) {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", localIndex);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) return false;
    Call r(ctrl, "GetControlRotation");
    if (!r.invoke()) return false;
    FRotator rot = r.get<FRotator>("ReturnValue");
    yaw = float(std::remainder(rot.yaw, 360.0)); pitch = float(std::remainder(rot.pitch, 360.0));
    return std::isfinite(yaw) && std::isfinite(pitch);
}

bool Adapter::SetControlRotation(int localIndex, float yaw, float pitch) {
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", localIndex);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    return ctrl && Call(ctrl, "SetControlRotation").set("NewRotation", FRotator{pitch, yaw, 0}).invoke();
}

UObject* Adapter::GameInstance() {
    // A full scan of the object array (hundreds of thousands) each call, and the host's DriveFighter asks for the mouse
    // look settings once per driven fighter per frame: the instance is kept and checked at its slot (drive_lean).
    if (lean_ && gi_ && ObjectAt(giIndex_) == gi_ && ClassOf(gi_) == giClass_ && !IsGarbage(gi_)) return gi_;
    std::vector<UObject*> gis = FindInstances(kGameInstanceClass);
    UObject* gi = gis.empty() ? nullptr : gis[0];
    gi_ = gi; giIndex_ = gi ? ObjectIndex(gi) : -1; giClass_ = gi ? ClassOf(gi) : nullptr;
    return gi;
}

// HSMMP_tmp_<pid>_<n>.sav: a slot of another running instance (a local host + client test) is still in use.
static bool OwnerAlive(const wchar_t* file) {
    unsigned long pid = 0;
    if (std::swscanf(file, L"HSMMP_tmp_%lu_", &pid) != 1 || !pid) return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(p, &code) && code == STILL_ACTIVE;
    CloseHandle(p);
    return alive;
}

// SaveGameToMemory/LoadGameFromMemory are C++-only in this engine build (not reflected, and inlined into the slot
// functions), so the blob goes through a temporary save slot: SaveGameToSlot writes exactly the bytes
// SaveGameToMemory would produce (GVAS header + object), which are read back from Saved/SaveGames and deleted.
std::wstring Adapter::SaveGamesDir() {
    if (!saveDir_.empty()) return saveDir_;
    UObject* ksl = nullptr;
    if (UObject* cls = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(cls));
    Call dir(ksl, "GetProjectSavedDirectory");
    if (!dir.invoke()) return {};
    FStringArg rel = dir.get<FStringArg>("ReturnValue");
    Call abs(ksl, "ConvertToAbsolutePath");
    abs.set("Filename", rel);
    if (!abs.invoke()) return {};
    FStringArg full = abs.get<FStringArg>("ReturnValue");
    std::string path = ReadFString(&full);
    if (path.empty()) return {};
    { const std::u16string u = Utf16FromUtf8(path); saveDir_.assign(u.begin(), u.end()); }   // UTF-8 back to UTF-16 (a non-ASCII profile path)
    if (saveDir_.back() != L'/' && saveDir_.back() != L'\\') saveDir_ += L'/';
    saveDir_ += L"SaveGames/";
    // Sweep temporary slots a crashed session may have left in the player's save folder.
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((saveDir_ + L"HSMMP_tmp_*.sav").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        int removed = 0;
        do { if (!OwnerAlive(fd.cFileName) && DeleteFileW((saveDir_ + fd.cFileName).c_str())) ++removed; } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (removed) HSM_LOG("adapter: removed %d leftover temporary save slot(s)", removed);
    }
    return saveDir_;
}

std::string Adapter::TempSlot() {
    char b[64];
    std::snprintf(b, sizeof b, "HSMMP_tmp_%lu_%u", GetCurrentProcessId(), ++slotCounter_);
    return b;
}

void Adapter::DeleteSlot(const std::string& slot) {
    FStringArgHolder name(slot);
    Call(statics_, "DeleteGameInSlot").set("SlotName", name.arg).set<int32_t>("UserIndex", 0).invoke();
}

bool Adapter::SaveToMemory(UObject* saveGame, std::vector<uint8_t>& out) {
    std::wstring dir = SaveGamesDir();
    if (dir.empty()) { HSM_LOG("adapter: Saved directory unknown"); return false; }
    // Two tries, each on a fresh slot: the save writer can fail once (0.7.1 logs: twice in one session, and the peers
    // then saw the default loadout); the step that failed is logged.
    for (int attempt = 1; attempt <= 2; ++attempt) {
        out.clear();
        std::string slot = TempSlot();
        FStringArgHolder name(slot);
        Call s(statics_, "SaveGameToSlot");
        s.set<UObject*>("SaveGameObject", saveGame).set("SlotName", name.arg).set<int32_t>("UserIndex", 0);
        const char* failed = !s.invoke() ? "call" : !s.get<bool>("ReturnValue") ? "the game's save" : nullptr;
        std::wstring file = dir + std::wstring(slot.begin(), slot.end()) + L".sav";
        if (!failed) {
            if (FILE* f = _wfopen(file.c_str(), L"rb")) {
                std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
                if (n > 0 && n <= 64L * 1024 * 1024) {
                    out.resize(size_t(n));
                    if (std::fread(out.data(), 1, out.size(), f) != out.size()) failed = "reading the file";
                } else failed = "the file's size";
                std::fclose(f);
            } else failed = "opening the file";
        }
        DeleteSlot(slot);
        if (!failed && !out.empty()) return true;
        HSM_LOG("adapter: SaveGameToSlot(%s) failed (%s)%s", slot.c_str(), failed ? failed : "empty", attempt == 1 ? "; trying again" : "");
    }
    out.clear();
    return false;
}

bool Adapter::ExportPassport(std::vector<uint8_t>& out) {
    UObject* gi = GameInstance();
    if (!gi) { HSM_LOG("adapter: export needs %s", kGameInstanceClass); return false; }
    bool freeMode = true;
    GetBool(gi, "Free Mode Activated", freeMode);
    const char* source = freeMode ? kPassportFreeMode : kPassportProgression;
    bool ok = SavePassportFrom(gi, FindProperty(ClassOf(gi), source), out);
    HSM_LOG("adapter: exported %s passport (%zu bytes)%s", freeMode ? "Free Mode" : "Progression", out.size(), ok ? "" : " FAILED");
    std::string why;
    if (ok && !hsm::CheckPassportSave(out.data(), out.size(), &why))        // peers would refuse it: a game update moved the save layout
        HSM_LOG("adapter: own passport export FAILS the loadout check (%s); other players will see the default loadout", why.c_str());
    return ok;
}

bool Adapter::ExportPassportOf(UObject* willie, std::vector<uint8_t>& out) {
    return willie && SavePassportFrom(willie, FindProperty(ClassOf(willie), "Character Passport"), out);
}

UObject* Adapter::NewSaveObject() {
    UClass* sgClass = FindClass(kSaveGameClass);
    if (!sgClass || !statics_) return nullptr;
    Call c(statics_, "CreateSaveGameObject");
    c.set<UClass*>("SaveGameClass", sgClass);
    return c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
}

// ------------------------------------------------------------------ a Progression fight's end on the career (session/hsm_career.h)

bool Adapter::GetCareerInt(const char* field, int64_t& out) {
    UObject* gi = GameInstance();
    FProperty* p = gi ? FindProperty(ClassOf(gi), field) : nullptr;
    if (!p) return false;
    const uint8_t* at = reinterpret_cast<const uint8_t*>(gi) + PropertyOffset(p);
    if (PropertySize(p) == 8) { std::memcpy(&out, at, 8); return true; }
    if (PropertySize(p) == 4) { int32_t v = 0; std::memcpy(&v, at, 4); out = v; return true; }
    return false;
}

bool Adapter::SetCareerInt(const char* field, int64_t value) {
    UObject* gi = GameInstance();
    FProperty* p = gi ? FindProperty(ClassOf(gi), field) : nullptr;
    if (!p) return false;
    uint8_t* at = reinterpret_cast<uint8_t*>(gi) + PropertyOffset(p);
    if (PropertySize(p) == 8) { std::memcpy(at, &value, 8); return true; }
    if (PropertySize(p) == 4) { const int32_t v = int32_t(std::clamp<int64_t>(value, INT32_MIN, INT32_MAX)); std::memcpy(at, &v, 4); return true; }
    return false;
}

int Adapter::CareerGameMode() { UObject* gi = GameInstance(); const uint8_t* m = gi ? Field<uint8_t>(gi, "Current Game Mode enum") : nullptr; return m ? *m : -1; }
int Adapter::CareerCombatMode() { UObject* gi = GameInstance(); const uint8_t* m = gi ? Field<uint8_t>(gi, "Current Combat Mode") : nullptr; return m ? *m : -1; }

bool Adapter::ReadCareerRank(hsm::CareerRank& out) {
    UObject* gi = GameInstance();
    const uint8_t* tier = gi ? Field<uint8_t>(gi, "Player Tier") : nullptr;
    const uint8_t* perm = gi ? Field<uint8_t>(gi, "Permanent Tier") : nullptr;
    if (!tier || !perm || !GetCareerInt("Player Funds", out.funds) || !GetCareerInt("Reputation on Rank", out.reputation)) return false;
    out.tier = *tier; out.permanentTier = *perm;
    return true;
}

bool Adapter::WriteCareerRank(const hsm::CareerChange& change) {
    UObject* gi = GameInstance();
    uint8_t* tier = gi ? Field<uint8_t>(gi, "Player Tier") : nullptr;
    uint8_t* perm = gi ? Field<uint8_t>(gi, "Permanent Tier") : nullptr;
    if (!tier || !perm) return false;
    bool ok = SetCareerInt("Player Funds", change.after.funds) && SetCareerInt("Reputation on Rank", change.after.reputation);
    *tier = uint8_t(change.after.tier); *perm = uint8_t(change.after.permanentTier);
    if (change.tourneyWon) {
        // The stock Tourney win (decomp UI_NextFIght.cpp:146-153): the nemeses are settled, and the Tavern renews its people,
        // its fight board (the next rank's) and the merchant's stock. Their own Save Game calls stay blocked by the save guard.
        if (FProperty* nem = FindProperty(ClassOf(gi), "Nemesis Opponents")) ClearPropertyValue(nem, reinterpret_cast<uint8_t*>(gi) + PropertyOffset(nem));
        else ok = false;
        auto run = [&ok](Call& c, const char* what) { if (!c.valid() || !c.invoke()) { HSM_LOG("adapter: the Tourney's %s could not be called", what); ok = false; } };
        Call npcs(gi, "Refresh NPCs Event"); run(npcs, "Refresh NPCs Event");
        Call board(gi, "Event Generate Random Combat Events"); run(board, "Event Generate Random Combat Events");
        Call merchant(gi, "Renew Merchant"); run(merchant, "Renew Merchant");
    }
    return ok;
}

bool Adapter::SkipTimeStep() {
    UObject* gi = GameInstance();
    if (!gi) return false;
    Call c(gi, "Skip Time Event");   // GI_Settings.cpp:2013: at no price it always moves; after Night comes a new day
    c.setReal("Price", 0.0);
    return c.valid() && c.invoke();
}

// Copies one passport-typed property of `owner` into a fresh SG_GameProgress_C and serializes it.
bool Adapter::SavePassportFrom(UObject* owner, FProperty* src, std::vector<uint8_t>& out) {
    if (!src) return false;
    UObject* sg = NewSaveObject();
    FProperty* dst = sg ? FindProperty(ClassOf(sg), kSavePassport) : nullptr;
    if (!dst || PropertySize(src) != PropertySize(dst) || PropertyType(src) != PropertyType(dst)) {
        HSM_LOG("adapter: passport properties missing or mismatched (%s)", PropertyName(src).c_str()); return false;
    }
    CopyPropertyValue(dst, reinterpret_cast<uint8_t*>(sg) + PropertyOffset(dst), reinterpret_cast<uint8_t*>(owner) + PropertyOffset(src));
    WholeBody(reinterpret_cast<uint8_t*>(sg) + PropertyOffset(dst), false);   // the copy that is sent goes without the saved blood and dirt
    return SaveToMemory(sg, out);
}

UObject* Adapter::LoadPassportSave(const std::vector<uint8_t>& blob) {
    std::string why;
    if (!hsm::CheckPassportSave(blob.data(), blob.size(), &why)) {     // before the engine creates and fills anything from it
        HSM_LOG("adapter: refused loadout blob (%zu bytes): %s", blob.size(), why.c_str());
        return nullptr;
    }
    UClass* sgClass = FindClass(kSaveGameClass);
    std::wstring dir = SaveGamesDir();
    if (dir.empty()) return nullptr;
    std::string slot = TempSlot();
    std::wstring file = dir + std::wstring(slot.begin(), slot.end()) + L".sav";
    FILE* f = _wfopen(file.c_str(), L"wb");
    if (!f) { HSM_LOG("adapter: cannot write temporary save slot"); return nullptr; }
    bool wrote = std::fwrite(blob.data(), 1, blob.size(), f) == blob.size();
    std::fclose(f);
    UObject* sg = nullptr;
    if (wrote) {
        FStringArgHolder name(slot);
        Call c(statics_, "LoadGameFromSlot");
        c.set("SlotName", name.arg).set<int32_t>("UserIndex", 0);
        sg = c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
    }
    DeleteSlot(slot);
    _wremove(file.c_str());                              // in case DeleteGameInSlot did not (bad data)
    if (!sg || !sgClass || !IsA(sg, sgClass)) { HSM_LOG("adapter: loadout blob is not a %s", kSaveGameClass); return nullptr; }
    return sg;
}

// Copies the passport into a deferred-spawned Willie: from the blob's SaveGame, or the stock player-2 slot.
bool Adapter::CopyPassport(UObject* willie, const SpawnOptions& o, double& height) {
    FProperty* dst = FindProperty(ClassOf(willie), "Character Passport");
    const uint8_t* from = static_cast<const uint8_t*>(o.passport);
    if (!from) {
        UObject* owner = nullptr; FProperty* src = nullptr;
        if (o.blob) { owner = LoadPassportSave(*o.blob); src = owner ? FindProperty(ClassOf(owner), kSavePassport) : nullptr; }
        if (!src) { owner = GameInstance(); src = owner ? FindProperty(ClassOf(owner), kPassportDefault) : nullptr; }
        if (!src || (dst && PropertySize(src) != PropertySize(dst))) { HSM_LOG("adapter: cannot copy passport"); return false; }
        from = reinterpret_cast<uint8_t*>(owner) + PropertyOffset(src);
    }
    if (!dst) { HSM_LOG("adapter: Willie has no Character Passport"); return false; }
    CopyPropertyValue(dst, reinterpret_cast<uint8_t*>(willie) + PropertyOffset(dst), from);
    height = 0.5;
    if (UObject* st = FindObject(kPassportStruct, "UserDefinedStruct"))
        if (FProperty* h = FindPropertyPrefix(st, "Height_"); h && PropertySize(h) == sizeof(double)) std::memcpy(&height, from + PropertyOffset(h), sizeof height);
    if (!std::isfinite(height)) height = 0.5;
    if (o.height >= 0.0 && std::isfinite(o.height) && !o.bot)      // a role's Height, at the spawn only: the passport copy the game reads at BeginPlay
        if (UObject* st = FindObject(kPassportStruct, "UserDefinedStruct"))
            if (FProperty* h = FindPropertyPrefix(st, "Height_"); h && PropertySize(h) == sizeof(double)) {
                height = std::clamp(o.height, 0.0, hsm::kMaxSpawnHeight);   // past 1.0: the Juggernaut's INI scale; the game's own height map runs unclamped
                std::memcpy(reinterpret_cast<uint8_t*>(willie) + PropertyOffset(dst) + PropertyOffset(h), &height, sizeof height);
            }
    ApplyBuild(willie, dst, o.bot, o.weight);
    if (bare_ || o.bare) StripEquipment(willie, dst);
    else if (o.noArmour) StripArmour(willie, dst);
    if (!o.bot && !o.careerBody) WholeBody(reinterpret_cast<uint8_t*>(willie) + PropertyOffset(dst), true);
    return true;
}

// Build 26568321 keeps a fighter's body in its passport: BodyPartConditions and CharacterCondition, which the fighter puts
// on its limbs and health one second after BeginPlay (Willie_BP.cpp:21784), where the stock spawner used to set a start
// body. So a career fight's body rides in with the passport copy, and a fight that starts whole (session/hsm_career.h
// CareerBodyAtSpawn) gets a whole body on the fighter's own copy here: every limb at 100, Health 100, no bleeding.
// Always: the saved blood and dirt (a vertex-paint map) goes, which alone can outgrow what a loadout may be on the wire.
void Adapter::WholeBody(uint8_t* passport, bool heal) {
    UObject* st = FindObject(kPassportStruct, "UserDefinedStruct");
    FProperty* parts = st ? FindPropertyPrefix(st, "BodyPartConditions_") : nullptr;
    FProperty* cond = st ? FindPropertyPrefix(st, "CharacterCondition_") : nullptr;
    UObject* partsSt = FindObject("Str_Character_Body_Condition", "UserDefinedStruct");
    UObject* condSt = FindObject("Str_CharacterCondition", "UserDefinedStruct");
    const auto put = [&](FProperty* in, FProperty* p, double v) {
        if (p && PropertyType(p) == "DoubleProperty") std::memcpy(passport + PropertyOffset(in) + PropertyOffset(p), &v, sizeof v);
    };
    int limbs = 0;
    if (heal && parts && partsSt)
        for (FProperty* p : StructProperties(partsSt)) { put(parts, p, 100.0); ++limbs; }
    if (cond && condSt) {
        if (heal) { put(cond, FindPropertyPrefix(condSt, "Health_"), 100.0); put(cond, FindPropertyPrefix(condSt, "Bleeding_"), 0.0); }
        if (FProperty* paint = FindPropertyPrefix(condSt, "VertexPaint_"); paint && PropertyType(paint) == "MapProperty")
            ClearPropertyValue(paint, passport + PropertyOffset(cond) + PropertyOffset(paint));
    }
    static bool logged = false;
    if (!logged && (heal || !cond || !condSt)) {
        logged = true;
        if (!parts || !partsSt || !cond || !condSt) HSM_LOG("adapter: the passport has no body condition to reset (a game update?); fighters start as their passport says");
        else HSM_LOG("adapter: fighters in this fight start whole (%d limb value(s) reset on the passport copy)", limbs);
    }
}

// Brawl: empties the maps of the passport's Equipment (armour in slots, weapons in slots, weapons in hands) on the
// spawned fighter's own copy, so it comes up with no armour and fists in both hands. The copy was made from the blob or
// the stock slot above; neither (nor the game instance's passport, nor any save) is touched.
void Adapter::StripEquipment(UObject* willie, FProperty* passport) {
    UObject* st = FindObject(kPassportStruct, "UserDefinedStruct");
    FProperty* eq = st ? FindPropertyPrefix(st, "Equipment_") : nullptr;
    UObject* sub = FindObject(kEquipmentStruct, "UserDefinedStruct");
    int cleared = 0;
    if (eq && sub) {
        uint8_t* at = reinterpret_cast<uint8_t*>(willie) + PropertyOffset(passport) + PropertyOffset(eq);
        for (FProperty* p : StructProperties(sub))
            if (PropertyType(p) == "MapProperty") { ClearPropertyValue(p, at + PropertyOffset(p)); ++cleared; }
    }
    static bool warned = false;
    if (!cleared && !warned) { warned = true; HSM_LOG("adapter: brawl: the passport's Equipment has no maps to clear; fighters keep their gear"); }
    HSM_LOG("adapter: %s spawned bare (%d equipment map(s) cleared)", ObjectName(willie).c_str(), cleared);
}

// A Giant (match/hsm_roles.h kRoleGiant): the passport's Equipment keeps its weapon maps (WeaponinHands, WeaponsinSlots) and
// loses ArmorinSlots, so the body comes up armed and unarmoured on every machine that spawns it.
void Adapter::StripArmour(UObject* willie, FProperty* passport) {
    UObject* st = FindObject(kPassportStruct, "UserDefinedStruct");
    FProperty* eq = st ? FindPropertyPrefix(st, "Equipment_") : nullptr;
    UObject* sub = FindObject(kEquipmentStruct, "UserDefinedStruct");
    FProperty* armour = sub ? FindPropertyPrefix(sub, "ArmorinSlots_") : nullptr;
    if (!eq || !armour || PropertyType(armour) != "MapProperty") {
        static bool warned = false;
        if (!warned) { warned = true; HSM_LOG("adapter: giant: the passport's Equipment has no ArmorinSlots map; the giant keeps its armour"); }
        return;
    }
    ClearPropertyValue(armour, reinterpret_cast<uint8_t*>(willie) + PropertyOffset(passport) + PropertyOffset(eq) + PropertyOffset(armour));
    HSM_LOG("adapter: %s spawned without armour (giant)", ObjectName(willie).c_str());
}

// The tier's build on the spawned fighter's own copy of the passport (never the save or the generator's). The Weight
// is the Muscle Rate in the game's Willie_BP: the body's mass scale runs 1..1.25 over 0..1 and the grip's hold limit
// 1..1.5, so two players with different Weights are different bodies (a Free Mode 2.0 made one fighter 33% heavier with a 60%
// stronger grip: #294 #295 #301). A player gets exactly the forced Weight (SetBuild); a bot, or any fighter with
// force_strength=0, its own clamped to 0..1.
void Adapter::ApplyBuild(UObject* willie, FProperty* passport, bool bot, double roleWeight) {
    UObject* st = FindObject(kPassportStruct, "UserDefinedStruct");
    FProperty* w = st ? FindPropertyPrefix(st, "Weight_") : nullptr;
    if (!w || PropertySize(w) != sizeof(double)) {
        static bool logged = false;
        if (!logged) HSM_LOG("adapter: the passport has no double Weight; builds stay as they are");
        logged = true;
        return;
    }
    uint8_t* at = reinterpret_cast<uint8_t*>(willie) + PropertyOffset(passport) + PropertyOffset(w);
    double own = 0;
    std::memcpy(&own, at, sizeof own);
    const bool role = roleWeight >= 0.0 && std::isfinite(roleWeight) && !bot;   // a role's Weight is the mode's rule: it holds with force_strength off too
    const bool force = (buildOn_ || role) && !bot;
    const double want = BuildWeight(own, role ? roleWeight : buildWeight_, force);
    if (want != own) std::memcpy(at, &want, sizeof want);          // a NaN own compares unequal too
    const std::string name = ObjectName(willie);
    if (force)
        HSM_LOG("adapter: %s build forced (Weight %.3f -> %.3f, tier %d, mass x%.2f, grip x%.2f)", name.c_str(), own, want, buildTier_,
                MassScaleFor(want), GripScaleFor(want));
    else if (want != own)
        HSM_LOG("adapter: %s build clamped (Weight %.3f -> %.3f, mass x%.2f, grip x%.2f)%s", name.c_str(), own, want, MassScaleFor(want), GripScaleFor(want),
                bot ? " (bot)" : "");
    else if (!bot)
        HSM_LOG("adapter: %s build kept (Weight %.3f, mass x%.2f, grip x%.2f)", name.c_str(), own, MassScaleFor(want), GripScaleFor(want));
}

// A held weapon's Kick Power: what the game multiplies a hit's push by (Willie_BP Deal Complex Damage). The piece a hand lets go of
// gets the game's value back, because anyone can pick it up next.
static void ApplyPiecePower(UObject* now, double multiplier, Adapter::ClassPiece& piece) {
    if (piece.what != now) {
        if (piece.what && ObjectAt(piece.index) == piece.what) if (double* p = Field<double>(piece.what, "Kick Power")) if (piece.power.seen) *p = piece.power.base;
        piece = Adapter::ClassPiece{};
        piece.what = now; piece.index = now ? ObjectIndex(now) : -1;
    }
    if (!now) return;
    if (double* p = Field<double>(now, "Kick Power")) *p = piece.power.Next(*p, multiplier);
}

// The game sets this from the Muscle Rate at a spawn and at a character reset, and nothing reads it back, so it changes the skin and no physics.
bool Adapter::SetMusclesLook(UObject* willie, double value) {
    UObject* const* const material = willie ? Field<UObject*>(willie, "Body Material") : nullptr;
    if (!material || !*material) return false;
    return Call(*material, "SetScalarParameterValue").setName("ParameterName", MakeName("Muscles")).set<float>("Value", float(value)).invoke();
}

void Adapter::ClearPain(UObject* willie) {
    static constexpr const char* kPainDoubleFields[] = {"Pain", "Pain Upper Body", "Pain Lower Body", "Pain Neck", "Pain Head", "Pain Leg L", "Pain Leg R", "Pain Arm L", "Pain Arm R"};
    if (!willie) return;
    for (const char* name : kPainDoubleFields) if (double* p = Field<double>(willie, name)) *p = 0.0;
    SetBool(willie, "Pain Shock", false);
}

// No Dislocation, every frame. Dislocation Blocked is the one gate of Dislocate Bone (Willie_BP.cpp:3754), but the game clears
// it itself half a second after a spawn, a grab or a stuck blade (Event Block Bone Dislocation, :15501 and :20372), so a
// write every 100 ms leaves frames where the meters fill (up to 0.1 a frame). A meter that started to fill is emptied,
// unless the joint is loose already (a hit broke it): that meter is what healing runs down (Restore Bone).
void Adapter::HoldNoDislocation(UObject* willie) {
    struct Joint { const char* meter; const char* a; const char* b; };
    static constexpr Joint kJoints[] = {
        { "Neck Dislocation State", "Neck Dislocated", "Neck Snapped" },  { "Arm R Dislocation State", "Arm R Dislocated", "Arm R Broken" },
        { "Arm L Dislocation State", "Arm L Dislocated", "Arm L Broken" }, { "Back Dislocation State", "Spine Dislocated", "Back Broken" },
        { "Leg R Dislocation State", "Leg R Dislocated", "Leg R Broken" }, { "Leg L Dislocation State", "Leg L Dislocated", "Leg L Broken" } };
    if (!willie) return;
    SetBool(willie, "Dislocation Blocked", true);
    for (const Joint& j : kJoints) {
        bool a = false, b = false;
        GetBool(willie, j.a, a); GetBool(willie, j.b, b);
        if (a || b) continue;
        if (double* const meter = Field<double>(willie, j.meter)) *meter = 0.0;
    }
}

// Strength and Muscle on this player's own fighter, from the lobby's build or their own. The same steps as the forced build (ApplyBuildLive).
void Adapter::ApplyClassWeight(UObject* willie, double base, const ClassSheet& sheet, ClassTracks& tracks) {
    double* rate = willie ? Field<double>(willie, "Muscle Rate") : nullptr;
    double* mass = willie ? Field<double>(willie, "Mass Scale (Set in BP)") : nullptr;
    if (!rate) return;
    const double want = ClassWeight(base, sheet), rateNow = ClassHoldRate(want, sheet, tracks.holding), newMass = ClassMassScale(want, sheet);
    const double oldMass = mass ? *mass : 0.0;
    // The game sets this field itself about 0.2 s into a fighter's life, along with every bone, and only from the Muscle Rate. So it's checked every
    // time: a field that's been reset gets the class's Weight back, on the bones it was just set on.
    const bool massOk = !mass || !std::isfinite(oldMass) || oldMass <= 0.0 || oldMass == newMass;
    if (tracks.weightSet == want && massOk && (*rate == want || *rate == tracks.rateWritten)) {
        if (*rate != rateNow) HSM_LOG("classes: grappler Muscle Rate %.2f (%.2f when not holding)", rateNow, want);
        *rate = tracks.rateWritten = rateNow;
        return;
    }
    *rate = want;
    tracks.weightSet = want;
    int bodies = 0;
    UObject* mesh = MeshOf(willie);
    if (mass && std::isfinite(oldMass) && oldMass > 0.0 && oldMass != newMass && mesh && ResolveBones(mesh)) {
        const double k = newMass / oldMass;
        for (const FName& bone : bones_) {
            Call g(mesh, "GetMassScale");
            if (!g.valid() || !g.setName("BoneName", bone).invoke()) continue;
            const float s = g.get<float>("ReturnValue");
            if (!std::isfinite(s) || s <= 0.f) continue;
            Call set(mesh, "SetMassScale");
            if (set.valid() && set.setName("BoneName", bone).set<float>("InMassScale", float(s * k)).invoke()) ++bodies;
        }
        *mass = newMass;
        tracks.massCheckIn = 30;
    }
    *rate = tracks.rateWritten = rateNow;
    HSM_LOG("classes: Muscle Rate %.2f on %s (base %.2f; class weight x%.2f, mass scale %.3f on %d bodies, grip x%.2f)", want, ObjectName(willie).c_str(), base, sheet.mass, newMass, bodies, GripScaleFor(want));
}

UObject* Adapter::HeldFighterMesh(UObject* willie) {
    if (!willie) return nullptr;
    for (const char* hand : {"R", "L"}) {
        bool grabbed = false;
        if (!GetBool(willie, std::string("Grabbed ") + hand, grabbed) || !grabbed) continue;
        UObject** const comp = Field<UObject*>(willie, std::string("Grab Component ") + hand);
        UObject* const owner = comp && *comp ? OuterOf(*comp) : nullptr;
        if (owner && owner != willie && Field<double>(owner, "Mass Scale (Set in BP)") && MeshOf(owner) == *comp) return *comp;
    }
    return nullptr;
}

// Grappler under host physics: what's held counts as a plain body with no armour while it's held, and every bone goes back to what it was on letting go.
void Adapter::LightenHeld(UObject* target, ClassTracks& tracks) {
    if (target == tracks.heldMesh) return;
    if (tracks.heldMesh && StillValid(tracks.heldMesh, tracks.heldIndex)) {
        for (const auto& [bone, scale] : tracks.heldScales) Call(tracks.heldMesh, "SetMassScale").setName("BoneName", bone).set<float>("InMassScale", scale).invoke();
        HSM_LOG("classes: grappler let go: %zu bodies back to their weight", tracks.heldScales.size());
    }
    tracks.heldMesh = nullptr; tracks.heldScales.clear();
    if (!target || !ResolveBones(target)) return;
    tracks.heldMesh = target; tracks.heldIndex = ObjectIndex(target);
    const float plain = float(MassScaleFor(kDefaultWeight));
    for (const FName& bone : bones_) {
        Call g(target, "GetMassScale");
        if (!g.valid() || !g.setName("BoneName", bone).invoke()) continue;
        const float s = g.get<float>("ReturnValue");
        if (!std::isfinite(s) || s <= 0.f) continue;
        tracks.heldScales.emplace_back(bone, s);
        Call(target, "SetMassScale").setName("BoneName", bone).set<float>("InMassScale", plain).invoke();
    }
    HSM_LOG("classes: grappler holding %s: %zu bodies at a plain fighter's weight", ObjectName(target).c_str(), tracks.heldScales.size());
}

void Adapter::ReadLiveStats(UObject* willie, double& run, double& strength) {
    run = strength = 0;
    if (!willie) return;
    if (double* const r = Field<double>(willie, "Running Speed Rate")) run = *r;
    if (double* const s = Field<double>(willie, "Muscle Power")) strength = *s;
}

void Adapter::ApplyClassStats(UObject* willie, const ClassSheet& sheet, ClassTracks& tracks) {
    if (!willie) return;
    if (tracks.who != willie) {
        // A new fighter. The hands' weapons outlive the last one, so they go back first.
        ApplyPiecePower(nullptr, 1.0, tracks.handR); ApplyPiecePower(nullptr, 1.0, tracks.handL);
        LightenHeld(nullptr, tracks);
        const bool logged = tracks.loggedMissing, lighten = tracks.lightenHeld;
        tracks = ClassTracks{};
        tracks.who = willie; tracks.loggedMissing = logged; tracks.lightenHeld = lighten;
    }
    UObject** const handR = Field<UObject*>(willie, "Weapon R");
    UObject** const handL = Field<UObject*>(willie, "Weapon L");
    NoteClassKick(willie, sheet.kick);
    ApplyPiecePower(ObjectIn(handR), sheet.knockback, tracks.handR);
    ApplyPiecePower(ObjectIn(handL), sheet.knockback, tracks.handL);
    UObject* const held = sheet.grappler ? HeldFighterMesh(willie) : nullptr;
    tracks.holding = held != nullptr;
    if (tracks.lightenHeld || tracks.heldMesh) LightenHeld(tracks.lightenHeld ? held : nullptr, tracks);
    double* const gameMass = Field<double>(willie, "Mass Scale (Set in BP)");
    // Three seconds on, what it came to: if this reads like a plain fighter, something undid the class's weight.
    if (tracks.massCheckIn > 0 && --tracks.massCheckIn == 0) {
        UObject* const mesh = MeshOf(willie);
        if (mesh && ResolveBones(mesh)) {
            Call g(mesh, "GetMassScale");
            if (g.valid() && g.setName("BoneName", bones_[0]).invoke()) HSM_LOG("classes: weight check: %s scale %.3f (class x%.2f, game's %.3f)", boneNames_[0].c_str(), g.get<float>("ReturnValue"), sheet.mass, gameMass ? *gameMass : 0.0);
        }
    }
    double* const run = Field<double>(willie, "Running Speed Rate");
    float* const walk = Field<float>(willie, "Walk Speed Rate Run");
    double* const strength = Field<double>(willie, "Muscle Power");
    double* const gripR = Field<double>(willie, "R Grab Force Limit");
    double* const gripL = Field<double>(willie, "L Grab Force Limit");
    double* const hands = Field<double>(willie, "Hands Rigidity (Gauntlets)");
    if (!tracks.loggedMissing && !(run && walk && strength && gripR && gripL && hands)) {
        tracks.loggedMissing = true;
        HSM_LOG("classes: fields missing on %s: run %d walk %d strength %d grip %d/%d hands %d", ObjectName(willie).c_str(), run != nullptr, walk != nullptr, strength != nullptr, gripR != nullptr, gripL != nullptr, hands != nullptr);
    }
    if (run) *run = tracks.run.Next(*run, sheet.run);
    if (walk) *walk = float(tracks.walk.Next(*walk, sheet.walk));
    if (strength) *strength = tracks.strength.Next(*strength, 1.0);   // only read: for the base stat check. It drives a severed body and nothing else
    if (gripR) *gripR = tracks.gripR.Next(*gripR, sheet.grip);
    if (gripL) *gripL = tracks.gripL.Next(*gripL, sheet.grip);
    if (hands) *hands = tracks.hands.Next(*hands, sheet.hands);
    // Recovery: build 26568321 heals Health and each body part a little every frame (Willie_BP ReceiveTick) and has no rate of
    // its own left to scale (nothing reads Regen Rate), so each one's rise since the last look is scaled instead.
    for (size_t i = 0; i < tracks.recoverLast.size(); ++i) {
        double* const v = Field<double>(willie, i == 0 ? "Health" : i <= 7 ? kPartHealth[i - 1] : i == 8 ? "Neck Health" : "Back Health");
        if (!v) continue;
        if (tracks.recoverLast[i] >= 0.0) *v = ClassRecoveryNext(tracks.recoverLast[i], *v, sheet.recovery);
        tracks.recoverLast[i] = *v;
    }
    if (double* const stamina = Field<double>(willie, "Stamina")) {
        const double* const health = Field<double>(willie, "Health");
        if (tracks.staminaLast >= 0.0) *stamina = ClassStaminaNext(tracks.staminaLast, *stamina, ClassEnduranceNow(sheet, health ? *health : 100.0));
        tracks.staminaLast = *stamina;
    }
    if (sheet.quickKicks) SetBool(willie, "Kick Cooldown", false);
    // Bone Snapping is what the game multiplies a hit by before asking whether a bone gives (Willie_BP Get Damage), so sturdier bones
    // divide it. No Dislocation is held every frame (HoldNoDislocation).
    if (double* const snap = Field<double>(willie, "Bone Snapping")) *snap = tracks.bones.Next(*snap, 1.0 / sheet.bones);
}

// A class's kick. Build 26568321 has no foot weapons: a body hit is the struck fighter's own Deal Complex Damage with Kick
// Power 1, so Claims scales that call's Kick Power while the striker's leg is out (ClassKickNow). Kept per fighter, by the
// class tick; an entry not refreshed for a second is stale (the class was switched off, or the fighter is gone).
static double ClassClockMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void Adapter::NoteClassKick(UObject* willie, double kick) {
    const double now = ClassClockMs();
    std::erase_if(classKicks_, [&](const ClassKick& k) { return k.who == willie || now - k.atMs > 1000.0; });
    if (kick != 1.0) classKicks_.push_back({willie, ObjectIndex(willie), kick, now});
}

double Adapter::ClassKickNow(UObject* fighter) {
    for (const ClassKick& k : classKicks_) {
        if (k.who != fighter || ObjectAt(k.index) != fighter || ClassClockMs() - k.atMs > 1000.0) continue;
        bool right = false, left = false;
        GetBool(fighter, "Kicking  R", right); GetBool(fighter, "Kicking  L", left);   // the game's own spelling, two spaces
        return right || left ? k.kick : 1.0;
    }
    return 1.0;
}

// The forced build on a live fighter: the game read the save's Weight at BeginPlay (Muscle Rate, UserConstructionScript)
// and set the mass scale from it 0.2 s later (Willie_BP: SetAllMassScale(1..1.25 over the Muscle Rate)); worn armour and
// held weapons then added their weight per bone, scaled by that same "Mass Scale (Set in BP)" (Add and Remove Weapon
// Weights). So every body's mass scale is multiplied by new/old, which keeps the armour's share. Before the 0.2 s set
// (mass scale still 0) only the Muscle Rate and the passport change, and the game builds the mass from them.
void Adapter::ApplyBuildLive(UObject* willie) {
    if (!willie || !buildOn_) return;
    bool zombie = false;
    if (GetBool(willie, "Is Zombie?", zombie) && zombie) return;
    UObject* st = FindObject(kPassportStruct, "UserDefinedStruct");
    FProperty* passport = FindProperty(ClassOf(willie), "Character Passport");
    FProperty* w = st ? FindPropertyPrefix(st, "Weight_") : nullptr;
    double* rate = Field<double>(willie, "Muscle Rate");
    double* mass = Field<double>(willie, "Mass Scale (Set in BP)");
    const std::string name = ObjectName(willie);
    if (!passport || !w || PropertySize(w) != sizeof(double) || !rate || !mass) {
        HSM_LOG("adapter: %s live build not set (passport %d, Weight %d, Muscle Rate %d, mass scale %d)", name.c_str(), passport != nullptr,
                w != nullptr, rate != nullptr, mass != nullptr);
        return;
    }
    uint8_t* at = reinterpret_cast<uint8_t*>(willie) + PropertyOffset(passport) + PropertyOffset(w);
    double own = 0;
    std::memcpy(&own, at, sizeof own);
    const double want = BuildWeight(own, buildWeight_, true);
    const double oldRate = *rate, oldMass = *mass, newMass = MassScaleFor(want);
    std::memcpy(at, &want, sizeof want);
    *rate = want;
    int bodies = 0;
    UObject* mesh = MeshOf(willie);
    if (std::isfinite(oldMass) && oldMass > 0.0 && mesh && ResolveBones(mesh)) {
        const double k = newMass / oldMass;
        for (const FName& bone : bones_) {
            Call g(mesh, "GetMassScale");
            if (!g.valid() || !g.setName("BoneName", bone).invoke()) continue;
            const float s = g.get<float>("ReturnValue");
            if (!std::isfinite(s) || s <= 0.f) continue;
            Call set(mesh, "SetMassScale");
            if (set.valid() && set.setName("BoneName", bone).set<float>("InMassScale", float(s * k)).invoke()) ++bodies;
        }
        *mass = newMass;
    }
    HSM_LOG("adapter: %s live build forced (Weight %.3f -> %.3f, Muscle Rate %.3f, tier %d, mass x%.2f -> x%.2f on %d bodies, grip x%.2f)",
            name.c_str(), own, want, oldRate, buildTier_, oldMass, newMass, bodies, GripScaleFor(want));
}

// #36 evidence: how the spawned fighter's head is set up (Face Type, the passport's Weight, the head material's
// 'Body Hidden' scalar: 1 hides the body texture on the head/neck), to read against a screenshot.
static void LogAppearance(UObject* w) {
    const int32_t* face = Field<int32_t>(w, "Face Type");
    double weight = -1;
    if (FProperty* passport = FindProperty(ClassOf(w), "Character Passport"))
        if (UObject* st = FindObject(kPassportStruct, "UserDefinedStruct"))
            if (FProperty* wp = FindPropertyPrefix(st, "Weight_"); wp && PropertySize(wp) == sizeof(double))
                std::memcpy(&weight, reinterpret_cast<uint8_t*>(w) + PropertyOffset(passport) + PropertyOffset(wp), sizeof weight);
    float hidden = -1;
    UObject* const* head = Field<UObject*>(w, "Head Material");
    if (head && *head) {
        Call get(*head, "K2_GetScalarParameterValue");
        get.setName("ParameterName", MakeName("Body Hidden"));
        if (get.valid() && get.invoke()) hidden = get.get<float>("ReturnValue");
    }
    HSM_LOG("adapter: %s appearance: Face Type %d, Weight %.3f, head 'Body Hidden' %.2f", ObjectName(w).c_str(), face ? int(*face) : -1, weight,
            double(hidden));
}

UObject* Adapter::SpawnFighter(const SpawnOptions& o) {
    const auto t0 = std::chrono::steady_clock::now();   // the line below says what the spawn took (round restarts: one a frame)
    UClass* willie = FindClass(o.fighterClass ? o.fighterClass : kWillieClass);   // Zombies' bots: the zombie class (match/hsm_fighter_class.h)
    if (!willie && FighterClassPath(o.fighterClass)) {
        // Infection on an arena map: nothing there references the zombie Willie yet (pre24 tester feedback); a class's Body the same (#3780).
        willie = LoadClassBlocking(FighterClassPath(o.fighterClass));
        HSM_LOG("adapter: %s %s", o.fighterClass, willie ? "loaded" : "could not be loaded; spawning the stock fighter");
        if (!willie) willie = FindClass(kWillieClass);
    }
    UClass* aiCtrl = o.brain && !o.stockBrain ? FindClass("AIController") : nullptr;
    if (!willie || (o.brain && !o.stockBrain && !aiCtrl)) { HSM_LOG("adapter: spawn classes missing"); return nullptr; }
    double rad = o.yawDeg * 0.017453292519943295;
    FTransform t; t.rotation = {0, 0, std::sin(rad / 2), std::cos(rad / 2)}; t.translation = o.at;
    Call begin(statics_, "BeginDeferredActorSpawnFromClass");
    begin.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("ActorClass", willie).set("SpawnTransform", t)
         .set<uint8_t>("CollisionHandlingOverride", 2).set<UObject*>("Owner", nullptr).set<uint8_t>("TransformScaleMethod", 1);
    UObject* w = begin.invoke() ? begin.get<UObject*>("ReturnValue") : nullptr;
    if (!w) { HSM_LOG("adapter: BeginDeferredActorSpawnFromClass failed"); return nullptr; }
    double height = 0.5;
    CopyPassport(w, o, height);
    if (int32_t* team = Field<int32_t>(w, "Team Int")) *team = o.teamInt;
    if (!o.stockBrain) {
        if (UClass** cls = Field<UClass*>(w, "AIControllerClass")) *cls = aiCtrl;
        if (uint8_t* ap = Field<uint8_t>(w, "AutoPossessAI")) *ap = o.brain ? 3 : 0;   // EAutoPossessAI PlacedInWorldOrSpawned / Disabled
    }
    // Same height mapping as the stock spawner: lift 0..10 cm and scale 0.875..1. The game's own map is
    // MapRangeUnclamped, so a height past 1.0 (the Juggernaut's INI scale, match/hsm_roles.h) rides the same line: 3.8 -> 1.35.
    height = std::clamp(height, 0.0, hsm::kMaxSpawnHeight);
    t.translation.z += 10.0 * height;
    double sc = 0.875 + 0.125 * height; t.scale = {sc, sc, sc};
    if (height > 1.0 && !heightLogged_) {   // once: a fighter built past the stock cap, the tester's evidence
        heightLogged_ = true;
        HSM_LOG("adapter: spawned a fighter at height %.2f (scale %.3f)", height, sc);
    }
    // A career Brawl or Blossfechten fight: the stock spawner's kit flags, on every fighter as the stock spawner does
    // (session/hsm_career.h CareerSpawnKitFor); the fighter's BeginPlay leaves the weapons off by them.
    const hsm::CareerSpawnKit kit = hsm::CareerSpawnKitFor(FreeModeActive(), CareerCombatMode());
    // The lobby's Blossfechten scenario (match/hsm_scenarios.h, SetBlossfechten): the career fight's flag, on every body. A
    // bare body (Brawl, Tag, the Brawling scenario, a hider) stays bare.
    const bool lobbyBloss = blossfechten_ && !kit.pants && !kit.blossfechten && !bare_ && !o.bare;
    if ((kit.pants && !SetBool(w, "Spawn in Pants", true)) || ((kit.blossfechten || lobbyBloss) && !SetBool(w, "Blossfechten Gear", true)))
        HSM_LOG("adapter: the fight's %s kit could not be set on the fighter (field missing)", kit.pants ? "Brawl" : "Blossfechten");
    else if (kit.pants || kit.blossfechten)   // a few fighters a fight: each one is the tester's evidence
        HSM_LOG("adapter: a career %s: this fighter starts %s", kit.pants ? "Brawl" : "Blossfechten", kit.pants ? "in pants, no weapons" : "in training gear");
    else if (lobbyBloss)
        HSM_LOG("adapter: the lobby's Blossfechten scenario: this %s starts with Blossfechten Gear (no armour, right hand only)", o.stockBrain ? "bot" : o.brain ? "fighter" : "puppet");
    Call finish(statics_, "FinishSpawningActor");
    finish.set<UObject*>("Actor", w).set("SpawnTransform", t).set<uint8_t>("TransformScaleMethod", 1);
    UObject* done = finish.invoke() ? finish.get<UObject*>("ReturnValue") : nullptr;
    if (!done) { HSM_LOG("adapter: FinishSpawningActor failed"); return nullptr; }
    if (o.brain && !o.stockBrain) {
        UObject* ctrl = ControllerOf(done);
        if (!ctrl) HSM_LOG("adapter: spawned fighter has no controller");
        else SetBool(ctrl, "bSetControlRotationFromPawnOrientation", false);   // aim comes from the remote player
    }
    HSM_LOG("adapter: spawned %s at (%.0f, %.0f, %.0f)%s in %.1f ms", o.stockBrain ? "bot" : o.brain ? "fighter" : "puppet", o.at.x, o.at.y, o.at.z,
            o.blob || o.passport ? "" : " with default loadout", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    LogAppearance(done);
    return done;
}

UObject* Adapter::ControllerOf(UObject* pawn) {
    Call c(pawn, "GetController");
    return c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
}

void Adapter::KeepRemoteFighter(UObject* willie, float yawDeg, float pitchDeg) {
    SetBool(willie, "Player", true);   // Willie computes Player once from local player 0/1; mod fighters are players too
    // No lock-on here (sync audit item 18): it reads the host's Camera Lock On and writes its own SetControlRotation over
    // the client's sent one (Willie_BP.cpp:16529, 16549). The client's camera is its own.
    if (double* lock = Field<double>(willie, "Lock on Strength")) *lock = 0.0;
    game::RefreshDamageCache(willie);   // its cached damage rate was set before that (gameplay/damage_pin.h)
    UObject* ctrl = nullptr;
    if (lean_) if (UObject** c = Field<UObject*>(willie, "Controller")) ctrl = *c;   // the pawn's own field: no GetController call
    if (!ctrl) ctrl = ControllerOf(willie);
    if (!ctrl) return;
    if (lean_) {
        // The rotation stays once set (hsm_drivelean.h ControlRotationGate); the table forgets fighters long gone.
        if (rotationGate_.size() > 32) rotationGate_.clear();
        const double nowMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (!rotationGate_[willie].Needed(ctrl, yawDeg, pitchDeg, nowMs)) return;
    }
    Call(ctrl, "SetControlRotation").set("NewRotation", FRotator{pitchDeg, yawDeg, 0}).invoke();
}

bool Adapter::EnsureBrain(UObject* willie) {
    if (!willie) return false;
    if (ControllerOf(willie)) return true;
    UClass* aiCtrl = FindClass("AIController");
    if (UClass** cls = Field<UClass*>(willie, "AIControllerClass"); cls && aiCtrl) *cls = aiCtrl;
    Call(willie, "SpawnDefaultController").invoke();
    UObject* ctrl = ControllerOf(willie);
    if (ctrl) SetBool(ctrl, "bSetControlRotationFromPawnOrientation", false);   // aim comes from the remote player
    HSM_LOG("adapter: %s %s a controller for the hand-off", ObjectName(willie).c_str(), ctrl ? "got" : "could not get");
    return ctrl != nullptr;
}

// The game's mouse look scale (GI_Settings: Willie_BP.cpp:11407, 11542 multiply the mouse axes by it, Y also by the
// invert). Host physics: a client's mouse axes go out multiplied by its own, and the host divides its own back out
// (sync audit item 16).
bool Adapter::MouseLook(float& sensitivity, bool& invert) {
    UObject* gi = GameInstance();
    double* sens = gi ? Field<double>(gi, "Mouse Sensitivity") : nullptr;
    if (!sens || !std::isfinite(*sens)) return false;
    sensitivity = float(*sens);
    invert = false;
    GetBool(gi, "Invert Mouse", invert);
    return true;
}

// Willie_BP ReceiveTick (Willie_BP.cpp:24450 in build 26568321): FInterpTo(Look Sensiticity, guarding ? 0.25 : 1, dt,
// guarding ? 0 : 5), where guarding is Combat Stance or either hand active; an FInterpTo at speed 0 is the target at once.
std::vector<UObject*> Adapter::StuckTargets(UObject* willie) {
    std::vector<UObject*> out;
    if (!willie) return out;
    for (const char* hand : {"Weapon R", "Weapon L"}) {
        UObject* weapon = ObjectIn(Field<UObject*>(willie, hand));
        if (!weapon || !StillValid(weapon, ObjectIndex(weapon))) continue;
        const auto* arr = Field<FObjArray>(weapon, "Stuck Constraints Array");
        if (!arr || !arr->data || arr->num <= 0 || arr->num > 256) continue;
        for (int32_t i = 0; i < arr->num; ++i) {
            UObject* k = arr->data[i];
            if (!k || !StillValid(k, ObjectIndex(k))) continue;
            bool on = false;
            UObject** hit = Field<UObject*>(k, "Hit Actor");
            if (hit && *hit && GetBool(k, "Activate Constraint", on) && on && std::find(out.begin(), out.end(), *hit) == out.end())
                out.push_back(*hit);
        }
    }
    return out;
}

void Adapter::TickLookSensitivity(UObject* willie, float dt) {
    double* sens = willie ? Field<double>(willie, "Look Sensiticity") : nullptr;
    if (!sens) return;
    bool stance = false, right = false, left = false;
    GetBool(willie, "Combat Stance", stance); GetBool(willie, "R Hand Active", right); GetBool(willie, "L Hand Active", left);
    const bool guarding = stance || right || left;
    const double target = guarding ? 0.25 : 1.0;
    if (!std::isfinite(*sens) || guarding) { *sens = target; return; }
    const double step = std::clamp(double(dt) * 5.0, 0.0, 1.0);
    *sens += (target - *sens) * step;
    if (std::fabs(target - *sens) < 1e-4) *sens = target;
}

// Every fighter with Player set points player 0's audio listener at its own head once (a DoOnce, Willie_BP.cpp:19304-
// 19317), so under host physics each client's fighter took the host's ears (sync audit item 17). Points it back.
void Adapter::KeepAudioListener(UObject* mine) {
    UObject* ctrl = ControllerOf(mine);
    UObject** cam = Field<UObject*>(mine, "First Person Camera");
    if (ctrl && cam && *cam) Call(ctrl, "SetAudioListenerAttenuationOverride").set<UObject*>("AttachToComponent", *cam).invoke();   // location left zero, as the game's
}

void Adapter::DestroyActor(UObject* actor) {
    if (!actor) return;
    Call(actor, "K2_DestroyActor").invoke();
    static bool reported = false;   // the in-game proof that AllWillies can tell destroyed fighters by their flag
    if (!reported) { reported = true; HSM_LOG("adapter: a destroyed actor is %smarked as garbage", IsGarbage(actor) ? "" : "NOT "); }
}

// Each object is asked its own class's question: AActor::IsActorBeingDestroyed for an actor, UActorComponent::IsBeingDestroyed
// for a component, nothing for anything else. Neither thunk checks its class (shipping ProcessEvent does not either): the
// actor's reads byte 0x5D, which on a component is bit 40 of its ComponentTags array pointer, so a tagged mesh read as
// "being destroyed" on one machine and not on the other (docs/TWO_PLAYER_TEST_5.md section 1).
bool Adapter::BeingDestroyed(UObject* o) {
    static UClass* actorClass = nullptr;
    static UClass* componentClass = nullptr;
    static UFunction* actorFn = nullptr;
    static UFunction* componentFn = nullptr;
    // Prepared once (native classes, they outlive every level): this runs for each carried actor of each fighter every frame
    // (StillValid), and a Call looks its function and parameter up by name on every use.
    static PreparedCall actorCall, componentCall;
    if (!actorFn && (actorClass = FindClass("Actor"))) {
        actorFn = FindFunction(actorClass, "IsActorBeingDestroyed");
        if (actorFn) actorCall = PreparedCall(actorClass, "IsActorBeingDestroyed", {"ReturnValue"});
    }
    if (!componentFn && (componentClass = FindClass("ActorComponent"))) {
        componentFn = FindFunction(componentClass, "IsBeingDestroyed");
        if (componentFn) componentCall = PreparedCall(componentClass, "IsBeingDestroyed", {"ReturnValue"});
    }
    if (!o) return false;
    PreparedCall* pc = actorFn && actorCall.valid() && IsA(o, actorClass) ? &actorCall
                     : componentFn && componentCall.valid() && IsA(o, componentClass) ? &componentCall : nullptr;
    if (!pc) return false;
    return pc->invoke(o) && pc->take<bool>(0);
}

bool Adapter::StillValid(UObject* o, int32_t index) const {
    if (!o || index < 0 || ObjectAt(index) != o) return false;
    return !destroyAware_ || (!IsGarbage(o) && !BeingDestroyed(o));
}

// What a fighter carries: its held and sheathed weapons, quiver, feet and fists, and every actor attached to it (armour). The
// weapons are actors of their own and are not owned by the fighter; the list holds no duplicates and may hold other fighters.
std::vector<UObject*> Adapter::CarriedActors(UObject* willie) {
    std::vector<UObject*> carried;
    for (const char* f : {"Weapon R", "Weapon L", "Attached Bolt Quiver"})
        if (UObject* o = ObjectIn(Field<UObject*>(willie, f))) carried.push_back(o);
    // Also the fists of a cut-off upper body and its sheathed weapons: actors of their own, constrained to the body, not
    // attached (Willie_BP.cpp:27831; build 26568321 spawns no feet). A slot variable can outlive its weapon's sheath, so a weapon
    // is taken only while its "Parent Actors" still lists this fighter.
    for (const char* f : {"Sapwned R Hand Weapon Upper Body", "Sapwned L Hand Weapon Upper Body", "Weapon Slot R 1", "Weapon Slot R 2", "Weapon Slot Back", "Weapon Slot L 1", "Weapon Slot L 2"})
        if (UObject* o = ObjectIn(Field<UObject*>(willie, f)))
            if (HasWeaponParent(WeaponParents(o), willie)) carried.push_back(o);
    Call att(willie, "GetAttachedActors");
    att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", true);
    if (att.invoke())
        if (FObjArray* arr = static_cast<FObjArray*>(att.paramPtr("OutActors")); arr && arr->num > 0 && arr->num <= 256)
            for (int32_t i = 0; i < arr->num; ++i) carried.push_back(arr->data[i]);
    std::sort(carried.begin(), carried.end());
    carried.erase(std::unique(carried.begin(), carried.end()), carried.end());
    return carried;
}

UObject* Adapter::WeaponHolder(UObject* weapon) { return weapon ? LastWeaponParent(WeaponParents(weapon)) : nullptr; }
bool Adapter::WeaponHeldBy(UObject* weapon, UObject* who) { return weapon && HasWeaponParent(WeaponParents(weapon), who); }

bool Adapter::StopHair(UObject* willie, bool destroy) {
    UObject** p = Field<UObject*>(willie, "Hair");
    UObject* hair = p ? *p : nullptr;
    if (!hair || IsGarbage(hair) || BeingDestroyed(hair)) return false;   // none, or already going: the game's Destroy Hair skips it too
    Call off(hair, "SetEnableSimulation");
    // GroomComponent::SetEnableSimulation(bool bInEnableSimulation). The call's buffer starts zeroed, so it is false even if a
    // build renames the parameter; set it by name where it is there.
    if (bool* on = static_cast<bool*>(off.paramPtr("bInEnableSimulation"))) *on = false;
    const bool stopped = off.valid() && off.invoke();
    if (destroy) Call(hair, "K2_DestroyComponent").invoke();
    HSM_LOG("adapter: hair of %s simulation %s%s", ObjectName(willie).c_str(), stopped ? "off" : "NOT turned off", destroy ? ", destroyed" : "");
    return true;
}

int Adapter::PauseHair(UObject* willie) {
    UObject** p = Field<UObject*>(willie, "Hair");
    UObject* hair = p ? *p : nullptr;
    if (!hair || IsGarbage(hair) || BeingDestroyed(hair)) return 0;
    if (!niagaraClassLooked_) {
        niagaraClassLooked_ = true;
        niagaraClass_ = FindClass("NiagaraComponent");
        HSM_LOG("adapter: Niagara component class %s (hair_pause_first %s)", niagaraClass_ ? "ok" : "MISSING",
                niagaraClass_ ? "can pause the hair simulation" : "falls back to hiding first");
    }
    if (!niagaraClass_) return 0;
    // UGroomComponent attaches one Niagara component per simulated hair group to itself.
    Call kids(hair, "GetChildrenComponents");
    kids.set<bool>("bIncludeAllDescendants", true);
    if (!kids.invoke()) return 0;
    void* const value = kids.paramPtr("Children");
    const FObjArray* arr = static_cast<const FObjArray*>(value);
    struct Release {   // the engine filled the array: its own ClearValue releases it, on every way out
        Call& call; void* value;
        ~Release() { if (FProperty* prop = FindProperty(call.function(), "Children"); prop && value) ClearPropertyValue(prop, value); }
    } release{kids, value};
    if (!arr || !arr->data || arr->num <= 0 || arr->num > 64) return 0;
    int paused = 0;
    for (int32_t i = 0; i < arr->num; ++i) {
        UObject* sim = arr->data[i];
        if (!sim || IsGarbage(sim) || BeingDestroyed(sim) || !IsA(sim, niagaraClass_)) continue;
        Call pause(sim, "SetPaused");
        if (!pause.valid()) continue;
        if (bool* on = static_cast<bool*>(pause.paramPtr("bInPaused"))) *on = true;
        else continue;   // a renamed parameter: the zeroed buffer would unpause it
        if (!pause.invoke()) continue;
        Call check(sim, "IsPaused");
        if (check.valid() && check.invoke() && check.get<bool>("ReturnValue")) ++paused;
    }
    return paused;
}

bool Adapter::IsParked(UObject* willie) const {
    for (const Parked& pk : parked_) if (pk.willie == willie) return true;
    return false;
}

// The groom component, destroyed on its own once its simulation has been off for kHairSettleTicks frames.
void Adapter::DestroySettledHair(UObject* willie) {
    UObject** p = Field<UObject*>(willie, "Hair");
    UObject* hair = p ? *p : nullptr;
    if (!hair || IsGarbage(hair) || BeingDestroyed(hair)) return;
    Call(hair, "K2_DestroyComponent").invoke();
}

namespace {
double NowMsLocal() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
constexpr int kPaintQuarantinePollTicks = 30; // retry an unknown queue twice a second after it enters quarantine
}

// HasAnyTasksQueuedUp on the fighter's VertexPaintDetectionComponent (REVERSE_ENGINEERING.md: check it before changing
// a painted mesh). Absent means GetComponentByClass succeeded and returned no component, so there is no queue on this
// fighter. Unknown is a failed call. Unavailable is missing reflection and cannot be treated as idle.
hsm::PaintQueueState Adapter::PaintTasksQueued(UObject* willie) {
    if (!paintClassLooked_) {
        paintClassLooked_ = true;
        paintClass_ = FindClass("VertexPaintDetectionComponent");
        HSM_LOG("adapter: paint component class %s (fighters %s for paint tasks before they are destroyed)", paintClass_ ? "ok" : "MISSING",
                paintClass_ ? "wait" : "quarantine");
    }
    if (!paintClass_) return hsm::PaintQueueState::Unavailable;
    Call get(willie, "GetComponentByClass");
    get.set<UClass*>("ComponentClass", paintClass_);
    if (!get.valid() || !get.paramPtr("ReturnValue")) return hsm::PaintQueueState::Unavailable;
    if (!get.invoke()) return hsm::PaintQueueState::Unknown;
    UObject* comp = get.get<UObject*>("ReturnValue");
    if (!comp) return hsm::PaintQueueState::Absent;
    Call busy(comp, "HasAnyTasksQueuedUp");
    if (!busy.valid() || !busy.paramPtr("ReturnValue")) return hsm::PaintQueueState::Unavailable;
    if (!busy.invoke()) return hsm::PaintQueueState::Unknown;
    return busy.get<bool>("ReturnValue") ? hsm::PaintQueueState::Busy : hsm::PaintQueueState::Idle;
}

void Adapter::FinishDestroy(Parked& pk, const char* why, double t0Ms, hsm::PaintQueueState paintState) {
    int destroyed = 0;
    for (auto& [a, i] : pk.carried) {
        if (!StillValid(a, i)) continue;
        DestroyActor(a);
        ++destroyed;
    }
    const std::string name = ObjectName(pk.willie);
    if (StillValid(pk.willie, pk.index)) {
        if (pk.hair) DestroySettledHair(pk.willie);   // the order the game uses: the groom, then the fighter
        DestroyActor(pk.willie);
    }
    HSM_LOG("adapter: destroyed %s and %d carried actor(s) in %.1f ms (%s; paint queue %s)", name.c_str(), destroyed,
            NowMsLocal() - t0Ms, why, hsm::PaintQueueStateName(paintState));
}

void Adapter::DestroyFighter(UObject* willie, int32_t index) {
    if (!StillValid(willie, index)) return;
    for (const Parked& pk : parked_) if (pk.willie == willie && pk.index == index) return;   // already on its way
    const double t0 = NowMsLocal();
    Parked pk;
    pk.willie = willie; pk.index = index; pk.sinceMs = t0;
    UClass* fighter = FindClass(kWillieClass);
    for (UObject* a : CarriedActors(willie)) {
        if (!a || a == willie || IsA(a, fighter)) continue;
        pk.carried.push_back({a, ObjectIndex(a)});
    }
    // hair_settle (crash family 2): the simulation goes off now and the groom goes kHairSettleTicks frames later, so no
    // hair-strands tick already under way reads it freed. 0: off and destroyed in this call, as before.
    if (hairSettle_ && hairHideFirst_) {
        // Hidden now, the simulation off a few frames later (TickDeferredDestroys): a hair tick queued while it was shown has run by then.
        UObject** groom = Field<UObject*>(willie, "Hair");
        UObject* hair = groom ? *groom : nullptr;
        pk.hair = hair && !IsGarbage(hair) && !BeingDestroyed(hair);
        // hair_pause_first: hiding does not stop the simulation; pausing it does, so nothing is mid-read when it goes off.
        if (pk.hair && hairPauseFirst_) pk.pausedSims = PauseHair(willie);
        pk.hideTicks = hsm::HairOffTicks(true, hairPauseFirst_, pk.hair, pk.pausedSims);
        pk.simOff = !pk.hair;
    } else {
        pk.hair = StopHair(willie, !hairSettle_) && hairSettle_;
        pk.simOff = true;
    }
    const hsm::PaintQueueState paint = PaintTasksQueued(willie);
    pk.paintState = paint;
    if (!hsm::ParkOnDestroy(hairSettle_, pk.hair, paint)) { FinishDestroy(pk, "now", t0, paint); return; }
    // The plugin's queued task would run on the freed mesh (#72), the hair's tick on the freed groom: out of sight until
    // both are done (TickDeferredDestroys).
    Call(willie, "SetActorHiddenInGame").set<bool>("bNewHidden", true).invoke();
    Call(willie, "SetActorEnableCollision").set<bool>("bNewActorEnableCollision", false).invoke();
    for (auto& [a, i] : pk.carried) {
        if (!StillValid(a, i)) continue;
        Call(a, "SetActorHiddenInGame").set<bool>("bNewHidden", true).invoke();
        Call(a, "SetActorEnableCollision").set<bool>("bNewActorEnableCollision", false).invoke();
    }
    pk.paintWaited = paint == hsm::PaintQueueState::Busy;
    if (paint == hsm::PaintQueueState::Busy)   // the hair-only park is a few frames on every destroy: its line is the destroy's own ("hair settled")
        HSM_LOG("adapter: %s has paint tasks queued; parked out of sight until they are done (%zu carried actor(s))",
                ObjectName(willie).c_str(), pk.carried.size());
    else if (paint == hsm::PaintQueueState::Unknown)
        HSM_LOG("adapter: %s paint queue is unknown; parked out of sight until an idle reading is confirmed (%zu carried actor(s))",
                ObjectName(willie).c_str(), pk.carried.size());
    else if (paint == hsm::PaintQueueState::Unavailable)
        HSM_LOG("adapter: %s paint queue reflection is unavailable; parked out of sight in quarantine (%zu carried actor(s))",
                ObjectName(willie).c_str(), pk.carried.size());
    parked_.push_back(std::move(pk));
}

void Adapter::TickDeferredDestroys() {
    const double now = NowMsLocal();
    for (auto it = parked_.begin(); it != parked_.end();) {
        Parked& pk = *it;
        if (!StillValid(pk.willie, pk.index)) { it = parked_.erase(it); continue; }   // gone with the level
        // Missing paint reflection cannot become a safe queue read by polling it every frame. The fighter stays hidden in
        // quarantine, while a transient unknown result continues through ParkTick and may recover on a later read.
        if (pk.paintQuarantined && pk.paintState == hsm::PaintQueueState::Unavailable) { ++it; continue; }
        ++pk.ticks;
        if (pk.paintQuarantined && pk.ticks % kPaintQuarantinePollTicks != 0) { ++it; continue; }
        if (pk.hair && hsm::HairSimOffDue(pk.hideTicks, pk.simOff, pk.ticks)) {
            pk.simOff = true;
            if (!StopHair(pk.willie, false)) pk.hair = false;   // no live groom any more: nothing to wait for
            else if (pk.pausedSims > 0)
                HSM_LOG("adapter: hair_pause_first: %s had %d hair simulation(s) paused %d frames before its hair simulation went off",
                        ObjectName(pk.willie).c_str(), pk.pausedSims, pk.ticks);
            else HSM_LOG("adapter: hair_hide_first: %s was hidden %d frames before its hair simulation went off", ObjectName(pk.willie).c_str(), pk.ticks);
        }
        const hsm::ParkStep step = hsm::ParkTick(hairSettle_, pk.hair, pk.ticks, now - pk.sinceMs, pk.hideTicks, [&] {
            pk.paintState = PaintTasksQueued(pk.willie);
            pk.paintWaited = pk.paintWaited || pk.paintState == hsm::PaintQueueState::Busy;
            return pk.paintState;
        });
        if (step == hsm::ParkStep::Wait) { ++it; continue; }
        if (step == hsm::ParkStep::Quarantine) {
            if (!pk.paintQuarantined) {
                pk.paintQuarantined = true;
                HSM_LOG("adapter: %s reached a paint cleanup bound; keeping it quarantined (terminal paint queue %s)",
                        ObjectName(pk.willie).c_str(), hsm::PaintQueueStateName(pk.paintState));
            }
            ++it;
            continue;
        }
        const char* why = step == hsm::ParkStep::TimedOut
                              ? "parked; paint queue safe after the wait bound"
                              : pk.paintWaited ? "parked until its paint tasks were done" : "hair settled";
        FinishDestroy(pk, why, pk.sinceMs, pk.paintState);
        it = parked_.erase(it);
    }
}

FVector Adapter::ActorLocation(UObject* actor) {
    Call c(actor, "K2_GetActorLocation");
    return c.invoke() ? c.get<FVector>("ReturnValue") : FVector{};
}

double Adapter::ActorYaw(UObject* actor) {
    Call c(actor, "K2_GetActorRotation");
    return c.invoke() ? c.get<FRotator>("ReturnValue").yaw : 0.0;
}

// GameplayStatics::GetTimeSeconds: a double in UE5 (a float before); read as whichever the function declares.
double Adapter::WorldSeconds() {
    if (!statics_ || !world_) return -1;
    Call c(statics_, "GetTimeSeconds");
    c.set<UObject*>("WorldContextObject", worldctx::For(world_));
    FProperty* rv = c.valid() ? FindProperty(c.function(), "ReturnValue") : nullptr;
    if (!rv || !c.invoke()) return -1;
    if (PropertySize(rv) == int32_t(sizeof(double))) return c.get<double>("ReturnValue");
    if (PropertySize(rv) == int32_t(sizeof(float))) return double(c.get<float>("ReturnValue"));
    return -1;
}

std::vector<FVector> Adapter::SpawnCandidates(std::vector<int>* rows) {
    std::vector<FVector> out;
    if (rows) rows->clear();
    const bool layout = cryptslayout::Active();   // a shared Crypts map: only its rooms' spawn points
    for (UObject* a : FindInstances(kSpawnerClass)) {
        if (IsGarbage(a) || BeingDestroyed(a)) continue;
        if (layout && !cryptslayout::InLayout(OuterOf(a))) continue;
        const FVector v = ActorLocation(a);
        if (std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z) <= 1.0) continue;   // (0,0,0): destroyed, its root gone
        out.push_back(v);
        if (rows) rows->push_back(layout ? cryptslayout::RowOfLevel(OuterOf(a)) : -1);
    }
    return out;
}

std::vector<Adapter::ActorBox> Adapter::BridgeBoards() {
    std::vector<ActorBox> out;
    for (UObject* a : FindInstances(kBridgeBoardClass)) {
        if (IsGarbage(a) || BeingDestroyed(a)) continue;
        Call c(a, "GetActorBounds");
        c.set<bool>("bOnlyCollidingComponents", false).set<bool>("bIncludeFromChildActors", false);
        if (!c.invoke()) continue;
        out.push_back({c.get<FVector>("Origin"), c.get<FVector>("BoxExtent")});
    }
    return out;
}

// An actor of the loaded level a fallback may read: not being destroyed, a finite place (a destroyed one reads (0,0,0)).
static bool LevelActorAt(UObject* a, FVector& v, Adapter& ad) {
    if (IsGarbage(a) || Adapter::BeingDestroyed(a)) return false;
    v = ad.ActorLocation(a);
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z) > 1.0;
}

// role=server spawn anchor fallbacks (hsm_spawn_anchor.h): the level's PlayerStart actors.
std::vector<FVector> Adapter::PlayerStarts() {
    std::vector<FVector> out;
    for (UObject* a : FindInstances("PlayerStart")) {
        FVector v;
        if (LevelActorAt(a, v, *this)) out.push_back(v);
    }
    return out;
}

// A point on the navmesh: the level's origin projected onto it, else the middle of each NavMeshBoundsVolume (the nearest to
// the origin first) projected. The query box is wide: a map need not have its walkable floor at the origin.
bool Adapter::NavigablePoint(FVector& out) {
    UObject* nav = NavigationSystem();
    if (!nav || !world_) return false;
    std::vector<FVector> aims{FVector{}};
    for (UObject* a : FindInstances("NavMeshBoundsVolume")) {
        FVector v;
        if (LevelActorAt(a, v, *this)) aims.push_back(v);
    }
    std::sort(aims.begin() + 1, aims.end(), [](const FVector& l, const FVector& r) { return std::hypot(l.x, l.y) < std::hypot(r.x, r.y); });
    if (aims.size() > 9) aims.resize(9);
    for (const FVector& aim : aims) {
        Call c(nav, "K2_ProjectPointToNavigation");
        c.set<UObject*>("WorldContextObject", worldctx::For(world_)).set("Point", aim).set("QueryExtent", FVector{5000, 5000, 10000})
         .set<UObject*>("NavData", nullptr).set<UObject*>("FilterClass", nullptr);
        if (!c.invoke() || !c.get<bool>("ReturnValue")) continue;
        const FVector v = c.get<FVector>("ProjectedLocation");
        if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) { out = v; return true; }
    }
    return false;
}

// The last resort: the floor a downward trace finds under one of the level's static meshes, those nearest the origin first.
bool Adapter::StaticMeshFloor(const std::vector<UObject*>& ignore, FVector& out) {
    std::vector<FVector> at;
    for (UObject* a : FindInstances("StaticMeshActor")) {
        FVector v;
        if (LevelActorAt(a, v, *this)) at.push_back(v);
    }
    std::sort(at.begin(), at.end(), [](const FVector& l, const FVector& r) { return std::hypot(l.x, l.y) < std::hypot(r.x, r.y); });
    if (at.size() > 48) at.resize(48);
    for (const FVector& v : at)
        for (double lift : {0.0, 500.0}) {   // a floor slab's origin is at, or up to a few metres under, its top
            double z;
            if (FloorZ(FVector{v.x, v.y, v.z + lift}, ignore, z)) { out = FVector{v.x, v.y, z}; return true; }
        }
    return false;
}

void Adapter::Teleport(UObject* actor, const FVector& to) {
    Call c(actor, "K2_SetActorLocation");
    c.set("NewLocation", to).set<bool>("bSweep", false).set<bool>("bTeleport", true).invoke();
}

void Adapter::NudgeActor(UObject* actor, const FVector& delta) {
    const FVector at = ActorLocation(actor);
    Call c(actor, "K2_SetActorLocation");
    c.set("NewLocation", FVector{at.x + delta.x, at.y + delta.y, at.z + delta.z}).set<bool>("bSweep", false).set<bool>("bTeleport", false).invoke();
}

bool Adapter::BindInputs(UObject* willie) {
    if (!bindings_.empty()) return true;
    UClass* cls = ClassOf(willie);
    for (size_t i = 0; i < kAxisCount; ++i) {
        auto fns = FunctionsWithPrefix(cls, std::string("InpAxisEvt_") + kAxisNames[i] + "_K2Node");
        if (fns.empty()) { HSM_LOG("adapter: no axis event for %s", kAxisNames[i]); continue; }
        axisFn_[i] = fns[0];
        bindings_[fns[0]] = {true, i, false};
    }
    for (size_t i = 0; i < kActionCount; ++i) {
        auto fns = FunctionsWithPrefix(cls, std::string("InpActEvt_") + kActionNames[i] + "_K2Node");
        if (fns.empty()) continue;   // e.g. Guard Left/Right are mapped in config but unused by Willie
        // Each action node compiles to a pressed event and (optionally) a released event with a higher node index.
        std::sort(fns.begin(), fns.end(), [](UFunction* a, UFunction* b) {
            return TrailingNumber(ObjectName(reinterpret_cast<UObject*>(a))) < TrailingNumber(ObjectName(reinterpret_cast<UObject*>(b))); });
        pressFn_[i] = fns[0]; bindings_[fns[0]] = {false, i, true};
        if (fns.size() > 1) { releaseFn_[i] = fns[1]; bindings_[fns[1]] = {false, i, false}; }
    }
    HSM_LOG("adapter: bound %zu input events", bindings_.size());
    return !bindings_.empty();
}

void Adapter::WriteAxisParam(UFunction* fn, void* params, float value) {
    FProperty* p = FindProperty(fn, "AxisValue");
    if (p && params) std::memcpy(static_cast<uint8_t*>(params) + PropertyOffset(p), &value, sizeof value);
}

float Adapter::ReadAxisParam(UFunction* fn, void* params) {
    FProperty* p = FindProperty(fn, "AxisValue");
    if (!p || !params) return 0.f;
    float v; std::memcpy(&v, static_cast<uint8_t*>(params) + PropertyOffset(p), sizeof v);
    return std::isfinite(v) ? v : 0.f;
}

void Adapter::ApplyAxis(UObject* willie, Axis a, float value) {
    if (UFunction* fn = axisFn_[size_t(a)]) Call(willie, fn).set<float>("AxisValue", value).invoke();
}

void Adapter::FireAction(UObject* willie, Action a, bool pressed) {
    UFunction* fn = pressed ? pressFn_[size_t(a)] : releaseFn_[size_t(a)];
    if (fn) Call(willie, fn).invoke();   // FKey parameter left zeroed; Willie's handlers do not read it
}

UObject* Adapter::MeshOf(UObject* willie) {
    UObject** mesh = Field<UObject*>(willie, "Mesh");
    return mesh ? *mesh : nullptr;
}

bool Adapter::AlwaysTickPose(UObject* willie) {
    UObject* mesh = willie ? MeshOf(willie) : nullptr;
    if (!mesh || IsGarbage(mesh)) return false;
    FProperty* p = FindProperty(ClassOf(mesh), "VisibilityBasedAnimTickOption");
    if (!p || PropertySize(p) != 1) return false;
    *(reinterpret_cast<uint8_t*>(mesh) + PropertyOffset(p)) = 0;   // EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones
    return true;
}

bool Adapter::ResolveBones(UObject* mesh) {
    if (bonesResolved_) return true;
    for (const char* b : kBoneCandidates) {
        FName n = MakeName(b);
        Call c(mesh, "GetBoneIndex");
        c.setName("BoneName", n).invoke();
        if (c.get<int32_t>("ReturnValue") >= 0) { bones_.push_back(n); boneNames_.push_back(b); }
    }
    bonesResolved_ = true;
    HSM_LOG("adapter: %zu/%zu body bones present", bones_.size(), sizeof kBoneCandidates / sizeof kBoneCandidates[0]);
    return !bones_.empty();
}

bool Adapter::ReadState(UObject* willie, uint8_t entity, WillieState& out) {
    UObject* mesh = MeshOf(willie);
    if (!mesh || !ResolveBones(mesh)) return false;
    out = WillieState{}; out.entity = entity;
    bool b = false;
    if (GetBool(willie, "DED", b) && b) out.flags |= 1;
    if (GetBool(willie, "Fallen", b) && b) out.flags |= 2;
    if (GetBool(willie, "Headless", b) && b) out.flags |= 4;
    auto d = [&](const char* name) { double* p = Field<double>(willie, name); return p ? float(*p) : 0.f; };
    out.health = d("Health"); out.consciousness = d("Consciousness"); out.stamina = d("Stamina"); out.bleeding = d("Bleeding");
    for (size_t i = 0; i < 7; ++i) out.partHealth[i] = d(kPartHealth[i]);
    out.bodies.reserve(bones_.size());
    for (const FName& bone : bones_) {
        Call c(mesh, "GetSocketTransform");
        c.setName("InSocketName", bone).set<uint8_t>("TransformSpace", 0).invoke();   // RTS_World
        FTransform t = c.get<FTransform>("ReturnValue");
        BodyState s; s.px = float(t.translation.x); s.py = float(t.translation.y); s.pz = float(t.translation.z);
        s.rot = PackQuat(float(t.rotation.x), float(t.rotation.y), float(t.rotation.z), float(t.rotation.w));
        out.bodies.push_back(s);
    }
    return true;
}

bool Adapter::ReadVitals(UObject* willie, uint8_t entity, VitalsMsg& out) {
    double* health = willie ? Field<double>(willie, "Health") : nullptr;
    if (!health) return false;
    out = VitalsMsg{}; out.entity = entity;
    auto d = [&](const char* name) { double* p = Field<double>(willie, name); return p && std::isfinite(*p) ? float(*p) : 0.f; };
    out.health = d("Health"); out.consciousness = d("Consciousness"); out.stamina = d("Stamina"); out.bleeding = d("Bleeding");
    for (size_t i = 0; i < 7; ++i) out.partHealth[i] = d(kPartHealth[i]);
    bool b = false;
    if (GetBool(willie, "DED", b) && b) out.flags |= 1;
    if (GetBool(willie, "Fallen", b) && b) out.flags |= 2;
    if (Field<double>(willie, "Consciousness") && out.consciousness <= 0.f) out.flags |= 4;
    if (GetBool(willie, "Asleep", b) && b) out.flags |= kVitalsFlagAsleep;
    out.neckHealth = d("Neck Health"); out.backHealth = d("Back Health");
    out.severed = ReadSeveredMask(willie);
    // Bit per loose joint, in sync/hsm_gore.h's order: either flag puts that joint on the 'Broken' profile here (Break Arm/Leg,
    // Snap Neck; Dislocate Bone too until build 26737211), and the stand-ins do the same to theirs. A back sets only Back Broken.
    constexpr const char* kLooseJointFields[][2] = {
        { "Arm R Dislocated", nullptr }, { "Arm L Dislocated", nullptr },      { "Leg R Dislocated", "Leg R Broken" },
        { "Leg L Dislocated", "Leg L Broken" }, { "Neck Dislocated", "Neck Snapped" }, { "Spine Dislocated", "Back Broken" },
        { "Arm R Broken", nullptr },     { "Arm L Broken", nullptr } };
    static_assert(std::size(kLooseJointFields) == sync::kGoreJoints, "one row per gore joint bit");
    for (uint32_t j = 0; j < sync::kGoreJoints; ++j)
        for (const char* name : kLooseJointFields[j])
            if (name && GetBool(willie, name, b) && b) out.dislocated |= 1u << j;
    // What other fighters' code reads on this fighter (sync audit items 1, 9, 23, 30; Willie_BP.cpp:400-1310).
    for (size_t i = 0; i < std::size(kStateBoolFields); ++i)
        if (GetBool(willie, kStateBoolFields[i], b) && b) out.state |= uint8_t(1u << i);
    out.weaponSkill = d("Weapon Skill (Temp)"); out.noise = d("Total Noise"); out.noiseAgo = d("Noise Produced Second Ago");
    out.light = d("In Light Meter"); out.exhaustion = d("Exhaustion");
    if (FVector* md = Field<FVector>(willie, "Movement Dislocation")) {
        const double m = std::sqrt(md->x * md->x + md->y * md->y + md->z * md->z);
        out.moveDislocation = std::isfinite(m) ? float(m) : 0.f;
    }
    return true;
}

// The owner's state on its stand-in, for the game code that reads another fighter: bots' target choice (Fallen, Downed,
// Give Up, Asleep, the stance and hand flags), their sight and hearing (both noise values, light, movement, crouch) and the
// voice's gates (Neck Health). The stand-in's tick is blocked, so nothing overwrites them. Build 26568321 has no parry
// roll on the defender's tonus any more, so All Body Tonus stays the rig's.
void Adapter::ApplyStandInVitals(UObject* willie, const VitalsMsg& v) {
    auto put = [&](const char* name, float x) { if (double* p = Field<double>(willie, name)) *p = x; };
    put("Health", v.health); put("Consciousness", v.consciousness); put("Stamina", v.stamina); put("Bleeding", v.bleeding);
    for (size_t i = 0; i < 7; ++i) put(kPartHealth[i], v.partHealth[i]);
    put("Weapon Skill (Temp)", v.weaponSkill); put("Total Noise", v.noise); put("In Light Meter", v.light);
    put("Exhaustion", v.exhaustion);
    put("Neck Health", v.neckHealth); put("Back Health", v.backHealth); put("Noise Produced Second Ago", v.noiseAgo);
    SetBool(willie, "Asleep", (v.flags & kVitalsFlagAsleep) != 0);
    if (FVector* md = Field<FVector>(willie, "Movement Dislocation")) *md = FVector{ v.moveDislocation, 0, 0 };   // read as VSize
    SetBool(willie, "Fallen", (v.flags & 2u) != 0);
    // What a bot's sight divides by for a fighter on the ground (AI_BP Visual Alert Level: x0.25 at 1). The owner's tick
    // eases it over a second (Willie_BP.cpp:26810: 0 when dead, else toward Fallen); this tick is blocked, so it is set.
    put("Fallen Rate", (v.flags & 3u) == 2u ? 1.f : 0.f);
    for (size_t i = 0; i < std::size(kStateBoolFields); ++i) SetBool(willie, kStateBoolFields[i], (v.state >> i) & 1u);
}

// Willie_BP Get_Up_Pal (Willie_BP.cpp:5763 in build 26568321), as a teammate's grab runs it on its pal: bleeding stopped,
// health at least 20, then what its Event Un Give Up does: unless the fighter gave up for good (Give Up 2 (Temp), the
// event's own gate; Downed is the caller's), give-up cleared, a bot's surrender, retreat and behaviour reset, and the plead
// and enemy-count gates re-armed. The event itself is not called: it counts the fighter back in with the game mode's
// Plus Enemy, and a session blocks the Minus Enemy that would have counted it out (Session::GuardStockFlow).
// Being Grabbed is GrabSync's (the hold is still on).
void Adapter::Revive(UObject* willie) {
    if (double* p = Field<double>(willie, "Bleeding")) *p = 0;
    if (double* p = Field<double>(willie, "Health"); p && *p < 20) *p = 20;
    bool forGood = false;
    if (GetBool(willie, "Give Up 2 (Temp)", forGood) && forGood) return;
    SetBool(willie, "Give Up", false);
    if (UObject* ai = ControllerOf(willie); ai && ObjectName(reinterpret_cast<UObject*>(ClassOf(ai))).rfind("AI_BP", 0) == 0) {
        SetBool(ai, "My Give Up", false);
        SetBool(ai, "Retreat", false);
        if (double* p = Field<double>(ai, "Give Up Meter")) *p = 0;
        if (double* p = Field<double>(ai, "Retreat Intent")) *p = 0;
        if (uint8_t* p = Field<uint8_t>(ai, "Combat Behavior")) *p = 2;
    }
    for (const char* gate : {"Event Reset Plead", "Event Reset Minus Enemy"})
        if (Call c(willie, gate); c.valid()) c.invoke();
}

// Pushes are solver contact in the game (Get_Damage applies no impulse): the one the sender's stand-in took, on my body.
bool Adapter::Push(UObject* willie, const std::string& bone, const FVector& impulse) {
    UObject* mesh = MeshOf(willie);
    if (!mesh || bone.empty()) return false;
    return Call(mesh, "AddImpulse").set<FVector>("Impulse", impulse).setName("BoneName", MakeName(bone)).set<bool>("bVelChange", false).invoke();
}

// What a grab runs on the fighter it holds (Willie_BP.cpp:17093): the blood fountains within 10 uu of the hand, on that
// bone or its parent or child, stop looping. The point is the sender's grab point carried over to this body's own bone.
bool Adapter::PressWound(UObject* willie, const char* bone, const FVector& offset) {
    FVector at{};
    if (!BoneLocation(willie, bone, at)) return false;
    at.x += offset.x; at.y += offset.y; at.z += offset.z;
    return Call(willie, "Heal and Restore")
        .set<FVector>("Location", at)
        .setName("Bone Name", MakeName(bone))
        .setReal("Radius", 10.0)
        .setReal("Heal Amount", 0.0)
        .set<UObject*>("Saved By Willie", nullptr)
        .set<bool>("Regenerate", false)
        .invoke();
}

// The speaker's own function on its stand-in here, where the bots are (Willie_BP.cpp:4807). It traces from the head along
// Current Control Rotation, which a stand-in's blocked tick never updates: for the call it looks at the fighter the
// speaker's own trace found, then it is put back.
bool Adapter::TalkAt(UObject* speakerStandIn, UObject* heard, double aggression, double fear) {
    FVector head{}, at{};
    FRotator* const look = speakerStandIn ? Field<FRotator>(speakerStandIn, "Current Control Rotation") : nullptr;
    if (!look || !BoneLocation(speakerStandIn, "head", head) || !BoneLocation(heard, "spine_03", at)) return false;
    const double dx = at.x - head.x, dy = at.y - head.y, dz = at.z - head.z;
    const double kDeg = 180.0 / 3.14159265358979323846;
    const FRotator was = *look;
    *look = FRotator{ std::atan2(dz, std::sqrt(dx * dx + dy * dy)) * kDeg, std::atan2(dy, dx) * kDeg, 0.0 };
    const bool ok = Call(speakerStandIn, "Func Talk to Others").setReal("Aggressionn", aggression).setReal("Fearr", fear).invoke();
    *look = was;
    return ok;
}

bool Adapter::PushWeapon(UObject* willie, int slot, const FVector& impulse) {
    if (!willie || slot < 0 || slot > 1) return false;
    UObject* weapon = ObjectIn(Field<UObject*>(willie, slot == 0 ? "Weapon R" : "Weapon L"));
    if (!weapon || IsGarbage(weapon)) return false;
    Call root(weapon, "K2_GetRootComponent");
    if (!root.invoke()) return false;
    UObject* comp = root.get<UObject*>("ReturnValue");
    if (!comp || !InObjectArray(comp) || IsGarbage(comp)) return false;
    return Call(comp, "AddImpulse").set<FVector>("Impulse", impulse).setName("BoneName", FName{}).set<bool>("bVelChange", false).invoke();
}

void Adapter::DriveTowards(UObject* willie, const WillieState& target, float dt) {
    UObject* mesh = MeshOf(willie);
    if (!mesh || !ResolveBones(mesh) || dt <= 0.f) return;
    size_t n = std::min(bones_.size(), target.bodies.size());
    for (size_t i = 0; i < n; ++i) {
        Call get(mesh, "GetSocketTransform");
        get.setName("InSocketName", bones_[i]).set<uint8_t>("TransformSpace", 0).invoke();
        FTransform cur = get.get<FTransform>("ReturnValue");
        const BodyState& tb = target.bodies[i];
        FVector lin{ Clamp((tb.px - cur.translation.x) / kTau, kMaxLinear), Clamp((tb.py - cur.translation.y) / kTau, kMaxLinear),
                     Clamp((tb.pz - cur.translation.z) / kTau, kMaxLinear) };
        float qx, qy, qz, qw; UnpackQuat(tb.rot, qx, qy, qz, qw);
        FQuat err = Mul(FQuat{qx, qy, qz, qw}, Conj(cur.rotation));
        if (err.w < 0) err = { -err.x, -err.y, -err.z, -err.w };
        double s = std::sqrt(err.x * err.x + err.y * err.y + err.z * err.z);
        FVector ang{};
        if (s > 1e-6) {
            double angleDeg = 2.0 * std::atan2(s, err.w) * 57.29577951308232;
            double k = angleDeg / kTau / s;
            ang = { Clamp(err.x * k, kMaxAngularDeg), Clamp(err.y * k, kMaxAngularDeg), Clamp(err.z * k, kMaxAngularDeg) };
        }
        Call(mesh, "SetPhysicsLinearVelocity").set("NewVel", lin).set<bool>("bAddToCurrent", false).setName("BoneName", bones_[i]).invoke();
        Call(mesh, "SetPhysicsAngularVelocityInDegrees").set("NewAngVel", ang).set<bool>("bAddToCurrent", false).setName("BoneName", bones_[i]).invoke();
    }
}

// Each bone's velocity moves `blend` of the way toward the one DriveTowards would set; angular motion is left to the
// local simulation, so an input-simulated fighter is pulled back gradually instead of snapping.
void Adapter::NudgeTowards(UObject* willie, const WillieState& target, float blend) {
    UObject* mesh = MeshOf(willie);
    if (!mesh || !ResolveBones(mesh)) return;
    size_t n = std::min(bones_.size(), target.bodies.size());
    for (size_t i = 0; i < n; ++i) {
        Call get(mesh, "GetSocketTransform");
        get.setName("InSocketName", bones_[i]).set<uint8_t>("TransformSpace", 0).invoke();
        FTransform cur = get.get<FTransform>("ReturnValue");
        Call vel(mesh, "GetPhysicsLinearVelocity");
        vel.setName("BoneName", bones_[i]).invoke();
        FVector v = vel.get<FVector>("ReturnValue");
        const BodyState& tb = target.bodies[i];
        FVector want{ Clamp((tb.px - cur.translation.x) / kTau, kMaxLinear), Clamp((tb.py - cur.translation.y) / kTau, kMaxLinear),
                      Clamp((tb.pz - cur.translation.z) / kTau, kMaxLinear) };
        FVector out{ v.x + (want.x - v.x) * blend, v.y + (want.y - v.y) * blend, v.z + (want.z - v.z) * blend };
        Call(mesh, "SetPhysicsLinearVelocity").set("NewVel", out).set<bool>("bAddToCurrent", false).setName("BoneName", bones_[i]).invoke();
    }
}

bool Adapter::FirstBodyPosition(UObject* willie, FVector& out) {
    UObject* mesh = MeshOf(willie);
    if (!mesh || !ResolveBones(mesh) || bones_.empty()) return false;
    Call get(mesh, "GetSocketTransform");
    get.setName("InSocketName", bones_[0]).set<uint8_t>("TransformSpace", 0);
    if (!get.invoke()) return false;
    out = get.get<FTransform>("ReturnValue").translation;
    return true;
}

void Adapter::ApplyVitals(UObject* willie, const WillieState& s) {
    auto put = [&](const char* name, float v) { if (double* p = Field<double>(willie, name)) *p = v; };
    put("Health", s.health); put("Consciousness", s.consciousness); put("Stamina", s.stamina); put("Bleeding", s.bleeding);
    for (size_t i = 0; i < 7; ++i) put(kPartHealth[i], s.partHealth[i]);
}

void Adapter::TriggerDeath(UObject* willie) { Call(willie, "Death").invoke(); }

}  // namespace hsm::game

namespace hsm::game {
namespace {
constexpr const char* kWeaponClass = "ModularWeaponBP_C";
constexpr const char* kBodyWeaponClasses[] = {"Weapon_Fists_C"};   // Willie_BP.cpp:27831 (build 26568321 spawns no Weapon_Feet)
constexpr const char* kArmorClass = "BP_Armor_Master_C";
constexpr const char* kArmorStruct = "Str_Passport_Armor1";
constexpr const char* kStockScreens[] = {"UI_DED_C", "UI_DeathDoor_C", "UI_WinScreen_C", "UI_WIN_C", "UI_FadeToLife_C"};
// Owner sync only: these pause the game (UI_Lose, UI_GiveUp, UI_NextFIght all call SetGamePaused(true)), which stops
// that player's stream, and offer "return to tavern / another fight". Host sync keeps its old list.
constexpr const char* kOwnerMatchScreens[] = {"UI_Lose_C", "UI_GiveUp_C", "UI_NextFIght_C", "UI_EE_C"};   // UI_EE (build 26568321) pauses too (UI_EE.cpp:19)
bool g_suppressScreens = false;
bool g_suppressOwnerScreens = false;
bool g_swallowPause = false;
bool g_swallowHub = false;      // loadout_trial: the Tavern's hub menu never constructs in a session match (SwallowTavernHub)
bool g_screenHooks = false;

// A pause menu other than `self` is in the viewport (see PauseMenuOpen for the class match).
bool OtherPauseMenuOnScreen(UObject* self) {
    UClass* uw = FindClass("UserWidget");
    for (int32_t i = 0, n = ObjectCount(); i < n && uw; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || o == self || IsDefaultObject(o) || !IsA(o, uw)) continue;
        if (ObjectName(reinterpret_cast<UObject*>(ClassOf(o))).find("UI_Pause") == std::string::npos) continue;
        Call v(o, "IsInViewport");
        if (v.invoke() && v.get<bool>("ReturnValue")) return true;
    }
    return false;
}   // widgets whose Construct was skipped; removed next tick
bool ClassNamed(UObject* o, const char* name) { return o && SameNameAscii(ObjectName(reinterpret_cast<UObject*>(ClassOf(o))), name); }
}  // namespace

bool Adapter::IsWillie(UObject* o) {
    if (!willieClass_) willieClass_ = FindClass(kWillieClass);
    return o && willieClass_ && IsA(o, willieClass_);
}

bool Adapter::FreeModeActive() { bool f = true; UObject* gi = GameInstance(); if (gi) GetBool(gi, "Free Mode Activated", f); return f; }

// The stock Free->Progression switch (the Fencer dialog's mode button) sets Free Mode off, Play Mode 0 and Crash Open
// off, and the Tavern hub's own reset sets Game Mode 0, Combat Mode 1 and Lose Condition 0. Clearing Free Mode alone
// left Play Mode at 1 after a lobby fight: the hub hid its mercenaries, merchant, smiths and sleep and the whole
// Progression flow ran as Free Mode (#616). The same fields the stock entry sets, in the stock entry's spirit.
void Adapter::ClearFreeMode() {
    if (UObject* gi = GameInstance()) {
        SetBool(gi, "Free Mode Activated", false);
        if (uint8_t* p = Field<uint8_t>(gi, "Current Play Mode")) *p = 0;
        if (uint8_t* m = Field<uint8_t>(gi, "Current Game Mode enum")) *m = 0;
        if (uint8_t* cm = Field<uint8_t>(gi, "Current Combat Mode")) *cm = 1;
        if (uint8_t* lc = Field<uint8_t>(gi, "Current Lose Condition")) *lc = 0;
        SetBool(gi, "Crash Open", false);
        HSM_LOG("adapter: Progression entry reset (Play Mode 0, Game Mode 0, Combat Mode 1, Lose Condition 0, Crash Open off)");
    }
}

namespace {
constexpr const char* kCryptsKitField = "Abyss Character Player 1 FM";   // GI_Settings and SG_GameProgress_C: the free run's player
// A passport-typed property of a fresh save object: its class default, the blank passport START OVER writes.
bool BlankPassportOf(UObject* sg, const char* name, FProperty*& prop) {
    prop = sg ? FindProperty(ClassOf(sg), name) : nullptr;
    return prop != nullptr;
}
}  // namespace

bool Adapter::StartFreshCrypts() {
    UObject* gi = GameInstance();
    if (!gi) return false;
    bool ok = true;
    UObject* sg = NewSaveObject();
    for (const char* name : {"Abyss Character Player 1 FM", "Abyss Character Player 2 FM"}) {
        FProperty* dst = FindProperty(ClassOf(gi), name);
        FProperty* src = nullptr;
        if (dst && BlankPassportOf(sg, name, src) && PropertySize(src) == PropertySize(dst) && PropertyType(src) == PropertyType(dst))
            CopyPropertyValue(dst, reinterpret_cast<uint8_t*>(gi) + PropertyOffset(dst), reinterpret_cast<uint8_t*>(sg) + PropertyOffset(src));
        else { HSM_LOG("adapter: crypts: %s could not be reset", name); ok = false; }
    }
    // The entrance block: the start menu takes an unset block as the entrance too (UI_Startup_Menu.cpp:120), so an unloaded
    // class leaves it unset.
    if (UClass** block = Field<UClass*>(gi, "Abyss Latest Loaded Block FM"))
        *block = FindClass("BP_Procedural_Block_Entrance_2_C");
    else ok = false;
    if (int32_t* rooms = Field<int32_t>(gi, "Abyss Rooms Cleared Amount FM")) *rooms = 0; else ok = false;
    if (uint8_t* tier = Field<uint8_t>(gi, "Current Abyss Tier FM")) *tier = 0; else ok = false;
    if (FProperty* dead = FindProperty(ClassOf(gi), "Dead Opponents FM")) ClearPropertyValue(dead, reinterpret_cast<uint8_t*>(gi) + PropertyOffset(dead));
    else ok = false;
    for (const char* name : {"P1 Transform FM", "P2 Transform FM"}) {   // the identity: the director spawns the player at the entrance
        FProperty* t = FindProperty(ClassOf(gi), name);
        if (!t || PropertySize(t) != 0x60) { ok = false; continue; }
        double* d = reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(gi) + PropertyOffset(t));
        std::memset(d, 0, 0x60);
        d[3] = 1.0;                                   // rotation (0,0,0,1) at 0x00, translation 0 at 0x20
        d[8] = d[9] = d[10] = 1.0;                    // scale 1 at 0x40
    }
    if (uint8_t* m = Field<uint8_t>(gi, "Current Game Mode enum")) *m = 5; else ok = false;
    if (uint8_t* p = Field<uint8_t>(gi, "Current Play Mode")) *p = 2; else ok = false;
    SetBool(gi, "Free Mode Activated", true);
    HSM_LOG("adapter: crypts: a fresh run set up (Game Mode 5, Play Mode 2, the entrance, the blank passport)%s", ok ? "" : " - SOME FIELDS MISSING");
    return ok;
}

bool Adapter::SetCryptsCharacter(const std::vector<uint8_t>& blob) {
    UObject* gi = GameInstance();
    UObject* sg = gi && !blob.empty() ? LoadPassportSave(blob) : nullptr;
    FProperty* src = sg ? FindProperty(ClassOf(sg), kSavePassport) : nullptr;
    FProperty* dst = gi ? FindProperty(ClassOf(gi), kCryptsKitField) : nullptr;
    if (!src || !dst || PropertySize(src) != PropertySize(dst) || PropertyType(src) != PropertyType(dst)) {
        HSM_LOG("adapter: crypts: the run's character not set (%s)", !gi ? "no game instance" : !sg ? "the passport did not load" : !src || !dst ? "a passport field is missing" : "the passport fields differ");
        return false;
    }
    CopyPropertyValue(dst, reinterpret_cast<uint8_t*>(gi) + PropertyOffset(dst), reinterpret_cast<uint8_t*>(sg) + PropertyOffset(src));
    HSM_LOG("adapter: crypts: the run's character set (%zu bytes) in %s", blob.size(), kCryptsKitField);
    return true;
}

bool Adapter::BlankCryptsKit(std::vector<uint8_t>& out) {
    UObject* sg = NewSaveObject();
    FProperty* src = nullptr;
    return BlankPassportOf(sg, kCryptsKitField, src) && SavePassportFrom(sg, src, out);
}

void Adapter::PrepareFreeModeFight(int foes) {
    UObject* gi = GameInstance();
    if (!gi) return;
    SetBool(gi, "Free Mode Activated", true);
    if (foes >= 0) if (int32_t* f = Field<int32_t>(gi, "Free Mode Foes Amount")) *f = foes;
    bool carnage = false;   // the level manager's own Free Mode combat mode (decomp BP_LevelManager.cpp:67)
    GetBool(gi, "Free Mode Carnage", carnage);
    if (uint8_t* cm = Field<uint8_t>(gi, "Current Combat Mode")) *cm = carnage ? 3 : 1;
    if (uint8_t* p = Field<uint8_t>(gi, "Current Play Mode")) *p = 1;
    if (uint8_t* m = Field<uint8_t>(gi, "Current Game Mode enum")) *m = 1;
}

// ---------------------------------------------------------------- combat scenarios (match/hsm_scenarios.h)
namespace {
bool ReadableMem(const void* p, size_t len) {
    MEMORY_BASIC_INFORMATION mbi;
    const char* c = static_cast<const char*>(p);
    const char* end = c + len;
    while (c < end) {
        if (!VirtualQuery(c, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
        c = static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize;
    }
    return true;
}
struct ScriptArray { const uint8_t* data; int32_t num, max; };
// A TArray property of one-byte elements (an enum or byte array) as "1,3"; "?" when it is not what it should be.
std::string ByteArrayText(UObject* o, const char* name) {
    FProperty* p = FindProperty(ClassOf(o), name);
    if (!p) return "none";
    if (PropertyType(p) != "ArrayProperty" || PropertySize(p) != int32_t(sizeof(ScriptArray))) return "?";
    const FProperty* inner = ArrayInner(p);
    if (!inner) return "?";
    const std::string innerType = PropertyType(inner);
    if (PropertySize(inner) != 1 || (innerType != "ByteProperty" && innerType != "EnumProperty")) return "?";
    const ScriptArray* a = reinterpret_cast<const ScriptArray*>(reinterpret_cast<const uint8_t*>(o) + PropertyOffset(p));
    if (!ReadableMem(a, sizeof *a) || a->num < 0 || a->num > 64 || (a->num && (!a->data || !ReadableMem(a->data, size_t(a->num))))) return "?";
    std::string out;
    for (int32_t i = 0; i < a->num; ++i) out += (i ? "," : "") + std::to_string(unsigned(a->data[i]));
    return out.empty() ? "none" : out;
}
// An FText living at `t` as UTF-8; "?" when it cannot be read.
std::string TextValue(const void* t) {
    static UObject* lib = nullptr;
    if (!lib) if (UObject* cls = FindObject("KismetTextLibrary", "Class")) lib = DefaultObject(reinterpret_cast<UClass*>(cls));
    if (!lib || !ReadableMem(t, sizeof(FText))) return "?";
    Call str(lib, "Conv_TextToString");
    str.set("InText", *static_cast<const FText*>(t));
    if (!str.invoke()) return "?";
    return ReadFString(str.paramPtr("ReturnValue"));
}
std::string TextProp(UObject* o, const char* name) {
    FProperty* p = FindProperty(ClassOf(o), name);
    if (!p || PropertyType(p) != "TextProperty" || PropertySize(p) != int32_t(sizeof(FText))) return "?";
    return TextValue(reinterpret_cast<const uint8_t*>(o) + PropertyOffset(p));
}
constexpr const char* kCombatEventClasses[] = {"BP_CombatEvent_Alley_C", "BP_CombatEvent_Cellar_C", "BP_CombatEvent_Forest_C", "BP_CombatEvent_Hall_C",
                                               "BP_CombatEvent_Pit_C", "BP_CombatEvent_Slums_C", "BP_CombatEvent_Yard_C", "BP_CombatEvent_Tourney_C",
                                               "BP_CombatEvent_TourneyBaron_C"};
}  // namespace

Adapter::CryptsTierHold Adapter::HoldCryptsTier(uint8_t cap, bool rooms) {
    CryptsTierHold r;
    UObject* gi = GameInstance();
    if (!gi) return r;
    auto hold = [&](uint8_t* t) {
        if (!t || *t <= cap) return;
        r.lowered = std::max(r.lowered, int(*t));
        *t = hsm::CappedCryptsTier(*t, cap);
    };
    hold(Field<uint8_t>(gi, "Current Abyss Tier FM"));
    UObject* const* slot = Field<UObject*>(gi, "Current Procedural Dungeon Director");
    UObject* director = slot ? *slot : nullptr;   // set by the director's BeginPlay; a run's earlier director is garbage until then
    if (!director || IsGarbage(director)) return r;
    r.director = true;
    hold(Field<uint8_t>(director, "Current Abyss Tier"));
    if (!rooms) return r;
    FProperty* p = FindProperty(ClassOf(director), "Active Levels");
    if (!p || PropertyType(p) != "ArrayProperty" || PropertySize(p) != int32_t(sizeof(ScriptArray))) return r;
    const ScriptArray* a = reinterpret_cast<const ScriptArray*>(reinterpret_cast<const uint8_t*>(director) + PropertyOffset(p));
    if (a->num < 0 || a->num > 512 || (a->num && !a->data)) return r;
    UObject* const* blocks = reinterpret_cast<UObject* const*>(a->data);
    for (int32_t i = 0; i < a->num; ++i) {
        UObject* b = blocks[i];
        if (!b || IsGarbage(b)) continue;
        ++r.rooms;
        hold(Field<uint8_t>(b, "Room Tier"));
    }
    return r;
}

std::string Adapter::HeldCryptsKey(UObject* willie, std::string* handR, std::string* handL) {
    if (handR) handR->clear();
    if (handL) handL->clear();
    if (!willie) return {};
    std::string key;
    for (const char* hand : {"Weapon R", "Weapon L"}) {
        UObject* const* wp = Field<UObject*>(willie, hand);
        UObject* w = wp ? *wp : nullptr;
        if (!w || IsGarbage(w)) continue;
        const std::string cls = ObjectName(reinterpret_cast<UObject*>(ClassOf(w)));
        if (std::string* seen = hand[7] == 'R' ? handR : handL) *seen = cls;
        if (key.empty() && hsm::IsCryptsKeyClass(cls)) key = std::string(hand) + ": " + cls;
    }
    if (!key.empty()) return key;
    FProperty* p = FindProperty(ClassOf(willie), "MyKey");   // only an object field: another type is not read as a pointer
    if (!p || PropertyType(p) != "ObjectProperty" || PropertySize(p) != int32_t(sizeof(UObject*))) return {};
    UObject* k = *reinterpret_cast<UObject* const*>(reinterpret_cast<const uint8_t*>(willie) + PropertyOffset(p));
    return k && !IsGarbage(k) ? "MyKey: " + ObjectName(reinterpret_cast<UObject*>(ClassOf(k))) : std::string();
}

void Adapter::CryptsDoors(std::vector<UObject*>& out) {
    out.clear();
    UClass* door = FindClass("BP_Door_Gate_A_001_C");
    if (!door) return;
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (o && !IsDefaultObject(o) && !IsGarbage(o) && IsA(o, door)) out.push_back(o);
    }
}

bool Adapter::ApplyScenario(const hsm::ScenarioWorld& w) {
    UObject* gi = GameInstance();
    if (!gi) return false;
    if (!scenarioSaved_.saved) {                                   // the host's own Free Mode values, kept once
        scenarioSaved_.saved = true;
        GetBool(gi, "Free Mode Carnage", scenarioSaved_.carnage);
        GetBool(gi, "Free Mode Brawling", scenarioSaved_.brawling);
        if (uint8_t* l = Field<uint8_t>(gi, "Current Lose Condition")) { scenarioSaved_.hasLose = true; scenarioSaved_.lose = *l; }
    }
    bool any = false;   // Brawling and Blossfechten set nothing here: the mod does them (match/hsm_scenarios.h EffectsOf)
    if (w.loseCondition >= 0) if (uint8_t* l = Field<uint8_t>(gi, "Current Lose Condition")) { *l = uint8_t(w.loseCondition); any = true; }
    return any;
}

bool Adapter::ApplyDayTime(int dayTime) {
    UObject* gi = GameInstance();
    if (!gi || dayTime < 0 || dayTime > 3) return false;
    uint8_t* t = Field<uint8_t>(gi, "Current FreeMode Time");
    if (!t) return false;
    if (!daySaved_.saved) {                                         // the host's own, kept once
        daySaved_.saved = true;
        daySaved_.time = *t;
        GetBool(gi, "FreeMode Time Random", daySaved_.random);
    }
    *t = uint8_t(dayTime);
    SetBool(gi, "FreeMode Time Random", false);
    return true;
}

void Adapter::RestoreScenario() {
    if (daySaved_.saved) {
        if (UObject* gi = GameInstance()) {
            if (uint8_t* t = Field<uint8_t>(gi, "Current FreeMode Time")) *t = daySaved_.time;
            SetBool(gi, "FreeMode Time Random", daySaved_.random);
        }
        daySaved_ = DaySaved{};
    }
    if (!scenarioSaved_.saved) return;
    if (UObject* gi = GameInstance()) {
        SetBool(gi, "Free Mode Carnage", scenarioSaved_.carnage);
        SetBool(gi, "Free Mode Brawling", scenarioSaved_.brawling);
        if (scenarioSaved_.hasLose) if (uint8_t* l = Field<uint8_t>(gi, "Current Lose Condition")) *l = scenarioSaved_.lose;
    }
    scenarioSaved_ = ScenarioSaved{};
}

// The fence of the Fenced-ring scenario (#706): BP_LevelManager_C::Clean_Up_and_Spawn_Actors resets "Current Lose
// Condition" on every level load (Free Mode on) and destroys the BP_Fence_Bags unless it is 3 at that moment (decomp
// BP_LevelManager.cpp:66-91). Session's post hook on the level manager's Spawn Combatants calls this right after that
// wipe, ahead of the fence check in the same pass.
bool Adapter::KeepFenceLoseCondition() {
    if (UObject* gi = GameInstance())
        if (uint8_t* l = Field<uint8_t>(gi, "Current Lose Condition")) { *l = uint8_t(hsm::kLoseConditionFence); return true; }
    return false;
}

UObject* Adapter::SpawnFenceBags(const FVector& at, double radius) {
    UClass* cls = FindClass("BP_Fence_Bags_C");
    if (!cls || !statics_ || !world_) return nullptr;
    FTransform t; t.translation = at;
    Call begin(statics_, "BeginDeferredActorSpawnFromClass");
    begin.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("ActorClass", cls).set("SpawnTransform", t)
         .set<uint8_t>("CollisionHandlingOverride", 1).set<UObject*>("Owner", nullptr).set<uint8_t>("TransformScaleMethod", 1);
    UObject* a = begin.invoke() ? begin.get<UObject*>("ReturnValue") : nullptr;
    if (!a) return nullptr;
    if (float* r = Field<float>(a, "Radius")) *r = float(radius);   // a Float property (check_reflection)
    Call finish(statics_, "FinishSpawningActor");
    finish.set<UObject*>("Actor", a).set("SpawnTransform", t).set<uint8_t>("TransformScaleMethod", 1);
    return finish.invoke() ? finish.get<UObject*>("ReturnValue") : nullptr;
}

bool Adapter::IsZombieBody(UObject* w) {
    return w && ObjectName(reinterpret_cast<UObject*>(ClassOf(w))) == kZombieClass;
}

bool Adapter::FenceBagsExist() { return !FindInstances("BP_Fence_Bags_C").empty(); }

int Adapter::LogCombatEvents(const std::string& map) {
    int lines = 0;
    for (const char* cls : kCombatEventClasses) {
        std::vector<UObject*> objs = FindInstances(cls);
        bool isDefault = false;
        if (objs.empty()) {                                        // none placed in this level: the class defaults say what it offers
            UClass* c = FindClass(cls);
            if (!c) continue;
            if (UObject* d = DefaultObject(c)) { objs.push_back(d); isDefault = true; }
        }
        for (UObject* o : objs) {
            if (!o) continue;
            HSM_LOG("scenario: map %s: combat event %s \"%s\" modes %s lose conditions %s%s", map.c_str(), cls, TextProp(o, "Scenario Name").c_str(),
                    ByteArrayText(o, "Available Combat Modes").c_str(), ByteArrayText(o, "Available Lose Conditions").c_str(), isDefault ? " (class defaults)" : "");
            ++lines;
        }
    }
    return lines;
}

// ---------------------------------------------------------------- Progression: the next fights the hub offers
namespace {
constexpr size_t kMaxOffered = 16;
constexpr const char* kGameManagerClass = "BP_GameManager_C";   // the level's own manager; its Generate Combat Events refills the list
// The career's "Available Combat Events" (Str_Passport_CombatEvent1 elements): on the save object or the game instance.
// The mod's own temporary save objects hold an empty list, so the longest list found is the career's.
struct EventList { UObject* owner = nullptr; const uint8_t* data = nullptr; int32_t num = 0, stride = 0; };
// A holder that is safe to read: not destroyed, and its class still in the object array (a dying object's ClassPrivate can be
// garbage; public #4373, and the crashes right after "Available Combat Events: inner property unreadable").
bool LiveHolder(const UObject* o) { return o && !IsGarbage(o) && LiveClass(ClassOf(o)); }
EventList FindEventList(UObject* gi) {
    EventList best;
    std::vector<UObject*> holders = FindInstances(kSaveGameClass);
    if (gi) holders.push_back(gi);
    for (UObject* o : holders) {
        if (!LiveHolder(o)) continue;
        FProperty* p = o ? FindProperty(ClassOf(o), "Available Combat Events") : nullptr;
        if (!p || PropertyType(p) != "ArrayProperty" || PropertySize(p) != int32_t(sizeof(ScriptArray))) continue;
        const FProperty* inner = ArrayInner(p);
        if (!inner) continue;
        const int32_t stride = PropertySize(inner);
        if (PropertyType(inner) != "StructProperty" || stride <= 0 || stride > 4096) continue;
        const ScriptArray* a = reinterpret_cast<const ScriptArray*>(reinterpret_cast<const uint8_t*>(o) + PropertyOffset(p));
        if (!ReadableMem(a, sizeof *a) || a->num <= 0 || a->num > int32_t(kMaxOffered) || !a->data || !ReadableMem(a->data, size_t(a->num) * size_t(stride))) continue;
        if (a->num > best.num) best = {o, a->data, a->num, stride};
    }
    return best;
}
// Why one holder's "Available Combat Events" reads as it does (#621): the first of FindEventList's checks it fails, or
// the count it holds. Same checks, same order, so the line names the exact reason the list came back empty.
std::string EventListWhy(UObject* o) {
    FProperty* p = o ? FindProperty(ClassOf(o), "Available Combat Events") : nullptr;
    if (!p) return "property missing";
    if (PropertyType(p) != "ArrayProperty" || PropertySize(p) != int32_t(sizeof(ScriptArray))) return "not an array";
    const FProperty* inner = ArrayInner(p);
    if (!inner) return ArrayInnerWhy(p);
    if (PropertyType(inner) != "StructProperty") return "inner not a struct";
    const ScriptArray* a = reinterpret_cast<const ScriptArray*>(reinterpret_cast<const uint8_t*>(o) + PropertyOffset(p));
    if (!ReadableMem(a, sizeof *a)) return "array unreadable";
    return "num=" + std::to_string(a->num);
}
// A GI integer as text, whatever width this build gives it (career money is Kismet Int64 here, Int in the decompiled
// index): 8 and 4 bytes are read, another size says so. "?" when the property is missing.
std::string GiIntText(const UObject* gi, const FProperty* p) {
    if (!gi || !p) return "?";
    const uint8_t* at = reinterpret_cast<const uint8_t*>(gi) + PropertyOffset(p);
    if (PropertyOffset(p) < 0 || !ReadableMem(at, size_t(std::max<int32_t>(PropertySize(p), 0)))) return "unreadable";
    if (PropertySize(p) == 8) { int64_t v = 0; std::memcpy(&v, at, sizeof v); return std::to_string(v); }
    if (PropertySize(p) == 4) { int32_t v = 0; std::memcpy(&v, at, sizeof v); return std::to_string(v); }
    return std::to_string(PropertySize(p)) + " bytes";
}
// The fight list's state, one line per holder (the save objects and the game instance) plus the career's money state and
// whether the level's own game manager is there to refill it (#621). The host's first read of a hub visit only.
void LogEventHolders(UObject* gi) {
    std::vector<UObject*> holders = FindInstances(kSaveGameClass);
    if (gi) holders.push_back(gi);
    for (UObject* o : holders)
        if (LiveHolder(o)) HSM_LOG("progression: %s: Available Combat Events: %s", ObjectName(o).c_str(), EventListWhy(o).c_str());
    if (!gi) return;
    if (!LiveHolder(gi)) return;
    const uint8_t* tier = Field<uint8_t>(gi, "Player Tier");
    const std::string tierText = tier ? std::to_string(*tier) : "?";
    HSM_LOG("progression: GI: Player Funds %s, Player Tier %s, BP_GameManager_C %s", GiIntText(gi, FindProperty(ClassOf(gi), "Player Funds")).c_str(),
            tierText.c_str(), FindInstances(kGameManagerClass).empty() ? "missing" : "present");
}
// A text-like member of the event struct, as a name: the Scenario Name if it has one, else the first text, string or name member.
// Members that do not fit in the element's stride (a struct found by name that is not the array's) are skipped.
std::string EventName(const uint8_t* element, int32_t stride, const std::vector<FProperty*>& members) {
    const FProperty* pick = nullptr;
    for (const FProperty* m : members) {
        if (PropertyOffset(m) < 0 || PropertySize(m) <= 0 || int64_t(PropertyOffset(m)) + PropertySize(m) > stride) continue;
        const std::string t = PropertyType(m);
        if (t != "TextProperty" && t != "StrProperty" && t != "NameProperty") continue;
        if (!pick) pick = m;
        if (PropertyName(m).find("Scenario") != std::string::npos) { pick = m; break; }
    }
    if (!pick) return {};
    const uint8_t* at = element + PropertyOffset(pick);
    const std::string t = PropertyType(pick);
    if (t == "TextProperty") return PropertySize(pick) == int32_t(sizeof(FText)) ? TextValue(at) : std::string();
    if (t == "NameProperty") return ReadableMem(at, sizeof(FName)) ? NameToString(*reinterpret_cast<const FName*>(at)) : std::string();
    return ReadableMem(at, 16) ? ReadFString(at) : std::string();
}
}  // namespace

std::string Adapter::PaintQueueCensus() {
    static UObject* queue = nullptr;
    static int32_t queueIndex = -1;
    static bool membersLogged = false;
    static uint64_t nextLookMs = 0;
    if (!queue || !StillValid(queue, queueIndex)) {   // one per process (a game-instance subsystem holds it); found again if not
        queue = nullptr;
        const uint64_t now = GetTickCount64();
        if (now < nextLookMs) return {};
        nextLookMs = now + 60000;                       // a whole-object scan: at most once a minute while it is missing
        const std::vector<UObject*> found = FindInstances("VertexPaintDetectionTaskQueue");
        for (UObject* o : found) if (o && !IsDefaultObject(o)) { queue = o; queueIndex = ObjectIndex(o); break; }
        if (!queue) return {};
    }
    const UObject* cls = reinterpret_cast<const UObject*>(ClassOf(queue));
    const int32_t size = ParamsSize(reinterpret_cast<const UFunction*>(cls));   // UStruct::PropertiesSize, as for a function
    const std::vector<FProperty*> props = StructProperties(cls);
    if (!membersLogged) {
        membersLogged = true;
        std::string m;
        for (const FProperty* p : props) {
            char at[16];
            std::snprintf(at, sizeof at, "@0x%X", unsigned(PropertyOffset(p)));
            m += (m.empty() ? "" : ", ") + PropertyName(p) + ":" + PropertyType(p) + at;
        }
        HSM_LOG("paint queue: %s, %d bytes; members: %s", ObjectName(queue).c_str(), size, m.empty() ? "(none)" : m.c_str());
    }
    std::string out = " | paint queue:";
    const uint8_t* base = reinterpret_cast<const uint8_t*>(queue);
    for (const FProperty* p : props) {
        if (PropertyType(p) != "MapProperty") continue;
        const int32_t off = PropertyOffset(p);
        // FScriptMap begins with its FScriptSparseArray: Data {ptr, Num, Max}, a 0x20-byte TBitArray, FirstFreeIndex,
        // NumFreeIndices (0x34). Live entries = Num - NumFreeIndices.
        int32_t num = 0, max = 0, freeCount = 0;
        if (off < 0 || off + 0x38 > size || !ReadableMem(base + off, 0x38)) continue;
        std::memcpy(&num, base + off + 0x8, 4); std::memcpy(&max, base + off + 0xC, 4); std::memcpy(&freeCount, base + off + 0x34, 4);
        const bool sane = num >= 0 && max >= num && max < (1 << 24) && freeCount >= 0 && freeCount <= num;
        out += " " + PropertyName(p) + " " + (sane ? std::to_string(num - freeCount) : std::string("?"));
    }
    int32_t counter = 0;   // the task id, 1..99,999 then back to 1 (AddTask, cmp eax,0x186A0)
    if (size >= 0x1BC && ReadableMem(base + 0x1B8, 4)) std::memcpy(&counter, base + 0x1B8, 4);
    out += ", id counter " + std::to_string(counter);
    return out;
}

int Adapter::CareerArrayNum(const char* field) { return ArrayNum(GameInstance(), field); }
int Adapter::ArrayNum(UObject* gi, const char* field) {
    FProperty* p = gi ? FindProperty(ClassOf(gi), field) : nullptr;
    if (!p || PropertyType(p) != "ArrayProperty" || PropertySize(p) != int32_t(sizeof(ScriptArray))) return -1;
    const ScriptArray* a = reinterpret_cast<const ScriptArray*>(reinterpret_cast<const uint8_t*>(gi) + PropertyOffset(p));
    return ReadableMem(a, sizeof *a) && a->num >= 0 ? a->num : -1;
}

bool Adapter::GenerateTourneyChampion(int tier) {
    const std::vector<UObject*> managers = FindInstances(kGameManagerClass);
    if (managers.empty()) return false;
    Call c(managers.front(), "Generate Random Characters");
    c.set<int32_t>("Amount of Characters to Spawn", 1).setReal("Equipment Budget", hsm::TourneyChampionBudget(tier))
     .set<bool>("Champion", true).set<uint8_t>("Tier", uint8_t(std::clamp(tier, 0, hsm::kTopRank)));
    return c.valid() && c.invoke();
}

bool Adapter::SpawnCareerFoe(const FVector& awayFrom) {
    UObject* best = nullptr;
    double bestD = -1;
    for (UObject* a : FindInstances(kSpawnerClass)) {
        if (IsGarbage(a) || BeingDestroyed(a)) continue;
        bool player = true, merc = true;
        if (!GetBool(a, "Spawn Player", player) || !GetBool(a, "Spawn Mercenary", merc) || player || merc) continue;
        const FVector v = ActorLocation(a);
        if (std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z) <= 1.0) continue;   // destroyed: its root gone
        const double d = (v.x - awayFrom.x) * (v.x - awayFrom.x) + (v.y - awayFrom.y) * (v.y - awayFrom.y);
        if (d > bestD) { bestD = d; best = a; }
    }
    if (!best) return false;
    Call c(best, "Spawn Willies");
    c.set<int32_t>("NPC Amount", 1);
    return c.valid() && c.invoke();
}

std::vector<std::string> Adapter::OfferedFights(bool freshVisit) {
    std::vector<std::string> out;
    UObject* gi = GameInstance();
    if (freshVisit) LogEventHolders(gi);                    // the host's first read this hub visit: why the list reads as it does
    EventList list = FindEventList(gi);
    if (freshVisit && !list.owner) {                        // empty everywhere: the stock regen-if-empty, once per hub visit (#621)
        const std::vector<UObject*> managers = FindInstances(kGameManagerClass);
        if (managers.empty()) HSM_LOG("progression: refill found no game manager");
        else if (Call(managers.front(), "Generate Combat Events").invoke()) {
            list = FindEventList(gi);
            HSM_LOG("progression: offered fights refilled (%d)", list.owner ? list.num : 0);
        } else HSM_LOG("progression: refill: Generate Combat Events could not be called");
    }
    if (!list.owner) return out;
    UObject* st = FindObject("Str_Passport_CombatEvent1", "UserDefinedStruct");
    const std::vector<FProperty*> members = st ? StructProperties(st) : std::vector<FProperty*>{};
    static bool logged = false;
    if (!logged) {                                                  // the spike: what the struct holds, for the next build
        logged = true;
        std::string m;
        for (const FProperty* p : members) m += (m.empty() ? "" : ", ") + PropertyName(p) + ":" + PropertyType(p);
        HSM_LOG("progression: Available Combat Events on %s: %d event(s), element %d bytes; struct members: %s", ObjectName(list.owner).c_str(), list.num, list.stride,
                m.empty() ? "(struct not found)" : m.c_str());
    }
    for (int32_t i = 0; i < list.num; ++i) {
        std::string n = EventName(list.data + size_t(i) * size_t(list.stride), list.stride, members);
        out.push_back(n.empty() ? "Fight " + std::to_string(i + 1) : n);
    }
    return out;
}

// Starts the offered fight `index` through the game's own hub UI: the function it calls with the chosen combat event
// ("Go To Free Mode Event" on the Blueprint side), found on a live next-fight widget. Only a widget that is on screen is
// called, and only a function whose single input is the event struct; every candidate is logged. False: the caller tells
// the host to start it from the Fencer. `how` says what was called, or why not.
bool Adapter::StartOfferedFight(size_t index, std::string& how) {
    const EventList list = FindEventList(GameInstance());
    if (!list.owner || index >= size_t(list.num)) { how = "the offered list is gone"; return false; }
    const uint8_t* element = list.data + index * size_t(list.stride);
    static const char* const kWidgets[] = {"UI_List_MapSelect_C", "UI_NextFIght_C", "UI_NextFight_C"};
    static const char* const kFunctions[] = {"Go To Free Mode Event", "Go To Event", "Start Combat Event"};
    std::string seen;
    for (const char* wc : kWidgets) {
        for (UObject* w : FindInstances(wc)) {
            Call onScreen(w, "IsInViewport");
            if (!onScreen.invoke() || !onScreen.get<bool>("ReturnValue")) { seen += std::string(seen.empty() ? "" : "; ") + wc + " not on screen"; continue; }
            for (const char* fnName : kFunctions) {
                UFunction* fn = FindFunction(ClassOf(w), fnName);
                if (!fn) continue;
                std::vector<FProperty*> inputs;
                for (FProperty* p : Params(fn)) {
                    const uint64_t f = PropertyFlags(p);
                    if ((f & 0x80) && !(f & 0x400) && !(f & 0x100)) inputs.push_back(p);
                }
                seen += std::string(seen.empty() ? "" : "; ") + wc + "::" + fnName + "(" + std::to_string(inputs.size()) + " in)";
                if (inputs.size() != 1 || PropertyType(inputs[0]) != "StructProperty" || PropertySize(inputs[0]) != list.stride) continue;
                Call c(w, fn);
                c.setFrom(PropertyName(inputs[0]), element);
                if (!c.invoke()) continue;
                how = std::string(wc) + "::" + fnName;
                return true;
            }
        }
    }
    how = seen.empty() ? "no next-fight widget found" : seen;
    return false;
}

bool Adapter::EndErrandMode() {
    UObject* gi = GameInstance();
    uint8_t* m = gi ? Field<uint8_t>(gi, "Current Game Mode enum") : nullptr;
    if (!m || *m != 2) return false;
    *m = 1;
    return true;
}

int Adapter::FreeModeFoes() {
    UObject* gi = GameInstance();
    int32_t* f = gi ? Field<int32_t>(gi, "Free Mode Foes Amount") : nullptr;
    return f ? *f : -1;
}
void Adapter::SetFreeModeFoes(int foes) {
    if (UObject* gi = GameInstance()) if (int32_t* f = Field<int32_t>(gi, "Free Mode Foes Amount")) *f = foes;
}

bool Adapter::GamePaused() {
    Call c(statics_, "IsGamePaused");
    c.set<UObject*>("WorldContextObject", worldctx::For(world_));
    return c.invoke() && c.get<bool>("ReturnValue");
}

void Adapter::SetGamePaused(bool paused) {
    Call(statics_, "SetGamePaused").set<UObject*>("WorldContextObject", worldctx::For(world_)).set<bool>("bPaused", paused).invoke();
}

bool Adapter::ResetTimeDilation() {
    bool changed = false;
    Call g(statics_, "GetGlobalTimeDilation");
    g.set<UObject*>("WorldContextObject", worldctx::For(world_));
    if (g.invoke() && std::isfinite(g.get<float>("ReturnValue")) && std::fabs(g.get<float>("ReturnValue") - 1.f) > 1e-5f) {
        if (Call(statics_, "SetGlobalTimeDilation").set<UObject*>("WorldContextObject", worldctx::For(world_)).set<float>("TimeDilation", 1.f).invoke())
            changed = true;
    }

    // UI_DED/UI_DeathDoor/UI_Lose write GI_Settings.Time Dilation as well as the global value. Their Construct hooks are
    // normally swallowed, but a widget already in flight can still leave this field behind. Reset it only through this
    // session-match guard (the caller does not invoke ResetTimeDilation for solo play).
    SetRealField(GameInstance(), "Time Dilation", 1.0, changed);

    // Willie_BP's own R slow-motion timeline has a second local state. A reverse lets the stock camera post-process unwind;
    // the scalar writes keep its global/GI values from becoming visible while that unwind runs.
    if (UObject* willie = PlayerWillie(0)) {
        bool slomo = false;
        if (GetBool(willie, "Slomo Active", slomo) && slomo) {
            SetBool(willie, "Slomo Active", false);
            if (UObject* timeline = ObjectFieldValue(willie, "Slomo Timeline")) Call(timeline, "Reverse").invoke();
            changed = true;
        }
        SetRealField(willie, "Arrow Time", 1.0, changed);
    }
    return changed;
}

bool Adapter::SilenceDeathAudio(UObject* willie, bool confirmedDeath) {
    if (!willie || (!confirmedDeath && !IsDead(willie))) return false;
    UObject* const voice = ObjectFieldValue(willie, "Voice Audio");
    UObject* const sound = ObjectFieldValue(voice, "Sound");
    if (!voice || !sound || !hsm::death::IsStockLoop(ObjectName(sound))) return false;

    // Avoid touching a one-shot scream/death cue and avoid repeating Stop/log work on every replicated Vitals packet.
    Call playing(voice, "IsPlaying");
    if (!playing.invoke() || !playing.get<bool>("ReturnValue")) return false;
    if (!Call(voice, "Stop").invoke()) return false;
    HSM_LOG("adapter: silenced dead fighter %s stock %s loop", ObjectName(willie).c_str(), ObjectName(sound).c_str());
    return true;
}

namespace {
UObject* PhotoComponent(UObject* willie) {
    UObject* const* c = willie ? Field<UObject*>(willie, "BPC_PhotoMode") : nullptr;
    return c ? *c : nullptr;
}
UObject* PhotoScreen(UObject* component) {
    UObject* const* w = component ? Field<UObject*>(component, "PhotoModeWidgetRef") : nullptr;
    return w ? *w : nullptr;
}
}  // namespace

Adapter::PhotoState Adapter::PhotoMode(UObject* willie) {
    PhotoState s;
    s.component = PhotoComponent(willie);
    if (!s.component) return s;
    GetBool(s.component, "bIsUsingPhotoMode", s.open);
    GetBool(s.component, "bIsUsingGallery", s.gallery);
    if (UObject* screen = s.open ? PhotoScreen(s.component) : nullptr) GetBool(screen, "bUsingFreeCamera", s.freeCam);
    return s;
}

// BPC_PhotoMode.Photo Mode pauses (SetGamePaused or a 0.0001 time dilation, by PauseGameMethod) only under
// bPauseGameInPhotoMode, and OpenGallery only under bPauseGameInGallery; nothing else in its screens touches world time.
bool Adapter::SetPhotoUnpaused(UObject* willie, bool unpaused) {
    UObject* comp = PhotoComponent(willie);
    if (!unpaused) {
        if (comp && comp == photoComp_ && ObjectAt(photoCompIndex_) == comp) {   // still the one changed: its own values go back
            SetBool(comp, "bPauseGameInPhotoMode", photoPauseWas_);
            SetBool(comp, "bPauseGameInGallery", photoGalleryPauseWas_);
            HSM_LOG("photo: the pause switches of my fighter's photo mode are back as the game had them (photo mode %d, gallery %d)", int(photoPauseWas_), int(photoGalleryPauseWas_));
        }
        photoComp_ = nullptr; photoCompIndex_ = -1;
        return false;
    }
    if (!comp) { photoComp_ = nullptr; photoCompIndex_ = -1; return false; }
    bool photo = true, gallery = true;
    if (!GetBool(comp, "bPauseGameInPhotoMode", photo) || !GetBool(comp, "bPauseGameInGallery", gallery)) return false;
    if (comp != photoComp_ || ObjectIndex(comp) != photoCompIndex_) {            // a new fighter: what the game set is kept
        photoComp_ = comp; photoCompIndex_ = ObjectIndex(comp);
        photoPauseWas_ = photo; photoGalleryPauseWas_ = gallery;
        HSM_LOG("photo: my fighter's photo mode had pause %d, gallery pause %d; both are off for the session match", int(photo), int(gallery));
    }
    if (!photo && !gallery) return true;
    SetBool(comp, "bPauseGameInPhotoMode", false);
    SetBool(comp, "bPauseGameInGallery", false);
    return GetBool(comp, "bPauseGameInPhotoMode", photo) && GetBool(comp, "bPauseGameInGallery", gallery) && !photo && !gallery;
}

bool Adapter::ClosePhotoMode(UObject* willie) {
    const PhotoState s = PhotoMode(willie);
    if (!s.component || (!s.open && !s.gallery)) return false;
    if (s.gallery) return Call(s.component, "ResetGallery").invoke();
    if (s.freeCam)                       // the view and the controller's input go back to the fighter first, as its own Close button does
        if (UObject* screen = PhotoScreen(s.component)) Call(screen, "CloseFreeCamera").invoke();
    return Call(s.component, "ResetPhotoMode").invoke();
}

void Adapter::QuitGame() {
    UObject* ksl = nullptr;
    if (UObject* cls = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(cls));
    Call q(ksl, "QuitGame");
    q.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UObject*>("SpecificPlayer", nullptr).set<uint8_t>("QuitPreference", 0).set<bool>("bIgnorePlatformRestrictions", true);
    if (!q.invoke()) ExitProcess(0);
}

// A Blueprint class that no loaded asset references yet (the zombie Willie on an arena map, for Infection): loaded by
// its object path through KismetSystemLibrary (MakeSoftClassPath -> Conv_SoftClassPathToSoftClassRef ->
// LoadClassAsset_Blocking). A hitch the first time; nullptr when the path does not resolve.
UClass* Adapter::LoadClassBlocking(const std::string& path) {
    // The library's default object, found once and checked by its slot on each reuse (a scan of the object array otherwise).
    static UObject* cachedKsl = nullptr;
    static int32_t cachedKslIndex = -1;
    if (!cachedKsl || ObjectAt(cachedKslIndex) != cachedKsl || IsGarbage(cachedKsl)) {
        cachedKsl = nullptr;
        if (UObject* cls = FindObject("KismetSystemLibrary", "Class")) cachedKsl = DefaultObject(reinterpret_cast<UClass*>(cls));
        cachedKslIndex = cachedKsl ? ObjectIndex(cachedKsl) : -1;
    }
    UObject* ksl = cachedKsl;
    if (!ksl) return nullptr;
    FStringArgHolder str(path);
    Call make(ksl, "MakeSoftClassPath");
    make.set("PathString", str.arg);
    if (!make.valid() || !make.invoke()) return nullptr;
    Call conv(ksl, "Conv_SoftClassPathToSoftClassRef");
    void* softPath = make.paramPtr("ReturnValue");
    if (!conv.valid() || !softPath) return nullptr;
    conv.setFrom("SoftClassPath", softPath);
    if (!conv.invoke()) return nullptr;
    Call load(ksl, "LoadClassAsset_Blocking");
    void* softRef = conv.paramPtr("ReturnValue");
    if (!load.valid() || !softRef) return nullptr;
    load.setFrom("AssetClass", softRef);
    return load.invoke() ? load.get<UClass*>("ReturnValue") : nullptr;
}

// What the stock pause screen's SETTINGS button does (decomp UI/UI_Pause_Eng.cpp LatentResume_Lf), minus removing the pause
// screen: Create, 'Go Back To' = the pause class, AddToViewport(99). The settings screen's Back and Esc then make the
// pause class (UI_DisplaySettings2.cpp:1508, 1718), which the Construct hook swallows in a session match.
UObject* Adapter::OpenStockScreen(const std::string& objectPath, const std::string& goBackToPath) {
    UClass* cls = LoadClassBlocking(objectPath);
    UClass* back = goBackToPath.empty() ? nullptr : LoadClassBlocking(goBackToPath);
    if (!cls || (!goBackToPath.empty() && !back)) {
        HSM_LOG("adapter: stock screen %s not opened: class %s would not load", objectPath.c_str(), cls ? goBackToPath.c_str() : objectPath.c_str());
        return nullptr;
    }
    Call make(WidgetLibrary(), "Create");
    make.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("WidgetType", cls).set<UObject*>("OwningPlayer", nullptr);
    UObject* w = make.valid() && make.invoke() ? make.get<UObject*>("ReturnValue") : nullptr;
    if (!w) { HSM_LOG("adapter: stock screen %s not opened: Create failed", objectPath.c_str()); return nullptr; }
    if (back) {
        UClass** slot = Field<UClass*>(w, "Go Back To");
        if (!slot) { HSM_LOG("adapter: stock screen %s has no 'Go Back To'; not opened", objectPath.c_str()); return nullptr; }
        *slot = back;
    }
    Call(w, "AddToViewport").set<int32_t>("ZOrder", 99).invoke();
    // The pause-screen search finds it at once: it is the widget that counts as the open menu now.
    pauseOpen_ = true; pauseWidget_ = w; pauseWidgetIndex_ = ObjectIndex(w); pauseIsMenu_ = false;
    pauseCheckAt_ = 0; pauseScanAt_ = 0; pauseArmedUntil_ = GetTickCount() + 2000;
    HSM_LOG("adapter: opened the game's screen %s", objectPath.c_str());
    return w;
}

bool Adapter::ScreenUp(UObject* w, int32_t index) { return w && ObjectAt(index) == w && InViewportNow(w); }

void Adapter::CloseScreen(UObject* w, int32_t index) {
    if (!w || ObjectAt(index) != w) return;
    Call(w, "RemoveFromParent").invoke();
    if (pauseWidget_ == w) { pauseOpen_ = false; pauseWidget_ = nullptr; pauseCheckAt_ = 0; pauseScanAt_ = 0; }
}

bool Adapter::PossessLocal(UObject* pawn) {
    if (!pawn) return false;
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) return false;
    Call(ctrl, "Possess").set<UObject*>("InPawn", pawn).invoke();
    return PlayerWillie(0) == pawn;
}

void Adapter::SwallowTavernHub(bool on) { g_swallowHub = on; }

void Adapter::ConsoleCommand(const std::string& command) {
    UObject* ksl = nullptr;
    if (UObject* cls = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(cls));
    FStringArgHolder cmd(command);
    Call(ksl, "ExecuteConsoleCommand").set<UObject*>("WorldContextObject", worldctx::For(world_)).set("Command", cmd.arg).set<UObject*>("SpecificPlayer", nullptr).invoke();
}

bool Adapter::IsDead(UObject* willie) { bool d = false; return GetBool(willie, "DED", d) && d; }

// Every weapon Blueprint derives from ModularWeaponBP_C (re/out/bp/_class_summary.tsv); the Willie's weapon fields are
// typed ModularWeaponBP_C, fists and feet included. Owner sync walks the class chain, comparing names by FName once the
// first match has shown it (FNames live as long as the process; class objects may be reloaded).
bool Adapter::IsWeapon(UObject* actor) {
    if (!subclassWeapons_) return ClassNamed(actor, kWeaponClass);
    for (UClass* c = actor ? ClassOf(actor) : nullptr; c; c = SuperOf(c)) {
        const FName n = ObjectFName(reinterpret_cast<UObject*>(c));
        if (weaponNameKnown_) {
            if (n.index == weaponName_.index && n.number == weaponName_.number) return true;
        } else if (SameNameAscii(NameToString(n), kWeaponClass)) {
            weaponName_ = n;
            weaponNameKnown_ = true;
            return true;
        }
    }
    return false;
}

bool Adapter::IsBodyWeapon(UObject* actor) {
    if (!actor) return false;
    const std::string cls = ObjectName(reinterpret_cast<UObject*>(ClassOf(actor)));
    for (const char* body : kBodyWeaponClasses) if (cls == body) return true;
    return false;
}

UObject* Adapter::FighterOf(UObject* actor) {
    for (int depth = 0; actor && depth < 4; ++depth) {
        if (IsWillie(actor)) return actor;
        if (IsWeapon(actor)) {
            if (UObject* holder = LastWeaponParent(WeaponParents(actor))) return holder;
            UObject** last = Field<UObject*>(actor, "Last Parent");
            return last ? *last : nullptr;              // thrown weapons credit their last holder
        }
        Call c(actor, "GetAttachParentActor");
        actor = c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
    }
    return nullptr;
}

std::vector<UObject*> Adapter::AllWillies() {
    std::vector<UObject*> out;
    // Destroyed fighters stay in the object array until garbage collection; once the destroy is over only their
    // garbage flag tells them apart (the purges destroyed them again every second, test 2).
    // Class names match exactly, so the zombie class (a child of Willie_BP_C, no new fields) is its own match: without it the
    // Zombies format's bots are invisible to every scan (#561). One pass over the object array for both, each class named
    // once; fighters first, then zombies, as two scans gave them.
    std::vector<UObject*> zombies;
    std::unordered_map<const UClass*, int> kindOf;   // 0 neither, 1 Willie_BP_C, 2 zombie
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* w = ObjectAt(i);
        if (!w || IsDefaultObject(w) || IsGarbage(w)) continue;
        const UClass* c = ClassOf(w);
        auto it = kindOf.find(c);
        if (it == kindOf.end()) {
            int kind = 0;
            if (LiveClass(c)) {
                const std::string name = ObjectName(reinterpret_cast<const UObject*>(c));
                kind = name == kWillieClass ? 1 : name == kZombieClass ? 2 : 0;
            }
            it = kindOf.emplace(c, kind).first;
        }
        if (it->second == 0) continue;
        if ((destroyAware_ && BeingDestroyed(w)) || IsParked(w)) continue;
        (it->second == 1 ? out : zombies).push_back(w);
    }
    out.insert(out.end(), zombies.begin(), zombies.end());
    return out;
}

// One pass over the object array; each class is tested once per pass (class objects may be reloaded between passes).
std::vector<UObject*> Adapter::WeaponActors() {
    std::vector<UObject*> out;
    std::unordered_map<UClass*, bool> weaponClass;
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || IsDefaultObject(o) || IsGarbage(o)) continue;
        auto it = weaponClass.find(ClassOf(o));
        if (it == weaponClass.end()) it = weaponClass.emplace(ClassOf(o), IsWeapon(o)).first;
        if (it->second && (!destroyAware_ || !BeingDestroyed(o))) out.push_back(o);
    }
    return out;
}

Adapter::DropClear Adapter::DestroyDroppedWeapons(const std::function<bool(UObject*)>& levelStart) {
    DropClear out;
    for (UObject* w : WeaponActors()) {
        const FObjArray* parents = WeaponParents(w);
        if (!parents) continue;                                  // not a modular weapon after all
        DropCandidate c;
        c.bodyWeapon = IsBodyWeapon(w);
        c.beingDestroyed = BeingDestroyed(w);
        c.hasParent = LastWeaponParent(parents) != nullptr;
        for (int32_t i = 0; i < parents->num && !c.inHand; ++i) {   // in a hand of any holder
            UObject* holder = parents->data[i];
            if (!holder) continue;
            UObject** right = Field<UObject*>(holder, "Weapon R");
            UObject** left = Field<UObject*>(holder, "Weapon L");
            c.inHand = (right && *right == w) || (left && *left == w);
        }
        if (!c.hasParent && !c.bodyWeapon) {
            c.levelStart = levelStart && levelStart(w);
        }
        switch (ClearableDrop(c)) {
            case DropVerdict::Clear: DestroyActor(w); ++out.destroyed; break;
            case DropVerdict::KeepHeld: ++out.held; break;
            case DropVerdict::KeepSheathed: ++out.sheathed; break;
            case DropVerdict::KeepLevel: ++out.level; break;
            case DropVerdict::KeepOther: break;
        }
    }
    return out;
}

std::vector<UObject*> Adapter::LevelWeapons() {
    std::vector<UObject*> out;
    for (UObject* w : WeaponActors()) {
        if (IsBodyWeapon(w)) continue;
        const FObjArray* parents = WeaponParents(w);
        UObject** last = Field<UObject*>(w, "Last Parent");
        if (parents && !LastWeaponParent(parents) && last && !*last) out.push_back(w);
    }
    return out;
}

FRotator Adapter::ActorRotation(UObject* actor) {
    Call c(actor, "K2_GetActorRotation");
    return c.invoke() ? c.get<FRotator>("ReturnValue") : FRotator{};
}

UObject* Adapter::SpawnActorAt(UClass* cls, const FVector& at, const FRotator& rot) {
    if (!cls || !statics_ || !world_) return nullptr;
    FTransform t; t.translation = at;
    Call begin(statics_, "BeginDeferredActorSpawnFromClass");
    begin.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("ActorClass", cls).set("SpawnTransform", t)
         .set<uint8_t>("CollisionHandlingOverride", 1).set<UObject*>("Owner", nullptr).set<uint8_t>("TransformScaleMethod", 1);
    UObject* a = begin.invoke() ? begin.get<UObject*>("ReturnValue") : nullptr;
    if (!a) return nullptr;
    Call finish(statics_, "FinishSpawningActor");
    finish.set<UObject*>("Actor", a).set("SpawnTransform", t).set<uint8_t>("TransformScaleMethod", 1);
    a = finish.invoke() ? finish.get<UObject*>("ReturnValue") : nullptr;
    if (!a) return nullptr;
    Call move(a, "K2_SetActorLocationAndRotation");
    move.set<FVector>("NewLocation", at).set<FRotator>("NewRotation", rot).set<bool>("bSweep", false).set<bool>("bTeleport", true);
    move.invoke();
    return a;
}

namespace {
// One loot item's state is one passport struct on the actor; the save object keeps that struct type in an array (docs/PLAN_CRYPTS_COOP.md, PR D2).
struct ItemFields { const char* actor; const char* save; };
bool ItemFieldsFor(uint8_t kind, ItemFields& f) {
    if (kind == hsm::crypt::kItemWeapon) { f = {"Weapon Passport", "Available Weapons 1H"}; return true; }
    if (kind == hsm::crypt::kItemArmor) { f = {"Armor Passport", "Available Custom Armor"}; return true; }
    return false;
}
}

// The save array's header (data, num, max) points at the actor's own passport struct for the one SaveGameToSlot call, which only reads it,
// and is reset to empty before anything else can run: the engine never owns or frees that memory.
bool Adapter::ExportItemState(UObject* item, uint8_t kind, std::vector<uint8_t>& out) {
    out.clear();
    ItemFields f;
    if (!item || !ItemFieldsFor(kind, f)) return false;
    FProperty* src = FindProperty(ClassOf(item), f.actor);
    if (!src || PropertyType(src) != "StructProperty") return false;
    UObject* sg = NewSaveObject();
    FProperty* arr = sg ? FindProperty(ClassOf(sg), f.save) : nullptr;
    if (!arr || PropertyType(arr) != "ArrayProperty") return false;
    FByteArray* head = reinterpret_cast<FByteArray*>(reinterpret_cast<uint8_t*>(sg) + PropertyOffset(arr));
    if (head->data || head->num != 0) return false;                       // not the empty default: do not guess
    head->data = reinterpret_cast<uint8_t*>(item) + PropertyOffset(src);
    head->num = head->max = 1;
    const bool saved = SaveToMemory(sg, out);
    *head = FByteArray{};                                                  // the save object owns nothing again
    std::string why;
    if (!saved || !hsm::CheckPassportSave(out.data(), out.size(), &why, hsm::crypt::kMaxItemBytes)) {
        if (saved) HSM_LOG("adapter: an item's save file fails the loadout check (%s)", why.c_str());
        out.clear();
        return false;
    }
    return true;
}

UObject* Adapter::SpawnItemFromState(const std::vector<uint8_t>& blob, uint8_t kind, UClass* cls, const FVector& at, const FRotator& rot, std::string& why) {
    ItemFields f;
    if (!cls || !statics_ || !world_ || !ItemFieldsFor(kind, f)) { why = "no world or class"; return nullptr; }
    FProperty* dst = FindProperty(cls, f.actor);
    if (!dst || PropertyType(dst) != "StructProperty") { why = "the class has no passport"; return nullptr; }
    if (!hsm::CheckPassportSave(blob.data(), blob.size(), &why, hsm::crypt::kMaxItemBytes)) return nullptr;
    UObject* sg = LoadPassportSave(blob);
    FProperty* arr = sg ? FindProperty(ClassOf(sg), f.save) : nullptr;
    const FByteArray* head = arr ? reinterpret_cast<const FByteArray*>(reinterpret_cast<uint8_t*>(sg) + PropertyOffset(arr)) : nullptr;
    if (!head || !head->data || head->num != 1) { why = "the save file holds no item"; return nullptr; }
    FTransform t; t.translation = at;
    Call begin(statics_, "BeginDeferredActorSpawnFromClass");
    begin.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("ActorClass", cls).set("SpawnTransform", t)
         .set<uint8_t>("CollisionHandlingOverride", 1).set<UObject*>("Owner", nullptr).set<uint8_t>("TransformScaleMethod", 1);
    UObject* a = begin.invoke() ? begin.get<UObject*>("ReturnValue") : nullptr;
    if (!a) { why = "the spawn failed"; return nullptr; }
    CopyPropertyValue(dst, reinterpret_cast<uint8_t*>(a) + PropertyOffset(dst), head->data);   // as the loot point's SetStructurePropertyByName, before FinishSpawningActor
    Call finish(statics_, "FinishSpawningActor");
    finish.set<UObject*>("Actor", a).set("SpawnTransform", t).set<uint8_t>("TransformScaleMethod", 1);
    a = finish.invoke() ? finish.get<UObject*>("ReturnValue") : nullptr;
    if (!a) { why = "finishing the spawn failed"; return nullptr; }
    Call move(a, "K2_SetActorLocationAndRotation");
    move.set<FVector>("NewLocation", at).set<FRotator>("NewRotation", rot).set<bool>("bSweep", false).set<bool>("bTeleport", true);
    move.invoke();
    return a;
}

namespace {
// An armour piece's class: BP_Armor_Master_C and its children carry both.
bool ArmorClass(UClass* cls) { return FindProperty(cls, "Armor Passport") && FindProperty(cls, "Armor Slot"); }
}

std::vector<UObject*> Adapter::LooseArmor() {
    std::vector<UObject*> out;
    std::unordered_map<UClass*, bool> armorClass;
    UClass* master = FindClass(kArmorClass);   // a class test by the chain: no property lookups by name over ~80k objects
    if (!master) return out;
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || IsDefaultObject(o) || IsGarbage(o)) continue;
        UClass* const cls = ClassOf(o);
        auto it = armorClass.find(cls);
        if (it == armorClass.end()) {   // #4373: a stale object's class pointer is no class; test it before walking its supers
            const bool live = LiveClass(cls);
            if (!live) HSM_LOG("adapter: loose armour scan skipped object %d: its class %p is not a live class", i, static_cast<const void*>(cls));
            it = armorClass.emplace(cls, live && IsA(o, master) && ArmorClass(cls)).first;
        }
        if (!it->second || (destroyAware_ && BeingDestroyed(o))) continue;
        Call parent(o, "GetAttachParentActor");
        if (parent.invoke() && !parent.get<UObject*>("ReturnValue")) out.push_back(o);
    }
    return out;
}

// A quiver a fighter wears is a free-standing physics actor held to the pelvis by a constraint (Willie_BP.cpp Attach_Bolt_Quiver),
// so it has no attach parent. Both ends of the link are tested: the quiver's MyWillie and that fighter's Attached Bolt Quiver.
bool Adapter::WornGear(UObject* actor) {
    if (!actor) return false;
    Call parent(actor, "GetAttachParentActor");
    if (parent.invoke() && parent.get<UObject*>("ReturnValue")) return true;
    return QuiverWorn(actor);
}

bool Adapter::QuiverWorn(UObject* actor) {
    if (!actor) return false;
    UObject** const owner = Field<UObject*>(actor, "MyWillie");
    if (!owner || !*owner || IsGarbage(*owner) || (destroyAware_ && BeingDestroyed(*owner))) return false;
    UObject** const worn = Field<UObject*>(*owner, "Attached Bolt Quiver");
    return worn && *worn == actor;
}

// ---------------------------------------------------------------- crossbows (experimental; the owner's crossbow test)
// The game's crossbow is a Blueprint ranged weapon (BP_Weapon_Ranged_Weapon_Crossbow_Light_C) that fires BP_Weapon_Ranged_Projectle_Bolt_1_C
// ("Projectle" is the game's spelling) from a bolt quiver the fighter wears ("Attached Bolt Quiver"). The names are the game's
// (match/hsm_team_kit.h); the class objects exist only while a loaded asset references them.
namespace {
constexpr const char* kCrossbowClass = kCrossbowClassName;
constexpr const char* kBoltClass = kCrossbowBoltClassName;
constexpr int32_t kCrossbowStartBolts = 8;

std::string Squash(const std::string& s) {      // the index's normal form: lowercase letters and digits only
    std::string o;
    for (char c : s) if (std::isalnum(static_cast<unsigned char>(c))) o.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    return o;
}

// The class by its exact name, else the Blueprint class whose name matches ignoring case and underscores (the game's real
// spelling may differ from the index's normalized one). Null: not loaded. A miss is a walk over every object (FindClass's
// four kinds, then this one), so a name that missed is not looked for again for kLooseMissMs: Roulette and One Crossbow ask
// for each fighter every tick, and a miss each time stalled whole frames.
constexpr uint64_t kLooseMissMs = 1000;
UClass* FindClassLoose(const char* exact) {
    if (UClass* c = FindClass(exact)) return c;
    static std::map<std::string, uint64_t> missedAt;
    const uint64_t now = GetTickCount64();
    if (auto it = missedAt.find(exact); it != missedAt.end() && now - it->second < kLooseMissMs) return nullptr;
    const std::string want = Squash(exact);
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || Squash(ObjectName(o)) != want) continue;
        if (ObjectName(reinterpret_cast<UObject*>(ClassOf(o))).find("Class") != std::string::npos) {
            missedAt.erase(exact);
            return reinterpret_cast<UClass*>(o);
        }
    }
    missedAt[exact] = now;
    return nullptr;
}
}  // namespace

bool Adapter::CrossbowAvailable(bool log) {
    UClass* weapon = FindClassLoose(kCrossbowClass);
    UClass* bolt = FindClassLoose(kBoltClass);
    if (log)
        HSM_LOG("crossbow: class %s %s, bolt class %s %s", weapon ? ObjectName(reinterpret_cast<UObject*>(weapon)).c_str() : kCrossbowClass,
                weapon ? "found" : "missing", bolt ? ObjectName(reinterpret_cast<UObject*>(bolt)).c_str() : kBoltClass, bolt ? "found" : "missing");
    return weapon && bolt;
}

UClass* Adapter::CrossbowBoltClass() {
    if (boltClass_ && StillValid(reinterpret_cast<UObject*>(boltClass_), boltClassIndex_)) return boltClass_;
    boltClass_ = FindClass("BP_Weapon_Ranged_Projectle_Bolt_1_C");   // the class Event Add Bolt spawns (build 26568321)
    if (!boltClass_) boltClass_ = FindClassLoose(kBoltClass);
    boltClassIndex_ = boltClass_ ? ObjectIndex(reinterpret_cast<UObject*>(boltClass_)) : -1;
    return boltClass_;
}

int Adapter::KeepQuiverFull(UObject* willie) {
    UClass* cls = willie ? FindClassLoose(kCrossbowClass) : nullptr;
    if (!cls) return -1;
    bool holds = false;
    for (const char* hand : {"Weapon R", "Weapon L"}) {
        UObject* held = ObjectIn(Field<UObject*>(willie, hand));
        if (held && !IsGarbage(held) && IsA(held, cls)) holds = true;
    }
    if (!holds) return -1;
    UObject** quiver = Field<UObject*>(willie, "Attached Bolt Quiver");
    if (!quiver || !*quiver || IsGarbage(*quiver) || (destroyAware_ && BeingDestroyed(*quiver))) {
        Call(willie, "Attach Empty Quiver").invoke();
        quiver = Field<UObject*>(willie, "Attached Bolt Quiver");
    }
    int32_t* count = quiver && *quiver ? Field<int32_t>(*quiver, "Projectile Count") : nullptr;
    if (!count) return 0;
    const int before = *count, after = EndlessBolts(before, kCrossbowStartBolts);
    if (after == before) return 0;
    *count = after;
    Call(*quiver, "Rearrange Projectiles").invoke();   // racks the bolts on the quiver mesh, as GiveCrossbow does
    if (int32_t* inQuiver = Field<int32_t>(willie, "Bolts in Quiver")) *inQuiver = after;
    return after - before;
}

// The crossbow `willie` holds in either hand, else null.
static UObject* HeldCrossbow(UObject* willie) {
    UClass* cls = willie ? FindClassLoose(kCrossbowClass) : nullptr;
    if (!cls) return nullptr;
    for (const char* hand : {"Weapon R", "Weapon L"}) {
        UObject* held = ObjectIn(Field<UObject*>(willie, hand));
        if (held && !IsGarbage(held) && IsA(held, cls)) return held;
    }
    return nullptr;
}

// "Event Load String" draws the string onto its peg (String Loaded, what fire and Load Bolt gate on), "Event Add Bolt"
// spawns the bolt and the game seats it itself a second later ("Event Load Bolt" with that bolt). String Loaded is also
// set directly in case the string event is missing or blocked (Block String Loading). A crossbow whose Load Bolt takes
// no bolt (an older game build) is seated here.
bool Adapter::ArmCrossbow(UObject* willie) {
    UObject* x = HeldCrossbow(willie);
    if (!x) return false;
    Call string(x, "Event Load String");
    if (string.valid()) string.invoke();
    Call add(x, "Event Add Bolt");
    bool armed = SetBool(x, "String Loaded", true) && add.invoke();
    Call load(x, "Event Load Bolt");
    if (armed && load.valid() && !FindProperty(load.function(), "Loaded Ammo")) armed = load.invoke();
    return armed;
}

int Adapter::CrossbowArmed(UObject* willie) {
    UObject* x = HeldCrossbow(willie);
    if (!x) return -1;
    bool loaded = false;
    return GetBool(x, "String Loaded", loaded) && loaded ? 1 : 0;
}

int Adapter::TakeCrossbow(UObject* willie) {
    UClass* cls = willie ? FindClassLoose(kCrossbowClass) : nullptr;
    if (!cls) return 0;
    int taken = 0;
    for (int h = 0; h < 2; ++h) {
        UObject* x = ObjectIn(Field<UObject*>(willie, h == 0 ? "Weapon R" : "Weapon L"));
        if (!x || IsGarbage(x) || !IsA(x, cls)) continue;
        uint8_t* grip = Field<uint8_t>(willie, h == 0 ? "R_GripType_Current" : "L_GripType_Current");
        if (grip && *grip != 0) {                       // the hand lets go first, as DropHeldWeapons does
            Call c(willie, h == 0 ? "Set Up Right Hand Weapon" : "Set Up Left Hand Weapon");
            c.set<bool>(h == 0 ? "Dropped With no Damage" : "Dropped with No Damage", true);
            c.invoke();
        }
        DestroyActor(x);
        ++taken;
    }
    return taken;
}

bool Adapter::GiveCrossbow(UObject* willie, bool arm) {
    UClass* cls = willie ? FindClassLoose(kCrossbowClass) : nullptr;
    if (!cls) { HSM_LOG("crossbow: not given, the class is missing"); return false; }
    // An occupied right hand lets go first, as a fallen bot's loot does (a grip type of 0 would destroy the weapon).
    UObject* held = ObjectIn(Field<UObject*>(willie, "Weapon R"));
    uint8_t* grip = Field<uint8_t>(willie, "R_GripType_Current");
    if (held && !IsBodyWeapon(held) && grip && *grip != 0) {
        Call drop(willie, "Set Up Right Hand Weapon");
        drop.set<bool>("Dropped With no Damage", true);
        drop.invoke();
    }
    FVector at = ActorLocation(willie);
    at.z += 60;
    UObject* x = SpawnActorAt(cls, at, ActorRotation(willie));
    if (!x) { HSM_LOG("crossbow: not given, spawning %s failed", kCrossbowClass); return false; }
    Call take(willie, "Set Up Right Hand Weapon");
    take.set<UObject*>("Weapon R", x);
    const bool called = take.invoke();
    UObject** now = Field<UObject*>(willie, "Weapon R");
    const bool inHand = called && now && *now == x;

    // The quiver a reload draws from. "Attach Empty Quiver" spawns a BP_Quiver_Bolt_1_C (Projectile Count 0), attaches
    // it at the Quiver_Slot_L socket and stores it in the Willie's "Attached Bolt Quiver"; the crossbow's reload gates
    // on that actor's "Projectile Count". A fighter that already wears one keeps it, as Willie's own respawn path
    // checks the same field before spawning another.
    UObject** quiver = Field<UObject*>(willie, "Attached Bolt Quiver");
    if (!quiver || !*quiver || IsGarbage(*quiver) || (destroyAware_ && BeingDestroyed(*quiver))) {
        Call(willie, "Attach Empty Quiver").invoke();
        quiver = Field<UObject*>(willie, "Attached Bolt Quiver");
    }
    int32_t bolts = -1;
    if (quiver && *quiver) {
        bolts = kCrossbowStartBolts;   // GI Settings' "Carried Bolt Count" is the save file's setting, 0 without one
        if (UObject* gi = GameInstance())
            if (int32_t* carried = Field<int32_t>(gi, "Carried Bolt Count"))
                if (*carried > 0) bolts = *carried;
        if (!arm) bolts = 0;                            // Roulette's crossbow: an empty quiver, nothing to reload
        if (int32_t* n = Field<int32_t>(*quiver, "Projectile Count")) *n = bolts;
        Call(*quiver, "Rearrange Projectiles").invoke();   // racks the bolts on the quiver mesh, as the game's respawn path does
        if (int32_t* inQuiver = Field<int32_t>(willie, "Bolts in Quiver")) *inQuiver = bolts;
    }

    // Hand it armed (ArmCrossbow). A step that fails to invoke just leaves the cocking to the game's own reload, which
    // now has the quiver it needs. Roulette's crossbow (an empty quiver) stays unarmed.
    const bool armed = inHand && bolts > 0 && ArmCrossbow(willie);
    HSM_LOG("adapter: crossbow given to %s: in hand %s, quiver %s, %d bolt(s), %s", ObjectName(willie).c_str(), inHand ? "yes" : "NO",
            quiver && *quiver ? "yes" : "NO", bolts, armed ? "string drawn, bolt on its way" : "not armed");
    if (!inHand) DestroyActor(x);                   // never leave a loose crossbow behind a failed pick-up
    return inHand;
}

int Adapter::DropHeldWeapons(UObject* willie) {
    int dropped = 0;
    if (!willie) return 0;
    for (int h = 0; h < 2; ++h) {
        UObject* held = ObjectIn(Field<UObject*>(willie, h == 0 ? "Weapon R" : "Weapon L"));
        uint8_t* grip = Field<uint8_t>(willie, h == 0 ? "R_GripType_Current" : "L_GripType_Current");
        if (!held || IsBodyWeapon(held) || !grip || *grip == 0) continue;
        Call c(willie, h == 0 ? "Set Up Right Hand Weapon" : "Set Up Left Hand Weapon");
        c.set<bool>(h == 0 ? "Dropped With no Damage" : "Dropped with No Damage", true);
        if (c.invoke()) ++dropped;
    }
    return dropped;
}

bool Adapter::ShedArmour(UObject* willie, uint32_t seed) {
    if (!willie) return false;
    Call att(willie, "GetAttachedActors");
    att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", false);
    FObjArray* arr = att.invoke() ? static_cast<FObjArray*>(att.paramPtr("OutActors")) : nullptr;
    if (!arr || arr->num <= 0 || arr->num > 256) return false;
    std::vector<UObject*> worn;
    for (int32_t i = 0; i < arr->num; ++i) {
        UObject* a = arr->data[i];
        if (!a || !ArmorClass(ClassOf(a)) || !Field<uint8_t>(a, "Armor Slot")) continue;
        if (ObjectName(reinterpret_cast<UObject*>(ClassOf(a))).find("Panties") != std::string::npos) continue;   // never shed
        worn.push_back(a);
    }
    std::sort(worn.begin(), worn.end());
    UObject* mesh = MeshOf(willie);
    for (size_t k : LootPicks(worn.size(), 1, seed)) {
        UObject* piece = worn[k];
        Call t(piece, "GetTransform");
        if (!t.invoke()) continue;
        Call remove(willie, "Remove Armor");
        remove.set<FTransform>("SpawnTransform", t.get<FTransform>("ReturnValue")).set<uint8_t>("Slot", *Field<uint8_t>(piece, "Armor Slot"))
            .set<UObject*>("Disable Collision With", mesh);
        ScriptHookBypass bypass;   // our own call (the Remove Armor observer still reports it)
        return remove.valid() && remove.invoke();
    }
    return false;
}

namespace {
struct LinearColor { float r, g, b, a; };

// One passport colour field takes the kit colour with its own alpha kept: FabricColor3's smuggles the steel type
// (Willie_BP reads floor(A*20)-1 out of it), and no colour's alpha is ours to change. An alpha that is not a finite
// number carries nothing, so 1 goes in there.
void PutColorKeepAlpha(uint8_t* field, const LinearColor& want) {
    LinearColor old, put = want;
    std::memcpy(&old, field, sizeof old);
    put.a = std::isfinite(old.a) ? old.a : 1.f;
    std::memcpy(field, &put, sizeof put);
}

// An armour piece's colour lives in its passport (the three fabric colours, and the leather colour on cloth); the
// game's own Setup Armor Material then pushes them into the layer-associated 'Color Tint' parameters of a material,
// which a by-name SetVectorParameterValue never reaches. So the passport is always rewritten (after the game reset a
// piece to its own colours a re-push costs the same as the first) and the setup is always run, once per material of
// the mesh, a plain material made dynamic first (what the piece's own construction script does). True when the setup
// ran; `pushed` (pieces) and `madeDynamic` (materials) feed the tester's log line.
bool RetintPassport(UObject* armor, FProperty* const (&colors)[3], FProperty* leather, const LinearColor& want, int& pushed, int& madeDynamic) {
    uint8_t* passport = Field<uint8_t>(armor, "Armor Passport");
    UObject** meshPtr = Field<UObject*>(armor, "Armor Mesh Skeletal");
    if (!passport || !meshPtr || !*meshPtr) return false;
    for (FProperty* c : colors) if (c) PutColorKeepAlpha(passport + PropertyOffset(c), want);
    if (leather) PutColorKeepAlpha(passport + PropertyOffset(leather), want);
    Call n(*meshPtr, "GetNumMaterials"); n.invoke();
    int32_t count = n.get<int32_t>("ReturnValue");
    bool ran = false;
    for (int32_t m = 0; m < count && m < 32; ++m) {
        Call gm(*meshPtr, "GetMaterial"); gm.set<int32_t>("ElementIndex", m).invoke();
        UObject* mat = gm.get<UObject*>("ReturnValue");
        if (!ClassNamed(mat, "MaterialInstanceDynamic")) {
            Call make(*meshPtr, "CreateDynamicMaterialInstance");      // SourceMaterial null: the slot's current material
            make.set<int32_t>("ElementIndex", m);
            mat = make.invoke() ? make.get<UObject*>("ReturnValue") : nullptr;
            if (mat) ++madeDynamic;
        }
        if (!mat) continue;
        Call setup(armor, "Setup Armor Material");
        // Core (build 26568321): true for the piece's own mesh, as the game's own call passes it (BP_Armor_Master.cpp:473):
        // the piece's Steel Type. False is for the meshes merged onto it.
        setup.set<UObject*>("AddedArmorMesh", *meshPtr).set<bool>("Core", true).setFrom("Passport", passport).set<UObject*>("SetupArmorDynamicMaterial", mat);
        if (setup.invoke()) ran = true;
    }
    if (ran) ++pushed;
    return ran;
}
bool IsArmorPiece(UObject* o) { return o && (ClassNamed(o, kArmorClass) || FindProperty(ClassOf(o), "Armor Passport")); }
}  // namespace

int Adapter::TintArmor(UObject* willie, float r, float g, float b) {
    Call att(willie, "GetAttachedActors");
    att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", true);
    if (!att.invoke()) return 0;
    FObjArray* arr = static_cast<FObjArray*>(att.paramPtr("OutActors"));
    UObject* st = FindObject(kArmorStruct, "UserDefinedStruct");
    if (!arr || !st || arr->num <= 0 || arr->num > 256) return 0;
    const LinearColor want{r, g, b, 1};
    FProperty* colors[] = {FindPropertyPrefix(st, "FabricColor1_"), FindPropertyPrefix(st, "FabricColor2_"), FindPropertyPrefix(st, "FabricColor3_")};
    FProperty* leather = FindPropertyPrefix(st, "LeatherColor_");
    int changed = 0, madeDynamic = 0;
    for (int32_t i = 0; i < arr->num; ++i) {
        UObject* armor = arr->data[i];
        if (!IsArmorPiece(armor)) continue;
        const KitSlot slot = SlotForArmorClass(ObjectName(reinterpret_cast<UObject*>(ClassOf(armor))));   // leather only on cloth, as the kit does
        RetintPassport(armor, colors, slot == KitSlot::Cloth ? leather : nullptr, want, changed, madeDynamic);
    }
    return changed;
}

// ---- Team kit (match/hsm_team_kit.h). The vector parameters of a material instance and of the instances it is made from,
// read from the reflected VectorParameterValues array (the overrides each level of the chain holds); the base material's
// own defaults are not listed there, so a parameter no instance overrides is not seen. Each distinct name is logged once
// per session with the slot kind it was seen on: the output of the owner's in-game spike.
namespace {
struct FArrayHeader { uint8_t* data = nullptr; int32_t num = 0, max = 0; };
struct VectorParamLayout {
    bool ok = false;
    int32_t nameOffset = 0, stride = 0;   // the parameter name's offset in an element (ParameterInfo.Name), the element size
};
const VectorParamLayout& ParamLayout() {
    static const VectorParamLayout l = [] {
        VectorParamLayout v;
        UObject* vpv = FindStruct("VectorParameterValue");
        UObject* info = FindStruct("MaterialParameterInfo");
        FProperty* pi = vpv ? StructMember(vpv, "ParameterInfo") : nullptr;
        FProperty* pv = vpv ? StructMember(vpv, "ParameterValue") : nullptr;
        FProperty* guid = vpv ? StructMember(vpv, "ExpressionGUID") : nullptr;
        FProperty* nm = info ? StructMember(info, "Name") : nullptr;
        if (!pi || !pv || !guid || !nm) return v;
        v.nameOffset = PropertyOffset(pi) + PropertyOffset(nm);
        int32_t end = 0;
        for (FProperty* p : {pi, pv, guid}) end = std::max(end, PropertyOffset(p) + PropertySize(p));
        v.stride = (end + 3) & ~3;
        v.ok = v.stride >= 32 && v.stride <= 128;
        return v;
    }();
    return l;
}

// Collects the distinct vector parameter names up the instance chain of `mat` (at most 6 levels).
void VectorParamNames(UObject* mat, std::vector<FName>& out) {
    const VectorParamLayout& L = ParamLayout();
    if (!L.ok) return;
    for (int depth = 0; mat && depth < 6; ++depth) {
        const FArrayHeader* h = Field<FArrayHeader>(mat, "VectorParameterValues");
        if (!h) break;   // a plain Material: its parameters are not reflected
        if (h->data && h->num > 0 && h->num <= 256)
            for (int32_t i = 0; i < h->num; ++i) {
                FName n{};
                std::memcpy(&n, h->data + size_t(i) * size_t(L.stride) + size_t(L.nameOffset), sizeof n);
                if (n.index <= 0 || NameToString(n).empty()) continue;
                bool known = false;
                for (const FName& o : out) if (o.index == n.index && o.number == n.number) { known = true; break; }
                if (!known && out.size() < 64) out.push_back(n);
            }
        UObject** parent = Field<UObject*>(mat, "Parent");
        mat = parent ? *parent : nullptr;
    }
}
}  // namespace

void Adapter::NoteKitParam(KitSlot slot, const std::string& name, bool tintable) {
    std::set<std::string>& seen = kitParamsSeen_[size_t(slot)];
    if (seen.size() >= 64 || !seen.insert(name).second) return;
    HSM_LOG("tint: %s material parameter \"%s\" (%s)", KitSlotName(slot), name.c_str(), tintable ? "colour, set" : "left alone");
}

// Sets the colour on every tintable vector parameter of every material of one mesh component. The dynamic material
// instance is made once: GetMaterial hands the component's own back on later calls. Returns how many were set.
int Adapter::TintMesh(UObject* mesh, KitSlot slot, TeamKit kit, int team) {
    if (!mesh) return 0;
    const Rgba plain = KitColor(kit, slot, team), trim = KitColor(kit, slot, team, true);
    if (plain.a == 0.f) return 0;
    Call n(mesh, "GetNumMaterials");
    if (!n.invoke()) return 0;
    const int32_t count = n.get<int32_t>("ReturnValue");
    int set = 0;
    for (int32_t m = 0; m < count && m < 16; ++m) {
        Call gm(mesh, "GetMaterial"); gm.set<int32_t>("ElementIndex", m);
        if (!gm.invoke()) continue;
        UObject* mat = gm.get<UObject*>("ReturnValue");
        if (!mat) continue;
        if (!ClassNamed(mat, "MaterialInstanceDynamic")) {
            Call make(mesh, "CreateDynamicMaterialInstance");      // SourceMaterial null: the slot's current material
            make.set<int32_t>("ElementIndex", m);
            mat = make.invoke() ? make.get<UObject*>("ReturnValue") : nullptr;
            if (!mat) continue;
        }
        std::vector<FName> names;
        VectorParamNames(mat, names);
        for (const FName& pn : names) {
            const std::string name = NameToString(pn);
            const bool ok = IsTintableParam(name);
            NoteKitParam(slot, name, ok);
            if (!ok) continue;
            const Rgba& c = IsTrimParam(name) && slot == KitSlot::Shield ? trim : plain;
            const LinearColor want{c.r, c.g, c.b, 1.f};
            Call put(mat, "SetVectorParameterValue");
            put.setName("ParameterName", pn).set("Value", want);
            if (put.invoke()) ++set;
        }
    }
    return set;
}

uint64_t Adapter::GearSignature(UObject* willie) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](const void* p) { h = (h ^ uint64_t(reinterpret_cast<uintptr_t>(p))) * 1099511628211ull; };
    Call att(willie, "GetAttachedActors");
    att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", true);
    if (att.invoke()) {
        const FObjArray* arr = static_cast<const FObjArray*>(att.paramPtr("OutActors"));
        if (arr && arr->data && arr->num > 0 && arr->num <= 256) for (int32_t i = 0; i < arr->num; ++i) mix(arr->data[i]);
    }
    for (const char* hand : {"Weapon R", "Weapon L"}) { UObject** held = Field<UObject*>(willie, hand); mix(held ? *held : nullptr); }
    return h;
}

namespace {
// The Willie fields the zombie traits touch (match/hsm_modes.h), resolved once per class.
struct InfectedFields {
    FProperty* zombie = nullptr;
    std::vector<int32_t> painDoubles;
    std::vector<FProperty*> painBools;
    FProperty* consciousness = nullptr;
    std::string consciousnessName;
};
const InfectedFields& InfectedFieldsFor(const UClass* cls) {
    static std::map<const UClass*, InfectedFields> cache;
    auto it = cache.find(cls);
    if (it != cache.end()) return it->second;
    InfectedFields f;
    if (FProperty* p = FindProperty(cls, kInfectedZombieFlag); p && PropertyType(p) == "BoolProperty") f.zombie = p;
    for (const char* n : kInfectedPainDoubles)
        if (FProperty* p = FindProperty(cls, n); p && PropertyType(p) == "DoubleProperty") f.painDoubles.push_back(PropertyOffset(p));
    for (const char* n : kInfectedPainBools)
        if (FProperty* p = FindProperty(cls, n); p && PropertyType(p) == "BoolProperty") f.painBools.push_back(p);
    for (const char* n : kInfectedConsciousnessFields)
        if (FProperty* p = FindProperty(cls, n); p && PropertyType(p) == "DoubleProperty") { f.consciousness = p; f.consciousnessName = n; break; }
    return cache.emplace(cls, std::move(f)).first->second;
}
}  // namespace

Adapter::InfectedTraits Adapter::ApplyInfectedTraits(UObject* willie, double baseline) {
    InfectedTraits t;
    t.baseline = baseline;
    if (!willie) return t;
    const InfectedFields& f = InfectedFieldsFor(ClassOf(willie));
    uint8_t* base = reinterpret_cast<uint8_t*>(willie);
    if (f.zombie) { t.zombieFlag = true; SetBoolValue(f.zombie, base + PropertyOffset(f.zombie), true); }
    for (int32_t off : f.painDoubles) { double zero = 0.0; std::memcpy(base + off, &zero, sizeof zero); ++t.painFields; }
    for (FProperty* p : f.painBools) { SetBoolValue(p, base + PropertyOffset(p), false); ++t.painFields; }
    if (f.consciousness) {
        t.consciousness = f.consciousnessName;
        double* c = reinterpret_cast<double*>(base + PropertyOffset(f.consciousness));
        if (!std::isfinite(t.baseline)) t.baseline = *c;
        *c = InfectedConsciousness(*c, InfectedConsciousnessFloor(t.baseline));
    }
    return t;
}

KitTally Adapter::TintKit(UObject* willie, int team, TeamKit kit) {
    KitTally t;
    if (!willie || kit == TeamKit::Off || KitColorsFor(team).base.a == 0.f) return t;
    std::vector<UObject*> actors;
    Call att(willie, "GetAttachedActors");
    att.set<bool>("bResetArray", true).set<bool>("bRecursivelyIncludeAttachedActors", true);
    if (att.invoke()) {
        const FObjArray* arr = static_cast<const FObjArray*>(att.paramPtr("OutActors"));
        if (arr && arr->data && arr->num > 0 && arr->num <= 256) actors.assign(arr->data, arr->data + arr->num);
    }
    for (const char* hand : {"Weapon R", "Weapon L"}) {     // held weapons are attached too, but reading the field costs nothing
        UObject* held = ObjectIn(Field<UObject*>(willie, hand));
        if (held && std::find(actors.begin(), actors.end(), held) == actors.end()) actors.push_back(held);
    }
    UObject* st = FindObject(kArmorStruct, "UserDefinedStruct");
    FProperty* colors[3] = {st ? FindPropertyPrefix(st, "FabricColor1_") : nullptr, st ? FindPropertyPrefix(st, "FabricColor2_") : nullptr,
                            st ? FindPropertyPrefix(st, "FabricColor3_") : nullptr};
    FProperty* leather = st ? FindPropertyPrefix(st, "LeatherColor_") : nullptr;
    if (!meshClass_) meshClass_ = FindClass("MeshComponent");
    int pushedPieces = 0, madeDynamic = 0;
    for (UObject* a : actors) {
        if (!a || IsGarbage(a)) continue;
        const std::string cls = ObjectName(reinterpret_cast<UObject*>(ClassOf(a)));
        if (IsArmorPiece(a)) {
            const KitSlot slot = SlotForArmorClass(cls);
            const Rgba c = KitColor(kit, slot, team);
            if (c.a == 0.f) continue;
            // The passport path only: TintMesh's by-name writes never reach the layer-associated 'Color Tint' parameters
            // the game's own setup puts the passport into, and its blank dynamic instances would orphan the game's.
            if (st && RetintPassport(a, colors, slot == KitSlot::Cloth ? leather : nullptr, LinearColor{c.r, c.g, c.b, 1.f}, pushedPieces, madeDynamic))
                (slot == KitSlot::Plate ? t.plate : t.cloth) += 3;   // the passport's three fabric colours
        } else if (IsWeapon(a) && !IsBodyWeapon(a) && meshClass_) {
            if (IsProjectileClass(cls)) { ++t.skippedBlade; continue; }   // a crossbow's loaded bolt: never dressed
            bool flag = false;
            const bool shield = IsShieldClass(cls) || (GetBool(a, "Shield", flag) && flag);
            Call comps(a, "K2_GetComponentsByClass");
            comps.set<UClass*>("ComponentClass", meshClass_);
            if (!comps.invoke()) continue;
            void* value = comps.paramPtr("ReturnValue");
            const FObjArray* arr = static_cast<const FObjArray*>(value);
            std::vector<UObject*> parts;
            if (arr && arr->data && arr->num > 0 && arr->num <= 64) parts.assign(arr->data, arr->data + arr->num);
            if (FProperty* prop = FindProperty(comps.function(), "ReturnValue"); prop && value) ClearPropertyValue(prop, value);
            for (UObject* part : parts) {
                const KitSlot slot = SlotForWeaponPart(ObjectName(part), shield);
                if (!KitTints(kit, slot)) { if (slot == KitSlot::Blade) ++t.skippedBlade; continue; }
                (slot == KitSlot::Shield ? t.shield : t.grip) += TintMesh(part, slot, kit, team);
            }
        }
    }
    if (pushedPieces > 0 && kitPushSeen_.insert(team).second)   // once per team, like NoteKitParam's names: the tester's evidence
        HSM_LOG("adapter: kit %d: armour passport re-pushed on %d piece(s), %d material(s) made dynamic", team, pushedPieces, madeDynamic);
    return t;
}

UObject* Adapter::RespawnLocalPlayer(const SpawnOptions& o) {
    UObject* old = PlayerWillie(0);
    SpawnOptions puppet = o; puppet.brain = false; puppet.stockBrain = false;
    // In Progression the player's own fighter starts with the career's injuries (session/hsm_career.h).
    puppet.careerBody = hsm::CareerBodyAtSpawn(FreeModeActive(), CareerGameMode());
    UObject* w = SpawnFighter(puppet);
    if (!w) { HSM_LOG("adapter: local player respawn failed: the new fighter did not spawn"); return nullptr; }
    Call pc(statics_, "GetPlayerController");
    pc.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<int32_t>("PlayerIndex", 0);
    UObject* ctrl = pc.invoke() ? pc.get<UObject*>("ReturnValue") : nullptr;
    if (!ctrl) { HSM_LOG("adapter: local player respawn failed: no player controller (new body destroyed)"); DestroyActor(w); return nullptr; }
    Call(ctrl, "Possess").set<UObject*>("InPawn", w).invoke();
    SetBool(w, "Player", true);
    game::RefreshDamageCache(w);   // as KeepRemoteFighter: the cached rate predates the Player flag
    if (old && old != w) {
        if (destroyAware_) DestroyFighter(old, ObjectIndex(old));   // owner sync: its feet and weapons go too (test 3 leaked them)
        else DestroyActor(old);
    }
    CloseGameScreens("the respawn");                // a wheel left up by the death holds UI-only input and its time dilation
    Call(ctrl, "ResetIgnoreInputFlags").invoke();   // the new body must take input whatever the death left behind
    if (inputCaptured_) CaptureInput(true);         // a line being typed keeps the keyboard (the new controller's too)
    else if (!PauseMenuOpen()) RestoreGameInput();   // under the open pause menu the cursor stays (ShowPauseCursor)
    HSM_LOG("adapter: local player respawned");
    return w;
}

// Abyss_Map_Open_EA_C::Spawn_NPC builds a procedural Abyss enemy (decomp Maps/Abyss_Map_Open_EA.cpp:175). In Free Mode it
// rolls the passport's tier from the level's own "Abyss Tier" byte (Clamp(tier - rand(0, tier / 2), 0, 7), line 212), which
// the level raises as its own fights are won and the mod never touched: every zombie came out at tier 0 (#1832). The byte is
// set to the wave's rank for this one call and put back after it.
UObject* Adapter::SpawnAbyssNpc(const FVector& at, int tier, bool career) {
    std::vector<UObject*> level = FindInstances("Abyss_Map_Open_EA_C");
    if (level.empty()) return nullptr;
    uint8_t* tierField = Field<uint8_t>(level[0], "Abyss Tier");
    const uint8_t hadTier = tierField ? *tierField : 0;
    if (tierField) *tierField = uint8_t(std::clamp(tier, 0, 7));
    else { static bool warned = false; if (!warned) { warned = true; HSM_LOG("adapter: the Abyss level has no 'Abyss Tier' field; zombies spawn at the level's own tier"); } }
    FTransform t; t.translation = at;
    Call c(level[0], "Spawn NPC");
    c.set("SpawnTransform", t);
    // Build 26568321 picks the class by the host's own "Disable Revenants" setting (a plain fighter when it is on). The
    // Zombies format's waves are zombies whatever the host's setting, so it is off for this one call. A career's souls keep it.
    UObject* gi = GameInstance();
    bool noRevenants = false;
    const bool had = !career && gi && GetBool(gi, "Disable Revenants", noRevenants) && noRevenants;
    if (had) SetBool(gi, "Disable Revenants", false);
    UObject* npc = c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
    if (had) SetBool(gi, "Disable Revenants", true);
    if (tierField) *tierField = hadTier;   // the level's own count of tiers is not ours to move
    return npc;
}

UObject* Adapter::SpawnBot(int rank, const FVector& at, double yawDeg, int teamInt, bool zombie) {
    UClass* gen = FindClass("BP_Generator_Characters_Random_C");
    // Zombies off the Abyss (#1349): the Abyss's Spawn NPC, done here: the generator rolls a zombie for the zombie Willie and
    // the body spawns as it (Abyss_Map_Open_EA.cpp:213-225).
    UClass* willie = zombie ? FindClass(kZombieClass) : FindClass(kWillieClass);
    if (zombie && !willie) willie = LoadClassBlocking("/Game/Character/Blueprints/Willie_BP_Zombie.Willie_BP_Zombie_C");
    if (zombie && !willie) { static bool warned = false; if (!warned) { warned = true; HSM_LOG("adapter: the zombie class could not be loaded; the waves are plain fighters"); } willie = FindClass(kWillieClass); zombie = false; }
    if (!gen || !willie) { HSM_LOG("adapter: bot generator not loaded"); return nullptr; }
    FTransform t; t.translation = at;
    Call begin(statics_, "BeginDeferredActorSpawnFromClass");
    begin.set<UObject*>("WorldContextObject", worldctx::For(world_)).set<UClass*>("ActorClass", gen).set("SpawnTransform", t)
         .set<uint8_t>("CollisionHandlingOverride", 1).set<UObject*>("Owner", nullptr).set<uint8_t>("TransformScaleMethod", 1);
    UObject* g = begin.invoke() ? begin.get<UObject*>("ReturnValue") : nullptr;
    if (!g) return nullptr;
    if (double* budget = Field<double>(g, "Equipment Budget")) *budget = 0;
    Call fin(statics_, "FinishSpawningActor");
    fin.set<UObject*>("Actor", g).set("SpawnTransform", t).set<uint8_t>("TransformScaleMethod", 1);
    g = fin.invoke() ? fin.get<UObject*>("ReturnValue") : nullptr;
    if (!g) return nullptr;
    Call make(g, "Generate Character");
    // Faction (build 26568321): 1 is the plain arena fighter, whose gear follows Tier. 0 pins the tier to 0 in the Abyss's
    // game mode, and 4 and 5 are the generator's special kits.
    make.set<UClass*>("Actor Class", willie).set<uint8_t>("Nationality", 0).set<uint8_t>("Faction", zombie ? 0 : 1).set<uint8_t>("Tier", uint8_t(std::clamp(rank, 0, 7)))
        .set<bool>("Is Mercenary", false).set<bool>("Ignore Budget", false);
    UObject* bot = nullptr;
    if (make.invoke()) {
        SpawnOptions o; o.at = at; o.yawDeg = yawDeg; o.teamInt = teamInt; o.brain = true; o.stockBrain = true; o.bot = true;
        if (zombie) o.fighterClass = kZombieClass;
        o.passport = make.paramPtr("Character Passport");
        bot = o.passport ? SpawnFighter(o) : nullptr;
    }
    DestroyActor(g);
    return bot;
}

void Adapter::SuppressStockScreens(bool on, bool ownerMatch, bool swallowPause) {
    // Remove widgets suppressed since the last tick (never from inside their own construction).
    for (auto& [w, index] : g_suppressed) if (ObjectAt(index) == w) Call(w, "RemoveFromParent").invoke();
    g_suppressed.clear();
    g_suppressScreens = on;
    g_suppressOwnerScreens = on && ownerMatch;
    g_swallowPause = on && swallowPause;
    if (g_screenHooks) return;
    g_screenHooks = true;
    HookFunctionsMatching([](const std::string& n) { return n == "Construct"; }, [this](UObject* obj, UFunction*, void*) {
        // The main menu replays the intro video after 30 s idle (UI_Startup_Menu RetriggerableDelay -> UI_Video_Intro).
        // Skipping its Construct means no video, no sound and no input-mode change; the first-launch intro still plays.
        if (ClassNamed(obj, "UI_Video_Intro_C")) {
            bool played = false;
            if (UObject* gi = GameInstance()) GetBool(gi, "First Start Intro Played", played);
            if (!played) return false;
            g_suppressed.push_back({obj, ObjectIndex(obj)});
            return true;
        }
        // In a session match the mod's panel is the pause menu. Willie's Esc action is blocked, so a pause
        // screen only comes from a settings screen's Back or Esc ("Go Back To"): skipping its Construct means no pause, no
        // input-mode change and no cursor change; it is removed next tick and the panel shows again (session.cpp ModPauseTick).
        if (g_swallowPause && ObjectName(reinterpret_cast<UObject*>(ClassOf(obj))).find("UI_Pause") != std::string::npos) {
            ++pauseSwallowed_;
            HSM_LOG("adapter: the game's pause screen was swallowed (mod pause menu)");
            g_suppressed.push_back({obj, ObjectIndex(obj)});
            return true;
        }
        // loadout_trial: the inventory screen's exit makes the Tavern's hub menu. It has no place in an arena.
        if (g_swallowHub && ClassNamed(obj, "UI_Hub_Tavern_C")) {
            ++hubSwallowed_;
            HSM_LOG("adapter: the Tavern's hub menu was swallowed (loadout trial)");
            g_suppressed.push_back({obj, ObjectIndex(obj)});
            return true;
        }
        // A second pause menu over the first: Willie's Esc action opens one whenever the world is not paused, and owner
        // sync keeps it unpaused (session.cpp LiftPauseFromWidgetTick), so each Esc stacked another menu. Only one stays.
        if (ObjectName(reinterpret_cast<UObject*>(ClassOf(obj))).find("UI_Pause") != std::string::npos && OtherPauseMenuOnScreen(obj)) {
            static uint32_t dupes = 0;
            if (++dupes % 50 == 1) HSM_LOG("adapter: a second pause menu was kept off the screen (%u time(s))", dupes);
            g_suppressed.push_back({obj, ObjectIndex(obj)});
            return true;
        }
        if (ClassNamed(obj, "UI_FadeToSurface_C")) ++surfaceFades_;   // an exit reached in the Crypts (session.cpp CryptsTick)
        if (ClassNamed(obj, "UI_DED_C")) ++deathScreens_;             // a death (session.cpp CryptsTick; suppressed or not)
        if (!g_suppressScreens) return false;
        for (const char* cls : kStockScreens) if (ClassNamed(obj, cls)) {
            HSM_LOG("adapter: suppressed stock %s during a session match", cls);
            g_suppressed.push_back({obj, ObjectIndex(obj)});
            return true;                                 // skip Construct: no slow motion, no input lock, no career reset
        }
        if (g_suppressOwnerScreens)
            for (const char* cls : kOwnerMatchScreens) if (ClassNamed(obj, cls)) {
                HSM_LOG("adapter: suppressed stock %s during an owner-sync match", cls);
                g_suppressed.push_back({obj, ObjectIndex(obj)});
                return true;                             // skip Construct: no pause, no tavern / next-fight menu
            }
        return false;
    });
}

}  // namespace hsm::game
