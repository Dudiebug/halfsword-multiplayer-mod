#include "session/hsm_paint_census.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    hsm::PaintCounterHistory history;
    CHECK(history.Sample(0) == "id counter 0, drops 0");
    CHECK(history.Sample(99999) == "id counter 99999, drops 0");
    CHECK(history.Sample(1) == "id counter 1, drops 1 (99999->1)");
    CHECK(history.Sample(1) == "id counter 1, drops 1 (99999->1)");
    CHECK(history.Sample(73) == "id counter 73, drops 1 (99999->1)");
    CHECK(history.Sample(-1) == "id counter ?, drops 1 (99999->1)");
    CHECK(history.Sample(4) == "id counter 4, drops 1 (99999->1)");
    CHECK(history.Sample(100000) == "id counter ?, drops 1 (99999->1)");
    CHECK(history.Sample(2) == "id counter 2, drops 1 (99999->1)");
    CHECK(history.Sample(0) == "id counter 0, drops 1 (99999->1)");
    CHECK(history.Sample(99880) == "id counter 99880, drops 1 (99999->1)");
    CHECK(history.Sample(95) == "id counter 95, drops 2 (99880->95)");
    history = {};  // queue replaced
    CHECK(history.Sample(3) == "id counter 3, drops 0");
    if (!g_fail) std::puts("test_hsm_paint_census: ok");
    return g_fail ? 1 : 0;
}
