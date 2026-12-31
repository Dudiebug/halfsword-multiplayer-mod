// Protocol revision 9: owner authority. Every machine simulates the fighters it owns (its own player; the host also
// its bots) and streams them; everyone else shows them as stand-ins (sync/hsm_standin.h). The host relays.
//   Pose     unreliable, 60 Hz per owned fighter: capsule root and yaw plus the HSMP pose codec (sync/hsm_pose_codec.h)
//   Vitals   unreliable, 15 Hz per owned fighter: health, parts, severed and dislocated parts, dead/fallen/KO
//   HitClaim reliable: an attacker's "Deal Complex Damage" on a stand-in, for the victim's owner to replay
//   HitFx    reliable: the same claim, forwarded by the host to everyone else, cosmetic only
#pragma once
#include "combat/hsm_claim.h"
#include "hsm_protocol.h"
#include "sync/hsm_handoff.h"
#include "sync/hsm_pose_codec.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace hsm {

constexpr float kMaxRootCoord = 1.0e7f;   // cm; a level is far smaller, anything beyond is garbage
constexpr size_t kPoseMsgHeaderBytes = 4 + 2 + 4 * 4 + 2;   // message header, entity and epoch, root and yaw, payload length
constexpr size_t kPoseMsgMaxBytes = kPoseMsgHeaderBytes + sync::kPoseFrameMaxBytes;
constexpr size_t kUnfragmentedBytes = 1200;   // Steam splits a larger unreliable message, and one lost piece loses it
static_assert(kPoseMsgMaxBytes <= kUnfragmentedBytes, "a pose must travel as one datagram");

struct PoseMsg {
    uint8_t entity = 0;
    uint8_t epoch = 0;                        // rev 32: the sender's hand-off epoch for entity (sync/hsm_handoff.h)
    float rootX = 0, rootY = 0, rootZ = 0;   // the owner's capsule (actor) location, cm
    float yawDeg = 0;                         // the owner's actor yaw
    std::vector<uint8_t> pose;                // sync::EncodePose bytes
};

static_assert(sync::kPoseFrameMaxBytes <= 0xFFFF, "pose payload length is a u16");
constexpr size_t kVitalsMsgBytes = 4 + 3 + 19 * 2 + 8 + 1;   // rev 56: half floats
static_assert(kPoseMsgMaxBytes + kVitalsMsgBytes <= kUnfragmentedBytes, "a pose with its Vitals must travel as one datagram");

struct VitalsMsg {
    uint8_t entity = 0;
    uint8_t epoch = 0;                      // rev 32: the sender's hand-off epoch for entity (sync/hsm_handoff.h)
    uint8_t flags = 0;                      // bit0 dead, bit1 fallen, bit2 knocked out, bit3 asleep (rev 44, kVitalsFlagAsleep)
    float health = 0, consciousness = 0, stamina = 0, bleeding = 0;
    std::array<float, 7> partHealth{};      // head, upper body, lower body, arm R, arm L, leg R, leg L
    uint32_t severed = 0;                   // bit per Enum_DismembermentPart value
    uint32_t dislocated = 0;                // bit per dislocatable joint (phase 4)
    // Rev 30: the fields other fighters' code reads on this fighter's stand-in (sync audit items 1, 9, 23, 30): bots'
    // target choice, sight and hearing. kVitalsState* bits, then Willie_BP values.
    uint8_t state = 0;
    float weaponSkill = 0;                  // Weapon Skill (Temp) 0..1
    float noise = 0, light = 0;             // Total Noise, In Light Meter
    float moveDislocation = 0;              // |Movement Dislocation|
    float exhaustion = 0;
    // Rev 44 (game build 26568321): the neck and back have a health of their own (the voice's gates read the neck's), and
    // bots hear Total Noise plus Noise Produced Second Ago. All Body Tonus (rev 30) is gone with the game's parry roll.
    float neckHealth = 0, backHealth = 0, noiseAgo = 0;
};
constexpr uint8_t kVitalsFlagAsleep = 0x08;
constexpr uint8_t kVitalsFlagsMask = 0x0F;
// Build 26568321: the stance is Combat Stance (Any_Guarding before), the hands R/L Hand Active (R/L_Guarding before).
constexpr uint8_t kVitalsStateDowned = 1, kVitalsStateStance = 2, kVitalsStateHandR = 4, kVitalsStateHandL = 8,
                  kVitalsStateCrouched = 16, kVitalsStateThrustR = 32, kVitalsStateThreatening = 64, kVitalsStateGiveUp = 128;

