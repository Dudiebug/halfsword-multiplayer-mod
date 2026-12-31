// Pose delta coding (protocol rev 60).
//
// A delta frame is a lossless transform of a key frame (sync/hsm_pose_codec.h, codec v4) against an earlier key frame of the
// same stream that the receiver holds (its baseline): every integer field the key frame is made of is sent as the difference
// from the baseline's, or as itself where the baseline has no such field. The receiver rebuilds the exact
// key frame bytes (PoseKeyOf) and decodes those as before, so a delta changes the framing and never the pose: the same
// key frame comes out of every path, which lets any machine's copy of a stream frame serve as a baseline for any other.
//
// Layout (payload of a Pose message, in place of the key frame): kPoseDeltaVersion, the baseline's time (u32, its stream
// time), a check of the baseline (u16, PoseKeyCheck of its bytes: a receiver whose frame of that time is different drops the
// delta instead of decoding a wrong pose), then a bit stream: the frame's age past the baseline, the header fields (step,
// flags, grip: a "same" bit or the value; pelvis position as the difference of its float bit patterns; skeleton scale), then
// the quaternion selectors and three rotation orders. A repeat after the step skips the rest. V7 uses
// bounded Rice codes for child rotations and body velocities. The root and equipment keep Exp-Golomb.
#pragma once
#include "sync/hsm_pose_codec.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <span>
#include <vector>

