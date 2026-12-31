#include "gameplay/standin_slots.h"
#include "gameplay/adapter.h"
#include "gameplay/owner_sync.h"
#include "combat/hsm_equip.h"
#include "log.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace hsm::game {
using namespace hsm::ue;
using combat::kEquipSlots;

namespace {

bool g_scabbardFix = true;   // scabbard_fix (SetStandInScabbardFix): off is 0.8.0-pre18's anchoring, no watchdog

constexpr double kLogAtMs[3] = {0.0, 1000.0, 3000.0};   // after the first pass: at bind, then ~1 s and ~3 s later
constexpr const char* kSlotLabel[kEquipSlots] = {"R1", "R2", "Back", "L1", "L2"};
constexpr int kBackSlot = 2;                             // its constraint already holds the Mesh
constexpr double kLostAfterMs = 1000.0;                  // a slot weapon's constraint is made a moment after it is spawned
constexpr uint8_t kWorldStatic = 0, kWorldDynamic = 1;   // ECollisionChannel (standin_rig.cpp)
constexpr uint8_t kIgnore = 0, kBlock = 2;               // ECollisionResponse::ECR_Ignore, ECR_Block
constexpr size_t kMemory = 64;                           // constraints / weapons remembered
constexpr double kSheathSlackCm = 5.0;                   // the game's sheath linear limits (24185754: Willie_BP.cpp:7023-7025; 26568321 sets the Z limit from the weapon length, :3273-3290)
constexpr double kSnapBackCm = 15.0;                     // a waist weapon farther than this from its socket is put back first
constexpr uint8_t kWorldSpace = 0;                       // ERelativeTransformSpace::RTS_World

double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

UObject* ObjField(UObject* o, const char* name) { return o ? ObjectIn(Field<UObject*>(o, name)) : nullptr; }

// Willie_BP's slot variables and sheath constraints by slot (SheathSlots_Enum order: R 1, R 2, Back, L 1, L 2), each name
// written out so tools/check_reflection.py sees it (as equip_sync.cpp).
int32_t SlotOffset(const UClass* cls, int slot) {
    FProperty* p = nullptr;
    switch (slot) {
        case 0: p = FindProperty(cls, "Weapon Slot R 1"); break;
        case 1: p = FindProperty(cls, "Weapon Slot R 2"); break;
        case 2: p = FindProperty(cls, "Weapon Slot Back"); break;
        case 3: p = FindProperty(cls, "Weapon Slot L 1"); break;
        case 4: p = FindProperty(cls, "Weapon Slot L 2"); break;
    }
    return p && PropertySize(p) == int32_t(sizeof(UObject*)) ? PropertyOffset(p) : -1;
}
UObject* SlotAt(UObject* w, int32_t off) {
    return off < 0 ? nullptr : ObjectIn(reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(w) + off));
}
UObject* SlotActor(UObject* w, int slot) { return w ? SlotAt(w, SlotOffset(ClassOf(w), slot)) : nullptr; }
UObject* SlotConstraint(UObject* w, int slot) {
    switch (slot) {
        case 0: return ObjField(w, "Slot R 1 Constraint");
        case 1: return ObjField(w, "Slot R 2 Constraint");
        case 2: return ObjField(w, "Slot Back Constraint");
        case 3: return ObjField(w, "Slot L 1 Constraint");
        case 4: return ObjField(w, "Slot L 2 Constraint");
        default: return nullptr;
    }
}

// The socket of the Mesh a weapon sheathes at in a slot, by its SheathSlot (a copy of equip_sync.cpp SlotSocket); null for
// none.
const char* SlotSocket(uint8_t sheathSlot, int slot) {
    static constexpr const char* kSmall[kEquipSlots] = {"Sheath_Slot_R_1", "Sheath_Slot_R_2", "Sheath_Slot_Back", "Sheath_Slot_L_1",
                                                        "Sheath_Slot_L_2"};
    static constexpr const char* kLarge[kEquipSlots] = {"Sheath_Slot_R_3", "Sheath_Slot_R_4", "Sheath_Slot_Back", "Sheath_Slot_L_3",
                                                        "Sheath_Slot_L_4"};
    switch (sheathSlot) {
        case 0: return kSmall[slot];
        case 1: return kLarge[slot];
        case 2: return "Sheath_Slot_Shoulder_L";
        case 3: return "Sheath_Slot_Back";
        default: return nullptr;
    }
}

