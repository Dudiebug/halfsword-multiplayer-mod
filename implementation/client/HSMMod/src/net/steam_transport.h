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
    explicit SteamTransport(Validator v) : validate_(std::move(v)) {}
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
    bool Poll(NetEvent& out) override;
    uint32_t RoundTripMs(uint32_t peer) override;
    uint32_t KnownRoundTripMs(uint32_t peer) override;
    std::string RouteChange(uint32_t peer) override;

private:
    void Pump();
    Validator validate_;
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
