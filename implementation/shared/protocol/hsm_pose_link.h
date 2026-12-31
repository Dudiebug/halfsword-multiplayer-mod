// Pose delta links (protocol rev 58, audit P1-5 part 2): which frame each receiver holds of each fighter, and the Pose message
// each receiver gets.
//
// Every machine keeps the key frames (sync/hsm_pose_delta.h, codec v4 payloads) of each fighter it streams, relays or hears,
// for kPoseRingMs, by lease epoch and stream time. A receiver tells each machine that sends it poses (the host; a mesh peer
// for its own fighter) the newest frame it holds of each fighter that machine sends it, in a PoseAck about 20 times a second;
// a frame it could not rebuild asks for a key frame (time 0). A sender codes each Pose to that receiver against the frame the
// receiver last acknowledged, when it still holds that frame itself, the frame is at most kPoseDeltaMaxAgeMs older and the
// delta is smaller; otherwise the key frame goes. Every path carries the same key frame bytes (a delta rebuilds them exactly),
// so a frame the receiver heard from one machine serves as a baseline for another's. A receiver that does not hold the named
// baseline, or holds other bytes at that time, drops the frame and asks for a key frame: there is no way to a wrong pose.
//
// Message: PoseAck (80, unreliable): header, count u8 (<= kPoseAckMax), count x (entity u8, epoch u8, time u32; 0 = none).
#pragma once
#include "hsm_owner.h"
#include "hsm_protocol.h"
#include "sync/hsm_pose_delta.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

namespace hsm {

constexpr size_t kPoseAckMax = kMaxWillies;
constexpr double kPoseAckEveryMs = 50;      // how often a receiver acknowledges to each sender
constexpr double kPoseHeardForMs = 1000;    // a fighter not heard from a sender for this long is not acknowledged to it
constexpr double kPoseAckValidMs = 1000;    // a sender stops coding against an acknowledgement this old (the receiver went quiet)

struct PoseAckMsg {
    struct Entry { uint8_t entity = 0, epoch = 0; uint32_t ts = 0; };
    std::vector<Entry> entries;
};
inline std::vector<uint8_t> Encode(const PoseAckMsg& m) {
    const size_t n = std::min(m.entries.size(), kPoseAckMax);
    Writer w; w.buf.reserve(5 + 6 * n); w.header(MsgType::PoseAck);
    w.u8(uint8_t(n));
    for (size_t i = 0; i < n; ++i) { w.u8(m.entries[i].entity); w.u8(m.entries[i].epoch); w.u32(m.entries[i].ts); }
    return std::move(w.buf);
}
inline bool Decode(const uint8_t* d, size_t n, PoseAckMsg& m) {
    Reader r(d, n); MsgType t; if (!r.header(t) || t != MsgType::PoseAck) return false;
    const size_t count = r.u8();
    if (!r.ok() || count == 0 || count > kPoseAckMax) return false;
    m.entries.clear();
    m.entries.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        PoseAckMsg::Entry e; e.entity = r.u8(); e.epoch = r.u8(); e.ts = r.u32();
        if (e.entity == 0 || e.entity > kMaxWillies) return false;
        m.entries.push_back(e);
    }
    return r.done();
}

// After envelope and sender checks. The host can relay the next owner's identity burst
// before the reliable lease arrives. Keep just that identity separately. Acknowledging
// those frames early lets one delayed old pose evict a baseline we promised to keep.
// A mesh sender only has authority for the installed epoch and gets no pending book.
inline bool AdmitPoseEpoch(const uint8_t* d, const PoseMsg& m, uint8_t current, sync::PoseFrame& scratch,
                           PoseIdentityBook* pending) {
    if (m.epoch == current) return true;
    if (pending && sync::EpochNewer(m.epoch, current)) pending->Prime(d, m, scratch);
    return false;
}

class PoseDeltaLink {
public:
    enum class In : uint8_t { Key, Delta, Missing, Bad };
    struct Stats {
        uint64_t keySent = 0, deltaSent = 0, keyBytesSent = 0, deltaBytesSent = 0, deltaKeyBytes = 0;   // deltaKeyBytes: what those deltas' key frames would have been
        uint64_t keyIn = 0, deltaIn = 0, missingIn = 0, badIn = 0, acksSent = 0, acksIn = 0;
    };

    // pose_delta=0: never send a delta (acknowledge and rebuild as ever: another machine may send them).
    void SetSendDeltas(bool on) { sendDeltas_ = on; }
    bool SendDeltas() const { return sendDeltas_; }

