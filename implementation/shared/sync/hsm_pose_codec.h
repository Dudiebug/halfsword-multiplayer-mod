// Compact binary codec for PoseFrame (hsm_pose.h): one fighter's full physical state, 60 Hz over
// UDP. Layout: 1-byte version, tsMs/stepUs/flags/grip/pelvis-pos/skeleton-scale header (byte-aligned),
// then a bit-packed body: pelvis world rotation (smallest-three, 15 bit); every other bone as a
// rotation relative to its PARENT'S RECONSTRUCTED pose (smallest-three, 13 bit) so quantisation
// never accumulates down a chain; bone positions by forward kinematics from kPoseRefT (SK_Body_Man
// reference offsets) x the sender's skeleton scale (derived from the frame's own bone positions,
// median of the per-bone offset ratios), with an exact per-bone override wherever the live offset
// differs from the reference by > 0.1 uu; per-body linear (uu/s) and angular (deg/s) velocity,
// 8-bit mu-law; up to two weapons (world pose, velocities, blade base/tip in weapon space (rev 57), hand,
// 32-bit class hash); then, after all weapons, each flail head (world rotation, position relative to its weapon's
// decoded root, velocities), flagged by bit 2 + slot of the flags byte. The encoder is closed-loop: every child quantity is measured against the
// parent pose the DECODER will rebuild, not the true parent pose, so a bone's error depends only
// on its own quantisation, never on its ancestors'.
//
// Ported from Cyrex0/HalfSword-MP crates/hsmp-pose/src/posecodec_v2.rs (without the control
// layer), Copyright (c) 2026 Cyrex0 and the HalfSword-MP contributors, MIT (see
// THIRD_PARTY_NOTICES.md).
#pragma once
#include "sync/hsm_pose.h"
#include "util/hsm_names.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace hsm::sync {

// 2: the header carries the grip state (2 bytes after the flags byte). A version-1 frame is refused, not guessed at.
// Flail heads (flags bits 2 and 3, protocol rev 17) stay version 2: their blocks follow every weapon block, so a
// decoder that ignores those bits reads the rest of the frame unchanged.
// The held weapons' object ids (protocol rev 52) stay version 2 as well: flags bit 4 + slot says the slot's weapon has one, and
// the ids follow the flail heads as 64 bits each, slot 0 first. Revision 52 builds only meet each other (the protocol revision
// is checked when joining), so no older decoder reads a frame with these bits.
// Grip bit 15 and flags bits 6 and 7 (protocol rev 54) stay version 2 for the same reason: the grip word and the flags byte keep
// their size and place.
// 3 (protocol rev 56): velocities are sent only for the bodies in kPoseSendsVel (pelvis, head, both hands; weapons and flail
// heads keep theirs). The other bodies decode with zero velocity and the receiver rebuilds them from consecutive frames
// (RebuildVelocities; PosePlayer::SetRebuildVelocities). 18 of 22 velocity blocks gone: ~108 bytes a frame.
// 4 (protocol rev 57): the weapons' blade base / tip are in the weapon's own space (they were world coordinates in a +-2048 uu
// field: clamped past 20 m from the origin); the frame still holds them in world space.
// Weapon identity (class hash, object id, blade base/tip in the weapon's space) is the same frame after frame, 24-32 bytes a
// weapon. It rides a frame only when it changed, for kPoseIdentityRepeat frames after a change, and at least every
// kPoseIdentityKeyEvery frames (a lost packet heals within half a second at 60 Hz); the receiver keeps the last one per
// stream (PoseIdentityCache) and puts it back into every decoded frame, so nothing downstream sees the difference.
// Without a cache the frame decodes with an unknown class (0), no object id, and base = tip = the weapon's root.
constexpr uint8_t kPoseCodecVersion = 4;


// ---- quaternion / vector helpers (double precision; safe for NaN/Inf inputs where noted) -----

