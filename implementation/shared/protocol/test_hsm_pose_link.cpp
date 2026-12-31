// Unit tests for hsm_pose_link.h: an owner's poses through the host to two clients, with packet loss, late and lost
// acknowledgements, a lease epoch change and a clock restart: every pose a client keeps is the exact message the owner made
// (key frame payload), most travel as deltas, and a missing baseline costs one dropped frame and a key frame, never a wrong pose.
// Run via implementation/shared/run_tests.sh pose_link.
#include "protocol/hsm_pose_link.h"
#include "sync/hsm_handoff.h"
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
    EncodePoseInto(f, m.pose, ids.ForEpoch(epoch));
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

static void TestAdmission() {
    PoseDeltaLink r;
    PoseIdentitySender ids;
    const auto msg = PoseMessage(2, 4, Frame(1000, 1), ids, true);
    std::vector<uint8_t> key;
    PoseMsg m; VitalsMsg v;
    unsigned calls = 0;
    auto receive = [&](const std::vector<uint8_t>& bytes, uint8_t epoch) {
        return r.ReceiveIf(7, bytes.data(), bytes.size(), 100, key, m, v, [&](const PoseMsg& p) {
            ++calls;
            return p.entity == 2 && p.epoch == epoch;
        });
    };
    auto bad = msg;
    bad.pop_back();
    CHECK(receive(bad, 4) == PoseDeltaLink::In::Bad && calls == 0);
    CHECK(receive(msg, 3) == PoseDeltaLink::In::Bad && calls == 1 && key.empty());
    r.Acks(100, [](uint32_t, const auto&) { CHECK(false); });
    CHECK(receive(msg, 4) == PoseDeltaLink::In::Key && key == msg && v.entity == 2 && v.epoch == 4 && v.health == 77);
    const auto bare = PoseMessage(2, 4, Frame(1017, 1.017), ids, false);
    CHECK(receive(bare, 4) == PoseDeltaLink::In::Key && key == bare && v.entity == 0);
}

// Reliable hand-off arrives after the full identity burst. Two old packets straddle the switch.
static void TestDelayedLease(uint8_t current, bool lateTable) {
    const uint8_t next = uint8_t(current + 1);
    PoseDeltaLink sender, receiver;
    PoseIdentitySender ids;
    PoseIdentityBook book, pending;
    std::vector<uint8_t> key;
    auto make = [&](uint32_t ts, uint8_t epoch, uint64_t id) {
        auto frame = Frame(ts, 1.);
        frame.weapons[0].objectId = id;
        return PoseMessage(2, epoch, frame, ids, false);
    };
    uint8_t installed = current;
    auto receive = [&](const auto& packet, bool viaHost = true) {
        PoseMsg m; VitalsMsg v; PoseFrame f;
        const auto status = receiver.ReceiveIf(1, packet.data(), packet.size(), 200, key, m, v, [&](const PoseMsg& p) {
            return AdmitPoseEpoch(packet.data(), p, installed, f, viaHost ? &pending : nullptr);
        });
        if (status == PoseDeltaLink::In::Key || status == PoseDeltaLink::In::Delta) {
            CHECK(m.epoch == installed);
            CHECK(DecodePoseBody(key.data(), m, f, &book));
            CHECK(f.weapons[0].objectId == (installed == current ? 11u : 22u));
        }
        return status;
    };
    auto switchLease = [&] {
        installed = next;
        book.TakePending(2, installed, pending);
    };
    const auto old = make(950, current, 11);
    const auto stale = make(975, current, 11);
    CHECK(receive(old) == PoseDeltaLink::In::Key);
    const uint32_t last = 1000 + (kPoseIdentityOpening - 1) * 17;
    for (unsigned i = 0; i < kPoseIdentityOpening; ++i) {
        const auto packet = make(1000 + i * 17, next, 22);
        CHECK(sender.Prepare(packet));
        if (!lateTable && i == 1) switchLease();
        CHECK(receive(packet) == (installed == current ? PoseDeltaLink::In::Bad : PoseDeltaLink::In::Key));
    }
    // The current owner's baseline must still work until the reliable table arrives.
    bool acked = false;
    receiver.Acks(210, [&](uint32_t, const auto& b) {
        PoseAckMsg a;
        CHECK(Decode(b.data(), b.size(), a) && a.entries.size() == 1);
        CHECK(a.entries[0].epoch == installed && a.entries[0].ts == (lateTable ? 950u : last));
        sender.OnAck(7, a, 210); acked = true;
    });
    CHECK(acked);
    if (lateTable) {
        CHECK(receive(stale) == PoseDeltaLink::In::Key);
        switchLease();
    }
    CHECK(receive(stale) == PoseDeltaLink::In::Bad);
    const auto quiet = make(last + 17, next, 22);
    CHECK(sender.Prepare(quiet));
    CHECK(receive(sender.For(7, 215)) == (lateTable ? PoseDeltaLink::In::Key : PoseDeltaLink::In::Delta));
    CHECK(key == quiet);
    PoseAckMsg a; a.entries.push_back({2, next, last + 17});
    sender.OnAck(7, a, 216);
    const auto more = make(last + 34, next, 22);
    CHECK(sender.Prepare(more));
    CHECK(receive(sender.For(7, 217)) == PoseDeltaLink::In::Delta && key == more);

    // The mesh may only speak for the installed lease. An old holder cannot prime the next one.
    const auto ahead = make(last + 51, uint8_t(next + 1), 33);
    CHECK(receive(ahead, false) == PoseDeltaLink::In::Bad);
    book.TakePending(2, uint8_t(next + 1), pending);
    CHECK(!book.For(2, uint8_t(next + 1))->slot[0].known);
}