// A component that is there and not being destroyed (equip_sync.cpp Live).
bool ComponentLive(UObject* component) {
    if (!component) return false;
    Call c(component, "IsBeingDestroyed");
    return c.invoke() && !c.get<bool>("ReturnValue");
}

bool Simulating(UObject* body) {
    if (!body) return false;
    Call c(body, "IsSimulatingPhysics");
    c.setName("BoneName", FName{});
    return c.invoke() && c.get<bool>("ReturnValue");
}

// The socket of the Mesh a slot's weapon sheathes at (null when it has none).
const char* SocketOf(UObject* weapon, int slot) {
    const uint8_t* sheathSlot = weapon ? Field<uint8_t>(weapon, "SheathSlot") : nullptr;
    return sheathSlot ? SlotSocket(*sheathSlot, slot) : nullptr;
}

// A weapon with SheathSlot 0 hangs in a physics scabbard (Sheathe on Spawn's scabbard branch, Willie_BP.cpp:9936-9975; :7114-7160 up to 24185754): both
// bodies are put at the socket's own transform, no hang.
bool InScabbard(UObject* weapon) {
    const uint8_t* sheathSlot = weapon ? Field<uint8_t>(weapon, "SheathSlot") : nullptr;
    return sheathSlot && *sheathSlot == 0;
}

// How far up its shaft the weapon hangs from its sheath socket (combat::SheathHang, as the game's Sheathe on Spawn); none
// for a scabbard weapon.
double HangOf(UObject* weapon) {
    if (g_scabbardFix && InScabbard(weapon)) return 0.0;
    const double* length = weapon ? Field<double>(weapon, "Length to Top R Default") : nullptr;
    const uint8_t* grip = weapon ? Field<uint8_t>(weapon, "Grip R Hand Default") : nullptr;
    return length ? combat::SheathHang(*length, grip ? *grip : uint8_t(0)) : 0.0;
}

// Where the weapon's root sits when it hangs at that socket of the Mesh as the game hangs it, the weapon turned as the
// socket (combat::HangRoot); false when the socket cannot be read.
bool HangPlace(UObject* mesh, const char* socket, double hang, FTransform& out) {
    if (!mesh || !socket) return false;
    Call sock(mesh, "GetSocketTransform");
    sock.setName("InSocketName", MakeName(socket)).set<uint8_t>("TransformSpace", kWorldSpace);
    if (!sock.invoke()) return false;
    out = sock.get<FTransform>("ReturnValue");
    const std::array<double, 3> root = combat::HangRoot({out.translation.x, out.translation.y, out.translation.z},
                                                        {out.rotation.x, out.rotation.y, out.rotation.z, out.rotation.w}, hang);
    out.translation = FVector{root[0], root[1], root[2]};
    return true;
}

