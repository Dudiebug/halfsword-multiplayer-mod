// Protocol rev 9 owner-authority messages: Pose (root + yaw + the pose codec payload), Vitals, HitClaim, HitFx.
// Each round-trips exactly (the pose payload byte for byte, and to the same decoded frame as DecodePose); every
// malformed form is rejected: entity out of range, non-finite or absurd root/yaw, a payload that is empty, too long,
// not exactly the rest of the message or not a valid pose, unknown flag bits, trailing or missing bytes, a claim
// whose attacker is its victim, and one message type decoded as another.
#include "hsm_owner.h"
#include "session/hsm_lease.h"
#include <random>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;
using hsm::sync::PoseFrame;
using hsm::sync::V3;
using hsm::sync::Q4;

static PoseFrame SomeFrame() {
    PoseFrame f;
    f.tsMs = 123456;
    f.stepUs = 16667;
    for (int b = 0; b < hsm::sync::kPoseBones; ++b) {
        f.bones[size_t(b)].pos = V3{ 100.0 + b * 3.0, -50.0 + b, 90.0 + b * 2.0 };
        const double a = 0.05 * b;
        f.bones[size_t(b)].rot = Q4{ 0, std::sin(a), 0, std::cos(a) };
        f.bones[size_t(b)].vel = V3{ 10.0 * b, -5.0, 2.0 };
        f.bones[size_t(b)].angVelDeg = V3{ 0, 30.0, -b * 1.0 };
    }
    f.weapons[0].present = true;
    f.weapons[0].hand = 0;
    f.weapons[0].classHash = 0xABCDEF01u;
    f.weapons[0].pos = V3{ 130, -30, 120 };
    f.weapons[0].rot = Q4{ 0, 0, std::sin(0.3), std::cos(0.3) };
    f.weapons[0].vel = V3{ 300, 0, -40 };
    f.weapons[0].angVelDeg = V3{ 0, 0, 200 };
    f.weapons[0].base = V3{ 135, -30, 125 };
    f.weapons[0].tip = V3{ 200, -30, 160 };
    return f;
}

static PoseMsg SomePose() {
    PoseMsg m;
    m.entity = 3;
    m.rootX = 101.5f; m.rootY = -48.25f; m.rootZ = 92.f; m.yawDeg = -135.f;
    m.pose = sync::EncodePose(SomeFrame());
    return m;
}

static bool SameBytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) { return a == b; }

static void TestPoseRoundTrip() {
    const PoseMsg m = SomePose();
    const std::vector<uint8_t> bytes = Encode(m);
    CHECK(bytes.size() == kPoseMsgHeaderBytes + m.pose.size());
    PoseMsg out;
    PoseFrame frame, direct;
    CHECK(Decode(bytes.data(), bytes.size(), out, &frame));
    CHECK(out.entity == 3 && out.rootX == 101.5f && out.rootY == -48.25f && out.rootZ == 92.f && out.yawDeg == -135.f);
    CHECK(SameBytes(out.pose, m.pose));
    CHECK(sync::DecodePose(m.pose.data(), m.pose.size(), direct));
    CHECK(frame.tsMs == direct.tsMs && frame.stepUs == direct.stepUs);
    for (int b = 0; b < hsm::sync::kPoseBones; ++b)
        CHECK(frame.bones[size_t(b)].pos.x == direct.bones[size_t(b)].pos.x && frame.bones[size_t(b)].vel.z == direct.bones[size_t(b)].vel.z);
    CHECK(frame.weapons[0].present && frame.weapons[0].classHash == 0xABCDEF01u && !frame.weapons[1].present);
    PoseMsg noFrame;
    CHECK(Decode(bytes.data(), bytes.size(), noFrame));   // the frame is optional
    // Even the largest pose (every bone overridden, both weapons) is one unfragmented datagram: Steam splits an
    // unreliable message above ~1200 B, and losing any piece loses the pose. (The plan's 400 B estimate was wrong
    // for the HSMP codec: a full frame with one weapon is ~440 B.)
    std::printf("pose message: %zu bytes (payload %zu, max message %zu)\n", bytes.size(), m.pose.size(), kPoseMsgMaxBytes);
    CHECK(kPoseMsgMaxBytes == kPoseMsgHeaderBytes + sync::kPoseFrameMaxBytes);
    CHECK(bytes.size() <= kPoseMsgMaxBytes && kPoseMsgMaxBytes <= kUnfragmentedBytes && kUnfragmentedBytes == 1200);
}