namespace hsm::sync {

constexpr uint8_t kPoseDeltaVersion = 7;
constexpr size_t kPoseDeltaHeaderBytes = 1 + 4 + 2;
constexpr uint32_t kPoseDeltaMaxAgeMs = 500;   // a sender never codes against an older baseline (a receiver keeps kPoseRingMs)

namespace pdelta {

// How a field travels in a delta frame.
enum Kind : uint8_t {
    kRaw,      // quaternion largest index, hand and identity bits: a change of one changes what follows
    kSame,     // a bit: as the baseline's; else as itself (mask, class hash, object id)
    kSigned,   // a two's complement field
    kMu,       // an 8-bit mu-law code (sign + magnitude)
};

// Every field a v4 key frame can hold has a fixed slot, so a field of the frame finds the baseline's field of the same meaning.
constexpr uint16_t kSlotRoot = 0;                                                     // li, c0..c2
constexpr uint16_t kSlotChild = kSlotRoot + 4;                                         // + (bone-1)*4: li, c0..c2
constexpr uint16_t kSlotVel = kSlotChild + 4 * detail::kNumChildBones;                         // + body*6 + c (lin xyz, ang xyz)
constexpr uint16_t kSlotMask = kSlotVel + 6 * kPoseSentVelBodies;                      // override mask
constexpr uint16_t kSlotOvr = kSlotMask + 1;                                           // + (bone-1)*3 + c
constexpr uint16_t kWeaponSlots = 22;                                                  // hand, ident, pos3, li, q3, vel6, class, base3, tip3
constexpr uint16_t kSlotWeapon = kSlotOvr + 3 * detail::kNumChildBones;                        // + wi*kWeaponSlots
constexpr uint16_t kHeadSlots = 13;                                                    // pos3, li, q3, vel6
constexpr uint16_t kSlotHead = kSlotWeapon + kPoseWeapons * kWeaponSlots;              // + wi*kHeadSlots
constexpr uint16_t kSlotId = kSlotHead + kPoseWeapons * kHeadSlots;                    // + wi*2: lo, hi
constexpr uint16_t kSlotCount = kSlotId + 2 * kPoseWeapons;

// Exp-Golomb orders, from tools/netbench/pose_bench.cpp on the 2026-11-05 recordings (baselines 3-12 frames old).
constexpr unsigned kKWeaponVel = 4, kKOvr = 0, kKWeaponPos = 5, kKWeaponQ = 8, kKBlade = 0,
                   kKHeadPos = 5, kKHeadQ = 8, kKPelvis = 14, kKScale = 3, kKAge = 4;
constexpr unsigned kMaxEgPrefix = 34;   // a longer run of ones is malformed (no field needs more than 33 bits)

struct Field {
    uint16_t slot = 0;
    uint8_t bits = 0, kind = kRaw, ctx = 0, k = 0;   // ctx: a field is diffed only against one of the same ctx (a quaternion's li)
    uint32_t v = 0;
};

inline int32_t SignExt(uint32_t v, unsigned bits) {
    if (bits >= 32) return int32_t(v);
    const unsigned sh = 32 - bits;
    return int32_t(uint32_t(v << sh)) >> sh;
}
inline uint32_t Mask(unsigned bits) { return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u); }
inline uint32_t ZigZag(int32_t d) { return (uint32_t(d) << 1) ^ uint32_t(d >> 31); }
inline int32_t UnZigZag(uint32_t u) { return int32_t(u >> 1) ^ -int32_t(u & 1u); }
// A mu-law code as a number that moves with the value: 0..127 positive, 0x80..0xFF as -1..-128 (0x80, "minus zero", is its
// own number, so every code maps back to itself).
inline int32_t MuSigned(uint32_t c) { return (c & 0x80u) ? -1 - int32_t(c & 0x7Fu) : int32_t(c & 0x7Fu); }
inline uint32_t MuCode(int32_t x) { return x >= 0 ? uint32_t(x) : (0x80u | uint32_t(-1 - x)); }

inline void PutWide(detail::BitWriter& w, uint64_t v, unsigned bits) {
    if (bits > 32) { w.Put(uint32_t(v), 32); w.Put(uint32_t(v >> 32), bits - 32); }
    else w.Put(uint32_t(v), bits);
}
inline bool GetWide(detail::BitReader& r, unsigned bits, uint64_t& v) {
    uint32_t lo = 0, hi = 0;
    if (bits > 32) { if (!r.Get(32, lo) || !r.Get(bits - 32, hi)) return false; v = uint64_t(lo) | (uint64_t(hi) << 32); return true; }
    if (!r.Get(bits, lo)) return false;
    v = lo;
    return true;
}
// Order-k Exp-Golomb, LSB-first: x = u + 2^k has n+1 bits (n >= k); n-k ones, a zero, then x's low n bits.
inline void PutEg(detail::BitWriter& w, uint32_t u, unsigned k) {
    const uint64_t x = uint64_t(u) + (uint64_t(1) << k);
    const unsigned n = unsigned(std::bit_width(x) - 1);
    PutWide(w, (uint64_t(1) << (n - k)) - 1, n - k + 1);
    PutWide(w, x & ((uint64_t(1) << n) - 1), n);
}
inline bool GetEg(detail::BitReader& r, unsigned k, uint32_t& u) {
    unsigned q = 0;
    for (;;) {
        uint32_t b;
        if (!r.Get(1, b)) return false;
        if (!b) break;
        if (++q > kMaxEgPrefix) return false;
    }
    const unsigned n = q + k;
    uint64_t low = 0;
    if (n && !GetWide(r, n, low)) return false;
    const uint64_t x = (uint64_t(1) << n) | low;
    const uint64_t uu = x - (uint64_t(1) << k);
    if (uu > 0xFFFFFFFFull) return false;
    u = uint32_t(uu);
    return true;
}

// Walks the fields of a v4 key frame in wire order, the structure following what was read (header flags, each quaternion's
// li, the override mask, each weapon's identity bit), exactly as DecodePose does. src(field, v) supplies each value.
template <class Src>
inline bool WalkFields(uint8_t flags, Src&& src) {
    const bool present[kPoseWeapons] = {(flags & 0x01) != 0, (flags & 0x02) != 0};
    const bool head[kPoseWeapons] = {(flags & 0x04) != 0, (flags & 0x08) != 0};
    const bool hasId[kPoseWeapons] = {(flags & 0x10) != 0, (flags & 0x20) != 0};
    auto F = [&src](uint16_t slot, unsigned bits, Kind kind, unsigned k, uint32_t& v, uint8_t ctx = 0) {
        Field f; f.slot = slot; f.bits = uint8_t(bits); f.kind = uint8_t(kind); f.k = uint8_t(k); f.ctx = ctx;
        return src(f, v);
    };
    auto Quat = [&F](uint16_t slot, unsigned bits, unsigned k) {
        uint32_t li, c;
        if (!F(slot, 2, kRaw, 0, li)) return false;
        for (uint16_t i = 0; i < 3; ++i) if (!F(uint16_t(slot + 1 + i), bits, kSigned, k, c, uint8_t(li + 1))) return false;
        return true;
    };
    auto Vel = [&F](uint16_t slot, unsigned k) {
        uint32_t c;
        for (uint16_t i = 0; i < 6; ++i) if (!F(uint16_t(slot + i), 8, kMu, k, c)) return false;
        return true;
    };
    auto V3f = [&F](uint16_t slot, unsigned bits, unsigned k) {
        uint32_t c;
        for (uint16_t i = 0; i < 3; ++i) if (!F(uint16_t(slot + i), bits, kSigned, k, c)) return false;
        return true;
    };
    if (!Quat(kSlotRoot, kRootQBits, 0)) return false;
    for (int i = 1; i < kPoseBones; ++i) if (!Quat(uint16_t(kSlotChild + (i - 1) * 4), kChildQBits, 0)) return false;
    {
        uint16_t body = 0;
        for (int i = 0; i < kPoseBones; ++i) {
            if (!kPoseHasBody[i] || !kPoseSendsVel[i]) continue;
            if (body >= kPoseSentVelBodies || !Vel(uint16_t(kSlotVel + body * 6), 0)) return false;
            ++body;
        }
    }
    uint32_t mask;
    if (!F(kSlotMask, kPoseBones - 1, kSame, 0, mask)) return false;
    for (int i = 1; i < kPoseBones; ++i)
        if ((mask >> (i - 1)) & 1u) if (!V3f(uint16_t(kSlotOvr + (i - 1) * 3), kOvrBits, kKOvr)) return false;
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!present[wi]) continue;
        const uint16_t s = uint16_t(kSlotWeapon + wi * kWeaponSlots);
        uint32_t hand, ident, cls;
        if (!F(s, 1, kRaw, 0, hand) || !F(uint16_t(s + 1), 1, kRaw, 0, ident)) return false;
        if (!V3f(uint16_t(s + 2), kWeaponPosBits, kKWeaponPos) || !Quat(uint16_t(s + 5), kChildQBits, kKWeaponQ) || !Vel(uint16_t(s + 9), kKWeaponVel))
            return false;
        if (!ident) { if (hasId[wi]) return false; continue; }
        if (!F(uint16_t(s + 15), 32, kSame, 0, cls) || !V3f(uint16_t(s + 16), kBladeBits, kKBlade) ||
            !V3f(uint16_t(s + 19), kBladeBits, kKBlade))
            return false;
    }
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!head[wi]) continue;
        if (!present[wi]) return false;
        const uint16_t s = uint16_t(kSlotHead + wi * kHeadSlots);
        if (!V3f(s, kHeadPosBits, kKHeadPos) || !Quat(uint16_t(s + 3), kChildQBits, kKHeadQ) || !Vel(uint16_t(s + 7), kKWeaponVel)) return false;
    }
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!hasId[wi]) continue;
        if (!present[wi]) return false;
        uint32_t lo, hi;
        if (!F(uint16_t(kSlotId + wi * 2), 32, kSame, 0, lo) || !F(uint16_t(kSlotId + wi * 2 + 1), 32, kSame, 0, hi)) return false;
    }
    return true;
}

}  // namespace pdelta

