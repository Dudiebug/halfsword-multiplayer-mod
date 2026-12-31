#include "gameplay/fx_sync.h"
#include "combat/hsm_paintgate.h"
#include "combat/hsm_ue_map.h"
#include "match/hsm_bite.h"
#include "match/hsm_strip.h"
#include "session/hsm_death_feedback.h"
#include "log.h"
#include "ue/script_hook.h"
#include "util/hsm_sanitize.h"
#include "util/hsm_validate.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace hsm::game {

using namespace hsm::ue;
using combat::FxKind;
using combat::PaintFxMsg;
using combat::Xform;

namespace {

struct FObjArray { UObject** data = nullptr; int32_t num = 0, max = 0; };   // any TArray's header (data, count, capacity)

constexpr const char* kHookOwner = "fxsync";
constexpr uint64_t kLogFirst = 10;   // the first reports and replays are logged in full (test evidence)
constexpr double kVoiceRateMin = 0.0, kVoiceRateMax = 2.0;  // clamp voice rate
constexpr double kStripStaleMs = 6000.0;   // an older strip request is dropped; the stripper can try again
constexpr uint32_t kPaintLogFirst = 20;
constexpr double kWoundRetryMs = 1500.0;   // longest a wound waits for its stand-in's Box Vertex Paint gate to open
constexpr double kCrossbowOwedMs = 2000.0;   // #4118: longest a crossbow report waits for its stand-in to hold a crossbow again
constexpr size_t kWoundRetryMax = 16;      // wounds waiting at once; beyond it they are dropped (they are cosmetic)

bool ChangesArmor(const PaintFxMsg& m) {
    return combat::IsStripRequest(m) || m.kind == FxKind::Armor || m.kind == FxKind::ArmorOn;
}

FVector ToF(const sync::V3& v) { return FVector{v.x, v.y, v.z}; }
sync::V3 ToV(const FVector& v) { return sync::V3{v.x, v.y, v.z}; }
FQuat ToF(const sync::Q4& q) { return FQuat{q.x, q.y, q.z, q.w}; }

Xform ToXform(const FTransform& t) {
    Xform x;
    x.pos = ToV(t.translation);
    x.rot = sync::Q4{t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w};
    x.scale = ToV(t.scale);
    return x;
}

FTransform ToF(const Xform& x) {
    FTransform t{};
    t.rotation = ToF(x.rot);
    t.translation = ToF(x.pos);
    t.scale = ToF(x.scale);
    return t;
}

double Len(const FVector& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
double Clamp(double v, double lo, double hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : lo; }
sync::V3 ClampV(const sync::V3& v, double lim) { return sync::V3{Clamp(v.x, -lim, lim), Clamp(v.y, -lim, lim), Clamp(v.z, -lim, lim)}; }
uint8_t Part(uint8_t p) { return p < combat::kFxBodyParts ? p : 0; }

// A double member of the fighter, 0 when it cannot be read.
double Num(UObject* willie, const char* name) {
    const double* p = Field<double>(willie, name);
    return p && std::isfinite(*p) ? *p : 0.0;
}
uint8_t Byte(UObject* willie, const char* name) {
    const uint8_t* p = Field<uint8_t>(willie, name);
    return p ? *p : 0;
}
bool PaintEnabled0615(UObject* self, UObject* mesh) {
    bool disabled = false;
    return GetBool(self, "Force Disable Vertex Paint", disabled) && !disabled &&
           InObjectArray(mesh) && !IsGarbage(mesh) && !Adapter::BeingDestroyed(mesh);
}

bool Flag(UObject* willie, const char* name) {
    bool v = false;
    return GetBool(willie, name, v) && v;
}
// Live entries of a UE 5.4 TMap property (80 bytes: TSparseArray Data { ptr, Num at +8 } and NumFreeIndices at +52, SparseArray.h /
// Set.h; the layout hsm_ue_map.h reads). 0 when the property is missing or does not have that size.
int MapCount(UObject* obj, const char* name) {
    const FProperty* p = obj ? FindProperty(ClassOf(obj), name) : nullptr;
    if (!p || PropertySize(p) != int32_t(combat::kUeMapSize)) return 0;
    const uint8_t* map = static_cast<const uint8_t*>(FieldPtr(obj, name));
    if (!map) return 0;   // inside the live object, at the size checked above
    int32_t num, freed;
    std::memcpy(&num, map + 8, sizeof num);
    std::memcpy(&freed, map + 52, sizeof freed);
    return num >= freed && num - freed <= 4096 ? num - freed : 0;
}
// Its owner reports it dead, fallen or knocked out.
bool ReportedDown(const VitalsMsg& v) { return (v.flags & 7u) != 0 || v.health <= 0.f; }
// Box Vertex Paint's four busy flags on a fighter (Willie_BP.cpp:2206, build 26568321; combat::BoxVertexPaintBusy).
bool PaintFlagsBusy(UObject* willie) {
    return combat::BoxVertexPaintBusy(Flag(willie, "Dismemberment In Process"), Flag(willie, "Armor Swap In Process"),
                                      Flag(willie, "Setup Armor in Process"), Flag(willie, "Hat Not Removable 2"));
}

const char* KindName(FxKind k) {
    switch (k) {
        case FxKind::Blood: return "blood";
        case FxKind::Wound: return "wound";
        case FxKind::Voice: return "voice";
        case FxKind::HitSound: return "hit sound";
        case FxKind::Armor: return "armour removal";
        case FxKind::ArmorOn: return "armour put on";
        case FxKind::Crossbow: return "crossbow";
    }
    return "?";
}

// Get Damage's cues (Willie_BP.cpp:4071, 4385), loaded with the fighter blueprint that references them.
const char* BluntCueName(combat::BluntCue c) {
    switch (c) {
        case combat::BluntCue::Light: return "Sound_Gore_blunt_light_10_Cue";
        case combat::BluntCue::WetHard: return "Wet_Hard_Hit_Cue";
        case combat::BluntCue::BluntHard: return "Sound_Gore_blunt_hard_10_Cue";
        case combat::BluntCue::None: break;
    }
    return nullptr;
}
constexpr const char* kBoneCue = "Bone_Cue";
constexpr double kArmorMatchUu = 1500.0;       // a stand-in picks up the nearest loose piece of the owner's class within this
constexpr const char* kArmorBone = "pelvis";   // Remove Armor's spawn transform travels in the pelvis frame

// Per-hit engine reads (each damage call and paint call), prepared once against the native base class that declares the function:
// those classes outlive every level, and invoke refuses a target of another class or a pointer that is not an object any more.
// When a function does not resolve the callers fall back to a plain Call.
void Prepare(PreparedCall& slot, const char* cls, const char* fn, std::initializer_list<const char*> params) {
    if (slot.valid()) return;
    if (UClass* c = FindClass(cls)) slot = PreparedCall(c, fn, params);
}

// A hit box's world transform and unscaled extent; false when either could not be read.
bool ReadBox(UObject* box, FTransform& world, FVector& extent) {
    static PreparedCall toWorld, ext;
    Prepare(toWorld, "SceneComponent", "K2_GetComponentToWorld", {"ReturnValue"});
    Prepare(ext, "BoxComponent", "GetUnscaledBoxExtent", {"ReturnValue"});
    if (toWorld.valid() && ext.valid()) {
        if (!toWorld.invoke(box) || !ext.invoke(box)) return false;
        world = toWorld.take<FTransform>(0);
        extent = ext.take<FVector>(0);
        return true;
    }
    Call w(box, "K2_GetComponentToWorld");
    Call e(box, "GetUnscaledBoxExtent");
    if (!w.invoke() || !e.invoke()) return false;
    world = w.get<FTransform>("ReturnValue");
    extent = e.get<FVector>("ReturnValue");
    return true;
}

}  // namespace

bool FxSync::Start(Adapter& adapter, StandIns& standIns, Env env) {
    Stop();
    adapter_ = &adapter;
    standIns_ = &standIns;
    env_ = std::move(env);
    boxClass_ = FindClass("BoxComponent");
    ScriptPost beforeDamage;
    if constexpr (kGameLine == GameLine::V0615) {
        beforeDamage = [this](ScriptCall& c) {
            if (!active_) return;
            const uint8_t e = env_.ownedEntity(c.self());
            if (e && e <= kMaxWillies) damageWounds_[e].Before(c.self(), Field<double>(c.self(), "Latest Damage Raw"));
        };
    }
    int n = ObserveScript(kHookOwner, "Willie_BP_C", "Get Damage", std::move(beforeDamage), [this](ScriptCall& c) { OnGetDamage(c); });
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Spawn Blood", [this](ScriptCall& c) { OnSpawnBlood(c); });
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Box Vertex Paint", {}, [this](ScriptCall& c) { OnBoxVertexPaint(c); });
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Helmet Muffle Voice", [this](ScriptCall& c) { OnVoice(c); });
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Pick Up Armor", [this](ScriptCall& c) { BeforeEquipArmor(c); },
                       [this](ScriptCall& c) { OnEquipArmor(c); });   // Willie_BP.cpp:4990 (build 24185754); Equip Armor is the 0.7 name
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Remove Armor", {}, [this](ScriptCall& c) { OnRemoveArmor(c); });
    n += HookScript(kHookOwner, "Willie_BP_C", "Remove Armor", [this](ScriptCall& c) { return StripKeepsArmor(c); });   // the Stripping row Off
    const int bite = HookScript(kHookOwner, "BP_Constraint_Bite_C", "ReceiveBeginPlay", [this](ScriptCall& c) { return StopBite(c); });   // the Biting row Off
    n += bite;
    if (!bite) HSM_LOG("fx: the bite constraint (BP_Constraint_Bite_C ReceiveBeginPlay) is not loaded yet: the Biting row takes hold once it resolves on a level load");
    n += ObserveScript(kHookOwner, "Willie_BP_C", "Strip Armor From Bone", [this](ScriptCall& c) { OnStripBegin(c); },
                       [this](ScriptCall&) { OnStripEnd(); });
    active_ = ScriptHookActive();
    HSM_LOG("fx: %s (%d function(s) observed now; box class %s)",
            active_ ? "on: blood, wounds, voice, hit sounds and armour off and on on fighters simulated here are shown on every stand-in of them"
                    : "NOT ACTIVE (script VM hook unavailable): stand-ins show no blood, wounds, sounds or armour removal",
            n, boxClass_ ? "ok" : "MISSING");
    return active_;
}

