// Unit tests for hsm_pose_codec.h. Run via implementation/shared/run_tests.sh test_hsm_pose_codec.
#include "sync/hsm_pose_codec.h"
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::sync;

// ---- test fixtures: plausible poses built by forward kinematics from kPoseRefT, exactly like
// the real sender would produce, so the only error source under test is the codec itself. ------

static Q4 AxisAngleQuat(V3 axis, double deg) {
    double l = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    if (l < 1e-9) l = 1e-9;
    double h = deg * (3.14159265358979323846 / 180.0) * 0.5;
    double s = std::sin(h), c = std::cos(h);
    return Q4{axis.x / l * s, axis.y / l * s, axis.z / l * s, c};
}

// A realistic full-body pose: random pelvis placement/orientation, random limb joint rotations
// (<= limbDeg, applied about a random axis), bone positions derived by FK from kPoseRefT * k (so
// a correct codec needs zero overrides), random per-body velocities within the mu-law range, and
// 0..maxWeapons weapons placed near the hands.
static PoseFrame BuildFkFrame(std::mt19937& rng, double k, int numWeapons, double limbDeg = 120.0) {
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    PoseFrame f{};
    f.tsMs = uint32_t(std::uniform_int_distribution<uint32_t>(0, 0xFFFFFFFFu)(rng));
    f.stepUs = uint16_t(std::uniform_int_distribution<int>(0, 33333)(rng));

    std::array<V3, kPoseBones> pos{};
    std::array<Q4, kPoseBones> rot{};
    pos[0] = V3{u(rng) * 50000.0, u(rng) * 50000.0, u(rng) * 50000.0};
    rot[0] = AxisAngleQuat(V3{u(rng), u(rng), u(rng)}, u(rng) * 180.0);
    for (int i = 1; i < kPoseBones; ++i) {
        int par = kPoseParent[i];
        Q4 localQ = AxisAngleQuat(V3{u(rng), u(rng), u(rng) + 0.01}, u(rng) * limbDeg);
        rot[i] = QuatNormalize(QuatMul(rot[par], localQ));
        pos[i] = Vec3Add(pos[par], QuatRotateVec(rot[par], Vec3Scale(kPoseRefT[i], k)));
    }
    for (int i = 0; i < kPoseBones; ++i) {
        f.bones[i].pos = pos[i];
        f.bones[i].rot = rot[i];
        if (kPoseHasBody[i]) {
            f.bones[i].vel = V3{u(rng) * kVLinMax, u(rng) * kVLinMax, u(rng) * kVLinMax};
            f.bones[i].angVelDeg = V3{u(rng) * kVAngMax, u(rng) * kVAngMax, u(rng) * kVAngMax};
        }
    }
    const int handBone[2] = {kBoneHandR, kBoneHandL};
    for (int wi = 0; wi < numWeapons && wi < kPoseWeapons; ++wi) {
        WeaponSample ws{};
        ws.present = true;
        ws.hand = uint8_t(wi);
        ws.classHash = WeaponClassHash(wi == 0 ? "BP_Longsword_Tier3_C" : "BP_Dagger_Tier1_C");
        ws.pos = Vec3Add(f.bones[handBone[wi]].pos, V3{u(rng) * 3.0, u(rng) * 3.0, u(rng) * 3.0});
        ws.rot = AxisAngleQuat(V3{u(rng), u(rng), u(rng) + 0.01}, u(rng) * 180.0);
        ws.vel = V3{u(rng) * kVLinMax, u(rng) * kVLinMax, u(rng) * kVLinMax};
        ws.angVelDeg = V3{u(rng) * kVAngMax, u(rng) * kVAngMax, u(rng) * kVAngMax};
        // World space, as the rig reads them (K2_GetComponentLocation): the weapon's own +Z axis, root to tip.
        ws.base = Vec3Add(ws.pos, QuatRotateVec(ws.rot, V3{0.0, 0.0, 18.0}));
        ws.tip = Vec3Add(ws.pos, QuatRotateVec(ws.rot, V3{0.0, 0.0, 105.5}));
        f.weapons[wi] = ws;
    }
    return f;
}

// A flail head on weapon slot wi: somewhere within a chain's reach of the root (up to ~1.5 m, any direction), any
// rotation, velocities across the mu-law range.
static void AddHead(std::mt19937& rng, PoseFrame& f, int wi) {
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    WeaponSample& w = f.weapons[wi];
    w.hasHead = true;
    w.head.pos = Vec3Add(w.pos, V3{u(rng) * 150.0, u(rng) * 150.0, u(rng) * 150.0});
    w.head.rot = AxisAngleQuat(V3{u(rng), u(rng), u(rng) + 0.01}, u(rng) * 180.0);
    w.head.vel = V3{u(rng) * kVLinMax, u(rng) * kVLinMax, u(rng) * kVLinMax};
    w.head.angVelDeg = V3{u(rng) * kVAngMax, u(rng) * kVAngMax, u(rng) * kVAngMax};
}

static bool FiniteV3(const V3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
static bool FiniteQ4(const Q4& q) { return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w); }
static bool AllFinite(const PoseFrame& f) {
    for (int i = 0; i < kPoseBones; ++i) {
        if (!FiniteV3(f.bones[i].pos) || !FiniteQ4(f.bones[i].rot) || !FiniteV3(f.bones[i].vel) || !FiniteV3(f.bones[i].angVelDeg)) return false;
    }
    for (int i = 0; i < kPoseWeapons; ++i) {
        const WeaponSample& w = f.weapons[i];
        if (!FiniteV3(w.pos) || !FiniteQ4(w.rot) || !FiniteV3(w.vel) || !FiniteV3(w.angVelDeg) || !FiniteV3(w.base) || !FiniteV3(w.tip)) return false;
        if (!FiniteV3(w.head.pos) || !FiniteQ4(w.head.rot) || !FiniteV3(w.head.vel) || !FiniteV3(w.head.angVelDeg)) return false;
    }
    return true;
}

// Bound justification (see top-of-file comment in hsm_pose_codec.h for the closed-loop argument):
// position and rotation error at a bone depend only on that bone's own quantisation, not on how
// deep it is in the chain, because both the local rotation and the FK-vs-override decision are
// measured against the PARENT'S RECONSTRUCTED pose (the exact value the decoder will also
// compute), not the true parent pose. HSMP's own f32 round-trip test (posecodec_v2.rs,
// roundtrip_is_exact_within_spec) asserts position error < 0.3 uu and rotation error < 0.1 deg
// for the same 13-bit smallest-three / 0.1 uu override threshold; we use the same 0.3 uu position
// bound (documented by HSMP) and a rotation bound of 0.15 deg -- looser than HSMP's observed 0.1
// deg to leave headroom for running 2000 seeds (40x HSMP's 50) and double- vs f32-precision
// differences in the reference math, but tighter than the 0.25 deg ceiling the port allows for.
static constexpr double kMaxPosErrUu = 0.3;
static constexpr double kMaxRotErrDeg = 0.15;
// Mu-law relative error bound (HSMP's own test, same MU/VLIN_MAX/VANG_MAX constants): a relative
// error with a small additive floor near zero, since mu-law's finest step is always > 0.
static bool VelOk(double decoded, double truth, double floorAbs) { return std::fabs(decoded - truth) <= 0.03 * std::fabs(truth) + floorAbs; }

