// Bounded recovery for a remote pose after a playback gap.  The receiver may keep a
// stand-in's pelvis in place while one arm has been left behind by physics; this helper
// gates the one-shot correction so normal frame jitter and local grabs are untouched.
#pragma once
#include "sync/hsm_standin.h"
#include <cmath>
#include <cstdint>

namespace hsm::sync {

// The eight arm bodies, split by side for local-grab and pinned-weapon exclusions.
inline constexpr uint32_t kPoseRecoveryLeftArmBones = (uint32_t{1} << 9) | (uint32_t{1} << 10) |
                                                       (uint32_t{1} << 11) | (uint32_t{1} << 12);
inline constexpr uint32_t kPoseRecoveryRightArmBones = (uint32_t{1} << 13) | (uint32_t{1} << 14) |
                                                        (uint32_t{1} << 15) | (uint32_t{1} << 16);
inline constexpr uint32_t kPoseRecoveryArmBones = kPoseRecoveryLeftArmBones | kPoseRecoveryRightArmBones;

// A playback point this far beyond the newest buffered frame is a real missing-data episode,
// rather than ordinary scheduling jitter.  A gap cut is also accepted immediately, but the
// first-ever sample is never treated as a recovery episode by PoseGapRecovery.
inline constexpr double kPoseRecoveryGapMs = 250.0;
inline constexpr double kPoseRecoveryHoldMs = 150.0;
inline constexpr double kPoseRecoveryCooldownMs = 1500.0;
inline constexpr double kPoseRecoveryErrorUu = 80.0;
inline constexpr double kPoseRecoveryErrorDeg = 35.0;

// For a stationary owner, the standard clamp already saturates at 300 uu/s and 360 deg/s.
// Temporarily allow a little more correction, still below the normal 900 correction cap.
inline constexpr double kPoseRecoveryCapLinUu = 450.0;
inline constexpr double kPoseRecoveryCapAngDeg = 540.0;
inline constexpr double kPoseRecoveryWindowMs = 400.0;
inline ServoCommand ArmCatchUp(const BodyNow& body, const BodyTarget& target, double dt) {
    return ServoBody(body, target, dt, 1.0, kPoseRecoveryCapLinUu, kPoseRecoveryCapAngDeg);
}

inline uint32_t PoseRecoveryBlockedArmBones(uint32_t heldBones, uint32_t pinnedWeapons, bool twoHandPose) {
    if (twoHandPose) return kPoseRecoveryArmBones;
    uint32_t blocked = 0;
    if ((heldBones & kPoseRecoveryLeftArmBones) || (pinnedWeapons & (uint32_t{1} << 1))) blocked |= kPoseRecoveryLeftArmBones;
    if ((heldBones & kPoseRecoveryRightArmBones) || (pinnedWeapons & (uint32_t{1} << 0))) blocked |= kPoseRecoveryRightArmBones;
    return blocked;
}

// Position and orientation are both checked: a body can remain near its old origin while its
// rotation has been left behind by a long physics gap. Invalid bodies are deliberately ignored;
// DivergeWatch owns the out-of-world/NaN recovery path.
inline uint32_t PoseRecoveryErrorBones(const FighterNow& now, const PoseFrame& target) {
    uint32_t bad = 0;
    for (int i = 9; i <= 16; ++i) {
        if (!now.valid[size_t(i)] || !kPoseHasBody[size_t(i)]) continue;
        const double pos = Vec3Dist(now.bones[size_t(i)].pos, target.bones[size_t(i)].pos);
        const double rot = QuatAngleDeg(now.bones[size_t(i)].rot, target.bones[size_t(i)].rot);
        if ((std::isfinite(pos) && pos > kPoseRecoveryErrorUu) || (std::isfinite(rot) && rot > kPoseRecoveryErrorDeg))
            bad |= uint32_t{1} << i;
    }
    return bad;
}

struct PoseRecoveryDecision {
    uint32_t bones = 0;
    bool began = false;
    bool Resync() const { return bones != 0; }
};

// One bounded arm correction per missing-data episode.  A cut starts an episode; an
// extrapolation over kPoseRecoveryGapMs starts one that must wait for a fresh sample.  The
// error must persist through kPoseRecoveryHoldMs, so a single jittery frame cannot seize a live
// pose.  The caller supplies blocked arm bits for local grabs and other native constraints.
class PoseGapRecovery {
public:
    bool NeedsMeasurement(bool cut, double extrapolatedMs) const {
        return gapPending_ || correcting_ || cut || extrapolatedMs >= kPoseRecoveryGapMs;
    }
    PoseRecoveryDecision Observe(double nowMs, bool cut, bool stale, double extrapolatedMs, uint32_t badBones,
                                 uint32_t blockedBones) {
        if (!std::isfinite(nowMs)) return {};
        if (!seen_) {
            seen_ = true;
            return {};
        }

        const bool delayed = std::isfinite(extrapolatedMs) && extrapolatedMs >= kPoseRecoveryGapMs;
        if (cut || delayed) {
            gapPending_ = true;
            // A cut's sample is the first fresh target after the reset.  A prolonged
            // extrapolation still represents old data and must wait for the next fresh point.
            waitingFresh_ = delayed && !cut;
            correcting_ = 0;
            badSinceMs_ = kNone;
        }

        // The first non-stale sample below the delayed threshold is the fresh target that closes
        // an extrapolation episode.  Do this before the stale/waiting check so later frames can
        // satisfy the persistence gate.
        if (waitingFresh_ && !delayed && !stale) waitingFresh_ = false;
        if (stale || waitingFresh_) {
            if (correcting_) gapPending_ = true;   // interrupted, not done: it resumes after the cooldown
            correcting_ = 0;
            badSinceMs_ = kNone;
            return {};
        }
        if (correcting_) {
            correcting_ &= badBones & ~blockedBones;
            if (nowMs - lastRecoveryMs_ >= kPoseRecoveryWindowMs) correcting_ = 0;
            return {correcting_, false};
        }
        if (!gapPending_) {
            badSinceMs_ = kNone;
            return {};
        }

        const uint32_t allBad = badBones & kPoseRecoveryArmBones;
        const uint32_t eligible = allBad & kPoseRecoveryArmBones & ~blockedBones;
        if (eligible == 0) {
            // If there is no arm error at all, the episode resolved naturally.  Errors that
            // exist only on blocked bodies stay pending for the release of the grab/constraint.
            if (allBad == 0) gapPending_ = false;
            badSinceMs_ = kNone;
            return {};
        }
        if (badSinceMs_ == kNone || !(persistent_ & eligible)) {
            badSinceMs_ = nowMs;
            persistent_ = eligible;
        }
        persistent_ &= eligible;
        if (nowMs - badSinceMs_ < kPoseRecoveryHoldMs || nowMs - lastRecoveryMs_ < kPoseRecoveryCooldownMs)
            return {};

        correcting_ = persistent_;
        gapPending_ = false;
        badSinceMs_ = kNone;
        lastRecoveryMs_ = nowMs;
        return {correcting_, true};
    }

    void Reset() { *this = PoseGapRecovery{}; }

private:
    static constexpr double kNone = -1.0e18;
    bool seen_ = false;
    bool gapPending_ = false;
    bool waitingFresh_ = false;
    uint32_t persistent_ = 0, correcting_ = 0;
    double badSinceMs_ = kNone;
    double lastRecoveryMs_ = kNone;
};

}  // namespace hsm::sync
