// When a fighter the mod destroys is really destroyed (Adapter::DestroyFighter, TickDeferredDestroys), pure part.
// Two things can still be reading a fighter the mod is about to destroy:
// - the vertex-paint plugin's queued task on its mesh (0.8.0-pre7, #72): wait until the plugin is idle;
// - Niagara's hair-strands data interface on a worker thread (crash family 2, exe+0x4DF1614): the game turns the hair
//   simulation off and destroys the groom later, but the mod turned it off and destroyed the groom and the fighter in the
//   same call, so a tick already under way read the freed groom. With hair_settle the simulation goes off at once and
//   the fighter (hidden, no collision) is destroyed kHairSettleTicks frames later.
// The ordered hair-off and settle stages always complete. kParkMaxMs is a soft bound after those stages; a paint queue without
// a confirmed safe result enters quarantine at kPaintParkMaxMs.
// paint_park_long (crash family E1, exe+0x4A872B7, reading 0x18): through 0.9.3-beta1 a fighter was destroyed at kParkMaxMs even
// with paint tasks still queued on its mesh, and the plugin then ran a queued task on the freed mesh (#72 again). A hidden,
// collision-free fighter costs little, so it now waits for the plugin far longer, and is destroyed at once when it is idle.
// hair_hide_first (0.9.1): in the 0.8.3-0.9.0 reports, 10 of the 12 exe+0x4DF161E / +0x4DF1614 crashes (a render-thread
// Niagara hair read of freed data) come 0-34 ms after the mod's own hair-simulation-off call, before any destroy. With it
// the fighter is hidden first and the simulation goes off kHairHideTicks frames later, so no hair tick queued for the
// frame it was still shown can still be reading it; the groom and the fighter go kHairSettleTicks frames after that.
// hair_pause_first (0.9.3): hiding does not stop Niagara's hair simulation, and the 0.9.1-0.9.3-beta1 crashes still come
// 3-103 ms after the (now delayed) simulation-off call. With it the groom's Niagara simulations are paused at the hide and
// the simulation goes off kHairPauseTicks frames later, once no hair tick or render-thread read started before the pause
// can still be running; the groom and the fighter go kHairSettleTicks frames after that.
#pragma once
#include <cstdint>

namespace hsm {

constexpr int kHairSettleTicks = 4;     // frames between the hair simulation going off and the destroy
constexpr int kHairHideTicks = 3;       // hair_hide_first: frames the fighter is hidden before its hair simulation goes off
constexpr int kHairPauseTicks = 4;      // hair_pause_first: frames the hair simulation is paused before it goes off
constexpr double kParkMaxMs = 3000;     // after hair settles, an idle/absent queue may finish at this bound
constexpr double kPaintParkMaxMs = 20000;   // crash family E1: busy/unknown queues enter quarantine at this bound

// A queue read can be unknown after a failed call, unavailable when reflection is missing, absent when a successful component
// lookup finds none, idle, or busy. Treat unknown and unavailable differently from an idle queue: destroying a mesh before a
// successful idle or absent result has the same lifetime risk as destroying it while the queue is busy.
enum class PaintQueueState : uint8_t { Unknown, Unavailable, Absent, Idle, Busy };

inline const char* PaintQueueStateName(PaintQueueState state) {
    switch (state) {
        case PaintQueueState::Unavailable: return "unavailable";
        case PaintQueueState::Absent: return "absent";
        case PaintQueueState::Idle: return "idle";
        case PaintQueueState::Busy: return "busy";
        case PaintQueueState::Unknown: return "unknown";
    }
    return "unknown";
}

// At DestroyFighter: park the fighter (true) or destroy it now (false). hasHair: it has a live groom component.
inline bool ParkOnDestroy(bool hairSettle, bool hasHair, bool paintQueued) {
    return paintQueued || (hairSettle && hasHair);
}

// A queue is safe to release after a successful idle read or a successful component lookup that proves this fighter has no
// paint component. Unknown is deliberately conservative and keeps the fighter parked until a later read proves it is safe.
inline bool ParkOnDestroy(bool hairSettle, bool hasHair, PaintQueueState paint) {
    return (paint != PaintQueueState::Idle && paint != PaintQueueState::Absent) || (hairSettle && hasHair);
}

// Frames to hold the simulation off after the park began: kHairHideTicks with hair_hide_first and a groom, else 0 (at once).
inline int HairHideTicks(bool hairHideFirst, bool hasHair) { return hairHideFirst && hasHair ? kHairHideTicks : 0; }

// With hair_pause_first as well: kHairPauseTicks when the hair simulation was paused at the park (pausedSims > 0), else as
// HairHideTicks (no Niagara simulation found to pause: hidden first as in 0.9.1).
inline int HairOffTicks(bool hairHideFirst, bool hairPauseFirst, bool hasHair, int pausedSims) {
    if (!hairHideFirst || !hasHair) return 0;
    return hairPauseFirst && pausedSims > 0 ? kHairPauseTicks : kHairHideTicks;
}

// Once a frame per parked fighter with hair: true on the frame the simulation goes off (and only if it is not off yet).
// hideTicks is HairHideTicks; ticks counts frames since the park (1 on the first call).
inline bool HairSimOffDue(int hideTicks, bool alreadyOff, int ticks) { return hideTicks > 0 && !alreadyOff && ticks >= hideTicks; }

enum class ParkStep : uint8_t {
    Wait,        // keep it parked this frame
    Done,        // destroy it now: the paint plugin is idle and the hair has settled
    TimedOut,    // destroy it now: the paint plugin was read idle after a time bound and the hair has settled
    Quarantine,  // cleanup cannot establish an idle queue: keep it hidden and poll until cleanup is safe
};

// Once a frame per parked fighter. ticks: frames since it was parked (1 on the first call); waitedMs: time since then;
// hideTicks: HairHideTicks (the simulation goes off that many frames in, and the settle count starts there).
// paintQueued is only asked once the hair has settled (it is a call into the game). The callback may return PaintQueueState.
// A bool remains accepted for old callers, where false means idle and true means busy.
inline PaintQueueState PaintQueueStateOf(PaintQueueState state) { return state; }
inline PaintQueueState PaintQueueStateOf(bool queued) { return queued ? PaintQueueState::Busy : PaintQueueState::Idle; }

template <class PaintQueued>
ParkStep ParkTick(bool hairSettle, bool hasHair, int ticks, double waitedMs, int hideTicks, PaintQueued&& paintQueued) {
    const bool hairWait = hairSettle && hasHair && ticks < hideTicks + kHairSettleTicks;
    // The frame and hair bounds are secondary to the minimum ordered hair-off and settle stages. A long engine stall must not
    // turn the first deferred tick into a destroy.
    if (hairWait) return ParkStep::Wait;
    const PaintQueueState state = PaintQueueStateOf(paintQueued());
    if (state == PaintQueueState::Unavailable) {
        // Missing reflection cannot be made safe by waiting. The adapter moves the hidden fighter to quarantine and stops
        // retrying this unavailable path.
        return ParkStep::Quarantine;
    }
    if (state == PaintQueueState::Unknown || state == PaintQueueState::Busy) {
        // Crash family E1: an unknown or busy queue cannot time out into freeing its mesh. Quarantine is the bounded fallback;
        // the adapter keeps the fighter hidden and polls again until a confirmed idle read arrives.
        return waitedMs >= kPaintParkMaxMs ? ParkStep::Quarantine : ParkStep::Wait;
    }
    return waitedMs >= kParkMaxMs ? ParkStep::TimedOut : ParkStep::Done;
}

}  // namespace hsm