static void TestPropertyRoundTrip() {
    std::mt19937 rng(0xC0FFEEu);
    std::uniform_real_distribution<double> ku(0.85, 1.2);
    std::uniform_int_distribution<int> wn(0, 2);
    const int N = 2000;
    double maxPos = 0, maxRot = 0, maxLin = 0, maxAng = 0, maxWeaponPos = 0, maxBlade = 0, maxHeadPos = 0, maxHeadRot = 0;
    std::array<double, kPoseBones> maxPosByBone{}, maxRotByBone{};
    size_t maxSize = 0;

    for (int iter = 0; iter < N; ++iter) {
        double k = ku(rng);
        int nw = wn(rng);
        PoseFrame f = BuildFkFrame(rng, k, nw);
        for (int wi = 0; wi < nw; ++wi) if (rng() & 1) AddHead(rng, f, wi);
        std::vector<uint8_t> buf = EncodePose(f);
        maxSize = std::max(maxSize, buf.size());
        CHECK(buf.size() <= kPoseFrameMaxBytes);

        PoseFrame d{};
        CHECK(DecodePose(buf.data(), buf.size(), d));
        CHECK(AllFinite(d));
        CHECK(d.tsMs == f.tsMs);
        CHECK(d.stepUs == f.stepUs);

        for (int i = 0; i < kPoseBones; ++i) {
            double pe = Vec3Dist(d.bones[i].pos, f.bones[i].pos);
            double re = QuatAngleDeg(d.bones[i].rot, f.bones[i].rot);
            maxPos = std::max(maxPos, pe);
            maxRot = std::max(maxRot, re);
            maxPosByBone[i] = std::max(maxPosByBone[i], pe);
            maxRotByBone[i] = std::max(maxRotByBone[i], re);
            CHECK(pe <= kMaxPosErrUu);
            CHECK(re <= kMaxRotErrDeg);
            if (kPoseHasBody[i] && !kPoseSendsVel[i]) {
                // v3: not on the wire; decoded as zero, rebuilt by the receiver's PosePlayer.
                CHECK(Vec3Dist(d.bones[i].vel, V3{}) == 0.0 && Vec3Dist(d.bones[i].angVelDeg, V3{}) == 0.0);
            } else if (kPoseHasBody[i]) {
                double lx = std::fabs(d.bones[i].vel.x - f.bones[i].vel.x), ly = std::fabs(d.bones[i].vel.y - f.bones[i].vel.y), lz = std::fabs(d.bones[i].vel.z - f.bones[i].vel.z);
                CHECK(VelOk(d.bones[i].vel.x, f.bones[i].vel.x, 2.0));
                CHECK(VelOk(d.bones[i].vel.y, f.bones[i].vel.y, 2.0));
                CHECK(VelOk(d.bones[i].vel.z, f.bones[i].vel.z, 2.0));
                CHECK(VelOk(d.bones[i].angVelDeg.x, f.bones[i].angVelDeg.x, 1.0));
                CHECK(VelOk(d.bones[i].angVelDeg.y, f.bones[i].angVelDeg.y, 1.0));
                CHECK(VelOk(d.bones[i].angVelDeg.z, f.bones[i].angVelDeg.z, 1.0));
                maxLin = std::max({maxLin, lx, ly, lz});
                double ax = std::fabs(d.bones[i].angVelDeg.x - f.bones[i].angVelDeg.x), ay = std::fabs(d.bones[i].angVelDeg.y - f.bones[i].angVelDeg.y), az = std::fabs(d.bones[i].angVelDeg.z - f.bones[i].angVelDeg.z);
                maxAng = std::max({maxAng, ax, ay, az});
            }
        }
        for (int wi = 0; wi < kPoseWeapons; ++wi) {
            if (!f.weapons[wi].present) { CHECK(!d.weapons[wi].present); continue; }
            CHECK(d.weapons[wi].present);
            CHECK(d.weapons[wi].hand == f.weapons[wi].hand);
            CHECK(d.weapons[wi].classHash == f.weapons[wi].classHash);
            double wpe = Vec3Dist(d.weapons[wi].pos, f.weapons[wi].pos);
            double wre = QuatAngleDeg(d.weapons[wi].rot, f.weapons[wi].rot);
            maxWeaponPos = std::max(maxWeaponPos, wpe);
            CHECK(wpe <= kMaxPosErrUu);
            CHECK(wre <= kMaxRotErrDeg);
            CHECK(VelOk(d.weapons[wi].vel.x, f.weapons[wi].vel.x, 2.0) && VelOk(d.weapons[wi].vel.y, f.weapons[wi].vel.y, 2.0) && VelOk(d.weapons[wi].vel.z, f.weapons[wi].vel.z, 2.0));
            CHECK(VelOk(d.weapons[wi].angVelDeg.x, f.weapons[wi].angVelDeg.x, 1.0) && VelOk(d.weapons[wi].angVelDeg.y, f.weapons[wi].angVelDeg.y, 1.0) && VelOk(d.weapons[wi].angVelDeg.z, f.weapons[wi].angVelDeg.z, 1.0));
            // Blade endpoints are world space in the frame (rev 57: weapon space on the wire).
            double te = Vec3Dist(f.weapons[wi].tip, d.weapons[wi].tip);
            maxBlade = std::max(maxBlade, te);
            CHECK(te <= kMaxPosErrUu);
            CHECK(Vec3Dist(f.weapons[wi].base, d.weapons[wi].base) <= kMaxPosErrUu);
            CHECK(d.weapons[wi].hasHead == f.weapons[wi].hasHead);
            if (!f.weapons[wi].hasHead) continue;
            const BoneSample& fh = f.weapons[wi].head;
            const BoneSample& dh = d.weapons[wi].head;
            const double hpe = Vec3Dist(dh.pos, fh.pos), hre = QuatAngleDeg(dh.rot, fh.rot);
            maxHeadPos = std::max(maxHeadPos, hpe);
            maxHeadRot = std::max(maxHeadRot, hre);
            CHECK(hpe <= kMaxPosErrUu);
            CHECK(hre <= kMaxRotErrDeg);
            CHECK(VelOk(dh.vel.x, fh.vel.x, 2.0) && VelOk(dh.vel.y, fh.vel.y, 2.0) && VelOk(dh.vel.z, fh.vel.z, 2.0));
            CHECK(VelOk(dh.angVelDeg.x, fh.angVelDeg.x, 1.0) && VelOk(dh.angVelDeg.y, fh.angVelDeg.y, 1.0) && VelOk(dh.angVelDeg.z, fh.angVelDeg.z, 1.0));
        }
    }

    std::printf("property test (%d frames): max pos err %.4f uu, max rot err %.4f deg, max lin vel err %.4f uu/s, "
                "max ang vel err %.4f deg/s, max weapon pos err %.4f uu, max blade-tip world err %.4f uu, max size %zu B\n",
                N, maxPos, maxRot, maxLin, maxAng, maxWeaponPos, maxBlade, maxSize);
    std::printf("flail heads: max pos err %.4f uu, max rot err %.4f deg\n", maxHeadPos, maxHeadRot);

    // Error does not accumulate down a chain: clavicle_r (depth 6 from pelvis) vs. hand_r (3
    // joints further out, depth 9) should show the same order of magnitude of error, not ~4x.
    constexpr int kBoneClavicleR = 13;  // kPoseBoneNames[13] == "clavicle_r"; hand_r (16) is 3 joints further out
    std::printf("chain depth check: clavicle_r max pos/rot err %.4f uu / %.4f deg, hand_r (3 joints deeper) %.4f uu / %.4f deg\n",
                maxPosByBone[kBoneClavicleR], maxRotByBone[kBoneClavicleR], maxPosByBone[kBoneHandR], maxRotByBone[kBoneHandR]);
    CHECK(maxPosByBone[kBoneHandR] <= maxPosByBone[kBoneClavicleR] * 3.0 + 0.05);
    CHECK(maxRotByBone[kBoneHandR] <= maxRotByBone[kBoneClavicleR] * 3.0 + 0.05);
    CHECK(maxPosByBone[kBoneFootR] <= maxPosByBone[20 /* thigh_r */] * 3.0 + 0.05);
}

static void TestDislocatedBoneOverridesExactly() {
    std::mt19937 rng(42);
    PoseFrame f = BuildFkFrame(rng, 1.0, 0);
    // Pull the left hand 5 uu out of its socket; everything above it in the chain is unaffected FK.
    V3 dir = Vec3Scale(V3{0.6, 0.6, 0.5296}, 5.0 / Vec3Dist(V3{0.6, 0.6, 0.5296}, V3{}));
    PoseFrame g = f;
    g.bones[kBoneHandL].pos = Vec3Add(f.bones[kBoneHandL].pos, dir);

    std::vector<uint8_t> buf = EncodePose(g);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    double handErr = Vec3Dist(d.bones[kBoneHandL].pos, g.bones[kBoneHandL].pos);
    std::printf("dislocated-joint override: hand_l round-trip error %.5f uu (override quant step 1/64 uu)\n", handErr);
    CHECK(handErr <= 0.05);                                             // 16-bit / (1/64 uu) quantisation only
    CHECK(Vec3Dist(d.bones[11 /* lowerarm_l */].pos, g.bones[11].pos) <= kMaxPosErrUu);  // parent still plain FK
}

static void TestEncodedSize() {
    std::mt19937 rng(9);
    std::vector<uint8_t> b0 = EncodePose(BuildFkFrame(rng, 1.0, 0));
    std::vector<uint8_t> b1 = EncodePose(BuildFkFrame(rng, 1.0, 1));
    std::vector<uint8_t> b2 = EncodePose(BuildFkFrame(rng, 1.0, 2));
    std::printf("encoded size: 0 weapons %zu B, 1 weapon %zu B, 2 weapons %zu B (kPoseFrameMaxBytes = %zu B)\n",
                b0.size(), b1.size(), b2.size(), kPoseFrameMaxBytes);
    CHECK(b2.size() <= 400);
    CHECK(b0.size() <= kPoseFrameMaxBytes);
    CHECK(b1.size() <= kPoseFrameMaxBytes);
    CHECK(b2.size() <= kPoseFrameMaxBytes);
}

static void TestNegatedQuatEncodesIdentically() {
    PoseFrame f{};
    f.bones[0].pos = V3{12.0, -34.0, 56.0};
    f.bones[0].rot = QuatNormalize(Q4{0.1, 0.2, 0.3, 0.9});
    PoseFrame g = f;
    g.bones[0].rot = Q4{-f.bones[0].rot.x, -f.bones[0].rot.y, -f.bones[0].rot.z, -f.bones[0].rot.w};
    CHECK(EncodePose(f) == EncodePose(g));

    // Same property for a child bone's rotation.
    PoseFrame h = f;
    h.bones[2].rot = QuatNormalize(Q4{0.2, -0.1, 0.4, 0.88});
    PoseFrame h2 = h;
    h2.bones[2].rot = Q4{-h.bones[2].rot.x, -h.bones[2].rot.y, -h.bones[2].rot.z, -h.bones[2].rot.w};
    CHECK(EncodePose(h) == EncodePose(h2));
}

static void TestIdentityAnd180DegreeRotations() {
    PoseFrame f{};
    f.bones[0].rot = Q4{0, 0, 0, 1};
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(QuatAngleDeg(d.bones[0].rot, f.bones[0].rot) <= kMaxRotErrDeg);

    PoseFrame f180{};
    f180.bones[0].rot = AxisAngleQuat(V3{0, 0, 1}, 180.0);  // w == 0 exactly: smallest-three boundary
    std::vector<uint8_t> buf2 = EncodePose(f180);
    PoseFrame d2{};
    CHECK(DecodePose(buf2.data(), buf2.size(), d2));
    CHECK(QuatAngleDeg(d2.bones[0].rot, f180.bones[0].rot) <= kMaxRotErrDeg);

    // A child bone at exactly 180 degrees from its parent.
    PoseFrame f3{};
    f3.bones[2].rot = AxisAngleQuat(V3{1, 0, 0}, 180.0);
    std::vector<uint8_t> buf3 = EncodePose(f3);
    PoseFrame d3{};
    CHECK(DecodePose(buf3.data(), buf3.size(), d3));
    CHECK(QuatAngleDeg(d3.bones[2].rot, f3.bones[2].rot) <= kMaxRotErrDeg);
}