// Rev 57: weapon identity rides only some frames of a stream; the receiver's book keeps it per fighter and epoch.
static void TestPoseIdentityBook() {
    sync::PoseIdentitySender snd;
    PoseMsg m = SomePose();
    PoseFrame f = SomeFrame();
    PoseIdentityBook book;
    auto make = [&](uint8_t entity, uint8_t epoch, uint32_t ts) {
        f.tsMs = ts; m.entity = entity; m.epoch = epoch;
        sync::EncodePoseInto(f, m.pose, snd.ForEpoch(epoch));
        return Encode(m);
    };
    PoseMsg out; PoseFrame d;
    for (uint32_t i = 0; i < 20; ++i) {
        const std::vector<uint8_t> b = make(3, 1, 1000 + i);
        CHECK(DecodePoseFrame(b.data(), b.size(), out, d, &book));
        CHECK(d.weapons[0].classHash == 0xABCDEF01u && Vec3Dist(d.weapons[0].tip, f.weapons[0].tip) < 0.3);
    }
    const std::vector<uint8_t> quiet = make(3, 1, 2000);   // a frame without identity
    CHECK(quiet.size() + 16 <= Encode(SomePose()).size() + 1);
    CHECK(DecodePoseFrame(quiet.data(), quiet.size(), out, d, &book) && d.weapons[0].classHash == 0xABCDEF01u);
    CHECK(DecodePoseFrame(quiet.data(), quiet.size(), out, d) && d.weapons[0].classHash == 0);               // no book: unidentified
    CHECK(DecodePoseFrame(quiet.data(), quiet.size(), out, d, &book) && d.weapons[0].classHash == 0xABCDEF01u);
    PoseIdentityBook other;
    CHECK(DecodePoseFrame(quiet.data(), quiet.size(), out, d, &other) && d.weapons[0].classHash == 0);       // another machine's book knows nothing
    // Another epoch is another stream: its cache starts empty. Another entity has its own.
    std::vector<uint8_t> next = quiet; next[4] = 3; next[5] = 2;   // entity 3, epoch 2: the envelope's bytes after the header
    CHECK(DecodePoseFrame(next.data(), next.size(), out, d, &book) && out.epoch == 2 && d.weapons[0].classHash == 0);
    next[4] = 4; next[5] = 1;
    CHECK(DecodePoseFrame(next.data(), next.size(), out, d, &book) && d.weapons[0].classHash == 0);
    // Every pose in the opening burst must stand alone, even across lease wrap and a cold start at epoch zero.
    f.weapons[0].objectId = 99;
    snd = {};
    CHECK(sync::kPoseIdentityOpening == 8);
    for (uint8_t epoch : {0, 2, 255, 0}) {
        for (unsigned i = 0; i < sync::kPoseIdentityOpening; ++i) {
            const auto b = make(3, epoch, 2020 + i);
            CHECK(DecodePoseFrame(b.data(), b.size(), out, d) && d.weapons[0].objectId == 99);
        }
        const auto bare = make(3, epoch, 2030);
        CHECK(DecodePoseFrame(bare.data(), bare.size(), out, d) && d.weapons[0].objectId == 0);
        // The opening burst must not postpone the normal refresh.
        const unsigned refresh = sync::kPoseIdentityRepeat + sync::kPoseIdentityKeyEvery;
        for (unsigned i = sync::kPoseIdentityOpening + 1; i <= refresh; ++i) {
            const auto b = make(3, epoch, 2030 + i);
            CHECK(DecodePoseFrame(b.data(), b.size(), out, d) && d.weapons[0].objectId == (i == refresh ? 99u : 0u));
        }
    }
    // The two-step decode touches the book only in its second step.
    PoseIdentityBook split;
    snd = sync::PoseIdentitySender{};   // a new stream starts with its identity
    const std::vector<uint8_t> first = make(5, 0, 3000);
    CHECK(DecodePoseEnvelope(first.data(), first.size(), out));
    CHECK(split.For(5, 0)->slot[0].known == false);
    CHECK(DecodePoseBody(first.data(), out, d, &split) && split.For(5, 0)->slot[0].known && split.For(5, 0)->slot[0].classHash == 0xABCDEF01u);
    split.Forget(5);
    CHECK(!split.For(5, 0)->slot[0].known && split.For(0, 0) == nullptr && split.For(uint8_t(kMaxWillies + 1), 0) == nullptr);
}

