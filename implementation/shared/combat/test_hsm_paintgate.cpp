// Unit tests for hsm_paintgate.h (fake clock). Run via implementation/shared/run_tests.sh test_hsm_paintgate.
#include "combat/hsm_paintgate.h"
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace hsm;
using namespace hsm::combat;

namespace {
constexpr PaintQueueState kIdle = PaintQueueState::Idle, kBusy = PaintQueueState::Busy;

PaintFxMsg Slot(uint8_t entity, int slot, bool strip = false) {
    PaintFxMsg m;
    m.entity = entity;
    m.kind = FxKind::Armor;
    m.rate = slot;
    m.extraVelocity = strip;
    return m;
}

// Runs the hold at 50 looks a second and notes what it made ("entity:slot@ms") and reported as late.
struct Bench {
    PaintGate gate;
    ArmourHold hold;
    PaintQueueState state[8] = {kIdle, kIdle, kIdle, kIdle, kIdle, kIdle, kIdle, kIdle};
    std::vector<std::string> made, late;
    int looks = 0;
    double now = 0;
    static std::string Name(const PaintFxMsg& m, double at) {
        return std::to_string(m.entity) + ":" + std::to_string(int(m.rate)) + "@" + std::to_string(int(at));
    }
    void Run(double untilMs, double stepMs = 20) {
        for (; now <= untilMs; now += stepMs)
            hold.Tick(gate, now, [&](const PaintFxMsg& m) { ++looks; return state[m.entity]; },
                      [&](const PaintFxMsg& m, double) { made.push_back(Name(m, now)); },
                      [&](const PaintFxMsg& m, double waited, PaintQueueState) { late.push_back(Name(m, waited)); });
    }
};
}  // namespace