static void TestUnknownVersionRejected() {
    std::mt19937 rng(3);
    std::vector<uint8_t> buf = EncodePose(BuildFkFrame(rng, 1.0, 1));
    buf[0] = kPoseCodecVersion + 1;
    PoseFrame d{};
    CHECK(!DecodePose(buf.data(), buf.size(), d));
    buf[0] = 0;
    CHECK(!DecodePose(buf.data(), buf.size(), d));
}

static void TestNaNHeaderRejected() {
    std::mt19937 rng(4);
    std::vector<uint8_t> buf = EncodePose(BuildFkFrame(rng, 1.0, 0));
    float nanv = std::numeric_limits<float>::quiet_NaN();
    uint8_t nanBytes[4];
    std::memcpy(nanBytes, &nanv, 4);
    std::vector<uint8_t> bad = buf;
    for (int i = 0; i < 4; ++i) bad[10 + i] = nanBytes[i];  // pelvis.x, right after the 10-byte header prefix (v2: version, tsMs, stepUs, flags, grip)
    PoseFrame d{};
    CHECK(!DecodePose(bad.data(), bad.size(), d));

    std::vector<uint8_t> inf = buf;
    float infv = std::numeric_limits<float>::infinity();
    uint8_t infBytes[4];
    std::memcpy(infBytes, &infv, 4);
    for (int i = 0; i < 4; ++i) inf[14 + i] = infBytes[i];  // pelvis.y
    CHECK(!DecodePose(inf.data(), inf.size(), d));
}

static void TestTruncationAlwaysRejected() {
    std::mt19937 rng(5);
    std::vector<uint8_t> buf = EncodePose(BuildFkFrame(rng, 1.0, 2));
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));  // sanity: the full buffer still decodes
    for (size_t cut = 0; cut < buf.size(); ++cut) CHECK(!DecodePose(buf.data(), cut, d));
    PoseFrame h = BuildFkFrame(rng, 1.0, 2);
    AddHead(rng, h, 0);
    AddHead(rng, h, 1);
    buf = EncodePose(h);
    CHECK(DecodePose(buf.data(), buf.size(), d));
    for (size_t cut = 0; cut < buf.size(); ++cut) CHECK(!DecodePose(buf.data(), cut, d));   // a cut inside a head block too
    CHECK(!DecodePose(nullptr, 0, d));
    CHECK(!DecodePose(buf.data(), 0, d));
}

static void TestHostileRandomBuffersNeverCrashAndStayFinite() {
    std::mt19937 rng(0x5EED5EEDu);
    std::uniform_int_distribution<int> sizeDist(0, 600);
    std::uniform_int_distribution<int> byteDist(0, 255);
    const int N = 20000;
    int ok = 0;
    std::vector<uint8_t> buf;
    for (int iter = 0; iter < N; ++iter) {
        buf.resize(size_t(sizeDist(rng)));
        for (auto& b : buf) b = uint8_t(byteDist(rng));
        PoseFrame d{};
        bool decoded = DecodePose(buf.empty() ? nullptr : buf.data(), buf.size(), d);
        if (decoded) { ++ok; CHECK(AllFinite(d)); }
    }
    std::printf("hostile fuzz: %d/%d random buffers decoded successfully (rest rejected cleanly)\n", ok, N);
}

static void TestWeaponClassHash() {
    CHECK(WeaponClassHash("") == 2166136261u);
    CHECK(WeaponClassHash(nullptr) == 2166136261u);
    CHECK(WeaponClassHash("BP_Longsword_Tier3_C") != WeaponClassHash("BP_Dagger_Tier1_C"));
    CHECK(WeaponClassHash("a") == WeaponClassHash("a"));
    // A class name's display casing is whichever casing its FName registered first in that process, so two machines can
    // spell the same class differently: the hash ignores ASCII case, and nothing else.
    CHECK(WeaponClassHash("ModularWeaponBP_C") == WeaponClassHash("modularweaponbp_c"));
    CHECK(WeaponClassHash("BP_Longsword_Tier3_C") == WeaponClassHash("BP_LONGSWORD_TIER3_C"));
    CHECK(WeaponClassHash("ModularWeaponBP_C") != WeaponClassHash("ModularWeaponBP_D"));
    CHECK(WeaponClassHash("[") != WeaponClassHash("{"));        // only letters fold
    CHECK(WeaponClassHash("\xC4") != WeaponClassHash("\xE4"));  // and only ASCII ones
}

// ---- codec v2: the grip state (hands' grip types and the five grip flags) in the header ----------------------------
// Wire layout of the 2 bytes after the flags byte (header offsets 8 and 9, little-endian u16): bits 0-4 gripR, 5-9 gripL,
// 10 offhand, 11 altGrip, 12 mordhau, 13 switched2H, 14 reverseR, 15 masterStroke (protocol 54). twoHanded and offSearching
// are flags byte (header offset 7) bits 6 and 7.
static constexpr size_t kGripOff = 8;
static constexpr size_t kFlagsOff = 7;   // version(1) + tsMs(4) + stepUs(2)
static constexpr size_t kV1HeaderBytes = 1 + 4 + 2 + 1 + 4 * 3 + 2;   // the documented v1 header: 22 bytes

static uint16_t GripWord(const std::vector<uint8_t>& buf) { return uint16_t(buf[kGripOff] | (buf[kGripOff + 1] << 8)); }

static bool SameGrip(const GripState& a, const GripState& b) {
    return a.gripR == b.gripR && a.gripL == b.gripL && a.offhand == b.offhand && a.altGrip == b.altGrip &&
           a.mordhau == b.mordhau && a.switched2H == b.switched2H && a.reverseR == b.reverseR &&
           a.masterStroke == b.masterStroke && a.twoHanded == b.twoHanded && a.offSearching == b.offSearching;
}

static GripState MakeGrip(unsigned r, unsigned l, bool off, bool alt, bool mord, bool sw, bool rev) {
    GripState g;
    g.gripR = uint8_t(r); g.gripL = uint8_t(l);
    g.offhand = off; g.altGrip = alt; g.mordhau = mord; g.switched2H = sw; g.reverseR = rev;
    return g;
}

static GripState WithAnim(GripState g, bool master, bool two, bool search) {
    g.masterStroke = master; g.twoHanded = two; g.offSearching = search;
    return g;
}

static bool GripRoundTrips(const GripState& g) {
    std::mt19937 rng(77);
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    f.grip = g;
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame d{};
    return DecodePose(buf.data(), buf.size(), d) && SameGrip(d.grip, g);
}

static void TestGripRoundTripExtremes() {
    CHECK(kPoseCodecVersion == 4);
    // Both grip types at both ends of the 5-bit range, independently and together, plus the bit-4 / bit-0 neighbours.
    const unsigned vals[] = {0, 1, 15, 16, 30, 31};
    for (unsigned r : vals) for (unsigned l : vals) CHECK(GripRoundTrips(MakeGrip(r, l, false, false, false, false, false)));
    CHECK(GripRoundTrips(MakeGrip(31, 0, false, false, false, false, false)));   // R alone: swapped R/L shows here
    CHECK(GripRoundTrips(MakeGrip(0, 31, false, false, false, false, false)));
    // Each flag alone, then all five, then none: a dropped, merged or shifted flag shows here.
    CHECK(GripRoundTrips(MakeGrip(0, 0, true,  false, false, false, false)));
    CHECK(GripRoundTrips(MakeGrip(0, 0, false, true,  false, false, false)));
    CHECK(GripRoundTrips(MakeGrip(0, 0, false, false, true,  false, false)));
    CHECK(GripRoundTrips(MakeGrip(0, 0, false, false, false, true,  false)));
    CHECK(GripRoundTrips(MakeGrip(0, 0, false, false, false, false, true)));
    CHECK(GripRoundTrips(MakeGrip(31, 31, true, true, true, true, true)));
    CHECK(GripRoundTrips(MakeGrip(0, 0, false, false, false, false, false)));
    // Flags with grips in between do not bleed into each other.
    CHECK(GripRoundTrips(MakeGrip(31, 0, true, false, true, false, true)));
    CHECK(GripRoundTrips(MakeGrip(0, 31, false, true, false, true, false)));
    // The three protocol-54 flags, each alone, together, and beside the others.
    CHECK(GripRoundTrips(WithAnim(MakeGrip(0, 0, false, false, false, false, false), true, false, false)));
    CHECK(GripRoundTrips(WithAnim(MakeGrip(0, 0, false, false, false, false, false), false, true, false)));
    CHECK(GripRoundTrips(WithAnim(MakeGrip(0, 0, false, false, false, false, false), false, false, true)));
    CHECK(GripRoundTrips(WithAnim(MakeGrip(31, 31, true, true, true, true, true), true, true, true)));
    CHECK(GripRoundTrips(WithAnim(MakeGrip(11, 0, false, true, false, false, true), true, false, true)));
    // Every grip value 0..31 on each hand, across 2000 random frames' worth of bone data: the header is independent of the body.
    std::mt19937 rng(0x6121Bu);
    for (int i = 0; i < 2000; ++i) {
        PoseFrame f = BuildFkFrame(rng, 1.0, int(rng() % 3));
        f.grip = WithAnim(MakeGrip(rng() % 32, rng() % 32, rng() & 1, rng() & 1, rng() & 1, rng() & 1, rng() & 1), rng() & 1,
                          rng() & 1, rng() & 1);
        std::vector<uint8_t> buf = EncodePose(f);
        PoseFrame d{};
        CHECK(DecodePose(buf.data(), buf.size(), d));
        CHECK(SameGrip(d.grip, f.grip));
    }
}