void FxSync::Stop() {
    if (adapter_) {
        ClearScriptHooks(kHookOwner);
        if (active_) HSM_LOG("fx: off (%s)", HealthLine().c_str());
        for (auto& [entity, b] : boxes_)
            if (b.box && adapter_->StillValid(b.box, b.boxIndex) && adapter_->StillValid(b.actor, b.actorIndex))
                Call(b.box, "K2_DestroyComponent").set<UObject*>("Object", b.actor).invoke();   // Object: the owner
    }
    *this = FxSync{};
}

// ---------------------------------------------------------------- the owner's side (observers, inside the VM)

// Get Damage paints its wound on Damaged Mesh at the hit: within its Hit Box when it has one, else at Location with a
// radius from Damage Raw Scaled (a local of the call, still in the frame once it returned) and |Impulse|. It painted
// nothing when Damage Raw Scaled stayed 0 (any of its early gates, Invulnerable first) or vertex paint is off, nor for
// damage it passed on to the parent bone (combat::IsPassedOnDamage).
void FxSync::OnGetDamage(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    const uint8_t entity = env_.ownedEntity(self);
    if (!entity) return;
    double drs = 0;
    c.get("Damage Raw Scaled", drs);
    bool wound = true;
    if constexpr (kGameLine == GameLine::V0615) {
        wound = entity <= kMaxWillies && damageWounds_[entity].After(self, Field<double>(self, "Latest Damage Raw"), drs);
    }
    if (!(drs > 0)) return;
    SendHitSound(entity, self, c, drs);
    if constexpr (kGameLine == GameLine::V0615) {
        UObject* mesh = nullptr;
        if (!wound || !c.get("Hit Mesh", mesh) || !PaintEnabled0615(self, mesh)) {
            if (n_.paintGated++ < kLogFirst)
                HSM_LOG("fx: skipped Get Damage wound on e%u (scaled %.1f, fresh paint marker %d)", entity, drs, int(wound));
            return;
        }
    } else if (Flag(self, "Force Disable Vertex Paint")) return;
    FName bone{};
    c.get("Bone", bone);
    UObject* box = nullptr;
    if (c.get("Hit Box", box) && box) {
        FTransform world; FVector extent;
        if (ReadBox(box, world, extent)) {
            SendWound(entity, self, bone, ToXform(world), ToV(extent));
            return;
        }
    }
    FVector location{}, impulse{};
    if (!c.get("Location", location)) return;
    if (combat::IsPassedOnDamage(ToV(location), box != nullptr)) { ++n_.passedOn; return; }
    c.get("Impulse", impulse);
    const double r = combat::WoundRadius(drs, Len(impulse));
    Xform at;
    at.pos = ToV(location);
    SendWound(entity, self, bone, at, sync::V3{r, r, r});
}

// Spawn Blood on a fighter simulated here, seen before its body: the call as made plus the state its gates read (they
// change it as the body runs). Its callers (build 26568321): Get Damage (Willie_BP.cpp:5210), the blood of a real blow, and
// Dismember Function Delayed's two bursts (4204, 4225), which pass Skip Check true. The latter are not sent: the stand-in's
// replayed sever makes them again. A call its first gate drops (28789: 4 Attached Blood Emitters and no Skip Check) shows
// nowhere, so it is not sent either (combat::SendSpawnBlood).
void FxSync::OnSpawnBlood(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    const uint8_t entity = env_.ownedEntity(self);
    if (!entity || Flag(self, "Is Zombie?")) return;
    bool skipCheck = false;
    c.getBool("Skip Check", skipCheck);
    const int attached = MapCount(self, "Attached Blood Emitters");   // a Map in 0.6.1.5 (Willie_BP.cpp:559): the count is all that is read
    if (!combat::SendSpawnBlood(attached, skipCheck)) {
        if (n_.bloodGated++ < kLogFirst)
            HSM_LOG("fx: Spawn Blood on my e%u not sent: %s (%d Attached Blood Emitters) (%llu)", entity,
                    skipCheck ? "Skip Check call (a dismember burst; the stand-in's sever makes its own)" : "the game's own gate drops it (4 or more emitters)",
                    attached, static_cast<unsigned long long>(n_.bloodGated));
        return;
    }
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::Blood;
    FName bone{};
    c.get("Bone", bone);
    FTransform t{};
    c.get("Transform", t);
    m.local = ToXform(t);   // world for now; Send moves it into the bone's frame
    m.rate = Clamp(c.get<double>("Spawn Rate"), 0, combat::kFxMaxRate);
    m.bodyPart = Part(c.get<uint8_t>("Body Partt"));
    m.loopCount = uint8_t(std::clamp<int32_t>(c.get<int32_t>("Loop Count"), 1, combat::kFxMaxLoops));
    bool extra = false;
    c.getBool("Extra Velocity", extra);
    m.extraVelocity = extra;
    m.velocity = ToV(c.get<FVector>("Velocity"));
    m.power = ToV(c.get<FVector>("Pover"));
    m.bleeding = Clamp(Num(self, "Bleeding"), 0, combat::kFxMaxBleeding);
    m.gateLastRate = Clamp(Num(self, "Last Spawned Blood Rate"), 0, combat::kFxMaxRate);
    m.gateSpRate = Clamp(Num(self, "Spawn Blood Sp Rate"), 0, combat::kFxMaxRate);
    m.gatePart = Part(Byte(self, "Spawn Blood Body Part"));
    if (Send(m, self, bone)) ++n_.blood;
}

// Box Vertex Paint on a fighter simulated here (a stuck stab's wound), seen once it returned: it painted when its first
// gate passed (Willie_BP.cpp:2206, build 26568321): !Invulnerable and none of Dismemberment In Process, Armor Swap In
// Process, Setup Armor in Process, Hat Not Removable 2 (combat::BoxVertexPaintRuns). Vertex paint off is its second gate,
// rechecked by the replay. A call that gate refused painted nothing, so it is not sent.
void FxSync::OnBoxVertexPaint(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    const uint8_t entity = env_.ownedEntity(self);
    if (!entity) return;
    if constexpr (kGameLine == GameLine::V0615) {
        UObject* mesh = nullptr;
        if (!c.get("Hit Primitive Component", mesh) || !PaintEnabled0615(self, mesh)) return;
    }
    if (!combat::BoxVertexPaintRuns(Flag(self, "Invulnerable"), Flag(self, "Dismemberment In Process"), Flag(self, "Armor Swap In Process"),
                                    Flag(self, "Setup Armor in Process"), Flag(self, "Hat Not Removable 2"))) {
        if (n_.paintGated++ < kLogFirst)
            HSM_LOG("fx: Box Vertex Paint on my e%u painted nothing (Invulnerable, dismembering, armour swap or setup, or hat flag set): not sent (%llu)",
                    entity, static_cast<unsigned long long>(n_.paintGated));
        return;
    }
    UObject* box = nullptr;
    if (!c.get("Box", box) || !box) return;
    FName bone{};
    c.get("Hit Bone", bone);
    FTransform world; FVector extent;
    if (!ReadBox(box, world, extent)) return;
    SendWound(entity, self, bone, ToXform(world), ToV(extent));
}

// The blunt and bone sounds the blow just played here (combat::PlanHitSound decides them again on the receiver; a blow
// that played neither is not sent).
void FxSync::SendHitSound(uint8_t entity, UObject* willie, ScriptCall& c, double drs) {
    bool inside = false, lower = false;
    c.getBool("Inside", inside);
    c.getBool("Lower Threshold", lower);
    FVector location{}, impulse{};
    c.get("Location", location);
    c.get("Impulse", impulse);
    const double len = Len(impulse);
    const combat::HitSoundPlan plan = combat::PlanHitSound(len, drs, lower, inside);
    if (plan.blunt == combat::BluntCue::None && !(plan.boneVolume > 0)) return;
    FName bone{};
    c.get("Bone", bone);
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::HitSound;
    m.local.pos = ToV(location);   // world for now
    m.velocity = sync::V3{Clamp(len, 0, combat::kFxMaxVector), Clamp(drs, 0, combat::kFxMaxVector), 0};
    m.extraVelocity = lower;
    if (Send(m, willie, bone, false)) ++n_.hits;
}

// Helmet Muffle Voice on a fighter simulated here: every one of its voice lines (pain, curse, exertion, zombie) calls
// it right after Voice Audio.Play (Willie_BP.cpp, 9 sites), so the cue just started is the component's Sound.
void FxSync::OnVoice(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    const uint8_t entity = env_.ownedEntity(self);
    if (!entity) return;
    UObject* const* audio = Field<UObject*>(self, "Voice Audio");
    UObject* const* sound = audio && *audio ? Field<UObject*>(*audio, "Sound") : nullptr;
    const float* volume = audio && *audio ? Field<float>(*audio, "VolumeMultiplier") : nullptr;
    if (!sound || !*sound) return;
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::Voice;
    m.bone = ObjectName(*sound);
    m.rate = Clamp(volume ? *volume : 1.0, 0, combat::kFxMaxRate);
    if (!combat::ValidVoiceCueName(m.bone)) { ++n_.noName; return; }   // a cue every receiver would refuse is not sent
    if (!limiter_.Allow(m.entity, m.kind, SteadyNowMs())) { ++n_.limited; return; }
    m.seq = ++seq_;
    env_.send(m);
    ++n_.pains;
}

// Pick Up Armor destroys the loose piece before it returns (Willie_BP.cpp:4990, K2_DestroyActor once the slot took its passport),
// so where the piece was and its class are read on the way in. Read afterwards, the destroyed piece stood near the world's
// origin: the report was refused as "too far from the bone" anywhere more than 20 m from it, so every piece put on deep in
// the Crypts stayed off the other machines' stand-ins (#4415).
void FxSync::BeforeEquipArmor(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    if (!env_.ownedEntity(self)) return;
    UObject* actor = nullptr;
    if (!c.get("Armor Actor", actor) || !actor) return;
    if (equipping_.size() >= 8) equipping_.erase(equipping_.begin());   // a call that never returned: the oldest goes
    equipping_.push_back({self, actor, adapter_->ActorLocation(actor), ObjectName(reinterpret_cast<UObject*>(ClassOf(actor)))});
}

