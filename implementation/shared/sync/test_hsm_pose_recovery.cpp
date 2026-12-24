// Unit tests for the bounded post-gap arm recovery gate. Run via
// implementation/shared/run_tests.sh test_hsm_pose_recovery.
#include "sync/hsm_pose_recovery.h"
#include <cmath>
#include <cstdio>

using namespace hsm::sync;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void TestErrorMask() {
    FighterNow now;
    PoseFrame target;
    for (int i = 9; i <= 16; ++i) now.valid[size_t(i)] = true;
    now.bones[14].pos.x = 100.0;
    target.bones[15].rot = Q4{0, 0, std::sin(45.0 * 3.14159265358979323846 / 360.0),
                              std::cos(45.0 * 3.14159265358979323846 / 360.0)};
    const uint32_t bad = PoseRecoveryErrorBones(now, target);
    CHECK((bad & (uint32_t{1} << 14)) != 0);
    CHECK((bad & (uint32_t{1} << 15)) != 0);
    CHECK((bad & ~(kPoseRecoveryArmBones)) == 0);
}

static void TestGapAndHold() {
    PoseGapRecovery recovery;
    const uint32_t bad = uint32_t{1} << 14;
    // The first-ever cut establishes the stream; it cannot trigger a recovery by itself.
    CHECK(!recovery.Observe(0.0, true, false, 0.0, bad, 0).Resync());
    CHECK(!recovery.Observe(100.0, false, false, 0.0, bad, 0).Resync()); // no gap: jitter is ignored
    // A later cut starts a real episode, but the arm must remain wrong for the hold window.
    CHECK(!recovery.Observe(200.0, true, false, 0.0, bad, 0).Resync());
    CHECK(!recovery.Observe(349.0, false, false, 0.0, bad, 0).Resync());
    const PoseRecoveryDecision d = recovery.Observe(350.0, false, false, 0.0, bad, 0);
    CHECK(d.bones == bad);
}

static void TestDelayedGapNeedsFreshSample() {
    PoseGapRecovery recovery;
    const uint32_t bad = uint32_t{1} << 16;
    CHECK(!recovery.Observe(0.0, false, false, 0.0, 0, 0).Resync());
    CHECK(!recovery.Observe(100.0, false, false, 300.0, bad, 0).Resync()); // old extrapolated target
    CHECK(!recovery.Observe(200.0, false, true, 300.0, bad, 0).Resync());  // stale remains held
    CHECK(!recovery.Observe(300.0, false, false, 0.0, bad, 0).Resync());  // fresh target starts hold
    CHECK(!recovery.Observe(449.0, false, false, 0.0, bad, 0).Resync());
    CHECK(recovery.Observe(450.0, false, false, 0.0, bad, 0).bones == bad);
}

static void TestBlockedLivePose() {
    PoseGapRecovery recovery;
    const uint32_t bad = kPoseRecoveryRightArmBones;
    const uint32_t blocked = kPoseRecoveryRightArmBones;
    CHECK(!recovery.Observe(0.0, false, false, 0.0, 0, 0).Resync());
    CHECK(!recovery.Observe(100.0, true, false, 0.0, bad, blocked).Resync());
    CHECK(!recovery.Observe(300.0, false, false, 0.0, bad, blocked).Resync());
    // Releasing the grab starts a new persistence window; it does not seize the live arm on the
    // release frame itself.
    CHECK(!recovery.Observe(301.0, false, false, 0.0, bad, 0).Resync());
    CHECK(recovery.Observe(451.0, false, false, 0.0, bad, 0).bones == bad);
}

static void TestNoFalsePositiveWhenErrorClears() {
    PoseGapRecovery recovery;
    const uint32_t bad = uint32_t{1} << 13;
    CHECK(!recovery.Observe(0.0, false, false, 0.0, 0, 0).Resync());
    CHECK(!recovery.Observe(100.0, true, false, 0.0, 0, 0).Resync()); // cut, but the body is already aligned
    CHECK(!recovery.Observe(300.0, false, false, 0.0, bad, 0).Resync()); // no pending episode remains
}

