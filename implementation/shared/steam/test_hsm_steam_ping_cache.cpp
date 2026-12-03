// PingCache: asks once per refresh, keeps the last answer between asks, and stops asking a peer for a while after a slow
// answer (a 10 s freeze in the stats line was Steam answering slowly).
#include "steam/hsm_steam_ping_cache.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::steamping;

static void TestRefresh() {
    PingCache c;
    CHECK(c.Due(7, 0) && c.Last(7) == -1);
    CHECK(!c.Answer(7, 45, 0, 1));
    CHECK(!c.Due(7, kRefreshMs - 1) && c.Last(7) == 45);   // many reads in a second: one Steam call
    CHECK(c.Due(7, kRefreshMs));
    CHECK(c.Due(8, 10));                                    // another peer is its own entry
}

static void TestSlowAnswerBacksOff() {
    PingCache c;
    CHECK(c.Answer(7, 60, 1000, 10461));                    // the 10.5 s answer
    CHECK(c.Last(7) == 60 && c.SlowAnswers() == 1);
    CHECK(!c.Due(7, 1000 + kRefreshMs));                    // not asked again at the next stats line
    CHECK(!c.Due(7, 1000 + kBackoffMs - 1));
    CHECK(c.Due(7, 1000 + kBackoffMs));
    CHECK(!c.Answer(7, 62, 1000 + kBackoffMs, 2));          // fast again: back to the normal refresh
    CHECK(c.Due(7, 1000 + kBackoffMs + kRefreshMs));
    CHECK(!c.Answer(9, 50, 0, kSlowMs));                    // exactly the limit is not slow
}

static void TestRoutePause() {
    PingCache c;
    CHECK(!c.Paused(7, 0));
    c.Answer(7, 40, 0, 3);
    CHECK(!c.Paused(7, 10));                                // a fast answer does not pause the route query
    CHECK(c.Stalled(7, 100));                               // a slow route query: logged once...
    CHECK(!c.Stalled(7, 200));                              // ...not again while paused
    CHECK(c.Paused(7, 100 + kBackoffMs - 1) && !c.Due(7, 150));
    CHECK(!c.Paused(7, 200 + kBackoffMs) && c.Due(7, 200 + kBackoffMs));
    CHECK(c.Last(7) == 40);                                 // the ping kept its last value
}

static void TestForget() {
    PingCache c;
    c.Answer(7, 60, 0, 5000);
    c.Forget(7);
    CHECK(c.Due(7, 1) && c.Last(7) == -1);                  // a peer that left and came back is asked at once
}

int main() {
    TestRefresh();
    TestSlowAnswerBacksOff();
    TestRoutePause();
    TestForget();
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("steam ping cache: ok\n");
    return 0;
}