// Pick Up Armor (Willie_BP.cpp:4990, build 24185754; 0.7 calls it Equip Armor) on a fighter simulated here, seen once it
// returned: Picked Up says whether the piece went on. Its callers are the hand-to-body equips (12848, 12860).
void FxSync::OnEquipArmor(ScriptCall& c) {
    if (!active_) return;
    UObject* self = c.self();
    UObject* const argActor = [&] { UObject* a = nullptr; return c.get("Armor Actor", a) ? a : nullptr; }();
    // The piece as it was on the way in (the newest entry of this call; a nested Pick Up Armor returns first).
    std::optional<Equipping> seen;
    for (size_t i = equipping_.size(); i-- > 0;)
        if (equipping_[i].self == self && equipping_[i].actor == argActor) { seen = equipping_[i]; equipping_.erase(equipping_.begin() + long(i)); break; }
    const uint8_t entity = env_.ownedEntity(self);
    if (!entity) return;
    if (!equipLogged_) {
        equipLogged_ = true;
        HSM_LOG("fx: armour put on is observed at Pick Up Armor (build 24185754)");
    }
    bool picked = false;
    UObject* actor = nullptr;
    if (!c.getBool("Picked Up", picked) || !picked || !c.get("Armor Actor", actor) || !actor) return;
    if (env_.gearChanged) env_.gearChanged(entity);   // the new piece wears the game's own colours until the kit is put back
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::ArmorOn;
    // World for now (the piece, carried in a hand), as it was before the call destroyed it.
    m.local.pos = ToV(seen ? seen->at : adapter_->ActorLocation(actor));
    const std::string cls = seen ? seen->cls : ObjectName(reinterpret_cast<UObject*>(ClassOf(actor)));
    if (!seen && n_.armorOnLate++ < kLogFirst)
        HSM_LOG("fx: armour put on on e%u: the piece was not seen on the way in; its place is read after the call (%llu)", unsigned(entity),
                static_cast<unsigned long long>(n_.armorOnLate));
    if (!combat::ValidArmorClassName(cls)) { ++n_.noName; return; }   // a class every receiver would refuse is not sent
    if (Send(m, self, MakeName(kArmorBone), false, cls)) ++n_.armor;
}

// Remove Armor on a fighter simulated here, seen once it returned: the slot left its passport and a loose piece was
// spawned at SpawnTransform (Willie_BP.cpp:5087). Whoever caused it (a pick-up swap, a strip, the fighter itself).
// On a stand-in, outside our own replays, it is this machine's fighter stripping a fallen one (Strip Armor From Bone,
// 7386): that goes to the owner as a strip request, the only machine that may change its fighter.
void FxSync::OnRemoveArmor(ScriptCall& c) {
    if (!active_ || replaying_) return;
    UObject* self = c.self();
    uint8_t entity = env_.ownedEntity(self);
    bool strip = false;
    if (!entity) {
        entity = standIns_->EntityOf(self);
        strip = entity != 0;
    }
    if (!entity) return;
    gate_.NoteChanged(entity, SteadyNowMs());   // its new paint tasks start now: the next change waits for a quiet time of its own
    uint8_t slot = 0;
    FTransform t{};
    if (!c.get("Slot", slot) || !c.get("SpawnTransform", t)) return;
    // T5 evidence: the game's own Remove Armor while that fighter's paint tasks still run (the mod cannot hold this one).
    if (!strip && paintBusyOwnLogged_ < kPaintLogFirst && adapter_->PaintTasksQueued(self) == PaintQueueState::Busy)
        HSM_LOG("fx: the game removed armour slot %u from my e%u while its paint tasks were still queued (%u)", unsigned(slot),
                entity, ++paintBusyOwnLogged_);
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::Armor;
    m.rate = slot;
    m.extraVelocity = strip;
    m.local = ToXform(t);   // world for now
    if (strip) stripped_.insert({entity, slot});   // the owner's report of it is not replayed again here
    if (Send(m, self, MakeName(kArmorBone), false)) ++n_.armor;
    if (env_.noteSpawn) env_.noteSpawn();   // the loose piece is a new object: the object sync looks for it now
}

// Strip Armor From Bone (Willie_BP.cpp:10109, build 26568321) strips a slot only while the stripped fighter is Fallen
// and the slot is not in its Block Undress Slots (10298, per slot), and a stand-in's Fallen never follows its owner.
// While my fighter strips a stand-in whose owner reports it down (vitals: dead, fallen or knocked out), the stand-in is
// Fallen for that one call, so the stock strip runs and its Remove Armor goes to the owner as a strip request (the owner
// refuses a slot in its own Block Undress Slots: ApplyStrip). The call's other branch, a sphere trace at the stripper's
// hand (10116-10120), takes a weapon the stand-in really holds whatever its Fallen: it is not sent to the owner; the
// weapon taken is logged (stripWeapon).
void FxSync::OnStripBegin(ScriptCall& c) {
    stripFallen_ = nullptr;
    stripWatch_ = nullptr;
    stripping_ = active_ && !replaying_ ? c.get<UObject*>("Stripped Willie") : nullptr;   // StripKeepsArmor
    if (!active_ || replaying_ || !env_.ownedEntity(c.self())) return;
    UObject* target = c.get<UObject*>("Stripped Willie");
    const uint8_t entity = target ? standIns_->EntityOf(target) : 0;
    if (entity) {
        stripWatch_ = target;
        stripWatchEntity_ = entity;
        for (int i = 0; i < 3; ++i) {
            UObject* const* w = Field<UObject*>(target, i == 0 ? "Weapon R" : i == 1 ? "Weapon L" : "Weapon Slot Back");
            stripWeapons_[i] = w ? *w : nullptr;
        }
    }
    const VitalsMsg* v = entity ? standIns_->Vitals(entity) : nullptr;
    if (!v || !ReportedDown(*v) || Flag(target, "Fallen")) return;
    // A bleeding body's paint tasks read the armour being swapped (the engine's vertex-paint crash). The stock strip cannot
    // wait, so unless the queue has been quiet (Tick looks at every stand-in that is down) the stand-in stays not Fallen and
    // the strip does nothing this time (the stripper's next try gets through).
    const PaintQueueState paint = adapter_->PaintTasksQueued(target);
    const double now = SteadyNowMs();
    gate_.Observe(entity, paint, now);
    if (!gate_.Quiet(entity, now)) {
        if (n_.stripHeld++ < 10)
            HSM_LOG("fx: strip of e%u's stand-in held back (its paint queue has not been quiet for %.0f ms; now %s)", entity,
                    combat::kPaintQuietMs, PaintQueueStateName(paint));
        return;
    }
    if (!SetBool(target, "Fallen", true)) return;
    stripFallen_ = target;
    if (n_.stripTries++ < 10) HSM_LOG("fx: stripping e%u's stand-in (its owner reports it down)", entity);
}

// The Stripping row Off (#1931): the Remove Armor a strip makes on the fighter being stripped is blocked here, whoever strips,
// so nothing comes off and nothing is sent (the stripper's hand has already let go). Spawned Armor reads null, which ends the
// strip (Willie_BP.cpp:10302). Remove Armor for anything else (a pick-up swap, our replays) runs as usual.
bool FxSync::StripKeepsArmor(ScriptCall& c) {
    const bool off = active_ && !replaying_ && env_.stripOff && env_.stripOff();
    if (!BlockStripArmor(off, stripping_, c.self())) return false;
    c.ZeroOutputs();
    uint8_t slot = 0;
    c.get("Slot", slot);
    if (n_.stripOff++ < kLogFirst)
        HSM_LOG("fx: Stripping is Off in this lobby: armour slot %u stays on (the strip took nothing) (%llu)", unsigned(slot),
                static_cast<unsigned long long>(n_.stripOff));
    return true;
}

// The Biting row Off: a bite a player's fighter simulated here makes on a fighter is stopped as its BP_Constraint_Bite_C begins play
// (Willie_BP Timeline_6 spawns it once the head's trace hit; BP_Constraint_Bite.cpp). Its BeginPlay, which ties the biter's
// head to the bitten bone, does not run, and its Bitten Component is cleared: the game's own Tick then finds it gone and runs
// Event Stop Bite, as when bitten food is used up, which clears the biter's Biting and Bitten and destroys the actor. Nothing
// is held and no bite damage is dealt. Bites on food and the bots' own bites run as usual. Under host physics the host plays
// every player's keys on its copy of them, so their bites start, and are stopped, there.
bool FxSync::StopBite(ScriptCall& c) {
    if (!active_ || !env_.biteOff || !env_.playerFighter || !env_.biteOff()) return false;
    UObject* self = c.self();
    UObject* const* biterComp = self ? Field<UObject*>(self, "Bitter Component") : nullptr;   // 0.6.1.5 has the component, not the actor
    UObject* const* bitten = self ? Field<UObject*>(self, "Bitten Actor") : nullptr;
    UObject** component = self ? Field<UObject*>(self, "Bitten Component") : nullptr;
    if (!biterComp || !bitten || !component) return false;
    UObject* bitter = nullptr;
    if (*biterComp) {
        Call owner(*biterComp, "GetOwner");
        if (owner.invoke()) bitter = owner.get<UObject*>("ReturnValue");
    }
    const bool player = bitter && env_.playerFighter(bitter);
    const bool fighter = *bitten && adapter_->IsWillie(*bitten);
    if (!BlockBite(true, player, fighter)) return false;
    *component = nullptr;
    if (n_.biteOff++ < kLogFirst)
        HSM_LOG("fx: Biting is Off in this lobby: e%u's bite on another fighter was stopped (no hold, no damage) (%llu)",
                unsigned(env_.ownedEntity(bitter)), static_cast<unsigned long long>(n_.biteOff));
    return true;
}

