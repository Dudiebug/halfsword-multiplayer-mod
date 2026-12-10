// Name tags over the other fighters' heads (FFA / teams / duel): the HUD projects each head to the screen, this decides
// whether the tag shows and how it looks. Team ink in team formats, bone otherwise; far fighters fade and shrink.
// Game-independent.
#pragma once
#include "match/hsm_hud_style.h"
#include "match/hsm_roles.h"
#include <algorithm>
#include <string>

namespace hsm {

// One tag's input from the session: where the head is in the world (cm) and who it is.
struct NameTagSrc {
    std::string name;
    double wx = 0, wy = 0, wz = 0;   // the point above the head
    int8_t team = kNoTeam;
    bool alive = true;
    bool it = false;                 // Tag: this fighter is "it"
    float seen = 1.f;                // 0..1: how much of the tag is let through by the wall test (hsm_occlusion.h)
};

struct NameTagView {
    bool visible = false;
    float x = 0, y = 0;              // DPI-independent canvas units (pixels / viewport scale), the tag's bottom centre
    float fontSize = 0, alpha = 0;
    Rgba ink = style::kBone;
};

// The ink of a tag: "it" in Tag is red for everyone; Infection's infected are green and its survivors bone; team formats use the
// team's ink; otherwise bone.
inline Rgba NameTagInk(Format format, int team, bool it) {
    if (IsTag(format) && it) return style::kBloodInk;
    if (IsInfection(format)) return style::TeamInkFor(format, team);
    return TeamCount(format, kMinTeams) >= 2 && team >= 0 ? style::TeamInk(team) : style::kBone;
}

// Hide and Seek: a hider's name tag would give its place away, so nobody is shown it.
inline bool NameTagHidden(Format format, uint8_t roleId) { return IsHideSeek(format) && roleId == kRoleHider; }
// The lobby's Name tags row Off (public #4852): nobody's tag shows, a teammate's excepted in the team formats (you still see who is
// on your side). myTeam / theirTeam: the two fighters' teams (kNoTeam when none).
inline bool NameTagRuleHides(bool rowOff, Format format, int myTeam, int theirTeam) {
    if (!rowOff) return false;
    const bool teamFormat = TeamCount(format, kMinTeams) >= 2;
    return !(teamFormat && myTeam != kNoTeam && myTeam == theirTeam);
}
inline constexpr float kNameTagFarCm = 4000.f, kNameTagNearCm = 600.f;

// projectedOk: ProjectWorldLocationToScreen found the point in front of the camera. sx/sy are viewport pixels.
// seen: the opacity the wall test leaves (1 clear view, 0 behind a wall, between while it fades).
inline NameTagView NameTagLayout(bool projectedOk, float sx, float sy, float viewW, float viewH, float scale,
                                 float distanceCm, bool alive, int team, Format format, float seen = 1.f, bool it = false) {
    NameTagView v;
    if (!projectedOk || !alive || !(scale > 0) || !(distanceCm >= 0) || distanceCm > kNameTagFarCm) return v;
    if (!(seen > 0.01f)) return v;                                           // also rejects NaN
    if (!(sx >= 0 && sy >= 0 && sx <= viewW && sy <= viewH)) return v;       // also rejects NaN
    const float t = std::clamp((distanceCm - kNameTagNearCm) / (kNameTagFarCm - kNameTagNearCm), 0.f, 1.f);
    v.visible = true;
    v.x = sx / scale; v.y = sy / scale;
    v.fontSize = style::type::kEmphasis - (style::type::kEmphasis - style::type::kHint) * t;   // 20 near, 14 far: the scale's ends
    v.alpha = (1.f - 0.65f * t) * std::min(seen, 1.f);
    v.ink = NameTagInk(format, team, it);
    return v;
}

}  // namespace hsm