static void TestPoseRejects() {
    auto bad = [](PoseMsg m) { const auto b = Encode(m); PoseMsg o; return !Decode(b.data(), b.size(), o); };
    PoseMsg m = SomePose();
    m.entity = 0; CHECK(bad(m));
    m = SomePose(); m.entity = uint8_t(kMaxWillies + 1); CHECK(bad(m));
    m = SomePose(); m.entity = uint8_t(kMaxWillies); CHECK(!bad(m));
    m = SomePose(); m.rootX = 1.0e7f; CHECK(!bad(m));                     // the bound itself is allowed
    m = SomePose(); m.rootX = 1.1e7f; CHECK(bad(m));
    m = SomePose(); m.rootY = -1.1e7f; CHECK(bad(m));
    m = SomePose(); m.rootZ = 1.1e7f; CHECK(bad(m));
    m = SomePose(); m.rootZ = std::numeric_limits<float>::quiet_NaN(); CHECK(bad(m));
    m = SomePose(); m.yawDeg = std::numeric_limits<float>::infinity(); CHECK(bad(m));
    m = SomePose(); m.yawDeg = 720.f; CHECK(!bad(m));
    m = SomePose(); m.yawDeg = 721.f; CHECK(bad(m));
    m = SomePose(); m.yawDeg = -721.f; CHECK(bad(m));
    m = SomePose(); m.pose.clear(); CHECK(bad(m));
    m = SomePose(); m.pose.assign(sync::kPoseFrameMaxBytes + 1, 0); CHECK(bad(m));
    m = SomePose(); m.pose[0] ^= 0xFF; CHECK(bad(m));                     // codec version byte
    m = SomePose(); m.pose.pop_back(); CHECK(bad(m));                     // a truncated pose is no pose

    const std::vector<uint8_t> good = Encode(SomePose());
    PoseMsg o;
    std::vector<uint8_t> b = good; b.push_back(0);                        // trailing byte: length no longer the rest
    CHECK(!Decode(b.data(), b.size(), o));
    b = good; b.pop_back();                                               // missing byte
    CHECK(!Decode(b.data(), b.size(), o));
    b = good; b[kPoseMsgHeaderBytes - 2] = uint8_t(b[kPoseMsgHeaderBytes - 2] + 1);   // length field one too big
    CHECK(!Decode(b.data(), b.size(), o));
    b = good; b[kPoseMsgHeaderBytes - 2] = uint8_t(b[kPoseMsgHeaderBytes - 2] - 1);   // one too small
    CHECK(!Decode(b.data(), b.size(), o));
    for (size_t n = 0; n < kPoseMsgHeaderBytes; ++n) CHECK(!Decode(good.data(), n, o));   // cut inside the header
    b = good; b[3] = uint8_t(MsgType::Vitals);                            // another type's header
    CHECK(!Decode(b.data(), b.size(), o));
    b = good; b[2] = uint8_t(kProtocolRevision - 1);                      // another revision
    CHECK(!Decode(b.data(), b.size(), o));
}

