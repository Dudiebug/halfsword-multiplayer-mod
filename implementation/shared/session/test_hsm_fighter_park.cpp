// When a fighter the mod destroys is really destroyed (session/hsm_fighter_park.h).
#include "session/hsm_fighter_park.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;
using P = ParkStep;

int main() {
    int asked = 0;
    auto idle = [&] { ++asked; return false; };
    auto busy = [&] { ++asked; return true; };

    // Crash family 2: the hair simulation went off and the groom was destroyed in the same call. With hair_settle a
    // fighter with hair is parked, and destroyed only after kHairSettleTicks frames, the paint plugin idle.
    {
        CHECK(ParkOnDestroy(true, true, false));
        asked = 0;
        for (int t = 1; t < kHairSettleTicks; ++t) CHECK(ParkTick(true, true, t, t * 16.0, 0, idle) == P::Wait);
        CHECK(asked == 0);                                                           // the paint plugin is not asked yet
        CHECK(ParkTick(true, true, kHairSettleTicks, kHairSettleTicks * 16.0, 0, idle) == P::Done);
        CHECK(asked == 1);
        CHECK(ParkTick(true, true, kHairSettleTicks + 1, 100, 0, idle) == P::Done);
    }
    // Settled hair, paint still queued: it waits for the plugin as before.
    {
        CHECK(ParkTick(true, true, kHairSettleTicks, 70, 0, busy) == P::Wait);
        CHECK(ParkTick(true, true, 100, kParkMaxMs - 1, 0, busy) == P::Wait);
        CHECK(ParkTick(true, true, 101, kParkMaxMs, 0, busy) == P::Wait);              // crash family E1: past kParkMaxMs too
        CHECK(ParkTick(true, true, 900, kPaintParkMaxMs - 1, 0, busy) == P::Wait);
        CHECK(ParkTick(true, true, 901, kPaintParkMaxMs, 0, busy) == P::Quarantine);   // the bound never frees a busy mesh
        CHECK(ParkTick(true, true, 902, kPaintParkMaxMs + 16, 0, idle) == P::TimedOut); // idle terminal read is safe
    }
    // A historical busy reading does not decide the terminal result: the later idle reading is what makes release safe.
    {
        int reads = 0;
        auto busyThenIdle = [&] {
            ++reads;
            return reads == 1 ? PaintQueueState::Busy : PaintQueueState::Idle;
        };
        CHECK(ParkTick(true, true, kHairSettleTicks, 70, 0, busyThenIdle) == P::Wait);
        CHECK(ParkTick(true, true, kHairSettleTicks + 1, kParkMaxMs + 100, 0, busyThenIdle) == P::TimedOut);
        CHECK(reads == 2);
    }
    // hair_settle=0: as in 0.8.2-beta1. Destroyed at once unless the paint plugin has a task queued.
    {
        CHECK(!ParkOnDestroy(false, true, false));
        CHECK(ParkOnDestroy(false, true, true));
        CHECK(ParkTick(false, true, 1, 16, 0, idle) == P::Done);
        CHECK(ParkTick(false, true, 1, 16, 0, busy) == P::Wait);
    }
    // No hair (a bald fighter, or the stand-in gore already destroyed it): no wait for it.
    {
        CHECK(!ParkOnDestroy(true, false, false));
        CHECK(ParkOnDestroy(true, false, true));
        CHECK(ParkTick(true, false, 1, 16, 0, idle) == P::Done);
        CHECK(ParkTick(true, false, 1, 16, 0, busy) == P::Wait);
    }
    // A long first frame cannot skip the minimum hair and settle ticks. The queue is not read until those stages finish.
    {
        asked = 0;
        CHECK(ParkTick(true, true, 1, kParkMaxMs - 1, 0, idle) == P::Wait);
        CHECK(asked == 0);
        CHECK(ParkTick(true, true, 1, kParkMaxMs, 0, busy) == P::Wait);
        CHECK(ParkTick(true, true, 1, kPaintParkMaxMs, 0, idle) == P::Wait);
        CHECK(asked == 0);                                                             // no cap bypasses hair settle
        CHECK(ParkTick(true, true, kHairSettleTicks, kPaintParkMaxMs, 0, idle) == P::TimedOut);
        CHECK(asked == 1);                                                             // the first terminal queue read is idle
    }

    // Unknown is not idle. It stays parked at the cap and can be released after a later confirmed idle read.
    {
        int reads = 0;
        auto unknown = [&] { ++reads; return PaintQueueState::Unknown; };
        auto laterIdle = [&] { ++reads; return PaintQueueState::Idle; };
        CHECK(ParkOnDestroy(false, false, PaintQueueState::Unknown));
        CHECK(ParkTick(false, false, 1, kPaintParkMaxMs, 0, unknown) == P::Quarantine);
        CHECK(reads == 1);
        CHECK(ParkTick(false, false, 2, kPaintParkMaxMs + 16, 0, laterIdle) == P::TimedOut);
        CHECK(reads == 2);
    }
    // Missing reflection is a quarantine condition, not an idle reading. The adapter stops retrying that path after the first
    // quarantine, because no call can make it safe to release the mesh.
    {
        CHECK(ParkOnDestroy(false, false, PaintQueueState::Unavailable));
        CHECK(ParkTick(false, false, 1, 16, 0, [] { return PaintQueueState::Unavailable; }) == P::Quarantine);
    }
    // A successful component lookup can prove that this fighter has no paint queue. A failed lookup remains unknown.
    {
        CHECK(!ParkOnDestroy(false, false, PaintQueueState::Absent));
        CHECK(ParkTick(false, false, 1, kPaintParkMaxMs, 0, [] { return PaintQueueState::Absent; }) == P::TimedOut);
    }

    // hair_hide_first: hidden kHairHideTicks frames, the simulation off on that frame, the destroy kHairSettleTicks later.
    {
        CHECK(HairHideTicks(true, true) == kHairHideTicks);
        CHECK(HairHideTicks(false, true) == 0 && HairHideTicks(true, false) == 0);   // off, or no groom: as before
        const int hide = kHairHideTicks;
        for (int t = 1; t < hide; ++t) CHECK(!HairSimOffDue(hide, false, t));
        CHECK(HairSimOffDue(hide, false, hide));
        CHECK(!HairSimOffDue(hide, true, hide + 1));                                   // once only
        CHECK(!HairSimOffDue(0, false, 5));                                            // hair_hide_first=0: DestroyFighter did it
        asked = 0;
        for (int t = 1; t < hide + kHairSettleTicks; ++t) CHECK(ParkTick(true, true, t, t * 16.0, hide, idle) == P::Wait);
        CHECK(asked == 0);
        CHECK(ParkTick(true, true, hide + kHairSettleTicks, 100, hide, idle) == P::Done);
        CHECK(ParkTick(true, true, 1, kPaintParkMaxMs, hide, busy) == P::Wait);       // minimum settle still holds
        CHECK(ParkTick(true, false, 1, 16, 0, idle) == P::Done);                       // no groom: nothing to wait for
    }

    // hair_pause_first: paused at the park, the simulation off kHairPauseTicks frames later, the destroy kHairSettleTicks
    // after that. No simulation found to pause, or the switch off: hidden first as in 0.9.1.
    {
        CHECK(HairOffTicks(true, true, true, 1) == kHairPauseTicks);
        CHECK(HairOffTicks(true, true, true, 2) == kHairPauseTicks);
        CHECK(HairOffTicks(true, true, true, 0) == kHairHideTicks);                   // nothing paused: as 0.9.1
        CHECK(HairOffTicks(true, false, true, 1) == kHairHideTicks);                  // hair_pause_first=0: as 0.9.1
        CHECK(HairOffTicks(false, true, true, 1) == 0);                               // hair_hide_first=0: off at once
        CHECK(HairOffTicks(true, true, false, 1) == 0);                               // no groom
        CHECK(kHairPauseTicks >= 2);                                                   // the render thread is up to a frame or two behind
        const int off = HairOffTicks(true, true, true, 1);
        for (int t = 1; t < off; ++t) CHECK(!HairSimOffDue(off, false, t));
        CHECK(HairSimOffDue(off, false, off));
        asked = 0;
        for (int t = 1; t < off + kHairSettleTicks; ++t) CHECK(ParkTick(true, true, t, t * 16.0, off, idle) == P::Wait);
        CHECK(asked == 0);
        CHECK(ParkTick(true, true, off + kHairSettleTicks, 150, off, idle) == P::Done);
        CHECK(off + kHairSettleTicks < 60);                                            // well inside kParkMaxMs at 20+ fps
    }

    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_fighter_park: ok\n");
    return 0;
}