static void TestEarlyWeaponOrder() {
    PoseIdentityBook live, pending;
    PoseIdentitySender ids;
    auto packet = [&](uint32_t ts, uint8_t epoch, uint64_t id) {
        auto f = Frame(ts, 1.);
        f.weapons[0].objectId = id;
        return PoseMessage(2, epoch, f, ids, false);
    };
    const auto grant = packet(200, 255, 11);
    const auto back = packet(100, 0, 22);
    const auto changed = packet(117, 0, 33);
    auto observe = [&](const auto& b) {
        PoseMsg m; PoseFrame scratch;
        CHECK(DecodePoseEnvelope(b.data(), b.size(), m));
        CHECK(!AdmitPoseEpoch(b.data(), m, 254, scratch, &pending));
    };
    observe(changed);
    observe(back);
    observe(grant);
    live.TakePending(2, 255, pending);
    CHECK(!live.For(2, 255)->slot[0].known);
    live.TakePending(2, 0, pending);
    CHECK(live.For(2, 0)->slot[0].objectId == 33);
    CHECK(!pending.For(2, 0)->slot[0].known);

    // A quiet pending pose can beat the last explicit repeat. Both are
    // host-vetted. Only the earlier one can prime the held weapon.
    pending.Clear();
    ids.ForEpoch(1);
    for (unsigned i = 1; i < kPoseIdentityOpening; ++i) (void)packet(900 + i * 17, 1, 44);
    const auto explicitId = packet(1083, 1, 44);
    const auto quiet = packet(1100, 1, 44);
    CHECK(quiet.size() < explicitId.size());
    observe(quiet);
    observe(explicitId);
    live.TakePending(2, 1, pending);
    CHECK(live.For(2, 1)->slot[0].objectId == 44);
}

// A lost baseline can yield a key request before the first usable ACK. A request on a warm link stays warm.
static void TestFirstConfirmedAck() {
    PoseDeltaLink tx;
    PoseIdentitySender ids;
    for (unsigned i = 0; i < kPoseIdentityOpening + 2; ++i)
        CHECK(tx.Prepare(PoseMessage(2, 4, Frame(1000 + i * 17, 1), ids, false)));
    const uint32_t quiet = 1000 + kPoseIdentityOpening * 17;
    unsigned first = 0;
    auto ack = [&](uint32_t peer, uint32_t ts, double now) {
        PoseAckMsg a; a.entries.push_back({2, 4, ts});
        tx.OnAck(peer, a, now, [&](const auto& e) { ++first; ids.FirstAck(e.epoch, e.ts); });
    };
    ack(7, 0, 10); ack(8, 123456, 10);
    CHECK(first == 0 && !ids.slot[0].catchUp);
    ack(7, quiet, 20);
    CHECK(first == 1 && ids.slot[0].catchUp == kPoseIdentityRepeat);
    ack(8, quiet, 20);
    CHECK(first == 2);
    ack(7, 0, 30); ack(7, quiet, 40);
    CHECK(first == 2);
    ack(7, 0, 50 + kPoseAckValidMs); ack(7, quiet, 60 + kPoseAckValidMs);
    CHECK(first == 3);
}