// A key frame taken apart: its header bytes and its fields, with each slot's index into them (-1: not in this frame).
struct PoseKeyFields {
    std::array<uint8_t, kPoseHeaderBytes> hdr{};
    // At most one field per slot. Keep the used prefix inline so a newly
    // acknowledged baseline needs just one allocation.
    std::array<pdelta::Field, pdelta::kSlotCount> f;
    size_t count = 0;
    std::array<int16_t, pdelta::kSlotCount> at{};
    std::span<const pdelta::Field> Fields() const { return {f.data(), count}; }
    uint32_t Ts() const { return detail::ReadU32LE(hdr.data() + 1); }
    uint8_t Flags() const { return hdr[7]; }
    const pdelta::Field* Slot(uint16_t s) const { return at[s] < 0 ? nullptr : &f[size_t(at[s])]; }
};

// A 16-bit check of a key frame's bytes (FNV-1a folded): a delta names its baseline by time and this.
inline uint16_t PoseKeyCheck(const uint8_t* d, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= d[i]; h *= 16777619u; }
    return uint16_t(h ^ (h >> 16));
}

// Takes a v4 key frame apart. False for anything else or a frame whose fields do not end in its last byte (padding zero).
inline bool ParsePoseKey(const uint8_t* d, size_t n, PoseKeyFields& out) {
    if (!d || n < kPoseHeaderBytes || d[0] != kPoseCodecVersion) return false;
    std::memcpy(out.hdr.data(), d, kPoseHeaderBytes);
    out.count = 0;
    out.at.fill(-1);
    detail::BitReader r(d + kPoseHeaderBytes, n - kPoseHeaderBytes);
    size_t bits = 0;
    const bool ok = pdelta::WalkFields(out.hdr[7], [&](const pdelta::Field& f, uint32_t& v) {
        if (!r.Get(f.bits, v)) return false;
        if (out.count >= out.f.size() || out.at[f.slot] >= 0) return false;
        pdelta::Field g = f; g.v = v;
        out.at[f.slot] = int16_t(out.count);
        out.f[out.count++] = g;
        bits += f.bits;
        return true;
    });
    if (!ok || (bits + 7) / 8 != n - kPoseHeaderBytes) return false;
    if (bits % 8) {   // the encoder pads with zeros: anything else would not rebuild to the same bytes
        const uint8_t last = d[n - 1];
        if (last >> (bits % 8)) return false;
    }
    return true;
}

