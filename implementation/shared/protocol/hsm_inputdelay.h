// The host's own input delay under host physics (0.8.0-pre19, [net] host_input_delay). Pure logic, unit-tested.
//
// Under host physics a client's input reaches the host's simulation about half a round trip (and, on average, half a send
// interval) after it was given; the host's own input acts at once. The host delays its own fighter's input by the median
// of what the clients lose, so the fight is even. Set in HSMMod.ini only.
#pragma once
#include "hsm_protocol.h"
#include <algorithm>
#include <cmath>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace hsm {

constexpr int kHostDelayAutoMaxMs = 150, kHostDelayFixedMaxMs = 200, kHostDelayStepMs = 10;
constexpr uint32_t kHostDelayEvalMs = 5000;

enum class HostDelayMode : uint8_t { Off, Auto, Fixed };
struct HostDelaySetting {
    HostDelayMode mode = HostDelayMode::Auto;
    int fixedMs = 0;       // Fixed only
    bool valid = true;     // false: the text was neither auto, off nor a number (the setting is auto)
};

// "auto" (or empty) | "0" / "off" | "<ms>" (0..200, a trailing "ms" allowed).
inline HostDelaySetting ParseHostInputDelay(const std::string& raw) {
    std::string s;
    for (char c : raw) if (!std::isspace(static_cast<unsigned char>(c))) s.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    HostDelaySetting r;
    if (s.empty() || s == "auto") return r;
    if (s == "off") { r.mode = HostDelayMode::Off; return r; }
    if (s.size() > 2 && s.compare(s.size() - 2, 2, "ms") == 0) s.resize(s.size() - 2);
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (s.empty() || end == s.c_str() || *end) { r.valid = false; return r; }
    const int ms = int(std::clamp(v, 0L, long(kHostDelayFixedMaxMs)));
    if (ms == 0) { r.mode = HostDelayMode::Off; return r; }
    r.mode = HostDelayMode::Fixed; r.fixedMs = ms;
    return r;
}

// What one client's input loses against the host's: half its round trip plus half its send interval (1000 / inputHz).
inline int ClientInputLagMs(uint32_t rttMs, int inputHz) {
    const int hz = std::clamp(inputHz, 1, 1000);
    return int((double(rttMs) * 0.5 + 500.0 / double(hz)) + 0.5);
}

// The median over the clients whose round trip is known (0 = not measured yet: left out); 0 with none. An even count
// takes the mean of the middle two. At most kHostDelayAutoMaxMs.
inline int MedianInputLagMs(const std::vector<uint32_t>& rttsMs, int inputHz) {
    std::vector<int> lag;
    for (uint32_t r : rttsMs) if (r > 0) lag.push_back(ClientInputLagMs(r, inputHz));
    if (lag.empty()) return 0;
    std::sort(lag.begin(), lag.end());
    const size_t n = lag.size();
    const int m = n % 2 ? lag[n / 2] : (lag[n / 2 - 1] + lag[n / 2] + 1) / 2;
    return std::clamp(m, 0, kHostDelayAutoMaxMs);
}

// The delay in force. Auto: every kHostDelayEvalMs the target is the median; the delay moves at most
// kHostDelayStepMs per evaluation towards it, and is 0 at once with no clients. Fixed: the number, at once. Off: 0.
class HostDelayGovernor {
public:
    explicit HostDelayGovernor(HostDelaySetting s = {}) : set_(s) {}
    void Configure(HostDelaySetting s) { set_ = s; Suspend(); }
    // Owner sync, no fight, no host: nothing is delayed; the next evaluation starts from 0.
    void Suspend() { current_ = target_ = 0; clients_ = 0; started_ = false; }
    bool Off() const { return set_.mode == HostDelayMode::Off; }
    bool Due(uint32_t nowMs) const { return !Off() && (!started_ || int32_t(nowMs - nextMs_) >= 0); }
    // clientRttsMs: one entry per connected client with a fighter (0: not measured).
    // Returns true when the delay changed.
    bool Evaluate(uint32_t nowMs, const std::vector<uint32_t>& clientRttsMs, int inputHz) {
        const int before = current_;
        started_ = true; nextMs_ = nowMs + kHostDelayEvalMs;
        clients_ = int(clientRttsMs.size());
        if (set_.mode == HostDelayMode::Fixed) { target_ = current_ = set_.fixedMs; return current_ != before; }
        if (Off()) { target_ = current_ = 0; return current_ != before; }
        target_ = MedianInputLagMs(clientRttsMs, inputHz);
        if (!clients_) current_ = 0;
        else current_ += std::clamp(target_ - current_, -kHostDelayStepMs, kHostDelayStepMs);
        return current_ != before;
    }
    int delayMs() const { return current_; }
    int targetMs() const { return target_; }
    int clients() const { return clients_; }
    const char* ModeName() const { return set_.mode == HostDelayMode::Auto ? "auto" : set_.mode == HostDelayMode::Fixed ? "fixed" : "off"; }
private:
    HostDelaySetting set_;
    int current_ = 0, target_ = 0, clients_ = 0;
    bool started_ = false;
    uint32_t nextMs_ = 0;
};