void FxSync::OnStripEnd() {
    stripping_ = nullptr;
    if (stripFallen_) SetBool(stripFallen_, "Fallen", false);
    stripFallen_ = nullptr;
    if (stripWatch_) {
        for (int i = 0; i < 3; ++i) {
            UObject* const* w = Field<UObject*>(stripWatch_, i == 0 ? "Weapon R" : i == 1 ? "Weapon L" : "Weapon Slot Back");
            if (!stripWeapons_[i] || (w && *w == stripWeapons_[i])) continue;
            if (n_.stripWeapon++ < kLogFirst)
                HSM_LOG("fx: my fighter took the %s weapon of e%u's stand-in with Strip Armor From Bone: local only, not sent to its owner (%llu)",
                        i == 0 ? "right-hand" : i == 1 ? "left-hand" : "back", stripWatchEntity_, static_cast<unsigned long long>(n_.stripWeapon));
        }
    }
    stripWatch_ = nullptr;
}

void FxSync::SendWound(uint8_t entity, UObject* willie, FName bone, const Xform& boxWorld, const sync::V3& extent) {
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::Wound;
    m.local = boxWorld;   // world for now
    const double lim = combat::kFxMaxExtent;
    m.extent = sync::V3{Clamp(extent.x, 0.1, lim), Clamp(extent.y, 0.1, lim), Clamp(extent.z, 0.1, lim)};
    m.bodyPart = Part(Byte(willie, "Last Hit Body Part"));
    m.damageRate = Clamp(Num(willie, "Damage Rate (Additional)"), 0, combat::kFxMaxRate);
    if (Send(m, willie, bone)) ++n_.wounds;
}

// A report not sent for want of a usable bone frame; the first ones say why (test 13 dropped 250-300 a machine), and so
// does the first of every kind and reason after them (log 9: one machine dropped 299 in two bursts).
void FxSync::NoBone(const PaintFxMsg& m, int reason, const Xform* boneWorld) {
    static const char* const kWhy[] = {"the bone is not on its mesh", "too far from the bone or degenerate"};
    const uint32_t bit = 1u << ((uint32_t(m.kind) & 15u) * 2 + uint32_t(reason & 1));
    const bool firstOfKind = !(noBoneLogged_ & bit);
    noBoneLogged_ |= bit;
    if (++n_.noBone > kLogFirst && !firstOfKind) return;
    const char* why = kWhy[reason & 1];
    const Xform& x = m.local;
    const double rn = x.rot.x * x.rot.x + x.rot.y * x.rot.y + x.rot.z * x.rot.z + x.rot.w * x.rot.w;
    char frame[96] = "";   // a cut-off bone the game shrank would show here
    if (boneWorld)
        std::snprintf(frame, sizeof frame, "; the bone's world scale %.3g %.3g %.3g", boneWorld->scale.x, boneWorld->scale.y,
                      boneWorld->scale.z);
    HSM_LOG("fx: %s on e%u bone %s not sent: %s (at %.0f %.0f %.0f, rotation norm %.3f, scale %.3g %.3g %.3g%s)", KindName(m.kind),
            m.entity, m.bone.c_str(), why, x.pos.x, x.pos.y, x.pos.z, rn, x.scale.x, x.scale.y, x.scale.z, frame);
}

// Moves m's world transform and directions into bone's frame on the fighter's own Mesh and sends it. The decoder's
// bounds are applied here too, so a report the receivers would reject is never sent.
bool FxSync::Send(PaintFxMsg& m, UObject* willie, FName bone, bool directions, const std::string& label) {
    m.bone = NameToString(bone);
    if (m.bone.empty() || m.bone == "None" || m.bone.size() > combat::kMaxClaimString) { ++n_.noName; return false; }
    Xform boneWorld;
    if (!BoneXform(adapter_->Mesh(willie), bone, boneWorld)) { NoBone(m, 0); return false; }
    if (!limiter_.Allow(m.entity, m.kind, SteadyNowMs())) { ++n_.limited; return false; }
    m.local = combat::FxToBone(boneWorld, m.local);
    if (!label.empty()) m.bone = label;   // ArmorOn: the frame is the pelvis, the bone field names the class
    if (!combat::detail::LocalXformOk(m.local)) { NoBone(m, 1, &boneWorld); return false; }
    if (directions) {
        m.velocity = ClampV(boneWorld.ToLocalDir(m.velocity), combat::kFxMaxVector);
        m.power = ClampV(boneWorld.ToLocalDir(m.power), combat::kFxMaxVector);
    }
    m.seq = ++seq_;
    env_.send(m);
    if (m.kind == FxKind::Armor || n_.blood + n_.wounds + n_.pains + n_.hits < kLogFirst)
        HSM_LOG("fx: sent #%u %s on e%u bone %s part %u rate %.2f dmg rate %.2f loops %u extent %.1f", m.seq,
                KindName(m.kind), m.entity, m.bone.c_str(), m.bodyPart, m.rate, m.damageRate,
                m.loopCount, m.extent.x);
    return true;
}

bool FxSync::BoneXform(UObject* mesh, FName bone, Xform& out) const {
    if (!mesh) return false;
    static PreparedCall boneIndex, socketAt;
    Prepare(boneIndex, "SkinnedMeshComponent", "GetBoneIndex", {"BoneName", "ReturnValue"});
    Prepare(socketAt, "SceneComponent", "GetSocketTransform", {"InSocketName", "TransformSpace", "ReturnValue"});
    FTransform t;
    if (boneIndex.valid() && socketAt.valid()) {
        boneIndex.put(0, bone);
        if (!boneIndex.invoke(mesh) || boneIndex.take<int32_t>(1) < 0) return false;
        socketAt.put(0, bone).put<uint8_t>(1, 0);   // RTS_World
        if (!socketAt.invoke(mesh)) return false;
        t = socketAt.take<FTransform>(2);
    } else {
        Call index(mesh, "GetBoneIndex");
        if (!index.setName("BoneName", bone).invoke() || index.get<int32_t>("ReturnValue") < 0) return false;
        Call socket(mesh, "GetSocketTransform");
        socket.setName("InSocketName", bone);   // TransformSpace stays 0 in the zeroed buffer: RTS_World
        if (!socket.invoke()) return false;
        t = socket.get<FTransform>("ReturnValue");
    }
    if (!std::isfinite(t.translation.x) || !std::isfinite(t.rotation.w)) return false;
    out = ToXform(t);
    return true;
}

// ---------------------------------------------------------------- everyone else (a stand-in of that fighter)

// A peer's report on the receive path (host before it relays, client before it applies): the names it carries must be
// ones the receiver may look up or intern (M1, M2, M7), and a fighter's reports are limited per second (M1).
bool FxSync::Accept(const PaintFxMsg& m) {
    if (m.kind == FxKind::Voice) {
        if (!combat::ValidVoiceCueName(m.bone)) { Refuse("voice cue name", m, n_.badName); return false; }
    } else if (m.kind == FxKind::ArmorOn) {
        if (!combat::ValidArmorClassName(m.bone)) { Refuse("armour class name", m, n_.badName); return false; }
    } else if (!util::ValidBoneName(m.bone)) {
        Refuse("bone name", m, n_.badBone);
        return false;
    }
    if (!rxLimiter_.Allow(m.entity, m.kind, SteadyNowMs())) {
        if (++n_.rxLimited <= 3 || n_.rxLimited % 2000 == 0)
            HSM_LOG("fx: %s on e%u over the receive limit of %d a second (%llu dropped so far)", KindName(m.kind), m.entity,
                    combat::kFxMaxRxPerSecond, static_cast<unsigned long long>(n_.rxLimited));
        return false;
    }
    return true;
}

void FxSync::Refuse(const char* why, const PaintFxMsg& m, uint64_t& counter) {
    if (++counter > 3 && counter % 1000 != 0) return;
    HSM_LOG("fx: refused %s from e%u in a %s report (%llu so far): '%.64s'", why, m.entity, KindName(m.kind),
            static_cast<unsigned long long>(counter), util::StripControlChars(m.bone).c_str());
}

void FxSync::Forget(uint8_t entity) {
    if (entity <= kMaxWillies) {
        crossbows_[entity] = {}; crossbowOwed_[entity] = {}; damageWounds_[entity] = {};
    }
    limiter_.Forget(entity);
    rxLimiter_.Forget(entity);
    gate_.Forget(entity);
    armourHeld_.Forget(entity);
    woundRetry_.erase(std::remove_if(woundRetry_.begin(), woundRetry_.end(), [entity](const Held& h) { return h.m.entity == entity; }),
                      woundRetry_.end());
}

UObject* FxSync::ArmorTarget(const PaintFxMsg& m) {
    if (combat::IsStripRequest(m)) return env_.ownedActor ? env_.ownedActor(m.entity) : nullptr;
    return standIns_->ActorOf(m.entity);
}

void FxSync::Apply(const PaintFxMsg& m) {
    if (!active_) return;
    const double now = SteadyNowMs();
    if (ChangesArmor(m)) {   // never made here: Tick makes it once its fighter's paint queue has been quiet (T5)
        gate_.NoteArmour(m.entity, now);
        if (!armourHeld_.Push(m, now)) {
            ++n_.skipped;
            if (n_.armourRefused++ < kLogFirst)
                HSM_LOG("fx: armour change (%s) on e%u refused: %zu are waiting already (%llu)", KindName(m.kind), m.entity,
                        armourHeld_.Size(), static_cast<unsigned long long>(n_.armourRefused));
        }
        return;
    }
    // Blood and wound paint start the tasks that read the armour piece being swapped: dropped for a second after a change.
    if (armourHeld_.BlocksPaint(gate_, m, now)) {
        ++n_.skipped;
        return;
    }
    ApplyNow(m);
}