// The key frame's bytes again (what ParsePoseKey took apart).
inline void WritePoseKey(const PoseKeyFields& k, std::vector<uint8_t>& out) {
    out.assign(k.hdr.begin(), k.hdr.end());
    detail::BitWriter w(out);
    for (const pdelta::Field& f : k.Fields()) w.Put(f.v, f.bits);
    w.Finish();
}

namespace pdelta {
inline bool SameCtx(const Field& a, const Field* b) { return b && b->ctx == a.ctx && b->bits == a.bits && b->kind == a.kind; }
inline int32_t SignedValue(const Field& f) { return f.kind == kMu ? MuSigned(f.v) : SignExt(f.v, f.bits); }
inline bool UsesRice(const Field& f) { return f.slot >= kSlotChild && f.slot < kSlotMask; }

// The quotient is a run of ones. Ten ones escape to the absolute signed value.
// A short code and its remainder fit in one Put, even for a 13-bit component.
constexpr unsigned kRiceEscape = 10;
inline void PutRice(detail::BitWriter& w, int32_t x, int32_t base, unsigned k, unsigned bits) {
    const uint32_t u = ZigZag(x - base), q = u >> k;
    if (q >= kRiceEscape) w.Put(((1u << kRiceEscape) - 1) | (uint32_t(x) << kRiceEscape), kRiceEscape + bits);
    else w.Put(((1u << q) - 1) | (u << (q + 1)), q + 1 + k);
}
inline bool GetRice(detail::BitReader& r, int32_t base, unsigned k, unsigned bits, int32_t& x) {
    detail::BitReader probe = r;
    uint32_t v;
    unsigned q = 0;
    if (probe.Get(kRiceEscape, v)) q = unsigned(std::countr_one(v));
    else {   // A short last code can have fewer than ten bits left.
        probe = r;
        do { if (!probe.Get(1, v)) return false; q += v; } while (v);
    }
    if (q == kRiceEscape) {
        r = probe;
        return r.GetI(bits, x) && (ZigZag(x - base) >> k) >= kRiceEscape;
    }
    if (!r.Get(q + 1 + k, v)) return false;
    x = base + UnZigZag((q << k) | (v >> (q + 1)));
    return x == SignExt(uint32_t(x), bits);
}

// Two XOR bits per bone. One bit says all selectors match. Otherwise a count
// of 1..6 names the changed bones in order, and 7 carries the full 46 bits.
static_assert(kPoseBones == 23 && kPoseSentVelBodies == 4);
inline unsigned SelectorCount(uint64_t changes) {
    return unsigned(std::popcount((changes | (changes >> 1)) & 0x5555555555555555ull));
}
inline void PutSelectors(detail::BitWriter& w, uint64_t changes) {
    w.Put(changes == 0, 1);
    if (!changes) return;
    const unsigned count = SelectorCount(changes);
    w.Put(std::min(count, 7u), 3);
    if (count >= 7) { PutWide(w, changes, 2 * kPoseBones); return; }
    while (changes) {
        const unsigned shift = unsigned(std::countr_zero(changes)) & ~1u;
        w.Put((shift / 2) | (uint32_t(changes >> shift) << 5), 7);
        changes &= ~(3ull << shift);
    }
}
inline bool GetSelectors(detail::BitReader& r, uint64_t& changes) {
    uint32_t same, count;
    changes = 0;
    if (!r.Get(1, same)) return false;
    if (same) return true;
    if (!r.Get(3, count) || !count) return false;
    if (count == 7) return GetWide(r, 2 * kPoseBones, changes) && SelectorCount(changes) >= 7;
    uint32_t next = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t bone, diff;
        if (!r.Get(5, bone) || bone < next || bone >= kPoseBones || !r.Get(2, diff) || !diff) return false;
        changes |= uint64_t(diff) << (2 * bone);
        next = bone + 1;
    }
    return true;
}