inline Q4 QuatNormalize(Q4 q) {
    double l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!std::isfinite(l) || l <= 1e-6) return Q4{0, 0, 0, 1};
    return Q4{q.x / l, q.y / l, q.z / l, q.w / l};
}
inline Q4 QuatConj(Q4 q) { return Q4{-q.x, -q.y, -q.z, q.w}; }
inline Q4 QuatMul(Q4 a, Q4 b) {
    return Q4{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
              a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline V3 QuatRotateVec(Q4 q, V3 v) {
    double tx = 2.0 * (q.y * v.z - q.z * v.y), ty = 2.0 * (q.z * v.x - q.x * v.z), tz = 2.0 * (q.x * v.y - q.y * v.x);
    return V3{v.x + q.w * tx + (q.y * tz - q.z * ty), v.y + q.w * ty + (q.z * tx - q.x * tz),
              v.z + q.w * tz + (q.x * ty - q.y * tx)};
}
// Angle between two rotations, degrees (test / diagnostics use).
inline double QuatAngleDeg(Q4 a, Q4 b) {
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
    double d = std::min(1.0, std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w));
    return 2.0 * std::acos(d) * kRadToDeg;
}
inline V3 Vec3Add(V3 a, V3 b) { return V3{a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 Vec3Sub(V3 a, V3 b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 Vec3Scale(V3 a, double k) { return V3{a.x * k, a.y * k, a.z * k}; }
inline double Vec3Dist(V3 a, V3 b) { V3 d = Vec3Sub(a, b); return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z); }

inline double SafeFinite(double x) { return std::isfinite(x) ? x : 0.0; }
inline V3 SafeV3(V3 v) { return V3{SafeFinite(v.x), SafeFinite(v.y), SafeFinite(v.z)}; }
inline Q4 SafeQ4(Q4 q) {
    if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) return Q4{0, 0, 0, 1};
    return q;
}

// SK_Body_Man reference local translations (GetRefPosePosition), uu. Parents first, as kPoseParent.
inline constexpr std::array<V3, kPoseBones> kPoseRefT = {{
    {0.0, 0.0, 0.0},
    {0.0, -0.23, 3.67}, {0.0, 1.60, 6.60}, {0.0, 1.42, 7.10}, {0.0, 0.21, 8.52}, {0.0, -3.00, 19.41},
    {0.0, -0.61, 11.87}, {0.0, 0.61, 5.02}, {0.0, 0.0, 4.91},
    {1.43, -1.60, 5.44}, {17.81, 0.0, 0.0}, {27.77, -0.01, 0.01}, {27.25, 0.0, 0.0},
    {-1.43, -1.60, 5.44}, {-17.81, 0.0, 0.0}, {-27.77, -0.01, 0.01}, {-27.25, 0.0, 0.0},
    {9.97, 0.26, -2.35}, {2.36, 2.60, -43.20}, {1.76, -2.60, -42.10},
    {-9.97, 0.26, -2.35}, {-2.36, 2.60, -43.20}, {-1.76, -2.60, -42.10},
}};

// ---- wire constants ---------------------------------------------------------------------------

constexpr unsigned kRootQBits = 15;        // pelvis world rotation
constexpr unsigned kChildQBits = 13;       // every other bone / weapon rotation, parent-relative
constexpr unsigned kOvrBits = 16;          // per-bone position override component
constexpr unsigned kWeaponPosBits = 16;    // weapon position component, relative to pelvis
constexpr unsigned kBladeBits = 16;        // weapon-space blade base/tip component (rev 57: really weapon space)
constexpr unsigned kHeadPosBits = 16;      // flail head position component, relative to its weapon's root
constexpr double kOverrideUu = 0.1;        // FK offset vs. reference beyond this: send exactly
constexpr double kOvrStep = 1.0 / 64.0;
constexpr double kWeaponPosStep = 1.0 / 8.0;
constexpr double kBladeStep = 1.0 / 16.0;
constexpr double kHeadPosStep = 1.0 / 16.0;   // +-2048 uu: far beyond any chain
constexpr double kVLinMax = 10000.0;       // uu/s, mu-law full scale
constexpr double kVAngMax = 5000.0;        // deg/s, mu-law full scale
constexpr double kMuLaw = 255.0;

// Grip state, a u16 after the flags byte: bits 0-4 gripR, 5-9 gripL, 10 offhand, 11 altGrip, 12 mordhau, 13 switched2H,
// 14 reverseR, 15 masterStroke (protocol 54; spare before it). R Two Handed Grip and L Offhand Searching Grip are flags
// byte bits 6 (0x40) and 7 (0x80), protocol 54 as well.
constexpr unsigned kGripTypeBits = 5;
constexpr uint8_t kGripTypeMax = (1u << kGripTypeBits) - 1;
constexpr unsigned kGripLShift = kGripTypeBits, kGripOffhandBit = 10, kGripAltBit = 11, kGripMordhauBit = 12,
                   kGripSwitchedBit = 13, kGripReverseBit = 14, kGripMasterBit = 15;
constexpr uint8_t kPoseFlagTwoHanded = 0x40, kPoseFlagOffSearching = 0x80;

// FNV-1a of the class name with ASCII letters folded to lower case: a name's display casing is whichever casing its
// FName registered first in that process, so two machines can spell one class differently.
constexpr uint32_t WeaponClassHash(const char* s) {
    uint32_t h = 2166136261u;
    if (s) for (const char* p = s; *p; ++p) h = (h ^ static_cast<uint32_t>(static_cast<unsigned char>(FoldAscii(*p)))) * 16777619u;
    return h;
}

// Header: version(1) + tsMs(4) + stepUs(2) + flags(1) + grip(2) + pelvis pos(4*3) + skeleton scale(2) = 24 bytes.
constexpr size_t kPoseHeaderBytes = 1 + 4 + 2 + 1 + 2 + 4 * 3 + 2;

namespace detail {

constexpr unsigned CountBodies() {
    unsigned n = 0;
    for (int i = 0; i < kPoseBones; ++i) if (kPoseHasBody[i]) ++n;
    return n;
}
constexpr unsigned kNumBodies = CountBodies();
constexpr unsigned kNumChildBones = kPoseBones - 1;
constexpr size_t QuatWireBits(unsigned bits) { return 2 + 3 * size_t(bits); }

// ---- bit stream --------------------------------------------------------------------------------

// Bits go into a fixed buffer 32 at a time and reach `out` once, at Finish (the same bytes as one push_back per byte).
class BitWriter {
public:
    static constexpr size_t kCapBytes = 1024;   // a whole pose (kPoseFrameMaxBytes, static_assert below)
    explicit BitWriter(std::vector<uint8_t>& out) : out_(out) {}
    void Put(uint32_t v, unsigned bits) {
        if (bits == 0) return;
        uint64_t mask = (bits >= 32) ? 0xFFFFFFFFull : ((1ull << bits) - 1);
        acc_ |= (uint64_t(v) & mask) << n_;
        n_ += bits;
        if (n_ >= 32) {
            if (len_ + 4 > kCapBytes) { overflow_ = true; len_ = 0; }   // never with a pose; keeps the buffer in bounds
            for (int i = 0; i < 4; ++i) buf_[len_ + size_t(i)] = uint8_t(acc_ >> (8 * i));
            len_ += 4;
            acc_ >>= 32;
            n_ -= 32;
        }
    }
    void PutI(int32_t v, unsigned bits) { Put(uint32_t(v), bits); }
    void Finish() {
        while (n_ > 0 && len_ < kCapBytes) { buf_[len_++] = uint8_t(acc_ & 0xFF); acc_ >>= 8; n_ = n_ > 8 ? n_ - 8 : 0; }
        if (!overflow_) out_.insert(out_.end(), buf_.begin(), buf_.begin() + static_cast<long>(len_));
    }

private:
    std::vector<uint8_t>& out_;   // appended to at Finish, after the pose header
    std::array<uint8_t, kCapBytes> buf_;
    size_t len_ = 0;
    uint64_t acc_ = 0;
    unsigned n_ = 0;
    bool overflow_ = false;
};

class BitReader {
public:
    BitReader(const uint8_t* d, size_t n) : d_(d), n_(n) {}
    bool Get(unsigned bits, uint32_t& out) {
        if (nbits_ < bits && nbits_ <= 32 && pos_ + 4 <= n_) {   // four bytes at once while they are there
            acc_ |= uint64_t(uint32_t(d_[pos_]) | (uint32_t(d_[pos_ + 1]) << 8) | (uint32_t(d_[pos_ + 2]) << 16) |
                             (uint32_t(d_[pos_ + 3]) << 24)) << nbits_;
            pos_ += 4;
            nbits_ += 32;
        }
        while (nbits_ < bits) {
            if (pos_ >= n_) return false;
            acc_ |= uint64_t(d_[pos_]) << nbits_;
            ++pos_;
            nbits_ += 8;
        }
        uint64_t mask = (bits >= 32) ? 0xFFFFFFFFull : ((1ull << bits) - 1);
        out = uint32_t(acc_ & mask);
        acc_ >>= bits;
        nbits_ -= bits;
        return true;
    }
    bool Done() const { return pos_ == n_ && nbits_ < 8 && acc_ == 0; }   // only zero padding in the final byte
    bool GetI(unsigned bits, int32_t& out) {
        uint32_t v;
        if (!Get(bits, v)) return false;
        unsigned sh = 32 - bits;
        out = int32_t(uint32_t(v << sh)) >> sh;
        return true;
    }

private:
    const uint8_t* d_;
    size_t n_;
    size_t pos_ = 0;
    uint64_t acc_ = 0;
    unsigned nbits_ = 0;
};

// ---- scalar quantisation ------------------------------------------------------------------

// The formula, std::round(x / step) clamped to +-lim (QuantIFormula), without the std::round call (an out-of-line libm
// call at the build's x86-64 baseline, run some 200 times a pose): past the limit the answer is the limit; inside it
// |q| < 2^31, so q minus its truncation is exact and rounding half away from zero is one compare.
inline int32_t QuantIFormula(double x, double step, unsigned bits) {
    if (!std::isfinite(x)) return 0;
    int64_t lim = (int64_t(1) << (bits - 1)) - 1;
    double v = std::round(x / step);
    if (!std::isfinite(v)) return 0;
    if (v > double(lim)) v = double(lim);
    if (v < double(-lim)) v = double(-lim);
    return int32_t(v);
}
inline int32_t QuantI(double x, double step, unsigned bits) {
    if (!std::isfinite(x)) return 0;
    const int64_t lim = (int64_t(1) << (bits - 1)) - 1;
    const double q = x / step;
    if (!std::isfinite(q)) return 0;
    if (q >= double(lim)) return int32_t(lim);
    if (q <= double(-lim)) return int32_t(-lim);
    const int64_t t = int64_t(q);
    const double f = q - double(t);
    return int32_t(t + int64_t(f >= 0.5) - int64_t(f <= -0.5));
}

// The mu-law magnitude code of a in [0, 1], by the formula (MuEncodeTable is built from it).
inline uint32_t MuCodeFormula(double a) {
    double m = std::round(std::log1p(kMuLaw * a) / std::log1p(kMuLaw) * 127.0);
    return uint32_t(std::clamp(m, 0.0, 127.0));
}
// MuCodeFormula is a step function of a, rising by one per step. edges[c - 1] is the smallest double a whose code is c
// or more, found by bisection over the doubles' bit patterns (non-negative doubles order as their bits), so the table
// gives every code exactly as the formula does. A lookup starts at the code of a's bucket (1/16 of an octave, from the
// double's top 16 bits; below 2^-16 every code is 0) and steps up past the edges at or below a: two compares
// instead of a log1p per velocity component.
struct MuEncodeTable {
    static constexpr uint64_t kLowKey = (1023u - 16u) << 4;   // top 16 bits of 2^-16
    static constexpr uint64_t kKeys = (16u << 4) + 1;         // 2^-16 .. 1.0
    std::array<double, 128> edges{};                          // edges[127]: past 1.0, a scan stop
    std::array<uint8_t, kKeys> start{};
    MuEncodeTable() {
        const double one = 1.0;
        for (uint32_t c = 1; c <= 127; ++c) {
            uint64_t lo = 0, hi = 0;   // lo: code < c, hi: code >= c
            std::memcpy(&hi, &one, 8);
            while (hi - lo > 1) {
                const uint64_t mid = lo + (hi - lo) / 2;
                double a;
                std::memcpy(&a, &mid, 8);
                (MuCodeFormula(a) >= c ? hi : lo) = mid;
            }
            std::memcpy(&edges[c - 1], &hi, 8);
        }
        edges[127] = 2.0;
        for (uint64_t k = 0; k < kKeys; ++k) {
            const uint64_t bits = (kLowKey + k) << 48;
            double a;
            std::memcpy(&a, &bits, 8);
            uint32_t c = 0;
            while (edges[c] <= a) ++c;
            start[k] = uint8_t(c);
        }
    }
    uint32_t Code(double a) const {   // a in [0, 1]
        uint64_t bits;
        std::memcpy(&bits, &a, 8);
        const uint64_t key = bits >> 48;
        if (key < kLowKey) return edges[0] <= a ? MuCodeFormula(a) : 0u;   // below 2^-16 (edges[0] is far above it)
        // Two steps without branches: no bucket spans more than two edges (TestMuEncodeMatchesFormula checks every
        // bucket), and edges[127] (2.0) stops a step past the last code.
        uint32_t c = start[key - kLowKey];
        c += uint32_t(edges[c] <= a);
        c += uint32_t(edges[c] <= a);
        return c;
    }
};
inline uint32_t MuEncode(double x, double max) {
    if (!std::isfinite(x)) return 0;
    static const MuEncodeTable table;
    const uint32_t sign = x < 0.0 ? 0x80u : 0u;
    double a = std::min(1.0, std::fabs(x) / max);
    if (!(a >= 0.0)) return sign | MuCodeFormula(a);   // NaN or negative (max 0, NaN or negative): the formula's answer
    return sign | table.Code(a);
}
inline double MuDecode(uint32_t c, double max) {
    // Only 128 magnitudes at each wire scale. Keep the original operation order (including the final multiply)
    // so every decoded double, including signed zero, is identical to the formula. Other scales keep the formula.
    static const auto table = [] {
        std::array<std::array<double, 128>, 2> values{};
        for (size_t i = 0; i < 128; ++i) {
            const double m = double(i) / 127.0;
            const double a = (std::pow(1.0 + kMuLaw, m) - 1.0) / kMuLaw;
            values[0][i] = a * kVLinMax;
            values[1][i] = a * kVAngMax;
        }
        return values;
    }();
    double a;
    if (max == kVLinMax) a = table[0][c & 0x7Fu];
    else if (max == kVAngMax) a = table[1][c & 0x7Fu];
    else {
        const double m = double(c & 0x7Fu) / 127.0;
        a = (std::pow(1.0 + kMuLaw, m) - 1.0) / kMuLaw * max;
    }
    return (c & 0x80u) ? -a : a;
}
// Three 8-bit codes, x first, as one 24-bit field: the bits are the same as three 8-bit Puts (the stream is LSB first).
inline void PutVelMu(BitWriter& w, V3 v, double max) {
    w.Put(MuEncode(v.x, max) | (MuEncode(v.y, max) << 8) | (MuEncode(v.z, max) << 16), 24);
}
inline bool GetVelMu(BitReader& r, double max, V3& out) {
    uint32_t abc;
    if (!r.Get(24, abc)) return false;
    out = V3{MuDecode(abc & 0xFFu, max), MuDecode((abc >> 8) & 0xFFu, max), MuDecode(abc >> 16, max)};
    return true;
}

// Smallest-three quaternion: 2-bit index of the dropped (largest-magnitude) component + 3 x bits.
// Returns the value the decoder will reconstruct, so the caller can chain against it (closed loop).
inline Q4 PutQuat(BitWriter& w, Q4 qIn, unsigned bits) {
    Q4 q = QuatNormalize(qIn);
    double c[4] = {q.x, q.y, q.z, q.w};
    int li = 0;
    for (int i = 1; i < 4; ++i) if (std::fabs(c[i]) > std::fabs(c[li])) li = i;
    if (c[li] < 0.0) for (double& v : c) v = -v;
    w.Put(uint32_t(li), 2);
    double step = (1.0 / std::sqrt(2.0)) / double((1u << (bits - 1)) - 1);
    double rec[4] = {0, 0, 0, 0};
    double sum = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (i == li) continue;
        int32_t qv = QuantI(c[i], step, bits);
        w.PutI(qv, bits);
        rec[i] = double(qv) * step;
        sum += rec[i] * rec[i];
    }
    rec[li] = std::sqrt(std::max(0.0, 1.0 - sum));
    return QuatNormalize(Q4{rec[0], rec[1], rec[2], rec[3]});
}
inline bool GetQuat(BitReader& r, unsigned bits, Q4& out) {
    uint32_t liU;
    if (!r.Get(2, liU)) return false;
    int li = int(liU);
    double step = (1.0 / std::sqrt(2.0)) / double((1u << (bits - 1)) - 1);
    double c[4] = {0, 0, 0, 0};
    double sum = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (i == li) continue;
        int32_t v;
        if (!r.GetI(bits, v)) return false;
        c[i] = double(v) * step;
        sum += c[i] * c[i];
    }
    c[li] = std::sqrt(std::max(0.0, 1.0 - sum));
    out = QuatNormalize(Q4{c[0], c[1], c[2], c[3]});
    return true;
}

// Quantised V3, 3 x `bits` signed components of `step` size. Returns the reconstructed value.
inline V3 PutV3(BitWriter& w, V3 v, double step, unsigned bits) {
    int32_t qx = QuantI(v.x, step, bits), qy = QuantI(v.y, step, bits), qz = QuantI(v.z, step, bits);
    w.PutI(qx, bits);
    w.PutI(qy, bits);
    w.PutI(qz, bits);
    return V3{double(qx) * step, double(qy) * step, double(qz) * step};
}
inline bool GetV3(BitReader& r, double step, unsigned bits, V3& out) {
    int32_t a, b, c;
    if (!r.GetI(bits, a) || !r.GetI(bits, b) || !r.GetI(bits, c)) return false;
    out = V3{double(a) * step, double(b) * step, double(c) * step};
    return true;
}
// Sender skeleton scale from the frame's own bone positions: median of dist(bone, parent) /
// |reference offset| over bones whose reference offset is long enough to be a stable ratio.
// Robust to one dislocated or overridden joint. 1.0 if nothing usable is present.
inline double ComputeScale(const PoseFrame& f) {
    static const std::array<double, kPoseBones> kRefLen = [] {   // |reference offset| per bone, the same sqrt as before
        std::array<double, kPoseBones> l{};
        for (int i = 0; i < kPoseBones; ++i) {
            const V3& ref = kPoseRefT[i];
            l[i] = std::sqrt(ref.x * ref.x + ref.y * ref.y + ref.z * ref.z);
        }
        return l;
    }();
    std::array<double, kPoseBones> ratios{};
    size_t n = 0;
    for (int i = 1; i < kPoseBones; ++i) {
        const double lr = kRefLen[i];
        if (lr < 5.0) continue;
        double d = Vec3Dist(SafeV3(f.bones[i].pos), SafeV3(f.bones[kPoseParent[i]].pos));
        double rr = d / lr;
        if (std::isfinite(rr) && rr > 0.5 && rr < 1.5) ratios[n++] = rr;
    }
    if (n == 0) return 1.0;
    std::nth_element(ratios.begin(), ratios.begin() + n / 2, ratios.begin() + n);   // the sorted order's middle value
    return ratios[n / 2];
}

inline void AppendU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}
inline void AppendU32LE(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t((v >> (8 * i)) & 0xFF));
}
inline void AppendF32LE(std::vector<uint8_t>& out, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    AppendU32LE(out, bits);
}
inline uint16_t ReadU16LE(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(uint16_t(p[1]) << 8); }
inline uint32_t ReadU32LE(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline float ReadF32LE(const uint8_t* p) {
    uint32_t bits = ReadU32LE(p);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

// Grip types are saturated, never wrapped: a byte the game should not hold must not turn into a plausible grip type.
constexpr unsigned SatGripType(uint8_t v) { return v > kGripTypeMax ? unsigned(kGripTypeMax) : unsigned(v); }
inline uint16_t PackGrip(const GripState& g) {
    uint16_t w = uint16_t(SatGripType(g.gripR));
    w = uint16_t(w | (SatGripType(g.gripL) << kGripLShift));
    if (g.offhand) w = uint16_t(w | (1u << kGripOffhandBit));
    if (g.altGrip) w = uint16_t(w | (1u << kGripAltBit));
    if (g.mordhau) w = uint16_t(w | (1u << kGripMordhauBit));
    if (g.switched2H) w = uint16_t(w | (1u << kGripSwitchedBit));
    if (g.reverseR) w = uint16_t(w | (1u << kGripReverseBit));
    if (g.masterStroke) w = uint16_t(w | (1u << kGripMasterBit));
    return w;
}
inline GripState UnpackGrip(uint16_t w) {
    GripState g;
    g.gripR = uint8_t(w & kGripTypeMax);
    g.gripL = uint8_t((w >> kGripLShift) & kGripTypeMax);
    g.offhand = ((w >> kGripOffhandBit) & 1u) != 0;
    g.altGrip = ((w >> kGripAltBit) & 1u) != 0;
    g.mordhau = ((w >> kGripMordhauBit) & 1u) != 0;
    g.switched2H = ((w >> kGripSwitchedBit) & 1u) != 0;
    g.reverseR = ((w >> kGripReverseBit) & 1u) != 0;
    g.masterStroke = ((w >> kGripMasterBit) & 1u) != 0;
    return g;
}

}  // namespace detail

// ---- worst-case byte budget ---------------------------------------------------------------

namespace detail {
constexpr size_t kBitsRootQuat = QuatWireBits(kRootQBits);
constexpr size_t kBitsChildQuats = size_t(kNumChildBones) * QuatWireBits(kChildQBits);
constexpr size_t kBitsVelAll = size_t(kPoseSentVelBodies) * (3 * 8 + 3 * 8);
constexpr size_t kBitsOverrideMask = kNumChildBones;
constexpr size_t kBitsOverrideValuesMax = size_t(kNumChildBones) * 3 * kOvrBits;
constexpr size_t kBitsPerWeapon =
    1 /* hand */ + 1 /* identity bit */ + 32 /* classHash */ + 3 * kWeaponPosBits /* pos */ + QuatWireBits(kChildQBits) /* rot */ +
    3 * 8 + 3 * 8 /* vel, angVel */ + 3 * kBladeBits /* base */ + 3 * kBladeBits /* tip */;
constexpr size_t kBitsPerHead =
    3 * kHeadPosBits /* pos */ + QuatWireBits(kChildQBits) /* rot */ + 3 * 8 + 3 * 8 /* vel, angVel */;
constexpr size_t kBitsPerObjectId = 64;
constexpr size_t kBitsWeaponsMax = size_t(kPoseWeapons) * (kBitsPerWeapon + kBitsPerHead + kBitsPerObjectId);
constexpr size_t kBitsMax =
    kBitsRootQuat + kBitsChildQuats + kBitsVelAll + kBitsOverrideMask + kBitsOverrideValuesMax + kBitsWeaponsMax;
}  // namespace detail

// Worst case: every non-root bone overridden, both weapon slots present, each with a flail head.
constexpr size_t kPoseFrameMaxBytes = kPoseHeaderBytes + (detail::kBitsMax + 7) / 8;
static_assert((detail::kBitsMax + 7) / 8 <= detail::BitWriter::kCapBytes, "a pose's bits fit the BitWriter buffer");

// ---- weapon identity: sender policy and receiver cache ------------------------------------------

constexpr unsigned kPoseIdentityRepeat = 3;        // frames after a change that carry it again
constexpr unsigned kPoseIdentityOpening = 8;       // first poses of a lease, including epoch zero
constexpr unsigned kPoseIdentityKeyEvery = 30;     // a frame in this many carries it unchanged
constexpr double kPoseIdentityDriftUu = 0.5;       // base/tip (weapon space) moved this far from what was sent: sent again

// The sender's side, one per stream (one fighter's poses): what each weapon slot last sent.
struct PoseIdentitySender {
    struct Slot {
        bool sent = false;
        uint32_t classHash = 0;
        uint64_t objectId = 0;
        V3 base, tip;                 // weapon space, as last sent
        unsigned repeat = 0, sinceKey = 0;
        uint32_t lastIdentityMs = 0;
        unsigned catchUp = 0;
        bool helped = false;
    };
    std::array<Slot, kPoseWeapons> slot{};
    int epoch = -1;
    unsigned opening = 0;
    uint32_t lastPoseMs = 0;
    void Restart() { slot = {}; opening = kPoseIdentityOpening; lastPoseMs = 0; }
    // An observer's first confirmed frame may be later than every identity in
    // the lease burst. Help once per held weapon, without moving the regular refresh.
    void FirstAck(uint8_t e, uint32_t ts) {
        if (e != epoch) return;
        for (auto& s : slot) if (s.sent && !s.helped && int32_t(ts - s.lastIdentityMs) > 0) {
            s.catchUp = kPoseIdentityRepeat;
            s.helped = true;
        }
    }
    // A newly announced fighter can be hearing us only through the host. Its ACKs stop at the host.
    void NewObserver() {
        for (auto& s : slot) if (s.sent) s.catchUp = std::max(s.catchUp, kPoseIdentityRepeat);
    }
    // The receiver forgets both weapons at a lease change, even if the same pawn still holds them.
    PoseIdentitySender* ForEpoch(uint8_t e) {
        if (epoch != e) { Restart(); epoch = e; }
        return this;
    }
};

// The receiver's side, one per stream: the identity of each weapon slot in the last frame that carried one.
struct PoseIdentityCache {
    struct Slot {
        bool known = false;
        bool stamped = false;        // even an empty hand is an update
        uint32_t changedAt = 0;
        uint32_t heldAt = 0, droppedAt = 0;
        uint32_t classHash = 0;
        uint64_t objectId = 0;
        V3 base, tip;                 // weapon space
        bool Covers(uint32_t ts) const {
            if (known && int32_t(ts - heldAt) < 0) return false;
            return known || (heldAt <= ts && ts < droppedAt);
        }
    };
    std::array<Slot, kPoseWeapons> slot{};
    uint32_t latestMs = 0;   // the playback clock includes quiet frames
};

// ---- encode / decode ------------------------------------------------------------------------

// ids: the stream's identity state (see PoseIdentitySender); null sends every weapon's identity in every frame.
inline void EncodePoseInto(const PoseFrame& f, std::vector<uint8_t>& out, PoseIdentitySender* ids = nullptr) {
    out.clear();
    out.reserve(kPoseFrameMaxBytes);
    out.push_back(kPoseCodecVersion);
    detail::AppendU32LE(out, f.tsMs);
    detail::AppendU16LE(out, f.stepUs);

    bool head[kPoseWeapons];
    for (int wi = 0; wi < kPoseWeapons; ++wi) head[wi] = f.weapons[wi].present && f.weapons[wi].hasHead;
    // Which weapons carry their identity in this frame (the policy runs on the true weapon-space base/tip: the wire's are
    // rounded to 1/16 uu against the rebuilt weapon pose, far inside kPoseIdentityDriftUu).
    if (ids) {
        // The receiver also discards its identity cache on a sender clock restart.
        if (double(f.tsMs) + kPlayRestartBackMs < ids->lastPoseMs) ids->Restart();
        ids->lastPoseMs = f.tsMs;
    }
    bool ident[kPoseWeapons];
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        const WeaponSample& wp = f.weapons[wi];
        ident[wi] = wp.present;
        if (!ids) continue;
        PoseIdentitySender::Slot& st = ids->slot[size_t(wi)];
        if (!wp.present) { st = PoseIdentitySender::Slot{}; continue; }
        const Q4 inv = QuatConj(QuatNormalize(SafeQ4(wp.rot)));
        const V3 lb = QuatRotateVec(inv, Vec3Sub(SafeV3(wp.base), SafeV3(wp.pos)));
        const V3 lt = QuatRotateVec(inv, Vec3Sub(SafeV3(wp.tip), SafeV3(wp.pos)));
        const bool changed = !st.sent || st.classHash != wp.classHash || st.objectId != wp.objectId ||
                             Vec3Dist(st.base, lb) > kPoseIdentityDriftUu || Vec3Dist(st.tip, lt) > kPoseIdentityDriftUu;
        if (changed) {
            st.sent = true; st.classHash = wp.classHash; st.objectId = wp.objectId; st.base = lb; st.tip = lt;
            st.repeat = kPoseIdentityRepeat; st.sinceKey = 0; st.catchUp = 0; st.helped = false;
            ident[wi] = true;
        } else if (st.repeat > 0) {
            --st.repeat;
            ident[wi] = true;
        } else if (++st.sinceKey >= kPoseIdentityKeyEvery) {
            st.sinceKey = 0;
            ident[wi] = true;
        } else {
            ident[wi] = false;
        }
        if (st.catchUp) { --st.catchUp; ident[wi] = true; }
        if (ids->opening) ident[wi] = true;
        if (ident[wi]) st.lastIdentityMs = f.tsMs;
    }
    if (ids && ids->opening) --ids->opening;
    bool hasId[kPoseWeapons];
    for (int wi = 0; wi < kPoseWeapons; ++wi) hasId[wi] = f.weapons[wi].present && ident[wi] && f.weapons[wi].objectId != 0;
    const uint8_t flags = uint8_t((f.weapons[0].present ? 1 : 0) | (f.weapons[1].present ? 2 : 0) | (head[0] ? 4 : 0) |
                                  (head[1] ? 8 : 0) | (hasId[0] ? 0x10 : 0) | (hasId[1] ? 0x20 : 0) |
                                  (f.grip.twoHanded ? kPoseFlagTwoHanded : 0) | (f.grip.offSearching ? kPoseFlagOffSearching : 0));
    out.push_back(flags);
    detail::AppendU16LE(out, detail::PackGrip(f.grip));

    const V3 pelvisPos = SafeV3(f.bones[0].pos);
    detail::AppendF32LE(out, float(pelvisPos.x));
    detail::AppendF32LE(out, float(pelvisPos.y));
    detail::AppendF32LE(out, float(pelvisPos.z));

    const double k = std::clamp(detail::ComputeScale(f), 0.5, 1.5);
    const uint16_t kq = uint16_t(std::clamp(std::round((k - 0.5) * 65535.0), 0.0, 65535.0));
    detail::AppendU16LE(out, kq);
    const double kRec = 0.5 + double(kq) / 65535.0;

    detail::BitWriter w(out);
    std::array<V3, kPoseBones> recPos{};
    std::array<Q4, kPoseBones> recRot{};
    recPos[0] = pelvisPos;
    recRot[0] = detail::PutQuat(w, SafeQ4(f.bones[0].rot), kRootQBits);

    uint32_t mask = 0;
    std::array<int32_t, 3 * detail::kNumChildBones> overrides;
    size_t components = 0;
    const auto storeOverride = [&](double value) {
        const int32_t q = detail::QuantI(value, kOvrStep, kOvrBits);
        overrides[components++] = q;
        return double(q) * kOvrStep;
    };

    for (int i = 1; i < kPoseBones; ++i) {
        const int par = kPoseParent[i];
        const Q4 parRot = recRot[par];
        const V3 parPos = recPos[par];
        const Q4 lq = QuatMul(QuatConj(parRot), QuatNormalize(SafeQ4(f.bones[i].rot)));
        const Q4 lqRec = detail::PutQuat(w, lq, kChildQBits);
        recRot[i] = QuatNormalize(QuatMul(parRot, lqRec));

        const V3 need = QuatRotateVec(QuatConj(parRot), Vec3Sub(SafeV3(f.bones[i].pos), parPos));
        const V3 reft = Vec3Scale(kPoseRefT[i], kRec);
        V3 t;
        if (Vec3Dist(need, reft) > kOverrideUu) {
            mask |= 1u << (i - 1);
            t = V3{storeOverride(need.x), storeOverride(need.y), storeOverride(need.z)};
        } else {
            t = reft;
        }
        recPos[i] = Vec3Add(parPos, QuatRotateVec(parRot, t));
    }

    for (int i = 0; i < kPoseBones; ++i) {
        if (!kPoseHasBody[i] || !kPoseSendsVel[i]) continue;
        detail::PutVelMu(w, SafeV3(f.bones[i].vel), kVLinMax);
        detail::PutVelMu(w, SafeV3(f.bones[i].angVelDeg), kVAngMax);
    }

    w.Put(mask, kPoseBones - 1);
    for (size_t j = 0; j < components; ++j) w.PutI(overrides[j], kOvrBits);

    std::array<V3, kPoseWeapons> recWeaponPos{};
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        const WeaponSample& wp = f.weapons[wi];
        if (!wp.present) continue;
        w.Put(uint32_t(wp.hand & 1), 1);
        w.Put(ident[wi] ? 1u : 0u, 1);
        recWeaponPos[wi] = Vec3Add(pelvisPos, detail::PutV3(w, Vec3Sub(SafeV3(wp.pos), pelvisPos), kWeaponPosStep, kWeaponPosBits));
        const Q4 recWeaponRot = detail::PutQuat(w, SafeQ4(wp.rot), kChildQBits);
        detail::PutVelMu(w, SafeV3(wp.vel), kVLinMax);
        detail::PutVelMu(w, SafeV3(wp.angVelDeg), kVAngMax);
        if (!ident[wi]) continue;
        w.Put(wp.classHash, 32);
        // Blade base / tip (world in the frame) go out in the weapon's own space, against the weapon pose the decoder
        // rebuilds (closed loop), so a fighter far from the world origin keeps the full 1/16 uu and the +-2048 uu field
        // covers the weapon, not the map (protocol rev 57; before it the world position was clamped past 20 m).
        const Q4 inv = QuatConj(recWeaponRot);
        detail::PutV3(w, QuatRotateVec(inv, Vec3Sub(SafeV3(wp.base), recWeaponPos[wi])), kBladeStep, kBladeBits);
        detail::PutV3(w, QuatRotateVec(inv, Vec3Sub(SafeV3(wp.tip), recWeaponPos[wi])), kBladeStep, kBladeBits);
    }
    // Heads after all weapons: one bit-packed block per flagged slot, slot 0 first.
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!head[wi]) continue;
        const BoneSample& h = f.weapons[wi].head;
        detail::PutV3(w, Vec3Sub(SafeV3(h.pos), recWeaponPos[wi]), kHeadPosStep, kHeadPosBits);
        detail::PutQuat(w, SafeQ4(h.rot), kChildQBits);
        detail::PutVelMu(w, SafeV3(h.vel), kVLinMax);
        detail::PutVelMu(w, SafeV3(h.angVelDeg), kVAngMax);
    }
    // Object ids after all heads: 64 bits per flagged slot, slot 0 first.
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!hasId[wi]) continue;
        w.Put(uint32_t(f.weapons[wi].objectId), 32);
        w.Put(uint32_t(f.weapons[wi].objectId >> 32), 32);
    }

    w.Finish();
}