// Only a peer's first held frame can request help. Stale, unsent or zero ACKs
// never change the regular identity refresh. Both hands use the same schedule.
static void TestColdMeshAck() {
    PoseDeltaLink tx;
    PoseIdentitySender ids, plain;
    unsigned first = 0;
    auto ack = [&](uint32_t peer, uint32_t ts, uint8_t epoch = 4) {
        PoseAckMsg a; a.entries.push_back({2, epoch, ts});
        tx.OnAck(peer, a, 50, [&](const auto& e) { ++first; ids.FirstAck(e.epoch, e.ts); });
    };
    for (unsigned i = 0; i < 80; ++i) {
        auto f = Frame(1000 + 17 * i, 1);
        f.weapons[0].objectId = 111;
        f.weapons[1] = f.weapons[0]; f.weapons[1].hand = 1; f.weapons[1].objectId = 222;
        const auto key = PoseMessage(2, 4, f, ids, false);
        const auto ref = PoseMessage(2, 4, f, plain, false);
        CHECK(tx.Prepare(key));
        if (i > kPoseIdentityOpening && i <= kPoseIdentityOpening + kPoseIdentityRepeat) {
            PoseMsg m; PoseFrame back;
            CHECK(key.size() > ref.size() && DecodePoseFrame(key.data(), key.size(), m, back));
            CHECK(back.weapons[0].objectId == 111 && back.weapons[1].objectId == 222);
        } else CHECK(key == ref);
        if (i == 2) {
            ack(1, 1000);                     // warm peer heard an identity frame
            ack(4, 0); ack(5, 123456); ack(6, 1000, 3);
            CHECK(first == 1);
        }
        if (i == kPoseIdentityOpening) {
            ack(1, f.tsMs);
            CHECK(first == 1);
            ack(2, f.tsMs);           // cold peer arrived after the entire burst
            CHECK(first == 2);
        }
        if (i > 15) ack(100 + i, f.tsMs);    // distinct peers cannot keep forcing repeats
    }
    ids.ForEpoch(5);
    ids.FirstAck(4, 2500);
    CHECK(!ids.slot[0].helped && !ids.slot[0].catchUp);
}

static void TestIdentityClockRestart() {
    PoseIdentitySender ids;
    PoseIdentityBook book;
    for (unsigned i = 0; i < 24; ++i) {
        const auto f = Frame(i < 16 ? 30000 + i * 17 : (i - 16) * 17 + 1, 1);
        const auto key = PoseMessage(2, 0, f, ids, false);
        if (i >= 16 && i < 20) continue;   // a new clock in the same lease, first four updates lost
        PoseMsg m; PoseFrame decoded;
        CHECK(DecodePoseFrame(key.data(), key.size(), m, decoded, &book));
        CHECK(decoded.weapons[0].classHash == f.weapons[0].classHash);
    }
}

// A second joiner can arrive after another peer already used the first-ACK refresh.
static void TestStaggeredObservers() {
    PoseIdentitySender ids, plain;
    PoseIdentityBook one, two;
    for (unsigned i = 0; i < 2 * kPoseIdentityKeyEvery; ++i) {
        auto f = Frame(1000 + i * 17, 1);
        f.weapons[0].objectId = 42;
        if (i == 10) {
            ids.FirstAck(4, f.tsMs - 17);
            plain.FirstAck(4, f.tsMs - 17);
            CHECK(ids.slot[0].helped);
        }
        if (i == 14 || i == 21) { ids.NewObserver(); ids.NewObserver(); }
        const auto key = PoseMessage(2, 4, f, ids, false);
        const auto ref = PoseMessage(2, 4, f, plain, false);
        if ((i >= 14 && i < 14 + kPoseIdentityRepeat) || (i >= 21 && i < 21 + kPoseIdentityRepeat)) {
            CHECK(key.size() > ref.size());
            PoseMsg m; PoseFrame decoded;
            CHECK(DecodePoseFrame(key.data(), key.size(), m, decoded, i < 21 ? &one : &two));
            CHECK(decoded.weapons[0].objectId == 42);
        } else CHECK(key == ref);
    }
}

