// When a fighter may be given paint or an armour change (the armour vertex-paint crash). An armour change rebuilds every
// piece the fighter wears, and each old and new piece starts a vertex-paint task on a worker thread.
//   * An armour change waits until the fighter's paint queue has been read idle at every look for kPaintQuietMs. Only an
//     idle read, or a lookup that finds no paint component, counts: a busy, unknown or unreadable queue starts the wait
//     over, and so does a pause in the looks, so an idle reading from before nobody was looking is never used.
//   * Making a change ends the quiet time: the next one on that fighter waits for its own.
//   * Nothing times out into being made or dropped. A change that waits long stays held, in the order it came, and is made
//     once the queue is quiet, so the fighter still ends up wearing what its owner reported.
//   * Blood and wound replays are dropped for kPaintBloodHoldMs after an armour change on that fighter (they start new tasks).
// Time is passed in (milliseconds, any monotonic clock). Game thread only.
#pragma once
#include "combat/hsm_fx.h"
#include "session/hsm_fighter_park.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace hsm::combat {

constexpr double kPaintQuietMs = 250.0;
constexpr double kPaintLookGapMs = 250.0;     // looks further apart than this do not make one unbroken quiet time
constexpr double kPaintBloodHoldMs = 1000.0;
constexpr double kArmourLateMs = 1500.0;      // a change held this long is reported once and stays held
constexpr size_t kArmourHeldMax = 256;        // changes held at once; past it a new one is refused, never made unsafely

class PaintGate {
public:
    // One look at the fighter's paint queue.
    void Observe(uint8_t entity, PaintQueueState state, double nowMs) {
        Entry& e = e_[entity];
        if (state != PaintQueueState::Idle && state != PaintQueueState::Absent) e.idleSince = kNone;
        else if (e.idleSince == kNone || nowMs - e.lookedAt > kPaintLookGapMs) e.idleSince = nowMs;
        e.lookedAt = nowMs;
    }
    // Read idle at every look for quietMs, the last look a recent one.
    bool Quiet(uint8_t entity, double nowMs, double quietMs = kPaintQuietMs) const {
        auto it = e_.find(entity);
        return it != e_.end() && it->second.idleSince != kNone && nowMs - it->second.lookedAt <= kPaintLookGapMs &&
               nowMs - it->second.idleSince >= quietMs;
    }
    void NoteArmour(uint8_t entity, double nowMs) { e_[entity].armourAt = nowMs; }   // a change is on its way
    // A change was made: its own tasks start now, so the idle looks before it say nothing about the next one.
    void NoteChanged(uint8_t entity, double nowMs) {
        e_[entity].armourAt = nowMs;
        e_[entity].idleSince = kNone;
    }
    // A blood or wound replay on this fighter should be dropped: an armour change within holdMs.
    bool BloodHeld(uint8_t entity, double nowMs, double holdMs = kPaintBloodHoldMs) const {
        auto it = e_.find(entity);
        return it != e_.end() && it->second.armourAt != kNone && nowMs - it->second.armourAt < holdMs;
    }
    void Forget(uint8_t entity) { e_.erase(entity); }

private:
    static constexpr double kNone = -1e300;
    struct Entry { double idleSince = kNone, lookedAt = kNone, armourAt = kNone; };
    std::map<uint8_t, Entry> e_;
};

// The armour changes waiting for their fighters' paint queues, in the order they came.
class ArmourHold {
public:
    // Every change waits here first. False: kArmourHeldMax are held already, so this one is refused.
    bool Push(const PaintFxMsg& m, double nowMs) {
        if (e_.size() >= kArmourHeldMax) return false;
        e_.push_back({m, nowMs, false});
        return true;
    }
    // Once a frame. look(m) reads the paint queue of the fighter m changes; one look per fighter. make(m, waitedMs) makes the
    // oldest change of each fighter whose queue is quiet, one change per quiet time; late(m, waitedMs, state) reports a
    // change once when it has waited kArmourLateMs. make may push new changes.
    template <class Look, class Make, class Late>
    void Tick(PaintGate& gate, double nowMs, Look&& look, Make&& make, Late&& late) {
        std::set<uint8_t> looked;
        for (size_t i = 0; i < e_.size();) {
            const uint8_t entity = e_[i].m.entity;
            if (!looked.insert(entity).second) { ++i; continue; }   // its oldest change has not been made, or was made just now
            const PaintQueueState state = look(e_[i].m);
            gate.Observe(entity, state, nowMs);
            const double waited = nowMs - e_[i].since;
            if (!gate.Quiet(entity, nowMs)) {
                if (!e_[i].late && waited >= kArmourLateMs) { e_[i].late = true; late(e_[i].m, waited, state); }
                ++i;
                continue;
            }
            const PaintFxMsg m = std::move(e_[i].m);
            e_.erase(e_.begin() + long(i));
            gate.NoteChanged(entity, nowMs);
            make(m, waited);
        }
    }
    bool Waiting(uint8_t entity) const {
        return std::any_of(e_.begin(), e_.end(), [entity](const Held& h) { return h.m.entity == entity; });
    }
    bool BlocksPaint(const PaintGate& gate, const PaintFxMsg& m, double nowMs) const {
        return (m.kind == FxKind::Blood || m.kind == FxKind::Wound) && (gate.BloodHeld(m.entity, nowMs) || Waiting(m.entity));
    }
    void Forget(uint8_t entity) {
        e_.erase(std::remove_if(e_.begin(), e_.end(), [entity](const Held& h) { return h.m.entity == entity; }), e_.end());
    }
    size_t Size() const { return e_.size(); }
    void Clear() { e_.clear(); }

private:
    struct Held { PaintFxMsg m; double since; bool late; };
    std::vector<Held> e_;
};

}  // namespace hsm::combat