// Distance in cm from the weapon body to where it hangs at that socket of the Mesh; -1 when either cannot be read.
double SocketDistance(UObject* mesh, UObject* body, const char* socket, double hang) {
    if (!mesh || !body || !socket) return -1.0;
    Call at(body, "K2_GetComponentLocation");
    FTransform t;
    if (!at.invoke() || !HangPlace(mesh, socket, hang, t)) return -1.0;
    const FVector a = at.get<FVector>("ReturnValue"), b = t.translation;
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

// One slot as the anchor sees it.
struct Slot {
    UObject* weapon = nullptr;
    UObject* constraint = nullptr;
    UObject* body = nullptr;   // the weapon's BaseMesh
    UObject* scabbard = nullptr;   // a scabbard weapon's "Scabbard" body (it holds the weapon, and hangs from the waist), else null
    bool live = false;         // the constraint is there and not being destroyed
    bool own = false;          // the weapon's "Parent Actors" lists this stand-in
    bool held = false;         // in a hand (a draw grabs it while the slot variable still holds it)
    bool anchor = false;       // combat::SlotAnchorPlan, an own weapon with a BaseMesh
    bool place = false;        // combat::SlotPlacePlan (waiting for its constraint), an own weapon with a BaseMesh
};

std::array<Slot, kEquipSlots> ReadSlots(UObject* willie) {
    std::array<Slot, kEquipSlots> out{};
    std::array<const void*, kEquipSlots> actors{};
    std::array<bool, kEquipSlots> live{};
    for (int k = 0; k < kEquipSlots; ++k) {
        Slot& s = out[size_t(k)];
        s.weapon = SlotActor(willie, k);
        s.constraint = SlotConstraint(willie, k);
        s.live = ComponentLive(s.constraint);
        actors[size_t(k)] = s.weapon;
        live[size_t(k)] = s.live;
    }
    const std::array<const void*, 2> hands = {ObjField(willie, "Weapon R"), ObjField(willie, "Weapon L")};
    const std::array<bool, kEquipSlots> plan = combat::SlotAnchorPlan(actors, live, hands);
    const std::array<bool, kEquipSlots> placePlan = combat::SlotPlacePlan(actors, live, hands);
    for (int k = 0; k < kEquipSlots; ++k) {
        Slot& s = out[size_t(k)];
        if (!s.weapon) continue;
        s.body = ObjField(s.weapon, "BaseMesh");
        if (g_scabbardFix && s.body && InScabbard(s.weapon)) s.scabbard = ObjField(s.weapon, "Scabbard");
        s.own = combat::SheathedOwn(game::Adapter::WeaponHeldBy(s.weapon, willie), s.live, game::Adapter::WeaponHolder(s.weapon) != nullptr);
        s.held = s.weapon == hands[0] || s.weapon == hands[1];
        s.anchor = plan[size_t(k)] && s.own && s.body;
        s.place = placePlan[size_t(k)] && s.own && s.body;
    }
    return out;
}

// What was already done, by object (an entry only counts while its index still holds the same object).
using Seen = std::vector<std::pair<UObject*, int32_t>>;
bool Remembered(Seen& seen, UObject* o) {
    seen.erase(std::remove_if(seen.begin(), seen.end(), [](const auto& e) { return ObjectAt(e.second) != e.first; }), seen.end());
    return std::any_of(seen.begin(), seen.end(), [&](const auto& e) { return e.first == o; });
}
void Remember(Seen& seen, UObject* o) {
    if (seen.size() >= kMemory) seen.erase(seen.begin());
    seen.emplace_back(o, ObjectIndex(o));
}

// The held weapons' body policy (standin_rig.cpp SetBodyPolicy): gravity off and world geometry ignored, pawn / body /
// weapon contacts stay.
void SetBodyPolicy(UObject* body) {
    Call(body, "SetEnableGravity").set<bool>("bGravityEnabled", false).invoke();
    Call(body, "SetCollisionResponseToChannel").set<uint8_t>("Channel", kWorldStatic).set<uint8_t>("NewResponse", kIgnore).invoke();
    Call(body, "SetCollisionResponseToChannel").set<uint8_t>("Channel", kWorldDynamic).set<uint8_t>("NewResponse", kIgnore).invoke();
}

// A sheathed weapon is a physics object hanging from its sheath joint, as on the owner's machine: gravity on and the world
// blocking it again (the held-weapon policy above, left over from a hand, made it float stiffly at the hip).
void SetSheathPolicy(UObject* body) {
    Call(body, "SetEnableGravity").set<bool>("bGravityEnabled", true).invoke();
    Call(body, "SetCollisionResponseToChannel").set<uint8_t>("Channel", kWorldStatic).set<uint8_t>("NewResponse", kBlock).invoke();
    Call(body, "SetCollisionResponseToChannel").set<uint8_t>("Channel", kWorldDynamic).set<uint8_t>("NewResponse", kBlock).invoke();
}

// A teleporting move of a component by d, then at rest (standin_rig.cpp MoveBy / HoldStill).
void MoveBy(UObject* body, const sync::V3& d) {
    Call at(body, "K2_GetComponentLocation");
    if (!at.invoke()) return;
    const FVector p = at.get<FVector>("ReturnValue");
    Call(body, "K2_SetWorldLocation").set("NewLocation", FVector{p.x + d.x, p.y + d.y, p.z + d.z}).set<bool>("bSweep", false)
        .set<bool>("bTeleport", true).invoke();
}
void HoldStill(UObject* body) {
    Call(body, "SetPhysicsLinearVelocity").set("NewVel", FVector{}).set<bool>("bAddToCurrent", false).setName("BoneName", FName{}).invoke();
    Call(body, "SetPhysicsAngularVelocityInDegrees").set("NewAngVel", FVector{}).set<bool>("bAddToCurrent", false)
        .setName("BoneName", FName{}).invoke();
}

// Teleports the weapon body to where it hangs at the socket (HangPlace, its own scale kept), then at rest: a waist weapon
// that fell before the constraint is made again (it would keep the offset).
bool SnapToSocket(UObject* mesh, UObject* body, const char* socket, double hang) {
    Call scale(body, "K2_GetComponentScale");
    FTransform t;
    if (!HangPlace(mesh, socket, hang, t) || !scale.invoke()) return false;
    t.scale = scale.get<FVector>("ReturnValue");
    Call set(body, "K2_SetWorldTransform");
    set.set("NewTransform", t).set<bool>("bSweep", false).set<bool>("bTeleport", true);
    if (!set.invoke()) return false;
    HoldStill(body);
    return true;
}

// Distance in cm from the slot's weapon (or, if farther, its scabbard) to where they hang at that socket; -1 when unreadable.
double SlotDistance(UObject* mesh, const Slot& s, const char* socket, double hang) {
    double cm = SocketDistance(mesh, s.body, socket, hang);
    if (s.scabbard) cm = std::max(cm, SocketDistance(mesh, s.scabbard, socket, hang));
    return cm;
}

// The weapon and its scabbard back at the socket, at rest.
bool SnapSlot(UObject* mesh, const Slot& s, const char* socket, double hang) {
    const bool body = SnapToSocket(mesh, s.body, socket, hang);
    const bool scabbard = !s.scabbard || SnapToSocket(mesh, s.scabbard, socket, hang);
    return body && scabbard;
}

// The sheath joint that holds a scabbard to the waist: the scabbard's first child component (the game's own lookup,
// Willie_BP.cpp:1716 and 1768; :1450 and :1499 up to 24185754), a PhysicsConstraintComponent made as the weapon was sheathed (Mesh 'pelvis' on the
// other end). Null when there is none. The slot variable "Slot R 1 Constraint" etc. is the other joint, scabbard to weapon.
UObject* ScabbardJoint(UObject* scabbard) {
    if (!ComponentLive(scabbard)) return nullptr;
    Call child(scabbard, "GetChildComponent");
    child.set<int32_t>("ChildIndex", 0);
    UObject* joint = child.invoke() ? child.get<UObject*>("ReturnValue") : nullptr;
    if (!joint || ObjectName(reinterpret_cast<UObject*>(ClassOf(joint))).find("PhysicsConstraint") == std::string::npos) return nullptr;
    return ComponentLive(joint) ? joint : nullptr;
}

// Moves a constraint component to the origin of another component (unscaled), so SetConstrainedComponents makes its frames there.
void PlaceJointAt(UObject* joint, UObject* at) {
    Call where(at, "K2_GetComponentToWorld");
    if (!where.invoke()) return;
    FTransform t = where.get<FTransform>("ReturnValue");
    t.scale = FVector{1.0, 1.0, 1.0};
    Call(joint, "K2_SetWorldTransform").set("NewTransform", t).set<bool>("bSweep", false).set<bool>("bTeleport", true).invoke();
}

// rig: <willie> slots: R1 <weapon or -> c=<constraint live> sim=<BaseMesh simulating> <distance to its socket>cm | R2 ...
void LogSlots(UObject* willie) {
    UObject* mesh = ObjField(willie, "Mesh");
    char line[1024];
    size_t n = size_t(std::snprintf(line, sizeof line, "rig: %s slots:", ObjectName(willie).c_str()));
    for (int k = 0; k < kEquipSlots && n < sizeof line; ++k) {
        UObject* weapon = SlotActor(willie, k);
        UObject* body = ObjField(weapon, "BaseMesh");
        const std::string name = weapon ? ObjectName(weapon) : "-";
        const int w = std::snprintf(line + n, sizeof line - n, "%s %s %s c=%d sim=%d %.0fcm", k ? " |" : "", kSlotLabel[k], name.c_str(),
                                    ComponentLive(SlotConstraint(willie, k)) ? 1 : 0, Simulating(body) ? 1 : 0,
                                    SocketDistance(mesh, body, SocketOf(weapon, k), HangOf(weapon)));
        n = std::min(n + size_t(std::max(w, 0)), sizeof line - 1);
    }
    HSM_LOG("%s", line);
}

}  // namespace

