// Spectating while dead: which living fighter the camera follows, and how that choice moves as fighters die or
// leave. Game-independent and unit-tested; the client's gameplay layer points the camera at the result.
#pragma once
#include "match/hsm_match.h"   // kNoTeam
#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace hsm {

class SpectateCycler {
public:
    struct Candidate { uint8_t entity = 0; int8_t team = kNoTeam; bool alive = true; };

    // Rebuilds the cycle from the current roster. The spectator (`self`) is never a candidate, and neither are dead
    // fighters. Living teammates come first, then every other living fighter; each group is ordered by entity id.
    // Teammates are only teammates when both sides have a team, so with no team everyone else is in the second group.
    // The target stays while it lives. When it dies or leaves the roster the camera moves to the entry that followed
    // it in the cycle, wrapping to the first; with nobody left alive the target is cleared.
    void Refresh(uint8_t self, int8_t selfTeam, const std::vector<Candidate>& roster);

    std::optional<uint8_t> Target() const;
    std::optional<uint8_t> Next();   // forward through the cycle, wrapping
    std::optional<uint8_t> Prev();   // backward through the cycle, wrapping

private:
    struct Entry { int group = 1; uint8_t entity = 0; };   // group 0: living teammate, 1: other living fighter
    static bool Before(const Entry& a, const Entry& b) { return a.group != b.group ? a.group < b.group : a.entity < b.entity; }
    std::optional<uint8_t> Step(bool forward);

    std::vector<Entry> order_;                     // sorted by Before, one entry per entity
    std::optional<Entry> target_;                  // always an element of order_ when order_ is not empty
};

inline void SpectateCycler::Refresh(uint8_t self, int8_t selfTeam, const std::vector<Candidate>& roster) {
    std::vector<Entry> live;
    for (const Candidate& c : roster) {
        if (!c.alive || c.entity == self) continue;
        bool mate = selfTeam != kNoTeam && c.team == selfTeam;
        live.push_back({mate ? 0 : 1, c.entity});
    }
    // One entry per entity: a duplicate keeps the lower group (the teammate reading) so the choice does not depend on order.
    std::sort(live.begin(), live.end(), [](const Entry& a, const Entry& b) {
        return a.entity != b.entity ? a.entity < b.entity : a.group < b.group;
    });
    live.erase(std::unique(live.begin(), live.end(), [](const Entry& a, const Entry& b) { return a.entity == b.entity; }), live.end());
    std::sort(live.begin(), live.end(), Before);
    order_ = std::move(live);

    if (order_.empty()) { target_.reset(); return; }
    if (target_) {
        auto same = std::find_if(order_.begin(), order_.end(), [&](const Entry& e) { return e.entity == target_->entity; });
        if (same != order_.end()) { target_ = *same; return; }   // still here: keep following it, whatever moved
        // Gone: the first entry after where it sat, wrapping to the front.
        auto after = std::upper_bound(order_.begin(), order_.end(), *target_, Before);
        target_ = after != order_.end() ? *after : order_.front();
        return;
    }
    target_ = order_.front();
}

inline std::optional<uint8_t> SpectateCycler::Target() const {
    if (!target_) return std::nullopt;
    return target_->entity;
}

inline std::optional<uint8_t> SpectateCycler::Step(bool forward) {
    if (order_.empty()) { target_.reset(); return std::nullopt; }
    size_t n = order_.size(), at = 0;
    if (target_) {
        for (size_t i = 0; i < n; ++i) if (order_[i].entity == target_->entity) { at = i; break; }
    }
    at = forward ? (at + 1) % n : (at + n - 1) % n;
    target_ = order_[at];
    return target_->entity;
}

inline std::optional<uint8_t> SpectateCycler::Next() { return Step(true); }
inline std::optional<uint8_t> SpectateCycler::Prev() { return Step(false); }

// A client's view of whether a fighter lives is the host's roster entry (MatchInfo::fighters[].alive), not its own
// stand-in guesses; a fighter not on the roster is not alive. `alive` is that entry's flag, or nullptr when absent.
inline bool ClientAlive(const bool* alive) { return alive ? *alive : false; }

// The host: a fighter waiting in the respawn queue has a dead body still lying around, so it is not a target.
inline bool HostAlive(bool matchAlive, bool respawnQueued) { return matchAlive && !respawnQueued; }

// Whether to (re)apply SetViewTarget: on a new target, and again every `everyMs` so a camera the game reset
// (a respawn, a level event) comes back to the fighter being watched. lastApplyMs wraps like NowMs().
inline bool ShouldApplyView(int target, int lastTarget, uint32_t lastApplyMs, uint32_t nowMs, uint32_t everyMs = 500) {
    return target != lastTarget || uint32_t(nowMs - lastApplyMs) >= everyMs;
}

// The entity selected by the roster and the entity whose camera handoff actually succeeded are separate states.
// An actor can disappear between those two steps (most often during the first frames after a death), so callers keep
// the desired entity while invalidating the applied state and retry when a fresh actor arrives. This is deliberately
// independent of UObject pointers and is unit-tested as the camera handoff's lifetime policy.
class SpectateHandoff {
public:
    void Reset() {
        wanted_ = applied_ = 0;
        appliedAtMs_ = 0;
        active_ = false;
    }

    void Want(uint8_t entity) {
        if (wanted_ == entity) return;
        wanted_ = entity;
        active_ = false;
        applied_ = 0;
        appliedAtMs_ = 0;
    }

    uint8_t wanted() const { return wanted_; }
    uint8_t applied() const { return applied_; }
    bool active() const { return active_; }

    // A replaced or destroyed actor invalidates the handoff even if the entity id did not change. The camera must be
    // applied again once that entity has a valid actor.
    void Invalidate() {
        active_ = false;
        applied_ = 0;
        appliedAtMs_ = 0;
    }

    bool NeedsApply(uint8_t entity, uint32_t nowMs, uint32_t everyMs = 500) const {
        if (!entity || entity != wanted_) return false;
        return !active_ || applied_ != entity || uint32_t(nowMs - appliedAtMs_) >= everyMs;
    }

    void Applied(uint8_t entity, uint32_t nowMs) {
        if (!entity) return;
        wanted_ = entity;
        applied_ = entity;
        appliedAtMs_ = nowMs;
        active_ = true;
    }

private:
    uint8_t wanted_ = 0;
    uint8_t applied_ = 0;
    uint32_t appliedAtMs_ = 0;
    bool active_ = false;
};

}  // namespace hsm