static void TestBlockedArmMapping() {
    CHECK(PoseRecoveryBlockedArmBones(0, 1u << 0, false) == kPoseRecoveryRightArmBones);
    CHECK(PoseRecoveryBlockedArmBones(1u << 11, 0, false) == kPoseRecoveryLeftArmBones);
    CHECK(PoseRecoveryBlockedArmBones(0, 0, true) == kPoseRecoveryArmBones);
}

static void TestBoundedServoCorrection() {
    PoseGapRecovery recovery;
    const uint32_t bad = uint32_t{1} << 14;
    CHECK(!recovery.Observe(0.0, false, false, 0.0, bad, 0).Resync());
    CHECK(!recovery.Observe(100.0, true, false, 0.0, bad, 0).Resync());
    const PoseRecoveryDecision d = recovery.Observe(250.0, false, false, 0.0, bad, 0);
    CHECK(d.bones == bad);

    BodyNow body;
    body.pos = V3{};
    body.comLocal = V3{};
    BodyTarget target;
    target.pos = V3{200.0, 0.0, 0.0};
    const double dt = 1.0 / 60.0;
    const double initial = Vec3Dist(body.pos, target.pos);
    for (int step = 0; step < 60; ++step) {
        const ServoCommand command = ArmCatchUp(body, target, dt);
        if (!step) CHECK(command.vel.x > kOwnerSpeedFloorLinUu);
        CHECK(std::sqrt(command.vel.x * command.vel.x + command.vel.y * command.vel.y + command.vel.z * command.vel.z) <=
              kPoseRecoveryCapLinUu + 1e-9);
        body.pos.x += command.vel.x * dt;
        body.pos.y += command.vel.y * dt;
        body.pos.z += command.vel.z * dt;
    }
    CHECK(Vec3Dist(body.pos, target.pos) < initial);
    CHECK(Vec3Dist(body.pos, target.pos) < 1.0);
}

static void TestShortBurst() {
    const uint32_t left = 1u << 12, right = 1u << 16;
    PoseGapRecovery r;
    CHECK(!r.NeedsMeasurement(false, 0.0));
    r.Observe(0, false, false, 0, 0, 0);
    r.Observe(1, true, false, 0, left, 0);
    CHECK(!r.Observe(151, false, false, 0, right, 0).Resync());
    CHECK(r.Observe(301, false, false, 0, right, 0).began);
    CHECK(r.Observe(320, false, false, 0, left | right, 0).bones == right);
    CHECK(!r.Observe(321, false, false, 0, right, right).Resync());
    CHECK(!r.Observe(322, false, false, 0, right, 0).Resync());
    r.Observe(2000, true, false, 0, left, 0);
    CHECK(r.Observe(2150, false, false, 0, left, 0).began);
    CHECK(!r.Observe(2550, false, false, 0, left, 0).Resync());
    CHECK(!r.NeedsMeasurement(false, 0.0));
}

static void TestInterruptedResumes() {
    const uint32_t bad = 1u << 14;
    PoseGapRecovery r;
    r.Observe(0, false, false, 0, 0, 0);
    r.Observe(100, true, false, 0, bad, 0);
    CHECK(r.Observe(250, false, false, 0, bad, 0).began);
    CHECK(!r.Observe(300, false, true, 0, bad, 0).Resync());     // one stale frame in the middle
    int began = 0;
    for (double t = 316; t < 6000; t += 16) began += r.Observe(t, false, false, 0, bad, 0).began;
    CHECK(began == 1);                                           // resumed, once
}

int main() {
    TestInterruptedResumes();
    TestShortBurst();
    TestErrorMask();
    TestGapAndHold();
    TestDelayedGapNeedsFreshSample();
    TestBlockedLivePose();
    TestNoFalsePositiveWhenErrorClears();
    TestBlockedArmMapping();
    TestBoundedServoCorrection();
    if (g_fail == 0) std::printf("PASS pose recovery\n");
    return g_fail;
}
