// ITransport over Steam (ISteamNetworkingMessages: relayed, NAT-traversing, no port forwarding).
// Peers are lobby members only: the session calls AllowPeer/DropPeer from Steam lobby membership events,
// and messages from anyone else are discarded. Game thread only. GetSessionConnectionInfo (ping, route) can block while
// Steam's networking is stuck, so those answers are cached and paused after a slow one (steam/hsm_steam_ping_cache.h).
#pragma once
#include "net/transport.h"
#include "steam/hsm_steam_route.h"
#include "steam/hsm_steam_ping_cache.h"
#include <unordered_map>

namespace hsm {

class SteamTransport final : public ITransport {
public:
    SteamTransport(Validator v, std::function<bool(uint64_t)> verified)
        : validate_(std::move(v)), verified_(std::move(verified)) {}
    ~SteamTransport() override { Stop(); }

    uint32_t AllowPeer(uint64_t steamId);      // returns peer id; queues a Connected event the first time
    void DropPeer(uint64_t steamId);           // queues Disconnected and closes the Steam session
    bool IsAllowed(uint64_t steamId) const { return byId_.count(steamId) != 0; }
    uint32_t PeerOf(uint64_t steamId) const;
    uint64_t SteamOf(uint32_t peer) const;

    void Stop() override;
    void Send(uint32_t peer, uint8_t channel, const std::vector<uint8_t>& data, bool reliable) override;
    void Broadcast(uint8_t channel, const std::vector<uint8_t>& data, bool reliable) override;
    void Disconnect(uint32_t peer) override;
    // net coalesce_sends (P1-1 phase A): unreliable stream messages (protocol/hsm_send_policy.h SendCoalesces) are queued with
    // Steam without NoNagle, the newest per peer held back here; FlushSends sends it with NoNagle, which makes Steam send the
    // peer's whole queue in one packet. The session calls it at the end of every tick (and of the late-send tick), so nothing
    // waits past the tick that made it; Poll also flushes anything held longer than kMaxHoldMs as a backstop.
    // net batch_sends (P1-1 phase B, with coalesce_sends): the held Pose, Vitals and BodyState of a peer leave at the flush as rev 57
    // Batch messages (protocol/hsm_send_policy.h PackBatches); the last datagram of the flush goes with NoNagle.
    void SetCoalesce(bool on, bool batch) { FlushSends(); coalesce_ = on; batch_ = on && batch; }
    void FlushSends() override;
    bool Poll(NetEvent& out) override;
    uint32_t RoundTripMs(uint32_t peer) override;
    uint32_t KnownRoundTripMs(uint32_t peer) override;
    std::string RouteChange(uint32_t peer) override;

private:
    void Pump();
    void RawSend(uint64_t id, uint8_t channel, const std::vector<uint8_t>& data, int flags);
    void FlushOlderThan(double ageMs);
    struct Held {
        uint8_t channel = 0; bool have = false; std::vector<uint8_t> data;           // phase A: the newest held non-Batch stream message
        uint8_t batchChannel = 0; std::vector<std::vector<uint8_t>> batch;            // phase B: the tick's Pose/Vitals/BodyState, in order
        double since = 0;                                                             // when the oldest held one came
        bool Empty() const { return !have && batch.empty(); }
    };
    void SendBatch(uint64_t id, Held& h, bool flushLast);
    void LogBatches();
    std::unordered_map<uint64_t, Held> held_;   // by Steam id
    bool coalesce_ = false, batch_ = false;
    struct BatchCount { uint64_t messages = 0, datagrams = 0, batches = 0, saved = 0; } batched_;   // since the last log line
    double batchLogMs_ = 0;
    Validator validate_;
    std::function<bool(uint64_t)> verified_;
    std::unordered_map<uint64_t, uint32_t> byId_;
    std::unordered_map<uint32_t, uint64_t> bySlot_;
    uint32_t nextPeer_ = 1;
    bool sendFailLogged_ = false;
    steam::RouteWatch routes_;
    steamping::PingCache pings_;   // Steam's ping per peer: asked once a second, paused after a slow answer
    std::vector<NetEvent> queue_;
    size_t head_ = 0;
};

}  // namespace hsm