static void TestGripWireLayout() {
    std::mt19937 rng(11);
    PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    PoseFrame none = f;                                         // grip all zero
    PoseFrame full = f;
    full.grip = MakeGrip(21, 10, true, false, true, false, true);   // gripR 10101, gripL 01010
    std::vector<uint8_t> bn = EncodePose(none), bf = EncodePose(full);
    CHECK(bn.size() == bf.size());
    CHECK(GripWord(bn) == 0);
    const uint16_t want = uint16_t(21 | (10 << 5) | (1 << 10) | (1 << 12) | (1 << 14));
    CHECK(GripWord(bf) == want);
    CHECK((GripWord(bf) & 0x8000) == 0);                        // master stroke off: bit 15 is 0
    // Nothing but those two bytes differs: the grip lives in the byte-aligned header, the body is untouched.
    std::vector<uint8_t> a = bn, b = bf;
    a.erase(a.begin() + kGripOff, a.begin() + kGripOff + 2);
    b.erase(b.begin() + kGripOff, b.begin() + kGripOff + 2);
    CHECK(a == b);
    // Each field has its own bit(s).
    PoseFrame g = f;
    g.grip.gripR = 31;      CHECK(GripWord(EncodePose(g)) == 0x001F);
    g.grip = GripState{}; g.grip.gripL = 31;      CHECK(GripWord(EncodePose(g)) == 0x03E0);
    g.grip = GripState{}; g.grip.offhand = true;  CHECK(GripWord(EncodePose(g)) == 0x0400);
    g.grip = GripState{}; g.grip.altGrip = true;  CHECK(GripWord(EncodePose(g)) == 0x0800);
    g.grip = GripState{}; g.grip.mordhau = true;  CHECK(GripWord(EncodePose(g)) == 0x1000);
    g.grip = GripState{}; g.grip.switched2H = true; CHECK(GripWord(EncodePose(g)) == 0x2000);
    g.grip = GripState{}; g.grip.reverseR = true; CHECK(GripWord(EncodePose(g)) == 0x4000);
    g.grip = GripState{}; g.grip.masterStroke = true; CHECK(GripWord(EncodePose(g)) == 0x8000);
    // twoHanded and offSearching live in the flags byte, not the grip word; the weapon bits beside them are unchanged.
    const uint8_t baseFlags = EncodePose(f)[kFlagsOff];
    CHECK((baseFlags & 0xC0) == 0);
    g.grip = GripState{}; g.grip.twoHanded = true;
    { const std::vector<uint8_t> e = EncodePose(g); CHECK(GripWord(e) == 0 && e[kFlagsOff] == uint8_t(baseFlags | 0x40)); }
    g.grip = GripState{}; g.grip.offSearching = true;
    { const std::vector<uint8_t> e = EncodePose(g); CHECK(GripWord(e) == 0 && e[kFlagsOff] == uint8_t(baseFlags | 0x80)); }
    g.grip = GripState{}; g.grip.twoHanded = true; g.grip.offSearching = true;
    { const std::vector<uint8_t> e = EncodePose(g); CHECK(e.size() == EncodePose(f).size() && e[kFlagsOff] == uint8_t(baseFlags | 0xC0)); }
}

static void TestGripSaturatesNotWraps() {
    // A byte the game should never hold (garbage read) must not wrap into a plausible grip type: 200 -> 31, 32 -> 31.
    std::mt19937 rng(12);
    PoseFrame f = BuildFkFrame(rng, 1.0, 0);
    f.grip.gripR = 200; f.grip.gripL = 32;
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(d.grip.gripR == 31 && d.grip.gripL == 31);
    CHECK((GripWord(buf) & 0x7FFF) == 0x03FF);
}

// Protocol 54: bit 15 (spare before) is the master stroke grip and reads into that flag only; the flags byte's bits 6 and 7
// read into twoHanded and offSearching only.
static void TestGripMasterAndAnimBits() {
    std::mt19937 rng(13);
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    f.grip = MakeGrip(5, 9, false, true, false, false, false);
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame ref{};
    CHECK(DecodePose(buf.data(), buf.size(), ref));
    buf[kGripOff + 1] |= 0x80;                                  // bit 15 set by a sender
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(SameGrip(d.grip, WithAnim(f.grip, true, false, false)));      // the master stroke flag, nothing else
    for (int i = 0; i < kPoseBones; ++i) CHECK(Vec3Dist(d.bones[i].pos, ref.bones[i].pos) == 0.0);
    // And with every grip bit zero except bit 15: master stroke alone.
    f.grip = GripState{};
    buf = EncodePose(f);
    buf[kGripOff + 1] |= 0x80;
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(SameGrip(d.grip, WithAnim(GripState{}, true, false, false)));
    // Flags bits 6 and 7 by hand: each reads into its own flag, the weapons and the body are unchanged.
    buf = EncodePose(f);
    PoseFrame plain{};
    CHECK(DecodePose(buf.data(), buf.size(), plain));
    std::vector<uint8_t> b6 = buf, b7 = buf;
    b6[kFlagsOff] |= 0x40;
    b7[kFlagsOff] |= 0x80;
    PoseFrame d6{}, d7{};
    CHECK(DecodePose(b6.data(), b6.size(), d6) && DecodePose(b7.data(), b7.size(), d7));
    CHECK(SameGrip(d6.grip, WithAnim(GripState{}, false, true, false)));
    CHECK(SameGrip(d7.grip, WithAnim(GripState{}, false, false, true)));
    for (int w = 0; w < kPoseWeapons; ++w)
        CHECK(d6.weapons[w].present == plain.weapons[w].present && d7.weapons[w].present == plain.weapons[w].present);
    for (int i = 0; i < kPoseBones; ++i)
        CHECK(Vec3Dist(d6.bones[i].pos, plain.bones[i].pos) == 0.0 && Vec3Dist(d7.bones[i].pos, plain.bones[i].pos) == 0.0);
}

// P0-6 (rev 57): the blade base / tip are world coordinates in the frame. They used to be sent as world coordinates in a
// +-2048 uu field, so a fighter more than 20 m from the origin had them clamped; now they go out in the weapon's space.
static void TestBladeFarFromOrigin() {
    std::mt19937 rng(0xB1ADE);
    const V3 offsets[] = {{0, 0, 0}, {3000, 0, 0}, {-3000, 2500, 40}, {10000, -10000, 500}, {-50000, 30000, -200}, {0, 0, 9000}};
    for (const V3& off : offsets) {
        for (int iter = 0; iter < 200; ++iter) {
            PoseFrame f = BuildFkFrame(rng, 1.0, 2);
            for (BoneSample& b : f.bones) b.pos = Vec3Add(b.pos, off);
            for (WeaponSample& w : f.weapons) { w.pos = Vec3Add(w.pos, off); w.base = Vec3Add(w.base, off); w.tip = Vec3Add(w.tip, off); }
            std::vector<uint8_t> buf = EncodePose(f);
            PoseFrame d{};
            CHECK(DecodePose(buf.data(), buf.size(), d));
            for (int wi = 0; wi < 2; ++wi) {
                CHECK(Vec3Dist(f.weapons[wi].base, d.weapons[wi].base) <= kMaxPosErrUu);
                CHECK(Vec3Dist(f.weapons[wi].tip, d.weapons[wi].tip) <= kMaxPosErrUu);
                CHECK(Vec3Dist(f.weapons[wi].pos, d.weapons[wi].pos) <= kMaxPosErrUu);
            }
        }
    }
    // A long shaft (a 3 m spear) keeps its direction and length 100 m out, and a weapon whose blade reach exceeds the
    // field clamps in its own space only (not by where it stands).
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    const V3 off{10000, 0, 0};
    for (BoneSample& b : f.bones) b.pos = Vec3Add(b.pos, off);
    WeaponSample& w = f.weapons[0];
    w.pos = Vec3Add(w.pos, off);
    w.base = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, -40}));
    w.tip = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 300}));
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(std::fabs(Vec3Dist(d.weapons[0].base, d.weapons[0].tip) - 340.0) < 0.3);
    CHECK(Vec3Dist(d.weapons[0].tip, w.tip) < 0.3);
    // A blade past the field (5000 uu) clamps to the field edge in weapon space.
    w.tip = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 5000}));
    buf = EncodePose(f);
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(std::fabs(Vec3Dist(d.weapons[0].pos, d.weapons[0].tip) - 2048.0) < 1.0);
}