void FxSync::Tick(combat::BoltSamples* probe) {
    CrossbowTick(probe);
    CrossbowOwedTick();
    if (!woundRetry_.empty()) {
        std::vector<Held> todo;
        todo.swap(woundRetry_);
        const double now = SteadyNowMs();
        for (Held& h : todo) {
            UObject* standIn = active_ ? standIns_->ActorOf(h.m.entity) : nullptr;
            if (!standIn) { ++n_.skipped; continue; }
            if (PaintFlagsBusy(standIn) && now - h.since < kWoundRetryMs) { woundRetry_.push_back(std::move(h)); continue; }
            if (PaintFlagsBusy(standIn)) {   // still refused: dropped, never counted as applied
                ++n_.skipped;
                if (n_.woundGaveUp++ < kLogFirst)
                    HSM_LOG("fx: wound on e%u dropped: its stand-in's Box Vertex Paint gate stayed shut for %.0f ms (%llu)", h.m.entity,
                            now - h.since, static_cast<unsigned long long>(n_.woundGaveUp));
                continue;
            }
            Apply(h.m);   // Armour may have changed while the wound waited for the paint flags.
        }
    }
    if (!active_) return;
    const double now = SteadyNowMs();
    // The stock strip of a stand-in that is down cannot wait (OnStripBegin), so its queue is looked at beforehand.
    for (uint8_t e = 1; e <= kMaxWillies; ++e) {
        const VitalsMsg* v = standIns_->Vitals(e);
        UObject* standIn = v && ReportedDown(*v) && !armourHeld_.Waiting(e) ? standIns_->ActorOf(e) : nullptr;
        if (standIn) gate_.Observe(e, adapter_->PaintTasksQueued(standIn), now);
    }
    armourHeld_.Tick(gate_, now,
        [this](const PaintFxMsg& m) {   // no body to change: nothing to wait for, ApplyNow skips it
            UObject* target = ArmorTarget(m);
            return target ? adapter_->PaintTasksQueued(target) : PaintQueueState::Absent;
        },
        [this](const PaintFxMsg& m, double waitedMs) {
            if (paintWaitsLogged_ < kPaintLogFirst || waitedMs >= combat::kArmourLateMs)
                HSM_LOG("fx: armour change (%s) on e%u waited %.0f ms for a quiet paint queue (%u)", KindName(m.kind), m.entity,
                        waitedMs, ++paintWaitsLogged_);
            // A strip is a wish, not a change its owner made: after this long the fighter may have been up and down again.
            if (combat::IsStripRequest(m) && waitedMs > kStripStaleMs) { ++n_.skipped; return; }
            ApplyNow(m);
        },
        [](const PaintFxMsg& m, double waitedMs, PaintQueueState state) {
            HSM_LOG("fx: armour change (%s) on e%u still waits after %.0f ms (paint queue %s); it stays held until the queue is quiet",
                    KindName(m.kind), m.entity, waitedMs, PaintQueueStateName(state));
        });
}

void FxSync::ApplyNow(const PaintFxMsg& m) {
    if (!active_) return;
    if (combat::IsStripRequest(m)) { ApplyStrip(m); return; }
    UObject* standIn = standIns_->ActorOf(m.entity);
    UObject* mesh = standIn ? adapter_->Mesh(standIn) : nullptr;
    if (m.kind == FxKind::Voice) {
        if (standIn) ApplyVoice(m, standIn); else ++n_.skipped;
        return;
    }
    if (m.kind == FxKind::Crossbow) {
        if (standIn) ApplyCrossbow(m, standIn); else ++n_.skipped;
        return;
    }
    const bool framedByPelvis = m.kind == FxKind::ArmorOn;
    if (!framedByPelvis && !util::ValidBoneName(m.bone)) { Refuse("bone name", m, n_.badBone); return; }   // M7: before any MakeName of it
    Xform boneWorld;
    if (!mesh || !BoneXform(mesh, MakeName(framedByPelvis ? kArmorBone : m.bone.c_str()), boneWorld)) { ++n_.skipped; return; }
    switch (m.kind) {
        case FxKind::Blood: ApplyBlood(m, standIn, mesh, boneWorld); break;
        case FxKind::Wound: ApplyWound(m, standIn, mesh, boneWorld); break;
        case FxKind::Voice: break;      // above
        case FxKind::Crossbow: break;   // above
        case FxKind::HitSound: ApplyHitSound(m, standIn, boneWorld); break;
        case FxKind::Armor: ApplyArmor(m, standIn, mesh, boneWorld); break;
        case FxKind::ArmorOn: ApplyArmorOn(m, standIn, boneWorld); break;
    }
}

// ---------------------------------------------------------------- crossbows (rev 43, combat/hsm_crossbow_fx.h)

UObject* FxSync::CrossbowIn(UObject* willie, int hand) {
    UObject* w = willie ? ObjectIn(Field<UObject*>(willie, hand == 0 ? "Weapon R" : "Weapon L")) : nullptr;
    if (!w || IsGarbage(w)) return nullptr;
    const UClass* cls = ClassOf(w);
    auto it = crossbowClass_.find(cls);
    if (it == crossbowClass_.end())
        it = crossbowClass_.emplace(cls, FindProperty(ClassOf(w), "String Loaded") && FindProperty(ClassOf(w), "Bolt Loaded")).first;
    return it->second ? w : nullptr;
}

bool FxSync::ReadCrossbow(UObject* crossbow, combat::CrossbowState& out) {
    return GetBool(crossbow, "String Loaded", out.string) && GetBool(crossbow, "Bolt Loaded", out.bolt);
}

// The owner's side: each fighter simulated here, each hand that holds a crossbow. A crossbow first seen in a hand (picked
// up, given, a new fighter, a hand-off) only sets the baseline; the stand-in's own catch-up covers what it missed.
void FxSync::CrossbowTick(combat::BoltSamples* probe) {
    if (!active_ || !env_.ownedActor || !adapter_) return;
    for (uint8_t e = 1; e <= kMaxWillies; ++e) {
        UObject* willie = env_.ownedActor(e);
        for (int hand = 0; hand < 2; ++hand) {
            CrossbowWatch& w = crossbows_[e][size_t(hand)];
            UObject* x = willie ? CrossbowIn(willie, hand) : nullptr;
            combat::CrossbowState now;
            if (!x || !ReadCrossbow(x, now)) { w = {}; continue; }
            if (x != w.crossbow || ObjectIndex(x) != w.index) { w = {x, ObjectIndex(x), now}; continue; }
            const auto action = combat::CrossbowEdge(w.state, now);
            const bool lost = combat::CrossbowBoltLost(w.state, now);
            w.state = now;
            if (action == combat::CrossbowAction::Bolt) LogBolt(true, e, hand, w);
            else if (lost) LogBolt(false, e, hand, w);
            else if (probe && action == combat::CrossbowAction::Shoot && probe->Take(combat::BoltSamples::Release))
                LogRelease(e, w);
            if (!action || !limiter_.Allow(e, FxKind::Crossbow, SteadyNowMs())) continue;
            PaintFxMsg m;
            m.entity = e;
            m.kind = FxKind::Crossbow;
            m.bone = hand == 0 ? "hand_r" : "hand_l";
            m.bodyPart = uint8_t(*action);
            m.seq = ++seq_;
            env_.send(m);
            if (++n_.crossbow <= kLogFirst * 3)
                HSM_LOG("fx: sent #%u crossbow %s on e%u (%s hand)", m.seq, combat::CrossbowActionName(*action), e,
                        hand == 0 ? "right" : "left");
        }
    }
}

// #3440: the owner's bolt fell through its crossbow when reloading (Bolt Loaded back to 0, string still drawn, no shot).
// Each seat and each loss logs the bolt (Loaded Ammo, kept from the seat: it may be gone from the field by the loss) and
// the crossbow's rails: whether they simulate and how they answer the Weapon and BodyCollision channels, which the prop
// lease policy changes on weapons it holds. The seat and the loss lines diff into what changed. At most 24 per level.
namespace {
constexpr uint8_t kWeaponCh = 14, kBodyCollisionCh = 16;   // ECollisionChannel GameTraceChannel1 / 3 (hit_probe.cpp)
int ChannelResponse(UObject* comp, uint8_t channel) {
    Call c(comp, "GetCollisionResponseToChannel");
    c.set<uint8_t>("Channel", channel);
    return c.invoke() ? c.get<uint8_t>("ReturnValue") : -1;
}
int Simulates(UObject* comp) {
    Call c(comp, "IsSimulatingPhysics");
    c.setName("BoneName", FName{});
    return c.invoke() ? (c.get<bool>("ReturnValue") ? 1 : 0) : -1;
}
bool Where(UObject* comp, FVector& at) {
    Call c(comp, "K2_GetComponentLocation");
    if (!c.invoke()) return false;
    at = c.get<FVector>("ReturnValue");
    return true;
}
UObject* RootOf(UObject* actor) {
    Call r(actor, "K2_GetRootComponent");
    return r.invoke() ? r.get<UObject*>("ReturnValue") : nullptr;
}
}  // namespace

// A loaded string went slack. This is a sample after the event, possibly after the first contact.
void FxSync::LogRelease(uint8_t e, const CrossbowWatch& w) {
    UObject* bolt = adapter_->StillValid(w.bolt, w.boltIndex) && !IsGarbage(w.bolt) ? w.bolt : nullptr;
    UObject* root = bolt ? RootOf(bolt) : nullptr;
    double speed = -1;
    if (root) {
        Call v(root, "GetPhysicsLinearVelocity");
        if (v.setName("BoneName", FName{}).invoke()) {
            const FVector u = v.get<FVector>("ReturnValue");
            speed = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
        }
    }
    UObject* holder = bolt ? adapter_->FighterOf(bolt) : nullptr;
    HSM_LOG("bolt: release obj %d e%u credit e%u sim %d bodycoll %d speed %.0f cm/s", w.boltIndex, e,
            holder && env_.ownedEntity ? env_.ownedEntity(holder) : 0, root ? Simulates(root) : -1,
            root ? ChannelResponse(root, kBodyCollisionCh) : -1, speed);
}

