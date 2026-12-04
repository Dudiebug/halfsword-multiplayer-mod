// Unit tests for hsm_pose_link.h: an owner's poses through the host to two clients, with packet loss, late and lost
// acknowledgements, a lease epoch change and a clock restart: every pose a client keeps is the exact message the owner made
// (key frame payload), most travel as deltas, and a missing baseline costs one dropped frame and a key frame, never a wrong pose.
// Run via implementation/shared/run_tests.sh pose_link.
#include "protocol/hsm_pose_link.h"
#include <cmath>
#include <cstdio>
#include <deque>
#include <algorithm>
#include <map>
#include <random>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;
using namespace hsm::sync;

// A fighter moving smoothly, one weapon (the codec's own tests cover the optional blocks).
static PoseFrame Frame(uint32_t ts, double t) {
    PoseFrame f{};
    f.tsMs = ts; f.stepUs = 16667;
    std::array<V3, kPoseBones> pos{};
    std::array<Q4, kPoseBones> rot{};
    pos[0] = V3{100.0 * t, 50.0 * std::sin(t), 95.0};
    for (int i = 0; i < kPoseBones; ++i) {
        const double a = 0.4 * std::sin(t * 2.0 + i) * 0.5;
        const Q4 lq = QuatNormalize(Q4{std::sin(a) * 0.6, std::sin(a) * 0.3, std::sin(a) * 0.74, std::cos(a)});
        if (i == 0) { rot[0] = lq; continue; }
        const int par = kPoseParent[i];
        rot[size_t(i)] = QuatNormalize(QuatMul(rot[size_t(par)], lq));
        pos[size_t(i)] = Vec3Add(pos[size_t(par)], QuatRotateVec(rot[size_t(par)], kPoseRefT[i]));
    }
    for (int i = 0; i < kPoseBones; ++i) {
        f.bones[size_t(i)].pos = pos[size_t(i)]; f.bones[size_t(i)].rot = rot[size_t(i)];
        if (kPoseHasBody[i]) f.bones[size_t(i)].vel = V3{100.0, 50.0 * std::cos(t), 0};
    }
    WeaponSample& w = f.weapons[0];
    w.present = true; w.classHash = WeaponClassHash("BP_Longsword_Tier3_C");
    w.pos = Vec3Add(pos[size_t(kBoneHandR)], V3{2, 1, 0}); w.rot = rot[size_t(kBoneHandR)];
    w.base = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 18})); w.tip = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 105}));
    return f;
}

static std::vector<uint8_t> PoseMessage(uint8_t entity, uint8_t epoch, const PoseFrame& f, PoseIdentitySender& ids, bool vitals) {
    PoseMsg m; m.entity = entity; m.epoch = epoch; m.rootX = 1; m.rootY = 2; m.rootZ = 3; m.yawDeg = 45;
    EncodePoseInto(f, m.pose, &ids);
    VitalsMsg v; v.entity = entity; v.epoch = epoch; v.health = 77;
    return Encode(m, vitals ? &v : nullptr);
}

struct Packet { double at; uint32_t to; uint32_t from; std::vector<uint8_t> bytes; };

