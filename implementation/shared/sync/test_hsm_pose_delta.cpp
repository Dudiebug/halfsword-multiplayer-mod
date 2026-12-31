// Unit tests for hsm_pose_delta.h: a delta frame rebuilds the exact key frame bytes, against every baseline age a sender
// may use, on moving and on random poses; a missing or different baseline is never decoded; hostile bytes never crash.
// Run via implementation/shared/run_tests.sh pose_delta.
#include "sync/hsm_pose_delta.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::sync;

static Q4 AxisAngle(V3 a, double deg) {
    const double l = std::max(1e-9, std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
    const double h = deg * 3.14159265358979323846 / 360.0;
    return Q4{a.x / l * std::sin(h), a.y / l * std::sin(h), a.z / l * std::sin(h), std::cos(h)};
}

// A fighter moving: joint angles, pelvis, weapons and velocities drift a little each frame (60 Hz). twoWeapons adds a flail
// head and object ids, so every optional block is in the stream; stretch overrides one bone now and then.
struct Mover {
    std::mt19937 rng;
    std::array<V3, kPoseBones> axis{};
    std::array<double, kPoseBones> deg{}, rate{};
    V3 pelvis{1200.0, -3400.0, 95.0}, vel{};
    double t = 0;
    bool twoWeapons;
    explicit Mover(uint32_t seed, bool two) : rng(seed), twoWeapons(two) {
        std::uniform_real_distribution<double> u(-1.0, 1.0);
        for (int i = 0; i < kPoseBones; ++i) { axis[size_t(i)] = V3{u(rng), u(rng), u(rng) + 0.01}; deg[size_t(i)] = u(rng) * 60; rate[size_t(i)] = u(rng) * 4; }
    }
    PoseFrame Next(uint32_t tsMs) {
        std::uniform_real_distribution<double> u(-1.0, 1.0);
        t += 1.0 / 60.0;
        PoseFrame f{};
        f.tsMs = tsMs;
        f.stepUs = uint16_t(16667 + int(u(rng) * 300));
        vel = V3{vel.x + u(rng) * 20, vel.y + u(rng) * 20, 0};
        pelvis = Vec3Add(pelvis, Vec3Scale(vel, 1.0 / 60.0));
        std::array<V3, kPoseBones> pos{};
        std::array<Q4, kPoseBones> rot{};
        pos[0] = pelvis;
        for (int i = 0; i < kPoseBones; ++i) { rate[size_t(i)] += u(rng) * 0.5; deg[size_t(i)] += rate[size_t(i)]; }
        rot[0] = AxisAngle(axis[0], deg[0]);
        const bool stretch = std::uniform_int_distribution<int>(0, 9)(rng) == 0;
        for (int i = 1; i < kPoseBones; ++i) {
            const int par = kPoseParent[i];
            rot[size_t(i)] = QuatNormalize(QuatMul(rot[size_t(par)], AxisAngle(axis[size_t(i)], deg[size_t(i)])));
            V3 off = kPoseRefT[i];
            if (stretch && i == kBoneHandR) off = Vec3Scale(off, 1.3);
            pos[size_t(i)] = Vec3Add(pos[size_t(par)], QuatRotateVec(rot[size_t(par)], off));
        }
        for (int i = 0; i < kPoseBones; ++i) {
            f.bones[size_t(i)].pos = pos[size_t(i)];
            f.bones[size_t(i)].rot = rot[size_t(i)];
            if (kPoseHasBody[i]) {
                f.bones[size_t(i)].vel = V3{vel.x + u(rng) * 30, vel.y + u(rng) * 30, u(rng) * 30};
                f.bones[size_t(i)].angVelDeg = V3{rate[size_t(i)] * 60, u(rng) * 40, u(rng) * 40};
            }
        }
        for (int wi = 0; wi < (twoWeapons ? 2 : 1); ++wi) {
            WeaponSample& w = f.weapons[size_t(wi)];
            w.present = true;
            w.hand = uint8_t(wi);
            w.classHash = WeaponClassHash(wi ? "BP_Flail_C" : "BP_Longsword_Tier3_C");
            w.pos = Vec3Add(pos[size_t(wi ? kBoneHandL : kBoneHandR)], V3{2, 1, 0});
            w.rot = rot[size_t(wi ? kBoneHandL : kBoneHandR)];
            w.vel = f.bones[size_t(kBoneHandR)].vel;
            w.angVelDeg = f.bones[size_t(kBoneHandR)].angVelDeg;
            w.base = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 18}));
            w.tip = Vec3Add(w.pos, QuatRotateVec(w.rot, V3{0, 0, 105}));
            if (twoWeapons) {
                w.objectId = 0x1234567800000000ull + uint64_t(wi);
                if (wi == 1) {
                    w.hasHead = true;
                    w.head.pos = Vec3Add(w.pos, V3{60 * std::sin(t * 7), 60 * std::cos(t * 7), -20});
                    w.head.rot = AxisAngle(V3{0, 0, 1}, t * 400);
                    w.head.vel = V3{400 * std::cos(t * 7), -400 * std::sin(t * 7), 0};
                }
            }
        }
        return f;
    }
};

