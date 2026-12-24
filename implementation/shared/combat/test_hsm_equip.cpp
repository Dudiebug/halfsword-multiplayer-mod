// Unit tests for hsm_equip.h. Run via implementation/shared/run_tests.sh test_hsm_equip.
//
// Wire layout is written out independently below (Wire()), in the order hsm_equip.h documents:
//   header(Equip) entity:u8 seq:u16 handR:u8 handL:u8 sheathed:u8
#include "combat/hsm_equip.h"
#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace hsm::combat;
using hsm::MsgType;

namespace {

EquipStateMsg State(uint8_t r, uint8_t l, uint8_t sheathed) {
    EquipStateMsg m;
    m.entity = 4; m.seq = 513; m.hand = {r, l}; m.sheathed = sheathed;
    return m;
}

std::vector<uint8_t> Wire(uint8_t entity, uint16_t seq, uint8_t r, uint8_t l, uint8_t sheathed, MsgType type = MsgType::Equip) {
    hsm::Writer w;
    w.header(type);
    w.u8(entity); w.u16(seq); w.u8(r); w.u8(l); w.u8(sheathed);
    return w.buf;
}

bool Dec(const std::vector<uint8_t>& b, EquipStateMsg& out) { return Decode(b.data(), b.size(), out); }
bool Dec(const std::vector<uint8_t>& b) { EquipStateMsg o; return Dec(b, o); }

void TestRoundTrip() {
    const EquipStateMsg ms[] = {State(1, 4, 0b10110), State(0, 0, 0), State(5, 3, 0b01011), State(3, 0, 0b11011)};
    for (const EquipStateMsg& m : ms) {
        std::vector<uint8_t> b = Encode(m);
        CHECK(b == Wire(m.entity, m.seq, m.hand[0], m.hand[1], m.sheathed));
        EquipStateMsg o;
        CHECK(Dec(b, o));
        CHECK(o.entity == m.entity && o.seq == m.seq && o.hand == m.hand && o.sheathed == m.sheathed);
    }
}

void TestFraming() {
    std::vector<uint8_t> b = Wire(4, 1, 1, 0, 0);
    CHECK(Dec(b));
    CHECK(!Dec(Wire(4, 1, 1, 0, 0, MsgType::PaintFx)));   // same body, another type: negative control
    std::vector<uint8_t> shortB(b.begin(), b.end() - 1);
    CHECK(!Dec(shortB));
    std::vector<uint8_t> longB = b; longB.push_back(0);
    CHECK(!Dec(longB));
    EquipStateMsg o;
    CHECK(!Decode(b.data(), 0, o));
}

void TestRanges() {
    CHECK(!Dec(Wire(0, 1, 0, 0, 0)));
    CHECK(Dec(Wire(1, 1, 0, 0, 0)));
    CHECK(Dec(Wire(uint8_t(hsm::kMaxWillies), 1, 0, 0, 0)));
    CHECK(!Dec(Wire(uint8_t(hsm::kMaxWillies + 1), 1, 0, 0, 0)));
    CHECK(Dec(Wire(2, 1, 5, 0, 0)));
    CHECK(!Dec(Wire(2, 1, 6, 0, 0)));                      // tokens are 0..5
    CHECK(Dec(Wire(2, 1, 0, 5, 0)));
    CHECK(!Dec(Wire(2, 1, 0, 6, 0)));
    CHECK(!Dec(Wire(2, 1, 2, 2, 0)));                      // one slot's weapon in both hands
    CHECK(Dec(Wire(2, 1, 2, 3, 0)));
    CHECK(Dec(Wire(2, 1, 0, 0, 31)));
    CHECK(!Dec(Wire(2, 1, 0, 0, 32)));                     // five slots
    CHECK(!Dec(Wire(2, 1, 1, 0, 0b00001)));                // drawn from slot 0 and still sheathed there
    CHECK(!Dec(Wire(2, 1, 0, 5, 0b10000)));
    CHECK(Dec(Wire(2, 1, 1, 5, 0b01110)));
    // A rejected decode leaves the output untouched.
    EquipStateMsg out = State(3, 0, 0b00001);
    CHECK(!Dec(Wire(2, 9, 6, 0, 0), out));
    CHECK(out.entity == 4 && out.seq == 513 && out.hand[0] == 3 && out.sheathed == 1);
}

bool Tok(const EquipStateMsg& m, uint8_t r, uint8_t l, uint8_t sheathed) { return m.hand[0] == r && m.hand[1] == l && m.sheathed == sheathed; }

void TestTracker() {
    int a, b, c, d, e, f;   // actor identities
    const std::array<bool, kEquipSlots> all{true, true, true, true, true};
    EquipTracker t;
    EquipSnapshot s;
    s.slots = {&a, &b, &c, &d, &e};
    s.constrained = all;
    EquipStateMsg m = t.Read(s);
    CHECK(Tok(m, 0, 0, 0b11111));
    CHECK(m.entity == 0 && m.seq == 0);
    // A draw of c (slot 2) into the right hand: grabbed while still sheathed (mid-draw: other, still sheathed) ...
    s.hands = {&c, nullptr};
    CHECK(Tok(t.Read(s), 0, 0, 0b11111));
    // ... then pulled out: constraint and slot variable gone, the tracker remembers where it came from.
    s.slots = {&a, &b, nullptr, &d, &e};
    s.constrained = {true, true, false, true, true};
    CHECK(Tok(t.Read(s), 3, 0, 0b11011));
    CHECK(Tok(t.Read(s), 3, 0, 0b11011));                  // stays so
    // d (slot 3) into the left hand the same way.
    s.hands = {&c, &d};
    s.slots = {&a, &b, nullptr, nullptr, &e};
    s.constrained = {true, true, false, false, true};
    CHECK(Tok(t.Read(s), 3, 4, 0b10011));
    // c put back into slot 2: sheathed again while still in hand (mid-sheathe: other), then let go.
    s.slots = {&a, &b, &c, nullptr, &e};
    s.constrained = {true, true, true, false, true};
    CHECK(Tok(t.Read(s), 0, 4, 0b10111));
    s.hands = {nullptr, &d};
    CHECK(Tok(t.Read(s), 0, 4, 0b10111));
    // ... and drawn again, this time into the left hand after d was dropped (d is nowhere: forgotten).
    s.hands = {nullptr, nullptr};
    CHECK(Tok(t.Read(s), 0, 0, 0b10111));
    s.hands = {&d, nullptr};                               // d picked up again: other
    CHECK(Tok(t.Read(s), 0, 0, 0b10111));
    s.hands = {&d, &c};
    s.slots = {&a, &b, nullptr, nullptr, &e};
    s.constrained = {true, true, false, false, true};
    CHECK(Tok(t.Read(s), 0, 3, 0b10011));
    // A slot refilled with another sheathed weapon is no longer the origin of what came out of it.
    s.slots = {&a, &b, &f, nullptr, &e};
    s.constrained = {true, true, true, false, true};
    CHECK(Tok(t.Read(s), 0, 0, 0b10111));
    s.slots = {&a, &b, nullptr, nullptr, &e};               // f taken out again: c stays other
    s.constrained = {true, true, false, false, true};
    CHECK(Tok(t.Read(s), 0, 0, 0b10011));

    // Without history: an actor in a slot variable without its constraint counts as drawn from it.
    EquipTracker u;
    s.hands = {&c, &d};
    s.slots = {&a, &b, &c, &d, &e};
    s.constrained = {true, true, true, false, true};
    CHECK(Tok(u.Read(s), 0, 4, 0b10111));
    // Something never sheathed (fists, a pickup) is other; an empty slot is not sheathed even with a constraint flag.
    EquipTracker v;
    s.hands = {&f, nullptr};
    s.slots = {&a, nullptr, &c, &d, &e};
    s.constrained = {true, true, true, true, false};
    CHECK(Tok(v.Read(s), 0, 0, 0b01101));
    // A null hand never matches a null slot.
    s.hands = {nullptr, nullptr};
    s.constrained = {true, false, true, true, true};
    CHECK(Tok(v.Read(s), 0, 0, 0b11101));
    // One weapon in both hands counts for the right.
    EquipTracker w;
    s.slots = {&a, &b, &c, &d, &e};
    s.constrained = all;
    w.Read(s);
    s.hands = {&e, &e};
    s.slots = {&a, &b, &c, &d, nullptr};
    s.constrained = {true, true, true, true, false};
    CHECK(Tok(w.Read(s), 5, 0, 0b01111));
    s.hands = {nullptr, &e};                               // the left hand alone
    CHECK(Tok(w.Read(s), 0, 5, 0b01111));
    // An actor sheathed in two slots counts as the lower one once drawn.
    EquipTracker x;
    s.hands = {nullptr, nullptr};
    s.slots = {&a, &e, &c, &d, &e};
    s.constrained = all;
    CHECK(Tok(x.Read(s), 0, 0, 0b11111));
    s.hands = {nullptr, &e};
    s.slots = {&a, nullptr, &c, &d, nullptr};
    s.constrained = {true, false, true, true, false};
    CHECK(Tok(x.Read(s), 0, 2, 0b01101));
    // Two hands never share a token: a drawn weapon's origin slot later shown (without constraint) holding another.
    EquipTracker y;
    s.hands = {nullptr, nullptr};
    s.slots = {&a, &b, &c, &d, &e};
    s.constrained = all;
    y.Read(s);
    s.hands = {&a, nullptr};
    s.slots = {nullptr, &b, &c, &d, &e};
    s.constrained = {false, true, true, true, true};
    CHECK(Tok(y.Read(s), 1, 0, 0b11110));
    s.hands = {&a, &f};
    s.slots = {&f, &b, &c, &d, &e};
    m = y.Read(s);
    CHECK(Tok(m, 1, 0, 0b11110));
    m.entity = 1;
    CHECK(Dec(Encode(m)));
    // Clear forgets every origin.
    s.hands = {nullptr, nullptr};
    s.slots = {&a, &b, &c, &d, &e};
    s.constrained = all;
    t.Read(s);
    t.Clear();
    s.hands = {nullptr, &c};
    s.slots = {&a, &b, nullptr, nullptr, &e};
    s.constrained = {true, true, false, false, true};
    CHECK(Tok(t.Read(s), 0, 0, 0b10011));
}

bool Is(const EquipStep& s, EquipStep::Kind k, int hand, int slot) { return s.kind == k && s.hand == hand && s.slot == slot; }
constexpr auto kSheathe = EquipStep::Kind::Sheathe;
constexpr auto kDraw = EquipStep::Kind::Draw;
const std::array<bool, kEquipSlots> kAll{true, true, true, true, true};

void TestPlan() {
    // Matching states: nothing to do.
    CHECK(PlanEquip(State(1, 4, 0b10110), State(1, 4, 0b10110), kAll).empty());
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11111), kAll).empty());
    // The owner drew slot R 2 into the right hand.
    std::vector<EquipStep> p = PlanEquip(State(2, 0, 0b11101), State(0, 0, 0b11111), kAll);
    CHECK(p.size() == 1 && Is(p[0], kDraw, 0, 1));
    // ... and the back slot into the left.
    p = PlanEquip(State(0, 3, 0b11011), State(0, 0, 0b11111), kAll);
    CHECK(p.size() == 1 && Is(p[0], kDraw, 1, 2));
    // The owner put it back.
    p = PlanEquip(State(0, 0, 0b11111), State(2, 0, 0b11101), kAll);
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 1));
    // Hand empty on the owner but the slot not sheathed (dropped): the stand-in keeps it for the prop path.
    CHECK(PlanEquip(State(0, 0, 0b11101), State(2, 0, 0b11101), kAll).empty());
    // A swap: sheathe the old one first, then draw the new one; right hand before left.
    p = PlanEquip(State(4, 1, 0b00110), State(1, 4, 0b00110), kAll);
    CHECK(p.empty());   // both drawn, but the owner sheathed neither: no Sheathe, and each Draw finds the other hand holding it
    p = PlanEquip(State(3, 2, 0b11001), State(2, 3, 0b11001), kAll);
    CHECK(p.empty());
    p = PlanEquip(State(5, 2, 0b00101), State(1, 3, 0b11010), kAll);
    CHECK(p.size() == 4);
    CHECK(p.size() == 4 && Is(p[0], kSheathe, 0, 0) && Is(p[1], kSheathe, 1, 2) && Is(p[2], kDraw, 0, 4) && Is(p[3], kDraw, 1, 1));
    // Draw needs the stand-in to have that slot's actor.
    std::array<bool, kEquipSlots> noR2 = kAll; noR2[1] = false;
    CHECK(PlanEquip(State(2, 0, 0b11101), State(0, 0, 0b11101), noR2).empty());
    p = PlanEquip(State(2, 4, 0b10101), State(0, 0, 0b11101), noR2);
    CHECK(p.size() == 1 && Is(p[0], kDraw, 1, 3));
    // Sheathe needs the owner to have it sheathed; the stand-in's own sheathed bits do not matter.
    p = PlanEquip(State(0, 0, 0b00001), State(1, 0, 0b11110), kAll);
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 0));
    // The owner holds something else (other) in that hand and has slot 0 sheathed: put back, no draw.
    p = PlanEquip(State(0, 0, 0b00001), State(1, 0, 0), kAll);
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 0));
    // Left hand Sheathe.
    p = PlanEquip(State(0, 0, 0b10000), State(0, 5, 0), kAll);
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 1, 4));
}