// ---- weapon identity on change + keyframe (protocol rev 57) ---------------------------------------------------------------
// Offsets of one weapon's identity: class hash 4 + object id 8 + base/tip 12 bytes.
static PoseFrame IdentFrame(std::mt19937& rng, uint32_t ts, int weapons) {
    PoseFrame f = BuildFkFrame(rng, 1.0, weapons);
    f.tsMs = ts;
    for (int wi = 0; wi < weapons; ++wi) f.weapons[wi].objectId = 0x4000000100000000ull + uint64_t(wi) + 5;
    return f;
}
static bool SameIdentity(const WeaponSample& a, const WeaponSample& b) {
    return a.present == b.present && a.classHash == b.classHash && a.objectId == b.objectId &&
           Vec3Dist(a.base, b.base) <= 0.3 && Vec3Dist(a.tip, b.tip) <= 0.3;
}
// The same weapons, moving: a new pose each frame, identity (class, id, weapon-space blade) unchanged.
static PoseFrame Moved(const PoseFrame& proto, std::mt19937& rng, uint32_t ts) {
    PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    f.tsMs = ts;
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        f.weapons[wi].classHash = proto.weapons[wi].classHash;
        f.weapons[wi].objectId = proto.weapons[wi].objectId;
        f.weapons[wi].present = proto.weapons[wi].present;
        f.weapons[wi].base = Vec3Add(f.weapons[wi].pos, QuatRotateVec(f.weapons[wi].rot, V3{0, 0, 18}));
        f.weapons[wi].tip = Vec3Add(f.weapons[wi].pos, QuatRotateVec(f.weapons[wi].rot, V3{0, 0, 105.5}));
    }
    return f;
}

static void TestIdentityOnChangeAndKeyframe() {
    std::mt19937 rng(0x1D);
    const PoseFrame proto = IdentFrame(rng, 0, 2);
    PoseIdentitySender snd;
    PoseIdentityCache cache;
    std::vector<uint8_t> buf;
    const size_t full = EncodePose(proto).size();
    size_t identFrames = 0, shortest = full;
    for (uint32_t i = 0; i < 400; ++i) {
        const PoseFrame f = Moved(proto, rng, 1000 + i * 17);
        EncodePoseInto(f, buf, &snd);
        PoseFrame d{};
        CHECK(DecodePose(buf.data(), buf.size(), d, &cache));
        for (int wi = 0; wi < kPoseWeapons; ++wi) {
            CHECK(SameIdentity(f.weapons[wi], d.weapons[wi]));   // every decoded frame carries the identity
            CHECK(Vec3Dist(d.weapons[wi].tip, f.weapons[wi].tip) <= 0.3);
        }
        const bool ident = buf.size() > full - 8;   // carried both weapons' identity (full is the always-send size)
        if (ident) ++identFrames; else shortest = std::min(shortest, buf.size());
        if (i < 1 + kPoseIdentityRepeat) CHECK(ident);   // the first frame and its repeats
        if (i >= 1 + kPoseIdentityRepeat && i < 1 + kPoseIdentityRepeat + kPoseIdentityKeyEvery - 1) CHECK(!ident);
        if (i == 1 + kPoseIdentityRepeat + kPoseIdentityKeyEvery - 1) CHECK(ident);   // the keyframe
    }
    CHECK(identFrames >= 400 / kPoseIdentityKeyEvery && identFrames <= 400 / kPoseIdentityKeyEvery + kPoseIdentityRepeat + 2);
    // Two weapons: class hash 4 + object id 8 + base/tip 12 each, less the identity bit's two bits.
    CHECK(shortest + 2 * 24 - 1 <= full + 1 && shortest + 2 * 24 + 1 >= full - 1);
    std::printf("identity: full frame %zu B, without identity %zu B (2 weapons)\n", full, shortest);
}

static void TestIdentityChangeHealsAndRepeats() {
    std::mt19937 rng(0x1E);
    PoseFrame proto = IdentFrame(rng, 0, 2);
    PoseIdentitySender snd;
    PoseIdentityCache rx;
    std::vector<uint8_t> buf;
    PoseFrame d{};
    auto send = [&](const PoseFrame& f, PoseIdentityCache* cache) {
        EncodePoseInto(f, buf, &snd);
        CHECK(DecodePose(buf.data(), buf.size(), d, cache));
    };
    for (uint32_t i = 0; i < 40; ++i) send(Moved(proto, rng, 100 + i), &rx);   // settled: no identity in the frames
    // A new weapon in the right hand: the change goes in this frame and the next kPoseIdentityRepeat ones.
    proto.weapons[0].classHash = WeaponClassHash("BP_Spear_Tier2_C");
    proto.weapons[0].objectId = 0x4000000200000000ull + 9;
    PoseFrame lost = Moved(proto, rng, 200);
    EncodePoseInto(lost, buf, &snd);   // this frame never arrives
    for (unsigned k = 0; k < kPoseIdentityRepeat; ++k) {
        const PoseFrame f = Moved(proto, rng, 201 + k);
        send(f, &rx);
        CHECK(SameIdentity(f.weapons[0], d.weapons[0]) && d.weapons[0].classHash == WeaponClassHash("BP_Spear_Tier2_C"));
    }
    // The left hand's weapon leaves and returns: the return carries its identity at once.
    PoseFrame gone = Moved(proto, rng, 300); gone.weapons[1] = WeaponSample{};
    for (unsigned k = 0; k < 40; ++k) send(Moved(proto, rng, 250 + k), &rx);
    send(gone, &rx);
    CHECK(!d.weapons[1].present);
    PoseFrame back = Moved(proto, rng, 301);
    send(back, &rx);
    CHECK(d.weapons[1].present && SameIdentity(back.weapons[1], d.weapons[1]));
    // Blade geometry that moves (an articulated weapon) more than the drift is sent again; less than it is not.
    for (unsigned k = 0; k < 10; ++k) send(Moved(proto, rng, 400 + k), &rx);
    PoseFrame bent = Moved(proto, rng, 500);
    bent.weapons[0].tip = Vec3Add(bent.weapons[0].tip, QuatRotateVec(bent.weapons[0].rot, V3{0, 0.2, 0}));
    EncodePoseInto(bent, buf, &snd);
    CHECK(buf.size() < EncodePose(bent).size() - 8);
    bent.weapons[0].tip = Vec3Add(bent.weapons[0].tip, QuatRotateVec(bent.weapons[0].rot, V3{0, 2.0, 0}));
    EncodePoseInto(bent, buf, &snd);
    CHECK(DecodePose(buf.data(), buf.size(), d, &rx) && Vec3Dist(d.weapons[0].tip, bent.weapons[0].tip) <= 0.3);
}

// An older key or drop can arrive after a newer pickup. Decode the old pose
// faithfully without letting it change what subsequent quiet poses inherit.
static void TestReorderedIdentity() {
    std::mt19937 rng(19);
    PoseFrame old = IdentFrame(rng, 3000, 2);
    PoseFrame empty = old;
    empty.tsMs += 17;
    empty.weapons = {};
    PoseFrame held = old;
    held.tsMs += 34;
    held.weapons[0].objectId += 31;
    held.weapons[0].classHash ^= 0x1234;
    held.weapons[0].tip.z += 50;
    PoseIdentitySender sender;
    std::vector<uint8_t> quiet;
    for (unsigned k = 0; k < 2 + kPoseIdentityRepeat; ++k) {
        held.tsMs += 17;
        EncodePoseInto(held, quiet, &sender);
    }
    CHECK(quiet.size() + 48 == EncodePose(held).size());
    PoseIdentityCache cache;
    PoseFrame d;
    auto receive = [&](const auto& b) { CHECK(DecodePose(b.data(), b.size(), d, &cache)); };
    --held.tsMs;
    receive(EncodePose(held));
    receive(EncodePose(old));
    CHECK(SameIdentity(old.weapons[0], d.weapons[0]));
    receive(quiet);
    CHECK(SameIdentity(held.weapons[0], d.weapons[0]));
    receive(EncodePose(empty));
    receive(quiet);
    for (int i = 0; i < 2; ++i) CHECK(SameIdentity(held.weapons[i], d.weapons[i]));
    empty.tsMs = held.tsMs + 30;
    receive(EncodePose(empty));
    receive(EncodePose(held));
    CHECK(!cache.slot[0].known && !cache.slot[1].known);
    // The renderer still needs the pose just before the drop. Later empty
    // samples cannot extend the interval or give a new pickup the old ID.
    receive(quiet);
    for (int i = 0; i < 2; ++i) CHECK(SameIdentity(held.weapons[i], d.weapons[i]));
    const uint32_t droppedAt = empty.tsMs;
    empty.tsMs += 30;
    receive(EncodePose(empty));
    for (const uint32_t when : {held.tsMs - 1, droppedAt, droppedAt + 1, empty.tsMs + 1}) {
        PoseFrame sample = held;
        sample.tsMs = when;
        std::vector<uint8_t> noKey;
        EncodePoseInto(sample, noKey, &sender);
        receive(noKey);
        CHECK(!d.weapons[0].classHash && !d.weapons[0].objectId && !cache.slot[0].known);
    }
    // A real sender clock restart still establishes its identity immediately.
    old.tsMs = 5;
    receive(EncodePose(old));
    CHECK(cache.slot[0].objectId == old.weapons[0].objectId);
    // The stream clock can restart more than two seconds behind the last
    // quiet frame but less than two seconds behind the last identity.
    cache = {};
    old.tsMs = 1900;
    receive(EncodePose(old));
    PoseIdentitySender oldSender;
    for (unsigned i = 0; i < 2 + kPoseIdentityRepeat; ++i) {
        old.tsMs = 2000 + i * 50;
        EncodePoseInto(old, quiet, &oldSender);
    }
    receive(quiet);
    PoseIdentitySender newSender;
    for (unsigned i = 0; i < 2 + kPoseIdentityRepeat; ++i) {
        held.tsMs = 5 + i * 17;
        EncodePoseInto(held, quiet, &newSender);
        receive(quiet);
    }
    CHECK(SameIdentity(held.weapons[0], d.weapons[0]));
    // A quiet frame arriving first must not suppress an earlier identity.
    cache = {};
    receive(quiet);
    receive(EncodePose(held));
    receive(quiet);
    CHECK(SameIdentity(held.weapons[0], d.weapons[0]));
}

