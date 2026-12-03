// What Steam measures for a peer's session (its ping) is read through GetSessionConnectionInfo, which can block the game
// thread for seconds while Steam's own networking is stuck (an 8-player 0.8.3 session froze 4.6 s and 10.5 s in the
// stats line's ping column). PingCache keeps the last answer per peer, asks at most once per refresh, and stops asking for a
// peer for a while after a slow answer (and logs it), so the many per-frame readers make one Steam call a second at most.
#pragma once
#include <cstdint>
#include <unordered_map>

namespace hsm::steamping {

constexpr uint32_t kRefreshMs = 1000;     // a cached ping is at most this old
constexpr uint32_t kSlowMs = 100;         // an answer slower than this...
constexpr uint32_t kBackoffMs = 60000;    // ...pauses asking for that peer this long

class PingCache {
public:
    // True when Steam should be asked for this peer now.
    bool Due(uint64_t peer, uint64_t nowMs) const {
        auto it = e_.find(peer);
        if (it == e_.end()) return true;
        return nowMs >= it->second.nextAskMs;
    }
    // Records an answer that took tookMs; returns true when it was slow (the caller logs it once per pause).
    bool Answer(uint64_t peer, int ping, uint64_t nowMs, uint64_t tookMs) {
        Entry& e = e_[peer];
        e.ping = ping;
        const bool slow = tookMs > kSlowMs;
        e.nextAskMs = nowMs + (slow ? kBackoffMs : kRefreshMs);
        e.paused = slow;
        if (slow) ++slow_;
        return slow;
    }
    // Another query of the same session (its route) was slow: pause asking as for a slow ping. Returns false if already paused.
    bool Stalled(uint64_t peer, uint64_t nowMs) {
        Entry& e = e_[peer];
        const bool was = Paused(peer, nowMs);
        e.nextAskMs = nowMs + kBackoffMs;
        e.paused = true;
        ++slow_;
        return !was;
    }
    // True while a slow answer has the peer paused: the route is not asked either.
    bool Paused(uint64_t peer, uint64_t nowMs) const {
        auto it = e_.find(peer);
        return it != e_.end() && it->second.paused && nowMs < it->second.nextAskMs;
    }
    int Last(uint64_t peer) const { auto it = e_.find(peer); return it == e_.end() ? -1 : it->second.ping; }
    void Forget(uint64_t peer) { e_.erase(peer); }
    uint32_t SlowAnswers() const { return slow_; }

private:
    struct Entry { int ping = -1; uint64_t nextAskMs = 0; bool paused = false; };
    std::unordered_map<uint64_t, Entry> e_;
    uint32_t slow_ = 0;
};

}  // namespace hsm::steamping