    // ---- sender ----
    // A whole Pose message with a key frame payload that this machine sends or relays: kept as a baseline and taken apart for
    // For(). False when it is not one (anything else goes as it is).
    bool Prepare(const std::vector<uint8_t>& msg) {
        prepared_ = false;
        PoseMsg m;
        if (!DecodePoseEnvelope(msg.data(), msg.size(), m)) return false;
        const uint8_t* payload = msg.data() + kPoseMsgHeaderBytes;
        const size_t len = PosePayloadLen(msg.data());
        // A relay already parsed the delta it just rebuilt. Reuse only an
        // exact match, including the whole header and stream timestamp.
        if (rxDelta_ && len == rxKey_.size() && std::equal(rxKey_.begin(), rxKey_.end(), payload)) cur_ = rxFields_;
        else if (!sync::ParsePoseKey(payload, len, cur_)) return false;
        entity_ = m.entity; epoch_ = m.epoch;
        msg_ = msg;   // a copy: the caller's buffer may be gone by For()
        if (sync::PoseKeyRing* ring = book_.For(entity_, epoch_)) ring->Push(cur_.Ts(), {msg_.data() + kPoseMsgHeaderBytes, len});
        cached_ = 0;
        prepared_ = true;
        return true;
    }
    // The message for one receiver, after Prepare: the prepared message itself, or the same message with a delta payload.
    const std::vector<uint8_t>& For(uint32_t peer, double nowMs) {
        if (!prepared_) return empty_;
        uint32_t ackTs = 0;
        if (sendDeltas_) {
            auto it = acks_.find(peer);
            if (it != acks_.end()) {
                const Ack& a = it->second[entity_];
                if (a.used && a.epoch == epoch_ && nowMs - a.atMs <= kPoseAckValidMs) ackTs = a.ts;
            }
        }
        // Receivers that acknowledged the same frame get the same message: coded once per prepared frame and baseline.
        for (size_t i = 0; ackTs && i < cached_; ++i)
            if (cache_[i].ackTs == ackTs) return Count(cache_[i].delta ? &cache_[i].msg : nullptr);
        const std::span<const uint8_t> key(msg_.data() + kPoseMsgHeaderBytes, PosePayloadLen(msg_.data()));
        if (!ackTs || !sync::PosePayloadFor(book_.Find(entity_, epoch_), cur_, key, ackTs, payload_)) {
            if (ackTs && cached_ < cache_.size()) { cache_[cached_].ackTs = ackTs; cache_[cached_].delta = false; ++cached_; }
            return Count(nullptr);
        }
        Cached& c = cache_[cached_ < cache_.size() ? cached_++ : cache_.size() - 1];
        c.ackTs = ackTs; c.delta = true;
        Rewrap(msg_, payload_, c.msg);
        return Count(&c.msg);
    }
    void OnAck(uint32_t peer, const PoseAckMsg& a, double nowMs) {
        OnAck(peer, a, nowMs, [](const PoseAckMsg::Entry&) {});
    }
    template<class First>
    void OnAck(uint32_t peer, const PoseAckMsg& a, double nowMs, First first) {
        ++stats_.acksIn;
        auto& row = acks_[peer];
        for (const PoseAckMsg::Entry& e : a.entries) {
            Ack& x = row[e.entity];
            if (!x.used || x.epoch != e.epoch || nowMs - x.atMs > kPoseAckValidMs) {
                // Asking for a key or naming a frame we lack cannot confirm the first pose of this stream.
                const auto* ring = e.ts ? book_.Find(e.entity, e.epoch) : nullptr;
                if (!ring || !ring->Find(e.ts)) { x = {}; continue; }
                first(e);
            }
            x.used = true; x.epoch = e.epoch; x.ts = e.ts; x.atMs = nowMs;
        }
    }

    // ---- receiver ----
    // A Pose message from peer (already admitted: envelope valid, the sender may stream that fighter): keyMsg gets the message
    // with its key frame payload. Missing: a delta against a frame this machine does not hold; the next PoseAck to that peer
    // asks for a key frame. The caller drops anything but Key and Delta.
    In Receive(uint32_t peer, const uint8_t* d, size_t n, double nowMs, std::vector<uint8_t>& keyMsg) {
        PoseMsg m; VitalsMsg v;
        return ReceiveIf(peer, d, n, nowMs, keyMsg, m, v, [](const PoseMsg&) { return true; });
    }
    // Reject unauthorized senders before touching the stream or its acknowledgement state.
    template<class Allow>
    In ReceiveIf(uint32_t peer, const uint8_t* d, size_t n, double nowMs, std::vector<uint8_t>& keyMsg,
                 PoseMsg& m, VitalsMsg& v, Allow allow) {
        if (!DecodePoseEnvelope(d, n, m, &v)) { ++stats_.badIn; return In::Bad; }
        if (!allow(m)) return In::Bad;
        const uint8_t* payload = d + kPoseMsgHeaderBytes;
        const size_t len = PosePayloadLen(d);
        sync::PoseKeyRing* ring = book_.For(m.entity, m.epoch);
        Heard scratch;   // peer 0 (a detour: key frames only): acknowledged to nobody
        Heard& h = peer ? heard_[peer][m.entity] : scratch;
        h.used = true; h.epoch = m.epoch; h.atMs = nowMs;
        const sync::PoseRebuild r = sync::PoseKeyOf(payload, len, ring, rxKey_, rxFields_);
        rxDelta_ = r == sync::PoseRebuild::Delta;
        if (r == sync::PoseRebuild::Missing) { ++stats_.missingIn; h.needKey = true; return In::Missing; }
        if (r == sync::PoseRebuild::Bad) { ++stats_.badIn; return In::Bad; }
        if (r == sync::PoseRebuild::Delta) { ++stats_.deltaIn; Rewrap(d, n, rxKey_, keyMsg); }
        else { ++stats_.keyIn; keyMsg.assign(d, d + n); }
        // Kept by its time (a key frame that does not take apart is never used as a baseline: Entry::Fields is null).
        if (ring && rxKey_.size() >= sync::kPoseHeaderBytes) ring->Push(sync::detail::ReadU32LE(rxKey_.data() + 1), rxKey_);
        h.needKey = false;
        return r == sync::PoseRebuild::Delta ? In::Delta : In::Key;
    }
    // Every kPoseAckEveryMs: one PoseAck to each peer that sent this machine poses in the last kPoseHeardForMs.
    void Acks(double nowMs, const std::function<void(uint32_t peer, const std::vector<uint8_t>& msg)>& send) {
        if (nowMs - lastAckMs_ < kPoseAckEveryMs) return;
        lastAckMs_ = nowMs;
        for (auto it = heard_.begin(); it != heard_.end();) {
            PoseAckMsg a;
            for (uint8_t e = 1; e <= kMaxWillies; ++e) {
                Heard& h = it->second[e];
                if (!h.used) continue;
                if (nowMs - h.atMs > kPoseHeardForMs) { h = Heard{}; continue; }
                const sync::PoseKeyRing* ring = book_.Find(e, h.epoch);
                const sync::PoseKeyRing::Entry* newest = ring ? ring->Newest() : nullptr;
                a.entries.push_back(PoseAckMsg::Entry{e, h.epoch, h.needKey || !newest ? 0u : newest->ts});
            }
            if (a.entries.empty()) { it = heard_.erase(it); continue; }
            send(it->first, Encode(a));
            ++stats_.acksSent;
            ++it;
        }
    }