void TestReach() {
    // Create Sheath Constraint R takes R 1, R 2 and Back; L takes L 1, L 2 and Back (Weapon_Slots_Enum).
    const bool right[kEquipSlots] = {true, true, true, false, false};
    const bool left[kEquipSlots] = {false, false, true, true, true};
    for (int k = 0; k < kEquipSlots; ++k) {
        CHECK(HandReachesSlot(0, k) == right[k]);
        CHECK(HandReachesSlot(1, k) == left[k]);
    }
    CHECK(!HandReachesSlot(0, -1) && !HandReachesSlot(1, -1));
    CHECK(!HandReachesSlot(0, kEquipSlots) && !HandReachesSlot(1, kEquipSlots));
    CHECK(!HandReachesSlot(2, 2) && !HandReachesSlot(-1, 2));
}

// The owner's pose shows a class in an empty hand of the stand-in, token other: a draw still on its way when a slot the
// owner shows sheathed holds a weapon of that class on the stand-in -- any slot, whichever hand: a hand draws from every
// slot (PlanEquip's Draw has no reach). Test 5: the right hand drew from L 1 ("drew into hand R slot 3"); the reach
// rule took that for a pickup and the hand went for the nearest loose weapon of the class.
void TestMayBeDraw() {
    constexpr uint32_t kSword = 0x5304D001u, kAxe = 0x41E0A11Eu;
    for (int k = 0; k < kEquipSlots; ++k) {
        std::array<uint32_t, kEquipSlots> slots{};
        slots[size_t(k)] = kSword;
        CHECK(MayBeDrawFrom(uint8_t(1u << k), slots, kSword));       // every slot, R 1 to L 2
        CHECK(!MayBeDrawFrom(uint8_t(1u << k), slots, kAxe));        // another class
        CHECK(!MayBeDrawFrom(uint8_t(0x1F & ~(1u << k)), slots, kSword));   // the owner shows that slot drawn
        CHECK(!MayBeDrawFrom(uint8_t(1u << k), {}, kSword));         // the stand-in's slot is empty
    }
    std::array<uint32_t, kEquipSlots> mixed{kAxe, 0, kAxe, kSword, 0};
    CHECK(MayBeDrawFrom(0x08, mixed, kSword));                       // test 5: L 1
    CHECK(!MayBeDrawFrom(0x05, mixed, kSword));
    CHECK(MayBeDrawFrom(0x05, mixed, kAxe));
    CHECK(!MayBeDrawFrom(0x1F, mixed, 0));                           // no class: never (an empty slot is 0 too)
    CHECK(!MayBeDrawFrom(0x00, mixed, kSword));
}

