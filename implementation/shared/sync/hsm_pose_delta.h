// Pose delta coding (protocol rev 58, audit P1-5 part 2, docs/PLAN_NETCODE_OPT.md step 6).
//
// A delta frame is a lossless transform of a key frame (sync/hsm_pose_codec.h, codec v4) against an earlier key frame of the
// same stream that the receiver holds (its baseline): every integer field the key frame is made of is sent as the difference
// from the baseline's, order-k Exp-Golomb, or as itself where the baseline has no such field. The receiver rebuilds the exact
// key frame bytes (PoseDeltaToKey) and decodes those as before, so a delta changes the framing and never the pose: the same
// key frame comes out of every path, which lets any machine's copy of a stream frame serve as a baseline for any other.
//
// Layout (payload of a Pose message, in place of the key frame): kPoseDeltaVersion, the baseline's time (u32, its stream
// time), a check of the baseline (u16, PoseKeyCheck of its bytes: a receiver whose frame of that time is different drops the
// delta instead of decoding a wrong pose), then a bit stream: the frame's age past the baseline, the header fields (step,
// flags, grip: a "same" bit or the value; pelvis position as the difference of its float bit patterns; skeleton scale), then
// each field in key-frame order.
#pragma once
#include "sync/hsm_pose_codec.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

