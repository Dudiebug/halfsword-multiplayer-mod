#include "net/steam_transport.h"
#include "hsm_protocol.h"
#include "log.h"
#include "protocol/hsm_send_policy.h"
#include "steam/steam_api.h"
#include <windows.h>

namespace hsm {

namespace {
constexpr double kMaxAgeMs = 5000;   // an older Steam receive stamp is not believed (the poll time is used)
constexpr double kMaxHoldMs = 4.0;   // Poll's backstop: a held message older than this goes (a tick's end normally flushes it)
constexpr double kBatchLogMs = 60000;   // the batch_sends line: once a minute while it packs anything
constexpr size_t kMessageOverhead = 30;   // Steam's per-message framing and the packet's share, as PLAN_NETCODE_OPT counts it (~24-30 B)
}  // namespace

uint32_t SteamTransport::AllowPeer(uint64_t steamId) {
    if (!steamId || !verified_(steamId)) return 0;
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
    held_.erase(steamId);
    bySlot_.erase(it->second); byId_.erase(it);
    steam::CloseSession(steamId);
    queue_.push_back(std::move(e));
}

uint32_t SteamTransport::PeerOf(uint64_t steamId) const { auto it = byId_.find(steamId); return it == byId_.end() ? 0 : it->second; }
uint64_t SteamTransport::SteamOf(uint32_t peer) const { auto it = bySlot_.find(peer); return it == bySlot_.end() ? 0 : it->second; }

void SteamTransport::Stop() {
    for (auto& [id, peer] : byId_) steam::CloseSession(id);
    byId_.clear(); bySlot_.clear(); queue_.clear(); head_ = 0; routes_.Clear(); held_.clear();
}

void SteamTransport::Send(uint32_t peer, uint8_t channel, const std::vector<uint8_t>& data, bool reliable) {
    uint64_t id = SteamOf(peer);
    if (!id) return;
    if (coalesce_ && SendCoalesces(data.data(), data.size(), reliable)) {
        Held& h = held_[id];
        if (h.Empty()) h.since = NetSteadyMs();
        if (batch_ && SendBatches(data.data(), data.size(), reliable)) {   // phase B: packed at the flush
            if (!h.batch.empty() && h.batchChannel != channel) SendBatch(id, h, false);
            h.batchChannel = channel;
            h.batch.push_back(data);
            return;
        }
        // Phase A: queue the one held before (no NoNagle: Steam keeps it for the packet), hold this one for FlushSends.
        if (h.have) RawSend(id, h.channel, h.data, steam::kAutoRestart);
        h.channel = channel; h.have = true; h.data = data;
        return;
    }
    // Streams and a blow's messages go now; other reliable traffic keeps Steam's batching (protocol/hsm_send_policy.h).
    RawSend(id, channel, data, steam::kAutoRestart | (reliable ? steam::kReliable : 0) | (SendFlushes(data.data(), data.size(), reliable) ? steam::kNoNagle : 0));
}

void SteamTransport::RawSend(uint64_t id, uint8_t channel, const std::vector<uint8_t>& data, int flags) {
    if (!verified_(id)) return;
    if (!steam::Send(id, channel, data.data(), uint32_t(data.size()), flags) && !sendFailLogged_) {
        sendFailLogged_ = true;
        HSM_LOG("steam-net: SendMessageToUser to %llu failed (further failures not logged)", (unsigned long long)id);
    }
}

// Each peer's held Batch datagrams go, then its held single message with NoNagle (or, without one, the last datagram):
// Steam sends everything queued for that peer in one packet.
void SteamTransport::FlushSends() { FlushOlderThan(-1.0); }

void SteamTransport::FlushOlderThan(double ageMs) {
    if (held_.empty()) return;
    const double now = NetSteadyMs();
    for (auto& [id, h] : held_) {
        if (h.Empty() || now - h.since < ageMs) continue;
        SendBatch(id, h, !h.have);
        if (h.have) { h.have = false; RawSend(id, h.channel, h.data, steam::kAutoRestart | steam::kNoNagle); }
    }
}

void SteamTransport::SendBatch(uint64_t id, Held& h, bool flushLast) {
    if (h.batch.empty()) return;
    if (h.batch.size() == 1) {
        RawSend(id, h.batchChannel, h.batch.front(), steam::kAutoRestart | (flushLast ? steam::kNoNagle : 0));
        h.batch.clear();
        ++batched_.messages;
        ++batched_.datagrams;
        return;
    }
    const size_t messages = h.batch.size();
    size_t before = 0, after = 0;
    for (const auto& m : h.batch) before += m.size();
    std::vector<std::vector<uint8_t>> out = PackBatches(std::move(h.batch));
    h.batch.clear();
    for (size_t i = 0; i < out.size(); ++i) {
        after += out[i].size();
        MsgType t;
        if (PeekType(out[i].data(), out[i].size(), t) && t == MsgType::Batch) ++batched_.batches;
        RawSend(id, h.batchChannel, out[i], steam::kAutoRestart | (flushLast && i + 1 == out.size() ? steam::kNoNagle : 0));
    }
    batched_.messages += messages;
    batched_.datagrams += out.size();
    const size_t framing = (messages - out.size()) * kMessageOverhead, wrapper = after - before;   // Batch header + item lengths
    if (framing > wrapper) batched_.saved += framing - wrapper;
}

// One line a minute while batch_sends packs anything: how many stream messages left in how many Steam messages.
void SteamTransport::LogBatches() {
    const double now = NetSteadyMs();
    if (now - batchLogMs_ < kBatchLogMs) return;
    batchLogMs_ = now;
    if (!batched_.messages) return;
    HSM_LOG("steam-net: batch_sends: %llu pose/vitals/body messages left as %llu Steam messages (%llu Batches) in the last minute, "
            "~%llu KB of per-message overhead saved", (unsigned long long)batched_.messages, (unsigned long long)batched_.datagrams,
            (unsigned long long)batched_.batches, (unsigned long long)(batched_.saved / 1024));
    batched_ = BatchCount{};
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
    if (head_ >= queue_.size()) { queue_.clear(); head_ = 0; FlushOlderThan(kMaxHoldMs); LogBatches(); Pump(); }
    while (head_ < queue_.size()) {
        auto& e = queue_[head_++];
        if (e.kind != NetEvent::Disconnected && (!verified_(e.steamId) || PeerOf(e.steamId) != e.peer)) continue;
        out = std::move(e);
        return true;
    }
    return false;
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