// A local send can interleave with a relay. Even a matching entity, epoch,
// timestamp and size do not imply that two frames have the same fields.
static void TestRelayReuse() {
    PoseDeltaLink tx, relay, rx;
    PoseIdentitySender ids;
    const auto base = PoseMessage(2, 1, Frame(1000, 0.), ids, false);
    const auto next = PoseMessage(2, 1, Frame(1017, .017), ids, false);
    const auto other = PoseMessage(2, 1, Frame(1017, .025), ids, false);
    CHECK(next != other && next.size() == other.size());
    std::vector<uint8_t> key;
    CHECK(tx.Prepare(base));
    CHECK(relay.Receive(1, base.data(), base.size(), 1, key) == PoseDeltaLink::In::Key);
    CHECK(rx.Receive(2, base.data(), base.size(), 1, key) == PoseDeltaLink::In::Key);
    PoseAckMsg a; a.entries.push_back({2, 1, 1000});
    tx.OnAck(2, a, 2);
    relay.OnAck(3, a, 2);
    CHECK(tx.Prepare(next));
    const auto delta = tx.For(2, 3);
    CHECK(relay.Receive(1, delta.data(), delta.size(), 3, key) == PoseDeltaLink::In::Delta && key == next);
    for (const auto& msg : {other, next}) {
        CHECK(relay.Prepare(msg));
        const auto& wire = relay.For(3, 4);
        CHECK(rx.Receive(2, wire.data(), wire.size(), 5, key) == PoseDeltaLink::In::Delta && key == msg);
    }
    auto truncated = delta;
    truncated.pop_back();
    const size_t len = truncated.size() - kPoseMsgHeaderBytes;
    truncated[kPoseMsgHeaderBytes - 2] = uint8_t(len);
    truncated[kPoseMsgHeaderBytes - 1] = uint8_t(len >> 8);
    CHECK(relay.Receive(1, truncated.data(), truncated.size(), 5, key) == PoseDeltaLink::In::Bad);
    CHECK(relay.Prepare(next));
    const auto& retry = relay.For(3, 5);
    CHECK(rx.Receive(2, retry.data(), retry.size(), 5, key) == PoseDeltaLink::In::Delta && key == next);
    CHECK(relay.Receive(1, delta.data(), delta.size(), 5, key) == PoseDeltaLink::In::Delta);
    // A key replacing the last delta must invalidate the scratch fields too.
    CHECK(relay.Receive(1, other.data(), other.size(), 6, key) == PoseDeltaLink::In::Key);
    CHECK(relay.Prepare(key));
    const auto& wire = relay.For(3, 7);
    CHECK(rx.Receive(2, wire.data(), wire.size(), 8, key) == PoseDeltaLink::In::Delta && key == other);
    // A rejoining machine can reuse the old owner's epoch and timestamp.
    relay.ForgetEntity(2);
    CHECK(relay.For(3, 9).empty());
    relay.Acks(100, [](uint32_t, const auto&) { CHECK(false); });
    CHECK(relay.Receive(1, delta.data(), delta.size(), 101, key) == PoseDeltaLink::In::Missing);
    CHECK(relay.Prepare(base));
    CHECK(relay.Prepare(next));
    CHECK(relay.For(3, 102) == next);   // even a matching old ACK was forgotten
}

int main() {
    TestRelayReuse();
    TestFirstConfirmedAck();
    TestColdMeshAck();
    TestEarlyWeaponOrder();
    TestDelayedLease(1, false);
    TestDelayedLease(1, true);
    TestDelayedLease(255, true);
    TestAdmission();
    TestAckCodec();
    TestStaleAck();
    TestIdentityClockRestart();
    TestStaggeredObservers();
    RunSession(0.0, 60, true, 1, false, false);
    RunSession(0.1, 100, true, 2, false, false);
    RunSession(0.3, 150, true, 3, false, false);
    RunSession(0.05, 80, true, 4, true, true);
    RunSession(0.1, 100, false, 5, false, false);
    if (g_fail) { std::printf("test_hsm_pose_link: %d failures\n", g_fail); return 1; }
    std::printf("test_hsm_pose_link: ok\n");
    return 0;
}