inline std::vector<uint8_t> EncodePose(const PoseFrame& f) {
    std::vector<uint8_t> out;
    EncodePoseInto(f, out);
    return out;
}

// cache: the stream's last identities (see PoseIdentityCache), read for a frame that carries none and updated by one that
// does, only when the frame decodes whole; null: a frame without identity decodes with the weapon unidentified.
inline bool DecodePose(const uint8_t* data, size_t size, PoseFrame& out, PoseIdentityCache* cache = nullptr) {
    if (data == nullptr || size < kPoseHeaderBytes) return false;
    size_t p = 0;
    const uint8_t ver = data[p++];
    if (ver != kPoseCodecVersion) return false;
    const uint32_t tsMs = detail::ReadU32LE(data + p); p += 4;
    const uint16_t stepUs = detail::ReadU16LE(data + p); p += 2;
    const uint8_t flags = data[p++];
    const bool present[kPoseWeapons] = {(flags & 0x01) != 0, (flags & 0x02) != 0};
    const bool head[kPoseWeapons] = {(flags & 0x04) != 0, (flags & 0x08) != 0};
    if ((head[0] && !present[0]) || (head[1] && !present[1])) return false;   // a head without its weapon
    const bool hasId[kPoseWeapons] = {(flags & 0x10) != 0, (flags & 0x20) != 0};
    if ((hasId[0] && !present[0]) || (hasId[1] && !present[1])) return false;   // an id without its weapon
    GripState grip = detail::UnpackGrip(detail::ReadU16LE(data + p)); p += 2;
    grip.twoHanded = (flags & kPoseFlagTwoHanded) != 0;
    grip.offSearching = (flags & kPoseFlagOffSearching) != 0;
    const float pelX = detail::ReadF32LE(data + p); p += 4;
    const float pelY = detail::ReadF32LE(data + p); p += 4;
    const float pelZ = detail::ReadF32LE(data + p); p += 4;
    if (!std::isfinite(pelX) || !std::isfinite(pelY) || !std::isfinite(pelZ)) return false;
    const uint16_t kq = detail::ReadU16LE(data + p); p += 2;
    const double k = 0.5 + double(kq) / 65535.0;

    // Built straight into res (no separate arrays and copy loop); out is only written on success.
    detail::BitReader r(data + p, size - p);
    PoseFrame res{};
    res.tsMs = tsMs;
    res.stepUs = stepUs;
    res.grip = grip;
    const V3 pelvisPos{double(pelX), double(pelY), double(pelZ)};
    res.bones[0].pos = pelvisPos;
    if (!detail::GetQuat(r, kRootQBits, res.bones[0].rot)) return false;

    // Local rotations become world rotations in parent-first order below.
    for (int i = 1; i < kPoseBones; ++i) if (!detail::GetQuat(r, kChildQBits, res.bones[i].rot)) return false;

    for (int i = 0; i < kPoseBones; ++i) {
        if (!kPoseHasBody[i] || !kPoseSendsVel[i]) continue;
        if (!detail::GetVelMu(r, kVLinMax, res.bones[i].vel)) return false;
        if (!detail::GetVelMu(r, kVAngMax, res.bones[i].angVelDeg)) return false;
    }

    uint32_t mask;
    if (!r.Get(kPoseBones - 1, mask)) return false;
    for (int i = 1; i < kPoseBones; ++i) {
        V3 t;
        if (mask & (1u << (i - 1))) {
            if (!detail::GetV3(r, kOvrStep, kOvrBits, t)) return false;
        } else {
            t = Vec3Scale(kPoseRefT[i], k);
        }
        const BoneSample& par = res.bones[kPoseParent[i]];
        res.bones[i].rot = QuatNormalize(QuatMul(par.rot, res.bones[i].rot));
        res.bones[i].pos = Vec3Add(par.pos, QuatRotateVec(par.rot, t));
    }

    const bool restart = cache && double(tsMs) + kPlayRestartBackMs < cache->latestMs;
    bool ident[kPoseWeapons] = {false, false};
    std::array<PoseIdentityCache::Slot, kPoseWeapons> seen{};   // the identity this frame carried
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        WeaponSample ws{};
        if (present[wi]) {
            uint32_t handBit, identBit, classHash = 0;
            V3 relPos, v, av, base{}, tip{};
            Q4 rot;
            if (!r.Get(1, handBit) || !r.Get(1, identBit) ||
                !detail::GetV3(r, kWeaponPosStep, kWeaponPosBits, relPos) || !detail::GetQuat(r, kChildQBits, rot) ||
                !detail::GetVelMu(r, kVLinMax, v) || !detail::GetVelMu(r, kVAngMax, av)) {
                return false;
            }
            ident[wi] = identBit != 0;
            if (ident[wi] && (!r.Get(32, classHash) || !detail::GetV3(r, kBladeStep, kBladeBits, base) ||
                              !detail::GetV3(r, kBladeStep, kBladeBits, tip))) {
                return false;
            }
            if (!ident[wi] && hasId[wi]) return false;   // an object id belongs to a frame that carries the identity
            if (ident[wi]) { seen[size_t(wi)].known = true; seen[size_t(wi)].classHash = classHash; seen[size_t(wi)].base = base; seen[size_t(wi)].tip = tip; }
            else if (cache && !restart && cache->slot[size_t(wi)].Covers(tsMs)) {
                const auto& slot = cache->slot[size_t(wi)];
                base = slot.base; tip = slot.tip; classHash = slot.classHash; ws.objectId = slot.objectId;
            }
            ws.present = true;
            ws.hand = uint8_t(handBit);
            ws.classHash = classHash;
            ws.pos = Vec3Add(pelvisPos, relPos);
            ws.rot = rot;
            ws.vel = v;
            ws.angVelDeg = av;
            ws.base = Vec3Add(ws.pos, QuatRotateVec(rot, base));   // weapon space on the wire, world in the frame
            ws.tip = Vec3Add(ws.pos, QuatRotateVec(rot, tip));
        }
        res.weapons[wi] = ws;
    }
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!head[wi]) continue;
        BoneSample& h = res.weapons[wi].head;
        V3 relPos;
        if (!detail::GetV3(r, kHeadPosStep, kHeadPosBits, relPos) || !detail::GetQuat(r, kChildQBits, h.rot) ||
            !detail::GetVelMu(r, kVLinMax, h.vel) || !detail::GetVelMu(r, kVAngMax, h.angVelDeg)) {
            return false;
        }
        h.pos = Vec3Add(res.weapons[wi].pos, relPos);
        res.weapons[wi].hasHead = true;
    }
    for (int wi = 0; wi < kPoseWeapons; ++wi) {
        if (!hasId[wi]) continue;
        uint32_t lo, hi;
        if (!r.Get(32, lo) || !r.Get(32, hi)) return false;
        const uint64_t id = uint64_t(lo) | (uint64_t(hi) << 32);
        if (id == 0) return false;   // flagged but empty: the encoder never sends it
        res.weapons[wi].objectId = id;
        seen[size_t(wi)].objectId = id;
    }

    if (cache) {
        if (restart) *cache = {};
        cache->latestMs = std::max(tsMs, cache->latestMs);
        for (int wi = 0; wi < kPoseWeapons; ++wi) {
            PoseIdentityCache::Slot& slot = cache->slot[size_t(wi)];
            if (!present[wi] || ident[wi]) {
                // An out-of-order frame keeps its own weapon, but a delayed drop
                // or pickup must not overwrite a newer one. A quiet pose can
                // arrive before its identity, so only date explicit updates.
                const int32_t age = int32_t(slot.changedAt - tsMs);
                auto& next = seen[size_t(wi)];
                const bool same = ident[wi] && slot.classHash == next.classHash && slot.objectId == next.objectId;
                if (slot.stamped && age > 0) {
                    // A late swap or drop disproves continuity between two matching keys.
                    if (!same && slot.Covers(tsMs)) slot.heldAt = slot.changedAt;
                    continue;
                }
                if (ident[wi]) {
                    next.heldAt = slot.known && same ? slot.heldAt : tsMs;
                    slot = next;
                } else if (slot.known) {
                    // After a drop keep only the last confirmed interval. Later empty
                    // samples must not extend it or revive an earlier hold.
                    slot.heldAt = slot.changedAt;
                    slot.droppedAt = tsMs;
                    slot.known = false;
                }
                slot.stamped = true;
                slot.changedAt = tsMs;
            }
        }
    }
    out = res;
    return true;
}

}  // namespace hsm::sync