namespace hsm::sync {

constexpr uint8_t kPoseDeltaVersion = 5;
constexpr size_t kPoseDeltaHeaderBytes = 1 + 4 + 2;
constexpr uint32_t kPoseDeltaMaxAgeMs = 500;   // a sender never codes against an older baseline (a receiver keeps kPoseRingMs)

namespace pdelta {

// How a field travels in a delta frame.
enum Kind : uint8_t {
    kRaw,      // always as itself (quaternion largest index, hand and identity bits: a change of one changes what follows)
    kSame,     // a bit: as the baseline's; else as itself (mask, class hash, object id)
    kSigned,   // a two's complement field: Exp-Golomb of the zigzagged difference
    kMu,       // an 8-bit mu-law code (sign + magnitude): Exp-Golomb of the difference of the signed magnitudes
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
constexpr unsigned kKRootQ = 6, kKChildQ = 6, kKVel = 3, kKWeaponVel = 4, kKOvr = 0, kKWeaponPos = 5, kKWeaponQ = 8, kKBlade = 0,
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
    unsigned n = 0;
    while ((x >> (n + 1)) != 0) ++n;
    for (unsigned i = k; i < n; ++i) w.Put(1, 1);
    w.Put(0, 1);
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
    if (!Quat(kSlotRoot, kRootQBits, kKRootQ)) return false;
    for (int i = 1; i < kPoseBones; ++i) if (!Quat(uint16_t(kSlotChild + (i - 1) * 4), kChildQBits, kKChildQ)) return false;
    {
        uint16_t body = 0;
        for (int i = 0; i < kPoseBones; ++i) {
            if (!kPoseHasBody[i] || !kPoseSendsVel[i]) continue;
            if (body >= kPoseSentVelBodies || !Vel(uint16_t(kSlotVel + body * 6), kKVel)) return false;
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
    std::vector<pdelta::Field> f;
    std::array<int16_t, pdelta::kSlotCount> at{};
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
    out.f.clear();
    out.at.fill(-1);
    detail::BitReader r(d + kPoseHeaderBytes, n - kPoseHeaderBytes);
    size_t bits = 0;
    const bool ok = pdelta::WalkFields(out.hdr[7], [&](const pdelta::Field& f, uint32_t& v) {
        if (!r.Get(f.bits, v)) return false;
        if (out.at[f.slot] >= 0) return false;
        pdelta::Field g = f; g.v = v;
        out.at[f.slot] = int16_t(out.f.size());
        out.f.push_back(g);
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
    for (const pdelta::Field& f : k.f) w.Put(f.v, f.bits);
    w.Finish();
}

namespace pdelta {
inline bool SameCtx(const Field& a, const Field* b) { return b && b->ctx == a.ctx && b->bits == a.bits && b->kind == a.kind; }
}  // namespace pdelta

// cur against base (both whole key frames of one stream, base older): the delta payload, or false when it would not be
// smaller than the key frame (the caller sends the key frame then) or the frames are not deltable (base newer or too old).
inline bool EncodePoseDelta(const PoseKeyFields& cur, size_t curKeyBytes, const PoseKeyFields& base, uint16_t baseCheck,
                            std::vector<uint8_t>& out) {
    using namespace pdelta;
    const uint32_t ts = cur.Ts(), bts = base.Ts();
    if (ts < bts || ts - bts > kPoseDeltaMaxAgeMs) return false;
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
    Same(cur.hdr[7], base.hdr[7], 8);                                                          // flags
    Same(detail::ReadU16LE(cur.hdr.data() + 8), detail::ReadU16LE(base.hdr.data() + 8), 16);   // grip
    for (int i = 0; i < 3; ++i) {                                                                  // pelvis, float bits
        const uint32_t v = detail::ReadU32LE(cur.hdr.data() + 10 + 4 * i), b = detail::ReadU32LE(base.hdr.data() + 10 + 4 * i);
        PutEg(w, ZigZag(int32_t(v - b)), kKPelvis);
    }
    PutEg(w, ZigZag(int32_t(detail::ReadU16LE(cur.hdr.data() + 22)) - int32_t(detail::ReadU16LE(base.hdr.data() + 22))), kKScale);
    for (const Field& f : cur.f) {
        const Field* b = base.Slot(f.slot);
        if (f.kind == kRaw || !SameCtx(f, b)) { w.Put(f.v, f.bits); continue; }
        switch (f.kind) {
            case kSame: Same(f.v, b->v, f.bits); break;
            case kSigned: PutEg(w, ZigZag(SignExt(f.v, f.bits) - SignExt(b->v, f.bits)), f.k); break;
            case kMu: PutEg(w, ZigZag(MuSigned(f.v) - MuSigned(b->v)), f.k); break;
            default: w.Put(f.v, f.bits); break;
        }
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
    out.hdr = base.hdr;
    uint32_t step, flags, grip;
    if (!Same(detail::ReadU16LE(base.hdr.data() + 5), 16, step) || !Same(base.hdr[7], 8, flags) ||
        !Same(detail::ReadU16LE(base.hdr.data() + 8), 16, grip))
        return false;
    const uint32_t ts = baseTs + age;
    std::vector<uint8_t> h;
    h.push_back(kPoseCodecVersion);
    detail::AppendU32LE(h, ts);
    detail::AppendU16LE(h, uint16_t(step));
    h.push_back(uint8_t(flags));
    detail::AppendU16LE(h, uint16_t(grip));
    for (int i = 0; i < 3; ++i) {
        uint32_t u;
        if (!GetEg(r, kKPelvis, u)) return false;
        detail::AppendU32LE(h, detail::ReadU32LE(base.hdr.data() + 10 + 4 * i) + uint32_t(UnZigZag(u)));
    }
    {
        uint32_t u;
        if (!GetEg(r, kKScale, u)) return false;
        const int32_t kq = int32_t(detail::ReadU16LE(base.hdr.data() + 22)) + UnZigZag(u);
        if (kq < 0 || kq > 0xFFFF) return false;
        detail::AppendU16LE(h, uint16_t(kq));
    }
    std::memcpy(out.hdr.data(), h.data(), kPoseHeaderBytes);
    out.f.clear();
    out.at.fill(-1);
    const bool ok = WalkFields(uint8_t(flags), [&](const Field& f, uint32_t& v) {
        if (out.at[f.slot] >= 0) return false;
        const Field* b = base.Slot(f.slot);
        if (f.kind == kRaw || !SameCtx(f, b)) {
            if (!r.Get(f.bits, v)) return false;
        } else {
            uint32_t u;
            switch (f.kind) {
                case kSame: if (!Same(b->v, f.bits, v)) return false; break;
                case kSigned: {
                    if (!GetEg(r, f.k, u)) return false;
                    const int64_t x = int64_t(SignExt(b->v, f.bits)) + UnZigZag(u);
                    const int64_t lim = f.bits >= 32 ? (int64_t(1) << 31) : (int64_t(1) << (f.bits - 1));
                    if (x < -lim || x >= lim) return false;
                    v = uint32_t(int32_t(x)) & Mask(f.bits);
                    break;
                }
                case kMu: {
                    if (!GetEg(r, f.k, u)) return false;
                    const int32_t x = MuSigned(b->v) + UnZigZag(u);
                    if (x < -128 || x > 127) return false;
                    v = MuCode(x);
                    break;
                }
                default: return false;
            }
        }
        Field g = f; g.v = v;
        out.at[f.slot] = int16_t(out.f.size());
        out.f.push_back(g);
        return true;
    });
    return ok;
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
    void Push(uint32_t ts, std::vector<uint8_t> bytes) {
        if (!e_.empty() && ts + kPoseRingMs < e_.back().ts) e_.clear();   // the stream's clock started again
        if (!e_.empty() && ts < e_.back().ts) return;
        if (!e_.empty() && ts == e_.back().ts) e_.pop_back();
        Entry n; n.ts = ts; n.check = PoseKeyCheck(bytes.data(), bytes.size()); n.bytes = std::move(bytes);
        e_.push_back(std::move(n));
        while (!e_.empty() && (e_.size() > kPoseRingMax || ts - e_.front().ts > kPoseRingMs)) e_.pop_front();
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
inline bool PosePayloadFor(const PoseKeyRing* ring, const PoseKeyFields& cur, const std::vector<uint8_t>& curKey, uint32_t ackTs,
                           std::vector<uint8_t>& out) {
    if (ring && ackTs) {
        if (const PoseKeyRing::Entry* b = ring->Find(ackTs)) {
            const PoseKeyFields* base = b->Fields();
            if (base && EncodePoseDelta(cur, curKey.size(), *base, b->check, out)) return true;
        }
    }
    out = curKey;
    return false;
}

// The receiver's side: the key frame of a received payload (itself for a key frame; rebuilt against this machine's copy of
// the baseline for a delta). Missing: a delta whose baseline this machine does not hold, or holds different bytes of; the
// caller drops the frame and asks the sender for a key frame (acknowledges 0).
enum class PoseRebuild : uint8_t { Key, Delta, Missing, Bad };
inline PoseRebuild PoseKeyOf(const uint8_t* d, size_t n, const PoseKeyRing* ring, std::vector<uint8_t>& key) {
    if (!d || n == 0) return PoseRebuild::Bad;
    if (d[0] == kPoseCodecVersion) { key.assign(d, d + n); return PoseRebuild::Key; }
    uint32_t baseTs;
    uint16_t check;
    if (!PeekPoseDelta(d, n, baseTs, check)) return PoseRebuild::Bad;
    const PoseKeyRing::Entry* b = ring ? ring->Find(baseTs) : nullptr;
    if (!b || b->check != check) return PoseRebuild::Missing;
    PoseKeyFields cur;
    const PoseKeyFields* base = b->Fields();
    if (!base || !DecodePoseDelta(d, n, *base, cur)) return PoseRebuild::Bad;
    WritePoseKey(cur, key);
    return key.size() <= kPoseFrameMaxBytes ? PoseRebuild::Delta : PoseRebuild::Bad;
}

}  // namespace hsm::sync
