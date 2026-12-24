// Unit tests for hsm_death_feedback.h. Run via implementation/shared/run_tests.sh test_hsm_death_feedback.
#include "session/hsm_death_feedback.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void TestStockLoopsOnly() {
    CHECK(hsm::death::IsStockLoop("Throat_Gurgling_Cue"));
    CHECK(hsm::death::IsStockLoop("heavy_exertion_Cue"));
    CHECK(hsm::death::IsStockLoop("throat_gurgling_cue"));
    CHECK(!hsm::death::IsStockLoop("Death_Throat_Cue"));
    CHECK(!hsm::death::IsStockLoop("Dying_Pain_Cue"));
    CHECK(!hsm::death::IsStockLoop(""));
}

int main() {
    TestStockLoopsOnly();
    return g_fail;
}
