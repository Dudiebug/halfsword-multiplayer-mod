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
        case MsgType::InputBatch: case MsgType::RelayInput:
            return true;
        default: break;
    }
    return false;
}

}  // namespace hsm