// The host pawn's own events, held back. Actions keep their order and come out once delayMs old; an axis comes out as the
// value it had delayMs ago, every frame while it is not 0 (movement adds its value each call) and for kQuietMs after it
// became 0 (the arm axes still interpolate), then not at all. Take(now, 0) hands over everything that is held.
// #4865: the two Move axes are the exception. On a keyboard they are always 0 (WASD are the Key Forward/Back/Left/Right
// actions; the Move axes are the gamepad stick), and Willie's Move axis events are the only thing that clears its
// Movement Input Vector, which the Key timelines set and Run (Shift) pushes the body along. The stock game calls them every
// frame, so with no Key action held the Move axes are fed every frame at 0; while a Key action is held they are not (the
// Key timeline sets the vector each tick).
class DelayedInput {
public:
    static constexpr uint32_t kQuietMs = 500;
    static constexpr size_t kMaxActions = 1024;
    struct Out {
        std::vector<std::pair<uint8_t, bool>> actions;   // (Action index, pressed)
        std::array<float, kAxisCount> axes{};
        std::array<bool, kAxisCount> feed{};             // axes[i] is to be applied this frame
    };
    void PushAction(uint32_t nowMs, uint8_t action, bool pressed) {
        if (actions_.size() >= kMaxActions) actions_.pop_front();
        actions_.push_back({nowMs, action, pressed});
    }
    void PushAxis(uint32_t nowMs, uint8_t axis, float value) {
        if (axis >= kAxisCount) return;
        auto& q = axes_[axis];
        if (!q.empty() && q.back().value == value) return;   // the game fires the axes every frame: only changes matter
        q.push_back({nowMs, value});
    }
    Out Take(uint32_t nowMs, int delayMs) {
        Out out;
        while (!actions_.empty() && int32_t(nowMs - actions_.front().at) >= delayMs) {
            const Act& a = actions_.front();
            out.actions.push_back({a.action, a.pressed});
            if (a.action < 32) held_ = a.pressed ? held_ | (1u << a.action) : held_ & ~(1u << a.action);
            actions_.pop_front();
        }
        const bool keyHeld = (held_ & kMoveKeyMask) != 0;
        for (size_t i = 0; i < kAxisCount; ++i) {
            auto& q = axes_[i];
            if (q.empty()) continue;
            while (q.size() >= 2 && int32_t(nowMs - q[1].at) >= delayMs) q.pop_front();
            const float v = q.front().value;
            out.axes[i] = v;
            if (v != 0.f) { out.feed[i] = true; zeroAt_[i] = 0; zeroSet_[i] = false; continue; }
            if (!zeroSet_[i]) { zeroSet_[i] = true; zeroAt_[i] = nowMs; }
            if (IsMoveAxis(i)) { out.feed[i] = !keyHeld; continue; }   // #4865
            out.feed[i] = nowMs - zeroAt_[i] < kQuietMs;
        }
        return out;
    }
    // The actions handed out pressed and not yet released (bit = Action index): what a Clear() would leave held.
    uint32_t HeldMask() const { return held_; }
    bool Empty() const {
        if (!actions_.empty()) return false;
        for (const auto& q : axes_) if (!q.empty()) return false;
        return true;
    }
    void Clear() { actions_.clear(); for (auto& q : axes_) q.clear(); zeroSet_.fill(false); held_ = 0; }
private:
    static constexpr uint32_t kMoveKeyMask = (1u << uint32_t(Action::KeyForward)) | (1u << uint32_t(Action::KeyBack)) |
                                             (1u << uint32_t(Action::KeyLeft)) | (1u << uint32_t(Action::KeyRight));
    static constexpr bool IsMoveAxis(size_t i) { return i == size_t(Axis::MoveForward) || i == size_t(Axis::MoveRight); }
    uint32_t held_ = 0;
    struct Act { uint32_t at; uint8_t action; bool pressed; };
    struct Sample { uint32_t at; float value; };
    std::deque<Act> actions_;
    std::array<std::deque<Sample>, kAxisCount> axes_{};
    std::array<uint32_t, kAxisCount> zeroAt_{};
    std::array<bool, kAxisCount> zeroSet_{};
};