// Rev 56: Vitals' 19 values travel as IEEE half floats (binary16: 11 significant bits, ~0.05%; finite values past
// +-65504 are clamped), 92 -> 54 bytes. NaN and infinity stay NaN and infinity, and Decode refuses them as before.
namespace half {
inline uint16_t FromFloat(float f) {
    if (std::isnan(f)) return 0x7E00;
    const uint16_t s = std::signbit(f) ? 0x8000 : 0;
    float a = std::fabs(f);
    if (std::isinf(a)) return uint16_t(s | 0x7C00);
    if (a > 65504.f) a = 65504.f;
    if (a < 6.103515625e-05f) return uint16_t(s | uint16_t(std::lround(a / 5.9604644775390625e-08f)));   // subnormal (1024 = the smallest normal)
    int e = 0;
    const float fr = std::frexp(a, &e);   // a = fr * 2^e, fr in [0.5, 1)
    int E = e - 1 + 15;
    long mant = std::lround((fr * 2.f - 1.f) * 1024.f);
    if (mant == 1024) { mant = 0; ++E; }
    if (E >= 31) { E = 30; mant = 1023; }
    return uint16_t(s | uint16_t(E << 10) | uint16_t(mant));
}
inline float ToFloat(uint16_t h) {
    const int E = (h >> 10) & 31, mant = h & 1023;
    float v;
    if (E == 0) v = std::ldexp(float(mant), -24);
    else if (E == 31) v = mant ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    else v = std::ldexp(1.f + float(mant) / 1024.f, E - 15);
    return (h & 0x8000) ? -v : v;
}
}  // namespace half

// Rev 60 pose trailers inherit the entity and lease epoch. A three-byte mask says which
// of the 19 halves and two injury masks differ from their fixed defaults. This never
// depends on an earlier Vitals update. Standalone messages retain the full body.
constexpr uint16_t kHalfHundred = 0x5640;
constexpr uint32_t kTrailerTag = 0xA00000;
constexpr size_t kTrailerMaxBytes = kVitalsMsgBytes - 6 + 3;
inline void PutVitalsBody(Writer& w, const VitalsMsg& m, bool compact) {
    const size_t start = w.buf.size();
    if (compact) w.buf.resize(start + 3);
    uint32_t mask = kTrailerTag, bit = 1;
    auto h = [&](float f, uint16_t fallback = 0) {
        const uint16_t v = half::FromFloat(f);
        if (!compact || v != fallback) { mask |= bit; w.u16(v); }
        bit <<= 1;
    };
    w.u8(m.flags);
    h(m.health, kHalfHundred); h(m.consciousness, kHalfHundred); h(m.stamina, kHalfHundred); h(m.bleeding);
    for (float ph : m.partHealth) h(ph, kHalfHundred);
    if (!compact || m.severed) { mask |= 1u << 19; w.u32(m.severed); }
    if (!compact || m.dislocated) { mask |= 1u << 20; w.u32(m.dislocated); }
    w.u8(m.state); h(m.weaponSkill); h(m.noise); h(m.light); h(m.moveDislocation); h(m.exhaustion);
    h(m.neckHealth, kHalfHundred); h(m.backHealth, kHalfHundred); h(m.noiseAgo);
    if (compact) for (unsigned i = 0; i < 3; ++i) w.buf[start + i] = uint8_t(mask >> (8 * i));
}
inline std::vector<uint8_t> Encode(const VitalsMsg& m) {
    Writer w; w.buf.reserve(kVitalsMsgBytes);
    w.header(MsgType::Vitals); w.u8(m.entity); w.u8(m.epoch);
    PutVitalsBody(w, m, false);
    return std::move(w.buf);
}
inline bool GetVitalsBody(Reader& r, VitalsMsg& m, uint32_t mask) {
    bool finite = true;
    uint32_t bit = 1;
    auto h = [&](float fallback = 0.f) {
        const float f = mask & bit ? half::ToFloat(r.u16()) : fallback;
        bit <<= 1;
        finite = finite && std::isfinite(f);
        return f;
    };
    m.flags = r.u8(); m.health = h(100); m.consciousness = h(100); m.stamina = h(100); m.bleeding = h();
    for (float& ph : m.partHealth) ph = h(100);
    m.severed = mask & (1u << 19) ? r.u32() : 0;
    m.dislocated = mask & (1u << 20) ? r.u32() : 0;
    m.state = r.u8(); m.weaponSkill = h(); m.noise = h(); m.light = h(); m.moveDislocation = h(); m.exhaustion = h();
    m.neckHealth = h(100); m.backHealth = h(100); m.noiseAgo = h();
    return r.done() && finite && m.entity >= 1 && m.entity <= kMaxWillies && (m.flags & ~kVitalsFlagsMask) == 0;
}
inline bool Decode(const uint8_t* d, size_t n, VitalsMsg& m) {
    Reader r(d, n); MsgType t; if (!r.header(t) || t != MsgType::Vitals) return false;
    m.entity = r.u8(); m.epoch = r.u8();
    return GetVitalsBody(r, m, 0x1FFFFF);
}