void FxSync::LogBolt(bool seated, uint8_t e, int hand, CrossbowWatch& w) {
    const double now = SteadyNowMs();
    if (seated) {
        UObject** ammo = Field<UObject*>(w.crossbow, "Loaded Ammo");
        w.bolt = ammo && *ammo && !IsGarbage(*ammo) ? *ammo : nullptr;
        w.boltIndex = w.bolt ? ObjectIndex(w.bolt) : -1;
        w.seatedMs = now;
    }
    if (++boltLogs_ > kBoltLogsPerLevel) return;
    std::string bolt = w.bolt ? "the bolt is gone" : "no bolt read";
    if (w.bolt && adapter_->StillValid(w.bolt, w.boltIndex)) {
        UObject* root = RootOf(w.bolt);
        Call parent(w.bolt, "GetAttachParentActor");
        UObject* by = parent.invoke() ? parent.get<UObject*>("ReturnValue") : nullptr;
        UObject* const* holder = Field<UObject*>(w.bolt, "Parent Actor");   // one holder in 0.6.1.5
        int gravity = -1;
        double cm = -1;
        if (root) {
            Call g(root, "IsGravityEnabled");
            if (g.invoke()) gravity = g.get<bool>("ReturnValue") ? 1 : 0;
            UObject* xroot = RootOf(w.crossbow);
            FVector a{}, b{};
            if (xroot && Where(root, a) && Where(xroot, b))
                cm = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
        }
        char buf[320];
        std::snprintf(buf, sizeof buf, "%s sim %d gravity %d weapon %d bodycoll %d, attached to %s, holder %d, %.0f cm from the crossbow",
                      ObjectName(w.bolt).c_str(), root ? Simulates(root) : -1, gravity, root ? ChannelResponse(root, kWeaponCh) : -1,
                      root ? ChannelResponse(root, kBodyCollisionCh) : -1, by ? ObjectName(by).c_str() : "nothing",
                      holder ? int(*holder != nullptr) : -1, cm);
        bolt = buf;
    }
    std::string rails;
    if (!primitiveClass_) primitiveClass_ = FindClass("PrimitiveComponent");
    if (primitiveClass_) {
        Call comps(w.crossbow, "K2_GetComponentsByClass");
        comps.set<UClass*>("ComponentClass", primitiveClass_);
        if (comps.invoke()) {
            void* value = comps.paramPtr("ReturnValue");
            const FObjArray* arr = static_cast<const FObjArray*>(value);
            if (arr && arr->data && arr->num > 0 && arr->num <= 256)
                for (int32_t i = 0; i < arr->num; ++i) {
                    UObject* c = arr->data[i];
                    const std::string n = c ? ObjectName(c) : std::string();
                    if (n.rfind("CM_Test_Border", 0) != 0 && n.rfind("CM_Test_Holder", 0) != 0 && n.rfind("CM_Test_Peg", 0) != 0) continue;
                    char part[96];
                    std::snprintf(part, sizeof part, "%s%s s%d w%d b%d", rails.empty() ? "" : ", ", n.c_str() + 8, Simulates(c),
                                  ChannelResponse(c, kWeaponCh), ChannelResponse(c, kBodyCollisionCh));
                    rails += part;
                }
            if (FProperty* prop = FindProperty(comps.function(), "ReturnValue"); prop && value) ClearPropertyValue(prop, value);
        }
    }
    HSM_LOG("fx: crossbow bolt %s on e%u (%s hand, %.0f ms after the seat): %s | rails: %s", seated ? "seated" : "lost without a shot",
            e, hand == 0 ? "right" : "left", seated ? 0.0 : now - w.seatedMs, bolt.c_str(),
            rails.empty() ? "none found" : rails.c_str());
}

// A bolt of the stand-in's own on its crossbow: Event Add Bolt spawns one from the quiver and Event Load Bolt (no parameter in
// 0.6.1.5, Crossbow_Light.cpp:90) seats it; the stand-in's quiver is topped up to one first, so the Add Bolt is not refused.
bool FxSync::LoadBolt(UObject* crossbow, UObject* standIn) {
    Call load(crossbow, "Event Load Bolt");
    if (!load.valid()) return false;
    if (UObject** q = Field<UObject*>(standIn, "Attached Bolt Quiver"); q && *q)
        if (int32_t* n = Field<int32_t>(*q, "Projectile Count"); n && *n < 1) *n = 1;
    if (!Call(crossbow, "Event Add Bolt").invoke()) return false;
    UObject* bolt = ObjectIn(Field<UObject*>(crossbow, "Loaded Ammo"));
    return bolt && !IsGarbage(bolt) && load.invoke();
}

UObject* FxSync::StandInCrossbow(UObject* standIn, int hand) {
    UObject* x = CrossbowIn(standIn, hand);
    return x ? x : CrossbowIn(standIn, 1 - hand);
}

// Everyone else: the stand-in's crossbow in the owner's hand (or the other one) runs what it needs to match the owner.
void FxSync::ApplyCrossbow(const PaintFxMsg& m, UObject* standIn) {
    const int hand = m.bone == "hand_l" ? 1 : 0;
    const auto action = combat::CrossbowAction(m.bodyPart);
    UObject* x = StandInCrossbow(standIn, hand);
    combat::CrossbowState s;
    if (!x || !ReadCrossbow(x, s)) {
        // #4118: the owner dropped and took back its crossbow, and this report came in between. Kept as the state it
        // leaves, for when the stand-in holds the crossbow again (CrossbowOwedTick), instead of being lost.
        if (m.entity <= kMaxWillies)
            crossbowOwed_[m.entity] = {true, hand, m.seq, SteadyNowMs(), combat::CrossbowAfter(action)};
        if (++crossbowKept_ <= kLogFirst)
            HSM_LOG("fx: #%u crossbow %s on e%u: its stand-in holds no crossbow, kept for when it holds one again (%llu)", m.seq,
                    combat::CrossbowActionName(action), m.entity, static_cast<unsigned long long>(crossbowKept_));
        return;
    }
    if (m.entity <= kMaxWillies) crossbowOwed_[m.entity].owed = false;   // this report is newer than the kept one
    const auto now = combat::CrossbowReplayNow(s, action);
    const auto steps = combat::PlanCrossbowReplay(s, now);
    if (!RunCrossbowSteps(x, standIn, steps)) { Count(false, m); return; }
    if (now != action) {   // Event Load Bolt seats the bolt after two delays (Crossbow_Light.cpp:92, 274, 297).
        UObject* bolt = ObjectIn(Field<UObject*>(x, "Loaded Ammo"));
        if (m.entity > kMaxWillies || !bolt || IsGarbage(bolt)) { Count(false, m); return; }
        crossbowOwed_[m.entity] = {true, hand, m.seq, SteadyNowMs(), combat::CrossbowAfter(action),
                                   {standIn, ObjectIndex(standIn)}, {x, ObjectIndex(x)}, {bolt, ObjectIndex(bolt)}};
        return;
    }
    ++n_.crossbowReplayed;
    ++n_.applied;
    if (n_.crossbowReplayed <= kLogFirst * 3)
        HSM_LOG("fx: replayed #%u crossbow %s on the stand-in of e%u (%zu step(s), was string %d bolt %d)", m.seq,
                combat::CrossbowActionName(action), m.entity, steps.size(), int(s.string), int(s.bolt));
}

// #4118: a kept report's stand-in holds its crossbow again: brought to the owner's state, un-drawn if it has to be.
void FxSync::CrossbowOwedTick() {
    if (!active_) return;
    const double now = SteadyNowMs();
    for (uint8_t e = 1; e <= kMaxWillies; ++e) {
        CrossbowOwed& o = crossbowOwed_[e];
        if (!o.owed) continue;
        if (now - o.since > kCrossbowOwedMs) {
            o.owed = false;
            if (++crossbowOwedLapsed_ <= kLogFirst)
                HSM_LOG("fx: kept crossbow #%u on e%u dropped after %.0f ms waiting for %s", o.seq, e, now - o.since,
                        o.bow.obj ? "the bolt to seat" : "the crossbow");
            continue;
        }
        UObject* standIn = standIns_->ActorOf(e);
        UObject* x = standIn ? StandInCrossbow(standIn, o.hand) : nullptr;
        combat::CrossbowState s;
        if (o.bow.obj) {
            const bool same = standIn == o.shooter.obj && adapter_->StillValid(standIn, o.shooter.index) &&
                              x == o.bow.obj && adapter_->StillValid(x, o.bow.index) && ReadCrossbow(x, s) &&
                              ObjectIn(Field<UObject*>(x, "Loaded Ammo")) == o.bolt.obj &&
                              adapter_->StillValid(o.bolt.obj, o.bolt.index) && !IsGarbage(o.bolt.obj);
            const auto next = combat::ResumeCrossbowShot(s, same);
            if (next == combat::PendingShot::Wait) continue;
            o.owed = false;   // consume before Event Shoot, even if the call fails
            if (next == combat::PendingShot::Drop) { ++n_.skipped; continue; }
            if (!RunCrossbowSteps(x, standIn, {combat::CrossbowStep::Shoot})) { ++n_.failed; continue; }
            ++n_.applied;
            if (++n_.crossbowReplayed <= kLogFirst * 3)
                HSM_LOG("fx: replayed #%u crossbow shoot on the stand-in of e%u after its bolt seated (%.0f ms)", o.seq, e, now - o.since);
            continue;
        }
        if (!x || !ReadCrossbow(x, s)) continue;
        o.owed = false;
        const std::vector<combat::CrossbowStep> steps = combat::PlanCrossbowReconcile(s, o.target);
        const bool ok = steps.empty() || RunCrossbowSteps(x, standIn, steps);
        if (++crossbowCaughtUp_ <= kLogFirst * 3)
            HSM_LOG("fx: kept crossbow #%u on e%u caught up %.0f ms later: %zu step(s), was string %d bolt %d, now the owner's string %d%s%s",
                    o.seq, e, now - o.since, steps.size(), int(s.string), int(s.bolt), int(o.target.string),
                    o.target.boltKnown ? (o.target.bolt ? " bolt 1" : " bolt 0") : "", ok ? "" : " (a step failed)");
    }
}