static void TestPoseAdmissionAndFrameDecode() {
    const PoseMsg original = SomePose();
    const auto good = Encode(original);
    PoseMsg envelope = original;   // reuse must never expose a previous packet's owning payload
    CHECK(DecodePoseEnvelope(good.data(), good.size(), envelope));
    CHECK(envelope.pose.empty() && envelope.entity == original.entity && envelope.epoch == original.epoch);
    CHECK(envelope.rootX == original.rootX && envelope.rootY == original.rootY && envelope.rootZ == original.rootZ);
    CHECK(envelope.yawDeg == original.yawDeg);
    PoseFrame actual, expected;
    CHECK(DecodePoseFrame(good.data(), good.size(), envelope, actual));
    CHECK(envelope.pose.empty());
    CHECK(sync::DecodePose(original.pose.data(), original.pose.size(), expected));
    CHECK(sync::EncodePose(actual) == sync::EncodePose(expected));

    // An intact outer envelope is not permission to use/relay its payload. Bad codec/version/physics data must
    // survive admission only to fail the full session decode; the owning Decode API must still reject it too.
    auto refusesPayload = [&](const std::vector<uint8_t>& b) {
        CHECK(DecodePoseEnvelope(b.data(), b.size(), envelope));
        CHECK(!DecodePoseFrame(b.data(), b.size(), envelope, actual));
        CHECK(envelope.pose.empty());
        PoseMsg owned;
        CHECK(!Decode(b.data(), b.size(), owned) && owned.pose.empty());
    };
    auto b = good; b[kPoseMsgHeaderBytes] ^= 0xFF; refusesPayload(b);   // wrong codec
    b = good; b[kPoseMsgHeaderBytes + 7] = 8; refusesPayload(b);        // flail head without its weapon
    b = good;                                                        // non-finite pelvis inside an otherwise valid envelope
    const uint32_t nan = 0x7FC00000;
    for (size_t i = 0; i < 4; ++i) b[kPoseMsgHeaderBytes + 10 + i] = uint8_t(nan >> (8 * i));
    refusesPayload(b);
    PoseMsg shortPose = original; shortPose.pose.resize(1); refusesPayload(Encode(shortPose));

    // Every truncation, length mismatch, invalid root and invalid message identity fails the cheap gate too.
    for (size_t n = 0; n < good.size(); ++n) {
        CHECK(!DecodePoseEnvelope(good.data(), n, envelope));
        CHECK(!DecodePoseFrame(good.data(), n, envelope, actual));
    }
    b = good; b.push_back(0); CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    b = good; b[4] = 0; CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    b = good; b[3] = uint8_t(MsgType::Vitals); CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    b = good; b[2] ^= 1; CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    PoseMsg invalid = original; invalid.rootX = std::numeric_limits<float>::infinity();
    b = Encode(invalid); CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    invalid = original; invalid.yawDeg = 721.f;
    b = Encode(invalid); CHECK(!DecodePoseEnvelope(b.data(), b.size(), envelope));
    CHECK(!DecodePoseFrame(nullptr, good.size(), envelope, actual));
    CHECK(!DecodePoseEnvelope(good.data(), kMaxPacket + 1, envelope));
}

static VitalsMsg SomeVitals() {
    VitalsMsg v;
    v.entity = 9; v.flags = 0x5 | kVitalsFlagAsleep; v.health = 77.5f; v.consciousness = 0.25f; v.stamina = 40.f; v.bleeding = 1.5f;
    for (size_t i = 0; i < v.partHealth.size(); ++i) v.partHealth[i] = float(10 * i) + 0.5f;
    v.severed = 0x81; v.dislocated = 0x3;
    v.state = kVitalsStateDowned | kVitalsStateStance | kVitalsStateGiveUp; v.weaponSkill = 0.75f;
    v.neckHealth = 62.f; v.backHealth = 41.f; v.noiseAgo = 0.3f;
    v.noise = 0.4f; v.light = 0.9f; v.moveDislocation = 35.f; v.exhaustion = 12.f;
    return v;
}