// Peers: 1 = owner A, 2 = host H, 3 = client B, 4 = client C. A streams entity 2 to H; H relays it to B and C.
static void RunSession(double loss, double rttMs, bool deltasOn, uint64_t seed, bool epochChange, bool clockRestart) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> u(0, 1);
    PoseDeltaLink A, H, B, C;
    A.SetSendDeltas(deltasOn); H.SetSendDeltas(deltasOn);
    PoseDeltaLink* node[5] = {nullptr, &A, &H, &B, &C};
    std::deque<Packet> wire;
    auto send = [&](uint32_t from, uint32_t to, const std::vector<uint8_t>& b, double now) {
        if (u(rng) < loss) return;
        wire.push_back(Packet{now + rttMs / 2 + u(rng) * 8.0, to, from, b});
    };
    PoseIdentitySender ids;
    std::map<uint32_t, std::vector<uint8_t>> made;   // owner's message by stream time
    size_t kept[5] = {}, wrong = 0, missing = 0, relayed = 0;
    uint8_t epoch = 1;
    uint32_t clock = 10000;
    for (int i = 0; i < 1800; ++i) {   // 30 s at 60 Hz
        const double now = i * (1000.0 / 60.0);
        if (epochChange && i == 900) epoch = 2;
        if (clockRestart && i == 1200) clock = 50;
        clock += 17;
        const std::vector<uint8_t> msg = PoseMessage(2, epoch, Frame(clock, i / 60.0), ids, i % 4 == 0);
        made[clock * 4 + epoch] = msg;
        if (A.Prepare(msg)) send(1, 2, A.For(2, now), now);
        // Deliver what is due, in arrival order.
        std::sort(wire.begin(), wire.end(), [](const Packet& a, const Packet& b) { return a.at < b.at; });
        while (!wire.empty() && wire.front().at <= now) {
            Packet p = std::move(wire.front()); wire.pop_front();
            MsgType t; CHECK(PeekType(p.bytes.data(), p.bytes.size(), t));
            PoseDeltaLink& me = *node[p.to];
            if (t == MsgType::PoseAck) { PoseAckMsg a; CHECK(Decode(p.bytes.data(), p.bytes.size(), a)); me.OnAck(p.from, a, now); continue; }
            std::vector<uint8_t> key;
            const PoseDeltaLink::In r = me.Receive(p.from, p.bytes.data(), p.bytes.size(), now, key);
            if (r == PoseDeltaLink::In::Missing) { ++missing; continue; }
            CHECK(r == PoseDeltaLink::In::Key || r == PoseDeltaLink::In::Delta);
            PoseMsg m; PoseFrame f;
            CHECK(DecodePoseFrame(key.data(), key.size(), m, f));
            const auto it = made.find(f.tsMs * 4 + m.epoch);
            if (it == made.end() || it->second != key) ++wrong;
            ++kept[p.to];
            if (p.to == 2 && H.Prepare(key)) {   // the host relays to both clients, each its own payload
                send(2, 3, H.For(3, now), now);
                send(2, 4, H.For(4, now), now);
                ++relayed;
            }
        }
        for (uint32_t id = 1; id <= 4; ++id)
            node[id]->Acks(now, [&](uint32_t to, const std::vector<uint8_t>& b) { send(id, to, b, now); });
    }
    const auto& as = A.GetStats();
    const auto& hs = H.GetStats();
    const double deltaShare = double(as.deltaSent + hs.deltaSent) / double(std::max<uint64_t>(1, as.deltaSent + hs.deltaSent + as.keySent + hs.keySent));
    const double sent = double(as.keyBytesSent + as.deltaBytesSent + hs.keyBytesSent + hs.deltaBytesSent);
    const double asKeys = double(as.keyBytesSent + as.deltaKeyBytes + hs.keyBytesSent + hs.deltaKeyBytes);
    std::printf("pose_link: loss %.0f%% rtt %.0f ms deltas %d epoch %d restart %d: B kept %zu C kept %zu, %.0f%% deltas, bytes %.0f%% of key frames, %zu missing, %zu wrong\n",
                loss * 100, rttMs, deltasOn, epochChange, clockRestart, kept[3], kept[4], deltaShare * 100, 100.0 * sent / asKeys, missing, wrong);
    CHECK(wrong == 0);
    CHECK(kept[3] > size_t(1800 * (1 - loss) * (1 - loss) * 0.85) && kept[4] > size_t(1800 * (1 - loss) * (1 - loss) * 0.85));
    if (!deltasOn) CHECK(as.deltaSent == 0 && hs.deltaSent == 0 && missing == 0);
    else {
        CHECK(deltaShare > 0.8);
        CHECK(sent < 0.85 * asKeys);
        CHECK(missing < 1800 / 20);   // a lost baseline is rare: acknowledged frames were received
    }
    CHECK(relayed > 0);
}

static void TestAckCodec() {
    PoseAckMsg a;
    a.entries.push_back({2, 1, 12345});
    a.entries.push_back({31, 255, 0});
    const std::vector<uint8_t> b = Encode(a);
    PoseAckMsg back;
    CHECK(Decode(b.data(), b.size(), back) && back.entries.size() == 2 && back.entries[0].ts == 12345 && back.entries[1].entity == 31);
    std::vector<uint8_t> bad = b; bad[5] = 0;   // entity 0
    CHECK(!Decode(bad.data(), bad.size(), back));
    bad = b; bad.pop_back();
    CHECK(!Decode(bad.data(), bad.size(), back));
    bad = b; bad[4] = 0;   // count 0
    CHECK(!Decode(bad.data(), bad.size(), back));
    PoseAckMsg big; for (int i = 0; i < 40; ++i) big.entries.push_back({1, 0, 1});
    const std::vector<uint8_t> bb = Encode(big);
    CHECK(Decode(bb.data(), bb.size(), back) && back.entries.size() == kPoseAckMax);
}

// A stale acknowledgement (the receiver went quiet) and an ack of another epoch: the sender goes back to key frames.
static void TestStaleAck() {
    PoseDeltaLink s;
    PoseIdentitySender ids;
    const std::vector<uint8_t> m0 = PoseMessage(3, 1, Frame(1000, 0.0), ids, false), m1 = PoseMessage(3, 1, Frame(1017, 0.017), ids, false);
    CHECK(s.Prepare(m0));
    PoseAckMsg a; a.entries.push_back({3, 1, 1000});
    s.OnAck(7, a, 0);
    CHECK(s.Prepare(m1));
    CHECK(s.For(7, 10) != m1);                      // a delta against 1000
    CHECK(s.For(7, 10 + kPoseAckValidMs + 1) == m1); // the ack went stale
    CHECK(s.For(8, 10) == m1);                      // never acknowledged
    PoseAckMsg other; other.entries.push_back({3, 2, 1000});
    s.OnAck(7, other, 20);
    CHECK(s.For(7, 20) == m1);                      // another epoch
    std::vector<uint8_t> notPose = {1, 2, 3};
    CHECK(!s.Prepare(notPose) && s.For(7, 20).empty());
}

int main() {
    TestAckCodec();
    TestStaleAck();
    RunSession(0.0, 60, true, 1, false, false);
    RunSession(0.1, 100, true, 2, false, false);
    RunSession(0.3, 150, true, 3, false, false);
    RunSession(0.05, 80, true, 4, true, true);
    RunSession(0.1, 100, false, 5, false, false);
    if (g_fail) { std::printf("test_hsm_pose_link: %d failures\n", g_fail); return 1; }
    std::printf("test_hsm_pose_link: ok\n");
    return 0;
}