static std::vector<uint8_t> Key(const PoseFrame& f, PoseIdentitySender* ids) { std::vector<uint8_t> k; EncodePoseInto(f, k, ids); return k; }

// Every key frame of the codec takes apart and goes back together byte for byte.
static void TestKeyRoundTrip() {
    Mover m(1, true);
    PoseIdentitySender ids;
    for (uint32_t i = 0; i < 200; ++i) {
        const std::vector<uint8_t> k = Key(m.Next(1000 + i * 17), &ids);
        PoseKeyFields f;
        std::vector<uint8_t> back;
        CHECK(ParsePoseKey(k.data(), k.size(), f));
        WritePoseKey(f, back);
        CHECK(back == k);
    }
    CHECK(!ParsePoseKey(nullptr, 0, *std::make_unique<PoseKeyFields>()));
}

// A moving stream: every frame against every baseline 1..30 frames back rebuilds the exact key frame, and is smaller.
static void TestDeltaExact(bool two) {
    Mover m(two ? 7 : 3, two);
    PoseIdentitySender ids;
    std::vector<std::vector<uint8_t>> keys;
    PoseKeyRing ring;
    size_t deltas = 0, keyBytes = 0, deltaBytes = 0;
    for (uint32_t i = 0; i < 400; ++i) {
        const uint32_t ts = 50000 + i * 17;
        keys.push_back(Key(m.Next(ts), &ids));
        const std::vector<uint8_t>& k = keys.back();
        PoseKeyFields cur;
        CHECK(ParsePoseKey(k.data(), k.size(), cur));
        for (uint32_t back = 1; back <= 30 && back <= i; ++back) {
            const std::vector<uint8_t>& bk = keys[i - back];
            PoseKeyFields base;
            CHECK(ParsePoseKey(bk.data(), bk.size(), base));
            std::vector<uint8_t> d;
            const bool ok = EncodePoseDelta(cur, k.size(), base, PoseKeyCheck(bk.data(), bk.size()), d);
            if (back * 17 > kPoseDeltaMaxAgeMs) { CHECK(!ok); continue; }
            if (!ok) continue;
            ++deltas;
            if (back == 6) { keyBytes += k.size(); deltaBytes += d.size(); }
            CHECK(d.size() < k.size());
            std::vector<uint8_t> rebuilt;
            CHECK(PoseKeyOf(d.data(), d.size(), &ring, rebuilt) == PoseRebuild::Delta || ring.Find(base.Ts()) == nullptr);
            PoseKeyFields out;
            CHECK(DecodePoseDelta(d.data(), d.size(), base, out));
            WritePoseKey(out, rebuilt);
            CHECK(rebuilt == k);
        }
        ring.Push(ts, k);
    }
    CHECK(deltas > 400 * 10);   // most pairs under the age limit code smaller than their key frame (this mover is noisier than a fighter)
    std::printf("pose_delta: %s, 6 frames back: key %.1f B, delta %.1f B a frame\n", two ? "two weapons + head + ids" : "one weapon",
                double(keyBytes) / 394.0, double(deltaBytes) / 394.0);
    CHECK(deltaBytes < keyBytes);   // smaller at a 100 ms round trip (the recordings: tools/netbench/pose_bench.cpp)
}