static void TestQuietPoseBeforePickup() {
    std::mt19937 rng(27);
    for (bool tracked : {false, true}) {
        PoseFrame f = IdentFrame(rng, 1000, 2);
        if (!tracked) f.weapons[0].objectId = 0;
        PoseIdentitySender sender;
        PoseIdentityCache cache;
        PoseFrame d;
        auto receive = [&](const auto& b) { CHECK(DecodePose(b.data(), b.size(), d, &cache)); };
        auto quiet = [&] {
            std::vector<uint8_t> b;
            for (unsigned i = 0; i < 2 + kPoseIdentityRepeat; ++i) {
                f.tsMs += 17;
                EncodePoseInto(f, b, &sender);
            }
            CHECK(b.size() + (tracked ? 48 : 40) == EncodePose(f).size());
            return b;
        };
        receive(EncodePose(f));
        const auto delayed = quiet();
        f.tsMs += 17;
        if (tracked) ++f.weapons[0].objectId;   // another weapon of the same class
        else f.weapons[0].classHash ^= 1;
        f.weapons[0].tip.z += 50;
        receive(EncodePose(f));                 // pickup on the right, refresh on the left
        receive(delayed);
        const auto& w = d.weapons[0];
        CHECK(w.present && !w.objectId && !w.classHash && Vec3Dist(w.tip, w.pos) == 0.0);
        CHECK(SameIdentity(f.weapons[1], d.weapons[1]));
        receive(quiet());
        CHECK(SameIdentity(f.weapons[0], d.weapons[0]));
    }
}

// A, then B, then A again. A late B key or empty hand disproves an uninterrupted hold.
static void TestInterruptedHold() {
    std::mt19937 rng(83);
    PoseFrame a = IdentFrame(rng, 1000, 1), b = a, empty = a;
    b.tsMs = 1100;
    ++b.weapons[0].objectId;
    empty.tsMs = 1120;
    empty.weapons = {};
    PoseIdentitySender sender;
    std::vector<uint8_t> quietB;
    auto sample = b;
    for (unsigned i = 0; i < 2 + kPoseIdentityRepeat; ++i) {
        sample.tsMs += 17;
        EncodePoseInto(sample, quietB, &sender);
    }
    CHECK(sample.tsMs < 1202 && quietB.size() + 24 == EncodePose(sample).size());
    for (int earlier = 0; earlier < 3; ++earlier) {
        PoseIdentityCache cache;
        PoseFrame d;
        auto receive = [&](const auto& bytes) { CHECK(DecodePose(bytes.data(), bytes.size(), d, &cache)); };
        receive(EncodePose(a));
        auto refresh = a;
        refresh.tsMs = 1202;
        receive(EncodePose(refresh));
        if (earlier != 0) {
            receive(EncodePose(earlier == 1 ? empty : b));
            receive(quietB);
            CHECK(!d.weapons[0].objectId && !d.weapons[0].classHash);
            CHECK(cache.slot[0].known && cache.slot[0].objectId == a.weapons[0].objectId);
        }
        auto drop = empty;
        drop.tsMs = 1220;
        receive(EncodePose(drop));
        receive(quietB);
        CHECK(!d.weapons[0].objectId && !d.weapons[0].classHash);
    }
}

static void TestIdentityLateJoinAndNoCache() {
    std::mt19937 rng(0x1F);
    const PoseFrame proto = IdentFrame(rng, 0, 2);
    PoseIdentitySender snd;
    std::vector<uint8_t> buf;
    std::vector<std::vector<uint8_t>> wire;
    for (uint32_t i = 0; i < 80; ++i) { EncodePoseInto(Moved(proto, rng, i), buf, &snd); wire.push_back(buf); }
    // A receiver that heard nothing before frame 10 (frames 0-3 carried the identity): unknown until the keyframe, then known.
    PoseIdentityCache late;
    PoseFrame d{};
    for (uint32_t i = 10; i < 80; ++i) {
        CHECK(DecodePose(wire[i].data(), wire[i].size(), d, &late));
        CHECK(d.weapons[0].present && d.weapons[1].present);
        const bool keyframe = i == 1 + kPoseIdentityRepeat + kPoseIdentityKeyEvery - 1 || i == 1 + kPoseIdentityRepeat + 2 * kPoseIdentityKeyEvery - 1;
        if (i < 1 + kPoseIdentityRepeat + kPoseIdentityKeyEvery - 1) {   // before it: an unidentified weapon at its root
            CHECK(d.weapons[0].classHash == 0 && d.weapons[0].objectId == 0 && Vec3Dist(d.weapons[0].tip, d.weapons[0].pos) == 0.0);
        } else {
            CHECK(d.weapons[0].classHash == proto.weapons[0].classHash && d.weapons[0].objectId == proto.weapons[0].objectId);
        }
        (void)keyframe;
    }
    // No cache at all: a frame without identity decodes, unidentified.
    CHECK(DecodePose(wire[20].data(), wire[20].size(), d) && d.weapons[0].classHash == 0 && d.weapons[0].objectId == 0);
    // A frame that fails to decode never touches the cache.
    PoseIdentityCache c2;
    CHECK(DecodePose(wire[0].data(), wire[0].size(), d, &c2) && c2.slot[0].known && c2.slot[0].classHash == proto.weapons[0].classHash);
    std::vector<uint8_t> changed = IdentFrame(rng, 5, 2).weapons[0].classHash ? EncodePose(IdentFrame(rng, 5, 2)) : std::vector<uint8_t>{};
    changed.resize(changed.size() - 3);
    CHECK(!DecodePose(changed.data(), changed.size(), d, &c2) && c2.slot[0].classHash == proto.weapons[0].classHash);
    // An object id on a frame that carries no identity is not a frame the encoder makes.
    std::vector<uint8_t> noIdent = wire[20];
    noIdent[kFlagsOff] = uint8_t(noIdent[kFlagsOff] | 0x10);
    CHECK(!DecodePose(noIdent.data(), noIdent.size(), d, &c2));
    // Hostile bytes with a cache never crash and never leave it in a state a good frame cannot repair.
    std::mt19937 fz(77);
    PoseIdentityCache c3;
    for (int i = 0; i < 3000; ++i) {
        std::vector<uint8_t> b = wire[size_t(fz() % wire.size())];
        for (int k = 0; k < 3; ++k) b[fz() % b.size()] ^= uint8_t(1u << (fz() % 8));
        (void)DecodePose(b.data(), b.size(), d, &c3);
    }
    CHECK(DecodePose(wire[0].data(), wire[0].size(), d, &c3) && c3.slot[1].known && c3.slot[1].objectId == proto.weapons[1].objectId);
}

static void TestVersionOneFrameRefused() {
    std::mt19937 rng(14);
    PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    std::vector<uint8_t> v2 = EncodePose(f);
    CHECK(v2[0] == kPoseCodecVersion);
    // A real version-1 frame: version byte 1 and no grip bytes.
    std::vector<uint8_t> v1 = v2;
    v1.erase(v1.begin() + kGripOff, v1.begin() + kGripOff + 2);
    v1[0] = 1;
    PoseFrame d{};
    CHECK(!DecodePose(v1.data(), v1.size(), d));
    // The same bytes with the version byte flipped back to 1 (grip bytes present) are refused too.
    std::vector<uint8_t> relabelled = v2;
    relabelled[0] = 1;
    CHECK(!DecodePose(relabelled.data(), relabelled.size(), d));
    CHECK(DecodePose(v2.data(), v2.size(), d));      // sanity: the v2 frame itself decodes
}

static void TestHeaderGrewByExactlyTwoBytes() {
    // Documented v2 header: version(1) + tsMs(4) + stepUs(2) + flags(1) + grip(2) + pelvis pos(4*3) + skeleton scale(2) = 24.
    CHECK(kPoseHeaderBytes == kV1HeaderBytes + 2);
    CHECK(kPoseHeaderBytes == 24);
    CHECK(kPoseFrameMaxBytes == kV1HeaderBytes + 2 + (detail::kBitsMax + 7) / 8);
    // An FK frame needs no overrides, so its size is exactly the header plus the bit-packed body.
    std::mt19937 rng(15);
    const size_t bodyBits0 = detail::kBitsRootQuat + detail::kBitsChildQuats + detail::kBitsVelAll + detail::kBitsOverrideMask;
    const size_t bodyBits1 = bodyBits0 + detail::kBitsPerWeapon;
    PoseFrame f0 = BuildFkFrame(rng, 1.0, 0), f1 = BuildFkFrame(rng, 1.0, 1);
    CHECK(EncodePose(f0).size() == kV1HeaderBytes + 2 + (bodyBits0 + 7) / 8);
    CHECK(EncodePose(f1).size() == kV1HeaderBytes + 2 + (bodyBits1 + 7) / 8);
    // The size does not depend on the grip values.
    f0.grip = MakeGrip(31, 31, true, true, true, true, true);
    CHECK(EncodePose(f0).size() == kV1HeaderBytes + 2 + (bodyBits0 + 7) / 8);
    // Anything shorter than the new header is refused, a header-only buffer is not a frame.
    std::vector<uint8_t> buf = EncodePose(f0);
    PoseFrame d{};
    CHECK(!DecodePose(buf.data(), kPoseHeaderBytes - 1, d));
}

// ---- flail heads (protocol rev 17): flags bit 2 + slot, one block per head after every weapon block ------------------