int main() {
    {   // never observed: not quiet
        PaintGate g;
        CHECK(!g.Quiet(1, 10000));
    }
    {   // idle must last the full quiet time
        PaintGate g;
        g.Observe(1, kIdle, 1000);
        CHECK(!g.Quiet(1, 1000));
        CHECK(!g.Quiet(1, 1249));
        CHECK(g.Quiet(1, 1250));
        g.Observe(1, kIdle, 1240);   // a later idle look does not restart the clock
        CHECK(g.Quiet(1, 1250));
    }
    {   // one busy look breaks it: negative control for "idle at one instant"
        PaintGate g;
        g.Observe(1, kIdle, 1000);
        g.Observe(1, kBusy, 1200);
        CHECK(!g.Quiet(1, 1300));
        g.Observe(1, kIdle, 1400);
        CHECK(!g.Quiet(1, 1649));
        CHECK(g.Quiet(1, 1650));
    }
    {   // only an idle read or a missing paint component counts; everything the mod cannot read is as good as busy
        for (PaintQueueState s : {kBusy, PaintQueueState::Unknown, PaintQueueState::Unavailable}) {
            PaintGate g;
            for (double t = 0; t <= 5000; t += 50) g.Observe(1, s, t);
            CHECK(!g.Quiet(1, 5000));
            g.Observe(2, kIdle, 0);
            g.Observe(2, s, 100);      // and it breaks an idle time that had begun
            g.Observe(2, kIdle, 200);
            CHECK(!g.Quiet(2, 300));
        }
        PaintGate g;
        g.Observe(1, PaintQueueState::Absent, 0);
        CHECK(g.Quiet(1, 250));
    }
    {   // stale idle evidence: idle long ago, nobody looked since. One new idle look is not a quiet time
        PaintGate g;
        g.Observe(1, kIdle, 0);
        g.Observe(1, kIdle, 200);
        CHECK(!g.Quiet(1, 10000));     // no recent look at all
        g.Observe(1, kIdle, 10000);
        CHECK(!g.Quiet(1, 10000));     // the first look after the pause starts over
        CHECK(!g.Quiet(1, 10249));
        CHECK(g.Quiet(1, 10250));
    }
    {   // the pause that breaks it: just over kPaintLookGapMs, not at it
        PaintGate g;
        g.Observe(1, kIdle, 0);
        g.Observe(1, kIdle, kPaintLookGapMs);
        CHECK(g.Quiet(1, kPaintLookGapMs));
        PaintGate h;
        h.Observe(1, kIdle, 0);
        h.Observe(1, kIdle, kPaintLookGapMs + 1);
        CHECK(!h.Quiet(1, kPaintLookGapMs + 1));
    }
    {   // a change ends the quiet time and starts the blood hold
        PaintGate g;
        g.Observe(1, kIdle, 0);
        g.Observe(1, kIdle, 250);
        CHECK(g.Quiet(1, 250));
        g.NoteChanged(1, 250);
        CHECK(!g.Quiet(1, 250));
        CHECK(g.BloodHeld(1, 1249) && !g.BloodHeld(1, 1250));
        g.Observe(1, kIdle, 260);
        CHECK(!g.Quiet(1, 509));
        CHECK(g.Quiet(1, 510));
    }
    {   // per fighter
        PaintGate g;
        g.Observe(1, kIdle, 0);
        g.Observe(2, kBusy, 0);
        CHECK(g.Quiet(1, 250));
        CHECK(!g.Quiet(2, 250));
    }
    {   // blood hold after an armour change
        PaintGate g;
        CHECK(!g.BloodHeld(1, 0));
        g.NoteArmour(1, 5000);
        CHECK(g.BloodHeld(1, 5000));
        CHECK(g.BloodHeld(1, 5999));
        CHECK(!g.BloodHeld(1, 6000));
        CHECK(!g.BloodHeld(2, 5000));
        g.NoteArmour(1, 5900);   // a second change extends it
        CHECK(g.BloodHeld(1, 6500));
    }
    {   // A wound waits for busy paint flags. Armour arrives before its retry.
        Bench b;
        PaintFxMsg wound;
        wound.entity = 1;
        wound.kind = FxKind::Wound;
        CHECK(!b.hold.BlocksPaint(b.gate, wound, 0));
        b.gate.NoteArmour(1, 10);
        CHECK(b.hold.Push(Slot(1, 3), 10));
        b.state[1] = kBusy;
        b.now = 10;
        b.Run(1010, 10);
        CHECK(!b.gate.BloodHeld(1, 1010) && b.hold.BlocksPaint(b.gate, wound, 1010));
        b.state[1] = kIdle;
        b.Run(1270, 10);
        CHECK(!b.hold.Waiting(1) && b.hold.BlocksPaint(b.gate, wound, 1270));
        CHECK(!b.hold.BlocksPaint(b.gate, wound, 2270));
        wound.entity = 2;
        CHECK(!b.hold.BlocksPaint(b.gate, wound, 1270));
    }
    {   // forget
        PaintGate g;
        g.NoteArmour(1, 0);
        g.Observe(1, kIdle, 0);
        g.Forget(1);
        CHECK(!g.BloodHeld(1, 1));
        CHECK(!g.Quiet(1, 200));
    }
    {   // a change on an idle fighter still waits for its own quiet time
        Bench b;
        b.hold.Push(Slot(1, 3), 0);
        CHECK(b.hold.Waiting(1) && !b.hold.Waiting(2));
        b.Run(240);
        CHECK(b.made.empty());
        b.Run(1000);
        CHECK(b.made == std::vector<std::string>{"1:3@260"});
        CHECK(b.hold.Size() == 0 && !b.hold.Waiting(1) && b.late.empty());
    }
    {   // several changes on one fighter: in order, each after a quiet time of its own, never two in one look
        Bench b;
        for (int slot = 1; slot <= 3; ++slot) b.hold.Push(Slot(1, slot), 0);
        b.Run(2000);
        CHECK((b.made == std::vector<std::string>{"1:1@260", "1:2@540", "1:3@820"}));
    }
    {   // a change that starts tasks of its own holds the next one back until they are done
        Bench b;
        b.hold.Push(Slot(1, 1), 0);
        b.hold.Push(Slot(1, 2), 0);
        b.Run(260);
        CHECK(b.made.size() == 1);
        b.state[1] = kBusy;
        b.Run(900);
        CHECK(b.made.size() == 1);
        b.state[1] = kIdle;
        b.Run(2000);
        CHECK((b.made == std::vector<std::string>{"1:1@260", "1:2@1180"}));
    }
    {   // fighters do not wait for each other, and each queue is read once a look
        Bench b;
        b.state[1] = kBusy;
        b.hold.Push(Slot(1, 1), 0);
        b.hold.Push(Slot(1, 2), 0);
        b.hold.Push(Slot(2, 5), 0);
        b.Run(0);
        CHECK(b.looks == 2);
        b.Run(400);
        CHECK(b.made == std::vector<std::string>{"2:5@260"});
        CHECK(b.hold.Waiting(1) && b.hold.Size() == 2);
    }
    {   // a queue that stays busy, unknown or unreadable: nothing is made and nothing is lost, however long it takes
        for (PaintQueueState s : {kBusy, PaintQueueState::Unknown, PaintQueueState::Unavailable}) {
            Bench b;
            b.state[1] = s;
            b.hold.Push(Slot(1, 1), 0);
            b.hold.Push(Slot(1, 2, true), 0);    // a strip request is kept as well
            b.Run(60000);
            CHECK(b.made.empty() && b.hold.Size() == 2);
            CHECK(b.late == std::vector<std::string>{"1:1@1500"});   // reported once, at the bound
            b.state[1] = kIdle;
            b.Run(62000);
            CHECK(b.made.size() == 2 && b.hold.Size() == 0);
            CHECK(b.made[0].rfind("1:1@", 0) == 0 && b.made[1].rfind("1:2@", 0) == 0);
        }
    }
    {   // full: the new change is refused, nothing already held is touched or made early
        Bench b;
        b.state[1] = kBusy;
        for (size_t i = 0; i < kArmourHeldMax; ++i) CHECK(b.hold.Push(Slot(1, int(i % 10)), 0));
        CHECK(!b.hold.Push(Slot(2, 7), 0));
        CHECK(b.hold.Size() == kArmourHeldMax && !b.hold.Waiting(2));
        b.Run(1000);
        CHECK(b.made.empty());
    }
    {   // making a change may bring new ones (the strip's own report); they wait their turn
        PaintGate g;
        ArmourHold h;
        std::vector<int> made;
        h.Push(Slot(1, 1), 0);
        h.Push(Slot(2, 9), 0);
        for (double t = 0; t <= 700; t += 20)
            h.Tick(g, t, [](const PaintFxMsg&) { return kIdle; },
                   [&](const PaintFxMsg& m, double) { made.push_back(int(m.rate)); if (m.rate == 1) h.Push(Slot(1, 2), t); },
                   [](const PaintFxMsg&, double, PaintQueueState) {});
        CHECK((made == std::vector<int>{1, 9, 2}));
    }
    {   // Forget and Clear
        ArmourHold h;
        h.Push(Slot(1, 1), 0);
        h.Push(Slot(2, 1), 0);
        h.Push(Slot(1, 2), 0);
        h.Forget(1);
        CHECK(h.Size() == 1 && h.Waiting(2) && !h.Waiting(1));
        h.Clear();
        CHECK(h.Size() == 0);
    }
    if (g_fail == 0) std::printf("test_hsm_paintgate: all passed\n");
    return g_fail ? 1 : 0;
}