bool FxSync::RunCrossbowSteps(UObject* x, UObject* standIn, const std::vector<combat::CrossbowStep>& steps) {
    ScriptHookBypass bypass;   // our own calls
    for (combat::CrossbowStep step : steps) {
        switch (step) {
            case combat::CrossbowStep::LoadString: {
                if (!SetBool(x, "String Loaded", true)) return false;   // 0.6.1.5 has no Event Load String
                break;
            }
            case combat::CrossbowStep::LoadBolt: if (!LoadBolt(x, standIn)) return false; break;
            case combat::CrossbowStep::Shoot: if (!Call(x, "Event Shoot").invoke()) return false; break;
        }
    }
    return true;
}

// The owner's cue on the stand-in's own Voice Audio, then its Helmet Muffle Voice (the low-pass a helmet puts on it).
void FxSync::ApplyVoice(const PaintFxMsg& m, UObject* standIn) {
    // M1: only a stock cue name is ever looked up (the lookup scans every loaded object). A name that did not resolve is
    // remembered for a minute, and new names are scanned for at most 4 a second, so a peer cannot turn messages into scans.
    if (!combat::ValidVoiceCueName(m.bone)) { Refuse("voice cue name", m, n_.badName); Count(false, m); return; }
    // Reliable voice cues can arrive after the owner's death on the pose channel, even before DED is copied.
    const VitalsMsg* v = standIns_->Vitals(m.entity);
    if (v && death::SkipReplicaLoop(m.bone, v->flags)) { ++n_.skipped; return; }
    UObject* const* audio = Field<UObject*>(standIn, "Voice Audio");
    // Clamp rate to safe range
    double rate = Clamp(m.rate, kVoiceRateMin, kVoiceRateMax);
    const double now = SteadyNowMs();
    UObject* sound = nullptr;
    const combat::NameCache<ObjRef>::Entry* known = voiceCues_.Find(m.bone, now);
    if (known && known->found && adapter_->StillValid(known->value.obj, known->value.index)) sound = known->value.obj;
    else if (known && !known->found) { ++n_.skipped; return; }   // looked up and not there: no second scan
    else {
        if (!cueScans_.Allow(now)) { ++n_.scanLimited; return; }
        sound = FindObject(m.bone, combat::IsVoiceWaveName(m.bone) ? "SoundWave" : "SoundCue");   // Gulp, Spit: wave assets (VO_Gulp, Willie_BP.cpp:31005)
        voiceCues_.Put(m.bone, sound ? ObjRef{sound, ObjectIndex(sound)} : ObjRef{}, sound != nullptr, now);
    }
    if (!audio || !*audio || !sound) { Count(false, m); return; }
    Call(*audio, "SetSound").set<UObject*>("NewSound", sound).invoke();
    Call(*audio, "SetVolumeMultiplier").set<float>("NewVolumeMultiplier", float(rate)).invoke();
    Call play(*audio, "Play");
    bool ok = play.set<float>("StartTime", 0.0f).invoke();
    {
        ScriptHookBypass bypass;   // our own call
        Call(standIn, "Helmet Muffle Voice").invoke();
    }
    Count(ok, m);
}

// A strip request for a fighter simulated here: another machine's fighter stripped our fallen fighter's stand-in
// there. Honoured only while it really is fallen (0.6.1.5 has no Block Undress Slots, so no per-slot gate here); the Remove Armor it runs is then reported to everyone as usual.
void FxSync::ApplyStrip(const PaintFxMsg& m) {
    UObject* own = env_.ownedActor ? env_.ownedActor(m.entity) : nullptr;
    if (!own || !Flag(own, "Fallen")) { ++n_.skipped; return; }
    if (env_.stripOff && env_.stripOff()) {   // the Stripping row Off: the stripper's machine keeps it on too (StripKeepsArmor)
        ++n_.skipped;
        if (n_.stripOff++ < kLogFirst)
            HSM_LOG("fx: strip of armour slot %u from my fallen e%u refused: Stripping is Off in this lobby (%llu)", unsigned(m.rate), m.entity,
                    static_cast<unsigned long long>(n_.stripOff));
        return;
    }
    UObject* mesh = adapter_->Mesh(own);
    Xform boneWorld;
    if (!mesh || !BoneXform(mesh, MakeName(kArmorBone), boneWorld)) { ++n_.skipped; return; }
    Call remove(own, "Remove Armor");
    remove.set<FTransform>("SpawnTransform", ToF(combat::FxFromBone(boneWorld, m.local))).set<uint8_t>("Slot", uint8_t(m.rate))
        .set<UObject*>("Disable Collision With", mesh);
    bool ok = false;
    {
        ScriptHookBypass bypass;   // our own call (the Remove Armor observer still reports it)
        ok = remove.valid() && remove.invoke();
    }
    HSM_LOG("fx: armour slot %u stripped from my fallen e%u at another machine's request%s", unsigned(m.rate), m.entity,
            ok ? "" : ": FAILED");
    Count(ok, m);
}

// The nearest loose piece of the owner's class to where the owner's lay, put on the stand-in by its own Pick Up Armor
// (Willie_BP.cpp:4623, build 26568321: it reads no Player flag, so none is raised any more).
void FxSync::ApplyArmorOn(const PaintFxMsg& m, UObject* standIn, const Xform& boneWorld) {
    // M2: only the armour Blueprint family is searched for (then handed to a Blueprint call on the stand-in). A class no
    // loaded object has is remembered for 5 s, and walks are limited to 10 a second.
    if (!combat::ValidArmorClassName(m.bone)) { Refuse("armour class name", m, n_.badName); Count(false, m); return; }
    const double now = SteadyNowMs();
    if (missingArmor_.Find(m.bone, now)) { ++n_.skipped; return; }
    if (!armorWalks_.Allow(now)) { ++n_.scanLimited; return; }
    const sync::V3 at = boneWorld.FromLocal(m.local.pos);
    bool classExists = false;
    UObject* best = nullptr;
    double bestD = kArmorMatchUu * kArmorMatchUu;
    std::unordered_map<UClass*, bool> ofClass;   // each class named once per pass, not each object
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || IsDefaultObject(o) || IsGarbage(o)) continue;
        auto cls = ofClass.find(ClassOf(o));
        if (cls == ofClass.end()) cls = ofClass.emplace(ClassOf(o), ObjectName(reinterpret_cast<UObject*>(ClassOf(o))) == m.bone).first;
        if (!cls->second) continue;
        classExists = true;
        Call parent(o, "GetAttachParentActor");
        if (!parent.invoke() || parent.get<UObject*>("ReturnValue")) continue;   // worn or carried already
        const sync::V3 p = ToV(adapter_->ActorLocation(o));
        const double d = (p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z);
        if (d < bestD) { bestD = d; best = o; }
    }
    // No loose piece (in the Crypts the loot sync removes this machine's copy as soon as the owner's take arrives, before this
    // held-back replay runs, #4237): a fresh piece of the class at the owner's spot, put on the same way.
    UClass* spawnClass = !best && env_.spawnMissingArmor ? FindClass(m.bone) : nullptr;
    const combat::ArmorOnSource source = combat::PlanArmorOn(best != nullptr, spawnClass != nullptr, env_.spawnMissingArmor);
    if (source == combat::ArmorOnSource::None) {
        if (!classExists && !spawnClass) missingArmor_.PutMiss(m.bone, now);   // nothing of that class here at all: not looked for again for a while
        HSM_LOG("fx: no loose %s within %.0f uu of the owner's for the stand-in of e%u%s", m.bone.c_str(), kArmorMatchUu, m.entity,
                env_.spawnMissingArmor ? " (its class is not loaded here)" : " (armor_on_spawn=0)");
        Count(false, m);
        return;
    }
    const bool spawned = source == combat::ArmorOnSource::Spawn;
    if (spawned) {
        best = adapter_->SpawnActorAt(spawnClass, ToF(at), adapter_->ActorRotation(standIn));
        if (!best) {
            HSM_LOG("fx: no loose %s for the stand-in of e%u, and spawning one FAILED", m.bone.c_str(), m.entity);
            Count(false, m);
            return;
        }
    }
    bool staticMesh = false;
    GetBool(best, "World Mesh Static", staticMesh);
    UObject* const* piece = Field<UObject*>(best, staticMesh ? "Armor Mesh Static" : "Armor Mesh Skeletal");
    Call pick(standIn, "Pick Up Armor");
    pick.set<UObject*>("Picked Armor", piece ? *piece : nullptr).set<UObject*>("Armor Actor", best);
    bool ok = false;
    {
        ScriptHookBypass bypass;   // our own call
        replaying_ = true;         // its swap-out Remove Armor is the owner's to report
        ok = pick.valid() && pick.invoke();
        replaying_ = false;
    }
    // Picked Up is the game's own verdict (a blocked slot or missing arming points leave it false)
    if (ok && FindProperty(pick.function(), "Picked Up") && !pick.get<bool>("Picked Up")) ok = false;
    if (spawned && !ok) adapter_->DestroyActor(best);   // never leave a stray loose copy beside the stand-in
    HSM_LOG("fx: %s put on the stand-in of e%u%s%s", m.bone.c_str(), m.entity,
            spawned ? " (no loose piece here: spawned one)" : "", ok ? "" : ": FAILED");
    if (ok && env_.gearChanged) env_.gearChanged(m.entity);
    Count(ok, m);
}

// Get Damage's blunt and bone cues at the hit, on the stand-in's bone (the stand-in's own Get Damage stops at
// Invulnerable before it plays them).
void FxSync::ApplyHitSound(const PaintFxMsg& m, UObject* standIn, const Xform& boneWorld) {
    const combat::HitSoundPlan plan = combat::PlanHitSound(m.velocity.x, m.velocity.y, m.extraVelocity, false);
    const sync::V3 at = boneWorld.FromLocal(m.local.pos);
    bool ok = true;
    if (const char* cue = BluntCueName(plan.blunt)) ok &= PlaySoundAt(standIn, cue, at, plan.bluntVolume);
    if (plan.boneVolume > 0) ok &= PlaySoundAt(standIn, kBoneCue, at, plan.boneVolume);
    Count(ok, m);
}