// Random, unrelated poses: a delta is used only when smaller, and then still exact.
static void TestRandomPairs() {
    std::mt19937 rng(99);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    for (int i = 0; i < 300; ++i) {
        Mover a(uint32_t(i * 2 + 1), i % 2 == 0), b(uint32_t(i * 2 + 2), i % 3 == 0);
        const std::vector<uint8_t> kb = Key(b.Next(1000), nullptr), ka = Key(a.Next(1000 + uint32_t(i % 400)), nullptr);
        PoseKeyFields fa, fb;
        CHECK(ParsePoseKey(ka.data(), ka.size(), fa) && ParsePoseKey(kb.data(), kb.size(), fb));
        std::vector<uint8_t> d, rebuilt;
        if (!EncodePoseDelta(fa, ka.size(), fb, PoseKeyCheck(kb.data(), kb.size()), d)) continue;
        PoseKeyFields out;
        CHECK(DecodePoseDelta(d.data(), d.size(), fb, out));
        WritePoseKey(out, rebuilt);
        CHECK(rebuilt == ka);
    }
}

// The receiver: a key frame passes as itself; a delta against a frame it does not hold, or holds other bytes of at that
// time (a stream restarted), is Missing and never decoded.
static void TestReceiverRing() {
    Mover m(5, true);
    PoseIdentitySender ids;
    const std::vector<uint8_t> k0 = Key(m.Next(2000), &ids), k1 = Key(m.Next(2017), &ids), k2 = Key(m.Next(2034), &ids);
    PoseKeyFields f0, f2;
    CHECK(ParsePoseKey(k0.data(), k0.size(), f0) && ParsePoseKey(k2.data(), k2.size(), f2));
    std::vector<uint8_t> d, key;
    CHECK(EncodePoseDelta(f2, k2.size(), f0, PoseKeyCheck(k0.data(), k0.size()), d));
    PoseKeyRing ring;
    CHECK(PoseKeyOf(k0.data(), k0.size(), &ring, key) == PoseRebuild::Key && key == k0);
    CHECK(PoseKeyOf(d.data(), d.size(), &ring, key) == PoseRebuild::Missing);
    CHECK(PoseKeyOf(d.data(), d.size(), nullptr, key) == PoseRebuild::Missing);
    ring.Push(2000, k1);   // other bytes at the baseline's time
    CHECK(PoseKeyOf(d.data(), d.size(), &ring, key) == PoseRebuild::Missing);
    ring.Push(2000, k0);   // a different key with the same time replaces it
    CHECK(ring.Size() == 1 && ring.Newest()->bytes == k0);
    CHECK(ring.Newest()->Fields());
    const auto parsed = ring.Newest()->fields;
    ring.Push(2000, k0);   // a relay of the same key keeps the parsed baseline
    CHECK(ring.Size() == 1 && ring.Newest()->fields == parsed);
    ring.Clear();
    ring.Push(2000, k0);
    // A delayed full key can arrive by another route before the next direct delta.
    for (uint32_t age : {1000u, 1001u, 1500u, 2000u}) {
        ring.Push(2000 - age, Key(m.Next(2000 - age), nullptr));
        CHECK(ring.Size() == 1 && ring.Find(2000));
    }
    CHECK(PoseKeyOf(d.data(), d.size(), &ring, key) == PoseRebuild::Delta && key == k2);
    ring.Push(2034, k2);
    ring.Push(33, Key(m.Next(33), nullptr));   // 2001 ms back: playback restarts too
    CHECK(ring.Size() == 1 && ring.Find(33));
    CHECK(PoseKeyOf(d.data(), d.size(), &ring, key) == PoseRebuild::Missing);
    // The sender's choice: the acknowledged frame when held, else the key frame.
    PoseKeyRing sent;
    sent.Push(2000, k0);
    std::vector<uint8_t> out;
    CHECK(PosePayloadFor(&sent, f2, k2, 2000, out) && out == d);
    CHECK(!PosePayloadFor(&sent, f2, k2, 0, out) && out == k2);
    CHECK(!PosePayloadFor(&sent, f2, k2, 1999, out) && out == k2);
    CHECK(!PosePayloadFor(nullptr, f2, k2, 2000, out) && out == k2);
    uint8_t junk[3] = {77, 1, 2};
    CHECK(PoseKeyOf(junk, 3, &ring, key) == PoseRebuild::Bad);
}

