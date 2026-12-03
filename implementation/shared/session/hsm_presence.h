// What friends see in Steam while this player is in an HSMMod lobby (public #4162): the mode, the map once the fight is on, and
// how full the lobby is, as the rich presence "status" line; and the lobby as a Steam player group, so the friends list puts the
// lobby's players together ("steam_player_group" / "steam_player_group_size"). Game-independent; session.cpp PresenceTick sets it.
#pragma once
#include <cstdint>
#include <string>

namespace hsm {

struct PresenceState {
    bool inLobby = false, host = false, fighting = false;   // fighting: in a fight level, not the menu
    std::string mode, map;                                    // the lobby's mode as the players read it; the fight's map ("" off a known map)
    int players = 0, maxPlayers = 0;
};
constexpr size_t kPresenceMax = 120;                          // Steam takes 256 bytes; the friends list shows far less

inline std::string PresenceStatus(const PresenceState& p) {
    if (!p.inLobby) return {};
    const std::string mode = p.mode.empty() ? std::string("Half Sword") : p.mode;
    std::string out = p.fighting ? (p.map.empty() ? mode : mode + " on " + p.map) : (p.host ? "Hosting " : "In a lobby: ") + mode;
    if (p.players > 0) out += " (" + std::to_string(p.players) + (p.maxPlayers >= p.players ? "/" + std::to_string(p.maxPlayers) : std::string()) + ")";
    if (out.size() > kPresenceMax) out.resize(kPresenceMax);
    return out;
}

}  // namespace hsm