// ---- owner sync: the match input delay (competitive netcode Phase 6, docs/PLAN_COMPETITIVE_NETCODE.md 6.1 and 6.2) ----------------
// Under owner sync each player's own fighter answers at once and the others see it late. A small FIXED delay on every
// player's own buttons and movement (never the look axes: they turn the camera) gives their inputs that much time to reach
// the other machines before they execute (sync/hsm_inputline.h), so every machine runs every fighter from the same
// inputs at the same time -- the hybrid of modern rollback fighting games (Killer Instinct and Injustice 2 fix it at 3
// frames). The host picks it at match start and every player uses the same value; it never changes during a fight
// (SF6's mid-match changes were its one netcode complaint). [net] input_delay = 0 (off, the default) | auto | 1..4
// (frames of 1/60 s). Read on the host only; clients take the host's (the lobby's hsm_delay value).
constexpr int kMatchDelayMaxFrames = 4;
// Auto stops at 2 frames (33 ms). 0.8.x logs: about half of fight samples sat at 4 frames (67 ms) on everyone's own
// input, for any lobby with one player 80+ ms from the host, and players called the mod "laggier". The rest of a slow
// player's trip is covered by the stand-ins' playout, as for a player above the cap before. A fixed 3 or 4 still works.
constexpr int kMatchDelayAutoMaxFrames = 2;
constexpr double kMatchFrameMs = 1000.0 / 60.0;
enum class MatchDelayMode : uint8_t { Off, Auto, Frames };
struct MatchDelaySetting { MatchDelayMode mode = MatchDelayMode::Off; int frames = 0; bool valid = true; };
inline MatchDelaySetting ParseMatchInputDelay(const std::string& raw) {
    std::string s;
    for (char c : raw) if (!std::isspace(static_cast<unsigned char>(c))) s.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    MatchDelaySetting r;
    if (s.empty() || s == "0" || s == "off") return r;
    if (s == "auto") { r.mode = MatchDelayMode::Auto; return r; }
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end || v < 0 || v > kMatchDelayMaxFrames) { r.valid = false; return r; }
    if (v == 0) return r;
    r.mode = MatchDelayMode::Frames; r.frames = int(v);
    return r;
}
inline uint16_t MatchDelayFramesToMs(int frames) { return uint16_t(std::lround(std::clamp(frames, 0, kMatchDelayMaxFrames) * kMatchFrameMs)); }
// Auto: enough frames to cover the slowest player's one-way trip plus its jitter -- every input arrives before it is due
// -- at most kMatchDelayMaxFrames; beyond that the timeline predicts (SnapNet: delay below ~50 ms of latency, delay plus
// prediction above). rttsMs: every player's round trip to the host (0 = unknown: left out).
inline int AutoMatchDelayFrames(const std::vector<uint32_t>& rttsMs, double jitterMs) {
    uint32_t worst = 0;
    for (uint32_t r : rttsMs) worst = std::max(worst, r);
    if (worst == 0) return 0;
    const double need = double(worst) * 0.5 + std::max(0.0, jitterMs) + 4.0;   // + a few ms for the frame the input waits for
    return std::clamp(int(std::ceil(need / kMatchFrameMs)), 1, kMatchDelayAutoMaxFrames);
}
inline int MatchDelayFrames(const MatchDelaySetting& s, const std::vector<uint32_t>& rttsMs, double jitterMs) {
    switch (s.mode) {
    case MatchDelayMode::Off: return 0;
    case MatchDelayMode::Frames: return std::clamp(s.frames, 0, kMatchDelayMaxFrames);
    case MatchDelayMode::Auto: return AutoMatchDelayFrames(rttsMs, jitterMs);
    }
    return 0;
}

}  // namespace hsm