// Retention: frames older than kPoseRingMs or past kPoseRingMax go; time never goes back.
static void TestRingRetention() {
    PoseKeyRing r;
    for (uint32_t i = 0; i < 200; ++i) r.Push(10000 + i * 16, std::vector<uint8_t>{uint8_t(i)});
    CHECK(r.Size() <= kPoseRingMax);
    CHECK(r.Find(10000 + 199 * 16) && r.Find(10000 + 199 * 16)->bytes[0] == 199);
    CHECK(!r.Find(10000));
    r.Push(10000 + 199 * 16 - 8, std::vector<uint8_t>{1});   // a little back in time: not kept
    CHECK(!r.Find(10000 + 199 * 16 - 8));
    r.Push(5, std::vector<uint8_t>{1});                        // far back: the stream's clock started again
    CHECK(r.Find(5) && r.Size() == 1);
    r.Clear();
    r.Push(100, std::vector<uint8_t>{1});
    r.Push(1200, std::vector<uint8_t>{2});
    CHECK(!r.Find(100) && r.Find(1200));
    r.Push(UINT32_MAX - 15, std::vector<uint8_t>{3});
    r.Push(UINT32_MAX, std::vector<uint8_t>{4});
    CHECK(r.Size() == 2 && r.Find(UINT32_MAX - 15));
    r.Push(2, std::vector<uint8_t>{5});
    CHECK(r.Size() == 1 && r.Find(2));
    // Reach the count limit, grow and shrink, then rewind and reuse.
    for (uint32_t start : {8000u, 100u}) {
        for (uint32_t i = 0; i < 3 * kPoseRingMax; ++i) {
            const std::vector<uint8_t> key(17 + i % 113, uint8_t(i));
            r.Push(start + i, key);
            CHECK(r.Newest()->bytes == key && r.Newest()->check == PoseKeyCheck(key.data(), key.size()));
            if (i >= kPoseRingMax) {
                CHECK(r.Size() == kPoseRingMax && !r.Find(start + i - kPoseRingMax));
                const auto* kept = r.Find(start + i - kPoseRingMax + 1);
                CHECK(kept && kept->bytes.front() == uint8_t(i - kPoseRingMax + 1));
            }
        }
        const std::vector<uint8_t> replacement{13, 27};
        r.Push(r.Newest()->ts, replacement);
        CHECK(r.Newest()->bytes == replacement);
    }
    PoseKeyBook<4> book;
    PoseKeyRing* a = book.For(1, 3);
    a->Push(10, std::vector<uint8_t>{1});
    CHECK(book.Find(1, 3) && book.Find(1, 3)->Find(10) && !book.Find(1, 4) && !book.For(0, 0) && !book.For(4, 0));
    CHECK(book.For(1, 4)->Size() == 0);   // a new epoch starts an empty ring
}

// Hostile deltas against a real baseline: never crash; whatever decodes rebuilds a key frame the codec accepts or is refused.
static void TestHostile() {
    Mover m(11, true);
    PoseIdentitySender ids;
    const std::vector<uint8_t> k0 = Key(m.Next(3000), &ids);
    std::vector<uint8_t> k5;
    for (int i = 1; i <= 5; ++i) k5 = Key(m.Next(3000 + uint32_t(i) * 17), &ids);
    PoseKeyFields f0, f5;
    CHECK(ParsePoseKey(k0.data(), k0.size(), f0) && ParsePoseKey(k5.data(), k5.size(), f5));
    std::vector<uint8_t> d;
    CHECK(EncodePoseDelta(f5, k5.size(), f0, PoseKeyCheck(k0.data(), k0.size()), d));
    PoseKeyRing ring;
    ring.Push(3000, k0);
    std::mt19937 rng(4);
    for (int it = 0; it < 20000; ++it) {
        std::vector<uint8_t> x = d;
        const int flips = 1 + it % 4;
        for (int j = 0; j < flips; ++j) x[kPoseDeltaHeaderBytes + rng() % (x.size() - kPoseDeltaHeaderBytes)] ^= uint8_t(1u << (rng() % 8));
        if (it % 5 == 0) x.resize(kPoseDeltaHeaderBytes + 1 + rng() % (x.size() - kPoseDeltaHeaderBytes));
        std::vector<uint8_t> key;
        if (PoseKeyOf(x.data(), x.size(), &ring, key) == PoseRebuild::Delta) {
            CHECK(key.size() <= kPoseFrameMaxBytes);
            PoseFrame f;
            (void)DecodePose(key.data(), key.size(), f);
        }
    }
    for (int it = 0; it < 5000; ++it) {   // random bytes with a delta header naming the held baseline
        std::vector<uint8_t> x(kPoseDeltaHeaderBytes + 1 + rng() % 300);
        for (auto& b : x) b = uint8_t(rng());
        std::copy(d.begin(), d.begin() + kPoseDeltaHeaderBytes, x.begin());
        std::vector<uint8_t> key;
        (void)PoseKeyOf(x.data(), x.size(), &ring, key);
    }
    // Exp-Golomb round trip over the whole range.
    for (uint32_t k = 0; k <= 12; ++k) {
        for (uint32_t v : {0u, 1u, 2u, 3u, 255u, 65535u, 0x7FFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFFFu}) {
            std::vector<uint8_t> b;
            { detail::BitWriter w(b); pdelta::PutEg(w, v, k); w.Put(5, 3); w.Finish(); }
            detail::BitReader r(b.data(), b.size());
            uint32_t got = 0, tail = 0;
            CHECK(pdelta::GetEg(r, k, got) && got == v && r.Get(3, tail) && tail == 5);
        }
    }
}