// The 23 rotations of four fields each always occupy the same slots. The three
// blocks follow the torso, arms and legs. Choose k near log2(mean absolute change).
constexpr unsigned RotationBlock(unsigned slot) { return slot < 9 * 4 ? 0 : slot < 17 * 4 ? 1 : 2; }
struct RotationCode {
    uint64_t changes = 0;
    std::array<unsigned, 3> order{};
    unsigned K(const Field& f) const {
        if (f.slot >= kSlotMask) return f.k;
        if (f.slot >= kSlotVel) {
            // Body motion tracks the torso and arm orders. Offsets for pelvis, head and hands.
            constexpr int offset[] = {0, 0, 0, -2, -2, 1,  0, 0, 0, 1, 1, 1,  1, 1, 1, 2, 2, 2,  1, 1, 1, 2, 2, 2};
            const int k = int(std::min(5u, (order[0] + order[1]) / 4));
            return unsigned(std::max(0, k + offset[f.slot - kSlotVel]));
        }
        const unsigned bone = f.slot / 4, component = f.slot % 4;
        if (bone == 1) return 0;   // spine_01 has no physics body
        if (bone < 17) return order[RotationBlock(f.slot)];
        const int bias = component == 1 ? 1 : (component == 3 || bone == 18 || bone == 21 ? -1 : 0);
        return unsigned(std::clamp(int(order[2]) + bias, 0, 13));
    }
};
inline RotationCode Rotations(const PoseKeyFields& cur, const PoseKeyFields& base) {
    RotationCode code;
    for (unsigned i = 0; i < kSlotVel; i += 4) {
        if (cur.f[i].v != base.f[i].v) { code.changes |= uint64_t(cur.f[i].v ^ base.f[i].v) << (i / 2); continue; }
        for (unsigned j = i + 1; j < i + 4; ++j) {
            const Field& a = cur.f[j];
            code.order[RotationBlock(i)] += unsigned(std::abs(SignExt(a.v, a.bits) - SignExt(base.f[j].v, a.bits)));
        }
    }
    constexpr unsigned counts[] = {27, 24, 18};
    for (unsigned i = 0; i < 3; ++i) code.order[i] = std::bit_width(code.order[i] / counts[i]);
    return code;
}
}  // namespace pdelta