inline std::vector<uint8_t> Encode(const PoseMsg& m, const VitalsMsg* vitals = nullptr) {
    if (vitals && (vitals->entity != m.entity || vitals->epoch != m.epoch)) return {};
    Writer w; w.buf.reserve(kPoseMsgHeaderBytes + m.pose.size() + (vitals ? kTrailerMaxBytes : 0)); w.header(MsgType::Pose);
    w.u8(m.entity); w.u8(m.epoch); w.f32(m.rootX); w.f32(m.rootY); w.f32(m.rootZ); w.f32(m.yawDeg);
    w.u16(uint16_t(m.pose.size()));                 // kPoseFrameMaxBytes fits (static_assert below)
    w.buf.insert(w.buf.end(), m.pose.begin(), m.pose.end());
    if (vitals) PutVitalsBody(w, *vitals, true);
    return std::move(w.buf);
}
inline size_t PosePayloadLen(const uint8_t* d) { return size_t(d[kPoseMsgHeaderBytes - 2]) | (size_t(d[kPoseMsgHeaderBytes - 1]) << 8); }
// Cheap transport admission only: validates framing, identity range and finite root/yaw, without decoding the
// skeleton or copying payload bytes. The session MUST call DecodePoseFrame before applying or relaying a pose.
// m receives the envelope fields only; its owning payload is cleared, including when a previous packet used it.
inline bool DecodePoseEnvelope(const uint8_t* d, size_t n, PoseMsg& m, VitalsMsg* trailer = nullptr) {
    if (trailer) trailer->entity = 0;   // zero means absent on a successful decode
    m.pose.clear();
    if (!d || n > kMaxPacket) return false;
    Reader r(d, n); MsgType t; if (!r.header(t) || t != MsgType::Pose) return false;
    m.entity = r.u8(); m.epoch = r.u8(); m.rootX = r.f32(); m.rootY = r.f32(); m.rootZ = r.f32(); m.yawDeg = r.f32();
    const size_t len = r.u16();
    if (!r.ok() || m.entity == 0 || m.entity > kMaxWillies) return false;
    if (std::fabs(m.rootX) > kMaxRootCoord || std::fabs(m.rootY) > kMaxRootCoord || std::fabs(m.rootZ) > kMaxRootCoord) return false;
    if (std::fabs(m.yawDeg) > 720.f) return false;
    if (len == 0 || len > sync::kPoseFrameMaxBytes || n < kPoseMsgHeaderBytes + len) return false;
    if (n == kPoseMsgHeaderBytes + len) return true;   // payload = the rest
    VitalsMsg scratch;
    VitalsMsg& v = trailer ? *trailer : scratch;
    Reader body(d + kPoseMsgHeaderBytes + len, n - kPoseMsgHeaderBytes - len);
    uint32_t mask = body.u16();
    mask |= uint32_t(body.u8()) << 16;
    if ((mask & 0xE00000u) != kTrailerTag) return false;
    v.entity = m.entity; v.epoch = m.epoch;
    return GetVitalsBody(body, v, mask);
}
// The Vitals a pose message carries (rev 56); false when it carries none or is not a valid pose message.
inline bool PoseVitals(const uint8_t* d, size_t n, VitalsMsg& v) {
    PoseMsg m;
    return DecodePoseEnvelope(d, n, m, &v) && v.entity != 0;
}