EquipHints Stale(bool r, bool l) { EquipHints h; h.staleHeld = {r, l}; return h; }

void TestPlanStale() {
    // The owner sheathed a weapon it never drew from a slot (one it started with, a pickup) into R 1; the stand-in's
    // copy is still in its right hand (token other), its R 1 is empty, and the owner's pose no longer shows it there.
    std::array<bool, kEquipSlots> noR1 = kAll; noR1[0] = false;
    std::vector<EquipStep> p = PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11110), noR1, Stale(true, false));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 0));
    // Without the hint nothing changes (as before): the pose still shows it in hand, or nobody knows.
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11110), noR1).empty());
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11110), noR1, Stale(false, false)).empty());
    // The left hand is stale instead: it cannot reach R 1.
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11110), noR1, Stale(false, true)).empty());
    // The stand-in's R 1 already holds something: nowhere to put it.
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11111), kAll, Stale(true, false)).empty());
    // The owner has R 1 empty: it did not sheathe it there.
    CHECK(PlanEquip(State(0, 0, 0b11110), State(0, 0, 0b11110), noR1, Stale(true, false)).empty());
    // Then drew R 2 into the same hand: the stale weapon goes first, then the draw.
    p = PlanEquip(State(2, 0, 0b11101), State(0, 0, 0b11110), noR1, Stale(true, false));
    CHECK(p.size() == 2 && Is(p[0], kSheathe, 0, 0) && Is(p[1], kDraw, 0, 1));
    // The left hand into L 2 (and only it: the right is not stale).
    std::array<bool, kEquipSlots> noL2 = kAll; noL2[4] = false;
    p = PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b01111), noL2, Stale(false, true));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 1, 4));
    // Ambiguous, nothing done: both hands stale and the Back slot (both reach it) the only candidate ...
    std::array<bool, kEquipSlots> noBack = kAll; noBack[2] = false;
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11011), noBack, Stale(true, true)).empty());
    // ... or one hand stale and two slots it reaches newly sheathed.
    std::array<bool, kEquipSlots> noR = kAll; noR[0] = noR[1] = false;
    CHECK(PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b11100), noR, Stale(true, false)).empty());
    // Two stale hands with one slot each that only that hand reaches: each goes home.
    std::array<bool, kEquipSlots> noR1L1 = kAll; noR1L1[0] = noR1L1[3] = false;
    p = PlanEquip(State(0, 0, 0b11111), State(0, 0, 0b10110), noR1L1, Stale(true, true));
    CHECK(p.size() == 2 && Is(p[0], kSheathe, 0, 0) && Is(p[1], kSheathe, 1, 3));
    // A hand drawn from a slot (its token) is the plain Sheathe's business, whatever the hint says.
    std::array<bool, kEquipSlots> noR2 = kAll; noR2[1] = false;
    p = PlanEquip(State(0, 0, 0b11111), State(2, 0, 0b11101), noR2, Stale(true, false));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 1));
    // ... even with a slot the drawn hand could take (its token says what it holds).
    std::array<bool, kEquipSlots> noR1R2 = kAll; noR1R2[0] = noR1R2[1] = false;
    p = PlanEquip(State(0, 0, 0b11111), State(2, 0, 0b11100), noR1R2, Stale(true, false));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 1));
    // A slot whose weapon the stand-in's other hand drew is that hand's to fill, never the stale hand's.
    p = PlanEquip(State(0, 0, 0b11111), State(0, 3, 0b11011), noBack, Stale(true, false));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 1, 2));
    p = PlanEquip(State(0, 0, 0b11111), State(3, 0, 0b11011), noBack, Stale(false, true));
    CHECK(p.size() == 1 && Is(p[0], kSheathe, 0, 2));
    // Order: plain Sheathes, then stale ones, then Draws.
    std::array<bool, kEquipSlots> mix = {false, true, true, true, false};
    p = PlanEquip(State(0, 4, 0b10111), State(0, 5, 0b01110), mix, Stale(true, false));
    CHECK(p.size() == 3 && Is(p[0], kSheathe, 1, 4) && Is(p[1], kSheathe, 0, 0) && Is(p[2], kDraw, 1, 3));
}