// cur against base (both whole key frames of one stream, base older): the delta payload, or false when it would not be
// smaller than the key frame (the caller sends the key frame then) or the frames are not deltable (base newer or too old).
inline bool EncodePoseDelta(const PoseKeyFields& cur, size_t curKeyBytes, const PoseKeyFields& base, uint16_t baseCheck,
                            std::vector<uint8_t>& out) {
    using namespace pdelta;
    const uint32_t ts = cur.Ts(), bts = base.Ts();
    if (ts < bts || ts - bts > kPoseDeltaMaxAgeMs || cur.count < kSlotVel || base.count < kSlotVel) return false;
    out.clear();
    out.push_back(kPoseDeltaVersion);
    detail::AppendU32LE(out, bts);
    detail::AppendU16LE(out, baseCheck);
    detail::BitWriter w(out);
    PutEg(w, ts - bts, kKAge);
    auto Same = [&w](uint32_t v, uint32_t b, unsigned bits) {
        if (v == b) { w.Put(1, 1); return; }
        w.Put(0, 1); w.Put(v, bits);
    };
    Same(detail::ReadU16LE(cur.hdr.data() + 5), detail::ReadU16LE(base.hdr.data() + 5), 16);   // step
    const bool repeat = std::equal(cur.hdr.begin() + 7, cur.hdr.end(), base.hdr.begin() + 7) &&
        std::ranges::equal(cur.Fields(), base.Fields(), {}, &Field::v, &Field::v);
    w.Put(repeat, 1);
    if (repeat) { w.Finish(); return out.size() < curKeyBytes; }
    Same(cur.hdr[7], base.hdr[7], 8);                                                          // flags
    Same(detail::ReadU16LE(cur.hdr.data() + 8), detail::ReadU16LE(base.hdr.data() + 8), 16);   // grip
    for (int i = 0; i < 3; ++i) {                                                                  // pelvis, float bits
        const uint32_t v = detail::ReadU32LE(cur.hdr.data() + 10 + 4 * i), b = detail::ReadU32LE(base.hdr.data() + 10 + 4 * i);
        PutEg(w, ZigZag(int32_t(v - b)), kKPelvis);
    }
    PutEg(w, ZigZag(int32_t(detail::ReadU16LE(cur.hdr.data() + 22)) - int32_t(detail::ReadU16LE(base.hdr.data() + 22))), kKScale);
    const auto rotations = Rotations(cur, base);
    PutSelectors(w, rotations.changes);
    for (unsigned k : rotations.order) w.Put(k, 4);
    for (const Field& f : cur.Fields()) {
        if (f.slot < kSlotVel && f.kind == kRaw) continue;
        const Field* b = base.Slot(f.slot);
        if (f.kind == kRaw || !SameCtx(f, b)) { w.Put(f.v, f.bits); continue; }
        if (f.kind == kSame) Same(f.v, b->v, f.bits);
        else if (UsesRice(f)) PutRice(w, SignedValue(f), SignedValue(*b), rotations.K(f), f.bits);
        else PutEg(w, ZigZag(SignedValue(f) - SignedValue(*b)), rotations.K(f));
    }
    w.Finish();
    return out.size() > kPoseDeltaHeaderBytes && out.size() < curKeyBytes;
}

// A delta payload's baseline: its stream time and check. False if the payload is not a delta frame.
inline bool PeekPoseDelta(const uint8_t* d, size_t n, uint32_t& baseTs, uint16_t& check) {
    if (!d || n <= kPoseDeltaHeaderBytes || d[0] != kPoseDeltaVersion) return false;
    baseTs = detail::ReadU32LE(d + 1);
    check = detail::ReadU16LE(d + 5);
    return true;
}