// Rev 56: the owner's Vitals ride in the pose's datagram.
static void TestPoseCarriesVitals() {
    PoseMsg m; m.entity = 9; m.epoch = 3; m.rootX = 1.f; m.yawDeg = 90.f;
    sync::PoseFrame pf{}; pf.tsMs = 1234;
    m.pose = sync::EncodePose(pf);
    VitalsMsg v = SomeVitals(); v.epoch = 3;
    const auto both = Encode(m, &v);
    CHECK(both.size() == kPoseMsgHeaderBytes + m.pose.size() + 51 && kTrailerMaxBytes == 51);
    CHECK(Encode(v).size() == kVitalsMsgBytes);
    PoseMsg o; sync::PoseFrame f;
    CHECK(DecodePoseFrame(both.data(), both.size(), o, f) && o.entity == 9 && f.tsMs == 1234);
    CHECK(Decode(both.data(), both.size(), o) && o.pose == m.pose);   // the payload alone, not the trailer
    VitalsMsg ov;
    CHECK(PoseVitals(both.data(), both.size(), ov) && ov.entity == 9 && ov.health == 77.5f && ov.severed == 0x81);
    const auto plain = Encode(m);
    CHECK(DecodePoseFrame(plain.data(), plain.size(), o, f) && !PoseVitals(plain.data(), plain.size(), ov));
    CHECK(PoseVitals(both.data(), both.size(), ov) && Encode(ov) == Encode(v));
    CHECK(half::FromFloat(100.f) == kHalfHundred);
    VitalsMsg sparse;
    sparse.entity = m.entity; sparse.epoch = m.epoch;
    sparse.health = sparse.consciousness = sparse.stamina = sparse.neckHealth = sparse.backHealth = 100;
    sparse.partHealth.fill(100);
    auto small = Encode(m, &sparse);
    CHECK(small.size() == plain.size() + 5);
    CHECK(PoseVitals(small.data(), small.size(), ov) && Encode(ov) == Encode(sparse));
    small[plain.size() + 2] ^= 0x20;
    CHECK(!DecodePoseEnvelope(small.data(), small.size(), o));
    for (size_t n = plain.size() + 1; n < both.size(); ++n) CHECK(!DecodePoseEnvelope(both.data(), n, o));
    for (unsigned bits = 0; bits < 128; ++bits) {
        auto mixed = sparse;
        for (unsigned j = 0; j < 7; ++j) if (bits & (1u << j)) mixed.partHealth[j] = float(j + 1);
        mixed.severed = bits & 1 ? 0x80000001u : 0;
        mixed.dislocated = bits & 2 ? 0x80000004u : 0;
        mixed.noise = bits & 4 ? -0.f : .3f;
        auto bytes = Encode(m, &mixed);
        CHECK(PoseVitals(bytes.data(), bytes.size(), ov) && Encode(ov) == Encode(mixed));
    }
    // Pin all nineteen mask positions independently of the decoder.
    float* fields[] = {&sparse.health, &sparse.consciousness, &sparse.stamina, &sparse.bleeding,
        &sparse.partHealth[0], &sparse.partHealth[1], &sparse.partHealth[2], &sparse.partHealth[3],
        &sparse.partHealth[4], &sparse.partHealth[5], &sparse.partHealth[6], &sparse.weaponSkill,
        &sparse.noise, &sparse.light, &sparse.moveDislocation, &sparse.exhaustion, &sparse.neckHealth,
        &sparse.backHealth, &sparse.noiseAgo};
    for (unsigned i = 0; i < 19; ++i) {
        const float original = *fields[i];
        *fields[i] = 42.f;
        const auto bytes = Encode(m, &sparse);
        const size_t p = plain.size();
        CHECK(bytes.size() == p + 7);
        CHECK((uint32_t(bytes[p]) | uint32_t(bytes[p + 1]) << 8 | uint32_t(bytes[p + 2]) << 16) == (0xA00000u | (1u << i)));
        CHECK(PoseVitals(bytes.data(), bytes.size(), ov) && Encode(ov) == Encode(sparse));
        *fields[i] = original;
    }
    sparse.bleeding = std::numeric_limits<float>::infinity();
    small = Encode(m, &sparse);
    CHECK(!DecodePoseEnvelope(small.data(), small.size(), o));
    VitalsMsg other = v; other.entity = 8;   // another fighter's Vitals: refused
    auto b = Encode(m, &other); CHECK(!DecodePoseEnvelope(b.data(), b.size(), o));
    other = v; other.epoch = 4;              // another epoch: refused
    b = Encode(m, &other); CHECK(!DecodePoseEnvelope(b.data(), b.size(), o));
    b = both; b.pop_back();                  // a cut trailer: refused
    CHECK(!DecodePoseEnvelope(b.data(), b.size(), o) && !PoseVitals(b.data(), b.size(), ov));
    b = both; b.push_back(0);                // trailing junk after the Vitals: refused
    CHECK(!DecodePoseEnvelope(b.data(), b.size(), o));
}