UObject* SheathOwners::Find(UObject* weapon) {
    // Resolve stand-ins and slots only on the first weapon with no listed holder.
    if (const StandIns* live = std::exchange(replicas_, nullptr))
        for (uint8_t e = 1; e <= kMaxWillies; ++e) Add(live->ActorOf(e));
    const UClass* last = nullptr;
    std::array<int32_t, kEquipSlots> offsets;
    for (const Ref& fighter : fighters_) {
        if (!fighter.Current()) continue;
        const UClass* cls = ClassOf(fighter.actor);
        if (!cls) continue;
        if (cls != last) {
            for (int k = 0; k < kEquipSlots; ++k) offsets[k] = SlotOffset(cls, k);
            last = cls;
        }
        for (int k = 0; k < kEquipSlots; ++k)
            if (UObject* w = SlotAt(fighter.actor, offsets[k])) slots_.push_back({{w, IdentityOf(w)}, fighter, k});
    }
    fighters_.clear();
    for (const auto& s : slots_) {
        if (s.weapon.actor != weapon || !s.weapon.Current() || !s.fighter.Current()) continue;
        // A slot can change during the pass. Its old value can also outlive its constraint.
        UObject* fighter = s.fighter.actor;
        if (SlotActor(fighter, s.index) == weapon && ComponentLive(SlotConstraint(fighter, s.index))) return fighter;
    }
    return nullptr;
}