// The delta payload d against base (the key frame PeekPoseDelta named, whose check matched): the frame's key fields. False
// for a malformed delta; the caller then drops it.
inline bool DecodePoseDelta(const uint8_t* d, size_t n, const PoseKeyFields& base, PoseKeyFields& out) {
    using namespace pdelta;
    uint32_t baseTs, age;
    uint16_t check;
    if (!PeekPoseDelta(d, n, baseTs, check) || baseTs != base.Ts()) return false;
    detail::BitReader r(d + kPoseDeltaHeaderBytes, n - kPoseDeltaHeaderBytes);
    if (!GetEg(r, kKAge, age) || age > kPoseDeltaMaxAgeMs) return false;
    auto Same = [&r](uint32_t b, unsigned bits, uint32_t& v) {
        uint32_t same;
        if (!r.Get(1, same)) return false;
        if (same) { v = b; return true; }
        return r.Get(bits, v);
    };
    uint32_t step, flags, grip, repeat;
    if (base.count < kSlotVel || age > UINT32_MAX - baseTs ||
        !Same(detail::ReadU16LE(base.hdr.data() + 5), 16, step) || !r.Get(1, repeat)) return false;
    const uint32_t ts = baseTs + age;
    auto put = [&](size_t pos, uint32_t value, unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) out.hdr[pos + i] = uint8_t(value >> (8 * i));
    };
    if (repeat) {
        if (!r.Done()) return false;
        out = base;
        put(1, ts, 4);
        put(5, step, 2);
        return true;
    }
    if (!Same(base.hdr[7], 8, flags) || !Same(detail::ReadU16LE(base.hdr.data() + 8), 16, grip)) return false;
    out.hdr[0] = kPoseCodecVersion;
    put(1, ts, 4);
    put(5, step, 2);
    out.hdr[7] = uint8_t(flags);
    put(8, grip, 2);
    for (int i = 0; i < 3; ++i) {
        uint32_t u;
        if (!GetEg(r, kKPelvis, u)) return false;
        put(10 + 4 * i, detail::ReadU32LE(base.hdr.data() + 10 + 4 * i) + uint32_t(UnZigZag(u)), 4);
    }
    {
        uint32_t u;
        if (!GetEg(r, kKScale, u)) return false;
        const int64_t kq = int64_t(detail::ReadU16LE(base.hdr.data() + 22)) + UnZigZag(u);
        if (kq < 0 || kq > 0xFFFF) return false;
        put(22, uint16_t(kq), 2);
    }
    RotationCode rotations;
    if (!GetSelectors(r, rotations.changes)) return false;
    for (auto& k : rotations.order) if (!r.Get(4, k)) return false;
    out.count = 0;
    out.at.fill(-1);
    const bool ok = WalkFields(uint8_t(flags), [&](const Field& f, uint32_t& v) {
        if (out.count >= out.f.size() || out.at[f.slot] >= 0) return false;
        const Field* b = base.Slot(f.slot);
        if (f.slot < kSlotVel && f.kind == kRaw) {
            if (!b) return false;
            v = b->v ^ uint32_t((rotations.changes >> (f.slot / 2)) & 3u);
        } else if (f.kind == kRaw || !SameCtx(f, b)) {
            if (!r.Get(f.bits, v)) return false;
        } else if (f.kind == kSame) {
            if (!Same(b->v, f.bits, v)) return false;
        } else {
            const int32_t prev = SignedValue(*b);
            int32_t x;
            if (UsesRice(f)) {
                if (!GetRice(r, prev, rotations.K(f), f.bits, x)) return false;
            } else {
                uint32_t u;
                if (!GetEg(r, rotations.K(f), u)) return false;
                const int64_t value = int64_t(prev) + UnZigZag(u), limit = int64_t(1) << (f.bits - 1);
                if (value < -limit || value >= limit) return false;
                x = int32_t(value);
            }
            v = f.kind == kMu ? MuCode(x) : uint32_t(x) & Mask(f.bits);
        }
        Field g = f; g.v = v;
        out.at[f.slot] = int16_t(out.count);
        out.f[out.count++] = g;
        return true;
    });
    return ok && r.Done();
}

// ---- stream bookkeeping ----------------------------------------------------------------------------------------------

constexpr uint32_t kPoseRingMs = 1000;    // a machine keeps each stream's key frames this long (twice kPoseDeltaMaxAgeMs)
constexpr size_t kPoseRingMax = 96;       // and at most this many (60 Hz: 1.6 s)

// One stream's recent key frames (the frames this machine sent or received of one fighter in one lease epoch), by time.
class PoseKeyRing {
public:
    struct Entry {
        uint32_t ts = 0; uint16_t check = 0; std::vector<uint8_t> bytes;
        mutable std::shared_ptr<const PoseKeyFields> fields;   // taken apart once, on first use as a baseline
        const PoseKeyFields* Fields() const {
            if (!fields) { auto f = std::make_shared<PoseKeyFields>(); if (!ParsePoseKey(bytes.data(), bytes.size(), *f)) return nullptr; fields = std::move(f); }
            return fields.get();
        }
    };
    void Clear() { e_.clear(); }
    // A new frame: kept if newer than the newest; older ones past kPoseRingMs go. A frame of the same time replaces it
    // (the sender's copy and a relayed copy are the same bytes).
    void Push(uint32_t ts, std::span<const uint8_t> bytes) {
        // An older key can arrive after its retention window. Only a playback clock restart invalidates newer baselines.
        if (!e_.empty() && double(ts) + kPlayRestartBackMs < e_.back().ts) e_.clear();
        if (!e_.empty() && ts < e_.back().ts) return;
        if (!e_.empty() && ts == e_.back().ts) {
            if (std::equal(bytes.begin(), bytes.end(), e_.back().bytes.begin(), e_.back().bytes.end())) return;   // relaying the frame Receive just stored
            e_.pop_back();
        }
        Entry n; n.ts = ts; n.check = PoseKeyCheck(bytes.data(), bytes.size());
        n.bytes.swap(spare_);
        n.bytes.assign(bytes.begin(), bytes.end());
        e_.push_back(std::move(n));
        while (e_.size() > kPoseRingMax || ts - e_.front().ts > kPoseRingMs) {
            spare_.swap(e_.front().bytes);
            e_.pop_front();
        }
    }
    const Entry* Find(uint32_t ts) const {
        for (auto it = e_.rbegin(); it != e_.rend(); ++it) {
            if (it->ts == ts) return &*it;
            if (it->ts < ts) break;
        }
        return nullptr;
    }
    const Entry* Newest() const { return e_.empty() ? nullptr : &e_.back(); }
    size_t Size() const { return e_.size(); }
private:
    std::deque<Entry> e_;
    std::vector<uint8_t> spare_;   // storage from the last expired frame
};

