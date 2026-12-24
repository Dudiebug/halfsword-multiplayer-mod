#include "sync/hsm_joint_limits.h"
#include <cstdio>
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::sync;

int main() {
    const JointLimits l{{1, 0, 2}, {45, 45, 0}};
    JointLimits o = OpenedLimits(l, 25);
    CHECK(o.angle[0] == 70 && o.angle[1] == 45 && o.angle[2] == 0 && o.motion == l.motion);   // free and locked keep theirs
    CHECK(OpenedLimits({{1, 1, 1}, {170, 179.5, 10}}, 25).angle[0] == 179);
    CHECK(OpenedLimits({{1, 1, 1}, {170, 179.5, 10}}, 25).angle[1] == 179.5);                 // never narrower
    LimitMemory m;
    CHECK(!m.Have() && m.Plan(l, 25, o) && o.angle[0] == 70 && m.Have() && m.Base().angle[0] == 45);
    JointLimits read = o, w;
    CHECK(!m.Plan(read, 25, w));                       // its own come back: left alone
    read.angle[0] = 70.4; CHECK(!m.Plan(read, 25, w)); // as the engine rounds them
    read.angle[0] = 30; CHECK(m.Plan(read, 25, w) && w.angle[0] == 55 && m.Base().angle[0] == 30);   // the game set new ones
    read = w; read.motion[0] = 0; CHECK(!m.Plan(read, 25, w));                                       // the joint was freed
    LimitMemory z;
    CHECK(!z.Plan({{0, 2, 0}, {0, 0, 0}}, 25, w) && !z.Have());
    CHECK(!z.Plan(l, 0, w) && !z.Have());
    if (g_fail) { std::printf("test_hsm_joint_limits: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_joint_limits: ok\n");
    return 0;
}