void StandInSlots::Track(UObject* willie, double now) {
    if (willie == willie_ && ObjectIndex(willie) == index_) return;
    willie_ = willie;
    index_ = ObjectIndex(willie);
    firstMs_ = now;
    logged_ = 0;
    lastWatchMs_ = -1e18;
    drift_.Clear();
}

void StandInSlots::Maintain(UObject* willie) {
    if (!willie) return;
    const double now = NowMs();
    Track(willie, now);
    if (logged_ < 3 && now - firstMs_ >= kLogAtMs[logged_]) {
        LogSlots(willie);
        ++logged_;
    }
    Anchor(willie, now - firstMs_ >= kLostAfterMs);
}

void StandInSlots::Shift(UObject* willie, const sync::V3& d) {
    if (!willie) return;
    for (const Slot& s : ReadSlots(willie))
        if (s.anchor) {
            MoveBy(s.body, d);
            HoldStill(s.body);
            if (s.scabbard) {   // the scabbard goes with its weapon, or the joint between them drags it back
                MoveBy(s.scabbard, d);
                HoldStill(s.scabbard);
            }
        }
}

// rig: <willie> slot <R1..> <weapon> <cm> cm from its socket (visible <0/1>, hidden in game <0/1>, parent <name>, simulating <0/1>)
static void LogFar(UObject* willie, int k, const Slot& s, double cm) {
    bool visible = false, hidden = false;
    Call vis(s.body, "IsVisible");
    if (vis.invoke()) visible = vis.get<bool>("ReturnValue");
    GetBool(s.body, "bHiddenInGame", hidden);
    Call attach(s.body, "GetAttachParent");
    UObject* parent = attach.invoke() ? attach.get<UObject*>("ReturnValue") : nullptr;
    HSM_LOG("rig: %s slot %s %s %.0f cm from its socket (visible %d, hidden in game %d, parent %s, simulating %d)",
            ObjectName(willie).c_str(), kSlotLabel[k], ObjectName(s.weapon).c_str(), cm, visible ? 1 : 0, hidden ? 1 : 0,
            parent ? ObjectName(parent).c_str() : "none", Simulating(s.body) ? 1 : 0);
}

void StandInSlots::Watch(UObject* willie) {
    if (!willie) return;
    const double now = NowMs();
    Track(willie, now);
    if (now - lastWatchMs_ < combat::kSlotWatchMs) return;
    lastWatchMs_ = now;
    UObject* mesh = ObjField(willie, "Mesh");
    if (!mesh) return;
    const std::array<Slot, kEquipSlots> slots = ReadSlots(willie);
    for (int k = 0; k < kEquipSlots; ++k) {
        const Slot& s = slots[size_t(k)];
        if (!s.anchor && !s.place) continue;   // an own sheathed weapon with a body (a drawn one is in a hand)
        const char* socket = SocketOf(s.weapon, k);
        const double hang = HangOf(s.weapon);
        const double cm = SlotDistance(mesh, s, socket, hang);
        const uint64_t key = (uint64_t(uint32_t(ObjectIndex(s.weapon))) << 8) | uint64_t(k);
        const combat::SlotDriftVerdict v = drift_.Observe(key, cm, now);
        if (v.report) LogFar(willie, k, s, cm);
        if (!v.snap || !g_scabbardFix) continue;   // the lines above stay on with scabbard_fix=0
        Anchor(willie, false);   // a joint still waiting to be moved to the Mesh goes first
        if (SnapSlot(mesh, s, socket, hang) && v.snaps <= 2)
            HSM_LOG("rig: %s slot %s %s drifted %.0f cm from its socket, put back (%d)", ObjectName(willie).c_str(), kSlotLabel[k],
                    ObjectName(s.weapon).c_str(), cm, v.snaps);
    }
}

