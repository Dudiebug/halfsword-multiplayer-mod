// Which Half Sword game this build of HSMMod is for. Two games are live on Steam: 0.6.1.5 on the default branch and
// 0.7.0.x on the open beta branch. development is the 0.6.1.5 line; channel/0.7 builds the 0.7 one by passing
// -DHSM_GAME_LINE=7 (implementation/client/HSMMod/build.sh). shared/ stays byte-identical on both branches: the rules
// that differ between the two games read kGameLine (docs/CHANNEL_0_7.md).
#pragma once

#ifndef HSM_GAME_LINE
#define HSM_GAME_LINE 615
#endif

static_assert(HSM_GAME_LINE == 615 || HSM_GAME_LINE == 7, "HSM_GAME_LINE is 615 (Half Sword 0.6.1.5) or 7 (0.7.0.x)");

namespace hsm {

enum class GameLine : unsigned char { V07, V0615 };

constexpr GameLine kGameLine = HSM_GAME_LINE == 615 ? GameLine::V0615 : GameLine::V07;

}  // namespace hsm