void TestSender() {
    EquipSender s;
    EquipStateMsg a = State(1, 0, 0b11110);
    CHECK(s.Due(a, 1000));                          // first
    CHECK(!s.Due(a, 1001));
    CHECK(!s.Due(a, 1000 + kEquipResendMs - 1));
    CHECK(s.Due(a, 1000 + kEquipResendMs));         // periodic resend
    CHECK(!s.Due(a, 1000 + kEquipResendMs + 1));
    EquipStateMsg b = a; b.hand[1] = 4;
    CHECK(s.Due(b, 3001));                          // changed
    CHECK(!s.Due(b, 3002));
    EquipStateMsg c = b; c.sheathed = 0b10110;
    CHECK(s.Due(c, 3003));
    EquipStateMsg d = c; d.hand[0] = 0;
    CHECK(s.Due(d, 3004));
    EquipStateMsg e = d; e.seq = 9;
    CHECK(!s.Due(e, 3005));                         // seq alone is not a change
    EquipStateMsg other = d; other.entity = 5;
    CHECK(s.Due(other, 3006));                      // per fighter
    CHECK(!s.Due(d, 3007));
    s.Forget(4);
    CHECK(s.Due(d, 3008));                          // forgotten: first again
    CHECK(!s.Due(other, 3009));                     // 5 kept
}

