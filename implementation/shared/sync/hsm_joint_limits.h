// A stand-in's arm joints: its motors are off and its bodies are driven by velocity, but the physics asset's angular limits still
// hold, so an owner's arm posed past one stops short every frame and its weapon with it. Each limited axis is opened a little.
// The rule follows Cyrex0/HalfSword-MP (open_limits), Copyright (c) 2026 Cyrex0 and the HalfSword-MP contributors, MIT (see
// THIRD_PARTY_NOTICES.md). Pure, no engine headers.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace hsm::sync {

constexpr double kArmLimitMaxDeg = 179.0;
constexpr uint8_t kMotionLimited = 1;   // EAngularConstraintMotion: 0 free, 1 limited, 2 locked

struct JointLimits {
    std::array<uint8_t, 3> motion{};    // swing 1, swing 2, twist
    std::array<double, 3> angle{};
};

inline JointLimits OpenedLimits(JointLimits l, double openDeg) {
    for (size_t i = 0; i < 3; ++i)
        if (l.motion[i] == kMotionLimited) l.angle[i] = std::max(l.angle[i], std::min(l.angle[i] + openDeg, kArmLimitMaxDeg));
    return l;
}

// One joint. The game may set its own limits again at any time, or write back ones it read while they were open: the limits read
// are opened unless they are the ones this set last, so they never open twice.
class LimitMemory {
public:
    // True when `out` is to be written.
    bool Plan(const JointLimits& read, double openDeg, JointLimits& out) {
        if (have_ && Same(read, set_)) return false;
        out = OpenedLimits(read, openDeg);
        if (Same(out, read)) return false;   // nothing limited
        base_ = read; set_ = out; have_ = true;
        return true;
    }
    bool Have() const { return have_; }
    const JointLimits& Base() const { return base_; }   // the game's own, for the way back

private:
    static bool Same(const JointLimits& a, const JointLimits& b) {
        if (a.motion != b.motion) return false;
        for (size_t i = 0; i < 3; ++i) if (!(std::fabs(a.angle[i] - b.angle[i]) <= 0.5)) return false;
        return true;
    }
    JointLimits base_, set_;
    bool have_ = false;
};

}  // namespace hsm::sync
