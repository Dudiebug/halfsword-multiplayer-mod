// The owner's side of RemoteWrite Deflect: a knock arrives twice (reliable, plus the combat_copies unreliable copy), and
// is applied once, by the newest wrap-aware seq per sender entity. The sender's seq is a per-machine counter, so the
// memory must not outlive the sender: Reset(entity) when its occupant, its lease or its body changes, Clear() on a new
// level or session. A sender idle for kDeflectSeenIdleMs is forgotten as well (the copies of one knock arrive within
// ms; this covers every lifecycle edge a reset call could miss, like a host change or a hand-off that was not logged).
#pragma once
#include "hsm_protocol.h"
#include <array>
#include <cstdint>

namespace hsm::sync {

inline constexpr double kDeflectSeenIdleMs = 10000.0;

class DeflectSeen {
public:
    // True when this knock is new for `from`; false for a copy of one already applied (or an older one).
    bool Fresh(uint8_t from, uint16_t seq, double nowMs) {
        if (from > kMaxWillies) return false;
        Slot& s = slots_[from];
        if (s.seen && nowMs >= s.at && nowMs - s.at < kDeflectSeenIdleMs && int16_t(uint16_t(seq - s.seq)) <= 0) return false;
        s.seen = true; s.seq = seq; s.at = nowMs;
        return true;
    }
    void Reset(uint8_t from) { if (from <= kMaxWillies) slots_[from] = Slot{}; }
    void Clear() { slots_ = {}; }
private:
    struct Slot { bool seen = false; uint16_t seq = 0; double at = 0; };
    std::array<Slot, kMaxWillies + 1> slots_{};
};

}  // namespace hsm::sync