// SlotAnchorPlan: the sheath slots of a stand-in the client anchors to its body.
void TestSlotAnchor() {
    int w[kEquipSlots], extra, other;   // distinct actor identities: the five slot weapons and two loose ones
    const std::array<const void*, kEquipSlots> filled = {&w[0], &w[1], &w[2], &w[3], &w[4]};
    const std::array<bool, kEquipSlots> live = {true, true, true, true, true};
    const std::array<const void*, 2> bare = {nullptr, nullptr};

    // every slot filled with a live constraint and both hands empty: all five are anchored
    const std::array<bool, kEquipSlots> all = SlotAnchorPlan(filled, live, bare);
    for (int k = 0; k < kEquipSlots; ++k) CHECK(all[size_t(k)]);

    // an empty slot is skipped, whatever its constraint says (hands full of other weapons, so no hand is null either)
    const std::array<const void*, 2> others = {&extra, &other};
    for (int k = 0; k < kEquipSlots; ++k) {
        std::array<const void*, kEquipSlots> s = filled;
        s[size_t(k)] = nullptr;
        for (const auto& hands : {bare, others}) {
            const std::array<bool, kEquipSlots> p = SlotAnchorPlan(s, live, hands);
            for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
        }
    }

    // a dead constraint is skipped, the others stay
    for (int k = 0; k < kEquipSlots; ++k) {
        std::array<bool, kEquipSlots> l = live;
        l[size_t(k)] = false;
        const std::array<bool, kEquipSlots> p = SlotAnchorPlan(filled, l, others);
        for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
    }

    // NEGATIVE CONTROL: a slot whose weapon is in a hand is never anchored (a draw grabs it while the slot variable
    // still holds it), whichever hand and whichever slot; the other slots are unaffected
    for (int k = 0; k < kEquipSlots; ++k)
        for (int hand = 0; hand < 2; ++hand) {
            std::array<const void*, 2> held = {&extra, &other};
            held[size_t(hand)] = &w[k];
            const std::array<bool, kEquipSlots> p = SlotAnchorPlan(filled, live, held);
            for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
        }
    // both hands on slot weapons (a two-handed move): both slots skipped
    const std::array<const void*, 2> both = {&w[0], &w[4]};
    const std::array<bool, kEquipSlots> pb = SlotAnchorPlan(filled, live, both);
    CHECK(!pb[0] && pb[1] && pb[2] && pb[3] && !pb[4]);
    // one weapon in both hands (and one slot) stays one skip
    const std::array<const void*, 2> twice = {&w[2], &w[2]};
    const std::array<bool, kEquipSlots> pt = SlotAnchorPlan(filled, live, twice);
    CHECK(pt[0] && pt[1] && !pt[2] && pt[3] && pt[4]);
    // a held weapon that is in no slot changes nothing
    CHECK(SlotAnchorPlan(filled, live, others) == all);

    // nothing filled, nothing dead-or-alive to anchor
    const std::array<bool, kEquipSlots> nothing{};
    CHECK(SlotAnchorPlan({}, live, others) == nothing);
    CHECK(SlotAnchorPlan({}, live, bare) == nothing);
    // everything dead: nothing
    CHECK(SlotAnchorPlan(filled, {}, others) == nothing);
}