static void TestRice() {
    using namespace pdelta;
    // Both sides of the escape, and every mu-law value, including minus zero.
    std::vector<uint8_t> bytes;
    for (unsigned bits : {8u, 13u}) {
        const int lim = 1 << (bits - 1);
        for (unsigned k = 0; k <= bits; ++k) for (int base : {-lim, 0, lim - 1}) for (int x = -lim; x < lim; ++x) {
            bytes.clear();
            detail::BitWriter w(bytes);
            PutRice(w, x, base, k, bits);
            w.Finish();
            detail::BitReader r(bytes.data(), bytes.size());
            int32_t got;
            CHECK(GetRice(r, base, k, bits, got) && got == x && r.Done());
            if (bits == 8 && !base && !k) {
                if (x == -5) CHECK((bytes == std::vector<uint8_t>{0xFF, 0x01}));         // quotient 9
                if (x == 5) CHECK((bytes == std::vector<uint8_t>{0xFF, 0x17, 0x00}));    // quotient 10
            }
        }
    }
    int32_t got;
    const uint8_t escape[] = {0xFF, 0x13, 0};   // raw 4, which has a short code
    detail::BitReader redundant(escape, sizeof escape);
    CHECK(!GetRice(redundant, 0, 0, 8, got));
    const uint8_t plusOne[] = {3};   // quotient 2, k = 0
    detail::BitReader overflow(plusOne, sizeof plusOne);
    CHECK(!GetRice(overflow, 127, 0, 8, got));
    const uint8_t truncated[] = {0xFF, 0x17};
    detail::BitReader shortRaw(truncated, sizeof truncated);
    CHECK(!GetRice(shortRaw, 0, 0, 8, got));
}

static void TestSelectors() {
    using namespace pdelta;
    auto encode = [](uint64_t changes) {
        std::vector<uint8_t> bytes;
        detail::BitWriter w(bytes); PutSelectors(w, changes); w.Finish();
        return bytes;
    };
    CHECK((encode(1ull | (3ull << 44)) == std::vector<uint8_t>{0x04, 0xB2, 0x03}));
    uint64_t changes = 0, got;
    for (int n = 0; n <= kPoseBones; ++n) {
        const auto bytes = encode(changes);
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            detail::BitReader r(bytes.data(), cut);
            CHECK(!GetSelectors(r, got));
        }
        detail::BitReader r(bytes.data(), bytes.size());
        CHECK(GetSelectors(r, got) && changes == got && r.Done());
        if (n < kPoseBones) changes |= uint64_t(n % 3 + 1) << (2 * n);
    }
    auto bad = [](const std::vector<uint8_t>& bytes) {
        detail::BitReader r(bytes.data(), bytes.size()); uint64_t changes;
        return !GetSelectors(r, changes);
    };
    CHECK(bad({0}));                                    // empty changes after the changed bit
    CHECK(bad({2, 0}));                                 // zero XOR
    CHECK(bad({0x72, 3}));                              // bone 23
    CHECK(bad({4, 2, 1}) && bad({0x14, 2, 1}));          // duplicate and descending indexes
    CHECK(bad({0x5E, 0x55, 0, 0, 0, 0, 0}));            // only six changes in a dense block
}