// The rings of every fighter a machine streams or hears (kMaxWillies + 1 entities), each tied to its lease epoch: a new
// epoch starts a new stream (another machine's clock), so the ring is emptied.
template <size_t N>
class PoseKeyBook {
public:
    PoseKeyRing* For(uint8_t entity, uint8_t epoch) {
        if (entity == 0 || entity >= N) return nullptr;
        Slot& s = s_[entity];
        if (!s.used || s.epoch != epoch) { s.ring.Clear(); s.used = true; s.epoch = epoch; }
        return &s.ring;
    }
    const PoseKeyRing* Find(uint8_t entity, uint8_t epoch) const {
        if (entity == 0 || entity >= N) return nullptr;
        const Slot& s = s_[entity];
        return s.used && s.epoch == epoch ? &s.ring : nullptr;
    }
    void Forget(uint8_t entity) { if (entity > 0 && entity < N) s_[entity] = Slot{}; }
    void Clear() { for (Slot& s : s_) s = Slot{}; }
private:
    struct Slot { bool used = false; uint8_t epoch = 0; PoseKeyRing ring; };
    std::array<Slot, N> s_{};
};

// What the payload to one receiver is: the delta against the newest frame it acknowledged (ackTs, 0: none) when this machine
// still holds that frame and the delta is smaller, else the key frame itself. Returns true for a delta.
inline bool PosePayloadFor(const PoseKeyRing* ring, const PoseKeyFields& cur, std::span<const uint8_t> curKey, uint32_t ackTs,
                           std::vector<uint8_t>& out) {
    if (ring && ackTs) {
        if (const PoseKeyRing::Entry* b = ring->Find(ackTs)) {
            const PoseKeyFields* base = b->Fields();
            if (base && EncodePoseDelta(cur, curKey.size(), *base, b->check, out)) return true;
        }
    }
    out.assign(curKey.begin(), curKey.end());
    return false;
}

// The receiver's side: the key frame of a received payload (itself for a key frame; rebuilt against this machine's copy of
// the baseline for a delta). Missing: a delta whose baseline this machine does not hold, or holds different bytes of; the
// caller drops the frame and asks the sender for a key frame (acknowledges 0).
enum class PoseRebuild : uint8_t { Key, Delta, Missing, Bad };
inline PoseRebuild PoseKeyOf(const uint8_t* d, size_t n, const PoseKeyRing* ring, std::vector<uint8_t>& key, PoseKeyFields& cur) {
    if (!d || n == 0) return PoseRebuild::Bad;
    if (d[0] == kPoseCodecVersion) { key.assign(d, d + n); return PoseRebuild::Key; }
    uint32_t baseTs;
    uint16_t check;
    if (!PeekPoseDelta(d, n, baseTs, check)) return PoseRebuild::Bad;
    const PoseKeyRing::Entry* b = ring ? ring->Find(baseTs) : nullptr;
    if (!b || b->check != check) return PoseRebuild::Missing;
    const PoseKeyFields* base = b->Fields();
    if (!base || !DecodePoseDelta(d, n, *base, cur)) return PoseRebuild::Bad;
    WritePoseKey(cur, key);
    return key.size() <= kPoseFrameMaxBytes ? PoseRebuild::Delta : PoseRebuild::Bad;
}

inline PoseRebuild PoseKeyOf(const uint8_t* d, size_t n, const PoseKeyRing* ring, std::vector<uint8_t>& key) {
    PoseKeyFields cur;
    return PoseKeyOf(d, n, ring, key, cur);
}

}  // namespace hsm::sync