// SlotPlacePlan: the sheath slots whose weapon waits for its constraint, kept at its socket meanwhile.
void TestSlotPlace() {
    int w[kEquipSlots], extra, other;
    const std::array<const void*, kEquipSlots> filled = {&w[0], &w[1], &w[2], &w[3], &w[4]};
    const std::array<bool, kEquipSlots> dead{};
    const std::array<bool, kEquipSlots> live = {true, true, true, true, true};
    const std::array<const void*, 2> bare = {nullptr, nullptr};
    const std::array<const void*, 2> others = {&extra, &other};
    const std::array<bool, kEquipSlots> nothing{};

    // every slot filled and no constraint made yet: all five are placed, whatever the hands hold elsewhere
    for (const auto& hands : {bare, others}) {
        const std::array<bool, kEquipSlots> p = SlotPlacePlan(filled, dead, hands);
        for (int k = 0; k < kEquipSlots; ++k) CHECK(p[size_t(k)]);
    }
    // NEGATIVE CONTROL: a live constraint holds the weapon already; that slot is not placed, the others are
    for (int k = 0; k < kEquipSlots; ++k) {
        std::array<bool, kEquipSlots> l = dead;
        l[size_t(k)] = true;
        const std::array<bool, kEquipSlots> p = SlotPlacePlan(filled, l, others);
        for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
    }
    CHECK(SlotPlacePlan(filled, live, bare) == nothing);
    // an empty slot is never placed, empty hands or full
    for (const auto& hands : {bare, others})
        for (int k = 0; k < kEquipSlots; ++k) {
            std::array<const void*, kEquipSlots> s = filled;
            s[size_t(k)] = nullptr;
            const std::array<bool, kEquipSlots> p = SlotPlacePlan(s, dead, hands);
            for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
        }
    CHECK(SlotPlacePlan({}, dead, bare) == nothing);
    // a weapon in a hand (a draw grabs it while the slot still names it) is never placed, whichever hand
    for (int k = 0; k < kEquipSlots; ++k)
        for (int hand = 0; hand < 2; ++hand) {
            std::array<const void*, 2> held = {&extra, &other};
            held[size_t(hand)] = &w[k];
            const std::array<bool, kEquipSlots> p = SlotPlacePlan(filled, dead, held);
            for (int j = 0; j < kEquipSlots; ++j) CHECK(p[size_t(j)] == (j != k));
        }
    // one weapon named by two slots is placed at the first only (it cannot sit at two sockets)
    std::array<const void*, kEquipSlots> twice = filled;
    twice[3] = &w[1];
    const std::array<bool, kEquipSlots> pt = SlotPlacePlan(twice, dead, bare);
    CHECK(pt[0] && pt[1] && pt[2] && !pt[3] && pt[4]);
    twice[4] = &w[0];
    const std::array<bool, kEquipSlots> pt2 = SlotPlacePlan(twice, dead, bare);
    CHECK(pt2[0] && pt2[1] && pt2[2] && !pt2[3] && !pt2[4]);
    // ... and a later slot's live constraint does not stop the first from being placed
    std::array<bool, kEquipSlots> laterLive = dead;
    laterLive[3] = true;
    const std::array<bool, kEquipSlots> pt3 = SlotPlacePlan(twice, laterLive, bare);
    CHECK(pt3[1] && !pt3[3]);
}

}  // namespace

