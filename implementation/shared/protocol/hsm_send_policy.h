// Which sends flush Steam's Nagle queue for their peer. Steam holds a message up to 5 ms to batch it with later ones; a
// NoNagle message goes now, with everything queued for that peer. A blow's messages go now, as they are few
// (combat/hsm_claim.h kClaimsPerSecond) and late hits are what players feel. Other reliable traffic comes in bursts (a
// joiner's ~200 BlobChunks and its lease grants, PaintFx at up to 180/s) and keeps Steam's batching: flushing each of
// those would send a packet per message, and it still leaves within 5 ms or with the next stream message. Unreliable
// streams go now, one message per frame per fighter. A RemoteWrite goes now too: a blade clash's knock (rev 42 Deflect),
// a shove or a hold broken free is felt as late as it arrives, and they are rare (sync/hsm_remote.h PushGather, DeflectGate).
#pragma once
#include "hsm_protocol.h"
#include <cstddef>
#include <cstdint>

namespace hsm {

inline bool SendFlushes(const uint8_t* d, size_t n, bool reliable) {
    if (!reliable) return true;
    MsgType t;
    if (!PeekType(d, n, t)) return false;
    switch (t) {
        case MsgType::HitClaim: case MsgType::HitFx: case MsgType::SeverClaim: case MsgType::SeverNotice: case MsgType::StuckBlade:
        case MsgType::RemoteWrite:
            return true;
        default: return false;
    }
}


// P1-1 phase A (net coalesce_sends): the unreliable streams that wait for the end of the tick instead of leaving as a datagram
// each. The transport queues them without NoNagle and the tick's last one per peer goes with NoNagle (SteamTransport::FlushSends),
// which sends everything queued for that peer in one packet. Everything else keeps SendFlushes: a blow's unreliable copy, a
// knock and the pings (a Pong held to the tick's end would read as round trip) go now.
inline bool SendCoalesces(const uint8_t* d, size_t n, bool reliable) {
    MsgType t;
    if (reliable || !PeekType(d, n, t)) return false;
    switch (t) {
        case MsgType::Pose: case MsgType::Vitals: case MsgType::BodyState: case MsgType::GrabState: case MsgType::Input:
        case MsgType::InputBatch: case MsgType::RelayInput: case MsgType::PoseAck:
            return true;
        default: break;
    }
    return false;
}

// P1-1 phase B (rev 57, net batch_sends): the held stream messages that go inside a Batch (protocol/hsm_protocol.h) at the
// tick's end. GrabState and the inputs keep phase A (queued with Steam, flushed by the tick's last send): a Batch carries only
// Pose, Vitals and BodyState.
inline bool SendBatches(const uint8_t* d, size_t n, bool reliable) {
    MsgType t;
    return !reliable && PeekType(d, n, t) && BatchItemAllowed(t);
}

// A peer's batchable messages of one tick, in send order, as the datagrams to send: each run that fits kMaxBatchBytes and
// kMaxBatchItems is one Batch, and a message that would be alone in one (the last of a tick, or one too big to share)
// goes as itself: a Batch of one only adds its 7 bytes.
inline std::vector<std::vector<uint8_t>> PackBatches(std::vector<std::vector<uint8_t>>&& msgs) {
    if (msgs.size() <= 1) return std::move(msgs);
    std::vector<std::vector<uint8_t>> out;
    for (size_t i = 0; i < msgs.size();) {
        if (i + 1 == msgs.size()) { out.push_back(std::move(msgs[i])); break; }
        std::vector<uint8_t> b;
        const size_t k = EncodeBatch(msgs.data() + i, msgs.size() - i, b);
        if (k >= 2) { out.push_back(std::move(b)); i += k; }
        else out.push_back(std::move(msgs[i++]));
    }
    return out;
}

}  // namespace hsm