static void TestVitals() {
    const VitalsMsg v = SomeVitals();
    const auto bytes = Encode(v);
    VitalsMsg o;
    CHECK(Decode(bytes.data(), bytes.size(), o));
    CHECK(o.entity == 9 && o.flags == (0x5 | kVitalsFlagAsleep) && o.health == 77.5f && o.consciousness == 0.25f && o.stamina == 40.f && o.bleeding == 1.5f);
    for (size_t i = 0; i < o.partHealth.size(); ++i) CHECK(o.partHealth[i] == v.partHealth[i]);
    CHECK(o.severed == 0x81 && o.dislocated == 0x3);
    CHECK(o.state == (kVitalsStateDowned | kVitalsStateStance | kVitalsStateGiveUp) && o.weaponSkill == 0.75f);
    // Rev 56: half floats, 11 significant bits (0.3, 0.4 and 0.9 are not exact in binary16).
    auto near = [](float a, float b) { return std::fabs(a - b) <= std::fabs(b) / 1024.f; };
    CHECK(o.neckHealth == 62.f && o.backHealth == 41.f && near(o.noiseAgo, 0.3f));
    CHECK(near(o.noise, 0.4f) && near(o.light, 0.9f) && o.moveDislocation == 35.f && o.exhaustion == 12.f);
    CHECK(bytes.size() == 4 + 3 + 19 * 2 + 8 + 1);
    {   // range: clamped at +-65504, signs and zero kept, subnormals close
        VitalsMsg x = v; x.health = 1e9f; x.stamina = -0.f; x.bleeding = -123.456f; x.noise = 1e-6f;
        const auto b = Encode(x); VitalsMsg y;
        CHECK(Decode(b.data(), b.size(), y) && y.health == 65504.f && y.stamina == 0.f && near(y.bleeding, -123.456f) && std::fabs(y.noise - 1e-6f) < 6e-8f);
        for (float f = -70000.f; f < 70000.f; f += 13.37f) {
            const float r = half::ToFloat(half::FromFloat(f)), want = std::clamp(f, -65504.f, 65504.f);
            CHECK(std::fabs(r - want) <= std::fabs(want) / 2048.f + 1e-7f);
        }
    }
    auto bad = [](VitalsMsg m) { const auto b = Encode(m); VitalsMsg x; return !Decode(b.data(), b.size(), x); };
    VitalsMsg m = v; m.entity = 0; CHECK(bad(m));
    m = v; m.entity = uint8_t(kMaxWillies + 1); CHECK(bad(m));
    m = v; m.flags = 0x10; CHECK(bad(m));
    m = v; m.flags = 0xF; CHECK(!bad(m));
    m = v; m.health = std::numeric_limits<float>::quiet_NaN(); CHECK(bad(m));
    m = v; m.partHealth[6] = std::numeric_limits<float>::infinity(); CHECK(bad(m));
    m = v; m.neckHealth = std::numeric_limits<float>::quiet_NaN(); CHECK(bad(m));
    m = v; m.exhaustion = std::numeric_limits<float>::infinity(); CHECK(bad(m));
    std::vector<uint8_t> b = bytes; b.push_back(0); CHECK(!Decode(b.data(), b.size(), o));
    b = bytes; b.pop_back(); CHECK(!Decode(b.data(), b.size(), o));
}

static combat::HitClaim SomeClaim() {
    combat::HitClaim c;
    c.claimId = 77; c.attacker = 2; c.victim = 1; c.attackerTsMs = 99999;
    c.hitBone = "head"; c.location = V3{ 1, 2, 3 }; c.normal = V3{ 0, 0, 1 }; c.hitVelocity = V3{ 500, 0, 0 };
    c.hitImpulse = V3{ 40, 0, 0 }; c.cuttingPower = 1.5; c.rigidity = 0.4; c.source = combat::StrikeSource::WeaponRight;
    c.strikeComponent = "Blade";
    return c;
}