static bool SameWeapon(const WeaponSample& a, const WeaponSample& b) {
    return a.present == b.present && a.hand == b.hand && a.classHash == b.classHash && Vec3Dist(a.pos, b.pos) == 0.0 &&
           QuatAngleDeg(a.rot, b.rot) == 0.0 && Vec3Dist(a.vel, b.vel) == 0.0 && Vec3Dist(a.angVelDeg, b.angVelDeg) == 0.0 &&
           Vec3Dist(a.base, b.base) == 0.0 && Vec3Dist(a.tip, b.tip) == 0.0;
}

static void TestFlailHeadFlagsAndSize() {
    std::mt19937 rng(21);
    const PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    const size_t bodyBits = detail::kBitsRootQuat + detail::kBitsChildQuats + detail::kBitsVelAll + detail::kBitsOverrideMask +
                            2 * detail::kBitsPerWeapon;
    CHECK(EncodePose(f).size() == kPoseHeaderBytes + (bodyBits + 7) / 8);
    // Each slot has its own bit, and each head adds exactly one head block.
    for (int mask = 0; mask < 4; ++mask) {
        PoseFrame g = f;
        for (int wi = 0; wi < kPoseWeapons; ++wi) if (mask & (1 << wi)) AddHead(rng, g, wi);
        const std::vector<uint8_t> buf = EncodePose(g);
        const int heads = (mask & 1) + ((mask >> 1) & 1);
        CHECK(buf[kFlagsOff] == uint8_t(3 | (mask << 2)));
        CHECK(buf.size() == kPoseHeaderBytes + (bodyBits + size_t(heads) * detail::kBitsPerHead + 7) / 8);
        PoseFrame d{};
        CHECK(DecodePose(buf.data(), buf.size(), d));
        CHECK(d.weapons[0].hasHead == ((mask & 1) != 0));
        CHECK(d.weapons[1].hasHead == ((mask & 2) != 0));
        // Each head decodes into its own slot.
        for (int wi = 0; wi < kPoseWeapons; ++wi)
            if (mask & (1 << wi)) CHECK(Vec3Dist(d.weapons[wi].head.pos, g.weapons[wi].head.pos) <= kMaxPosErrUu);
    }
    // The budget: 17.1 bytes a head (pos 3x16, rot 2+3x13, vel and angVel 6x8 bits); the worst case has both.
    CHECK(detail::kBitsPerHead == 137);
    CHECK(detail::kBitsPerObjectId == 64);
    CHECK(detail::kBitsWeaponsMax == 2 * (detail::kBitsPerWeapon + detail::kBitsPerHead + detail::kBitsPerObjectId));
    CHECK(kPoseFrameMaxBytes == kPoseHeaderBytes + (detail::kBitsMax + 7) / 8);
}

static void TestFlailHeadOnlyWithItsWeapon() {
    std::mt19937 rng(22);
    // A head on an absent weapon slot is not sent and does not decode.
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    const std::vector<uint8_t> plain = EncodePose(f);
    f.weapons[1].hasHead = true;
    f.weapons[1].head.pos = V3{1, 2, 3};
    const std::vector<uint8_t> buf = EncodePose(f);
    CHECK(buf == plain);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(!d.weapons[1].hasHead && !d.weapons[1].present);
    // A frame that flags a head for a slot with no weapon is refused, for either slot, even when the other slot holds one.
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        for (int other = 0; other < 2; ++other) {
            PoseFrame g = BuildFkFrame(rng, 1.0, 2);
            g.weapons[wi].present = false;
            if (!other) g.weapons[1 - wi].present = false;
            std::vector<uint8_t> b = EncodePose(g);
            CHECK(DecodePose(b.data(), b.size(), d));
            b[kFlagsOff] = uint8_t(b[kFlagsOff] | (4 << wi));
            b.resize(b.size() + 32, 0);   // room for a head block: the refusal is the flag check, not truncation
            CHECK(!DecodePose(b.data(), b.size(), d));
        }
    }
}

static void TestFlailHeadLeavesTheRestAlone() {
    std::mt19937 rng(23);
    PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    PoseFrame g = f;
    AddHead(rng, g, 0);
    AddHead(rng, g, 1);
    std::vector<uint8_t> plain = EncodePose(f), headed = EncodePose(g);
    PoseFrame dp{}, dh{};
    CHECK(DecodePose(plain.data(), plain.size(), dp));
    CHECK(DecodePose(headed.data(), headed.size(), dh));
    for (int i = 0; i < kPoseBones; ++i) CHECK(Vec3Dist(dp.bones[i].pos, dh.bones[i].pos) == 0.0);
    for (int wi = 0; wi < kPoseWeapons; ++wi) CHECK(SameWeapon(dp.weapons[wi], dh.weapons[wi]));
    // The head blocks follow every weapon block: with the head bits cleared, a headed frame reads as the plain one (the
    // trailing head bytes are ignored), so a decoder that does not know the bits still reads both weapons.
    headed[kFlagsOff] = uint8_t(headed[kFlagsOff] & ~0x0C);
    PoseFrame dc{};
    CHECK(DecodePose(headed.data(), headed.size(), dc));
    for (int wi = 0; wi < kPoseWeapons; ++wi) CHECK(SameWeapon(dp.weapons[wi], dc.weapons[wi]) && !dc.weapons[wi].hasHead);
}

static void TestFlailHeadPositionIsClosedLoop() {
    // The head goes relative to the weapon root the DECODER rebuilds (itself quantised to 1/8 uu), so the head's error is
    // only its own 1/16 uu step, never the root's error on top.
    std::mt19937 rng(24);
    double maxErr = 0;
    for (int i = 0; i < 500; ++i) {
        PoseFrame f = BuildFkFrame(rng, 1.0, 1);
        f.bones[0].pos = V3{100.0, -200.0, 50.0};   // a float-exact pelvis: no pelvis rounding in the bound
        f.weapons[0].pos = Vec3Add(f.bones[0].pos, V3{30.0 + 0.0611 * i, -20.0 - 0.0587 * i, 10.0 + 0.0533 * i});
        AddHead(rng, f, 0);
        f.weapons[0].head.pos = Vec3Add(f.weapons[0].pos, V3{40.03 + 0.0013 * i, -60.02, 75.01});
        std::vector<uint8_t> buf = EncodePose(f);
        PoseFrame d{};
        CHECK(DecodePose(buf.data(), buf.size(), d));
        const V3 e = Vec3Sub(d.weapons[0].head.pos, f.weapons[0].head.pos);
        CHECK(std::fabs(e.x) <= kHeadPosStep / 2 + 1e-9 && std::fabs(e.y) <= kHeadPosStep / 2 + 1e-9 &&
              std::fabs(e.z) <= kHeadPosStep / 2 + 1e-9);
        maxErr = std::max(maxErr, Vec3Dist(d.weapons[0].head.pos, f.weapons[0].head.pos));
    }
    std::printf("flail head closed loop: max pos err %.4f uu (step 1/16 uu)\n", maxErr);
}

static void TestFlailHeadHostileValuesStayFinite() {
    std::mt19937 rng(25);
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    f.weapons[0].hasHead = true;
    f.weapons[0].head.pos = V3{nan, inf, -inf};
    f.weapons[0].head.rot = Q4{nan, 0, 0, 1};
    f.weapons[0].head.vel = V3{inf, nan, 1e30};
    f.weapons[0].head.angVelDeg = V3{-inf, nan, -1e30};
    std::vector<uint8_t> buf = EncodePose(f);
    PoseFrame d{};
    CHECK(DecodePose(buf.data(), buf.size(), d));
    CHECK(AllFinite(d) && d.weapons[0].hasHead);
    // A head beyond the wire range saturates at the range, it does not wrap to the other side.
    f = BuildFkFrame(rng, 1.0, 1);
    AddHead(rng, f, 0);
    f.weapons[0].head.pos = Vec3Add(f.weapons[0].pos, V3{5000.0, -5000.0, 0.0});
    buf = EncodePose(f);
    CHECK(DecodePose(buf.data(), buf.size(), d));
    const V3 rel = Vec3Sub(d.weapons[0].head.pos, d.weapons[0].pos);
    CHECK(rel.x > 2000.0 && rel.y < -2000.0 && std::fabs(rel.z) < 0.1);
}

static void TestMuDecodePreservesEveryCode() {
    for (double max : {kVLinMax, kVAngMax, 1234.5}) {
        for (uint32_t c = 0; c < 256; ++c) {
            const double m = double(c & 0x7Fu) / 127.0;
            const double magnitude = (std::pow(1.0 + kMuLaw, m) - 1.0) / kMuLaw * max;
            const double expected = (c & 0x80u) ? -magnitude : magnitude;
            // Exact decoded values are the compatibility contract, including negative zero and the fallback scale.
            CHECK(std::bit_cast<uint64_t>(detail::MuDecode(c, max)) == std::bit_cast<uint64_t>(expected));
        }
    }
}