static void TestDenseDelta() {
    PoseFrame f;
    f.tsMs = 1000;
    for (int i = 1; i < kPoseBones; ++i) f.bones[i].pos = Vec3Add(f.bones[kPoseParent[i]].pos, kPoseRefT[i]);
    const auto first = Key(f, nullptr);
    PoseKeyFields base, cur, decoded;
    CHECK(ParsePoseKey(first.data(), first.size(), base));
    PoseKeyRing ring; ring.Push(f.tsMs, first);
    cur = base;
    ++cur.hdr[1];
    std::vector<uint8_t> bytes, payload, rebuilt;
    for (int n = 1; n <= kPoseBones; ++n) {
        cur.f[4 * (n - 1)].v ^= 1;
        WritePoseKey(cur, bytes);
        CHECK(ParsePoseKey(bytes.data(), bytes.size(), cur));
        CHECK(PosePayloadFor(&ring, cur, bytes, f.tsMs, payload));
        for (size_t cut = 0; cut < payload.size(); ++cut) CHECK(!DecodePoseDelta(payload.data(), cut, base, decoded));
        CHECK(PoseKeyOf(payload.data(), payload.size(), &ring, rebuilt) == PoseRebuild::Delta && rebuilt == bytes);
    }
    // All selectors changed and all 24 velocities need escapes. Send the smaller key.
    for (size_t j = pdelta::kSlotVel; j < pdelta::kSlotMask; ++j) cur.f[j].v = j % 2 ? 0x7F : 0xFF;
    WritePoseKey(cur, bytes);
    CHECK(!PosePayloadFor(&ring, cur, bytes, f.tsMs, payload) && payload == bytes);
}

static void TestRepeat() {
    Mover m(42, true);
    auto pose = m.Next(1200);
    const auto a = Key(pose, nullptr);
    PoseKeyFields base, cur, decoded;
    CHECK(ParsePoseKey(a.data(), a.size(), base));
    const auto check = PoseKeyCheck(a.data(), a.size());
    pose.tsMs += 50;
    pose.stepUs = 12345;
    const auto b = Key(pose, nullptr);
    CHECK(ParsePoseKey(b.data(), b.size(), cur));
    std::vector<uint8_t> delta, key;
    CHECK(EncodePoseDelta(cur, b.size(), base, check, delta) && delta.size() <= 12);
    CHECK(DecodePoseDelta(delta.data(), delta.size(), base, decoded));
    WritePoseKey(decoded, key);
    CHECK(key == b);
    for (size_t n = 0; n < delta.size(); ++n) CHECK(!DecodePoseDelta(delta.data(), n, base, decoded));
    CHECK(delta[0] == 7);
    auto old = delta; old[0] = 5;
    CHECK(!DecodePoseDelta(old.data(), old.size(), base, decoded));
    old[0] = 6;
    CHECK(!DecodePoseDelta(old.data(), old.size(), base, decoded));
    delta.push_back(0);
    CHECK(!DecodePoseDelta(delta.data(), delta.size(), base, decoded));

    // A change to a flail alone must survive even when all the bone rotations repeat.
    pose.weapons[1].head.pos.z += 1;
    const auto c = Key(pose, nullptr);
    CHECK(c != b && ParsePoseKey(c.data(), c.size(), cur));
    CHECK(EncodePoseDelta(cur, c.size(), base, check, delta));
    CHECK(DecodePoseDelta(delta.data(), delta.size(), base, decoded));
    WritePoseKey(decoded, key);
    CHECK(key == c);
    delta.push_back(0);
    CHECK(!DecodePoseDelta(delta.data(), delta.size(), base, decoded));
}

int main() {
    TestRice();
    TestSelectors();
    TestDenseDelta();
    TestRepeat();
    TestKeyRoundTrip();
    TestDeltaExact(false);
    TestDeltaExact(true);
    TestRandomPairs();
    TestReceiverRing();
    TestRingRetention();
    TestHostile();
    if (g_fail) { std::printf("test_hsm_pose_delta: %d failures\n", g_fail); return 1; }
    std::printf("test_hsm_pose_delta: ok\n");
    return 0;
}