// The stand-in's own Remove Armor of the owner's slot at the owner's spawn spot: the piece leaves the stand-in, and the
// loose one it spawns is where the owner's lies, so the prop census pairs them.
void FxSync::ApplyArmor(const PaintFxMsg& m, UObject* standIn, UObject* mesh, const Xform& boneWorld) {
    if (stripped_.erase({m.entity, uint8_t(m.rate)})) { Count(true, m); return; }   // this machine stripped it already
    Xform spawn = combat::FxFromBone(boneWorld, m.local);
    Call remove(standIn, "Remove Armor");
    remove.set<FTransform>("SpawnTransform", ToF(spawn)).set<uint8_t>("Slot", uint8_t(m.rate))
        .set<UObject*>("Disable Collision With", mesh);
    bool ok = false;
    {
        ScriptHookBypass bypass;   // our own call
        replaying_ = true;
        ok = remove.valid() && remove.invoke();
        replaying_ = false;
    }
    HSM_LOG("fx: armour slot %u removed from the stand-in of e%u (#%u)%s", unsigned(m.rate), m.entity, m.seq, ok ? "" : ": FAILED");
    if (ok && env_.noteSpawn) env_.noteSpawn();   // the same loose piece, on this machine
    Count(ok, m);
}

bool FxSync::PlaySoundAt(UObject* standIn, const char* cue, const sync::V3& at, double volume) {
    static UObject* statics = nullptr;
    if (!statics) if (UObject* c = FindObject("GameplayStatics", "Class")) statics = DefaultObject(reinterpret_cast<UClass*>(c));
    UObject*& sound = cues_[cue];
    if (!sound) sound = FindObject(cue, "SoundCue");   // assets: they stay loaded with the fighter blueprint
    if (!statics || !sound) {
        if (!cueFailLogged_) HSM_LOG("fx: sound cue %s not found; hit sounds are not played", cue);
        cueFailLogged_ = true;
        return false;
    }
    Call play(statics, "PlaySoundAtLocation");
    play.set<UObject*>("WorldContextObject", standIn).set<UObject*>("Sound", sound).set<FVector>("Location", ToF(at))
        .set<float>("VolumeMultiplier", float(volume)).set<float>("PitchMultiplier", 1.0f);
    return play.valid() && play.invoke();
}

// The stand-in's own Spawn Blood, its gates set to the owner's state first so it decides as the owner's did, and its
// Bleeding (which scales the loop count) the owner's for the call.
void FxSync::ApplyBlood(const PaintFxMsg& m, UObject* standIn, UObject* mesh, const Xform& boneWorld) {
    double* bleeding = Field<double>(standIn, "Bleeding");
    double* lastRate = Field<double>(standIn, "Last Spawned Blood Rate");
    double* spRate = Field<double>(standIn, "Spawn Blood Sp Rate");
    uint8_t* part = Field<uint8_t>(standIn, "Spawn Blood Body Part");
    if (lastRate) *lastRate = m.gateLastRate;
    if (spRate) *spRate = m.gateSpRate;
    if (part) *part = m.gatePart;
    const double keepBleeding = bleeding ? *bleeding : 0.0;
    if (bleeding) *bleeding = m.bleeding;
    Call blood(standIn, "Spawn Blood");
    blood.set<FTransform>("Transform", ToF(combat::FxFromBone(boneWorld, m.local)))
        .set<double>("Spawn Rate", m.rate)
        .setName("Bone", MakeName(m.bone))
        .set<uint8_t>("Body Partt", m.bodyPart)
        .set<UObject*>("Body Mesh", mesh)
        .set<int32_t>("Loop Count", m.loopCount)
        .set<bool>("Extra Velocity", m.extraVelocity)
        .set<FVector>("Velocity", ToF(boneWorld.FromLocalDir(m.velocity)))
        .set<FVector>("Pover", ToF(boneWorld.FromLocalDir(m.power)))
        .set<bool>("Skip Check", false);
    bool ok = false;
    {
        ScriptHookBypass bypass;   // our own call
        ok = blood.valid() && blood.invoke();
    }
    if (bleeding) *bleeding = keepBleeding;
    Count(ok, m);
}

// The stand-in's own Box Vertex Paint over a private box at the owner's wound, with the owner's body part and damage
// rate, and Invulnerable (its first gate) lowered for the one call. The rig sets Invulnerable again every frame anyway.
void FxSync::ApplyWound(const PaintFxMsg& m, UObject* standIn, UObject* mesh, const Xform& boneWorld) {
    // Box Vertex Paint's first gate also refuses while the stand-in dismembers, swaps armour, sets armour up or has its hat
    // flag set (Willie_BP.cpp:2206): the call would return with nothing painted. The wound waits for the gate (Tick) for
    // up to kWoundRetryMs and is not counted as applied; one still refused then is dropped (skipped).
    if (PaintFlagsBusy(standIn)) {
        if (woundRetry_.size() < kWoundRetryMax) {
            if (n_.woundDeferred++ < kLogFirst)
                HSM_LOG("fx: wound on e%u waits: its stand-in is dismembering, swapping or setting up armour (retries up to %.0f ms) (%llu)",
                        m.entity, kWoundRetryMs, static_cast<unsigned long long>(n_.woundDeferred));
            woundRetry_.push_back({m, SteadyNowMs()});
        } else {
            ++n_.skipped;
        }
        return;
    }
    UObject* box = PaintBox(m.entity, standIn);
    if (!box) { ++n_.failed; return; }
    const Xform world = combat::FxFromBone(boneWorld, m.local);
    Call place(box, "K2_SetWorldTransform");
    place.set<FTransform>("NewTransform", ToF(world)).set<bool>("bSweep", false).set<bool>("bTeleport", true).invoke();
    Call(box, "SetBoxExtent").set<FVector>("InBoxExtent", ToF(m.extent)).set<bool>("bUpdateOverlaps", false).invoke();
    uint8_t* part = Field<uint8_t>(standIn, "Last Hit Body Part");
    double* rate = Field<double>(standIn, "Damage Rate (Additional)");
    const uint8_t keepPart = part ? *part : 0;
    const double keepRate = rate ? *rate : 0.0;
    if (part) *part = m.bodyPart;
    if (rate) *rate = m.damageRate;
    Call paint(standIn, "Box Vertex Paint");
    paint.set<UObject*>("Box", box).setName("Hit Bone", MakeName(m.bone)).set<UObject*>("Hit Primitive Component", mesh);
    bool ok = false;
    if (SetBool(standIn, "Invulnerable", false)) {
        {
            ScriptHookBypass bypass;   // our own call
            ok = paint.valid() && paint.invoke();
        }
        SetBool(standIn, "Invulnerable", true);
    }
    if (part) *part = keepPart;
    if (rate) *rate = keepRate;
    Count(ok, m);
}

void FxSync::Count(bool ok, const PaintFxMsg& m) {
    if (!ok) {
        ++n_.failed;
        if (n_.failed <= 3) HSM_LOG("fx: #%u %s on e%u could not be replayed", m.seq, KindName(m.kind), m.entity);
        return;
    }
    ++n_.applied;
    if (n_.applied <= kLogFirst)
        HSM_LOG("fx: replayed #%u %s on the stand-in of e%u bone %s", m.seq, KindName(m.kind), m.entity,
                m.bone.c_str());
}

// One private BoxComponent per stand-in, collision off before it is registered (the claims Hit Box pattern): Box Vertex
// Paint uses it only for its geometry ("is within" tests).
UObject* FxSync::PaintBox(uint8_t entity, UObject* standIn) {
    if (!boxClass_) return nullptr;
    Box& b = boxes_[entity];
    if (b.box && b.actor == standIn && adapter_->StillValid(b.actor, b.actorIndex) && adapter_->StillValid(b.box, b.boxIndex)) return b.box;
    b = Box{};
    const FTransform identity{};
    Call add(standIn, "AddComponentByClass");
    add.set<UClass*>("Class", boxClass_).set<bool>("bManualAttachment", false).set<FTransform>("RelativeTransform", identity)
        .set<bool>("bDeferredFinish", true);
    UObject* box = add.invoke() ? add.get<UObject*>("ReturnValue") : nullptr;
    if (!box) {
        if (!boxFailLogged_) HSM_LOG("fx: could not add a paint box to a stand-in; wounds are not shown");
        boxFailLogged_ = true;
        return nullptr;
    }
    Call(box, "SetCollisionEnabled").set<uint8_t>("NewType", 0).invoke();   // ECollisionEnabled::NoCollision
    Call(box, "SetGenerateOverlapEvents").set<bool>("bInGenerateOverlapEvents", false).invoke();
    Call(standIn, "FinishAddComponent").set<UObject*>("Component", box).set<bool>("bManualAttachment", false)
        .set<FTransform>("RelativeTransform", identity).invoke();
    b = Box{standIn, ObjectIndex(standIn), box, ObjectIndex(box)};
    HSM_LOG("fx: private paint box %s made on the stand-in of e%u", ObjectName(box).c_str(), entity);
    return box;
}

std::string FxSync::HealthLine() {
    const Counters& a = n_;
    const Counters& b = reported_;
    auto d = [](uint64_t now, uint64_t before) { return static_cast<unsigned long long>(now - before); };
    char line[560];
    std::snprintf(line, sizeof line, "fx: sent blood %llu wounds %llu pain %llu hits %llu armour %llu crossbow %llu (limited %llu nobone %llu noname %llu passed-on %llu) | replayed %llu (crossbow %llu, skipped %llu failed %llu) | refused rx-limit %llu name %llu bone %llu scan-limit %llu | %zu armour change(s) waiting",
                  d(a.blood, b.blood), d(a.wounds, b.wounds), d(a.pains, b.pains), d(a.hits, b.hits), d(a.armor, b.armor), d(a.crossbow, b.crossbow), d(a.limited, b.limited), d(a.noBone, b.noBone), d(a.noName, b.noName), d(a.passedOn, b.passedOn),
                  d(a.applied, b.applied), d(a.crossbowReplayed, b.crossbowReplayed),
                  d(a.skipped, b.skipped), d(a.failed, b.failed), d(a.rxLimited, b.rxLimited), d(a.badName, b.badName), d(a.badBone, b.badBone),
                  d(a.scanLimited, b.scanLimited), armourHeld_.Size());
    reported_ = n_;
    return line;
}

}  // namespace hsm::game