// ---- held weapon object ids (protocol rev 52): flags bit 4 + slot, 64 bits per flagged slot after the flail heads ------
static void TestObjectIdRoundTrip() {
    std::mt19937 rng(31);
    const PoseFrame f = BuildFkFrame(rng, 1.0, 2);
    const std::vector<uint8_t> plain = EncodePose(f);
    const size_t bodyBits = detail::kBitsRootQuat + detail::kBitsChildQuats + detail::kBitsVelAll + detail::kBitsOverrideMask +
                            2 * detail::kBitsPerWeapon;
    // Without ids: the old layout exactly (no id bits set, objectId reads 0).
    CHECK((plain[kFlagsOff] & 0x30) == 0);
    PoseFrame d{};
    CHECK(DecodePose(plain.data(), plain.size(), d));
    CHECK(d.weapons[0].objectId == 0 && d.weapons[1].objectId == 0);
    const uint64_t ids[3] = {0x0000000000012345ull, 0x4000000100000007ull, 0x8000000000000012ull};
    for (int mask = 1; mask < 4; ++mask) {
        for (uint64_t id : ids) {
            PoseFrame g = f;
            for (int wi = 0; wi < kPoseWeapons; ++wi) if (mask & (1 << wi)) g.weapons[wi].objectId = id + uint64_t(wi);
            const std::vector<uint8_t> buf = EncodePose(g);
            const int n = (mask & 1) + ((mask >> 1) & 1);
            CHECK(buf[kFlagsOff] == uint8_t(3 | (mask << 4)));
            CHECK(buf.size() == kPoseHeaderBytes + (bodyBits + size_t(n) * 64 + 7) / 8);
            PoseFrame r{};
            CHECK(DecodePose(buf.data(), buf.size(), r));
            for (int wi = 0; wi < kPoseWeapons; ++wi) {
                CHECK(r.weapons[wi].objectId == ((mask & (1 << wi)) ? id + uint64_t(wi) : 0));
                CHECK(r.weapons[wi].classHash == g.weapons[wi].classHash);   // the rest of the weapon is untouched
            }
            // Cut inside the id block: refused.
            CHECK(!DecodePose(buf.data(), buf.size() - 8, r));
        }
    }
    // With a flail head too: the id follows the head block, and both decode.
    PoseFrame g = f;
    AddHead(rng, g, 0);
    g.weapons[0].objectId = 0x1122334455667788ull;
    const std::vector<uint8_t> buf = EncodePose(g);
    PoseFrame r{};
    CHECK(DecodePose(buf.data(), buf.size(), r));
    CHECK(r.weapons[0].hasHead && r.weapons[0].objectId == 0x1122334455667788ull);
}

static void TestObjectIdOnlyWithItsWeapon() {
    std::mt19937 rng(32);
    // An id on an absent slot is not sent.
    PoseFrame f = BuildFkFrame(rng, 1.0, 1);
    const std::vector<uint8_t> plain = EncodePose(f);
    f.weapons[1].objectId = 77;
    CHECK(EncodePose(f) == plain);
    // A frame that flags an id for a slot with no weapon is refused; so is a flagged id of 0.
    PoseFrame d{};
    std::vector<uint8_t> b = plain;
    b[kFlagsOff] = uint8_t(b[kFlagsOff] | 0x20);
    b.resize(b.size() + 16, 0xFF);
    CHECK(!DecodePose(b.data(), b.size(), d));
    // The same frame with weapon 0's id flagged and 64 zero bits behind it (the padding bits are zero too).
    b = plain;
    b[kFlagsOff] = uint8_t(b[kFlagsOff] | 0x10);
    PoseFrame okFrame{};
    CHECK(DecodePose(plain.data(), plain.size(), okFrame));
    b.resize(b.size() + 9, 0);
    CHECK(!DecodePose(b.data(), b.size(), d));
    // ... and with a nonzero id there it decodes (found by encoding the same frame with an id).
    PoseFrame g = f;
    g.weapons[0].objectId = 5;
    const std::vector<uint8_t> withId = EncodePose(g);
    CHECK(DecodePose(withId.data(), withId.size(), d) && d.weapons[0].objectId == 5);
}

// MuEncode's code table gives the formula's code for every input: at each edge and its neighbouring doubles, across
// the whole range, and for out-of-range and odd scales.
static void TestQuantIMatchesFormula() {
    std::mt19937_64 rng(56);
    std::uniform_real_distribution<double> u(-1.0, 1.0), ex(-12.0, 12.0);
    const double steps[] = {kOvrStep, kWeaponPosStep, kBladeStep, kHeadPosStep, (1.0 / std::sqrt(2.0)) / 2047.0, 1.0, 0.0};
    for (unsigned bits : {2u, 8u, 12u, 16u, 20u, 31u, 32u})
        for (double step : steps) {
            const double lim = double((int64_t(1) << (bits - 1)) - 1);
            for (int i = 0; i < 20000; ++i) {
                const double x = u(rng) * std::pow(10.0, ex(rng));
                CHECK(detail::QuantI(x, step, bits) == detail::QuantIFormula(x, step, bits));
            }
            for (double k = -lim - 2.0; k <= lim + 2.0; k += std::max(1.0, std::floor(lim / 97.0))) {   // halves and their neighbours
                for (double q : {k - 0.5, k + 0.5, k}) {
                    const double x = q * step;
                    for (double y : {std::nextafter(x, -1e300), x, std::nextafter(x, 1e300)})
                        CHECK(detail::QuantI(y, step, bits) == detail::QuantIFormula(y, step, bits));
                }
            }
            for (double x : {0.0, -0.0, 0.5, -0.5, 1e300, -1e300, 4.9e-324, std::nan(""), double(INFINITY), -double(INFINITY)})
                CHECK(detail::QuantI(x, step, bits) == detail::QuantIFormula(x, step, bits));
        }
}

static void TestMuEncodeMatchesFormula() {
    const auto formula = [](double x, double max) -> uint32_t {
        if (!std::isfinite(x)) return 0;
        double a = std::min(1.0, std::fabs(x) / max);
        return (x < 0.0 ? 0x80u : 0u) | detail::MuCodeFormula(a);
    };
    const detail::MuEncodeTable t;
    for (uint64_t k = 0; k + 1 < t.kKeys; ++k) {   // Code takes two steps from a bucket's start: never more needed
        const uint64_t nextBits = (t.kLowKey + k + 1) << 48;
        double last;
        std::memcpy(&last, &nextBits, 8);
        last = std::nextafter(last, 0.0);   // the bucket's largest double
        uint32_t c = t.start[k];
        while (t.edges[c] <= last) ++c;
        CHECK(c - t.start[k] <= 2);
    }
    for (double e : t.edges) {
        if (e > 1.0) continue;
        for (double a : {std::nextafter(e, 0.0), e, std::nextafter(e, 2.0)})
            for (double max : {kVLinMax, kVAngMax}) {
                CHECK(detail::MuEncode(a * max, max) == formula(a * max, max));
                CHECK(detail::MuEncode(-a * max, max) == formula(-a * max, max));
            }
        CHECK(t.Code(e) == detail::MuCodeFormula(e) && t.Code(std::nextafter(e, 0.0)) == detail::MuCodeFormula(std::nextafter(e, 0.0)));
    }
    std::mt19937_64 rng(55);
    std::uniform_real_distribution<double> lin(-12000.0, 12000.0), ex(-30.0, 2.0);
    for (int i = 0; i < 200000; ++i) {
        const double x = lin(rng), y = std::pow(10.0, ex(rng)) * (i & 1 ? 1.0 : -1.0);
        for (double max : {kVLinMax, kVAngMax, 3.0}) {
            CHECK(detail::MuEncode(x, max) == formula(x, max));
            CHECK(detail::MuEncode(y, max) == formula(y, max));
        }
    }
    for (double x : {0.0, -0.0, 1e-300, 4.9e-324, 1e300, -1e300})
        CHECK(detail::MuEncode(x, kVLinMax) == formula(x, kVLinMax));
    CHECK(detail::MuEncode(std::nan(""), kVLinMax) == 0 && detail::MuEncode(INFINITY, kVAngMax) == 0);
}

int main() {
    TestQuantIMatchesFormula();
    // The old override writer requantized each reconstructed component before sending it.
    constexpr int limit = (1 << (kOvrBits - 1)) - 1;
    for (int q = -limit; q <= limit; ++q)
        CHECK(detail::QuantI(double(q) * kOvrStep, kOvrStep, kOvrBits) == q);
    for (int i = 1; i < kPoseBones; ++i) CHECK(kPoseParent[i] < i);
    TestMuEncodeMatchesFormula();
    TestMuDecodePreservesEveryCode();
    TestPropertyRoundTrip();
    TestDislocatedBoneOverridesExactly();
    TestEncodedSize();
    TestNegatedQuatEncodesIdentically();
    TestIdentityAnd180DegreeRotations();
    TestUnknownVersionRejected();
    TestNaNHeaderRejected();
    TestTruncationAlwaysRejected();
    TestHostileRandomBuffersNeverCrashAndStayFinite();
    TestWeaponClassHash();
    TestGripRoundTripExtremes();
    TestGripWireLayout();
    TestGripSaturatesNotWraps();
    TestGripMasterAndAnimBits();
    TestBladeFarFromOrigin();
    TestIdentityOnChangeAndKeyframe();
    TestIdentityChangeHealsAndRepeats();
    TestReorderedIdentity();
    TestQuietPoseBeforePickup();
    TestInterruptedHold();
    TestIdentityLateJoinAndNoCache();
    TestVersionOneFrameRefused();
    TestHeaderGrewByExactlyTwoBytes();
    TestFlailHeadFlagsAndSize();
    TestFlailHeadOnlyWithItsWeapon();
    TestFlailHeadLeavesTheRestAlone();
    TestFlailHeadPositionIsClosedLoop();
    TestFlailHeadHostileValuesStayFinite();
    TestObjectIdRoundTrip();
    TestObjectIdOnlyWithItsWeapon();
    if (g_fail) std::printf("%d CHECK(S) FAILED\n", g_fail);
    else std::printf("all tests passed\n");
    return g_fail != 0;
}