    // A replacement body can reuse both the slot and the lease epoch.
    // Its owner may start at a timestamp the old body already sent.
    void ForgetEntity(uint8_t entity) {
        if (!entity || entity > kMaxWillies) return;
        book_.Forget(entity);
        for (auto& peer : acks_) peer.second[entity] = {};
        for (auto& peer : heard_) peer.second[entity] = {};
        if (entity_ == entity) prepared_ = false;
    }
    void ForgetPeer(uint32_t peer) { acks_.erase(peer); heard_.erase(peer); }
    void Clear() { book_.Clear(); acks_.clear(); heard_.clear(); prepared_ = rxDelta_ = false; lastAckMs_ = -1e18; }
    const Stats& GetStats() const { return stats_; }
    void ResetStats() { stats_ = Stats{}; }

private:
    // msg with its payload replaced by payload (the envelope and any Vitals trailer kept).
    static void Rewrap(const uint8_t* d, size_t n, const std::vector<uint8_t>& payload, std::vector<uint8_t>& out) {
        const size_t len = PosePayloadLen(d), end = kPoseMsgHeaderBytes + len;
        out.assign(d, d + kPoseMsgHeaderBytes - 2);
        out.push_back(uint8_t(payload.size() & 0xFF));
        out.push_back(uint8_t(payload.size() >> 8));
        out.insert(out.end(), payload.begin(), payload.end());
        out.insert(out.end(), d + end, d + n);
    }
    static void Rewrap(const std::vector<uint8_t>& msg, const std::vector<uint8_t>& payload, std::vector<uint8_t>& out) {
        Rewrap(msg.data(), msg.size(), payload, out);
    }

    const std::vector<uint8_t>& Count(const std::vector<uint8_t>* delta) {
        if (!delta) { ++stats_.keySent; stats_.keyBytesSent += msg_.size(); return msg_; }
        ++stats_.deltaSent; stats_.deltaBytesSent += delta->size(); stats_.deltaKeyBytes += msg_.size();
        return *delta;
    }
    struct Cached { uint32_t ackTs = 0; bool delta = false; std::vector<uint8_t> msg; };
    std::array<Cached, 8> cache_{};   // this prepared frame's messages by acknowledged baseline
    size_t cached_ = 0;
    struct Ack { bool used = false; uint8_t epoch = 0; uint32_t ts = 0; double atMs = 0; };
    struct Heard { bool used = false, needKey = false; uint8_t epoch = 0; double atMs = 0; };
    sync::PoseKeyBook<kMaxWillies + 1> book_;
    std::unordered_map<uint32_t, std::array<Ack, kMaxWillies + 1>> acks_;      // by peer: what it acknowledged of each fighter
    std::unordered_map<uint32_t, std::array<Heard, kMaxWillies + 1>> heard_;   // by peer: the fighters it sends me
    bool sendDeltas_ = true, prepared_ = false, rxDelta_ = false;
    uint8_t entity_ = 0, epoch_ = 0;
    sync::PoseKeyFields cur_, rxFields_;
    std::vector<uint8_t> payload_, empty_, rxKey_;
    std::vector<uint8_t> msg_;
    double lastAckMs_ = -1e18;
    Stats stats_;
};

}  // namespace hsm