// Sheathed weapons hang as the game hangs them (Willie_BP.cpp:7022): 75% up the shaft, at the root for grips 5 and 6.
static void TestSheathHang() {
    CHECK(SheathHang(100.0, 0) == 75.0 && SheathHang(80.0, 4) == 60.0 && SheathHang(80.0, 7) == 60.0);
    CHECK(SheathHang(100.0, 5) == 0.0 && SheathHang(100.0, 6) == 0.0);
    CHECK(SheathHang(0.0, 0) == 0.0 && SheathHang(-3.0, 0) == 0.0 && SheathHang(NAN, 0) == 0.0 && SheathHang(INFINITY, 0) == 0.0);
    auto near = [](const std::array<double, 3>& a, double x, double y, double z) {
        return std::fabs(a[0] - x) < 1e-9 && std::fabs(a[1] - y) < 1e-9 && std::fabs(a[2] - z) < 1e-9;
    };
    CHECK(near(HangRoot({10, 20, 30}, {0, 0, 0, 1}, 60), 10, 20, -30));        // upright: straight below the socket
    const double h = std::sqrt(0.5);
    CHECK(near(HangRoot({0, 0, 0}, {h, 0, 0, h}, 10), 0, 10, 0));              // +90 deg about X: the shaft is -Y
    CHECK(near(HangRoot({0, 0, 0}, {0, h, 0, h}, 10), -10, 0, 0));             // +90 deg about Y: the shaft is +X
    CHECK(near(HangRoot({0, 0, 0}, {0, 0, h, h}, 10), 0, 0, -10));             // about Z: the shaft stays +Z
    CHECK(near(HangRoot({1, 2, 3}, {1, 0, 0, 0}, 5), 1, 2, 8));                // upside down
    CHECK(near(HangRoot({1, 2, 3}, {0.5, 0.5, 0.5, 0.5}, 4), -3, 2, 3));       // a turn about (1,1,1): the shaft is +X
    CHECK(near(HangRoot({1, 2, 3}, {0.3, -0.1, 0.7, 0.640312}, 0), 1, 2, 3));  // no hang: the socket itself
}

// The bug: a sheathed weapon (in a slot variable) was taken for one the hand dropped.
static void TestLeftHandIntoSlot() {
    int a = 0, b = 0;
    std::array<const void*, kEquipSlots> slots{};
    CHECK(!LeftHandIntoSlot(&a, slots));
    CHECK(!LeftHandIntoSlot(nullptr, slots));   // empty slots are not "nothing went into a slot"
    for (int k = 0; k < kEquipSlots; ++k) {
        slots = {};
        slots[size_t(k)] = &a;
        CHECK(LeftHandIntoSlot(&a, slots));
        CHECK(!LeftHandIntoSlot(&b, slots));
    }
}

int main() {
    CHECK(SheathedOwn(true, false, true) && SheathedOwn(false, true, false) && !SheathedOwn(false, false, false) && !SheathedOwn(false, true, true));
    TestSheathHang();
    TestLeftHandIntoSlot();
    TestRoundTrip();
    TestFraming();
    TestRanges();
    TestTracker();
    TestPlan();
    TestReach();
    TestMayBeDraw();
    TestPlanStale();
    TestSender();
    TestSlotAnchor();
    TestSlotPlace();
    if (g_fail) { std::printf("test_hsm_equip: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_equip: ok\n");
    return 0;
}