void StandInSlots::Anchor(UObject* willie, bool logLost) {
    static Seen retargeted, lost, snapped, placed;   // game thread only
    UObject* mesh = willie ? ObjField(willie, "Mesh") : nullptr;
    if (!mesh) return;
    const std::array<Slot, kEquipSlots> slots = ReadSlots(willie);
    for (int k = 0; k < kEquipSlots; ++k) {
        const Slot& s = slots[size_t(k)];
        if (s.anchor) {
            SetSheathPolicy(s.body);
            if (s.scabbard) SetSheathPolicy(s.scabbard);
            // A scabbard weapon (SheathSlot 0): the weapon hangs from its scabbard by the slot constraint, and the scabbard
            // from the waist by a joint of its own (BoneCore up to 24185754). That joint moves to the Mesh when it is not there; the slot constraint stays as the game
            // made it. (Retargeting the slot constraint like the waist slots below pinned the weapon to a point 3 m under
            // the pelvis: it is left where the game spawned it, not at the socket, and the new joint frames came from there.)
            if (s.scabbard) {
                UObject* joint = ScabbardJoint(s.scabbard);   // none yet: tried again on the next pass
                if (joint && !Remembered(retargeted, joint)) {
                    // 26568321 attaches the scabbard to the Mesh 'pelvis' itself (Willie_BP.cpp:9942, :1794, :2002): nothing to move.
                    Call got(joint, "GetConstrainedComponents");
                    if (got.invoke() && got.get<UObject*>("OutComponent2") == mesh) {
                        FName bone2{};
                        bone2 = got.get<FName>("OutBoneName2");
                        Remember(retargeted, joint);
                        HSM_LOG("rig: %s slot %s: scabbard joint already holds the Mesh at bone %s (%s): kept as the game made it",
                                ObjectName(willie).c_str(), kSlotLabel[k], NameToString(bone2).c_str(), ObjectName(s.weapon).c_str());
                        continue;
                    }
                    const char* socket = SocketOf(s.weapon, k);
                    const double away = SlotDistance(mesh, s, socket, 0.0);
                    if (away > kSnapBackCm && SnapSlot(mesh, s, socket, 0.0) && !Remembered(snapped, s.weapon)) {
                        Remember(snapped, s.weapon);
                        HSM_LOG("rig: %s slot %s snapped back from %.0fcm", ObjectName(willie).c_str(), kSlotLabel[k], away);
                    }
                    // The joint's own place first: the game attached it to the scabbard keeping its relative transform, which
                    // moved it away from the scabbard, and SetConstrainedComponents makes the joint frames from where the
                    // component stands.
                    PlaceJointAt(joint, s.scabbard);
                    Call c(joint, "SetConstrainedComponents");
                    c.set<UObject*>("Component1", s.scabbard).setName("BoneName1", FName{}).set<UObject*>("Component2", mesh)
                        .setName("BoneName2", MakeName("pelvis"));
                    if (c.invoke()) {
                        Remember(retargeted, joint);
                        HSM_LOG("rig: %s slot %s scabbard joint moved to the Mesh (%s, was %.0fcm from its socket)",
                                ObjectName(willie).c_str(), kSlotLabel[k], ObjectName(s.weapon).c_str(), away);
                    }
                }
            } else if (k != kBackSlot && !Remembered(retargeted, s.constraint)) {
                // A waist slot whose constraint still holds something else than the Mesh (24185754 anchored it to BoneCore, whose collision
                // the rig switches off) is moved to the pelvis body, the one the rig drives.
                // The new constraint keeps the weapon where it is: one that fell meanwhile (the game
                // makes the constraint a moment after spawning the weapon) goes back to its socket first.
                const char* socket = SocketOf(s.weapon, k);
                const double hang = HangOf(s.weapon);
                const double away = SocketDistance(mesh, s.body, socket, hang);
                if (away > kSnapBackCm && SnapToSocket(mesh, s.body, socket, hang) && !Remembered(snapped, s.weapon)) {
                    Remember(snapped, s.weapon);
                    HSM_LOG("rig: %s slot %s snapped back from %.0fcm", ObjectName(willie).c_str(), kSlotLabel[k], away);
                }
                // 26568321: Create Sheath Constraint R/L already constrains the weapon to the Mesh, at the socket's own bone, with
                // the hang point and a Z limit from the weapon length (Willie_BP.cpp:3273 / :3372, :9850); BoneCore is gone.
                // Retargeting that to 'pelvis' would replace the socket bone and the game's frames with the waist's: such a
                // constraint is left as the game made it.
                Call got(s.constraint, "GetConstrainedComponents");
                UObject* const second = got.invoke() ? got.get<UObject*>("OutComponent2") : nullptr;
                if (second == mesh) {
                    FName bone2{};
                    bone2 = got.get<FName>("OutBoneName2");
                    Remember(retargeted, s.constraint);
                    HSM_LOG("rig: %s slot %s: sheath constraint already holds the Mesh at bone %s (%s): kept as the game made it",
                            ObjectName(willie).c_str(), kSlotLabel[k], NameToString(bone2).c_str(), ObjectName(s.weapon).c_str());
                    continue;
                }
                Call c(s.constraint, "SetConstrainedComponents");
                c.set<UObject*>("Component1", s.body).setName("BoneName1", FName{}).set<UObject*>("Component2", mesh)
                    .setName("BoneName2", MakeName("pelvis"));
                if (c.invoke()) {
                    Remember(retargeted, s.constraint);
                    // SetConstrainedComponents makes the frames again from where the weapon is: the game's hang point
                    // and slack (24185754: Willie_BP.cpp:7022-7025) go back on, or the weapon hangs by its root.
                    Call(s.constraint, "SetConstraintReferencePosition").set<uint8_t>("Frame", 0)
                        .set("RefPosition", FVector{0.0, 0.0, hang}).invoke();   // Frame1: the weapon
                    Call(s.constraint, "SetLinearXLimit").set<uint8_t>("ConstraintType", 1).setReal("LimitSize", kSheathSlackCm).invoke();   // LCM_Limited
                    Call(s.constraint, "SetLinearYLimit").set<uint8_t>("ConstraintType", 1).setReal("LimitSize", kSheathSlackCm).invoke();
                    Call(s.constraint, "SetLinearZLimit").set<uint8_t>("ConstraintType", 1).setReal("LimitSize", kSheathSlackCm).invoke();
                }
            }
        } else if (s.place) {
            // Spawned away from the stand-in (about 6 m) and constrained a moment later: kept at its socket meanwhile, so
            // it never shows where it was spawned (the sheath flicker).
            SetBodyPolicy(s.body);
            const char* socket = SocketOf(s.weapon, k);
            const double hang = HangOf(s.weapon);
            const double away = SocketDistance(mesh, s.body, socket, hang);
            if (away > kSnapBackCm && SnapToSocket(mesh, s.body, socket, hang) && !Remembered(placed, s.weapon)) {
                Remember(placed, s.weapon);
                HSM_LOG("rig: %s slot %s kept at its socket until its constraint is made (was %.0fcm away)",
                        ObjectName(willie).c_str(), kSlotLabel[k], away);
            }
            if (logLost && !Remembered(lost, s.weapon)) {   // still none: the game never made it (or it broke)
                Remember(lost, s.weapon);
                HSM_LOG("rig: %s slot %s lost its sheath constraint", ObjectName(willie).c_str(), kSlotLabel[k]);
            }
        } else if (logLost && s.weapon && s.own && !s.held && !s.live && !Remembered(lost, s.weapon)) {
            Remember(lost, s.weapon);
            HSM_LOG("rig: %s slot %s lost its sheath constraint", ObjectName(willie).c_str(), kSlotLabel[k]);
        }
    }
}

void SetStandInScabbardFix(bool on) { g_scabbardFix = on; }

}  // namespace hsm::game
