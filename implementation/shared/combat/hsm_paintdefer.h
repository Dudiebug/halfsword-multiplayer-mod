// Deferred destroy of an armour piece the fighter's vertex-paint tasks may still read (the armour vertex-paint crash, T5).
// The game's Remove Armor / Set Up Armor starts a GetAllVertexColorsOnly task per worn piece and its completion callback
// destroys the piece; blood and wound paint tasks queued on the same skinned mesh then read freed vertex data on a worker
// thread. A piece the mod could not destroy yet is parked here: hidden, out of the fighter's armour list, and released once
// no task has referenced it for kPaintDeferQuietMs without a break (every look that finds it referenced, or cannot tell,
// restarts the clock). No time limit and no cap releases a piece early: one still referenced after kPaintDeferLateMs is
// reported once and stays parked, out of sight, until its tasks are done or its fighter goes.
// Time is passed in (milliseconds, any monotonic clock). Game thread only.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hsm::combat {

// A malformed list cannot be traversed or handed back to the engine for destruction.
// A valid list beyond the scan limit still belongs to the engine. Neither proves a mesh is idle.
enum class PaintListState { Malformed, Oversized, Ready };
inline PaintListState CheckPaintList(int32_t num, int32_t capacity, bool hasData) {
    if (num < 0 || num > capacity || (capacity > 0 && !hasData)) return PaintListState::Malformed;
    return num > (1 << 20) ? PaintListState::Oversized : PaintListState::Ready;
}

constexpr double kPaintDeferQuietMs = 100.0;
constexpr double kPaintDeferLateMs = 3000.0;

struct PaintRelease {
    uint64_t key = 0;
    double waitedMs = 0;
    bool stuck = false;   // not released: still referenced after kPaintDeferLateMs, reported once and kept
};

class PaintDefer {
public:
    // Parks key. False when it is already parked.
    bool Add(uint64_t key, double nowMs) {
        if (Has(key)) return false;
        e_.push_back({key, nowMs, kNone, false});
        return true;
    }
    bool Has(uint64_t key) const {
        for (const Entry& e : e_) if (e.key == key) return true;
        return false;
    }
    size_t Size() const { return e_.size(); }
    // One look at every parked piece: busy(key) says whether a task still references it (true when it cannot be told).
    // Appends those due to out, in the order they were parked, and forgets them; a stuck one is appended once and kept.
    template <class Busy>
    void Poll(double nowMs, Busy&& busy, std::vector<PaintRelease>& out) {
        std::vector<Entry> keep;
        for (Entry& e : e_) {
            if (busy(e.key)) e.freeSince = kNone;
            else if (e.freeSince == kNone) e.freeSince = nowMs;
            const double waited = nowMs - e.since;
            if (e.freeSince != kNone && nowMs - e.freeSince >= kPaintDeferQuietMs) { out.push_back({e.key, waited, false}); continue; }
            if (!e.stuck && waited >= kPaintDeferLateMs) { e.stuck = true; out.push_back({e.key, waited, true}); }
            keep.push_back(e);
        }
        e_.swap(keep);
    }
    void Drop(uint64_t key) {
        for (size_t i = 0; i < e_.size(); ++i) if (e_[i].key == key) { e_.erase(e_.begin() + long(i)); return; }
    }
    void Clear() { e_.clear(); }

private:
    static constexpr double kNone = -1e300;
    struct Entry { uint64_t key; double since; double freeSince; bool stuck; };
    std::vector<Entry> e_;
};

}  // namespace hsm::combat