// Rev 57: a pose frame carries each weapon's identity (class, object id, blade) only on a change and every half second
// (sync/hsm_pose_codec.h PoseIdentitySender), so a receiver keeps the last one of every stream. One cache per fighter,
// forgotten when its lease epoch changes (another machine simulates it then and starts its own sequence).
class PoseIdentityBook {
public:
    sync::PoseIdentityCache* For(uint8_t entity, uint8_t epoch) {
        if (entity == 0 || entity > kMaxWillies) return nullptr;
        Entry& e = e_[entity];
        if (!e.used || e.epoch != epoch) { e = Entry{}; e.used = true; e.epoch = epoch; }
        return &e.cache;
    }
    // Only for an admitted envelope relayed by the host. A second grant or a return
    // can also beat the table. Never replace a newer pending weapon with a delayed one.
    void Prime(const uint8_t* d, const PoseMsg& m, sync::PoseFrame& scratch) {
        if (!sync::LeaseEntity(m.entity)) return;
        Entry& p = e_[m.entity];
        const bool same = p.used && p.epoch == m.epoch;
        if (p.used && !same && !sync::EpochNewer(m.epoch, p.epoch)) return;
        auto cache = same ? p.cache : sync::PoseIdentityCache{};
        if (!sync::DecodePose(d + kPoseMsgHeaderBytes, PosePayloadLen(d), scratch, &cache)) return;
        // A quiet pose can arrive first. Merge delayed explicit updates per
        // hand, but never roll the pending lease back to an older clock.
        if (same && double(scratch.tsMs) + sync::kPlayRestartBackMs < p.cache.latestMs) return;
        p = {true, m.epoch, cache};
    }
    // Only an installed lease may take the early identity seen through the host.
    void TakePending(uint8_t entity, uint8_t epoch, PoseIdentityBook& pending) {
        if (entity == 0 || entity > kMaxWillies) return;
        Entry& p = pending.e_[entity];
        if (!p.used || sync::EpochNewer(p.epoch, epoch)) return;
        if (p.epoch == epoch) e_[entity] = p;
        p = {};
    }
    void Forget(uint8_t entity) { if (entity >= 1 && entity <= kMaxWillies) e_[entity] = Entry{}; }
    void Clear() { for (Entry& e : e_) e = Entry{}; }
private:
    struct Entry { bool used = false; uint8_t epoch = 0; sync::PoseIdentityCache cache; };
    std::array<Entry, kMaxWillies + 1> e_{};
};

// Complete validation and decoding directly from the received bytes, with no payload allocation. The same path
// is used for host relays, direct mesh traffic and detour payloads; callers still check sender/lease/epoch.
// book: the receiving machine's identity caches (null: a frame without identity decodes unidentified).
inline bool DecodePoseFrame(const uint8_t* d, size_t n, PoseMsg& m, sync::PoseFrame& frame, PoseIdentityBook* book = nullptr) {
    if (!DecodePoseEnvelope(d, n, m)) return false;
    return sync::DecodePose(d + kPoseMsgHeaderBytes, PosePayloadLen(d), frame, book ? book->For(m.entity, m.epoch) : nullptr);
}
// The two steps apart, for a receiver that checks who may stream that fighter before a frame touches its identity cache:
// DecodePoseEnvelope, the checks, then this on the same bytes and the envelope it filled.
inline bool DecodePoseBody(const uint8_t* d, const PoseMsg& m, sync::PoseFrame& frame, PoseIdentityBook* book) {
    return sync::DecodePose(d + kPoseMsgHeaderBytes, PosePayloadLen(d), frame, book ? book->For(m.entity, m.epoch) : nullptr);
}

// Owning protocol API: retain the exact payload for callers which need to re-encode it. Never copy invalid data.
inline bool Decode(const uint8_t* d, size_t n, PoseMsg& m, sync::PoseFrame* frame = nullptr, PoseIdentityBook* book = nullptr) {
    sync::PoseFrame scratch;
    if (!DecodePoseFrame(d, n, m, frame ? *frame : scratch, book)) return false;
    m.pose.assign(d + kPoseMsgHeaderBytes, d + kPoseMsgHeaderBytes + PosePayloadLen(d));
    return true;
}

// HitClaim and HitFx carry the same claim; the type says what the receiver may do with it.
struct HitClaimMsg { combat::HitClaim claim; };
struct HitFxMsg { combat::HitClaim claim; };

namespace detail {
inline std::vector<uint8_t> EncodeClaim(MsgType type, const combat::HitClaim& c) {
    Writer w; w.header(type); combat::PutClaim(w, c); return w.buf;
}
inline bool DecodeClaim(const uint8_t* d, size_t n, MsgType type, combat::HitClaim& c) {
    if (n > kMaxPacket) return false;
    Reader r(d, n); MsgType t; if (!r.header(t) || t != type) return false;
    if (!combat::GetClaim(r, c)) return false;
    return c.attacker >= 1 && c.attacker <= kMaxWillies && c.victim >= 1 && c.victim <= kMaxWillies && c.attacker != c.victim;
}
}  // namespace detail

inline std::vector<uint8_t> Encode(const HitClaimMsg& m) { return detail::EncodeClaim(MsgType::HitClaim, m.claim); }
inline bool Decode(const uint8_t* d, size_t n, HitClaimMsg& m) { return detail::DecodeClaim(d, n, MsgType::HitClaim, m.claim); }
inline std::vector<uint8_t> Encode(const HitFxMsg& m) { return detail::EncodeClaim(MsgType::HitFx, m.claim); }
inline bool Decode(const uint8_t* d, size_t n, HitFxMsg& m) { return detail::DecodeClaim(d, n, MsgType::HitFx, m.claim); }

}  // namespace hsm