static void TestClaims() {
    const combat::HitClaim c = SomeClaim();
    const auto claimBytes = Encode(HitClaimMsg{ c });
    const auto fxBytes = Encode(HitFxMsg{ c });
    HitClaimMsg hc;
    HitFxMsg fx;
    CHECK(Decode(claimBytes.data(), claimBytes.size(), hc));
    CHECK(hc.claim.claimId == 77 && hc.claim.attacker == 2 && hc.claim.victim == 1 && hc.claim.hitBone == "head");
    CHECK(hc.claim.cuttingPower == 1.5 && hc.claim.source == combat::StrikeSource::WeaponRight && hc.claim.strikeComponent == "Blade");
    CHECK(Decode(fxBytes.data(), fxBytes.size(), fx));
    CHECK(fx.claim.claimId == 77 && fx.claim.hitImpulse.x == 40);
    CHECK(!Decode(claimBytes.data(), claimBytes.size(), fx));             // a claim is not an effect, nor the reverse
    CHECK(!Decode(fxBytes.data(), fxBytes.size(), hc));
    auto bad = [](combat::HitClaim x) { const auto b = Encode(HitClaimMsg{ x }); HitClaimMsg o; return !Decode(b.data(), b.size(), o); };
    combat::HitClaim m = c; m.victim = m.attacker; CHECK(bad(m));
    m = c; m.attacker = 0; CHECK(bad(m));
    m = c; m.victim = uint8_t(kMaxWillies + 1); CHECK(bad(m));
    m = c; m.attacker = uint8_t(kMaxWillies); CHECK(!bad(m));
    std::vector<uint8_t> b = claimBytes; b.push_back(0); CHECK(!Decode(b.data(), b.size(), hc));
    b = claimBytes; b.pop_back(); CHECK(!Decode(b.data(), b.size(), hc));
    // Test 5: a rock thrown at a stand-in is a claim struck by that prop, with its id and its velocity at the contact.
    combat::HitClaim rock = c;
    combat::Xform bone;
    bone.rot = sync::Q4{ 0, 0, 0, 1 };
    combat::StruckByProp(rock, MakeLevelPropId(14), V3{ 300, 0, -50 }, bone);
    const auto rockBytes = Encode(HitClaimMsg{ rock });
    CHECK(Decode(rockBytes.data(), rockBytes.size(), hc));
    CHECK(hc.claim.striker == combat::StrikerKind::Prop && hc.claim.propId == MakeLevelPropId(14));
    CHECK(hc.claim.propVelocity.x == 300 && hc.claim.propVelocity.z == -50 && hc.claim.source == combat::StrikeSource::Body);
    const auto rockFx = Encode(HitFxMsg{ rock });
    CHECK(Decode(rockFx.data(), rockFx.size(), fx) && fx.claim.propId == MakeLevelPropId(14));
    m = rock; m.source = combat::StrikeSource::WeaponRight; CHECK(bad(m));
    m = rock; m.propId = 0; CHECK(bad(m));
    // Rev 25: a lodged blade's damage (stabs) is a claim of striker kind Stuck, carrying Get Damage's Raw Damage.
    combat::HitClaim stab = c;
    stab.striker = combat::StrikerKind::Stuck; stab.rawDamage = 3500; stab.hitBone = "spine_03";
    const auto stabBytes = Encode(HitClaimMsg{ stab });
    CHECK(Decode(stabBytes.data(), stabBytes.size(), hc));
    CHECK(hc.claim.striker == combat::StrikerKind::Stuck && hc.claim.rawDamage == 3500 && hc.claim.hitBone == "spine_03");
    CHECK(hc.claim.source == combat::StrikeSource::WeaponRight && hc.claim.cuttingPower == 1.5);
    CHECK(!bad(stab));
    for (size_t n = 0; n < stabBytes.size(); ++n) CHECK(!Decode(stabBytes.data(), n, hc));   // every truncation fails
    m = stab; m.rawDamage = 0; CHECK(bad(m));                                   // nothing to apply
    m = stab; m.rawDamage = combat::kMaxStuckRawDamage * 2; CHECK(bad(m));     // out of range
    m = stab; m.source = combat::StrikeSource::Body; CHECK(bad(m));             // no blade
    m = c; m.rawDamage = 100; CHECK(!bad(m));                                   // only a Stuck claim has a damage: another's is not sent (rev 57)
    { const auto nb = Encode(HitClaimMsg{ m }); HitClaimMsg o; CHECK(Decode(nb.data(), nb.size(), o) && o.claim.rawDamage == 0); }
}

