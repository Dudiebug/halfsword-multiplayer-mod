// Unit tests for hsm_mesh_merge.h. Run via implementation/shared/run_tests.sh test_hsm_mesh_merge.
#include "combat/hsm_mesh_merge.h"
#include <array>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace hsm::combat;

int main() {
    constexpr size_t kParams = 0x40;   // sizeof(FSkeletalMeshMergeParams)
    {   // the game's own call: the copy is asked for, and nothing else in the parameters changes
        std::array<uint8_t, kParams> p;
        p.fill(0xA4);                  // bit 0 clear, so a write anywhere else shows
        CHECK(KeepVertexCopy(p.data()));
        for (size_t i = 0; i < p.size(); ++i) CHECK(p[i] == (i == 0x34 ? 0xA5 : 0xA4));
    }
    {   // bSkeletonBefore, the flag beside it, keeps its value either way
        std::array<uint8_t, kParams> p{};
        KeepVertexCopy(p.data());
        CHECK(p[0x34] == 1);
        p[0x34] = 2;
        CHECK(KeepVertexCopy(p.data()));
        CHECK(p[0x34] == 3);
    }
    {   // a merge that already keeps its copy is left as it is and not counted
        std::array<uint8_t, kParams> p{};
        p[0x34] = 1;
        CHECK(!KeepVertexCopy(p.data()));
        CHECK(p[0x34] == 1);
    }
    if (g_fail == 0) std::printf("test_hsm_mesh_merge: all passed\n");
    return g_fail ? 1 : 0;
}
