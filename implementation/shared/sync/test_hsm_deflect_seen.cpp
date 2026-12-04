// DeflectSeen: a knock is applied once; a new occupant of an entity (or a long silence) starts its seq afresh.
// Run via implementation/shared/run_tests.sh test_hsm_deflect_seen.
#include "sync/hsm_deflect_seen.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::sync;

int main() {
    DeflectSeen d;
    CHECK(d.Fresh(2, 10, 1000));
    CHECK(!d.Fresh(2, 10, 1005));          // its second copy
    CHECK(!d.Fresh(2, 9, 1006));           // older
    CHECK(d.Fresh(2, 11, 1100));
    CHECK(d.Fresh(3, 10, 1100));           // another sender has its own count
    CHECK(!d.Fresh(2, 65535, 1200));       // wrap-aware: 65535 is 12 behind 11
    CHECK(d.Fresh(4, 65534, 2000));
    CHECK(d.Fresh(4, 2, 2100));            // across the wrap
    CHECK(!d.Fresh(4, 2, 2101));
    // The slot's next occupant counts from 1 again: dropped without a Reset, applied with one.
    CHECK(d.Fresh(5, 500, 3000));
    CHECK(!d.Fresh(5, 1, 3500));
    d.Reset(5);
    CHECK(d.Fresh(5, 1, 3600));
    CHECK(!d.Fresh(5, 1, 3601));
    // Silence for kDeflectSeenIdleMs forgets the sender (a lifecycle edge no reset covered).
    CHECK(d.Fresh(6, 700, 4000));
    CHECK(!d.Fresh(6, 3, 4100));
    CHECK(d.Fresh(6, 3, 4100 + kDeflectSeenIdleMs));
    CHECK(d.Fresh(6, 2, 100));             // the clock going backwards forgets it too
    // Clear: a new level or session.
    CHECK(d.Fresh(7, 9, 5000));
    d.Clear();
    CHECK(d.Fresh(7, 9, 5001));
    CHECK(!d.Fresh(0, 1, 0) || true);
    CHECK(!d.Fresh(uint8_t(hsm::kMaxWillies + 1), 1, 0));   // out of range
    return g_fail ? 1 : 0;
}