// Batch (rev 57): a tick's Pose / Vitals / BodyState messages in one datagram.
static void TestBatch() {
    sync::PoseIdentitySender snd;
    PoseMsg m = SomePose(); PoseFrame f = SomeFrame();
    std::vector<std::vector<uint8_t>> items;
    for (uint8_t e = 1; e <= 5; ++e) { f.tsMs = 1000 + e; m.entity = e; sync::EncodePoseInto(f, m.pose, &snd); items.push_back(Encode(m)); }
    VitalsMsg v; v.entity = 2; items.push_back(Encode(v));
    { Writer w; w.header(MsgType::BodyState); w.u8(1); items.push_back(w.buf); }   // typed by its header; its own decoder checks the body
    std::vector<uint8_t> out;
    const size_t k = EncodeBatch(items, out);
    CHECK(k >= 1 && k <= items.size() && out.size() <= kMaxBatchBytes);
    size_t fit = 0, bytes = kBatchHeader; for (const auto& it : items) { if (bytes + 2 + it.size() > kMaxBatchBytes || fit == kMaxBatchItems) break; bytes += 2 + it.size(); ++fit; }
    BatchView view;
    CHECK(Decode(out.data(), out.size(), view) && view.count == fit);
    for (size_t i = 0; i < view.count; ++i) {
        CHECK(view.items[i].data() >= out.data() && view.items[i].data() + view.items[i].size() <= out.data() + out.size());
        CHECK(std::equal(view.items[i].begin(), view.items[i].end(), items[i].begin(), items[i].end()));
    }
    CHECK(!Decode(out.data(), out.size() - 1, view) && view.count == 0);
    CHECK(!Decode(nullptr, 10, view) && view.count == 0);
    CHECK(k == fit && out.size() == bytes);                     // the longest prefix that fits, no more and no less
    BatchMsg b;
    CHECK(Decode(out.data(), out.size(), b) && b.items.size() == k);
    for (size_t i = 0; i < k; ++i) CHECK(b.items[i] == items[i]);
    PoseMsg back; CHECK(Decode(b.items[0].data(), b.items[0].size(), back) && back.entity == 1);
    // A small batch holds everything; the last (BodyState) item is allowed.
    std::vector<std::vector<uint8_t>> two = {items[5], items[6]};
    CHECK(EncodeBatch(two, out) == 2 && Decode(out.data(), out.size(), b) && b.items.size() == 2 && b.items[1] == items[6]);
    // The encoder refuses what a batch may not hold: another type, a batch, an empty or foreign-revision item; one over the limit.
    { Writer w; w.header(MsgType::Chat); std::vector<std::vector<uint8_t>> bad = {w.buf, items[0]}; CHECK(EncodeBatch(bad, out) == 0); }
    { std::vector<std::vector<uint8_t>> nested = {out}; CHECK(EncodeBatch(nested, out) == 0); }
    { std::vector<std::vector<uint8_t>> e = {std::vector<uint8_t>{}}; CHECK(EncodeBatch(e, out) == 0); }
    { std::vector<uint8_t> huge = items[0]; huge.resize(kMaxBatchBytes); std::vector<std::vector<uint8_t>> h = {huge}; CHECK(EncodeBatch(h, out) == 0); }
    CHECK(EncodeBatch({}, out) == 0);
    // Hostile bytes.
    std::vector<uint8_t> good; CHECK(EncodeBatch(two, good) == 2);
    CHECK(!Decode(good.data(), good.size() - 1, b));                   // truncated
    { std::vector<uint8_t> x = good; x.push_back(0); CHECK(!Decode(x.data(), x.size(), b)); }   // trailing byte
    { std::vector<uint8_t> x = good; x[kBatchHeader - 1] = 0; CHECK(!Decode(x.data(), x.size(), b)); }   // none
    { std::vector<uint8_t> x = good; x[kBatchHeader - 1] = 3; CHECK(!Decode(x.data(), x.size(), b)); }   // one more than there is
    { std::vector<uint8_t> x = good; x[kBatchHeader - 1] = uint8_t(kMaxBatchItems + 1); CHECK(!Decode(x.data(), x.size(), b)); }
    { std::vector<uint8_t> x = good; x[kBatchHeader] = 0; x[kBatchHeader + 1] = 0; CHECK(!Decode(x.data(), x.size(), b)); }   // an empty item
    { std::vector<uint8_t> x = good; x[kBatchHeader] = 0xFF; x[kBatchHeader + 1] = 0xFF; CHECK(!Decode(x.data(), x.size(), b)); }   // a length past the datagram
    { std::vector<uint8_t> x = good; x[kBatchHeader + 2 + 3] = uint8_t(MsgType::Chat); CHECK(!Decode(x.data(), x.size(), b)); }   // an item of a type a batch may not hold
    { std::vector<uint8_t> x = good; x[kBatchHeader + 2 + 2] ^= 1; CHECK(!Decode(x.data(), x.size(), b)); }   // an item of another revision
    { std::vector<uint8_t> x(kMaxBatchBytes + 1, 0); CHECK(!Decode(x.data(), x.size(), b)); }
    // Random damage never crashes and never decodes to something the encoder would not make.
    std::mt19937 rng(5);
    for (int i = 0; i < 4000; ++i) {
        std::vector<uint8_t> x = good;
        for (int j = 0; j < 1 + int(rng() % 4); ++j) x[rng() % x.size()] ^= uint8_t(1u << (rng() % 8));
        BatchMsg y;
        if (Decode(x.data(), x.size(), y)) { std::vector<uint8_t> re; CHECK(EncodeBatch(y.items, re) == y.items.size() && re == x); }
    }
}

int main() {
    TestPoseRoundTrip();
    TestPoseIdentityBook();
    TestPoseRejects();
    TestPoseAdmissionAndFrameDecode();
    TestVitals();
    TestPoseCarriesVitals();
    TestClaims();
    TestBatch();
    std::printf(g_fail ? "%d FAILED\n" : "all owner protocol tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
