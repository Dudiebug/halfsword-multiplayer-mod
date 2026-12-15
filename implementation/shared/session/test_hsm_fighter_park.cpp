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
        CHECK(ParkTick(true, true, 901, kPaintParkMaxMs, 0, busy) == P::TimedOut);     // the hard cap
        CHECK(ParkTick(true, true, 300, kParkMaxMs + 2000, 0, idle) == P::TimedOut);   // idle at last: destroyed that frame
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
    // The hair's time cap holds even before it has settled (a frame that took seconds); the paint plugin is asked from then.
    {
        asked = 0;
        CHECK(ParkTick(true, true, 1, kParkMaxMs - 1, 0, idle) == P::Wait);
        CHECK(asked == 0);
        CHECK(ParkTick(true, true, 1, kParkMaxMs, 0, busy) == P::Wait);
        CHECK(ParkTick(true, true, 1, kParkMaxMs + 500, 0, idle) == P::TimedOut);
        CHECK(asked == 2);
        CHECK(ParkTick(true, true, 1, kPaintParkMaxMs, 0, busy) == P::TimedOut);
        CHECK(asked == 2);                                                             // the hard cap does not ask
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
        CHECK(ParkTick(true, true, 1, kPaintParkMaxMs, hide, busy) == P::TimedOut);  // the cap still holds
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
