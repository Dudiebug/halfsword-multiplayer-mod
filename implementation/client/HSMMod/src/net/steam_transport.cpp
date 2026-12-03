#include "net/steam_transport.h"
#include "hsm_protocol.h"
#include "log.h"
#include "protocol/hsm_send_policy.h"
#include "steam/steam_api.h"
#include <windows.h>

namespace hsm {

namespace {
constexpr double kMaxAgeMs = 5000;   // an older Steam receive stamp is not believed (the poll time is used)
}  // namespace

uint32_t SteamTransport::AllowPeer(uint64_t steamId) {
    if (!steamId) return 0;
    auto it = byId_.find(steamId);
    if (it != byId_.end()) return it->second;
    uint32_t peer = nextPeer_++;
    byId_[steamId] = peer; bySlot_[peer] = steamId;
    steam::AcceptSession(steamId);
    NetEvent e; e.kind = NetEvent::Connected; e.peer = peer; e.steamId = steamId;
    queue_.push_back(std::move(e));
    HSM_LOG("steam-net: peer %u = %llu (%s)", peer, (unsigned long long)steamId, steam::PersonaName(steamId).c_str());
    return peer;
}

void SteamTransport::DropPeer(uint64_t steamId) {
    auto it = byId_.find(steamId);
    if (it == byId_.end()) return;
    NetEvent e; e.kind = NetEvent::Disconnected; e.peer = it->second; e.steamId = steamId;
    routes_.Forget(steamId);
    pings_.Forget(steamId);
    bySlot_.erase(it->second); byId_.erase(it);
    steam::CloseSession(steamId);
    queue_.push_back(std::move(e));
}

uint32_t SteamTransport::PeerOf(uint64_t steamId) const { auto it = byId_.find(steamId); return it == byId_.end() ? 0 : it->second; }
uint64_t SteamTransport::SteamOf(uint32_t peer) const { auto it = bySlot_.find(peer); return it == bySlot_.end() ? 0 : it->second; }

void SteamTransport::Stop() {
    for (auto& [id, peer] : byId_) steam::CloseSession(id);
    byId_.clear(); bySlot_.clear(); queue_.clear(); head_ = 0; routes_.Clear();
}

void SteamTransport::Send(uint32_t peer, uint8_t channel, const std::vector<uint8_t>& data, bool reliable) {
    uint64_t id = SteamOf(peer);
    if (!id) return;
    // Streams and a blow's messages go now; other reliable traffic keeps Steam's batching (protocol/hsm_send_policy.h).
    int flags = steam::kAutoRestart | (reliable ? steam::kReliable : 0) | (SendFlushes(data.data(), data.size(), reliable) ? steam::kNoNagle : 0);
    if (!steam::Send(id, channel, data.data(), uint32_t(data.size()), flags) && !sendFailLogged_) {
        sendFailLogged_ = true;
        HSM_LOG("steam-net: SendMessageToUser to %llu failed (further failures not logged)", (unsigned long long)id);
    }
}

void SteamTransport::Broadcast(uint8_t channel, const std::vector<uint8_t>& data, bool reliable) {
    for (auto& [peer, id] : bySlot_) Send(peer, channel, data, reliable);
}

void SteamTransport::Disconnect(uint32_t peer) { if (uint64_t id = SteamOf(peer)) DropPeer(id); }

void SteamTransport::Pump() {
    std::vector<steam::Message> msgs;
    for (int ch = 0; ch < kChanCount; ++ch) steam::Receive(ch, msgs);
    for (steam::Message& m : msgs) {
        uint32_t peer = PeerOf(m.from);
        if (!peer) continue;                                                       // not a lobby member we accepted
        if (m.data.size() > kMaxPacket || !validate_ || !validate_(m.data.data(), m.data.size(), uint8_t(m.channel))) continue;
        NetEvent e; e.kind = NetEvent::Data; e.peer = peer; e.steamId = m.from; e.channel = uint8_t(m.channel); e.data = std::move(m.data);
        if (m.ageMs >= 0 && m.ageMs <= kMaxAgeMs) e.rxMs = NetSteadyMs() - m.ageMs;   // Steam's own receive time
        queue_.push_back(std::move(e));
    }
}

bool SteamTransport::Poll(NetEvent& out) {
    if (head_ >= queue_.size()) { queue_.clear(); head_ = 0; Pump(); }
    if (head_ >= queue_.size()) return false;
    out = std::move(queue_[head_++]);
    return true;
}

// GetSessionConnectionInfo can block for seconds while Steam's networking is stuck (a 10.5 s freeze in a 0.8.3 stats line):
// the answer is cached a second, and a slow one pauses asking that peer for a minute (steam/hsm_steam_ping_cache.h).
uint32_t SteamTransport::RoundTripMs(uint32_t peer) {
    uint64_t id = SteamOf(peer);
    if (!id) return 0;
    const uint64_t now = GetTickCount64();
    if (pings_.Due(id, now)) {
        const int ping = steam::PingMs(id);
        const uint64_t done = GetTickCount64();
        if (pings_.Answer(id, ping, done, done - now))
            HSM_LOG("steam: asking Steam for the ping of %llu took %llu ms; not asked again for %u s (%u slow answers)",
                    (unsigned long long)id, (unsigned long long)(done - now), steamping::kBackoffMs / 1000, pings_.SlowAnswers());
    }
    const int ping = pings_.Last(id);
    return ping > 0 ? uint32_t(ping) : 0;
}

uint32_t SteamTransport::KnownRoundTripMs(uint32_t peer) {
    const uint64_t id = SteamOf(peer);
    const int ping = id ? pings_.Last(id) : -1;
    return ping > 0 ? uint32_t(ping) : 0;
}

std::string SteamTransport::RouteChange(uint32_t peer) {
    uint64_t id = SteamOf(peer);
    int32_t flags = 0; uint32_t relayPop = 0, remotePop = 0;
    if (!id || pings_.Paused(id, GetTickCount64())) return {};
    const uint64_t asked = GetTickCount64();
    const bool ok = steam::SessionRoute(id, flags, relayPop, remotePop);
    if (const uint64_t took = GetTickCount64() - asked; took > steamping::kSlowMs && pings_.Stalled(id, asked + took))
        HSM_LOG("steam: asking Steam for the route to %llu took %llu ms; not asked again for %u s", (unsigned long long)id,
                (unsigned long long)took, steamping::kBackoffMs / 1000);
    if (!ok) return {};
    const steam::Route r = steam::RouteFrom(flags, relayPop, remotePop);
    return routes_.Note(id, r) ? steam::Describe(r) : std::string{};
}

}  // namespace hsm
