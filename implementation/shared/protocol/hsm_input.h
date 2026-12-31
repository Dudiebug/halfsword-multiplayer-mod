// Input bookkeeping shared by client (capture) and host (apply). Pure logic, unit-tested.
#pragma once
#include "hsm_protocol.h"
#include "hsm_drivelean.h"
#include <algorithm>
#include <vector>

namespace hsm {

constexpr uint32_t kMoveKeyMask = (1u << uint32_t(Action::KeyForward)) | (1u << uint32_t(Action::KeyBack)) |
                                  (1u << uint32_t(Action::KeyLeft)) | (1u << uint32_t(Action::KeyRight));

// Keep the input stream warm before a possible hand-off, and until an active hand-off has returned even if the
// option was disabled meanwhile. Owner mode without hand-off has no remote consumer; capture still drains locally.
inline bool InputStreamNeeded(bool hostPhysics, bool handOffEnabled, bool handed) {
    return hostPhysics || handOffEnabled || handed;
}

// Mouse axes are per-frame deltas and must be summed between sends; the rest are levels.
inline bool IsDeltaAxis(Axis a) { return a == Axis::TurnMouse || a == Axis::LookMouse; }
constexpr float kMaxDeltaPerTick = 4 * kAxisLimit;   // a few client frames per host frame; bounds a flood
// Quiet axes (0.8.0-pre14): an axis event the game need not see. Willie_BP's axis handlers (decomp Willie_BP.cpp
// 11290-11560) store the value and interpolate towards it (arms FInterpTo 50/s, gamepad sticks 30/s, mouse 25/s),
// the move handlers add it to the movement input (0: nothing), the guard handlers run their release once (a DoOnce;
// the next 0 returns at once). So an axis fed 0 for kQuietMs has nothing left to do. The four look handlers each apply
// the other three's stored values too and run Update Aim, whose aim vector converges at 50 uu/s or more over at most
// 90 uu: they go quiet together, once every look axis has been 0 for kLookQuietMs.
constexpr float kQuietMs = 500.f, kLookQuietMs = 2000.f;
inline bool IsLookAxis(Axis a) { return a == Axis::TurnMouse || a == Axis::LookMouse || a == Axis::TurnGamepad || a == Axis::LookGamepad; }

// These update the local aim modifiers read by the look handlers. Movement, grips and guard physics stay on the host.
inline bool ReplicaLocalAction(Action a) {
    return a == Action::ToggleCameraLock || a == Action::Thrust || a == Action::ThrustGamepad;
}
inline bool ReplicaLocalAxis(Axis a) {
    return IsLookAxis(a) || a == Axis::RightArm || a == Axis::LeftArm;
}

// Keep this buffer separate from the network send cadence. Only take over a direction when native control
// rotation has stood still for two successive samples of intentional input, then yield as soon as it moves.
class ReplicaLook {
public:
    void OnAxis(Axis a, float v) {
        if (!IsLookAxis(a) || !std::isfinite(v)) return;
        auto& x = axes_[size_t(a)];
        x = std::clamp(IsDeltaAxis(a) ? x + v : v, -kAxisLimit, kAxisLimit);
    }
    bool NeedsInput() const {
        for (float v : axes_) if (v != 0.f) return true;
        return false;
    }
    bool Step(float& yaw, float& pitch, float sens, bool invert, float dt) {
        const auto axes = axes_;
        axes_ = {};
        if (!std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(sens) || !std::isfinite(dt) || dt <= 0.f) {
            *this = {};
            return false;
        }
        const auto delta = [&](Axis mouse, Axis stick) {
            const float pad = std::clamp(axes[size_t(stick)], -1.f, 1.f);
            const float m = axes[size_t(mouse)] * sens * 0.375f * (invert && mouse == Axis::LookMouse ? -1.f : 1.f);
            return std::clamp(m + pad * 90.f * std::min(dt, 0.05f), -6.f, 6.f);
        };
        const float dx = delta(Axis::TurnMouse, Axis::TurnGamepad);
        const float dy = delta(Axis::LookMouse, Axis::LookGamepad);
        const float beforeYaw = yaw, beforePitch = pitch;
        if (Stalled(yaw, lastYaw_, dx, horizontal_)) yaw = std::remainder(yaw + dx, 360.f);
        if (Stalled(pitch, lastPitch_, dy, vertical_))
            pitch = std::clamp(std::remainder(pitch, 360.f) + dy, -85.f, 85.f);
        lastYaw_ = yaw;
        lastPitch_ = pitch;
        have_ = true;
        return yaw != beforeYaw || pitch != beforePitch;
    }
private:
    bool Stalled(float angle, float last, float delta, bool& prior) const {
        const bool still = have_ && std::fabs(delta) > 0.001f && std::fabs(std::remainder(angle - last, 360.f)) < 0.001f;
        const bool recover = prior && still;
        prior = still;
        return recover;
    }
    std::array<float, kAxisCount> axes_{};
    float lastYaw_ = 0.f, lastPitch_ = 0.f;
    bool have_ = false, horizontal_ = false, vertical_ = false;
};

// Input is sent unreliably.  A short burst of loss is covered by the sender cadence; after this bound, replaying the last
// level would leave a trigger, guard or movement held forever.  A fresh frame re-arms the levels and the held mask.
constexpr float kInputStaleMs = 250.f;

class InputCapture {
public:
    // The game binds guards as axes. Use the existing action counters to retain both edges of a short tap.
    void OnReplicaAxis(Axis a, float v) {
        OnAxis(a, v);
        if (IsGuardAxis(a) && std::isfinite(v))
            OnAction(a == Axis::RightGuard ? Action::GuardRight : Action::GuardLeft, v >= kGuardPressAt);
    }
    void OnAxis(Axis a, float v) {
        if (!std::isfinite(v)) return;
        float& slot = axes_[size_t(a)];
        slot = IsDeltaAxis(a) ? Clamp(slot + v) : Clamp(v);
    }
    // Every change of state is an edge, counted per action (mod 16, never reset, sent with each frame): the host replays
    // the edges a lost frame or a tap shorter than a frame would hide from the held mask (InputApplier).
    void OnAction(Action a, bool pressed) {
        uint32_t bit = 1u << size_t(a);
        if (((buttons_ & bit) != 0) == pressed) return;   // already so: no edge
        toggles_[size_t(a)] = uint8_t((toggles_[size_t(a)] + 1) & 15);
        buttons_ = pressed ? (buttons_ | bit) : (buttons_ & ~bit);
    }
    // An input source can go away without sending its final zeros. Keep sequence and edge counters live.
    void ReleaseControls(bool keepLook) {
        for (size_t i = 0; i < kAxisCount; ++i)
            if (!keepLook || !IsLookAxis(Axis(i))) axes_[i] = 0.f;
        for (size_t i = 0; i < kActionCount; ++i) OnAction(Action(i), false);
    }
    // Builds the next frame and resets accumulated deltas.
    InputFrame Take(uint32_t timeMs) {
        InputFrame f; f.seq = ++seq_; f.clientTimeMs = timeMs; f.axes = axes_; f.buttons = buttons_; f.toggles = toggles_;
        for (size_t i = 0; i < kAxisCount; ++i) if (IsDeltaAxis(Axis(i))) axes_[i] = 0;
        return f;
    }
    uint32_t buttons() const { return buttons_; }
private:
    static float Clamp(float v) { return v > kAxisLimit ? kAxisLimit : v < -kAxisLimit ? -kAxisLimit : v; }
    std::array<float, kAxisCount> axes_{};
    uint32_t buttons_ = 0;
    std::array<uint8_t, kActionCount> toggles_{};
    uint32_t seq_ = 0;
};

class InputApplier {
public:
    struct Step {
        std::array<float, kAxisCount> axes{};   // values to feed this game frame
        std::vector<Action> pressed, released;  // edges to fire this game frame (at most one per action: a tap shows for a frame)
        std::array<bool, kAxisCount> skip{};    // quiet axes: axes[i] is 0, the game has it, do not feed it
    };
    // The fighter the steps go to: a new one (a respawn, a hand-off) starts with every axis handler unrun, so its
    // first zeros are fed (the guard handlers' release branch runs once on the first 0).
    void Target(const void* w) {
        if (w == target_) return;
        const bool replacing = target_ != nullptr;
        target_ = w;
        quietMs_.fill(0);
        // Do not carry a level or an applied button from a destroyed fighter into its replacement.  The next accepted
        // frame applies the current held mask again, while the replacement's first step is neutral.
        if (have_ && replacing) {
            stale_ = true;
            silenceMs_ = kInputStaleMs;
            applied_ = 0;
            pendingDelta_.fill(0);
            pending_.fill(0);
            lastToggles_ = latest_.toggles;
        }
    }
    // Accepts a received frame; returns false for stale/duplicate sequence numbers.
    bool Receive(const InputFrame& f) {
        if (have_ && !SeqNewer(f.seq, latest_.seq)) return false;
        if (have_) { uint32_t iv = f.clientTimeMs - latest_.clientTimeMs; if (iv >= 1 && iv <= 200) intervalMs_ = float(iv); }
        for (size_t i = 0; i < kAxisCount; ++i)
            if (IsDeltaAxis(Axis(i))) pendingDelta_[i] = std::clamp(pendingDelta_[i] + f.axes[i], -kMaxDeltaPerTick, kMaxDeltaPerTick);
        // Edges: each frame carries the running count of every action's changes, so what a lost frame held comes with the
        // next one, and a duplicate or late frame (refused above) adds nothing twice.
        if (have_)
            for (size_t i = 0; i < kActionCount; ++i)
                pending_[i] = uint8_t(std::min(15, pending_[i] + ((f.toggles[i] - lastToggles_[i]) & 15)));
        // A changed level, including a deliberate neutral, must wake an axis that was quiet before the frame arrived.
        // Without this, a lost neutral after a punch could be followed by a real neutral that the quiet filter still skips.
        if (have_)
            for (size_t i = 0; i < kAxisCount; ++i)
                if (f.axes[i] != latest_.axes[i]) quietMs_[i] = 0.f;
        lastToggles_ = f.toggles;
        latest_ = f; have_ = true; stale_ = false; staleNotice_ = false; silenceMs_ = 0.f; return true;
    }
    // Called once per game frame for this player. With dtMs, mouse deltas are spread over the frames until the
    // sender's next frame (the game reads them as per-frame rates: one spike then zeros is a wrist flick, not a
    // swing); without it they are applied at once.
    Step Tick(float dtMs = 0) {
        Step s;
        if (!have_) return s;
        if (!stale_ && std::isfinite(dtMs) && dtMs > 0.f) {
            silenceMs_ = std::min(kInputStaleMs, silenceMs_ + dtMs);
            if (silenceMs_ >= kInputStaleMs) {
                stale_ = true;
                staleNotice_ = true;
                pendingDelta_.fill(0);   // a late mouse flick must not arrive as a spike after the stream resumes
                pending_.fill(0);
            }
        }
        float portion = dtMs > 0 ? std::min(1.f, dtMs / intervalMs_) : 1.f;
        for (size_t i = 0; i < kAxisCount; ++i) {
            if (!IsDeltaAxis(Axis(i))) { s.axes[i] = stale_ ? 0.f : latest_.axes[i]; continue; }
            if (stale_) { s.axes[i] = 0.f; continue; }
            // The spread is geometric: the last hundredth of a unit goes in one piece, so the axis reaches 0 (quiet).
            s.axes[i] = portion >= 1.f || std::fabs(pendingDelta_[i]) < 0.01f ? pendingDelta_[i] : pendingDelta_[i] * portion;
            pendingDelta_[i] -= s.axes[i];
        }
        bool lookQuiet = true;
        for (size_t i = 0; i < kAxisCount; ++i) {
            const bool zero = s.axes[i] == 0.f;
            if (IsLookAxis(Axis(i))) lookQuiet = lookQuiet && zero && quietMs_[i] >= kLookQuietMs;
            else s.skip[i] = zero && quietMs_[i] >= kQuietMs;
        }
        for (size_t i = 0; i < kAxisCount; ++i) {
            if (IsLookAxis(Axis(i))) s.skip[i] = lookQuiet;
            if (s.skip[i]) ++skipped_;
            quietMs_[i] = s.axes[i] == 0.f ? std::min(quietMs_[i] + dtMs, 1e6f) : 0.f;
        }
        const bool hadMoveKey = (applied_ & kMoveKeyMask) != 0;
        // One edge a game frame per action, in order (press, release, press...): a tap shorter than a frame still shows for
        // one. The held mask is the truth: edges that would leave an action other than the mask says are dropped, and an
        // action that differs with no edge left is set right at once (the first frame, a flood past the count).
        for (size_t i = 0; i < kActionCount; ++i) {
            const uint32_t bit = 1u << i;
            const bool want = !stale_ && ((latest_.buttons & bit) != 0), held = (applied_ & bit) != 0;
            uint8_t& p = pending_[i];
            if (p && (held != ((p & 1) != 0)) != want) p = 0;
            if (p) { --p; ++replayed_; }
            else if (held != want) ++maskFixes_;
            else continue;
            (held ? s.released : s.pressed).push_back(Action(i));
            applied_ ^= bit;
            if (Action(i) == Action::GuardLeft || Action(i) == Action::GuardRight) {
                const size_t axis = size_t(Action(i) == Action::GuardLeft ? Axis::LeftGuard : Axis::RightGuard);
                if (held) s.axes[axis] = 0.f;
                else if (s.axes[axis] < kGuardPressAt) s.axes[axis] = 1.f;
                if (s.skip[axis]) --skipped_;
                s.skip[axis] = false;
                quietMs_[axis] = 0.f;
            }
        }
        // Stopping the last WASD timeline leaves its direction in Movement Input Vector.
        // Give the game a neutral Move sample even if the analog axes have been quiet (#4865).
        if (hadMoveKey && !(applied_ & kMoveKeyMask) && !s.axes[size_t(Axis::MoveForward)] && !s.axes[size_t(Axis::MoveRight)]) {
            for (Axis move : {Axis::MoveForward, Axis::MoveRight}) {
                if (s.skip[size_t(move)]) --skipped_;
                s.skip[size_t(move)] = false;
            }
        }
        return s;
    }
    // Mouse movement received while nothing played it (a hand-off starts): dropped, not turned in one frame.
    void DropDeltas() { pendingDelta_.fill(0); pending_.fill(0); }
    // Releases everything that is held (disconnect / despawn), so the Willie does not keep gripping.
    Step ReleaseAll() {
        Step s;
        for (size_t i = 0; i < kActionCount; ++i) if (applied_ & (1u << i)) s.released.push_back(Action(i));
        applied_ = 0; latest_ = InputFrame{}; pendingDelta_.fill(0); pending_.fill(0); lastToggles_ = {}; have_ = false;
        stale_ = false; staleNotice_ = false; silenceMs_ = 0.f; quietMs_.fill(0); target_ = nullptr;
        return s;
    }
    uint32_t skipped() const { return skipped_; }   // axis events not fed since the start
    uint32_t replayed() const { return replayed_; }   // button edges played from the counts
    uint32_t maskFixes() const { return maskFixes_; } // button edges played because the held mask differed with none left to play
    uint32_t lastSeq() const { return latest_.seq; }
    const InputFrame& latest() const { return latest_; }   // control rotation of the newest frame
    bool stale() const { return stale_; }
    bool TakeStaleNotice() { const bool out = staleNotice_; staleNotice_ = false; return out; }
    float silenceMs() const { return silenceMs_; }
private:
    InputFrame latest_{};
    bool have_ = false, stale_ = false, staleNotice_ = false;
    float silenceMs_ = 0.f;
    uint32_t applied_ = 0;
    std::array<uint8_t, kActionCount> lastToggles_{}, pending_{};   // the sender's counts last seen; edges received, not yet played
    uint32_t replayed_ = 0, maskFixes_ = 0;
    std::array<float, kAxisCount> pendingDelta_{};
    std::array<float, kAxisCount> quietMs_{};   // how long each axis has been fed 0 (skipped frames count)
    const void* target_ = nullptr;
    uint32_t skipped_ = 0;
    float intervalMs_ = 1000.f / 60.f;   // sender's frame spacing, from its clientTimeMs
};

}  // namespace hsm
