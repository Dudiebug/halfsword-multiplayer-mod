// One owner's physical state of a fighter in one frame: the stream that drives its stand-ins elsewhere.
// Pure types, no engine headers. World space, Unreal units (uu, cm), degrees, right-handed Z-up as in UE.
//
// Bone list, parents and bodies follow Cyrex0/HalfSword-MP crates/hsmp-pose/src/posecodec_v2.rs
// (Copyright (c) 2026 Cyrex0 and the HalfSword-MP contributors, MIT; see THIRD_PARTY_NOTICES.md).
#pragma once
#include <array>
#include <cstdint>

namespace hsm::sync {

struct V3 { double x = 0, y = 0, z = 0; };
struct Q4 { double x = 0, y = 0, z = 0, w = 1; };   // unit quaternion (x, y, z, w), FQuat convention

// Playback, capsule history and weapon identities share the sender's clock.
inline constexpr double kPlayRestartBackMs = 2000.0;   // RESTART_BACK_MS, poseplay.rs:135
constexpr int kPoseBones = 23;
// Parents first. spine_01 has no physics body (it links pelvis and spine_02); every other bone is a body.
constexpr std::array<const char*, kPoseBones> kPoseBoneNames = {
    "pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05",
    "neck_01", "neck_02", "head",
    "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l",
    "clavicle_r", "upperarm_r", "lowerarm_r", "hand_r",
    "thigh_l", "calf_l", "foot_l",
    "thigh_r", "calf_r", "foot_r",
};
constexpr std::array<int, kPoseBones> kPoseParent = {0, 0, 1, 2, 3, 4, 5, 6, 7, 5, 9, 10, 11, 5, 13, 14, 15, 0, 17, 18, 0, 20, 21};
constexpr std::array<bool, kPoseBones> kPoseHasBody = {true, false, true, true, true, true, true, true, true, true, true, true,
                                                       true, true, true, true, true, true, true, true, true, true, true};
constexpr int kBonePelvis = 0, kBoneHead = 8, kBoneHandL = 12, kBoneHandR = 16, kBoneFootL = 19, kBoneFootR = 22;
constexpr int kBoneLowerArmL = 11, kBoneLowerArmR = 15;   // a shield in grip 6 or 7 is held by the forearm
constexpr bool IsLegBone(int b) { return b >= 17; }

// Bodies whose velocities ride on the wire. The rest are rebuilt by the receiver (pose codec v3, docs/PLAN_NETCODE_OPT.md: a rebuilt
// velocity is about as good as the sent one for the torso and limbs; the hands and the head lead a swing).
constexpr std::array<bool, kPoseBones> kPoseSendsVel = [] {
    std::array<bool, kPoseBones> a{};
    a[kBonePelvis] = a[kBoneHead] = a[kBoneHandL] = a[kBoneHandR] = true;
    return a;
}();
constexpr int kPoseSentVelBodies = 4;

struct BoneSample {
    V3 pos;          // bone origin, world
    Q4 rot;          // bone rotation, world
    V3 vel;          // linear velocity of the body at the bone origin, uu/s
    V3 angVelDeg;    // angular velocity, deg/s, world axes
};

constexpr int kPoseWeapons = 2;
struct WeaponSample {
    bool present = false;
    uint8_t hand = 0;        // 0 right, 1 left
    uint32_t classHash = 0;  // weapon class identity (FNV-1a of the class name); 0 unknown
    V3 pos;                  // actor root, world
    Q4 rot;
    V3 vel;                  // root body linear velocity at the root origin, uu/s
    V3 angVelDeg;
    V3 base, tip;            // blade base ("Root Scene") and tip ("TippyTipScene"), world
    // A flail's head: the last simulating body of its chain (the child SkeletalMeshComponent tagged "Flail"), world, the
    // bone origin's velocity. Only sent with a present weapon.
    bool hasHead = false;
    BoneSample head{};
    // The held weapon's object id (session/hsm_lease.h: the id every machine agrees on), so a stand-in takes that very
    // weapon rather than the nearest of its class (protocol rev 52, flags bits 4 and 5). 0: none known (a weapon no one
    // has dropped, or one the owner's machine does not track): the receiver then matches by class.
    uint64_t objectId = 0;
};

// How the owner's hands hold their weapon, read from the Willie's own variables (the game never gives the left hand a
// "Weapon L" for a two-handed or half-sword grip: it adds a PhysicsConstraint L Hand and sets L Hand In Offhand
// Attached; the fingers follow these values in ABP_Willie). All zero / false = nothing held in that way.
struct GripState {
    uint8_t gripR = 0, gripL = 0;   // R_GripType_Current, L_GripType_Current; 0 = no grip; 5 bits on the wire (0..31)
    bool offhand = false;           // L Hand In Offhand Attached
    bool altGrip = false;           // R Alt Grip
    bool mordhau = false;           // Mordhau Grip
    bool switched2H = false;        // 2H Switched Hands (Temp)
    bool reverseR = false;          // R Hand Reverse Grip
    // Protocol 54. The stand-in's game never sets these itself (its owner's input and tick do), and its seat and its
    // animation read them: Master Stroke Grip (grip bit 15; the game turns the weapon 90 degrees in the hand, Willie_BP
    // Event_Master_Stroke_Switch), R Two Handed Grip and L Offhand Searching Grip (pose flags bits 6 and 7; the arm
    // animation's two-handed pose and the off hand reaching for the shaft).
    bool masterStroke = false;      // Master Stroke Grip
    bool twoHanded = false;         // R Two Handed Grip
    bool offSearching = false;      // L Offhand Searching Grip
};

struct PoseFrame {
    uint32_t tsMs = 0;       // owner clock, ms, the physics state's time
    uint16_t stepUs = 0;     // the owner's physics step that produced this state, microseconds
    std::array<BoneSample, kPoseBones> bones{};
    std::array<WeaponSample, kPoseWeapons> weapons{};
    GripState grip{};        // wire codec v2; the stand-in writes it into its own Willie each frame
};

}  // namespace hsm::sync
